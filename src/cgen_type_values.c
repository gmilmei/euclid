#include "cgen_types.h"
#include "cgen_types_internal.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "cgen_collections.h"
#include "type_access.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Ordered prototype inputs, saved bindings and their ownership lifetimes. */
ExpressionType cgen_prototype_value_type(Generator *g, AstNode *syntax)
{
    ExpressionType type = semantic_expression_type(g->context, syntax);
    if (type.kind == TYPE_OTHER) {
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (shape && shape->kind == AST_MODULE_TYPE) type.identity = shape;
    }
    return type;
}

bool cgen_module_type_value(ExpressionType type)
{
    return type.kind == TYPE_OTHER && type.identity && type.identity->kind == AST_MODULE_TYPE;
}

bool cgen_structured_type_value(ExpressionType type)
{
    return type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD || cgen_module_type_value(type);
}

const char *cgen_type_value_ctype(Generator *g, const TypeValue *value)
{
    return cgen_structured_type_value(value->type) ? "EucRecordValue" : cgen_native_ctype(g, value->type, value->is_unsigned);
}

bool cgen_type_value_has_binding(Generator *g, TypeValue *value)
{
    return cgen_tracked_pointer(g, value->type) || cgen_structured_type_value(value->type);
}

TypeValue *cgen_new_type_value(Generator *g)
{
    TypeValue *value = calloc(1, sizeof(*value));
    if (!value) { cgen_error(g, g->context->program, "out of memory while preparing a prototype argument"); return NULL; }
    value->next_allocated = g->type_values;
    g->type_values = value;
    return value;
}

/* Projection stores inner aliases and later formals first. Preserve that
 * order once, without allocating evaluated values or reserving C names. */
static void append_type_argument_nodes(Generator *g, AstNodes *nodes, AstNode *arguments)
{
    size_t start = nodes->count;
    for (AstNode *a = arguments; a && !g->failed; a = a->next) {
        AstNode *actual = semantic_actual_marker(a->as.declaration.value);
        if (actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "any")) continue;
        cgen_push_node(g, nodes, a);
    }
    size_t count = nodes->count - start;
    for (size_t i = 0; i < count / 2; i++) {
        size_t left = start + i, right = nodes->count - 1 - i;
        AstNode *node = nodes->items[left]; nodes->items[left] = nodes->items[right]; nodes->items[right] = node;
    }
}

TypeValue *cgen_prepare_type_values(Generator *g, AstNodes *arguments, Routine *owner, bool formals)
{
    TypeValue *head = NULL, **tail = &head;
    for (size_t i = 0; i < arguments->count && !g->failed; i++) {
        AstNode *a = arguments->items[i];
        AstNode *actual = semantic_actual_marker(a->as.declaration.value);
        if (actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "any")) continue;
        if (formals && actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "unknown")) continue;
        TypeValue *value = cgen_new_type_value(g);
        if (!value) { return head; }
        value->formal = a->as.declaration.names->symbol;
        value->argument = a->as.declaration.value;
        value->type = cgen_prototype_value_type(g, a->as.declaration.type);
        if (cgen_module_type_value(value->type)) {
            ModuleNamespace *module = cgen_module_namespace(g, value->type.identity);
            if (!module) {
                AstNode *syntax = a->as.declaration.type;
                AstNode *name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                cgen_collect_module_domain(g, value->type.identity,
                    name->symbol && name->symbol->kind == SYMBOL_TYPE ? name->symbol->declaration : NULL);
                module = cgen_module_namespace(g, value->type.identity);
            }
            if (module) {
                value->module_slot = calloc(1, sizeof(*value->module_slot));
                if (!value->module_slot) { cgen_error(g, a, "out of memory while preparing a module input view"); return head; }
                *value->module_slot = (ModuleInstance){.module = module, .declared_module = module,
                    .reference = true, .profile_slot = true, .owner = owner,
                    .id = ++g->serial, .next = g->instances};
                g->instances = value->module_slot;
                module->record_component = true;
            }
        }
        value->is_unsigned = value->type.kind == TYPE_INTEGER && !value->type.range ?
            cgen_type_expression_unsigned(g, value->argument, !cgen_type_implicit_bound(g, value->argument)) :
            cgen_storage_unsigned(g, value->type, a);
        value->id = ++g->serial;
        for (Symbol *symbol = a->scope->symbols; symbol; symbol = symbol->next)
            if (symbol->declaration == a) { value->proxy = symbol; break; }
        value->definition_key = cgen_type_scalar_definition_key(g, value->formal);
        if (value->definition_key) { value->proxy = value->formal; value->is_unsigned = true; }
        AstNode *marker = value->argument;
        if (marker->kind == AST_SELECT && marker->standard_argument) marker = marker->standard_argument;
        if (formals && marker->kind == AST_ACTUAL && !strcmp(marker->as.text.data, "parameter")) {
            Variable *hidden = calloc(1, sizeof(*hidden));
            if (!hidden) { cgen_error(g, marker, "out of memory while preparing an implicit array parameter"); return head; }
            *hidden = (Variable){.symbol = value->proxy, .type = value->type, .id = ++g->serial,
                .is_unsigned = value->is_unsigned, .initialized = true, .readonly = true,
                .owner = owner, .implicit_marker = marker, .next = g->variables};
            g->variables = hidden;
            value->implicit = hidden;
        }
        *tail = value;
        tail = &value->next;
    }
    return head;
}

static AstNodes type_argument_nodes(Generator *g, AstNode *type)
{
    AstNodes nodes = {0};
    AstNode *previous_arguments = NULL;
    NodeChain type_chain = {0};
    while (node_chain_visit(&type_chain, type) && !g->failed) {
        AstNode *standard = type->kind == AST_APPLY ? type->as.apply.callee : type;
        if (standard->symbol && scalar_standard_returns_domain(standard->symbol->standard)) {
            type = semantic_value_type_syntax(type);
            continue;
        }
        AstNode *enumeration = semantic_enum_value_type_syntax(g->context, type);
        if (enumeration) { type = enumeration; continue; }
        /* Scalar ItsType keeps the saved value's written profile schema;
         * its projected range alone need not retain structured arguments. */
        if (type->kind == AST_SELECT && !strcmp(type->as.select.field, "ItsType") &&
            cgen_ctype(semantic_expression_type(g->context, type))) {
            type = type->as.select.base;
            continue;
        }
        /* A module definition owns its arguments and stores them in each
         * frame. Array metadata must not evaluate those recipes again. */
        if (type->kind == AST_APPLY && type->type_instance && type->type_instance->kind == AST_MODULE_TYPE) break;
        if ((!type->type_arguments || type->type_arguments != previous_arguments) &&
            ((type->kind == AST_APPLY && type->type_instance) ||
            ((type->kind == AST_RECORD_TYPE || type->kind == AST_ARRAY_TYPE || type->kind == AST_RANGE ||
              type->kind == AST_POINTER_TYPE || type->kind == AST_ENUMERATION) && type->type_arguments) ||
            (type->kind == AST_SELECT && type->type_arguments && cgen_projected_type_definition(g, type)))) {
            previous_arguments = type->type_arguments;
            append_type_argument_nodes(g, &nodes, type->type_arguments);
            if (type->kind == AST_SELECT) type = cgen_projected_type_definition(g, type);
            else type = type->kind == AST_APPLY ? type->type_instance :
                type->kind == AST_ARRAY_TYPE ? type->as.type_form.element : NULL;
        } else if (type->kind == AST_APPLY && type->as.apply.callee->symbol &&
                   type->as.apply.callee->symbol->kind == SYMBOL_FUNCTION) {
            AstNode *result = type->as.apply.callee->symbol->declaration->as.declaration.result;
            type = result ? result->as.declaration.type : NULL;
        } else if (cgen_collection_access_node(g, type)) {
            AstNode *collection = type->kind == AST_DEREFERENCE ?
                semantic_pointer_collection(semantic_expression_type(g->context, type->as.dereference.operand)) :
                type->as.apply.callee;
            AstNode *shape = semantic_component_shape(g->context, collection);
            type = shape && shape->kind == AST_COLLECTION_TYPE ? shape->as.type_form.element : NULL;
        } else if (type->kind == AST_APPLY) {
            type = type->as.apply.callee;
        } else if (type->kind == AST_ARRAY_TYPE) type = type->as.type_form.element;
        else if ((type->kind == AST_NAME || type->kind == AST_SELECT) && type->symbol) {
            AstNode *d = type->symbol->definition ? type->symbol->definition : type->symbol->declaration;
            if (d && d->kind == AST_FUNCTION_DECL) {
                AstNode *result = type->symbol->declaration->as.declaration.result;
                type = result ? result->as.declaration.type : NULL;
            } else if (d && d->kind == AST_CONVERTER_DECL) {
                type = d->as.converter.target_type;
            } else if (d && d->kind == AST_BINDING) {
                type = d->as.binding.value;
            } else {
                if (!d || (d->kind != AST_TYPE_DECL && d->kind != AST_VAR_DECL && d->kind != AST_CONST_DECL &&
                           d->kind != AST_PARAMETER && d->kind != AST_RESULT)) break;
                type = d->as.declaration.type ? d->as.declaration.type : d->as.declaration.value;
            }
        } else break;
    }
    return nodes;
}

AstNodes cgen_type_argument_nodes(Generator *g, AstNode *type)
{
    /* Written aliases and result signatures retain outer applications. A
     * dereference or collection lookup instead supplies its resolved shape. */
    AstNodes nodes = type_argument_nodes(g, type);
    if (!nodes.count && type && type->symbol && type->symbol->kind == SYMBOL_CONSTANT) {
        AstNode *declaration = type->symbol->declaration;
        if (declaration && declaration->kind == AST_CONST_DECL && declaration->as.declaration.value &&
            declaration->as.declaration.value != type)
            nodes = type_argument_nodes(g, declaration->as.declaration.value);
    }
    if (!nodes.count && type && cgen_collection_access_node(g, type)) {
        AstNode *collection = type->kind == AST_DEREFERENCE ?
            semantic_pointer_collection(semantic_expression_type(g->context, type->as.dereference.operand)) :
            type->as.apply.callee;
        AstNode *shape = semantic_component_shape(g->context, collection);
        if (shape && shape->kind == AST_COLLECTION_TYPE)
            nodes = type_argument_nodes(g, shape->as.type_form.element);
    }
    if (!nodes.count && type && !g->failed) {
        AstNode *shape = semantic_component_shape(g->context, type);
        if (shape && shape != type) {
            ast_nodes_dispose(&nodes);
            nodes = type_argument_nodes(g, shape);
        }
    }
    AstNodes context = {0};
    if (!cgen_scalar_context_arguments(g, type, &context)) g->failed = true;
    for (size_t i = 0; i < context.count && !g->failed; i++) {
        bool found = false;
        for (size_t j = 0; j < nodes.count; j++) if (nodes.items[j] == context.items[i]) found = true;
        if (!found) cgen_push_node(g, &nodes, context.items[i]);
    }
    ast_nodes_dispose(&context);
    return nodes;
}

AstNodes cgen_declared_type_argument_nodes(Generator *g, AstNode *arguments)
{
    AstNodes nodes = {0};
    append_type_argument_nodes(g, &nodes, arguments);
    return nodes;
}

TypeValue *cgen_type_argument_values(Generator *g, AstNode *arguments, Routine *owner, bool formals)
{
    AstNodes nodes = {0};
    append_type_argument_nodes(g, &nodes, arguments);
    TypeValue *values = cgen_prepare_type_values(g, &nodes, owner, formals);
    ast_nodes_dispose(&nodes);
    return values;
}

TypeValue *cgen_array_type_values(Generator *g, AstNode *type, Routine *owner, bool formals)
{
    AstNodes nodes = cgen_type_argument_nodes(g, type);
    TypeValue *values = cgen_prepare_type_values(g, &nodes, owner, formals);
    AstNode *receiver = cgen_type_scalar_export_receiver(g, type);
    for (TypeValue *t = values; receiver && t; t = t->next)
        if (t->definition_key) t->definition_receiver = receiver;
        else if (t->proxy && cgen_type_scalar_export_argument(g, type, t->formal)) {
            t->selected_argument = cgen_type_scalar_export_selection(receiver, t->proxy, type->span);
            t->argument = &t->selected_argument;
        }
    ast_nodes_dispose(&nodes);
    return values;
}

TypeValue *cgen_copy_type_values(Generator *g, TypeValue *source)
{
    TypeValue *head = NULL, **tail = &head;
    for (; source; source = source->next) {
        TypeValue *value = cgen_new_type_value(g);
        if (!value) return head;
        TypeValue *allocated = value->next_allocated;
        *value = *source;
        value->next_allocated = allocated;
        if (source->selected_argument.kind == AST_SELECT) value->argument = &value->selected_argument;
        value->next = NULL;
        value->evaluation = 0;
        value->descriptor = 0;
        value->id = ++g->serial;
        *tail = value;
        tail = &value->next;
    }
    return head;
}

void cgen_type_value_storage(Generator *g, FILE *out, TypeValue *types, const char *prefix)
{
    for (TypeValue *t = types; t; t = t->next)
        fprintf(out, "%s%s euc_t_%zu = %s;\n", prefix, cgen_type_value_ctype(g, t), t->id,
            t->type.kind == TYPE_SET || cgen_structured_type_value(t->type) ? "{0}" : "0");
}

/* Runtime profiles may prepend private closure inputs. Public parameters
 * retain their formal identity, independently of those extra input slots. */
static TypeValue *type_value_source(TypeValue *source, Symbol *formal, TypeValue *fallback)
{
    if (formal)
        for (TypeValue *value = source; value; value = value->next)
            if (value->formal == formal) return value;
    return fallback;
}

static size_t argument_binding_view(Generator *g, Variable *value);

TypeValue *cgen_stored_type_values(Generator *g, AstNode *syntax, TypeValue *source, bool whole)
{
    TypeValue *profile = cgen_array_type_values(g, syntax, g->current, false);
    if (whole && !profile) return source;
    for (TypeValue *value = profile; value && !g->failed; value = value->next) {
        TypeValue *actual = cgen_type_scalar_argument(source, value->formal);
        if (actual) {
            TypeValue schema = *value;
            *value = *actual;
            value->formal = schema.formal;
            value->proxy = schema.proxy;
            value->next = schema.next;
            value->next_allocated = schema.next_allocated;
            value->binding_owner = false;
            value->owned_temporary = 0;
            if (actual->argument == &actual->selected_argument)
                value->argument = &value->selected_argument;
        } else if (cgen_type_stored_owner_input(value)) {
            if (value->selected_argument.kind == AST_SELECT && cgen_tracked_pointer(g, value->type)) {
                Variable *saved = cgen_selected_variable(g, value->argument);
                if (!saved || !saved->shared) {
                    cgen_error(g, syntax, "stored owner input has no frozen pointer binding");
                    break;
                }
                value->shared_binding = argument_binding_view(g, saved);
                value->profile_binding = true;
            }
            cgen_freeze_type_value(g, value, false, false);
        } else {
            cgen_error(g, syntax, "structured type is missing stored prototype values");
        }
    }
    return profile;
}

void cgen_type_value_copy(Generator *g, TypeValue *target, TypeValue *source)
{
    TypeValue *all = source;
    for (; target && source; target = target->next, source = source->next) {
        TypeValue *actual = type_value_source(all, target->formal, source);
        fprintf(g->out, "euc_t_%zu = euc_t_%zu;\n", target->id, actual->id);
        target->shared_binding = actual->shared_binding;
        target->descriptor = actual->descriptor;
        target->aggregate = actual->aggregate;
        target->module = actual->module;
        target->binding_owner = false;
    }
}

void cgen_inherit_type_input(Generator *g, TypeValue *target, TypeValue *source)
{
    target->shared_binding = source->shared_binding;
    target->descriptor = source->descriptor;
    target->aggregate = source->aggregate;
    target->module = source->module;
    target->binding_owner = false;
    target->owned_temporary = 0;
    fprintf(g->out, "const %s euc_t_%zu = euc_t_%zu;\n(void)euc_t_%zu;\n",
        cgen_type_value_ctype(g, target), target->id, source->id, target->id);
}

void cgen_inherit_type_values(Generator *g, TypeValue *target, TypeValue *source)
{
    TypeValue *all = source;
    for (; target && !g->failed; target = target->next, source = source->next) {
        if (!source) { cgen_error(g, target->argument, "array type is missing stored prototype values"); return; }
        TypeValue *actual = type_value_source(all, target->formal, source);
        cgen_inherit_type_input(g, target, actual);
    }
}

void cgen_restore_call_bindings(Generator *g, CallBinding *saved)
{
    while (g->call_bindings != saved) {
        CallBinding *binding = g->call_bindings;
        g->call_bindings = binding->next;
        free(binding);
    }
}

ModuleInstance *cgen_type_value_module_view(Generator *g, TypeValue *value, size_t descriptor)
{
    ExpressionType type = value->type;
    ModulePlace place = value->module_slot ? cgen_module_place(g, value->module_slot) : (ModulePlace){0};
    if (place.module) type.identity = place.module->type;
    ModuleInstance *view = cgen_module_argument_view(g, type, value->argument, descriptor);
    if (view) { view->context = place.context; view->identity = place.identity; }
    return view;
}

void cgen_bind_type_value(Generator *g, Symbol *symbol, TypeValue *type)
{
    if (!symbol) return;
    CallBinding *binding = calloc(1, sizeof(*binding));
    if (!binding) { cgen_error(g, type->argument, "out of memory while binding prototype values"); return; }
    if (cgen_structured_type_value(type->type) && !type->aggregate && !type->module) {
        size_t id = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", id, type->id);
        if (cgen_module_type_value(type->type)) type->module = cgen_type_value_module_view(g, type, id);
        else type->aggregate = cgen_described_constant_view(g, type->type, type->argument, id);
        if (type->aggregate) {
            type->aggregate->shared_binding = type->shared_binding;
            type->aggregate->argument_snapshot = true;
        }
    }
    AggregateStorage *declared = type->aggregate ? cgen_declared_aggregate(g, symbol) : NULL;
    if (declared && declared != type->aggregate) {
        if (!type->aggregate->layout.record_context)
            type->aggregate->layout.record_context = cgen_aggregate_record_context(g, declared);
        cgen_aggregate_stored_inputs(g, type->aggregate, declared->types, type->argument);
    }
    *binding = (CallBinding){.symbol = symbol, .value = type->id, .shared_binding = type->shared_binding,
        .array = type->aggregate, .module = type->module, .is_unsigned = type->is_unsigned, .next = g->call_bindings};
    g->call_bindings = binding;
    if (type->argument->symbol && type->argument->symbol->standard == STANDARD_COLLECTION_INPUT &&
        symbol != type->argument->symbol)
        cgen_bind_type_value(g, type->argument->symbol, type);
}

void cgen_bind_type_input(Generator *g, TypeValue *value)
{
    cgen_bind_type_value(g, value->proxy, value);
    if (value->formal != value->proxy) cgen_bind_type_value(g, value->formal, value);
    if (value->implicit && value->implicit->symbol != value->proxy &&
        value->implicit->symbol != value->formal)
        cgen_bind_type_value(g, value->implicit->symbol, value);
}

void cgen_bind_type_values(Generator *g, TypeValue *types)
{
    for (TypeValue *t = types; t && !g->failed; t = t->next)
        cgen_bind_type_input(g, t);
}

static bool definition_argument_available(Generator *g, Variable *value)
{
    if (!value || (!value->argument_snapshot &&
        (!value->shared || !value->symbol || semantic_symbol_is_variable(value->symbol)))) return false;
    ModuleInstance *contexts[] = {g->definition.environment, g->definition.owner};
    for (size_t i = 0; i < sizeof contexts / sizeof *contexts; i++)
        if (contexts[i] && cgen_module_environment_supplies(g, cgen_module_place(g, contexts[i]).module, value->symbol)) return true;
    if (value->owner == g->current) return !value->argument_snapshot || value->initialized;
    if (value->global) return true;
    for (Capture *capture = g->current ? g->current->captures : NULL; capture; capture = capture->next)
        if (capture->symbol == value->symbol) return true;
    return false;
}

static size_t argument_binding_view(Generator *g, Variable *value)
{
    size_t id = ++g->serial;
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_from_pointer(", id);
    cgen_variable_address(g, value); fprintf(g->out, "); (void)euc_binding_%zu;\n", id);
    return id;
}

static void load_scalar_profile_binding(Generator *g, TypeValue *value, bool assign)
{
    size_t binding = value->implicit ? argument_binding_view(g, value->implicit) : value->shared_binding;
    value->shared_binding = binding; value->binding_owner = false;
    if (cgen_structured_type_value(value->type)) {
        size_t view = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_shared_binding_profile_value(euc_binding_%zu, ", view, binding);
        cgen_location(g, value->argument->span); fputs(");\n", g->out);
        if (cgen_module_type_value(value->type)) value->module = cgen_type_value_module_view(g, value, view);
        else {
            value->aggregate = cgen_described_constant_view(g, value->type, value->argument, view);
            if (value->aggregate) {
                value->aggregate->shared_binding = binding; value->aggregate->argument_snapshot = true;
            }
        }
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_field_%zu; (void)euc_t_%zu;\n", value->id, view, value->id);
    } else {
        fprintf(g->out, "if (!euc_binding_%zu) euc_fail(", binding);
        cgen_location(g, value->argument->span); fputs(", \"scalar profile binding is unavailable\");\n", g->out);
        if (!assign) fprintf(g->out, "const %s ", cgen_type_value_ctype(g, value));
        fprintf(g->out, "euc_t_%zu = euc_binding_%zu->value; (void)euc_t_%zu;\n", value->id, binding, value->id);
        g->last_unsigned = value->is_unsigned;
    }
}

size_t cgen_type_argument_binding(Generator *g, TypeValue *value, AstNode *site)
{
    size_t binding = ++g->serial;
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_create(", binding);
    cgen_location(g, site->span); fputs(");\n", g->out);
    fprintf(g->out, "euc_collection_pointer_store_checked((EucRecordValue){.data = &euc_binding_%zu->value, "
        ".initialized = true}, euc_t_%zu, ", binding, value->id);
    if (value->owned_temporary) fprintf(g->out, "&euc_t_%zu", value->owned_temporary);
    else fputs("NULL", g->out);
    fputs(", ", g->out); cgen_reference_checking(g, site); fputs(", ", g->out);
    cgen_location(g, site->span); fputs(");\n", g->out);
    ValueCleanup *owned = value->owned_temporary ? cgen_owned_temporary(g, value->owned_temporary) : NULL;
    if (owned) owned->consumed = true;
    return binding;
}

static bool structured_argument_available(Generator *g, AggregateStorage *value)
{
    if (!value || (!value->argument_snapshot &&
        (!value->shared_binding || !value->symbol || semantic_symbol_is_variable(value->symbol)))) return false;
    if (value->owner == g->current) return !value->argument_snapshot || value->initialized;
    if (value->global) return true;
    for (Capture *capture = g->current ? g->current->captures : NULL; capture; capture = capture->next)
        if (capture->symbol == value->symbol) return true;
    return false;
}

static ValueCleanup *retain_argument_binding(Generator *g, size_t source, AstNode *site)
{
    cgen_ensure_memory_scope(g);
    size_t hold = ++g->serial;
    fprintf(g->out, "EucSharedBindingHold *euc_context_%zu = euc_shared_binding_hold(&euc_memory_%zu, "
        "euc_binding_%zu, true, ", hold, g->cleanup->id, source);
    cgen_location(g, site->span); fputs(");\n", g->out);
    ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_CONTEXT_HOLD, 0, false);
    if (cleanup) cleanup->context_hold = hold;
    return cleanup;
}

void cgen_preserve_type_bindings(Generator *g, TypeValue *values, size_t owner, AstNode *site)
{
    for (TypeValue *value = values; value; value = value->next)
        if (value->shared_binding) {
            ValueCleanup *cleanup = retain_argument_binding(g, value->shared_binding, site);
            if (cleanup) { cleanup->ephemeral = true; cleanup->temporary = owner; }
        }
}

void cgen_alias_argument_binding(Generator *g, Variable *target, size_t source, AstNode *site)
{
    fprintf(g->out, "euc_binding_%zu = euc_binding_%zu; euc_i_%zu = true;\n", target->id, source, target->id);
    retain_argument_binding(g, source, site);
    target->initialized = true;
}

ModuleInstance *cgen_module_argument_view(Generator *g, ExpressionType type, AstNode *site, size_t descriptor)
{
    ModuleNamespace *module = cgen_module_namespace(g, type.identity);
    if (!module) { cgen_error(g, site, "prototype argument has no prepared module representation"); return NULL; }
    ModuleInstance *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while describing a module argument"); return NULL; }
    *view = (ModuleInstance){.module = module, .declared_module = module, .reference = true,
        .owner = g->current, .id = ++g->serial, .next = g->instances};
    g->instances = view;
    fprintf(g->out, "EucModule_%zu *euc_m_%zu = euc_field_%zu.data; (void)euc_m_%zu;\n",
        module->id, view->id, descriptor, view->id);
    return view;
}

static bool module_argument_available(Generator *g, ModuleInstance *value)
{
    if (!value || (!value->argument_snapshot &&
        (!value->shared_binding || !value->symbol || semantic_symbol_is_variable(value->symbol)))) return false;
    if (value->owner == g->current) return !value->argument_snapshot || value->initialized;
    for (ModuleCapture *capture = g->current ? g->current->module_captures : NULL; capture; capture = capture->next)
        if (capture->instance == value) return true;
    return false;
}

/* A method's type inputs can live in its saved module frame without a
 * separate routine capture. Borrow that immutable binding in this activation. */
static ModuleInstance *saved_module_argument(Generator *g, ModuleInstance *input, AstNode *site)
{
    ModuleInstance self = {.self = true, .module = g->current ? g->current->module : NULL};
    ModuleInstance *contexts[] = {g->definition.environment, g->definition.owner, self.module ? &self : NULL};
    for (size_t i = 0; i < sizeof contexts / sizeof *contexts; i++) {
        ModuleInstance *context = contexts[i];
        if (!cgen_environment_has_module(g, context, input)) continue;
        ModuleInstance *view = calloc(1, sizeof(*view));
        if (!view) { cgen_error(g, site, "out of memory while viewing a saved module input"); return NULL; }
        ModulePlace place = cgen_module_place(g, input);
        ModuleNamespace *module = place.module;
        *view = (ModuleInstance){.module = module, .declared_module = module, .reference = true,
            .identity = place.identity, .context = place.context,
            .shared_binding = true, .argument_snapshot = true, .initialized = true,
            .owner = g->current, .id = ++g->serial, .next = g->instances};
        g->instances = view;
        fprintf(g->out, "EucModule_%zu *euc_m_%zu = (EucModule_%zu *)", module->id, view->id, module->id);
        cgen_module_pointer(g, context); fprintf(g->out, "->capture_euc_m_%zu;\n", input->id);
        fprintf(g->out, "EucSharedBinding *euc_binding_%zu = ", view->id);
        cgen_module_pointer(g, context); fprintf(g->out, "->shared_module_hold_%zu->binding;\n", input->id);
        fprintf(g->out, "(void)euc_m_%zu; (void)euc_binding_%zu;\n", view->id, view->id);
        return view;
    }
    return input;
}

static void freeze_module_type_value(Generator *g, TypeValue *value, bool assign, bool definition)
{
    CallBinding *bound = !definition ? cgen_call_binding_exact(g, value->proxy) : NULL;
    if (!definition && !bound) bound = cgen_module_constant_binding(g, value->argument);
    if (bound && bound->module && bound->value && bound->shared_binding) {
        value->module = bound->module;
        value->shared_binding = bound->shared_binding;
        value->binding_owner = false;
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_t_%zu; (void)euc_t_%zu;\n", value->id, bound->value, value->id);
        return;
    }
    if (value->implicit || (value->argument->symbol && value->argument->symbol->standard == STANDARD_COLLECTION_INPUT)) {
        size_t id = ++g->serial;
        if (value->implicit) {
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_v_%zu;\n", id, value->implicit->id);
            value->shared_binding = value->implicit->id;
        } else {
            id = cgen_collection_input_descriptor(g, value->argument);
            value->shared_binding = cgen_collection_input_binding(g, value->argument);
        }
        value->module = cgen_type_value_module_view(g, value, id);
        ModuleInstance *snapshot = cgen_module_instance(g, value->proxy);
        if (snapshot && snapshot->argument_snapshot && snapshot->owner == g->current && !snapshot->initialized) {
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_binding_%zu;\nEucModule_%zu *euc_m_%zu = ",
                snapshot->id, value->shared_binding, snapshot->module->id, snapshot->id);
            cgen_module_pointer(g, value->module); fprintf(g->out, "; (void)euc_m_%zu; (void)euc_binding_%zu;\n", snapshot->id, snapshot->id);
            if (g->write_hooks) fprintf(g->out, "EucInvariant euc_mh_%zu = {0}; (void)euc_mh_%zu;\n", snapshot->id, snapshot->id);
            retain_argument_binding(g, value->shared_binding, value->argument);
            snapshot->initialized = true;
        }
        value->binding_owner = false;
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_field_%zu; (void)euc_t_%zu;\n", value->id, id, value->id);
        return;
    }
    ModuleInstance *snapshot = cgen_module_instance(g, value->proxy);
    bool selected_binding = value->argument->kind == AST_SELECT && value->argument->symbol &&
        value->argument->symbol->kind == SYMBOL_CONSTANT &&
        cgen_module_original_symbol(value->argument->symbol) == cgen_module_original_symbol(value->proxy);
    bool stored = snapshot && (snapshot->argument_snapshot || selected_binding ||
        (value->argument->kind == AST_NAME && value->argument->symbol == value->proxy));
    if (!definition && stored && snapshot->shared_binding && snapshot->owner != g->current &&
        value->selected_argument.kind != AST_SELECT)
        snapshot = saved_module_argument(g, snapshot, value->argument);
    if (g->failed) return;
    if (!snapshot || (snapshot->owner != g->current &&
        (definition || !stored || !module_argument_available(g, snapshot)))) {
        value->constant_symbol = *value->proxy;
        Symbol *symbol = &value->constant_symbol;
        symbol->constant_origin = NULL; symbol->type_formal = NULL;
        symbol->standard = STANDARD_NONE; symbol->next = NULL;
        symbol->scope = g->current ? g->current->symbol->definition->as.declaration.body->scope : value->argument->scope;
        value->constant_name = (AstNode){.kind = AST_NAME, .symbol = symbol,
            .scope = symbol->scope, .span = value->argument->span};
        value->constant_declaration = (AstNode){.kind = AST_CONST_DECL, .scope = symbol->scope,
            .span = value->argument->span, .argument_scope = value->argument->scope,
            .as.declaration = {.names = &value->constant_name,
                .type = value->proxy->declaration->as.declaration.type, .value = value->argument}};
        symbol->declaration = symbol->definition = &value->constant_declaration;
        snapshot = calloc(1, sizeof(*snapshot));
        if (!snapshot) { cgen_error(g, value->argument, "out of memory while preparing a module argument"); return; }
        *snapshot = (ModuleInstance){.symbol = symbol, .module = cgen_module_namespace(g, value->type.identity),
            .declared_module = cgen_module_namespace(g, value->type.identity), .constant_type = cgen_module_namespace(g, value->type.identity), .reference = true, .shared_binding = true,
            .owner = g->current, .id = ++g->serial, .next = g->instances};
        g->instances = snapshot;
        cgen_declaration(g, &value->constant_declaration);
        value->binding_owner = !definition;
    }
    if (snapshot->argument_snapshot && (definition || !module_argument_available(g, snapshot))) {
        value->constant_name = (AstNode){.kind = AST_NAME, .symbol = snapshot->symbol,
            .scope = snapshot->symbol->scope, .span = value->argument->span};
        value->constant_declaration = (AstNode){.kind = AST_CONST_DECL, .scope = snapshot->symbol->scope,
            .span = value->argument->span, .as.declaration = {.names = &value->constant_name,
                .type = value->proxy->declaration->as.declaration.type, .value = value->argument}};
        cgen_declaration(g, &value->constant_declaration);
        snapshot->initialized = true;
    }
    if (g->failed) return;
    value->module = snapshot; value->shared_binding = snapshot->id;
    RecordEmission emission = cgen_record_emission_begin(g, false);
    ModuleInstance *environment = g->allocation_environment;
    g->allocation_environment = snapshot;
    ExpressionType actual_type = value->type;
    actual_type.identity = cgen_module_place(g, snapshot).module->type;
    size_t type = cgen_record_component_type(g, actual_type, false, NULL, value->argument, &emission.types, 0);
    g->allocation_environment = environment;
    if (!assign) fputs("const EucRecordValue ", g->out);
    fprintf(g->out, "euc_t_%zu = (EucRecordValue){.type = &euc_rt_%zu, .data = ", value->id, type);
    cgen_module_pointer(g, snapshot);
    fprintf(g->out, ", .initialized = true, .readonly = true}; (void)euc_t_%zu;\n", value->id);
    cgen_record_emission_end(g, &emission);
}

/* An open descriptor retains a binding and its declared layout. Its
 * placeholder has no readable payload until New supplies actual inputs. */
void cgen_open_type_value(Generator *g, TypeValue *value, AstNode *site, RecordTypeEmission **types)
{
    if (cgen_module_type_value(value->type)) {
        ModuleNamespace *input = cgen_module_namespace(g, value->type.identity);
        size_t empty = ++g->serial;
        cgen_record_definition(g, empty, "EUC_RECORD_STRUCTURE", "<open prototype input>", site->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = {.definition = &euc_rd_%zu, .alignment = 1};\n"
            "EucSharedBinding *euc_binding_%zu = euc_shared_module_create(sizeof(EucModule_%zu), "
            "_Alignof(EucModule_%zu), NULL, ", empty, empty, empty, input->id, input->id);
        cgen_location(g, site->span); fputs(");\n", g->out);
        fprintf(g->out, "const EucRecordValue euc_t_%zu = {.type = &euc_rt_%zu, "
            ".data = euc_binding_%zu->module->frame, .initialized = true, .readonly = true};\n",
            value->id, empty, empty);
        value->shared_binding = empty; value->binding_owner = true;
    } else {
        ArrayLayout layout = {0};
        if (value->type.kind == TYPE_ARRAY) {
            (void)cgen_array_layout(g, value->type, site, &layout);
            cgen_runtime_array_bounds(g, &layout, site);
        }
        size_t formal = cgen_record_component_type(g, value->type, false,
            value->type.kind == TYPE_ARRAY ? &layout : NULL, site, types, 0);
        size_t empty = ++g->serial;
        cgen_record_definition(g, empty, "EUC_RECORD_STRUCTURE", "<open prototype input>", site->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = {.definition = &euc_rd_%zu, .alignment = 1};\n"
            "unsigned char euc_empty_%zu = 0;\nEucSharedBinding *euc_binding_%zu = euc_shared_binding_adopt("
            "(EucRecordValue){.type = &euc_rt_%zu, .data = &euc_empty_%zu, .initialized = true}, "
            "&euc_rt_%zu, NULL, ", empty, empty, empty, empty, empty, empty, formal);
        cgen_location(g, site->span); fputs(");\n", g->out);
        fprintf(g->out, "const EucRecordValue euc_t_%zu = {.type = &euc_rt_%zu, "
            ".data = euc_binding_%zu->aggregate->value.data, .initialized = true, .readonly = true};\n",
            value->id, formal, empty);
        value->shared_binding = empty; value->binding_owner = true;
    }
}

/* A projection shares its frozen input or observed result binding. Look
 * up the planned owner without evaluating the ordinary declaration twice. */
static size_t frozen_projection_parent(Generator *g, AstNode *node)
{
    if (!cgen_contains_owned_values(g, node, OWNED_VALUES) ||
        cgen_contains_owned_values(g, node, OWNED_MODULE_VALUES) ||
        cgen_contains_owned_values(g, node, OWNED_FINAL_ACTIONS) ||
        cgen_contains_owned_values(g, node, OWNED_COLLECTION_STATE)) return 0;
    node = cgen_collection_projection_root(g, node);
    size_t observed = cgen_collection_capture_binding(g, node);
    if (observed) return observed;
    CallBinding *binding = node && node->kind == AST_NAME ? cgen_call_binding(g, node->symbol) : NULL;
    return binding && ((binding->array && binding->array->argument_snapshot) || binding->module) ? binding->shared_binding : 0;
}

static size_t projected_pointer_binding(Generator *g, TypeValue *value, size_t parent)
{
    RecordEmission emission = cgen_record_emission_begin(g, true);
    size_t type = cgen_record_component_type(g, value->type, false, NULL,
        value->argument, &emission.types, 0);
    size_t binding = ++g->serial;
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_project("
        "(EucRecordValue){.type = &euc_rt_%zu, .data = (void *)&euc_t_%zu, .initialized = true, .readonly = true}, "
        "euc_binding_%zu, NULL, NULL, ", binding, type, value->id, parent);
    cgen_location(g, value->argument->span); fputs(");\n", g->out);
    ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
    if (cleanup) cleanup->shared_binding = binding;
    cgen_record_emission_end(g, &emission);
    return binding;
}

static void freeze_structured_type_value(Generator *g, TypeValue *value, bool assign, bool definition)
{
    Symbol *symbol = value->proxy;
    if (!symbol) { cgen_error(g, value->argument, "prototype input has no constant binding"); return; }
    AggregateStorage *snapshot = cgen_declared_aggregate(g, symbol);
    value->binding_owner = false;
    CallBinding *bound = cgen_call_binding_exact(g, symbol);
    if (!definition && !bound && value->argument->kind == AST_NAME) {
        CallBinding *source = cgen_call_binding(g, value->argument->symbol);
        AstNode *required = symbol->declaration->as.declaration.type;
        AstNode *provided = semantic_value_type_syntax(value->argument);
        /* An already checked constant forwarded under the same named type
         * keeps its binding, including native module fields and their owners. */
        if (source && source->array && source->array->argument_snapshot && source->shared_binding &&
            required && provided && required->kind == AST_NAME && provided->kind == AST_NAME &&
            required->symbol == provided->symbol) bound = source;
    }
    if (!definition && bound && bound->array && bound->value) {
        value->aggregate = bound->array;
        value->shared_binding = bound->shared_binding;
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_t_%zu; (void)euc_t_%zu;\n", value->id, bound->value, value->id);
        return;
    }
    if (value->implicit) {
        size_t view = ++g->serial;
        value->shared_binding = value->implicit->id;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_v_%zu;\n", view, value->implicit->id);
        value->aggregate = cgen_described_constant_view(g, value->type, value->argument, view);
        if (value->aggregate) {
            value->aggregate->shared_binding = value->shared_binding;
            value->aggregate->argument_snapshot = true;
        }
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_field_%zu;\n(void)euc_t_%zu;\n", value->id, view, value->id);
        return;
    }
    if (value->argument->symbol && value->argument->symbol->standard == STANDARD_COLLECTION_INPUT) {
        size_t view = cgen_collection_input_descriptor(g, value->argument);
        value->aggregate = cgen_described_constant_view(g, value->type, value->argument, view);
        if (cgen_type_value_has_binding(g, value)) value->shared_binding = cgen_collection_input_binding(g, value->argument);
        if (value->aggregate) {
            value->aggregate->shared_binding = value->shared_binding;
            value->aggregate->argument_snapshot = true;
        }
        if (snapshot && snapshot->argument_snapshot && snapshot->owner == g->current && !snapshot->initialized) {
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_binding_%zu; (void)euc_binding_%zu;\n",
                snapshot->id, value->shared_binding, snapshot->id);
            retain_argument_binding(g, value->shared_binding, value->argument);
            snapshot->initialized = true;
        }
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_field_%zu;\n(void)euc_t_%zu;\n", value->id, view, value->id);
        return;
    }
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = value->argument->span};
    bool stored = snapshot && (snapshot->argument_snapshot ||
        (value->argument->kind == AST_NAME && value->argument->symbol == symbol));
    if (definition || !stored || !structured_argument_available(g, snapshot)) {
        bool borrowed = g->borrowed_values;
        size_t previous_parent = g->argument_projection_parent;
        Symbol *previous_symbol = g->argument_projection_symbol;
        g->argument_projection_parent = frozen_projection_parent(g, value->argument);
        g->borrowed_values = false;
        if ((definition && !(snapshot && snapshot->captured &&
            snapshot->owner == g->current && !snapshot->initialized)) ||
            !snapshot || snapshot->owner != g->current) {
            /* Each definition pass owns a fresh binding. Projected symbols
             * name inputs, not reusable storage across applications. */
            value->constant_symbol = *symbol;
            symbol = &value->constant_symbol;
            symbol->constant_origin = NULL; symbol->type_formal = NULL; symbol->standard = STANDARD_NONE;
            symbol->next = NULL;
            symbol->scope = g->current ? g->current->symbol->definition->as.declaration.body->scope : value->argument->scope;
            value->constant_name = (AstNode){.kind = AST_NAME, .scope = symbol->scope,
                .symbol = symbol, .span = value->argument->span};
            value->constant_declaration = (AstNode){.kind = AST_CONST_DECL, .scope = symbol->scope,
                .span = value->argument->span, .argument_scope = value->argument->scope,
                .as.declaration = {.names = &value->constant_name,
                    .type = value->proxy->declaration->as.declaration.type, .value = value->argument}};
            symbol->declaration = symbol->definition = &value->constant_declaration;
            g->argument_projection_symbol = symbol;
            cgen_declaration(g, &value->constant_declaration);
        } else {
            /* A planned capture has a fixed ABI slot. Initialize that slot
             * instead of replacing it with a private definition copy. */
            AstNode constant = {.kind = AST_CONST_DECL, .scope = symbol->scope, .span = value->argument->span,
                .as.declaration = {.names = &name, .type = symbol->declaration->as.declaration.type, .value = value->argument}};
            g->argument_projection_symbol = symbol;
            cgen_declaration(g, &constant);
        }
        g->borrowed_values = borrowed;
        g->argument_projection_parent = previous_parent;
        g->argument_projection_symbol = previous_symbol;
        snapshot = cgen_declared_aggregate(g, symbol);
        if (snapshot) {
            snapshot->argument_snapshot = snapshot->initialized = true;
            value->binding_owner = !definition && snapshot->shared_binding;
        }
    }
    if (!snapshot || g->failed) return;
    value->aggregate = snapshot;
    value->shared_binding = snapshot->shared_binding;
    if (value->shared_binding) {
        size_t id = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_binding_%zu->aggregate->value;\n", id, value->shared_binding);
        value->aggregate = cgen_described_constant_view(g, value->type, value->argument, id);
        if (value->aggregate) {
            value->aggregate->shared_binding = value->shared_binding;
            value->aggregate->argument_snapshot = true;
            /* The described view retains the frozen input's capture ABI. */
            value->aggregate->types = snapshot->types;
        }
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_field_%zu;\n", value->id, id);
    } else {
        AggregateStorage view = cgen_aggregate_runtime_view(g, snapshot, &name);
        if (!assign) fputs("const EucRecordValue ", g->out);
        fprintf(g->out, "euc_t_%zu = ", value->id); cgen_record_value_expression(g, &view); fputs(";\n", g->out);
    }
    fprintf(g->out, "(void)euc_t_%zu;\n", value->id);
}

static void freeze_scalar_type_value(Generator *g, TypeValue *t, bool assign, bool definition)
{
    AstNode *marker = t->argument;
    if (marker->kind == AST_SELECT && marker->standard_argument) marker = marker->standard_argument;
    if (!t->implicit) t->implicit = cgen_implicit_variable(g, marker);
    if (t->argument->kind == AST_ACTUAL && !strcmp(t->argument->as.text.data, "any")) {
        cgen_error(g, t->argument, "C generation does not yet support records with unfixed variant tags"); return;
    }
    if (!t->implicit && t->argument->kind == AST_ACTUAL &&
        !strcmp(t->argument->as.text.data, "parameter")) {
        cgen_error(g, t->argument, "record variant tag 'parameter' has no inferred routine argument"); return;
    }
    Variable *snapshot = t->proxy ? cgen_variable(g, t->proxy) : NULL;
    bool stored = t->selected_argument.kind != AST_SELECT && snapshot && (snapshot->argument_snapshot ||
        (t->argument->kind == AST_NAME && t->argument->symbol == t->proxy));
    size_t value;
    if (!t->implicit && !definition && stored && definition_argument_available(g, snapshot)) {
        AstNode name = {.kind = AST_NAME, .symbol = t->proxy, .scope = t->argument->scope,
            .span = t->argument->span, .as.text = {.data = t->proxy->name, .length = t->proxy->length}};
        snapshot = cgen_selected_variable(g, &name);
        if (!snapshot) { cgen_error(g, t->argument, "definition argument has no retained scalar storage"); return; }
        value = cgen_read_storage(g, snapshot, t->argument, t->type, ++g->serial);
    } else {
        CallBinding *bound = t->implicit ? cgen_call_binding(g, t->implicit->symbol) :
            !definition ? cgen_call_binding_exact(g, t->proxy) : NULL;
        if (bound && bound->value) { value = bound->value; g->last_unsigned = bound->is_unsigned; }
        else value = t->implicit ? cgen_read_storage(g, t->implicit, t->argument, t->type, ++g->serial) : cgen_expression(g, t->argument);
    }
    ValueCleanup *owned = t->type.kind == TYPE_POINTER ? cgen_owned_temporary(g, value) : NULL;
    /* A result profile borrows the actuals of the pending call. Moving one
     * into its type binding would clear the value before the callee sees it. */
    CallBinding *actual = owned ? cgen_call_binding(g, t->implicit ? t->implicit->symbol : marker->symbol) : NULL;
    t->owned_temporary = owned && (!actual || actual->value != value) ? value : 0;
    value = cgen_convert(g, value, g->last_unsigned, t->is_unsigned, t->argument);
    cgen_check_range(g, t->type, value, t->is_unsigned, t->argument);
    if (!assign) fprintf(g->out, "const %s ", cgen_native_ctype(g, t->type, t->is_unsigned));
    fprintf(g->out, "euc_t_%zu = euc_t_%zu;\n(void)euc_t_%zu;\n", t->id, value, t->id);
    t->binding_owner = false;
    size_t shared = cgen_tracked_pointer(g, t->type) ? cgen_collection_capture_binding(g, t->argument) : 0;
    /* Forwarded prototype constants keep their existing frozen binding. */
    if (!shared && !definition && cgen_tracked_pointer(g, t->type) && t->argument->kind == AST_NAME) {
        Symbol *symbol = t->argument->symbol;
        CallBinding *forwarded = symbol && ((symbol->scope && symbol->scope->kind == SCOPE_PROTOTYPE) ||
            symbol->type_formal) ? cgen_call_binding(g, symbol) : NULL;
        if (forwarded) shared = forwarded->shared_binding;
    }
    size_t parent = !shared && cgen_tracked_pointer(g, t->type) ? frozen_projection_parent(g, t->argument) : 0;
    if (shared) {
        t->shared_binding = shared;
        t->owned_temporary = 0;
    } else if (parent) {
        t->shared_binding = projected_pointer_binding(g, t, parent);
        t->binding_owner = true;
        t->owned_temporary = 0;
    } else if (cgen_tracked_pointer(g, t->type) && t->implicit) {
        t->shared_binding = t->implicit->id;
    } else if (cgen_tracked_pointer(g, t->type) && t->argument->symbol &&
        t->argument->symbol->standard == STANDARD_COLLECTION_INPUT) {
        t->shared_binding = cgen_collection_input_binding(g, t->argument);
        if (!definition && snapshot && snapshot->argument_snapshot && snapshot->owner == g->current && !snapshot->initialized)
            cgen_alias_argument_binding(g, snapshot, t->shared_binding, t->argument);
    } else if (cgen_tracked_pointer(g, t->type) && !definition) {
        if (stored && definition_argument_available(g, snapshot) && snapshot->shared) {
            t->shared_binding = argument_binding_view(g, snapshot);
        } else if (snapshot && snapshot->argument_snapshot && snapshot->owner == g->current) {
            cgen_argument_binding(g, snapshot, t->argument);
            cgen_value_copy(g, cgen_native_place(g, snapshot), (ValueOperand){.temporary = t->id});
            snapshot->initialized = true;
            t->shared_binding = argument_binding_view(g, snapshot);
        } else {
            t->shared_binding = cgen_type_argument_binding(g, t, t->argument);
            t->binding_owner = true;
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
            if (cleanup) cleanup->shared_binding = t->shared_binding;
        }
    }
}

void cgen_remember_type_input(Generator *g, TypeValue *value)
{
    value->evaluated_by = g->current;
    value->value_scope = g->cleanup ? g->cleanup->id : 0;
    value->evaluation = ++g->serial;
}

/* Only inputs of the current activation and live lexical scopes can supply
 * a capture. A later definition in the same scope supersedes an earlier one. */
TypeValue *cgen_prepared_type_input(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    for (CleanupScope *scope = g->cleanup; scope; scope = scope->parent) {
        TypeValue *latest = NULL;
        for (TypeValue *value = g->type_values; value; value = value->next_allocated)
            if (value->proxy == symbol && value->evaluated_by == g->current &&
                value->value_scope == scope->id && value->evaluation &&
                (!latest || value->evaluation > latest->evaluation)) latest = value;
        if (latest) return latest;
    }
    return NULL;
}

/* Keep later inputs bound while preparing a list; the public entry points
 * restore their own temporary bindings after the requested operation. */
static void freeze_type_input(Generator *g, TypeValue *value, bool assign, bool definition)
{
    AstNode *marker = value->argument;
    if (marker->kind == AST_SELECT && marker->standard_argument) marker = marker->standard_argument;
    if (!value->implicit && !value->profile_binding) value->implicit = cgen_implicit_variable(g, marker);
    if (!definition && !cgen_call_binding(g, value->proxy)) {
        TypeValue *prepared = cgen_prepared_type_input(g, value->proxy);
        if (prepared) cgen_bind_type_input(g, prepared);
    }
    if (value->definition_key && !value->implicit && !value->profile_binding) {
        size_t input = cgen_module_definition_value(g, value->definition_key, value->definition_receiver);
        if (!assign) fputs("const uint64_t ", g->out);
        fprintf(g->out, "euc_t_%zu = euc_t_%zu; (void)euc_t_%zu;\n", value->id, input, value->id);
        cgen_bind_type_input(g, value);
        return;
    }
    if (value->profile_binding) load_scalar_profile_binding(g, value, assign);
    else if (cgen_type_input_deferred(g, value->argument) && cgen_structured_type_value(value->type)) {
        CallBinding *bound = cgen_call_binding_exact(g, value->proxy);
        if (!bound) bound = cgen_call_binding(g, value->argument->symbol);
        if (bound && bound->value && (bound->array || bound->module)) {
            value->aggregate = bound->array; value->module = bound->module;
            value->shared_binding = bound->shared_binding; value->binding_owner = false;
            if (!assign) fputs("const EucRecordValue ", g->out);
            fprintf(g->out, "euc_t_%zu = euc_t_%zu; (void)euc_t_%zu;\n", value->id, bound->value, value->id);
        } else {
            RecordEmission emission = cgen_record_emission_begin(g, true);
            cgen_open_type_value(g, value, value->argument, &emission.types);
            cgen_record_emission_end(g, &emission);
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
            if (cleanup) cleanup->shared_binding = value->shared_binding;
        }
    } else if (cgen_module_type_value(value->type)) freeze_module_type_value(g, value, assign, definition);
    else if (cgen_structured_type_value(value->type)) freeze_structured_type_value(g, value, assign, definition);
    else freeze_scalar_type_value(g, value, assign, definition);
    if (!g->failed) {
        if (definition) cgen_remember_type_input(g, value);
        cgen_bind_type_input(g, value);
    }
}

void cgen_freeze_type_value(Generator *g, TypeValue *value, bool assign, bool definition)
{
    CallBinding *saved = g->call_bindings;
    if (!g->failed) freeze_type_input(g, value, assign, definition);
    cgen_restore_call_bindings(g, saved);
}

void cgen_freeze_type_values_mode(Generator *g, TypeValue *types, bool assign, bool definition)
{
    CallBinding *saved = g->call_bindings;
    for (TypeValue *t = types; t && !g->failed; t = t->next)
        freeze_type_input(g, t, assign, definition);
    cgen_restore_call_bindings(g, saved);
}

void cgen_freeze_type_values(Generator *g, TypeValue *types, bool assign)
{
    cgen_freeze_type_values_mode(g, types, assign, false);
}

static bool direct_implicit_bound(AstNode *expression, AstNode *marker)
{
    NodeChain expression_chain = {0};
    while (node_chain_visit(&expression_chain, expression)) {
        if (expression->kind == AST_ACTUAL)
            return source_same_file(expression->span, marker->span) &&
                expression->span.start.byte_offset == marker->span.start.byte_offset;
        if (expression->kind == AST_SELECT && expression->standard_argument) expression = expression->standard_argument;
        else if ((expression->kind == AST_NAME || expression->kind == AST_SELECT) && expression->symbol &&
                 expression->symbol->declaration && expression->symbol->declaration->kind == AST_CONST_DECL)
            expression = expression->symbol->declaration->as.declaration.value;
        else break;
    }
    return false;
}

/* Binding ordinals are relative to the descriptor's public binding section. */
size_t cgen_record_argument_binding_position(Generator *g, RecordLayout *record, Symbol *formal)
{
    size_t position = 0;
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
        if (cgen_module_original_symbol(s->declaration->as.declaration.names->symbol) ==
            cgen_module_original_symbol(formal)) return position;
        TypeValue input = {.type = cgen_prototype_value_type(g, s->declaration->as.declaration.type)};
        if (cgen_type_value_has_binding(g, &input)) position++;
    }
    return position;
}

static TypeValue *inferred_type_value(Generator *g, TypeValue *formal, TypeValue *actual,
                                    size_t inferred, bool is_unsigned, size_t binding, AstNode *site)
{
    TypeValue *value = cgen_new_type_value(g);
    if (!value) return NULL;
    value->formal = formal->formal; value->proxy = formal->proxy;
    value->implicit = formal->implicit; value->argument = formal->argument;
    value->type = formal->type; value->is_unsigned = formal->is_unsigned;
    if (value->type.kind == TYPE_INTEGER && !value->type.range)
        value->is_unsigned = actual ? actual->is_unsigned : is_unsigned;
    size_t id = actual ? actual->id : inferred;
    value->id = cgen_structured_type_value(value->type) ? id :
        cgen_convert(g, id, actual ? actual->is_unsigned : is_unsigned, value->is_unsigned, site);
    if (actual) {
        value->descriptor = actual->descriptor;
        value->aggregate = actual->aggregate; value->module = actual->module;
        value->shared_binding = actual->shared_binding;
    } else value->shared_binding = binding;
    if (!cgen_structured_type_value(value->type)) cgen_check_range(g, value->type, value->id, value->is_unsigned, site);
    return value;
}

TypeValue *cgen_scalar_implicit_actuals(Generator *g, Parameter *parameter, Variable *source, AstNode *site)
{
    if (!parameter->types) return NULL;
    CallBinding *saved = g->call_bindings;
    TypeValue *head = NULL, **tail = &head, *schema = NULL;
    ExpressionType provided = source ? source->type : semantic_expression_type(g->context, site);
    for (TypeValue *t = parameter->types; t && !g->failed; t = t->next) {
        if (!t->implicit) continue;
        TypeValue *input = NULL;
        size_t inferred = 0;
        bool is_unsigned = false;
        AstNode *range = parameter->variable->type.range;
        bool upper = range && direct_implicit_bound(range->as.range.upper, t->implicit->implicit_marker);
        bool lower = range && direct_implicit_bound(range->as.range.lower, t->implicit->implicit_marker);
        if (provided.range && (upper || lower)) {
            if (source) inferred = cgen_storage_range_bound(g, source, site, upper);
            else inferred = cgen_expression(g, upper ? provided.range->as.range.upper : provided.range->as.range.lower);
            is_unsigned = g->last_unsigned;
        } else {
            if (!schema) schema = provided.kind == TYPE_COLLECTION ?
                cgen_collection_reference_inputs(g, source, site) : cgen_type_scalar_profile_inputs(g, source, site);
            input = schema;
            if (provided.kind == TYPE_COLLECTION)
                input = cgen_collection_inferred_input(g, parameter, t->formal, source, schema);
            else while (input && cgen_module_original_symbol(input->formal) != cgen_module_original_symbol(t->formal))
                input = input->next;
            if (input) {
                AstNode *marker = input->argument;
                if (marker->kind == AST_SELECT && marker->standard_argument) marker = marker->standard_argument;
                if (provided.kind != TYPE_COLLECTION) {
                    if (!input->implicit) input->implicit = cgen_implicit_variable(g, marker);
                    cgen_freeze_type_value(g, input, false, false);
                }
                inferred = input->id; is_unsigned = input->is_unsigned;
            }
        }
        if (!inferred && !g->failed) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, site->span,
                "cannot infer prototype parameter '%s' from this %s type; use a matching prototype application",
                t->formal->name, provided.kind == TYPE_COLLECTION ? "collection" : "scalar");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, t->implicit->implicit_marker->span,
                "implicit parameter is requested here");
            g->failed = true;
        }
        if (g->failed) break;
        TypeValue *value = inferred_type_value(g, t, input, inferred, is_unsigned, 0, site);
        if (!value) break;
        *tail = value; tail = &value->next;
        cgen_bind_type_input(g, value);
    }
    cgen_restore_call_bindings(g, saved);
    return head;
}

TypeValue *cgen_implicit_actuals(Generator *g, Parameter *parameter, AggregateStorage *source, AstNode *site)
{
    TypeValue *head = NULL, **tail = &head;
    for (TypeValue *t = parameter->array->types; t && !g->failed; t = t->next) {
        if (!t->implicit) continue;
        TypeValue *actual = source->types;
        while (actual && actual->formal != t->formal) actual = actual->next;
        size_t inferred = 0, inferred_binding = 0;
        bool inferred_unsigned = false;
        if (!actual)
            for (ArrayLayout *formal = &parameter->array->layout, *layout = &source->layout;
                 formal && layout; formal = formal->child, layout = layout->child) {
                bool upper = direct_implicit_bound(formal->upper_expression, t->implicit->implicit_marker);
                if (!upper && !direct_implicit_bound(formal->lower_expression, t->implicit->implicit_marker)) continue;
                inferred = ++g->serial;
                inferred_unsigned = cgen_array_bound_unsigned(layout, upper);
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t->type, inferred_unsigned), inferred);
                cgen_array_bound(g, layout, upper);
                fputs(";\n", g->out);
                break;
            }
        if (!actual && !inferred && cgen_array_element_type(g, &source->layout).kind == TYPE_RECORD &&
            cgen_array_element_type(g, &parameter->array->layout).kind == TYPE_RECORD) {
            RecordLayout *expected = cgen_record_layout(g, cgen_array_element_type(g, &parameter->array->layout), site);
            RecordLayout *provided = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site);
            Symbol *tag_symbol = expected->definition->variant ? expected->definition->variant->as.variant.tag->symbol : NULL;
            AstNode *decl = tag_symbol ? tag_symbol->declaration : NULL;
            if (decl && decl->kind == AST_CONST_DECL && decl->as.declaration.names &&
                decl->as.declaration.names->symbol == t->formal && provided->definition->variant &&
                !provided->definition->any && provided->definition->tag.kind != CONSTANT_UNKNOWN) {
                inferred = ++g->serial;
                inferred_unsigned = cgen_unsigned_constant(provided->definition->tag);
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t->type, inferred_unsigned), inferred);
                cgen_literal(g, provided->definition->tag); fputs(";\n", g->out);
            } else if (decl && decl->kind == AST_CONST_DECL && decl->as.declaration.names &&
                decl->as.declaration.names->symbol == t->formal && provided->definition->variant &&
                !provided->definition->any && source->record_type) {
                inferred_unsigned = t->is_unsigned;
                inferred = cgen_record_tag_value(g, source, t->type, inferred_unsigned, site);
            }
        }
        if (!actual && !inferred && cgen_array_element_type(g, &source->layout).kind == TYPE_RECORD &&
            cgen_array_element_type(g, &parameter->array->layout).kind == TYPE_RECORD) {
            RecordLayout *expected = cgen_record_layout(g, cgen_array_element_type(g, &parameter->array->layout), site);
            RecordLayout *provided = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site);
            for (RecordField *field = expected->fields; field && !inferred; field = field->next) {
                if (!field->component->is_constant || !cgen_ctype(field->component->type) ||
                    !direct_implicit_bound(field->component->declaration->as.declaration.value,
                        t->implicit->implicit_marker)) continue;
                size_t index = 0;
                for (RecordField *value = provided->fields; value; value = value->next, index++) {
                    if (!value->component->is_constant || !cgen_ctype(value->component->type) ||
                        value->component->type.kind != t->type.kind ||
                        strcmp(field->component->name->symbol->name, value->component->name->symbol->name)) continue;
                    if (t->type.kind == TYPE_ENUM && !semantic_enum_equal(value->component->type.identity, t->type.identity)) continue;
                    if (value->constant.kind != CONSTANT_UNKNOWN) {
                        inferred = ++g->serial; inferred_unsigned = cgen_unsigned_constant(value->constant);
                        fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t->type, inferred_unsigned), inferred);
                        cgen_literal(g, value->constant); fputs(";\n", g->out);
                    } else {
                        AggregateStorage view = cgen_record_typed_view(g, source, site);
                        inferred = ++g->serial; inferred_unsigned = t->is_unsigned;
                        fprintf(g->out, "EucRecordValue euc_inferred_field_%zu = euc_record_field_view(", inferred);
                        cgen_record_value_expression(g, &view);
                        fprintf(g->out, ", (size_t)%zu, ", index); cgen_location(g, site->span); fputs(");\n", g->out);
                        cgen_record_native_temporary_begin(g, t->type, inferred_unsigned, inferred);
                        fprintf(g->out, "euc_inferred_field_%zu", inferred);
                        cgen_record_native_read_end(g, t->type, site);
                        fputs(";\n", g->out);
                    }
                    break;
                }
            }
        }
        if (!actual && !inferred && cgen_array_element_type(g, &source->layout).kind == TYPE_RECORD) {
            RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site);
            for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
                AstNode *argument = record_model_actual(s);
                if (s->declaration->as.declaration.names->symbol != t->formal ||
                    constant_classify(argument, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) continue;
                inferred = cgen_expression(g, argument); inferred_unsigned = g->last_unsigned;
                break;
            }
        }
        if (!actual && !inferred && source->record_type && source->layout.index.kind == TYPE_UNKNOWN &&
            cgen_array_element_type(g, &source->layout).kind == TYPE_RECORD) {
            RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site);
            size_t index = 0;
            for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
                if (s->declaration->as.declaration.names->symbol == t->formal) {
                    inferred = ++g->serial;
                    inferred_unsigned = t->is_unsigned;
                    fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), inferred);
                    cgen_record_argument_scalar(g, t, source->record_type, index);
                    fputs(";\n", g->out);
                    if (cgen_type_value_has_binding(g, t)) {
                        inferred_binding = ++g->serial;
                        fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_record_binding(euc_type_%zu, euc_type_%zu->argument_binding_offset + (size_t)%zu, ",
                            inferred_binding, source->record_type, source->record_type, cgen_record_argument_binding_position(g, record, t->formal));
                        cgen_location(g, site->span); fputs(");\n", g->out);
                    }
                    break;
                }
                index++;
            }
        }
        if (!actual && !inferred && source->layout.index.kind != TYPE_UNKNOWN && source->runtime_value) {
            TypeValue *schema = cgen_array_type_values(g, semantic_component_shape(g->context, site), g->current, false);
            size_t count = 0, index = 0, markers = 0;
            TypeValue *input = NULL;
            for (TypeValue *item = schema; item; item = item->next) {
                if (cgen_module_original_symbol(item->formal) == cgen_module_original_symbol(t->formal)) {
                    input = item; index = count;
                } else if (!input && cgen_type_value_has_binding(g, item)) markers++;
                count++;
            }
            if (input) {
                size_t root = ++g->serial;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type;\n", root, source->runtime_value);
                inferred = ++g->serial; inferred_unsigned = t->is_unsigned;
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), inferred);
                cgen_record_environment_scalar(g, t, root, index); fputs(";\n", g->out);
                if (cgen_type_value_has_binding(g, t)) {
                    inferred_binding = ++g->serial;
                    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_record_binding(euc_type_%zu, (size_t)%zu, ",
                        inferred_binding, root, count + markers);
                    cgen_location(g, site->span); fputs(");\n", g->out);
                }
            }
        }
        if (!actual && !inferred) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, site->span,
                "cannot infer prototype parameter '%s' from this array type; use a matching prototype application", t->formal->name);
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, t->implicit->implicit_marker->span,
                "implicit parameter is requested here");
            g->failed = true;
            return head;
        }
        TypeValue *value = inferred_type_value(g, t, actual, inferred, inferred_unsigned, inferred_binding, site);
        if (!value) return head;
        *tail = value;
        tail = &value->next;
    }
    return head;
}

void cgen_release_type_binding(Generator *g, TypeValue *value)
{
    if (!value->binding_owner) return;
    fprintf(g->out, "euc_shared_binding_release(euc_binding_%zu);\n", value->shared_binding);
    for (ValueCleanup *entry = g->value_cleanups; entry; entry = entry->allocated_next)
        if (entry->kind == CLEANUP_SHARED_BINDING && entry->shared_binding == value->shared_binding) entry->consumed = true;
    if (value->module)
        for (CleanupScope *scope = g->cleanup; scope; scope = scope->parent) {
            ModuleCleanup **link = &scope->modules;
            while (*link) {
                if ((*link)->instance == value->module) { *link = (*link)->next; break; }
                link = &(*link)->next;
            }
        }
    value->binding_owner = false;
}
