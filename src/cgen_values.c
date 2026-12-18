#include "cgen_bound_objects.h"
#include "cgen_values.h"
#include "cgen_types.h"
#include "type_access.h"
#include "cgen_modules.h"
#include "cgen_machine.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "cgen_collections.h"
#include "cgen_fixed.h"
#include "node_chain.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef enum AggregateTypeCheck {
    AGGREGATE_INCOMPATIBLE, AGGREGATE_PROVEN, AGGREGATE_CHECK_TYPE
} AggregateTypeCheck;

typedef struct AggregateTransferPlan {
    AggregateTypeCheck type;
    bool assignable, check_bounds;
    DiagnosticReportSection report_section;
} AggregateTransferPlan;

typedef enum ScalarAccessKind {
    SCALAR_ARRAY_ELEMENT, SCALAR_NATIVE_FIELD, SCALAR_DESCRIBED_FIELD
} ScalarAccessKind;

typedef struct ScalarAccess {
    ScalarAccessKind kind;
    AggregateStorage *base;
    size_t position;
} ScalarAccess;

static void record_literal_walk(Generator *g, RecordLayout *record, AstNode *value,
                                unsigned grouping, size_t type);
static AstNode *array_literal_source(AstNode *value);
static void runtime_literal_walk(Generator *g, ExpressionType type, ArrayLayout *array,
                                  AstNode *value, unsigned grouping, size_t destination,
                                  RecordField *constant, bool conditional);

bool cgen_tracked_pointer(Generator *g, ExpressionType type)
{
    AstNode *collection = semantic_pointer_collection(type);
    AstNode *shape = collection ? semantic_component_shape(g->context, collection) : NULL;
    return shape && (shape->flags & (AST_FLAG_COUNTED | AST_FLAG_CHECKABLE));
}

bool cgen_contains_owned_values(Generator *g, AstNode *syntax, OwnedValueKind kind)
{
    if (kind == OWNED_COLLECTION_STATE)
        return semantic_type_has_collection_state(g->context, syntax);
    AstNodes pending = {0}, seen = {0};
    bool result = false, contexts = kind == OWNED_VALUES || kind == OWNED_CONTEXTS;
    if (syntax && !ast_nodes_push(&pending, syntax)) goto memory;
    while (pending.count) {
        AstNode *node = pending.items[--pending.count];
        if (node->kind == AST_VARIANT) {
            for (AstNode *arm = node->as.variant.arms; arm; arm = arm->next)
                for (AstNode *field = arm->as.arm.body; field; field = field->next) {
                    AstNode *child = field->kind == AST_VARIANT ? field :
                        (field->kind == AST_VAR_DECL || field->kind == AST_CONST_DECL) ? field->as.declaration.names : NULL;
                    if (child && !ast_nodes_push(&pending, child)) goto memory;
                }
            continue;
        }
        ExpressionType type = semantic_expression_type(g->context, node);
        if (type.kind == TYPE_POINTER) {
            PointerCollection *binding = cgen_pointer_collection_binding(g, type);
            if ((kind == OWNED_VALUES && cgen_tracked_pointer(g, type)) ||
                (contexts && binding && binding->owners)) { result = true; break; }
            continue;
        }
        AstNode *shape = semantic_component_shape(g->context, node);
        bool visited = !shape;
        for (size_t i = 0; i < seen.count; i++) if (seen.items[i] == shape) visited = true;
        if (visited) continue;
        if (!ast_nodes_push(&seen, shape)) goto memory;
        if (shape->kind == AST_ARRAY_TYPE) {
            if (!ast_nodes_push(&pending, shape->as.type_form.element)) goto memory;
        } else if (shape->kind == AST_RECORD_TYPE || shape->kind == AST_MODULE_TYPE) {
            if (kind == OWNED_MODULE_VALUES && shape->kind == AST_MODULE_TYPE) { result = true; break; }
            if (kind == OWNED_FINAL_ACTIONS && shape->kind == AST_MODULE_TYPE && shape->as.type_form.final) {
                result = true; break;
            }
            if (contexts && shape->kind == AST_RECORD_TYPE && shape->type_template && shape->scope->parent)
                for (Symbol *argument = shape->scope->parent->symbols; argument; argument = argument->next) {
                    AstNode *actual = record_model_actual(argument);
                    if (!actual) continue;
                    AstNode *syntax = argument->declaration->as.declaration.type;
                    ExpressionType input = semantic_expression_type(g->context, syntax);
                    AstNode *component = input.kind == TYPE_OTHER ? semantic_component_shape(g->context, syntax) : NULL;
                    if ((input.kind == TYPE_POINTER && cgen_tracked_pointer(g, input)) || input.kind == TYPE_ARRAY ||
                        input.kind == TYPE_RECORD || (component && component->kind == AST_MODULE_TYPE)) { result = true; goto done; }
                }
            if (contexts && shape->kind == AST_RECORD_TYPE)
                for (RecordLayout *r = g->records; r; r = r->next)
                    if (r->definition->syntax == shape)
                        for (RecordDependency *d = r->dependencies; d; d = d->next)
                            if (d->shared) { result = true; goto done; }
            ModuleNamespace *module = shape->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, shape) : NULL;
            if (contexts && module && module->shared_contexts) { result = true; break; }
            if (kind == OWNED_VALUES && module && module->binding_owners) { result = true; break; }
            if (contexts && shape->kind == AST_MODULE_TYPE)
                for (ScopeImport *import = shape->scope ? shape->scope->imports : NULL; import; import = import->next) {
                    Symbol *symbol = import->symbol;
                    if (!symbol || symbol->kind == SYMBOL_TYPE || symbol->kind == SYMBOL_FUNCTION || symbol->kind == SYMBOL_PROCEDURE) continue;
                    AstNode *decl = symbol->declaration;
                    AstNode *dependency = decl && decl->kind == AST_BINDING ? decl->as.binding.value :
                        decl && (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL || decl->kind == AST_PARAMETER) ? decl->as.declaration.type : NULL;
                    if (!dependency && decl && decl->kind == AST_CONST_DECL) dependency = decl->as.declaration.value;
                    if (dependency && !ast_nodes_push(&pending, dependency)) goto memory;
                }
            for (AstNode *field = shape->as.type_form.members; field; field = field->next) {
                if (contexts && shape->kind == AST_MODULE_TYPE && field->kind == AST_BIND_DECL)
                    for (AstNode *binding = field->as.list.items; binding; binding = binding->next) {
                        AstNode *object = cgen_collection_binding_root(g, binding->as.binding.value);
                        AstNode *pointer = object ? object->kind == AST_DEREFERENCE ?
                            object->as.dereference.operand : object->as.apply.arguments : NULL;
                        if (pointer && !ast_nodes_push(&pending, pointer)) goto memory;
                    }
                AstNode *child = field->kind == AST_VARIANT ? field :
                    (field->kind == AST_VAR_DECL || field->kind == AST_CONST_DECL) ? field->as.declaration.names : NULL;
                if (child && !ast_nodes_push(&pending, child)) goto memory;
            }
        }
    }
done:
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen); return result;
memory:
    cgen_error(g, syntax, "out of memory while classifying pointer ownership");
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen); return false;
}

bool cgen_contains_tracked_pointers(Generator *g, AstNode *syntax)
{
    return cgen_contains_owned_values(g, syntax, OWNED_VALUES);
}

bool cgen_aggregate_tracks_pointers(Generator *g, AggregateStorage *value)
{
    for (TypeValue *input = value->types; input; input = input->next)
        if (cgen_type_value_has_binding(g, input)) return true;
    ExpressionType element = cgen_array_element_type(g, &value->layout);
    return cgen_tracked_pointer(g, element) || (element.kind == TYPE_RECORD &&
        cgen_contains_tracked_pointers(g, element.identity));
}

bool cgen_module_array_tracks_pointers(Generator *g, AggregateStorage *value)
{
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &value->layout));
    return module && cgen_contains_tracked_pointers(g, module->type);
}

ValueCleanup *cgen_register_value_cleanup(Generator *g, CleanupKind kind, size_t temporary, bool ephemeral)
{
    if (!g->cleanup) { cgen_error(g, g->context->program, "value ownership requires an active cleanup scope"); return NULL; }
    ValueCleanup *entry = calloc(1, sizeof(*entry));
    if (!entry) { cgen_error(g, g->context->program, "out of memory while recording value ownership"); return NULL; }
    *entry = (ValueCleanup){.kind = kind, .order = ++g->serial, .temporary = temporary, .ephemeral = ephemeral,
        .next = g->cleanup->values, .allocated_next = g->value_cleanups};
    g->cleanup->values = entry; g->value_cleanups = entry;
    return entry;
}

ValueCleanup *cgen_pointer_cleanup(Generator *g, Variable *scalar, size_t temporary, bool ephemeral)
{
    ValueCleanup *entry = cgen_register_value_cleanup(g,
        scalar ? CLEANUP_POINTER_CELL : CLEANUP_POINTER_TEMPORARY, temporary, ephemeral);
    if (entry) entry->scalar = scalar;
    return entry;
}

ValueCleanup *cgen_owned_temporary(Generator *g, size_t id)
{
    for (ValueCleanup *entry = g->value_cleanups; entry; entry = entry->allocated_next)
        if (entry->temporary == id && entry->kind != CLEANUP_POINTER_CONTEXT &&
            entry->kind != CLEANUP_CONTEXT_HOLD && !entry->consumed) return entry;
    return NULL;
}

bool cgen_structured_temporary(const ValueCleanup *entry)
{
    return entry && (entry->kind == CLEANUP_AGGREGATE || entry->kind == CLEANUP_MODULE);
}

static void release_pointer_cell(Generator *g, Variable *value, SourceSpan site)
{
    if (value->shared) {
        fprintf(g->out, "euc_shared_binding_release(euc_binding_%zu);\n", value->id);
        return;
    }
    ValuePlace place = cgen_native_place(g, value);
    if (place.has_flags || value->module) { fputs("if (", g->out); cgen_initialized_value(g, value); fputs(") {\n", g->out); }
    fputs("euc_collection_release(", g->out); cgen_variable_value(g, value);
    fputs(", ", g->out); cgen_location(g, site); fputs(");\n", g->out);
    if (!value->readonly) { cgen_variable_value(g, value); fputs(" = NULL;\n", g->out); }
    if (place.has_flags || value->module) fputs("}\n", g->out);
}

/* Scope exits and temporary retirement share the physical release. A scope
 * can be emitted along several control-flow edges, so it does not consume
 * the compiler's entry; temporary callers record consumption themselves. */
void cgen_release_value_cleanup(Generator *g, ValueCleanup *entry, SourceSpan site)
{
    if (entry->kind != CLEANUP_POINTER_CELL && entry->consumed) return;
    switch (entry->kind) {
    case CLEANUP_POINTER_CELL:
        release_pointer_cell(g, entry->scalar, site);
        if (entry->shared_binding) fprintf(g->out, "euc_shared_binding_release(euc_binding_%zu);\n", entry->shared_binding);
        break;
    case CLEANUP_POINTER_TEMPORARY:
        fprintf(g->out, "euc_collection_release(euc_t_%zu, ", entry->temporary);
        cgen_location(g, site); fprintf(g->out, "); euc_t_%zu = NULL;\n", entry->temporary);
        break;
    case CLEANUP_AGGREGATE:
        cgen_release_aggregate_owner(g, entry->aggregate, entry->context_hold, site);
        break;
    case CLEANUP_MODULE:
        cgen_release_owned_module(g, entry->module, site);
        break;
    case CLEANUP_POINTER_CONTEXT:
    case CLEANUP_SHARED_BINDING:
        fprintf(g->out, "euc_shared_binding_release(euc_binding_%zu);\n", entry->shared_binding);
        break;
    case CLEANUP_CONTEXT_HOLD:
        cgen_release_context(g, entry->context_hold, 0, site);
        break;
    }
}

void cgen_release_value_temporaries(Generator *g, ValueCleanup *saved, size_t kept, SourceSpan site)
{
    for (ValueCleanup *entry = g->value_cleanups; entry != saved; entry = entry->allocated_next)
        if (entry->ephemeral && !entry->consumed && entry->temporary != kept) {
            cgen_release_value_cleanup(g, entry, site);
            entry->consumed = true;
        }
}

size_t cgen_convert(Generator *g, size_t value, bool from_unsigned, bool to_unsigned, AstNode *site)
{
    if (from_unsigned == to_unsigned) return value;
    size_t id = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = euc_to_%s(euc_t_%zu, ",
            to_unsigned ? "uint64_t" : "int64_t", id, to_unsigned ? "unsigned" : "signed", value);
    cgen_checking_location(g, site, site->span);
    fputs(");\n", g->out);
    return id;
}

static bool binding_needs_view(AstNode *source)
{
    return source->kind != AST_NAME && (source->kind != AST_SELECT || !source->symbol ||
        source->symbol->kind == SYMBOL_FIELD || semantic_symbol_is_variable(source->symbol) ||
        semantic_symbol_is_variable(source->as.select.base->symbol));
}

bool cgen_aggregate_field_selection(Generator *g, AstNode *node)
{
    if (node->kind != AST_SELECT || !node->symbol) return false;
    ExpressionType owner = semantic_expression_type(g->context, node->as.select.base);
    AstNode *shape = semantic_component_shape(g->context, node->as.select.base);
    return !owner.denotes_type && (owner.kind == TYPE_RECORD || (shape && shape->kind == AST_MODULE_TYPE));
}

static Symbol *bound_symbol(Symbol *symbol)
{
    if (symbol && symbol->constant_origin) return symbol->constant_origin;
    if (symbol && symbol->declaration && symbol->declaration->kind == AST_BINDING) {
        AstNode *source = symbol->declaration->as.binding.value;
        if (!binding_needs_view(source)) return source->symbol;
    }
    return NULL;
}

Symbol *cgen_storage_symbol(Symbol *symbol)
{
    Symbol *slow = symbol, *fast = symbol;
    for (;;) {
        Symbol *next = bound_symbol(symbol);
        if (!next) return symbol;
        symbol = next;
        slow = bound_symbol(slow);
        fast = bound_symbol(bound_symbol(fast));
        if (slow && slow == fast) return NULL;
    }
}

static bool module_binding(Symbol *symbol)
{
    return symbol && symbol->scope && symbol->scope->kind == SCOPE_MODULE &&
        symbol->declaration && symbol->declaration->kind == AST_BINDING;
}

ScalarBindingBounds *cgen_scalar_binding_bounds(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    for (ScalarBindingBounds *b = g->binding_bounds; b; b = b->next)
        if (b->alias == symbol) return b;
    return NULL;
}

Variable *cgen_variable(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    ScalarBindingBounds *bounds = cgen_scalar_binding_bounds(g, symbol);
    if (bounds) return bounds->slot;
    for (Binding *b = g->bindings; b; b = b->next)
        if (b->symbol == symbol) return b->target;
    if (module_binding(symbol))
        for (Variable *v = g->variables; v; v = v->next)
            if (v->symbol == symbol) return v;
    symbol = cgen_storage_symbol(symbol);
    if (!symbol) return NULL;
    for (Variable *v = g->variables; v; v = v->next)
        if (v->symbol == symbol) return v;
    return NULL;
}

CallBinding *cgen_call_binding_exact(Generator *g, Symbol *symbol)
{
    symbol = cgen_storage_symbol(symbol);
    for (CallBinding *binding = g->call_bindings; binding; binding = binding->next)
        if (binding->symbol == symbol) return binding;
    return NULL;
}

CallBinding *cgen_call_binding(Generator *g, Symbol *symbol)
{
    CallBinding *exact = cgen_call_binding_exact(g, symbol);
    if (exact) return exact;
    Symbol *formal = symbol ? symbol->type_formal : NULL;
    /* Projection can copy a bound parameter into another application. */
    if (formal)
        for (CallBinding *binding = g->call_bindings; binding; binding = binding->next)
            if (binding->symbol == formal) return binding;
    return NULL;
}

AggregateStorage *cgen_aggregate_storage(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    CallBinding *binding = cgen_call_binding(g, symbol);
    if (binding && binding->array) return binding->array;
    return cgen_declared_aggregate(g, symbol);
}

AggregateStorage *cgen_declared_aggregate(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    if (module_binding(symbol))
        for (AggregateStorage *a = g->aggregates; a; a = a->next)
            if (a->symbol == symbol) return a;
    symbol = cgen_storage_symbol(symbol);
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->symbol == symbol) return a;
    return NULL;
}

Capture *cgen_array_capture(Generator *g, AggregateStorage *a)
{
    if (!g->current || a->global || a->owner == g->current) return NULL;
    for (Capture *c = g->current->captures; c; c = c->next)
        if (c->symbol == a->symbol) return c;
    return NULL;
}

bool cgen_aggregate_accessible(Generator *g, AggregateStorage *a)
{
    return a && (a->global || a->owner == g->current || cgen_array_capture(g, a));
}

static bool aggregate_readonly(Generator *g, AggregateStorage *a)
{
    Capture *c = cgen_array_capture(g, a);
    return a->literal || a->readonly || (c && !c->writable);
}

/* Derived views keep their payload owner's provenance, independently of the
 * routine in which the view's local C variables happen to be declared. */
void cgen_aggregate_memory_owner(Generator *g, AggregateStorage *value)
{
    AggregateStorage *root = cgen_aggregate_root(value);
    Capture *capture = cgen_array_capture(g, value);
    Capture *root_capture = cgen_array_capture(g, root);
    if (capture) fprintf(g->out, "euc_owner_%zu", capture->place.storage.aggregate->id);
    else if (value->runtime_value) fprintf(g->out, "euc_field_%zu.owner", value->runtime_value);
    else if (value->memory_owner) fprintf(g->out, "euc_owner_%zu", value->memory_owner);
    else if (root_capture) fprintf(g->out, "euc_owner_%zu", root_capture->place.storage.aggregate->id);
    else if (root->memory_owner) fprintf(g->out, "euc_owner_%zu", root->memory_owner);
    else if (root->runtime_value) fprintf(g->out, "euc_field_%zu.owner", root->runtime_value);
    else if (root->memory_scope && root->owner == g->current)
        fprintf(g->out, "&euc_memory_%zu", root->memory_scope);
    else if (root->value_owner && cgen_module_place(g, root->value_owner).module->memory) {
        fputc('&', g->out); cgen_module_pointer(g, root->value_owner); fputs("->memory", g->out);
    } else if (root->module && root->module->memory && g->current && g->current->module == root->module)
        fprintf(g->out, "&euc_self_%zu->memory", root->module->id);
    else fputs("NULL", g->out);
}

/* Origin identifies a language collection, independently of native addresses.
 * Selectors have already been evaluated when their ValuePlace is prepared. */
void cgen_reference_origin(Generator *g, ValuePlace place)
{
    if (place.kind == VALUE_AGGREGATE) {
        AggregateStorage *value = place.storage.aggregate;
        AggregateStorage *root = cgen_aggregate_root(value);
        ModuleInstance *owner = value->value_owner ? value->value_owner : root->value_owner;
        if (owner && !value->runtime_value && !root->binding) {
            cgen_module_pointer(g, owner); fputs("->reference_origin", g->out);
            return;
        }
        fputs("euc_reference_origin(", g->out);
        cgen_aggregate_memory_owner(g, place.storage.aggregate);
        fputc(')', g->out);
        return;
    }
    Variable *v = place.storage.scalar;
    if (v->runtime_value) {
        fprintf(g->out, "euc_reference_origin(euc_field_%zu.owner)", v->runtime_value);
    } else if (v->module && v->reference && !v->alias_id) cgen_module_field(g, v, "euc_origin");
    else if (!v->global && v->owner != g->current && v->symbol)
        fprintf(g->out, "euc_origin_%zu", v->id);
    else if (v->reference_origin) fprintf(g->out, "euc_origin_%zu", v->reference_origin);
    else if (v->module && (!v->reference || v->alias_id)) {
        if (v->receiver) cgen_module_pointer(g, v->receiver);
        else fprintf(g->out, "euc_self_%zu", v->module->id);
        fputs("->reference_origin", g->out);
    } else if (v->array) cgen_reference_origin(g, cgen_aggregate_place(g, v->array));
    else fputs("(EucReferenceOrigin){0}", g->out);
}

ValuePlace cgen_native_place(Generator *g, Variable *v)
{
    bool readonly = v->readonly;
    if (!v->global && v->owner != g->current && g->current)
        for (Capture *c = g->current->captures; c; c = c->next)
            if (c->symbol == v->symbol) readonly |= !c->writable;
    return (ValuePlace){.kind = VALUE_NATIVE, .type = {.semantic = v->type, .is_unsigned = v->is_unsigned},
        .storage.scalar = v, .owner = v->owner, .readonly = readonly, .global = v->global,
        .initialized = v->external_storage || (v->initialized && (v->global ? !g->current : v->owner == g->current)),
        .has_flags = v->reference || v->track_initialization || (!v->global && v->owner != g->current)};
}

/* A record uses the same contiguous element storage as an array of one.
 * Only this boundary interprets the absent array index as a record place. */
bool cgen_aggregate_is_record(const AggregateStorage *value)
{
    return value && value->layout.index.kind == TYPE_UNKNOWN &&
        value->layout.element.kind == TYPE_RECORD;
}

/* Semantic type metadata and physical payload metadata have distinct roles.
 * A payload override is used for storage operations, never type inference. */
size_t cgen_aggregate_payload_type(const AggregateStorage *value)
{
    return value->payload_type ? value->payload_type : value->record_type;
}

ValuePlace cgen_aggregate_place(Generator *g, AggregateStorage *a)
{
    bool record = cgen_aggregate_is_record(a);
    ValuePlace place = {.kind = VALUE_AGGREGATE,
        .type = {.semantic = record ? cgen_array_element_type(g, &a->layout) : (ExpressionType){.kind = TYPE_ARRAY},
            .array = &a->layout, .parameters = a->types, .is_unsigned = a->layout.is_unsigned},
        .storage.aggregate = a, .owner = a->owner,
        .readonly = aggregate_readonly(g, a), .global = a->global,
        .initialized = a->external_storage || a->literal || a->value_parameter, .has_flags = !a->value_parameter};
    if (record)
        for (RecordLayout *r = g->records; r; r = r->next)
            if (r->definition->syntax == cgen_array_element_type(g, &a->layout).identity) {
                place.type.definition = r->definition; place.type.record = r; break;
            }
    return place;
}

ScalarTypeEquality cgen_value_native_type_equality(Generator *g, ValueTypeInstance a, ValueTypeInstance b)
{
    if (a.semantic.kind == TYPE_COLLECTION && b.semantic.kind == TYPE_COLLECTION)
        return semantic_collection_type_equality(g->context, a.semantic, b.semantic);
    if (a.semantic.kind == TYPE_POINTER || b.semantic.kind == TYPE_POINTER)
        return semantic_pointer_type_equality(g->context, a.semantic, b.semantic);
    if (a.semantic.kind == TYPE_SET && b.semantic.kind == TYPE_SET) {
        if ((a.semantic.identity->flags ^ b.semantic.identity->flags) & AST_FLAG_PACKED) return SCALAR_TYPES_DIFFERENT;
        return semantic_scalar_type_equality(g->context,
            semantic_expression_type(g->context, a.semantic.identity->as.type_form.element),
            semantic_expression_type(g->context, b.semantic.identity->as.type_form.element));
    }
    return semantic_scalar_type_equality(g->context, a.semantic, b.semantic);
}

void cgen_aggregate_reference(Generator *g, AggregateStorage *a)
{
    cgen_value_reference(g, cgen_aggregate_place(g, a));
}

size_t cgen_value_write_hook(Generator *g, ValuePlace place)
{
    if (!g->write_hooks) return 0;
    if (place.kind == VALUE_AGGREGATE) {
        AggregateStorage *a = place.storage.aggregate;
        Capture *capture = cgen_array_capture(g, a);
        return capture && capture->writable ? a->id : a->write_hook;
    }
    Variable *v = place.storage.scalar;
    if (!v->global && v->owner != g->current && g->current)
        for (Capture *c = g->current->captures; c; c = c->next)
            if (c->symbol == v->symbol && c->writable) return v->id;
    return v->write_hook;
}

void cgen_write_hook_value(Generator *g, ValuePlace place)
{
    size_t hook = cgen_value_write_hook(g, place);
    if (hook) fprintf(g->out, "euc_hook_%zu", hook);
    else fputs("(EucInvariant){0}", g->out);
}

void cgen_check_written_value(Generator *g, ValuePlace place, SourceSpan site)
{
    size_t hook = cgen_value_write_hook(g, place);
    if (!hook || g->failed) return;
    ModuleNamespace *own = cgen_module_for_scope(g, g->current ? g->current->symbol->scope : g->entry_module->scope);
    if (own && own->invariant.routine) {
        fprintf(g->out, "euc_invariant_check_except(euc_hook_%zu, (EucInvariant){euc_w_%zu, ",
            hook, own->write_check);
        if (g->current && g->current->module == own) fprintf(g->out, "(void *)euc_self_%zu", own->id);
        else if (own->type == g->entry_module) fprintf(g->out, "(void *)euc_self_%zu", own->id);
        else fputs("NULL", g->out);
        fputs("}, ", g->out);
    } else fprintf(g->out, "euc_invariant_check(euc_hook_%zu, ", hook);
    cgen_location(g, site); fputs(");\n", g->out);
}

void cgen_variable_value(Generator *g, Variable *v)
{
    if (v->module) {
        if (v->reference) fputs("(*", g->out);
        cgen_module_field(g, v, "euc_v");
        if (v->reference) fputc(')', g->out);
    }
    else if (!v->global && v->owner != g->current) fprintf(g->out, "(*euc_c_%zu)", v->id);
    else if (v->shared) fprintf(g->out, "euc_binding_%zu->value", v->id);
    else fprintf(g->out, "%seuc_v_%zu%s", v->reference ? "(*" : "", v->id, v->reference ? ")" : "");
}

void cgen_initialized_value(Generator *g, Variable *v)
{
    if (v->runtime_value) {
        fprintf(g->out, "(euc_field_%zu.flags ? *euc_field_%zu.flags : euc_field_%zu.initialized)",
            v->runtime_value, v->runtime_value, v->runtime_value);
        return;
    }
    if (v->module) {
        if (v->reference) {
            fputc('(', g->out); cgen_module_field(g, v, "euc_i");
            fputs(" == NULL || *", g->out); cgen_module_field(g, v, "euc_i"); fputc(')', g->out);
        } else cgen_module_field(g, v, "euc_i");
    }
    else if (!v->global && v->owner != g->current)
        fprintf(g->out, "(euc_ci_%zu == NULL || *euc_ci_%zu)", v->id, v->id);
    else if (v->reference) fprintf(g->out, "(euc_i_%zu == NULL || *euc_i_%zu)", v->id, v->id);
    else if (v->track_initialization) fprintf(g->out, "euc_i_%zu", v->id);
    else fputs("false", g->out);
}

void cgen_set_initialized(Generator *g, Variable *v)
{
    if (v->runtime_value) {
        fprintf(g->out, "if (euc_field_%zu.flags) *euc_field_%zu.flags = true;\n", v->runtime_value, v->runtime_value); return;
    }
    if (v->module) {
        if (v->reference) {
            fputs("if (", g->out); cgen_module_field(g, v, "euc_i"); fputs(") *", g->out);
        }
        cgen_module_field(g, v, "euc_i"); fputs(" = true;\n", g->out);
    }
    else if (!v->global && v->owner != g->current)
        fprintf(g->out, "if (euc_ci_%zu) *euc_ci_%zu = true;\n", v->id, v->id);
    else if (v->reference) fprintf(g->out, "if (euc_i_%zu) *euc_i_%zu = true;\n", v->id, v->id);
    else if (v->track_initialization) fprintf(g->out, "euc_i_%zu = true;\n", v->id);
}

static void initialization_address(Generator *g, Variable *v)
{
    if (v->runtime_value) { fprintf(g->out, "euc_field_%zu.flags", v->runtime_value); return; }
    if (v->module) { if (!v->reference) fputc('&', g->out); cgen_module_field(g, v, "euc_i"); }
    else if (!v->global && v->owner != g->current) fprintf(g->out, "euc_ci_%zu", v->id);
    else if (v->reference) fprintf(g->out, "euc_i_%zu", v->id);
    else if (v->initialized && (!v->global || !g->current)) fputs("NULL", g->out);
    else if (v->track_initialization) fprintf(g->out, "&euc_i_%zu", v->id);
    else fputs("NULL", g->out);
}

void cgen_value_reference(Generator *g, ValuePlace place)
{
    if (place.kind == VALUE_AGGREGATE) {
        AggregateStorage *a = place.storage.aggregate;
        fprintf(g->out, "euc_a_%zu", a->id);
        if (place.has_flags) fprintf(g->out, ", euc_ai_%zu", a->id);
        return;
    }
    Variable *v = place.storage.scalar;
    cgen_variable_address(g, v); fputs(", ", g->out); initialization_address(g, v);
}

void cgen_reference_value(Generator *g, Variable *v)
{
    cgen_value_reference(g, cgen_native_place(g, v));
}

void cgen_variable_flags_address(Generator *g, Variable *v)
{
    initialization_address(g, v);
}

void cgen_variable_address(Generator *g, Variable *v)
{
    if (v->shared && !v->module && (v->global || v->owner == g->current)) {
        fprintf(g->out, "&euc_binding_%zu->value", v->id); return;
    }
    if (v->runtime_value) {
        fprintf(g->out, "(%s%s *)euc_field_%zu.data", v->readonly ? "const " : "",
            cgen_native_ctype(g, v->type, v->is_unsigned), v->runtime_value); return;
    }
    if (v->module) { if (!v->reference) fputc('&', g->out); cgen_module_field(g, v, "euc_v"); }
    else if (!v->global && v->owner != g->current) fprintf(g->out, "euc_c_%zu", v->id);
    else fprintf(g->out, "%seuc_v_%zu", v->reference ? "" : "&", v->id);
}

void cgen_record_native_read_begin(Generator *g, ExpressionType type, bool is_unsigned)
{
    if (type.kind == TYPE_REAL) fputs("euc_real_from_bits(", g->out);
    if (type.kind == TYPE_POINTER) fputs("euc_record_pointer_value_checked", g->out);
    else if (type.kind == TYPE_SET) {
        SetLayout *set = cgen_set_layout(g, type);
        if (set) { set->reader = true; fprintf(g->out, "%s_read", set->native_name); }
    }
    else fputs(cgen_wide(type) ? (is_unsigned ? "euc_record_unsigned_value_checked" : "euc_record_signed_value_checked") :
        "euc_record_scalar_read_checked", g->out);
    fputc('(', g->out);
}

void cgen_record_native_temporary_begin(Generator *g, ExpressionType type, bool is_unsigned, size_t id)
{
    fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, type, is_unsigned), id);
    cgen_record_native_read_begin(g, type, is_unsigned);
}

void cgen_record_native_read_end(Generator *g, ExpressionType type, AstNode *site)
{
    fputs(", ", g->out);
    cgen_value_read_location(g, site, site->span);
    fputc(')', g->out);
    if (!cgen_wide(type) && type.kind != TYPE_SET && type.kind != TYPE_POINTER) fputs(".magnitude", g->out);
    if (type.kind == TYPE_REAL) fputc(')', g->out);
}

static size_t value_read_native(Generator *g, ValuePlace place, AstNode *n, size_t id)
{
    Variable *v = place.storage.scalar;
    ExpressionType t = place.type.semantic;
    g->last_unsigned = place.type.is_unsigned;
    if (v->runtime_value) {
        cgen_record_native_temporary_begin(g, t, v->is_unsigned, id);
        fprintf(g->out, "euc_field_%zu", v->runtime_value);
        cgen_record_native_read_end(g, t, n); fputs(";\n", g->out);
        return id;
    }
    if (place.initialized || !cgen_value_read_checks_enabled(g, n)) {
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t, v->is_unsigned), id);
        cgen_variable_value(g, v);
        fputs(";\n", g->out);
        return id;
    }
    if (v->field || t.kind == TYPE_SET || t.kind == TYPE_POINTER) {
        cgen_value_ready(g, place, n, VALUE_READ);
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t, v->is_unsigned), id);
        cgen_variable_value(g, v);
        fputs(";\n", g->out);
        return id;
    }
    fprintf(g->out, "const %s euc_t_%zu = euc_read_%s(",
            cgen_native_ctype(g, t, v->is_unsigned), id,
            cgen_wide(t) ? (v->is_unsigned ? "unsigned" : "signed") : t.kind == TYPE_STORAGE_UNIT ? "unsigned" :
            t.kind == TYPE_REAL ? "real" : t.kind == TYPE_CHAR ? "char" : "boolean");
    cgen_variable_value(g, v);
    fputs(", ", g->out);
    cgen_initialized_value(g, v);
    fputs(", ", g->out);
    cgen_location(g, n->span);
    fputs(");\n", g->out);
    return id;
}

size_t cgen_read_storage(Generator *g, Variable *v, AstNode *n, ExpressionType t, size_t id)
{
    ValuePlace place = cgen_native_place(g, v);
    place.type.semantic = t;
    size_t result = value_read_native(g, place, n, id);
    cgen_check_storage_read(g, v, result, n);
    /* Native initializer helpers copy already checked snapshots. Their scalar
     * dependency interface does not include the original collection scope. */
    bool saved_collection = !g->initializer_context && cgen_pointer_context_type(g, t);
    size_t array_type = t.kind == TYPE_POINTER ? cgen_pointer_array_type(g, v) : 0;
    size_t identity = t.kind == TYPE_POINTER && (v->runtime_value || v->receiver || saved_collection || array_type) ? result : 0;
    bool check_pointer = t.kind == TYPE_POINTER && cgen_value_read_checks_enabled(g, n) && !g->initializer_context && !v->argument_snapshot;
    Variable *collection = identity || check_pointer ? cgen_pointer_collection_storage(g, v, t, n) : NULL;
    if (g->failed) return 0;
    if (identity) {
        if (saved_collection) {
            fprintf(g->out, "const EucCollection *euc_pointer_collection_%zu = ", result);
            if (v->runtime_value) fprintf(g->out, "euc_field_%zu.type->pointer_collection", v->runtime_value);
            else if (array_type)
                fprintf(g->out, "euc_type_%zu->pointer_collection", array_type);
            else cgen_collection_address(g, collection);
            fprintf(g->out, ";\n(void)euc_pointer_collection_%zu;\n", result);
        }
        fprintf(g->out, "const uint64_t euc_pointer_type_%zu = ", identity);
        cgen_pointer_type_identity(g, v, collection);
        fprintf(g->out, ";\n(void)euc_pointer_type_%zu;\n", identity);
    }
    /* Immutable prototype snapshots were checked when their binding was frozen. */
    if (check_pointer) {
        fputs("euc_collection_require_identity(", g->out);
        if (identity) fprintf(g->out, "euc_pointer_type_%zu", identity);
        else cgen_pointer_type_identity(g, v, collection);
        fprintf(g->out, ", euc_t_%zu, ", result); cgen_location(g, n->span); fputs(");\n", g->out);
    }
    g->last_read = (ScalarResult){.value = result, .pointer_identity = identity,
        .pointer_collection = saved_collection ? result : 0, .source = v};
    return result;
}

static void record_literal_array_walk(Generator *g, ArrayLayout *array, AstNode *value,
                                      unsigned grouping, size_t type)
{
    AstNode *source = array_literal_source(value);
    if (source != value) { record_literal_array_walk(g, array, source, 0, type); return; }
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *items = components.items;
    unsigned child_grouping = components.child_grouping;
    for (AstNode *item = items; item && !g->failed; item = cgen_literal_next(&components, item)) {
        if (array->child) record_literal_array_walk(g, array->child, item, child_grouping, type);
        else record_literal_walk(g, cgen_record_layout(g, cgen_array_element_type(g, array), item), item, child_grouping, type);
    }
}

static void record_literal_failure(Generator *g, RecordField *field, AstNode *item)
{
    fputs(") euc_record_literal_fail(", g->out); cgen_location(g, item->span); fputs(", ", g->out);
    cgen_quoted(g->out, field->component->name->symbol->name); fputs(", ", g->out);
    cgen_location(g, field->component->name->span); fputs(");\n", g->out);
}

static void record_literal_walk(Generator *g, RecordLayout *record, AstNode *value,
                                unsigned grouping, size_t type)
{
    value = cgen_record_literal_initializer(g, record, value, &grouping);
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *item = components.items;
    unsigned child_grouping = components.child_grouping;
    size_t index = 0;
    for (RecordField *field = record->fields; field && item && !g->failed;
         field = field->next, index++, item = cgen_literal_next(&components, item)) {
        bool nested = field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD &&
            cgen_record_layout(g, cgen_array_element_type(g, field->array), item)->runtime_constants;
        if (!field->runtime_constant && !nested) continue;
        if (field->runtime_constant && !field->array) {
            /* The field's scalar representation is already known. Read that
             * representation directly instead of redispatching on metadata. */
            size_t scalar = ++g->serial;
            fprintf(g->out, "%s euc_literal_scalar_%zu;\n"
                "memcpy(&euc_literal_scalar_%zu, euc_literal_%zu->fields[%zu].constant, "
                "sizeof euc_literal_scalar_%zu);\n",
                cgen_native_ctype(g, field->component->type, field->is_unsigned),
                scalar, scalar, type, index, scalar);
            if (field->component->type.kind == TYPE_SET) {
                SetLayout *set = cgen_set_layout(g, field->component->type);
                if (!set) return;
                fprintf(g->out, "if (EUC_CHECKS) if (!euc_set_equal(euc_literal_scalar_%zu.words, (", scalar);
                cgen_literal(g, constant_evaluate(item, &g->context->diagnostics));
                fprintf(g->out, ").words, (size_t)%zu)", set->domain.bits);
                record_literal_failure(g, field, item); continue;
            }
            fputs("if (EUC_CHECKS) if (euc_record_ordinal_compare((EucRecordOrdinal){", g->out);
            if (cgen_wide(field->component->type) && !field->is_unsigned)
                fprintf(g->out, "euc_literal_scalar_%zu < 0 ? UINT64_C(0) - "
                    "(uint64_t)euc_literal_scalar_%zu : (uint64_t)euc_literal_scalar_%zu, "
                    "euc_literal_scalar_%zu < 0", scalar, scalar, scalar, scalar);
            else fprintf(g->out, "(uint64_t)euc_literal_scalar_%zu, false", scalar);
            fputs("}, ", g->out);
            cgen_record_ordinal(g, constant_evaluate(item, &g->context->diagnostics));
            fputs(") != 0", g->out); record_literal_failure(g, field, item);
            continue;
        }
        size_t child = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_literal_%zu = euc_literal_%zu->fields[%zu].type;\n", child, type, index);
        if (field->runtime_constant) {
            RecordField candidate = *field;
            AggregateStorage *snapshot = cgen_aggregate_storage(g, field->component->name->symbol);
            if (snapshot) candidate.array = &snapshot->layout;
            candidate.initializer = item; candidate.initial_data = NULL;
            if (!cgen_record_aggregate_initializer_mode(g, &candidate, child_grouping, false)) break;
            size_t data = ++g->serial;
            fprintf(g->out, "static const %s euc_literal_data_%zu[] = ",
                cgen_native_ctype(g, cgen_array_element_type(g, field->array), field->array->is_unsigned), data);
            if (field->component->type.kind == TYPE_RECORD) fputc('{', g->out);
            fputs(candidate.initial_data, g->out);
            if (field->component->type.kind == TYPE_RECORD) fputc('}', g->out);
            free(candidate.initial_data);
            fprintf(g->out, ";\nif (EUC_CHECKS) if (!euc_record_payload_equal((EucRecordValue){.type = euc_literal_%zu, "
                ".data = (void *)euc_literal_%zu->fields[%zu].constant, .initialized = true}, "
                "(EucRecordValue){.type = euc_literal_%zu, .data = (void *)euc_literal_data_%zu, .initialized = true}, ",
                child, type, index, child, data);
            cgen_location(g, item->span); fputc(')', g->out); record_literal_failure(g, field, item);
        }
        if (nested) {
            if (field->component->type.kind == TYPE_ARRAY) {
                size_t leaf = ++g->serial;
                fprintf(g->out, "const EucRecordType *euc_literal_%zu = euc_literal_%zu", leaf, child);
                for (ArrayLayout *a = field->array; a; a = a->child) fputs("->element", g->out);
                fprintf(g->out, ";\n(void)euc_literal_%zu;\n", leaf);
                record_literal_array_walk(g, field->array, item, child_grouping, leaf);
            } else record_literal_walk(g, cgen_record_layout(g, field->component->type, item), item, child_grouping, child);
        }
    }
}

static void record_literal_checks(Generator *g, ExpressionType type, ArrayLayout *array, AstNode *value)
{
    if (!cgen_checks_enabled(g, value)) return;
    if (type.kind == TYPE_ARRAY && array && !array->dynamic && !array->count) return;
    RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, value) :
        array && cgen_array_element_type(g, array).kind == TYPE_RECORD ? cgen_record_layout(g, cgen_array_element_type(g, array), value) : NULL;
    if (!record || !record->runtime_constants) return;
    g->uses_record_runtime = true;
    RecordEmission emission = cgen_record_emission_begin(g, false);
    size_t descriptor = cgen_record_type_emission(g, record, &emission.types), id = ++g->serial;
    fprintf(g->out, "const EucRecordType *euc_literal_%zu = &euc_rt_%zu;\n(void)euc_literal_%zu;\n", id, descriptor, id);
    if (type.kind == TYPE_RECORD) record_literal_walk(g, record, value, 0, id);
    else record_literal_array_walk(g, array, value, 0, id);
    cgen_record_emission_end(g, &emission);
}

AggregateStorage cgen_record_typed_view(Generator *g, AggregateStorage *value, AstNode *site)
{
    AggregateStorage view = *value;
    if (view.record_type) return view;
    g->uses_record_runtime = true;
    CallBinding *bindings = g->call_bindings;
    if (value->owner == g->current) cgen_bind_type_values(g, value->types);
    DefinitionContext definition = g->definition;
    ModuleInstance *allocation = g->allocation_environment;
    if (value->value_owner) g->definition = (DefinitionContext){value->value_owner, value->value_owner};
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &value->layout));
    if (module) g->allocation_environment = cgen_module_stored_type_source(g, value, site);
    RecordEmission emission = cgen_record_emission_begin(g, value->types != NULL);
    AstNode pointer_site = {.kind = AST_NAME, .symbol = value->symbol,
        .scope = value->symbol ? value->symbol->scope : site->scope, .span = site->span};
    if (cgen_array_element_type(g, &value->layout).kind == TYPE_POINTER && value->symbol && !value->field)
        site = &pointer_site;
    ArrayLayout *leaf = &value->layout;
    while (leaf->child) leaf = leaf->child;
    if (module) site = leaf->element_syntax;
    size_t type = cgen_array_element_type(g, &value->layout).kind == TYPE_RECORD ?
        cgen_record_type_emission(g, cgen_record_layout(g, cgen_array_element_type(g, &value->layout), site), &emission.types) :
        cgen_record_component_type(g, cgen_array_element_type(g, &value->layout), value->layout.is_unsigned, NULL, site, &emission.types, 0);
    cgen_scalar_domain_parameters(g, type, leaf->element_syntax, &emission.types);
    view.record_type = ++g->serial;
    fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu; (void)euc_type_%zu;\n", view.record_type, type, view.record_type);
    cgen_record_emission_end(g, &emission);
    g->allocation_environment = allocation;
    g->definition = definition;
    cgen_restore_call_bindings(g, bindings);
    return view;
}

AggregateStorage cgen_aggregate_runtime_view(Generator *g, AggregateStorage *value, AstNode *site)
{
    if (value->runtime_value) {
        AggregateStorage view = *value;
        view.record_type = ++g->serial; view.payload_type = 0;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type;\n",
            view.record_type, value->runtime_value);
        return view;
    }
    AggregateStorage view = cgen_record_typed_view(g, value, site);
    if (value->layout.index.kind == TYPE_UNKNOWN) return view;
    RecordEmission emission = cgen_record_emission_begin(g, g->emit_type_environment);
    size_t type = cgen_record_component_type(g, (ExpressionType){.kind = TYPE_ARRAY}, false,
        &value->layout, site, &emission.types, cgen_aggregate_payload_type(&view));
    cgen_type_argument_environment(g, value->types, type, site, &emission.types);
    view.record_type = ++g->serial;
    view.payload_type = 0;
    fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu; (void)euc_type_%zu;\n", view.record_type, type, view.record_type);
    cgen_record_emission_end(g, &emission);
    return view;
}

void cgen_aggregate_lifecycle(Generator *g, AggregateStorage *view,
    AggregateLifecycleOperation operation, SourceSpan site)
{
    g->uses_collection_runtime = g->uses_record_runtime = true;
    if (cgen_module_array_tracks_pointers(g, view)) {
        if (operation == AGGREGATE_FINALIZE) { cgen_module_array_finalize(g, view, site); return; }
        size_t transfer = 0;
        cgen_begin_reference_transfer(g, &transfer);
        cgen_module_array_references(g, view, transfer,
            operation == AGGREGATE_RETAIN, site, 0);
        fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
        cgen_location(g, site); fputs(");\n", g->out);
        return;
    }
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_owned_%zu = ", id); cgen_record_value_expression(g, view); fputs(";\n", g->out);
    if (view->readonly || view->literal) fprintf(g->out, "euc_owned_%zu.readonly = true;\n", id);
    const char *function = operation == AGGREGATE_RETAIN ? "euc_collection_value_retain_checked" :
        operation == AGGREGATE_RELEASE ? "euc_collection_value_release" : "euc_record_value_finalize";
    fprintf(g->out, "%s(euc_owned_%zu, ", function, id);
    if (operation == AGGREGATE_RETAIN) { cgen_reference_checking(g, NULL); fputs(", ", g->out); }
    cgen_location(g, site); fputs(");\n", g->out);
}

bool cgen_aggregate_has_contexts(Generator *g, AggregateStorage *value)
{
    if (!value) return false;
    for (TypeValue *input = value->types; input; input = input->next)
        if (cgen_type_value_has_binding(g, input)) return true;
    return value->record_type && cgen_contains_owned_values(g, cgen_array_element_type(g, &value->layout).identity, OWNED_CONTEXTS);
}

size_t cgen_retain_aggregate_context(Generator *g, AggregateStorage *value, AstNode *site)
{
    cgen_ensure_memory_scope(g);
    AggregateStorage view = cgen_aggregate_runtime_view(g, value, site);
    size_t id = ++g->serial;
    fprintf(g->out, "EucSharedBindingHold *euc_context_%zu = euc_record_context_hold(&euc_memory_%zu, euc_type_%zu, ",
        id, g->cleanup->id, view.record_type);
    /* Module definition contexts can retire through the owning memory
     * scope; ordinary lexical scopes also use the explicit hold below. */
    cgen_location(g, site->span); fprintf(g->out, "); (void)euc_context_%zu;\n", id);
    return id;
}

void cgen_release_context(Generator *g, size_t hold, size_t transfer, SourceSpan site)
{
    if (!hold) return;
    bool local = !transfer;
    if (local) cgen_begin_reference_transfer(g, &transfer);
    fprintf(g->out, "euc_shared_binding_transfer(euc_context_%zu, &euc_transfer_%zu, false, ", hold, transfer);
    cgen_location(g, site); fputs(");\n", g->out);
    if (local) {
        fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
        cgen_location(g, site); fputs(");\n", g->out);
    }
}

void cgen_release_aggregate_owner(Generator *g, AggregateStorage *value, size_t context, SourceSpan site)
{
    /* Native module arrays already have an ordered scope finalizer. Their
     * expression token owns references only, not the administrative frames. */
    if (!cgen_module_array_tracks_pointers(g, value))
        cgen_aggregate_lifecycle(g, value, AGGREGATE_FINALIZE, site);
    if (!context) { cgen_aggregate_lifecycle(g, value, AGGREGATE_RELEASE, site); return; }
    size_t transfer = 0;
    cgen_begin_reference_transfer(g, &transfer);
    cgen_reference_value_change(g, transfer, value, false, site);
    cgen_release_context(g, context, transfer, site);
    fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
    cgen_location(g, site); fputs(");\n", g->out);
}

bool cgen_aggregate_has_native_components(Generator *g, AggregateStorage *value)
{
    ExpressionType type = cgen_array_element_type(g, &value->layout);
    RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, type.identity) : NULL;
    return record && record->native_components;
}

bool cgen_aggregate_needs_cleanup(Generator *g, AggregateStorage *value)
{
    return value->shared_binding || cgen_aggregate_tracks_pointers(g, value) || cgen_aggregate_has_contexts(g, value) ||
        cgen_aggregate_has_native_components(g, value);
}

ValueCleanup *cgen_register_aggregate_value(Generator *g, AggregateStorage *value, AstNode *site,
    bool retain, bool ephemeral)
{
    bool modules = cgen_module_array_tracks_pointers(g, value);
    /* Declared frames and parameter snapshots already use module cleanup.
     * Only expression results need a separate logical ownership token. */
    if (modules && !ephemeral) {
        if (!value->module && !value->shared_binding && cgen_aggregate_has_contexts(g, value)) {
            size_t hold = cgen_retain_aggregate_context(g, value, site);
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_CONTEXT_HOLD, 0, false);
            if (cleanup) cleanup->context_hold = hold;
        }
        return NULL;
    }
    if (!modules && !cgen_aggregate_needs_cleanup(g, value)) return NULL;
    AggregateStorage view = modules ? *value : cgen_aggregate_runtime_view(g, value, site);
    if (!ephemeral) view.context_hold = 0;
    if (!ephemeral && !value->module && !value->shared_binding && cgen_aggregate_has_contexts(g, value))
        view.context_hold = value->context_hold = cgen_retain_aggregate_context(g, value, site);
    if (retain) cgen_aggregate_lifecycle(g, &view, AGGREGATE_RETAIN, site->span);
    if (value->module) return NULL;
    AggregateStorage *owned = malloc(sizeof(*owned));
    if (!owned) { cgen_error(g, site, "out of memory while retaining an aggregate cleanup view"); return NULL; }
    *owned = view; owned->symbol = NULL; owned->next = NULL;
    ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_AGGREGATE,
        ephemeral ? value->id : 0, ephemeral);
    if (cleanup) { cleanup->aggregate = owned; cleanup->context_hold = view.context_hold; }
    else free(owned);
    return cleanup;
}

void cgen_adopt_aggregate_value(Generator *g, AggregateStorage *value, AstNode *site)
{
    (void)cgen_register_aggregate_value(g, value, site, true, false);
}

void cgen_reference_value_change(Generator *g, size_t transfer, AggregateStorage *value, bool add, SourceSpan site)
{
    if (cgen_module_array_tracks_pointers(g, value)) {
        cgen_module_array_references(g, value, transfer, add, site, 0);
        return;
    }
    fprintf(g->out, "euc_collection_value_references(&euc_transfer_%zu, ", transfer);
    cgen_record_value_expression(g, value);
    fprintf(g->out, ", %s, false, ", add ? "true" : "false"); cgen_location(g, site); fputs(");\n", g->out);
}

/* Transaction policy follows the lexical operation, including private native
 * copy callbacks. It never becomes part of a stored language value. */
void cgen_reference_checking(Generator *g, AstNode *site)
{
    if (g->copy_policy) { fputs(g->copy_policy, g->out); return; }
    AstNode routine = {.scope = g->current && g->current->symbol ? g->current->symbol->scope : NULL};
    if (!site) site = g->reference_site ? g->reference_site : &routine;
    fputs(cgen_checks_enabled(g, site) ? "true" : "false", g->out);
}

void cgen_reference_declaration(Generator *g, size_t transfer)
{
    fprintf(g->out, "EucReferenceTransfer euc_transfer_%zu = {.unchecked = !(", transfer);
    cgen_reference_checking(g, NULL); fputs(")};\n", g->out);
}

/* The caller emits its checks before ending this guard. Unchecked code has
 * no subsequent optional checks and keeps the direct commit path. */
size_t cgen_reference_commit_guarded(Generator *g, size_t transfer, SourceSpan site)
{
    if (!transfer || g->failed) return 0;
    g->uses_collection_runtime = true;
    size_t guard = g->checks ? ++g->serial : 0;
    if (guard) fprintf(g->out, "const bool euc_reference_guard_%zu = ", guard);
    fputs(guard ? "euc_collection_reference_commit_guarded(" : "euc_collection_reference_commit(", g->out);
    fprintf(g->out, "&euc_transfer_%zu, ", transfer);
    cgen_location(g, site); fputs(");\n", g->out);
    return guard;
}

void cgen_reference_guard_end(Generator *g, size_t guard, SourceSpan site)
{
    if (!guard || g->failed) return;
    fprintf(g->out, "euc_collection_reference_guard_end(euc_reference_guard_%zu, ", guard);
    cgen_location(g, site); fputs(");\n", g->out);
}

void cgen_consume_owned_temporary(Generator *g, ValueCleanup *entry, size_t transfer, SourceSpan site)
{
    switch (entry->kind) {
    case CLEANUP_MODULE:
        cgen_module_value_references(g, entry->module, transfer, false, site, 0);
        fprintf(g->out, "euc_result_owned_%zu = false;\n", entry->module->id);
        break;
    case CLEANUP_AGGREGATE:
        cgen_reference_value_change(g, transfer, entry->aggregate, false, site);
        break;
    case CLEANUP_POINTER_CONTEXT:
        fprintf(g->out, "euc_shared_binding_change(euc_binding_%zu, &euc_transfer_%zu, false);\n", entry->shared_binding, transfer);
        break;
    case CLEANUP_CONTEXT_HOLD:
        break; /* The common context transfer below retires the borrowed profile. */
    case CLEANUP_POINTER_TEMPORARY:
        fprintf(g->out, "euc_collection_reference_change(&euc_transfer_%zu, euc_t_%zu, false, ", transfer, entry->temporary);
        cgen_location(g, site); fputs(");\n", g->out);
        break;
    default:
        cgen_error(g, g->context->program, "temporary transfer requires a pointer, aggregate or module owner");
        return;
    }
    cgen_release_context(g, entry->context_hold, transfer, site);
    entry->consumed = true;
}

bool cgen_consume_value_temporaries(Generator *g, ValueCleanup *saved, size_t transfer, SourceSpan site)
{
    bool found = false;
    for (ValueCleanup *entry = g->value_cleanups; entry != saved; entry = entry->allocated_next)
        if (entry->ephemeral && !entry->consumed) {
            cgen_consume_owned_temporary(g, entry, transfer, site);
            found = true;
        }
    return found;
}

/* A projection borrows its containing result. Transfer that ownership before
 * dropping the container, with one net count check even at the reference limit. */
size_t cgen_secure_pointer_projection(Generator *g, size_t value,
    ValueCleanup *saved, AstNode *site)
{
    if (cgen_owned_temporary(g, value)) return value;
    bool move = false;
    for (ValueCleanup *entry = g->value_cleanups; entry != saved; entry = entry->allocated_next)
        move |= cgen_structured_temporary(entry) && entry->ephemeral && !entry->consumed;
    if (!move) return value;
    size_t copy = ++g->serial, transfer = ++g->serial;
    fprintf(g->out, "EucPointer euc_t_%zu = euc_t_%zu;\n", copy, value);
    cgen_reference_declaration(g, transfer);
    fprintf(g->out, "euc_collection_reference_change(&euc_transfer_%zu, euc_t_%zu, true, ", transfer, copy);
    cgen_location(g, site->span); fputs(");\n", g->out);
    (void)cgen_consume_value_temporaries(g, saved, transfer, site->span);
    fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
    cgen_location(g, site->span); fputs(");\n", g->out);
    (void)cgen_pointer_cleanup(g, NULL, copy, true);
    return copy;
}

void cgen_preserve_aggregate_binding(Generator *g, AggregateStorage *value, AstNode *site)
{
    ValueCleanup *owner = g->cleanup->values;
    while (owner && (!owner->aggregate || owner->aggregate->id != value->id)) owner = owner->next;
    if (!owner) { cgen_error(g, site, "C generation cannot locate aggregate binding ownership"); return; }
    AggregateStorage view = cgen_aggregate_runtime_view(g, value, site);
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_adopt(", value->id);
    cgen_record_value_expression(g, &view); fputs(", ", g->out);
    if (value->record_type) fprintf(g->out, "euc_type_%zu", value->record_type); else fputs("NULL", g->out);
    fputs(", ", g->out);
    if (value->payload_type) fprintf(g->out, "euc_type_%zu", value->payload_type); else fputs("NULL", g->out);
    fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
    owner->kind = CLEANUP_SHARED_BINDING;
    owner->shared_binding = value->id;
}

void cgen_adopt_aggregate_declarations(Generator *g, AstNode *declaration, ValueCleanup *saved)
{
    bool move = false;
    for (ValueCleanup *entry = g->value_cleanups; entry != saved; entry = entry->allocated_next)
        move |= entry->ephemeral && !entry->consumed;
    size_t transfer = move ? ++g->serial : 0;
    if (move) cgen_reference_declaration(g, transfer);
    for (AstNode *name = declaration->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *value = cgen_aggregate_storage(g, name->symbol);
        if (value && name->symbol->declaration->kind == AST_CONST_DECL && name->symbol->declaration->argument_scope) {
            value->argument_snapshot = true;
            value->shared_binding = value->id;
        }
        if (value && g->argument_projection_parent && name->symbol == g->argument_projection_symbol) {
            AggregateStorage view = cgen_aggregate_runtime_view(g, value, name);
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_project(", value->id);
            cgen_record_value_expression(g, &view);
            fprintf(g->out, ", euc_binding_%zu, ", g->argument_projection_parent);
            if (value->record_type) fprintf(g->out, "euc_type_%zu", value->record_type); else fputs("NULL", g->out);
            fputs(", ", g->out);
            if (value->payload_type) fprintf(g->out, "euc_type_%zu", value->payload_type); else fputs("NULL", g->out);
            fputs(", ", g->out); cgen_location(g, name->span); fputs(");\n", g->out);
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
            if (cleanup) cleanup->shared_binding = value->id;
            continue;
        }
        ModuleNamespace *module = value ? cgen_array_module_namespace(g, cgen_array_element_type(g, &value->layout)) : NULL;
        if (module && (value->shared_binding || cgen_contains_tracked_pointers(g, module->type))) {
            cgen_begin_reference_transfer(g, &transfer);
            cgen_module_array_references(g, value, transfer, true, name->span, 0);
            if (value->shared_binding) cgen_preserve_module_array_binding(g, value, name);
            else if (!value->module) cgen_register_module_array_cleanup(g, value, name, true);
            continue;
        }
        if (!value || !cgen_aggregate_needs_cleanup(g, value)) continue;
        if (!move) cgen_adopt_aggregate_value(g, value, name);
        else {
            AggregateStorage view = cgen_aggregate_runtime_view(g, value, name);
            cgen_reference_value_change(g, transfer, &view, true, name->span);
            (void)cgen_register_aggregate_value(g, value, name, false, false);
        }
        if (value->shared_binding) cgen_preserve_aggregate_binding(g, value, name);
    }
    if (transfer && move) (void)cgen_consume_value_temporaries(g, saved, transfer, declaration->span);
    size_t guard = cgen_reference_commit_guarded(g, transfer, declaration->span);
    if (!g->defer_module_checks)
        for (AstNode *name = declaration->as.declaration.names; name && !g->failed; name = name->next) {
            AggregateStorage *value = cgen_aggregate_storage(g, name->symbol);
            if (value && cgen_module_array_tracks_pointers(g, value))
                cgen_module_array_snapshot_finish(g, value, name, "after array constant copy");
            else if (move && value && cgen_aggregate_tracks_pointers(g, value)) {
                AggregateStorage view = cgen_aggregate_runtime_view(g, value, name);
                fputs("euc_record_value_check(", g->out); cgen_record_value_expression(g, &view);
                fputs(", ", g->out); cgen_location(g, name->span); fputs(");\n", g->out);
            }
        }
    cgen_reference_guard_end(g, guard, declaration->span);
}

size_t cgen_aggregate_leaf_type(Generator *g, AggregateStorage *view)
{
    size_t type = cgen_aggregate_payload_type(view);
    if (view->layout.index.kind == TYPE_UNKNOWN) return type;
    size_t leaf = ++g->serial;
    fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu", leaf, type);
    for (ArrayLayout *dimension = &view->layout; dimension; dimension = dimension->child) fputs("->element", g->out);
    fputs(";\n", g->out); return leaf;
}

/* Converted records retain parameters from their completed descriptor,
 * including tags inferred from the source representation. */
static void converter_record_arguments(Generator *g, AggregateStorage *value, ExpressionType type, AstNode *syntax, AstNode *site, TypeValue *prepared)
{
    value->types = cgen_array_type_values(g, syntax, g->current, false);
    RecordLayout *layout = cgen_record_layout(g, type, site);
    if (!layout) return;
    Symbol *tag = layout->definition->variant ? layout->definition->variant->as.variant.tag->symbol : NULL;
    Symbol *tag_formal = tag && tag->declaration && tag->declaration->kind == AST_CONST_DECL &&
        tag->declaration->as.declaration.names ? tag->declaration->as.declaration.names->symbol : NULL;
    for (TypeValue *t = value->types; t && !g->failed; t = t->next) {
        if (cgen_module_original_symbol(t->formal) == cgen_module_original_symbol(tag_formal)) {
            size_t tag_value = cgen_record_tag_value(g, value, t->type, t->is_unsigned, site);
            fprintf(g->out, "const %s euc_t_%zu = euc_t_%zu;\n", cgen_type_value_ctype(g, t), t->id, tag_value);
        } else {
            size_t index;
            if (!cgen_record_argument_position(layout, t->formal, &index)) {
                TypeValue *actual = prepared;
                while (actual && cgen_module_original_symbol(actual->formal) != cgen_module_original_symbol(t->formal))
                    actual = actual->next;
                if (!actual) { cgen_error(g, site, "converter result is missing a frozen record parameter"); break; }
                cgen_inherit_type_input(g, t, actual);
                continue;
            }
            fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
            cgen_record_argument_scalar(g, t, value->record_type, index);
            fputs(";\n", g->out);
        }
        fprintf(g->out, "(void)euc_t_%zu;\n", t->id);
    }
}

static size_t converter_aggregate_storage(Generator *g, AstNode *call, size_t value, bool value_unsigned, bool pointers)
{
    AstNode *declaration = call->as.apply.callee->symbol->declaration;
    ExpressionType source_type = cgen_converter_source_type(g, declaration);
    ExpressionType target_type = semantic_expression_type(g->context, declaration->as.converter.target_type);
    if (source_type.kind == TYPE_RECORD) {
        AstNode *shape = semantic_component_shape(g->context, declaration->as.converter.source_type);
        if (shape && shape->kind == AST_RECORD_TYPE) source_type.identity = shape;
    }
    if (target_type.kind == TYPE_RECORD) {
        AstNode *shape = semantic_component_shape(g->context, declaration->as.converter.target_type);
        if (shape && shape->kind == AST_RECORD_TYPE) target_type.identity = shape;
    }
    bool source_module = cgen_module_type_value(source_type);
    bool source_unsigned = source_module ? false : cgen_converter_unsigned(g, source_type, call);
    bool target_unsigned = cgen_converter_unsigned(g, target_type, call);
    bool source_aggregate = source_module || source_type.kind == TYPE_RECORD || source_type.kind == TYPE_ARRAY;
    bool target_aggregate = target_type.kind == TYPE_RECORD || target_type.kind == TYPE_ARRAY;
    bool source_native = cgen_machine_native_aggregate(g, source_type, call);
    bool target_native = cgen_machine_native_aggregate(g, target_type, call);
    bool native = source_native || target_native;
    AggregateStorage source = {0};
    if (source_aggregate) {
        AggregateStorage *actual = cgen_aggregate_by_id(g, value);
        if (!actual) { cgen_error(g, call, "converter argument requires an aggregate value"); return 0; }
        source = source_module ? *actual : cgen_aggregate_runtime_view(g, actual, call);
    }
    ModuleInstance *environment = cgen_call_environment(g, NULL, call->as.apply.callee);
    if (environment) g->definition = (DefinitionContext){environment, environment};
    if (!source_aggregate) {
        if (cgen_wide(source_type)) value = cgen_convert(g, value, value_unsigned, source_unsigned, call->as.apply.arguments);
        cgen_converter_range_check(g, source_type, value, source_unsigned, call->as.apply.arguments, true);
    }
    bool describe_source = native || pointers || g->checks || !source_aggregate ||
        cgen_converter_dynamic_layout(g, source_type, call) ||
        (source_aggregate && cgen_converter_dynamic_layout(g, cgen_array_element_type(g, &source.layout), call));
    ArrayLayout source_layout = {0}, target_layout = {0};
    if (source_type.kind == TYPE_ARRAY && describe_source) {
        if (!cgen_array_layout(g, source_type, call, &source_layout)) {
            return 0;
        }
        cgen_runtime_array_bounds(g, &source_layout, call);
    }
    RecordEmission emission = cgen_record_emission_begin(g, false);
    size_t required = source_module ? source.record_type : describe_source ? cgen_record_component_type(g, source_type, source_unsigned,
        source_type.kind == TYPE_ARRAY ? &source_layout : NULL, call, &emission.types, 0) : 0;
    TypeValue *arguments = target_aggregate ?
        cgen_aggregate_profile_values(g, declaration->as.converter.target_type) : NULL;
    if (target_type.kind == TYPE_RECORD) {
        /* Unresolved tags are handled by the record descriptor's inference
         * path, which also diagnoses missing contextual parameters. */
        TypeValue **next = &arguments;
        while (*next) {
            if ((*next)->argument->kind == AST_ACTUAL) *next = (*next)->next;
            else next = &(*next)->next;
        }
    }
    cgen_freeze_type_values(g, arguments, false);
    cgen_bind_type_values(g, arguments);
    if (target_type.kind == TYPE_ARRAY) {
        if (!cgen_array_layout(g, target_type, call, &target_layout)) {
            return 0;
        }
        cgen_runtime_array_bounds(g, &target_layout, call);
    }
    g->emit_type_environment = target_aggregate;
    size_t target = cgen_record_component_type(g, target_type, target_unsigned, target_type.kind == TYPE_ARRAY ? &target_layout : NULL, call, &emission.types, 0);
    if (target_aggregate && arguments)
        cgen_aggregate_type_profile(g, declaration->as.converter.target_type, arguments, target, call, &emission.types);
    if (target_type.kind == TYPE_ARRAY)
        cgen_type_argument_environment(g, arguments, target, call, &emission.types);
    if (source_aggregate && !source_module && !source_native && cgen_checks_enabled(g, call)) {
        fprintf(g->out, "euc_record_require_assignable(&euc_rt_%zu, euc_type_%zu, ", required, cgen_aggregate_payload_type(&source));
        cgen_location(g, call->span); fputs(");\n", g->out);
    }
    size_t result = ++g->serial;
    AggregateStorage *converted = NULL;
    if (target_aggregate) {
        converted = calloc(1, sizeof(*converted));
        if (!converted) {
            cgen_error(g, call, "out of memory while preparing a converter result");
            cgen_record_emission_end(g, &emission);
            return 0;
        }
        *converted = (AggregateStorage){.layout = target_type.kind == TYPE_ARRAY ? target_layout : cgen_record_storage_layout(g, target_type, call), .id = result,
            .record_type = result, .readonly = true, .reference = true, .view = true,
            .value_parameter = true, .owner = g->current, .next = g->aggregates};
        converted->types = arguments;
        g->aggregates = converted;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n", result, target);
        size_t size;
        /* Bounded fixed layouts need no heap allocation. */
        enum { CONVERTER_STACK_LIMIT = 4096 };
        size_t alignment = cgen_converter_alignment(g, target_type, call);
        if (target_native) {
            cgen_ensure_memory_scope(g);
            converted->memory_scope = g->cleanup->id;
            fprintf(g->out, "EucRecordValue euc_converted_%zu = euc_record_external_allocate(&euc_memory_%zu, euc_type_%zu, ",
                result, g->cleanup->id, result);
            cgen_location(g, call->span); fputs(");\n", g->out);
            const char *ctype = cgen_native_ctype(g, cgen_array_element_type(g, &converted->layout), converted->layout.is_unsigned);
            fprintf(g->out, "%s *euc_a_%zu = (%s *)euc_converted_%zu.data;\nbool *euc_ai_%zu = euc_converted_%zu.flags;\n",
                ctype, result, ctype, result, result, result);
        } else if (cgen_converter_size(g, target_type, call, &size) && size <= CONVERTER_STACK_LIMIT &&
            alignment <= _Alignof(max_align_t))
            fprintf(g->out, "_Alignas(%zu) unsigned char euc_a_%zu[%zu] = {0};\n",
                alignment, result, size ? size : 1);
        else {
            cgen_ensure_memory_scope(g);
            fprintf(g->out, "unsigned char *euc_a_%zu = euc_array_allocate_fields_aligned(&euc_memory_%zu, "
                "1, euc_type_%zu->size ? euc_type_%zu->size : 1, 0, euc_type_%zu->alignment, ",
                result, g->cleanup->id, result, result, result);
            cgen_location(g, call->span); fputs(");\n", g->out);
        }
        if (!target_native) fprintf(g->out, "bool *euc_ai_%zu = NULL;\n", result);
        fprintf(g->out, "(void)euc_ai_%zu;\n", result);
    } else fprintf(g->out, "%s euc_t_%zu = {0};\n", cgen_native_ctype(g, target_type, target_unsigned), result);
    fputs(native ? "euc_record_convert_external_checked(" : "euc_record_convert_into_checked(", g->out);
    if (converted) cgen_record_value_expression(g, converted);
    else fprintf(g->out, "(EucRecordValue){.type = &euc_rt_%zu, .data = &euc_t_%zu, .initialized = true}", target, result);
    fputs(", ", g->out);
    if (source_aggregate) cgen_record_value_expression(g, &source);
    else fprintf(g->out, "(EucRecordValue){.type = &euc_rt_%zu, .data = (void *)&euc_t_%zu, .initialized = true}", required, value);
    if (required) fprintf(g->out, ", &euc_rt_%zu, ", required);
    else fputs(", NULL, ", g->out);
    fputs(cgen_checks_enabled(g, call) ? "true, " : "false, ", g->out);
    cgen_location(g, call->span); fputs(");\n", g->out);
    if (target_type.kind == TYPE_SET) {
        SetLayout *set = cgen_set_layout(g, target_type);
        if (set) fprintf(g->out, "euc_set_normalize(euc_t_%zu.words, (size_t)%zu);\n", result, set->domain.bits);
    }
    if (!target_native) cgen_converter_normalize_aggregate(g, target_type, converted, call);
    if (converted) {
        size_t field = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = ", field);
        cgen_record_value_expression(g, converted); fprintf(g->out, ";\n(void)euc_field_%zu;\n", field);
        converted->runtime_value = field;
        if (target_type.kind == TYPE_RECORD)
            converter_record_arguments(g, converted, target_type, declaration->as.converter.target_type, call, arguments);
        if (target_type.kind == TYPE_ARRAY) {
            fprintf(g->out, "euc_type_%zu = euc_type_%zu", result, result);
            for (ArrayLayout *level = &converted->layout; level; level = level->child) fputs("->element", g->out);
            fputs(";\n", g->out);
        }
        if (pointers && !target_native) (void)cgen_register_aggregate_value(g, converted, call, true, true);
    } else if (target_type.kind == TYPE_POINTER && cgen_tracked_pointer(g, target_type)) {
        fprintf(g->out, "euc_collection_retain_checked(euc_t_%zu, ", result);
        cgen_reference_checking(g, call); fputs(", ", g->out);
        cgen_location(g, call->span); fputs(");\n", g->out);
        cgen_pointer_cleanup(g, NULL, result, true);
    }
    cgen_record_emission_end(g, &emission);
    g->uses_record_runtime = true;
    g->last_unsigned = target_unsigned;
    return result;
}

/* Converter profile bindings are scoped to this conversion, including errors. */
void cgen_converter_normalize_aggregate(Generator *g, ExpressionType type,
    AggregateStorage *value, AstNode *site)
{
    /* Preserve valid C Boolean values and set padding before unchecked copies.
     * Variant conversion already normalizes its selected payload. */
    if (cgen_checks_enabled(g, site) || !value || !cgen_converter_needs_normalization(g, type, site)) return;
    fprintf(g->out, "if (!euc_type_%zu->contains_variants) euc_record_converter_finish_checked(",
        cgen_aggregate_payload_type(value));
    cgen_record_value_expression(g, value); fputs(", ", g->out);
    fputs("true, false, ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
}

size_t cgen_converter_aggregate_value(Generator *g, AstNode *call, size_t value, bool value_unsigned, bool pointers)
{
    CallBinding *bindings = g->call_bindings;
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    bool describe = g->pointer_converter_types;
    g->pointer_converter_types = pointers;
    size_t result = converter_aggregate_storage(g, call, value, value_unsigned, pointers);
    g->pointer_converter_types = describe;
    cgen_restore_call_bindings(g, bindings);
    g->definition = (DefinitionContext){environment, owner};
    return result;
}

static void record_runtime_compatible(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site, bool assignable)
{
    if (g->value_read_handled || !cgen_checks_enabled(g, site)) return;
    g->uses_record_runtime = true;
    AggregateStorage required = cgen_record_typed_view(g, target, site);
    AggregateStorage provided = cgen_record_typed_view(g, source, site);
    if (!g->failed) {
        fputs(assignable ? "euc_record_require_assignable(" : "euc_record_require_type(", g->out);
        fprintf(g->out, "euc_type_%zu, euc_type_%zu, ", required.record_type, provided.record_type);
        cgen_location(g, site->span); fputs(");\n", g->out);
    }
}

/* Type metadata belongs to the aggregate's storage lifetime, including
 * native arrays whose embedded record constants depend on an application. */
static bool array_scalar_arguments(Generator *g, ArrayLayout *layout)
{
    while (layout->child) layout = layout->child;
    return cgen_scalar_domain_runtime_arguments(g, layout->element_syntax);
}

static void freeze_record_type(Generator *g, AggregateStorage *value, AstNode *site)
{
    g->uses_record_runtime = true;
    ExpressionType element = cgen_array_element_type(g, &value->layout);
    RecordLayout *record = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, site) : NULL;
    if (element.kind == TYPE_RECORD && !record) return;
    cgen_ensure_memory_scope(g);
    RecordEmission emission = cgen_record_emission_begin(g, true);
    ArrayLayout *leaf = &value->layout;
    while (leaf->child) leaf = leaf->child;
    AstNode *element_site = cgen_module_type_value(element) ? leaf->element_syntax : site;
    size_t type = record ? cgen_record_type_emission(g, record, &emission.types) :
        cgen_record_component_type(g, element, value->layout.is_unsigned, NULL, element_site, &emission.types, 0);
    cgen_scalar_domain_parameters(g, type, leaf->element_syntax, &emission.types);
    g->emit_type_environment = emission.previous_environment;
    if (!value->record_type) {
        value->record_type = value->id;
        fprintf(value->global ? g->globals : g->out, "%sconst EucRecordType *euc_type_%zu;\n",
            value->global ? "static " : "", value->record_type);
    }
    fprintf(g->out, "euc_type_%zu = euc_record_type_capture(&euc_memory_%zu, &euc_rt_%zu, ",
        value->record_type, value->module ? value->module->id : g->cleanup->id, type);
    cgen_location(g, site->span); fputs(");\n", g->out);
    fprintf(g->out, "(void)euc_type_%zu;\n", value->record_type);
    cgen_record_emission_end(g, &emission);
}

static void record_type_binding(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site)
{
    AggregateStorage typed;
    if (!source->record_type && (source->types || cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout)))) {
        /* A copy takes its completed record and module context from the
         * source, including native results whose inputs are stored values. */
        typed = cgen_record_typed_view(g, source, site);
        source = &typed;
    }
    target->layout.record_context = cgen_aggregate_record_context(g, source);
    if (!source->record_type) {
        if (target->record_type) freeze_record_type(g, target, site);
        return;
    }
    if (!target->record_type) {
        target->record_type = target->id;
        fprintf(target->global ? g->globals : g->out, "%sconst EucRecordType *euc_type_%zu;\n",
            target->global ? "static " : "", target->record_type);
    }
    if ((!target->reference && !target->view) || target->module || target->global) {
        /* Fixed native payloads can still carry transient prototype profiles.
         * A value copy owns that metadata just like a described payload. */
        cgen_ensure_memory_scope(g);
        fprintf(g->out, "euc_type_%zu = euc_record_type_capture(&euc_memory_%zu, euc_type_%zu, ",
            target->record_type, target->module ? target->module->id : g->cleanup->id, source->record_type);
        cgen_location(g, site->span); fputs(");\n", g->out);
    } else fprintf(g->out, "euc_type_%zu = euc_type_%zu;\n", target->record_type, source->record_type);
    fprintf(g->out, "(void)euc_type_%zu;\n", target->record_type);
}

/* Decide the checks before emitting any transfer statements. Dependent formal
 * type checks are performed on routine entry, after earlier actuals are bound. */
static AggregateTransferPlan aggregate_transfer_plan(Generator *g,
    AggregateStorage *target, AggregateStorage *source, AstNode *site, ValueTransferMode mode)
{
    bool argument = mode == VALUE_ARGUMENT || mode == VALUE_DEPENDENT_ARGUMENT;
    bool assignable = mode != VALUE_COMPARISON && (!argument || !target->reference);
    ArrayLayout *a = &target->layout, *b = &source->layout;
    bool runtime_types = false;
    for (ArrayLayout *x = a, *y = b; x || y; x = x->child, y = y->child) {
        if (!x || !y) return (AggregateTransferPlan){.type = AGGREGATE_INCOMPATIBLE,
            .report_section = cgen_array_type_report_section(g, a, b)};
        bool elements_equal = cgen_aggregate_equal(g, cgen_array_element_type(g, x), cgen_array_element_type(g, y));
        ModuleNamespace *xm = cgen_array_module_namespace(g, cgen_array_element_type(g, x)), *ym = cgen_array_module_namespace(g, cgen_array_element_type(g, y));
        if (!elements_equal && (argument || (!target->readonly && mode == VALUE_ASSIGNMENT)) && xm && ym) {
            AstNode *xt = xm->type->type_template ? xm->type->type_template : xm->type;
            AstNode *yt = ym->type->type_template ? ym->type->type_template : ym->type;
            elements_equal = xt == yt;
        }
        if (!elements_equal &&
            cgen_array_element_type(g, x).kind == TYPE_POINTER && cgen_array_element_type(g, y).kind == TYPE_POINTER &&
            semantic_pointer_type_equality(g->context, cgen_array_element_type(g, x),
                cgen_array_element_type(g, y)) != SCALAR_TYPES_DIFFERENT) {
            elements_equal = true;
            runtime_types = true;
        }
        if (!elements_equal && cgen_array_element_type(g, x).kind == TYPE_RECORD && cgen_array_element_type(g, y).kind == TYPE_RECORD &&
            cgen_record_fields_match(g, cgen_record_layout(g, cgen_array_element_type(g, x), site),
                cgen_record_layout(g, cgen_array_element_type(g, y), site), assignable ? RECORD_ASSIGNABLE : RECORD_POSSIBLE)) {
            elements_equal = true;
            runtime_types = true;
        }
        if (x->packed != y->packed || x->is_unsigned != y->is_unsigned ||
            x->index.kind != y->index.kind || !!x->index.range != !!y->index.range ||
            semantic_scalar_type_equality(g->context, x->index, y->index) == SCALAR_TYPES_DIFFERENT ||
            !elements_equal) {
            /* Packing proves a language mismatch; a native carrier or failed
             * element comparison alone does not. */
            return (AggregateTransferPlan){.type = AGGREGATE_INCOMPATIBLE,
                .report_section = x->packed != y->packed ? cgen_array_type_report_section(g, a, b) : REPORT_NONE};
        }
    }
    bool check_type = mode != VALUE_DEPENDENT_ARGUMENT &&
        (runtime_types || (target != source &&
            (target->record_type || source->record_type)));
    return (AggregateTransferPlan){.type = check_type ? AGGREGATE_CHECK_TYPE : AGGREGATE_PROVEN,
        .assignable = assignable, .check_bounds = target != source};
}

static bool record_operation_add(Generator *g, RecordLayout ***records, size_t *count,
    size_t *capacity, RecordLayout *record, AstNode *site)
{
    if (!record) return !g->failed;
    for (size_t i = 0; i < *count; i++) if ((*records)[i] == record) return true;
    RecordLayout **items = worklist_reserve(*records, capacity, *count, 1, sizeof(*items));
    if (!items) {
        cgen_error(g, site, "out of memory while checking record module operations");
        return false;
    }
    *records = items;
    items[(*count)++] = record;
    return true;
}

bool cgen_record_native_operation(Generator *g, RecordLayout *record, AstNode *site,
    const char *operation)
{
    if (g->private_operations) return true;
    /* This validates types, not value paths. Shared layouts need one check
     * even when several fields or variant arms use the same layout. */
    RecordLayout **records = NULL;
    size_t count = 0, capacity = 0;
    if (!record_operation_add(g, &records, &count, &capacity, record, site)) return false;
    for (size_t i = 0; i < count && !g->failed; i++) {
        record = records[i];
        for (RecordField *field = record->fields; field && !g->failed; field = field->next) {
            if (field->component->is_constant) continue;
            if (field->native) {
                AstNode *syntax = field->array ? field->array->module_syntax : field->component->declaration->as.declaration.type;
                if (!strcmp(operation, "=") && cgen_contains_owned_values(g, field->native->type, OWNED_COLLECTION_STATE)) {
                    cgen_error(g, site, "module record component containing collection state has no value equality");
                    break;
                }
                bool visible = cgen_module_operation_visible(syntax, site->scope, operation);
                if (!visible ||
                    (!strcmp(operation, ":=") && cgen_contains_owned_values(g, field->native->type, OWNED_FINAL_ACTIONS))) {
                    cgen_error_report(g, site, visible ? REPORT_NONE : cgen_module_export_report_section(syntax, site->scope),
                        !strcmp(operation, "=") ?
                        "module record component type does not export equality in this scope" :
                        "module record component type does not export assignment in this scope");
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span,
                        "module record component is declared here");
                    break;
                }
            } else if (field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD)
                (void)record_operation_add(g, &records, &count, &capacity,
                    cgen_record_layout(g, cgen_array_element_type(g, field->array), site), site);
        }
        for (RecordAlternative *arm = record->definition->alternatives; arm && !g->failed; arm = arm->next) {
            if (arm->next && arm->next->shape == arm->shape) continue;
            RecordLayout *alternative = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, arm->arm);
            (void)record_operation_add(g, &records, &count, &capacity, alternative, site);
        }
    }
    free(records);
    return !g->failed;
}

static bool aggregate_compatible(Generator *g, ValuePlace destination, ValuePlace value,
                                  AstNode *site, ValueTransferMode mode)
{
    static const char *const errors[2][3] = {
        {"array assignment requires identical index and component types, including packing",
         "array argument requires identical index and component types, including packing",
         "array comparison requires identical index and component types, including packing"},
        {"record assignment requires identical field names and types, including field initializers",
         "record argument requires identical field names and types, including field initializers",
         "record comparison requires identical field names and types, including field initializers"}
    };
    static const char *const notes[2][3] = {
        {"destination array is declared here", "array parameter is declared here", "left array is declared here"},
        {"destination record is declared here", "record parameter is declared here", "left record is declared here"}
    };
    static const char *const bound_failures[3] = {
        ") euc_array_assignment_fail(", ") euc_array_argument_fail(", ") euc_array_comparison_fail("
    };
    AggregateStorage *target = destination.storage.aggregate, *source = value.storage.aggregate;
    AstNode *declaration = target->symbol ? target->symbol->declaration : NULL;
    bool inferred = declaration && declaration->kind == AST_CONST_DECL && !declaration->as.declaration.type;
    /* An inferred constant obtains its complete domain from this source. */
    if (!inferred || mode == VALUE_COMPARISON)
        cgen_check_aggregate_type_arguments(g, target, source, site);
    if (g->failed) return false;
    ArrayLayout *a = destination.type.array, *b = value.type.array;
    AggregateTransferPlan plan = aggregate_transfer_plan(g, target, source, site, mode);

    bool record = cgen_aggregate_is_record(target);
    bool borrowed_parameter = target->reference && (mode == VALUE_ARGUMENT || mode == VALUE_DEPENDENT_ARGUMENT);
    if (!borrowed_parameter) {
        const char *operation = mode == VALUE_COMPARISON ? "=" : ":=";
        AggregateStorage *operands[] = {target, source};
        for (size_t i = 0; i < 2; i++) {
            ExpressionType leaf = cgen_array_element_type(g, &operands[i]->layout);
            if (leaf.kind == TYPE_RECORD && !cgen_record_native_operation(g, cgen_record_layout(g, leaf, site), site, operation)) return false;
        }
    }
    ValueTransferMode context = mode == VALUE_DEPENDENT_ARGUMENT ? VALUE_ARGUMENT : mode;
    Symbol *symbol = cgen_aggregate_root(target)->symbol;
    SourceSpan destination_span = target->field ? target->field->component->name->span :
        symbol ? symbol->span : site->span;
    if (plan.type == AGGREGATE_INCOMPATIBLE) {
        cgen_error_report(g, site, plan.report_section, errors[record][context]);
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, destination_span,
                        "%s", notes[record][context]);
        if (cgen_array_element_type(g, a).kind == TYPE_RECORD && cgen_array_element_type(g, b).kind == TYPE_RECORD)
            (void)cgen_record_initializer_notes(g, cgen_record_layout(g, cgen_array_element_type(g, a), site),
                                             cgen_record_layout(g, cgen_array_element_type(g, b), site));
        return false;
    }
    if (!g->private_operations && cgen_array_module_namespace(g, cgen_array_element_type(g, a)) && (plan.assignable || mode == VALUE_COMPARISON)) {
        const char *operation = mode == VALUE_COMPARISON ? "=" : ":=";
        if (!cgen_module_operation_visible(a->module_syntax, site->scope, operation) ||
            !cgen_module_operation_visible(b->module_syntax, site->scope, operation)) {
            cgen_error_report(g, site, cgen_module_export_report_section(a->module_syntax, site->scope),
                mode == VALUE_COMPARISON ? "module array element type does not export equality in this scope" :
                "module array element type does not export assignment in this scope");
            return false;
        }
    }
    /* Module arrays validate language contracts in their copy, comparison
     * and argument paths. Their native descriptors also encode C frames,
     * which may differ between otherwise compatible specializations. */
    if (plan.type == AGGREGATE_CHECK_TYPE &&
        !cgen_array_module_namespace(g, cgen_array_element_type(g, &target->layout)))
        record_runtime_compatible(g, target, source, site, plan.assignable);
    for (; cgen_checks_enabled(g, site) && a && plan.check_bounds; a = a->child, b = b->child) {
        if (!a->dynamic && !b->dynamic) continue;
        fputs("if (", g->out);
        for (size_t upper = 0; upper < 2; upper++) {
            if (upper) fputs(" || ", g->out);
            fprintf(g->out, "euc_compare_%s(", cgen_comparison(cgen_array_bound_unsigned(a, upper != 0),
                                                         cgen_array_bound_unsigned(b, upper != 0)));
            cgen_array_bound(g, a, upper != 0);
            fputs(", ", g->out);
            cgen_array_bound(g, b, upper != 0);
            fputs(") != 0", g->out);
        }
        fputs(bound_failures[context], g->out);
        cgen_location(g, site->span);
        fputs(", ", g->out);
        cgen_location(g, destination_span);
        fputs(");\n", g->out);
    }
    return true;
}

static bool value_compatible(Generator *g, ValuePlace target, ValuePlace source, AstNode *site, ValueTransferMode mode)
{
    if (target.kind == VALUE_AGGREGATE && source.kind == VALUE_AGGREGATE)
        return aggregate_compatible(g, target, source, site, mode);
    if (target.kind == VALUE_NATIVE && source.kind == VALUE_NATIVE) {
        if (mode == VALUE_ARGUMENT) return cgen_value_native_type_equality(g, target.type, source.type) == SCALAR_TYPES_EQUAL &&
            target.type.is_unsigned == source.type.is_unsigned;
        return target.type.semantic.kind == source.type.semantic.kind &&
            (target.type.semantic.kind != TYPE_ENUM || semantic_enum_equal(target.type.semantic.identity, source.type.semantic.identity));
    }
    cgen_error(g, site, "value transfer requires compatible scalar or structured types");
    return false;
}

bool cgen_array_compatible_mode(Generator *g, AggregateStorage *target, AggregateStorage *source,
                                  AstNode *site, ValueTransferMode mode)
{
    return value_compatible(g, cgen_aggregate_place(g, target), cgen_aggregate_place(g, source), site, mode);
}

bool cgen_array_compatible(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site)
{
    return cgen_array_compatible_mode(g, target, source, site, VALUE_ASSIGNMENT);
}

void cgen_record_constant_dimensions(Generator *g, ArrayLayout *array, size_t type, bool global)
{
    size_t depth = 0, leaf = ++g->serial;
    fprintf(g->out, "const EucRecordType *euc_leaf_%zu = euc_component_%zu", leaf, type);
    for (ArrayLayout *a = array; a; a = a->child) fputs("->element", g->out);
    fprintf(g->out, ";\n(void)euc_leaf_%zu;\n", leaf);
    for (ArrayLayout *a = array; a; a = a->child, depth++) {
        if (!a->dynamic) continue;
        size_t id = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_dimension_%zu = euc_component_%zu", id, type);
        for (size_t i = 0; i < depth; i++) fputs("->element", g->out);
        fputs(";\n", g->out);
        if (global) fprintf(g->globals, "static EucArrayDimension euc_shape_%zu;\n", a->runtime_id);
        else fprintf(g->out, "EucArrayDimension ");
        fprintf(g->out, "euc_shape_%zu = (EucArrayDimension){", a->runtime_id);
        for (size_t upper = 0; upper < 2; upper++)
            fprintf(g->out, "(euc_dimension_%zu->%s.negative ? UINT64_C(0) - euc_dimension_%zu->%s.magnitude : "
                "euc_dimension_%zu->%s.magnitude), ", id, upper ? "upper" : "lower", id, upper ? "upper" : "lower", id, upper ? "upper" : "lower");
        fprintf(g->out, "euc_dimension_%zu->length, euc_dimension_%zu->size / euc_leaf_%zu->size};\n(void)euc_shape_%zu;\n",
            id, id, leaf, a->runtime_id);
    }
}

static void record_array_arguments(Generator *g, AggregateStorage *view, RecordField *field,
    size_t descriptor, AggregateStorage *parent, AstNode *parent_site)
{
    AstNode *declaration = field->component->declaration;
    view->types = cgen_array_type_values(g, declaration->as.declaration.type ?
        declaration->as.declaration.type : declaration->as.declaration.value, g->current, false);
    AggregateStorage *root = cgen_aggregate_root(parent);
    AstNode *root_site = cgen_aggregate_projection_root(g, parent_site);
    size_t profile_type = root && root->record_type ? root->record_type : parent->record_type;
    view->profile_arguments = true;
    size_t index = 0;
    for (TypeValue *t = view->types; t && !g->failed; t = t->next, index++) {
        if (!cgen_structured_type_value(t->type) &&
            constant_classify(t->argument, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
            cgen_freeze_type_value(g, t, false, false);
            continue;
        }
        size_t slot = cgen_collection_recipe_index(g, root_site, t->argument);
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
        if (slot != SIZE_MAX) {
            fprintf(g->out, "(euc_type_%zu->collection_arguments ? ", profile_type);
            if (!cgen_structured_type_value(t->type)) cgen_record_native_read_begin(g, t->type, t->is_unsigned);
            fprintf(g->out, "euc_record_prototype_view(euc_type_%zu->collection_arguments, (size_t)%zu, ",
                profile_type, slot);
            cgen_location(g, t->argument->span); fputc(')', g->out);
            if (!cgen_structured_type_value(t->type)) cgen_record_native_read_end(g, t->type, t->argument);
            fputs(" : ", g->out);
        }
        cgen_record_environment_scalar(g, t, descriptor, index);
        if (slot != SIZE_MAX) fputc(')', g->out);
        fprintf(g->out, ";\n(void)euc_t_%zu;\n", t->id);
    }
}

static Variable *new_scalar_view(Generator *g, ExpressionType type, bool is_unsigned, AstNode *site)
{
    Variable *value = calloc(1, sizeof(*value));
    if (!value) { cgen_error(g, site, "out of memory while preparing a scalar view"); return NULL; }
    *value = (Variable){.id = ++g->serial, .type = type, .is_unsigned = is_unsigned,
        .reference = true, .site = site, .owner = g->current, .next = g->variables};
    g->variables = value;
    return value;
}

/* The descriptor retains the whole value, including flags and owner. The
 * aggregate's record_type names the leaf used by element operations. */
AggregateStorage *cgen_described_aggregate_view(Generator *g, ExpressionType type,
    AstNode *site, size_t descriptor, bool readonly)
{
    AggregateStorage *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while preparing a described value"); return NULL; }
    *view = (AggregateStorage){.id = descriptor, .owner = g->current, .view = true,
        .readonly = readonly, .value_parameter = readonly, .reference = !readonly,
        .runtime_value = descriptor, .record_type = descriptor, .next = g->aggregates};
    g->aggregates = view;
    if (type.kind == TYPE_RECORD) view->layout = cgen_record_storage_layout(g, type, site);
    else if (!cgen_array_layout(g, type, site, &view->layout)) return NULL;
    fprintf(g->out, "const EucRecordType *euc_component_%zu = euc_field_%zu.type;\n", descriptor, descriptor);
    if (type.kind == TYPE_ARRAY && view->layout.dynamic)
        cgen_record_constant_dimensions(g, &view->layout, descriptor, false);
    fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_component_%zu", descriptor, descriptor);
    for (ArrayLayout *level = &view->layout; level && level->index.kind != TYPE_UNKNOWN; level = level->child)
        fputs("->element", g->out);
    fprintf(g->out, "; (void)euc_type_%zu;\n%s%s *euc_a_%zu = euc_field_%zu.data; "
        "bool *euc_ai_%zu = ", descriptor, readonly ? "const " : "",
        cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned),
        descriptor, descriptor, descriptor);
    if (readonly) fputs("NULL", g->out);
    else fprintf(g->out, "euc_field_%zu.flags", descriptor);
    fprintf(g->out, "; (void)euc_a_%zu; (void)euc_ai_%zu;\n", descriptor, descriptor);
    return g->failed ? NULL : view;
}

AggregateStorage *cgen_described_constant_view(Generator *g, ExpressionType type, AstNode *site, size_t id)
{
    return cgen_described_aggregate_view(g, type, site, id, true);
}

Variable *cgen_described_scalar_view(Generator *g, ExpressionType type,
    AstNode *site, size_t descriptor, bool readonly)
{
    Variable *value = new_scalar_view(g, type, cgen_storage_unsigned(g, type, site), site);
    if (!value) return NULL;
    value->runtime_value = descriptor;
    value->readonly = readonly;
    return value;
}

static size_t runtime_prototype_view(Generator *g, AstNode *node, size_t view, size_t record_index);

AggregateStorage *cgen_record_constant_value(Generator *g, AstNode *node)
{
    ExpressionType type = semantic_expression_type(g->context, node->as.select.base);
    AstNode *shape = semantic_component_shape(g->context, node->as.select.base);
    if (shape && shape->kind == AST_RECORD_TYPE) type.identity = shape;
    RecordLayout *record = cgen_record_layout(g, type, node);
    if (!record) return NULL;
    if (!type.denotes_type && record_model_actual(node->symbol)) {
        AggregateStorage *base = cgen_aggregate_value(g, node->as.select.base);
        if (!base) return NULL;
        size_t position = SIZE_MAX;
        Symbol *formal = node->symbol->declaration->as.declaration.names->symbol;
        (void)cgen_record_argument_position(record, formal, &position);
        AggregateStorage header = cgen_aggregate_runtime_view(g, base, node);
        size_t view = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = ", view);
        cgen_record_value_expression(g, &header); fputs(";\n", g->out);
        size_t id = runtime_prototype_view(g, node, view, position);
        return id ? cgen_described_constant_view(g,
            semantic_expression_type(g->context, node), node, id) : NULL;
    }
    RecordField *field = record->fields;
    while (field && strcmp(field->component->name->symbol->name, node->as.select.field)) field = field->next;
    if (!field || !field->component->is_constant || !field->array) {
        cgen_error(g, node, "C generation cannot locate this structured record constant"); return NULL;
    }
    if (!type.denotes_type && field->runtime_constant) {
        AggregateStorage *base = cgen_aggregate_value(g, node->as.select.base);
        if (!base) return NULL;
        if (base->record_type) {
            fprintf(g->out, "if (EUC_CHECKS) if (!euc_type_%zu) euc_check_fail(", base->record_type);
            cgen_location(g, node->span); fputs(", \"record type environment is not initialized\");\n", g->out);
            size_t component = field->component_index;
            AggregateStorage *view = calloc(1, sizeof(*view));
            if (!view) { cgen_error(g, node, "out of memory while selecting a structured record constant"); return NULL; }
            *view = (AggregateStorage){.layout = cgen_copy_array_layout(g, *field->array), .field = field, .id = ++g->serial,
                .owner = g->current, .view = true, .readonly = true, .value_parameter = true,
                .temporary = base->temporary, .memory_scope = base->memory_scope,
                .root = cgen_aggregate_root(base), .next = g->aggregates};
            g->aggregates = view;
            bool global = g->global_declarations && !base->temporary;
            if (view->layout.dynamic) {
                size_t type = ++g->serial;
                fprintf(g->out, "const EucRecordType *euc_component_%zu = euc_type_%zu->fields[%zu].type;\n", type, base->record_type, component);
                cgen_record_constant_dimensions(g, &view->layout, type, global);
            }
            if (global) fprintf(g->globals, "static const %s *euc_a_%zu;\n", cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), view->id);
            else fprintf(g->out, "const %s *", cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned));
            fprintf(g->out, "euc_a_%zu = (const %s *)euc_type_%zu->fields[%zu].constant;\n(void)euc_a_%zu;\n",
                view->id, cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), base->record_type, component, view->id);
            if (cgen_array_element_type(g, &view->layout).kind == TYPE_RECORD) {
                view->record_type = view->id;
                fprintf(global ? g->globals : g->out, "%sconst EucRecordType *euc_type_%zu;\n", global ? "static " : "", view->id);
                fprintf(g->out, "euc_type_%zu = euc_type_%zu->fields[%zu].type", view->id, base->record_type, component);
                if (field->component->type.kind == TYPE_ARRAY)
                    for (ArrayLayout *a = field->array; a; a = a->child) fputs("->element", g->out);
                fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->id);
            }
            if (field->component->type.kind == TYPE_ARRAY) {
                size_t descriptor = ++g->serial;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu->fields[%zu].type;\n(void)euc_type_%zu;\n",
                    descriptor, base->record_type, component, descriptor);
                record_array_arguments(g, view, field, descriptor, base, node->as.select.base);
            }
            return view;
        }
    }
    return cgen_aggregate_storage(g, field->component->name->symbol);
}

size_t cgen_array_argument_descriptor(Generator *g, AstNode *node, TypeValue **argument)
{
    AggregateStorage *base = cgen_aggregate_value(g, node->as.select.base);
    if (!base) return 0;
    TypeValue *arguments = base->types ? base->types :
        cgen_array_type_values(g, semantic_component_shape(g->context, node->as.select.base), g->current, false);
    Symbol *formal = node->symbol->declaration->as.declaration.names->symbol;
    size_t position = 0;
    TypeValue *input = arguments;
    while (input && cgen_module_original_symbol(input->formal) != cgen_module_original_symbol(formal)) {
        input = input->next; position++;
    }
    if (!input) { cgen_error(g, node, "cannot locate the array prototype argument"); return 0; }
    if (argument) *argument = input;
    size_t id = ++g->serial;
    if (base->profile_arguments) {
        if (cgen_structured_type_value(input->type))
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", id, input->id);
        else {
            RecordEmission emission = cgen_record_emission_begin(g, false);
            size_t type = cgen_record_component_type(g, input->type, input->is_unsigned, NULL, node, &emission.types, 0);
            fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = &euc_rt_%zu, .data = (void *)&euc_t_%zu, "
                ".initialized = true, .readonly = true};\n", id, type, input->id);
            cgen_record_emission_end(g, &emission);
        }
    } else if (base->runtime_value)
        fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_field_%zu.type->environment[%zu].type, "
            ".data = (void *)euc_field_%zu.type->environment[%zu].data, .initialized = true, .readonly = true};\n",
            id, base->runtime_value, position, base->runtime_value, position);
    else fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", id, input->id);
    return id;
}

AstNode *cgen_aggregate_projection_root(Generator *g, AstNode *node)
{
    while (node) {
        if (node->kind == AST_SELECT &&
            (semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD ||
             semantic_expression_type(g->context, node->as.select.base).kind == TYPE_ARRAY))
            node = node->as.select.base;
        else if (node->kind == AST_APPLY &&
            !(node->as.apply.callee->symbol && (node->as.apply.callee->symbol->kind == SYMBOL_FUNCTION ||
                node->as.apply.callee->symbol->kind == SYMBOL_CONVERTER)) &&
            !semantic_expression_type(g->context, node->as.apply.callee).denotes_type &&
            semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY)
            node = node->as.apply.callee;
        else break;
    }
    return node;
}

static AggregateStorage *aggregate_value(Generator *g, AstNode *value);

AggregateStorage *cgen_aggregate_value(Generator *g, AstNode *value)
{
    AggregateStorage *storage = aggregate_value(g, value);
    AstNode *syntax = semantic_value_type_syntax(value);
    if (storage && syntax) storage->type_syntax = syntax;
    return storage;
}

static AggregateStorage *aggregate_value(Generator *g, AstNode *value)
{
    NodeChain projections = {0};
resolve:
    ;
    if (value->kind == AST_SELECT &&
        semantic_expression_type(g->context, value->as.select.base).denotes_type) {
        AstNode *shape = semantic_component_shape(g->context, value->as.select.base);
        if (shape && shape->kind == AST_MODULE_TYPE) cgen_module_definition(g, shape, value);
        if (g->failed) return NULL;
    }
    Variable *parameter = cgen_scalar_type_parameter(g, value);
    if (parameter && cgen_structured_type_value(semantic_expression_type(g->context, value))) {
        size_t id = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_shared_binding_profile_value("
            "euc_shared_binding_from_pointer(", id);
        cgen_variable_address(g, parameter); fputs("), ", g->out);
        cgen_location(g, value->span); fputs(");\n", g->out);
        return cgen_described_constant_view(g, semantic_expression_type(g->context, value), value, id);
    }
    CallBinding *bound = cgen_call_binding(g, value->symbol);
    if (bound && bound->array) return bound->array;
    if (value->kind == AST_SELECT && value->symbol && record_model_actual(value->symbol)) {
        bool object = cgen_collection_access_node(g, value->as.select.base);
        if (object || semantic_expression_type(g->context, value->as.select.base).kind == TYPE_ARRAY) {
            size_t id = object ? cgen_collection_object_input(g, value) : cgen_array_argument_descriptor(g, value, NULL);
            return g->failed ? NULL : cgen_described_constant_view(g, semantic_expression_type(g->context, value), value, id);
        }
    }
    if (value->symbol && value->symbol->standard == STANDARD_COLLECTION_INPUT)
        return cgen_described_constant_view(g, semantic_expression_type(g->context, value), value,
            cgen_collection_input_descriptor(g, value));
    if (cgen_collection_access_node(g, value)) return cgen_collection_aggregate(g, value);
    if (value->kind == AST_SELECT && value->symbol && value->symbol->kind == SYMBOL_CONSTANT &&
        (semantic_expression_type(g->context, value).kind == TYPE_ARRAY ||
         semantic_expression_type(g->context, value).kind == TYPE_RECORD) &&
        semantic_expression_type(g->context, value->as.select.base).kind == TYPE_RECORD)
        return cgen_record_constant_value(g, value);
    if (value->kind == AST_SELECT && value->symbol && value->symbol->kind == SYMBOL_FIELD &&
        (semantic_expression_type(g->context, value).kind == TYPE_ARRAY ||
         semantic_expression_type(g->context, value).kind == TYPE_RECORD) &&
        semantic_expression_type(g->context, value->as.select.base).kind == TYPE_RECORD)
        return cgen_record_array_field(g, value);
    AggregateStorage *source = value->kind == AST_NAME || value->kind == AST_SELECT ?
        cgen_aggregate_storage(g, value->symbol) : NULL;
    if (source) source = cgen_module_aggregate_value(g, value, source);
    /* Unprepared component copies denote recipes, as in scalar expression
     * lowering. A real snapshot always takes precedence over substitution. */
    if ((!source || !cgen_aggregate_accessible(g, source) ||
        (source->argument_snapshot && !source->initialized && !source->view &&
        !source->global && !cgen_array_capture(g, source))) &&
        value->symbol && value->symbol->standard == STANDARD_COMPONENT &&
        value->symbol->declaration && value->symbol->declaration->kind == AST_CONST_DECL &&
        value->symbol->declaration->as.declaration.value) {
        if (!node_chain_visit(&projections, value)) {
            cgen_error(g, value, "cyclic structured input projection");
            return NULL;
        }
        value = value->symbol->declaration->as.declaration.value;
        goto resolve;
    }
    AstNode *callee = value->kind == AST_APPLY ? value->as.apply.callee : value;
    Routine *called = cgen_routine(g, callee->symbol);
    if (!source && ((called && called->array_result) ||
        (value->kind == AST_APPLY && (semantic_expression_type(g->context, value).kind == TYPE_ARRAY ||
                                    semantic_expression_type(g->context, value).kind == TYPE_RECORD)))) {
        size_t id = cgen_expression(g, value);
        return g->failed ? NULL : cgen_aggregate_by_id(g, id);
    }
    if (!cgen_aggregate_accessible(g, source)) {
        ConstantValue literal = constant_evaluate(value, &g->context->diagnostics);
        if (literal.kind == CONSTANT_STRING) return cgen_literal_string_array(g, value, literal);
    }
    if (!cgen_aggregate_accessible(g, source))
        cgen_error(g, value, "C generation requires a directly addressable array value in this scope");
    return g->failed ? NULL : source;
}

/* Resolve each alias in its exporting instance. A selected declaration can
 * itself select an inner instance; retain that entire path while following it. */
AggregateStorage *cgen_stored_type_value(Generator *g, AstNode *receiver, AstNode *owner)
{
    ModuleInstance *environment = g->definition.environment, *saved = g->definition.owner;
    AstNode *type = owner;
    NodeChain chain = {0};
    while (!g->failed && node_chain_visit(&chain, type)) {
        if (type->kind == AST_SELECT &&
            (!strcmp(type->as.select.field, "ComponentType") || !strcmp(type->as.select.field, "ItsType"))) {
            type = type->as.select.base;
            continue;
        }
        if (!type->symbol || type->symbol->kind != SYMBOL_TYPE) { receiver = type; break; }
        Symbol *symbol = type->symbol;
        if (type->kind == AST_SELECT &&
            !semantic_expression_type(g->context, type->as.select.base).denotes_type) {
            ModuleInstance *instance = cgen_module_receiver(g, type->as.select.base);
            if (!instance) {
                if (!g->failed) cgen_error(g, type, "structured type selection requires an addressable module instance");
                break;
            }
            g->definition = (DefinitionContext){instance, instance};
            Symbol *projected = (Symbol *)scope_find_local(cgen_module_place(g, instance).module->type->scope, symbol->name, symbol->length);
            if (projected && cgen_module_original_symbol(projected) == cgen_module_original_symbol(symbol)) symbol = projected;
        }
        AstNode *declaration = symbol->definition ? symbol->definition : symbol->declaration;
        type = declaration && declaration->kind == AST_TYPE_DECL ? declaration->as.declaration.type : NULL;
    }
    AstNode selected = *receiver;
    if (g->definition.owner && receiver->kind == AST_NAME && receiver->symbol) {
        Symbol *source = receiver->symbol;
        Symbol *symbol = (Symbol *)scope_find_local(cgen_module_place(g, g->definition.owner).module->type->scope, source->name, source->length);
        if (symbol && cgen_module_original_symbol(symbol) == cgen_module_original_symbol(source)) {
            selected.symbol = symbol;
            receiver = &selected;
        }
    }
    AggregateStorage *value = !g->failed ? cgen_aggregate_value(g, receiver) : NULL;
    g->definition = (DefinitionContext){environment, saved};
    return value;
}

/* A type view borrows metadata and the first physical frame. It never
 * selects a logical element or reads source payloads. */
AggregateStorage *cgen_stored_type_source(Generator *g, AstNode *syntax, AggregateStorage *view)
{
    size_t components;
    AstNode *owner;
    AstNode *receiver = cgen_stored_type_receiver(g, syntax, &components, &owner);
    if (!receiver) return NULL;
    bool whole = components == 0;
    AggregateStorage *source = cgen_stored_type_value(g, receiver, owner);
    if (!source) return NULL;
    ArrayLayout *layout = &source->layout;
    ArrayLayout element = {0};
    while (components-- && layout) {
        if (layout->child) layout = layout->child;
        else if (!components && cgen_array_element_type(g, layout).kind == TYPE_RECORD) {
            element = cgen_record_storage_layout(g, cgen_array_element_type(g, layout), syntax);
            layout = &element;
        } else layout = NULL;
    }
    if (!layout) { cgen_error(g, syntax, "structured component type has no stored layout"); return NULL; }
    *view = *source;
    view->layout = *layout;
    view->layout.record_context = cgen_aggregate_record_context(g, source);
    view->types = cgen_stored_type_values(g, syntax, source->types, whole);
    return g->failed ? NULL : view;
}

/* New array dimensions retain the stored element profile independently. */
AggregateStorage *cgen_stored_record_source(Generator *g, AstNode *syntax, AggregateStorage *view)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        AggregateStorage *source = cgen_stored_type_source(g, syntax, view);
        if (source || g->failed) return source;
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (!shape || shape->kind != AST_ARRAY_TYPE) return NULL;
        syntax = shape->as.type_form.element;
    }
    return NULL;
}

void cgen_value_initialize(Generator *g, ValuePlace place)
{
    if (place.kind != VALUE_AGGREGATE) return;
    AggregateStorage *array = place.storage.aggregate;
    if (cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout))) { cgen_module_array_initialize(g, array); return; }
    if (cgen_array_element_type(g, &array->layout).kind != TYPE_RECORD || (!array->layout.dynamic && !array->layout.count)) return;
    RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &array->layout), g->context->program);
    if (!record || (!record->defaults && !record->inline_defaults)) return;
    if (record->inline_defaults || cgen_dynamic_record(g, array) || cgen_runtime_record_array(g, array)) {
        AggregateStorage constructor = *array;
        if (!constructor.record_type && !constructor.runtime_value) {
            RecordEmission emission = cgen_record_emission_begin(g, true);
            size_t type = cgen_record_type_emission(g, record, &emission.types);
            constructor.record_type = ++g->serial;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n", constructor.record_type, type);
            cgen_record_emission_end(g, &emission);
        }
        AggregateStorage full = cgen_aggregate_runtime_view(g, &constructor, g->context->program);
        size_t leaf = cgen_aggregate_leaf_type(g, &full), index = ++g->serial, id = ++g->serial;
        fprintf(g->out, "for (size_t euc_initialize_%zu = 0; euc_initialize_%zu < ", index, index);
        cgen_array_count(g, &array->layout); fprintf(g->out, "; ++euc_initialize_%zu) {\n", index);
        fprintf(g->out, "EucRecordValue euc_constructor_%zu = ", id);
        cgen_record_value_expression(g, &full); fputs(";\n", g->out);
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu;\n"
            "EucRecordValue euc_field_%zu = {.type = euc_type_%zu, "
            ".data = (unsigned char *)euc_a_%zu + euc_initialize_%zu * euc_record_align(euc_type_%zu->size, euc_type_%zu->alignment, ",
            id, leaf, id, id, array->id, index, id, id);
        cgen_location(g, g->context->program->span);
        fprintf(g->out, "), .flags = (bool *)euc_ai_%zu + euc_initialize_%zu * euc_type_%zu->flags, .owner = euc_constructor_%zu.owner, .write_hook = euc_constructor_%zu.write_hook};\n"
            "unsigned char *euc_a_%zu = euc_field_%zu.data; bool *euc_ai_%zu = euc_field_%zu.flags;\n"
            "(void)euc_a_%zu; (void)euc_ai_%zu;\n", array->id, index, id, id, id, id, id, id, id, id, id);
        Symbol symbol = {.kind = SYMBOL_VARIABLE, .name = "record construction", .span = g->context->program->span,
            .scope = g->context->program->scope};
        AggregateStorage element = *array;
        element.symbol = &symbol; element.owner = g->current;
        element.layout = cgen_record_storage_layout(g, cgen_array_element_type(g, &array->layout), g->context->program);
        element.id = element.record_type = element.runtime_value = id;
        element.payload_type = 0; element.module = NULL; element.global = false;
        element.next = g->aggregates; g->aggregates = &element;
        cgen_dynamic_record_initialize(g, &element, record);
        g->aggregates = element.next;
        fputs("}\n", g->out);
        return;
    }
    CallBinding *saved = g->call_bindings;
    if (!array->record_type)
        for (RecordDependency *d = record->dependencies; d && !g->failed; d = d->next) {
            if (d->array || cgen_call_binding(g, d->name->symbol)) continue;
            size_t value = cgen_expression(g, d->name);
            CallBinding *binding = calloc(1, sizeof(*binding));
            if (!binding) { cgen_error(g, d->name, "out of memory while binding record initialization"); break; }
            *binding = (CallBinding){.symbol = d->name->symbol, .value = value,
                .is_unsigned = g->last_unsigned, .next = g->call_bindings};
            g->call_bindings = binding;
        }
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_initialize_%zu = 0; euc_initialize_%zu < ", index, index);
    cgen_array_count(g, &array->layout);
    fprintf(g->out, "; ++euc_initialize_%zu) {\n", index);
    fprintf(g->out, "euc_record_initialize_%zu(&euc_a_%zu[euc_initialize_%zu], "
        "euc_ai_%zu + euc_initialize_%zu * (size_t)%zu",
        record->id, array->id, index, array->id, index, record->flags);
    cgen_record_initializer_arguments(g, record, array->record_type);
    fputs(");\n", g->out);
    fputs("}\n", g->out);
    cgen_restore_call_bindings(g, saved);
}

void cgen_array_initialize(Generator *g, AggregateStorage *array)
{
    cgen_value_initialize(g, cgen_aggregate_place(g, array));
}

static void aggregate_ready(Generator *g, ValuePlace place, AstNode *site, ValueReadReason reason)
{
    AggregateStorage *source = place.storage.aggregate;
    if (cgen_runtime_aggregate(g, source)) {
        AggregateStorage view = cgen_aggregate_runtime_view(g, source, site);
        fputs(reason == VALUE_RETURN ? "euc_record_result_ready(" : "euc_record_value_ready(", g->out);
        cgen_record_value_expression(g, &view);
        fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
        return;
    }
    if (!cgen_element_flags(g, cgen_array_element_type(g, &source->layout)) || (!source->layout.dynamic && !source->layout.count)) return;
    if (cgen_array_element_type(g, &source->layout).kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site);
        size_t index = ++g->serial;
        fprintf(g->out, "for (size_t euc_index_%zu = 0; euc_index_%zu < ", index, index);
        cgen_array_count(g, &source->layout);
        fprintf(g->out, "; ++euc_index_%zu) {\n", index);
        fprintf(g->out, "euc_record_ready_%zu(euc_ai_%zu + euc_index_%zu * (size_t)%zu, ",
            record->id, source->id, index, record->flags);
        cgen_location(g, site->span);
        fputs(", ", g->out);
        cgen_quoted(g->out, reason == VALUE_RETURN ? "function returned with an uninitialized record field" :
            "read of an uninitialized record field");
        fputs(");\n", g->out);
        fputs("}\n", g->out);
        return;
    }
    size_t index = ++g->serial;
    fprintf(g->out, "for (size_t euc_index_%zu = 0; euc_index_%zu < ", index, index);
    cgen_array_flag_count(g, &source->layout);
    fprintf(g->out, "; ++euc_index_%zu)\nif (!euc_ai_%zu[euc_index_%zu]) %s(", index, source->id, index,
        source->field ? "euc_record_field_fail" : "euc_check_fail");
    cgen_location(g, site->span);
    fputs(", ", g->out);
    cgen_quoted(g->out, source->field ? "read of an uninitialized record field" :
        reason == VALUE_RETURN ? "function returned with uninitialized array elements" : "read of an uninitialized array element");
    if (source->field) {
        fputs(", ", g->out);
        cgen_quoted(g->out, source->field->component->name->symbol->name);
        fputs(", ", g->out);
        cgen_location(g, source->field->component->name->span);
    }
    fputs(");\n", g->out);
}

void cgen_value_ready(Generator *g, ValuePlace place, AstNode *site, ValueReadReason reason)
{
    if (!cgen_value_read_checks_enabled(g, site) || g->failed || place.initialized) return;
    if (place.kind == VALUE_AGGREGATE) { aggregate_ready(g, place, site, reason); return; }
    Variable *v = place.storage.scalar;
    fputs("if (!(", g->out); cgen_initialized_value(g, v);
    fputs(v->field ? ")) euc_record_field_fail(" : ")) euc_check_fail(", g->out);
    cgen_location(g, site->span); fputs(", ", g->out);
    cgen_quoted(g->out, v->field ? "read of an uninitialized record field" : "read of an uninitialized variable");
    if (v->field) {
        fputs(", ", g->out); cgen_quoted(g->out, v->field->component->name->symbol->name);
        fputs(", ", g->out); cgen_location(g, v->field->component->name->span);
    }
    fputs(");\n", g->out);
}

void cgen_array_ready(Generator *g, AggregateStorage *source, AstNode *site)
{
    cgen_value_ready(g, cgen_aggregate_place(g, source), site, VALUE_READ);
}

AggregateStorage *cgen_aggregate_by_id(Generator *g, size_t id)
{
    for (AggregateStorage *a = g->aggregates; a; a = a->next) if (a->id == id) return a;
    return NULL;
}

static size_t result_buffer_storage(Generator *g, AggregateStorage *result, AstNode *site, ExprFrame *frame)
{
    AggregateStorage *a = calloc(1, sizeof(*a));
    if (!a) { cgen_error(g, site, "out of memory while preparing an array result value"); return 0; }
    *a = (AggregateStorage){.layout = result->layout, .id = ++g->serial, .owner = g->current,
                        .readonly = true, .value_parameter = true, .temporary = true, .next = g->aggregates};
    g->aggregates = a;
    a->layout.record_context = NULL;
    if (result->record_type) {
        g->uses_record_runtime = true;
        cgen_ensure_memory_scope(g);
        a->record_type = a->id;
        a->memory_scope = g->cleanup->id;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = NULL;\n", a->record_type);
    }
    a->types = cgen_copy_type_values(g, result->types);
    if (result->runtime_value) a->runtime_value = a->id;
    CallBinding *saved_result = g->call_bindings;
    cgen_bind_call_actuals(g, frame);
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_record_source(g,
        frame->callee->symbol->declaration->as.declaration.result->as.declaration.type, &type_view);
    if (type_source) {
        if (!a->types) a->types = cgen_copy_type_values(g, type_source->types);
        cgen_inherit_type_values(g, a->types, type_source->types);
    } else cgen_freeze_type_values(g, a->types, false);
    cgen_bind_type_values(g, a->types);
    if (frame->callee->result_passing == RESULT_DESCRIBED_AGGREGATE) {
        a->layout = cgen_copy_array_layout(g, result->layout);
        a->layout.record_context = type_source ? cgen_aggregate_record_context(g, type_source) : NULL;
        cgen_restore_call_bindings(g, saved_result);
        fprintf(g->out, "EucRecordValue euc_result_%zu = {0};\n", a->id);
        return a->id;
    }
    if (frame->callee->result_passing == RESULT_DYNAMIC_AGGREGATE) {
        a->layout = cgen_copy_array_layout(g, result->layout);
        a->layout.record_context = type_source ? cgen_aggregate_record_context(g, type_source) : NULL;
        CallBinding *saved = saved_result;
        if (!g->failed) cgen_runtime_array_bounds(g, &a->layout, site);
        cgen_restore_call_bindings(g, saved);
        if (g->failed) return 0;
        cgen_ensure_memory_scope(g);
        a->memory_scope = g->cleanup->id;
        fprintf(g->out, "%s *euc_arg_%zu = euc_array_allocate_fields(&euc_memory_%zu, ",
                cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id, a->memory_scope);
        cgen_array_count(g, &a->layout);
        fprintf(g->out, ", sizeof(%s), (size_t)%zu, ", cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), cgen_element_flags(g, cgen_array_element_type(g, &a->layout)));
        cgen_location(g, site->span);
        fprintf(g->out, ");\n%s *euc_a_%zu = euc_arg_%zu;\nbool *euc_ai_%zu = euc_array_flags(euc_a_%zu, ",
                cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id, a->id, a->id, a->id);
        cgen_array_count(g, &a->layout);
        fprintf(g->out, ", sizeof euc_a_%zu[0]);\n", a->id);
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)) && !cgen_module_array_tracks_pointers(g, a)) {
            ModuleCleanup *cleanup = malloc(sizeof(*cleanup));
            if (!cleanup) { cgen_error(g, site, "out of memory while retaining a module array result"); return 0; }
            *cleanup = (ModuleCleanup){.order = ++g->serial, .array = a, .next = g->cleanup->modules, .next_allocated = g->module_cleanups};
            g->module_cleanups = cleanup; g->cleanup->modules = cleanup;
        }
        return a->id;
    }
    cgen_restore_call_bindings(g, saved_result);
    fprintf(g->out, "%s euc_arg_%zu[%zu] = {0};\n%s *euc_a_%zu = euc_arg_%zu;\n",
            cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id,
            a->layout.count ? a->layout.count : 1, cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id, a->id);
    return a->id;
}

/* Result profiles use the same saved definition environment as the call. */
size_t cgen_result_buffer(Generator *g, AggregateStorage *result, AstNode *site, ExprFrame *frame)
{
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    AstNode *callee = site->kind == AST_APPLY ? site->as.apply.callee : site;
    g->definition = (DefinitionContext){cgen_call_environment(g, frame->callee, callee), cgen_call_environment(g, frame->callee, callee)};
    size_t value = g->failed ? 0 : result_buffer_storage(g, result, site, frame);
    AggregateStorage *array = value ? cgen_aggregate_by_id(g, value) : NULL;
    if (array && cgen_module_array_tracks_pointers(g, array))
        cgen_register_module_array_cleanup(g, array, site, false);
    g->definition = (DefinitionContext){environment, owner};
    return value;
}

/* A native result's stored definition is available only after the call.
 * Retain the callee environment while completing its metadata. */
void cgen_complete_result_type(Generator *g, Routine *routine, size_t value, AstNode *site)
{
    AggregateStorage *array = cgen_aggregate_by_id(g, value);
    if (!array || array->record_type || !array->types) return;
    DefinitionContext saved = g->definition;
    AstNode *callee = site->kind == AST_APPLY ? site->as.apply.callee : site;
    ModuleInstance *environment = cgen_call_environment(g, routine, callee);
    g->definition = (DefinitionContext){environment, environment};
    AggregateStorage typed = cgen_record_typed_view(g, array, site);
    array->record_type = typed.record_type;
    g->definition = saved;
}

static void aggregate_copy(Generator *g, ValuePlace destination, ValuePlace value, AstNode *site, bool borrowed)
{
    AggregateStorage *target = destination.storage.aggregate, *source = value.storage.aggregate;
    if (!site) site = target->field ? target->field->component->name :
        target->symbol ? target->symbol->declaration : g->context->program;
    if (cgen_array_module_namespace(g, cgen_array_element_type(g, &target->layout))) {
        if (target->readonly) {
            bool deferred = g->defer_module_checks;
            if (cgen_module_array_tracks_pointers(g, target)) g->defer_module_checks = true;
            cgen_module_array_snapshot(g, target, source, site);
            g->defer_module_checks = deferred;
        } else if (target != source) cgen_module_array_copy(g, target, source, site, borrowed);
        return;
    }
    if (target == source || (!target->layout.dynamic && !target->layout.count) ||
        (cgen_aggregate_root(target) == cgen_aggregate_root(source) && cgen_known_array_offset(target) &&
         cgen_known_array_offset(source) && target->offset == source->offset)) return;
    bool tracked = cgen_aggregate_tracks_pointers(g, target) || cgen_aggregate_tracks_pointers(g, source);
    if (tracked || cgen_runtime_aggregate(g, target) || cgen_runtime_aggregate(g, source)) {
        AggregateStorage a = cgen_aggregate_runtime_view(g, target, site), b = cgen_aggregate_runtime_view(g, source, site);
        ValueCleanup *owned = tracked && !g->borrowed_values && !borrowed ? cgen_owned_temporary(g, cgen_aggregate_root(source)->id) : NULL;
        ModuleInstance *owner = cgen_aggregate_root(source)->value_owner;
        while (owner && owner->receiver) owner = owner->receiver;
        if (!owned && owner && tracked && !g->borrowed_values && !borrowed) owned = cgen_owned_temporary(g, owner->id);
        if (!owned && owner && owner->value_array && tracked && !g->borrowed_values && !borrowed)
            owned = cgen_owned_temporary(g, owner->value_array->id);
        if (owned && (owned->context_hold || owned->kind == CLEANUP_MODULE ||
            (owned->kind == CLEANUP_AGGREGATE && cgen_module_array_tracks_pointers(g, owned->aggregate)))) {
            size_t transfer = ++g->serial;
            cgen_reference_declaration(g, transfer);
            cgen_reference_value_change(g, transfer, &b, true, site->span);
            cgen_reference_value_change(g, transfer, &a, false, site->span);
            cgen_consume_owned_temporary(g, owned, transfer, site->span);
            fprintf(g->out, "euc_collection_reference_validate(&euc_transfer_%zu, ", transfer);
            cgen_location(g, site->span); fputs(");\neuc_record_value_copy_mode_checked(", g->out);
            cgen_record_value_expression(g, &a); fputs(", ", g->out); cgen_record_value_expression(g, &b);
            fputs(", false, ", g->out); cgen_value_read_location(g, site, site->span); fputs(");\n", g->out);
            size_t guard = cgen_reference_commit_guarded(g, transfer, site->span);
            fputs("euc_record_value_check(", g->out); cgen_record_value_expression(g, &a);
            fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
            cgen_reference_guard_end(g, guard, site->span);
            return;
        }
        if (g->copy_policy && !owned && (!tracked || g->borrowed_values)) {
            fputs("euc_record_value_copy_prepared_checked(", g->out);
            cgen_record_value_expression(g, &a); fputs(", ", g->out); cgen_record_value_expression(g, &b);
            fprintf(g->out, ", %s, %s, ", target->readonly ? "true" : "false", g->copy_policy);
            cgen_location(g, site->span); fputs(");\n", g->out);
            return;
        }
        fputs(owned && owned->kind == CLEANUP_AGGREGATE ? "euc_collection_value_transfer_checked(" :
            tracked && !g->borrowed_values ? "euc_collection_value_copy_checked(" :
            target->readonly ? "euc_record_value_snapshot_checked(" : "euc_record_value_copy_checked(", g->out);
        if (tracked) g->uses_collection_runtime = true;
        cgen_record_value_expression(g, &a);
        fputs(", ", g->out); cgen_record_value_expression(g, &b);
        if (owned && owned->kind == CLEANUP_AGGREGATE) {
            fputs(", &(EucRecordValue)", g->out);
            /* Compound views share the existing data and full type graph. */
            fprintf(g->out, "{.type = euc_type_%zu, .data = (void *)euc_a_%zu, .initialized = true}",
                cgen_aggregate_payload_type(owned->aggregate), owned->aggregate->id);
            owned->consumed = true;
        }
        fputs(", ", g->out); cgen_value_read_location(g, site, site->span); fputs(");\n", g->out);
        return;
    }
    const char *copy = cgen_aggregate_root(target) == cgen_aggregate_root(source) ||
        cgen_aggregate_root(target)->reference || cgen_aggregate_root(source)->reference ? "memmove" : "memcpy";
    fprintf(g->out, "%s(euc_a_%zu, euc_a_%zu, ", copy, target->id, source->id);
    cgen_array_count(g, &target->layout);
    fprintf(g->out, " * sizeof euc_a_%zu[0]);\n", target->id);
    if (!cgen_element_flags(g, cgen_array_element_type(g, &source->layout))) return;
    if (!value.has_flags) {
        size_t index = ++g->serial;
        fprintf(g->out, "for (size_t euc_index_%zu = 0; euc_index_%zu < ", index, index);
        cgen_array_flag_count(g, &target->layout);
        fprintf(g->out, "; ++euc_index_%zu) euc_ai_%zu[euc_index_%zu] = true;\n", index, target->id, index);
    } else {
        fprintf(g->out, "%s(euc_ai_%zu, euc_ai_%zu, ", copy, target->id, source->id);
        cgen_array_flag_count(g, &target->layout);
        fprintf(g->out, " * sizeof euc_ai_%zu[0]);\n", target->id);
    }
}

void cgen_value_copy(Generator *g, ValuePlace target, ValueOperand source)
{
    if (g->failed) return;
    if (target.kind == VALUE_AGGREGATE) { aggregate_copy(g, target, source.place, source.site, source.borrowed); return; }
    Variable *scalar = target.storage.scalar;
    AstNode *site = source.site ? source.site : g->reference_site ? g->reference_site : scalar ? scalar->site : NULL;
    bool nil = scalar && scalar->type.kind == TYPE_POINTER && source.site &&
        constant_evaluate(source.site, &g->context->diagnostics).kind == CONSTANT_NIL;
    if (!target.inline_field && scalar->type.kind == TYPE_POINTER && !source.is_literal && !nil &&
        !g->value_read_handled && cgen_checks_enabled(g, site)) {
        AstNode name = {.kind = AST_NAME, .symbol = scalar->symbol,
            .scope = scalar->symbol ? scalar->symbol->scope : NULL,
            .span = scalar->site ? scalar->site->span : scalar->symbol ? scalar->symbol->span : g->context->program->span};
        Variable *collection = cgen_pointer_collection_storage(g, scalar, scalar->type, &name);
        if (g->failed) return;
        fputs("euc_collection_require_identity(", g->out);
        cgen_pointer_type_identity(g, scalar, collection);
        fprintf(g->out, ", euc_t_%zu, ", source.temporary); cgen_location(g, source.site ? source.site->span : name.span);
        fputs(");\n", g->out);
    }
    /* Shared definition bindings own their reference independently of a
     * surrounding borrowed payload snapshot. */
    if (!target.inline_field && (!g->borrowed_values || scalar->shared) && cgen_tracked_pointer(g, scalar->type)) {
        ValueCleanup *owned = source.is_literal || source.borrowed ? NULL : cgen_owned_temporary(g, source.temporary);
        fputs("euc_collection_pointer_store_checked(", g->out);
        if (scalar->runtime_value) fprintf(g->out, "euc_field_%zu", scalar->runtime_value);
        else {
            fputs("(EucRecordValue){.data = ", g->out); cgen_variable_address(g, scalar);
            if (target.has_flags) {
                fputs(", .flags = ", g->out); initialization_address(g, scalar);
                /* A null flag address denotes an already initialized slot. */
                if (target.initialized) fputs(", .initialized = true", g->out);
                else if (scalar->reference || (!scalar->global && scalar->owner != g->current)) {
                    fputs(", .initialized = ", g->out); initialization_address(g, scalar); fputs(" == NULL", g->out);
                }
            }
            else fputs(", .initialized = true", g->out);
            fputc('}', g->out);
        }
        fputs(", ", g->out);
        if (source.is_literal) cgen_literal(g, source.literal); else fprintf(g->out, "euc_t_%zu", source.temporary);
        if (owned) fprintf(g->out, ", &euc_t_%zu, ", source.temporary); else fputs(", NULL, ", g->out);
        cgen_reference_checking(g, site); fputs(", ", g->out);
        cgen_location(g, source.site ? source.site->span : scalar->site ? scalar->site->span :
            scalar->symbol ? scalar->symbol->span : g->context->program->span);
        fputs(");\n", g->out); cgen_set_initialized(g, scalar);
        if (owned) owned->consumed = true;
        return;
    }
    if (!target.inline_field && scalar->runtime_value) {
        if (scalar->type.kind == TYPE_POINTER) {
            fprintf(g->out, "euc_record_pointer_write(euc_field_%zu, ", scalar->runtime_value);
            if (source.is_literal) cgen_literal(g, source.literal); else fprintf(g->out, "euc_t_%zu", source.temporary);
            fputs(", ", g->out); cgen_location(g, scalar->site->span); fputs(");\n", g->out); return;
        }
        if (scalar->type.kind == TYPE_SET) {
            fprintf(g->out, "euc_record_set_write(euc_field_%zu, &", scalar->runtime_value);
            if (source.is_literal) cgen_literal(g, source.literal);
            else fprintf(g->out, "euc_t_%zu", source.temporary);
            fputs(", ", g->out); cgen_location(g, scalar->site->span); fputs(");\n", g->out); return;
        }
        fprintf(g->out, "euc_record_scalar_write_checked(euc_field_%zu, ", scalar->runtime_value);
        if (source.is_literal) cgen_record_ordinal(g, source.literal);
        else {
            fprintf(g->out, "(EucRecordOrdinal){");
            if (cgen_wide(scalar->type) && !scalar->is_unsigned)
                fprintf(g->out, "euc_t_%zu < 0 ? UINT64_C(0) - (uint64_t)euc_t_%zu : (uint64_t)euc_t_%zu, euc_t_%zu < 0",
                    source.temporary, source.temporary, source.temporary, source.temporary);
            else if (scalar->type.kind == TYPE_REAL) fprintf(g->out, "euc_real_bits(euc_t_%zu), false", source.temporary);
            else fprintf(g->out, "(uint64_t)euc_t_%zu, false", source.temporary);
            fputc('}', g->out);
        }
        fputs(", ", g->out); cgen_checking_location(g, source.site ? source.site : scalar->site, scalar->site->span); fputs(");\n", g->out);
        return;
    }
    if (target.inline_field) fprintf(g->out, "value->euc_f_%zu", target.inline_field->slot);
    else cgen_variable_value(g, target.storage.scalar);
    fputs(" = ", g->out);
    if (source.is_literal) cgen_literal(g, source.literal);
    else fprintf(g->out, "euc_t_%zu", source.temporary);
    fputs(";\n", g->out);
    if (target.inline_field) fprintf(g->out, "flags[(size_t)%zu] = true;\n", target.inline_field->index);
    else cgen_set_initialized(g, target.storage.scalar);
}

/* Assignment and return store into an existing place. Evaluate the source
 * only after locating the destination, then share conversions and readiness. */
void cgen_value_assign(Generator *g, ValuePlace target, AstNode *source)
{
    if (target.kind == VALUE_AGGREGATE) {
        AggregateStorage *value = cgen_aggregate_value(g, source);
        if (!value) return;
        ValuePlace provided = cgen_aggregate_place(g, value);
        if (!value_compatible(g, target, provided, source, VALUE_ASSIGNMENT)) return;
        cgen_value_ready(g, provided, source, VALUE_READ);
        cgen_value_copy(g, target, (ValueOperand){.place = provided, .site = source});
        cgen_check_written_value(g, target, source->span);
        return;
    }
    ScalarResult evaluated = cgen_expression_value(g, source);
    cgen_check_scalar_type_arguments(g, target.storage.scalar->symbol ?
        semantic_declaration_type_syntax(target.storage.scalar->symbol->declaration) :
        semantic_value_type_syntax(target.storage.scalar->site), source,
        target.storage.scalar, evaluated.source, source);
    size_t value = evaluated.value;
    ExpressionType type = target.type.semantic;
    AstNode destination = {.kind = AST_NAME, .symbol = target.storage.scalar->symbol, .scope = source->scope, .span = source->span};
    cgen_check_pointer_value_types(g, type, target.storage.scalar->site ? target.storage.scalar->site : &destination,
        semantic_expression_type(g->context, source), source, NULL, 0, evaluated.pointer_identity);
    if (cgen_wide(type)) value = cgen_convert(g, value, g->last_unsigned, target.type.is_unsigned, source);
    cgen_check_storage_range(g, target.storage.scalar, value, source);
    cgen_value_copy(g, target, (ValueOperand){.temporary = value, .site = source});
    cgen_check_written_value(g, target, source->span);
    cgen_release_scalar_profile(g, evaluated.source, source->span);
}

void cgen_array_copy(Generator *g, AggregateStorage *target, AggregateStorage *source, AstNode *site)
{
    cgen_value_copy(g, cgen_aggregate_place(g, target), (ValueOperand){.place = cgen_aggregate_place(g, source), .site = site});
}

size_t cgen_array_comparison(Generator *g, AstNode *node)
{
    AggregateStorage *left = cgen_aggregate_value(g, node->as.binary.left);
    AggregateStorage *right = cgen_aggregate_value(g, node->as.binary.right);
    if (!left || !right || !cgen_array_compatible_mode(g, left, right, node->as.binary.right, VALUE_COMPARISON)) return 0;
    cgen_array_ready(g, left, node->as.binary.left);
    cgen_array_ready(g, right, node->as.binary.right);
    if (cgen_array_module_namespace(g, cgen_array_element_type(g, &left->layout))) return cgen_module_array_comparison(g, left, right, node);

    RecordLayout *left_record = cgen_array_element_type(g, &left->layout).kind == TYPE_RECORD ?
        cgen_record_layout(g, cgen_array_element_type(g, &left->layout), node) : NULL;
    RecordLayout *right_record = cgen_array_element_type(g, &right->layout).kind == TYPE_RECORD ?
        cgen_record_layout(g, cgen_array_element_type(g, &right->layout), node) : NULL;
    bool different_records = left_record && right_record &&
        (left_record->canonical ? left_record->canonical : left_record) !=
        (right_record->canonical ? right_record->canonical : right_record);
    if (different_records || cgen_runtime_aggregate(g, left) || cgen_runtime_aggregate(g, right)) {
        AggregateStorage a = cgen_aggregate_runtime_view(g, left, node), b = cgen_aggregate_runtime_view(g, right, node);
        size_t id = ++g->serial;
        fprintf(g->out, "const bool euc_t_%zu = %seuc_record_value_equal_checked(", id,
            node->as.binary.op == AST_EQUAL ? "" : "!");
        cgen_record_value_expression(g, &a); fputs(", ", g->out); cgen_record_value_expression(g, &b);
        fputs(", ", g->out); cgen_value_read_location(g, node, node->span); fputs(");\n", g->out);
        return id;
    }
    if (cgen_array_element_type(g, &left->layout).kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &left->layout), node);
        size_t id = ++g->serial, index = ++g->serial;
        bool equal = node->as.binary.op == AST_EQUAL;
        fprintf(g->out, "bool euc_t_%zu = %s;\n", id, equal ? "true" : "false");
        if (record->flags && (left->layout.dynamic || left->layout.count)) {
            fprintf(g->out, "for (size_t euc_index_%zu = 0; euc_index_%zu < ", index, index);
            cgen_array_count(g, &left->layout);
            fprintf(g->out, "; ++euc_index_%zu) {\nif (", index);
            RecordLayout *native = record->canonical ? record->canonical : record;
            fprintf(g->out, "!euc_record_equal_%zu(&euc_a_%zu[euc_index_%zu], &euc_a_%zu[euc_index_%zu])",
                native->id, left->id, index, right->id, index);
            fprintf(g->out, ") { euc_t_%zu = %s; break; }\n}\n", id, equal ? "false" : "true");
        }
        return id;
    }
    size_t id = ++g->serial;
    fprintf(g->out, "const bool euc_t_%zu = memcmp(euc_a_%zu, euc_a_%zu, ", id, left->id, right->id);
    cgen_array_count(g, &left->layout);
    fprintf(g->out, " * sizeof euc_a_%zu[0]) %s 0;\n", left->id, node->as.binary.op == AST_EQUAL ? "==" : "!=");
    return id;
}

static void overlap_failure(Generator *g, AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    cgen_error_report(g, site, section, message);
    if (previous.file_name)
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, previous, "%s", note);
}

static void finish_overlap_guard(Generator *g, AstNode *site, const char *message)
{
    fputs(") euc_check_fail(", g->out);
    cgen_location(g, site->span);
    fputs(", ", g->out);
    cgen_quoted(g->out, message);
    fputs(");\n", g->out);
}

static void aggregate_byte_count(Generator *g, AggregateStorage *value)
{
    cgen_array_count(g, &value->layout);
    fputs(" * ", g->out);
    cgen_storage_element_size(g, value);
}

void cgen_check_array_overlap(Generator *g, AggregateStorage *a, AggregateStorage *b,
                                 AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    if ((!a->layout.dynamic && !a->layout.count) || (!b->layout.dynamic && !b->layout.count) ||
        semantic_scalar_type_equality(g->context, cgen_array_element_type(g, &a->layout), cgen_array_element_type(g, &b->layout)) == SCALAR_TYPES_DIFFERENT)
        return;
    bool dynamic = a->layout.dynamic || b->layout.dynamic || cgen_runtime_aggregate(g, a) || cgen_runtime_aggregate(g, b);
    if (!dynamic && cgen_aggregate_root(a) == cgen_aggregate_root(b) && cgen_known_array_offset(a) && cgen_known_array_offset(b)) {
        if (a->offset < b->offset + b->layout.count && b->offset < a->offset + a->layout.count)
            overlap_failure(g, site, previous, section, message, note);
    } else if (cgen_checks_enabled(g, site) && (cgen_aggregate_root(a) == cgen_aggregate_root(b) || cgen_aggregate_root(a)->reference || cgen_aggregate_root(b)->reference)) {
        fputs("if (EUC_CHECKS) if (", g->out);
        if (dynamic) {
            cgen_array_count(g, &a->layout);
            fputs(" != 0 && ", g->out);
            cgen_array_count(g, &b->layout);
            fputs(" != 0 && (", g->out);
        }
        fprintf(g->out, "(uintptr_t)(const void *)euc_a_%zu - (uintptr_t)(const void *)euc_a_%zu < ", a->id, b->id);
        aggregate_byte_count(g, b);
        fprintf(g->out, " || (uintptr_t)(const void *)euc_a_%zu - (uintptr_t)(const void *)euc_a_%zu < ", b->id, a->id);
        aggregate_byte_count(g, a);
        if (dynamic) fputs(")", g->out);
        finish_overlap_guard(g, site, message);
    }
}

void cgen_check_array_scalar_overlap(Generator *g, AggregateStorage *array, Variable *scalar,
                                       AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    if ((!array->layout.dynamic && !array->layout.count) ||
        semantic_scalar_type_equality(g->context, cgen_array_element_type(g, &array->layout), scalar->type) == SCALAR_TYPES_DIFFERENT)
        return;
    if (scalar->array == cgen_aggregate_root(array) && cgen_known_array_offset(array)) {
        if (!array->view) { overlap_failure(g, site, previous, section, message, note); return; }
        if (scalar->index_known) {
            size_t offset = (size_t)scalar->element_index.magnitude;
            if (offset >= array->offset && offset - array->offset < array->layout.count)
                overlap_failure(g, site, previous, section, message, note);
            return;
        }
    }
    if (cgen_checks_enabled(g, site) && scalar->reference && (scalar->array == cgen_aggregate_root(array) || !scalar->array ||
        cgen_aggregate_root(array)->reference || scalar->array->reference)) {
        fputs("if (EUC_CHECKS) if ((uintptr_t)(const void *)", g->out);
        cgen_variable_address(g, scalar);
        fprintf(g->out, " - (uintptr_t)(const void *)euc_a_%zu < ", array->id);
        aggregate_byte_count(g, array);
        finish_overlap_guard(g, site, message);
    }
}

static AstNode *array_literal_source(AstNode *value)
{
    if ((value->kind == AST_NAME || value->kind == AST_SELECT) && constant_array_type(value)) {
        AstNode *source = constant_array_initializer(value);
        if (source) return source;
    }
    return value;
}

static ArrayLayout *singleton_array_layout(Generator *g, ArrayLayout *layout,
                                            ArrayLayout *source, unsigned grouping, bool runtime)
{
    while (grouping-- && layout->child && (layout->length == 1 || (runtime && layout->dynamic))) {
        layout = layout->child;
        if (!runtime) {
            if (cgen_same_array_layout(g, layout, source)) return layout;
            continue;
        }
        if (cgen_possible_array_layout(g, layout, source)) return layout;
    }
    return NULL;
}

static bool array_literal_scalar(Generator *g, ArrayLayout *layout, AstNode *item)
{
    if (!semantic_check_scalar_assignment(g->context, layout->element_syntax, item, item)) {
        g->failed = true; return false;
    }
    ConstantValue component = constant_evaluate(item, &g->context->diagnostics);
    if (!cgen_native_constant_matches(g, cgen_array_element_type(g, layout), component)) {
        cgen_error(g, item, "array constant requires known scalar components of its element type"); return false;
    }
    switch (cgen_scalar_constant_bounds(g, cgen_array_element_type(g, layout), layout->is_unsigned, component)) {
    case SCALAR_CONSTANT_VALID: break;
    case SCALAR_CONSTANT_NATIVE_LIMIT:
        cgen_error(g, item, "array constant component is outside the native element domain");
        return false;
    case SCALAR_CONSTANT_UNKNOWN_RANGE:
        cgen_error(g, item, "C generation requires manifest array component bounds");
        return false;
    case SCALAR_CONSTANT_OUTSIDE_RANGE:
        cgen_error_report(g, item, cgen_array_element_type(g, layout).kind == TYPE_REAL ? REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
            "array constant component is outside the element subrange");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, cgen_array_element_type(g, layout).range->span,
                        "array element subrange is declared here");
        return false;
    }
    return !g->failed;
}

bool cgen_array_literal_values(Generator *g, ArrayLayout *layout, AstNode *value)
{
    return cgen_array_literal_values_mode(g, layout, value, 0, false);
}

static void literal_length_check(Generator *g, size_t id, bool described, size_t count,
    AstNode *value, bool text)
{
    if (!cgen_checks_enabled(g, value)) return;
    if (described) fprintf(g->out, "if (euc_literal_value_%zu.type->length", id);
    else fprintf(g->out, "if (euc_shape_%zu.length", id);
    fprintf(g->out, " != (size_t)%zu) euc_check_fail(", count);
    cgen_location(g, value->span); fputs(", ", g->out);
    cgen_quoted(g->out, text ? "String literal length does not match the destination array" :
        "array initializer component count does not match the runtime index domain");
    fputs(");\n", g->out);
}

static bool array_literal_values_mode_body(Generator *g, ArrayLayout *layout, AstNode *value,
    unsigned grouping, bool runtime_types)
{
    ConstantValue string = constant_evaluate(value, &g->context->diagnostics);
    if (string.kind == CONSTANT_STRING && layout->packed && !layout->child && cgen_array_element_type(g, layout).kind == TYPE_CHAR) {
        if (layout->index.kind != TYPE_INTEGER || !layout->index.range || cgen_array_element_type(g, layout).range ||
            (!layout->dynamic && (layout->lower.negative || layout->lower.magnitude != 1))) {
            cgen_error_report(g, value, REPORT_ARRAY_TYPES,
                "String literal requires a packed array indexed from 1 with unrestricted Char components");
            return false;
        }
        if (layout->dynamic) {
            if (cgen_checks_enabled(g, value)) {
                fprintf(g->out, "if (euc_compare_%s(", cgen_comparison(cgen_array_bound_unsigned(layout, false), false));
                cgen_array_bound(g, layout, false);
                fputs(", INT64_C(1)) != 0) euc_check_fail(", g->out);
                cgen_location(g, value->span);
                fputs(", \"String literal requires an array indexed from 1\");\n", g->out);
            }
            literal_length_check(g, layout->runtime_id, false, (size_t)string.magnitude, value, true);
        } else if (layout->length != string.magnitude) {
            cgen_error_report(g, value, REPORT_ARRAY_TYPES, "String literal length does not match the destination array");
            return false;
        }
        return true;
    }
    if (value->kind == AST_NAME || value->kind == AST_SELECT) {
        ExpressionType type = semantic_expression_type(g->context, value);
        if (type.kind == TYPE_ARRAY) {
            ArrayLayout source = {0};
            if (!cgen_array_layout(g, type, value, &source)) return false;
            if (!(runtime_types ? cgen_possible_array_layout(g, layout, &source) : cgen_same_array_layout(g, layout, &source))) {
                ArrayLayout *singleton = singleton_array_layout(g, layout, &source, value->parentheses, runtime_types);
                if (singleton) return cgen_array_literal_values_mode(g, singleton, value, 0, runtime_types);
                cgen_error_report(g, value, cgen_array_type_report_section(g, layout, &source),
                    "array constant component requires identical array types, including packing");
                return false;
            }
        }
        AstNode *source = array_literal_source(value);
        if (source != value) return cgen_array_literal_values_mode(g, layout, source, 0, runtime_types);
    }
    if (value->kind != AST_STRUCTURED_CONSTANT) {
        size_t depth = 1;
        for (ArrayLayout *child = layout->child; child; child = child->child) depth++;
        if (value->parentheses < depth + grouping) {
            cgen_error_report(g, value, REPORT_CONSTANTS_VARIABLES,
                "array constant requires a parenthesized initializer for each dimension");
            return false;
        }
    }
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *items = components.items;
    unsigned child_grouping = components.child_grouping;
    size_t count = 0;
    for (AstNode *item = items; item && !g->failed; item = cgen_literal_next(&components, item)) {
        count++;
        ConstantClass classification = constant_classify(item, &g->context->diagnostics);
        if (classification != CONSTANT_CLASS_MANIFEST) {
            cgen_error_report(g, item, semantic_constant_report_section(g->context, item,
                item->constant_state == 2 ? item->constant : (ConstantValue){0}, REPORT_CONSTANTS_VARIABLES),
                "C generation requires a known manifest array component"); return false;
        }
        if (layout->child) {
            if (!cgen_array_literal_values_mode(g, layout->child, item, child_grouping, runtime_types)) return false;
            continue;
        }
        if (cgen_array_element_type(g, layout).kind == TYPE_RECORD) {
            if (!cgen_record_literal_values_mode(g, cgen_record_layout(g, cgen_array_element_type(g, layout), item), item, child_grouping, runtime_types)) return false;
            continue;
        }
        if (!array_literal_scalar(g, layout, item)) return false;
    }
    if (layout->dynamic && !g->failed) {
        literal_length_check(g, layout->runtime_id, false, count, value, false);
    } else if (count != layout->length && !g->failed) {
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, value->span, REPORT_CONSTANTS_VARIABLES,
                        "array constant requires %zu component%s, found %zu", layout->length,
                        layout->length == 1 ? "" : "s", count);
        g->failed = true;
    }
    return !g->failed;
}

bool cgen_array_literal_values_mode(Generator *g, ArrayLayout *layout, AstNode *value,
    unsigned grouping, bool runtime_types)
{
    AstNode *saved = g->operation_site;
    if (!saved) g->operation_site = value;
    bool valid = array_literal_values_mode_body(g, layout, value, grouping, runtime_types);
    g->operation_site = saved;
    return valid;
}

/* A literal supplies manifest payloads; its destination type may still have
 * runtime bounds. Walk that frozen type before addressing each component. */

/* A closed tag is fixed at runtime. Only its selected arm constrains the
 * literal; manifestness is still checked by the compiler in every arm. */
static void runtime_literal_reject_report(Generator *g, AstNode *site, bool conditional,
    DiagnosticReportSection section, const char *message, RecordField *field)
{
    if (!conditional) { cgen_error_report(g, site, section, message); return; }
    if (!cgen_checks_enabled(g, site)) return;
    fputs(field ? "euc_record_field_fail(" : "euc_check_fail(", g->out);
    cgen_location(g, site->span); fputs(", ", g->out); cgen_quoted(g->out, message);
    if (field) {
        fputs(", ", g->out); cgen_quoted(g->out, field->component->name->symbol->name);
        fputs(", ", g->out); cgen_location(g, field->component->name->span);
    }
    fputs(");\n", g->out);
}

static void runtime_literal_reject(Generator *g, AstNode *site, bool conditional,
    const char *message, RecordField *field)
{
    runtime_literal_reject_report(g, site, conditional, REPORT_NONE, message, field);
}

static bool runtime_literal_component(Generator *g, ArrayLayout *array,
                                       RecordField *field, AstNode *item,
                                       bool conditional)
{
    if (!conditional) return field ? cgen_record_literal_scalar(g, field, item) : array_literal_scalar(g, array, item);
    ConstantClass classification = constant_classify(item, &g->context->diagnostics);
    if (classification != CONSTANT_CLASS_MANIFEST) {
        ConstantValue known = item->constant_state == 2 ? item->constant : (ConstantValue){0};
        DiagnosticReportSection section = classification == CONSTANT_CLASS_FIXED || classification == CONSTANT_CLASS_VARIABLE ?
            semantic_constant_report_section(g->context, item, known, REPORT_CONSTANTS_VARIABLES) : REPORT_NONE;
        cgen_error_report(g, item, section, "structured constant requires a manifest component"); return false;
    }
    ExpressionType expected = field ? field->component->type : cgen_array_element_type(g, array);
    if (!cgen_native_constant_matches(g, expected, constant_evaluate(item, &g->context->diagnostics))) {
        char message[160];
        snprintf(message, sizeof(message), "structured constant requires a %s component in the active variant",
            expression_type_name(expected));
        runtime_literal_reject(g, item, true, message, field);
        return false;
    }
    /* Frozen descriptors check native domains and dynamic subranges on write;
     * type-defined constants are compared to their already checked value. */
    return true;
}

static void runtime_literal_scalar(Generator *g, size_t destination, ConstantValue value,
                                    AstNode *site, RecordField *constant)
{
    if (constant && !cgen_checks_enabled(g, site)) return;
    if (value.kind == CONSTANT_NIL) {
        if (constant) {
            fprintf(g->out, "if (EUC_CHECKS) if (euc_record_pointer_value(euc_literal_value_%zu, ", destination);
            cgen_location(g, site->span); fputs(") != NULL", g->out); record_literal_failure(g, constant, site);
        } else {
            fprintf(g->out, "euc_record_pointer_write(euc_literal_value_%zu, NULL, ", destination);
            cgen_location(g, site->span); fputs(");\n", g->out);
        }
        return;
    }
    if (value.kind == CONSTANT_SET) {
        size_t id = ++g->serial;
        SetLayout *set = cgen_set_layout(g, (ExpressionType){.kind = TYPE_SET, .identity = value.set->type});
        if (!set) return;
        fprintf(g->out, "const %s euc_t_%zu = ", set->native_name, id); cgen_literal(g, value); fputs(";\n", g->out);
        if (constant) {
            size_t actual = ++g->serial;
            fprintf(g->out, "%s euc_t_%zu; euc_record_set_read(euc_literal_value_%zu, &euc_t_%zu, ",
                set->native_name, actual, destination, actual);
            cgen_location(g, site->span); fputs(");\n", g->out);
            fprintf(g->out, "if (EUC_CHECKS) if (!euc_set_equal(euc_t_%zu.words, euc_t_%zu.words, (size_t)%zu)",
                id, actual, set->domain.bits); record_literal_failure(g, constant, site);
        } else {
            fprintf(g->out, "euc_record_set_write(euc_literal_value_%zu, &euc_t_%zu, ", destination, id);
            cgen_location(g, site->span); fputs(");\n", g->out);
        }
        return;
    }
    if (constant) {
        fprintf(g->out, "if (EUC_CHECKS) if (euc_record_ordinal_compare(euc_record_scalar_read(euc_literal_value_%zu, ", destination);
        cgen_location(g, site->span); fputs("), ", g->out); cgen_record_ordinal(g, value);
        fputs(") != 0", g->out); record_literal_failure(g, constant, site);
    } else {
        fprintf(g->out, "euc_record_scalar_write_checked(euc_literal_value_%zu, ", destination);
        cgen_record_ordinal(g, value); fputs(", ", g->out); cgen_checking_location(g, site, site->span); fputs(");\n", g->out);
    }
}

static size_t runtime_literal_element(Generator *g, size_t array, size_t position)
{
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_literal_value_%zu = euc_literal_value_%zu;\n"
        "euc_literal_value_%zu.type = euc_literal_value_%zu.type->element;\n"
        "euc_literal_value_%zu.data = (unsigned char *)euc_literal_value_%zu.data + (size_t)%zu * euc_literal_value_%zu.type->stride;\n"
        "euc_literal_value_%zu.flags = euc_literal_value_%zu.flags ? euc_literal_value_%zu.flags + (size_t)%zu * euc_literal_value_%zu.type->flags : NULL;\n"
        "(void)euc_literal_value_%zu;\n",
        id, array, id, array, id, array, position, array, id, array, array, position, id, id);
    return id;
}

static void runtime_literal_array(Generator *g, ArrayLayout *array, AstNode *value,
                                   unsigned grouping, size_t destination, RecordField *constant, bool conditional)
{
    ConstantValue string = constant_evaluate(value, &g->context->diagnostics);
    bool text = string.kind == CONSTANT_STRING && array->packed && !array->child && cgen_array_element_type(g, array).kind == TYPE_CHAR;
    if (text) {
        if (array->index.kind != TYPE_INTEGER || !array->index.range || cgen_array_element_type(g, array).range) {
            runtime_literal_reject_report(g, value, conditional, REPORT_ARRAY_TYPES,
                "String literal requires a packed array indexed from 1 with unrestricted Char components", constant); return;
        }
        if (cgen_checks_enabled(g, value)) {
            fprintf(g->out, "if (EUC_CHECKS) if (euc_record_ordinal_compare(euc_literal_value_%zu.type->lower, (EucRecordOrdinal){1, false}) != 0) euc_check_fail(", destination);
            cgen_location(g, value->span); fputs(", \"String literal requires an array indexed from 1\");\n", g->out);
        }
    } else {
        if (value->kind == AST_NAME || value->kind == AST_SELECT) {
            ExpressionType type = semantic_expression_type(g->context, value);
            if (type.kind == TYPE_ARRAY) {
                ArrayLayout source = {0};
                if (!cgen_array_layout(g, type, value, &source)) return;
                if (!cgen_possible_array_layout(g, array, &source)) {
                    ArrayLayout *singleton = singleton_array_layout(g, array, &source, value->parentheses, true);
                    if (singleton) {
                        for (ArrayLayout *level = array; level != singleton; level = level->child) {
                            literal_length_check(g, destination, true, 1, value, false);
                            destination = runtime_literal_element(g, destination, 0);
                        }
                        runtime_literal_array(g, singleton, value, 0, destination, constant, conditional); return;
                    }
                    runtime_literal_reject_report(g, value, conditional, cgen_array_type_report_section(g, array, &source),
                        "array constant component requires identical array types, including packing", constant); return;
                }
            }
            if (type.kind == TYPE_ARRAY) {
                AggregateStorage *source = cgen_aggregate_value(g, value);
                if (!source) return;
                RecordEmission emission = cgen_record_emission_begin(g, false);
                size_t actual = cgen_record_component_type(g, type, source->layout.is_unsigned, &source->layout, value, &emission.types,
                    cgen_aggregate_payload_type(source));
                g->emit_type_environment = emission.previous_environment;
                fprintf(g->out, "euc_record_require_type_checked(euc_literal_value_%zu.type, &euc_rt_%zu, ", destination, actual);
                cgen_checking_location(g, value, value->span); fputs(");\n", g->out);
                cgen_record_emission_end(g, &emission);
            }
            AstNode *source = array_literal_source(value);
            if (source != value) { runtime_literal_array(g, array, source, 0, destination, constant, conditional); return; }
        }
        if (value->kind != AST_STRUCTURED_CONSTANT) {
            size_t depth = 1;
            for (ArrayLayout *child = array->child; child; child = child->child) depth++;
            if (value->parentheses < depth + grouping) {
                runtime_literal_reject_report(g, value, conditional, REPORT_CONSTANTS_VARIABLES,
                    "array constant requires a parenthesized initializer for each dimension", constant); return;
            }
        }
    }
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *items = components.items;
    size_t count = text ? (size_t)string.magnitude : cgen_literal_count(&components);
    if (!conditional && !array->dynamic && count != array->length) {
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, value->span, REPORT_CONSTANTS_VARIABLES,
            "array constant requires %zu component%s, found %zu", array->length, array->length == 1 ? "" : "s", count);
        g->failed = true; return;
    }
    literal_length_check(g, destination, true, count, value, text);
    if (text) {
        size_t offset = 0, position = 0;
        uint32_t scalar;
        while (constant_string_next(string, &offset, &scalar)) {
            size_t element = runtime_literal_element(g, destination, position++);
            runtime_literal_scalar(g, element, (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = scalar}, value, constant);
        }
        return;
    }
    size_t position = 0;
    unsigned child_grouping = components.child_grouping;
    for (AstNode *item = items; item && !g->failed; item = cgen_literal_next(&components, item)) {
        if (constant_classify(item, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
            cgen_error_report(g, item, semantic_constant_report_section(g->context, item,
                item->constant_state == 2 ? item->constant : (ConstantValue){0}, REPORT_CONSTANTS_VARIABLES),
                "C generation requires a known manifest array component"); return;
        }
        size_t element = runtime_literal_element(g, destination, position++);
        if (array->child || cgen_array_element_type(g, array).kind == TYPE_RECORD)
            runtime_literal_walk(g, array->child ? (ExpressionType){.kind = TYPE_ARRAY} : cgen_array_element_type(g, array),
                array->child, item, child_grouping, element, constant, conditional);
        else if (runtime_literal_component(g, array, NULL, item, conditional))
            runtime_literal_scalar(g, element, constant_evaluate(item, &g->context->diagnostics), item, constant);
    }
}

static void runtime_literal_walk(Generator *g, ExpressionType type, ArrayLayout *array,
                                  AstNode *value, unsigned grouping, size_t destination,
                                  RecordField *constant, bool conditional)
{
    if (type.kind == TYPE_ARRAY) {
        runtime_literal_array(g, array, value, grouping, destination, constant, conditional); return;
    }
    RecordLayout *record = cgen_record_layout(g, type, value);
    if (!record) return;
    if (record->definition->parameter && !record->definition->active_variant) {
        if (constant_classify(value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
            ExpressionType actual = semantic_expression_type(g->context, value);
            bool literal = value->kind == AST_STRUCTURED_CONSTANT || (value->parentheses && actual.kind != TYPE_RECORD);
            cgen_error_report(g, value, literal ? semantic_constant_report_section(g->context, value,
                value->constant_state == 2 ? value->constant : (ConstantValue){0}, REPORT_CONSTANTS_VARIABLES) : REPORT_NONE,
                "structured constant requires manifest components"); return;
        }
        fprintf(g->out, "switch (euc_literal_value_%zu.type->variant_index) {\n", destination);
        for (RecordAlternative *arm = record->definition->alternatives; arm && !g->failed;) {
            RecordAlternative *next = arm->next;
            while (next && next->shape == arm->shape) next = next->next;
            size_t index = 1;
            for (AstNode *node = record->definition->variant->as.variant.arms;
                 node && node != arm->arm; node = node->next) index++;
            fprintf(g->out, "case %zu: {\n", index);
            runtime_literal_walk(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape},
                NULL, value, grouping, destination, constant, true);
            fputs("break;\n}\n", g->out);
            arm = next;
        }
        fputs("default: euc_check_fail(", g->out); cgen_location(g, value->span);
        fputs(", \"record literal has no concrete alternative\");\n}\n", g->out);
        return;
    }
    if (record->definition->any) {
        ExpressionType actual = semantic_expression_type(g->context, value);
        if ((value->kind == AST_NAME || value->kind == AST_SELECT) && actual.kind == TYPE_RECORD && !constant) {
            AggregateStorage *source = cgen_aggregate_value(g, value);
            if (!source) return;
            RecordLayout *provided = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), value);
            if (!cgen_record_fields_match(g, record, provided, RECORD_ASSIGNABLE)) {
                runtime_literal_reject_report(g, value, conditional,
                    provided && record->packed != provided->packed ? REPORT_TYPE_COMPATIBILITY : REPORT_NONE,
                    "record constant component requires an assignable variant record type", constant); return;
            }
            AggregateStorage typed = cgen_record_typed_view(g, source, value);
            cgen_array_ready(g, source, value);
            fprintf(g->out, "euc_record_value_snapshot_checked(euc_literal_value_%zu, ", destination);
            cgen_record_value_expression(g, &typed); fputs(", ", g->out); cgen_value_read_location(g, value, value->span); fputs(");\n", g->out);
            return;
        }
        AstNode *default_value = record->definition->variant->as.variant.default_value;
        if (!default_value) {
            bool literal = value->kind == AST_STRUCTURED_CONSTANT ||
                (value->parentheses > grouping && actual.kind != TYPE_RECORD && actual.kind != TYPE_REAL &&
                 actual.kind != TYPE_UNKNOWN && actual.kind != TYPE_ERROR);
            runtime_literal_reject_report(g, value, conditional, literal ? REPORT_RECORD_TYPES : REPORT_NONE,
                "record constant with an any tag requires a default variant or a typed record value", constant); return;
        }
        ConstantValue tag = constant_evaluate(default_value, &g->context->diagnostics);
        RecordAlternative *selected = record_model_select_variant(record->definition, tag).alternative;
        if (!selected) { cgen_error(g, value, "record default tag does not select a concrete alternative"); return; }
        size_t id = ++g->serial;
        if (!constant) {
            fprintf(g->out, "euc_record_variant_default(euc_literal_value_%zu, ", destination);
            cgen_location(g, value->span); fputs(");\n", g->out);
        }
        fprintf(g->out, "EucRecordType euc_literal_variant_%zu; EucRecordConstant euc_literal_tag_%zu;\n"
            "EucRecordValue euc_literal_value_%zu = euc_record_variant_view(euc_literal_value_%zu, "
            "&euc_literal_variant_%zu, &euc_literal_tag_%zu, ", id, id, id, destination, id, id);
        cgen_location(g, value->span); fputs(");\n", g->out);
        runtime_literal_walk(g, (ExpressionType){.kind = TYPE_RECORD, .identity = selected->shape}, NULL, value, grouping, id, constant, conditional);
        return;
    }
    value = cgen_record_literal_initializer(g, record, value, &grouping);
    if (value->kind != AST_STRUCTURED_CONSTANT && value->parentheses <= grouping) {
        runtime_literal_reject_report(g, value, conditional, REPORT_CONSTANTS_VARIABLES,
            "record constant requires a parenthesized initializer for each record level", constant); return;
    }
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *items = components.items;
    size_t count = cgen_literal_count(&components);
    if (count != record->definition->count) {
        if (conditional) {
            char message[160];
            snprintf(message, sizeof(message),
                "record constant component count does not match its active variant (expected %zu, found %zu)",
                record->definition->count, count);
            runtime_literal_reject(g, value, true, message, constant);
            return;
        }
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, value->span, REPORT_CONSTANTS_VARIABLES,
            "record constant component count does not match its field count (expected %zu, found %zu)", record->definition->count, count);
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, record->definition->syntax->span, "record type is defined here");
        g->failed = true; return;
    }
    unsigned child_grouping = components.child_grouping;
    size_t index = 0;
    AstNode *item = items;
    for (RecordField *field = record->fields; field && !g->failed; field = field->next, index++,
         item = cgen_literal_next(&components, item)) {
        if (!conditional && field->component->is_constant && field->array &&
            !field->runtime_constant && field->initial_data &&
            !cgen_record_literal_constant(g, field, item, child_grouping, true)) return;
        size_t id = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_literal_value_%zu = euc_record_field_view(euc_literal_value_%zu, (size_t)%zu, ", id, destination, index);
        cgen_location(g, item->span); fprintf(g->out, ");\n(void)euc_literal_value_%zu;\n", id);
        RecordField *owner = constant ? constant : field->component->is_constant ? field : NULL;
        if (field->array)
            runtime_literal_walk(g, field->component->type,
                field->component->type.kind == TYPE_ARRAY ? field->array : NULL, item, child_grouping, id, owner, conditional);
        else if (runtime_literal_component(g, NULL, field, item, conditional))
            runtime_literal_scalar(g, id, constant_evaluate(item, &g->context->diagnostics), item, owner);
    }
}

static void runtime_aggregate_literal(Generator *g, AggregateStorage *storage, AstNode *value)
{
    g->uses_record_runtime = true;
    AstNode *declaration = storage->symbol ? storage->symbol->declaration : NULL;
    AstNode *site = declaration && declaration->as.declaration.type ? declaration->as.declaration.type : value;
    AggregateStorage view = cgen_aggregate_runtime_view(g, storage, site);
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_literal_value_%zu = ", id);
    cgen_record_value_expression(g, &view);
    fprintf(g->out, ";\n(void)euc_literal_value_%zu;\n", id);
    AstNode *saved = g->operation_site;
    if (!saved) g->operation_site = value;
    runtime_literal_walk(g, storage->layout.index.kind == TYPE_UNKNOWN ? cgen_array_element_type(g, &storage->layout) :
        (ExpressionType){.kind = TYPE_ARRAY}, storage->layout.index.kind == TYPE_UNKNOWN ? NULL : &storage->layout,
        value, 0, id, NULL, false);
    g->operation_site = saved;
}

void cgen_array_literal_data(Generator *g, ArrayLayout *layout, AstNode *value,
                               size_t id, bool assignments, size_t *index)
{
    ConstantValue string = constant_evaluate(value, &g->context->diagnostics);
    if (string.kind == CONSTANT_STRING && !layout->child && cgen_array_element_type(g, layout).kind == TYPE_CHAR) {
        size_t offset = 0;
        uint32_t scalar;
        while (constant_string_next(string, &offset, &scalar)) {
            if (assignments) fprintf(g->out, "euc_a_%zu[%zu] = UINT32_C(%u); euc_ai_%zu[%zu] = true;\n",
                    id, *index, scalar, id, *index);
            else fprintf(g->out, "%sUINT32_C(%u)", *index ? ", " : "", scalar);
            (*index)++;
        }
        return;
    }
    if ((value->kind == AST_NAME || value->kind == AST_SELECT) && layout->child && value->parentheses) {
        ExpressionType type = semantic_expression_type(g->context, value);
        if (type.kind == TYPE_ARRAY) {
            ArrayLayout source = {0};
            if (!cgen_array_layout(g, type, value, &source)) return;
            ArrayLayout *singleton = !cgen_same_array_layout(g, layout, &source) ?
                singleton_array_layout(g, layout, &source, value->parentheses, true) : NULL;
            if (singleton) {
                cgen_array_literal_data(g, singleton, value, id, assignments, index);
                return;
            }
        }
    }
    AstNode *source = array_literal_source(value);
    if (source != value) {
        cgen_array_literal_data(g, layout, source, id, assignments, index);
        return;
    }
    LiteralSequence components = cgen_literal_sequence(value, 0);
    AstNode *items = components.items;
    for (AstNode *item = items; item; item = cgen_literal_next(&components, item)) {
        if (layout->child) cgen_array_literal_data(g, layout->child, item, id, assignments, index);
        else if (cgen_array_element_type(g, layout).kind == TYPE_RECORD) {
            if (assignments) fprintf(g->out, "euc_a_%zu[%zu] = (%s)", id, *index, cgen_native_ctype(g, cgen_array_element_type(g, layout), false));
            else if (*index) fputs(", ", g->out);
            cgen_record_literal_data(g, cgen_record_layout(g, cgen_array_element_type(g, layout), item), item);
            if (assignments) {
                fputs(";\n", g->out);
                for (size_t field = 0; field < cgen_element_flags(g, cgen_array_element_type(g, layout)); field++)
                    fprintf(g->out, "euc_ai_%zu[%zu] = true;\n", id, *index * cgen_element_flags(g, cgen_array_element_type(g, layout)) + field);
            }
            (*index)++;
        } else {
            if (assignments) fprintf(g->out, "euc_a_%zu[%zu] = ", id, *index);
            else if (*index) fputs(", ", g->out);
            cgen_literal(g, constant_evaluate(item, &g->context->diagnostics));
            if (assignments) fprintf(g->out, "; euc_ai_%zu[%zu] = true;\n", id, *index);
            (*index)++;
        }
    }
}

void cgen_ensure_memory_scope(Generator *g)
{
    g->cleanup->allocated = true;
}

void cgen_aggregate_source_profile(Generator *g, AggregateStorage *source, AstNode *site)
{
    if (source->types || !source->runtime_value || !cgen_collection_access_node(g, site)) return;
    source->types = cgen_collection_object_values(g, site, source->runtime_value);
    cgen_freeze_type_values(g, source->types, false);
    /* A borrowed object profile follows its expression result, not the
     * enclosing declaration scope (which may outlive a conditional access). */
    cgen_preserve_type_bindings(g, source->types, source->id, site);
}

/* A described capture must supply the same public type inputs as ordinary
 * storage. Recover values and shared owners from its completed descriptor. */
void cgen_aggregate_stored_inputs(Generator *g, AggregateStorage *source,
    TypeValue *schema, AstNode *site)
{
    if (source->types || !source->runtime_value || !schema) return;
    source->types = cgen_copy_type_values(g, schema);
    size_t root = ++g->serial, count = 0, binding = 0;
    fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type;\n", root, source->runtime_value);
    for (TypeValue *t = schema; t; t = t->next) count++;
    bool record = source->layout.index.kind == TYPE_UNKNOWN;
    RecordLayout *layout = record ? cgen_record_layout(g, cgen_array_element_type(g, &source->layout), site) : NULL;
    size_t position = 0;
    for (TypeValue *t = source->types; t && !g->failed; t = t->next, position++) {
        size_t index = position;
        t->binding_owner = false;
        t->shared_binding = 0;
        t->aggregate = NULL;
        t->module = NULL;
        if (record && (!layout || !cgen_record_argument_position(layout, t->formal, &index))) {
            cgen_error(g, site, "stored capture is missing a frozen record parameter"); break;
        }
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
        if (record) cgen_record_argument_scalar(g, t, root, index);
        else cgen_record_environment_scalar(g, t, root, index);
        fprintf(g->out, "; (void)euc_t_%zu;\n", t->id);
        if (cgen_type_value_has_binding(g, t)) {
            t->shared_binding = ++g->serial;
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_record_binding(euc_type_%zu, ",
                t->shared_binding, root);
            if (record) fprintf(g->out, "euc_type_%zu->argument_binding_offset + (size_t)%zu", root, cgen_record_argument_binding_position(g, layout, t->formal));
            else fprintf(g->out, "(size_t)%zu", count + binding);
            fputs(", ", g->out); cgen_location(g, site->span);
            fprintf(g->out, "); (void)euc_binding_%zu;\n", t->shared_binding);
            binding++;
        }
    }
}

static bool array_declaration_literal(Generator *g, AstNode *declaration)
{
    AstNode *value = declaration->as.declaration.value;
    return declaration->kind == AST_CONST_DECL && value &&
        (value->kind == AST_STRUCTURED_CONSTANT ||
         (value->parentheses && cgen_ctype(semantic_expression_type(g->context, value))));
}

/* The selected singleton is a child of the destination layout. Runtime
 * storage uses the whole layout and builds that grouping at runtime;
 * native storage can emit the selected child's literal data directly. */
static bool array_declaration_singleton(Generator *g, AstNode *declaration,
    ArrayLayout *layout, bool *literal_value, ArrayLayout **singleton)
{
    AstNode *value = declaration->as.declaration.value;
    *singleton = NULL;
    if (!*literal_value && declaration->kind == AST_CONST_DECL && value &&
        value->parentheses && layout->child &&
        semantic_expression_type(g->context, value).kind == TYPE_ARRAY) {
        ArrayLayout source = {0};
        if (!cgen_array_layout(g, semantic_expression_type(g->context, value), value, &source)) return false;
        *singleton = singleton_array_layout(g, layout, &source, value->parentheses, true);
        *literal_value = *singleton != NULL;
    }
    return true;
}

/* Check every destination before preparing a single read of the initializer.
 * Both storage paths then copy from this same evaluated source. */
static void array_declaration_copy_checks(Generator *g, AstNode *declaration,
    AggregateStorage *source)
{
    for (AstNode *name = declaration->as.declaration.names; name && !g->failed; name = name->next)
        (void)cgen_array_compatible(g, cgen_aggregate_storage(g, name->symbol), source, declaration->as.declaration.value);
    if (!g->failed) cgen_array_ready(g, source, declaration->as.declaration.value);
}

static void runtime_array_declaration(Generator *g, AstNode *n, ArrayLayout layout,
    AggregateStorage *type_source, ModuleInstance *element_type)
{
    AstNode *value = n->as.declaration.value;
    bool literal_value = array_declaration_literal(g, n);
    AggregateStorage *inferred_source = NULL;
    /* A saved type supplies metadata, not the initializer's value. Reuse an
     * initializer evaluated for module contracts even with a saved type. */
    AggregateStorage *initializer_source = NULL;
    bool type_receiver = type_source != NULL;
    if (type_receiver) {
        inferred_source = type_source;
        layout = inferred_source->layout;
    }
    if (n->kind == AST_CONST_DECL && n->as.declaration.type && value &&
        cgen_array_module_namespace(g, cgen_array_element_type(g, &layout))) {
        inferred_source = initializer_source = cgen_aggregate_value(g, value);
        if (!inferred_source) return;
        cgen_module_array_constant_type(g, &layout, inferred_source, type_source, n);
        if (g->failed) return;
        for (ArrayLayout *d = &layout; d; d = d->child) d->element = cgen_array_element_type(g, &inferred_source->layout);
    }
    if (!n->as.declaration.type && value) {
        inferred_source = initializer_source = cgen_aggregate_value(g, value);
        if (!inferred_source) return;
        cgen_aggregate_source_profile(g, inferred_source, value);
        layout = inferred_source->layout;
    } else if (!type_receiver) cgen_runtime_array_bounds(g, &layout, n);
    if (g->failed) return;
    ArrayLayout *singleton;
    if (!array_declaration_singleton(g, n, &layout, &literal_value, &singleton)) return;
    bool runtime_literal = literal_value &&
        (singleton || cgen_aggregate_literal_needs_runtime(g, cgen_array_element_type(g, &layout), value));
    if (literal_value && !runtime_literal && !cgen_array_literal_values(g, &layout, value)) return;
    if (literal_value && !runtime_literal) record_literal_checks(g, (ExpressionType){.kind = TYPE_ARRAY}, &layout, value);
    cgen_ensure_memory_scope(g);
    for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
        bool existing = a && a->captured;
        if (!existing) {
            a = calloc(1, sizeof(*a));
            if (!a) { cgen_error(g, name, "out of memory while generating runtime array storage"); return; }
            *a = (AggregateStorage){.symbol = name->symbol, .layout = layout, .id = ++g->serial,
                .readonly = n->kind == AST_CONST_DECL, .global = g->global_declarations,
                .owner = g->current, .next = g->aggregates};
            if (inferred_source && (!n->as.declaration.type || type_receiver)) a->types = inferred_source->types;
            if (a->global) a->layout = cgen_copy_array_layout(g, layout);
            g->aggregates = a;
        }
        if (!a->declared_element.identity) a->declared_element = cgen_array_element_type(g, &a->layout);
        a->element_type = element_type;
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &layout))) cgen_set_array_element(a, cgen_array_element_type(g, &layout));
        a->memory_scope = a->module ? a->module->id : a->global ? 0 : g->cleanup->id;
        if (a->global && !a->module) {
            fprintf(g->globals, "static %s *euc_a_%zu;\nstatic bool *euc_ai_%zu;\n",
                    cgen_native_ctype(g, cgen_array_element_type(g, &layout), layout.is_unsigned), a->id, a->id);
            cgen_dimension_storage(g->globals, &a->layout, "static ");
        }
        if (existing || a->global) cgen_dimension_copy(g, &a->layout, &layout);
        if (existing && inferred_source && !n->as.declaration.type) cgen_type_value_copy(g, a->types, inferred_source->types);
        if (inferred_source && cgen_array_element_type(g, &layout).kind == TYPE_POINTER)
            record_type_binding(g, a, inferred_source, name);
        if (inferred_source && cgen_array_module_namespace(g, cgen_array_element_type(g, &layout)))
            record_type_binding(g, a, inferred_source, name);
        if (a->record_type && cgen_ctype(cgen_array_element_type(g, &layout)) &&
            cgen_array_element_type(g, &layout).kind != TYPE_POINTER) {
            /* Shared dynamic arrays reserve their scalar element descriptor
             * before declaration emission, just as record and module arrays. */
            AggregateStorage untyped = *a;
            untyped.record_type = 0;
            AggregateStorage typed = cgen_record_typed_view(g, &untyped, name);
            fprintf(g->out, "euc_type_%zu = euc_record_type_capture(&euc_memory_%zu, euc_type_%zu, ",
                a->record_type, a->module ? a->module->id : g->cleanup->id, typed.record_type);
            cgen_location(g, name->span); fputs(");\n", g->out);
        }
        if (cgen_array_element_type(g, &layout).kind == TYPE_RECORD) {
            if (inferred_source) record_type_binding(g, a, inferred_source, name);
            else {
                RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &layout), n);
                if (record->dynamic || record->type_owner || cgen_record_runtime_array_arguments(g, record)) freeze_record_type(g, a, name);
            }
        }
        else if (array_scalar_arguments(g, &layout) ||
            (a->record_type && cgen_array_element_type(g, &layout).kind == TYPE_POINTER))
            freeze_record_type(g, a, name);
        if (!existing && !a->global) fprintf(g->out, "%s *", cgen_native_ctype(g, cgen_array_element_type(g, &layout), layout.is_unsigned));
        bool described = cgen_runtime_record_array(g, a);
        fprintf(g->out, "euc_a_%zu = %s(&euc_memory_%zu, ", a->id,
            described ? "euc_array_allocate_fields_aligned" : "euc_array_allocate_fields", g->cleanup->id);
        cgen_array_count(g, &layout);
        fputs(", ", g->out); cgen_storage_element_size(g, a);
        fputs(", ", g->out); cgen_storage_element_flags(g, a); fputs(", ", g->out);
        if (described) fprintf(g->out, "euc_type_%zu->alignment, ", cgen_aggregate_payload_type(a));
        cgen_location(g, name->span);
        fputs(");\n", g->out);
        if (!existing && !a->global) fputs("bool *", g->out);
        fprintf(g->out, "euc_ai_%zu = euc_array_flags(euc_a_%zu, ", a->id, a->id);
        cgen_array_count(g, &layout);
        fputs(", ", g->out); cgen_storage_element_size(g, a);
        fprintf(g->out, ");\n(void)euc_a_%zu;\n(void)euc_ai_%zu;\n", a->id, a->id);
        if (!literal_value && (n->kind != AST_CONST_DECL || !value)) cgen_array_initialize(g, a);
        if (literal_value) {
            size_t index = 0;
            if (runtime_literal) runtime_aggregate_literal(g, a, value);
            else cgen_array_literal_data(g, &layout, value, a->id, true, &index);
            if (!existing) a->literal = a->value_parameter = !a->global;
        }
    }
    if (value && !literal_value && !g->failed) {
        AggregateStorage *source = initializer_source ? initializer_source : cgen_aggregate_value(g, value);
        if (!source) return;
        array_declaration_copy_checks(g, n, source);
        for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
            AggregateStorage *target = cgen_aggregate_storage(g, name->symbol);
            cgen_array_copy(g, target, source, value);
            if (n->kind == AST_CONST_DECL && !target->captured && !target->global) target->value_parameter = true;
        }
    }
}

void cgen_array_declaration(Generator *g, AstNode *n, ExpressionType t)
{
    if (n->as.declaration.address) {
        cgen_fixed_declaration(g, n);
        return;
    }
    AggregateStorage *captured = cgen_aggregate_storage(g, n->as.declaration.names->symbol);
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_type_source(g, n->as.declaration.type, &type_view);
    if (g->failed) return;
    TypeValue *types = type_source ? type_source->types : captured && captured->captured ? captured->types :
        cgen_array_type_values(g, n->as.declaration.type, g->current, false);
    if (!type_source && g->global_declarations && (!captured || !captured->module))
        cgen_type_value_storage(g, g->globals, types, "static ");
    CallBinding *saved_types = g->call_bindings;
    if (n->as.declaration.type && !type_source)
        cgen_freeze_type_values(g, types, g->global_declarations || (captured && captured->captured));
    if (n->as.declaration.type) {
        cgen_bind_type_values(g, types);
        if (!type_source) cgen_define_type(g, n->as.declaration.type);
    }
    ArrayLayout layout = {0};
    bool valid = type_source || cgen_array_layout(g, t, n, &layout);
    if (type_source) layout = type_source->layout;
    ModuleInstance *component = type_source ? cgen_module_stored_type_source(g, type_source, n) :
        valid ? cgen_module_component_source(g, layout.module_syntax) : NULL;
    if (component)
        for (ArrayLayout *dimension = &layout; dimension; dimension = dimension->child)
            dimension->element = (ExpressionType){.kind = TYPE_OTHER, .identity = cgen_module_place(g, component).module->type};
    if (valid && n->as.declaration.type && !component &&
        cgen_array_module_namespace(g, cgen_array_element_type(g, &layout))) {
        ModuleNamespace *selected = cgen_module_selected_type(g, layout.module_syntax, NULL);
        if (selected)
            for (ArrayLayout *dimension = &layout; dimension; dimension = dimension->child)
                dimension->element = (ExpressionType){.kind = TYPE_OTHER, .identity = selected->type};
    }
    if (valid && !type_source && cgen_array_element_type(g, &layout).kind == TYPE_RECORD) {
        AstNode *leaf = n->as.declaration.type;
        AstNode *shape = leaf ? semantic_component_shape(g->context, leaf) : NULL;
        while (shape && shape->kind == AST_ARRAY_TYPE) {
            leaf = shape->as.type_form.element;
            shape = semantic_component_shape(g->context, leaf);
        }
        AggregateStorage *source = cgen_stored_type_source(g, leaf, &type_view);
        if (source) {
            /* Reuse the saved leaf profile while retaining the new dimensions. */
            cgen_runtime_array_bounds(g, &layout, n);
            type_source = source;
            layout.record_context = cgen_aggregate_record_context(g, source);
            type_source->layout = layout;
        }
    }
    cgen_restore_call_bindings(g, saved_types);
    if (!valid) return;
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &layout));
    if (module && !cgen_check_owned_module_contexts(g, module, n, 0)) return;
    if (layout.dynamic) {
        if (n->as.declaration.type) cgen_bind_type_values(g, types);
        runtime_array_declaration(g, n, layout, type_source, component);
        cgen_restore_call_bindings(g, saved_types);
        for (AstNode *name = n->as.declaration.names; name; name = name->next) {
            AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
            if (a && !a->captured && !a->types) a->types = types;
            else if (a && a->captured && a->types != types && n->as.declaration.type) cgen_type_value_copy(g, a->types, types);
        }
        return;
    }
    AstNode *value = n->as.declaration.value;
    ExpressionType element = cgen_array_element_type(g, &layout);
    AggregateStorage *inferred = !n->as.declaration.type && value &&
        (array_scalar_arguments(g, &layout) || element.kind == TYPE_POINTER || cgen_array_module_namespace(g, element) || (element.kind == TYPE_RECORD &&
         (cgen_record_has_environment(g, cgen_record_layout(g, element, n)) || cgen_record_value_environment(g, value)))) ?
        cgen_aggregate_value(g, value) : NULL;
    if (inferred && !inferred->record_type && array_scalar_arguments(g, &layout)) {
        AggregateStorage typed = cgen_record_typed_view(g, inferred, value);
        inferred->record_type = typed.record_type;
    }
    AggregateStorage *metadata = type_source ? type_source : inferred;
    if (g->failed) return;
    bool literal_value = array_declaration_literal(g, n);
    ArrayLayout *singleton;
    if (!array_declaration_singleton(g, n, &layout, &literal_value, &singleton)) return;
    ArrayLayout *literal_layout = singleton ? singleton : &layout;
    bool runtime_literal = literal_value && cgen_aggregate_literal_needs_runtime(g, cgen_array_element_type(g, &layout), value);
    if (literal_value && !runtime_literal && !cgen_array_literal_values(g, literal_layout, value)) return;
    if (n->as.declaration.type) cgen_bind_type_values(g, types);
    if (literal_value && !runtime_literal) record_literal_checks(g, (ExpressionType){.kind = TYPE_ARRAY}, literal_layout, value);
    for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *existing = cgen_aggregate_storage(g, name->symbol);
        if (existing && existing->captured) {
            existing->element_type = component;
            if (metadata) record_type_binding(g, existing, metadata, name);
            else if (existing->record_type || array_scalar_arguments(g, &layout) || (cgen_array_element_type(g, &layout).kind == TYPE_RECORD &&
                cgen_record_runtime_array_arguments(g, cgen_record_layout(g, cgen_array_element_type(g, &layout), name)))) freeze_record_type(g, existing, name);
            if (existing != captured) cgen_type_value_copy(g, existing->types, types);
            fprintf(g->out, "memset(euc_a_%zu, 0, sizeof euc_a_%zu);\n"
                    "memset(euc_ai_%zu, 0, sizeof euc_ai_%zu);\n",
                    existing->id, existing->id, existing->id, existing->id);
            size_t index = 0;
            if (runtime_literal) runtime_aggregate_literal(g, existing, value);
            else if (literal_value) cgen_array_literal_data(g, literal_layout, value, existing->id, true, &index);
            else if (n->kind != AST_CONST_DECL || !value) cgen_array_initialize(g, existing);
            continue;
        }
        AggregateStorage *a = malloc(sizeof(*a));
        if (!a) { cgen_error(g, name, "out of memory while generating array storage"); return; }
        *a = (AggregateStorage){.symbol = name->symbol, .layout = layout, .types = types, .id = ++g->serial,
                            .element_type = component,
                            .global = g->global_declarations, .literal = literal_value && !runtime_literal,
                            .readonly = n->kind == AST_CONST_DECL, .owner = g->current, .next = g->aggregates};
        g->aggregates = a;
        if (metadata) record_type_binding(g, a, metadata, name);
        else if (array_scalar_arguments(g, &layout) || (cgen_array_element_type(g, &layout).kind == TYPE_RECORD &&
            cgen_record_runtime_array_arguments(g, cgen_record_layout(g, cgen_array_element_type(g, &layout), name)))) freeze_record_type(g, a, name);
        FILE *storage = a->global ? g->globals : g->out;
        fprintf(storage, "%s%s%s euc_a_%zu[%zu] = {", a->global ? "static " : "", literal_value && !runtime_literal ? "const " : "",
                cgen_native_ctype(g, cgen_array_element_type(g, &layout), layout.is_unsigned), a->id, layout.count ? layout.count : 1);
        FILE *saved = g->out;
        g->out = storage;
        size_t index = 0;
        if (!literal_value || runtime_literal || !layout.count) fputc('0', storage);
        else cgen_array_literal_data(g, literal_layout, value, a->id, false, &index);
        g->out = saved;
        fprintf(storage, "};\n%s%sbool euc_ai_%zu[%zu] = {", a->global ? "static " : "", literal_value && !runtime_literal ? "const " : "",
                a->id, layout.count && cgen_element_flags(g, cgen_array_element_type(g, &layout)) ? layout.count * cgen_element_flags(g, cgen_array_element_type(g, &layout)) : 1);
        if (!literal_value || runtime_literal || !layout.count || !cgen_element_flags(g, cgen_array_element_type(g, &layout))) fputs("false", storage);
        else for (size_t i = 0; i < layout.count * cgen_element_flags(g, cgen_array_element_type(g, &layout)); i++) fputs(i ? ", true" : "true", storage);
        fputs("};\n", storage);
        fprintf(g->out, "(void)euc_a_%zu;\n(void)euc_ai_%zu;\n", a->id, a->id);
        if (runtime_literal) runtime_aggregate_literal(g, a, value);
        else if (!literal_value && (n->kind != AST_CONST_DECL || !value)) cgen_array_initialize(g, a);
    }
    if (value && !literal_value && !g->failed) {
        AggregateStorage *source = inferred ? inferred : cgen_aggregate_value(g, value);
        if (!source) return;
        if (!n->as.declaration.type) cgen_aggregate_source_profile(g, source, value);
        array_declaration_copy_checks(g, n, source);
        for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next)
            cgen_array_copy(g, cgen_aggregate_storage(g, name->symbol), source, value);
        if (!n->as.declaration.type)
            for (AstNode *name = n->as.declaration.names; name; name = name->next) {
                AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
                if (!a->captured) a->types = source->types;
                else cgen_type_value_copy(g, a->types, source->types);
            }
    }
    cgen_restore_call_bindings(g, saved_types);
}

static size_t array_offset(Generator *g, AstNode *n, size_t index, bool index_unsigned, AggregateStorage *a)
{
    if (!cgen_aggregate_accessible(g, a)) {
        cgen_error(g, n->as.apply.callee, "C generation requires a directly addressable array in this scope");
        return 0;
    }
    AstNode *syntax = cgen_module_value_type_syntax(g, n->as.apply.callee);
    if (syntax && !cgen_module_operation_visible(syntax, n->scope, "IndexType")) {
        cgen_error_report(g, n->as.apply.callee, cgen_module_export_report_section(syntax, n->scope),
            "array type does not export IndexType required for subscripting");
        return 0;
    }
    AstNode *site = n->as.apply.arguments;
    if (cgen_checks_enabled(g, site)) {
        fputs("if (EUC_CHECKS) if (", g->out);
        fprintf(g->out, "euc_compare_%s(euc_t_%zu, ", cgen_comparison(index_unsigned, cgen_array_bound_unsigned(&a->layout, false)), index);
        cgen_array_bound(g, &a->layout, false);
        fprintf(g->out, ") < 0 || euc_compare_%s(euc_t_%zu, ",
                cgen_comparison(index_unsigned, cgen_array_bound_unsigned(&a->layout, true)), index);
        cgen_array_bound(g, &a->layout, true);
        fputs(") > 0) euc_check_fail(", g->out);
        cgen_location(g, site->span);
        fputs(", \"array index is outside the declared bounds\");\n", g->out);
    }
    size_t offset = ++g->serial;
    if (cgen_checks_enabled(g, site) && !a->layout.dynamic) {
        ConstantValue key = constant_evaluate(site, &g->context->diagnostics);
        int lower, upper;
        if (constant_compare(key, a->layout.lower, &lower) &&
            constant_compare(key, a->layout.upper, &upper) && (lower < 0 || upper > 0)) {
            /* The preceding check always exits. Keep subsequent unreachable
             * addresses within the physical buffer, even for empty arrays. */
            fprintf(g->out, "const size_t euc_t_%zu = 0;\n", offset);
            return offset;
        }
    }
    fprintf(g->out, "const size_t euc_t_%zu = (size_t)((uint64_t)euc_t_%zu - (uint64_t)(", offset, index);
    cgen_array_bound(g, &a->layout, false);
    fputc(')', g->out);
    if (a->layout.dynamic && a->layout.index.kind == TYPE_CHAR)
        fprintf(g->out, " - (euc_shape_%zu.lower <= UINT64_C(55295) && "
                "euc_shape_%zu.upper >= UINT64_C(57344) && "
                "(uint64_t)euc_t_%zu >= UINT64_C(57344) ? UINT64_C(2048) : UINT64_C(0))",
                a->layout.runtime_id, a->layout.runtime_id, index);
    else if (a->layout.char_gap)
        fprintf(g->out, " - ((uint64_t)euc_t_%zu >= UINT64_C(57344) ? UINT64_C(2048) : UINT64_C(0))", index);
    fputs(");\n", g->out);
    return offset;
}

static bool static_array_offset(AggregateStorage *a, AstNode *index, Generator *g, size_t *offset)
{
    ConstantValue key = constant_evaluate(index, &g->context->diagnostics);
    int lo, hi;
    if (a->layout.dynamic || !cgen_known_array_offset(a) || !constant_compare(key, a->layout.lower, &lo) || lo < 0 ||
        !constant_compare(key, a->layout.upper, &hi) || hi > 0) return false;
    uint64_t ordinal_offset = cgen_ordinal(key) - cgen_ordinal(a->layout.lower);
    if (a->layout.char_gap && key.magnitude >= UINT64_C(0xe000)) ordinal_offset -= UINT64_C(2048);
    *offset = a->offset + (size_t)ordinal_offset * (a->layout.child ? a->layout.child->count : 1);
    return true;
}

static AggregateStorage *aggregate_view(Generator *g, AggregateStorage *base,
                                         ArrayLayout layout, RecordField *field,
                                         AstNode *site)
{
    AggregateStorage *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while selecting a structured value"); return NULL; }
    ValuePlace parent = cgen_aggregate_place(g, base);
    layout.record_context = cgen_aggregate_record_context(g, base);
    *view = (AggregateStorage){.layout = layout, .field = field, .id = ++g->serial,
        .owner = g->current, .view = true, .root = cgen_aggregate_root(base),
        .reference = base->reference, .literal = base->literal,
        .readonly = parent.readonly, .value_parameter = base->value_parameter,
        .temporary = base->temporary, .memory_scope = base->memory_scope,
        .write_hook = cgen_value_write_hook(g, parent),
        .next = g->aggregates};
    g->aggregates = view;
    return view;
}

static size_t indexed_aggregate(Generator *g, AstNode *node, size_t index,
                                 bool is_unsigned, AggregateStorage *array,
                                 ArrayLayout layout, bool subarray)
{
    cgen_aggregate_source_profile(g, array, node->as.apply.callee);
    size_t offset = array->runtime_value ? 0 : array_offset(g, node, index, is_unsigned, array);
    if (g->failed) return 0;
    AggregateStorage *view = aggregate_view(g, array, layout, array->field, node);
    if (!view) return 0;
    view->types = array->types;
    view->record_type = array->record_type;
    view->payload_type = array->payload_type;
    if (array->runtime_value) {
        view->runtime_value = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_element_view_checked(euc_field_%zu, ",
            view->runtime_value, array->runtime_value);
        cgen_record_temporary_ordinal(g, index, is_unsigned || !cgen_wide(array->layout.index));
        fputs(", ", g->out); cgen_checking_location(g, node, node->span); fputs(");\n", g->out);
        fprintf(g->out, "unsigned char *euc_a_%zu = euc_field_%zu.data;\n"
            "bool *euc_ai_%zu = euc_field_%zu.flags;\n(void)euc_a_%zu; (void)euc_ai_%zu;\n",
            view->id, view->runtime_value, view->id, view->runtime_value, view->id, view->id);
        if (cgen_array_element_type(g, &layout).kind == TYPE_RECORD) {
            view->record_type = view->payload_type = view->id;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type", view->id, view->runtime_value);
            if (layout.index.kind != TYPE_UNKNOWN)
                for (ArrayLayout *level = &layout; level; level = level->child) fputs("->element", g->out);
            fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->id);
        }
        return view->id;
    }
    view->offset_known = static_array_offset(array, node->as.apply.arguments, g, &view->offset);
    if (cgen_runtime_record_array(g, array)) {
        fprintf(g->out, "%svoid *euc_a_%zu = (%sunsigned char *)euc_a_%zu + euc_t_%zu * ",
            view->readonly ? "const " : "", view->id, view->readonly ? "const " : "", array->id, offset);
        cgen_storage_element_size(g, array);
        if (subarray) fputs(" * ", g->out);
    } else fprintf(g->out, "%s%s *euc_a_%zu = euc_a_%zu + euc_t_%zu%s",
        view->readonly ? "const " : "", cgen_native_ctype(g, cgen_array_element_type(g, &layout), layout.is_unsigned),
        view->id, array->id, offset, subarray ? " * " : "");
    if (subarray) cgen_array_count(g, array->layout.child);
    fprintf(g->out, ";\n(void)euc_a_%zu;\n", view->id);
    if (!cgen_aggregate_place(g, view).has_flags) return view->id;
    fprintf(g->out, "%sbool *euc_ai_%zu = euc_ai_%zu + euc_t_%zu * ",
        view->readonly ? "const " : "", view->id, array->id, offset);
    if (subarray) { cgen_array_count(g, array->layout.child); fputs(" * ", g->out); }
    cgen_storage_element_flags(g, array);
    fprintf(g->out, ";\n(void)euc_ai_%zu;\n", view->id);
    return view->id;
}

size_t cgen_indexed_array(Generator *g, AstNode *node, size_t index,
                             bool is_unsigned, AggregateStorage *array)
{
    return indexed_aggregate(g, node, index, is_unsigned, array, *array->layout.child, true);
}

/* Projected aliases can share syntax while selecting different saved owners. */
bool cgen_module_result_matches(Generator *g, ModuleInstance *value, AstNode *site)
{
    bool context = (value->result_environment == g->definition.environment &&
        value->result_owner == g->definition.owner) ||
        (g->definition.environment == value && g->definition.owner == value);
    return value->result_site == site && value->result_epoch == g->result_epoch &&
        value->owner == g->current && context;
}

/* A projected component retains both its frame and exporting access path. */
void cgen_module_component_hook(Generator *g, ModuleInstance *instance,
                                  size_t runtime_value, ValuePlace place)
{
    if (!g->write_hooks) return;
    instance->access_hook = ++g->serial;
    fprintf(g->out, "EucInvariantBinding euc_mpath_%zu = {.source = {euc_invariant_binding_check, &euc_m_%zu->assignment_binding}, .owner = ",
        instance->access_hook, instance->id);
    if (runtime_value) fprintf(g->out, "euc_field_%zu.write_hook", runtime_value);
    else cgen_write_hook_value(g, place);
    fprintf(g->out, "};\nEucInvariant euc_mh_%zu = {euc_invariant_binding_check, &euc_mpath_%zu}; (void)euc_mh_%zu;\n",
        instance->id, instance->access_hook, instance->id);
}

ModuleInstance *cgen_indexed_module(Generator *g, AstNode *node)
{
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (!i->result && cgen_module_result_matches(g, i, node)) return i;
    AggregateStorage *array = cgen_aggregate_value(g, node->as.apply.callee);
    if (!array) return NULL;
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout));
    if (!module || array->layout.child) { cgen_error(g, node, "module element selection requires the final array dimension"); return NULL; }
    size_t index = cgen_expression(g, node->as.apply.arguments);
    size_t offset = array_offset(g, node, index, g->last_unsigned, array);
    ModuleInstance *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, node, "out of memory while selecting a module array element"); return NULL; }
    *view = (ModuleInstance){.module = module, .declared_module = module, .reference = true,
        .value_array = cgen_aggregate_root(array), .profile_array = array,
        .owner = g->current, .result_site = node, .result_epoch = g->result_epoch,
        .result_environment = g->definition.environment, .result_owner = g->definition.owner,
        .id = ++g->serial, .next = g->instances};
    g->instances = view;
    fprintf(g->out, "EucModule_%zu *euc_m_%zu = &((EucModule_%zu *)euc_a_%zu)[euc_t_%zu];\n(void)euc_m_%zu;\n",
        module->id, view->id, module->id, array->id, offset, view->id);
    cgen_module_component_hook(g, view, array->runtime_value, cgen_aggregate_place(g, array));
    view->context = cgen_prepare_reference_context(g, view, node->span);
    return g->failed ? NULL : view;
}

static Variable *scalar_view(Generator *g, AggregateStorage *base,
                              ExpressionType type, bool is_unsigned,
                              RecordField *field, AstNode *site)
{
    Variable *value = new_scalar_view(g, type, is_unsigned, site);
    if (!value) return NULL;
    ValuePlace parent = cgen_aggregate_place(g, base);
    value->global = g->global_declarations && !base->temporary;
    value->readonly = parent.readonly;
    value->initialized = parent.initialized;
    value->array = cgen_aggregate_root(base);
    value->field = field;
    value->write_hook = cgen_value_write_hook(g, parent);
    return value;
}

/* Both native addresses and described fields produce the same scalar place.
 * Only address construction differs; flags and declarations share one path. */
static void emit_scalar_access(Generator *g, Variable *value, ScalarAccess access)
{
    const char *qualifier = value->readonly ? "const " : "";
    const char *native = cgen_native_ctype(g, value->type, value->is_unsigned);
    if (value->global)
        fprintf(g->globals, "static %s%s *euc_v_%zu;\nstatic %sbool *euc_i_%zu;\n",
            qualifier, native, value->id, qualifier, value->id);
    else fprintf(g->out, "%s%s *", qualifier, native);
    fprintf(g->out, "euc_v_%zu = ", value->id);
    switch (access.kind) {
    case SCALAR_ARRAY_ELEMENT:
        fprintf(g->out, "&euc_a_%zu[euc_t_%zu]", access.base->id, access.position);
        break;
    case SCALAR_NATIVE_FIELD:
        fprintf(g->out, "&euc_a_%zu[0].euc_f_%zu", access.base->id, value->field->slot);
        break;
    case SCALAR_DESCRIBED_FIELD:
        fprintf(g->out, "(%s%s *)euc_field_%zu.data", qualifier, native, access.position);
        break;
    }
    fputs(";\n", g->out);
    if (!value->global) fprintf(g->out, "%sbool *", qualifier);
    fprintf(g->out, "euc_i_%zu = ", value->id);
    if (access.kind == SCALAR_DESCRIBED_FIELD)
        fprintf(g->out, "euc_field_%zu.flags", access.position);
    else if (!cgen_aggregate_place(g, access.base).has_flags) fputs("NULL", g->out);
    else if (access.kind == SCALAR_ARRAY_ELEMENT)
        fprintf(g->out, "&euc_ai_%zu[euc_t_%zu]", access.base->id, access.position);
    else fprintf(g->out, "&euc_ai_%zu[%zu]", access.base->id, value->field->index);
    fprintf(g->out, ";\n(void)euc_i_%zu; (void)euc_v_%zu;\n", value->id, value->id);
}

Variable *cgen_indexed_storage(Generator *g, AstNode *node, size_t index,
                                 bool index_unsigned, AggregateStorage *array)
{
    size_t offset = array->runtime_value ? 0 : array_offset(g, node, index, index_unsigned, array);
    if (g->failed) return NULL;
    Variable *value = scalar_view(g, array, cgen_array_element_type(g, &array->layout),
        array->layout.is_unsigned, array->field, node);
    if (!value) return NULL;
    size_t static_offset;
    value->index_known = static_array_offset(array, node->as.apply.arguments, g, &static_offset);
    value->element_index = (ConstantValue){.kind = CONSTANT_INTEGER,
        .magnitude = value->index_known ? static_offset : 0};
    if (array->runtime_value) {
        value->runtime_value = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_element_view_checked(euc_field_%zu, ",
            value->runtime_value, array->runtime_value);
        cgen_record_temporary_ordinal(g, index, index_unsigned || !cgen_wide(array->layout.index));
        fputs(", ", g->out); cgen_checking_location(g, node, node->span); fputs(");\n", g->out);
        return value;
    }
    emit_scalar_access(g, value, (ScalarAccess){SCALAR_ARRAY_ELEMENT, array, offset});
    return value;
}

static Variable *array_target(Generator *g, AstNode *n)
{
    if (!n->as.apply.arguments || n->as.apply.arguments->next) {
        cgen_error_report(g, n, REPORT_INDEXED_VARIABLES, "array access requires exactly one index"); return NULL;
    }
    AggregateStorage *a = cgen_aggregate_value(g, n->as.apply.callee);
    if (!a) return NULL;
    size_t index = cgen_expression(g, n->as.apply.arguments);
    return g->failed ? NULL : cgen_indexed_storage(g, n, index, g->last_unsigned, a);
}

size_t cgen_indexed_record(Generator *g, AstNode *node, size_t index,
                              bool is_unsigned, AggregateStorage *array)
{
    ArrayLayout layout = cgen_record_storage_layout(g, cgen_array_element_type(g, &array->layout), node);
    return indexed_aggregate(g, node, index, is_unsigned, array, layout, false);
}

size_t cgen_record_field_view(Generator *g, AggregateStorage *record,
                                RecordField *field, AstNode *site)
{
    size_t component = field->component_index, id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_field_view(", id);
    cgen_record_value_expression(g, record);
    fprintf(g->out, ", (size_t)%zu, ", component); cgen_location(g, site->span); fprintf(g->out, ");\n(void)euc_field_%zu;\n", id);
    return id;
}

static void emit_record_field_address(Generator *g, AggregateStorage *view,
                                        AggregateStorage *record, size_t field_id, bool global)
{
    RecordField *field = view->field;
    const char *qualifier = view->readonly ? "const " : "";
    const char *native = view->runtime_value ? "unsigned char" : cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned);
    if (global) {
        fprintf(g->globals, "static %s%s *euc_a_%zu;\n", qualifier, native, view->id);
        if (!view->value_parameter)
            fprintf(g->globals, "static %sbool *euc_ai_%zu;\n", qualifier, view->id);
    } else fprintf(g->out, "%s%s *", qualifier, native);
    fprintf(g->out, "euc_a_%zu = ", view->id);
    if (field_id) fprintf(g->out, "(%s%s *)euc_field_%zu.data", qualifier, native, field_id);
    else fprintf(g->out, "%seuc_a_%zu[0].euc_f_%zu",
        field->component->type.kind == TYPE_RECORD ? "&" : "", record->id, field->slot);
    fprintf(g->out, ";\n(void)euc_a_%zu;\n", view->id);
    if (view->value_parameter) return;
    if (!global) fprintf(g->out, "%sbool *", qualifier);
    fprintf(g->out, "euc_ai_%zu = ", view->id);
    if (field_id) fprintf(g->out, "euc_field_%zu.flags", field_id);
    else fprintf(g->out, "euc_ai_%zu + (size_t)%zu", record->id, field->index);
    fprintf(g->out, ";\n(void)euc_ai_%zu;\n", view->id);
}

AggregateStorage *cgen_record_array_field(Generator *g, AstNode *node)
{
    AggregateStorage *record = cgen_aggregate_value(g, node->as.select.base);
    if (!record) return NULL;
    cgen_aggregate_source_profile(g, record, node->as.select.base);
    RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &record->layout), node);
    if (!layout) return NULL;
    RecordField *field = cgen_record_field_named(layout, node->as.select.field);
    if (!field || !field->array) { cgen_error(g, node, "C generation cannot locate this record array field"); return NULL; }
    AggregateStorage *view = aggregate_view(g, record,
        cgen_copy_array_layout(g, *field->array), field, node);
    if (!view) return NULL;
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_record_source(g, field->component->declaration->as.declaration.type, &type_view);
    view->layout.record_context = cgen_aggregate_record_context(g, type_source ? type_source : record);
    if (field->component->type.kind == TYPE_ARRAY && record->record_type) {
        size_t descriptor = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu->fields[%zu].type;\n(void)euc_type_%zu;\n",
            descriptor, record->record_type, field->component_index, descriptor);
        record_array_arguments(g, view, field, descriptor, record, node->as.select.base);
    } else if (field->component->type.kind == TYPE_ARRAY &&
               !cgen_runtime_type_arguments(g, field->component->declaration->as.declaration.type)) {
        view->types = cgen_array_type_values(g, field->component->declaration->as.declaration.type, g->current, false);
        cgen_freeze_type_values(g, view->types, false);
    }
    /* Field offsets and scalar index offsets use different units. Native
     * addresses, rather than a known index, determine field overlap. */
    bool global = g->global_declarations && !record->temporary;
    size_t field_id = cgen_dynamic_record(g, record) ? cgen_record_field_view(g, record, field, node) : 0;
    if (field_id && view->layout.dynamic) {
        size_t component = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_component_%zu = euc_field_%zu.type;\n", component, field_id);
        cgen_record_constant_dimensions(g, &view->layout, component, global);
    }
    if (field_id && (layout->machine || record->runtime_value)) view->runtime_value = field_id;
    emit_record_field_address(g, view, record, field_id, global);
    if (field_id) {
        if (layout->machine || record->runtime_value) view->runtime_value = field_id;
        if (view->runtime_value && cgen_array_element_type(g, &view->layout).kind != TYPE_RECORD) {
            view->record_type = view->payload_type = view->id;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type", view->id, field_id);
            for (ArrayLayout *level = &view->layout; level; level = level->child) fputs("->element", g->out);
            fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->id);
        }
        if (cgen_array_element_type(g, &view->layout).kind == TYPE_RECORD) {
            view->record_type = view->id;
            view->payload_type = ++g->serial;
            fprintf(global ? g->globals : g->out, "%sconst EucRecordType *euc_type_%zu;\n%sconst EucRecordType *euc_type_%zu;\n",
                global ? "static " : "", view->id, global ? "static " : "", view->payload_type);
            size_t component = field->component_index;
            fprintf(g->out, "euc_type_%zu = euc_type_%zu->fields[%zu].type", view->id, record->record_type, component);
            if (field->component->type.kind == TYPE_ARRAY)
                for (ArrayLayout *a = field->array; a; a = a->child) fputs("->element", g->out);
            fprintf(g->out, ";\neuc_type_%zu = euc_field_%zu.type", view->payload_type, field_id);
            if (field->component->type.kind == TYPE_ARRAY)
                for (ArrayLayout *a = field->array; a; a = a->child) fputs("->element", g->out);
            fprintf(g->out, ";\n(void)euc_type_%zu; (void)euc_type_%zu;\n", view->id, view->payload_type);
        }
        return view;
    }
    RecordLayout *child = cgen_array_element_type(g, &view->layout).kind == TYPE_RECORD ? cgen_record_layout(g, cgen_array_element_type(g, &view->layout), node) : NULL;
    if (record->record_type && child &&
        (child->type_owner || child->dynamic || child->runtime_constants || child->definition->variant ||
         cgen_record_runtime_array_arguments(g, child))) {
        size_t component = field->component_index;
        view->record_type = view->id;
        fprintf(global ? g->globals : g->out, "%sconst EucRecordType *euc_type_%zu;\n", global ? "static " : "", view->id);
        fprintf(g->out, "euc_type_%zu = euc_type_%zu->fields[%zu].type", view->id, record->record_type, component);
        if (field->component->type.kind == TYPE_ARRAY)
            for (ArrayLayout *a = field->array; a; a = a->child) fputs("->element", g->out);
        fprintf(g->out, ";\n(void)euc_type_%zu;\n", view->id);
    }
    return view;
}

static size_t runtime_prototype_view(Generator *g, AstNode *node, size_t view, size_t record_index)
{
    Symbol *formal = node->symbol->declaration->as.declaration.names->symbol;
    size_t slot = cgen_collection_prototype_index(g, node->as.select.base, formal);
    AstNodes arguments = cgen_type_argument_nodes(g, node->as.select.base);
    size_t index = 0;
    while (index < arguments.count && cgen_module_original_symbol(
        arguments.items[index]->as.declaration.names->symbol) != cgen_module_original_symbol(formal)) index++;
    bool found = index < arguments.count;
    ast_nodes_dispose(&arguments);
    if (!view || (!found && slot == SIZE_MAX && record_index == SIZE_MAX)) {
        cgen_error(g, node, "C generation cannot locate this runtime prototype argument");
        return 0;
    }
    /* A collection value can have a structurally equal caller view with
     * different native parameter positions. Its saved recipe profile is
     * authoritative; ordinary record values retain their native table. */
    bool fallback = found || record_index != SIZE_MAX;
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_field_%zu = ", id);
    if (slot != SIZE_MAX) {
        if (fallback) fprintf(g->out, "(euc_field_%zu.type->collection_arguments ? ", view);
        fprintf(g->out, "euc_record_prototype_view(euc_field_%zu.type->collection_arguments, (size_t)%zu, ", view, slot);
        cgen_location(g, node->span); fputc(')', g->out);
        if (fallback) fputs(" : ", g->out);
    }
    if (record_index != SIZE_MAX) {
        fprintf(g->out, "euc_record_prototype_view(euc_field_%zu.type, (size_t)%zu, ", view, record_index);
        cgen_location(g, node->span); fputc(')', g->out);
    } else if (found) {
        fprintf(g->out, "(EucRecordValue){.type = euc_field_%zu.type->environment[%zu].type, "
            ".data = (void *)euc_field_%zu.type->environment[%zu].data, .initialized = true}",
            view, index, view, index);
    }
    if (slot != SIZE_MAX && fallback) fputc(')', g->out);
    fputs(";\n", g->out);
    return id;
}

static size_t runtime_prototype_constant(Generator *g, AstNode *node, size_t view, size_t record_index)
{
    size_t descriptor = runtime_prototype_view(g, node, view, record_index);
    if (!descriptor) return 0;
    ExpressionType scalar = semantic_expression_type(g->context, node);
    bool is_unsigned = cgen_expression_unsigned(g, node);
    size_t id = ++g->serial;
    cgen_record_native_temporary_begin(g, scalar, is_unsigned, id);
    fprintf(g->out, "euc_field_%zu", descriptor);
    cgen_record_native_read_end(g, scalar, node);
    fputs(";\n", g->out); g->last_unsigned = is_unsigned;
    return id;
}

size_t cgen_aggregate_type_constant(Generator *g, AstNode *node, bool *handled)
{
    /* Initializer helpers receive selected immutable dependencies by value.
     * Their original record receiver is not necessarily available here. */
    Variable *saved = g->initializer_context ? cgen_variable(g, node->symbol) : NULL;
    if (saved && !saved->field) {
        *handled = true;
        return cgen_read_storage(g, saved, node, semantic_expression_type(g->context, node), ++g->serial);
    }
    ExpressionType type = semantic_expression_type(g->context, node->as.select.base);
    if (!type.denotes_type && (cgen_ctype(type) || type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) && record_model_actual(node->symbol) &&
        cgen_collection_access_node(g, node->as.select.base)) {
        *handled = true;
        size_t view = cgen_collection_object_input(g, node), id = ++g->serial;
        if (g->failed) return 0;
        ExpressionType scalar = semantic_expression_type(g->context, node);
        bool is_unsigned = cgen_expression_unsigned(g, node);
        cgen_record_native_temporary_begin(g, scalar, is_unsigned, id);
        fprintf(g->out, "euc_field_%zu", view);
        cgen_record_native_read_end(g, scalar, node);
        fputs(";\n", g->out); g->last_unsigned = is_unsigned;
        return id;
    }
    AggregateStorage *value = NULL;
    if (!type.denotes_type && (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) &&
        record_model_actual(node->symbol)) {
        *handled = true;
        value = cgen_aggregate_value(g, node->as.select.base);
        if (!value) return 0;
        Symbol *formal = node->symbol->declaration->as.declaration.names->symbol;
        /* A saved record descriptor carries the actual argument bindings.
         * Captured layout inputs may only be unfilled ABI placeholders. */
        if (type.kind != TYPE_RECORD || !value->record_type)
            for (TypeValue *argument = value->types; argument; argument = argument->next)
                if (cgen_module_original_symbol(argument->formal) == cgen_module_original_symbol(formal)) {
                    g->last_unsigned = argument->is_unsigned;
                    return argument->id;
                }
        if (type.kind == TYPE_ARRAY) {
            size_t view = value->runtime_value;
            if (!view && value->record_type) {
                view = ++g->serial;
                fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_type_%zu};\n", view, value->record_type);
            }
            return runtime_prototype_constant(g, node, view, SIZE_MAX);
        }
    }
    if (type.kind != TYPE_RECORD || type.denotes_type) return 0;
    AstNode *shape = semantic_component_shape(g->context, node->as.select.base);
    if (shape && shape->kind == AST_RECORD_TYPE) type.identity = shape;
    RecordLayout *layout = cgen_record_layout(g, type, node);
    if (!layout) return 0;
    if (!layout->type_owner && !layout->dynamic &&
        !cgen_record_value_environment(g, node->as.select.base) && !record_model_actual(node->symbol)) return 0;
    AggregateStorage *record = value ? value : cgen_aggregate_value(g, node->as.select.base);
    if (!record || !record->record_type) {
        /* A manifest argument, such as nil, needs no stored descriptor. The
         * receiver has been evaluated; ordinary constant emission suffices. */
        *handled = false;
        return 0;
    }
    Symbol *tag_symbol = layout->definition->variant ? layout->definition->variant->as.variant.tag->symbol : NULL;
    bool tag_parameter = tag_symbol && node->symbol && tag_symbol->declaration && node->symbol->declaration &&
        tag_symbol->declaration->kind == AST_CONST_DECL && node->symbol->declaration->kind == AST_CONST_DECL &&
        tag_symbol->declaration->as.declaration.names &&
        tag_symbol->declaration->as.declaration.names == node->symbol->declaration->as.declaration.names;
    if (layout->definition->variant && (!strcmp(node->as.select.field, "itsTag") || tag_parameter)) {
        *handled = true;
        ExpressionType scalar = semantic_expression_type(g->context, node);
        bool is_unsigned = scalar.kind == TYPE_INTEGER && (scalar.range ? cgen_storage_unsigned(g, scalar, node) :
            cgen_unsigned_constant(layout->definition->tag));
        return cgen_record_tag_value(g, record, scalar, is_unsigned, node);
    }
    if (record_model_actual(node->symbol)) {
        Symbol *formal = node->symbol->declaration->as.declaration.names->symbol;
        size_t index = SIZE_MAX;
        if (!cgen_record_argument_position(layout, formal, &index)) index = SIZE_MAX;
        *handled = true;
        size_t view = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_type_%zu};\n", view, record->record_type);
        return runtime_prototype_constant(g, node, view, index);
    }
    RecordField *field = cgen_record_field_named(layout, node->as.select.field);
    if (!field || !field->runtime_constant) return 0;
    size_t index = field->component_index;
    *handled = true;
    fprintf(g->out, "if (EUC_CHECKS) if (!euc_type_%zu) euc_check_fail(", record->record_type);
    cgen_location(g, node->span); fputs(", \"record type environment is not initialized\");\n", g->out);
    size_t id = ++g->serial;
    cgen_record_native_temporary_begin(g, field->component->type, field->is_unsigned, id);
    fprintf(g->out, "(EucRecordValue){.type = euc_type_%zu->fields[%zu].type, "
        ".data = (void *)euc_type_%zu->fields[%zu].constant, .initialized = true}",
        record->record_type, index, record->record_type, index);
    cgen_record_native_read_end(g, field->component->type, node);
    fputs(";\n", g->out);
    g->last_unsigned = field->is_unsigned;
    return id;
}

Variable *cgen_record_storage_field(Generator *g, AggregateStorage *record,
    const char *name, AstNode *node)
{
    if (!record) return NULL;
    RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &record->layout), node);
    if (!layout) return NULL;
    RecordField *field = cgen_record_field_named(layout, name);
    if (!field) { cgen_error(g, node, "C generation cannot locate this record field"); return NULL; }
    Variable *value = scalar_view(g, record, field->component->type, field->is_unsigned, field, node);
    if (!value) return NULL;
    ScalarAccess access = {.kind = SCALAR_NATIVE_FIELD, .base = record};
    if (cgen_dynamic_record(g, record) || (record->record_type && field->component->type.kind == TYPE_POINTER)) {
        access.kind = SCALAR_DESCRIBED_FIELD;
        access.position = cgen_record_field_view(g, record, field, node);
        if (layout->machine || record->runtime_value || field->component->type.kind == TYPE_POINTER) {
            value->runtime_value = access.position; return value;
        }
    }
    emit_scalar_access(g, value, access);
    return value;
}

Variable *cgen_record_field(Generator *g, AstNode *node)
{
    AggregateStorage *record = cgen_aggregate_value(g, node->as.select.base);
    return cgen_record_storage_field(g, record, node->as.select.field, node);
}

Variable *cgen_scalar_target(Generator *g, AstNode *node)
{
    if (cgen_collection_access_node(g, node)) return cgen_collection_scalar(g, node);
    if (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_FIELD &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD)
        return cgen_record_field(g, node);
    if (node->kind == AST_APPLY && semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY)
        return array_target(g, node);
    return cgen_selected_variable(g, node);
}

/* Returned types keep initializer dependencies in the recipient's scope.
 * Bind those owned values instead of referring back to a completed call. */
static void dynamic_record_environment(Generator *g, AggregateStorage *record, RecordLayout *layout)
{
    size_t index = 0;
    for (RecordDependency *d = layout->dependencies; d && !g->failed; d = d->next, index++) {
        size_t id = ++g->serial;
        if (d->shared) {
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = ", id);
            cgen_record_dependency_binding(g, layout, d, record->record_type);
            fprintf(g->out, ";\n(void)euc_binding_%zu;\n", id);
        }
        if (d->module) {
            ModuleInstance *view = calloc(1, sizeof(*view));
            if (!view) { cgen_error(g, d->name, "out of memory while binding a saved module initializer input"); return; }
            *view = *d->module;
            view->id = id; view->reference = true; view->parent = NULL; view->owner = g->current;
            view->symbol = NULL; view->shared_binding = d->shared;
            view->next = g->instances; g->instances = view;
            CallBinding *binding = malloc(sizeof(*binding));
            if (!binding) { cgen_error(g, d->name, "out of memory while binding a module initializer input"); return; }
            *binding = (CallBinding){.symbol = d->name->symbol, .module = view, .shared_binding = d->shared ? id : 0,
                .next = g->call_bindings};
            g->call_bindings = binding;
            fprintf(g->out, "EucModule_%zu *euc_m_%zu = (EucModule_%zu *)euc_type_%zu->environment[%zu].data; (void)euc_m_%zu;\n",
                cgen_module_place(g, view).module->id, id, cgen_module_place(g, view).module->id, record->record_type, index, id);
        } else if (d->array) {
            AggregateStorage *view = calloc(1, sizeof(*view));
            if (!view) { cgen_error(g, d->name, "out of memory while binding frozen record initializer data"); return; }
            *view = (AggregateStorage){.symbol = cgen_storage_symbol(d->name->symbol), .layout = cgen_copy_array_layout(g, *d->array),
                .id = id, .owner = g->current, .temporary = true, .view = true, .readonly = true,
                .value_parameter = true, .argument_snapshot = true, .initialized = true, .types = cgen_copy_type_values(g, d->types),
                .shared_binding = d->shared ? id : 0,
                .memory_scope = record->memory_scope, .root = cgen_aggregate_root(record), .next = g->aggregates};
            g->aggregates = view;
            size_t position = cgen_record_dependency_type_position(layout, d);
            for (TypeValue *t = view->types; t; t = t->next) {
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
                cgen_record_environment_scalar(g, t, record->record_type, position++);
                fprintf(g->out, ";\n(void)euc_t_%zu;\n", t->id);
            }
            fprintf(g->out, "const EucRecordType *euc_component_%zu = euc_type_%zu->environment[%zu].type;\n",
                id, record->record_type, index);
            cgen_record_constant_dimensions(g, &view->layout, id, false);
            fprintf(g->out, "const %s *euc_a_%zu = (const %s *)euc_type_%zu->environment[%zu].data;\n"
                "(void)euc_a_%zu; (void)euc_component_%zu;\n",
                cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), id,
                cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), record->record_type, index, id, id);
            if (cgen_array_element_type(g, &view->layout).kind == TYPE_RECORD) {
                view->record_type = id;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_component_%zu", id, id);
                if (view->layout.index.kind != TYPE_UNKNOWN)
                    for (ArrayLayout *a = &view->layout; a; a = a->child) fputs("->element", g->out);
                fprintf(g->out, ";\n(void)euc_type_%zu;\n", id);
            }
        } else {
            Variable *value = calloc(1, sizeof(*value));
            if (!value) { cgen_error(g, d->name, "out of memory while binding frozen record initializer values"); return; }
            *value = (Variable){.symbol = cgen_storage_symbol(d->name->symbol), .type = d->type, .id = id,
                .is_unsigned = d->is_unsigned, .initialized = true, .argument_snapshot = true, .shared = d->shared,
                .owner = g->current, .next = g->variables};
            g->variables = value;
            if (d->type.kind == TYPE_POINTER) {
                value->runtime_value = id;
                fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_type_%zu->environment[%zu].type, "
                    ".data = (void *)euc_type_%zu->environment[%zu].data, .initialized = true, .readonly = true};\n"
                    "(void)euc_field_%zu;\n", id, record->record_type, index, record->record_type, index, id);
            }
            fprintf(g->out, "const %s euc_v_%zu = ", cgen_native_ctype(g, d->type, d->is_unsigned), id);
            cgen_record_native_read_begin(g, d->type, d->is_unsigned);
            fprintf(g->out, "(EucRecordValue){.type = euc_type_%zu->environment[%zu].type, "
                ".data = (void *)euc_type_%zu->environment[%zu].data, .initialized = true}",
                record->record_type, index, record->record_type, index);
            cgen_record_native_read_end(g, d->type, d->name);
            fprintf(g->out, ";\n(void)euc_v_%zu;\n", id);
        }
    }
}

/* Bind fields to their runtime offsets while emitting declaration-order
 * defaults. The ordinary expression and transfer paths then perform the same
 * checks as assignments. These temporary compiler bindings never escape. */

void cgen_dynamic_record_initialize(Generator *g, AggregateStorage *record, RecordLayout *layout)
{
    if (!layout->defaults && !layout->inline_defaults) return;
    if (layout->definition->parameter && !layout->definition->active_variant) {
        fprintf(g->out, "switch (euc_type_%zu->variant_index) {\n", record->record_type);
        for (RecordAlternative *a = layout->definition->alternatives; a;) {
            RecordAlternative *next = a->next;
            while (next && next->shape == a->shape) next = next->next;
            size_t index = 1;
            for (AstNode *arm = layout->definition->variant->as.variant.arms; arm && arm != a->arm; arm = arm->next) index++;
            fprintf(g->out, "case %zu: {\n", index);
            AggregateStorage view = *record;
            view.id = view.record_type = view.payload_type = ++g->serial;
            view.layout.element.identity = a->shape; view.global = false;
            view.module = NULL; view.owner = g->current;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu;\n"
                "unsigned char *euc_a_%zu = (unsigned char *)euc_a_%zu; bool *euc_ai_%zu = (bool *)euc_ai_%zu;\n"
                "(void)euc_type_%zu; (void)euc_a_%zu; (void)euc_ai_%zu;\n",
                view.id, record->record_type, view.id, record->id, view.id, record->id, view.id, view.id, view.id);
            AggregateStorage *saved = g->aggregates;
            view.next = saved; g->aggregates = &view;
            cgen_dynamic_record_initialize(g, &view, cgen_record_layout(g, cgen_array_element_type(g, &view.layout), a->arm));
            g->aggregates = saved;
            fputs("break;\n}\n", g->out);
            a = next;
        }
        fputs("default: euc_check_fail(", g->out); cgen_location(g, layout->definition->variant->span);
        fputs(", \"record variant initializer has no concrete alternative\");\n}\n", g->out);
        return;
    }
    if (layout->definition->any && layout->definition->variant->as.variant.default_value) {
        ConstantValue tag = constant_evaluate(layout->definition->variant->as.variant.default_value, &g->context->diagnostics);
        RecordAlternative *selected = record_model_select_variant(layout->definition, tag).alternative;
        if (!selected) { cgen_error(g, layout->definition->variant, "record default tag does not select a concrete alternative"); return; }
        size_t id = ++g->serial;
        fprintf(g->out, "euc_record_variant_default("); cgen_record_value_expression(g, record);
        fputs(", ", g->out); cgen_location(g, layout->definition->variant->span); fputs(");\n", g->out);
        fprintf(g->out, "EucRecordType euc_variant_view_%zu; EucRecordConstant euc_variant_view_tag_%zu;\n"
            "EucRecordValue euc_variant_value_%zu = euc_record_variant_view(", id, id, id);
        cgen_record_value_expression(g, record);
        fprintf(g->out, ", &euc_variant_view_%zu, &euc_variant_view_tag_%zu, ", id, id);
        cgen_location(g, layout->definition->variant->span); fputs(");\n", g->out);
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_variant_value_%zu.type;\n"
            "unsigned char *euc_a_%zu = euc_variant_value_%zu.data; bool *euc_ai_%zu = euc_variant_value_%zu.flags;\n"
            "(void)euc_type_%zu; (void)euc_a_%zu; (void)euc_ai_%zu;\n", id, id, id, id, id, id, id, id, id);
        AggregateStorage view = *record;
        view.id = view.record_type = view.payload_type = id; view.global = false;
        view.module = NULL; view.owner = g->current;
        view.layout.element.identity = selected->shape;
        RecordLayout *arm = cgen_record_layout(g, cgen_array_element_type(g, &view.layout), selected->arm);
        AggregateStorage *saved = g->aggregates;
        view.next = saved; g->aggregates = &view;
        cgen_dynamic_record_initialize(g, &view, arm);
        g->aggregates = saved;
        return;
    }
    if (!g->borrowed_values) {
        for (RecordField *field = layout->fields; field && !g->failed; field = field->next) {
            if (!field->component->is_constant || !cgen_contains_tracked_pointers(g, field->component->name)) continue;
            fputs("euc_collection_value_retain_checked(euc_record_field_view(", g->out);
            cgen_record_value_expression(g, record); fprintf(g->out, ", (size_t)%zu, ", field->component_index);
            cgen_location(g, field->component->name->span); fputs("), ", g->out);
            cgen_reference_checking(g, NULL); fputs(", ", g->out);
            cgen_location(g, field->component->name->span); fputs(");\n", g->out);
        }
    }
    size_t epoch = g->result_epoch;
    if (layout->inline_defaults) g->result_epoch = ++g->result_generation;
    Variable *variables = g->variables;
    AggregateStorage *arrays = g->aggregates;
    bool global = g->global_declarations, readonly = record->readonly;
    g->global_declarations = false;
    record->readonly = false;
    CallBinding *bindings = g->call_bindings;
    ValueCleanup *temporaries = g->value_cleanups;
    ModuleCleanup *module_temporaries = g->cleanup->modules;
    dynamic_record_environment(g, record, layout);
    AstNode base = {.kind = AST_NAME, .symbol = record->symbol,
        .span = layout->definition->syntax->span, .expression_type = cgen_array_element_type(g, &record->layout),
        .expression_type_state = 2};
    AstNode *previous = NULL;
    size_t scalar = 0;
    AggregateStorage *aggregate = NULL;
    for (RecordField *field = layout->fields; field && !g->failed; field = field->next) {
        AstNode selection = {.kind = AST_SELECT, .symbol = field->component->name->symbol,
            .span = field->component->name->span, .expression_type = field->component->type,
            .expression_type_state = 2};
        selection.as.select.base = &base;
        selection.as.select.field = field->component->name->symbol->name;
        if (field->component->is_constant) {
            if (!field->runtime_constant) continue;
            size_t id = cgen_record_field_view(g, record, field, &selection);
            size_t binding = 0;
            if (field->native && !field->array) {
                ModuleInstance *view = cgen_module_receiver(g, &selection);
                if (!view) break;
                view->result_site = NULL;
                view->shared_binding = field->shared_constant;
                if (field->shared_constant) binding = view->id;
                CallBinding *bound = malloc(sizeof(*bound));
                if (!bound) { cgen_error(g, &selection, "out of memory while binding a record module constant"); break; }
                *bound = (CallBinding){.symbol = field->component->name->symbol, .module = view, .next = g->call_bindings};
                g->call_bindings = bound;
            } else if (field->array) {
                AggregateStorage *view = cgen_described_constant_view(g, field->component->type, field->component->name, id);
                if (view) {
                    view->symbol = field->component->name->symbol;
                    if (field->shared_constant) binding = view->shared_binding = view->id;
                }
            } else {
                Variable *view = cgen_described_scalar_view(g, field->component->type, field->component->name, id, true);
                if (view) {
                    view->symbol = field->component->name->symbol;
                    if (field->shared_constant) { view->shared = true; binding = view->id; }
                }
            }
            if (binding) {
                fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_record_binding(euc_field_%zu.type, "
                    "euc_field_%zu.type->environment_count - 1, ", binding, id, id);
                cgen_location(g, field->component->name->span); fprintf(g->out, ");\n(void)euc_binding_%zu;\n", binding);
            }
            continue;
        }
        if (field->native) {
            size_t id = cgen_record_field_view(g, record, field, &selection);
            fprintf(g->out, "euc_record_value_initialize(euc_field_%zu, ", id);
            cgen_location(g, selection.span); fputs(");\n", g->out);
            if (field->initializer) {
                if (field->array) {
                    AggregateStorage *view = cgen_record_array_field(g, &selection);
                    if (previous != field->component->declaration) {
                        aggregate = cgen_aggregate_value(g, field->initializer);
                        previous = field->component->declaration;
                    }
                    if (view && aggregate && cgen_array_compatible(g, view, aggregate, field->initializer))
                        cgen_value_copy(g, cgen_aggregate_place(g, view), (ValueOperand){.place = cgen_aggregate_place(g, aggregate),
                            .site = field->initializer, .borrowed = field->next && field->next->component->declaration == field->component->declaration});
                } else {
                    AstNode assignment = {.kind = AST_ASSIGN, .scope = field->initializer->scope,
                        .span = field->initializer->span, .as.assignment = {.target = &selection, .value = field->initializer}};
                    cgen_module_assign(g, &assignment,
                        field->next && field->next->component->declaration == field->component->declaration);
                    /* The selection is reused for the next field. A receiver
                     * cache must not keep its temporary AST address. */
                    ModuleInstance *view = !g->failed ? cgen_module_receiver(g, &selection) : NULL;
                    if (view) view->result_site = NULL;
                }
            }
        } else if (field->array) {
            AggregateStorage *view = cgen_record_array_field(g, &selection);
            if (!view) break;
            view->symbol = field->component->name->symbol;
            if (cgen_dynamic_record(g, view))
                cgen_dynamic_record_initialize(g, view, cgen_record_layout(g, cgen_array_element_type(g, &view->layout), &selection));
            else cgen_array_initialize(g, view);
            if (!field->initializer) continue;
            if (previous != field->component->declaration) {
                aggregate = cgen_aggregate_value(g, field->initializer);
                if (!aggregate) break;
                cgen_array_ready(g, aggregate, field->initializer);
                previous = field->component->declaration;
            }
            if (cgen_array_compatible(g, view, aggregate, field->initializer))
                cgen_value_copy(g, cgen_aggregate_place(g, view), (ValueOperand){.place = cgen_aggregate_place(g, aggregate),
                    .site = field->initializer, .borrowed = field->next && field->next->component->declaration == field->component->declaration});
        } else {
            Variable *view = cgen_record_field(g, &selection);
            if (!view) break;
            view->symbol = field->component->name->symbol;
            if (!field->initializer) continue;
            if (previous != field->component->declaration) {
                scalar = cgen_expression(g, field->initializer);
                if (cgen_wide(field->component->type)) scalar = cgen_convert(g, scalar, g->last_unsigned,
                    field->is_unsigned, field->initializer);
                cgen_check_range(g, field->component->type, scalar, field->is_unsigned, field->initializer);
                previous = field->component->declaration;
            }
            cgen_value_copy(g, cgen_native_place(g, view), (ValueOperand){.temporary = scalar, .site = field->initializer,
                .borrowed = field->next && field->next->component->declaration == field->component->declaration});
        }
    }
    /* Constructor temporaries belong to this element, including result
     * contexts whose C bindings live inside the generated element loop. */
    cgen_release_value_temporaries(g, temporaries, 0, layout->definition->syntax->span);
    /* Native module-array result frames can be declared inside an active
     * variant arm. Finalize them before that C block ends, using the existing
     * scope cleanup emitter; their backing memory keeps its original owner. */
    if (g->cleanup->modules != module_temporaries) {
        CleanupScope completed = {.modules = g->cleanup->modules};
        ModuleCleanup *last = completed.modules;
        while (last->next != module_temporaries) last = last->next;
        last->next = NULL;
        g->cleanup->modules = module_temporaries;
        cgen_release_scope(g, &completed, layout->definition->syntax->span);
    }
    while (g->variables != variables) {
        Variable *next = g->variables->next; free(g->variables); g->variables = next;
    }
    while (g->aggregates != arrays) {
        AggregateStorage *next = g->aggregates->next; free(g->aggregates); g->aggregates = next;
    }
    cgen_restore_call_bindings(g, bindings);
    g->global_declarations = global;
    record->readonly = readonly;
    g->result_epoch = epoch;
}

static void dynamic_record_declaration(Generator *g, AstNode *node, ExpressionType type,
                                       RecordLayout *layout, TypeValue *types, AggregateStorage *type_source)
{
    AstNode *value = node->as.declaration.value;
    bool literal_value = node->kind == AST_CONST_DECL && value &&
        (value->kind == AST_STRUCTURED_CONSTANT ||
         (value->parentheses && (semantic_expression_type(g->context, value).kind != TYPE_RECORD ||
          !cgen_aggregate_equal(g, type, semantic_expression_type(g->context, value)))));
    AggregateStorage *source = value && !literal_value ? cgen_aggregate_value(g, value) : NULL;
    if (source && !node->as.declaration.type) cgen_aggregate_source_profile(g, source, value);
    if (g->failed) return;
    g->uses_record_runtime = true;
    cgen_ensure_memory_scope(g);
    size_t descriptor = 0;
    RecordEmission emission = cgen_record_emission_begin(g, true);
    if (!type_source && (node->as.declaration.type || !source))
        descriptor = cgen_record_type_emission(g, layout, &emission.types);
    g->emit_type_environment = emission.previous_environment;
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *record = cgen_aggregate_storage(g, name->symbol);
        bool existing = record && record->captured;
        if (!existing) {
            record = calloc(1, sizeof(*record));
            if (!record) { cgen_error(g, name, "out of memory while declaring a dynamic record"); break; }
            *record = (AggregateStorage){.symbol = name->symbol, .layout = cgen_record_storage_layout(g, type, name),
                .id = ++g->serial, .types = types, .global = g->global_declarations,
                .owner = g->current, .readonly = node->kind == AST_CONST_DECL,
                .memory_scope = g->cleanup->id, .next = g->aggregates};
            record->record_type = record->id;
            if (!node->as.declaration.type && source) record->types = source->types;
            g->aggregates = record;
        } else {
            record->layout = cgen_record_storage_layout(g, type, name);
            record->memory_scope = g->cleanup->id;
            if (node->as.declaration.type && record->types != types) cgen_type_value_copy(g, record->types, types);
            if (!node->as.declaration.type && source) cgen_type_value_copy(g, record->types, source->types);
        }
        AggregateStorage *profile = type_source ? type_source : !descriptor ? source : NULL;
        record->layout.record_context = profile ? cgen_aggregate_record_context(g, profile) : g->current_variant;
        FILE *storage = record->global ? g->globals : g->out;
        if (!existing) fprintf(storage, "%sconst EucRecordType *euc_type_%zu;\n%sunsigned char *euc_a_%zu;\n%sbool *euc_ai_%zu;\n",
            record->global ? "static " : "", record->id, record->global ? "static " : "", record->id,
            record->global ? "static " : "", record->id);
        fprintf(g->out, "euc_type_%zu = euc_record_type_capture(&euc_memory_%zu, ", record->id, record->memory_scope);
        if (descriptor) fprintf(g->out, "&euc_rt_%zu", descriptor);
        else fprintf(g->out, "euc_type_%zu", type_source ? type_source->record_type : source->record_type);
        fputs(", ", g->out); cgen_location(g, name->span); fputs(");\n", g->out);
        fprintf(g->out, "EucRecordValue euc_storage_%zu = euc_record_value_allocate(&euc_memory_%zu, euc_type_%zu, ",
            record->id, record->memory_scope, record->id);
        cgen_location(g, name->span); fputs(");\n", g->out);
        fprintf(g->out, "euc_a_%zu = euc_storage_%zu.data; euc_ai_%zu = euc_storage_%zu.flags;\n"
            "(void)euc_a_%zu; (void)euc_ai_%zu;\n", record->id, record->id, record->id, record->id, record->id, record->id);
        if (literal_value) runtime_aggregate_literal(g, record, value);
        else if (!source || node->kind != AST_CONST_DECL) cgen_dynamic_record_initialize(g, record, layout);
        if (source && cgen_array_compatible(g, record, source, value)) {
            cgen_array_ready(g, source, value);
            cgen_array_copy(g, record, source, value);
        }
    }
    cgen_record_emission_end(g, &emission);
}

void cgen_record_declaration(Generator *g, AstNode *node, ExpressionType type)
{
    if (node->as.declaration.address) { cgen_fixed_declaration(g, node); return; }
    AggregateStorage *captured = cgen_aggregate_storage(g, node->as.declaration.names->symbol);
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_type_source(g, node->as.declaration.type, &type_view);
    if (g->failed) return;
    TypeValue *types = type_source ? type_source->types : captured && captured->captured ? captured->types :
        cgen_array_type_values(g, node->as.declaration.type, g->current, false);
    if (!type_source && g->global_declarations && (!captured || !captured->module))
        cgen_type_value_storage(g, g->globals, types, "static ");
    CallBinding *saved_types = g->call_bindings;
    if (node->as.declaration.type) {
        if (!type_source) cgen_freeze_type_values(g, types, g->global_declarations || (captured && captured->captured));
        cgen_bind_type_values(g, types);
        if (!type_source) cgen_define_type(g, node->as.declaration.type);
    }
    RecordLayout *layout = cgen_record_layout(g, type, node);
    if (!layout) { cgen_restore_call_bindings(g, saved_types); return; }
    if (layout->dynamic) {
        dynamic_record_declaration(g, node, type, layout, types, type_source);
        cgen_restore_call_bindings(g, saved_types);
        return;
    }
    AstNode *source_node = node->as.declaration.value;
    bool literal_value = node->kind == AST_CONST_DECL && source_node &&
        (source_node->kind == AST_STRUCTURED_CONSTANT ||
         (source_node->parentheses && (semantic_expression_type(g->context, source_node).kind != TYPE_RECORD ||
          !cgen_aggregate_equal(g, type, semantic_expression_type(g->context, source_node)))));
    bool runtime_literal = literal_value && cgen_aggregate_literal_needs_runtime(g, type, source_node);
    if (literal_value && !runtime_literal && !cgen_record_literal_values(g, layout, source_node)) { cgen_restore_call_bindings(g, saved_types); return; }
    if (literal_value && !runtime_literal) record_literal_checks(g, type, NULL, source_node);
    AggregateStorage *inferred = !node->as.declaration.type && source_node && !literal_value ?
        cgen_aggregate_value(g, source_node) : NULL;
    if (inferred) cgen_aggregate_source_profile(g, inferred, source_node);
    if (g->failed) { cgen_restore_call_bindings(g, saved_types); return; }
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *record = cgen_aggregate_storage(g, name->symbol);
        bool existing = record && record->captured;
        if (!existing) {
            record = calloc(1, sizeof(*record));
            if (!record) { cgen_error(g, name, "out of memory while declaring a record"); return; }
            *record = (AggregateStorage){.symbol = name->symbol, .layout = cgen_record_storage_layout(g, type, name),
                .id = ++g->serial, .types = types, .global = g->global_declarations, .owner = g->current,
                .readonly = node->kind == AST_CONST_DECL, .literal = literal_value && !runtime_literal, .next = g->aggregates};
            g->aggregates = record;
            FILE *outer = g->out;
            g->out = record->global ? g->globals : outer;
            fprintf(g->out, "%s%s%s euc_a_%zu[1] = {", record->global ? "static " : "", literal_value && !runtime_literal ? "const " : "",
                    layout->native_name, record->id);
            if (literal_value && !runtime_literal) cgen_record_literal_data(g, layout, source_node); else fputc('0', g->out);
            fprintf(g->out, "};\n%s%sbool euc_ai_%zu[%zu] = {", record->global ? "static " : "", literal_value && !runtime_literal ? "const " : "",
                    record->id, layout->flags ? layout->flags : 1);
            if (literal_value && !runtime_literal && layout->flags)
                for (size_t i = 0; i < layout->flags; i++) fputs(i ? ", true" : "true", g->out);
            else fputs("false", g->out);
            fputs("};\n", g->out);
            g->out = outer;
        } else {
            fprintf(g->out, "memset(euc_a_%zu, 0, sizeof euc_a_%zu);\nmemset(euc_ai_%zu, 0, sizeof euc_ai_%zu);\n",
                    record->id, record->id, record->id, record->id);
            if (literal_value && !runtime_literal) {
                fprintf(g->out, "euc_a_%zu[0] = (%s)", record->id, layout->native_name);
                cgen_record_literal_data(g, layout, source_node);
                fputs(";\n", g->out);
                for (size_t i = 0; i < layout->flags; i++) fprintf(g->out, "euc_ai_%zu[%zu] = true;\n", record->id, i);
            }
        }
        fprintf(g->out, "(void)euc_a_%zu;\n(void)euc_ai_%zu;\n", record->id, record->id);
        if (type_source) {
            record_type_binding(g, record, type_source, name);
        } else if (inferred) {
            record_type_binding(g, record, inferred, name);
            if (!existing) record->types = inferred->types;
            else cgen_type_value_copy(g, record->types, inferred->types);
        } else if (record->record_type || layout->type_owner || cgen_record_runtime_arguments(g, layout) ||
            (g->definition.owner && cgen_contains_tracked_pointers(g, type.identity))) freeze_record_type(g, record, name);
        if (runtime_literal) runtime_aggregate_literal(g, record, source_node);
        else if (!literal_value && (node->kind != AST_CONST_DECL || !source_node)) cgen_array_initialize(g, record);
    }
    if (source_node && !literal_value && !g->failed) {
        AggregateStorage *source = inferred ? inferred : cgen_aggregate_value(g, source_node);
        if (!source) return;
        cgen_array_ready(g, source, source_node);
        for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
            AggregateStorage *record = cgen_aggregate_storage(g, name->symbol);
            if (cgen_array_compatible(g, record, source, source_node)) cgen_array_copy(g, record, source, source_node);
            if (!node->as.declaration.type) {
                if (record->captured) cgen_type_value_copy(g, record->types, source->types);
                else record->types = source->types;
            }
        }
    }
    cgen_restore_call_bindings(g, saved_types);
}

void cgen_define_scalar_type(Generator *g, AstNode *syntax, ExpressionType type)
{
    if (!syntax || syntax->kind != AST_APPLY || !syntax->type_preconditions) return;
    CallBinding *saved = g->call_bindings;
    TypeValue *arguments = cgen_array_type_values(g, syntax, g->current, false);
    cgen_freeze_type_values_mode(g, arguments, false, true);
    cgen_bind_type_values(g, arguments);
    cgen_define_type(g, syntax);
    cgen_freeze_scalar_range(g, type);
    cgen_restore_call_bindings(g, saved);
}

void cgen_type_preconditions(Generator *g, AstNode *syntax)
{
    if (!syntax || !syntax->type_preconditions || syntax->kind == AST_MODULE_TYPE ||
        (syntax->type_instance && syntax->type_instance->kind == AST_MODULE_TYPE)) return;
    TypeValue *arguments = cgen_array_type_values(g, syntax, g->current, false);
    for (TypeValue *t = arguments; t && !g->failed; t = t->next) {
        CallBinding *bound = cgen_call_binding(g, t->proxy);
        if (!bound) cgen_freeze_type_value(g, t, false, false);
        else {
            t->id = bound->value; t->aggregate = bound->array; t->module = bound->module;
            t->shared_binding = bound->shared_binding; t->is_unsigned = bound->is_unsigned;
        }
        cgen_bind_type_input(g, t);
    }
    for (AstNode *pre = syntax->type_preconditions; pre && !g->failed; pre = pre->next)
        cgen_type_precondition(g, pre, false);
}

/* Elaborate definitions written here; named element types already own their
 * constants in the scope where those types were defined. */
void cgen_define_type(Generator *g, AstNode *type)
{
    bool borrowed = g->borrowed_values; g->borrowed_values = true;
    CallBinding *saved = g->call_bindings;
    NodeStack stack = {0};
    cgen_push_node(g, &stack, type);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        cgen_type_preconditions(g, n);
        AstNode *definition = cgen_projected_type_definition(g, n);
        if (definition) cgen_push_node(g, &stack, definition);
        else if (n->kind == AST_APPLY && n->type_instance) {
            AstNode *shape = n->type_instance->kind == AST_ARRAY_TYPE ? n->type_instance :
                semantic_component_shape(g->context, n);
            cgen_push_node(g, &stack, shape ? shape : n->type_instance);
        }
        else if (n->kind == AST_ARRAY_TYPE) {
            cgen_push_node(g, &stack, n->as.type_form.element);
            if (g->context->has_type_preconditions) cgen_push_node(g, &stack, n->as.type_form.index);
        }
        else if (n->kind == AST_MODULE_TYPE && cgen_module_namespace(g, n)) cgen_module_definition(g, n, n);
        else if (n->kind == AST_RECORD_TYPE) {
            RecordTemplate *model = record_model_get(g->context, &g->record_templates, n);
            if (!model) {
                if (g->context->diagnostics.errors) g->failed = true;
                else cgen_error(g, n, "out of memory while preparing record constants");
                break;
            }
            if (model->any) {
                for (RecordAlternative *a = model->alternatives; a; a = a->next)
                    if (!a->next || a->shape != a->next->shape) cgen_push_node(g, &stack, a->shape);
            }
            cgen_push_node(g, &stack, n->as.type_form.members);
        }
        else if (n->kind == AST_VARIANT) {
            ConstantValue tag;
            AstNode *arm = semantic_known_variant_arm(g->context, n, &tag);
            if (arm) cgen_push_node(g, &stack, arm->as.arm.body);
            cgen_push_node(g, &stack, n->next);
        }
        else if (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL) {
            cgen_push_node(g, &stack, n->next);
            if (n->kind == AST_CONST_DECL && cgen_runtime_record_constant(g, n->as.declaration.names)) {
                if (!n->as.declaration.names->symbol->constant_origin) cgen_declaration(g, n);
            }
            else cgen_push_node(g, &stack, n->as.declaration.type);
        }
    }
    ast_nodes_dispose(&stack);
    cgen_restore_call_bindings(g, saved);
    g->borrowed_values = borrowed;
}

static void module_binding_hook(Generator *g, ModuleNamespace *module, Symbol *symbol,
                                  size_t id, ValuePlace source)
{
    if (!g->write_hooks) return;
    fprintf(g->out, "euc_self_%zu->binding_%zu = (EucInvariantBinding){.source = ", module->id, id);
    cgen_write_hook_value(g, source);
    if (cgen_module_exports(module, symbol))
        fprintf(g->out, ", .owner = {euc_invariant_binding_check, &euc_self_%zu->assignment_binding}", module->id);
    fputs("};\n", g->out);
}

/* Keep alias lifetime and capture-slot preparation together for each kind. */
static void bind_aggregate(Generator *g, AstNode *b, AstNode *source, AggregateStorage *target)
{
    if (semantic_expression_type(g->context, source).kind == TYPE_ARRAY)
        cgen_aggregate_source_profile(g, target, source);
    AggregateStorage *alias = cgen_aggregate_storage(g, b->as.binding.name->symbol);
    /* Ordinary direct bindings already share the canonical storage symbol. */
    bool component = alias && alias->module && alias->symbol == b->as.binding.name->symbol;
    if (!component && !binding_needs_view(source)) return;
    bool existing = alias && alias->captured;
    if (!existing) {
        alias = calloc(1, sizeof(*alias));
        if (!alias) { cgen_error(g, b, "out of memory while generating an array binding"); return; }
        *alias = *target;
        alias->symbol = b->as.binding.name->symbol;
        alias->id = ++g->serial;
        alias->record_type = 0;
        alias->owner = g->current;
        alias->global = g->global_declarations;
        alias->captured = false;
        alias->binding = true;
        alias->next = g->aggregates;
        g->aggregates = alias;
        if (alias->global) alias->layout = cgen_copy_array_layout(g, target->layout);
    }
    alias->field = target->field;
    alias->readonly = !(b->flags & AST_FLAG_VAR) || aggregate_readonly(g, target);
    alias->reference = true;
    alias->view = true;
    alias->root = cgen_aggregate_root(target);
    alias->offset = target->offset;
    alias->offset_known = cgen_known_array_offset(target);
    if (!existing) alias->value_parameter = target->value_parameter;
    if (!component) {
        if (!existing) fprintf(alias->global ? g->globals : g->out,
            "%sEucMemoryScope *euc_owner_%zu;\n", alias->global ? "static " : "", alias->id);
        fprintf(g->out, "euc_owner_%zu = ", alias->id);
        cgen_aggregate_memory_owner(g, target);
        fprintf(g->out, ";\n(void)euc_owner_%zu;\n", alias->id);
        alias->memory_owner = alias->id;
    }
    if (component && alias->runtime_value) {
        AggregateStorage view = {0};
        if (!target->runtime_value) view = cgen_aggregate_runtime_view(g, target, source);
        fprintf(g->out, "euc_field_%zu = ", alias->runtime_value);
        if (target->runtime_value) fprintf(g->out, "euc_field_%zu", target->runtime_value);
        else cgen_record_value_expression(g, &view);
        fputs(";\n", g->out);
        if (alias->readonly) fprintf(g->out, "euc_field_%zu.readonly = true;\n", alias->runtime_value);
        cgen_dimension_copy(g, &alias->layout, &target->layout);
        cgen_type_value_copy(g, alias->types, target->types);
        if (!alias->readonly) module_binding_hook(g, alias->module, alias->symbol, alias->id, cgen_aggregate_place(g, target));
        return;
    }
    if (alias->global && !alias->module) {
        fprintf(g->globals, "static %s%s *euc_a_%zu;\n",
                alias->readonly ? "const " : "", cgen_native_ctype(g, cgen_array_element_type(g, &alias->layout), alias->layout.is_unsigned), alias->id);
        if (!alias->value_parameter) fprintf(g->globals, "static %sbool *euc_ai_%zu;\n", alias->readonly ? "const " : "", alias->id);
        cgen_dimension_storage(g->globals, &alias->layout, "static ");
    } else if (!existing)
        fprintf(g->out, "%s%s *", alias->readonly ? "const " : "", cgen_native_ctype(g, cgen_array_element_type(g, &alias->layout), alias->layout.is_unsigned));
    fprintf(g->out, "euc_a_%zu = euc_a_%zu;\n(void)euc_a_%zu;\n", alias->id, target->id, alias->id);
    if (!alias->value_parameter) {
        if (!existing && !alias->global) fprintf(g->out, "%sbool *", alias->readonly ? "const " : "");
        fprintf(g->out, "euc_ai_%zu = euc_ai_%zu;\n(void)euc_ai_%zu;\n", alias->id, target->id, alias->id);
    }
    if (existing || alias->global) cgen_dimension_copy(g, &alias->layout, &target->layout);
    if (existing) cgen_type_value_copy(g, alias->types, target->types);
    AggregateStorage typed = *target;
    if (alias->payload_type && !typed.record_type) {
        RecordEmission emission = cgen_record_emission_begin(g, true);
        size_t type = cgen_record_type_emission(g, cgen_record_layout(g, cgen_array_element_type(g, &target->layout), source), &emission.types);
        g->emit_type_environment = emission.previous_environment;
        typed.record_type = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = ", typed.record_type);
        if (alias->module) {
            fprintf(g->out, "euc_record_type_capture(&euc_memory_%zu, &euc_rt_%zu, ", alias->module->id, type);
            cgen_location(g, source->span); fputc(')', g->out);
        } else fprintf(g->out, "&euc_rt_%zu", type);
        fputs(";\n", g->out);
        cgen_record_emission_end(g, &emission);
    }
    record_type_binding(g, alias, &typed, source);
    if (alias->payload_type)
        fprintf(g->out, "euc_type_%zu = euc_type_%zu;\n(void)euc_type_%zu;\n",
            alias->payload_type, cgen_aggregate_payload_type(&typed), alias->payload_type);
    if (g->write_hooks && !alias->readonly) {
        if (alias->module) {
            module_binding_hook(g, alias->module, alias->symbol, alias->id, cgen_aggregate_place(g, target));
            return;
        }
        if (!existing) fprintf(alias->global ? g->globals : g->out, "%sEucInvariant euc_hook_%zu%s;\n",
            alias->global ? "static " : "", alias->id, alias->global ? "" : " = {0}");
        fprintf(g->out, "euc_hook_%zu = ", alias->id); cgen_write_hook_value(g, cgen_aggregate_place(g, target));
        fprintf(g->out, ";\n(void)euc_hook_%zu;\n", alias->id);
        alias->write_hook = alias->id;
    }
}

static void bind_scalar(Generator *g, AstNode *b, AstNode *source, Variable *target)
{
    ScalarBindingBounds *bounds = cgen_scalar_binding_bounds(g, b->as.binding.name->symbol);
    if (bounds && bounds->value_profile) cgen_copy_scalar_profile(g, bounds->slot, target, source);
    else if (bounds && g->checks) {
        for (size_t i = 0; i < 2 && !g->failed; i++) {
            Variable *slot = bounds->values[i];
            if (!slot) continue;
            size_t value = cgen_storage_range_bound(g, target, source, i != 0);
            if (cgen_wide(slot->type)) value = cgen_convert(g, value, g->last_unsigned, slot->is_unsigned, source);
            cgen_value_copy(g, cgen_native_place(g, slot), (ValueOperand){.temporary = value});
        }
    }
    Variable *slot = cgen_variable(g, b->as.binding.name->symbol);
    if (slot && slot->module && slot->reference && slot->symbol == b->as.binding.name->symbol) {
        if (slot->runtime_value) {
            cgen_module_field(g, slot, "bound_value");
            fprintf(g->out, " = euc_field_%zu;\n", target->runtime_value);
            if (slot->readonly) {
                cgen_module_field(g, slot, "bound_value"); fputs(".readonly = true;\n", g->out);
            }
            if (!slot->readonly) module_binding_hook(g, slot->module, slot->symbol, slot->id, cgen_native_place(g, target));
            return;
        }
        cgen_module_field(g, slot, "euc_v"); fputs(" = ", g->out); cgen_variable_address(g, target);
        fputs(";\n", g->out); cgen_module_field(g, slot, "euc_i"); fputs(" = ", g->out);
        initialization_address(g, target); fputs(";\n", g->out);
        if (g->checks) {
            cgen_module_field(g, slot, "euc_origin"); fputs(" = ", g->out);
            cgen_reference_origin(g, cgen_native_place(g, target)); fputs(";\n", g->out);
        }
        if (!slot->readonly)
            module_binding_hook(g, slot->module, slot->symbol, slot->id, cgen_native_place(g, target));
        slot->array = target->array;
        slot->field = target->field;
        slot->element_index = target->element_index;
        slot->index_known = target->index_known;
        if (target->module == slot->module && !target->receiver && !target->array)
            slot->alias_id = target->alias_id ? target->alias_id : target->reference ? 0 : target->id;
        return;
    }
    bool captured = slot && slot->captured && slot->reference;
    bool global_view = g->global_declarations && (target->module || cgen_value_write_hook(g, cgen_native_place(g, target)));
    if ((bounds || source->kind == AST_APPLY || source->kind == AST_SELECT ||
         cgen_collection_access_node(g, source)) && (captured || global_view)) {
        bool existing = slot && slot->captured && slot->reference;
        if (!existing) {
            slot = calloc(1, sizeof(*slot));
            if (!slot) { cgen_error(g, b, "out of memory while binding a scalar field"); return; }
            *slot = (Variable){.symbol = b->as.binding.name->symbol, .type = target->type,
                .id = ++g->serial, .is_unsigned = target->is_unsigned, .reference = true,
                .readonly = !(b->flags & AST_FLAG_VAR), .track_initialization = true,
                .global = g->global_declarations, .owner = g->current, .next = g->variables};
            g->variables = slot;
            FILE *out = slot->global ? g->globals : g->out;
            fprintf(out, "%s%s%s *euc_v_%zu;\n%s%sbool *euc_i_%zu;\n", slot->global ? "static " : "",
                slot->readonly ? "const " : "", cgen_native_ctype(g, slot->type, slot->is_unsigned), slot->id,
                slot->global ? "static " : "", slot->readonly ? "const " : "", slot->id);
        }
        if (g->checks) {
            if (!existing) fprintf(slot->global ? g->globals : g->out,
                "%sEucReferenceOrigin euc_origin_%zu;\n", slot->global ? "static " : "", slot->id);
            slot->reference_origin = slot->id;
            fprintf(g->out, "euc_origin_%zu = ", slot->id);
            cgen_reference_origin(g, cgen_native_place(g, target));
            fprintf(g->out, "; (void)euc_origin_%zu;\n", slot->id);
        }
        fprintf(g->out, "euc_v_%zu = ", slot->id); cgen_variable_address(g, target);
        fprintf(g->out, ";\neuc_i_%zu = ", slot->id); initialization_address(g, target); fputs(";\n", g->out);
        fprintf(g->out, "(void)euc_v_%zu; (void)euc_i_%zu;\n", slot->id, slot->id);
        if (g->write_hooks && !slot->readonly) {
            if (!existing) fprintf(slot->global ? g->globals : g->out,
                "%sEucInvariant euc_hook_%zu;\n", slot->global ? "static " : "", slot->id);
            fprintf(g->out, "euc_hook_%zu = ", slot->id); cgen_write_hook_value(g, cgen_native_place(g, target));
            fprintf(g->out, ";\n(void)euc_hook_%zu;\n", slot->id);
            slot->write_hook = slot->id;
        }
        slot->array = target->array;
        slot->field = target->field;
        slot->element_index = target->element_index;
        slot->index_known = target->index_known;
        target = slot;
    }
    Binding *binding = malloc(sizeof(*binding));
    if (!binding) { cgen_error(g, b, "out of memory while generating a binding"); return; }
    *binding = (Binding){.symbol = b->as.binding.name->symbol,
                         .target = target, .next = g->bindings};
    g->bindings = binding;
}

/* Inspect the frozen names, never their source recipes: subscripts and
 * pointer operands have already been evaluated by the binding itself. */
static ReferencePlace bound_reference(Generator *g, AstNode *binding)
{
    Symbol *symbol = binding->as.binding.name->symbol;
    ModuleInstance *module = cgen_module_instance(g, symbol);
    if (module) return (ReferencePlace){.module = module};
    AggregateStorage *array = cgen_aggregate_storage(g, symbol);
    if (array) return (ReferencePlace){.native = cgen_aggregate_place(g, array)};
    Variable *scalar = cgen_variable(g, symbol);
    if (scalar) return (ReferencePlace){.native = cgen_native_place(g, scalar)};
    cgen_error(g, binding, "C generation cannot locate a bound variable");
    return (ReferencePlace){0};
}

void cgen_bind_declarations(Generator *g, AstNode *bindings)
{
    for (AstNode *binding = bindings; binding && !g->failed; binding = binding->next) {
        AstNode *source = binding->as.binding.value;
        cgen_bound_counter_begin(g, binding);
        AstNode *object = cgen_collection_binding_root(g, source);
        g->binding_object = object;
        ModuleBindingOwner *saved_owner = g->binding_owner;
        g->binding_owner = NULL;
        ModuleNamespace *module = g->current ? g->current->module : NULL;
        for (ModuleBindingOwner *owner = module ? module->binding_owners : NULL; owner; owner = owner->next)
            if (owner->binding == binding) { g->binding_owner = owner; break; }
        ExpressionType type = semantic_expression_type(g->context, source);
        ModuleInstance *alias = cgen_module_instance(g, binding->as.binding.name->symbol);
        if (alias) {
            ModuleInstance *target = cgen_module_receiver(g, source);
            if (!target) {
                if (!g->failed) cgen_error(g, source, "module binding requires an addressable module variable");
                return;
            }
            if (!alias->parent) {
                alias->module = cgen_module_place(g, target).module;
                alias->identity = cgen_module_instance_identifier(g, source, source->scope);
                alias->context = cgen_module_place(g, target).context;
            }
            size_t index = 0;
            size_t hook = g->write_hooks ? cgen_prepare_module_reference_hook(g, target, alias->parent ? alias : NULL, &index) : 0;
            if (!alias->parent) fprintf(g->out, "EucModule_%zu *euc_m_%zu = ", cgen_module_place(g, alias).module->id, alias->id);
            else fprintf(g->out, "euc_self_%zu->child_%zu = ", alias->parent->id, alias->id);
            cgen_module_pointer(g, target); fputs(";\n(void)", g->out);
            cgen_module_pointer(g, alias); fputs(";\n", g->out);
            if (g->write_hooks) {
                if (!alias->parent) {
                    fprintf(g->out, "EucInvariant euc_mh_%zu = ", alias->id);
                    cgen_prepared_module_hook(g, target, hook);
                    fprintf(g->out, ";\n(void)euc_mh_%zu;\n", alias->id);
                } else {
                    fprintf(g->out, "euc_self_%zu->module_hook_%zu = (EucInvariantBinding){.source = ", alias->parent->id, alias->id);
                    cgen_prepared_module_hook(g, target, hook);
                    if (alias->parent->invariant.routine && cgen_module_exports(alias->parent, alias->symbol))
                        fprintf(g->out, ", .owner = {euc_w_%zu, euc_self_%zu}",
                            cgen_module_write_check(g, alias->parent, NULL), alias->parent->id);
                    fputs("};\n", g->out);
                }
            }
        } else if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
            AggregateStorage *target = cgen_aggregate_value(g, source);
            if (!target) return;
            bind_aggregate(g, binding, source, target);
        } else {
            Variable *target = cgen_scalar_target(g, source);
            if (!target) {
                cgen_error(g, source, "C generation requires a directly addressable scalar binding target");
                return;
            }
            bind_scalar(g, binding, source, target);
        }
        ReferencePlace current = bound_reference(g, binding);
        cgen_bound_counter_bind(g, binding, current);
        for (AstNode *prior = bindings; prior != binding && !g->failed; prior = prior->next)
            cgen_check_reference_overlap(g, current, bound_reference(g, prior), source, prior->span,
                REPORT_BINDING,
                "bound variables overlap", "previous overlapping binding is here");
        g->binding_object = NULL;
        g->binding_owner = saved_owner;
    }
}

void cgen_module_argument_range(Generator *g, Variable *target, size_t value, AstNode *site)
{
    if (cgen_type_input_deferred(g, site)) return;
    if (!cgen_runtime_scalar_range(g, target->type)) {
        cgen_check_range(g, target->type, value, target->is_unsigned, site);
        return;
    }
    if (!cgen_checks_enabled(g, site)) return;
    size_t lower = cgen_expression(g, target->type.range->as.range.lower);
    bool lower_unsigned = g->last_unsigned;
    size_t upper = cgen_expression(g, target->type.range->as.range.upper);
    bool upper_unsigned = g->last_unsigned;
    ScalarBounds bounds = {.lower = lower, .upper = upper,
        .lower_unsigned = lower_unsigned, .upper_unsigned = upper_unsigned};
    cgen_emit_scalar_range_check(g, bounds, value, target->is_unsigned, site);
}
