#include "cgen_module_walk.h"
#include "cgen_modules.h"
#include "cgen_io.h"
#include "cgen_module_frames.h"
#include "cgen_machine.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_collections.h"
#include "type_access.h"
#include "node_chain.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static ModuleInstance *module_self_receiver(Generator *g, ModuleNamespace *module, AstNode *site);
static ModuleInstance *module_environment_receiver(Generator *g, ModuleInstance *instance,
                                                    ModuleNamespace *module, AstNode *site);
static AggregateStorage *module_aggregate_view(Generator *g, AstNode *node, AggregateStorage *field,
                                               ModuleInstance *instance, Capture *capture);
static size_t module_write_hook(Generator *g, AstNode *node, ModuleNamespace *module, ModuleInstance *instance);
static void module_invariant_call(Generator *g, ModuleNamespace *module, ModuleInstance *instance, SourceSpan site, const char *phase);
static ModuleContract *module_contract(ModuleNamespace *module, Symbol *formal);
static void module_value_invariants(Generator *g, AstNode *target, AstNode *site,
                                       const char *phase, size_t depth);
static void module_snapshot_contents(Generator *g, ModuleInstance *to, AstNode *target,
                                     AstNode *source, AstNode *site, const char *phase);

/* The declaration remains stable while a routine is emitted for a concrete
 * native frame. A specialization selects a compiler view, not another value. */
ModulePlace cgen_module_place(Generator *g, ModuleInstance *instance)
{
    if (!instance) return (ModulePlace){0};
    ModulePlace place = {.storage = instance, .module = instance->module,
        .identity = instance->identity, .context = instance->context};
    const ModuleReferenceBinding *binding = cgen_native_binding(g, instance, NULL);
    if (binding) {
        place.module = binding->module; place.identity = binding->identity; place.context = binding->context;
    }
    if (instance->result) place.address = MODULE_ADDRESS_RESULT;
    else if (instance == g->entry_instance) place.address = MODULE_ADDRESS_ENTRY;
    else if (instance->self) place.address = MODULE_ADDRESS_SELF;
    else if (instance->receiver && !instance->field) place.address = MODULE_ADDRESS_OUTER;
    else if (instance->field) place.address = MODULE_ADDRESS_FIELD;
    else if (instance->parent) place.address = MODULE_ADDRESS_PARENT;
    else if (!instance->reference && instance->owner == g->current) place.address = MODULE_ADDRESS_LOCAL;
    else place.address = MODULE_ADDRESS_POINTER;
    return place;
}

bool cgen_fixed_entry(Generator *g, ModuleNamespace *module)
{
    return module && module->type == g->entry_module && !g->multiple_entry_instances;
}

static bool startup_environment(Generator *g, ModuleInstance *instance)
{
    return !g->current && instance && cgen_module_place(g, instance).module->type == g->entry_module &&
        (instance == g->entry_instance || instance->self);
}

ModuleNamespace *cgen_array_module_namespace(Generator *g, ExpressionType type)
{
    return type.kind == TYPE_OTHER && type.identity && type.identity->kind == AST_MODULE_TYPE ?
        cgen_module_namespace(g, type.identity) : NULL;
}

void cgen_module_field(Generator *g, Variable *v, const char *prefix)
{
    if (v->environment && v->definition_identity) {
        /* Declaration keys are saved by value, rather than in the ordinary
         * captured scalar pointer/flags pair. Selected views still expose
         * the same readonly reference interface to their callers. */
        if (!strcmp(prefix, "euc_i")) { fputs("((const bool *)NULL)", g->out); return; }
        if (!strcmp(prefix, "euc_origin")) { fputs("(EucReferenceOrigin){0}", g->out); return; }
        fputs("(&", g->out);
        if (v->receiver) cgen_module_pointer(g, v->receiver);
        else fprintf(g->out, "euc_self_%zu", v->module->id);
        fprintf(g->out, "->definition_%zu)", v->id);
        return;
    }
    if (v->receiver) { cgen_module_pointer(g, v->receiver); fputs("->", g->out); }
    else fprintf(g->out, "euc_self_%zu->", v->module->id);
    if (v->environment) {
        const char *member = !strcmp(prefix, "euc_v") ? "euc_c" :
            !strcmp(prefix, "euc_i") ? "euc_ci" : prefix;
        fprintf(g->out, "capture_%s_%zu", member, v->id);
    } else fprintf(g->out, "%s_%zu", prefix, v->id);
}

ModuleNamespace *cgen_module_namespace(Generator *g, AstNode *type)
{
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        if (m->type == type) return m;
    return NULL;
}

ModuleNamespace *cgen_module_for_scope(Generator *g, Scope *scope)
{
    for (; scope; scope = scope->parent)
        if (scope->kind == SCOPE_MODULE) return cgen_module_namespace(g, scope->owner);
    return NULL;
}

bool cgen_module_exports(ModuleNamespace *module, Symbol *symbol)
{
    if (!symbol) return false;
    AstNode *exports = module->type->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next)
        if (item->as.export.target->symbol == symbol) return true;
    return false;
}

ModuleNamespace *cgen_enclosing_module(Generator *g, Scope *scope)
{
    for (; scope; scope = scope->parent)
        if (scope->kind == SCOPE_MODULE) {
            return cgen_module_namespace(g, scope->owner);
        }
    return NULL;
}

ModuleNamespace *cgen_module_self_namespace(Generator *g, Symbol *symbol)
{
    AstNode *definition = symbol ? symbol->declaration : NULL;
    return definition && definition->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, definition) : NULL;
}

ModuleInstance *cgen_module_instance(Generator *g, Symbol *symbol)
{
    /* Projected constants use their original snapshot. Bindings retain their
     * own frozen receiver pointer, even for a bare name. */
    if (symbol && symbol->constant_origin) symbol = cgen_storage_symbol(symbol);
    if (!symbol) return NULL;
    for (ModuleInstance *m = g->instances; m; m = m->next)
        if (m->symbol == symbol) return m;
    return NULL;
}

ModuleInstance *cgen_module_by_id(Generator *g, size_t id)
{
    for (ModuleInstance *i = g->instances; i; i = i->next) if (i->id == id) return i;
    return NULL;
}

void cgen_module_pointer(Generator *g, ModuleInstance *instance)
{
    ModulePlace place = cgen_module_place(g, instance);
    switch (place.address) {
    case MODULE_ADDRESS_RESULT: case MODULE_ADDRESS_POINTER:
        fprintf(g->out, "euc_m_%zu", instance->id); break;
    case MODULE_ADDRESS_ENTRY:
        fputs("(&euc_start)", g->out); break;
    case MODULE_ADDRESS_SELF:
        fprintf(g->out, "euc_self_%zu", place.module->id); break;
    case MODULE_ADDRESS_OUTER:
        fputc('(', g->out); cgen_module_pointer(g, instance->receiver);
        fprintf(g->out, "->outer_%zu)", place.module->id); break;
    case MODULE_ADDRESS_FIELD: {
        static const char *const fields[] = {"child", "type_env", "capture_euc_m"};
        bool owning = instance->field_kind == MODULE_CHILD && !instance->field->reference;
        if (owning) fputs("(&", g->out);
        else fprintf(g->out, "((EucModule_%zu *)", place.module->id);
        cgen_module_pointer(g, instance->receiver);
        fprintf(g->out, "->%s_%zu)", fields[instance->field_kind], instance->field->id);
        break;
    }
    case MODULE_ADDRESS_PARENT:
        if (instance->reference) fprintf(g->out, "((EucModule_%zu *)euc_self_%zu->child_%zu)",
            place.module->id, instance->parent->id, instance->id);
        else fprintf(g->out, "(&euc_self_%zu->child_%zu)", instance->parent->id, instance->id);
        break;
    case MODULE_ADDRESS_LOCAL:
        fprintf(g->out, "(&euc_m_%zu)", instance->id); break;
    case MODULE_ADDRESS_NONE:
        cgen_error(g, g->context->program, "module value has no native address"); break;
    }
}

/* Owning frames keep their stable owner chain. Borrowed references retain
 * any additional exporting binding check alongside their frozen pointer. */
void cgen_module_reference_hook(Generator *g, ModuleInstance *instance)
{
    if (!instance->reference) {
        fputs("(EucInvariant){euc_invariant_binding_check, &", g->out);
        cgen_module_pointer(g, instance); fputs("->assignment_binding}", g->out);
    } else if (instance->field && instance->field_kind != MODULE_CHILD) {
        const char *prefix = instance->field_kind == MODULE_TYPE_ENV ? "type_hook" : "capture_euc_mh";
        fputc('(', g->out); cgen_module_pointer(g, instance->receiver);
        fprintf(g->out, "->%s_%zu)", prefix, instance->field->id);
    } else if (instance->parent || instance->field) {
        fputs("(EucInvariant){euc_invariant_binding_check, &", g->out);
        if (instance->receiver) cgen_module_pointer(g, instance->receiver);
        else fprintf(g->out, "euc_self_%zu", instance->parent->id);
        fprintf(g->out, "->module_hook_%zu}", instance->field ? instance->field->id : instance->id);
    } else fprintf(g->out, "euc_mh_%zu", instance->id);
}

void cgen_prepared_module_hook(Generator *g, ModuleInstance *instance, size_t id)
{
    if (id) fprintf(g->out, "euc_mht_%zu", id);
    else cgen_module_reference_hook(g, instance);
}

/* A selected child can be reached through an exporting alias of its parent.
 * Keep both that alias's obligations and the child's original owner chain.
 * Stored aliases put contexts in their own frame, never on the constructor's
 * stack. Call actuals and lexical aliases use their enclosing C scope. */
size_t cgen_prepare_module_reference_hook(Generator *g, ModuleInstance *instance,
                                            ModuleInstance *storage, size_t *index)
{
    if (instance->access_hook && storage) {
        size_t slot = (*index)++, id = ++g->serial;
        if (slot >= storage->hook_capacity) {
            cgen_error(g, storage->symbol->declaration, "module reference check path exceeds its prepared storage"); return 0;
        }
        fprintf(g->out, "euc_self_%zu->module_path_%zu[%zu] = euc_mpath_%zu;\n"
            "const EucInvariant euc_mht_%zu = {euc_invariant_binding_check, &euc_self_%zu->module_path_%zu[%zu]};\n",
            storage->parent->id, storage->id, slot, instance->access_hook,
            id, storage->parent->id, storage->id, slot);
        return id;
    }
    ModuleInstance *parent = instance->receiver;
    if (!parent || !instance->field || instance->field_kind != MODULE_CHILD ||
        !cgen_module_exports(cgen_module_place(g, parent).module, instance->field->symbol)) return 0;
    bool borrowed = false;
    for (ModuleInstance *path = parent; path; path = path->receiver) {
        if (path->reference) { borrowed = true; break; }
        if (!path->field || path->field_kind != MODULE_CHILD) break;
    }
    if (!borrowed) return 0; /* The owning child's frame already stores this path. */
    size_t previous = cgen_prepare_module_reference_hook(g, parent, storage, index);
    size_t id = ++g->serial, slot = 0;
    if (storage) {
        slot = (*index)++;
        if (slot >= storage->hook_capacity) {
            cgen_error(g, storage->symbol->declaration, "module reference check path exceeds its prepared storage"); return 0;
        }
        fprintf(g->out, "euc_self_%zu->module_path_%zu[%zu] = (EucInvariantBinding)", storage->parent->id, storage->id, slot);
    } else fprintf(g->out, "EucInvariantBinding euc_mpath_%zu = ", id);
    fputs("{.source = ", g->out); cgen_module_reference_hook(g, instance);
    fputs(", .owner = ", g->out); cgen_prepared_module_hook(g, parent, previous); fputs("};\n", g->out);
    fprintf(g->out, "const EucInvariant euc_mht_%zu = {euc_invariant_binding_check, &", id);
    if (storage) fprintf(g->out, "euc_self_%zu->module_path_%zu[%zu]", storage->parent->id, storage->id, slot);
    else fprintf(g->out, "euc_mpath_%zu", id);
    fputs("};\n", g->out);
    return id;
}

static bool receiver_available(Generator *g, ModuleNamespace *module)
{
    if (cgen_fixed_entry(g, module) || (!g->current && module->type == g->entry_module)) return true;
    if (!g->current || !g->current->module) return false;
    if (g->current->module == module) return true;
    Routine *r = g->current;
    ReceiverCapture *captures = r == r->module->initial.routine ? r->module->receivers : r->receivers;
    for (ReceiverCapture *c = captures; c; c = c->next)
        if (c->module == module) return true;
    return false;
}

bool cgen_add_receiver(Generator *g, ReceiverCapture **captures, ModuleNamespace *module, AstNode *site)
{
    for (ReceiverCapture *c = *captures; c; c = c->next)
        if (c->module == module) return false;
    ReceiverCapture *capture = malloc(sizeof(*capture));
    if (!capture) { cgen_error(g, site, "out of memory while capturing an enclosing module"); return false; }
    *capture = (ReceiverCapture){.module = module, .next = *captures};
    *captures = capture;
    return true;
}

bool cgen_require_receiver(Generator *g, Routine *r, ModuleNamespace *module)
{
    if (!module || cgen_fixed_entry(g, module) || !r->module || cgen_fixed_entry(g, r->module)) return false;
    bool changed = !r->needs_receiver;
    r->needs_receiver = true;
    if (r->module != module) {
        changed |= cgen_add_receiver(g, &r->receivers, module, r->symbol->declaration);
        changed |= cgen_add_receiver(g, &r->module->receivers, module, r->symbol->declaration);
    }
    return changed;
}

/* Constructors receive outer instances once. All other entry paths reload
 * the same borrowed environment from their own instance frame. */
void cgen_receiver_environment(Generator *g, Routine *r)
{
    if (!r->module) return;
    bool constructing = r == r->module->initial.routine;
    for (ReceiverCapture *c = constructing ? r->module->receivers : r->receivers; c; c = c->next) {
        if (constructing)
            fprintf(g->out, "euc_self_%zu->outer_%zu = euc_self_%zu;\n", r->module->id, c->module->id, c->module->id);
        else fprintf(g->out, "EucModule_%zu *euc_self_%zu = euc_self_%zu->outer_%zu;\n",
            c->module->id, c->module->id, r->module->id, c->module->id);
        fprintf(g->out, "(void)euc_self_%zu;\n", c->module->id);
    }
    if (constructing)
        for (ModuleCapture *c = r->module->type_captures; c; c = c->next) {
            fprintf(g->out, "euc_self_%zu->type_env_%zu = ", r->module->id, c->instance->id);
            cgen_module_pointer(g, c->instance); fputs(";\n", g->out);
            if (g->write_hooks) {
                fprintf(g->out, "euc_self_%zu->type_hook_%zu = ", r->module->id, c->instance->id);
                cgen_module_reference_hook(g, c->instance); fputs(";\n", g->out);
            }
        }
}

ModuleInstance *cgen_module_field_receiver(Generator *g, ModuleInstance *field,
                                               ModuleInstance *receiver, ModuleFieldKind kind, AstNode *site)
{
    const ModuleReferenceBinding *stored = cgen_reference_context_binding(cgen_module_place(g, receiver).context, field);
    ModuleReferenceBinding value = stored ? *stored : cgen_reference_binding(g, field);
    for (ModuleInstance *view = g->instances; view; view = view->next)
        if (view->field == field && view->receiver == receiver && view->field_kind == kind &&
            cgen_module_place(g, view).module == value.module && cgen_module_place(g, view).identity == value.identity && cgen_module_place(g, view).context == value.context) return view;
    ModuleInstance *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while preparing a module component receiver"); return NULL; }
    *view = (ModuleInstance){.module = value.module, .identity = value.identity, .context = value.context,
        .receiver = receiver, .field = field,
        .reference = field->reference, .field_kind = kind, .next = g->instances};
    g->instances = view;
    return view;
}

ModuleInstance *cgen_module_import_receiver(Generator *g, Routine *routine, AstNode *callee, Symbol *symbol)
{
    ModuleNamespace *self = cgen_module_self_namespace(g, symbol);
    if (self) {
        ModuleInstance *environment = cgen_call_environment(g, routine, callee);
        return environment ? module_environment_receiver(g, environment, self, callee) :
            module_self_receiver(g, self, callee);
    }
    ModuleInstance *field = cgen_module_instance(g, symbol);
    if (!field) return NULL;
    ModuleInstance *environment = cgen_call_environment(g, routine, callee);
    if (cgen_environment_has_module(g, environment, field))
        return cgen_module_field_receiver(g, field, environment, MODULE_CAPTURE_ENV, callee);
    if (callee->kind == AST_SELECT && field->parent && !cgen_fixed_entry(g, field->parent)) {
        ModuleInstance *parent = cgen_module_receiver(g, callee->as.select.base);
        parent = module_environment_receiver(g, parent, field->parent, callee);
        return parent ? cgen_module_field_receiver(g, field, parent, MODULE_CHILD, callee) : NULL;
    }
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .span = callee->span};
    return cgen_module_receiver(g, &name);
}

bool cgen_module_saves_receiver(ModuleNamespace *module, ModuleNamespace *required)
{
    if (module == required) return true;
    for (ReceiverCapture *c = module->receivers; c; c = c->next)
        if (c->module == required) return true;
    return false;
}

static Symbol *module_selected_symbol(Generator *g, AstNode *node, ModuleInstance *receiver)
{
    Symbol *source = node->symbol;
    if (!source || node->kind != AST_SELECT || !node->as.select.base) return source;
    ModuleNamespace *module = receiver ? cgen_module_place(g, receiver).module :
        semantic_expression_type(g->context, node->as.select.base).denotes_type ?
        cgen_module_namespace(g, semantic_component_shape(g->context, node->as.select.base)) : NULL;
    if (!module) return source;
    if (source->type_formal) {
        AstNode *argument = cgen_module_type_argument(module->type, source->type_formal);
        Symbol *symbol = argument ? cgen_module_argument_symbol(argument) : NULL;
        if (symbol) return symbol;
    }
    Symbol *symbol = (Symbol *)scope_find_local(module->type->scope, source->name, source->length);
    return symbol && cgen_module_original_symbol(symbol) == cgen_module_original_symbol(source) ? symbol : source;
}

/* A frozen definition constant is already bound in its projected namespace.
 * Resolving its value must not evaluate the expression naming that namespace. */
CallBinding *cgen_module_constant_binding(Generator *g, AstNode *node)
{
    if (!node || node->kind != AST_SELECT || !node->symbol || node->symbol->kind != SYMBOL_CONSTANT) return NULL;
    ModuleNamespace *module = cgen_module_receiver_namespace(g, node->as.select.base);
    Symbol *symbol = module ? (Symbol *)scope_find_local(module->type->scope,
        node->symbol->name, node->symbol->length) : NULL;
    if (!symbol || cgen_module_original_symbol(symbol) != cgen_module_original_symbol(node->symbol)) return NULL;
    CallBinding *bound = cgen_call_binding(g, symbol);
    if (bound) return bound;
    CallBinding *projected = NULL;
    for (CallBinding *candidate = g->call_bindings; candidate; candidate = candidate->next)
        if (candidate->module && candidate->symbol &&
            cgen_module_original_symbol(candidate->symbol) == cgen_module_original_symbol(symbol)) {
            if (projected && projected->module != candidate->module) return NULL;
            projected = candidate;
        }
    return projected;
}

Symbol *cgen_module_selected_symbol(Generator *g, AstNode *node)
{
    CallBinding *constant = cgen_module_constant_binding(g, node);
    if (constant) return constant->symbol;
    ModuleInstance *receiver = node->kind == AST_SELECT && node->symbol && node->as.select.base ?
        cgen_module_receiver(g, node->as.select.base) : NULL;
    return module_selected_symbol(g, node, receiver);
}


AstNode *cgen_module_expression_node(Generator *g, AstNode *node)
{
    Symbol *symbol = cgen_module_selected_symbol(g, node);
    if (symbol == node->symbol) return node;
    AstNode *result = malloc(sizeof(*result));
    if (!result) { cgen_error(g, node, "out of memory while resolving a specialized module component"); return node; }
    char *field = malloc(node->as.select.length + 1);
    if (!field) { free(result); cgen_error(g, node, "out of memory while copying a specialized component name"); return node; }
    memcpy(field, node->as.select.field, node->as.select.length + 1);
    *result = *node;
    result->as.select.field = field;
    result->symbol = symbol;
    result->constant_state = result->constant_class_state = result->expression_type_state = 0;
    result->next_allocated = g->context->ast.nodes;
    g->context->ast.nodes = result;
    return result;
}

ModuleInstance *cgen_module_self_view(Generator *g, ModuleNamespace *module,
                                        ModuleReferenceContext *context, AstNode *site)
{
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->self && cgen_module_place(g, i).module == module && cgen_module_place(g, i).context == context) return i;
    ModuleInstance *self = calloc(1, sizeof(*self));
    if (!self) { cgen_error(g, site, "out of memory while preparing a module self receiver"); return NULL; }
    *self = (ModuleInstance){.self = true, .module = module, .context = context, .next = g->instances};
    g->instances = self;
    return self;
}

static ModuleInstance *module_self_receiver(Generator *g, ModuleNamespace *module, AstNode *site)
{
    ModuleInstance *environments[] = {g->definition.environment, g->definition.owner};
    for (size_t i = 0; i < sizeof environments / sizeof *environments; i++)
        if (environments[i] && cgen_module_saves_receiver(cgen_module_place(g, environments[i]).module, module))
            return module_environment_receiver(g, environments[i], module, site);
    for (TypeContext *c = g->type_context; c; c = c->parent)
        if (cgen_module_saves_receiver(cgen_module_place(g, c->instance).module, module))
            return module_environment_receiver(g, c->instance, module, site);
    if (cgen_fixed_entry(g, module)) return g->entry_instance;
    if (!receiver_available(g, module)) { cgen_error(g, site, "module self reference requires its defining instance"); return NULL; }
    ModuleReferenceContext *context = g->current_variant ? g->current_variant->receiver_context : NULL;
    while (context && context->module != module) context = context->parent;
    return cgen_module_self_view(g, module, context, site);
}

static ModuleInstance *record_module_receiver(Generator *g, AstNode *node)
{
    for (ModuleInstance *instance = g->instances; instance; instance = instance->next)
        if (!instance->result && cgen_module_result_matches(g, instance, node)) return instance;
    AggregateStorage *record = cgen_aggregate_value(g, node->as.select.base);
    if (!record) return NULL;
    RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &record->layout), node);
    RecordField *field = layout ? cgen_record_field_named(layout, node->as.select.field) : NULL;
    if (!field || !field->native || field->array) return NULL;
    size_t address = cgen_record_field_view(g, record, field, node);
    ModuleArrayElementView *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, node, "out of memory while selecting a native record component"); return NULL; }
    view->symbol = *field->component->name->symbol;
    view->symbol.name = "native record component";
    view->name = (AstNode){.kind = AST_NAME, .symbol = &view->symbol, .scope = node->scope, .span = node->span};
    view->instance = (ModuleInstance){.symbol = &view->symbol, .module = field->native,
        .declared_module = field->native, .reference = true, .owner = g->current,
        .value_array = cgen_aggregate_root(record), .profile_array = record, .result_site = node, .result_epoch = g->result_epoch,
        .result_environment = g->definition.environment, .result_owner = g->definition.owner,
        .id = ++g->serial, .next = g->instances};
    g->instances = &view->instance;
    fprintf(g->out, "EucModule_%zu *euc_m_%zu = euc_field_%zu.data; (void)euc_m_%zu;\n",
        field->native->id, view->instance.id, address, view->instance.id);
    cgen_module_component_hook(g, &view->instance, address, (ValuePlace){0});
    view->instance.context = cgen_prepare_reference_context(g, &view->instance, node->span);
    return g->failed ? NULL : &view->instance;
}

static ModuleInstance *module_receiver_step(Generator *g, AstNode *node,
    ModuleInstance *base, bool prepared)
{
    ModuleInstance *captured = cgen_collection_captured_module(g, node);
    if (captured || g->failed) return captured;
    if (node->kind == AST_APPLY && node->as.apply.callee->symbol &&
        node->as.apply.callee->symbol->kind == SYMBOL_CONVERTER &&
        cgen_module_type_value(cgen_prototype_value_type(g, node))) {
        for (ModuleInstance *value = g->instances; value; value = value->next)
            if (cgen_module_result_matches(g, value, node)) return value;
        return cgen_module_by_id(g, cgen_expression(g, node));
    }
    if (cgen_collection_access_node(g, node)) {
        AstNode *shape = semantic_component_shape(g->context, node);
        ModuleNamespace *module = shape && shape->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, shape) : NULL;
        if (module) {
            for (ModuleInstance *view = g->instances; view; view = view->next)
                if (!view->result && cgen_module_result_matches(g, view, node)) return view;
            size_t value = cgen_collection_object_view(g, node);
            ModuleInstance *view = calloc(1, sizeof(*view));
            if (!view) { cgen_error(g, node, "out of memory while selecting a collection module object"); return NULL; }
            *view = (ModuleInstance){.module = module, .declared_module = module, .owner = g->current,
                .reference = true, .id = ++g->serial, .result_site = node, .result_epoch = g->result_epoch,
                .result_environment = g->definition.environment, .result_owner = g->definition.owner, .next = g->instances};
            g->instances = view;
            fprintf(g->out, "EucModule_%zu *euc_m_%zu = euc_field_%zu.data; (void)euc_m_%zu;\n",
                module->id, view->id, value, view->id);
            cgen_module_component_hook(g, view, value, (ValuePlace){0});
            view->context = cgen_prepare_reference_context(g, view, node->span);
            return view;
        }
    }
    CallBinding *bound = cgen_call_binding(g, node->symbol);
    if (bound && bound->module) return bound->module;
    if (node->kind == AST_SELECT && record_model_actual(node->symbol) &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_ARRAY &&
        cgen_module_type_value(cgen_prototype_value_type(g, node))) {
        TypeValue *argument = NULL;
        size_t descriptor = cgen_array_argument_descriptor(g, node, &argument);
        return !descriptor || g->failed ? NULL : cgen_type_value_module_view(g, argument, descriptor);
    }
    if (node->kind == AST_SELECT &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD) {
        AstNode *shape = semantic_component_shape(g->context, node);
        if (!shape || shape->kind != AST_MODULE_TYPE) return NULL;
        if (record_model_actual(node->symbol) && cgen_module_type_value(cgen_prototype_value_type(g, node))) {
            AggregateStorage *base = cgen_aggregate_value(g, node->as.select.base);
            if (!base) return NULL;
            RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &base->layout), node);
            size_t position;
            if (!layout || !cgen_record_argument_position(layout, node->symbol->declaration->as.declaration.names->symbol, &position)) {
                cgen_error(g, node, "cannot locate the module prototype argument"); return NULL;
            }
            AggregateStorage header = cgen_aggregate_runtime_view(g, base, node);
            size_t id = ++g->serial;
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_prototype_view(euc_type_%zu, (size_t)%zu, ",
                id, header.record_type, position);
            cgen_location(g, node->span); fputs(");\n", g->out);
            return cgen_module_argument_view(g, cgen_prototype_value_type(g, node), node, id);
        }
        return record_module_receiver(g, node);
    }
    if (node->kind == AST_APPLY && semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY &&
        semantic_expression_type(g->context, node).kind == TYPE_OTHER) return cgen_indexed_module(g, node);
    AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
    Routine *called = callee->symbol && callee->symbol->kind == SYMBOL_FUNCTION ?
        cgen_routine(g, prepared && callee == node ? module_selected_symbol(g, callee, base) : cgen_module_selected_symbol(g, callee)) : NULL;
    if (called && called->module_result) {
        for (ModuleInstance *i = g->instances; i; i = i->next)
            if (cgen_module_result_matches(g, i, node)) return i;
        return cgen_module_by_id(g, cgen_expression(g, node));
    }
    for (CallBinding *b = g->call_bindings; b; b = b->next)
        if (b->symbol == node->symbol && b->module) return b->module;
    Symbol *symbol = prepared ? module_selected_symbol(g, node, base) : cgen_module_selected_symbol(g, node);
    ModuleNamespace *self = cgen_module_self_namespace(g, symbol);
    if (self) {
        if (node->kind == AST_SELECT) return (prepared ? base : cgen_module_receiver(g, node->as.select.base));
        return module_self_receiver(g, self, node);
    }
    ModuleInstance *field = cgen_module_instance(g, symbol);
    if (!field) return NULL;
    if (node->kind == AST_NAME) {
        if (g->definition.environment && !startup_environment(g, g->definition.environment))
            for (ModuleCapture *c = cgen_module_place(g, g->definition.environment).module->environment_modules; c; c = c->next)
                if (c->instance == field)
                    return cgen_module_field_receiver(g, field, g->definition.environment, MODULE_CAPTURE_ENV, node);
        if (field->parent && g->definition.owner &&
            cgen_module_saves_receiver(cgen_module_place(g, g->definition.owner).module, field->parent)) {
            ModuleInstance *parent = module_environment_receiver(g, g->definition.owner, field->parent, node);
            return parent ? cgen_module_field_receiver(g, field, parent, MODULE_CHILD, node) : NULL;
        }
        for (TypeContext *c = g->type_context; c; c = c->parent) {
            for (ModuleCapture *saved = cgen_module_place(g, c->instance).module->type_captures; saved; saved = saved->next)
                if (saved->instance == field || (field->symbol && saved->instance->symbol &&
                    cgen_module_original_symbol(saved->instance->symbol) == cgen_module_original_symbol(field->symbol)))
                    return cgen_module_field_receiver(g, saved->instance, c->instance, MODULE_TYPE_ENV, node);
            if (field->parent && cgen_module_saves_receiver(cgen_module_place(g, c->instance).module, field->parent)) {
                ModuleInstance *parent = module_environment_receiver(g, c->instance, field->parent, node);
                return parent ? cgen_module_field_receiver(g, field, parent, MODULE_CHILD, node) : NULL;
            }
        }
        if (!field->parent) return field;
        if (receiver_available(g, field->parent)) return field;
        if (g->type_site) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, g->type_site->span,
                "module type selection requires an instance of defining module '%s'",
                field->parent->declaration->as.declaration.names->as.text.data);
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, node->span,
                "receiver is referenced by this type definition");
            g->failed = true;
        } else cgen_error(g, node, "module component requires its containing instance");
        return NULL;
    }
    if (!field->parent) {
        if (node->kind == AST_SELECT && field->symbol->kind == SYMBOL_CONSTANT &&
            !semantic_expression_type(g->context, node->as.select.base).denotes_type) {
            ModuleInstance *owner = (prepared ? base : cgen_module_receiver(g, node->as.select.base));
            if (cgen_environment_has_module(g, owner, field))
                return cgen_module_field_receiver(g, field, owner, MODULE_CAPTURE_ENV, node);
        }
        return field;
    }
    if (node->kind != AST_SELECT) return NULL;
    ModuleInstance *receiver = (prepared ? base : cgen_module_receiver(g, node->as.select.base));
    if (!receiver) {
        if (!g->failed) cgen_error(g, node, "module component requires its containing instance");
        return NULL;
    }
    return cgen_module_field_receiver(g, field, receiver, MODULE_CHILD, node);
}

ModuleInstance *cgen_module_receiver(Generator *g, AstNode *node)
{
    if (!node) return NULL;
    CallBinding *constant = cgen_module_constant_binding(g, node);
    if (constant && constant->module) return constant->module;
    AstNodes path = {0};
    NodeChain chain = {0};
    while (node->kind == AST_SELECT && !g->failed) {
        AstNode *base = node->as.select.base;
        AstNode *shape = semantic_expression_type(g->context, base).kind == TYPE_OTHER ?
            semantic_component_shape(g->context, base) : NULL;
        if (!shape || shape->kind != AST_MODULE_TYPE) break;
        if (!node_chain_visit(&chain, node)) {
            cgen_error(g, node, "cyclic module receiver path"); break;
        }
        cgen_push_node(g, &path, node);
        node = base;
    }
    ModuleInstance *receiver = g->failed ? NULL : module_receiver_step(g, node, NULL, false);
    while (path.count && !g->failed)
        receiver = module_receiver_step(g, path.items[--path.count], receiver, true);
    ast_nodes_dispose(&path);
    return receiver;
}

static void module_instance_required(Generator *g, Routine *routine, AstNode *callee)
{
    if (g->failed) return;
    AstNode use = *callee;
    if (callee->kind == AST_SELECT && callee->as.select.field_span.file_name)
        use.span = callee->as.select.field_span;
    cgen_error_report(g, &use, cgen_module_instance_report_section(g, callee, REPORT_MODULE_IMPORTING),
        "module state requires a module instance");
    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, routine->symbol->span,
        "routine '%s' requires an instance of its declaring module", routine->symbol->name);
}

void cgen_module_call_receiver(Generator *g, Routine *r, AstNode *callee,
    ModuleInstance *receiver)
{
    if (cgen_routine_copied_import(g, r, callee)) { fputs("NULL", g->out); return; }
    if (callee->kind == AST_SELECT &&
        semantic_expression_type(g->context, callee->as.select.base).denotes_type &&
        cgen_module_component_qualifier(g, callee->as.select.base) && (r->needs_receiver || r->invariant_module)) {
        module_instance_required(g, r, callee);
        fputs("NULL", g->out); return;
    }
    /* Value receivers were resolved before the C call expression began.
     * Resolving a stored prototype argument again can emit declarations. */
    ModuleInstance *instance = NULL;
    if (callee->kind == AST_SELECT) {
        if (!semantic_expression_type(g->context, callee->as.select.base).denotes_type)
            instance = receiver;
        if (!instance) instance = cgen_module_receiver(g, callee->as.select.base);
    }
    if (callee->kind == AST_SELECT && !instance &&
        !semantic_expression_type(g->context, callee->as.select.base).denotes_type) {
        cgen_error(g, callee->as.select.base, "C generation requires a directly named module receiver");
        fputs("NULL", g->out); return;
    }
    if (!instance && g->definition.owner && cgen_module_saves_receiver(cgen_module_place(g, g->definition.owner).module, r->module))
        instance = module_environment_receiver(g, g->definition.owner, r->module, callee);
    if (instance) cgen_module_pointer(g, instance);
    else if (cgen_fixed_entry(g, r->module) ||
        (callee->kind != AST_SELECT && receiver_available(g, r->module)))
        fprintf(g->out, "euc_self_%zu", r->module->id);
    else {
        if (r->needs_receiver || r->invariant_module) module_instance_required(g, r, callee);
        fputs("NULL", g->out);
    }
}

/* Imported fields belong to the environment saved in the called instance,
 * which can differ from the caller's own lexical environment. */
static ModuleInstance *module_environment_receiver(Generator *g, ModuleInstance *instance,
                                                    ModuleNamespace *module, AstNode *site)
{
    /* Frame aliases expose the same slots; keep the actual receiver context. */
    if (!instance || cgen_module_frame_equal(cgen_module_place(g, instance).module, module)) return instance;
    if (cgen_fixed_entry(g, module)) return g->entry_instance;
    ReceiverCapture *capture = cgen_module_place(g, instance).module->receivers;
    while (capture && capture->module != module) capture = capture->next;
    if (!capture) { cgen_error(g, site, "module receiver does not provide the imported instance"); return NULL; }
    ModuleReferenceContext *context = cgen_module_place(g, instance).context;
    while (context && context->module != module) context = context->parent;
    for (ModuleInstance *view = g->instances; view; view = view->next)
        if (view->receiver == instance && !view->field && cgen_module_place(g, view).module == module && cgen_module_place(g, view).context == context) return view;
    ModuleInstance *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while selecting an imported module instance"); return NULL; }
    *view = (ModuleInstance){.module = module, .context = context, .receiver = instance, .next = g->instances};
    g->instances = view;
    return view;
}

/* Resolve both manifest actuals and stored snapshots through the same
 * projected formal association. */
static AstNode *module_formal_argument_direct(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    if (!module || !symbol) return NULL;
    /* Outer inputs belong to the applied qualifier, not its lexical
     * template. A returned module already retains those projected slots. */
    NodeChain scopes = {0};
    for (ModuleNamespace *scope = module; node_chain_visit(&scopes, scope);
         scope = scope->qualifier_namespace ? scope->qualifier_namespace :
             cgen_enclosing_module(g, scope->type->scope->parent)) {
        AstNode *argument = symbol->type_formal ? cgen_module_type_argument(scope->type, symbol->type_formal) : NULL;
        if (argument) return argument;
        /* A projected formal can retain its original routine argument as an
         * alias dependency. Resolve that dependency through the same opaque
         * owner's saved argument, never through the departed activation. */
        AstNode *mapped = NULL;
        Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(scope));
        for (ModuleNamespace *source = g->modules; source; source = source->next) {
            if (cgen_module_original_symbol(cgen_module_definition_symbol(source)) != origin) continue;
            for (AstNode *a = source->type->type_arguments; a; a = a->next) {
                AstNode *value = a->as.declaration.value;
                if (!value || value->kind != AST_NAME || !value->symbol) continue;
                bool direct = cgen_storage_symbol(value->symbol) == cgen_storage_symbol(symbol);
                Symbol *formal = value->symbol->type_formal ? value->symbol->type_formal : value->symbol;
                Symbol *expected = symbol->type_formal ? symbol->type_formal : symbol;
                bool forwarded = cgen_module_original_symbol(formal) == cgen_module_original_symbol(expected);
                if (!direct && !forwarded) continue;
                AstNode *actual = cgen_module_type_argument(scope->type, a->as.declaration.names->symbol);
                if (mapped && actual && mapped != actual) return NULL;
                if (actual) mapped = actual;
            }
        }
        if (mapped) return mapped;
    }
    return NULL;
}

/* Projection can pass a stored owner input through several prototype formals.
 * Follow formal substitutions without reevaluating their old recipes or
 * reinterpreting an ordinary lexical constant as an owner's actual input. */
static AstNode *module_formal_argument(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, symbol)) {
        AstNode *argument = module_formal_argument_direct(g, module, symbol);
        if (argument) return argument;
        AstNode *declaration = symbol->declaration;
        if (!symbol->type_formal || !declaration || declaration->kind != AST_CONST_DECL) break;
        AstNode *value = declaration->as.declaration.value;
        if (!value || value->kind != AST_NAME || value->symbol == symbol ||
            !value->symbol || !value->symbol->type_formal) break;
        symbol = value->symbol;
    }
    return NULL;
}

/* Projected formals read the snapshot in either selected receiver layer. */
Variable *cgen_module_formal_variable(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    if (!module || !symbol) return NULL;
    if (cgen_environment_capture(module, symbol)) return cgen_variable(g, symbol);
    Symbol *origin = cgen_module_original_symbol(symbol);
    if (symbol->kind == SYMBOL_CONSTANT && !symbol->type_formal && origin->scope && origin->scope->kind == SCOPE_MODULE) {
        /* Named definition constants share an owner. Application snapshots
         * remain local to their particular activation. */
        Variable *mapped = NULL;
        for (Capture *c = module->environment; c; c = c->next)
            if (cgen_module_original_symbol(c->symbol) == cgen_module_original_symbol(symbol)) {
                Variable *actual = cgen_variable(g, c->symbol);
                if (mapped && actual && mapped != actual) return NULL;
                if (actual) mapped = actual;
            }
        if (mapped) return mapped;
    }
    AstNode *argument = module_formal_argument(g, module, symbol);
    if (argument) return cgen_variable(g, cgen_module_argument_symbol(argument));
    /* A projected body can retain a substituted routine input directly,
     * without an application argument list of its own. Use its unique
     * captured snapshot rather than the departed routine's parameter. */
    Variable *mapped = NULL;
    for (Capture *c = module->environment; c; c = c->next) {
        AstNode *d = c->symbol->declaration;
        AstNode *value = d && d->kind == AST_CONST_DECL && c->symbol->type_formal ? d->as.declaration.value : NULL;
        if (!value || value->kind != AST_NAME || cgen_storage_symbol(value->symbol) != cgen_storage_symbol(symbol)) continue;
        Variable *actual = cgen_variable(g, c->symbol);
        if (mapped && actual && mapped != actual) return NULL;
        if (actual) mapped = actual;
    }
    return mapped;
}

AstNode *cgen_definition_constant(Generator *g, Symbol *symbol)
{
    ModuleInstance *owners[] = {g->definition.environment, g->definition.owner};
    for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
        ModuleInstance *owner = owners[i];
        if (!owner) continue;
        if (cgen_environment_capture(cgen_module_place(g, owner).module, symbol)) return NULL;
        AstNode *argument = module_formal_argument(g, cgen_module_place(g, owner).module, symbol);
        if (!argument) continue;
        AstNode *value = argument->as.declaration.value;
        ConstantValue constant = constant_evaluate(value, &g->context->diagnostics);
        return constant.kind != CONSTANT_UNKNOWN && constant.kind != CONSTANT_ERROR ? value : NULL;
    }
    return NULL;
}

Variable *cgen_definition_variable(Generator *g, Symbol *symbol)
{
    ModuleInstance *owners[] = {g->definition.environment, g->definition.owner};
    for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
        ModuleInstance *owner = owners[i];
        Variable *actual = cgen_module_formal_variable(g, owner ? cgen_module_place(g, owner).module : NULL, symbol);
        if (actual && cgen_environment_capture(cgen_module_place(g, owner).module, actual->symbol)) return actual;
    }
    Variable *value = cgen_variable(g, symbol);
    if (value && !value->global && !value->module &&
        value->owner != g->current && g->current && g->current->module) {
        for (Capture *capture = g->current->captures; capture; capture = capture->next)
            if (cgen_variable(g, capture->symbol) == value) return value;
        Variable *actual = cgen_module_formal_variable(g, g->current->module, symbol);
        if (actual) return actual;
    }
    if (value && value->argument_snapshot && !value->initialized && value->owner == g->current)
        return NULL;
    return value;
}

static Variable *module_scalar_view(Generator *g, Variable *v, ModuleInstance *instance, AstNode *site)
{
    Variable *view = malloc(sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while preparing a module field"); return NULL; }
    *view = *v; view->symbol = NULL; view->receiver = instance; view->site = site; view->write_hook = 0;
    if (v->runtime_value) {
        view->runtime_value = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = ", view->runtime_value);
        cgen_module_field(g, view, "bound_value");
        fprintf(g->out, ";\n(void)euc_field_%zu;\n", view->runtime_value);
    }
    if (v->reference) { view->array = NULL; view->index_known = false; }
    view->next = g->variables; g->variables = view;
    return view;
}

Variable *cgen_selected_variable(Generator *g, AstNode *node)
{
    Symbol *symbol = cgen_module_selected_symbol(g, node);
    Variable *v = cgen_definition_variable(g, symbol);
    bool routine_capture = false;
    for (Capture *capture = g->current ? g->current->captures : NULL; capture; capture = capture->next)
        if (cgen_variable(g, capture->symbol) == v) routine_capture = true;
    if (v && !routine_capture && v->symbol != symbol && !v->module && node->kind == AST_NAME &&
        !g->definition.environment && g->current && g->current->module &&
        cgen_environment_capture(g->current->module, v->symbol)) {
        ModuleInstance *self = cgen_module_self_view(g, g->current->module, NULL, node);
        if (!self) return NULL;
        Variable *view = module_scalar_view(g, v, self, node);
        if (!view) return NULL;
        view->module = g->current->module;
        view->reference = view->readonly = view->environment = true;
        return view;
    }
    if (!v && node->kind == AST_SELECT) {
        ModuleInstance *receiver = cgen_module_receiver(g, node->as.select.base);
        ModuleNamespace *module = receiver ? cgen_module_place(g, receiver).module : NULL;
        Variable *saved = cgen_module_formal_variable(g, module, symbol);
        /* A formal receiver already stores its inputs even when the local
         * definition snapshot has not been elaborated in this activation. */
        if (saved && cgen_environment_capture(module, saved->symbol)) v = saved;
    }
    /* A frozen input installed in this activation already is the selected
     * value. Its lexical origin must not turn it into a module frame slot. */
    if (v && !v->module && node->kind == AST_NAME && v->argument_snapshot && v->initialized && v->owner == g->current)
        return v;
    if (v && !v->module && (node->kind == AST_SELECT || g->definition.environment)) {
        ModuleInstance *instance = node->kind == AST_SELECT ? cgen_call_environment(g, NULL, node) : g->definition.environment;
        if (node->kind == AST_NAME && (!instance || !cgen_environment_capture(cgen_module_place(g, instance).module, v->symbol)) &&
            g->definition.owner && cgen_environment_capture(cgen_module_place(g, g->definition.owner).module, v->symbol))
            instance = g->definition.owner;
        Variable *actual = instance ? cgen_module_formal_variable(g, cgen_module_place(g, instance).module, symbol) : NULL;
        if (actual && cgen_environment_capture(cgen_module_place(g, instance).module, actual->symbol)) v = actual;
        if (instance && !startup_environment(g, instance) && cgen_environment_capture(cgen_module_place(g, instance).module, v->symbol)) {
            Variable *view = malloc(sizeof(*view));
            if (!view) { cgen_error(g, node, "out of memory while selecting a module definition value"); return NULL; }
            *view = *v;
            view->symbol = NULL; view->module = cgen_module_place(g, instance).module; view->receiver = instance;
            view->reference = view->readonly = view->environment = true;
            view->write_hook = 0;
            view->next = g->variables; g->variables = view;
            return view;
        }
    }
    if (!v || !v->module || v->receiver) return v;
    ModuleInstance *instance = node->kind == AST_SELECT ?
        cgen_module_receiver(g, node->as.select.base) : NULL;
    if (!instance && node->kind == AST_NAME && g->definition.owner &&
        cgen_module_saves_receiver(cgen_module_place(g, g->definition.owner).module, v->module))
        instance = g->definition.owner;
    if (instance) instance = module_environment_receiver(g, instance, v->module, node);
    if (g->failed) return NULL;
    if (instance && instance == g->entry_instance && cgen_fixed_entry(g, v->module)) return v;
    if (!instance) {
        if (!cgen_fixed_entry(g, v->module) &&
            (!receiver_available(g, v->module) || node->kind == AST_SELECT)) {
            cgen_error_report(g, node, cgen_module_instance_report_section(g, node, REPORT_FIELD_DESIGNATORS),
                "module state requires a module instance");
            return NULL;
        }
        return v;
    }
    Variable *view = module_scalar_view(g, v, instance, node);
    if (view) view->write_hook = module_write_hook(g, node, v->module, instance);
    return view;
}

static void module_slot(Generator *g, ModuleInstance *instance, const char *name, size_t id)
{
    cgen_module_pointer(g, instance);
    fprintf(g->out, "->%s_%zu", name, id);
}

static void module_value_slot(Generator *g, ModuleInstance *instance, bool retained,
                              const char *field, const char *capture, size_t id)
{
    if (retained) cgen_capture_argument(g, g->out, instance, capture, id);
    else module_slot(g, instance, field, id);
}

AggregateStorage *cgen_module_aggregate_value(Generator *g, AstNode *node, AggregateStorage *field)
{
    if (!field->module && node->kind == AST_NAME && field->argument_snapshot && field->initialized && field->owner == g->current)
        return field;
    Symbol *symbol = cgen_module_selected_symbol(g, node);
    if (symbol != node->symbol) {
        AggregateStorage *selected = cgen_aggregate_storage(g, symbol);
        if (selected) field = selected;
    }
    bool retained = !field->module;
    ModuleInstance *instance = retained ? cgen_call_environment(g, NULL, node) : node->kind == AST_SELECT ?
        cgen_module_receiver(g, node->as.select.base) : NULL;
    Capture *capture = instance && retained ? cgen_environment_capture(cgen_module_place(g, instance).module, field->symbol) : NULL;
    if (retained && !capture && node->kind == AST_NAME && g->definition.owner) {
        capture = cgen_environment_capture(cgen_module_place(g, g->definition.owner).module, field->symbol);
        if (capture) instance = g->definition.owner;
    }
    /* A specialized value parameter retains the corresponding projected
     * constant, rather than the aggregate in its declared namespace. */
    if (retained && !capture) {
        ModuleInstance *owners[] = {instance, g->definition.owner};
        for (size_t i = 0; i < sizeof owners / sizeof *owners && !capture; i++)
            for (Capture *c = owners[i] ? cgen_module_place(g, owners[i]).module->environment : NULL; c; c = c->next)
                if (c->place.kind == VALUE_AGGREGATE &&
                    cgen_module_original_symbol(c->symbol) == cgen_module_original_symbol(field->symbol)) {
                    capture = c; instance = owners[i]; field = c->place.storage.aggregate;
                    break;
                }
    }
    if (retained && (!capture || startup_environment(g, instance))) return field;
    if (!instance && !retained && node->kind == AST_NAME && g->definition.owner &&
        cgen_module_saves_receiver(cgen_module_place(g, g->definition.owner).module, field->module)) instance = g->definition.owner;
    if (instance && !retained) instance = module_environment_receiver(g, instance, field->module, node);
    if (g->failed) return NULL;
    if (instance && instance == g->entry_instance && !retained && cgen_fixed_entry(g, field->module)) return field;
    if (!instance) {
        if (!cgen_fixed_entry(g, field->module) &&
            (!receiver_available(g, field->module) || node->kind == AST_SELECT)) {
            cgen_error_report(g, node, cgen_module_instance_report_section(g, node, REPORT_FIELD_DESIGNATORS),
                "module state requires a module instance"); return NULL;
        }
        return field;
    }
    return module_aggregate_view(g, node, field, instance, capture);
}

static AggregateStorage *module_aggregate_view(Generator *g, AstNode *node, AggregateStorage *field,
                                               ModuleInstance *instance, Capture *capture)
{
    bool retained = !field->module;
    if (retained && capture && capture->place.kind == VALUE_AGGREGATE)
        field = capture->place.storage.aggregate;
    AggregateStorage *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, node, "out of memory while preparing a structured module field"); return NULL; }
    *view = (AggregateStorage){.layout = cgen_copy_array_layout(g, field->layout),
        .types = cgen_copy_type_values(g, field->types), .id = ++g->serial, .owner = g->current,
        .reference = true, .binding = true, .view = true, .offset_known = true,
        .literal = retained && field->literal, .value_parameter = retained && field->value_parameter,
        .value_owner = retained ? NULL : instance,
        .readonly = field->readonly, .next = g->aggregates};
    g->aggregates = view;
    const ModuleReferenceBinding *binding = cgen_reference_context_array(cgen_module_place(g, instance).context, field);
    if (binding) {
        cgen_set_array_element(view, binding->element);
        view->layout.record_context = binding->record_context;
    }
    if (!retained) view->write_hook = module_write_hook(g, node, field->module, instance);
    if (field->runtime_value && !retained) {
        view->runtime_value = view->id;
        fprintf(g->out, "EucRecordValue euc_field_%zu = ", view->id);
        module_slot(g, instance, "bound_value", field->id);
        fprintf(g->out, ";\nunsigned char *euc_a_%zu = euc_field_%zu.data;\nbool *euc_ai_%zu = euc_field_%zu.flags",
            view->id, view->id, view->id, view->id);
    } else {
        fprintf(g->out, "%s%s *euc_a_%zu = ", view->readonly ? "const " : "",
            cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), view->id);
        module_value_slot(g, instance, retained, "data", "euc_a", field->id);
        fprintf(g->out, ";\n%sbool *euc_ai_%zu = ", view->readonly ? "const " : "", view->id);
        if (retained && !capture->place.has_flags) fputs("NULL", g->out);
        else module_value_slot(g, instance, retained, "flags", "euc_ai", field->id);
    }
    fprintf(g->out, ";\n(void)euc_a_%zu; (void)euc_ai_%zu;\n", view->id, view->id);
    if (retained) {
        view->memory_owner = view->id;
        fprintf(g->out, "EucMemoryScope *euc_owner_%zu = ", view->id);
        cgen_capture_argument(g, g->out, instance, "euc_owner", field->id);
        fprintf(g->out, ";\n(void)euc_owner_%zu;\n", view->id);
    }
    for (ArrayLayout *a = &view->layout, *b = &field->layout; a; a = a->child, b = b->child)
        if (a->dynamic) {
            fprintf(g->out, "EucArrayDimension euc_shape_%zu = ", a->runtime_id);
            module_value_slot(g, instance, retained, "shape", "euc_shape", b->runtime_id);
            fprintf(g->out, ";\n(void)euc_shape_%zu;\n", a->runtime_id);
        }
    for (TypeValue *a = view->types, *b = field->types; a; a = a->next, b = b->next) {
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, a), a->id);
        module_value_slot(g, instance, retained, "parameter", "euc_t", b->id);
        fprintf(g->out, ";\n(void)euc_t_%zu;\n", a->id);
    }
    if (field->record_type) {
        view->record_type = view->id;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = ", view->id);
        if (view->runtime_value) fprintf(g->out, "euc_field_%zu.type", view->runtime_value);
        else module_value_slot(g, instance, retained, "type", "euc_type", field->record_type);
        fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->id);
    }
    if (field->payload_type) {
        view->payload_type = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = ", view->payload_type);
        module_value_slot(g, instance, retained, "type", "euc_type", field->payload_type);
        fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->payload_type);
    }
    return view;
}

static void module_external_aggregate_metadata(Generator *g, ModuleInstance *instance,
    AggregateStorage *field, size_t id, ArrayLayout *bounds, TypeValue *types)
{
    if (field->record_type && !field->runtime_value) {
        module_slot(g, instance, "type", field->record_type);
        fprintf(g->out, " = euc_external_type_%zu", id);
        if (bounds) for (ArrayLayout *d = bounds; d; d = d->child) fputs("->element", g->out);
        fputs(";\n", g->out);
    }
    if (field->payload_type) {
        module_slot(g, instance, "type", field->payload_type); fprintf(g->out, " = euc_external_type_%zu", id);
        if (bounds) for (ArrayLayout *d = bounds; d; d = d->child) fputs("->element", g->out);
        fputs(";\n", g->out);
    }
    for (ArrayLayout *a = &field->layout, *b = bounds; a && b; a = a->child, b = b->child)
        if (a->dynamic) {
            module_slot(g, instance, "shape", a->runtime_id); fprintf(g->out, " = euc_shape_%zu;\n", b->runtime_id);
        }
    for (TypeValue *a = field->types, *b = types; a && b; a = a->next, b = b->next) {
        module_slot(g, instance, "parameter", a->id); fprintf(g->out, " = euc_t_%zu;\n", b->id);
    }
}

/* Allocate an aggregate's storage and metadata without running defaults. */
AggregateStorage *cgen_module_external_aggregate(Generator *g,
    ModuleInstance *instance, AstNode *name, size_t descriptor,
    ArrayLayout *bounds, TypeValue *types, AstNode *site)
{
    AggregateStorage *field = cgen_declared_aggregate(g, name->symbol);
    if (!field || field->module != cgen_module_place(g, instance).module) {
        cgen_error(g, site, "cannot locate external aggregate field storage"); return NULL;
    }
    size_t id = ++g->serial;
    bool allocated = field->runtime_value || field->binding || field->layout.dynamic || cgen_dynamic_record(g, field);
    if (allocated || field->record_type || field->payload_type) {
        fprintf(g->out, "const EucRecordType *euc_external_type_%zu = euc_record_type_capture(&", id);
        cgen_module_pointer(g, instance); fprintf(g->out, "->memory, &euc_rt_%zu, ", descriptor);
        cgen_location(g, site->span); fputs(");\n", g->out);
    }
    if (allocated) {
        fprintf(g->out, "EucRecordValue euc_external_storage_%zu = euc_record_external_allocate(&", id);
        cgen_module_pointer(g, instance); fprintf(g->out, "->memory, euc_external_type_%zu, ", id);
        cgen_location(g, site->span); fputs(");\n", g->out);
        if (field->runtime_value) {
            module_slot(g, instance, "bound_value", field->id); fprintf(g->out, " = euc_external_storage_%zu;\n", id);
        } else {
            module_slot(g, instance, "data", field->id);
            fprintf(g->out, " = (%s *)euc_external_storage_%zu.data;\n",
                cgen_native_ctype(g, cgen_array_element_type(g, &field->layout), field->layout.is_unsigned), id);
            module_slot(g, instance, "flags", field->id); fprintf(g->out, " = euc_external_storage_%zu.flags;\n", id);
        }
    } else {
        fputs("memset(", g->out); module_slot(g, instance, "data", field->id);
        fputs(", 0, sizeof ", g->out); module_slot(g, instance, "data", field->id); fputs(");\n", g->out);
        fputs("memset(", g->out); module_slot(g, instance, "flags", field->id);
        fputs(", 0, sizeof ", g->out); module_slot(g, instance, "flags", field->id); fputs(");\n", g->out);
    }
    module_external_aggregate_metadata(g, instance, field, id, bounds, types);
    return module_aggregate_view(g, site, field, instance, NULL);
}

/* Restore a borrowed aggregate view without allocating or initializing its
 * payload. The converter has already checked its concrete runtime type. */
void cgen_module_external_aggregate_binding(Generator *g, ModuleInstance *instance,
    AstNode *name, size_t value, ArrayLayout *bounds, TypeValue *types, AstNode *site)
{
    AggregateStorage *field = cgen_declared_aggregate(g, name->symbol);
    if (!field || !field->binding || field->module != cgen_module_place(g, instance).module) {
        cgen_error(g, site, "cannot locate external aggregate binding storage"); return;
    }
    if (field->runtime_value || field->record_type || field->payload_type) {
        cgen_ensure_memory_scope(g);
        fprintf(g->out, "euc_bound_%zu = euc_record_binding_capture(&euc_memory_%zu, euc_bound_%zu, ",
            value, g->cleanup->id, value);
        cgen_location(g, site->span); fputs(");\n", g->out);
    }
    if (field->runtime_value) {
        module_slot(g, instance, "bound_value", field->id); fprintf(g->out, " = euc_bound_%zu;\n", value);
    } else {
        module_slot(g, instance, "data", field->id);
        fprintf(g->out, " = (%s *)euc_bound_%zu.data;\n",
            cgen_native_ctype(g, cgen_array_element_type(g, &field->layout), field->layout.is_unsigned), value);
        module_slot(g, instance, "flags", field->id); fprintf(g->out, " = euc_bound_%zu.flags;\n", value);
    }
    size_t id = ++g->serial;
    if (field->record_type || field->payload_type)
        fprintf(g->out, "const EucRecordType *euc_external_type_%zu = euc_bound_%zu.type;\n", id, value);
    module_external_aggregate_metadata(g, instance, field, id, bounds, types);
}

/* Distinct frames with exclusively owned components have disjoint payloads,
 * including their dynamic arrays and records. One receiver comparison suffices. */
static bool module_arrays_here(Generator *g, ModuleNamespace *module, void *data)
{
    (void)data;
    for (Capture *c = module->environment; c; c = c->next)
        if (c->place.kind == VALUE_AGGREGATE && cgen_array_module_namespace(g, cgen_array_element_type(g, &c->place.storage.aggregate->layout))) return true;
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == module && (cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)) ||
            cgen_aggregate_has_native_components(g, a))) return true;
    return false;
}

static bool module_borrows_here(Generator *g, ModuleNamespace *module, void *data)
{
    (void)data;
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == module && v->symbol && v->reference) return true;
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == module && a->symbol && a->binding) return true;
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == module && (i->reference)) return true;
    return false;
}

/* Separate frames can still be related through a collection they contain.
 * Native component arrays likewise require their existing part traversal. */
static bool module_collection_parts_here(Generator *g, ModuleNamespace *module, void *data)
{
    (void)data;
    if (module_arrays_here(g, module, NULL)) return true;
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == module && v->symbol && v->type.kind == TYPE_COLLECTION) return true;
    return false;
}

static bool module_borrows_fields(Generator *g, ModuleNamespace *module)
{
    return cgen_module_tree_test(g, module, module_borrows_here, NULL);
}

static bool module_contains_arrays(Generator *g, ModuleNamespace *module)
{
    return cgen_module_tree_test(g, module, module_arrays_here, NULL);
}

static bool module_contains_collection_parts(Generator *g, ModuleNamespace *module)
{
    return cgen_module_tree_test(g, module, module_collection_parts_here, NULL);
}

/* Check receiver identity separately from payloads, including empty modules.
 * Visit each pair of component receivers and native fields only once. */
static void check_module_receivers(Generator *g, ModuleInstance *actual, ModuleInstance *other,
                                  AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message,
                                  const char *note, size_t depth)
{
    (void)depth;
    ModuleReceiverWalk walk = {.references = true};
    cgen_module_receivers_push(g, &walk, other, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_receivers_next(g, &walk, site)) != MODULE_FIELD_END) {
        if (event != MODULE_FIELD_ENTER) continue;
        ModuleReceiverFrame *frame = walk.top;
        ModuleInstance *other = frame->instance;
    if (cgen_module_place(g, actual).module == cgen_module_place(g, other).module) {
        int relation = cgen_module_overlap(actual, other);
        if (relation == OVERLAP_YES) {
            cgen_error_report(g, site, section, message);
            if (previous.file_name)
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, previous, "%s", note);
            break;
        }
        if (relation == OVERLAP_RUNTIME && cgen_checks_enabled(g, site)) {
            fputs("if (", g->out); cgen_module_pointer(g, actual); fputs(" == ", g->out);
            cgen_module_pointer(g, other); fputs(") euc_check_fail(", g->out);
            cgen_location(g, site->span); fputs(", ", g->out); cgen_quoted(g->out, message); fputs(");\n", g->out);
        }
        if (!module_borrows_fields(g, cgen_module_place(g, actual).module) &&
            !module_contains_collection_parts(g, cgen_module_place(g, actual).module)) frame->prune = true;
    }

    }
    cgen_module_receivers_dispose(&walk);
}

/* Compare one scalar/aggregate place with every physical part of a module. */
static void module_native_overlap(Generator *g, ModuleInstance *root, ValuePlace native,
    AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    ModuleReceiverWalk walk = {.references = true};
    cgen_module_receivers_push(g, &walk, root, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_receivers_next(g, &walk, site)) != MODULE_FIELD_END) {
        if (event != MODULE_FIELD_ENTER) continue;
        ModuleInstance *instance = walk.top->instance;
        ModuleNamespace *module = cgen_module_place(g, instance).module;
        for (Variable *v = g->variables; v && !g->failed; v = v->next)
            if (v->module == module && v->symbol) {
                Variable *view = module_scalar_view(g, v, instance, site);
                if (!view) break;
                cgen_check_value_overlap(g, cgen_native_place(g, view), native, site, previous, section, message, note);
            }
        for (AggregateStorage *a = g->aggregates; a && !g->failed; a = a->next)
            if (a->module == module && a->symbol) {
                AstNode selected = {.kind = AST_SELECT, .symbol = a->symbol, .span = site->span};
                AggregateStorage *view = module_aggregate_view(g, &selected, a, instance, NULL);
                if (!view) break;
                cgen_check_value_overlap(g, cgen_aggregate_place(g, view), native, site, previous, section, message, note);
            }
    }
    cgen_module_receivers_dispose(&walk);
}

static void check_module_overlap(Generator *g, ReferencePlace actual, ReferencePlace other,
    AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note, size_t depth)
{
    (void)depth;
    if (g->failed) return;
    if (!actual.module && !other.module) {
        cgen_check_value_overlap(g, actual.native, other.native, site, previous, section, message, note);
        return;
    }
    if (!actual.module) { ReferencePlace swap = actual; actual = other; other = swap; }
    if (!other.module) {
        module_native_overlap(g, actual.module, other.native, site, previous, section, message, note);
        return;
    }
    ModuleReceiverWalk walk = {.references = true};
    cgen_module_receivers_push(g, &walk, actual.module, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_receivers_next(g, &walk, site)) != MODULE_FIELD_END) {
        if (event != MODULE_FIELD_ENTER) continue;
        ModuleInstance *instance = walk.top->instance;
        check_module_receivers(g, instance, other.module, site, previous, section, message, note, 0);
        ModuleNamespace *module = cgen_module_place(g, instance).module;
        if (module == cgen_module_place(g, other.module).module &&
            !module_borrows_fields(g, module) && !module_contains_collection_parts(g, module)) {
            walk.top->prune = true; continue;
        }
        for (Variable *v = g->variables; v && !g->failed; v = v->next)
            if (v->module == module && v->symbol) {
                Variable *view = module_scalar_view(g, v, instance, site);
                if (!view) break;
                module_native_overlap(g, other.module, cgen_native_place(g, view), site, previous, section, message, note);
            }
        for (AggregateStorage *a = g->aggregates; a && !g->failed; a = a->next)
            if (a->module == module && a->symbol) {
                AstNode selected = {.kind = AST_SELECT, .symbol = a->symbol, .span = site->span};
                AggregateStorage *view = module_aggregate_view(g, &selected, a, instance, NULL);
                if (!view) break;
                module_native_overlap(g, other.module, cgen_aggregate_place(g, view), site, previous, section, message, note);
            }
    }
    cgen_module_receivers_dispose(&walk);
}

void cgen_check_reference_overlap(Generator *g, ReferencePlace actual, ReferencePlace other,
    AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    check_module_overlap(g, actual, other, site, previous, section, message, note, 0);
}

bool cgen_module_operation_visible(AstNode *syntax, Scope *use_scope, const char *operation)
{
    return semantic_type_operation_visible(syntax, use_scope, operation);
}

DiagnosticReportSection cgen_module_export_report_section(AstNode *syntax, Scope *use_scope)
{
    if (!syntax) return REPORT_NONE;
    Symbol *identity = semantic_type_identity(syntax, use_scope);
    return identity && identity->standard != STANDARD_NONE ? REPORT_NONE : REPORT_MODULE_EXPORTING;
}

DiagnosticReportSection cgen_module_instance_report_section(Generator *g, AstNode *node,
    DiagnosticReportSection section)
{
    if (!node || node->kind != AST_SELECT || !node->symbol || node->symbol->standard != STANDARD_NONE)
        return REPORT_NONE;
    if (section == REPORT_FIELD_DESIGNATORS && !semantic_symbol_is_variable(node->symbol))
        return REPORT_NONE;
    AstNode *base = node->as.select.base;
    ExpressionType type = semantic_expression_type(g->context, base);
    if (!type.denotes_type || type.kind == TYPE_UNKNOWN || type.kind == TYPE_ERROR || type.kind == TYPE_REAL)
        return REPORT_NONE;
    AstNode *shape = semantic_component_shape(g->context, base);
    if (!shape || shape->kind != AST_MODULE_TYPE ||
        cgen_module_export_report_section(base, node->scope) == REPORT_NONE) return REPORT_NONE;
    if (section == REPORT_MODULE_IMPORTING) {
        /* Receiver flags can also describe invariant or native context needs. */
        Scope *scope = node->symbol->declaration ? node->symbol->declaration->scope : NULL;
        for (ScopeImport *entry = scope ? scope->imports : NULL; entry; entry = entry->next)
            if (semantic_symbol_is_variable(entry->symbol) && entry->symbol->scope == scope->parent)
                return section;
        return REPORT_NONE;
    }
    return section;
}

DiagnosticReportSection cgen_module_identity_report_section(Symbol *left, Symbol *right)
{
    left = cgen_module_original_symbol(left);
    right = cgen_module_original_symbol(right);
    return left && right && left->kind == SYMBOL_TYPE && right->kind == SYMBOL_TYPE &&
        left->standard == STANDARD_NONE && right->standard == STANDARD_NONE ? REPORT_TYPE_COMPATIBILITY : REPORT_NONE;
}

/* Read a nonmanifest argument through its instance's saved environment.
 * Its original expression may belong to a constructor no longer active. */
static size_t module_argument_value(Generator *g, AstNode *argument, AstNode *instance)
{
    if (g->failed) return 0;
    Symbol *symbol = cgen_module_argument_symbol(argument);
    if (!cgen_variable(g, symbol) && !cgen_aggregate_storage(g, symbol) && !cgen_module_instance(g, symbol)) {
        if (constant_evaluate(argument->as.declaration.value, &g->context->diagnostics).kind == CONSTANT_UNKNOWN) {
            cgen_error(g, instance, "module value has no prepared prototype argument binding");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, argument->as.declaration.names->span,
                "required prototype argument is declared here");
            return 0;
        }
        return cgen_expression(g, argument->as.declaration.value);
    }
    ModuleInstance *value = cgen_module_receiver(g, instance);
    if (value && !cgen_environment_capture(cgen_module_place(g, value).module, symbol)) {
        Variable *actual = cgen_module_formal_variable(g, cgen_module_place(g, value).module, symbol);
        if (actual && cgen_environment_capture(cgen_module_place(g, value).module, actual->symbol)) symbol = actual->symbol;
        else if (value->type_environment && cgen_module_environment_supplies(g,
            cgen_module_place(g, value->type_environment).module, symbol)) {
            DefinitionContext saved = g->definition;
            g->definition = (DefinitionContext){value->type_environment, value->type_environment};
            AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = instance->scope, .span = instance->span};
            size_t result = cgen_expression(g, &name);
            g->definition = saved;
            return result;
        } else {
            cgen_error(g, instance, "module value has no prepared declaring type environment");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, argument->as.declaration.names->span,
                "required owner prototype argument is declared here");
            return 0;
        }
    }
    AstNode selected = {.kind = AST_SELECT, .symbol = symbol, .span = instance->span,
        .scope = instance->scope, .as.select = {.base = instance, .field = symbol->name, .length = symbol->length}};
    return cgen_expression(g, &selected);
}

/* Inferred alias roots come from the actual value, before checking recipes
 * that depend on them. These views borrow the live argument's storage. */
void cgen_bind_module_implicit_arguments(Generator *g, ModuleNamespace *expected,
    ModuleNamespace *provided, AstNode *actual)
{
    RecordEmission emission = cgen_record_emission_begin(g, false);
    for (AstNode *argument = expected->type->type_arguments; argument && !g->failed; argument = argument->next) {
        AstNode *marker = argument->as.declaration.value;
        if (marker->kind != AST_ACTUAL || strcmp(marker->as.text.data, "parameter")) continue;
        Symbol *formal = argument->as.declaration.names->symbol;
        AstNode *source = cgen_module_type_argument(provided->type, formal);
        /* Transparent aliases forward a marker through another formal.
         * Follow that direct association; never invert an expression. */
        for (AstNode *inner = expected->type->type_arguments; !source && inner; inner = inner->next)
            if (semantic_actual_marker(inner->as.declaration.value) == marker)
                source = cgen_module_type_argument(provided->type, inner->as.declaration.names->symbol);
        if (!source) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, actual->span,
                "cannot infer prototype parameter '%s' from this module type; use a matching prototype application", formal->name);
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, marker->span, "implicit parameter is requested here");
            g->failed = true; break;
        }
        Symbol *symbol = cgen_module_argument_symbol(source);
        AstNode selection = {.kind = AST_SELECT, .symbol = symbol, .span = actual->span, .scope = actual->scope,
            .as.select = {.base = actual, .field = symbol->name, .length = symbol->length}};
        TypeValue value = {.formal = formal, .proxy = cgen_module_argument_symbol(argument), .argument = marker,
            .type = cgen_prototype_value_type(g, argument->as.declaration.type)};
        if (cgen_structured_type_value(value.type)) {
            g->uses_record_runtime = true;
            value.id = ++g->serial;
            size_t constant = cgen_record_input_constant(g, &selection, &emission.types), view = ++g->serial;
            if (g->failed) break;
            fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_constant_%zu.type, "
                ".data = (void *)euc_constant_%zu.data, .initialized = true};\n", view, constant, constant);
            fprintf(g->out, "const EucRecordValue euc_t_%zu = euc_field_%zu;\n", value.id, view);
            if (cgen_module_type_value(value.type)) value.module = cgen_module_argument_view(g, value.type, actual, view);
            else value.aggregate = cgen_described_constant_view(g, value.type, actual, view);
        } else {
            value.id = module_argument_value(g, source, actual);
            value.is_unsigned = g->last_unsigned;
        }
        fprintf(g->out, "(void)euc_t_%zu;\n", value.id);
        if (!g->failed) cgen_bind_type_input(g, &value);
    }
    cgen_record_emission_end(g, &emission);
}

/* Anonymous record components retain their declaration identity and the
 * immutable values imported from the surrounding record definition. */
static bool record_module_definition(ModuleNamespace *module)
{
    Symbol *prototype = cgen_module_definition_symbol(module);
    return module->declaration == &module->anonymous_declaration && prototype &&
        (prototype->scope->kind == SCOPE_RECORD || prototype->scope->kind == SCOPE_VARIANT);
}

ModuleNamespace *cgen_module_identity_owner(Generator *g, Symbol *prototype)
{
    Scope *scope = prototype ? prototype->scope : NULL;
    return scope && scope->kind == SCOPE_MODULE ? cgen_module_namespace(g, scope->owner) : NULL;
}

/* A prototype's uninstantiated outer body may have no emitted namespace.
 * Its component frame retains the concrete declaring application instead. */
static ModuleNamespace *module_identity_context(Generator *g, Symbol *prototype,
    ModuleNamespace *module)
{
    ModuleNamespace *owner = cgen_module_identity_owner(g, prototype);
    if (owner || !prototype || !prototype->scope || prototype->scope->kind != SCOPE_MODULE) return owner;
    ModuleNamespace *declaring = module->definition_namespace;
    if (!declaring && module->type->scope && module->type->scope->parent)
        declaring = cgen_module_namespace(g, module->type->scope->parent->owner);
    AstNode *origin = declaring && declaring->type->type_template ? declaring->type->type_template :
        declaring ? declaring->type : NULL;
    return origin == prototype->scope->owner ? declaring : NULL;
}

Symbol *cgen_module_namespace_identifier(ModuleNamespace *module, Scope *use_scope)
{
    Symbol *symbol = module->application ? cgen_module_type_identifier(module->application, use_scope) : NULL;
    return cgen_module_context_identifier(module, symbol ? symbol : cgen_module_definition_symbol(module), use_scope);
}

static void module_identity_value(Generator *g, const ModuleTypeOperand *operand, DefinitionKey *key)
{
    ModuleInstance *instance = operand->value ? cgen_module_receiver(g, operand->value) : operand->environment;
    ModuleContract *contract = instance ? module_contract(cgen_module_place(g, instance).module, key->prototype) : NULL;
    if (instance && !operand->contracts_only && cgen_environment_capture(cgen_module_place(g, instance).module, key->value->symbol)) {
        cgen_module_pointer(g, instance);
        fprintf(g->out, "->definition_%zu", key->value->id);
    } else if (contract) {
        fputc('(', g->out); cgen_module_pointer(g, instance);
        fprintf(g->out, "->contract_%zu.valid ? ", contract->id); cgen_module_pointer(g, instance);
        fprintf(g->out, "->contract_%zu.bits : UINT64_C(0))", contract->id);
    } else if (operand->value) {
        cgen_error(g, operand->value, "C generation cannot retain this module's declaring type identity");
        fputs("UINT64_C(0)", g->out);
    } else {
        CallBinding *binding = cgen_call_binding(g, key->value->symbol);
        if (binding) fprintf(g->out, "euc_t_%zu", binding->value);
        else {
            bool captured = false;
            for (Capture *c = g->current ? g->current->captures : NULL; c; c = c->next)
                if (c->place.kind == VALUE_NATIVE && c->place.storage.scalar == key->value) captured = true;
            ModuleNamespace *module = g->current ? g->current->module : NULL;
            if (!captured && module && cgen_environment_capture(module, key->value->symbol))
                fprintf(g->out, "euc_self_%zu->definition_%zu", module->id, key->value->id);
            else cgen_variable_value(g, key->value);
        }
    }
}

/* Scalar profiles retain the same declaration key as module values. */
size_t cgen_module_definition_value(Generator *g, DefinitionKey *key,
    AstNode *receiver)
{
    ModuleTypeOperand operand = {.value = receiver};
    size_t id = ++g->serial;
    fprintf(g->out, "const uint64_t euc_t_%zu = ", id);
    module_identity_value(g, &operand, key);
    fputs(";\n", g->out);
    return id;
}

/* The callee's argument snapshots do not exist at a call site. Freeze their
 * recipes in dependency order, before evaluating the expected type's bounds.
 * Declaration markers finish after their dependencies; shared recipes bind once. */
void cgen_bind_type_argument_recipes(Generator *g, Routine *callee, AstNode *value)
{
    if (!callee) return;
    NodeStack pending = {0}, visited = {0};
    cgen_push_node(g, &pending, value);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        if (node->kind == AST_CONST_DECL) {
            Symbol *symbol = cgen_module_argument_symbol(node);
            size_t result = cgen_expression(g, node->as.declaration.value);
            CallBinding *binding = calloc(1, sizeof(*binding));
            if (!binding) { cgen_error(g, node, "out of memory while retaining a type argument"); break; }
            *binding = (CallBinding){.symbol = cgen_storage_symbol(symbol), .value = result,
                .is_unsigned = g->last_unsigned, .next = g->call_bindings};
            g->call_bindings = binding;
            continue;
        }
        Symbol *symbol = node->kind == AST_NAME ? cgen_storage_symbol(node->symbol) : NULL;
        AstNode *d = symbol ? symbol->declaration : NULL;
        if (d && d->kind == AST_CONST_DECL && d->argument_scope && cgen_storage_owner(g, symbol) == callee) {
            if (cgen_call_binding(g, symbol)) continue;
            if (constant_classify(d->as.declaration.value, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
            bool seen = false;
            for (size_t i = 0; i < visited.count; i++)
                if (visited.items[i] == d) { seen = true; break; }
            if (seen) continue;
            cgen_push_node(g, &visited, d);
            cgen_push_node(g, &pending, d);
            cgen_push_node(g, &pending, d->as.declaration.value);
        } else {
            cgen_push_node(g, &pending, node->next);
            cgen_push_children(g, &pending, node);
        }
    }
    ast_nodes_dispose(&pending);
    ast_nodes_dispose(&visited);
}

static size_t module_context_argument(Generator *g, const ModuleTypeOperand *operand,
                                      AstNode *argument, AstNode *site)
{
    if (operand->value) return module_argument_value(g, argument, operand->value);
    Symbol *symbol = cgen_module_argument_symbol(argument);
    Variable *saved = cgen_variable(g, symbol);
    AggregateStorage *array = cgen_aggregate_storage(g, symbol);
    ModuleInstance *module = cgen_module_instance(g, symbol);
    Routine *activation = saved ? saved->owner : array ? array->owner : module ? module->owner : NULL;
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = argument->scope, .span = site->span};
    AstNode *value = (saved || array || module) && (!operand->callee || activation != operand->callee) ? &name : argument->as.declaration.value;
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    g->definition = (DefinitionContext){operand->environment, operand->environment};
    cgen_bind_type_argument_recipes(g, operand->callee, value);
    size_t result = g->failed ? 0 : cgen_expression(g, value);
    g->definition = (DefinitionContext){environment, owner};
    return result;
}

/* An expected type application must satisfy its own preconditions even if
 * the actual value was constructed through a less restrictive alias. */
void cgen_module_argument_preconditions(Generator *g, ModuleNamespace *context, Symbol *prototype,
    const ModuleTypeOperand *operand, ModuleInstance *actual, AstNode *site)
{
    NodeStack types = {0};
    prototype = cgen_module_context_identifier(context, prototype, NULL);
    NodeChain chain = {0};
    while (context && node_chain_visit(&chain, prototype) && !g->failed) {
        AstNode *arguments = context->type->type_arguments;
        Routine *activation = cgen_storage_owner(g, arguments ? cgen_module_argument_symbol(arguments) : cgen_module_definition_symbol(context));
        if (activation == operand->callee) cgen_push_node(g, &types, context->type);
        context = cgen_module_identity_owner(g, prototype);
        prototype = context ? cgen_module_namespace_identifier(context, NULL) : NULL;
    }
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    g->definition = (DefinitionContext){operand->environment, actual && actual->type_owner ? actual->type_owner : operand->environment};
    if (actual && cgen_module_place(g, actual).module->owner_receiver.instance)
        g->definition.owner = cgen_module_field_receiver(g, cgen_module_place(g, actual).module->owner_receiver.instance,
            actual, MODULE_TYPE_ENV, site);
    while (types.count && !g->failed) {
        AstNode *type = types.items[--types.count];
        for (AstNode *pre = type->type_preconditions; pre && !g->failed; pre = pre->next) {
            ConstantValue fixed = constant_evaluate(pre->as.assertion.condition, &g->context->diagnostics);
            if (fixed.kind != CONSTANT_BOOLEAN) {
                if (!g->checks || !semantic_checking_enabled(pre->scope)) continue;
                cgen_bind_type_argument_recipes(g, operand->callee, pre->as.assertion.condition);
            }
            if (!g->failed) cgen_module_precondition(g, pre);
        }
    }
    g->definition = (DefinitionContext){environment, owner};
    ast_nodes_dispose(&types);
}

static ModuleContract *module_saved_contract(Generator *g, const ModuleTypeOperand *operand, AstNode *argument)
{
    ModuleInstance *value = operand->value ? cgen_module_receiver(g, operand->value) : operand->environment;
    ModuleContract *c = value ? module_contract(cgen_module_place(g, value).module, argument->as.declaration.names->symbol) : NULL;
    Symbol *symbol = cgen_module_argument_symbol(argument);
    if (!operand->value && operand->callee && cgen_storage_owner(g, symbol) == operand->callee) return NULL;
    /* A produced value owns a different activation's inputs, even when
     * recursion gives those inputs the same declaration symbols. */
    if (c && value && value->result_site) return c;
    /* Structured contracts own their type graph and borrow the retained
     * immutable input. Reading them avoids rebuilding a departed context. */
    if (operand->contracts_only || (c && cgen_structured_type_value(c->type))) return c;
    if ((!cgen_variable(g, symbol) && !cgen_aggregate_storage(g, symbol) && !cgen_module_instance(g, symbol)) ||
        (value && (cgen_module_environment_supplies(g, cgen_module_place(g, value).module, symbol) ||
         (value->type_environment && cgen_module_environment_supplies(g,
          cgen_module_place(g, value->type_environment).module, symbol))))) c = NULL;
    return c;
}

static size_t module_contract_argument(Generator *g, const ModuleTypeOperand *operand,
                                       AstNode *argument, AstNode *site)
{
    ModuleInstance *value = operand->value ? cgen_module_receiver(g, operand->value) : operand->environment;
    ModuleContract *c = module_saved_contract(g, operand, argument);
    size_t id = ++g->serial;
    ExpressionType type = cgen_prototype_value_type(g, argument->as.declaration.type);
    if (cgen_structured_type_value(type)) {
        if (c) {
            fputs("if (!", g->out); cgen_module_pointer(g, value);
            fprintf(g->out, "->contract_%zu.valid) euc_check_fail(", c->id); cgen_location(g, site->span);
            fputs(", \"module value has no saved declaring type context\");\n", g->out);
            fprintf(g->out, "const EucRecordConstant euc_contract_%zu = ", id);
            cgen_module_pointer(g, value); fprintf(g->out, "->contract_%zu.value;\n", c->id);
        } else {
            DefinitionContext saved = g->definition;
            g->definition = (DefinitionContext){operand->environment, operand->environment};
            Symbol *symbol = cgen_module_argument_symbol(argument);
            AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = argument->scope, .span = site->span};
            AstNode selection = {.kind = AST_SELECT, .symbol = symbol, .scope = site->scope, .span = site->span,
                .as.select = {.base = operand->value, .field = symbol->name, .length = symbol->length}};
            bool saved_input = (cgen_variable(g, symbol) || cgen_aggregate_storage(g, symbol) || cgen_module_instance(g, symbol)) &&
                (!operand->callee || cgen_storage_owner(g, symbol) != operand->callee);
            AstNode *actual = operand->value ? &selection : saved_input ? &name : argument->as.declaration.value;
            cgen_bind_type_argument_recipes(g, operand->callee, actual);
            RecordEmission emission = cgen_record_emission_begin(g, false);
            size_t constant = cgen_record_input_constant(g, actual, &emission.types);
            if (!g->failed) fprintf(g->out, "const EucRecordConstant euc_contract_%zu = euc_constant_%zu;\n", id, constant);
            cgen_record_emission_end(g, &emission); g->definition = saved;
        }
        return id;
    }
    if (type.kind == TYPE_SET) {
        if (c) {
            fputs("if (!", g->out); cgen_module_pointer(g, value);
            fprintf(g->out, "->contract_%zu.valid) euc_check_fail(", c->id); cgen_location(g, site->span);
            fputs(", \"module value has no saved declaring type context\");\n", g->out);
            fprintf(g->out, "const %s euc_contract_%zu = ", cgen_native_ctype(g, type, false), id);
            cgen_module_pointer(g, value); fprintf(g->out, "->contract_%zu.value;\n", c->id);
        } else {
            size_t native = module_context_argument(g, operand, argument, site);
            fprintf(g->out, "const %s euc_contract_%zu = euc_t_%zu;\n", cgen_native_ctype(g, type, false), id, native);
        }
        return id;
    }
    if (c) {
        fputs("if (!", g->out); cgen_module_pointer(g, value);
        fprintf(g->out, "->contract_%zu.valid) euc_check_fail(", c->id); cgen_location(g, site->span);
        fputs(", ", g->out); cgen_quoted(g->out, "module value has no saved declaring type context"); fputs(");\n", g->out);
        fprintf(g->out, "const EucTypeArgument euc_contract_%zu = ", id); cgen_module_pointer(g, value);
        fprintf(g->out, "->contract_%zu;\n", c->id);
    } else {
        size_t native = module_context_argument(g, operand, argument, site);
        fprintf(g->out, "const EucTypeArgument euc_contract_%zu = {(uint64_t)euc_t_%zu, ", id, native);
        if (g->last_unsigned || semantic_expression_type(g->context, argument->as.declaration.type).kind != TYPE_INTEGER)
            fputs("false", g->out);
        else fprintf(g->out, "euc_t_%zu < 0", native);
        fputs(", true};\n", g->out);
    }
    return id;
}

static bool record_module_value_context(Generator *g, const ModuleTypeOperand *left,
    const ModuleTypeOperand *right, AstNode *site)
{
    const ModuleTypeOperand *operands[] = {left, right};
    size_t constants[2] = {0};
    RecordEmission emission = cgen_record_emission_begin(g, false);
    DefinitionContext saved = g->definition;
    for (size_t i = 0; i < 2 && !g->failed; i++) {
        ModuleInstance *instance = operands[i]->value ? cgen_module_receiver(g, operands[i]->value) : operands[i]->environment;
        if (!instance || (!operands[i]->value && !instance->symbol)) {
            cgen_error(g, site, "anonymous module type comparison requires a saved value context"); break;
        }
        AstNode value = {.kind = AST_NAME, .symbol = instance->symbol, .scope = site->scope, .span = site->span};
        g->definition = (DefinitionContext){operands[i]->environment, operands[i]->environment};
        constants[i] = cgen_record_input_constant(g, operands[i]->value ? operands[i]->value : &value, &emission.types);
    }
    if (!g->failed) {
        fprintf(g->out, "euc_record_require_type_for(euc_constant_%zu.type, euc_constant_%zu.type, ", constants[0], constants[1]);
        cgen_quoted(g->out, "anonymous module"); fputs(", ", g->out);
        cgen_location(g, site->span); fputs(");\n", g->out);
    }
    g->definition = saved;
    cgen_record_emission_end(g, &emission);
    return !g->failed;
}

static bool module_identity_error(Generator *g, AstNode *site, Symbol *prototype,
    const char *message)
{
    cgen_error(g, site, message);
    if (prototype)
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, prototype->span,
            "defining module type '%s' is declared here", prototype->name);
    return false;
}

/* Compare each opaque identifier and its extended arguments, working outward
 * through the declaring module types. Read all saved values from the operands,
 * never from a receiver variable which may have been rebound in the meantime. */
static bool module_context_arguments(Generator *g, Symbol *prototype,
    const ModuleTypeOperand *left, const ModuleTypeOperand *right, AstNode *site,
    ModuleNamespace *a, ModuleNamespace *b, ValueTransferMode mode, size_t depth)
{
    AstNode *parameters = prototype->declaration->as.declaration.parameters;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            AstNode *aa = cgen_module_type_argument(a->type, name->symbol);
            AstNode *ba = cgen_module_type_argument(b->type, name->symbol);
            if (!aa || !ba) {
                cgen_error(g, site, "module value operation has no prepared prototype argument");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                    "required prototype parameter '%s' is declared here", name->as.text.data);
                return false;
            }
            /* A formal marker accepts the actual value's saved input. It is
             * not a recipe to evaluate before the callee activation exists. */
            AstNode *marker = ba->as.declaration.value;
            if ((mode == VALUE_ARGUMENT || mode == VALUE_MODULE_ARGUMENT) &&
                marker && marker->kind == AST_ACTUAL && !strcmp(marker->as.text.data, "parameter")) continue;
            ConstantValue ac = constant_evaluate(aa->as.declaration.value, &g->context->diagnostics);
            ConstantValue bc = constant_evaluate(ba->as.declaration.value, &g->context->diagnostics);
            ExpressionType argument_type = cgen_prototype_value_type(g, aa->as.declaration.type);
            if ((!cgen_structured_type_value(argument_type) && ac.kind != CONSTANT_UNKNOWN && bc.kind != CONSTANT_UNKNOWN) ||
                !cgen_checks_enabled(g, site)) continue;
            if (cgen_structured_type_value(argument_type)) {
                size_t av = module_contract_argument(g, left, aa, site);
                size_t bv = module_contract_argument(g, right, ba, site);
                if (g->failed) return false;
                fprintf(g->out, "if (!euc_record_constants_equal(&euc_contract_%zu, &euc_contract_%zu)) euc_check_fail(", av, bv);
            } else if (argument_type.kind == TYPE_SET) {
                SetLayout *set = cgen_set_layout(g, argument_type);
                size_t av = module_contract_argument(g, left, aa, site);
                size_t bv = module_contract_argument(g, right, ba, site);
                if (g->failed || !set) return false;
                fprintf(g->out, "if (!euc_set_equal(euc_contract_%zu.words, euc_contract_%zu.words, (size_t)%zu)) euc_check_fail(",
                    av, bv, set->domain.bits);
            } else if (module_saved_contract(g, left, aa) || module_saved_contract(g, right, ba)) {
                size_t av = module_contract_argument(g, left, aa, site);
                size_t bv = module_contract_argument(g, right, ba, site);
                if (g->failed) return false;
                fprintf(g->out, "if (!euc_type_argument_equal(euc_contract_%zu, euc_contract_%zu)) euc_check_fail(", av, bv);
            } else {
                size_t av = module_context_argument(g, left, aa, site);
                bool au = g->last_unsigned;
                size_t bv = module_context_argument(g, right, ba, site);
                if (g->failed) return false;
                if (av == bv) continue;
                if (argument_type.kind == TYPE_POINTER)
                    fprintf(g->out, "if (euc_t_%zu != euc_t_%zu) euc_check_fail(", av, bv);
                else fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) != 0) euc_check_fail(",
                    cgen_comparison(au, g->last_unsigned), av, bv);
            }
            cgen_location(g, site->span);
            fputs(", \"module prototype arguments do not match for parameter '\" ", g->out);
            cgen_quoted(g->out, name->as.text.data);
            if (depth) {
                fputs(" \"' of '\" ", g->out); cgen_quoted(g->out, prototype->name);
            }
            fputs(" \"'\");\n", g->out);
        }
    return true;
}

bool cgen_module_value_context(Generator *g, Symbol *prototype, Symbol *other,
                                    const ModuleTypeOperand *left, const ModuleTypeOperand *right, AstNode *site,
                                    ModuleNamespace *a, ModuleNamespace *b,
                                    ValueTransferMode mode, size_t depth)
{
    (void)depth;
    typedef struct ContextStep { ModuleNamespace *left, *right; Symbol *prototype; } ContextStep;
    ContextStep *steps = NULL;
    size_t count = 0, capacity = 0;
    bool ok = false;
    while (!g->failed) {
        for (size_t i = 0; i < count; i++) if (steps[i].left == a && steps[i].right == b) {
            cgen_error(g, site, "cyclic module declaring type context"); goto done;
        }
    prototype = cgen_module_context_identifier(a, prototype, site->scope);
    other = cgen_module_context_identifier(b, other, site->scope);
    if (!prototype || !other)
        { (void)module_identity_error(g, site, prototype ? prototype : other,
            "opaque module value operation has no prepared defining type"); goto done; }
    if (cgen_module_original_symbol(prototype) != cgen_module_original_symbol(other)) {
        cgen_error_report(g, site, cgen_module_identity_report_section(prototype, other),
            "module value operation requires the same opaque defining module type");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, prototype->span,
            "first defining module type '%s' is declared here", prototype->name);
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, other->span,
            "second defining module type '%s' is declared here", other->name);
        goto done;
    }
    if (cgen_module_manifest_arguments_differ(g, prototype, a->type, b->type)) {
        cgen_error_report(g, site, cgen_module_identity_report_section(prototype, other),
            mode == VALUE_ARGUMENT ? "module reference parameter requires matching prototype arguments" :
            mode == VALUE_MODULE_ARGUMENT ? "module value parameter requires matching prototype arguments" :
            mode == VALUE_ASSIGNMENT ? "module assignment requires matching prototype arguments" :
            mode == VALUE_CONSTANT ? "module constant requires matching prototype arguments" :
            "module comparison requires matching prototype arguments");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, prototype->span,
            "module prototype '%s' is declared here", prototype->name);
        goto done;
    }
    if (record_module_definition(a) && record_module_definition(b)) {
        if (cgen_checks_enabled(g, site) && !record_module_value_context(g, left, right, site)) goto done;
        break;
    }

        ContextStep *grown = worklist_reserve(steps, &capacity, count, 1, sizeof(*steps));
        if (!grown) { cgen_error(g, site, "out of memory while checking module type contexts"); goto done; }
        steps = grown; steps[count++] = (ContextStep){a, b, prototype};
        ModuleNamespace *owner_a = module_identity_context(g, prototype, a);
        ModuleNamespace *owner_b = module_identity_context(g, other, b);
        if (owner_a && owner_b) {
            a = owner_a; b = owner_b;
            prototype = cgen_module_namespace_identifier(a, site->scope);
            other = cgen_module_namespace_identifier(b, site->scope);
            continue;
        }

        Scope *scope_a = prototype->scope, *scope_b = other->scope;
        if (!scope_a || !scope_b)
            { (void)module_identity_error(g, site, !scope_a ? prototype : other,
                "opaque module defining type has no declaration scope"); goto done; }
        bool global_a = scope_a->kind == SCOPE_GLOBAL || scope_a->kind == SCOPE_UNIT;
        bool global_b = scope_b->kind == SCOPE_GLOBAL || scope_b->kind == SCOPE_UNIT;
        if (!global_a || !global_b) {
            DefinitionKey *ka = a->definition_key, *kb = b->definition_key;
            if (!ka || !kb || cgen_module_original_symbol(ka->prototype) != cgen_module_original_symbol(prototype) ||
                cgen_module_original_symbol(kb->prototype) != cgen_module_original_symbol(other))
                { (void)module_identity_error(g, site, prototype,
                    "opaque module value operation has no prepared declaration identity"); goto done; }
            if (cgen_checks_enabled(g, site)) {
                size_t identity = ++g->serial;
                fprintf(g->out, "const uint64_t euc_identity_left_%zu = ", identity);
                module_identity_value(g, left, ka); fputs(";\n", g->out);
                fprintf(g->out, "const uint64_t euc_identity_right_%zu = ", identity);
                module_identity_value(g, right, kb); fputs(";\n", g->out);
                fprintf(g->out, "if (!euc_identity_left_%zu || euc_identity_left_%zu != euc_identity_right_%zu) ",
                    identity, identity, identity);
                cgen_module_definition_failure(g, ka, site->span);
            }
        }


        break;
    }
    while (count && !g->failed) {
        ContextStep step = steps[--count];
        if (!module_context_arguments(g, step.prototype, left, right, site,
            step.left, step.right, mode, depth + count)) goto done;
    }
    ok = !g->failed;
done:
    free(steps);
    return ok;
}

static bool module_value_type(Generator *g, Symbol *prototype, Symbol *other,
                                    AstNode *left, AstNode *right, AstNode *site,
                                    ModuleNamespace *a, ModuleNamespace *b, bool assignment)
{
    AstNode *origin_a = a->type->type_template ? a->type->type_template : a->type;
    AstNode *origin_b = b->type->type_template ? b->type->type_template : b->type;
    if (origin_a != origin_b) {
        cgen_error(g, site, "C generation cannot resolve a common module value representation");
        return false;
    }
    ModuleTypeOperand av = {.value = left}, bv = {.value = right};
    return cgen_module_value_context(g, prototype, other, &av, &bv, site, a, b,
        assignment ? VALUE_ASSIGNMENT : VALUE_COMPARISON, 0);
}

static size_t module_equal_parts(Generator *g, AstNode *left, AstNode *right,
                                 AstNode *site, ModuleNamespace *module, ModuleNamespace *other, size_t depth);

static size_t module_equal_parts_body(Generator *g, AstNode *left, AstNode *right,
                                 AstNode *site, ModuleNamespace *module, ModuleNamespace *other, size_t depth)
{
    (void)depth;
    ModuleFieldWalk walk = {.bindings = true};
    size_t result = 0;
    cgen_module_fields_push(g, &walk, left, right, module, other, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        ModuleFieldFrame *frame = walk.top;
        if (event == MODULE_FIELD_ENTER) {
            frame->result = ++g->serial;
            fprintf(g->out, "bool euc_t_%zu = true;\n", frame->result);
            if (!frame->parent) result = frame->result;
            continue;
        }
        if (event == MODULE_FIELD_LEAVE) {
            if (frame->parent) fprintf(g->out, "euc_t_%zu = euc_t_%zu && euc_t_%zu;\n",
                frame->parent->result, frame->parent->result, frame->result);
            continue;
        }
        AstNode *left = frame->left_source, *right = frame->right_source;
        ModuleNamespace *module = frame->module, *other = frame->other;
        AstNode *d = frame->declaration;
        AstNode *item = frame->name;
        AstNode *name = d->kind == AST_BIND_DECL ? item->as.binding.name : item;
            AstNode a = {.kind = AST_SELECT, .symbol = name->symbol, .span = left->span, .scope = module->type->scope,
                .as.select = {.base = left, .field = name->as.text.data, .length = name->as.text.length}};
            AstNode b = a; b.span = right->span; b.as.select.base = right;
            b.scope = other->type->scope;
            b.symbol = (Symbol *)scope_find_local(other->type->scope, name->as.text.data, name->as.text.length);
            if (!b.symbol) { cgen_error(g, site, "module comparison cannot resolve corresponding component"); goto done; }
            AstNode comparison_node = {.kind = AST_BINARY, .span = site->span, .operator_span = site->operator_span,
                .scope = module->type->scope, .as.binary = {.left = &a, .right = &b, .op = AST_EQUAL}};
            ModuleInstance *child = cgen_module_instance(g, name->symbol);
            size_t equal;
            if (child) {
                ModuleInstance *other_child = cgen_module_instance(g, b.symbol);
                if (!other_child) { cgen_error(g, site, "module comparison requires corresponding module components"); goto done; }
                if (!g->private_operations && (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, &a), module->type->scope, "=") ||
                    !cgen_module_operation_visible(cgen_module_value_type_syntax(g, &b), other->type->scope, "="))) {
                    cgen_error_report(g, site, cgen_module_export_report_section(cgen_module_value_type_syntax(g, &a), a.scope),
                        "module component type does not export equality"); goto done;
                }
                cgen_module_fields_push(g, &walk, &a, &b, cgen_module_place(g, child).module,
                    cgen_module_place(g, other_child).module, site);
                continue;
            } else equal = cgen_expression(g, &comparison_node);

        if (g->failed) break;
        fprintf(g->out, "euc_t_%zu = euc_t_%zu && euc_t_%zu;\n", frame->result, frame->result, equal);
    }
done:
    cgen_module_fields_dispose(&walk);
    return g->failed ? 0 : result;
}

static size_t module_equal_parts(Generator *g, AstNode *left, AstNode *right,
                                 AstNode *site, ModuleNamespace *module, ModuleNamespace *other, size_t depth)
{
    AstNode *saved = g->operation_site;
    g->operation_site = site;
    size_t result = module_equal_parts_body(g, left, right, site, module, other, depth);
    g->operation_site = saved;
    return result;
}

size_t cgen_module_comparison(Generator *g, AstNode *node)
{
    AstNode *left = node->as.binary.left, *right = node->as.binary.right;
    ModuleInstance *a = cgen_module_receiver(g, left), *b = cgen_module_receiver(g, right);
    if (!a || !b) { if (!g->failed) cgen_error(g, node, "module comparison requires addressable module values"); return 0; }
    Symbol *at = cgen_module_instance_identifier(g, left, node->scope);
    Symbol *bt = cgen_module_instance_identifier(g, right, node->scope);
    if (!at || cgen_module_original_symbol(at) != cgen_module_original_symbol(bt)) {
        cgen_error_report(g, node, cgen_module_identity_report_section(at, bt),
            "module comparison requires the same opaque module type"); return 0;
    }
    if (!g->private_operations && (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, left), node->scope, "=") ||
        !cgen_module_operation_visible(cgen_module_value_type_syntax(g, right), node->scope, "="))) {
        cgen_error_report(g, node, cgen_module_export_report_section(cgen_module_value_type_syntax(g, left), node->scope),
            "module type does not export equality in this scope"); return 0;
    }
    if (!g->private_operations && cgen_contains_owned_values(g, cgen_module_place(g, a).module->type, OWNED_COLLECTION_STATE)) {
        cgen_error(g, node, "module type containing collection state has no value equality"); return 0;
    }
    if (!module_value_type(g, at, bt, left, right, node, cgen_module_place(g, a).module, cgen_module_place(g, b).module, false)) return 0;
    size_t equal = module_equal_parts(g, left, right, node, cgen_module_place(g, a).module, cgen_module_place(g, b).module, 0);
    if (g->failed || node->as.binary.op == AST_EQUAL) return equal;
    size_t result = ++g->serial;
    fprintf(g->out, "const bool euc_t_%zu = !euc_t_%zu;\n", result, equal);
    return result;
}

static void module_assignment_check(Generator *g, ModuleInstance *instance, SourceSpan site)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    if (!g->checks || !module->invariant.routine) return;
    ModuleNamespace *own = cgen_module_for_scope(g, g->current ? g->current->symbol->scope : g->entry_module->scope);
    fputs("if (", g->out); cgen_module_pointer(g, instance); fputs("->invariant_live", g->out);
    if (own == module) {
        fputs(" && (const void *)", g->out); cgen_module_pointer(g, instance);
        if ((g->current && g->current->module == own) || own->type == g->entry_module)
            fprintf(g->out, " != (const void *)euc_self_%zu", own->id);
        else fputs(" != NULL", g->out);
    }
    fputs(") ", g->out);
    module_invariant_call(g, module, instance, site, "after assignment");
}

/* Snapshot every source component before emitting any destination store.
 * Bindings introduce aliases, not additional storage to copy or rebind. */
static void module_copy_parts(Generator *g, AstNode *target, AstNode *source, AstNode *site,
                              ModuleNamespace *to, ModuleNamespace *from, FILE *stores, size_t transfer, size_t depth);

static void module_copy_parts_body(Generator *g, AstNode *target, AstNode *source, AstNode *site,
                              ModuleNamespace *to, ModuleNamespace *from, FILE *stores, size_t transfer, size_t depth)
{
    (void)depth;
    ModuleFieldWalk walk = {0};
    cgen_module_fields_push(g, &walk, target, source, to, from, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        if (event != MODULE_FIELD_ITEM) continue;
        ModuleFieldFrame *frame = walk.top;
        AstNode *target = frame->left_source, *source = frame->right_source;
        ModuleNamespace *to = frame->module, *from = frame->other;
        AstNode *name = frame->name;
            AstNode a = {.kind = AST_SELECT, .symbol = name->symbol, .span = target->span, .scope = to->type->scope,
                .as.select = {.base = target, .field = name->as.text.data, .length = name->as.text.length}};
            AstNode b = a; b.span = source->span; b.as.select.base = source; b.scope = from->type->scope;
            b.symbol = (Symbol *)scope_find_local(from->type->scope, name->as.text.data, name->as.text.length);
            if (!b.symbol) { cgen_error(g, site, "module assignment cannot resolve corresponding component"); goto done; }
            ModuleInstance *child = cgen_module_instance(g, name->symbol);
            if (child) {
                ModuleInstance *other = cgen_module_instance(g, b.symbol);
                if (!other) { cgen_error(g, site, "module assignment requires corresponding module components"); goto done; }
                if (!g->private_operations && (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, &a), to->type->scope, ":=") ||
                    !cgen_module_operation_visible(cgen_module_value_type_syntax(g, &b), from->type->scope, ":="))) {
                    cgen_error_report(g, site, cgen_module_export_report_section(cgen_module_value_type_syntax(g, &a), a.scope),
                        "module component type does not export assignment"); goto done;
                }
                cgen_module_fields_push(g, &walk, &a, &b, cgen_module_place(g, child).module, cgen_module_place(g, other).module, site);
                continue;
            }
            FILE *snapshots = g->out;
            ExpressionType type = semantic_expression_type(g->context, &a);
            if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
                AggregateStorage *destination = cgen_aggregate_value(g, &a), *value = cgen_aggregate_value(g, &b);
                if (!destination || !value || !cgen_array_compatible_mode(g, destination, value, &b, VALUE_ASSIGNMENT)) goto done;
                if (transfer && (cgen_aggregate_tracks_pointers(g, destination) || cgen_aggregate_tracks_pointers(g, value))) {
                    AggregateStorage av = cgen_aggregate_runtime_view(g, destination, &a);
                    AggregateStorage bv = cgen_aggregate_runtime_view(g, value, &b);
                    cgen_array_ready(g, value, &b);
                    cgen_reference_value_change(g, transfer, &bv, true, site->span);
                    cgen_reference_value_change(g, transfer, &av, false, site->span);
                }
                if (cgen_runtime_aggregate(g, destination) || cgen_runtime_aggregate(g, value)) {
                    AggregateStorage av = cgen_aggregate_runtime_view(g, destination, &a);
                    AggregateStorage bv = cgen_aggregate_runtime_view(g, value, &b);
                    cgen_array_ready(g, value, &b);
                    size_t id = ++g->serial;
                    fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n"
                        "EucRecordValue euc_copy_%zu = euc_record_value_allocate(&euc_memory_%zu, euc_type_%zu, ",
                        id, id, id, bv.record_type);
                    cgen_location(g, source->span); fputs(");\neuc_record_value_snapshot_checked(", g->out);
                    fprintf(g->out, "euc_copy_%zu, ", id); cgen_record_value_expression(g, &bv);
                    fputs(", ", g->out); cgen_value_read_location(g, site, source->span); fputs(");\n", g->out);
                    g->out = stores;
                    fputs(g->copy_policy ? "euc_record_copy_prepared(" : g->defer_module_checks ?
                        "euc_record_value_copy_mode_checked(" : "euc_record_value_copy_checked(", g->out);
                    cgen_record_value_expression(g, &av);
                    fprintf(g->out, ", euc_copy_%zu, %s", id, g->copy_policy || g->defer_module_checks ? "false, " : "");
                    if (g->copy_policy) { fputs(g->copy_policy, g->out); fputs(", ", g->out); cgen_location(g, source->span); }
                    else cgen_value_read_location(g, site, source->span);
                    fprintf(g->out, ");\neuc_memory_release(&euc_memory_%zu);\n", id);
                } else {
                    AggregateStorage snapshot = *value;
                    snapshot.reference = snapshot.readonly = false;
                    Argument argument = {.array = value, .passing = value->layout.dynamic ?
                        ARGUMENT_DYNAMIC_COPY : ARGUMENT_NATIVE_COPY};
                    cgen_emit_argument_snapshot(g, &snapshot, &argument, &b);
                    snapshot.id = argument.value; snapshot.value_parameter = snapshot.temporary = true;
                    snapshot.root = NULL; snapshot.field = NULL; snapshot.symbol = NULL; snapshot.module = NULL;
                    snapshot.view = snapshot.binding = false; snapshot.write_hook = 0;
                    fprintf(g->out, "%s *euc_a_%zu = euc_arg_%zu;\n(void)euc_a_%zu;\n",
                        cgen_native_ctype(g, cgen_array_element_type(g, &snapshot.layout), snapshot.layout.is_unsigned), snapshot.id, snapshot.id, snapshot.id);
                    g->out = stores;
                    cgen_value_copy(g, cgen_aggregate_place(g, destination), (ValueOperand){.place = cgen_aggregate_place(g, &snapshot), .site = site});
                    if (argument.memory_scope)
                        fprintf(g->out, "euc_memory_restore(&euc_memory_%zu, euc_checkpoint_%zu);\n",
                            argument.memory_scope, argument.value);
                }
            } else {
                Variable *destination = cgen_scalar_target(g, &a);
                if (!destination) { cgen_error(g, site, "module assignment requires a supported variable component"); goto done; }
                size_t value = cgen_expression(g, &b);
                if (cgen_wide(type)) value = cgen_convert(g, value, g->last_unsigned, destination->is_unsigned, &b);
                cgen_check_storage_range(g, destination, value, &b);
                if (transfer && cgen_tracked_pointer(g, destination->type)) {
                    fprintf(g->out, "euc_collection_reference_change(&euc_transfer_%zu, euc_t_%zu, true, ", transfer, value);
                    cgen_location(g, site->span); fputs(");\nif (", g->out); cgen_initialized_value(g, destination);
                    fprintf(g->out, ") euc_collection_reference_change(&euc_transfer_%zu, ", transfer);
                    cgen_variable_value(g, destination); fputs(", false, ", g->out);
                    cgen_location(g, site->span); fputs(");\n", g->out);
                }
                g->out = stores;
                cgen_value_copy(g, cgen_native_place(g, destination), (ValueOperand){.temporary = value});
            }
            g->out = snapshots;
    }
done:
    cgen_module_fields_dispose(&walk);
}

static void module_copy_parts(Generator *g, AstNode *target, AstNode *source, AstNode *site,
                              ModuleNamespace *to, ModuleNamespace *from, FILE *stores, size_t transfer, size_t depth)
{
    AstNode *saved = g->operation_site;
    g->operation_site = site;
    module_copy_parts_body(g, target, source, site, to, from, stores, transfer, depth);
    g->operation_site = saved;
}

static void module_reference_check(Generator *g, ModuleInstance *instance, size_t hook, SourceSpan site)
{
    if (!g->checks || !g->write_hooks) return;
    ModuleNamespace *own = cgen_module_for_scope(g, g->current ? g->current->symbol->scope : g->entry_module->scope);
    fputs("euc_invariant_check_except(", g->out); cgen_prepared_module_hook(g, instance, hook);
    fputs(", (EucInvariant){", g->out);
    if (own && own->invariant.routine) {
        fprintf(g->out, "euc_w_%zu, ", own->write_check);
        if ((g->current && g->current->module == own) || own->type == g->entry_module)
            fprintf(g->out, "euc_self_%zu", own->id);
        else fputs("NULL", g->out);
    } else fputs("0", g->out);
    fputs("}, ", g->out); cgen_location(g, site); fputs(");\n", g->out);
}

void cgen_module_call_owner_check(Generator *g, Routine *r, ModuleInstance *receiver, AstNode *site)
{
    if (!g->checks || !g->write_hooks || !receiver || !r->module ||
        r->symbol->kind != SYMBOL_PROCEDURE || !cgen_module_exports(r->module, r->symbol) ||
        !semantic_checking_enabled(site->scope) || cgen_routine_copied_import(g, r, site)) return;
    size_t hook = cgen_prepare_module_reference_hook(g, receiver, NULL, NULL);
    fputs("euc_invariant_check_filtered(", g->out); cgen_prepared_module_hook(g, receiver, hook);
    fputs(", (EucInvariant){0}, (EucInvariant){", g->out);
    if (r->invariant_module) {
        fprintf(g->out, "euc_w_%zu, (void *)", cgen_module_write_check(g, r->module, receiver));
        cgen_module_pointer(g, receiver);
    } else fputs("0", g->out);
    fputs("}, ", g->out); cgen_location(g, site->span);
    fputs(", \"on procedure exit\");\n", g->out);
}

/* Emit source snapshots now; the caller may defer stores and invariant checks
 * until every source in a grouped declaration has been read. */
static void module_assignment_plan(Generator *g, AstNode *node, FILE *actions, bool borrow_source)
{
    AstNode *target = node->as.assignment.target, *source = node->as.assignment.value;
    ModuleInstance *a = cgen_module_receiver(g, target), *b = cgen_module_receiver(g, source);
    if (!a || !b) { if (!g->failed) cgen_error(g, node, "module assignment requires addressable module values"); return; }
    Symbol *at = cgen_module_instance_identifier(g, target, node->scope);
    Symbol *bt = cgen_module_instance_identifier(g, source, node->scope);
    if (!at || cgen_module_original_symbol(at) != cgen_module_original_symbol(bt)) {
        cgen_error_report(g, node, cgen_module_identity_report_section(at, bt),
            "module assignment requires the same opaque module type"); return;
    }
    if (!g->private_operations && (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, target), node->scope, ":=") ||
        !cgen_module_operation_visible(cgen_module_value_type_syntax(g, source), node->scope, ":="))) {
        cgen_error_report(g, node, cgen_module_export_report_section(cgen_module_value_type_syntax(g, target), node->scope),
            "module type does not export assignment in this scope"); return;
    }
    if (!module_value_type(g, at, bt, target, source, node, cgen_module_place(g, a).module, cgen_module_place(g, b).module, true)) return;
    FILE *outer = g->out, *stores = tmpfile();
    if (!stores) { cgen_error(g, node, "cannot create temporary module assignment output"); return; }
    bool deferred = g->defer_module_checks, borrowed = g->borrowed_values;
    size_t transfer = g->module_transfer;
    bool own_transfer = !transfer && cgen_contains_tracked_pointers(g, target);
    if (own_transfer) {
        transfer = ++g->serial;
        g->uses_collection_runtime = true;
        cgen_reference_declaration(g, transfer);
    }
    g->defer_module_checks = true; g->borrowed_values = true;
    size_t saved_transfer = g->module_transfer;
    g->module_transfer = transfer;
    module_copy_parts(g, target, source, node, cgen_module_place(g, a).module, cgen_module_place(g, b).module, stores, transfer, 0);
    g->module_transfer = saved_transfer;
    g->defer_module_checks = deferred; g->borrowed_values = borrowed;
    if (transfer && !g->failed) {
        ModuleInstance *root = b;
        while (root->receiver) root = root->receiver;
        ValueCleanup *owned = !borrow_source ? cgen_owned_temporary(g, root->id) : NULL;
        if (!owned && !borrow_source && root->value_array) owned = cgen_owned_temporary(g, root->value_array->id);
        if (cgen_structured_temporary(owned)) cgen_consume_owned_temporary(g, owned, transfer, node->span);
        if (own_transfer) {
            fprintf(g->out, "euc_collection_reference_validate(&euc_transfer_%zu, ", transfer);
            cgen_location(g, node->span); fputs(");\n", g->out);
        }
    }
    g->out = actions;
    if (!g->failed) {
        cgen_copy_output(g, stores, actions, node);
        size_t guard = own_transfer ? cgen_reference_commit_guarded(g, transfer, node->span) : 0;
        if (!deferred && g->checks) {
            module_value_invariants(g, target, node, NULL, 0);
            size_t hook = g->write_hooks ? cgen_prepare_module_reference_hook(g, a, NULL, NULL) : 0;
            module_reference_check(g, a, hook, node->span);
        }
        cgen_reference_guard_end(g, guard, node->span);
    }
    g->out = outer;
    fclose(stores);
}

static ModuleArrayElementView *module_array_view(Generator *g, AggregateStorage *array,
    size_t index, AstNode *site, bool definition)
{
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
    ModuleArrayElementView *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while preparing a module array value operation"); return NULL; }
    view->instance = (ModuleInstance){.module = module, .declared_module = module, .reference = true, .profile_array = array,
        .definition_only = definition,
        .owner = g->current, .id = ++g->serial, .next = g->instances};
    view->symbol = (Symbol){.kind = SYMBOL_VARIABLE, .name = "module array element", .scope = site->scope,
        .span = site->span, .declaration = &view->declaration, .definition = &view->declaration};
    view->declaration = (AstNode){.kind = AST_VAR_DECL, .scope = site->scope, .span = site->span,
        .as.declaration = {.names = &view->name, .type = module->type}};
    view->name = (AstNode){.kind = AST_NAME, .scope = site->scope, .span = site->span, .symbol = &view->symbol,
        .expression_type = {.kind = TYPE_OTHER, .identity = module->type}, .expression_type_state = 2};
    view->instance.symbol = &view->symbol;
    g->instances = &view->instance;
    size_t type = 0;
    if (definition && (array->layout.dynamic || !array->layout.count)) {
        type = array->record_type;
        if (array->runtime_value) {
            AggregateStorage value = cgen_aggregate_runtime_view(g, array, site);
            type = cgen_aggregate_leaf_type(g, &value);
        }
    }
    fprintf(g->out, "EucModule_%zu *euc_m_%zu = ", module->id, view->instance.id);
    /* Frozen empty arrays have no payload frame. Their element descriptor
     * retains the completed definition, including prototype contracts. */
    if (type) {
        fputs("!(", g->out); cgen_array_count(g, &array->layout);
        fprintf(g->out, ") && euc_type_%zu->native_context ? (EucModule_%zu *)euc_type_%zu->native_context : ",
            type, module->id, type);
    }
    fprintf(g->out, "&((EucModule_%zu *)euc_a_%zu)[euc_module_copy_%zu];\n", module->id, array->id, index);
    fprintf(g->out, "(void)euc_m_%zu;\n", view->instance.id);
    if (g->write_hooks)
        fprintf(g->out, "EucInvariant euc_mh_%zu = {euc_invariant_binding_check, &euc_m_%zu->assignment_binding};\n(void)euc_mh_%zu;\n",
            view->instance.id, view->instance.id, view->instance.id);
    view->instance.context = cgen_prepare_reference_context(g, &view->instance, site->span);
    return g->failed ? NULL : view;
}

static ModuleArrayElementView *module_array_value_view(Generator *g, AggregateStorage *array,
    size_t index, AstNode *site)
{
    return module_array_view(g, array, index, site, false);
}

static ModuleArrayElementView *module_array_definition_view(Generator *g, AggregateStorage *array,
    size_t index, AstNode *site)
{
    return module_array_view(g, array, index, site, true);
}

/* Read the saved element definition even when no logical element exists.
 * Native arrays reserve a frame; frozen arrays retain its type descriptor. */
ModuleInstance *cgen_module_stored_type_source(Generator *g, AggregateStorage *array, AstNode *site)
{
    if (!array || !cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout))) return NULL;
    size_t index = ++g->serial;
    fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", index);
    ModuleArrayElementView *view = module_array_definition_view(g, array, index, site);
    return view ? &view->instance : NULL;
}

ModuleInstance *cgen_module_component_source(Generator *g, AstNode *syntax)
{
    AstNode *receiver = cgen_module_component_array(g, syntax);
    return receiver ? cgen_module_stored_type_source(g, cgen_aggregate_value(g, receiver), receiver) : NULL;
}

/* Prototype identity is independent of the native frame chosen for a call. */
void cgen_module_array_argument_type(Generator *g, ExprFrame *frame, AggregateStorage *source)
{
    ModuleNamespace *expected = cgen_array_module_namespace(g, frame->parameter->array->declared_element);
    ModuleNamespace *actual = cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout));
    CallBinding *saved = g->call_bindings;
    cgen_bind_call_actuals(g, frame);
    AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
    ModuleTypeOperand formal = {.environment = cgen_call_environment(g, frame->callee, callee), .callee = frame->callee};
    AstNode *syntax = frame->parameter->array->layout.module_syntax;
    ModuleInstance *selected = cgen_module_type_environment(g, syntax, formal.environment);
    if (selected && selected->owner == frame->callee) {
        AstNode *selection = cgen_module_type_selection(g, syntax);
        selected = selection && !cgen_module_receiver_requires_snapshot(g, selection->as.select.base) ?
            cgen_module_receiver(g, selection->as.select.base) : NULL;
    }
    if (selected) formal.environment = selected;
    Symbol *prototype = cgen_module_namespace_identifier(expected, frame->actual->scope);
    Symbol *provided = cgen_module_namespace_identifier(actual, frame->actual->scope);
    size_t index = ++g->serial;
    fprintf(g->out, "{\nconst size_t euc_module_copy_%zu = 0;\n", index);
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_type_source(g, frame->parameter->type_syntax, &type_view);
    if (type_source) {
        ModuleArrayElementView *type = module_array_definition_view(g, type_source, index, frame->actual);
        if (type) formal = (ModuleTypeOperand){.value = &type->name, .environment = &type->instance, .contracts_only = true};
    }
    ModuleArrayElementView *value = module_array_definition_view(g, source, index, frame->actual);
    if (value) {
        ModuleTypeOperand operand = {.value = &value->name, .contracts_only = true};
        cgen_module_value_context(g, provided, prototype, &operand, &formal, frame->actual, actual, expected,
            frame->parameter->array->reference ? VALUE_ARGUMENT : VALUE_MODULE_ARGUMENT, 0);
        if (!g->failed) cgen_module_argument_preconditions(g, expected, prototype, &formal, NULL, frame->actual);
    }
    fputs("}\n", g->out);
    cgen_restore_call_bindings(g, saved);
    if (g->failed) diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, frame->parameter->name->span,
        "module array parameter is declared here");
}

/* Immutable recipients can retain the source's native frame representation
 * after checking their independently declared type. No constructors run. */
void cgen_module_array_constant_type(Generator *g, ArrayLayout *layout, AggregateStorage *source,
    AggregateStorage *type_source, AstNode *site)
{
    ModuleNamespace *expected = cgen_array_module_namespace(g, cgen_array_element_type(g, layout));
    ModuleNamespace *actual = cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout));
    if (!actual) {
        ExpressionType element = cgen_array_element_type(g, &source->layout);
        Symbol *identity = cgen_module_type_identifier(layout->module_syntax, site->scope);
        DiagnosticReportSection section = element.kind == TYPE_OTHER ||
            cgen_module_identity_report_section(identity, identity) == REPORT_NONE ? REPORT_NONE :
            cgen_type_compatibility_report_section(g, cgen_array_element_type(g, layout), element);
        cgen_error_report(g, site, section, "module array constant requires module elements"); return;
    }
    if (!type_source) cgen_module_definition(g, expected->type, site);
    if (g->failed) return;
    ModuleTypeOperand formal = {.environment = cgen_module_type_environment(g, layout->module_syntax, NULL)};
    size_t index = ++g->serial;
    fprintf(g->out, "{\nconst size_t euc_module_copy_%zu = 0;\n", index);
    if (type_source) {
        ModuleArrayElementView *type = module_array_definition_view(g, type_source, index, site);
        if (!type) return;
        formal = (ModuleTypeOperand){.value = &type->name, .contracts_only = true};
    }
    ModuleArrayElementView *value = module_array_definition_view(g, source, index, site);
    if (value) {
        ModuleTypeOperand operand = {.value = &value->name, .contracts_only = true};
        cgen_module_value_context(g, cgen_module_namespace_identifier(actual, site->scope),
            cgen_module_namespace_identifier(expected, site->scope), &operand, &formal, site,
            actual, expected, VALUE_CONSTANT, 0);
    }
    fputs("}\n", g->out);
}

static void module_array_assignment_type(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site)
{
    size_t index = ++g->serial;
    fprintf(g->out, "{\nconst size_t euc_module_copy_%zu = 0;\n", index);
    ModuleArrayElementView *a = module_array_definition_view(g, target, index, site);
    ModuleArrayElementView *b = module_array_definition_view(g, source, index, site);
    if (a && b) {
        ModuleTypeOperand left = {.value = &a->name, .contracts_only = true};
        ModuleTypeOperand right = {.value = &b->name, .contracts_only = true};
        cgen_module_value_context(g, cgen_module_namespace_identifier(cgen_module_place(g, &a->instance).module, site->scope),
            cgen_module_namespace_identifier(cgen_module_place(g, &b->instance).module, site->scope), &left, &right, site,
            cgen_module_place(g, &a->instance).module, cgen_module_place(g, &b->instance).module, VALUE_ASSIGNMENT, 0);
    }
    fputs("}\n", g->out);
}

void cgen_module_array_copy(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site, bool borrowed)
{
    if (!site) site = target->symbol ? target->symbol->declaration : g->context->program;
    /* An initializer's module contract belongs to the declared destination;
     * bounds and payload operations retain their own expression locations. */
    AstNode *type_site = site;
    if (target->symbol && target->symbol->declaration &&
        target->symbol->declaration->kind == AST_VAR_DECL &&
        target->symbol->declaration->as.declaration.value == site)
        type_site = target->symbol->declaration;
    module_array_assignment_type(g, target, source, type_site);
    if (g->failed) return;
    bool deferred = g->defer_module_checks;
    g->defer_module_checks = true;
    /* Element copies contribute to one net transfer; no element invariant
     * observes a partially transferred array or an intermediate refCount. */
    size_t saved_transfer = g->module_transfer;
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &target->layout));
    if (cgen_contains_tracked_pointers(g, module->type)) cgen_begin_reference_transfer(g, &g->module_transfer);
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &target->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *a = module_array_value_view(g, target, index, site);
    ModuleArrayElementView *b = module_array_value_view(g, source, index, site);
    if (a && b) {
        AstNode assignment = {.kind = AST_ASSIGN, .scope = site->scope, .span = site->span,
            .as.assignment = {.target = &a->name, .value = &b->name}};
        module_assignment_plan(g, &assignment, g->out, true);
    }
    fputs("}\n", g->out);
    ModuleInstance *owner = cgen_aggregate_root(source)->value_owner;
    while (owner && owner->receiver) owner = owner->receiver;
    ValueCleanup *owned = owner && g->module_transfer && !g->borrowed_values && !borrowed ?
        cgen_owned_temporary(g, owner->id) : NULL;
    if (!owned && g->module_transfer && !g->borrowed_values && !borrowed)
        owned = cgen_owned_temporary(g, cgen_aggregate_root(source)->id);
    if (!owned && owner && owner->value_array && g->module_transfer && !g->borrowed_values && !borrowed)
        owned = cgen_owned_temporary(g, owner->value_array->id);
    if (cgen_structured_temporary(owned))
        cgen_consume_owned_temporary(g, owned, g->module_transfer, site->span);
    size_t guard = !saved_transfer ? cgen_reference_commit_guarded(g, g->module_transfer, site->span) : 0;
    g->module_transfer = saved_transfer;
    g->defer_module_checks = deferred;
    if (deferred || !g->checks || g->failed) {
        cgen_reference_guard_end(g, guard, site->span);
        return;
    }
    index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &target->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    a = module_array_value_view(g, target, index, site);
    if (a) {
        module_value_invariants(g, &a->name, site, NULL, 0);
        module_reference_check(g, &a->instance, 0, site->span);
    }
    fputs("}\n", g->out);
    cgen_reference_guard_end(g, guard, site->span);
}

size_t cgen_module_array_comparison(Generator *g, AggregateStorage *left, AggregateStorage *right, AstNode *site)
{
    size_t result = ++g->serial, index = ++g->serial;
    fprintf(g->out, "bool euc_t_%zu = true;\nfor (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", result, index, index);
    cgen_array_count(g, &left->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *a = module_array_value_view(g, left, index, site);
    ModuleArrayElementView *b = module_array_value_view(g, right, index, site);
    if (!a || !b) return 0;
    AstNode comparison = {.kind = AST_BINARY, .scope = site->scope, .span = site->span,
        .as.binary = {.left = &a->name, .right = &b->name, .op = AST_EQUAL}};
    size_t equal = cgen_module_comparison(g, &comparison);
    fprintf(g->out, "if (!euc_t_%zu) { euc_t_%zu = false; break; }\n}\n", equal, result);
    if (site->as.binary.op != AST_EQUAL) fprintf(g->out, "euc_t_%zu = !euc_t_%zu;\n", result, result);
    return result;
}

void cgen_module_assign(Generator *g, AstNode *node, bool borrow_source)
{
    /* Result frames and their dimensions share the lexical cleanup scope. */
    module_assignment_plan(g, node, g->out, borrow_source);
}

static void module_initialization(Generator *g, AstNode *node)
{
    FILE *actions = tmpfile();
    if (!actions) { cgen_error(g, node, "cannot create temporary module initialization output"); return; }
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        AstNode assignment = {.kind = AST_ASSIGN, .scope = node->scope, .span = node->span,
            .operator_span = node->operator_span,
            .as.assignment = {.target = name, .value = node->as.declaration.value}};
        module_assignment_plan(g, &assignment, actions, name->next != NULL);
    }
    if (!g->failed) cgen_copy_output(g, actions, g->out, node);
    fclose(actions);
}

/* Field aliases remain lvalues: dimensions, frozen parameters and descriptor
 * pointers are stored directly in the instance, including during construction. */
static void module_field_alias(Generator *g, ModuleNamespace *module,
                               const char *prefix, const char *slot, size_t id)
{
    fprintf(g->globals, "#define %s_%zu (euc_self_%zu->%s_%zu)\n", prefix, id, module->id, slot, id);
}

AggregateStorage *cgen_prepare_module_aggregate(Generator *g, ModuleNamespace *module,
                                                  AstNode *name, AstNode *syntax, ExpressionType type)
{
    AggregateStorage *a = calloc(1, sizeof(*a));
    if (!a) { cgen_error(g, name, "out of memory while preparing structured module state"); return NULL; }
    *a = (AggregateStorage){.symbol = name->symbol, .id = ++g->serial, .global = true,
        .captured = true, .module = module, .memory_scope = module->id, .next = g->aggregates};
    g->aggregates = a;
    a->types = cgen_array_type_values(g, syntax, NULL, false);
    if (type.kind == TYPE_RECORD) {
        AstNode *shape = semantic_component_shape(g->context, name);
        if (shape && shape->kind == AST_RECORD_TYPE) type.identity = shape;
        a->layout = cgen_record_storage_layout(g, type, name);
    } else if (!cgen_array_layout(g, type, name, &a->layout)) return NULL;
    if (g->failed) return NULL;
    if (cgen_runtime_aggregate(g, a) || cgen_aggregate_tracks_pointers(g, a) || (cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD &&
        cgen_record_has_environment(g, cgen_record_layout(g, cgen_array_element_type(g, &a->layout), name)))) {
        a->record_type = a->id;
        g->uses_record_runtime = true;
    }
    module->memory = true;
    return a;
}

static void module_aggregate_storage(Generator *g, AggregateStorage *a)
{
    ModuleNamespace *module = a->module;
    ExpressionType leaf = cgen_array_element_type(g, &a->layout);
    if (a->runtime_value)
        cgen_module_frame_field(g, module, "EucRecordValue", "bound_value", a->id, a->symbol);
    else if (a->binding || a->layout.dynamic || cgen_dynamic_record(g, a)) {
        char type[128];
        snprintf(type, sizeof type, "%s%s *", a->readonly ? "const " : "", cgen_native_ctype(g, leaf, a->layout.is_unsigned));
        cgen_module_frame_field(g, module, type, "data", a->id, a->symbol);
        snprintf(type, sizeof type, "%sbool *", a->readonly ? "const " : "");
        cgen_module_frame_field(g, module, type, "flags", a->id, a->symbol);
    } else {
        size_t flags = a->layout.count * cgen_element_flags(g, leaf);
        cgen_module_frame_member(g, module, cgen_native_ctype(g, leaf, a->layout.is_unsigned),
            "data", a->id, a->symbol, a->layout.count ? a->layout.count : 1, 0);
        cgen_module_frame_member(g, module, "bool", "flags", a->id, a->symbol, flags ? flags : 1, 0);
    }
    if (a->external_storage) {
        size_t element_flags = cgen_element_flags(g, leaf);
        if (element_flags && a->layout.count > (size_t)PTRDIFF_MAX / element_flags) {
            cgen_error(g, a->symbol->declaration, "fixed-address initialization metadata exceeds the native object size limit");
            return;
        }
        size_t flags = a->layout.count * element_flags;
        cgen_module_frame_member(g, module, "bool", "external_flags", a->id, a->symbol, flags ? flags : 1, 0);
    }
    if (a->record_type && !a->runtime_value)
        cgen_module_frame_member(g, module, "const EucRecordType *", "type", a->record_type, a->symbol, 0, 0);
    if (a->payload_type)
        cgen_module_frame_member(g, module, "const EucRecordType *", "type", a->payload_type, a->symbol, 0, 1);
    if (g->write_hooks && a->binding && !a->readonly && !a->external_storage)
        cgen_module_frame_field(g, module, "EucInvariantBinding", "binding", a->id, a->symbol);
    size_t index = 0;
    for (ArrayLayout *d = &a->layout; d; d = d->child, index++)
        if (d->dynamic)
            cgen_module_frame_member(g, module, "EucArrayDimension", "shape", d->runtime_id, a->symbol, 0, index);
    index = 0;
    for (TypeValue *t = a->types; t; t = t->next, index++)
        cgen_module_frame_member(g, module, cgen_type_value_ctype(g, t), "parameter", t->id, a->symbol, 0, index);
}

static void module_aggregate_aliases(Generator *g, AggregateStorage *a)
{
    if (a->runtime_value) {
        module_field_alias(g, a->module, "euc_field", "bound_value", a->id);
        fprintf(g->globals, "#define euc_a_%zu (euc_field_%zu.data)\n#define euc_ai_%zu (euc_field_%zu.flags)\n"
            "#define euc_type_%zu (euc_field_%zu.type", a->id, a->id, a->id, a->id, a->record_type, a->id);
        if (a->external_storage && !cgen_aggregate_is_record(a))
            for (ArrayLayout *d = &a->layout; d; d = d->child) fputs("->element", g->globals);
        fputs(")\n", g->globals);
    } else {
        module_field_alias(g, a->module, "euc_a", "data", a->id);
        module_field_alias(g, a->module, "euc_ai", "flags", a->id);
        if (a->record_type) module_field_alias(g, a->module, "euc_type", "type", a->record_type);
        if (a->payload_type) module_field_alias(g, a->module, "euc_type", "type", a->payload_type);
    }
    if (g->write_hooks && a->binding && !a->readonly && !a->external_storage) {
        a->write_hook = a->id;
        fprintf(g->globals, "#define euc_hook_%zu ((EucInvariant){euc_invariant_binding_check, &euc_self_%zu->binding_%zu})\n",
            a->id, a->module->id, a->id);
    }
    for (ArrayLayout *d = &a->layout; d; d = d->child)
        if (d->dynamic) module_field_alias(g, a->module, "euc_shape", "shape", d->runtime_id);
    for (TypeValue *t = a->types; t; t = t->next)
        module_field_alias(g, a->module, "euc_t", "parameter", t->id);
}

static bool described_binding_source(Generator *g, AstNode *source)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, source)) {
        if (cgen_collection_binding_root(g, source)) return true;
        AstNode *decl = source->symbol ? source->symbol->declaration : NULL;
        if (!decl || decl->kind != AST_BINDING) return false;
        source = decl->as.binding.value;
    }
    return false;
}

ModuleBindingOwner *cgen_prepare_module_binding_owner(Generator *g,
    ModuleNamespace *module, AstNode *binding, AstNode *declaration,
    Symbol *symbol)
{
    size_t index = 0;
    for (ModuleBindingOwner *owner = module->binding_owners; owner; owner = owner->next) {
        if (owner->binding == binding && owner->declaration == declaration) return owner;
        if (owner->declaration == declaration) index++;
    }
    ModuleBindingOwner *owner = malloc(sizeof(*owner));
    if (!owner) {
        cgen_error(g, declaration, "out of memory while preparing persistent binding ownership");
        return NULL;
    }
    *owner = (ModuleBindingOwner){.binding = binding, .declaration = declaration,
        .symbol = symbol, .module = module, .id = ++g->serial, .index = index, .next = module->binding_owners};
    module->binding_owners = owner;
    return owner;
}

void cgen_prepare_module_binding(Generator *g, ModuleNamespace *module, AstNode *b, bool instantiated)
{
    AstNode *object = cgen_collection_binding_root(g, b->as.binding.value);
    bool described = described_binding_source(g, b->as.binding.value);
    AstNode *pointer = object ? object->kind == AST_DEREFERENCE ?
        object->as.dereference.operand : object->as.apply.arguments : NULL;
    if (pointer && cgen_tracked_pointer(g, semantic_expression_type(g->context, pointer))) {
        (void)cgen_prepare_module_binding_owner(g, module, b, b, b->as.binding.name->symbol);
    }
    AstNode *name = b->as.binding.name;
    if (cgen_module_instance(g, name->symbol)) return;
    ExpressionType type = semantic_expression_type(g->context, name);
    if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
        bool memory = module->memory;
        AggregateStorage *a = cgen_prepare_module_aggregate(g, module, name, b->as.binding.value, type);
        module->memory = memory; /* The binding borrows storage; it owns no payload. */
        if (!a) return;
        a->binding = a->reference = true;
        if (described) a->runtime_value = a->record_type = a->id;
        a->readonly = !(b->flags & AST_FLAG_VAR);
        AstNode *source = b->as.binding.value;
        if (cgen_aggregate_field_selection(g, source))
            a->types = NULL;
        if (!described && cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD && a->record_type) {
            a->payload_type = ++g->serial;
            module->memory = true; /* A native source may need a persistent type descriptor. */
            g->uses_record_runtime = true;
        }
        if (!described && (!cgen_aggregate_is_record(a) || a->record_type || a->types)) {
            /* Binding emission can inherit a frozen prototype from its source,
             * including through another binding. Reserve its descriptor before
             * module frames are frozen, even for a native scalar array. A fixed
             * record without type inputs needs no separately owned metadata. */
            a->record_type = a->id;
            module->memory = true;
            g->uses_record_runtime = true;
        }
        return;
    }
    if (!cgen_ctype(type)) {
        if (instantiated) {
            cgen_error(g, b, "module binding type has no prepared storage representation");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, b->as.binding.value->span,
                "binding source has type '%s'", expression_type_name(type));
        }
        return;
    }
    Variable *v = calloc(1, sizeof(*v));
    if (!v) { cgen_error(g, b, "out of memory while preparing a module binding"); return; }
    *v = (Variable){.symbol = name->symbol, .type = type, .id = ++g->serial,
        .is_unsigned = cgen_storage_unsigned(g, type, name), .global = true, .captured = true,
        .module = module, .reference = true, .readonly = !(b->flags & AST_FLAG_VAR),
        .track_initialization = true, .next = g->variables};
    if (described) { v->runtime_value = v->id; v->site = name; }
    g->variables = v;
}

bool cgen_add_module_capture(Generator *g, Routine *r, ModuleInstance *instance)
{
    if (instance->parent) return cgen_require_receiver(g, r, instance->parent);
    if (instance->owner == r) return false;
    for (ModuleCapture *c = r->module_captures; c; c = c->next)
        if (c->instance == instance) return false;
    ModuleCapture *c = malloc(sizeof(*c));
    if (!c) { cgen_error(g, r->symbol->declaration, "out of memory while preparing module captures"); return false; }
    *c = (ModuleCapture){.instance = instance, .next = r->module_captures};
    r->module_captures = c;
    return true;
}

void cgen_module_action(Generator *g, ModuleNamespace *module, ModuleAction *action,
                          AstNode *syntax, const char *name)
{
    AstNode *body = syntax ? syntax->as.single.value : &action->empty_body;
    action->empty_body = (AstNode){.kind = AST_ROUTINE_BODY, .span = module->type->span};
    action->name = (AstNode){.kind = AST_NAME, .span = body->span, .symbol = &action->symbol};
    action->symbol = (Symbol){.name = (char *)name, .length = strlen(name), .kind = SYMBOL_PROCEDURE,
        .span = body->span, .scope = module->type->scope, .declaration = &action->declaration,
        .definition = &action->declaration};
    action->declaration = (AstNode){.kind = AST_PROCEDURE_DECL, .span = body->span,
        .scope = body->scope ? body->scope : module->type->scope, .symbol = &action->symbol,
        .as.declaration = {.names = &action->name, .body = body}};
    if (cgen_io_module(module) && action == &module->final)
        action->symbol.standard = STANDARD_FILE_FINALIZE;
    cgen_register_routine(g, &action->declaration);
    action->routine = cgen_routine(g, &action->symbol);
    if (!action->routine) return;
    action->routine->module = module;
    cgen_collect_routines(g, body);
}

void cgen_prepare_invariant(Generator *g, ModuleNamespace *module)
{
    if (!g->checks) return;
    AstNode *invariant = module->type->as.type_form.invariant;
    if (!invariant || !invariant->as.assertion.condition ||
        !semantic_checking_enabled(module->type->scope->parent)) return;
    cgen_module_action(g, module, &module->invariant, NULL, "module invariant");
    Routine *r = module->invariant.routine;
    if (!r) return;
    r->check_module = module;
    module->write_check = ++g->serial;
    module->invariant.empty_body.as.routine.body = invariant;
    AstNode *exports = module->type->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next)
        if (semantic_symbol_is_variable(item->as.export.target->symbol) ||
            ((item->as.export.target->kind == AST_SYMBOL || item->as.export.target->kind == AST_NAME) &&
             !strcmp(item->as.export.target->as.text.data, ":="))) g->write_hooks = true;
}

static size_t module_write_hook(Generator *g, AstNode *node, ModuleNamespace *module, ModuleInstance *instance)
{
    Symbol *symbol = cgen_module_selected_symbol(g, node);
    Variable *scalar = cgen_variable(g, symbol);
    AggregateStorage *aggregate = cgen_aggregate_storage(g, symbol);
    size_t binding = scalar && scalar->module == module && scalar->reference && !scalar->readonly && !scalar->external_storage ? scalar->id :
        aggregate && aggregate->module == module && aggregate->binding && !aggregate->readonly && !aggregate->external_storage ? aggregate->id : 0;
    if (g->write_hooks && binding) {
        size_t hook = ++g->serial;
        fprintf(g->out, "const EucInvariant euc_hook_%zu = {euc_invariant_binding_check, &", hook);
        cgen_module_pointer(g, instance);
        fprintf(g->out, "->binding_%zu};\n(void)euc_hook_%zu;\n", binding, hook);
        return hook;
    }
    /* Owning children also carry enclosing invariants in assignment_binding.
     * Use the same chain as borrowed receivers, even without an own invariant. */
    if (g->write_hooks && instance && cgen_module_exports(module, symbol)) {
        size_t hook = ++g->serial;
        fprintf(g->out, "const EucInvariant euc_hook_%zu = ", hook);
        cgen_module_reference_hook(g, instance);
        fprintf(g->out, ";\n(void)euc_hook_%zu;\n", hook);
        return hook;
    }
    return 0;
}

static ModuleReferenceContext *prepare_reference_context_body(Generator *g, ModuleInstance *instance,
                                                         SourceSpan span)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    ModuleReferenceContext *parent = instance->type_owner ? cgen_module_place(g, instance->type_owner).context :
        instance->receiver ? cgen_module_place(g, instance->receiver).context :
        g->current_variant ? g->current_variant->receiver_context : NULL;
    bool needs_parent = false;
    for (ReceiverCapture *c = module->receivers; parent && c; c = c->next)
        needs_parent |= c->module == parent->module;
    if (!needs_parent) parent = NULL;
    size_t inputs = 0, capacity = 0;
    for (ModuleCapture *c = module->environment_modules; c; c = c->next) inputs++;
    for (ModuleCapture *c = module->type_captures; c; c = c->next) inputs++;
    for (Capture *c = module->environment; c; c = c->next)
        if (c->place.kind == VALUE_AGGREGATE) inputs++;
    capacity = inputs;
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == module && i->symbol) capacity++;
    if (!capacity && !parent) return NULL;
    ModuleReferenceBinding *bindings = calloc(capacity ? capacity : 1, sizeof(*bindings));
    AstNode site = {.span = span};
    if (!bindings) { cgen_error(g, &site, "out of memory while retaining a module reference context"); return NULL; }
    size_t count = 0;
    bool different = parent != NULL;
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c; c = c->next) {
            const ModuleReferenceBinding *stored = cgen_reference_context_binding(
                instance->type_environment ? cgen_module_place(g, instance->type_environment).context : NULL, c->instance);
            ModuleReferenceBinding value = stored ? *stored : cgen_reference_binding(g, c->instance);
            bindings[count++] = value;
            different |= value.module != c->instance->declared_module || value.context != NULL;
        }
    for (Capture *c = module->environment; c; c = c->next) {
        if (c->place.kind != VALUE_AGGREGATE) continue;
        AggregateStorage *array = c->place.storage.aggregate;
        const ModuleReferenceBinding *stored = cgen_reference_context_array(
            instance->type_environment ? cgen_module_place(g, instance->type_environment).context : NULL, array);
        ModuleReferenceBinding value = stored ? *stored : cgen_array_reference_binding(g, array);
        bindings[count++] = value;
        different |= (cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout)) &&
            array->declared_element.identity && value.element.identity != array->declared_element.identity) ||
            value.record_context != NULL;
    }
    if (!different) { free(bindings); return NULL; }
    for (ModuleReferenceContext *c = g->reference_contexts; c; c = c->next) {
        if (c->module != module || c->parent != parent || c->inputs != inputs) continue;
        size_t i = 0;
        while (i < inputs && cgen_same_reference_binding(c->bindings[i], bindings[i])) i++;
        if (i == inputs) { free(bindings); return c; }
    }
    ModuleReferenceContext *context = calloc(1, sizeof(*context));
    if (!context) { free(bindings); cgen_error(g, &site, "out of memory while preparing a stored module context"); return NULL; }
    *context = (ModuleReferenceContext){.module = module, .parent = parent, .count = inputs,
        .inputs = inputs, .bindings = bindings, .next = g->reference_contexts};
    g->reference_contexts = instance->context = context;
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    g->definition = (DefinitionContext){instance, instance};
    for (ModuleInstance *i = g->instances; i && !g->failed; i = i->next) {
        if (i->parent != module || !i->symbol || i->reference) continue;
        ModuleInstance *child = cgen_module_field_receiver(g, i, instance, MODULE_CHILD, &site);
        if (!child) break;
        child->context = cgen_prepare_reference_context(g, child, span);
        context->bindings[context->count++] = (ModuleReferenceBinding){.instance = i, .module = cgen_module_place(g, child).module,
            .identity = cgen_module_place(g, child).identity, .context = cgen_module_place(g, child).context};
    }
    for (AstNode *d = module->type->as.type_form.members; d && !g->failed; d = d->next) {
        if (d->kind != AST_BIND_DECL) continue;
        for (AstNode *b = d->as.list.items; b && !g->failed; b = b->next) {
            ModuleInstance *field = cgen_module_instance(g, b->as.binding.name->symbol);
            if (!field || field->parent != module) continue;
            ModuleInstance *target = cgen_module_receiver(g, b->as.binding.value);
            if (!target) { if (!g->failed) cgen_error(g, b, "stored module binding requires an addressable reference"); break; }
            context->bindings[context->count++] = (ModuleReferenceBinding){.instance = field, .module = cgen_module_place(g, target).module,
                .identity = cgen_module_instance_identifier(g, b->as.binding.value, b->scope), .context = cgen_module_place(g, target).context};
        }
    }
    g->definition = (DefinitionContext){environment, owner};
    if (!g->failed && module->invariant.routine) {
        if (g->write_hooks) {
            context->write_check = ++g->serial;
            fprintf(g->globals, "static void euc_w_%zu(void *, const char *, size_t, size_t, const char *);\n", context->write_check);
        }
        context->checker = cgen_routine_call_variant(g, module->invariant.routine, NULL, &site, instance, NULL);
    }
    return context;
}

ModuleReferenceContext *cgen_prepare_reference_context(Generator *g, ModuleInstance *instance,
                                                         SourceSpan span)
{
    RoutineVariant *saved = g->current_variant;
    RoutineVariant *profile = instance->profile_array ? cgen_aggregate_record_context(g, instance->profile_array) : NULL;
    if (profile) g->current_variant = profile;
    ModuleReferenceContext *context = prepare_reference_context_body(g, instance, span);
    g->current_variant = saved;
    return context;
}

static bool invariant_enabled(ModuleNamespace *module)
{
    AstNode *invariant = module->type->as.type_form.invariant;
    return invariant && invariant->as.assertion.condition && semantic_checking_enabled(module->type->scope->parent);
}

size_t cgen_module_write_check(Generator *g, ModuleNamespace *module, ModuleInstance *instance)
{
    ModuleReferenceContext *context = instance ? cgen_module_place(g, instance).context :
        g->current_variant ? g->current_variant->receiver_context : NULL;
    return context && context->module == module && context->write_check ? context->write_check : module->write_check;
}

static void environment_member(Generator *g, ModuleNamespace *module, const char *prefix, size_t id)
{
    fprintf(g->out, "euc_self_%zu->", module->id);
    fprintf(g->out, "capture_%s_%zu", prefix, id);
}

static size_t saved_receiver_position(ModuleNamespace *module, ModuleInstance *instance)
{
    if (instance == module->owner_receiver.instance) return 1;
    if (instance == module->environment_receiver.instance) return 2;
    size_t index = 3;
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next, index++)
        if (instance == step->saved.instance) return index;
    return 0;
}

static void environment_slot(Generator *g, ModuleNamespace *module, ModuleEnvironmentMode mode,
                                    const char *type, const char *prefix, size_t id, Symbol *origin, size_t index)
{
    if (mode == MODULE_ENV_FIELDS) {
        char role[64];
        snprintf(role, sizeof role, "capture_%s", prefix);
        cgen_module_frame_member(g, module, type, role, id, origin, 0, index);
        return;
    }
    if (mode == MODULE_ENV_LOAD) {
        fprintf(g->out, "%s %s_%zu = ", type, prefix, id);
        environment_member(g, module, prefix, id);
        fprintf(g->out, ";\n(void)%s_%zu;\n", prefix, id);
    } else {
        environment_member(g, module, prefix, id);
        fprintf(g->out, " = %s_%zu;\n", prefix, id);
    }
}

/* Keep the native capture ABI in the instance frame. A checker loads only
 * its own subset; bound calls use the same saved definition environment. */
void cgen_module_environment(Generator *g, ModuleNamespace *module, ModuleEnvironmentMode mode)
{
    Routine *r = module->invariant.routine;
    Capture *captures = mode == MODULE_ENV_LOAD ? (r ? r->captures : NULL) : module->environment;
    for (Capture *c = captures; c; c = c->next) {
        char type[128];
        const char *qualifier = c->writable ? "" : "const ";
        size_t id;
        if (c->place.kind == VALUE_NATIVE) {
            Variable *v = c->place.storage.scalar;
            id = v->id;
            if (v->definition_identity) {
                if (mode == MODULE_ENV_FIELDS) cgen_module_frame_field(g, module, "uint64_t", "definition", id, v->symbol);
                else if (mode == MODULE_ENV_STORE)
                    fprintf(g->out, "euc_self_%zu->definition_%zu = *euc_c_%zu;\n", module->id, id, id);
                else fprintf(g->out, "const uint64_t *euc_c_%zu = &euc_self_%zu->definition_%zu;\n"
                    "const bool *euc_ci_%zu = NULL;\n(void)euc_c_%zu; (void)euc_ci_%zu;\n",
                    id, module->id, id, id, id, id);
                continue;
            }
            if (v->shared && mode == MODULE_ENV_FIELDS) {
                cgen_module_frame_field(g, module, "const EucPointer *", "capture_euc_c", id, v->symbol);
                cgen_module_frame_field(g, module, "const bool *", "capture_euc_ci", id, v->symbol);
                cgen_module_frame_field(g, module, "EucSharedBindingHold *", "shared_hold", id, v->symbol);
                continue;
            }
            if (v->shared && mode == MODULE_ENV_STORE) {
                fprintf(g->out, "euc_self_%zu->capture_euc_c_%zu = euc_c_%zu;\n"
                    "euc_self_%zu->capture_euc_ci_%zu = NULL;\n"
                    "euc_self_%zu->shared_hold_%zu = euc_shared_binding_hold_pointer(&euc_self_%zu->memory, euc_c_%zu, true, ",
                    module->id, id, id, module->id, id, module->id, id, module->id, id);
                cgen_location(g, module->type->span); fputs(");\n", g->out);
                continue;
            }
            if (mode == MODULE_ENV_FIELDS && module->result_storage &&
                !(module->record_component && cgen_native_borrowed_input(c->symbol))) {
                cgen_module_frame_field(g, module, cgen_native_ctype(g, v->type, v->is_unsigned), "result_value", id, v->symbol);
                cgen_module_frame_field(g, module, "bool", "result_flag", id, v->symbol);
            }
            if (mode == MODULE_ENV_STORE && module->result_storage &&
                !(module->record_component && cgen_native_borrowed_input(c->symbol))) {
                fprintf(g->out, "euc_self_%zu->result_value_%zu = *euc_c_%zu;\n"
                    "euc_self_%zu->result_flag_%zu = !euc_ci_%zu || *euc_ci_%zu;\n"
                    "euc_self_%zu->capture_euc_c_%zu = &euc_self_%zu->result_value_%zu;\n"
                    "euc_self_%zu->capture_euc_ci_%zu = &euc_self_%zu->result_flag_%zu;\n",
                    module->id, id, id, module->id, id, id, id,
                    module->id, id, module->id, id, module->id, id, module->id, id);
                continue;
            }
            if (g->checks)
                environment_slot(g, module, mode, "EucReferenceOrigin", "euc_origin", id, c->symbol, 0);
            snprintf(type, sizeof(type), "%s%s *", qualifier, cgen_native_ctype(g, v->type, v->is_unsigned));
            environment_slot(g, module, mode, type, "euc_c", id, c->symbol, 0);
            snprintf(type, sizeof(type), "%sbool *", qualifier);
            environment_slot(g, module, mode, type, "euc_ci", id, c->symbol, 0);
        } else {
            AggregateStorage *a = c->place.storage.aggregate;
            id = a->id;
            if (a->shared_binding) {
                if (mode == MODULE_ENV_FIELDS)
                    cgen_module_frame_field(g, module, "EucSharedBindingHold *", "shared_hold", id, c->symbol);
                else if (mode == MODULE_ENV_STORE) {
                    fprintf(g->out, "euc_self_%zu->shared_hold_%zu = euc_shared_binding_hold(&euc_self_%zu->memory, euc_binding_%zu, true, ",
                        module->id, id, module->id, id);
                    cgen_location(g, module->type->span); fputs(");\n", g->out);
                } else fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_self_%zu->shared_hold_%zu->binding;\n"
                    "(void)euc_binding_%zu;\n", id, module->id, id, id);
            }
            snprintf(type, sizeof(type), "%s%s *", qualifier,
                a->payload_type || (mode == MODULE_ENV_FIELDS && cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout))) ? "void" :
                cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned));
            bool canonical = a->shared_binding && mode == MODULE_ENV_STORE;
            if (canonical) {
                environment_member(g, module, "euc_owner", id);
                fprintf(g->out, " = &euc_binding_%zu->aggregate->memory;\n", id);
            } else environment_slot(g, module, mode, "EucMemoryScope *", "euc_owner", id, c->symbol, 0);
            if (!canonical) environment_slot(g, module, mode, type, "euc_a", id, c->symbol, 0);
            if (c->place.has_flags) {
                snprintf(type, sizeof(type), "%sbool *", qualifier);
                if (!canonical) environment_slot(g, module, mode, type, "euc_ai", id, c->symbol, 0);
            }
            size_t index = 0;
            for (const ArrayLayout *layout = c->place.type.array; layout; layout = layout->child, index++)
                if (layout->dynamic)
                    environment_slot(g, module, mode, "EucArrayDimension", "euc_shape", layout->runtime_id, c->symbol, index);
            index = 0;
            for (const TypeValue *t = a->types; t; t = t->next, index++)
                environment_slot(g, module, mode, cgen_type_value_ctype(g, t), "euc_t", t->id, c->symbol, index);
            if (a->record_type && !canonical) environment_slot(g, module, mode, "const EucRecordType *", "euc_type", a->record_type, c->symbol, 0);
            if (a->payload_type && !canonical) environment_slot(g, module, mode, "const EucRecordType *", "euc_type", cgen_aggregate_payload_type(a), c->symbol, 1);
            if (canonical) {
                environment_member(g, module, "euc_a", id);
                fprintf(g->out, " = euc_binding_%zu->aggregate->value.data;\n", id);
                if (c->place.has_flags) {
                    environment_member(g, module, "euc_ai", id);
                    fprintf(g->out, " = euc_binding_%zu->aggregate->value.flags;\n", id);
                }
                if (a->record_type) {
                    environment_member(g, module, "euc_type", a->record_type);
                    fprintf(g->out, " = euc_binding_%zu->aggregate->declared_type;\n", id);
                }
                if (a->payload_type) {
                    environment_member(g, module, "euc_type", cgen_aggregate_payload_type(a));
                    fprintf(g->out, " = euc_binding_%zu->aggregate->payload_type;\n", id);
                }
            }
        }
        if (g->write_hooks && c->writable)
            environment_slot(g, module, mode, "EucInvariant", "euc_hook", id, c->symbol, 0);
    }
    ModuleCapture *modules = mode == MODULE_ENV_LOAD ? (r ? r->module_captures : NULL) : module->environment_modules;
    for (ModuleCapture *c = modules; c; c = c->next) {
        size_t id = c->instance->id;
        size_t position = saved_receiver_position(module, c->instance);
        Symbol *origin = position ? cgen_module_definition_symbol(cgen_module_place(g, c->instance).module) : c->instance->symbol;
        if (c->instance->shared_binding) {
            if (mode == MODULE_ENV_FIELDS)
                cgen_module_frame_member(g, module, "EucSharedBindingHold *", "shared_module_hold", id, origin, 0, position);
            else if (mode == MODULE_ENV_STORE) {
                fprintf(g->out, "euc_self_%zu->shared_module_hold_%zu = euc_shared_binding_hold(&euc_self_%zu->memory, euc_binding_%zu, true, ",
                    module->id, id, module->id, id);
                cgen_location(g, module->type->span); fputs(");\n", g->out);
            } else fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_self_%zu->shared_module_hold_%zu->binding;\n(void)euc_binding_%zu;\n",
                id, module->id, id, id);
        }
        if (mode == MODULE_ENV_STORE) {
            environment_member(g, module, "euc_m", c->instance->id);
            fputs(" = ", g->out);
            if (c->instance->shared_binding) fprintf(g->out, "euc_binding_%zu->module->frame", id);
            else cgen_module_pointer(g, c->instance);
            fputs(";\n", g->out);
            if (g->write_hooks) {
                environment_member(g, module, "euc_mh", c->instance->id);
                fputs(" = ", g->out); cgen_module_reference_hook(g, c->instance); fputs(";\n", g->out);
            }
        } else {
            char type[64];
            if (mode == MODULE_ENV_FIELDS) snprintf(type, sizeof(type), "void *");
            else snprintf(type, sizeof(type), "EucModule_%zu *", cgen_module_place(g, c->instance).module->id);
            environment_slot(g, module, mode, type, "euc_m", c->instance->id, origin, position);
            if (g->write_hooks) environment_slot(g, module, mode, "EucInvariant", "euc_mh", c->instance->id, origin, position);
        }
    }
}

/* Constructor bindings must point at the saved cells, not transient actuals. */
void cgen_module_constructor_inputs(Generator *g, ModuleNamespace *module)
{
    for (Capture *capture = module->environment; capture; capture = capture->next) {
        if (capture->writable || (module->record_component && cgen_native_borrowed_input(capture->symbol))) continue;
        if (capture->place.kind == VALUE_NATIVE) {
            Variable *value = capture->place.storage.scalar;
            if (!module->result_storage || value->shared || value->definition_identity) continue;
            fprintf(g->out, "euc_c_%zu = &euc_self_%zu->result_value_%zu;\n"
                "euc_ci_%zu = &euc_self_%zu->result_flag_%zu;\n",
                value->id, module->id, value->id, value->id, module->id, value->id);
        } else {
            AggregateStorage *value = capture->place.storage.aggregate;
            if (!value->shared_binding) continue;
            fprintf(g->out, "euc_a_%zu = euc_self_%zu->capture_euc_a_%zu;\n", value->id, module->id, value->id);
            fprintf(g->out, "euc_owner_%zu = euc_self_%zu->capture_euc_owner_%zu;\n", value->id, module->id, value->id);
            if (capture->place.has_flags)
                fprintf(g->out, "euc_ai_%zu = euc_self_%zu->capture_euc_ai_%zu;\n", value->id, module->id, value->id);
            size_t types[] = {value->record_type, value->payload_type};
            for (size_t k = 0; k < sizeof types / sizeof *types; k++)
                if (types[k]) fprintf(g->out, "euc_type_%zu = euc_self_%zu->capture_euc_type_%zu;\n",
                    types[k], module->id, types[k]);
        }
    }
}

static void module_invariant_live(Generator *g, ModuleNamespace *module, ModuleInstance *instance, bool live)
{
    if (!module || !module->invariant.routine) return;
    cgen_module_pointer(g, instance); fputs("->invariant_live", g->out);
    fprintf(g->out, " = %s;\n", live ? "true" : "false");
}

static void module_invariant_call(Generator *g, ModuleNamespace *module, ModuleInstance *instance, SourceSpan site, const char *phase)
{
    if (!module || !module->invariant.routine || g->failed) return;
    fprintf(g->out, "euc_r_%zu(", cgen_module_place(g, instance).context && cgen_module_place(g, instance).context->checker ?
        cgen_module_place(g, instance).context->checker : module->invariant.routine->id);
    fputs("(void *)", g->out); cgen_module_pointer(g, instance);
    fputs(", ", g->out); cgen_location(g, site); fputs(", ", g->out); cgen_quoted(g->out, phase); fputs(");\n", g->out);
}

void cgen_routine_invariant_call(Generator *g, Routine *r, bool entry)
{
    ModuleNamespace *module = r->invariant_module;
    if (!cgen_routine_checks_invariant(g, r)) return;
    ModuleReferenceContext *context = g->current_variant ? g->current_variant->receiver_context : NULL;
    fprintf(g->out, "euc_r_%zu(", context && context->module == module && context->checker ?
        context->checker : module->invariant.routine->id);
    fprintf(g->out, "(void *)euc_self_%zu", module->id);
    fputs(", euc_call_file, euc_call_line, euc_call_column, ", g->out);
    cgen_quoted(g->out, entry ? "on procedure entry" : "on procedure exit"); fputs(");\n", g->out);
    if (entry) fprintf(g->out, "const bool euc_owner_live_%zu = euc_self_%zu->invariant_live;\n"
        "euc_self_%zu->invariant_live = false;\n", r->id, module->id, module->id);
    else fprintf(g->out, "euc_self_%zu->invariant_live = euc_owner_live_%zu;\n", module->id, r->id);
}

bool cgen_module_has_components(Generator *g, ModuleNamespace *module)
{
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == module && !i->reference) return true;
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == module) {
            ExpressionType element = cgen_array_element_type(g, &a->layout);
            if (cgen_array_module_namespace(g, element)) return true;
            RecordLayout *record = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, a->symbol->declaration) : NULL;
            if (record && record->native_components) return true;
        }
    return false;
}

static Symbol *module_contract_formal(Symbol *symbol)
{
    return cgen_module_original_symbol(symbol && symbol->type_formal ? symbol->type_formal : symbol);
}

static ModuleContract *module_contract(ModuleNamespace *module, Symbol *formal)
{
    formal = module_contract_formal(formal);
    for (ModuleContract *c = module->contracts; c; c = c->next)
        if (c->formal == formal) return c;
    return NULL;
}

static void retain_module_contract(Generator *g, ModuleNamespace *module, Symbol *formal, Symbol *input)
{
    formal = module_contract_formal(formal);
    if (module_contract(module, formal)) return;
    size_t id = 0;
    for (ModuleNamespace *m = g->modules; m && !id; m = m->next) {
        ModuleContract *c = module_contract(m, formal);
        if (c) id = c->id;
    }
    ModuleContract *c = malloc(sizeof(*c));
    if (!c) { cgen_error(g, input->declaration, "out of memory while retaining a module type contract"); return; }
    Variable *sample = cgen_variable(g, input);
    ExpressionType type = sample ? sample->type : cgen_prototype_value_type(g, input->declaration->as.declaration.type);
    if (cgen_structured_type_value(type)) module->memory = true;
    *c = (ModuleContract){.formal = formal, .sample = sample, .input = input, .type = type,
        .id = id ? id : ++g->serial, .next = module->contracts};
    module->contracts = c;
}

static void retain_module_contract_profiles(Generator *g, ModuleNamespace *module, Symbol *formal, Symbol *input)
{
    Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(module));
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        if (cgen_module_original_symbol(cgen_module_definition_symbol(m)) == origin)
            retain_module_contract(g, m, formal, input);
}

static void retain_module_context_contracts(Generator *g, ModuleNamespace *module,
    ModuleNamespace *context)
{
    for (AstNode *a = context->type->type_arguments; a; a = a->next) {
        Symbol *input = cgen_module_argument_symbol(a);
        if (cgen_variable(g, input) || cgen_aggregate_storage(g, input) || cgen_module_instance(g, input))
            retain_module_contract_profiles(g, module, a->as.declaration.names->symbol, input);
    }
    if (context->definition_key && context->definition_key->value)
        retain_module_contract_profiles(g, module, context->definition_key->prototype, context->definition_key->value->symbol);
}

static void retain_module_owner_contracts(Generator *g, ModuleNamespace *module, Symbol *prototype)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, prototype) && !g->failed) {
        ModuleNamespace *owner = cgen_module_identity_owner(g, prototype);
        if (!owner) break;
        retain_module_context_contracts(g, module, owner);
        prototype = cgen_module_namespace_identifier(owner, NULL);
    }
}

void cgen_prepare_module_contracts(Generator *g)
{
    /* Native type caching needs input identity even without runtime checks. */
    for (ModuleNamespace *m = g->modules; m; m = m->next) {
        retain_module_context_contracts(g, m, m);
        retain_module_owner_contracts(g, m, cgen_module_namespace_identifier(m, NULL));
    }
    for (ModuleInstance *i = g->instances; i && !g->failed; i = i->next) {
        if (!i->symbol) continue;
        AstNode name = {.kind = AST_NAME, .symbol = i->symbol};
        Symbol *prototype = cgen_module_context_identifier(cgen_module_place(g, i).module,
            cgen_module_type_identifier(cgen_module_value_type_syntax(g, &name), NULL), NULL);
        retain_module_owner_contracts(g, cgen_module_place(g, i).module, prototype);
    }
}

void cgen_module_layout_fields(Generator *g, ModuleNamespace *m)
{
    cgen_module_frame_field(g, m, "bool", "managed_memory", 0, NULL);
    if (g->checks) cgen_module_frame_field(g, m, "EucReferenceOrigin", "reference_origin", 0, NULL);
    if (m->record_component) cgen_module_frame_field(g, m, "bool", "native_retired", 0, NULL);
    for (ModuleBindingOwner *owner = m->binding_owners; owner; owner = owner->next) {
        cgen_module_frame_member(g, m, owner->context ? "EucSharedBinding *" : "EucPointer",
            owner->context ? "bound_context" : "bound_object", owner->id,
            owner->symbol, 0, owner->index);
        g->uses_collection_runtime = true;
    }
    if (g->write_hooks) cgen_module_frame_field(g, m, "EucInvariantBinding", "assignment_binding", 0, NULL);
    if (g->checks && invariant_enabled(m)) cgen_module_frame_field(g, m, "bool", "invariant_live", 0, NULL);
    if (m->memory) cgen_module_frame_field(g, m, "EucMemoryScope", "memory", 0, NULL);
    cgen_module_environment(g, m, MODULE_ENV_FIELDS);
    for (ModuleContract *c = m->contracts; c; c = c->next) {
        if (cgen_structured_type_value(c->type))
            cgen_module_frame_field(g, m, "EucRecordArgument", "contract", c->id, c->formal);
        else if (c->type.kind == TYPE_SET)
            fprintf(g->globals, "struct { %s value; bool valid; } contract_%zu;\n",
                cgen_native_ctype(g, c->type, false), c->id);
        else cgen_module_frame_field(g, m, "EucTypeArgument", "contract", c->id, c->formal);
    }
    for (ReceiverCapture *c = m->receivers; c; c = c->next) {
        char type[64];
        snprintf(type, sizeof type, "EucModule_%zu *", c->module->frame ? c->module->frame->id : c->module->id);
        cgen_module_frame_field(g, m, type, "outer", c->module->id, cgen_module_definition_symbol(c->module));
    }
    for (ModuleCapture *c = m->type_captures; c; c = c->next) {
        Symbol *origin = c->instance->symbol;
        size_t position = saved_receiver_position(m, c->instance);
        if (position) origin = cgen_module_definition_symbol(cgen_module_place(g, c->instance).module);
        cgen_module_frame_member(g, m, "void *", "type_env", c->instance->id, origin, 0, position);
        if (g->write_hooks) cgen_module_frame_member(g, m, "EucInvariant", "type_hook", c->instance->id, origin, 0, position);
    }
    if (m->definition_context) {
        cgen_module_frame_field(g, m, "unsigned char", "definition_end", 0, NULL);
    }
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == m && v->symbol) {
            const char *qualifier = v->readonly ? "const " : "";
            if (v->runtime_value) {
                cgen_module_frame_field(g, m, "EucRecordValue", "bound_value", v->id, v->symbol);
            } else {
                char type[128];
                snprintf(type, sizeof type, "%s%s%s", qualifier,
                    cgen_native_ctype(g, v->type, v->is_unsigned), v->reference ? " *" : "");
                cgen_module_frame_field(g, m, type, "euc_v", v->id, v->symbol);
                snprintf(type, sizeof type, "%sbool%s", qualifier, v->reference ? " *" : "");
                cgen_module_frame_field(g, m, type, "euc_i", v->id, v->symbol);
                if (g->checks && v->reference)
                    cgen_module_frame_field(g, m, "EucReferenceOrigin", "euc_origin", v->id, v->symbol);
            }
            if (g->write_hooks && v->reference && !v->readonly && !v->external_storage)
                cgen_module_frame_field(g, m, "EucInvariantBinding", "binding", v->id, v->symbol);
        }
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == m) module_aggregate_storage(g, a);
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == m) {
            if (i->reference) cgen_module_frame_field(g, m, "void *", "child", i->id, i->symbol);
            else {
                ModuleNamespace *child = cgen_module_place(g, i).module;
                char type[48];
                snprintf(type, sizeof type, "EucModule_%zu", child->frame ? child->frame->id : child->id);
                cgen_module_frame_field(g, m, type, "child", i->id, i->symbol);
            }
            if (g->write_hooks && i->reference) {
                cgen_module_frame_field(g, m, "EucInvariantBinding", "module_hook", i->id, i->symbol);
                if (i->hook_capacity) cgen_module_frame_member(g, m, "EucInvariantBinding",
                    "module_path", i->id, i->symbol, i->hook_capacity, 0);
            }
        }
}

void cgen_module_layout(Generator *g, ModuleNamespace *m, AstNode *site)
{
    if (m->layout_emitted || g->failed) return;
    if (m->layout_building) {
        cgen_error(g, site, "module components form a recursive instance layout");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, m->declaration->span,
            "containing module type is declared here");
        return;
    }
    m->layout_building = true;
    if (m->frame && m->frame != m) cgen_module_layout(g, m->frame, site);
    cgen_module_value_dependencies(g, m, cgen_module_layout);
    if (g->failed) return;
    if (m->frame) cgen_emit_module_frame(g, m);
    else {
        fprintf(g->globals, "struct EucModule_%zu {\n", m->id);
        cgen_module_layout_fields(g, m);
        fputs("};\n", g->globals);
    }
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == m && v->symbol && v->runtime_value)
            module_field_alias(g, m, "euc_field", "bound_value", v->runtime_value);
    if (m->type == g->entry_module)
        fprintf(g->globals, "static EucModule_%zu euc_start;\n"
            "static EucModule_%zu *const euc_self_%zu = &euc_start;\n", m->id, m->id, m->id);
    if (m->memory) fprintf(g->globals, "#define euc_memory_%zu (euc_self_%zu->memory)\n", m->id, m->id);
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == m && v->symbol && v->reference && !v->readonly && !v->external_storage && g->write_hooks) {
            v->write_hook = v->id;
            fprintf(g->globals, "#define euc_hook_%zu ((EucInvariant){euc_invariant_binding_check, &euc_self_%zu->binding_%zu})\n",
                v->id, m->id, v->id);
        }
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == m) module_aggregate_aliases(g, a);
    m->layout_building = false;
    m->layout_emitted = true;
}

bool cgen_module_storage(Symbol *symbol)
{
    Scope *scope = symbol->scope;
    while (scope && (scope->kind == SCOPE_RECORD || scope->kind == SCOPE_VARIANT)) scope = scope->parent;
    /* A local module's constants belong to the current type-definition
     * environment, not to shared static namespace storage. */
    if (scope && scope->kind == SCOPE_MODULE && symbol->kind == SYMBOL_CONSTANT)
        for (Scope *outer = scope->parent; outer; outer = outer->parent)
            if (outer->kind == SCOPE_ROUTINE) return false;
    return scope && (scope->kind == SCOPE_MODULE || scope->kind == SCOPE_GLOBAL);
}

static void module_action_call_mode(Generator *g, Routine *r, ModuleInstance *instance, SourceSpan site, bool construct)
{
    bool constructing = r == r->module->initial.routine;
    AstNode use = {.span = site};
    size_t routine_id = cgen_routine_call_variant(g, r, NULL, &use, instance, NULL);
    if (g->failed) return;
    ModuleInstance *environment = constructing ? instance->type_environment : instance;
    fprintf(g->out, "euc_r_%zu(", routine_id);
    bool comma = true;
    cgen_module_pointer(g, instance);
    if (constructing) fputs(construct ? ", true" : ", false", g->out);
    if (r == r->module->initial.routine)
        for (ReceiverCapture *c = r->module->receivers; c; c = c->next) {
            ModuleInstance *type = instance->type_environment && cgen_module_place(g, instance->type_environment).module == r->module ?
                instance->type_environment : instance->type_owner;
            if (type) {
                ModuleInstance *owner = module_environment_receiver(g, type, c->module,
                    instance->type_receiver ? instance->type_receiver : &use);
                if (!owner) return;
                fputs(", ", g->out); cgen_module_pointer(g, owner);
                continue;
            }
            ModuleInstance *retained = NULL;
            for (ModuleCapture *input = r->module->type_captures; input && !retained; input = input->next)
                if (cgen_module_saves_receiver(cgen_module_place(g, input->instance).module, c->module))
                    retained = module_environment_receiver(g, input->instance, c->module, &use);
            if (retained) { fputs(", ", g->out); cgen_module_pointer(g, retained); continue; }
            if (!receiver_available(g, c->module)) {
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, site,
                    "module construction requires an instance of enclosing module '%s'",
                    c->module->declaration->as.declaration.names->as.text.data);
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, c->module->declaration->span,
                    "enclosing module type is declared here");
                g->failed = true;
                return;
            }
            fprintf(g->out, ", euc_self_%zu", c->module->id);
        }
    for (Capture *c = r->captures; c; c = c->next) {
        AggregateStorage *a = cgen_aggregate_storage(g, c->symbol);
        Variable *v = cgen_variable(g, c->symbol);
        if (!a && !v) { cgen_error(g, r->symbol->declaration, "C generation cannot locate module action imports"); break; }
        if (comma) fputs(", ", g->out);
        ModuleInstance *source = environment && cgen_module_environment_supplies(g, cgen_module_place(g, environment).module, c->symbol) ? environment : NULL;
        if (!source && constructing && instance->type_owner &&
            cgen_module_environment_supplies(g, cgen_module_place(g, instance->type_owner).module, c->symbol)) source = instance->type_owner;
        if (!source && constructing) source = cgen_module_capture_source(g, r->module, c->symbol);
        cgen_emit_capture_interface(g, c, source ? c->place : a ? cgen_aggregate_place(g, a) : cgen_native_place(g, v),
            INTERFACE_ARGUMENT, source);
        comma = true;
    }
    for (ModuleCapture *c = r->module_captures; c; c = c->next) {
        if (comma) fputs(", ", g->out);
        cgen_emit_module_capture_interface(g, c->instance, INTERFACE_ARGUMENT, environment);
        comma = true;
    }
    fputs(");\n", g->out);
}

static void module_action_call(Generator *g, Routine *r, ModuleInstance *instance, SourceSpan site)
{
    module_action_call_mode(g, r, instance, site, true);
}

/* Written qualifiers retain the identity inputs of exported aliases even
 * when their physical body belongs to a different, global prototype. */
static bool module_has_contract_context(ModuleNamespace *module, Symbol *formal)
{
    return cgen_module_type_argument(module->type, formal) ||
        (module->definition_key && cgen_module_original_symbol(module->definition_key->prototype) == formal);
}

/* A written qualifier takes precedence over the declaring owner, including
 * its complete ancestry. Keep that DFS order while visiting shared contexts
 * once. The parent indices survive worklist growth and avoid C recursion. */
ModuleNamespace *cgen_module_contract_context(Generator *g, ModuleNamespace *module, Symbol *formal)
{
    if (!module || g->failed) return NULL;
    if (module_has_contract_context(module, formal)) return module;
    typedef struct ContextStep {
        ModuleNamespace *module;
        size_t parent, branch;
    } ContextStep;
    size_t count = 0, capacity = 0, current = SIZE_MAX;
    ContextStep *steps = worklist_reserve(NULL, &capacity, 0, 1, sizeof(*steps));
    ModuleNamespace *result = NULL;
    if (steps) {
        steps[count++] = (ContextStep){.module = module, .parent = SIZE_MAX};
        current = 0;
    } else cgen_error(g, module->type, "out of memory while resolving module contract context");
    while (current != SIZE_MAX && !g->failed) {
        ContextStep *step = &steps[current];
        if (step->branch == 2) { current = step->parent; continue; }
        ModuleNamespace *child = step->branch++ == 0 ?
            step->module->qualifier_namespace : step->module->definition_owner_namespace;
        if (!child) continue;
        bool seen = false;
        for (size_t i = 0; i < count; i++) if (steps[i].module == child) { seen = true; break; }
        if (seen) continue;
        if (module_has_contract_context(child, formal)) { result = child; break; }
        ContextStep *grown = worklist_reserve(steps, &capacity, count, 1, sizeof(*steps));
        if (!grown) {
            cgen_error(g, module->type, "out of memory while resolving module contract context");
            break;
        }
        steps = grown;
        steps[count] = (ContextStep){.module = child, .parent = current};
        current = count++;
    }
    free(steps);
    return result;
}

static AstNode *module_declaring_argument(Generator *g, ModuleNamespace *module, Symbol *formal)
{
    ModuleNamespace *context = cgen_module_contract_context(g, module, formal);
    return context ? cgen_module_type_argument(context->type, formal) : NULL;
}

/* Transparent exporters retain recipes without adding opaque parameters. */
static bool module_identity_contract(Generator *g, ModuleNamespace *module, ModuleContract *contract)
{
    (void)g;
    if (contract->sample && contract->sample->definition_identity) return true;
    /* Only the body and its actual declaring owners contribute opaque
     * inputs. Qualifying reexport namespaces may add transparent recipes. */
    NodeChain chain = {0};
    for (ModuleNamespace *owner = module; node_chain_visit(&chain, owner);
         owner = owner->definition_owner_namespace)
        if (cgen_module_body_argument(owner, contract->formal)) return true;
    return false;
}

static Variable *module_contract_variable(Generator *g, ModuleInstance *source, ModuleContract *contract)
{
    if (!source) return NULL;
    if (contract->sample && contract->sample->definition_identity) {
        if (cgen_environment_capture(cgen_module_place(g, source).module, contract->sample->symbol)) return contract->sample;
        DefinitionKey *key = cgen_module_place(g, source).module->definition_key;
        return key && key->value && cgen_module_original_symbol(key->prototype) == contract->formal &&
            cgen_environment_capture(cgen_module_place(g, source).module, key->value->symbol) ? key->value : NULL;
    }
    AstNode *argument = module_declaring_argument(g, cgen_module_place(g, source).module, contract->formal);
    Variable *v = cgen_module_formal_variable(g, cgen_module_place(g, source).module, contract->input);
    if ((!v || !cgen_environment_capture(cgen_module_place(g, source).module, v->symbol)) && argument)
        v = cgen_variable(g, cgen_module_argument_symbol(argument));
    return v && cgen_environment_capture(cgen_module_place(g, source).module, v->symbol) ? v : NULL;
}

/* A saved type can outlive every constructor slot. Reuse its retained
 * contracts instead of reconstructing inputs from departed activations. */
static void module_restore_contract(Generator *g, ModuleInstance *instance,
    ModuleContract *contract, ModuleInstance **sources, size_t count, SourceSpan site)
{
    bool alternative = false;
    for (size_t k = 0; k < count; k++) {
        ModuleInstance *source = sources[k];
        ModuleContract *saved = source && source != instance ?
            module_contract(cgen_module_place(g, source).module, contract->formal) : NULL;
        if (!saved) continue;
        fputs(alternative ? "else if (" : "if (", g->out);
        cgen_module_pointer(g, source); fprintf(g->out, "->contract_%zu.valid) {\n", saved->id);
        cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu = ", contract->id);
        cgen_module_pointer(g, source); fprintf(g->out, "->contract_%zu;\n", saved->id);
        if (cgen_structured_type_value(contract->type)) {
            cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.value.type = euc_record_type_capture(&", contract->id);
            cgen_module_pointer(g, instance); fputs("->memory, ", g->out);
            cgen_module_pointer(g, source); fprintf(g->out, "->contract_%zu.value.type, ", saved->id);
            cgen_location(g, site); fputs(");\n", g->out);
        }
        fputs("}\n", g->out); alternative = true;
    }
}

/* Type contracts are native values; snapshots and returns copy them inline. */
static void module_initialize_contracts(Generator *g, ModuleInstance *instance, SourceSpan site)
{
    for (ModuleContract *c = cgen_module_place(g, instance).module->contracts; c && !g->failed; c = c->next) {
        if (instance->stored_type) {
            ModuleInstance *source = instance->type_environment;
            module_restore_contract(g, instance, c, &source, 1, site);
            continue;
        }
        bool allocation_inputs = g->allocation_environment &&
            cgen_module_place(g, g->allocation_environment).module == cgen_module_place(g, instance).module;
        ModuleInstance self = {.self = true, .module = instance->parent};
        ModuleInstance *sources[] = {instance->type_environment, instance->type_owner,
            instance->receiver, instance->parent ? &self : NULL,
            g->definition.environment, g->definition.owner};
        if (cgen_structured_type_value(c->type)) {
            AstNode *argument = module_declaring_argument(g, cgen_module_place(g, instance).module, c->formal);
            Symbol *symbol = argument ? cgen_module_argument_symbol(argument) : c->input;
            ModuleInstance *source = NULL;
            bool supplied = allocation_inputs && cgen_call_binding(g, symbol);
            for (size_t k = 0; k < sizeof sources / sizeof *sources && !source && !supplied; k++) {
                ModuleNamespace *module = sources[k] ? cgen_module_place(g, sources[k]).module : NULL;
                for (Capture *capture = module ? module->environment : NULL; capture; capture = capture->next)
                    if (module_contract_formal(capture->symbol) == c->formal) {
                        symbol = capture->symbol; source = sources[k]; break;
                    }
                for (ModuleCapture *capture = module ? module->environment_modules : NULL; capture && !source; capture = capture->next)
                    if (module_contract_formal(capture->instance->symbol) == c->formal) {
                        symbol = capture->instance->symbol; source = sources[k]; break;
                    }
            }
            if (!symbol || (!argument && !source) ||
                (!source && cgen_storage_owner(g, symbol) != g->current &&
                 !cgen_call_binding(g, symbol) &&
                 !cgen_environment_capture(cgen_module_place(g, instance).module, symbol))) {
                module_restore_contract(g, instance, c, sources, sizeof sources / sizeof *sources, site);
                continue;
            }
            AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
            DefinitionContext saved = g->definition;
            if (source) g->definition = (DefinitionContext){source, source};
            RecordEmission emission = cgen_record_emission_begin(g, false);
            size_t value = cgen_record_input_constant(g, &name, &emission.types);
            if (!g->failed) {
                cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.value = euc_constant_%zu;\n", c->id, value);
                cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.value.type = euc_record_type_capture(&", c->id);
                cgen_module_pointer(g, instance); fprintf(g->out, "->memory, euc_constant_%zu.type, ", value);
                cgen_location(g, site); fputs(");\n", g->out);
                cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.valid = true;\n", c->id);
            }
            cgen_record_emission_end(g, &emission);
            g->definition = saved;
            continue;
        }
        Variable *v = NULL;
        AstNode *literal_argument = NULL;
        ModuleInstance *source = NULL;
        if (allocation_inputs) {
            AstNode *argument = module_declaring_argument(g, cgen_module_place(g, instance).module, c->formal);
            Symbol *symbol = argument ? cgen_module_argument_symbol(argument) : c->input;
            if (cgen_call_binding(g, symbol)) v = cgen_variable(g, symbol);
        }
        AstNode *own_argument = module_declaring_argument(g, cgen_module_place(g, instance).module, c->formal);
        if (!v && own_argument) {
            Variable *local = cgen_variable(g, cgen_module_argument_symbol(own_argument));
            AstNode *input = own_argument->as.declaration.value;
            /* Bound declaration inputs precede an enclosing frame whose
             * capture slots may not have been initialized yet. */
            if (local && local->initialized && !local->module && !local->implicit_marker && input &&
                input->kind != AST_ACTUAL && local->owner == g->current) {
                v = local; source = NULL;
            }
        }
        for (size_t k = 0; k < sizeof sources / sizeof *sources && !v && !literal_argument; k++) {
            source = sources[k]; v = module_contract_variable(g, source, c);
            AstNode *a = source ? module_declaring_argument(g, cgen_module_place(g, source).module, c->formal) : NULL;
            if (!v && a && constant_classify(a->as.declaration.value, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST)
                literal_argument = a;
        }
        if (!v && !literal_argument) {
            source = NULL;
            /* ItsType reuses the value's saved input frames, not the local
             * constructor slots which originally supplied those frames. */
            ModuleInstance *retained = instance->type_environment;
            for (ModuleCapture *input = retained ? cgen_module_place(g, retained).module->type_captures : NULL;
                input && !source; input = input->next)
                if (cgen_module_environment_supplies(g, cgen_module_place(g, input->instance).module, c->input)) {
                    AstNode use = {.span = site};
                    source = cgen_module_field_receiver(g, input->instance, retained, MODULE_TYPE_ENV, &use);
                }
            if (!source) source = cgen_module_capture_source(g, cgen_module_place(g, instance).module, c->input);
            v = module_contract_variable(g, source, c);
        }
        if (!v && !literal_argument && g->current)
            for (Capture *capture = g->current->captures; capture; capture = capture->next) {
                /* Only substituted actuals provide storage for type formals. */
                if (capture->symbol->kind == SYMBOL_PARAMETER && capture->symbol->scope->kind == SCOPE_PROTOTYPE) continue;
                if (module_contract_formal(capture->symbol) == c->formal ||
                    ((c->sample && c->sample->definition_identity) && capture->symbol == c->input)) {
                    v = cgen_variable(g, capture->symbol); source = NULL; break;
                }
            }
        if (literal_argument) own_argument = literal_argument;
        if (!v && own_argument) {
            Symbol *symbol = cgen_module_argument_symbol(own_argument);
            if (cgen_storage_owner(g, symbol) == g->current || cgen_call_binding(g, symbol) ||
                cgen_environment_capture(cgen_module_place(g, instance).module, symbol)) {
                v = cgen_variable(g, symbol); source = NULL;
            }
        }
        if (!v && c->sample && c->sample->definition_identity &&
            cgen_environment_capture(cgen_module_place(g, instance).module, c->sample->symbol)) { v = c->sample; source = NULL; }
        if (!v && c->sample && c->sample->definition_identity) {
            ModuleNamespace *context = cgen_module_contract_context(g, cgen_module_place(g, instance).module, c->formal);
            if (context && context->definition_key) v = context->definition_key->value;
        }
        bool literal = !v && own_argument && constant_classify(own_argument->as.declaration.value,
            &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST;
        if (!v && !literal) {
            module_restore_contract(g, instance, c, sources, sizeof sources / sizeof *sources, site);
            continue; /* Other opaque aliases can share this physical layout. */
        }
        DefinitionContext saved = g->definition;
        g->definition = (DefinitionContext){source, source};
        AstNode name = {.kind = AST_NAME, .symbol = v ? v->symbol : NULL,
            .scope = v ? v->symbol->scope : own_argument->scope, .span = site};
        size_t value;
        bool is_unsigned;
        if (literal) {
            value = cgen_expression(g, own_argument->as.declaration.value); is_unsigned = g->last_unsigned;
        } else if (v->definition_identity) {
            value = ++g->serial; is_unsigned = true;
            fprintf(g->out, "const uint64_t euc_t_%zu = ", value);
            if (source) { cgen_module_pointer(g, source); fprintf(g->out, "->definition_%zu", v->id); }
            else {
                CallBinding *bound = cgen_call_binding(g, v->symbol);
                if (bound && bound->value) fprintf(g->out, "euc_t_%zu", bound->value);
                else cgen_variable_value(g, v);
            }
            fputs(";\n", g->out);
        } else if (source) {
            Variable *view = malloc(sizeof(*view));
            if (!view) { cgen_error(g, &name, "out of memory while reading a saved module input"); break; }
            *view = *v;
            view->module = cgen_module_place(g, source).module; view->receiver = source;
            view->symbol = NULL; view->reference = view->readonly = view->environment = true;
            view->write_hook = 0;
            view->next = g->variables; g->variables = view;
            value = cgen_read_storage(g, view, &name, v->type, ++g->serial);
            is_unsigned = g->last_unsigned;
        } else { value = cgen_expression(g, &name); is_unsigned = g->last_unsigned; }
        g->definition = saved;
        if (c->type.kind == TYPE_SET) {
            cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.value = euc_t_%zu;\n", c->id, value);
            cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu.valid = true;\n", c->id);
            continue;
        }
        cgen_module_pointer(g, instance); fprintf(g->out, "->contract_%zu = (EucTypeArgument){(uint64_t)euc_t_%zu, ", c->id, value);
        if (is_unsigned || (v ? v->type.kind : semantic_expression_type(g->context,
            own_argument->as.declaration.type).kind) != TYPE_INTEGER) fputs("false", g->out);
        else fprintf(g->out, "euc_t_%zu < 0", value);
        fputs(", true};\n", g->out);
    }
}

void cgen_module_prepare_external(Generator *g, ModuleInstance *instance, SourceSpan site)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    instance->context = cgen_prepare_reference_context(g, instance, site);
    module_initialize_contracts(g, instance, site);
    if (!g->failed) module_action_call_mode(g, module->initial.routine, instance, site, false);
}

void cgen_module_activate_external(Generator *g, ModuleInstance *instance)
{
    module_invariant_live(g, cgen_module_place(g, instance).module, instance, true);
}

void cgen_module_initialize(Generator *g, ModuleNamespace *module, ModuleInstance *instance, SourceSpan site, size_t origin)
{
    instance->context = cgen_prepare_reference_context(g, instance, site);
    if (g->failed) return;
    if (g->checks) {
        cgen_module_pointer(g, instance); fputs("->reference_origin = ", g->out);
        if (origin) fprintf(g->out, "euc_origin_%zu", origin);
        else if (instance->value_array)
            cgen_reference_origin(g, cgen_aggregate_place(g, instance->value_array));
        else if (instance->parent) {
            if (instance->receiver) cgen_module_pointer(g, instance->receiver);
            else fprintf(g->out, "euc_self_%zu", instance->parent->id);
            fputs("->reference_origin", g->out);
        } else fputs("(EucReferenceOrigin){0}", g->out);
        fputs(";\n", g->out);
        if (module->memory) {
            cgen_module_pointer(g, instance); fputs("->memory.reference_origin = ", g->out);
            cgen_module_pointer(g, instance); fputs("->reference_origin;\n", g->out);
        }
    }
    cgen_module_pointer(g, instance); fputs("->managed_memory = false;\n", g->out);
    if (module->record_component) { cgen_module_pointer(g, instance); fputs("->native_retired = false;\n", g->out); }
    module_initialize_contracts(g, instance, site);
    if (g->write_hooks) {
        cgen_module_pointer(g, instance); fputs("->assignment_binding = (EucInvariantBinding){0};\n", g->out);
        if (module->invariant.routine) {
            cgen_module_pointer(g, instance);
            fprintf(g->out, "->assignment_binding.owner = (EucInvariant){euc_w_%zu, ", cgen_module_write_check(g, module, instance));
            cgen_module_pointer(g, instance); fputs("};\n", g->out);
        }
        if (instance->parent && cgen_module_exports(instance->parent, instance->symbol)) {
            cgen_module_pointer(g, instance); fputs("->assignment_binding.source = (EucInvariant){euc_invariant_binding_check, &", g->out);
            if (instance->receiver) cgen_module_pointer(g, instance->receiver);
            else fprintf(g->out, "euc_self_%zu", instance->parent->id);
            fputs("->assignment_binding};\n", g->out);
        }
    }
    module_action_call(g, module->initial.routine, instance, site);
    module_invariant_live(g, module, instance, true);
    module_invariant_call(g, module, instance, site, "after initialization");
}

/* Construct a transaction only when a stored field needs reference updates. */
void cgen_begin_reference_transfer(Generator *g, size_t *transfer)
{
    if (*transfer) return;
    g->uses_collection_runtime = true;
    *transfer = ++g->serial;
    cgen_reference_declaration(g, *transfer);
}

static void module_shared_references(Generator *g, ModuleInstance *instance,
    size_t *transfer, bool add, SourceSpan site)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    for (Capture *c = module->environment; c; c = c->next) {
        size_t id = cgen_shared_capture_id(c);
        if (id) {
            cgen_begin_reference_transfer(g, transfer);
            fputs("euc_shared_binding_transfer(", g->out); cgen_module_pointer(g, instance);
            fprintf(g->out, "->shared_hold_%zu, &euc_transfer_%zu, %s, ",
                id, *transfer, add ? "true" : "false");
            cgen_location(g, site); fputs(");\n", g->out);
        }
    }
    for (ModuleCapture *c = module->environment_modules; c; c = c->next)
        if (c->instance->shared_binding) {
            cgen_begin_reference_transfer(g, transfer);
            fputs("euc_shared_binding_transfer(", g->out); cgen_module_pointer(g, instance);
            fprintf(g->out, "->shared_module_hold_%zu, &euc_transfer_%zu, %s, ",
                c->instance->id, *transfer, add ? "true" : "false");
            cgen_location(g, site); fputs(");\n", g->out);
        }
}

void cgen_module_array_references(Generator *g, AggregateStorage *array,
    size_t transfer, bool add, SourceSpan site, size_t depth)
{
    AstNode use = {.span = site, .scope = array->symbol ? array->symbol->scope : NULL};
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
    if (module->shared_contexts && (array->layout.dynamic || !array->layout.count)) {
        fputs("if (!(", g->out); cgen_array_count(g, &array->layout); fputs(")) {\n", g->out);
        size_t empty = ++g->serial;
        fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", empty);
        ModuleArrayElementView *type = module_array_value_view(g, array, empty, &use);
        if (type) module_shared_references(g, &type->instance, &transfer, add, site);
        fputs("}\n", g->out);
    }
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *element = module_array_value_view(g, array, index, &use);
    if (element) cgen_module_value_references(g, &element->instance, transfer, add, site, depth + 1);
    fputs("}\n", g->out);
}

/* Prepared for one concrete operation, after receiver specialization. The
 * plan borrows stable storage views; it never caches evaluated receivers. */
typedef enum ModuleComponentKind {
    MODULE_COMPONENT_SCALAR, MODULE_COMPONENT_AGGREGATE,
    MODULE_COMPONENT_ARRAY, MODULE_COMPONENT_CHILD, MODULE_COMPONENT_BINDING
} ModuleComponentKind;

enum ModuleComponentReferences {
    COMPONENT_COLLECTION = 1, COMPONENT_POINTER = 2,
    COMPONENT_AGGREGATE = 4, COMPONENT_CONSTANT_ARRAY = 8
};

typedef struct ModuleComponent {
    ModuleComponentKind kind;
    AstNode *name;
    Variable *scalar;
    AggregateStorage *aggregate;
    ModuleNamespace *element;
    ModuleInstance *child;
    ModuleBindingOwner *binding;
    unsigned references;
    bool variable, own_aggregate, variable_array_references;
} ModuleComponent;

typedef struct ModuleComponentPlan {
    ModuleComponent *items;
    ModuleInstance **children;
    ModuleBindingOwner *bindings;
    size_t count, child_count;
} ModuleComponentPlan;

static void dispose_module_components(ModuleComponentPlan *plan)
{
    free(plan->items); free(plan->children);
}

static ModuleComponent prepare_module_component(Generator *g, ModuleNamespace *module, AstNode *name)
{
    ModuleComponent component = {.name = name};
    if (name->kind == AST_BINDING) {
        component.kind = MODULE_COMPONENT_BINDING;
        for (ModuleBindingOwner *owner = module->binding_owners; owner; owner = owner->next)
            if (owner->binding == name) { component.binding = owner; break; }
        return component;
    }
    component.variable = name->symbol->declaration->kind == AST_VAR_DECL;
    component.scalar = cgen_variable(g, name->symbol);
    component.aggregate = cgen_aggregate_storage(g, name->symbol);
    component.child = cgen_module_instance(g, name->symbol);
    Variable *value = component.scalar;
    if (value && value->module == module && !value->environment && !value->reference) {
        if (value->type.kind == TYPE_COLLECTION) component.references |= COMPONENT_COLLECTION;
        if (cgen_tracked_pointer(g, value->type)) component.references |= COMPONENT_POINTER;
    }
    AggregateStorage *aggregate = component.aggregate;
    component.element = aggregate ? cgen_array_module_namespace(g, cgen_array_element_type(g, &aggregate->layout)) : NULL;
    component.own_aggregate = aggregate && aggregate->module == module && !aggregate->binding;
    bool tracked = component.own_aggregate && component.element && cgen_contains_tracked_pointers(g, component.element->type);
    if (component.own_aggregate) {
        if (!component.variable && tracked) component.references |= COMPONENT_CONSTANT_ARRAY;
        if (cgen_aggregate_tracks_pointers(g, aggregate)) component.references |= COMPONENT_AGGREGATE;
    }
    component.variable_array_references = component.variable && tracked;
    component.kind = component.child ? MODULE_COMPONENT_CHILD :
        aggregate ? (component.element ? MODULE_COMPONENT_ARRAY : MODULE_COMPONENT_AGGREGATE) : MODULE_COMPONENT_SCALAR;
    return component;
}

static AstNode *module_component_names(AstNode *declaration)
{
    if (declaration->kind == AST_BIND_DECL) return declaration->as.list.items;
    return declaration->kind == AST_VAR_DECL || declaration->kind == AST_CONST_DECL ?
        declaration->as.declaration.names : NULL;
}

static ModuleComponentPlan prepare_module_components(Generator *g, ModuleInstance *instance)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    ModuleComponentPlan plan = {.bindings = module->binding_owners};
    for (AstNode *decl = module->type->as.type_form.members; decl; decl = decl->next) {
        AstNode *names = module_component_names(decl);
        for (AstNode *name = names; name; name = name->next) plan.count++;
        for (ModuleBindingOwner *owner = plan.bindings; owner; owner = owner->next)
            if (owner->declaration == decl) plan.count++;
    }
    for (ModuleInstance *child = g->instances; child; child = child->next)
        if (child->parent == module && child->symbol && !child->reference) plan.child_count++;
    if (plan.count) plan.items = calloc(plan.count, sizeof(*plan.items));
    if (plan.child_count) plan.children = calloc(plan.child_count, sizeof(*plan.children));
    if ((plan.count && !plan.items) || (plan.child_count && !plan.children)) {
        cgen_error(g, module->type, "out of memory while preparing module components");
        return plan;
    }
    DefinitionContext saved = g->definition;
    g->definition = (DefinitionContext){instance, instance};
    size_t index = 0;
    for (AstNode *decl = module->type->as.type_form.members; decl && !g->failed; decl = decl->next) {
        for (ModuleBindingOwner *owner = plan.bindings; owner; owner = owner->next)
            if (owner->declaration == decl)
                plan.items[index++] = (ModuleComponent){.kind = MODULE_COMPONENT_BINDING,
                    .name = decl->as.declaration.names, .binding = owner};
        AstNode *names = module_component_names(decl);
        for (AstNode *name = names; name && !g->failed; name = name->next)
            plan.items[index++] = prepare_module_component(g, module, name);
    }
    index = 0;
    for (ModuleInstance *child = g->instances; child; child = child->next)
        if (child->parent == module && child->symbol && !child->reference) plan.children[index++] = child;
    g->definition = saved;
    return plan;
}

/* The component plan fixes direct-child and array order before creating views.
 * Frames are individually allocated because descendants borrow their state. */
typedef struct OwnedModuleFrame {
    struct OwnedModuleFrame *parent;
    ModuleInstance *instance;
    ModuleComponentPlan plan;
    DefinitionContext saved;
    size_t child, item;
    unsigned state;
    bool close_loop;
} OwnedModuleFrame;

typedef struct OwnedModuleWalk { OwnedModuleFrame *top; bool tracked_arrays; } OwnedModuleWalk;

static bool owned_module_push(Generator *g, OwnedModuleWalk *walk, ModuleInstance *instance,
    AstNode *site, bool close_loop)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    for (OwnedModuleFrame *p = walk->top; p; p = p->parent)
        if (cgen_module_place(g, p->instance).module == module) {
            cgen_error(g, site, "cyclic owned module component path"); return false;
        }
    OwnedModuleFrame *frame = calloc(1, sizeof(*frame));
    if (!frame) { cgen_error(g, site, "out of memory while traversing owned modules"); return false; }
    *frame = (OwnedModuleFrame){.parent = walk->top, .instance = instance,
        .plan = prepare_module_components(g, instance), .close_loop = close_loop};
    walk->top = frame;
    return !g->failed;
}

static void owned_module_pop(OwnedModuleWalk *walk)
{
    OwnedModuleFrame *frame = walk->top;
    walk->top = frame->parent;
    dispose_module_components(&frame->plan);
    free(frame);
}

static ModuleFieldEvent owned_module_next(Generator *g, OwnedModuleWalk *walk, AstNode *site)
{
    if (walk->top && walk->top->state == 2) owned_module_pop(walk);
    while (walk->top && !g->failed) {
        OwnedModuleFrame *frame = walk->top;
        if (!frame->state) { frame->state = 1; return MODULE_FIELD_ENTER; }
        ModuleInstance *child = NULL;
        bool loop = false;
        if (frame->child < frame->plan.child_count) {
            child = cgen_module_field_receiver(g, frame->plan.children[frame->child++],
                frame->instance, MODULE_CHILD, site);
        } else {
            while (frame->item < frame->plan.count) {
                ModuleComponent *component = &frame->plan.items[frame->item++];
                if (walk->tracked_arrays ? !component->variable_array_references :
                    (!component->variable || !component->own_aggregate || !component->element)) continue;
                AggregateStorage *array = module_aggregate_view(g, component->name,
                    component->aggregate, frame->instance, NULL);
                if (!array) break;
                size_t index = ++g->serial;
                fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
                cgen_array_count(g, &array->layout);
                fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
                ModuleArrayElementView *element = module_array_value_view(g, array, index, site);
                child = element ? &element->instance : NULL;
                loop = true;
                break;
            }
            if (!child && !loop) { frame->state = 2; return MODULE_FIELD_LEAVE; }
        }
        if (child && owned_module_push(g, walk, child, site, loop)) continue;
        if (loop) fputs("}\n", g->out);
        if (g->failed) break;
    }
    return MODULE_FIELD_END;
}

static void owned_module_dispose(OwnedModuleWalk *walk)
{
    while (walk->top) owned_module_pop(walk);
}

/* One declaration contributes ownership in both snapshot transactions and
 * ordered destruction. Keep the actual reference traversal identical. */
static void module_component_references(Generator *g, ModuleInstance *instance,
    const ModuleComponent *component, size_t *transfer, bool add, SourceSpan site)
{
    AstNode *name = component->name;
    DefinitionContext saved = g->definition;
    g->definition = (DefinitionContext){instance, instance};
    Variable *value = component->scalar;
    if (component->references & COMPONENT_COLLECTION) {
        Variable selected = *value; selected.receiver = instance;
        cgen_begin_reference_transfer(g, transfer);
        fputs("if (", g->out); cgen_initialized_value(g, &selected);
        fputs(" && (", g->out); cgen_variable_address(g, &selected); fputs(")->definition) {\n", g->out);
        fputs("euc_shared_binding_transfer((", g->out); cgen_variable_address(g, &selected);
        fprintf(g->out, ")->definition->context, &euc_transfer_%zu, %s, ", *transfer, add ? "true" : "false");
        cgen_location(g, site); fputs(");\n}\n", g->out);
    }
    if (component->references & COMPONENT_POINTER) {
        cgen_begin_reference_transfer(g, transfer);
        Variable selected = *value; selected.receiver = instance;
        fputs("if (", g->out); cgen_initialized_value(g, &selected);
        fprintf(g->out, ") euc_collection_reference_change(&euc_transfer_%zu, ", *transfer);
        cgen_variable_value(g, &selected); fprintf(g->out, ", %s, ", add ? "true" : "false");
        cgen_location(g, site); fputs(");\n", g->out);
    }
    AggregateStorage *aggregate = component->aggregate;
    if (component->references & COMPONENT_CONSTANT_ARRAY) {
        AggregateStorage *selected = module_aggregate_view(g, name, aggregate, instance, NULL);
        if (selected) {
            cgen_begin_reference_transfer(g, transfer);
            cgen_module_array_references(g, selected, *transfer, add, site, 0);
        }
    }
    if (component->references & COMPONENT_AGGREGATE) {
        AggregateStorage *selected = module_aggregate_view(g, name, aggregate, instance, NULL);
        if (selected) {
            AggregateStorage view = cgen_aggregate_runtime_view(g, selected, name);
            cgen_begin_reference_transfer(g, transfer);
            cgen_reference_value_change(g, *transfer, &view, add, site);
        }
    }
    g->definition = saved;
}

static void module_binding_references(Generator *g, ModuleInstance *instance,
    ModuleBindingOwner *owner, size_t *transfer, bool add, SourceSpan site)
{
    cgen_begin_reference_transfer(g, transfer);
    if (owner->context) {
        fputs("euc_shared_binding_change(", g->out); cgen_module_pointer(g, instance);
        fprintf(g->out, "->bound_context_%zu, &euc_transfer_%zu, %s);\n", owner->id, *transfer, add ? "true" : "false");
    } else {
        fprintf(g->out, "euc_collection_reference_change(&euc_transfer_%zu, ", *transfer);
        cgen_module_pointer(g, instance); fprintf(g->out, "->bound_object_%zu, %s, ", owner->id, add ? "true" : "false");
        cgen_location(g, site); fputs(");\n", g->out);
    }
}

/* Copies gather every field before publishing the net reference changes.
 * Declared values release these same components in reverse construction order. */
static void module_field_references(Generator *g, ModuleInstance *instance,
    const ModuleComponentPlan *plan, size_t *transfer, bool add, SourceSpan site)
{
    module_shared_references(g, instance, transfer, add, site);
    for (ModuleBindingOwner *owner = plan->bindings; owner; owner = owner->next)
        module_binding_references(g, instance, owner, transfer, add, site);
    for (size_t i = 0; i < plan->count && !g->failed; i++)
        if (plan->items[i].kind != MODULE_COMPONENT_BINDING)
            module_component_references(g, instance, &plan->items[i], transfer, add, site);
}

static void release_module_components(Generator *g, ModuleInstance *instance,
    const ModuleComponentPlan *plan, SourceSpan site)
{
    size_t transfer = 0;
    module_field_references(g, instance, plan, &transfer, false, site);
    if (transfer) {
        fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
        cgen_location(g, site); fputs(");\n", g->out);
    }
}

static void module_release_values(Generator *g, ModuleInstance *instance, SourceSpan site)
{
    ModuleComponentPlan plan = prepare_module_components(g, instance);
    if (!g->failed) release_module_components(g, instance, &plan, site);
    dispose_module_components(&plan);
}

/* Snapshots own their stored fields and children. Declared modules finalize
 * their children separately, using the same field visitor for their values. */
void cgen_module_value_references(Generator *g, ModuleInstance *instance,
    size_t transfer, bool add, SourceSpan site, size_t depth)
{
    (void)depth;
    AstNode use = {.span = site};
    DefinitionContext saved = g->definition;
    OwnedModuleWalk walk = {.tracked_arrays = true};
    owned_module_push(g, &walk, instance, &use, false);
    ModuleFieldEvent event;
    while (!g->failed && (event = owned_module_next(g, &walk, &use)) != MODULE_FIELD_END) {
        OwnedModuleFrame *frame = walk.top;
        if (event == MODULE_FIELD_ENTER) {
            module_field_references(g, frame->instance, &frame->plan, &transfer, add, site);
            frame->saved = g->definition;
            g->definition = (DefinitionContext){frame->instance, frame->instance};
        } else {
            g->definition = frame->saved;
            if (frame->close_loop) fputs("}\n", g->out);
        }
    }
    g->definition = saved;
    owned_module_dispose(&walk);
}

void cgen_release_owned_module(Generator *g, ModuleInstance *value, SourceSpan site)
{
    bool temporary = value->result && value->result_site;
    if (temporary) fprintf(g->out, "if (euc_result_owned_%zu) {\n", value->id);
    size_t transfer = ++g->serial;
    cgen_reference_declaration(g, transfer);
    cgen_module_value_references(g, value, transfer, false, site, 0);
    fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
    cgen_location(g, site); fputs(");\n", g->out);
    if (temporary) fprintf(g->out, "euc_result_owned_%zu = false;\n}\n", value->id);
}

/* Snapshots share lexical finalization order with declared module variables,
 * but own neither user final actions nor the source frame's memory scope. */
void cgen_register_module_snapshot(Generator *g, ModuleInstance *value, AstNode *site)
{
    ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
    if (!cleanup) { cgen_error(g, site, "out of memory while registering module snapshot ownership"); return; }
    value->snapshot = true;
    *cleanup = (ModuleCleanup){.order = ++g->serial, .instance = value, .next = g->cleanup->modules,
        .next_allocated = g->module_cleanups};
    g->module_cleanups = cleanup; g->cleanup->modules = cleanup;
}

void cgen_register_module_array_cleanup(Generator *g, AggregateStorage *value, AstNode *site, bool snapshot)
{
    ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
    if (!cleanup) { cgen_error(g, site, "out of memory while registering module array cleanup"); return; }
    *cleanup = (ModuleCleanup){.order = ++g->serial, .array = value, .snapshot = snapshot,
        .next = g->cleanup->modules, .next_allocated = g->module_cleanups};
    g->module_cleanups = cleanup; g->cleanup->modules = cleanup;
}

/* Saved contexts have a separate graph lifetime. Every owned capture needs
 * a stable shared binding before its enclosing value can be copied. */
static bool module_owned_context_invalid(Generator *g, ModuleNamespace *module, void *data)
{
    AstNode *site = data;
    for (Capture *c = module->environment; c && !g->failed; c = c->next) {
        /* Writable imports borrow the variable cell, not its current value. */
        if (c->writable || (module->record_component && cgen_native_borrowed_input(c->symbol))) continue;
        bool owned = c->place.kind == VALUE_NATIVE ? cgen_tracked_pointer(g, c->place.type.semantic) :
            c->place.kind == VALUE_AGGREGATE && (cgen_aggregate_tracks_pointers(g, c->place.storage.aggregate) ||
                cgen_module_array_tracks_pointers(g, c->place.storage.aggregate));
        AstNode name = {.kind = AST_NAME, .symbol = c->symbol, .scope = site->scope, .span = site->span};
        bool shared = cgen_shared_capture_id(c) != 0;
        if (shared && c->place.kind == VALUE_AGGREGATE) {
            AggregateStorage *a = c->place.storage.aggregate;
            ExpressionType element = cgen_array_element_type(g, &a->layout);
            RecordLayout *layout = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, site) : NULL;
            for (RecordDependency *d = layout ? layout->dependencies : NULL; d; d = d->next)
                if (cgen_contains_tracked_pointers(g, d->name) && !d->shared &&
                    constant_evaluate(d->name, &g->context->diagnostics).kind != CONSTANT_NIL) {
                    cgen_error(g, site, "C generation does not yet support owned references in saved record initializer contexts");
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, d->name->symbol->span,
                        "initializer dependency '%s' is declared here", d->name->symbol->name);
                    return true;
                }
        }
        if (owned && !shared && constant_evaluate(&name, &g->context->diagnostics).kind != CONSTANT_NIL) {
            cgen_error(g, site, "C generation does not yet support owned pointer module contexts");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                c->symbol ? c->symbol->span : module->type->span,
                "captured value '%s' requires saved reference ownership", c->symbol ? c->symbol->name : "<unnamed>");
            return true;
        }
    }
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c; c = c->next)
            if (!c->instance->shared_binding && !c->definition_only && !c->borrowed && (c->instance->owner || c->instance->parent) &&
                cgen_contains_tracked_pointers(g, cgen_module_place(g, c->instance).module->type)) {
                cgen_error(g, site, "C generation does not yet support owned pointer module contexts");
                Symbol *symbol = c->instance->symbol;
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                    symbol ? symbol->span : cgen_module_place(g, c->instance).module->type->span,
                    "captured module '%s' requires saved reference ownership", symbol ? symbol->name : "<unnamed>");
                return true;
            }
    return g->failed;
}

bool cgen_check_owned_module_contexts(Generator *g, ModuleNamespace *module, AstNode *site, size_t depth)
{
    (void)depth;
    return !cgen_module_tree_test(g, module, module_owned_context_invalid, site);
}

static void module_result_release(Generator *g, ModuleInstance *instance, SourceSpan site, size_t depth, bool references)
{
    (void)depth;
    AstNode use = {.span = site};
    OwnedModuleWalk walk = {0};
    owned_module_push(g, &walk, instance, &use, false);
    ModuleFieldEvent event;
    while (!g->failed && (event = owned_module_next(g, &walk, &use)) != MODULE_FIELD_END) {
        if (event != MODULE_FIELD_LEAVE) continue;
        OwnedModuleFrame *frame = walk.top;
        ModuleInstance *instance = frame->instance;
        module_invariant_live(g, cgen_module_place(g, instance).module, instance, false);
        if (references) release_module_components(g, instance, &frame->plan, site);
        if (cgen_module_place(g, instance).module->memory) {
            fputs("if (!", g->out); cgen_module_pointer(g, instance);
            fputs("->managed_memory) euc_memory_release(&", g->out); cgen_module_pointer(g, instance);
            fputs("->memory);\n", g->out);
        }
        if (frame->close_loop) fputs("}\n", g->out);
    }
    owned_module_dispose(&walk);
}

void cgen_module_finalize(Generator *g, ModuleNamespace *module, ModuleInstance *instance, SourceSpan site)
{
    if (instance->snapshot) {
        if (instance->shared_binding)
            fprintf(g->out, "euc_shared_binding_release(euc_binding_%zu);\neuc_binding_%zu = NULL;\n",
                instance->id, instance->id);
        else cgen_release_owned_module(g, instance, site);
        return;
    }
    bool temporary = instance->result && instance->result_site;
    if (temporary) {
        fprintf(g->out, "if (euc_result_live_%zu) {\n", instance->id);
        bool tracked = cgen_contains_tracked_pointers(g, module->type);
        if (tracked) cgen_release_owned_module(g, instance, site);
        module_result_release(g, instance, site, 0, !tracked);
        fprintf(g->out, "euc_result_live_%zu = false;\n}\n", instance->id);
        return;
    }
    module_invariant_call(g, module, instance, site, "before finalization");
    module_invariant_live(g, module, instance, false);
    if (module->final.routine) {
        module_action_call(g, module->final.routine, instance, site);
        /* The final routine has already retired own fields and bindings.
         * Definition imports were constructed first and remain until now. */
        size_t transfer = 0;
        module_shared_references(g, instance, &transfer, false, site);
        if (transfer) {
            fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
            cgen_location(g, site); fputs(");\n", g->out);
        }
    } else module_release_values(g, instance, site);
    if (module->memory) {
        fputs("if (!", g->out); cgen_module_pointer(g, instance);
        fputs("->managed_memory) euc_memory_release(&", g->out); cgen_module_pointer(g, instance);
        fputs("->memory);\n", g->out);
    }
}

/* Module arrays own native frames. Their actions follow manual 6.2.3.4. */
void cgen_module_array_initialize(Generator *g, AggregateStorage *array)
{
    ModuleInstance *element = NULL;
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->array_symbol == array->symbol) { element = i; break; }
    if (!element) { cgen_error(g, g->context->program, "C generation cannot locate module array construction context"); return; }
    element->module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
    AstNode *type_receiver = array->element_type ? NULL :
        cgen_type_component_receiver(array->symbol->declaration->as.declaration.type, "ItsType");
    ModuleInstance *component = array->element_type ? array->element_type :
        type_receiver ? NULL : cgen_module_component_source(g, element->array_type);
    if (type_receiver || component) {
        ModuleInstance *type = component;
        if (!type) {
            AggregateStorage *source = cgen_aggregate_value(g, type_receiver);
            if (!source) return;
            type = cgen_module_stored_type_source(g, source, type_receiver);
            if (!type) return;
        }
        element->module = cgen_module_place(g, type).module;
        element->context = cgen_module_place(g, type).context;
        element->type_environment = type;
        element->type_owner = cgen_module_place(g, element).module->owner_receiver.instance ?
            cgen_module_field_receiver(g, cgen_module_place(g, element).module->owner_receiver.instance, type, MODULE_TYPE_ENV,
                type_receiver ? type_receiver : element->array_type) : type;
    } else cgen_module_definition(g, cgen_module_place(g, element).module->type, array->symbol->declaration);
    if (element->type_receiver && !type_receiver && !component) {
        ModuleInstance *owner = cgen_module_type_owner(g, element->array_type);
        if (!owner) { if (!g->failed) cgen_error(g, element->type_receiver, "module array type requires an addressable defining instance"); return; }
        ModuleInstance *saved = calloc(1, sizeof(*saved));
        if (!saved) { cgen_error(g, element->type_receiver, "out of memory while retaining a module array type receiver"); return; }
        *saved = (ModuleInstance){.module = cgen_module_place(g, owner).module, .reference = true,
            .context = cgen_module_place(g, owner).context, .identity = cgen_module_place(g, owner).identity,
            .owner = g->current, .id = ++g->serial, .next = g->instances};
        g->instances = saved;
        fprintf(g->out, "EucModule_%zu *euc_m_%zu = ", cgen_module_place(g, saved).module->id, saved->id);
        cgen_module_pointer(g, owner); fprintf(g->out, ";\n(void)euc_m_%zu;\n", saved->id);
        element->type_owner = saved;
        element->type_environment = cgen_module_type_environment(g, element->array_type, NULL);
    }
    /* Empty arrays retain a type environment in their reserved physical slot.
     * The constructor's environment path runs no field or element actions. */
    if (array->layout.dynamic || !array->layout.count) {
        fputs("if (!(", g->out); cgen_array_count(g, &array->layout);
        fprintf(g->out, ")) {\nEucModule_%zu *euc_m_%zu = &euc_a_%zu[0];\n",
            cgen_module_place(g, element).module->id, element->id, array->id);
        fprintf(g->out, "*euc_m_%zu = (EucModule_%zu){0};\n", element->id, cgen_module_place(g, element).module->id);
        cgen_module_prepare_external(g, element, array->symbol->span);
        fputs("}\n", g->out);
    }
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_index_%zu = 0; euc_module_index_%zu < ", index, index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; ++euc_module_index_%zu) {\nEucModule_%zu *euc_m_%zu = &euc_a_%zu[euc_module_index_%zu];\n",
        index, cgen_module_place(g, element).module->id, element->id, array->id, index);
    size_t origin = g->checks ? ++g->serial : 0;
    if (origin) {
        fprintf(g->out, "const EucReferenceOrigin euc_origin_%zu = ", origin);
        cgen_reference_origin(g, cgen_aggregate_place(g, array)); fputs(";\n", g->out);
    }
    cgen_module_initialize(g, cgen_module_place(g, element).module, element, array->symbol->span, origin);
    if (g->write_hooks) {
        cgen_module_pointer(g, element); fputs("->assignment_binding.source = ", g->out);
        cgen_write_hook_value(g, cgen_aggregate_place(g, array)); fputs(";\n", g->out);
    }
    fputs("}\n", g->out);
    if (array->module || (array->symbol && array->symbol->kind == SYMBOL_RESULT)) return;
    ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
    if (!cleanup) { cgen_error(g, array->symbol->declaration, "out of memory while preparing module array cleanup"); return; }
    *cleanup = (ModuleCleanup){.order = ++g->serial, .array = array, .next = g->cleanup->modules, .next_allocated = g->module_cleanups};
    g->module_cleanups = cleanup; g->cleanup->modules = cleanup;
}

void cgen_module_array_finalize(Generator *g, AggregateStorage *array, SourceSpan site)
{
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
    if (module->shared_contexts && (array->layout.dynamic || !array->layout.count)) {
        fputs("if (!(", g->out); cgen_array_count(g, &array->layout); fputs(")) {\n", g->out);
        size_t index = ++g->serial, transfer = 0;
        fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", index);
        AstNode use = {.span = site};
        ModuleArrayElementView *type = module_array_value_view(g, array, index, &use);
        if (type) {
            module_shared_references(g, &type->instance, &transfer, false, site);
            if (transfer) {
                fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
                cgen_location(g, site); fputs(");\n", g->out);
            }
            fputs("euc_memory_release(&", g->out); cgen_module_pointer(g, &type->instance); fputs("->memory);\n", g->out);
        }
        fputs("}\n", g->out);
    }
    if (!module->final.routine && !module->memory && !module->invariant.routine &&
        !cgen_contains_tracked_pointers(g, module->type)) return;
    ModuleInstance element = {.module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout)),
        .reference = true, .owner = g->current, .id = ++g->serial};
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_index_%zu = ", index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; euc_module_index_%zu > 0; --euc_module_index_%zu) {\n"
        "EucModule_%zu *euc_m_%zu = &euc_a_%zu[euc_module_index_%zu - 1];\n",
        index, index, cgen_module_place(g, &element).module->id, element.id, array->id, index);
    fprintf(g->out, "(void)euc_m_%zu;\n", element.id);
    if (array->temporary && cgen_module_array_tracks_pointers(g, array))
        module_result_release(g, &element, site, 0, false);
    else cgen_module_finalize(g, cgen_module_place(g, &element).module, &element, site);
    fputs("}\n", g->out);
}

/* The user final action runs first. Each own component then retires at its
 * declaration's reverse construction position; imports remain available. */
void cgen_module_finalize_components(Generator *g, ModuleNamespace *module)
{
    ModuleInstance self = {.module = module, .self = true};
    ModuleComponentPlan plan = prepare_module_components(g, &self);
    SourceSpan site = cgen_scope_end(module->type->span);
    bool collections = cgen_contains_owned_values(g, module->type, OWNED_COLLECTION_STATE);
    for (size_t i = plan.count; i && !g->failed; i--) {
        const ModuleComponent *component = &plan.items[i - 1];
        size_t transfer = 0;
        if (component->kind == MODULE_COMPONENT_BINDING) {
            if (component->binding)
                module_binding_references(g, &self, component->binding, &transfer, false, site);
        } else {
            if (component->variable && component->kind == MODULE_COMPONENT_CHILD)
                cgen_module_finalize(g, cgen_module_place(g, component->child).module, component->child, site);
            else if (component->variable && component->aggregate && !component->aggregate->binding) {
                AggregateStorage *array = cgen_module_aggregate_value(g, component->name, component->aggregate);
                if (array) {
                    if (component->kind == MODULE_COMPONENT_ARRAY) cgen_module_array_finalize(g, array, site);
                    else if (cgen_aggregate_has_native_components(g, array))
                        cgen_aggregate_lifecycle(g, array, AGGREGATE_FINALIZE, site);
                }
            }
            module_component_references(g, &self, component, &transfer, false, site);
        }
        if (transfer) {
            fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
            cgen_location(g, site); fputs(");\n", g->out);
        }
        if (collections) {
            fputs("euc_collection_reference_finish(", g->out);
            cgen_location(g, site); fputs(");\n", g->out);
        }
    }
    dispose_module_components(&plan);
}

void cgen_module_declaration(Generator *g, AstNode *node)
{
    if (node->as.declaration.address) {
        cgen_error(g, node, "C generation does not yet support fixed-address module variables"); return;
    }
    ModuleInstance *first = cgen_module_instance(g, node->as.declaration.names->symbol);
    ModuleInstance *type_source = cgen_module_component_source(g, node->as.declaration.type);
    AstNode *type_value = type_source ? NULL : cgen_module_its_type_value(g, node->as.declaration.type);
    if (!type_source && type_value) type_source = cgen_module_receiver(g, type_value);
    if (type_source)
        for (AstNode *name = node->as.declaration.names; name; name = name->next) {
            ModuleInstance *instance = cgen_module_instance(g, name->symbol);
            if (instance) {
                instance->module = cgen_module_place(g, type_source).module;
                instance->identity = cgen_module_place(g, type_source).identity;
                instance->context = cgen_module_place(g, type_source).context;
            }
        }
    /* Freeze the written application's receiver before selecting the body
     * from its produced owner. The body need not own this application. */
    if (first && first->type_receiver && !type_source) {
        cgen_module_definition(g, cgen_module_place(g, first).module->type, node);
        if (g->failed) return;
    }
    ModuleInstance *selected_owner = first && first->type_receiver && !type_source ?
        cgen_module_type_owner(g, node->as.declaration.type) : NULL;
    ModuleNamespace *concrete = selected_owner ? cgen_module_selected_type(g, node->as.declaration.type, selected_owner) : NULL;
    if (concrete)
        for (AstNode *name = node->as.declaration.names; name; name = name->next) {
            ModuleInstance *instance = cgen_module_instance(g, name->symbol);
            if (instance && !instance->parent) instance->module = concrete;
        }
    if (first && !type_source) {
        cgen_module_definition(g, cgen_module_place(g, first).module->type, node);
        if (g->failed) return;
    }
    ModuleInstance *owner = NULL;
    if (first && first->type_receiver) {
        ModuleInstance *selected = type_source ? type_source : selected_owner;
        if (type_source && cgen_module_place(g, type_source).module->owner_receiver.instance)
            selected = cgen_module_field_receiver(g, cgen_module_place(g, type_source).module->owner_receiver.instance, type_source, MODULE_TYPE_ENV, node);
        if (!selected) {
            if (!g->failed) cgen_error(g, first->type_receiver, "module type selection requires an addressable instance");
            return;
        }
        owner = calloc(1, sizeof(*owner));
        if (!owner) { cgen_error(g, node, "out of memory while freezing a module type receiver"); return; }
        *owner = (ModuleInstance){.module = cgen_module_place(g, selected).module, .context = cgen_module_place(g, selected).context,
            .identity = cgen_module_place(g, selected).identity, .owner = g->current, .reference = true,
            .id = ++g->serial, .next = g->instances};
        g->instances = owner;
        fprintf(g->out, "EucModule_%zu *euc_m_%zu = ", cgen_module_place(g, owner).module->id, owner->id);
        cgen_module_pointer(g, selected);
        fprintf(g->out, ";\n(void)euc_m_%zu;\n", owner->id);
    }
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        ModuleInstance *instance = cgen_module_instance(g, name->symbol);
        if (instance) {
            instance->type_owner = owner;
            instance->stored_type = type_source != NULL;
            instance->type_environment = type_source ? type_source : first && first->type_receiver ?
                cgen_module_type_environment(g, node->as.declaration.type, NULL) : NULL;
        }
        if (!instance || !cgen_module_place(g, instance).module->initial.routine) {
            cgen_error(g, name, "C generation cannot locate this module instance"); return;
        }
        if (!instance->parent)
            fprintf(g->out, "EucModule_%zu euc_m_%zu = {0};\n", cgen_module_place(g, instance).module->id, instance->id);
        cgen_module_initialize(g, cgen_module_place(g, instance).module, instance, name->span, 0);
        if (instance->parent) continue; /* Its containing instance owns the lifetime. */
        if (!cgen_module_place(g, instance).module->final.routine && !cgen_module_place(g, instance).module->memory && !cgen_module_place(g, instance).module->invariant.routine) continue;
        ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
        if (!cleanup) { cgen_error(g, name, "out of memory while preparing module finalization"); return; }
        *cleanup = (ModuleCleanup){.order = ++g->serial, .instance = instance, .next = g->cleanup->modules,
            .next_allocated = g->module_cleanups};
        g->module_cleanups = cleanup; g->cleanup->modules = cleanup;
    }
    if (node->as.declaration.value && !g->failed) module_initialization(g, node);
}

/* The caller's frame is stable throughout construction, return and use. */
size_t cgen_module_result_buffer(Generator *g, Routine *routine, AstNode *site)
{
    ModuleInstance *value = calloc(1, sizeof(*value));
    ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
    if (!value || !cleanup) {
        free(value); free(cleanup); cgen_error(g, site, "out of memory while preparing a module result value"); return 0;
    }
    *value = (ModuleInstance){.module = routine->module_result->declared_module,
        .owner = g->current, .result = true, .result_site = site, .result_epoch = g->result_epoch,
        .result_environment = g->definition.environment, .result_owner = g->definition.owner,
        .id = ++g->serial, .next = g->instances};
    value->declared_module = cgen_module_place(g, value).module;
    g->instances = value;
    value->context = cgen_prepare_reference_context(g, value, site->span);
    FILE *declarations = g->current ? g->functions : g->globals;
    const char *prefix = g->current ? "" : "static ";
    fprintf(declarations, "%sEucModule_%zu euc_result_frame_%zu = {0};\n"
        "%sEucModule_%zu *euc_m_%zu = &euc_result_frame_%zu;\n"
        "%sbool euc_result_live_%zu = false;\n",
        prefix, cgen_module_place(g, value).module->id, value->id, prefix, cgen_module_place(g, value).module->id, value->id, value->id,
        prefix, value->id);
    if (cgen_contains_tracked_pointers(g, cgen_module_place(g, value).module->type))
        fprintf(declarations, "%sbool euc_result_owned_%zu = false;\n", prefix, value->id);
    cgen_module_finalize(g, cgen_module_place(g, value).module, value, site->span);
    fprintf(g->out, "euc_result_frame_%zu = (EucModule_%zu){0};\n", value->id, cgen_module_place(g, value).module->id);
    CleanupScope *scope = g->cleanup;
    if (g->global_declarations && !g->current)
        while (scope->parent) scope = scope->parent;
    *cleanup = (ModuleCleanup){.order = ++g->serial, .instance = value, .next = scope->modules,
        .next_allocated = g->module_cleanups};
    g->module_cleanups = cleanup; scope->modules = cleanup;
    return value->id;
}

static ModuleFreezeRoutine *module_freezer(Generator *g, ModuleInstance *source, Symbol *symbol, AstNode *site, ModuleHelperKind kind)
{
    bool shared = kind == MODULE_SHARED_HELPER, freeze = kind == MODULE_FREEZE_HELPER;
    for (ModuleFreezeRoutine *f = g->freezers; f; f = f->next)
        if (f->module == cgen_module_place(g, source).module && f->context == cgen_module_place(g, source).context) {
            if (freeze && !f->freeze) fprintf(g->globals,
                "static EucModule_%zu *euc_freeze_%zu(EucModule_%zu *, EucMemoryScope *, EucModuleFreeze *);\n",
                f->module->id, f->id, f->module->id);
            if (shared && !f->shared) fprintf(g->globals,
                "static void euc_module_binding_references_%zu(void *, EucReferenceTransfer *);\n", f->id);
            if (kind == MODULE_NATIVE_HELPER && !f->native)
                fprintf(g->globals, "static const EucRecordNativeOperations euc_native_ops_%zu;\nstatic const EucRecordExternalOperations euc_external_ops_%zu;\nstatic const EucRecordMeasureOperations euc_measure_ops_%zu;\n", f->id, f->id, f->id);
            if (kind == MODULE_DEFINITION_HELPER && !f->definition)
                fprintf(g->globals, "static EucModule_%zu *euc_definition_%zu(EucModule_%zu *, EucMemoryScope *, const char *, size_t, size_t);\n",
                    f->module->id, f->id, f->module->id);
            f->definition |= kind == MODULE_DEFINITION_HELPER;
            f->shared |= shared; f->freeze |= freeze; f->native |= kind == MODULE_NATIVE_HELPER;
            return f;
        }
    ModuleFreezeRoutine *f = calloc(1, sizeof(*f));
    ModuleInstance *from = calloc(1, sizeof(*from)), *to = calloc(1, sizeof(*to));
    if (!f || !from || !to) {
        free(f); free(from); free(to); cgen_error(g, site, "out of memory while preparing a module environment copy"); return NULL;
    }
    f->definition = kind == MODULE_DEFINITION_HELPER;
    f->shared = shared; f->freeze = freeze; f->native = kind == MODULE_NATIVE_HELPER;
    f->module = cgen_module_place(g, source).module; f->context = cgen_module_place(g, source).context; f->id = ++g->serial; f->site = *site;
    f->symbol = (Symbol){.name = "module environment copy", .kind = SYMBOL_FUNCTION,
        .scope = site->scope, .declaration = &f->declaration, .definition = &f->declaration};
    f->declaration = (AstNode){.kind = AST_FUNCTION_DECL, .scope = site->scope, .span = site->span};
    f->routine = (Routine){.symbol = &f->symbol, .id = f->id};
    f->source_symbol = f->target_symbol = *symbol;
    /* Helper operands are their own frames, not projected caller bindings. */
    f->source_symbol.constant_origin = f->target_symbol.constant_origin = NULL;
    f->source_symbol.type_formal = f->target_symbol.type_formal = NULL;
    f->source = (AstNode){.kind = AST_NAME, .scope = site->scope, .span = site->span, .symbol = &f->source_symbol};
    f->target = f->source; f->target.symbol = &f->target_symbol;
    *from = (ModuleInstance){.symbol = &f->source_symbol, .module = cgen_module_place(g, source).module, .declared_module = cgen_module_place(g, source).module,
        .context = cgen_module_place(g, source).context, .reference = true, .owner = &f->routine, .id = ++g->serial, .next = g->instances};
    g->instances = from;
    *to = *from; to->symbol = &f->target_symbol; to->id = ++g->serial; to->next = g->instances;
    g->instances = to; f->from = from; f->to = to;
    if (g->write_hooks) {
        ModuleInstance *frames[] = {from, to};
        for (size_t k = 0; k < sizeof frames / sizeof *frames; k++)
            fprintf(g->globals, "#define euc_mh_%zu ((EucInvariant){euc_invariant_binding_check, &euc_m_%zu->assignment_binding})\n",
                frames[k]->id, frames[k]->id);
    }
    if (g->last_freezer) g->last_freezer->next = f; else g->freezers = f;
    g->last_freezer = f;
    if (shared) fprintf(g->globals, "static void euc_module_binding_references_%zu(void *, EucReferenceTransfer *);\n", f->id);
    else if (freeze) fprintf(g->globals, "static EucModule_%zu *euc_freeze_%zu(EucModule_%zu *, EucMemoryScope *, EucModuleFreeze *);\n",
        f->module->id, f->id, f->module->id);
    if (f->definition) fprintf(g->globals, "static EucModule_%zu *euc_definition_%zu(EucModule_%zu *, EucMemoryScope *, const char *, size_t, size_t);\n",
        f->module->id, f->id, f->module->id);
    if (f->native) fprintf(g->globals, "static const EucRecordNativeOperations euc_native_ops_%zu;\nstatic const EucRecordExternalOperations euc_external_ops_%zu;\nstatic const EucRecordMeasureOperations euc_measure_ops_%zu;\n", f->id, f->id, f->id);
    return f;
}

static bool native_module_unsupported_here(Generator *g, ModuleNamespace *module, void *data)
{
    AstNode *site = data;
    for (AstNode *d = module->type->as.type_form.members; d; d = d->next) {
        if (d->kind != AST_TYPE_DECL) continue;
        AstNode *selection = cgen_module_type_selection(g, d->as.declaration.type);
        ModuleNamespace *target = cgen_module_namespace(g, semantic_component_shape(g->context, d->as.declaration.names));
        if (selection && cgen_module_receiver_requires_snapshot(g, selection->as.select.base) && target &&
            !target->owner_receiver.instance && !target->environment_receiver.instance) {
            cgen_error(g, site, "C generation does not yet support this produced module type alias");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, selection->span,
                "produced type is selected here");
            return true;
        }
    }
    for (Capture *capture = module->environment; capture; capture = capture->next) {
        Variable *value = capture->place.kind == VALUE_NATIVE ? capture->place.storage.scalar : NULL;
        AstNode *declaration = value && value->symbol ? value->symbol->declaration : NULL;
        bool pointer_context = value && !value->shared && cgen_tracked_pointer(g, value->type) &&
            (!declaration || declaration->kind != AST_CONST_DECL ||
             constant_evaluate(declaration->as.declaration.value, &g->context->diagnostics).kind != CONSTANT_NIL);
        AggregateStorage *aggregate = capture->place.kind == VALUE_AGGREGATE ? capture->place.storage.aggregate : NULL;
        bool aggregate_context = aggregate && (!aggregate->shared_binding || aggregate->reference);
        if ((!value && !aggregate) || (!cgen_native_borrowed_input(capture->symbol) &&
            (capture->writable || pointer_context || aggregate_context))) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, site->span,
                "C generation does not yet support native module context input '%s'", capture->symbol->name);
            g->failed = true;
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, capture->symbol->span,
                "unsupported module definition input is declared here");
            return true;
        }
    }
    ModuleCapture *inputs[] = {module->environment_modules, module->type_captures};
    for (size_t k = 0; k < sizeof inputs / sizeof *inputs; k++)
        for (ModuleCapture *capture = inputs[k]; capture; capture = capture->next) {
            ModuleInstance *instance = capture->instance;
            ModuleReferenceBinding binding = cgen_reference_binding(g, instance);
            if (!instance->shared_binding && !capture->definition_only && !capture->borrowed) {
                Symbol *symbol = instance->symbol;
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, site->span,
                    "C generation does not yet support native module context input '%s'", symbol ? symbol->name : "<unnamed>");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                    symbol ? symbol->span : binding.module->type->span,
                    "unsupported module definition input is declared here");
                g->failed = true;
                return true;
            }
        }
    return g->failed;
}

static bool native_module_supported(Generator *g, ModuleNamespace *module, AstNode *site, size_t depth)
{
    (void)depth;
    return !cgen_module_tree_test(g, module, native_module_unsupported_here, site);
}

/* Definition-only receivers contribute their input bindings, never payloads. */
static size_t native_context_bindings(Generator *g, ModuleInstance *frame, AstNode *site,
                                      size_t descriptor, size_t index)
{
    ModuleNamespace *module = cgen_module_place(g, frame).module;
    for (Capture *c = module->environment; c; c = c->next) {
        size_t binding = cgen_shared_capture_id(c);
        if (!binding) continue;
        if (descriptor) {
            fprintf(g->out, "euc_native_environment_%zu[%zu] = (EucRecordConstant){&euc_native_binding_type_%zu, &(",
                descriptor, index, descriptor);
            cgen_module_pointer(g, frame); fprintf(g->out, "->shared_hold_%zu->binding)};\n", binding);
        }
        index++;
    }
    for (ModuleCapture *c = module->environment_modules; c; c = c->next) {
        if (!c->instance->shared_binding) continue;
        if (descriptor) {
            fprintf(g->out, "euc_native_environment_%zu[%zu] = (EucRecordConstant){&euc_native_binding_type_%zu, &(",
                descriptor, index, descriptor);
            cgen_module_pointer(g, frame); fprintf(g->out, "->shared_module_hold_%zu->binding)};\n", c->instance->id);
        }
        index++;
    }
    for (ModuleCapture *c = module->type_captures; c; c = c->next)
        if (c->definition_only) {
            ModuleInstance *source = cgen_module_field_receiver(g, c->instance, frame, MODULE_TYPE_ENV, site);
            if (source) index = native_context_bindings(g, source, site, descriptor, index);
        }
    return index;
}

static void native_record_input(Generator *g, NodeStack *inputs, Symbol *symbol)
{
    if (!symbol || (symbol->kind != SYMBOL_CONSTANT && symbol->kind != SYMBOL_PARAMETER)) return;
    AstNode *declaration = symbol->declaration;
    if (!declaration || (declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER)) return;
    if (declaration->kind == AST_PARAMETER && (declaration->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))) return;
    for (size_t i = 0; i < inputs->count; i++)
        if (cgen_module_original_symbol(inputs->items[i]->symbol) == cgen_module_original_symbol(symbol)) return;
    AstNode *name = calloc(1, sizeof(*name));
    if (!name) { cgen_error(g, declaration, "out of memory while preparing anonymous module type inputs"); return; }
    *name = (AstNode){.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span,
        .as.text = {.data = symbol->name, .length = symbol->length}};
    cgen_push_node(g, inputs, name);
}

/* A saved native value may use any projection of this module definition.
 * Prepare their common frame needs before generated layouts are frozen. */
void cgen_prepare_native_module(Generator *g, ModuleNamespace *module)
{
    AstNode *origin = module->type->type_template ? module->type->type_template : module->type;
    for (ModuleNamespace *component = g->modules; component; component = component->next)
        if ((component->type->type_template ? component->type->type_template : component->type) == origin)
            component->record_component = true;
}

void cgen_prepare_native_array_modules(Generator *g)
{
    for (AggregateStorage *array = g->aggregates; array; array = array->next) {
        ModuleNamespace *element = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
        if (element) cgen_prepare_native_module(g, element);
    }
}

/* Prepare only definition inputs; the constructor's value phase stays off. */
static bool module_type_context(Generator *g, ModuleNamespace *module, AstNode *site,
                                ModuleInstance *context)
{
    DefinitionContext definition = g->definition;
    ModuleInstance *saved_inputs = g->allocation_environment && cgen_module_place(g, g->allocation_environment).module == module ?
        g->allocation_environment : NULL;
    if (saved_inputs) g->definition = (DefinitionContext){saved_inputs, saved_inputs};
    else cgen_module_definition(g, module->type, site);
    if (g->failed) return false;
    if (!module->initial.routine) { cgen_error(g, site, "native module component type was not prepared"); return false; }
    AstNode *site_shape = site->symbol ? semantic_component_shape(g->context, site) : NULL;
    bool module_symbol = site_shape && site_shape->kind == AST_MODULE_TYPE;
    bool inputs = module->environment || module->environment_modules || module->type_captures || module->receivers;
    /* Shared inputs are completed values. Their contracts include alias
     * roots whose original expressions may have no live activation. */
    *context = (ModuleInstance){.module = module, .declared_module = module, .reference = true,
        .symbol = module_symbol ? site->symbol : NULL, .owner = g->current, .id = ++g->serial,
        .type_environment = saved_inputs, .stored_type = saved_inputs && saved_inputs->shared_binding};
    if (!context->type_environment && module->definition_namespace && definition.environment &&
        cgen_module_frame_equal(cgen_module_place(g, definition.environment).module, module->definition_namespace))
        context->type_environment = definition.environment;
    if (inputs) {
        if (module->memory) {
            cgen_ensure_memory_scope(g);
            fprintf(g->out, "EucModule_%zu *euc_m_%zu = euc_array_value_allocate(&euc_memory_%zu, 1, sizeof(EucModule_%zu), ",
                module->id, context->id, g->cleanup->id, module->id);
            cgen_location(g, site->span); fputs(");\n", g->out);
        } else fprintf(g->out, "EucModule_%zu euc_native_context_%zu = {0}; EucModule_%zu *euc_m_%zu = &euc_native_context_%zu;\n",
            module->id, context->id, module->id, context->id, context->id);
        AstNode *syntax = module_symbol && site->symbol->declaration ? site->symbol->declaration->as.declaration.type : module->application;
        NodeChain syntax_chain = {0};
        while (node_chain_visit(&syntax_chain, syntax)) {
            AstNode *shape = semantic_component_shape(g->context, syntax);
            if (!shape || shape->kind != AST_ARRAY_TYPE) break;
            syntax = shape->as.type_form.element;
        }
        if (!context->type_environment && syntax)
            context->type_environment = cgen_module_type_environment(g, syntax, definition.environment);
        if (syntax && module->receivers) {
            context->type_receiver = syntax;
            context->type_owner = cgen_module_type_owner(g, syntax);
        }
        context->context = cgen_prepare_reference_context(g, context, site->span);
        module_initialize_contracts(g, context, site->span);
        module_action_call_mode(g, module->initial.routine, context, site->span, false);
        if (module->memory) {
            fprintf(g->out, "euc_record_module_memory(&euc_memory_%zu, &euc_m_%zu->memory, ", g->cleanup->id, context->id);
            cgen_location(g, site->span); fputs(");\n", g->out);
        }
    }
    return !g->failed;
}

ModuleInstance *cgen_module_measure_context(Generator *g, ExpressionType type, AstNode *site)
{
    if (!type.denotes_type) return cgen_module_receiver(g, site);
    ModuleInstance *stored = cgen_module_component_source(g, site);
    AstNode *value = stored ? NULL : cgen_module_its_type_value(g, site);
    if (!stored && value) stored = cgen_module_receiver(g, value);
    if (stored || g->failed) return stored;
    ModuleNamespace *module = cgen_module_namespace(g, type.identity);
    if (!module) { cgen_error(g, site, "cannot locate the module type context"); return NULL; }
    ModuleInstance *context = calloc(1, sizeof(*context));
    if (!context) { cgen_error(g, site, "out of memory while preparing a module type measure"); return NULL; }
    DefinitionContext saved = g->definition;
    bool prepared = module_type_context(g, module, site, context);
    g->definition = saved;
    if (!prepared) { free(context); return NULL; }
    context->next = g->instances; g->instances = context;
    return context;
}

size_t cgen_native_module_type(Generator *g, ModuleNamespace *module, AstNode *site)
{
    g->uses_record_runtime = true;
    if (!native_module_supported(g, module, site, 0)) return 0;
    DefinitionContext definition = g->definition;
    ModuleInstance context;
    if (!module_type_context(g, module, site, &context)) { g->definition = definition; return 0; }
    AstNode *site_shape = site->symbol ? semantic_component_shape(g->context, site) : NULL;
    bool module_symbol = site_shape && site_shape->kind == AST_MODULE_TYPE;
    bool inputs = module->environment || module->environment_modules || module->type_captures || module->receivers;
    Symbol *identity = module_symbol ? site->symbol : module->declaration->as.declaration.names->symbol;
    ModuleFreezeRoutine *helper = module_freezer(g, &context, identity, site, MODULE_NATIVE_HELPER);
    if (!helper) return 0;
    helper->measure |= module->measure_layout;
    if (cgen_machine_module_requested(g, module->type))
        helper->external |= cgen_machine_native_module_payload_supported(g,
            (ExpressionType){.kind = TYPE_OTHER, .identity = module->type}, site);
    if (!module_symbol) {
        helper->source_declaration = (AstNode){.kind = AST_VAR_DECL, .scope = site->scope, .span = site->span,
            .as.declaration = {.names = &helper->source, .type = module->type}};
        helper->target_declaration = helper->source_declaration;
        helper->target_declaration.as.declaration.names = &helper->target;
        helper->source_symbol.kind = helper->target_symbol.kind = SYMBOL_VARIABLE;
        helper->source_symbol.declaration = helper->source_symbol.definition = &helper->source_declaration;
        helper->target_symbol.declaration = helper->target_symbol.definition = &helper->target_declaration;
    }
    size_t id = ++g->serial;
    cgen_record_definition(g, id, "EUC_RECORD_NATIVE", module->native_name, module->type->span);
    fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_native_type(&euc_rd_%zu, &euc_native_ops_%zu, sizeof(EucModule_%zu), _Alignof(EucModule_%zu), ",
        id, id, helper->id, module->id, module->id);
    cgen_location(g, site->span); fputs(");\n", g->out);
    if (inputs) {
        fprintf(g->out, "euc_rt_%zu.native_context = euc_m_%zu;\n", id, context.id);
        size_t bindings = native_context_bindings(g, &context, site, 0, 0);
        if (bindings) {
            fprintf(g->out, "EucRecordType euc_native_binding_type_%zu = euc_shared_binding_type();\n"
                "EucRecordConstant euc_native_environment_%zu[%zu];\n", id, id, bindings);
            native_context_bindings(g, &context, site, id, 0);
            fprintf(g->out, "euc_rt_%zu.environment = euc_native_environment_%zu; euc_rt_%zu.environment_count = %zu;\n",
                id, id, id, bindings);
        }
    }
    NodeStack arguments = {0};
    ModuleNamespace *declaring = module->frame ? module : NULL;
    NodeChain declaring_path = {0};
    while (declaring && !g->failed) {
        if (!node_chain_visit(&declaring_path, declaring)) {
            cgen_error(g, site, "cyclic native module declaring type context"); break;
        }
        Symbol *prototype = cgen_module_definition_symbol(declaring);
        AstNode *parameters = prototype ? prototype->declaration->as.declaration.parameters : NULL;
        for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
            for (AstNode *formal = group->as.declaration.names; formal; formal = formal->next) {
                AstNode *a = cgen_module_type_argument(declaring->type, formal->symbol);
                if (!a) { cgen_error(g, site, "native module declaring type argument is unavailable"); break; }
                cgen_push_node(g, &arguments, a);
            }
        declaring = declaring->definition_owner_namespace;
    }
    NodeStack constants = {0};
    if (record_module_definition(module)) {
        /* Manifest imports still distinguish definitions, even though they
         * need no runtime capture slot. Include implicit constant captures. */
        for (ScopeImport *input = module->type->scope->imports; input; input = input->next)
            if (!input->implicit) native_record_input(g, &constants, input->symbol);
        for (Scope *scope = module->type->scope->parent; scope; scope = scope->parent) {
            if (scope->kind != SCOPE_MODULE) continue;
            ModuleNamespace *owner = cgen_module_namespace(g, scope->owner);
            if (!owner || owner == module) continue;
            for (AstNode *argument = owner->type->type_arguments; argument; argument = argument->next)
                native_record_input(g, &constants, cgen_module_argument_symbol(argument));
        }
        for (Capture *capture = module->environment; capture; capture = capture->next)
            if (!capture->writable) native_record_input(g, &constants, capture->symbol);
    }
    if (arguments.count || constants.count) {
        fprintf(g->out, "EucRecordConstant euc_native_parameters_%zu[%zu];\n", id, arguments.count + constants.count);
        RecordEmission emission = cgen_record_emission_begin(g, false);
        DefinitionContext saved = g->definition;
        if (inputs) g->definition = (DefinitionContext){&context, &context};
        for (size_t index = 0; index < arguments.count && !g->failed; index++) {
            AstNode *a = arguments.items[index];
            Symbol *symbol = cgen_module_argument_symbol(a);
            if (!symbol) { cgen_error(g, site, "native module prototype argument is unavailable"); break; }
            AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = a->scope, .span = a->span};
            size_t value = cgen_record_input_constant(g, &name, &emission.types);
            fprintf(g->out, "euc_native_parameters_%zu[%zu] = euc_constant_%zu;\n", id, index, value);
        }
        for (size_t index = 0; index < constants.count && !g->failed; index++) {
            size_t value = cgen_record_input_constant(g, constants.items[index], &emission.types);
            fprintf(g->out, "euc_native_parameters_%zu[%zu] = euc_constant_%zu;\n", id, arguments.count + index, value);
        }
        fprintf(g->out, "euc_rt_%zu.parameters = euc_native_parameters_%zu; euc_rt_%zu.parameter_count = %zu;\n",
            id, id, id, arguments.count + constants.count);
        g->definition = saved;
        cgen_record_emission_end(g, &emission);
    }
    ast_nodes_dispose(&arguments);
    for (size_t i = 0; i < constants.count; i++) free(constants.items[i]);
    ast_nodes_dispose(&constants);
    if (inputs && g->transient_type_context && module->shared_contexts) {
        size_t transfer = 0;
        module_shared_references(g, &context, &transfer, false, site->span);
        if (transfer) {
            fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
            cgen_location(g, site->span); fputs(");\n", g->out);
        }
    }
    g->definition = definition;
    return id;
}

static bool module_local_captures_here(Generator *g, ModuleNamespace *module, void *data)
{
    (void)data;
    (void)g;
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c; c = c->next)
            if (c->instance->owner || c->instance->parent) return true;
    return false;
}

static bool module_result_local_captures(Generator *g, ModuleNamespace *module, size_t depth)
{
    (void)depth;
    return cgen_module_tree_test(g, module, module_local_captures_here, NULL);
}

static void module_result_capture_slot(Generator *g, ModuleInstance *value, const char *prefix, size_t id)
{
    cgen_module_pointer(g, value); fprintf(g->out, "->capture_%s_%zu", prefix, id);
}

/* Freeze definition values into the result's stable memory scope. An implicit
 * result is a variable (manual 11); its environment is not a caller snapshot. */
static void module_result_type_environment(Generator *g, AstNode *target, AstNode *site, size_t owner, size_t depth)
{
    (void)depth;
    ModuleInstance *value = cgen_module_receiver(g, target);
    if (!value) return;
    ModuleNamespace *module = cgen_module_place(g, value).module;
    for (ModuleContract *c = module->contracts; c; c = c->next) {
        if (!cgen_structured_type_value(c->type)) continue;
        fputs("if (", g->out); cgen_module_pointer(g, value);
        fprintf(g->out, "->contract_%zu.valid) {\n", c->id);
        cgen_module_pointer(g, value); fprintf(g->out, "->contract_%zu.value.type = euc_record_type_capture(&euc_memory_%zu, ", c->id, owner);
        cgen_module_pointer(g, value); fprintf(g->out, "->contract_%zu.value.type, ", c->id);
        cgen_location(g, site->span); fputs(");\n}\n", g->out);
    }
    for (ReceiverCapture *c = module->receivers; c; c = c->next)
        if (!cgen_fixed_entry(g, c->module) && !module->record_component) {
            cgen_error(g, site, "C generation does not yet support returning an enclosing module environment"); return;
        }
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    static const char *const fields[] = {"capture_euc_m", "type_env"};
    static const char *const hooks[] = {"capture_euc_mh", "type_hook"};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c && !g->failed; c = c->next) {
            if (!c->instance->owner && !c->instance->parent) continue;
            if (c->instance->shared_binding || c->borrowed || (!k && c->definition_only)) continue;
            ModuleInstance *source = cgen_module_field_receiver(g, c->instance, value,
                k ? MODULE_TYPE_ENV : MODULE_CAPTURE_ENV, site);
            if (!source) return;
            ModuleFreezeRoutine *copy = module_freezer(g, source, c->instance->symbol, site,
                c->definition_only ? MODULE_DEFINITION_HELPER : MODULE_FREEZE_HELPER);
            if (!copy) return;
            cgen_module_pointer(g, value); fprintf(g->out, "->%s_%zu = euc_%s_%zu(", fields[k], c->instance->id,
                c->definition_only ? "definition" : "freeze", copy->id);
            cgen_module_pointer(g, source);
            fprintf(g->out, ", &euc_memory_%zu", owner);
            if (c->definition_only) { fputs(", ", g->out); cgen_location(g, site->span); }
            else fputs(", euc_freeze", g->out);
            fputs(");\n", g->out);
            if (c->definition_only)
                for (ModuleCapture *input = module->environment_modules; input; input = input->next)
                    if (input->instance == c->instance && input->definition_only) {
                        cgen_module_pointer(g, value); fprintf(g->out, "->capture_euc_m_%zu = ", c->instance->id);
                        cgen_module_pointer(g, value); fprintf(g->out, "->type_env_%zu;\n", c->instance->id);
                        if (g->write_hooks) {
                            cgen_module_pointer(g, value); fprintf(g->out, "->capture_euc_mh_%zu = (EucInvariant){0};\n", c->instance->id);
                        }
                    }
            if (g->write_hooks) {
                cgen_module_pointer(g, value); fprintf(g->out, "->%s_%zu = (EucInvariant){0};\n", hooks[k], c->instance->id);
            }
        }
    for (Capture *c = module->environment; c && !g->failed; c = c->next) {
        if (module->record_component && cgen_native_borrowed_input(c->symbol)) continue;
        size_t id = ++g->serial;
        if (c->place.kind == VALUE_NATIVE) {
            Variable *v = c->place.storage.scalar;
            if (v->definition_identity) continue; /* Already stored by value. */
            if (v->shared) continue; /* The binding already has a stable shared cell. */
            if (!module->result_storage) {
                const char *type = cgen_native_ctype(g, v->type, v->is_unsigned);
                fprintf(g->out, "%s *euc_saved_%zu = euc_array_allocate_fields(&euc_memory_%zu, 1, sizeof(%s), 1, ", type, id, owner, type);
                cgen_location(g, site->span); fputs(");\n", g->out);
                fprintf(g->out, "*euc_saved_%zu = *", id);
                module_result_capture_slot(g, value, "euc_c", v->id); fputs(";\n", g->out);
                fprintf(g->out, "bool *euc_saved_flag_%zu = euc_array_flags(euc_saved_%zu, 1, sizeof(%s));\n*euc_saved_flag_%zu = !", id, id, type, id);
                module_result_capture_slot(g, value, "euc_ci", v->id); fputs(" || *", g->out);
                module_result_capture_slot(g, value, "euc_ci", v->id); fputs(";\n", g->out);
                module_result_capture_slot(g, value, "euc_c", v->id); fprintf(g->out, " = euc_saved_%zu;\n", id);
                module_result_capture_slot(g, value, "euc_ci", v->id); fprintf(g->out, " = euc_saved_flag_%zu;\n", id);
                continue;
            }
            cgen_module_pointer(g, value); fprintf(g->out, "->result_value_%zu = *", v->id);
            module_result_capture_slot(g, value, "euc_c", v->id); fputs(";\n", g->out);
            cgen_module_pointer(g, value); fprintf(g->out, "->result_flag_%zu = !", v->id);
            module_result_capture_slot(g, value, "euc_ci", v->id); fputs(" || *", g->out);
            module_result_capture_slot(g, value, "euc_ci", v->id); fputs(";\n", g->out);
            module_result_capture_slot(g, value, "euc_c", v->id); fputs(" = &", g->out);
            cgen_module_pointer(g, value); fprintf(g->out, "->result_value_%zu;\n", v->id);
            module_result_capture_slot(g, value, "euc_ci", v->id); fputs(" = &", g->out);
            cgen_module_pointer(g, value); fprintf(g->out, "->result_flag_%zu;\n", v->id);
        } else {
            AggregateStorage *field = c->place.storage.aggregate;
            if (field->shared_binding) continue;
            AggregateStorage *source = module_aggregate_view(g, site, field, value, c);
            if (!source) return;
            if (cgen_runtime_aggregate(g, source)) {
                AggregateStorage view = cgen_aggregate_runtime_view(g, source, site);
                fprintf(g->out, "EucRecordValue euc_frozen_%zu = euc_record_value_clone_checked(&euc_memory_%zu, ", id, owner);
                cgen_record_value_expression(g, &view); fputs(", ", g->out); cgen_value_read_location(g, site, site->span); fputs(");\n", g->out);
                module_result_capture_slot(g, value, "euc_a", field->id); fprintf(g->out, " = euc_frozen_%zu.data;\n", id);
                if (c->place.has_flags) {
                    module_result_capture_slot(g, value, "euc_ai", field->id); fprintf(g->out, " = euc_frozen_%zu.flags;\n", id);
                }
            } else {
                fprintf(g->out, "size_t euc_frozen_count_%zu = ", id); cgen_array_count(g, &source->layout); fputs(";\n", g->out);
                fprintf(g->out, "void *euc_frozen_%zu = euc_array_allocate_fields(&euc_memory_%zu, euc_frozen_count_%zu, ", id, owner, id);
                cgen_storage_element_size(g, source); fputs(", ", g->out); cgen_storage_element_flags(g, source);
                fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
                if (cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout))) {
                    AggregateStorage snapshot = *source;
                    snapshot.id = ++g->serial; snapshot.memory_scope = owner;
                    snapshot.memory_owner = 0; snapshot.root = NULL; snapshot.value_owner = NULL;
                    snapshot.module = NULL; snapshot.symbol = NULL;
                    fprintf(g->out, "%s *euc_a_%zu = euc_frozen_%zu;\n",
                        cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), false), snapshot.id, id);
                    cgen_module_array_snapshot(g, &snapshot, source, site);
                    cgen_module_array_result_environment(g, &snapshot, site, owner);
                } else {
                    fprintf(g->out, "memcpy(euc_frozen_%zu, euc_a_%zu, euc_frozen_count_%zu * ", id, source->id, id);
                    cgen_storage_element_size(g, source); fputs(");\n", g->out);
                }
                module_result_capture_slot(g, value, "euc_a", field->id); fprintf(g->out, " = euc_frozen_%zu;\n", id);
                if (c->place.has_flags) {
                    fprintf(g->out, "bool *euc_frozen_flags_%zu = euc_array_flags(euc_frozen_%zu, euc_frozen_count_%zu, ", id, id, id);
                    cgen_storage_element_size(g, source);
                    fprintf(g->out, ");\nmemcpy(euc_frozen_flags_%zu, euc_ai_%zu, euc_frozen_count_%zu * ", id, source->id, id);
                    cgen_storage_element_flags(g, source); fputs(" * sizeof(bool));\n", g->out);
                    module_result_capture_slot(g, value, "euc_ai", field->id);
                    fprintf(g->out, " = euc_frozen_flags_%zu;\n", id);
                }
            }
            size_t types[] = {field->record_type, field->payload_type};
            module_result_capture_slot(g, value, "euc_owner", field->id);
            fprintf(g->out, " = &euc_memory_%zu;\n", owner);
            for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
                if (!types[i]) continue;
                module_result_capture_slot(g, value, "euc_type", types[i]);
                fprintf(g->out, " = euc_record_type_capture(&euc_memory_%zu, ", owner);
                module_result_capture_slot(g, value, "euc_type", types[i]);
                fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
            }
        }
    }
}

static void module_result_environment(Generator *g, AstNode *target, AstNode *site, size_t owner, size_t depth)
{
    (void)depth;
    ModuleFieldWalk walk = {.constants = true};
    ModuleInstance *root = cgen_module_receiver(g, target);
    if (!root) return;
    cgen_module_fields_push(g, &walk, target, NULL, cgen_module_place(g, root).module, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        ModuleFieldFrame *frame = walk.top;
        if (event == MODULE_FIELD_ENTER) {
            module_result_type_environment(g, frame->left_source, site, owner, 0); continue;
        }
        if (event == MODULE_FIELD_LEAVE) {
            if (frame->close_loop) fputs("}\n", g->out);
            continue;
        }
        AstNode *name = frame->name;
        ModuleInstance *child = cgen_module_instance(g, name->symbol);
        AggregateStorage *array = cgen_aggregate_storage(g, name->symbol);
        if (child && frame->declaration->kind != AST_VAR_DECL) continue;
        if (!child && (!array || array->binding ||
            !cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout)))) continue;
        AstNode selected = {.kind = AST_SELECT, .symbol = name->symbol, .span = site->span,
            .scope = frame->module->type->scope,
            .as.select = {.base = frame->left_source, .field = name->as.text.data, .length = name->as.text.length}};
        if (child) {
            if (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, &selected), selected.scope, ":=")) {
                cgen_error_report(g, site, cgen_module_export_report_section(cgen_module_value_type_syntax(g, &selected), selected.scope),
                    "module result component type does not export assignment"); break;
            }
            cgen_module_fields_push(g, &walk, &selected, NULL, cgen_module_place(g, child).module, NULL, site);
        } else {
            array = cgen_aggregate_value(g, &selected);
            if (!array) break;
            size_t index = ++g->serial;
            fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
            cgen_array_count(g, &array->layout);
            fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
            ModuleArrayElementView *element = module_array_value_view(g, array, index, site);
            if (element) {
                cgen_module_result_ready(g, &element->name, site, 0);
                if (cgen_module_fields_push(g, &walk, &element->name, NULL,
                    cgen_module_place(g, &element->instance).module, NULL, site)) walk.top->close_loop = true;
            } else fputs("}\n", g->out);
        }
    }
    cgen_module_fields_dispose(&walk);
}

static void module_result_ready_mode(Generator *g, AstNode *target, AstNode *site, size_t depth, bool native);

static void module_result_ready_mode_body(Generator *g, AstNode *target, AstNode *site, size_t depth, bool native)
{
    (void)depth;
    ModuleFieldWalk walk = {0};
    ModuleInstance *root = cgen_module_receiver(g, target);
    if (!root) return;
    cgen_module_fields_push(g, &walk, target, NULL, cgen_module_place(g, root).module, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        ModuleFieldFrame *frame = walk.top;
        if (event == MODULE_FIELD_ENTER) continue;
        ModuleInstance *value = cgen_module_receiver(g, frame->left_source);
        if (!value) break;
        if (event == MODULE_FIELD_LEAVE) {
            module_invariant_call(g, frame->module, value, site->span, "on function return");
            continue;
        }
        if ((!native && !cgen_value_read_checks_enabled(g, site)) || semantic_fixed_address(frame->declaration)) continue;
        AstNode *name = frame->name;
        if (semantic_expression_type(g->context, name).kind == TYPE_COLLECTION) continue;
        AstNode selected = {.kind = AST_SELECT, .symbol = name->symbol, .span = site->span,
            .scope = frame->module->type->scope,
            .as.select = {.base = frame->left_source, .field = name->as.text.data, .length = name->as.text.length}};
        ModuleInstance *child = cgen_module_instance(g, name->symbol);
        if (child) {
            cgen_module_fields_push(g, &walk, &selected, NULL, cgen_module_place(g, child).module, NULL, site);
            continue;
        }
                AggregateStorage *array = cgen_aggregate_storage(g, name->symbol);
                if (array) cgen_array_ready(g, cgen_aggregate_value(g, &selected), site);
                else {
                    if (native) {
                        Variable *scalar = cgen_scalar_target(g, &selected);
                        if (!scalar) { cgen_error(g, site, "cannot resolve a native module component"); goto done; }
                        fputs("if (EUC_CHECKS && !(", g->out); cgen_initialized_value(g, scalar);
                        fputs(")) euc_record_native_uninitialized(file, line, column, message, ", g->out);
                        cgen_quoted(g->out, name->symbol->name); fputs(", ", g->out);
                        cgen_location(g, name->span); fputs(");\n", g->out);
                    }
                    size_t read = cgen_expression(g, &selected); fprintf(g->out, "(void)euc_t_%zu;\n", read);
                }
    }
done:
    cgen_module_fields_dispose(&walk);
}

static void module_result_ready_mode(Generator *g, AstNode *target, AstNode *site, size_t depth, bool native)
{
    AstNode *saved = g->operation_site;
    g->operation_site = site;
    module_result_ready_mode_body(g, target, site, depth, native);
    g->operation_site = saved;
}

void cgen_module_result_ready(Generator *g, AstNode *target, AstNode *site, size_t depth)
{
    module_result_ready_mode(g, target, site, depth, false);
}

void cgen_module_result_finish(Generator *g, Routine *routine)
{
    AstNode *site = routine->symbol->declaration->as.declaration.result;
    size_t id = ++g->serial;
    fprintf(g->globals, "#define euc_memory_%zu (euc_m_%zu->memory)\n", id, routine->module_result->id);
    bool freeze = module_contains_arrays(g, cgen_module_place(g, routine->module_result).module) ||
        module_result_local_captures(g, cgen_module_place(g, routine->module_result).module, 0);
    if (freeze) fputs("EucModuleFreeze euc_freeze_state = {0};\nEucModuleFreeze *euc_freeze = &euc_freeze_state;\n(void)euc_freeze;\n", g->out);
    module_result_environment(g, site->as.declaration.names, site, id, 0);
    if (freeze) fputs("euc_memory_release(&euc_freeze_state.scratch);\n", g->out);
}

void cgen_module_result_storage(Generator *g, ModuleNamespace *module)
{
    if (module->result_storage) return;
    module->result_storage = true;
    for (Capture *c = module->environment; c; c = c->next) {
        if (c->place.kind != VALUE_AGGREGATE) continue;
        ModuleNamespace *element = cgen_array_module_namespace(g, cgen_array_element_type(g, &c->place.storage.aggregate->layout));
        if (!element) continue;
        Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(element));
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            if (cgen_module_original_symbol(cgen_module_definition_symbol(m)) == origin) cgen_module_result_storage(g, m);
    }
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->module == module && cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)))
            cgen_module_result_storage(g, cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)));
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == module && !i->reference) cgen_module_result_storage(g, cgen_module_place(g, i).module);
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c; c = c->next) {
            if (!c->instance->owner && !c->instance->parent) continue;
            Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(cgen_module_place(g, c->instance).module));
            cgen_module_result_storage(g, cgen_module_place(g, c->instance).module);
            for (ModuleNamespace *m = g->modules; origin && m; m = m->next)
                if (cgen_module_original_symbol(cgen_module_definition_symbol(m)) == origin) cgen_module_result_storage(g, m);
        }
}

static bool module_captures_here(Generator *g, ModuleNamespace *module, void *data)
{
    (void)data;
    if (module_local_captures_here(g, module, NULL)) return true;
    for (Capture *c = module->environment; c; c = c->next)
        if (c->place.kind != VALUE_NATIVE) return true;
    return false;
}

bool cgen_module_result_captures(Generator *g, ModuleNamespace *module, size_t depth)
{
    (void)depth;
    return cgen_module_tree_test(g, module, module_captures_here, NULL);
}

static void module_snapshot_shared_contexts(Generator *g, ModuleInstance *to, AstNode *site)
{
    ModuleNamespace *module = cgen_module_place(g, to).module;
    for (Capture *c = module->environment; c; c = c->next) {
        size_t id = cgen_shared_capture_id(c);
        if (id) {
            cgen_ensure_memory_scope(g);
            cgen_module_pointer(g, to); fprintf(g->out, "->shared_hold_%zu = euc_shared_binding_hold(&euc_memory_%zu, ",
                id, g->cleanup->id);
            cgen_module_pointer(g, to); fprintf(g->out, "->shared_hold_%zu->binding", id);
            fputs(", false, ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
        }
    }
    for (ModuleCapture *c = module->environment_modules; c; c = c->next)
        if (c->instance->shared_binding) {
            cgen_ensure_memory_scope(g);
            cgen_module_pointer(g, to); fprintf(g->out, "->shared_module_hold_%zu = euc_shared_binding_hold(&euc_memory_%zu, ",
                c->instance->id, g->cleanup->id);
            cgen_module_pointer(g, to); fprintf(g->out, "->shared_module_hold_%zu->binding, false, ", c->instance->id);
            cgen_location(g, site->span); fputs(");\n", g->out);
        }
}

static void module_array_snapshot_empty(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site);

/* Clone storage before relocating aliases: a binding may point into a later
 * child or payload. Neither initial actions nor default expressions run. */
static void module_snapshot_storage(Generator *g, AstNode *target, AstNode *source,
                                    AstNode *site, FILE *map, size_t depth)
{
    (void)depth;
    ModuleFieldWalk walk = {0};
    ModuleInstance *root = cgen_module_receiver(g, target);
    if (!root) return;
    cgen_module_fields_push(g, &walk, target, source, cgen_module_place(g, root).module,
        cgen_module_place(g, root).module, site);
    if (walk.top) walk.top->snapshot_map = map;
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        ModuleFieldFrame *frame = walk.top;
        FILE *map = frame->snapshot_map;
        AstNode *target = frame->left_source, *source = frame->right_source;
        ModuleInstance *to = cgen_module_receiver(g, target), *from = cgen_module_receiver(g, source);
        if (!to || !from) { cgen_error(g, site, "module constant requires addressable storage"); break; }
        ModuleNamespace *module = frame->module;
        if (event == MODULE_FIELD_ENTER) {
            if (frame->snapshot_id) {
                to->context = cgen_module_place(g, from).context;
                fputc('*', g->out); cgen_module_pointer(g, to);
                fputs(" = *", g->out); cgen_module_pointer(g, from); fputs(";\n", g->out);
                if (g->write_hooks) {
                    cgen_module_pointer(g, to); fputs("->assignment_binding.source = (EucInvariant){0};\n", g->out);
                }
                FILE *out = g->out; g->out = map;
                fputc('{', map); cgen_module_pointer(g, from); fputs(", ", map); cgen_module_pointer(g, to);
                fprintf(map, ", sizeof(EucModule_%zu)},\n", module->id);
                g->out = out;
            }
    if (g->checks) { cgen_module_pointer(g, to); fputs("->reference_origin = (EucReferenceOrigin){0};\n", g->out); }
    if (module->memory) {
        cgen_module_pointer(g, to); fputs("->memory = (EucMemoryScope){0};\n", g->out);
    }
    module_snapshot_shared_contexts(g, to, site);
            continue;
        }
        if (event == MODULE_FIELD_LEAVE) {
            if (frame->snapshot_id) {
                size_t id = frame->snapshot_id;
                fprintf(g->out, "EucModuleRelocation euc_map_%zu[] = {\n", id);
                cgen_copy_output(g, map, g->out, site); fputs("};\n", g->out);
                fclose(map); frame->snapshot_map = NULL;
                fprintf(g->out, "euc_module_relocations_append(&euc_relocations_%zu, euc_map_%zu, sizeof(euc_map_%zu) / sizeof(*euc_map_%zu), ",
                    g->snapshot_relocations, id, id, id);
                cgen_location(g, site->span); fputs(");\n", g->out);
            }
            if (frame->close_loop) fputs("}\n", g->out);
            continue;
        }
        if (semantic_fixed_address(frame->declaration)) continue;
        AstNode *name = frame->name;
            AstNode a = {.kind = AST_SELECT, .symbol = name->symbol, .span = site->span,
                .scope = module->type->scope,
                .as.select = {.base = target, .field = name->as.text.data, .length = name->as.text.length}};
            AstNode b = a; b.as.select.base = source;
            ModuleInstance *child = cgen_module_instance(g, name->symbol);
            if (child) {
                if (!g->private_operations && !cgen_module_operation_visible(cgen_module_value_type_syntax(g, &a), a.scope, ":=")) {
                    cgen_error_report(g, site, cgen_module_export_report_section(cgen_module_value_type_syntax(g, &a), a.scope),
                        "module constant component type does not export assignment"); goto done;
                }
                if (cgen_module_fields_push(g, &walk, &a, &b, cgen_module_place(g, child).module,
                    cgen_module_place(g, child).module, site)) walk.top->snapshot_map = map;
                continue;
            }
            AggregateStorage *field = cgen_aggregate_storage(g, name->symbol);
            if (!field) {
                size_t value = cgen_expression(g, &b);
                fprintf(g->out, "(void)euc_t_%zu;\n", value);
                continue;
            }
            AggregateStorage *value = cgen_aggregate_value(g, &b);
            if (!value) goto done;
            cgen_array_ready(g, value, site);
            if (!field->layout.dynamic && !cgen_runtime_aggregate(g, field)) continue;
            cgen_ensure_memory_scope(g);
            size_t id = ++g->serial;
            if (cgen_runtime_aggregate(g, field)) {
                AggregateStorage view = cgen_aggregate_runtime_view(g, value, &b);
                fprintf(g->out, "EucRecordValue euc_snapshot_%zu = euc_record_value_clone_checked(&euc_memory_%zu, ", id, g->cleanup->id);
                cgen_record_value_expression(g, &view); fputs(", ", g->out); cgen_value_read_location(g, site, site->span); fputs(");\n", g->out);
                cgen_module_pointer(g, to); fprintf(g->out, "->data_%zu = euc_snapshot_%zu.data;\n", field->id, id);
                cgen_module_pointer(g, to); fprintf(g->out, "->flags_%zu = euc_snapshot_%zu.flags;\n", field->id, id);
                cgen_module_pointer(g, to); fprintf(g->out, "->type_%zu = euc_snapshot_%zu.type", field->record_type, id);
                if (!cgen_aggregate_is_record(field))
                    for (ArrayLayout *d = &field->layout; d; d = d->child) fputs("->element", g->out);
                fputs(";\n", g->out);
                /* Empty payloads still have an allocated physical address,
                 * which stored whole-object bindings must relocate. */
                fprintf(g->out, "size_t euc_bytes_%zu = euc_snapshot_%zu.type->size ? euc_snapshot_%zu.type->size : 1;\n"
                    "size_t euc_flags_%zu = euc_snapshot_%zu.type->flags;\n", id, id, id, id, id);
            } else {
                fprintf(g->out, "size_t euc_count_%zu = ", id); cgen_array_count(g, &value->layout); fputs(";\n", g->out);
                fprintf(g->out, "void *euc_snapshot_%zu = euc_array_allocate_fields(&euc_memory_%zu, euc_count_%zu, ", id, g->cleanup->id, id);
                cgen_storage_element_size(g, value); fputs(", ", g->out); cgen_storage_element_flags(g, value);
                fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
                cgen_module_pointer(g, to); fprintf(g->out, "->data_%zu = euc_snapshot_%zu;\n", field->id, id);
                cgen_module_pointer(g, to); fprintf(g->out, "->flags_%zu = euc_array_flags(euc_snapshot_%zu, euc_count_%zu, ", field->id, id, id);
                cgen_storage_element_size(g, value); fputs(");\n", g->out);
                fprintf(g->out, "size_t euc_bytes_%zu = (euc_count_%zu ? euc_count_%zu : 1) * ", id, id, id);
                cgen_storage_element_size(g, value); fputs(";\n", g->out);
                fprintf(g->out, "size_t euc_flags_%zu = (euc_count_%zu ? euc_count_%zu : 1) * ", id, id, id);
                cgen_storage_element_flags(g, value); fputs(";\n", g->out);
                if (cgen_array_module_namespace(g, cgen_array_element_type(g, &field->layout))) {
                    AggregateStorage *snapshot = malloc(sizeof(*snapshot));
                    if (!snapshot) { cgen_error(g, site, "out of memory while retaining a module array snapshot view"); goto done; }
                    *snapshot = *value;
                    snapshot->id = ++g->serial; snapshot->memory_scope = g->cleanup->id;
                    snapshot->module = NULL; snapshot->symbol = NULL;
                    snapshot->next = g->aggregates; g->aggregates = snapshot;
                    fprintf(g->out, "%s *euc_a_%zu = euc_snapshot_%zu;\n", cgen_native_ctype(g, cgen_array_element_type(g, &snapshot->layout), false), snapshot->id, id);
                    module_array_snapshot_empty(g, snapshot, value, site);
                    /* The parent's relocation entries precede this runtime loop;
                     * its element variables must stay inside their C scope. */
                    FILE *out = g->out; g->out = map;
                    fputc('{', map); cgen_module_pointer(g, from); fprintf(map, "->data_%zu, ", field->id);
                    cgen_module_pointer(g, to); fprintf(map, "->data_%zu, euc_bytes_%zu},\n", field->id, id);
                    fputc('{', map); cgen_module_pointer(g, from); fprintf(map, "->flags_%zu, ", field->id);
                    cgen_module_pointer(g, to); fprintf(map, "->flags_%zu, euc_flags_%zu * sizeof(bool)},\n", field->id, id);
                    g->out = out;
                    size_t index = ++g->serial;
                    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
                    cgen_array_count(g, &value->layout);
                    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
                    ModuleArrayElementView *destination = module_array_value_view(g, snapshot, index, site);
                    ModuleArrayElementView *original = module_array_value_view(g, value, index, site);
                    if (destination && original && cgen_module_fields_push(g, &walk,
                        &destination->name, &original->name,
                        cgen_module_place(g, &destination->instance).module,
                        cgen_module_place(g, &original->instance).module, site)) {
                        walk.top->snapshot_map = tmpfile();
                        walk.top->snapshot_id = ++g->serial;
                        walk.top->close_loop = true;
                        if (!walk.top->snapshot_map)
                            cgen_error(g, site, "cannot create temporary module snapshot output");
                    } else fputs("}\n", g->out);
                    continue;
                } else {
                    fputs("memcpy(", g->out); cgen_module_pointer(g, to); fprintf(g->out, "->data_%zu, ", field->id);
                    cgen_module_pointer(g, from); fprintf(g->out, "->data_%zu, euc_bytes_%zu);\n", field->id, id);
                    fputs("memcpy(", g->out); cgen_module_pointer(g, to); fprintf(g->out, "->flags_%zu, ", field->id);
                    cgen_module_pointer(g, from); fprintf(g->out, "->flags_%zu, euc_flags_%zu * sizeof(bool));\n", field->id, id);
                }
            }
            FILE *out = g->out; g->out = map;
            fputc('{', map); cgen_module_pointer(g, from); fprintf(map, "->data_%zu, ", field->id);
            cgen_module_pointer(g, to); fprintf(map, "->data_%zu, euc_bytes_%zu},\n", field->id, id);
            fputc('{', map); cgen_module_pointer(g, from); fprintf(map, "->flags_%zu, ", field->id);
            cgen_module_pointer(g, to); fprintf(map, "->flags_%zu, euc_flags_%zu * sizeof(bool)},\n", field->id, id);
            g->out = out;
    }
done:
    cgen_module_fields_dispose(&walk);
}

static void module_snapshot_pointer(Generator *g, ModuleInstance *to, const char *field)
{
    cgen_module_pointer(g, to); fprintf(g->out, "->%s = euc_module_relocate(", field);
    cgen_module_pointer(g, to);
    fprintf(g->out, "->%s, euc_relocations_%zu.items, euc_relocations_%zu.count);\n",
        field, g->snapshot_relocations, g->snapshot_relocations);
}

/* Relocated aliases designate the copy's storage, including its origin.
 * External bindings retain their original, independently owned referent. */
static void module_snapshot_scalar_reference(Generator *g, ModuleInstance *to,
    const char *address, const char *origin)
{
    size_t previous = g->checks ? ++g->serial : 0;
    if (previous) {
        fprintf(g->out, "const void *euc_previous_%zu = ", previous);
        cgen_module_pointer(g, to); fprintf(g->out, "->%s;\n", address);
    }
    module_snapshot_pointer(g, to, address);
    if (previous) {
        fprintf(g->out, "if (euc_previous_%zu != ", previous);
        cgen_module_pointer(g, to); fprintf(g->out, "->%s) ", address);
        cgen_module_pointer(g, to); fprintf(g->out, "->%s = ", origin);
        cgen_module_pointer(g, to); fputs("->reference_origin;\n", g->out);
    }
}

static void module_snapshot_binding(Generator *g, ModuleInstance *to, const char *field)
{
    char slot[128];
    snprintf(slot, sizeof slot, "%s.source.instance", field); module_snapshot_pointer(g, to, slot);
    snprintf(slot, sizeof slot, "%s.owner.instance", field); module_snapshot_pointer(g, to, slot);
}

static void module_snapshot_bound_value(Generator *g, ModuleInstance *to, size_t id, AstNode *site)
{
    size_t previous = ++g->serial;
    fprintf(g->out, "const void *euc_previous_%zu = ", previous);
    cgen_module_pointer(g, to); fprintf(g->out, "->bound_value_%zu.data;\n", id);
    const char *parts[] = {"data", "flags", "type", "owner", "write_hook.instance"};
    char field[96];
    for (size_t k = 0; k < sizeof parts / sizeof *parts; k++) {
        snprintf(field, sizeof field, "bound_value_%zu.%s", id, parts[k]);
        module_snapshot_pointer(g, to, field);
    }
    cgen_ensure_memory_scope(g);
    fprintf(g->out, "if (euc_previous_%zu != ", previous);
    cgen_module_pointer(g, to); fprintf(g->out, "->bound_value_%zu.data) ", id);
    cgen_module_pointer(g, to); fprintf(g->out, "->bound_value_%zu.owner = &euc_memory_%zu;\n", id, g->cleanup->id);
    cgen_module_pointer(g, to); fprintf(g->out, "->bound_value_%zu = euc_record_binding_capture(&euc_memory_%zu, ", id, g->cleanup->id);
    cgen_module_pointer(g, to); fprintf(g->out, "->bound_value_%zu, ", id);
    cgen_location(g, site->span); fputs(");\n", g->out);
}

static void module_snapshot_references(Generator *g, AstNode *target, AstNode *site, size_t depth)
{
    (void)depth;
    ModuleInstance *root = cgen_module_receiver(g, target);
    if (!root) return;
    ModuleReceiverWalk walk = {0};
    cgen_module_receivers_push(g, &walk, root, target, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_receivers_next(g, &walk, site)) != MODULE_FIELD_END) {
        ModuleReceiverFrame *frame = walk.top;
        ModuleInstance *to = frame->instance;
        ModuleNamespace *module = cgen_module_place(g, to).module;
        if (event == MODULE_FIELD_LEAVE) {
            module_invariant_live(g, module, to, true); continue;
        }
        AstNode *target = &frame->name;
    char field[96];
    if (g->write_hooks) module_snapshot_binding(g, to, "assignment_binding");
    for (Variable *v = g->variables; v; v = v->next) {
        if (v->module != module || !v->symbol || !v->reference) continue;
        if (v->runtime_value) {
            module_snapshot_bound_value(g, to, v->id, site);
        } else {
            char origin[96];
            snprintf(origin, sizeof origin, "euc_origin_%zu", v->id);
            snprintf(field, sizeof field, "euc_v_%zu", v->id);
            module_snapshot_scalar_reference(g, to, field, origin);
            snprintf(field, sizeof field, "euc_i_%zu", v->id); module_snapshot_pointer(g, to, field);
        }
        if (g->write_hooks && !v->readonly && !v->external_storage) {
            snprintf(field, sizeof field, "binding_%zu", v->id); module_snapshot_binding(g, to, field);
        }
    }
    for (AggregateStorage *a = g->aggregates; a; a = a->next) {
        if (a->module != module || !a->symbol) continue;
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)) && !a->binding) {
            AstNode selected = {.kind = AST_SELECT, .symbol = a->symbol, .scope = module->type->scope, .span = site->span,
                .as.select = {.base = target, .field = a->symbol->name, .length = a->symbol->length}};
            AggregateStorage *array = cgen_aggregate_value(g, &selected);
            if (array) cgen_module_array_snapshot_finish(g, array, site, NULL);
        }
        if (a->binding) {
            if (a->runtime_value) {
                module_snapshot_bound_value(g, to, a->id, site);
            } else {
                snprintf(field, sizeof field, "data_%zu", a->id); module_snapshot_pointer(g, to, field);
                snprintf(field, sizeof field, "flags_%zu", a->id); module_snapshot_pointer(g, to, field);
            }
            if (g->write_hooks && !a->readonly && !a->external_storage) {
                snprintf(field, sizeof field, "binding_%zu", a->id); module_snapshot_binding(g, to, field);
            }
        }
        size_t types[] = {a->record_type, a->payload_type};
        for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
            if (!types[i] || a->runtime_value || (!a->binding && cgen_runtime_aggregate(g, a))) continue;
            cgen_ensure_memory_scope(g);
            cgen_module_pointer(g, to); fprintf(g->out, "->type_%zu = euc_record_type_capture(&euc_memory_%zu, ", types[i], g->cleanup->id);
            cgen_module_pointer(g, to); fprintf(g->out, "->type_%zu, ", types[i]); cgen_location(g, site->span); fputs(");\n", g->out);
        }
    }
    for (Capture *c = module->environment; c; c = c->next) {
        if (c->place.kind == VALUE_NATIVE) {
            Variable *v = c->place.storage.scalar;
            if (v->definition_identity) continue;
            snprintf(field, sizeof field, "capture_euc_c_%zu", v->id);
            if (!v->shared) {
                char origin[96];
                snprintf(origin, sizeof origin, "capture_euc_origin_%zu", v->id);
                module_snapshot_scalar_reference(g, to, field, origin);
            } else module_snapshot_pointer(g, to, field);
            snprintf(field, sizeof field, "capture_euc_ci_%zu", v->id); module_snapshot_pointer(g, to, field);
        } else {
            AggregateStorage *a = c->place.storage.aggregate;
            snprintf(field, sizeof field, "capture_euc_a_%zu", a->id); module_snapshot_pointer(g, to, field);
            snprintf(field, sizeof field, "capture_euc_owner_%zu", a->id); module_snapshot_pointer(g, to, field);
            if (c->place.has_flags) {
                snprintf(field, sizeof field, "capture_euc_ai_%zu", a->id); module_snapshot_pointer(g, to, field);
            }
        }
        if (g->write_hooks && c->writable) {
            size_t id = c->place.kind == VALUE_NATIVE ? c->place.storage.scalar->id : c->place.storage.aggregate->id;
            snprintf(field, sizeof field, "capture_euc_hook_%zu.instance", id); module_snapshot_pointer(g, to, field);
        }
    }
    ModuleCapture *lists[] = {module->environment_modules, module->type_captures};
    for (size_t i = 0; i < sizeof lists / sizeof *lists; i++)
        for (ModuleCapture *c = lists[i]; c; c = c->next) {
            snprintf(field, sizeof field, "%s_%zu", i ? "type_env" : "capture_euc_m", c->instance->id);
            module_snapshot_pointer(g, to, field);
            if (g->write_hooks) {
                snprintf(field, sizeof field, "%s_%zu.instance", i ? "type_hook" : "capture_euc_mh", c->instance->id);
                module_snapshot_pointer(g, to, field);
            }
        }
    for (ReceiverCapture *c = module->receivers; c; c = c->next) {
        snprintf(field, sizeof field, "outer_%zu", c->module->id); module_snapshot_pointer(g, to, field);
    }
    for (ModuleInstance *i = g->instances; i && !g->failed; i = i->next) {
        if (i->parent != module || !i->symbol) continue;
        if (i->reference) {
            snprintf(field, sizeof field, "child_%zu", i->id); module_snapshot_pointer(g, to, field);
            if (g->write_hooks) {
                snprintf(field, sizeof field, "module_hook_%zu", i->id); module_snapshot_binding(g, to, field);
                for (size_t k = 0; k < i->hook_capacity; k++) {
                    snprintf(field, sizeof field, "module_path_%zu[%zu]", i->id, k); module_snapshot_binding(g, to, field);
                }
            }
        }
    }

    }
    cgen_module_receivers_dispose(&walk);
}

/* Validate a complete value after all stores or relocations. A null phase
 * uses assignment checks, which exclude the currently active owner. The
 * root reference hook checks the root itself and its exporting owners. */
static void module_value_invariants(Generator *g, AstNode *target, AstNode *site,
                                       const char *phase, size_t depth)
{
    ModuleFieldWalk walk = {.constants = true};
    ModuleInstance *root = cgen_module_receiver(g, target);
    if (!root) return;
    cgen_module_fields_push(g, &walk, target, NULL, cgen_module_place(g, root).module, NULL, site);
    ModuleFieldEvent event;
    while (!g->failed && (event = cgen_module_fields_next(&walk)) != MODULE_FIELD_END) {
        ModuleFieldFrame *frame = walk.top;
        AstNode *target = frame->left_source;
        if (event == MODULE_FIELD_ENTER) continue;
        ModuleInstance *to = cgen_module_receiver(g, target);
        if (!to) break;
        if (event == MODULE_FIELD_LEAVE) {
    for (AggregateStorage *field = g->aggregates; field && !g->failed; field = field->next) {
        if (field->module != cgen_module_place(g, to).module || field->binding ||
            cgen_array_element_type(g, &field->layout).kind != TYPE_RECORD) continue;
        RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &field->layout), site);
        if (!record || !record->native_components) continue;
        AstNode selected = {.kind = AST_SELECT, .symbol = field->symbol, .span = site->span,
            .scope = cgen_module_place(g, to).module->type->scope,
            .as.select = {.base = target, .field = field->symbol->name, .length = field->symbol->length}};
        AggregateStorage *value = cgen_aggregate_value(g, &selected);
        if (value) {
            AggregateStorage view = cgen_aggregate_runtime_view(g, value, site);
            fputs("euc_record_value_check(", g->out); cgen_record_value_expression(g, &view);
            fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
        }
    }

            if (phase) module_invariant_call(g, frame->module, to, site->span, phase);
            else if (depth || frame->parent) module_assignment_check(g, to, site->span);
            if (frame->close_loop) fputs("}\n", g->out);
            continue;
        }
        AstNode *name = frame->name;
        ModuleInstance *child = cgen_module_instance(g, name->symbol);
        if (child && child->reference) continue;
        AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
        if (!child && (!a || a->binding ||
            !cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)))) continue;
        AstNode selected = {.kind = AST_SELECT, .symbol = name->symbol, .span = site->span,
            .scope = frame->module->type->scope,
            .as.select = {.base = target, .field = name->as.text.data, .length = name->as.text.length}};
        if (child) {
            cgen_module_fields_push(g, &walk, &selected, NULL, cgen_module_place(g, child).module, NULL, site);
        } else {
            AggregateStorage *array = cgen_aggregate_value(g, &selected);
            if (!array) break;
            size_t index = ++g->serial;
            fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
            cgen_array_count(g, &array->layout);
            fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
            ModuleArrayElementView *element = module_array_value_view(g, array, index, site);
            if (element && cgen_module_fields_push(g, &walk, &element->name, NULL,
                cgen_module_place(g, &element->instance).module, NULL, site)) walk.top->close_loop = true;
            else fputs("}\n", g->out);
        }
    }
    cgen_module_fields_dispose(&walk);
}

/* Each physical frame/context pair has one copy helper. Register the helper
 * before following captures so shared dependency graphs do not expand C code. */
unsigned cgen_module_helper_features(const ModuleFreezeRoutine *helper)
{
    return (helper->freeze ? 1u << MODULE_FREEZE_HELPER : 0) |
        (helper->shared ? 1u << MODULE_SHARED_HELPER : 0) |
        (helper->native ? 1u << MODULE_NATIVE_HELPER : 0) |
        (helper->definition ? 1u << MODULE_DEFINITION_HELPER : 0) |
        (helper->array_contexts ? 1u << MODULE_ARRAY_CONTEXT_HELPER : 0) |
        (helper->external ? 1u << MODULE_EXTERNAL_HELPER : 0) |
        (helper->measure ? 1u << MODULE_MEASURE_HELPER : 0);
}

void cgen_emit_module_freezer(Generator *g, ModuleFreezeRoutine *f, unsigned pending)
{
    FILE *body = tmpfile();
    if (!body) {
        cgen_error(g, &f->site, "cannot create temporary module environment output"); return;
    }
    FILE *saved = g->out;
    Routine *current = g->current;
    CleanupScope *cleanup = g->cleanup;
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    bool global = g->global_declarations;
    size_t memory = ++g->serial;
    CleanupScope scope = {.id = memory};
    g->out = body; g->current = &f->routine; g->cleanup = &scope;
    g->definition = (DefinitionContext){NULL, NULL}; g->global_declarations = false;
    fprintf(g->globals, "#define euc_memory_%zu (*euc_owner)\n", memory);
    if (pending & (1u << MODULE_FREEZE_HELPER)) {
        fprintf(body, "void *euc_known = euc_module_freeze_find(euc_freeze, euc_m_%zu, (size_t)%zu);\n"
            "if (euc_known) return euc_known;\n"
            "EucModule_%zu *euc_m_%zu = euc_array_allocate_fields_aligned(euc_owner, 1, sizeof(EucModule_%zu), 0, _Alignof(EucModule_%zu), ",
            f->from->id, f->module->id, f->module->id, f->to->id, f->module->id, f->module->id);
        cgen_location(g, f->site.span); fputs(");\n", body);
        fprintf(body, "*euc_m_%zu = *euc_m_%zu;\neuc_module_freeze_remember(euc_freeze, euc_m_%zu, euc_m_%zu, (size_t)%zu, ",
            f->to->id, f->from->id, f->from->id, f->to->id, f->module->id);
        cgen_location(g, f->site.span); fputs(");\n", body);
        g->definition = (DefinitionContext){f->from, f->from};
        module_snapshot_contents(g, f->to, &f->target, &f->source, &f->site, NULL);
        module_result_environment(g, &f->target, &f->site, memory, 0);
        fprintf(body, "return euc_m_%zu;\n", f->to->id);
        fprintf(g->functions, "static EucModule_%zu *euc_freeze_%zu(EucModule_%zu *euc_m_%zu, EucMemoryScope *euc_owner, EucModuleFreeze *euc_freeze) {\n",
            f->module->id, f->id, f->module->id, f->from->id);
        cgen_copy_output(g, body, g->functions, &f->site); fputs("}\n", g->functions);
    }
    if (pending & (1u << MODULE_DEFINITION_HELPER)) {
        g->out = g->functions;
        fprintf(g->out, "static EucModule_%zu *euc_definition_%zu(EucModule_%zu *euc_m_%zu, EucMemoryScope *euc_owner, const char *file, size_t line, size_t column) {\n"
            "EucModule_%zu *euc_m_%zu = euc_array_value_allocate(euc_owner, 1, sizeof(EucModule_%zu), ",
            f->module->id, f->id, f->module->id, f->from->id, f->module->id, f->to->id, f->module->id);
        fputs("file, line, column);\n", g->out);
        fprintf(g->out, "memcpy(euc_m_%zu, euc_m_%zu, offsetof(EucModule_%zu, definition_end));\n",
            f->to->id, f->from->id, f->module->id);
        if (f->module->memory) fprintf(g->out, "euc_m_%zu->memory = (EucMemoryScope){0};\n", f->to->id);
        module_snapshot_shared_contexts(g, f->to, &f->site);
        g->definition = (DefinitionContext){f->to, f->to};
        module_result_type_environment(g, &f->target, &f->site, memory, 0);
        fprintf(g->out, "return euc_m_%zu;\n}\n", f->to->id);
    }
    fclose(body);
    if (pending & (1u << MODULE_SHARED_HELPER)) {
        size_t transfer = ++g->serial;
        fprintf(g->globals, "#define euc_transfer_%zu (*euc_changes_%zu)\n", transfer, transfer);
        fprintf(g->functions, "static void euc_module_binding_references_%zu(void *euc_frame, EucReferenceTransfer *euc_changes_%zu) {\n"
            "EucModule_%zu *euc_m_%zu = euc_frame; (void)euc_m_%zu; (void)euc_changes_%zu;\n",
            f->id, transfer, f->module->id, f->from->id, f->from->id, transfer);
        g->out = g->functions;
        cgen_module_value_references(g, f->from, transfer, false, f->site.span, 0);
        fputs("}\n", g->functions);
    }
    if (pending & (1u << MODULE_ARRAY_CONTEXT_HELPER)) {
        size_t transfer = ++g->serial;
        fprintf(g->globals, "#define euc_transfer_%zu (*euc_changes_%zu)\n", transfer, transfer);
        g->out = g->functions;
        fprintf(g->functions, "static inline void euc_module_binding_contexts_%zu(void *euc_frame, EucReferenceTransfer *euc_changes_%zu) {\n"
            "EucModule_%zu *euc_m_%zu = euc_frame; (void)euc_m_%zu; (void)euc_changes_%zu;\n",
            f->id, transfer, f->module->id, f->from->id, f->from->id, transfer);
        module_shared_references(g, f->from, &transfer, false, f->site.span);
        fputs("}\n", g->functions);
    }
    g->out = saved; g->current = current; g->cleanup = cleanup;
    g->definition = (DefinitionContext){environment, owner}; g->global_declarations = global;
}

/* Clone the complete owned graph before relocating any stored binding.
 * Array elements share the outer value's map, including dynamic payloads. */
static void module_snapshot_contents_body(Generator *g, ModuleInstance *to, AstNode *target,
                                     AstNode *source, AstNode *site, const char *phase)
{
    ModuleInstance *from = cgen_module_receiver(g, source);
    if (!from) { cgen_error(g, site, "module snapshot requires an addressable module value"); return; }
    bool outer = !g->snapshot_relocations;
    if (outer) {
        g->snapshot_relocations = ++g->serial;
        fprintf(g->out, "{\nEucModuleRelocations euc_relocations_%zu = {0};\n", g->snapshot_relocations);
    }
    to->context = cgen_module_place(g, from).context;
    size_t id = ++g->serial;
    fputc('*', g->out); cgen_module_pointer(g, to); fputs(" = *", g->out); cgen_module_pointer(g, from); fputs(";\n", g->out);
    if (g->write_hooks) {
        cgen_module_pointer(g, to); fputs("->assignment_binding.source = (EucInvariant){0};\n", g->out);
    }
    FILE *map = tmpfile();
    if (!map) { cgen_error(g, site, "cannot create temporary module snapshot output"); return; }
    FILE *out = g->out; g->out = map;
    fputc('{', map); cgen_module_pointer(g, from); fputs(", ", map); cgen_module_pointer(g, to);
    fprintf(map, ", sizeof(EucModule_%zu)},\n", cgen_module_place(g, to).module->id); g->out = out;
    module_snapshot_storage(g, target, source, site, map, 0);
    fprintf(g->out, "EucModuleRelocation euc_map_%zu[] = {\n", id);
    cgen_copy_output(g, map, g->out, site); fputs("};\n", g->out); fclose(map);
    fprintf(g->out, "euc_module_relocations_append(&euc_relocations_%zu, euc_map_%zu, sizeof(euc_map_%zu) / sizeof(*euc_map_%zu), ",
        g->snapshot_relocations, id, id, id);
    cgen_location(g, site->span); fputs(");\n", g->out);
    if (outer) {
        module_snapshot_references(g, target, site, 0);
        if (phase) module_value_invariants(g, target, site, phase, 0);
        fprintf(g->out, "free(euc_relocations_%zu.items);\n}\n", g->snapshot_relocations);
        g->snapshot_relocations = 0;
    }
    fprintf(g->out, "(void)euc_m_%zu;\n", to->id);
}

static void module_snapshot_contents(Generator *g, ModuleInstance *to, AstNode *target,
                                     AstNode *source, AstNode *site, const char *phase)
{
    AstNode *saved = g->operation_site;
    g->operation_site = site;
    module_snapshot_contents_body(g, to, target, source, site, phase);
    g->operation_site = saved;
}

void cgen_module_snapshot_value(Generator *g, ModuleInstance *to, AstNode *target,
                                  AstNode *source, AstNode *site, bool global, const char *phase)
{
    ModuleInstance *from = cgen_module_receiver(g, source);
    if (!from) { cgen_error(g, site, "module snapshot requires an addressable module value"); return; }
    to->module = cgen_module_place(g, from).module; to->identity = cgen_module_instance_identifier(g, source, site->scope);
    to->context = cgen_module_place(g, from).context; to->reference = true;
    to->definition_only = from->definition_only;
    size_t id = ++g->serial;
    FILE *storage = global ? g->globals : g->out;
    if (to->shared_binding) {
        /* A lazy expression may create this binding only on one branch. */
        storage = g->current ? g->functions : g->globals;
        g->uses_collection_runtime = true;
        ModuleFreezeRoutine *helper = module_freezer(g, to, to->symbol, site, MODULE_SHARED_HELPER);
        if (!helper) return;
        fprintf(storage, "%sEucSharedBinding *euc_binding_%zu = NULL;\n%sEucModule_%zu *euc_m_%zu = NULL;\n",
            g->current ? "" : "static ", to->id, g->current ? "" : "static ", cgen_module_place(g, to).module->id, to->id);
        fprintf(g->out, "euc_binding_%zu = euc_shared_module_create(sizeof(EucModule_%zu), _Alignof(EucModule_%zu), euc_module_binding_references_%zu, ",
            to->id, helper->module->id, helper->module->id, helper->id);
        cgen_location(g, site->span); fputs(");\n", g->out);
        fprintf(g->out, "euc_m_%zu = euc_binding_%zu->module->frame;\n", to->id, to->id);
    } else {
        fprintf(storage, "%sEucModule_%zu euc_snapshot_frame_%zu;\n%sEucModule_%zu *euc_m_%zu;\n",
            global ? "static " : "", cgen_module_place(g, to).module->id, id,
            global ? "static " : "", cgen_module_place(g, to).module->id, to->id);
        fprintf(g->out, "euc_m_%zu = &euc_snapshot_frame_%zu;\n", to->id, id);
    }
    if (g->write_hooks) {
        fprintf(storage, "%sEucInvariant euc_mh_%zu;\n", global ? "static " : "", to->id);
        fprintf(g->out, "euc_mh_%zu = (EucInvariant){0};\n(void)euc_mh_%zu;\n", to->id, to->id);
    }
    CleanupScope *saved = g->cleanup;
    CleanupScope binding_scope = {.id = id, .allocated = true, .parent = saved};
    if (to->shared_binding) {
        fprintf(g->globals, "#define euc_memory_%zu (euc_binding_%zu->module->memory)\n", id, to->id);
        g->cleanup = &binding_scope;
    }
    if (to->definition_only) {
        fputs("memcpy(", g->out); cgen_module_pointer(g, to); fputs(", ", g->out);
        cgen_module_pointer(g, from);
        fprintf(g->out, ", offsetof(EucModule_%zu, definition_end));\n", cgen_module_place(g, to).module->id);
        if (cgen_module_place(g, to).module->memory) {
            cgen_module_pointer(g, to); fputs("->memory = (EucMemoryScope){0};\n", g->out);
        }
        module_snapshot_shared_contexts(g, to, site);
    } else module_snapshot_contents(g, to, target, source, site, phase);
    if (to->shared_binding) {
        fputs("{\nEucModuleFreeze euc_freeze_state = {0};\nEucModuleFreeze *euc_freeze = &euc_freeze_state;\n(void)euc_freeze;\n", g->out);
        if (to->definition_only) module_result_type_environment(g, target, site, id, 0);
        else module_result_environment(g, target, site, id, 0);
        fputs("euc_memory_release(&euc_freeze_state.scratch);\n}\n", g->out);
        g->cleanup = saved;
    }
}

static void module_array_snapshot_empty(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site)
{
    if (source->layout.dynamic || !source->layout.count) {
        size_t type = source->record_type;
        if (source->runtime_value) {
            AggregateStorage view = cgen_aggregate_runtime_view(g, source, site);
            type = cgen_aggregate_leaf_type(g, &view);
        }
        fputs("if (!(", g->out); cgen_array_count(g, &source->layout);
        fputs(")) {\n", g->out);
        /* Empty described arrays have no physical frame in their payload.
         * Their descriptor owns the definition context for the sentinel. */
        if (type) fprintf(g->out, "if (euc_type_%zu->native_context) {\n", type);
        fprintf(g->out, "*((%s *)euc_a_%zu) = *((const %s *)",
            cgen_native_ctype(g, cgen_array_element_type(g, &target->layout), false), target->id,
            cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), false));
        if (type) fprintf(g->out, "euc_type_%zu->native_context);\n", type);
        else fprintf(g->out, "euc_a_%zu);\n", source->id);
        if (type) fprintf(g->out, "} else { memset(euc_a_%zu, 0, sizeof(%s)); }\n", target->id,
            cgen_native_ctype(g, cgen_array_element_type(g, &target->layout), false));
        size_t index = ++g->serial;
        fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", index);
        ModuleArrayElementView *view = module_array_value_view(g, target, index, site);
        cgen_ensure_memory_scope(g);
        size_t memory = target->memory_scope ? target->memory_scope : g->cleanup->id;
        fputs("EucModuleFreeze euc_freeze_state = {0};\nEucModuleFreeze *euc_freeze = &euc_freeze_state;\n(void)euc_freeze;\n", g->out);
        if (view) {
            if (cgen_module_place(g, &view->instance).module->memory) {
                cgen_module_pointer(g, &view->instance); fputs("->memory = (EucMemoryScope){0};\n", g->out);
            }
            module_snapshot_shared_contexts(g, &view->instance, site);
            module_result_type_environment(g, &view->name, site, memory, 0);
        }
        fputs("euc_memory_release(&euc_freeze_state.scratch);\n}\n", g->out);
    }
}

void cgen_module_array_snapshot(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site)
{
    bool outer = !g->snapshot_relocations;
    if (outer) {
        g->snapshot_relocations = ++g->serial;
        fprintf(g->out, "{\nEucModuleRelocations euc_relocations_%zu = {0};\n", g->snapshot_relocations);
    }
    /* Empty definition frames retain contexts in the same destination
     * owner as ordinary elements, including persistent shared bindings. */
    CleanupScope owner = {.id = target->memory_scope, .parent = g->cleanup};
    CleanupScope *saved = g->cleanup;
    if (target->memory_scope) g->cleanup = &owner;
    module_array_snapshot_empty(g, target, source, site);
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &source->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *a = module_array_value_view(g, target, index, site);
    ModuleArrayElementView *b = module_array_value_view(g, source, index, site);
    if (a && b) module_snapshot_contents(g, &a->instance, &a->name, &b->name, site, "after array value copy");
    fputs("}\n", g->out);
    g->cleanup = saved;
    if (outer) {
        cgen_module_array_snapshot_finish(g, target, site, NULL);
        cgen_module_array_snapshot_finish(g, target, site, "after array value copy");
        fprintf(g->out, "free(euc_relocations_%zu.items);\n}\n", g->snapshot_relocations);
        g->snapshot_relocations = 0;
    }
}

void cgen_module_array_snapshot_finish(Generator *g, AggregateStorage *array, AstNode *site, const char *phase)
{
    if (phase && g->defer_module_checks) return;
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *value = module_array_value_view(g, array, index, site);
    if (value) {
        if (phase) module_value_invariants(g, &value->name, site, phase, 0);
        else module_snapshot_references(g, &value->name, site, 0);
    }
    fputs("}\n", g->out);
}

void cgen_module_array_result_environment(Generator *g, AggregateStorage *array, AstNode *site, size_t owner)
{
    if (array->layout.dynamic || !array->layout.count) {
        fputs("if (!(", g->out); cgen_array_count(g, &array->layout); fputs(")) {\n", g->out);
        size_t empty = ++g->serial;
        fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", empty);
        ModuleArrayElementView *type = module_array_value_view(g, array, empty, site);
        if (type) module_result_type_environment(g, &type->name, site, owner, 0);
        fputs("}\n", g->out);
    }
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_module_copy_%zu = 0; euc_module_copy_%zu < ", index, index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; ++euc_module_copy_%zu) {\n", index);
    ModuleArrayElementView *value = module_array_value_view(g, array, index, site);
    if (value) {
        cgen_module_result_ready(g, &value->name, site, 0);
        module_result_environment(g, &value->name, site, owner, 0);
    }
    fputs("}\n", g->out);
}

static void native_module_memory(Generator *g, ModuleInstance *value, AstNode *site, bool detach, size_t depth)
{
    (void)depth;
    OwnedModuleWalk walk = {0};
    owned_module_push(g, &walk, value, site, false);
    ModuleFieldEvent event;
    while (!g->failed && (event = owned_module_next(g, &walk, site)) != MODULE_FIELD_END) {
        OwnedModuleFrame *frame = walk.top;
        if (event == MODULE_FIELD_LEAVE) {
            if (frame->close_loop) fputs("}\n", g->out);
            continue;
        }
        ModuleInstance *value = frame->instance;
        ModuleNamespace *module = cgen_module_place(g, value).module;
    cgen_module_pointer(g, value); fputs("->managed_memory = true;\n", g->out);
    if (g->checks) {
        cgen_module_pointer(g, value); fputs("->reference_origin = euc_reference_origin(value.owner);\n", g->out);
        if (module->memory) {
            cgen_module_pointer(g, value); fputs("->memory.reference_origin = euc_reference_origin(value.owner);\n", g->out);
        }
    }
    if (module->memory) {
        fprintf(g->out, "euc_record_module_memory%s(value.owner, &", detach ? "_detach" : ""); cgen_module_pointer(g, value);
        fputs("->memory", g->out);
        if (!detach) { fputs(", ", g->out); cgen_location(g, site->span); }
        fputs(");\n", g->out);
    }

    }
    owned_module_dispose(&walk);
}

void cgen_module_external_memory(Generator *g, ModuleInstance *instance, AstNode *site)
{
    cgen_ensure_memory_scope(g);
    size_t owner = ++g->serial;
    fprintf(g->out, "EucMemoryScope *euc_external_owner_%zu = &euc_memory_%zu;\n"
        "{ EucRecordValue value = {.owner = euc_external_owner_%zu}; (void)value;\n", owner, g->cleanup->id, owner);
    native_module_memory(g, instance, site, false, 0);
    fputs("}\n", g->out);
}

void cgen_emit_native_module(Generator *g, ModuleFreezeRoutine *f)
{
    FILE *out = g->out;
    Routine *current = g->current;
    CleanupScope *cleanup = g->cleanup;
    DefinitionContext definition = g->definition;
    bool global = g->global_declarations, private = g->private_operations;
    g->private_operations = true;
    bool inputs = f->module->environment || f->module->environment_modules || f->module->type_captures || f->module->receivers;
    g->out = g->functions; g->current = &f->routine; g->global_declarations = false;
    size_t owner = ++g->serial, map = ++g->serial, relocate_map = ++g->serial;
    CleanupScope scope = {.id = owner, .allocated = true};
    g->cleanup = &scope;
    fprintf(g->globals, "#define euc_memory_%zu (*value.owner)\n", owner);
    fprintf(g->globals, "#define euc_relocations_%zu (euc_native_copy->map)\n", map);
    fprintf(g->globals, "#define euc_relocations_%zu (*relocations)\n", relocate_map);
    SourceSpan source = f->site.span;
    SourceSpan callback_source = g->native_callback_source;
    g->native_callback_source = source;
    f->site.span.file_name = cgen_native_callback_location;
    f->source.span = f->target.span = f->site.span;
    f->to->type_environment = inputs ? f->from : NULL;
    g->definition = (DefinitionContext){NULL, NULL};
    if (inputs) {
        fprintf(g->out, "static void *euc_native_context_%zu(const void *source, EucMemoryScope *owner, const char *file, size_t line, size_t column) {\n"
            "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = euc_array_value_allocate(owner, 1, sizeof(EucModule_%zu), file, line, column);\n"
            "*euc_m_%zu = *(const EucModule_%zu *)source; EucRecordValue value = {.owner = owner}; (void)value;\n",
            f->id, f->module->id, f->to->id, f->module->id, f->to->id, f->module->id);
        if (f->module->memory) {
            cgen_module_pointer(g, f->to); fputs("->memory = (EucMemoryScope){0};\n", g->out);
        }
        module_snapshot_shared_contexts(g, f->to, &f->site);
        g->definition = (DefinitionContext){f->to, f->to};
        module_result_type_environment(g, &f->target, &f->site, owner, 0);
        fprintf(g->out, "return euc_m_%zu;\n}\n", f->to->id);
        fprintf(g->out, "static bool euc_native_context_equal_%zu(const void *a, const void *b) {\n"
            "const EucModule_%zu *left = a, *right = b; (void)left; (void)right;\n",
            f->id, f->module->id);
        for (Capture *capture = f->module->environment; capture; capture = capture->next) {
            if (capture->place.kind != VALUE_NATIVE) continue;
            Variable *v = capture->place.storage.scalar;
            if (v->definition_identity)
                fprintf(g->out, "if (left->definition_%zu != right->definition_%zu) return false;\n", v->id, v->id);
        }
        for (ModuleContract *contract = f->module->contracts; contract; contract = contract->next) {
            if (!module_identity_contract(g, f->module, contract)) continue;
            if (cgen_structured_type_value(contract->type)) {
                fprintf(g->out, "if (left->contract_%zu.valid != right->contract_%zu.valid || (left->contract_%zu.valid && !euc_record_constants_equal(&left->contract_%zu.value, &right->contract_%zu.value))) return false;\n",
                    contract->id, contract->id, contract->id, contract->id, contract->id);
            } else if (contract->type.kind == TYPE_SET) {
                SetLayout *set = cgen_set_layout(g, contract->type);
                if (set) fprintf(g->out, "if (left->contract_%zu.valid != right->contract_%zu.valid || (left->contract_%zu.valid && !euc_set_equal(left->contract_%zu.value.words, right->contract_%zu.value.words, (size_t)%zu))) return false;\n",
                    contract->id, contract->id, contract->id, contract->id, contract->id, set->domain.bits);
            } else fprintf(g->out, "if (left->contract_%zu.valid != right->contract_%zu.valid || (left->contract_%zu.valid && !euc_type_argument_equal(left->contract_%zu, right->contract_%zu))) return false;\n",
                contract->id, contract->id, contract->id, contract->id, contract->id);
        }
        fputs("return true;\n}\n", g->out);
    }
    g->definition = (DefinitionContext){NULL, NULL};
    fprintf(g->out, "static void euc_native_initialize_%zu(EucRecordValue value, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data;\n",
        f->id, f->module->id, f->to->id);
    if (inputs)
        fprintf(g->out, "EucModule_%zu *euc_m_%zu = (EucModule_%zu *)value.type->native_context;\n",
            f->module->id, f->from->id, f->module->id);
    size_t origin = g->checks ? ++g->serial : 0;
    if (origin) fprintf(g->out, "const EucReferenceOrigin euc_origin_%zu = euc_reference_origin(value.owner);\n", origin);
    g->definition = (DefinitionContext){inputs ? f->from : NULL, inputs ? f->from : NULL};
    cgen_module_initialize(g, f->module, f->to, f->site.span, origin);
    g->definition = (DefinitionContext){NULL, NULL};
    if (g->write_hooks) {
        cgen_module_pointer(g, f->to); fputs("->assignment_binding.source = value.write_hook;\n", g->out);
    }
    native_module_memory(g, f->to, &f->site, false, 0);
    fputs("}\n", g->out);
    fprintf(g->out, "static void euc_native_detach_%zu(EucRecordValue value, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data; (void)euc_m_%zu;\n",
        f->id, f->module->id, f->to->id, f->to->id);
    native_module_memory(g, f->to, &f->site, true, 0);
    fputs("}\n", g->out);
    fprintf(g->out, "static void euc_native_finalize_%zu(EucRecordValue value, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data;\n"
        "if (euc_m_%zu->native_retired) return;\n", f->id, f->module->id, f->to->id, f->to->id);
    g->definition = (DefinitionContext){f->to, f->to};
    cgen_module_finalize(g, f->module, f->to, f->site.span);
    cgen_module_pointer(g, f->to); fputs("->native_retired = true;\n}\n", g->out);
    fprintf(g->out, "static void euc_native_ready_%zu(EucRecordValue value, const char *message, const char *file, size_t line, size_t column) {\n"
        "(void)message; (void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data; (void)euc_m_%zu;\n",
        f->id, f->module->id, f->from->id, f->from->id);
    g->definition = (DefinitionContext){f->from, f->from};
    AstNode ready_site = f->site; ready_site.scope = NULL;
    module_result_ready_mode(g, &f->source, &ready_site, 0, true);
    fputs("}\n", g->out);
    fprintf(g->out, "static void euc_native_relocate_%zu(void *frame, EucMemoryScope *euc_owner, const EucModuleRelocations *relocations, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; (void)relocations; (void)euc_owner; EucModule_%zu *euc_m_%zu = frame; (void)euc_m_%zu;\n",
        f->id, f->module->id, f->to->id, f->to->id);
    CleanupScope relocate_scope = {.id = ++g->serial, .allocated = true};
    fprintf(g->globals, "#define euc_memory_%zu (*euc_owner)\n", relocate_scope.id);
    g->cleanup = &relocate_scope;
    size_t relocations = g->snapshot_relocations;
    g->snapshot_relocations = relocate_map;
    g->definition = (DefinitionContext){f->to, f->to};
    module_snapshot_references(g, &f->target, &f->site, 0);
    g->cleanup = &scope;
    fputs("}\n", g->out);
    bool copyable = semantic_operation_exported(f->module->type->as.type_form.exports, ":=") &&
        !cgen_contains_owned_values(g, f->module->type, OWNED_FINAL_ACTIONS) &&
        !cgen_contains_owned_values(g, f->module->type, OWNED_COLLECTION_STATE);
    if (!copyable) {
        fprintf(g->out, "static void euc_native_copy_%zu(EucRecordValue value, EucRecordValue source, EucRecordCopyContext *context, const char *file, size_t line, size_t column) {\n"
            "(void)value; (void)source; (void)context; (void)euc_native_relocate_%zu;\n"
            "euc_fail(file, line, column, \"module value is not assignable\");\n}\n", f->id, f->id);
    } else {
        bool handled = g->value_read_handled;
        g->value_read_handled = true;
        fprintf(g->out, "static void euc_native_copy_%zu(EucRecordValue value, EucRecordValue source, EucRecordCopyContext *context, const char *file, size_t line, size_t column) {\n"
            "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data; EucModule_%zu *euc_m_%zu = source.data;\n"
            "if (context->snapshot) { EucRecordModuleCopy *euc_native_copy = euc_record_module_copy(context, file, line, column);\n",
            f->id, f->module->id, f->to->id, f->module->id, f->from->id);
        g->snapshot_relocations = map;
        g->definition = (DefinitionContext){f->from, f->from};
        module_snapshot_contents(g, f->to, &f->target, &f->source, &f->site, NULL);
        if (inputs) {
            g->definition = (DefinitionContext){f->to, f->to};
            module_result_type_environment(g, &f->target, &f->site, owner, 0);
        }
        native_module_memory(g, f->to, &f->site, false, 0);
        fprintf(g->out, "euc_record_module_copy_frame(context, value.data, value.owner, euc_native_relocate_%zu, file, line, column);\n} else {\n", f->id);
        g->snapshot_relocations = relocations;
        bool borrowed = g->borrowed_values, deferred = g->defer_module_checks;
        g->borrowed_values = g->defer_module_checks = true;
        const char *copy_policy = g->copy_policy;
        g->copy_policy = "context->checked";
        FILE *stores = tmpfile();
        if (!stores) cgen_error(g, &f->site, "cannot create native module assignment output");
        else {
            module_copy_parts(g, &f->target, &f->source, &f->site, f->module, f->module, stores, 0, 0);
            cgen_copy_output(g, stores, g->out, &f->site); fclose(stores);
        }
        g->copy_policy = copy_policy;
        g->borrowed_values = borrowed; g->defer_module_checks = deferred;
        g->value_read_handled = handled;
        fputs("}\n}\n", g->out);
    }
    g->snapshot_relocations = relocations;
    fprintf(g->out, "static void euc_native_check_%zu(EucRecordValue value, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data; (void)euc_m_%zu;\n",
        f->id, f->module->id, f->to->id, f->to->id);
    module_value_invariants(g, &f->target, &f->site, NULL, 0);
    module_assignment_check(g, f->to, f->site.span);
    fputs("}\n", g->out);
    fprintf(g->out, "static bool euc_native_equal_%zu(EucRecordValue a, EucRecordValue b, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = a.data; EucModule_%zu *euc_m_%zu = b.data; (void)euc_m_%zu; (void)euc_m_%zu;\n",
        f->id, f->module->id, f->from->id, f->module->id, f->to->id, f->from->id, f->to->id);
    if (cgen_contains_owned_values(g, f->module->type, OWNED_COLLECTION_STATE)) fputs("return false;\n}\n", g->out);
    else {
        bool handled = g->value_read_handled;
        g->value_read_handled = true;
        size_t equal = module_equal_parts(g, &f->source, &f->target, &f->site, f->module, f->module, 0);
        g->value_read_handled = handled;
        fprintf(g->out, "return euc_t_%zu;\n}\n", equal);
    }
    if (cgen_contains_tracked_pointers(g, f->module->type)) {
        /* The aggregate owner retires a native frame once. Keep physical views
         * intact, as in the existing native module-array reference visitor. */
        size_t transfer = ++g->serial;
        fprintf(g->globals, "#define euc_transfer_%zu (*changes)\n", transfer);
        fprintf(g->out, "static void euc_native_references_%zu(EucRecordValue value, EucReferenceTransfer *changes, bool add, bool clear, const char *file, size_t line, size_t column) {\n"
            "(void)changes; (void)clear; (void)file; (void)line; (void)column; EucModule_%zu *euc_m_%zu = value.data; (void)euc_m_%zu;\nif (add) {\n",
            f->id, f->module->id, f->from->id, f->from->id);
        cgen_module_value_references(g, f->from, transfer, true, f->site.span, 0);
        fprintf(g->out, "} else if (!euc_m_%zu->native_retired) {\n", f->from->id);
        cgen_module_value_references(g, f->from, transfer, false, f->site.span, 0);
        fputs("}\n}\n", g->out);
    }
    fprintf(g->out, "static const EucRecordNativeOperations euc_native_ops_%zu = {\n"
        ".initialize = euc_native_initialize_%zu, .ready = euc_native_ready_%zu, .finalize = euc_native_finalize_%zu, .detach_storage = euc_native_detach_%zu, .copy = euc_native_copy_%zu, .equal = euc_native_equal_%zu, .check = euc_native_check_%zu",
        f->id, f->id, f->id, f->id, f->id, f->id, f->id, f->id);
    if (f->module->frame)
        fprintf(g->out, ", .abi = &euc_native_abi_%zu", f->module->frame->id);
    if (cgen_contains_tracked_pointers(g, f->module->type))
        fprintf(g->out, ", .references = euc_native_references_%zu", f->id);
    if (inputs)
        fprintf(g->out, ", .copy_context = euc_native_context_%zu, .equal_context = euc_native_context_equal_%zu", f->id, f->id);
    fprintf(g->out, ", .external = &euc_external_ops_%zu", f->id);
    fprintf(g->out, ", .measure = &euc_measure_ops_%zu", f->id);
    fputs("};\n", g->out);
    f->site.span = source; f->source.span = f->target.span = source;
    g->native_callback_source = callback_source;
    g->out = out; g->current = current; g->cleanup = cleanup;
    g->definition = definition; g->global_declarations = global; g->private_operations = private;
}

/* A captured module-array constant owns one language copy. Preserve its
 * native snapshot in the same shared binding core as described aggregates. */
void cgen_preserve_module_array_binding(Generator *g, AggregateStorage *value, AstNode *site)
{
    size_t index = ++g->serial;
    fprintf(g->out, "const size_t euc_module_copy_%zu = 0;\n", index);
    ModuleArrayElementView *element = module_array_value_view(g, value, index, site);
    if (!element) return;
    ModuleFreezeRoutine *helper = module_freezer(g, &element->instance, &element->symbol, site, MODULE_SHARED_HELPER);
    if (!helper) return;
    if (!helper->array_contexts) {
        helper->array_contexts = true;
        fprintf(g->globals, "static inline void euc_module_binding_contexts_%zu(void *, EucReferenceTransfer *);\n", helper->id);
    }
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_native_array_create(", value->id);
    cgen_array_count(g, &value->layout);
    fprintf(g->out, ", sizeof(EucModule_%zu), _Alignof(EucModule_%zu), euc_module_binding_references_%zu, euc_module_binding_contexts_%zu, ",
        helper->module->id, helper->module->id, helper->id, helper->id);
    cgen_location(g, site->span); fputs(");\n", g->out);
    AggregateStorage snapshot = *value;
    snapshot.id = ++g->serial; snapshot.symbol = NULL; snapshot.module = NULL;
    snapshot.shared_binding = 0;
    snapshot.memory_scope = ++g->serial;
    snapshot.memory_owner = 0; snapshot.root = NULL; snapshot.value_owner = NULL;
    fprintf(g->globals, "#define euc_memory_%zu (euc_binding_%zu->aggregate->memory)\n", snapshot.memory_scope, value->id);
    fprintf(g->out, "EucModule_%zu *euc_a_%zu = euc_binding_%zu->aggregate->value.data;\n", helper->module->id, snapshot.id, value->id);
    bool deferred = g->defer_module_checks;
    g->defer_module_checks = true;
    cgen_module_array_snapshot(g, &snapshot, value, site);
    g->defer_module_checks = deferred;
    fputs("{\nEucModuleFreeze euc_freeze_state = {0}; EucModuleFreeze *euc_freeze = &euc_freeze_state; (void)euc_freeze;\n", g->out);
    cgen_module_array_result_environment(g, &snapshot, site, snapshot.memory_scope);
    fputs("euc_memory_release(&euc_freeze_state.scratch);\n}\n", g->out);
    size_t transfer = 0;
    cgen_begin_reference_transfer(g, &transfer);
    cgen_module_array_references(g, value, transfer, false, site->span, 0);
    cgen_module_array_references(g, &snapshot, transfer, true, site->span, 0);
    fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
    cgen_location(g, site->span); fputs(");\n", g->out);
    /* Native array storage starts with a private placeholder descriptor.
     * Publish its real type before any described constant view can read it. */
    AggregateStorage described = cgen_aggregate_runtime_view(g, &snapshot, site);
    fprintf(g->out, "euc_binding_%zu->aggregate->value.type = euc_record_type_freeze("
        "&euc_binding_%zu->aggregate->memory, euc_type_%zu, ", value->id, value->id, described.record_type);
    cgen_location(g, site->span); fputs(");\n", g->out);
    fprintf(g->out, "euc_binding_%zu->aggregate->declared_type = euc_binding_%zu->aggregate->value.type",
        value->id, value->id);
    for (ArrayLayout *dimension = &value->layout; dimension; dimension = dimension->child) fputs("->element", g->out);
    fputs(";\n", g->out);
    fprintf(g->out, "euc_binding_%zu->profile_type = euc_binding_%zu->aggregate->value.type;\n"
        "euc_shared_binding_preserve_contexts(euc_binding_%zu);\n", value->id, value->id, value->id);
    ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
    if (cleanup) cleanup->shared_binding = value->id;
}

/* A captured value parameter receives this same owned snapshot in stable
 * binding storage. Its callee retires the owner through parameter cleanup. */
void cgen_module_argument_snapshot(Generator *g, ExprFrame *frame, Argument *argument)
{
    if (!cgen_check_owned_module_contexts(g, cgen_module_place(g, frame->parameter->module).module, frame->actual, 0)) return;
    ModuleInstance *snapshot = calloc(1, sizeof(*snapshot));
    if (!snapshot) { cgen_error(g, frame->actual, "out of memory while preparing a module value argument"); return; }
    Symbol symbol = *frame->parameter->name->symbol;
    AstNode target = {.kind = AST_NAME, .symbol = &symbol, .scope = frame->actual->scope,
        .span = frame->actual->span};
    *snapshot = (ModuleInstance){.symbol = &symbol, .id = ++g->serial,
        .shared_binding = frame->parameter->module->shared_binding,
        .owner = g->current, .next = g->instances};
    g->instances = snapshot;
    argument->value = ++g->serial;
    if (!snapshot->shared_binding) {
        argument->memory_scope = argument->value;
        fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n"
            "EucMemoryBlock *euc_checkpoint_%zu = euc_memory_%zu.blocks;\n",
            argument->value, argument->value, argument->value);
    }
    CleanupScope scope = {.id = argument->value, .parent = g->cleanup};
    g->cleanup = &scope;
    bool tracked = cgen_contains_tracked_pointers(g, cgen_module_place(g, frame->parameter->module).module->type);
    cgen_module_snapshot_value(g, snapshot, &target, frame->actual, frame->actual, false,
        tracked ? NULL : "after value argument copy");
    if (tracked) {
        size_t transfer = ++g->serial;
        cgen_reference_declaration(g, transfer);
        cgen_module_value_references(g, snapshot, transfer, true, frame->actual->span, 0);
        (void)cgen_consume_value_temporaries(g, frame->argument_pointers, transfer, frame->actual->span);
        size_t guard = cgen_reference_commit_guarded(g, transfer, frame->actual->span);
        module_value_invariants(g, &target, frame->actual, "after value argument copy", 0);
        cgen_reference_guard_end(g, guard, frame->actual->span);
    }
    g->cleanup = scope.parent;
    snapshot->symbol = NULL; /* The synthetic name is needed only while emitting the copy. */
    argument->module = snapshot;
}

void cgen_module_constant(Generator *g, AstNode *node)
{
    AstNode *source = node->as.declaration.value;
    ModuleInstance *from = cgen_module_receiver(g, source);
    if (!from) { if (!g->failed) cgen_error(g, source, "module constant requires an addressable module value"); return; }
    if (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, source), node->scope, ":=") ||
        (node->as.declaration.type && !cgen_module_operation_visible(node->as.declaration.type, node->scope, ":="))) {
        cgen_error_report(g, node, cgen_module_export_report_section(cgen_module_value_type_syntax(g, source), node->scope),
            "module constant type does not export assignment in this scope"); return;
    }
    if (node->as.declaration.type) {
        ModuleInstance *expected = cgen_module_instance(g, node->as.declaration.names->symbol);
        ModuleNamespace *contract = expected->constant_type ? expected->constant_type : cgen_module_place(g, expected).module;
        cgen_module_definition(g, contract->type, node);
        Symbol *a = cgen_module_type_identifier(node->as.declaration.type, node->scope);
        Symbol *b = cgen_module_instance_identifier(g, source, node->scope);
        ModuleInstance *environment = cgen_module_type_environment(g, node->as.declaration.type, NULL);
        ModuleTypeOperand left = {.environment = environment ? environment : cgen_module_type_owner(g, node->as.declaration.type)};
        ModuleTypeOperand right = {.value = source};
        if (!cgen_module_value_context(g, a, b, &left, &right, node, contract, cgen_module_place(g, from).module, VALUE_CONSTANT, 0)) return;
    }
    if (!cgen_check_owned_module_contexts(g, cgen_module_place(g, from).module, node, 0)) return;
    bool tracked = cgen_contains_tracked_pointers(g, cgen_module_place(g, from).module->type);
    size_t transfer = tracked ? ++g->serial : 0;
    if (tracked) cgen_reference_declaration(g, transfer);
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        ModuleInstance *to = cgen_module_instance(g, name->symbol);
        cgen_module_snapshot_value(g, to, name, source, node, g->global_declarations,
            tracked ? NULL : "after constant initialization");
        if (tracked) cgen_module_value_references(g, to, transfer, true, name->span, 0);
        if (tracked || to->shared_binding) cgen_register_module_snapshot(g, to, name);
    }
    if (tracked) {
        ModuleInstance *root = from;
        while (root->receiver) root = root->receiver;
        ValueCleanup *owned = cgen_owned_temporary(g, root->id);
        if (!owned && root->value_array) owned = cgen_owned_temporary(g, root->value_array->id);
        if (cgen_structured_temporary(owned)) cgen_consume_owned_temporary(g, owned, transfer, node->span);
        size_t guard = cgen_reference_commit_guarded(g, transfer, node->span);
        for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next)
            module_value_invariants(g, name, node, "after constant initialization", 0);
        cgen_reference_guard_end(g, guard, node->span);
    }
}
