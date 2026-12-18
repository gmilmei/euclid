#include "cgen_module_frames.h"
#include "cgen_modules.h"
#include "cgen_definitions.h"
#include "cgen_routines.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "node_chain.h"
#include <stdlib.h>
#include <string.h>

/* A slot's declaration role and source symbol determine its meaning. Names
 * from separate expansions are aliases of that slot, never C type casts. */
static Symbol *frame_origin(Symbol *symbol)
{
    if (symbol && symbol->type_formal) symbol = symbol->type_formal;
    return cgen_module_original_symbol(symbol);
}

bool cgen_module_frame_equal(ModuleNamespace *a, ModuleNamespace *b)
{
    return a == b || (a && b &&
        (a->frame ? a->frame : a) == (b->frame ? b->frame : b));
}

static ExpressionType value_element(Generator *g, ExpressionType type, AggregateStorage *aggregate)
{
    if (aggregate) return cgen_array_element_type(g, &aggregate->layout);
    NodeChain chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&chain, type.identity))
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    return type;
}

static void value_proof(Generator *g, ModuleFrameField *field, ExpressionType type,
                         AggregateStorage *aggregate, ModuleInstance *instance, AstNode *site)
{
    type = value_element(g, type, aggregate);
    field->native = instance ? cgen_module_place(g, instance).module : cgen_array_module_namespace(g, type);
    if (type.kind == TYPE_RECORD) field->record = cgen_record_layout(g, type, site);
}

/* A nested projection can also capture an input's original binding. Keep
 * that cell distinct from the formal snapshot, but match it by its unique
 * argument association rather than the caller's constant name. */
static bool argument_origin(ModuleNamespace *module, Symbol *symbol, ModuleFrameField *field)
{
    if (!symbol || symbol->type_formal || cgen_native_borrowed_input(symbol)) return true;
    Symbol *input = cgen_storage_symbol(symbol), *formal = NULL;
    NodeChain chain = {0};
    for (; module; module = module->definition_owner_namespace) {
        if (!node_chain_visit(&chain, module)) return false;
        for (AstNode *a = module->type->type_arguments; a; a = a->next) {
            AstNode *value = a->as.declaration.value;
            if (!value || value->kind != AST_NAME || cgen_storage_symbol(value->symbol) != input) continue;
            Symbol *origin = frame_origin(a->as.declaration.names->symbol);
            if (formal && formal != origin) return false;
            formal = origin;
        }
    }
    if (formal) { field->origin = formal; field->argument_alias = true; }
    return true;
}

static bool same_record_path(const ModuleFrameField *field, const NodeStack *path)
{
    size_t count = path ? path->count : 0;
    if (field->record_depth != count) return false;
    for (size_t i = 0; i < count; i++)
        if (field->record_path[i] != frame_origin(path->items[i]->symbol)) return false;
    return true;
}

static bool same_key(const ModuleFrameField *a, const ModuleFrameField *b)
{
    if (!a || !b) return a == b;
    if (a->record_depth != b->record_depth) return false;
    for (size_t i = 0; i < a->record_depth; i++)
        if (a->record_path[i] != b->record_path[i]) return false;
    return a->origin == b->origin && a->provider == b->provider &&
        a->index == b->index && a->argument_alias == b->argument_alias &&
        !strcmp(a->role, b->role) && same_key(a->source, b->source);
}

/* Alternatives describe complete record shapes, including common fields.
 * Walk each native leaf with its declaration path, independent of storage. */
bool cgen_record_module_dependencies(Generator *g, RecordLayout *record, NodeStack *path,
    bool (*visit)(Generator *, ModuleNamespace *, const NodeStack *, void *), void *state)
{
    if (!record || !record->native_components) return true;
    if (record->definition->alternatives) {
        for (RecordAlternative *arm = record->definition->alternatives; arm; arm = arm->next) {
            RecordLayout *shape = cgen_record_layout(g,
                (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, arm->arm);
            if (g->failed || !cgen_record_module_dependencies(g, shape, path, visit, state)) return false;
        }
        return true;
    }
    for (RecordField *f = record->fields; f && !g->failed; f = f->next) {
        cgen_push_node(g, path, f->component->name);
        if (g->failed) return false;
        bool valid = true;
        if (f->native) valid = visit(g, f->native, path, state);
        else {
            ExpressionType type = f->array ? cgen_array_element_type(g, f->array) : f->component->type;
            if (type.kind == TYPE_RECORD)
                valid = cgen_record_module_dependencies(g, cgen_record_layout(g, type, f->component->name), path, visit, state);
        }
        path->count--;
        if (!valid) return false;
    }
    return !g->failed;
}

static ModuleFrameField *frame_field(ModuleNamespace *module, const ModuleFrameField *key)
{
    for (ModuleFrameField *f = module->frame_fields; f; f = f->next)
        if (same_key(f, key)) return f;
    return NULL;
}

/* Inherited prototype snapshots belong to a particular child declaration.
 * Follow that child's proven capture slot, retaining the complete path when
 * the same prototype occurs more than once in a containing module. */
static bool capture_provider(Generator *g, ModuleNamespace *child, Symbol *provider,
                              Symbol *symbol, ModuleFrameField *field, const NodeStack *path)
{
    for (Capture *c = child->environment; c; c = c->next) {
        if (c->place.kind != VALUE_NATIVE ||
            cgen_storage_symbol(c->symbol) != cgen_storage_symbol(symbol)) continue;
        ModuleFrameField *source = child->frame_fields;
        while (source && (source->id != c->place.storage.scalar->id ||
            strcmp(source->role, "capture_euc_c"))) source = source->next;
        if (!source) return false;
        if (field->source) {
            if (field->provider != frame_origin(provider) ||
                !same_key(field->source, source) || !same_record_path(field, path)) return false;
            continue;
        }
        if (path && path->count) {
            field->record_path = malloc(path->count * sizeof(*field->record_path));
            if (!field->record_path) {
                cgen_error(g, symbol->declaration, "out of memory while retaining a native capture path");
                return false;
            }
            field->record_depth = path->count;
            for (size_t i = 0; i < path->count; i++)
                field->record_path[i] = frame_origin(path->items[i]->symbol);
        }
        field->provider = frame_origin(provider);
        field->source = source;
    }
    return true;
}

typedef struct RecordCaptureOrigin {
    Symbol *provider, *symbol;
    ModuleFrameField *field;
} RecordCaptureOrigin;

static bool record_capture_origin(Generator *g, ModuleNamespace *child,
                                  const NodeStack *path, void *state)
{
    RecordCaptureOrigin *capture = state;
    return capture_provider(g, child, capture->provider, capture->symbol, capture->field, path);
}

static bool capture_origin(Generator *g, ModuleNamespace *module, Symbol *symbol,
                           ModuleFrameField *field)
{
    if (!symbol || !symbol->type_formal ||
        cgen_module_type_argument(module->type, symbol->type_formal)) return true;
    for (ModuleInstance *i = g->instances; i; i = i->next) {
        if (i->parent != module || i->reference) continue;
        if (!capture_provider(g, cgen_module_place(g, i).module, i->symbol, symbol, field, NULL)) return false;
    }
    for (AggregateStorage *a = g->aggregates; a; a = a->next) {
        if (a->module != module) continue;
        ExpressionType type = cgen_array_element_type(g, &a->layout);
        ModuleNamespace *child = cgen_array_module_namespace(g, type);
        if (child && !capture_provider(g, child, a->symbol, symbol, field, NULL)) return false;
        if (type.kind == TYPE_RECORD) {
            NodeStack path = {0};
            RecordCaptureOrigin capture = {a->symbol, symbol, field};
            bool valid = cgen_record_module_dependencies(g, cgen_record_layout(g, type, a->symbol ? a->symbol->declaration : module->type),
                &path, record_capture_origin, &capture);
            ast_nodes_dispose(&path);
            if (!valid) return false;
        }
    }
    return true;
}

static bool slot(Generator *g, ModuleNamespace *module, const char *type,
                 const char *role, size_t id, Symbol *origin, size_t count, size_t index)
{
    ModuleFrameField *field = calloc(1, sizeof(*field));
    if (!field) {
        cgen_error(g, module->type, "out of memory while preparing a native module frame");
        return false;
    }
    snprintf(field->role, sizeof field->role, "%s", role);
    field->origin = frame_origin(origin);
    if (!argument_origin(module, origin, field) || !capture_origin(g, module, origin, field)) {
        free(field->record_path); free(field); return false;
    }
    field->id = id; field->count = count; field->index = index;
    snprintf(field->type, sizeof field->type, "%s", type);
    if (id) snprintf(field->name, sizeof field->name, "%s_%zu", role, id);
    else snprintf(field->name, sizeof field->name, "%s", role);
    if (frame_field(module, field)) { free(field->record_path); free(field); return false; }
    if (!strcmp(role, "child"))
        for (ModuleInstance *i = g->instances; i; i = i->next)
            if (i->parent == module && i->id == id) {
                field->native = cgen_module_place(g, i).module;
                break;
            }
    if (!strcmp(role, "outer"))
        for (ReceiverCapture *c = module->receivers; c; c = c->next)
            if (c->module->id == id) { field->native = c->module; break; }
    if (!strcmp(role, "capture_euc_m"))
        for (ModuleCapture *c = module->environment_modules; c; c = c->next)
            if (c->instance->id == id) {
                field->native = cgen_module_place(g, c->instance).module;
                break;
            }
    if (!strcmp(role, "type_env"))
        for (ModuleCapture *c = module->type_captures; c; c = c->next)
            if (c->instance->id == id) {
                field->native = cgen_module_place(g, c->instance).module;
                break;
            }
    for (Capture *c = module->environment; c; c = c->next) {
        if (c->place.kind != VALUE_AGGREGATE) continue;
        AggregateStorage *a = c->place.storage.aggregate;
        if (!strcmp(role, "capture_euc_a") && a->id == id)
            value_proof(g, field, a->layout.element, a, NULL, c->symbol->declaration);
        if (!strcmp(role, "capture_euc_t"))
            for (TypeValue *t = a->types; t; t = t->next)
                if (t->id == id) value_proof(g, field, t->type, t->aggregate, t->module, module->type);
    }
    if (!strcmp(role, "contract"))
        for (ModuleContract *c = module->contracts; c; c = c->next)
            if (c->id == id && cgen_structured_type_value(c->type))
                value_proof(g, field, c->type, cgen_aggregate_storage(g, c->input),
                    cgen_module_instance(g, c->input), module->type);
    if (!strcmp(role, "parameter"))
        for (AggregateStorage *a = g->aggregates; a; a = a->next)
            if (a->module == module)
                for (TypeValue *t = a->types; t; t = t->next)
                    if (t->id == id) value_proof(g, field, t->type, t->aggregate, t->module, module->type);
    if (!strcmp(role, "data") || !strcmp(role, "bound_value"))
        for (AggregateStorage *a = g->aggregates; a; a = a->next) {
            if (a->module != module || a->id != id) continue;
            ExpressionType type = cgen_array_element_type(g, &a->layout);
            if (type.kind == TYPE_RECORD) {
                RecordLayout *record = cgen_record_layout(g, type, a->symbol ? a->symbol->declaration : module->type);
                if (record && record->native_components) field->record = record;
            }
            break;
        }
    ModuleFrameField **tail = &module->frame_fields;
    while (*tail) tail = &(*tail)->next;
    *tail = field;
    return true;
}

static void member_declaration(FILE *out, const ModuleFrameField *field)
{
    fprintf(out, "%s %s", field->type, field->name);
    if (field->count) fprintf(out, "[%zu]", field->count);
    fputs(";\n", out);
}

void cgen_module_frame_member(Generator *g, ModuleNamespace *module,
    const char *type, const char *role, size_t id, Symbol *origin, size_t count, size_t index)
{
    if (g->recording_module_frame) {
        if (!slot(g, module, type, role, id, origin, count, index)) module->frame_invalid = true;
    } else {
        ModuleFrameField field = {.count = count};
        snprintf(field.type, sizeof field.type, "%s", type);
        if (id) snprintf(field.name, sizeof field.name, "%s_%zu", role, id);
        else snprintf(field.name, sizeof field.name, "%s", role);
        member_declaration(g->globals, &field);
    }
}

void cgen_module_frame_field(Generator *g, ModuleNamespace *module,
    const char *type, const char *role, size_t id, Symbol *origin)
{
    cgen_module_frame_member(g, module, type, role, id, origin, 0, 0);
}

/* Saved inputs and borrowed outer links use their existing lifetime paths. */
static bool described_definition_receiver(ModuleNamespace *module,
    ModuleInstance *receiver)
{
    /* Some qualifiers contribute only snapshots, with no saved pointer slot.
     * Ordinary borrowed outer links are proven by their own frame fields. */
    if (!receiver) return true;
    for (ModuleCapture *c = module->type_captures; c; c = c->next)
        if (c->instance == receiver)
            return c->definition_only || c->borrowed || receiver->shared_binding;
    return false;
}

/* The ordinary layout emitter supplies both declarations and ABI proofs. */
static bool described_frame(Generator *g, ModuleNamespace *module)
{
    if (!module->type->type_template) return false;
    for (ModuleCapture *c = module->type_captures; c; c = c->next)
        if ((!c->definition_only && !c->borrowed && !c->instance->shared_binding) ||
            cgen_module_place(g, c->instance).module->frame_building) return false;
    ModuleNamespace *declaring = module;
    NodeChain chain = {0};
    for (; declaring; declaring = declaring->definition_owner_namespace) {
        if (!node_chain_visit(&chain, declaring) || (declaring->qualifier_namespace &&
            declaring->qualifier_namespace->frame_building)) return false;
        if (declaring->owner_expression && !described_definition_receiver(declaring,
            declaring->owner_receiver.instance)) return false;
        ModuleInstance *exporter = declaring->definition_namespace == declaring->definition_owner_namespace ?
            declaring->owner_receiver.instance : declaring->environment_receiver.instance;
        if (declaring->definition_namespace && !described_definition_receiver(declaring,
            exporter)) return false;
    }
    for (AggregateStorage *a = g->aggregates; a; a = a->next) {
        if (a->module != module) continue;
        ExpressionType leaf = cgen_array_element_type(g, &a->layout);
        ModuleNamespace *child = cgen_array_module_namespace(g, leaf);
        if (!a->symbol || a->external_storage || (child && child->frame_building)) return false;
        for (TypeValue *t = a->types; t; t = t->next)
            if (!cgen_ctype(t->type) && !cgen_structured_type_value(t->type)) return false;
        if (leaf.kind == TYPE_RECORD) {
            RecordLayout *record = cgen_record_layout(g, leaf, a->symbol->declaration);
            if (!record) return false;
        } else if (!child && !cgen_ctype(leaf)) return false;
    }
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->parent == module && cgen_module_place(g, i).module->frame_building) return false;
    for (ReceiverCapture *c = module->receivers; c; c = c->next)
        if (c->module->frame_building) return false;
    for (ModuleCapture *c = module->environment_modules; c; c = c->next)
        if (cgen_module_place(g, c->instance).module->frame_building) return false;
    for (Capture *c = module->environment; c; c = c->next) {
        ExpressionType type = c->place.kind == VALUE_NATIVE ? c->place.storage.scalar->type :
            cgen_array_element_type(g, &c->place.storage.aggregate->layout);
        if (!cgen_ctype(type) && type.kind != TYPE_RECORD && !cgen_array_module_namespace(g, type)) return false;
    }
    for (ModuleContract *c = module->contracts; c; c = c->next)
        if (c->type.kind == TYPE_SET) return false;
    for (Variable *v = g->variables; v; v = v->next)
        if (v->module == module && v->symbol && !cgen_ctype(v->type)) return false;
    Symbol *prototype = cgen_module_definition_symbol(module);
    Scope *scope = prototype ? prototype->scope : NULL;
    if (!scope || (scope->kind != SCOPE_GLOBAL && scope->kind != SCOPE_UNIT &&
        scope->kind != SCOPE_BLOCK && scope->kind != SCOPE_ROUTINE && scope->kind != SCOPE_MODULE &&
        scope->kind != SCOPE_RECORD && scope->kind != SCOPE_VARIANT)) return false;
    if (scope->kind == SCOPE_MODULE && !module->definition_owner_namespace) return false;
    AstNode *parameters = prototype ? prototype->declaration->as.declaration.parameters : NULL;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            AstNode *a = cgen_module_type_argument(module->type, name->symbol);
            if (!a) return false;
            ExpressionType type = cgen_prototype_value_type(g, a->as.declaration.type);
            if ((!cgen_ctype(type) && !cgen_structured_type_value(type)) || type.kind == TYPE_COLLECTION) return false;
        }
    g->recording_module_frame = true;
    cgen_module_layout_fields(g, module);
    g->recording_module_frame = false;
    return !module->frame_invalid;
}

bool cgen_module_declaring_types_equal(ModuleNamespace *a, ModuleNamespace *b)
{
    ModuleNamespace *owner_a = a->definition_owner_namespace, *owner_b = b->definition_owner_namespace;
    NodeChain chain_a = {0}, chain_b = {0};
    while (owner_a || owner_b) {
        if (!owner_a || !owner_b || !node_chain_visit(&chain_a, owner_a) || !node_chain_visit(&chain_b, owner_b)) return false;
        Symbol *prototype_a = frame_origin(cgen_module_definition_symbol(owner_a));
        Symbol *prototype_b = frame_origin(cgen_module_definition_symbol(owner_b));
        if (!prototype_a || prototype_a != prototype_b) return false;
        owner_a = owner_a->definition_owner_namespace;
        owner_b = owner_b->definition_owner_namespace;
    }
    return true;
}

static bool same_frame(Generator *g, ModuleNamespace *a, ModuleNamespace *b)
{
    if (a->type->type_template != b->type->type_template) return false;
    /* Sharing an inner payload does not equate different declaring types. */
    if (!cgen_module_declaring_types_equal(a, b)) return false;
    size_t left = 0, right = 0;
    for (ModuleFrameField *f = a->frame_fields; f; f = f->next) {
        ModuleFrameField *other = frame_field(b, f);
        if (!other || f->count != other->count || strcmp(f->type, other->type)) return false;
        if (!cgen_module_frame_equal(f->native, other->native)) return false;
        if ((f->record || other->record) && (!f->record || !other->record ||
            !cgen_record_fields_match(g, f->record, other->record, RECORD_FRAME))) return false;
        left++;
    }
    for (ModuleFrameField *f = b->frame_fields; f; f = f->next) right++;
    return left == right;
}

/* The frame proof and C layout emission follow the same value dependencies.
 * Array elements need complete module layouts even for dynamic storage. */
typedef struct RecordModuleDependencies {
    void (*visit)(Generator *, ModuleNamespace *, AstNode *);
} RecordModuleDependencies;

static bool record_value_dependency(Generator *g, ModuleNamespace *child,
                                    const NodeStack *path, void *state)
{
    RecordModuleDependencies *dependencies = state;
    dependencies->visit(g, child, path->items[path->count - 1]);
    return !g->failed;
}

void cgen_module_value_dependencies(Generator *g, ModuleNamespace *module,
    void (*visit)(Generator *, ModuleNamespace *, AstNode *))
{
    for (ModuleInstance *i = g->instances; i && !g->failed; i = i->next)
        if (i->parent == module && !i->reference)
            visit(g, cgen_module_place(g, i).module, i->symbol ? i->symbol->declaration : module->type);
    for (AggregateStorage *a = g->aggregates; a && !g->failed; a = a->next) {
        if (a->module != module || a->binding || a->runtime_value || a->external_storage) continue;
        ExpressionType type = cgen_array_element_type(g, &a->layout);
        ModuleNamespace *child = cgen_array_module_namespace(g, type);
        if (child) visit(g, child, a->symbol ? a->symbol->declaration : module->type);
        if (type.kind == TYPE_RECORD) {
            NodeStack path = {0};
            RecordModuleDependencies dependencies = {visit};
            (void)cgen_record_module_dependencies(g, cgen_record_layout(g, type, a->symbol ? a->symbol->declaration : module->type),
                &path, record_value_dependency, &dependencies);
            ast_nodes_dispose(&path);
        }
    }
}

static void prepare_frame(Generator *g, ModuleNamespace *module, AstNode *site);

static void prepare_value_frames(Generator *g, ExpressionType type, AggregateStorage *aggregate,
                                 ModuleInstance *instance, AstNode *site)
{
    type = value_element(g, type, aggregate);
    ModuleNamespace *child = instance ? cgen_module_place(g, instance).module : cgen_array_module_namespace(g, type);
    if (child) prepare_frame(g, child, site);
    if (type.kind == TYPE_RECORD) {
        NodeStack path = {0};
        RecordModuleDependencies dependencies = {prepare_frame};
        (void)cgen_record_module_dependencies(g, cgen_record_layout(g, type, site),
            &path, record_value_dependency, &dependencies);
        ast_nodes_dispose(&path);
    }
}

static void prepare_frame(Generator *g, ModuleNamespace *module, AstNode *site)
{
    (void)site;
    if (module->frame_prepared || module->frame_building || g->failed) return;
    module->frame_building = true;
    cgen_module_value_dependencies(g, module, prepare_frame);
    if (module->qualifier_namespace)
        prepare_frame(g, module->qualifier_namespace, module->type);
    /* Borrowed targets need an ABI proof, but no embedded C value layout. */
    for (ModuleInstance *i = g->instances; i && !g->failed; i = i->next)
        if (i->parent == module && i->reference)
            prepare_frame(g, cgen_module_place(g, i).module, i->symbol ? i->symbol->declaration : module->type);
    for (ReceiverCapture *c = module->receivers; c && !g->failed; c = c->next)
        prepare_frame(g, c->module, module->type);
    for (ModuleCapture *c = module->environment_modules; c && !g->failed; c = c->next)
        prepare_frame(g, cgen_module_place(g, c->instance).module, module->type);
    for (ModuleCapture *c = module->type_captures; c && !g->failed; c = c->next)
        prepare_frame(g, cgen_module_place(g, c->instance).module, module->type);
    for (Capture *c = module->environment; c && !g->failed; c = c->next) {
        if (c->place.kind != VALUE_AGGREGATE) continue;
        AggregateStorage *a = c->place.storage.aggregate;
        prepare_value_frames(g, a->layout.element, a, NULL, module->type);
        for (TypeValue *t = a->types; t && !g->failed; t = t->next)
            prepare_value_frames(g, t->type, t->aggregate, t->module, module->type);
    }
    for (AggregateStorage *a = g->aggregates; a && !g->failed; a = a->next)
        if (a->module == module)
            for (TypeValue *t = a->types; t && !g->failed; t = t->next)
                prepare_value_frames(g, t->type, t->aggregate, t->module, module->type);
    for (ModuleContract *c = module->contracts; c && !g->failed; c = c->next)
        if (cgen_structured_type_value(c->type))
            prepare_value_frames(g, c->type, cgen_aggregate_storage(g, c->input),
                cgen_module_instance(g, c->input), module->type);
    if (!g->failed && described_frame(g, module)) {
        module->frame = module;
        for (ModuleNamespace *other = g->modules; other; other = other->next)
            if (other->frame_prepared && other->frame == other && same_frame(g, module, other)) {
                module->frame = other;
                snprintf(module->native_name, sizeof module->native_name, "%s", other->native_name);
                break;
            }
    }
    module->frame_building = false;
    module->frame_prepared = true;
}

void cgen_prepare_module_frames(Generator *g)
{
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next)
        prepare_frame(g, m, m->declaration);
}

void cgen_emit_module_frame(Generator *g, ModuleNamespace *module)
{
    if (module->frame != module) return;
    fprintf(g->globals, "static const unsigned char euc_native_abi_%zu = 0;\nstruct EucModule_%zu {\n", module->id, module->id);
    for (ModuleFrameField *field = module->frame_fields; field; field = field->next) {
        bool aliases = false;
        for (ModuleNamespace *m = g->modules; m; m = m->next) {
            if (m == module || m->frame != module) continue;
            ModuleFrameField *other = frame_field(m, field);
            if (strcmp(field->name, other->name)) { aliases = true; break; }
        }
        if (aliases) fputs("union {\n", g->globals);
        member_declaration(g->globals, field);
        for (ModuleNamespace *m = g->modules; aliases && m; m = m->next) {
            if (m == module || m->frame != module) continue;
            ModuleFrameField *other = frame_field(m, field);
            bool duplicate = !strcmp(other->name, field->name);
            for (ModuleNamespace *prior = g->modules; !duplicate && prior != m; prior = prior->next)
                if (prior != module && prior->frame == module &&
                    !strcmp(frame_field(prior, field)->name, other->name)) duplicate = true;
            if (!duplicate) member_declaration(g->globals, other);
        }
        if (aliases) fputs("};\n", g->globals);
    }
    fputs("};\n", g->globals);
}
