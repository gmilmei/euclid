#include "cgen_bound_objects.h"
#include "cgen_routines.h"
#include "cgen_integer.h"
#include "cgen_io.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_module_frames.h"
#include "cgen_machine.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "cgen_collections.h"
#include "type_access.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static void array_argument_body(Generator *g, ExprFrame *f, AggregateStorage *source);
static void module_definition_captures(Generator *g, Routine *r, AstNode *type, NodeStack *expressions);

const ModuleReferenceBinding *cgen_native_binding(Generator *g,
    ModuleInstance *instance, AggregateStorage *array)
{
    RoutineVariant *variant = g->current_variant;
    for (size_t i = 0; variant && i < variant->count; i++) {
        const ModuleReferenceBinding *binding = &variant->bindings[i];
        if ((instance && binding->instance == instance) || (array && binding->array == array)) return binding;
    }
    for (size_t i = 0; i < g->native_binding_count; i++) {
        const ModuleReferenceBinding *binding = &g->native_bindings[i];
        if ((instance && binding->instance == instance) || (array && binding->array == array)) return binding;
    }
    return NULL;
}

Routine *cgen_routine(Generator *g, Symbol *symbol)
{
    for (Routine *r = g->routines; r; r = r->next)
        if (r->symbol == symbol) return r;
    return NULL;
}

/* Signature and call emission walk the same ABI components in the same order.
 * The prepared place defines the contract; a call supplies its current view. */
size_t cgen_shared_capture_id(const Capture *capture)
{
    if (capture->place.kind == VALUE_NATIVE)
        return capture->place.storage.scalar->shared ? capture->place.storage.scalar->id : 0;
    if (capture->place.kind == VALUE_AGGREGATE)
        return capture->place.storage.aggregate->shared_binding ? capture->place.storage.aggregate->id : 0;
    return 0;
}

void cgen_capture_argument(Generator *g, FILE *out, ModuleInstance *environment,
                             const char *prefix, size_t id)
{
    if (environment) {
        cgen_module_pointer(g, environment);
        fprintf(out, "->capture_%s_%zu", prefix, id);
    } else fprintf(out, "%s_%zu", prefix, id);
}

void cgen_emit_capture_interface(Generator *g, const Capture *capture,
                                     ValuePlace place, InterfaceOutput output, ModuleInstance *environment)
{
    if (output == INTERFACE_LOCAL) {
        size_t id = place.kind == VALUE_NATIVE ? place.storage.scalar->id : place.storage.aggregate->id;
        if (place.kind == VALUE_NATIVE) {
            fprintf(g->out, "euc_c_%zu, euc_ci_%zu", id, id);
            if (g->checks) fprintf(g->out, ", euc_origin_%zu", id);
        } else {
            AggregateStorage *a = place.storage.aggregate;
            fprintf(g->out, "euc_a_%zu", id);
            if (place.has_flags) fprintf(g->out, ", euc_ai_%zu", id);
            fprintf(g->out, ", euc_owner_%zu", id);
            if (g->write_hooks && capture->writable) fprintf(g->out, ", euc_hook_%zu", id);
            for (const ArrayLayout *layout = place.type.array; layout; layout = layout->child)
                if (layout->dynamic) fprintf(g->out, ", euc_shape_%zu", layout->runtime_id);
            for (const TypeValue *t = a->types; t; t = t->next)
                fprintf(g->out, ", euc_t_%zu", t->id);
            if (a->record_type) fprintf(g->out, ", euc_type_%zu", a->record_type);
            if (a->payload_type) fprintf(g->out, ", euc_type_%zu", cgen_aggregate_payload_type(a));
            if (a->shared_binding) fprintf(g->out, ", euc_binding_%zu", id);
        }
        if (place.kind == VALUE_NATIVE && g->write_hooks && capture->writable)
            fprintf(g->out, ", euc_hook_%zu", id);
        return;
    }
    bool declaration = output == INTERFACE_DECLARATION;
    FILE *out = declaration ? g->functions : g->out;
    const char *qualifier = capture->writable ? "" : "const ";
    if (place.kind == VALUE_NATIVE) {
        Variable *v = place.storage.scalar;
        if (!declaration && environment) {
            Variable *actual = cgen_module_formal_variable(g, cgen_module_place(g, environment).module, capture->symbol);
            if (actual && cgen_environment_capture(cgen_module_place(g, environment).module, actual->symbol)) v = actual;
        }
        CallBinding *bound = !declaration && !capture->writable ? cgen_call_binding(g, capture->symbol) : NULL;
        if (bound && v->shared && !bound->shared_binding) bound = NULL;
        if (declaration)
            fprintf(out, "%s%s *euc_c_%zu, %sbool *euc_ci_%zu", qualifier,
                cgen_native_ctype(g, v->type, v->is_unsigned), v->id, qualifier, v->id);
        else if (bound && bound->value) {
            if (v->shared) fprintf(out, "(&euc_binding_%zu->value), NULL", bound->shared_binding);
            else fprintf(out, "(&euc_t_%zu), NULL", bound->value);
        } else if (environment) {
            if (v->definition_identity) {
                fputs("(&", out); cgen_module_pointer(g, environment);
                fprintf(out, "->definition_%zu), NULL", v->id);
            } else {
                cgen_capture_argument(g, out, environment, "euc_c", v->id);
                fputs(", ", out);
                cgen_capture_argument(g, out, environment, "euc_ci", v->id);
            }
        } else cgen_value_reference(g, place);
        if (g->checks) {
            if (declaration) fprintf(out, ", EucReferenceOrigin euc_origin_%zu", v->id);
            else {
                fputs(", ", out);
                if (bound || v->definition_identity || v->shared) fputs("(EucReferenceOrigin){0}", out);
                else if (environment) cgen_capture_argument(g, out, environment, "euc_origin", v->id);
                else cgen_reference_origin(g, place);
            }
        }
        if (g->write_hooks && capture->writable) {
            if (declaration) fprintf(out, ", EucInvariant euc_hook_%zu", v->id);
            else {
                fputs(", ", out);
                if (environment) cgen_capture_argument(g, out, environment, "euc_hook", v->id);
                else cgen_write_hook_value(g, place);
            }
        }
        return;
    }
    CallBinding *bound = !declaration && !capture->writable ? cgen_call_binding(g, capture->symbol) : NULL;
    CallBinding saved = {0};
    if (!bound && !declaration && !capture->writable && !environment) {
        TypeValue *input = cgen_prepared_type_input(g, capture->symbol);
        if (input && input->aggregate) {
            saved = (CallBinding){.array = input->aggregate, .value = input->id,
                .shared_binding = input->shared_binding};
            bound = &saved;
        }
    }
    if (bound && bound->array) { place = cgen_aggregate_place(g, bound->array); environment = NULL; }
    AggregateStorage *actual = place.storage.aggregate;
    AggregateStorage *expected = capture->place.storage.aggregate;
    if (declaration)
        fprintf(out, "%s%s *euc_a_%zu", qualifier, expected->payload_type ? "void" :
            cgen_native_ctype(g, cgen_array_element_type(g, &actual->layout), actual->layout.is_unsigned), actual->id);
    else if (actual->shared_binding && !environment && actual->owner == g->current)
        fprintf(out, "(%s%s *)euc_binding_%zu->aggregate->value.data", qualifier,
            cgen_native_ctype(g, cgen_array_element_type(g, &actual->layout), actual->layout.is_unsigned), actual->shared_binding);
    else cgen_capture_argument(g, out, environment, "euc_a", actual->id);
    if (capture->place.has_flags) {
        if (declaration) fprintf(out, ", %sbool *euc_ai_%zu", qualifier, actual->id);
        else if (actual->shared_binding && !environment && actual->owner == g->current)
            fprintf(out, ", euc_binding_%zu->aggregate->value.flags", actual->shared_binding);
        else if (place.has_flags) { fputs(", ", out); cgen_capture_argument(g, out, environment, "euc_ai", actual->id); }
        else fputs(", NULL", out);
    }
    if (declaration) fprintf(out, ", EucMemoryScope *euc_owner_%zu", actual->id);
    else {
        fputs(", ", out);
        if (environment) cgen_capture_argument(g, out, environment, "euc_owner", actual->id);
        else if (actual->shared_binding && actual->owner == g->current)
            fprintf(out, "&euc_binding_%zu->aggregate->memory", actual->shared_binding);
        else cgen_aggregate_memory_owner(g, actual);
    }
    if (g->write_hooks && capture->writable) {
        if (declaration) fprintf(out, ", EucInvariant euc_hook_%zu", actual->id);
        else {
            fputs(", ", out);
            if (environment) cgen_capture_argument(g, out, environment, "euc_hook", actual->id);
            else cgen_write_hook_value(g, place);
        }
    }
    for (const ArrayLayout *layout = place.type.array; layout; layout = layout->child)
        if (layout->dynamic) {
            if (declaration) fputs(", EucArrayDimension ", out);
            else fputs(", ", out);
            cgen_capture_argument(g, out, environment, "euc_shape", layout->runtime_id);
        }
    for (const TypeValue *t = actual->types; t; t = t->next) {
        if (declaration) fprintf(out, ", %s ", cgen_type_value_ctype(g, t));
        else fputs(", ", out);
        cgen_capture_argument(g, out, environment, "euc_t", t->id);
    }
    if (expected->record_type) {
        if (declaration) fputs(", const EucRecordType *", out);
        else fputs(", ", out);
        if (!declaration && actual->shared_binding && !environment && actual->owner == g->current) {
            fprintf(out, "euc_binding_%zu->aggregate->declared_type", actual->shared_binding);
        } else cgen_capture_argument(g, out, environment, "euc_type", actual->record_type);
    }
    if (expected->payload_type) {
        if (declaration) fputs(", const EucRecordType *", out);
        else fputs(", ", out);
        if (!declaration && actual->shared_binding && !environment && actual->owner == g->current)
            fprintf(out, "euc_binding_%zu->aggregate->payload_type", actual->shared_binding);
        else cgen_capture_argument(g, out, environment, "euc_type", cgen_aggregate_payload_type(actual));
    }
    if (expected->shared_binding) {
        if (!declaration && !environment && !actual->shared_binding && expected->owner != g->current && !cgen_array_capture(g, expected)) {
            cgen_error(g, capture->symbol->declaration,
                "C generation does not yet support owned references in saved record initializer contexts");
            return;
        }
        if (declaration) fprintf(out, ", EucSharedBinding *euc_binding_%zu", actual->id);
        else if (environment) {
            fputs(", ", out); cgen_module_pointer(g, environment);
            fprintf(out, "->shared_hold_%zu->binding", actual->id);
        } else fprintf(out, ", euc_binding_%zu", actual->shared_binding ? actual->shared_binding : expected->shared_binding);
    }
}

int cgen_module_overlap(ModuleInstance *a, ModuleInstance *b)
{
    if (a == b) return OVERLAP_YES;
    if (!a || !b) return OVERLAP_RUNTIME; /* An implicit receiver may match a named instance. */
    if (a->reference || b->reference || a->field_kind != MODULE_CHILD || b->field_kind != MODULE_CHILD ||
        (a->receiver && !a->field) || (b->receiver && !b->field))
        return OVERLAP_RUNTIME;
    ModuleInstance *af = a->field ? a->field : a->parent ? a : NULL;
    ModuleInstance *bf = b->field ? b->field : b->parent ? b : NULL;
    if (af != bf || !af) return OVERLAP_NO;
    return cgen_module_overlap(a->receiver, b->receiver);
}

static int overlap(Generator *g, Variable *a, Variable *b)
{
    if (a == b) return OVERLAP_YES;
    if (semantic_scalar_type_equality(g->context, a->type, b->type) == SCALAR_TYPES_DIFFERENT)
        return OVERLAP_NO;
    if (a->module && a->module == b->module &&
        (a->alias_id ? a->alias_id : a->id) == (b->alias_id ? b->alias_id : b->id)) {
        int relation = cgen_module_overlap(a->receiver, b->receiver);
        /* A borrowed field can refer outside its containing instance. */
        if (relation == OVERLAP_NO && ((a->reference && !a->alias_id) || (b->reference && !b->alias_id)))
            return OVERLAP_RUNTIME;
        return relation;
    }
    if (a->array && b->array) {
        if (a->array != b->array)
            return a->array->reference || b->array->reference ? OVERLAP_RUNTIME : OVERLAP_NO;
        int comparison;
        if (a->index_known && b->index_known &&
            constant_compare(a->element_index, b->element_index, &comparison))
            return comparison ? OVERLAP_NO : OVERLAP_YES;
    }
    return a->reference || b->reference ? OVERLAP_RUNTIME : OVERLAP_NO;
}

static void check_overlap(Generator *g, Variable *a, Variable *b, AstNode *site,
                          SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note)
{
    int relation = overlap(g, a, b);
    if (relation == OVERLAP_YES) {
        cgen_error_report(g, site, section, message);
        if (previous.file_name)
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, previous, "%s", note);
    } else if (relation == OVERLAP_RUNTIME && cgen_checks_enabled(g, site)) {
        fputs("if ((const void *)", g->out);
        cgen_variable_address(g, a);
        fputs(" == (const void *)", g->out);
        cgen_variable_address(g, b);
        fputs(") euc_check_fail(", g->out);
        cgen_location(g, site->span);
        fputs(", ", g->out);
        cgen_quoted(g->out, message);
        fputs(");\n", g->out);
    }
}

static void check_collection_origin(Generator *g, ValuePlace collection,
    ValuePlace object, AstNode *site, const char *message)
{
    if (!cgen_checks_enabled(g, site) || collection.kind != VALUE_NATIVE ||
        collection.storage.scalar->type.kind != TYPE_COLLECTION) return;
    fputs("if (euc_reference_contains(", g->out); cgen_reference_origin(g, object);
    fputs(", (", g->out); cgen_variable_address(g, collection.storage.scalar);
    fputs(")->identity)) euc_check_fail(", g->out);
    cgen_location(g, site->span); fputs(", ", g->out);
    cgen_quoted(g->out, message); fputs(");\n", g->out);
}

/* Alias policy is shared by all references. The leaf checks retain their
 * native address, interval and runtime-layout-specific implementations. */
void cgen_check_value_overlap(Generator *g, ValuePlace a, ValuePlace b,
                                 AstNode *site, SourceSpan previous, DiagnosticReportSection section,
                                 const char *message, const char *note)
{
    check_collection_origin(g, a, b, site, message);
    check_collection_origin(g, b, a, site, message);
    if (a.kind != b.kind) {
        ValuePlace aggregate = a.kind == VALUE_AGGREGATE ? a : b;
        ValuePlace scalar = a.kind == VALUE_NATIVE ? a : b;
        cgen_check_array_scalar_overlap(g, aggregate.storage.aggregate, scalar.storage.scalar,
            site, previous, section, message, note);
    } else if (a.kind == VALUE_AGGREGATE)
        cgen_check_array_overlap(g, a.storage.aggregate, b.storage.aggregate, site, previous, section, message, note);
    else check_overlap(g, a.storage.scalar, b.storage.scalar, site, previous, section, message, note);
}

/* Reference bindings share the same concrete place lookup. */
static bool reference_binding_place(Generator *g, Routine *routine,
    AstNode *callee, ScopeImport *import, ReferencePlace *place)
{
    AggregateStorage *array = cgen_aggregate_storage(g, cgen_storage_symbol(import->symbol));
    Variable *scalar = cgen_variable(g, import->symbol);
    if (scalar && callee->kind == AST_SELECT) {
        AstNode selected = {.kind = AST_SELECT, .symbol = import->symbol, .span = callee->span,
            .as.select = {.base = callee->as.select.base}};
        scalar = cgen_selected_variable(g, &selected);
    }
    if (array && callee->kind == AST_SELECT) {
        AstNode selected = {.kind = AST_SELECT, .symbol = import->symbol, .span = callee->span,
            .as.select = {.base = callee->as.select.base}};
        array = cgen_module_aggregate_value(g, &selected, array);
    }
    ModuleInstance *module = cgen_module_import_receiver(g, routine, callee, import->symbol);
    if (!array && !scalar && !module) return false;
    ReferencePlace other = {.module = module};
    if (!module) other.native = array ? cgen_aggregate_place(g, array) : cgen_native_place(g, scalar);
    *place = other;
    return true;
}

static void check_reference_actuals(Generator *g, ExprFrame *frame,
                                     ReferencePlace actual)
{
    for (size_t i = 0; i < frame->argument_index && !g->failed; i++) {
        Argument *prior = &frame->arguments[i];
        ReferencePlace other = {0};
        switch (prior->passing) {
        case ARGUMENT_SCALAR_REFERENCE: other.native = cgen_native_place(g, prior->reference); break;
        case ARGUMENT_AGGREGATE_REFERENCE: other.native = cgen_aggregate_place(g, prior->array); break;
        case ARGUMENT_MODULE_REFERENCE: other.module = prior->module; break;
        default: continue; /* A value argument owns an independent snapshot. */
        }
        cgen_check_reference_overlap(g, actual, other, frame->actual, prior->site->span,
            frame->callee->symbol->standard == STANDARD_NONE ? REPORT_BINDING : REPORT_NONE,
            "reference arguments overlap", "previous overlapping argument is here");
    }
    for (ScopeImport *import = frame->callee->symbol->declaration->scope->imports;
         import && !g->failed; import = import->next) {
        if (!semantic_symbol_is_variable(import->symbol)) continue;
        AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
        ReferencePlace other;
        if (!reference_binding_place(g, frame->callee, callee, import, &other)) continue;
        cgen_check_reference_overlap(g, actual, other, frame->actual, import->span,
            frame->callee->symbol->standard == STANDARD_NONE ? REPORT_BINDING : REPORT_NONE,
            "reference argument overlaps an imported variable", "imported alias is established here");
    }
}

/* Explicit variable imports act as reference parameters. Implicit imports
 * are dependencies, not additional bindings in the written import list.
 * Module headers bind with the stored environment; action imports bind after
 * their constructor fields have been initialized. */
static void check_reference_bindings(Generator *g, Routine *routine, ScopeImport *imports,
    bool exported, Scope *binding_scope)
{
    size_t count = 0;
    for (ScopeImport *i = imports; i; i = i->next)
        if (!i->implicit && semantic_symbol_is_variable(i->symbol)) count++;
    if (count < 2) return;
    typedef struct BoundReference {
        ScopeImport *binding;
        ReferencePlace place;
    } BoundReference;
    BoundReference *previous = calloc(count, sizeof(*previous));
    if (!previous) {
        cgen_error(g, routine->symbol->declaration, "out of memory while checking reference bindings");
        return;
    }
    count = 0;
    AstNode callee = {.kind = AST_NAME, .symbol = routine->symbol, .span = routine->symbol->span, .scope = binding_scope};
    for (ScopeImport *i = imports; i && !g->failed; i = i->next) {
        if (i->implicit || !semantic_symbol_is_variable(i->symbol)) continue;
        ReferencePlace place;
        if (!reference_binding_place(g, routine, &callee, i, &place)) continue;
        AstNode site = {.span = i->span, .scope = binding_scope};
        for (size_t n = 0; n < count && !g->failed; n++) {
            ScopeImport *prior = previous[n].binding;
            SourceSpan earlier = prior->span;
            site.span = i->span;
            if (site.span.file_name == earlier.file_name &&
                site.span.start.byte_offset < earlier.start.byte_offset) {
                site.span = prior->span; earlier = i->span;
            }
            cgen_check_reference_overlap(g, place, previous[n].place, &site, earlier,
                routine->symbol->standard == STANDARD_NONE ? REPORT_BINDING : REPORT_NONE,
                exported ? "exported variables overlap" : "imported variables overlap",
                exported ? "previous overlapping export is here" : "previous overlapping import is here");
        }
        previous[count++] = (BoundReference){i, place};
    }
    free(previous);
}

static void check_import_pairs(Generator *g, Routine *routine, Scope *scope)
{
    check_reference_bindings(g, routine, scope->imports, false, scope);
}

/* Export aliases are ready only after the constructor has bound its fields.
 * Adapt their written names to the same reference-list comparison as imports. */
static void check_export_pairs(Generator *g, Routine *routine)
{
    AstNode *exports = routine->module->type->as.type_form.exports;
    size_t count = 0;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next)
        if (semantic_symbol_is_variable(item->as.export.target->symbol)) count++;
    if (count < 2) return;
    ScopeImport *bindings = calloc(count, sizeof(*bindings));
    if (!bindings) {
        cgen_error(g, exports, "out of memory while checking exported references");
        return;
    }
    size_t n = 0;
    for (AstNode *item = exports->as.list.items; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (!semantic_symbol_is_variable(target->symbol)) continue;
        bindings[n] = (ScopeImport){.symbol = target->symbol, .span = target->span,
            .flags = item->flags, .next = n + 1 < count ? &bindings[n + 1] : NULL};
        n++;
    }
    check_reference_bindings(g, routine, bindings, true, routine->module->type->scope);
    free(bindings);
}

AstNode *cgen_module_value_type_syntax(Generator *g, AstNode *value)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, value)) {
        if (cgen_collection_access_node(g, value)) {
            AstNode *collection = value->kind == AST_DEREFERENCE ?
                semantic_pointer_collection(semantic_expression_type(g->context, value->as.dereference.operand)) :
                value->as.apply.callee;
            AstNode *shape = collection ? semantic_component_shape(g->context, collection) : NULL;
            return shape && shape->kind == AST_COLLECTION_TYPE ? shape->as.type_form.element : NULL;
        }
        Symbol *symbol = value->symbol;
        AstNode *d = symbol ? (symbol->definition ? symbol->definition : symbol->declaration) : NULL;
        if (d && (d->kind == AST_BINDING || (d->kind == AST_CONST_DECL && !d->as.declaration.type))) {
            value = semantic_declaration_type_syntax(d);
            continue;
        }
        return semantic_value_type_syntax(value);
    }
    return NULL;
}

/* Follow a value's metadata provenance without evaluating it. Capture analysis
 * runs before local storage exists, so retained aliases and results count too. */
bool cgen_record_value_environment(Generator *g, AstNode *value)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, value)) {
        if (cgen_collection_access_node(g, value)) return true;
        AggregateStorage *storage = cgen_aggregate_storage(g, value->symbol);
        if (storage && storage->record_type) return true;
        AstNode *callee = value->kind == AST_APPLY ? value->as.apply.callee : value;
        Routine *called = cgen_routine(g, callee->symbol);
        if (called && called->array_result && called->array_result->record_type) return true;
        if (callee->symbol && callee->symbol->kind == SYMBOL_CONVERTER) return true;
        size_t components;
        AstNode *owner;
        AstNode *source = cgen_stored_type_receiver(g, cgen_module_value_type_syntax(g, value), &components, &owner);
        if (source && owner) return true;
        if (source && source != value) { value = source; continue; }
        if (value->kind == AST_APPLY) value = value->as.apply.callee;
        else if (value->kind == AST_SELECT) value = value->as.select.base;
        else if (value->kind == AST_NAME && value->symbol) {
            AstNode *d = value->symbol->declaration;
            value = d && (d->kind == AST_BINDING ||
                (d->kind == AST_CONST_DECL && !d->as.declaration.type)) ?
                semantic_declaration_type_syntax(d) : NULL;
        } else break;
    }
    return false;
}

Symbol *cgen_module_body_identifier(AstNode *type)
{
    return semantic_module_body_identifier(type);
}

/* Manual 6.4 stops expansion at module definitions and, outside their
 * defining scope, at exported type names. Layout equality cannot remove
 * that boundary. Compare both signatures in the caller's visibility. */
Symbol *cgen_module_type_identifier(AstNode *syntax, Scope *use_scope)
{
    return semantic_type_identity(syntax, use_scope);
}

Symbol *cgen_module_original_symbol(Symbol *symbol)
{
    return symbol && symbol->projection_origin ? symbol->projection_origin : symbol;
}

/* A transparent alias can retain a template member in its written syntax.
 * Use the corresponding member of the concrete projected namespace, without
 * expanding a different opaque identifier. */
Symbol *cgen_module_context_identifier(ModuleNamespace *module, Symbol *symbol, Scope *scope)
{
    AstNode *definition = module ? module->type->type_definition : NULL;
    Symbol *projected = definition ? cgen_module_type_identifier(definition, scope) : NULL;
    return projected && cgen_module_original_symbol(projected) == cgen_module_original_symbol(symbol) ? projected : symbol;
}

Symbol *cgen_module_instance_identifier(Generator *g, AstNode *value, Scope *scope)
{
    Symbol *source = cgen_module_type_identifier(cgen_module_value_type_syntax(g, value), scope);
    ModuleInstance *instance = cgen_module_receiver(g, value);
    if (instance && cgen_module_place(g, instance).identity &&
        cgen_module_original_symbol(cgen_module_place(g, instance).identity) == cgen_module_original_symbol(source)) return cgen_module_place(g, instance).identity;
    return source;
}

AstNode *cgen_module_type_argument(AstNode *type, Symbol *formal)
{
    for (AstNode *a = type->type_arguments; a; a = a->next)
        if (cgen_module_original_symbol(a->as.declaration.names->symbol) == cgen_module_original_symbol(formal)) return a;
    return NULL;
}

bool cgen_module_manifest_arguments_differ(Generator *g, Symbol *prototype,
                                             AstNode *expected, AstNode *actual)
{
    /* Transparent aliases may add bindings which disappear from the expanded
     * type. Compare only the parameters of the unexpanded opaque identifier. */
    AstNode *parameters = prototype->declaration->as.declaration.parameters;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            AstNode *a = cgen_module_type_argument(expected, name->symbol);
            AstNode *b = cgen_module_type_argument(actual, name->symbol);
            ConstantValue av = a ? constant_evaluate(a->as.declaration.value, &g->context->diagnostics) : (ConstantValue){0};
            ConstantValue bv = b ? constant_evaluate(b->as.declaration.value, &g->context->diagnostics) : (ConstantValue){0};
            if (av.kind != CONSTANT_UNKNOWN && bv.kind != CONSTANT_UNKNOWN && !constant_equal(av, bv)) return true;
        }
    return false;
}

void cgen_module_definition_failure(Generator *g, DefinitionKey *key, SourceSpan site)
{
    fputs("euc_definition_mismatch(", g->out); cgen_location(g, site); fputs(", ", g->out);
    cgen_quoted(g->out, key->prototype->name); fputs(", ", g->out);
    cgen_location(g, key->prototype->span); fputs(");\n", g->out);
}

void cgen_module_argument(Generator *g, ExprFrame *frame)
{
    bool copy = frame->parameter->module_value;
    ModuleInstance *actual = cgen_module_receiver(g, frame->actual);
    if (!actual) {
        if (!g->failed) cgen_error(g, frame->actual, copy ? "module value argument requires an addressable module value" :
            "module reference argument requires an addressable module variable");
        return;
    }
    Symbol *expected_name = cgen_module_type_identifier(frame->parameter->type_syntax, frame->actual->scope);
    Symbol *actual_name = cgen_module_instance_identifier(g, frame->actual, frame->actual->scope);
    ModuleNamespace *expected = frame->parameter->module->declared_module;
    if (!expected_name || !actual_name ||
        cgen_module_original_symbol(expected_name) != cgen_module_original_symbol(actual_name)) {
        cgen_error_report(g, frame->actual, cgen_module_identity_report_section(expected_name, actual_name),
            copy ? "module value parameter requires the same module type" :
            "module reference parameter requires the same module type");
    } else {
        AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
        ModuleTypeOperand value = {.value = frame->actual};
        ModuleTypeOperand formal = {.environment = cgen_call_environment(g, frame->callee, callee),
            .callee = frame->callee};
        CallBinding *saved = g->call_bindings;
        cgen_bind_call_actuals(g, frame);
        cgen_bind_module_implicit_arguments(g, expected, cgen_module_place(g, actual).module, frame->actual);
        ModuleInstance *selected = cgen_module_type_environment(g, frame->parameter->type_syntax, formal.environment);
        bool parameter_definition = false;
        for (AstNode *a = expected->type->type_arguments; a; a = a->next)
            parameter_definition |= cgen_storage_owner(g, cgen_module_argument_symbol(a)) == frame->callee;
        AstNode *selection = cgen_module_type_selection(g, frame->parameter->type_syntax);
        AstNode *component = cgen_module_component_qualifier(g, frame->parameter->type_syntax);
        AstNode *component_source = component ? cgen_module_component_array(g, component) : NULL;
        if (selected && (selection || (component_source && cgen_module_receiver_requires_snapshot(g, component_source))) &&
            (selected->owner == frame->callee || parameter_definition)) {
            /* A parameter's saved type receiver belongs to the future callee
             * activation. The original exporter is available in the caller. */
            size_t epoch = g->result_epoch;
            g->result_epoch = ++g->result_generation;
            AstNode *receiver = selection ? selection->as.select.base : component_source;
            cgen_bind_type_argument_recipes(g, frame->callee, receiver);
            cgen_bind_module_receiver_arguments(g, expected->type, receiver,
                formal.environment, formal.environment, frame->callee);
            selected = selection ? cgen_module_receiver(g, receiver) : cgen_module_component_source(g, component);
            g->result_epoch = epoch;
        }
        if (selected) formal.environment = selected;
        if (!g->failed) (void)cgen_module_value_context(g, actual_name, expected_name,
            &value, &formal, frame->actual, cgen_module_place(g, actual).module, expected,
            copy ? VALUE_MODULE_ARGUMENT : VALUE_ARGUMENT, 0);
        if (!g->failed) cgen_module_argument_preconditions(g, expected, expected_name, &formal, actual, frame->actual);
        cgen_restore_call_bindings(g, saved);
    }
    if (g->failed) {
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, frame->parameter->name->span,
            copy ? "module value parameter is declared here" : "module reference parameter is declared here");
        return;
    }
    if (copy) {
        if (!cgen_module_operation_visible(cgen_module_value_type_syntax(g, frame->actual), frame->actual->scope, ":=") ||
            !cgen_module_operation_visible(frame->parameter->type_syntax, frame->actual->scope, ":=")) {
            cgen_error_report(g, frame->actual, cgen_module_export_report_section(frame->parameter->type_syntax, frame->actual->scope),
                "module value parameter type does not export assignment in this scope");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, frame->parameter->name->span,
                "module value parameter is declared here");
            return;
        }
        Argument *argument = &frame->arguments[frame->argument_index];
        *argument = (Argument){.passing = ARGUMENT_MODULE_COPY, .site = frame->actual};
        cgen_module_argument_snapshot(g, frame, argument);
        return;
    }
    bool writable = frame->parameter->writable;
    check_reference_actuals(g, frame, (ReferencePlace){.module = actual});
    frame->arguments[frame->argument_index] = (Argument){.passing = ARGUMENT_MODULE_REFERENCE,
        .module = actual, .writable = writable, .site = frame->actual,
        .value = g->write_hooks ? cgen_prepare_module_reference_hook(g, actual, NULL, NULL) : 0};
}

static Variable *reference_argument(Generator *g, ExprFrame *f, Variable *v)
{
    AstNode *actual = f->actual;
    Variable *formal = f->parameter->variable;
    if (!v) {
        cgen_error(g, actual, "C generation requires a directly addressable scalar reference argument");
        return NULL;
    }
    ValuePlace actual_place = cgen_native_place(g, v), formal_place = cgen_native_place(g, formal);
    ScalarTypeEquality equality = cgen_value_native_type_equality(g, actual_place.type, formal_place.type);
    if (equality == SCALAR_TYPES_DIFFERENT || actual_place.type.is_unsigned != formal_place.type.is_unsigned) {
        cgen_error_report(g, actual,
            equality == SCALAR_TYPES_DIFFERENT && semantic_call_report_section(f->callee->symbol) != REPORT_NONE &&
                cgen_type_compatibility_report_section(g, actual_place.type.semantic, formal_place.type.semantic) != REPORT_NONE ?
                    REPORT_BINDING : REPORT_NONE,
            "reference parameter requires identical scalar types, including subrange bounds");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, f->parameter->name->span,
                        "reference parameter is declared here");
        return NULL;
    }
    cgen_check_pointer_types(g, formal->type, f->parameter->name, v->type, actual, f);
    CallBinding *saved_bindings = g->call_bindings;
    DefinitionContext saved_definition = g->definition;
    cgen_bind_call_actuals(g, f);
    AstNode *callee = f->node->kind == AST_APPLY ? f->node->as.apply.callee : f->node;
    ModuleInstance *environment = cgen_call_environment(g, f->callee, callee);
    g->definition = (DefinitionContext){environment, environment};
    cgen_check_scalar_type_arguments(g, f->parameter->type_syntax,
        actual, NULL, v, actual);
    g->definition = saved_definition;
    cgen_restore_call_bindings(g, saved_bindings);
    if (formal->type.kind == TYPE_COLLECTION) {
        cgen_check_collection_reference(g, f, v, equality);
        if (g->failed) return NULL;
    } else if ((equality != SCALAR_TYPES_EQUAL || cgen_runtime_scalar_range(g, formal->type)) && formal->type.kind != TYPE_POINTER) {
        cgen_check_reference_range(g, f, v, formal);
        if (g->failed) return NULL;
    }
    if (!v->initialized && !v->reference && !v->track_initialization &&
        (v->global || v->owner == g->current)) {
        cgen_error(g, actual, "reference argument is still being initialized");
        return NULL;
    }
    check_reference_actuals(g, f, (ReferencePlace){.native = actual_place});
    return g->failed ? NULL : v;
}

Variable *cgen_reference_argument(Generator *g, ExprFrame *f)
{
    Variable *v = cgen_scalar_target(g, f->actual);
    CallBinding *saved = g->call_bindings;
    cgen_bind_call_actuals(g, f);
    TypeValue *types = cgen_scalar_implicit_actuals(g, f->parameter, v, f->actual);
    f->arguments[f->argument_index].types = types;
    cgen_bind_type_values(g, types);
    Variable *result = g->failed ? NULL : reference_argument(g, f, v);
    cgen_restore_call_bindings(g, saved);
    return result;
}

void cgen_emit_module_capture_interface(Generator *g, ModuleInstance *instance,
                                           InterfaceOutput output, ModuleInstance *environment)
{
    if (instance->shared_binding) g->uses_collection_runtime = true;
    if (output == INTERFACE_LOCAL) {
        fprintf(g->out, "euc_m_%zu", instance->id);
        if (g->write_hooks) fprintf(g->out, ", euc_mh_%zu", instance->id);
        if (instance->shared_binding) fprintf(g->out, ", euc_binding_%zu", instance->id);
        return;
    }
    if (output == INTERFACE_DECLARATION) {
        fprintf(g->functions, "EucModule_%zu *euc_m_%zu", cgen_module_place(g, instance).module->id, instance->id);
        if (g->write_hooks) fprintf(g->functions, ", EucInvariant euc_mh_%zu", instance->id);
        if (instance->shared_binding) fprintf(g->functions, ", EucSharedBinding *euc_binding_%zu", instance->id);
        return;
    }
    CallBinding *bound = cgen_call_binding(g, instance->symbol);
    if (bound && bound->module) {
        cgen_module_pointer(g, bound->module);
        if (g->write_hooks) fputs(", (EucInvariant){0}", g->out);
        if (instance->shared_binding) fprintf(g->out, ", euc_binding_%zu", bound->shared_binding);
        return;
    }
    bool saved = cgen_environment_has_module(g, environment, instance), type_saved = false;
    for (ModuleCapture *c = environment ? cgen_module_place(g, environment).module->type_captures : NULL; c; c = c->next)
        type_saved |= c->instance == instance;
    if (saved) cgen_capture_argument(g, g->out, environment, "euc_m", instance->id);
    else if (type_saved) {
        cgen_module_pointer(g, environment); fprintf(g->out, "->type_env_%zu", instance->id);
    } else cgen_module_pointer(g, instance);
    if (g->write_hooks) {
        fputs(", ", g->out);
        if (saved) cgen_capture_argument(g, g->out, environment, "euc_mh", instance->id);
        else if (type_saved) {
            cgen_module_pointer(g, environment); fprintf(g->out, "->type_hook_%zu", instance->id);
        } else cgen_module_reference_hook(g, instance);
    }
    if (instance->shared_binding) {
        fputs(", ", g->out);
        if (saved) {
            cgen_module_pointer(g, environment);
            fprintf(g->out, "->shared_module_hold_%zu->binding", instance->id);
        } else fprintf(g->out, "euc_binding_%zu", instance->id);
    }
}

/* One parameter protocol defines both its C declaration and its actuals.
 * Snapshot allocation remains the responsibility of ArgumentPassing. */
void cgen_emit_parameter_interface(Generator *g, const Parameter *parameter,
                                     const Argument *actual, InterfaceOutput output)
{
    TypeValue *types = parameter->array ? parameter->array->types : parameter->types;
    if (output == INTERFACE_LOCAL) {
        for (TypeValue *t = types; t; t = t->next) {
            if (!t->implicit) continue;
            fprintf(g->out, "euc_v_%zu, ", t->implicit->id);
            if (cgen_type_value_has_binding(g, t)) fprintf(g->out, "euc_binding_%zu, ", t->implicit->id);
        }
        if (parameter->module) {
            cgen_emit_module_capture_interface(g, parameter->module, output, NULL);
        } else if (parameter->variable) {
            Variable *v = parameter->variable;
            fprintf(g->out, "euc_v_%zu", v->id);
            if (v->reference) fprintf(g->out, ", euc_i_%zu", v->id);
            if (g->checks && v->reference) fprintf(g->out, ", euc_origin_%zu", v->id);
            if (g->write_hooks && v->reference && !v->readonly)
                fprintf(g->out, ", euc_hook_%zu", v->id);
            if (g->checks && cgen_pointer_profile(g, parameter->name->symbol->declaration))
                fprintf(g->out, ", euc_pointer_actual_%zu, euc_pointer_site_%zu", v->id, v->id);
        } else {
            AggregateStorage *a = parameter->array;
            fprintf(g->out, "euc_a_%zu", a->id);
            if (a->reference) fprintf(g->out, ", euc_ai_%zu", a->id);
            fprintf(g->out, ", euc_owner_%zu", a->id);
            if (a->record_type) fprintf(g->out, ", euc_actual_type_%zu, euc_type_site_%zu", a->id, a->id);
            if (g->write_hooks && a->reference && !a->readonly)
                fprintf(g->out, ", euc_hook_%zu", a->id);
        }
        return;
    }
    bool declaration = output == INTERFACE_DECLARATION;
    FILE *out = declaration ? g->functions : g->out;
    if (parameter->module) {
        if (declaration) fprintf(out, "EucModule_%zu *euc_m_%zu",
            cgen_module_place(g, parameter->module).module->id, parameter->module->id);
        else cgen_module_pointer(g, actual->module);
        if (g->write_hooks) {
            if (declaration) fprintf(out, ", EucInvariant euc_mh_%zu", parameter->module->id);
            else {
                fputs(", ", out);
                if (actual->passing == ARGUMENT_MODULE_COPY) fputs("(EucInvariant){0}", out);
                else cgen_prepared_module_hook(g, actual->module, actual->value);
            }
        }
        if (parameter->module->shared_binding) {
            g->uses_collection_runtime = true;
            if (declaration) fprintf(out, ", EucSharedBinding *euc_binding_%zu", parameter->module->id);
            else fprintf(out, ", euc_binding_%zu", actual->module->id);
        }
        return;
    }
    if (!declaration) types = actual->types;
    for (TypeValue *t = types; t; t = t->next) {
        if (declaration && !t->implicit) continue;
        if (declaration) fprintf(out, "%s euc_v_%zu, ", cgen_type_value_ctype(g, t), t->implicit->id);
        else fprintf(out, "euc_t_%zu, ", t->id);
        if (cgen_type_value_has_binding(g, t)) {
            if (declaration) fprintf(out, "EucSharedBinding *euc_binding_%zu, ", t->implicit->id);
            else fprintf(out, "euc_binding_%zu, ", t->shared_binding);
        }
    }
    if (parameter->variable) {
        Variable *v = parameter->variable;
        if (declaration) {
            fprintf(out, "%s%s %seuc_v_%zu", v->readonly ? "const " : "",
                cgen_native_ctype(g, v->type, v->is_unsigned), v->reference ? "*" : "", v->id);
            if (v->reference) fprintf(out, ", %sbool *euc_i_%zu", v->readonly ? "const " : "", v->id);
        } else if (actual->passing == ARGUMENT_SCALAR_REFERENCE) cgen_reference_value(g, actual->reference);
        else fprintf(out, "euc_t_%zu", actual->value);
        if (g->checks && v->reference) {
            v->reference_origin = v->id;
            if (declaration) fprintf(out, ", EucReferenceOrigin euc_origin_%zu", v->id);
            else { fputs(", ", out); cgen_reference_origin(g, cgen_native_place(g, actual->reference)); }
        }
        if (g->write_hooks && v->reference && !v->readonly) {
            if (declaration) fprintf(out, ", EucInvariant euc_hook_%zu", v->id);
            else { fputs(", ", out); cgen_write_hook_value(g, cgen_native_place(g, actual->reference)); }
        }
        if (g->checks && cgen_pointer_profile(g, parameter->name->symbol->declaration)) {
            if (declaration) fprintf(out, ", uint64_t euc_pointer_actual_%zu, EucRecordLocation euc_pointer_site_%zu", v->id, v->id);
            else {
                fprintf(out, ", euc_pointer_type_%zu, (EucRecordLocation){", actual->pointer_identity);
                cgen_location(g, actual->site->span); fputc('}', out);
            }
        }
        return;
    }
    AggregateStorage *expected = parameter->array;
    if (declaration) {
        const char *qualifier = expected->reference && !expected->readonly ? "" : "const ";
        fprintf(out, "%s%s *euc_a_%zu", qualifier, expected->payload_type ? "void" :
            cgen_native_ctype(g, cgen_array_element_type(g, &expected->layout), expected->layout.is_unsigned), expected->id);
        if (expected->reference) fprintf(out, ", %sbool *euc_ai_%zu", qualifier, expected->id);
    } else {
        if (actual->passing == ARGUMENT_AGGREGATE_REFERENCE) {
            ExpressionType element = cgen_array_element_type(g, &expected->layout);
            /* Native module parameters specialize on the actual frame type. */
            if (cgen_array_module_namespace(g, element))
                element = cgen_array_element_type(g, &actual->array->layout);
            if (!expected->payload_type) fprintf(out, "(%s%s *)", expected->readonly ? "const " : "",
                cgen_native_ctype(g, element, expected->layout.is_unsigned));
            cgen_aggregate_reference(g, actual->array);
            if (actual->array->value_parameter) fputs(", NULL", out);
        } else fprintf(out, "euc_arg_%zu", actual->value);
    }
    if (declaration) fprintf(out, ", EucMemoryScope *euc_owner_%zu", expected->id);
    else {
        fputs(", ", out);
        if (actual->passing == ARGUMENT_AGGREGATE_REFERENCE || actual->passing == ARGUMENT_REUSE)
            cgen_aggregate_memory_owner(g, actual->array);
        else if (actual->memory_scope) fprintf(out, "&euc_memory_%zu", actual->memory_scope);
        else fputs("NULL", out);
    }
    if (expected->record_type) {
        if (declaration)
            fprintf(out, ", const EucRecordType *euc_actual_type_%zu, EucRecordLocation euc_type_site_%zu",
                expected->id, expected->id);
        else {
            fprintf(out, ", euc_type_%zu, (EucRecordLocation){", actual->record_type);
            cgen_location(g, actual->site->span); fputc('}', out);
        }
    }
    if (g->write_hooks && expected->reference && !expected->readonly) {
        if (declaration) fprintf(out, ", EucInvariant euc_hook_%zu", expected->id);
        else { fputs(", ", out); cgen_write_hook_value(g, cgen_aggregate_place(g, actual->array)); }
    }
}

/* Share caller-frozen arguments and native dynamic dimensions with the callee. */
static void emit_result_profile(Generator *g, Routine *routine, AggregateStorage *actual,
                                 InterfaceOutput output)
{
    bool declaration = output == INTERFACE_DECLARATION;
    FILE *out = declaration ? g->functions : g->out;
    AggregateStorage *value = output != INTERFACE_ARGUMENT ? routine->array_result : actual;
    /* A stored ItsType may carry inherited inputs without declaring any
     * extra result-profile parameters in this routine's interface. */
    for (TypeValue *t = routine->array_result->types ? value->types : NULL; t; t = t->next) {
        fputs(", ", out);
        if (declaration) fprintf(out, "%s ", cgen_type_value_ctype(g, t));
        fprintf(out, "euc_t_%zu", t->id);
        if (cgen_type_value_has_binding(g, t)) {
            if (declaration) {
                t->shared_binding = t->id;
                fprintf(out, ", EucSharedBinding *euc_binding_%zu", t->id);
            } else fprintf(out, ", euc_binding_%zu", t->shared_binding);
        }
    }
    if (routine->result_passing == RESULT_DYNAMIC_AGGREGATE)
        for (ArrayLayout *a = &value->layout; a; a = a->child)
            if (a->dynamic) {
                fputs(", ", out);
                if (declaration) fputs("EucArrayDimension ", out);
                fprintf(out, "euc_shape_%zu", a->runtime_id);
            }
}

static bool scalar_profile_has_bindings(ScalarBindingBounds *profile)
{
    for (TypeValue *t = profile->types; t; t = t->next)
        if (t->profile_binding) return true;
    return false;
}

static void emit_scalar_result_profile(Generator *g, Routine *routine, Variable *actual, InterfaceOutput output)
{
    bool declaration = output == INTERFACE_DECLARATION;
    FILE *out = declaration ? g->functions : g->out;
    ScalarBindingBounds *profile = (output == INTERFACE_ARGUMENT ? actual : routine->result)->binding_bounds;
    bool comma = false;
    if (scalar_profile_has_bindings(profile)) {
        if (declaration) fprintf(out, "EucMemoryScope *euc_profile_owner_%zu, ", routine->result->id);
        else if (output == INTERFACE_ARGUMENT) fprintf(out, "&euc_memory_%zu, ", profile->memory_scope);
        else fprintf(out, "euc_profile_owner_%zu, ", routine->result->id);
    }
    for (size_t i = 0; i < 2; i++) {
        Variable *cell = profile->values[i];
        if (!cell) continue;
        if (comma) fputs(", ", out);
        if (declaration) fprintf(out, "%s *euc_scalar_out_%zu", cgen_native_ctype(g, cell->type, cell->is_unsigned), cell->id);
        else fprintf(out, output == INTERFACE_ARGUMENT ? "&euc_v_%zu" : "euc_scalar_out_%zu", cell->id);
        comma = true;
    }
    for (TypeValue *t = profile->types; t; t = t->next) {
        Variable *cell = t->implicit;
        if (comma) fputs(", ", out);
        comma = true;
        if (t->profile_binding) {
            if (declaration) fprintf(out, "EucSharedBindingHold **euc_scalar_hold_out_%zu", cell->id);
            else fprintf(out, output == INTERFACE_ARGUMENT ? "&euc_context_%zu" : "euc_scalar_hold_out_%zu", cell->id);
        } else {
            if (declaration) fprintf(out, "%s *euc_scalar_out_%zu", cgen_native_ctype(g, cell->type, cell->is_unsigned), cell->id);
            else fprintf(out, output == INTERFACE_ARGUMENT ? "&euc_v_%zu" : "euc_scalar_out_%zu", cell->id);
        }
    }
}

static void emit_pointer_result_interface(Generator *g, Routine *routine,
    Variable *scalar, InterfaceOutput output)
{
    if (output == INTERFACE_DECLARATION)
        fprintf(g->functions, "const EucCollection **euc_pointer_out_%zu, EucSharedBinding **euc_pointer_context_out_%zu", routine->result->id, routine->result->id);
    else if (output == INTERFACE_LOCAL)
        fprintf(g->out, "euc_pointer_out_%zu, euc_pointer_context_out_%zu", routine->result->id, routine->result->id);
    else fprintf(g->out, "&euc_pointer_collection_%zu, &euc_binding_%zu", scalar->id, scalar->id);
    if (routine->result->binding_bounds) {
        fputs(", ", output == INTERFACE_DECLARATION ? g->functions : g->out);
        emit_scalar_result_profile(g, routine, scalar, output);
    }
}

static void emit_module_result_interface(Generator *g, Routine *routine,
    ModuleInstance *module, InterfaceOutput output)
{
    if (output == INTERFACE_DECLARATION)
        fprintf(g->functions, "EucModule_%zu *euc_m_%zu",
            cgen_module_place(g, routine->module_result).module->id, routine->module_result->id);
    else if (output == INTERFACE_LOCAL)
        fprintf(g->out, "euc_m_%zu", routine->module_result->id);
    else cgen_module_pointer(g, module);
}

/* All three forms use one ordered aggregate protocol: storage, flags,
 * module owner, record owner/type output, then frozen profile inputs.
 * Keep type queries between the same output steps, not in a planning pass. */
static void emit_aggregate_result_interface(Generator *g, Routine *routine,
    AggregateStorage *actual, InterfaceOutput output)
{
    bool declaration = output == INTERFACE_DECLARATION;
    FILE *out = declaration ? g->functions : g->out;
    AggregateStorage *expected = routine->array_result;
    size_t id = output == INTERFACE_ARGUMENT ? actual->id : expected->id;
    if (routine->result_passing == RESULT_DESCRIBED_AGGREGATE) {
        if (declaration)
            fprintf(out, "EucRecordValue *euc_result_out_%zu, EucMemoryScope *euc_type_owner_%zu",
                expected->id, expected->id);
        else if (output == INTERFACE_LOCAL)
            fprintf(out, "&euc_storage_%zu, euc_type_owner_%zu", id, id);
        else fprintf(out, "&euc_result_%zu, &euc_memory_%zu", actual->id, actual->memory_scope);
    } else {
        if (declaration)
            fprintf(out, "%s *", cgen_native_ctype(g, cgen_array_element_type(g, &expected->layout), expected->layout.is_unsigned));
        fprintf(out, "euc_a_%zu", id);
        if (routine->result_passing == RESULT_DYNAMIC_AGGREGATE) {
            if (declaration) fputs(", bool *", out);
            else fputs(", ", out);
            fprintf(out, "euc_ai_%zu", id);
        }
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &expected->layout))) {
            if (declaration) fprintf(out, ", EucMemoryScope *euc_type_owner_%zu", id);
            else if (output == INTERFACE_LOCAL) fprintf(out, ", euc_type_owner_%zu", id);
            else fprintf(out, ", &euc_memory_%zu", actual->memory_scope);
        }
        if (expected->record_type) {
            if (declaration)
                fprintf(out, ", EucMemoryScope *euc_type_owner_%zu, const EucRecordType **euc_type_out_%zu", id, id);
            else if (output == INTERFACE_LOCAL)
                fprintf(out, ", euc_type_owner_%zu, euc_type_out_%zu", id, id);
            else fprintf(out, ", &euc_memory_%zu, &euc_type_%zu", actual->memory_scope, id);
        }
    }
    emit_result_profile(g, routine, actual, output);
}

/* Hidden result parameters follow the prepared return mode at both ends. */
void cgen_emit_result_interface(Generator *g, Routine *routine,
                                  AggregateStorage *actual, ModuleInstance *module, Variable *scalar, InterfaceOutput output)
{
    if (cgen_pointer_result_context(g, routine)) {
        emit_pointer_result_interface(g, routine, scalar, output);
        return;
    }
    if (routine->result && routine->result->binding_bounds) {
        emit_scalar_result_profile(g, routine, scalar, output);
        return;
    }
    if (routine->module_result) {
        emit_module_result_interface(g, routine, module, output);
        return;
    }
    if (output == INTERFACE_LOCAL) {
        if (!routine->array_result) return;
    } else switch (routine->result_passing) {
    case RESULT_NONE: case RESULT_SCALAR: case RESULT_MODULE:
        return;
    case RESULT_DESCRIBED_AGGREGATE: case RESULT_NATIVE_AGGREGATE: case RESULT_DYNAMIC_AGGREGATE:
        break;
    }
    emit_aggregate_result_interface(g, routine, actual, output);
}

void cgen_bind_call_actuals(Generator *g, ExprFrame *frame)
{
    size_t index = 0;
    for (Parameter *p = frame->callee->parameters; p != frame->parameter && !g->failed; p = p->next, index++) {
        Argument *actual = &frame->arguments[index];
        for (TypeValue *t = actual->types; t; t = t->next) {
            CallBinding *binding = calloc(1, sizeof(*binding));
            if (!binding) { cgen_error(g, frame->node, "out of memory while binding implicit array parameters"); return; }
            *binding = (CallBinding){.symbol = t->implicit->symbol, .value = t->id,
                .array = t->aggregate, .module = t->module, .shared_binding = t->shared_binding, .is_unsigned = t->is_unsigned, .next = g->call_bindings};
            g->call_bindings = binding;
        }
        if (actual->passing == ARGUMENT_SCALAR_REFERENCE) continue;
        CallBinding *binding = calloc(1, sizeof(*binding));
        if (!binding) { cgen_error(g, frame->actual, "out of memory while preparing dependent array bounds"); return; }
        *binding = (CallBinding){.symbol = p->name->symbol, .next = g->call_bindings};
        g->call_bindings = binding;
        switch (actual->passing) {
        case ARGUMENT_MODULE_REFERENCE: case ARGUMENT_MODULE_COPY:
            binding->module = actual->module;
            break;
        case ARGUMENT_SCALAR_VALUE:
            binding->value = actual->value;
            binding->is_unsigned = cgen_integer_parameter(p) ? actual->is_unsigned : p->variable->is_unsigned;
            break;
        case ARGUMENT_AGGREGATE_REFERENCE:
            binding->array = actual->array;
            break;
        default:
            if (!actual->bound_view) {
                AggregateStorage *view = calloc(1, sizeof(*view));
                if (!view) { cgen_error(g, frame->actual, "out of memory while preparing an array argument view"); return; }
                *view = (AggregateStorage){.layout = actual->array->layout, .types = actual->array->types, .id = ++g->serial,
                    .owner = g->current, .readonly = true, .value_parameter = true,
                    .temporary = true, .view = true, .offset_known = true,
                    .memory_scope = actual->memory_scope,
                    .record_type = actual->array->record_type ? actual->array->record_type : actual->record_type,
                    .payload_type = actual->array->payload_type,
                    .next = g->aggregates};
                g->aggregates = view;
                actual->bound_view = view;
                fprintf(g->out, "const %s *euc_a_%zu = euc_arg_%zu;\n(void)euc_a_%zu;\n",
                        cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), view->id, actual->value, view->id);
            }
            binding->array = actual->bound_view;
            break;
        }
    }
}

static ArgumentPassing aggregate_argument_passing(const AggregateStorage *formal,
                                                   const AggregateStorage *source)
{
    if (formal->reference) return ARGUMENT_AGGREGATE_REFERENCE;
    if (source->temporary) return ARGUMENT_REUSE;
    if (formal->payload_type) return ARGUMENT_DESCRIBED_COPY;
    if (source->layout.dynamic || formal->layout.dynamic) return ARGUMENT_DYNAMIC_COPY;
    return ARGUMENT_NATIVE_COPY;
}

void cgen_emit_argument_snapshot(Generator *g, AggregateStorage *formal,
                                    Argument *argument, AstNode *site)
{
    AggregateStorage *source = argument->array;
    AggregateStorage *representation = cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout)) ? source : formal;
    if (argument->passing != ARGUMENT_REUSE) {
        cgen_array_ready(g, source, site);
        argument->value = ++g->serial;
    }
    switch (argument->passing) {
    case ARGUMENT_REUSE:
        argument->value = source->view ? ++g->serial : source->id;
        if (source->view)
            fprintf(g->out, "const void *euc_arg_%zu = euc_a_%zu;\n", argument->value, source->id);
        return;
    case ARGUMENT_DESCRIBED_COPY:
        argument->memory_scope = argument->value;
        fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n"
            "EucMemoryBlock *euc_checkpoint_%zu = euc_memory_%zu.blocks;\n"
            "void *euc_arg_%zu = euc_array_allocate_fields_aligned(&euc_memory_%zu, ",
            argument->memory_scope, argument->value, argument->memory_scope,
            argument->value, argument->memory_scope);
        cgen_array_count(g, &source->layout);
        size_t stride = ++g->serial;
        fputs(", ", g->out); cgen_storage_element_size(g, source);
        fprintf(g->out, ", 0, euc_type_%zu->alignment, ", argument->record_type);
        cgen_location(g, site->span); fputs(");\n", g->out);
        fprintf(g->out, "const size_t euc_snapshot_stride_%zu = ", stride);
        cgen_storage_element_size(g, source); fputs(";\n", g->out);
        if (!source->layout.dynamic && !source->layout.count) {
            fprintf(g->out, "(void)euc_snapshot_stride_%zu;\n", stride); return;
        }
        fprintf(g->out, "if (euc_type_%zu->contains_variants", argument->record_type);
        if (source->runtime_value) fprintf(g->out, " || euc_field_%zu.bit_offset", source->runtime_value);
        fprintf(g->out, ") {\nfor (size_t euc_snapshot_%zu = 0; euc_snapshot_%zu < ",
            argument->value, argument->value);
        cgen_array_count(g, &source->layout);
        fprintf(g->out, "; ++euc_snapshot_%zu) {\neuc_record_copy_payload("
            "(EucRecordValue){.type = euc_type_%zu, .data = (unsigned char *)euc_arg_%zu + "
            "euc_snapshot_%zu * euc_snapshot_stride_%zu}, "
            "(EucRecordValue){.type = euc_type_%zu, .data = (unsigned char *)euc_a_%zu + "
            "euc_snapshot_%zu * euc_snapshot_stride_%zu, .initialized = true",
            argument->value, argument->record_type, argument->value, argument->value, stride,
            argument->record_type, source->id, argument->value, stride);
        if (source->runtime_value) fprintf(g->out, ", .bit_offset = euc_field_%zu.bit_offset", source->runtime_value);
        fputs("}, ", g->out);
        cgen_location(g, site->span); fputs(");\n}\n} else {\n", g->out);
        fprintf(g->out, "memcpy(euc_arg_%zu, euc_a_%zu, ", argument->value, source->id);
        cgen_array_count(g, &source->layout);
        fprintf(g->out, " * euc_snapshot_stride_%zu);\n}\n", stride);
        return;
    case ARGUMENT_DYNAMIC_COPY:
        argument->memory_scope = argument->value;
        fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n", argument->memory_scope);
        fprintf(g->out, "EucMemoryBlock *euc_checkpoint_%zu = euc_memory_%zu.blocks;\n"
                "%s *euc_arg_%zu = %s(&euc_memory_%zu, ",
                argument->value, argument->memory_scope, cgen_native_ctype(g, cgen_array_element_type(g, &representation->layout), representation->layout.is_unsigned),
                argument->value, cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout)) ?
                "euc_array_allocate_fields" : "euc_array_value_allocate", argument->memory_scope);
        cgen_array_count(g, &source->layout);
        fprintf(g->out, ", sizeof(%s), ", cgen_native_ctype(g, cgen_array_element_type(g, &representation->layout), representation->layout.is_unsigned));
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout))) fputs("0, ", g->out);
        cgen_location(g, site->span);
        fputs(");\n", g->out);
        break;
    case ARGUMENT_NATIVE_COPY:
        fprintf(g->out, "%s euc_arg_%zu[%zu]%s;\n",
                cgen_native_ctype(g, cgen_array_element_type(g, &representation->layout),
                    representation->layout.is_unsigned), argument->value,
                formal->layout.count ? formal->layout.count : 1, formal->layout.count ? "" : " = {0}");
        break;
    default:
        cgen_error(g, site, "internal error: argument does not require a snapshot");
        return;
    }
    if (cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout))) {
        fputs("{\n", g->out);
        fprintf(g->out, "%s *euc_a_%zu = euc_arg_%zu;\n", cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), false),
            argument->value, argument->value);
        AggregateStorage snapshot = *source;
        snapshot.id = argument->value;
        snapshot.memory_scope = argument->memory_scope;
        snapshot.memory_owner = 0; snapshot.root = NULL; snapshot.value_owner = NULL; snapshot.owner = g->current;
        snapshot.symbol = NULL; snapshot.module = NULL;
        cgen_module_array_snapshot(g, &snapshot, source, site);
        fputs("}\n", g->out);
        return;
    }
    if (source->runtime_value) {
        fprintf(g->out, "%s *euc_a_%zu = euc_arg_%zu;\n(void)euc_a_%zu;\n", cgen_native_ctype(g, cgen_array_element_type(g, &formal->layout),
            formal->layout.is_unsigned), argument->value, argument->value, argument->value);
        AggregateStorage snapshot = *formal;
        /* Copy into the formal native representation, retaining the actual
         * dimensions and type arguments rather than callee-local C names. */
        snapshot.layout = cgen_copy_array_layout(g, source->layout);
        cgen_dimension_storage(g->out, &snapshot.layout, "");
        cgen_dimension_copy(g, &snapshot.layout, &source->layout);
        cgen_set_array_element(&snapshot, cgen_array_element_type(g, &formal->layout));
        snapshot.layout.is_unsigned = formal->layout.is_unsigned;
        snapshot.types = source->types;
        snapshot.id = argument->value;
        snapshot.symbol = NULL; snapshot.module = NULL; snapshot.owner = g->current;
        snapshot.memory_scope = argument->memory_scope; snapshot.memory_owner = 0;
        snapshot.root = NULL; snapshot.value_owner = NULL;
        snapshot.record_type = snapshot.payload_type = snapshot.runtime_value = 0;
        snapshot.value_parameter = true;
        snapshot.reference = snapshot.readonly = false;
        cgen_array_copy(g, &snapshot, source, site);
        return;
    }
    if (source->layout.dynamic || source->layout.count) {
        fprintf(g->out, "memcpy(euc_arg_%zu, euc_a_%zu, ", argument->value, source->id);
        cgen_array_count(g, &source->layout);
        fprintf(g->out, " * sizeof euc_a_%zu[0]);\n", source->id);
    }
}

/* A value parameter consumes its caller-owned snapshot. Keep fixed native
 * pointer arrays on the C stack; described or dynamic payloads own a scope. */
static void tracked_array_argument(Generator *g, ExprFrame *frame, Argument *argument)
{
    AggregateStorage *source = argument->array, *formal = frame->parameter->array;
    AggregateStorage actual = cgen_aggregate_runtime_view(g, source, frame->actual);
    if (formal->reference) {
        argument->passing = ARGUMENT_AGGREGATE_REFERENCE;
        argument->record_type = cgen_aggregate_leaf_type(g, &actual);
        check_reference_actuals(g, frame, (ReferencePlace){.native = cgen_aggregate_place(g, source)});
        return;
    }
    cgen_array_ready(g, source, frame->actual);
    ValueCleanup *owned = cgen_owned_temporary(g, source->id);
    if (owned && owned->kind == CLEANUP_AGGREGATE) {
        argument->passing = ARGUMENT_REUSE;
        argument->value = source->id;
        if (source->view) {
            argument->value = ++g->serial;
            fprintf(g->out, "const void *euc_arg_%zu = euc_a_%zu;\n", argument->value, source->id);
        }
        argument->record_type = cgen_aggregate_leaf_type(g, &actual);
        argument->context_hold = owned->context_hold;
        owned->consumed = true;
        return;
    }
    argument->value = ++g->serial;
    AggregateStorage snapshot = *source;
    snapshot.id = ++g->serial; snapshot.symbol = NULL; snapshot.module = NULL;
    snapshot.memory_scope = snapshot.memory_owner = 0;
    snapshot.root = NULL; snapshot.value_owner = NULL; snapshot.owner = g->current;
    snapshot.readonly = snapshot.value_parameter = true;
    snapshot.runtime_value = snapshot.payload_type = 0;
    if (!source->layout.dynamic && !cgen_runtime_aggregate(g, source) && !formal->payload_type) {
        argument->passing = ARGUMENT_NATIVE_COPY;
        fprintf(g->out, "%s euc_arg_%zu[%zu] = {0};\n",
            cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), source->layout.is_unsigned),
            argument->value, source->layout.count ? source->layout.count : 1);
        fprintf(g->out, "const unsigned char *euc_a_%zu = (const unsigned char *)euc_arg_%zu;\n", snapshot.id, argument->value);
        snapshot.record_type = actual.record_type;
        fputs("euc_record_value_snapshot_checked(", g->out); cgen_record_value_expression(g, &snapshot);
        fputs(", ", g->out); cgen_record_value_expression(g, &actual);
        fputs(", ", g->out); cgen_value_read_location(g, frame->actual, frame->actual->span); fputs(");\n", g->out);
    } else {
        argument->passing = ARGUMENT_DESCRIBED_COPY;
        argument->memory_scope = argument->value;
        fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n"
            "EucMemoryBlock *euc_checkpoint_%zu = euc_memory_%zu.blocks;\n"
            "EucRecordValue euc_argument_%zu = euc_record_value_clone_checked(&euc_memory_%zu, ",
            argument->value, argument->value, argument->value, argument->value, argument->value);
        cgen_record_value_expression(g, &actual); fputs(", ", g->out); cgen_value_read_location(g, frame->actual, frame->actual->span); fputs(");\n", g->out);
        fprintf(g->out, "const void *euc_arg_%zu = euc_argument_%zu.data;\n"
            "const unsigned char *euc_a_%zu = euc_arg_%zu;\n"
            "const EucRecordType *euc_type_%zu = euc_argument_%zu.type;\n",
            argument->value, argument->value, snapshot.id, argument->value, snapshot.id, argument->value);
        snapshot.record_type = snapshot.id;
    }
    snapshot.memory_scope = argument->memory_scope;
    argument->record_type = cgen_aggregate_leaf_type(g, &snapshot);
    if (cgen_aggregate_has_contexts(g, formal))
        argument->context_hold = cgen_retain_aggregate_context(g, &snapshot, frame->actual);
    size_t transfer = ++g->serial;
    cgen_reference_declaration(g, transfer);
    cgen_reference_value_change(g, transfer, &snapshot, true, frame->actual->span);
    (void)cgen_consume_value_temporaries(g, frame->argument_pointers, transfer, frame->actual->span);
    size_t guard = cgen_reference_commit_guarded(g, transfer, frame->actual->span);
    fputs("euc_record_value_check(", g->out); cgen_record_value_expression(g, &snapshot);
    fputs(", ", g->out); cgen_location(g, frame->actual->span); fputs(");\n", g->out);
    cgen_reference_guard_end(g, guard, frame->actual->span);
}

/* Native module frames need the full snapshot/relocation path; only the
 * reference transfer is shared with described aggregate arguments. */
static void tracked_module_array_argument(Generator *g, ExprFrame *frame, Argument *argument)
{
    AggregateStorage *source = argument->array, *formal = frame->parameter->array;
    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout));
    if (!cgen_check_owned_module_contexts(g, module, frame->actual, 0)) return;
    argument->passing = source->layout.dynamic ? ARGUMENT_DYNAMIC_COPY : ARGUMENT_NATIVE_COPY;
    bool deferred = g->defer_module_checks;
    g->defer_module_checks = true;
    cgen_emit_argument_snapshot(g, formal, argument, frame->actual);
    g->defer_module_checks = deferred;
    AggregateStorage snapshot = *source;
    AggregateStorage typed = cgen_record_typed_view(g, source, frame->actual);
    argument->record_type = typed.record_type;
    if (cgen_aggregate_has_contexts(g, source))
        argument->context_hold = cgen_retain_aggregate_context(g, source, frame->actual);
    snapshot.id = ++g->serial;
    snapshot.symbol = NULL; snapshot.module = NULL; snapshot.root = NULL;
    snapshot.readonly = snapshot.value_parameter = true;
    snapshot.view = snapshot.binding = false;
    fprintf(g->out, "%s *euc_a_%zu = euc_arg_%zu;\n(void)euc_a_%zu;\n",
        cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), false), snapshot.id, argument->value, snapshot.id);
    size_t transfer = 0;
    cgen_begin_reference_transfer(g, &transfer);
    cgen_reference_value_change(g, transfer, &snapshot, true, frame->actual->span);
    (void)cgen_consume_value_temporaries(g, frame->argument_pointers, transfer, frame->actual->span);
    size_t guard = cgen_reference_commit_guarded(g, transfer, frame->actual->span);
    if (!deferred) cgen_module_array_snapshot_finish(g, &snapshot, frame->actual, "after array value argument copy");
    cgen_reference_guard_end(g, guard, frame->actual->span);
}

void cgen_array_argument(Generator *g, ExprFrame *f)
{
    AggregateStorage *source = cgen_aggregate_value(g, f->actual);
    if (!source) return;
    DefinitionContext saved = g->definition;
    CallBinding *bindings = g->call_bindings;
    cgen_bind_call_actuals(g, f);
    AstNode *callee = f->node->kind == AST_APPLY ? f->node->as.apply.callee : f->node;
    ModuleInstance *receiver = cgen_call_environment(g, f->callee, callee);
    if (receiver) g->definition = (DefinitionContext){receiver, receiver};
    array_argument_body(g, f, source);
    cgen_restore_call_bindings(g, bindings);
    g->definition = saved;
}

static void array_argument_body(Generator *g, ExprFrame *f, AggregateStorage *source)
{
    AggregateStorage *formal = f->parameter->array;
    TypeValue *implicit = cgen_implicit_actuals(g, f->parameter, source, f->actual);
    if (g->failed) return;
    cgen_bind_type_values(g, implicit);
    AggregateStorage expected = *formal;
    expected.layout = cgen_copy_array_layout(g, formal->layout);
    if (formal->layout.dynamic || formal->layout.type_receiver) {
        ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
        AstNode *callee = f->node->kind == AST_APPLY ? f->node->as.apply.callee : f->node;
        g->definition = (DefinitionContext){cgen_call_environment(g, f->callee, callee), cgen_call_environment(g, f->callee, callee)};
        AggregateStorage type_view;
        AggregateStorage *type_source = cgen_stored_type_source(g, f->parameter->type_syntax, &type_view);
        if (type_source) expected.layout = type_source->layout;
        else if (!g->failed) cgen_runtime_array_bounds(g, &expected.layout, f->actual);
        g->definition = (DefinitionContext){environment, owner};
        if (g->failed) return;
    }
    /* Module arrays have a dedicated definition check below. It binds the
     * callee's type recipes without reading nonexistent formal storage. */
    bool modules = cgen_array_module_namespace(g, cgen_array_element_type(g, &formal->layout)) != NULL;
    ValueTransferMode mode = formal->record_type || modules ? VALUE_DEPENDENT_ARGUMENT : VALUE_ARGUMENT;
    if (!cgen_array_compatible_mode(g, &expected, source, f->actual, mode)) return;
    if (modules) {
        cgen_module_array_argument_type(g, f, source);
        if (g->failed) return;
    }
    Argument *argument = &f->arguments[f->argument_index];
    *argument = (Argument){.array = source, .types = implicit,
        .passing = aggregate_argument_passing(formal, source),
                           .writable = formal->reference && !formal->readonly, .site = f->actual};
    if (!formal->reference && cgen_module_array_tracks_pointers(g, formal)) {
        tracked_module_array_argument(g, f, argument); return;
    }
    if (cgen_aggregate_tracks_pointers(g, formal)) {
        tracked_array_argument(g, f, argument); return;
    }
    if (formal->record_type) {
        argument->record_type = cgen_aggregate_payload_type(source);
        if (!argument->record_type) {
            /* Native record arguments still expose their prototype inputs to
             * dependent result types in the callee. */
            RecordEmission emission = cgen_record_emission_begin(g, true);
            size_t type = cgen_record_component_type(g, cgen_array_element_type(g, &source->layout),
                source->layout.is_unsigned, NULL, f->actual, &emission.types, 0);
            g->emit_type_environment = emission.previous_environment;
            argument->record_type = ++g->serial;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n", argument->record_type, type);
            cgen_record_emission_end(g, &emission);
        }
    }
    if (argument->passing != ARGUMENT_AGGREGATE_REFERENCE) {
        cgen_emit_argument_snapshot(g, formal, argument, f->actual);
        return;
    }
    check_reference_actuals(g, f, (ReferencePlace){.native = cgen_aggregate_place(g, source)});
}

static Variable *formal_variable(Generator *g, Routine *r, AstNode *name, bool result)
{
    ExpressionType t = semantic_expression_type(g->context, name);
    if (!cgen_ctype(t)) {
        cgen_error(g, name, "routine scalar type has no prepared native representation");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, name->symbol->declaration->as.declaration.type->span,
            "%s has type '%s'", result ? "routine result" : "routine parameter", expression_type_name(t));
        return NULL;
    }
    bool is_unsigned = cgen_storage_unsigned(g, t, name);
    Variable *v = malloc(sizeof(*v));
    if (!v) { cgen_error(g, name, "out of memory while preparing a routine"); return NULL; }
    *v = (Variable){.symbol = name->symbol, .type = t, .id = ++g->serial,
                    .is_unsigned = is_unsigned, .initialized = !result,
                    .track_initialization = result, .owner = r, .next = g->variables};
    g->variables = v;
    return v;
}

/* A stateless imported definition has no boundary to its declaring module. */
bool cgen_routine_copied_import(Generator *g, Routine *routine, AstNode *site)
{
    if (!routine->invariant_module || routine->needs_receiver) return false;
    AstNode *callee = site->kind == AST_APPLY ? site->as.apply.callee : site;
    (void)g;
    return callee->kind == AST_NAME;
}

bool cgen_routine_checks_invariant(Generator *g, Routine *routine)
{
    return routine->invariant_module && !(g->current_variant &&
        g->current_variant->routine == routine && g->current_variant->copied_import);
}

bool cgen_routine_needs_location(Generator *g, Routine *routine)
{
    return standard_file_operation(routine->symbol->standard) || cgen_routine_checks_invariant(g, routine);
}

static void routine_signature(Generator *g, Routine *r, const char *prefix)
{
    if (r->check_module) {
        fprintf(g->functions, "static void %s_%zu(void *euc_instance, const char *file, size_t line, size_t column, const char *phase)",
            prefix, g->current_variant && g->current_variant->routine == r ? g->current_variant->id : r->id);
        return;
    }
    fprintf(g->functions, "static %s %s_%zu(", r->result ?
            cgen_native_ctype(g, r->result_type, r->result_unsigned) : "void",
            prefix, g->current_variant && g->current_variant->routine == r ? g->current_variant->id : r->id);
    bool comma = r->array_result != NULL || r->module_result != NULL || (r->result && r->result->binding_bounds) ||
        cgen_pointer_result_context(g, r);
    cgen_emit_result_interface(g, r, r->array_result, NULL, NULL, INTERFACE_DECLARATION);
    if (r->module) {
        if (comma) fputs(", ", g->functions);
        fprintf(g->functions, "EucModule_%zu *euc_self_%zu", r->module->id, r->module->id);
        if (r == r->module->initial.routine) fputs(", bool euc_construct", g->functions);
        if (r == r->module->initial.routine)
            for (ReceiverCapture *c = r->module->receivers; c; c = c->next)
                fprintf(g->functions, ", EucModule_%zu *euc_self_%zu", c->module->id, c->module->id);
        comma = true;
    }
    if (!comma && !r->parameters && !r->captures && !r->module_captures && !cgen_routine_needs_location(g, r)) fputs("void", g->functions);
    for (Parameter *p = r->parameters; p; p = p->next) {
        if (comma) fputs(", ", g->functions);
        cgen_emit_parameter_interface(g, p, NULL, INTERFACE_DECLARATION);
        comma = true;
    }
    for (Capture *c = r->captures; c; c = c->next) {
        if (comma) fputs(", ", g->functions);
        cgen_emit_capture_interface(g, c, c->place, INTERFACE_DECLARATION, NULL);
        comma = true;
    }
    for (ModuleCapture *c = r->module_captures; c; c = c->next) {
        if (comma) fputs(", ", g->functions);
        cgen_emit_module_capture_interface(g, c->instance, INTERFACE_DECLARATION, NULL);
        comma = true;
    }
    if (cgen_routine_needs_location(g, r)) {
        if (comma) fputs(", ", g->functions);
        fputs("const char *euc_call_file, size_t euc_call_line, size_t euc_call_column", g->functions);
    }
    fputc(')', g->functions);
}

void cgen_signature(Generator *g, Routine *r)
{
    IntegerScope scope = cgen_integer_enter(g, r,
        g->current_variant && g->current_variant->routine == r ? g->current_variant->integers : NULL);
    routine_signature(g, r, "euc_r");
    cgen_integer_leave(scope);
}

const ModuleReferenceBinding *cgen_reference_context_array(ModuleReferenceContext *context,
                                                             AggregateStorage *array)
{
    for (; context; context = context->parent)
        for (size_t i = 0; i < context->count; i++)
            if (context->bindings[i].array == array) return &context->bindings[i];
    return NULL;
}

const ModuleReferenceBinding *cgen_reference_context_binding(ModuleReferenceContext *context,
                                                               ModuleInstance *instance)
{
    for (size_t i = 0; context && i < context->count; i++)
        if (context->bindings[i].instance == instance) return &context->bindings[i];
    return NULL;
}

ModuleReferenceBinding cgen_reference_binding(Generator *g, ModuleInstance *instance)
{
    ModulePlace place = cgen_module_place(g, instance);
    /* A prototype snapshot keeps the actual parameter's native frame ABI.
     * Follow names only: retaining a type context must not evaluate a value. */
    NodeChain seen = {0};
    for (ModuleInstance *input = instance; node_chain_visit(&seen, input);) {
        const ModuleReferenceBinding *bound = cgen_native_binding(g, input, NULL);
        if (bound) {
            place.module = bound->module;
            place.identity = bound->identity;
            place.context = bound->context;
            break;
        }
        AstNode *d = input->symbol ? input->symbol->declaration : NULL;
        if (!input->argument_snapshot || !d || d->kind != AST_CONST_DECL || !d->argument_scope) break;
        AstNode *source = d->as.declaration.value;
        input = source && source->kind == AST_NAME ? cgen_module_instance(g, source->symbol) : NULL;
    }
    return (ModuleReferenceBinding){.instance = instance, .module = place.module,
        .identity = place.identity, .context = place.context};
}

bool cgen_same_reference_binding(ModuleReferenceBinding a, ModuleReferenceBinding b)
{
    return a.instance == b.instance && a.module == b.module &&
        a.identity == b.identity && a.context == b.context && a.array == b.array &&
        a.element.identity == b.element.identity && a.record_context == b.record_context;
}

ModuleReferenceBinding cgen_array_reference_binding(Generator *g, AggregateStorage *array)
{
    return (ModuleReferenceBinding){.array = array, .element = cgen_array_element_type(g, &array->layout),
        .record_context = cgen_aggregate_record_context(g, array)};
}

void cgen_set_array_element(AggregateStorage *array, ExpressionType element)
{
    for (ArrayLayout *d = &array->layout; d; d = d->child) d->element = element;
}

static void bind_variant_arrays(RoutineVariant *variant)
{
    for (size_t i = 0; i < variant->count; i++) {
        AggregateStorage *array = variant->bindings[i].array;
        if (!array) continue;
        for (ArrayLayout *level = &array->layout; level; level = level->child) level->binding_owner = array;
    }
}

/* A captured scalar binding carries the native view of its owned inputs. */
static ModuleInstance *scalar_input_slot(Generator *g, const Capture *capture)
{
    if (capture->place.kind != VALUE_NATIVE) return NULL;
    Variable *cell = capture->place.storage.scalar;
    for (ScalarBindingBounds *p = g->binding_bounds; p; p = p->next)
        for (TypeValue *t = p->types; t; t = t->next)
            if (t->implicit == cell) return t->module_slot;
    return NULL;
}

size_t cgen_routine_call_variant(Generator *g, Routine *r, Argument *arguments, AstNode *site,
                                   ModuleInstance *receiver, AggregateStorage *result)
{
    bool copied = cgen_routine_copied_import(g, r, site);
    IntegerRepresentation *integers = cgen_integer_arguments(g, r, arguments, site);
    bool integer_variant = false;
    for (IntegerRepresentation *entry = integers; entry; entry = entry->next) integer_variant |= entry->is_unsigned;
    ModuleReferenceContext *context = receiver ? cgen_module_place(g, receiver).context : NULL;
    bool result_context = result && (cgen_array_element_type(g, &result->layout).kind == TYPE_RECORD ||
        cgen_array_module_namespace(g, cgen_array_element_type(g, &result->layout)));
    size_t count = 0;
    for (Parameter *p = r->parameters; p; p = p->next) count += p->module != NULL ||
        p->array != NULL;
    for (Parameter *p = r->parameters; p; p = p->next)
        for (TypeValue *t = p->types; t; t = t->next) count += t->module_slot != NULL;
    for (Capture *c = r->captures; c; c = c->next)
        count += c->place.kind == VALUE_AGGREGATE || scalar_input_slot(g, c) != NULL;
    for (ModuleCapture *c = r->module_captures; c; c = c->next) count++;
    for (ModuleReferenceContext *c = context; c; c = c->parent) count += c->count;
    bool retained_result = r->array_result && r->array_result->layout.type_receiver &&
        cgen_array_module_namespace(g, cgen_array_element_type(g, &r->array_result->layout));
    count += retained_result;
    if (!count && !context && !copied && !integer_variant) { cgen_free_integer_arguments(integers); return r->id; }
    ModuleReferenceBinding *bindings = calloc(count ? count : 1, sizeof(*bindings));
    if (!bindings) { cgen_free_integer_arguments(integers); cgen_error(g, site, "out of memory while specializing module references"); return 0; }
    size_t index = 0, argument = 0;
    bool different = context != NULL || copied || integer_variant;
    for (Parameter *p = r->parameters; p; p = p->next, argument++) {
        Argument *a = arguments ? &arguments[argument] : NULL;
        for (TypeValue *t = p->types; t; t = t->next) {
            if (!t->module_slot) continue;
            TypeValue *actual = a ? a->types : NULL;
            while (actual && cgen_module_original_symbol(actual->formal) != cgen_module_original_symbol(t->formal)) actual = actual->next;
            ModuleReferenceBinding value = cgen_reference_binding(g, t->module_slot);
            if (actual && actual->module) {
                ModulePlace place = cgen_module_place(g, actual->module);
                value.module = place.module; value.context = place.context; value.identity = place.identity;
            }
            bindings[index++] = value;
            different |= value.module != t->module_slot->declared_module || value.context || value.identity;
        }
        if (p->array) {
            ModuleReferenceBinding value = cgen_array_reference_binding(g, p->array);
            bool modules = cgen_array_module_namespace(g, cgen_array_element_type(g, &p->array->layout)) != NULL;
            if (modules) value.element = cgen_array_element_type(g, &a->array->layout);
            value.record_context = cgen_aggregate_record_context(g, a->array);
            bindings[index++] = value;
            different |= (modules && value.element.identity != p->array->declared_element.identity) || value.record_context != NULL;
            continue;
        }
        if (!p->module) continue;
        bool changed = cgen_module_place(g, a->module).module != p->module->declared_module || cgen_module_place(g, a->module).context;
        bindings[index++] = (ModuleReferenceBinding){.instance = p->module, .module = cgen_module_place(g, a->module).module,
            .identity = changed ? cgen_module_instance_identifier(g, a->site, a->site->scope) : NULL,
            .context = cgen_module_place(g, a->module).context};
        different |= changed;
    }
    for (Capture *c = r->captures; c; c = c->next) {
        ModuleInstance *input = scalar_input_slot(g, c);
        if (input) {
            ModuleReferenceBinding value = cgen_reference_binding(g, input);
            bindings[index++] = value;
            different |= value.module != input->declared_module || value.context;
        }
        if (c->place.kind != VALUE_AGGREGATE) continue;
        AggregateStorage *array = c->place.storage.aggregate;
        const ModuleReferenceBinding *stored = cgen_reference_context_array(context, array);
        ModuleReferenceBinding value = stored ? *stored : cgen_array_reference_binding(g, array);
        bindings[index++] = value;
        different |= (cgen_array_module_namespace(g, cgen_array_element_type(g, &array->layout)) &&
            array->declared_element.identity && value.element.identity != array->declared_element.identity) ||
            value.record_context != NULL;
    }
    for (ModuleCapture *c = r->module_captures; c; c = c->next) {
        const ModuleReferenceBinding *stored = cgen_reference_context_binding(context, c->instance);
        ModuleReferenceBinding value = cgen_reference_binding(g, c->instance);
        if (stored) value = *stored;
        else if (receiver && cgen_environment_has_module(g, receiver, c->instance))
            value = (ModuleReferenceBinding){.instance = c->instance, .module = c->instance->declared_module};
        bool changed = value.module != c->instance->declared_module || value.context;
        if (!changed) value.identity = NULL;
        bindings[index++] = value;
        different |= changed;
    }
    for (ModuleReferenceContext *c = context; c; c = c->parent)
        for (size_t i = 0; i < c->count; i++) {
            size_t j = 0;
            while (j < index && (bindings[j].instance != c->bindings[i].instance ||
                bindings[j].array != c->bindings[i].array)) j++;
            if (j == index) bindings[index++] = c->bindings[i];
        }
    if (retained_result && result) {
        ModuleReferenceBinding value = cgen_array_reference_binding(g, r->array_result);
        value.element = cgen_array_element_type(g, &result->layout);
        different |= value.element.identity != r->array_result->declared_element.identity;
        bindings[index++] = value;
    }
    count = index;
    if (!different) { free(bindings); cgen_free_integer_arguments(integers); return r->id; }
    for (RoutineVariant *v = g->variants; v; v = v->next) {
        if (v->routine != r || v->count != count || v->receiver_context != context || v->copied_import != copied) continue;
        if (!cgen_same_integer_arguments(v->integers, integers)) continue;
        size_t i = 0;
        while (i < count && cgen_same_reference_binding(v->bindings[i], bindings[i])) i++;
        if (i == count) {
            free(bindings);
            cgen_free_integer_arguments(integers);
            if (result_context && !result->layout.record_context)
                result->layout.record_context = v;
            return v->id;
        }
    }
    RoutineVariant *v = calloc(1, sizeof(*v));
    if (!v) {
        free(bindings);
        cgen_free_integer_arguments(integers);
        cgen_error(g, site, "out of memory while retaining a module reference specialization"); return 0;
    }
    *v = (RoutineVariant){.routine = r, .id = ++g->serial, .count = count,
        .bindings = bindings, .receiver_context = context, .copied_import = copied, .integers = integers};
    if (g->last_variant) g->last_variant->next = v;
    else g->variants = v;
    g->last_variant = v;
    if (result_context && !result->layout.record_context)
        result->layout.record_context = v;
    bind_variant_arrays(v);
    RoutineVariant *previous = g->current_variant;
    g->current_variant = v;
    FILE *functions = g->functions;
    g->functions = g->globals;
    cgen_signature(g, r); fputs(";\n", g->functions);
    g->functions = functions;
    g->current_variant = previous;
    return v->id;
}

size_t cgen_converter_routine_address(Generator *g, AstNode *call)
{
    AstNode *actual = call->as.apply.arguments;
    ModuleInstance *receiver = actual->kind == AST_SELECT ? cgen_module_receiver(g, actual->as.select.base) : NULL;
    Symbol *symbol = cgen_module_selected_symbol(g, actual);
    Routine *entry = cgen_routine(g, symbol);
    if (!entry) { cgen_error(g, actual, "routine has no generated C entry point"); return 0; }
    Argument *arguments = calloc(entry->parameter_count ? entry->parameter_count : 1, sizeof(*arguments));
    if (!arguments) { cgen_error(g, actual, "out of memory while preparing a routine entry address"); return 0; }
    size_t index = 0;
    for (Parameter *p = entry->parameters; p; p = p->next)
        arguments[index++] = (Argument){.site = p->name, .module = p->module, .array = p->array};
    size_t native = cgen_routine_call_variant(g, entry, arguments, actual, receiver, entry->array_result);
    free(arguments);
    if (g->failed) return 0;
    size_t value = ++g->serial;
    fprintf(g->out, "_Static_assert(sizeof(&euc_r_%zu) <= sizeof(uintptr_t), \"routine address exceeds the native word\");\n"
        "const uint64_t euc_t_%zu = (uint64_t)(uintptr_t)&euc_r_%zu;\n", native, value, native);
    g->last_unsigned = true;
    return value;
}

void cgen_register_routine(Generator *g, AstNode *n)
{
    Symbol *s = n->as.declaration.names->symbol;
    if (semantic_file_data_operation(s->standard)) return;
    if (cgen_routine(g, s)) return; /* A forward header and its completion share an identity. */
    Routine *r = calloc(1, sizeof(*r));
    if (!r) { cgen_error(g, n, "out of memory while preparing a routine"); return; }
    r->symbol = s;
    r->id = ++g->serial;
    r->next = g->routines;
    g->routines = r;
    Parameter **tail = &r->parameters;
    AstNode *parameters = s->declaration->as.declaration.parameters;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group && !g->failed; group = group->next) {
        for (AstNode *name = group->as.declaration.names; name && !g->failed; name = name->next) {
            Parameter *p = calloc(1, sizeof(*p));
            if (!p) { cgen_error(g, name, "out of memory while preparing routine parameters"); return; }
            p->name = name;
            p->type_syntax = group->as.declaration.type;
            AstNode *shape = semantic_component_shape(g->context, name);
            if (shape && shape->kind == AST_MODULE_TYPE) {
                AstNode *syntax = group->as.declaration.type;
                if (syntax == shape) cgen_collect_module_type(g, shape, NULL);
                bool copy = !(group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY));
                if (copy && !cgen_module_operation_visible(syntax, name->scope, ":=")) {
                    cgen_error_report(g, name, cgen_module_export_report_section(syntax, name->scope),
                        "module value parameter type does not export assignment in this scope");
                    free(p); return;
                }
                AstNode *type_name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                Symbol *type_symbol = type_name->symbol;
                AstNode *definition = type_symbol ? (type_symbol->definition ?
                    type_symbol->definition : type_symbol->declaration) : NULL;
                if (!cgen_module_namespace(g, shape) && definition && definition->kind == AST_TYPE_DECL)
                    cgen_collect_module_type(g, shape, definition);
                ModuleNamespace *module = cgen_module_namespace(g, shape);
                if (!module) {
                    cgen_error(g, name, "C generation cannot prepare this module reference parameter type");
                    free(p); return;
                }
                /* A parameter's projected namespace can become a stored
                 * native value even without a named application declaration. */
                cgen_prepare_native_module(g, module);
                ModuleInstance *instance = calloc(1, sizeof(*instance));
                if (!instance) { cgen_error(g, name, "out of memory while preparing a module parameter"); free(p); return; }
                *instance = (ModuleInstance){.symbol = name->symbol, .module = module, .owner = r,
                    .reference = true, .id = ++g->serial, .next = g->instances};
                g->instances = instance;
                p->module = instance; p->writable = (group->flags & AST_FLAG_VAR) != 0;
                p->module_value = copy;
            } else if ((semantic_expression_type(g->context, name).kind == TYPE_ARRAY ||
                 semantic_expression_type(g->context, name).kind == TYPE_RECORD)) {
                cgen_record_routine_interface(g, group->as.declaration.type, r);
                AggregateStorage *a = calloc(1, sizeof(*a));
                if (!a) { cgen_error(g, name, "out of memory while preparing an array parameter"); free(p); return; }
                p->array = a;
                *a = (AggregateStorage){.symbol = name->symbol, .id = ++g->serial, .owner = r,
                    .reference = (group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)) != 0,
                    .readonly = !(group->flags & AST_FLAG_VAR), .next = g->aggregates};
                a->value_parameter = !a->reference;
                if (a->reference && !a->readonly) a->write_hook = a->id;
                a->types = cgen_array_type_values(g, group->as.declaration.type, r, true);
                g->aggregates = a;
                ExpressionType parameter_type = semantic_expression_type(g->context, name);
                if (parameter_type.kind == TYPE_RECORD) a->layout = cgen_record_storage_layout(g, parameter_type, name);
                else (void)cgen_array_layout(g, parameter_type, name, &a->layout);
                a->declared_element = cgen_array_element_type(g, &a->layout);
                if (cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD) {
                    RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &a->layout), name);
                    a->payload_type = ++g->serial;
                    if (record) {
                        a->record_type = a->id;
                        g->uses_record_runtime = true;
                    }
                } else if (cgen_aggregate_tracks_pointers(g, a)) {
                    a->record_type = a->id; g->uses_record_runtime = true;
                }

            } else {
                p->types = semantic_expression_type(g->context, name).kind == TYPE_COLLECTION ?
                    cgen_collection_parameter_values(g, group->as.declaration.type, r) :
                    cgen_array_type_values(g, group->as.declaration.type, r, true);
                bool implicit = false;
                for (TypeValue *t = p->types; t; t = t->next) implicit |= t->implicit != NULL;
                if (!implicit) p->types = NULL;
                p->variable = formal_variable(g, r, name, false);
            }
            if (p->variable && (group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))) {
                p->variable->reference = true;
                p->variable->readonly = (group->flags & AST_FLAG_READONLY) != 0;
                p->variable->initialized = false;
                if (!p->variable->readonly) p->variable->write_hook = p->variable->id;
            }
            *tail = p;
            tail = &p->next;
            r->parameter_count++;
        }
    }
    AstNode *result = s->declaration->as.declaration.result;
    if (result && !g->failed) {
        AstNode *name = result->as.declaration.names;
        r->result_type = semantic_expression_type(g->context, name);
        if (cgen_contains_owned_values(g, result->as.declaration.type, OWNED_FINAL_ACTIONS)) {
            cgen_error_report(g, name, REPORT_FUNCTION_DECLARATIONS,
                "function result type containing final actions is not assignable"); return;
        }
        AstNode *module_shape = semantic_component_shape(g->context, name);
        if (module_shape && module_shape->kind == AST_MODULE_TYPE) {
            AstNode *syntax = result->as.declaration.type;
            if (syntax == module_shape) cgen_collect_module_type(g, module_shape, NULL);
            if (!cgen_module_operation_visible(syntax, name->scope, ":=")) {
                cgen_error_report(g, name, cgen_module_export_report_section(syntax, name->scope),
                    "module result type does not export assignment in this scope"); return;
            }
            AstNode *selection = cgen_module_type_selection(g, syntax);
            AstNode *type_name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
            Symbol *type_symbol = type_name->symbol;
            AstNode *definition = type_symbol ? (type_symbol->definition ? type_symbol->definition : type_symbol->declaration) : NULL;
            if (!cgen_module_namespace(g, module_shape) && definition && definition->kind == AST_TYPE_DECL)
                cgen_collect_module_type(g, module_shape, definition);
            if (!cgen_module_namespace(g, module_shape)) {
                if (definition && definition->kind == AST_TYPE_DECL) {
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                        "C generation cannot prepare the native representation of module result type '%s'", type_symbol->name);
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, definition->span,
                        "module result type is declared here");
                    g->failed = true;
                } else cgen_error(g, name, "C generation cannot prepare the native representation of this module result type");
                return;
            }
            ModuleInstance *instance = calloc(1, sizeof(*instance));
            if (!instance) { cgen_error(g, name, "out of memory while preparing a module result"); return; }
            *instance = (ModuleInstance){.symbol = name->symbol, .module = cgen_module_namespace(g, module_shape),
                .owner = r, .result = true, .type_receiver = selection ? selection->as.select.base : NULL,
                .id = ++g->serial, .next = g->instances};
            AstNode *component = cgen_module_component_qualifier(g, syntax);
            if (component) instance->type_receiver = cgen_module_component_array(g, component);
            g->instances = instance; r->module_result = instance;
        } else if (r->result_type.kind == TYPE_ARRAY || r->result_type.kind == TYPE_RECORD) {
            cgen_record_routine_interface(g, result->as.declaration.type, r);
            AggregateStorage *a = calloc(1, sizeof(*a));
            if (!a) { cgen_error(g, name, "out of memory while preparing an array result"); return; }
            *a = (AggregateStorage){.symbol = name->symbol, .id = ++g->serial,
                               .owner = r, .next = g->aggregates};
            g->aggregates = a;
            r->array_result = a;
            a->types = cgen_array_type_values(g, result->as.declaration.type, r, false);

            if (r->result_type.kind == TYPE_RECORD) a->layout = cgen_record_storage_layout(g, r->result_type, name);
            else (void)cgen_array_layout(g, r->result_type, name, &a->layout);
            if (cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD) {
                RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &a->layout), name);
                bool private_operations = g->private_operations;
                g->private_operations = false;
                bool assignable = !record || cgen_record_native_operation(g, record, name, ":=");
                g->private_operations = private_operations;
                if (!assignable) return;
                if (record && (record->type_owner == r || (a->layout.type_receiver && cgen_record_has_environment(g, record)) ||
                    record->dynamic || cgen_record_runtime_array_arguments(g, record))) {
                    a->record_type = a->id;
                    g->uses_record_runtime = true;
                }
            }
            if (cgen_aggregate_tracks_pointers(g, a)) { a->record_type = a->id; g->uses_record_runtime = true; }
            if (a->layout.index.kind != TYPE_UNKNOWN)
                for (TypeValue *t = a->types; t; t = t->next)
                    if (cgen_type_value_has_binding(g, t)) a->runtime_value = a->id;

        } else r->result = formal_variable(g, r, name, true);
        if (r->result) {
            r->result_type = r->result->type;
            r->result_unsigned = r->result->is_unsigned;
        }
    }
    if (r->module_result) r->result_passing = RESULT_MODULE;
    else if (r->array_result) {
        if (cgen_runtime_aggregate(g, r->array_result)) r->result_passing = RESULT_DESCRIBED_AGGREGATE;
        else r->result_passing = r->array_result->layout.dynamic ?
            RESULT_DYNAMIC_AGGREGATE : RESULT_NATIVE_AGGREGATE;
    } else if (r->result) r->result_passing = RESULT_SCALAR;
}

static void collect_native_components(Generator *g, AstNode *syntax, bool domain)
{
    NodeStack pending = {0}, seen = {0};
    cgen_push_node(g, &pending, syntax);
    while (pending.count && !g->failed) {
        syntax = pending.items[--pending.count];
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (!shape) continue;
        bool visited = false;
        for (size_t i = 0; i < seen.count; i++) if (seen.items[i] == shape) { visited = true; break; }
        if (visited) continue;
        cgen_push_node(g, &seen, shape);
        if (g->failed) break;
        if (shape->kind == AST_ARRAY_TYPE) cgen_push_node(g, &pending, shape->as.type_form.element);
        else if (shape->kind == AST_MODULE_TYPE) {
            ModuleNamespace *module = cgen_module_namespace(g, shape);
            if (!module) {
                AstNode *name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                AstNode *declaration = name->symbol ? name->symbol->declaration : NULL;
                if (domain) cgen_collect_module_domain(g, shape, declaration && declaration->kind == AST_TYPE_DECL ? declaration : NULL);
                else cgen_collect_module_type(g, shape, declaration && declaration->kind == AST_TYPE_DECL ? declaration : NULL);
                module = cgen_module_namespace(g, shape);
            }
            if (module) cgen_prepare_native_module(g, module);
            size_t start = pending.count;
            for (AstNode *member = shape->as.type_form.members; member && !g->failed; member = member->next)
                if (member->kind == AST_VAR_DECL) cgen_push_node(g, &pending, member->as.declaration.type);
            for (size_t i = start, j = pending.count; i < j && i < --j; i++) {
                AstNode *swap = pending.items[i]; pending.items[i] = pending.items[j]; pending.items[j] = swap;
            }
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
}

void cgen_collect_routines(Generator *g, AstNode *root)
{
    NodeStack stack = {0}, arguments = {0};
    cgen_push_node(g, &stack, root);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        cgen_push_node(g, &stack, n->next);
        /* Substituted prototype inputs can contain native module types that
         * are absent from the written signature's ordinary child edges. */
        if (n->type_arguments) {
            bool seen = false;
            for (size_t i = 0; i < arguments.count; i++)
                if (arguments.items[i] == n->type_arguments) { seen = true; break; }
            if (!seen) {
                cgen_push_node(g, &arguments, n->type_arguments);
                for (AstNode *a = n->type_arguments; a && !g->failed; a = a->next)
                    collect_native_components(g, a->as.declaration.type, true);
                cgen_push_node(g, &stack, n->type_arguments);
            }
        }
        if (n->kind == AST_APPLY && n->symbol && n->symbol->kind == SYMBOL_FUNCTION) {
            AstNode *shape = semantic_component_shape(g->context, n);
            if (shape && shape->kind == AST_ARRAY_TYPE) collect_native_components(g, shape, false);
        }
        if (n->kind == AST_CONVERTER_DECL) {
            collect_native_components(g, n->as.converter.source_type, false);
            collect_native_components(g, n->as.converter.target_type, false);
        }
        if (!n->allocation_type || n->allocation_type->kind != AST_MODULE_TYPE)
            cgen_push_node(g, &stack, n->allocation_type);
        if (n->kind == AST_COLLECTION_TYPE) {
            /* Zone callbacks retain a module receiver through the same native
             * context protocol as module values. Prepare its frame early. */
            AstNode *zone = n->as.type_form.zone;
            if (zone && (!zone->symbol || zone->symbol->standard != STANDARD_SYSTEM_ZONE))
                collect_native_components(g, zone, false);
            AstNode *syntax = n->as.type_form.element;
            AstNode *shape = semantic_component_shape(g->context, syntax);
            if (shape && shape->kind == AST_MODULE_TYPE) {
                AstNode *name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                cgen_collect_module_type(g, shape, name->symbol ? name->symbol->declaration : NULL);
                ModuleNamespace *module = cgen_module_namespace(g, shape);
                if (module) {
                    module->record_component = true;
                    if (syntax->kind == AST_APPLY || syntax->kind == AST_SELECT) module->application = syntax;
                }
            }
        }
        if (n->kind == AST_SELECT && n->symbol && n->symbol->standard == STANDARD_COMPONENT &&
            !strcmp(n->as.select.field, "ObjectType")) {
            AstNode *shape = semantic_component_shape(g->context, n);
            if (shape && shape->kind == AST_MODULE_TYPE) {
                AstNode *application = n->symbol->declaration->as.declaration.type;
                AstNode *name = application->kind == AST_APPLY ? application->as.apply.callee : application;
                cgen_collect_module_type(g, shape, name->symbol ? name->symbol->declaration : NULL);
                ModuleNamespace *module = cgen_module_namespace(g, shape);
                if (module) module->application = application;
            }
        }
        if (n->kind == AST_TYPE_DECL) { cgen_collect_module(g, n); continue; }
        if (n->kind == AST_MODULE_TYPE) { cgen_collect_module_type(g, n, NULL); continue; }
        if (n->kind == AST_SELECT && semantic_expression_type(g->context, n->as.select.base).denotes_type &&
            cgen_module_component_qualifier(g, n->as.select.base)) {
            AstNode *owner = semantic_component_shape(g->context, n->as.select.base);
            if (owner && owner->kind == AST_MODULE_TYPE && !cgen_module_namespace(g, owner)) {
                Symbol *identity = cgen_module_body_identifier(owner);
                cgen_collect_module_type(g, owner, identity ? identity->declaration : NULL);
            }
        }
        if ((n->kind == AST_APPLY || n->kind == AST_SELECT) && n->type_instance && n->type_instance->kind == AST_MODULE_TYPE) {
            AstNode *origin = n->type_instance->type_template;
            cgen_collect_module_type(g, n->type_instance, origin->scope->parent->owner);
            for (ModuleNamespace *m = g->modules; m; m = m->next)
                if (m->type == n->type_instance) m->application = n;
        }
        if (n->kind == AST_IMPORT || n->kind == AST_EXPORTS) continue;
        if (n->kind == AST_PROCEDURE_DECL || n->kind == AST_FUNCTION_DECL) cgen_register_routine(g, n);
        cgen_push_children(g, &stack, n);
    }
    ast_nodes_dispose(&arguments);
    ast_nodes_dispose(&stack);
}

Routine *cgen_storage_owner(Generator *g, Symbol *symbol)
{
    Variable *hidden = cgen_variable(g, symbol);
    if (hidden && (hidden->implicit_marker || hidden->argument_snapshot)) return hidden->owner;
    if (symbol->kind == SYMBOL_CONSTANT)
        for (RecordLayout *record = g->records; record; record = record->next)
            if (record->type_owner && record->definition->syntax->scope == symbol->scope)
                return record->type_owner;
    for (Scope *s = symbol->scope; s; s = s->parent) {
        for (ModuleNamespace *m = g->modules; m; m = m->next) {
            if (m->initial.routine && s->owner == m->initial.declaration.as.declaration.body) return m->initial.routine;
            if (m->final.routine && s->owner == m->final.declaration.as.declaration.body) return m->final.routine;
        }
        if (s->kind == SCOPE_ROUTINE && s->owner &&
            (s->owner->kind == AST_PROCEDURE_DECL || s->owner->kind == AST_FUNCTION_DECL))
            return cgen_routine(g, s->owner->symbol);
    }
    return NULL; /* Module components belong to their instance. */
}

static bool add_capture(Generator *g, Routine *r, Symbol *symbol, bool writable)
{
    if (!cgen_scalar_binding_bounds(g, symbol)) symbol = cgen_storage_symbol(symbol);
    if (!symbol || symbol->standard == STANDARD_SYSTEM_ZONE || cgen_module_storage(symbol) || cgen_storage_owner(g, symbol) == r) return false;
    /* Module-owned metadata is supplied by this routine's receiver, not
     * by an outer activation of the same local module declaration. */
    Variable *storage = cgen_variable(g, symbol);
    if (storage && storage->module && storage->module == r->module) return false;
    for (Capture *c = r->captures; c; c = c->next)
        if (c->symbol == symbol) {
            bool changed = writable && !c->writable;
            c->writable |= writable;
            return changed;
        }
    Capture *capture = malloc(sizeof(*capture));
    if (!capture) { cgen_error(g, r->symbol->declaration, "out of memory while preparing routine captures"); return false; }
    *capture = (Capture){.symbol = symbol, .writable = writable, .next = r->captures};
    r->captures = capture;
    return true;
}

static AstNode *module_constructor_syntax(AstNode *site)
{
    AstNode *declaration = site->symbol && site->symbol->declaration ? site->symbol->declaration : site;
    switch (declaration->kind) {
    case AST_TYPE_DECL: case AST_VAR_DECL: case AST_CONST_DECL: case AST_PARAMETER: case AST_RESULT: break;
    default: return NULL;
    }
    AstNode *type = declaration->as.declaration.type;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, type)) {
        if (type->kind == AST_ARRAY_TYPE) type = type->as.type_form.element;
        else if (type->kind == AST_APPLY && type->type_instance && type->type_instance->kind == AST_ARRAY_TYPE)
            type = type->type_instance->as.type_form.element;
        else if (type->kind == AST_NAME && type->symbol && type->symbol->kind == SYMBOL_TYPE && type->symbol->declaration)
            type = type->symbol->declaration->as.declaration.type;
        else break;
    }
    return type;
}

static void routine_definition_call_edge(Generator *g, Routine *caller, Routine *callee,
    AstNode *site, ModuleNamespace *definition)
{
    if (!definition) definition = cgen_definition_context(g, caller, site);
    if (!definition && site->kind == AST_SELECT &&
        semantic_expression_type(g->context, site->as.select.base).denotes_type &&
        !cgen_module_retained_type(g, site->as.select.base) && callee->module && callee->module->definition_namespace)
        definition = callee->module;
    bool constructing = callee->module && callee == callee->module->initial.routine;
    ModuleInstance *instance = constructing ? cgen_module_instance(g, site->symbol) : NULL;
    AstNode *syntax = constructing ? module_constructor_syntax(site) : site->kind == AST_SELECT ? site->as.select.base : NULL;
    AstNode *component = cgen_module_component_qualifier(g, syntax);
    bool retained = constructing && (cgen_type_component_receiver(syntax, "ItsType") || component);
    ModuleNamespace *retained_definition = cgen_module_component_array(g, syntax) ? NULL :
        cgen_module_component_definition(g, syntax);
    bool lexical = constructing && !retained && (!instance || !instance->type_receiver) &&
        !cgen_module_type_selection(g, syntax);
    bool fresh = constructing && !retained && callee->module->definition_receiver &&
        (!instance || !cgen_module_retained_type(g, instance->symbol->declaration->as.declaration.type));
    bool bound = constructing ? !lexical : callee->module &&
        (callee == callee->module->final.routine || callee->check_module ||
         (site->kind == AST_SELECT &&
          (!semantic_expression_type(g->context, site->as.select.base).denotes_type ||
           cgen_module_retained_type(g, site->as.select.base))));
    for (CallEdge *e = caller->calls; e; e = e->next)
        if (e->callee == callee && e->definition == definition && e->retained_definition == retained_definition) {
            e->implicit_receiver |= site->kind != AST_SELECT;
            e->constructor_environment |= lexical;
            e->lexical_captures |= !bound || fresh || retained_definition;
            return;
        }
    CallEdge *edge = malloc(sizeof(*edge));
    if (!edge) { cgen_error(g, site, "out of memory while preparing nested calls"); return; }
    *edge = (CallEdge){.callee = callee, .definition = definition, .retained_definition = retained_definition,
        .implicit_receiver = site->kind != AST_SELECT,
        .constructor_environment = lexical, .lexical_captures = !bound || fresh || retained_definition,
        .next = caller->calls}; caller->calls = edge;
}

static void routine_call_edge(Generator *g, Routine *caller, Routine *callee, AstNode *site)
{
    routine_definition_call_edge(g, caller, callee, site, NULL);
}

static bool module_local_scope(ModuleNamespace *module, Scope *scope)
{
    bool routine_local = false;
    for (; scope; scope = scope->parent) {
        if (scope == module->type->scope) return routine_local;
        routine_local |= scope->kind == SCOPE_ROUTINE;
    }
    return false;
}

bool cgen_retain_capture(Generator *g, ModuleNamespace *module, Symbol *symbol, bool writable)
{
    if (!module) {
        cgen_error(g, symbol->declaration, "C generation cannot retain this module type alias's declaring context");
        return false;
    }
    if (module_local_scope(module, symbol->scope)) return false;
    for (Capture *c = module->environment; c; c = c->next)
        if (c->symbol == symbol) {
            bool changed = writable && !c->writable;
            c->writable |= writable;
            return changed;
        }
    Capture *capture = calloc(1, sizeof(*capture));
    if (!capture) { cgen_error(g, module->declaration, "out of memory while retaining a module definition environment"); return false; }
    *capture = (Capture){.symbol = symbol, .writable = writable, .next = module->environment};
    module->environment = capture;
    return true;
}

bool cgen_retain_module_capture(Generator *g, ModuleNamespace *module, ModuleInstance *instance)
{
    if (instance->symbol && module_local_scope(module, instance->symbol->scope)) return false;
    for (ModuleCapture *c = module->environment_modules; c; c = c->next)
        if (c->instance == instance) return false;
    ModuleCapture *capture = malloc(sizeof(*capture));
    if (!capture) { cgen_error(g, module->declaration, "out of memory while retaining a module definition receiver"); return false; }
    *capture = (ModuleCapture){.instance = instance, .next = module->environment_modules};
    module->environment_modules = capture;
    return true;
}

static AstNode *record_site_type(AstNode *site)
{
    AstNode *declaration = site->symbol ? site->symbol->declaration : site;
    if (declaration && declaration->kind == AST_CONST_DECL && !declaration->as.declaration.type) return NULL;
    return semantic_declaration_type_syntax(declaration);
}

/* A stored type supplies its whole environment, including nested native
 * fields. Analyze its receiver instead of the producer's original body. */
static AstNode *stored_record_context(Generator *g, AstNode *site)
{
    AstNode *syntax = record_site_type(site);
    size_t components;
    AstNode *owner;
    AstNode *receiver = cgen_stored_record_receiver(g, syntax, &components, &owner);
    return owner ? owner->as.select.base : receiver;
}

static void record_type_captures(Generator *g, Routine *routine, ExpressionType type, AstNode *site)
{
    if (type.denotes_type) return;
    AstNode *declaration = site->symbol ? site->symbol->declaration : NULL;
    if (declaration && declaration->kind == AST_CONST_DECL && !declaration->as.declaration.type) return;
    if (stored_record_context(g, site)) return;
    if (declaration && (declaration->kind == AST_DISCRIMINANT || declaration->kind == AST_BINDING))
        return;
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity))
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    if (type.kind != TYPE_RECORD) return;
    NodeStack records = {0};
    cgen_push_node(g, &records, type.identity);
    for (size_t i = 0; i < records.count && !g->failed; i++) {
        RecordLayout *record = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = records.items[i]}, site);
        if (!record) break;
        /* Module value fields carry their saved environment. Record type
         * constants still need their defining storage as ordinary captures. */
        AstNode *receiver = site->kind == AST_SELECT ? semantic_component_shape(g->context, site->as.select.base) : NULL;
        bool module_field = receiver && receiver->kind == AST_MODULE_TYPE &&
            !semantic_expression_type(g->context, site->as.select.base).denotes_type;
        if ((record->dynamic || (module_field && cgen_record_has_environment(g, record))) &&
            (site->kind == AST_NAME || site->kind == AST_SELECT) && site->symbol &&
            semantic_expression_type(g->context, site).kind == TYPE_RECORD &&
            cgen_storage_owner(g, cgen_storage_symbol(site->symbol)) != routine) continue;
        if (record->type_owner && record->type_owner != routine) continue;
        for (RecordField *field = record->fields; field; field = field->next) {
            if (stored_record_context(g, field->component->name)) continue;
            if (!field->component->is_constant && field->native && field->native->initial.routine)
                routine_call_edge(g, routine, field->native->initial.routine, field->component->name);
            if (field->runtime_constant) {
                ModuleInstance *constant = cgen_module_instance(g, field->component->name->symbol);
                if (constant) (void)cgen_add_module_capture(g, routine, constant);
                else (void)add_capture(g, routine, field->component->name->symbol, false);
            }
            ExpressionType child = field->array ? cgen_array_element_type(g, field->array) : field->component->type;
            if (child.kind != TYPE_RECORD) continue;
            size_t j = 0;
            while (j < records.count && records.items[j] != child.identity) j++;
            if (j == records.count) cgen_push_node(g, &records, child.identity);
        }
    }
    ast_nodes_dispose(&records);
}

static void record_bound_expressions(Generator *g, AstNode *bound, NodeStack *expressions)
{
    NodeStack stack = {0};
    cgen_push_node(g, &stack, bound);
    while (stack.count && !g->failed) {
        AstNode *node = stack.items[--stack.count];
        if (node->kind == AST_NAME || node->kind == AST_SELECT) {
            /* A selection reads its receiver's saved environment; only an
             * unqualified proxy can expand to its defining argument. */
            AstNode *actual = node->kind == AST_NAME ? record_model_actual(node->symbol) : NULL;
            if (actual && !cgen_variable(g, node->symbol)) cgen_push_node(g, &stack, actual);
            else cgen_push_node(g, expressions, node);
        } else cgen_push_children(g, &stack, node);
    }
    ast_nodes_dispose(&stack);
}

static void record_dependency_captures(Generator *g, Routine *routine,
    RecordDependency *dependency, NodeStack *expressions)
{
    AstNode *name = dependency->name;
    AstNode *actual = record_model_actual(name->symbol);
    if (!dependency->module) dependency->module = cgen_module_instance(g, name->symbol);
    if (dependency->module) cgen_push_node(g, expressions, name);
    else if (cgen_variable(g, name->symbol)) (void)add_capture(g, routine, name->symbol, false);
    else if (actual) record_bound_expressions(g, actual, expressions);
    else (void)add_capture(g, routine, name->symbol, false);
}

static void record_layout_expressions(Generator *g, Routine *routine, ExpressionType type, AstNode *site, NodeStack *expressions)
{
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity)) {
        ExpressionType index = semantic_expression_type(g->context, type.identity->as.type_form.index);
        if (index.range) {
            record_bound_expressions(g, index.range->as.range.lower, expressions);
            record_bound_expressions(g, index.range->as.range.upper, expressions);
        }
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    }
    if (type.kind == TYPE_POINTER) {
        AstNode selected = {0};
        AstNode *collection = cgen_pointer_collection_site(g, type, site, &selected);
        cgen_push_node(g, expressions, collection == &selected ? selected.as.select.base : collection);
    }
    if (type.range) {
        record_bound_expressions(g, type.range->as.range.lower, expressions);
        record_bound_expressions(g, type.range->as.range.upper, expressions);
    }
    if (type.kind != TYPE_RECORD) return;
    RecordLayout *record = cgen_record_layout(g, type, site);
    if (!record) return;
    NodeStack records = {0};
    cgen_push_node(g, &records, record->definition->syntax);
    for (size_t i = 0; i < records.count && !g->failed; i++) {
        RecordLayout *current = cgen_record_layout(g,
            (ExpressionType){.kind = TYPE_RECORD, .identity = records.items[i]}, site);
        if (!current) break;
        for (Symbol *argument = cgen_record_argument(current, NULL); argument; argument = cgen_record_argument(current, argument)) {
            AstNode *actual = record_model_actual(argument);
            if (cgen_variable(g, argument)) (void)add_capture(g, routine, argument, false);
            else record_bound_expressions(g, actual, expressions);
        }
        for (RecordDependency *dependency = current->dependencies; dependency; dependency = dependency->next) {
            record_dependency_captures(g, routine, dependency, expressions);
            if (dependency->array) record_type_captures(g, routine, dependency->type, site);
        }
        if (current->definition->parameter && current->definition->variant) {
            record_bound_expressions(g, current->definition->variant->as.variant.tag, expressions);
        }
        if (current->definition->any || current->definition->parameter) {
            for (RecordAlternative *arm = current->definition->alternatives; arm; arm = arm->next) {
                size_t j = 0;
                while (j < records.count && records.items[j] != arm->shape) j++;
                if (j == records.count) cgen_push_node(g, &records, arm->shape);
            }
        }
        for (RecordField *field = current->fields; field; field = field->next) {
            AstNode *context = stored_record_context(g, field->component->name);
            if (context) cgen_push_node(g, expressions, context);
            ExpressionType field_type = field->component->type;
            if (!context && cgen_ctype(field_type) &&
                field_type.kind != TYPE_POINTER && field_type.kind != TYPE_COLLECTION) {
                /* Even manifest bounds can belong to a local opaque type.
                 * Capture the same inputs emitted by its descriptor. */
                AstNodes inputs = {0};
                AstNode *syntax = field->component->declaration->as.declaration.type;
                if (!cgen_scalar_context_arguments(g, syntax, &inputs)) g->failed = true;
                for (size_t j = 0; j < inputs.count && !g->failed; j++)
                    record_bound_expressions(g, inputs.items[j]->as.declaration.value, expressions);
                ast_nodes_dispose(&inputs);
            }
            if (!context && !field->component->is_constant && field->component->type.kind == TYPE_ARRAY) {
                TypeValue *arguments = cgen_array_type_values(g, field->component->declaration->as.declaration.type, routine, false);
                for (TypeValue *t = arguments; t; t = t->next)
                    record_bound_expressions(g, t->argument, expressions);
            }
            /* Constant fields also emit a pointer descriptor. Its collection
             * belongs to the defining scope even without a payload field. */
            ExpressionType element = field->array ? cgen_array_element_type(g, field->array) : field->component->type;
            if (!context && element.kind == TYPE_POINTER)
                record_layout_expressions(g, routine, element, field->component->name, expressions);
            if (field->component->is_constant) continue;
            if (field->machine_bits) {
                record_bound_expressions(g, field->machine_bits->as.range.lower, expressions);
                record_bound_expressions(g, field->machine_bits->as.range.upper, expressions);
            }
            for (ArrayLayout *a = field->array; a; a = a->child)
                if (a->dynamic) {
                    record_bound_expressions(g, a->lower_expression, expressions);
                    record_bound_expressions(g, a->upper_expression, expressions);
                    record_bound_expressions(g, a->index_receiver, expressions);
                }
            /* Outer dimensions are fresh; the saved element environment
             * supplies its own initializers and nested native fields. */
            if (context) continue;
            if (!field->array || element.kind != TYPE_RECORD) continue;
            AstNode *child = element.identity;
            size_t j = 0;
            while (j < records.count && records.items[j] != child) j++;
            if (j == records.count) cgen_push_node(g, &records, child);
        }
    }
    ast_nodes_dispose(&records);
}

static void pointer_type_dependencies(Generator *g, AstNode *syntax, NodeStack *expressions)
{
    AstNodes pending = {0}, seen = {0};
    cgen_push_node(g, &pending, syntax);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        if (node->kind == AST_FUNCTION_DECL && node->as.declaration.result) {
            cgen_push_node(g, &pending, node->as.declaration.result->as.declaration.names); continue;
        }
        if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) {
            AstNode *name = node->as.declaration.names;
            bool field = name && name->symbol && (name->symbol->scope->kind == SCOPE_RECORD ||
                name->symbol->scope->kind == SCOPE_VARIANT || name->symbol->scope->kind == SCOPE_MODULE);
            /* A field encountered inside a type has no standalone value.
             * Follow its type; actual aggregate operands retain their own
             * descriptor at the value boundary below. */
            cgen_push_node(g, &pending, field ? node->as.declaration.type : name);
            continue;
        }
        if (node->kind == AST_VARIANT) {
            for (AstNode *arm = node->as.variant.arms; arm; arm = arm->next)
                for (AstNode *field = arm->as.arm.body; field; field = field->next)
                    if (field->kind == AST_VAR_DECL || field->kind == AST_CONST_DECL || field->kind == AST_VARIANT)
                        cgen_push_node(g, &pending, field);
            continue;
        }
        ExpressionType type = semantic_expression_type(g->context, node);
        AstNode *shape = semantic_component_shape(g->context, node);
        /* Structured values already carry their descriptors. Their producer's
         * result syntax can name formals from an activation that has ended. */
        if (!type.denotes_type && (cgen_structured_type_value(type) || (shape && shape->kind == AST_MODULE_TYPE))) {
            cgen_push_node(g, expressions, node);
            continue;
        }
        AstNode *syntax = type.denotes_type ? node : semantic_value_type_syntax(node);
        size_t components;
        AstNode *owner;
        AstNode *stored = cgen_stored_record_receiver(g, syntax, &components, &owner);
        if (stored) { cgen_push_node(g, expressions, owner ? owner->as.select.base : stored); continue; }
        AstNode *selection = syntax ? cgen_module_type_selection(g, syntax) : NULL;
        if (selection) { cgen_push_node(g, expressions, selection->as.select.base); continue; }
        if (type.kind == TYPE_POINTER) {
            if (cgen_pointer_stored_expression(g, node)) continue;
            AstNode selected = {0};
            AstNode *collection = cgen_pointer_collection_site(g, type, node, &selected);
            cgen_push_node(g, expressions, collection == &selected ? selected.as.select.base : collection);
            continue;
        }
        bool visited = !shape;
        for (size_t i = 0; i < seen.count; i++) if (seen.items[i] == shape) visited = true;
        if (visited) continue;
        cgen_push_node(g, &seen, shape);
        if (shape->kind == AST_ARRAY_TYPE || shape->kind == AST_COLLECTION_TYPE)
            cgen_push_node(g, &pending, shape->as.type_form.element);
        /* A module value supplies its own field collections. Its constructor
         * dependencies are handled by module_definition_captures; a formal
         * module type must not capture an instance of itself. */
        else if (shape->kind == AST_RECORD_TYPE)
            for (AstNode *field = shape->as.type_form.members; field; field = field->next)
                if (field->kind == AST_VAR_DECL || field->kind == AST_CONST_DECL || field->kind == AST_VARIANT)
                    cgen_push_node(g, &pending, field);
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
}

typedef struct RecordModuleCaptures {
    Routine *routine;
    NodeStack *expressions;
} RecordModuleCaptures;

static bool record_module_captures(Generator *g, ModuleNamespace *module,
                                   const NodeStack *path, void *state)
{
    RecordModuleCaptures *captures = state;
    /* Constant payloads come from their initializer values; their native
     * constructors are not called by the containing record constructor. */
    for (size_t i = 0; i < path->count; i++)
        if (path->items[i]->symbol && path->items[i]->symbol->kind == SYMBOL_CONSTANT) return true;
    for (size_t i = 0; i < path->count; i++) {
        AstNode *context = stored_record_context(g, path->items[i]);
        if (context) { cgen_push_node(g, captures->expressions, context); return !g->failed; }
    }
    module_definition_captures(g, captures->routine, module->type, captures->expressions);
    AstNode *site = path->items[path->count - 1];
    if (module->initial.routine) routine_call_edge(g, captures->routine, module->initial.routine, site);
    if (module->final.routine) routine_call_edge(g, captures->routine, module->final.routine, site);
    return !g->failed;
}

/* Implicit inputs still need their declared pointer collection when the
 * callee freezes the signature. The marker itself is supplied by the caller. */
static void type_argument_captures(Generator *g, TypeValue *values, NodeStack *expressions)
{
    for (TypeValue *value = values; value; value = value->next) {
        if (!value->implicit) cgen_push_node(g, expressions, value->argument);
        if (value->type.kind == TYPE_POINTER)
            pointer_type_dependencies(g, value->type.identity, expressions);
    }
}

static void record_initializer_captures(Generator *g, Routine *routine, ExpressionType type, AstNode *site, NodeStack *expressions)
{
    /* Uncaptured local module arrays also need native visitor frame fields.
     * Discover the element type here, before frame layouts are frozen. */
    if (type.kind == TYPE_ARRAY) {
        ExpressionType element = type;
        NodeChain chain = {0};
        AstNode *syntax = NULL;
        while (element.kind == TYPE_ARRAY && node_chain_visit(&chain, element.identity)) {
            syntax = element.identity->as.type_form.element;
            element = semantic_expression_type(g->context, syntax);
        }
        if (element.kind == TYPE_OTHER && syntax) {
            AstNode *shape = semantic_component_shape(g->context, syntax);
            if (shape && shape->kind == AST_MODULE_TYPE) element.identity = shape;
        }
        ModuleNamespace *module = cgen_array_module_namespace(g, element);
        if (module) cgen_prepare_native_module(g, module);
    }
    AstNode *syntax = record_site_type(site);
    AstNode *scalar_receiver = cgen_ctype(type) ? cgen_type_component_receiver(syntax, "ItsType") : NULL;
    if (scalar_receiver) {
        cgen_push_node(g, expressions, scalar_receiver);
        pointer_type_dependencies(g, site, expressions);
        return;
    }
    AstNode *receiver = stored_record_context(g, site);
    if (receiver && (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD)) {
        cgen_push_node(g, expressions, receiver);
        ExpressionType element = type;
        while (element.kind == TYPE_ARRAY)
            element = semantic_expression_type(g->context, element.identity->as.type_form.element);
        RecordLayout *layout = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, site) : NULL;
        for (RecordCall *call = layout ? layout->calls : NULL; call; call = call->next) {
            Routine *callee = g->routines;
            while (callee && callee->symbol != call->name->symbol) callee = callee->next;
            if (callee) routine_call_edge(g, routine, callee, call->name);
        }
        return; /* The value already owns its type environment. */
    }
    bool inferred = site->kind == AST_CONST_DECL && !site->as.declaration.type;
    if (!inferred) pointer_type_dependencies(g, type.kind == TYPE_POINTER ? site : syntax ? syntax : type.identity, expressions);
    if (site->kind == AST_VAR_DECL || site->kind == AST_CONST_DECL) {
        TypeValue *arguments = cgen_array_type_values(g, site->as.declaration.type, routine, false);
        for (TypeValue *a = arguments; a; a = a->next) {
            if (a->definition_key && a->definition_receiver) {
                cgen_push_node(g, expressions, a->definition_receiver);
                continue;
            }
            if (a->selected_argument.kind == AST_SELECT) {
                cgen_push_node(g, expressions, a->selected_argument.as.select.base);
                continue;
            }
            Variable *snapshot = cgen_variable(g, a->proxy);
            if (snapshot && snapshot->argument_snapshot) (void)add_capture(g, routine, a->proxy, false);
            AggregateStorage *aggregate = cgen_aggregate_storage(g, a->proxy);
            if (aggregate && aggregate->argument_snapshot) (void)add_capture(g, routine, a->proxy, false);
            ModuleInstance *module = cgen_module_instance(g, a->proxy);
            if (module && module->argument_snapshot) (void)cgen_add_module_capture(g, routine, module);
        }
    }
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity))
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    if (type.kind != TYPE_RECORD) return;
    RecordLayout *record = cgen_record_layout(g, type, site);
    if (!record) return;
    if (site->kind != AST_CONST_DECL || site->as.declaration.type) {
        NodeStack path = {0};
        RecordModuleCaptures captures = {routine, expressions};
        (void)cgen_record_module_dependencies(g, record, &path, record_module_captures, &captures);
        ast_nodes_dispose(&path);
    }
    if (record->type_owner && record->type_owner != routine) return;
    /* An inferred value carries its saved type metadata. Copying it does not
     * evaluate the source environment's bounds, arguments or initializers. */
    if (site->kind == AST_CONST_DECL && !site->as.declaration.type) return;
    /* Constructing a descriptor also needs the constant components of
     * named types defined outside this routine. */
    record_type_captures(g, routine, type, site);
    record_layout_expressions(g, routine, type, site, expressions);
    for (RecordDependency *d = record->dependencies; d; d = d->next) {
        record_dependency_captures(g, routine, d, expressions);
        if (d->array) record_type_captures(g, routine, d->type, site);
        if (d->type.kind == TYPE_POINTER) pointer_type_dependencies(g, d->name, expressions);
    }
    for (RecordCall *c = record->calls; c; c = c->next) {
        Routine *callee = NULL;
        for (Routine *r = g->routines; r; r = r->next) if (r->symbol == c->name->symbol) callee = r;
        if (!callee) { cgen_error(g, c->name, "C generation cannot locate a record initializer function"); break; }
        routine_call_edge(g, routine, callee, c->name);
    }
}

/* Discover New's lexical dependencies without preparing a physical record
 * layout. Layout caches depend on the active argument-observation context. */
static void allocation_expressions(Generator *g, Routine *routine, AstNode *type, NodeStack *expressions)
{
    NodeStack pending = {0}, seen = {0};
    cgen_push_node(g, &pending, type);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        if (!node) continue;
        bool visited = false;
        for (size_t i = 0; i < seen.count; i++) visited |= seen.items[i] == node;
        if (visited) continue;
        cgen_push_node(g, &seen, node);
        if (g->checks) cgen_push_node(g, expressions, node->type_preconditions);
        for (AstNode *arg = node->type_arguments; arg; arg = arg->next) {
            record_bound_expressions(g, arg->as.declaration.value, expressions);
            cgen_push_node(g, &pending, arg->as.declaration.type);
        }
        if (node->kind == AST_MODULE_TYPE) {
            ModuleNamespace *module = cgen_module_namespace(g, node);
            if (!module) continue;
            /* A module input is checked against its saved type declaration.
             * Capture that interface's snapshots, never their initializers. */
            if (module->definition_key && module->definition_key->value)
                (void)add_capture(g, routine, module->definition_key->value->symbol, false);
            for (AstNode *arg = node->type_arguments; arg; arg = arg->next) {
                Symbol *symbol = cgen_module_argument_symbol(arg);
                ModuleInstance *value = cgen_module_instance(g, symbol);
                if (value) (void)cgen_add_module_capture(g, routine, value);
                else if (cgen_variable(g, symbol) || cgen_aggregate_storage(g, symbol))
                    (void)add_capture(g, routine, symbol, false);
            }
        } else if (node->kind == AST_ARRAY_TYPE) {
            cgen_push_node(g, &pending, node->as.type_form.index);
            cgen_push_node(g, &pending, node->as.type_form.element);
        } else if (node->kind == AST_RECORD_TYPE) {
            for (AstNode *field = node->as.type_form.members; field; field = field->next)
                cgen_push_node(g, &pending, field);
        } else if (node->kind == AST_VARIANT) {
            record_bound_expressions(g, node->as.variant.tag, expressions);
            for (AstNode *arm = node->as.variant.arms; arm; arm = arm->next)
                for (AstNode *field = arm->as.arm.body; field; field = field->next)
                    cgen_push_node(g, &pending, field);
        } else if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) {
            record_bound_expressions(g, node->as.declaration.value, expressions);
            record_bound_expressions(g, node->as.declaration.address, expressions);
            cgen_push_node(g, &pending, node->as.declaration.type);
        } else if (node->kind == AST_RANGE) {
            record_bound_expressions(g, node->as.range.lower, expressions);
            record_bound_expressions(g, node->as.range.upper, expressions);
        } else if (node->kind == AST_POINTER_TYPE) {
            pointer_type_dependencies(g, node, expressions);
        } else if (node->kind != AST_MODULE_TYPE) {
            AstNode *shape = semantic_component_shape(g->context, node);
            if (shape && shape != node) cgen_push_node(g, &pending, shape);
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
}

/* Capture factory imports before constructing a definition in this routine.
 * Resolve the receiver path symbolically; analysis must not execute calls. */
static void module_receiver_calls(Generator *g, Routine *r, ModuleNamespace *definition, AstNode *node)
{
    while (node) {
        AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
        Symbol *symbol = callee->symbol;
        if (callee->kind == AST_SELECT) {
            ModuleNamespace *owner = cgen_module_receiver_namespace(g, callee->as.select.base);
            Symbol *selected = owner ? (Symbol *)scope_find_local(owner->type->scope,
                callee->as.select.field, callee->as.select.length) : NULL;
            if (selected && cgen_module_original_symbol(selected) == cgen_module_original_symbol(symbol)) symbol = selected;
        }
        Routine *called = symbol && symbol->kind == SYMBOL_FUNCTION ? cgen_routine(g, symbol) : NULL;
        if (called) {
            bool stored = called->module && called->module == definition->definition_namespace;
            for (ModuleIntermediateReceiver *step = definition->intermediate_receivers; step && !stored; step = step->next)
                stored = step->module == called->module;
            routine_definition_call_edge(g, r, called, callee, stored ? definition : NULL);
        }
        if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_APPLY) node = node->as.apply.callee;
        else break;
    }
}

static void module_definition_calls(Generator *g, Routine *r, AstNode *type)
{
    ModuleNamespace *space = cgen_module_namespace(g, type);
    if (!space) return;
    Routine *activation = type->type_arguments ? cgen_storage_owner(g, cgen_module_argument_symbol(type->type_arguments)) :
        space->owner_receiver.instance ? space->owner_receiver.instance->owner : NULL;
    if (activation != r || (!type->type_arguments && !space->owner_receiver.instance)) return;
    module_receiver_calls(g, r, space, space->definition_receiver);
    for (ModuleIntermediateReceiver *step = space->intermediate_receivers; step; step = step->next)
        module_receiver_calls(g, r, space, step->receiver);
    module_receiver_calls(g, r, space, space->owner_expression);
}

static void array_layout_captures(Generator *g, NodeStack *expressions, ArrayLayout *layout);

static void module_definition_captures(Generator *g, Routine *r, AstNode *type, NodeStack *expressions)
{
    NodeStack types = {0}, visited = {0};
    cgen_push_node(g, &types, type);
    while (types.count && !g->failed) {
        AstNode *module = types.items[--types.count];
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i] == module) { seen = true; break; }
        if (seen) continue;
        cgen_push_node(g, &visited, module);
        /* Match module_definition: a caller does not elaborate a type whose
         * application snapshots belong to a different routine activation. */
        if (module->type_arguments && cgen_storage_owner(g, cgen_module_argument_symbol(module->type_arguments)) != r) continue;
        ModuleNamespace *defined = cgen_module_namespace(g, module);
        Symbol *prototype = defined ? cgen_module_definition_symbol(defined) : NULL;
        Routine *activation = defined && defined->owner_receiver.instance ? defined->owner_receiver.instance->owner :
            prototype ? cgen_storage_owner(g, prototype) : NULL;
        /* A locally declared prototype keeps its identity in the defining
         * activation. A saved owner supplies that identity from its frame. */
        if (defined && !defined->owner_receiver.instance && defined->definition_key && defined->definition_key->value)
            (void)add_capture(g, r, defined->definition_key->value->symbol, false);
        if (!module->type_arguments && activation && activation != r) continue;
        /* Definition preparation also elaborates enclosing type namespaces.
         * Capture their inputs when they belong to this activation. */
        ModuleNamespace *space = cgen_module_namespace(g, module);
        AstNode *component_source = space && !space->definition_receiver ?
            cgen_module_component_array(g, space->application) : NULL;
        ModuleNamespace *owners[] = {space ? cgen_module_identity_owner(g, cgen_module_definition_symbol(space)) : NULL,
            space ? space->qualifier_namespace : NULL};
        ModuleNamespace *retained = space && !space->definition_receiver ?
            cgen_module_component_definition(g, space->application) : NULL;
        for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
            ModuleNamespace *owner = owners[i];
            if (!owner || component_source) continue;
            if (retained && cgen_module_original_symbol(cgen_module_definition_symbol(owner)) ==
                cgen_module_original_symbol(cgen_module_definition_symbol(retained))) continue;
            AstNode *arguments = owner->type->type_arguments;
            Routine *activation = cgen_storage_owner(g, arguments ? cgen_module_argument_symbol(arguments) : cgen_module_definition_symbol(owner));
            if (activation == r || (!arguments && !activation)) cgen_push_node(g, &types, owner->type);
        }
        module_definition_calls(g, r, module);
        if (defined) {
            DefinitionPlan *plan = &defined->definition;
            for (size_t i = 0; i < plan->count; i++) {
                AstNode *input = plan->inputs[i].declaration;
                if (component_source && (plan->inputs[i].body || plan->inputs[i].exported)) continue;
                Variable *snapshot = i < plan->arguments ? cgen_variable(g, cgen_module_argument_symbol(input)) : NULL;
                if (snapshot && snapshot->owner != r) continue;
                cgen_push_node(g, expressions, i < plan->arguments ? input->as.declaration.value : input);
                if (i < plan->arguments) {
                    Symbol *symbol = cgen_module_argument_symbol(input);
                    AggregateStorage *aggregate = cgen_aggregate_storage(g, symbol);
                    if (aggregate && aggregate->owner == r)
                        array_layout_captures(g, expressions, &aggregate->layout);
                    ExpressionType type = cgen_prototype_value_type(g, input->as.declaration.type);
                    record_initializer_captures(g, r, type, input, expressions);
                    if (cgen_module_type_value(type)) {
                        cgen_push_node(g, &types, type.identity);
                        ModuleNamespace *child = cgen_module_namespace(g, type.identity);
                        if (child && child->initial.routine) routine_call_edge(g, r, child->initial.routine, input);
                    }
                }
            }
        }
        if (component_source) {
            cgen_push_node(g, expressions, component_source);
            continue;
        }
        for (AstNode *d = module->as.type_form.members; d; d = d->next) {
            if (d->kind == AST_TYPE_DECL && !d->as.declaration.parameters)
                cgen_push_node(g, expressions, d->as.declaration.pre);
            if (d->kind == AST_CONST_DECL) {
                cgen_push_node(g, expressions, d->as.declaration.value);
                record_initializer_captures(g, r, semantic_expression_type(g->context, d->as.declaration.names), d, expressions);
                cgen_record_constant_expressions(g, expressions, d->as.declaration.type);
            } else if (d->kind == AST_VAR_DECL && d->as.declaration.type) {
                AstNode *syntax = d->as.declaration.type;
                AstNode *body = syntax->kind == AST_MODULE_TYPE ? syntax : syntax->type_instance;
                if (body && body->kind == AST_MODULE_TYPE) cgen_push_node(g, &types, body);
            } else if (d->kind == AST_TYPE_DECL) {
                if (d->as.declaration.parameters) continue;
                if (d->as.declaration.type && d->as.declaration.type->kind == AST_MODULE_TYPE)
                    cgen_push_node(g, &types, d->as.declaration.type);
                else if (d->as.declaration.type && d->as.declaration.type->type_instance &&
                         d->as.declaration.type->type_instance->kind == AST_MODULE_TYPE)
                    cgen_push_node(g, &types, d->as.declaration.type->type_instance);
                else cgen_record_constant_expressions(g, expressions, d->as.declaration.type);
            }
        }
    }
    ast_nodes_dispose(&types);
    ast_nodes_dispose(&visited);
}

static void add_saved_module_receivers(Generator *g, Routine *routine, ModuleNamespace *module)
{
    if (module->owner_receiver.instance) (void)cgen_add_module_capture(g, routine, module->owner_receiver.instance);
    if (module->environment_receiver.instance) (void)cgen_add_module_capture(g, routine, module->environment_receiver.instance);
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next)
        if (step->saved.instance) (void)cgen_add_module_capture(g, routine, step->saved.instance);
}

static void array_layout_captures(Generator *g, NodeStack *expressions, ArrayLayout *layout)
{
    pointer_type_dependencies(g, layout->element_syntax ? layout->element_syntax : cgen_array_element_type(g, layout).identity, expressions);
    if (layout->type_receiver) {
        cgen_push_node(g, expressions, layout->type_owner ? layout->type_owner->as.select.base : layout->type_receiver);
        return;
    }
    for (; layout; layout = layout->child) {
        cgen_push_node(g, expressions, layout->lower_expression);
        cgen_push_node(g, expressions, layout->upper_expression);
        cgen_push_node(g, expressions, layout->index_receiver);
    }
}

/* A component can borrow an actual argument whose next link belongs to the
 * producer's argument list. Follow its expression, never that list tail. */
static void capture_expression(Generator *g, NodeStack *stack, NodeStack *copies, AstNode *expression)
{
    if (!expression || g->failed) return;
    if (expression->next) {
        AstNode *copy = malloc(sizeof(*copy));
        if (!copy) { cgen_error(g, expression, "out of memory while preparing a capture expression"); return; }
        /* Text and children stay borrowed; new constant caches belong to this root. */
        *copy = *expression; copy->next = NULL; copy->set_constants = NULL;
        if (!ast_nodes_push(copies, copy)) {
            free(copy); cgen_error(g, expression, "out of memory while retaining a capture expression"); return;
        }
        expression = copy;
    }
    cgen_push_node(g, stack, expression);
}

/* Keep imports needed for legality checks even when the body does not read
 * them. Constructors additionally bind the enclosing module's import list. */
static void analyze_import_references(Generator *g, Routine *r, ScopeImport *imports,
    bool reference_formals, bool machine_body)
{
    size_t imported_references = 0;
    for (ScopeImport *i = imports; i; i = i->next)
        if (!i->implicit && semantic_symbol_is_variable(i->symbol)) imported_references++;
    bool import_pairs = imported_references > 1;
    for (ScopeImport *i = imports; i; i = i->next) {
        Symbol *symbol = cgen_storage_symbol(i->symbol);
        if (!symbol || (!semantic_symbol_is_variable(symbol) &&
            !(machine_body && (symbol->kind == SYMBOL_CONSTANT || symbol->kind == SYMBOL_PARAMETER)))) continue;
        bool needed = machine_body || reference_formals || (import_pairs && !i->implicit);
        ModuleNamespace *self = cgen_module_self_namespace(g, i->symbol);
        if (self) { if (needed) (void)cgen_require_receiver(g, r, self); continue; }
        ModuleInstance *module = cgen_module_instance(g, i->symbol);
        if (module) {
            if (needed) (void)cgen_add_module_capture(g, r, module);
            continue;
        }
        if (cgen_module_storage(symbol)) {
            Variable *v = cgen_variable(g, i->symbol);
            AggregateStorage *a = cgen_aggregate_storage(g, i->symbol);
            if (needed) (void)cgen_require_receiver(g, r, v ? v->module : a ? a->module : NULL);
            continue;
        }
        if (cgen_storage_owner(g, symbol) == r) continue;
        AstNode *d = symbol->declaration;
        /* Reference and import-pair checks also need otherwise unused imports. */
        if (needed && d && d->as.declaration.names &&
            (cgen_ctype(semantic_expression_type(g->context, d->as.declaration.names)) ||
             semantic_expression_type(g->context, d->as.declaration.names).kind == TYPE_ARRAY ||
             semantic_expression_type(g->context, d->as.declaration.names).kind == TYPE_RECORD))
            (void)add_capture(g, r, symbol, (i->flags & AST_FLAG_VAR) != 0);
    }
}

/* Exporting arguments can be absent from the written scalar type syntax.
 * Retain their stored inputs for both parameter and result profiles. */
static void scalar_profile_captures(Generator *g, Routine *routine, Variable *value,
    AstNode *syntax, NodeStack *expressions, NodeStack *copies)
{
    /* ItsType already captures its saved receiver, not the producer recipe. */
    if (cgen_type_component_receiver(syntax, "ItsType") ||
        !semantic_scalar_exporting_module(g->context, syntax)) return;
    for (TypeValue *t = value && value->binding_bounds ? value->binding_bounds->types : NULL; t; t = t->next) {
        ModuleInstance *module = cgen_module_instance(g, t->proxy);
        if (t->definition_key && t->definition_receiver)
            capture_expression(g, expressions, copies, t->definition_receiver);
        else if (t->selected_argument.kind == AST_SELECT)
            capture_expression(g, expressions, copies, t->argument);
        else if (module) (void)cgen_add_module_capture(g, routine, module);
        else if (t->proxy && (cgen_variable(g, t->proxy) || cgen_aggregate_storage(g, t->proxy)))
            (void)add_capture(g, routine, t->proxy, false);
        else if (t->argument->kind != AST_ACTUAL)
            capture_expression(g, expressions, copies, t->argument);
    }
}

static void scalar_domain_captures(Generator *g, NodeStack *stack, AstNode *domain)
{
    ExpressionType type = semantic_expression_type(g->context, domain);
    if (!type.denotes_type || !type.range || domain->kind == AST_RANGE) return;
    AstNode *receiver = cgen_array_index_receiver(domain);
    AstNode *stored = cgen_type_component_receiver(domain, "ItsType");
    if (stored) cgen_push_node(g, stack, stored);
    else if (receiver && !semantic_expression_type(g->context, receiver).denotes_type)
        cgen_push_node(g, stack, receiver);
    else {
        cgen_push_node(g, stack, type.range->as.range.lower);
        cgen_push_node(g, stack, type.range->as.range.upper);
    }
}

/* Capture the saved owner only when this use elaborates the module type. */
static void stored_module_receiver_captures(Generator *g, Routine *routine,
    ModuleInstance *instance, AstNode *syntax)
{
    if (instance && cgen_module_place(g, instance).module->owner_receiver.instance &&
        !cgen_module_retained_type(g, syntax))
        add_saved_module_receivers(g, routine, cgen_module_place(g, instance).module);
}

static void stored_record_receiver_captures(Generator *g, AstNode *syntax,
    NodeStack *expressions)
{
    size_t components; AstNode *owner;
    AstNode *receiver = cgen_stored_record_receiver(g, syntax, &components, &owner);
    cgen_push_node(g, expressions, owner ? owner->as.select.base : receiver);
}

/* A synthesized selection is local; retain its compiler-owned base only. */
static void pointer_collection_captures(Generator *g, ExpressionType type,
    AstNode *site, NodeStack *expressions)
{
    AstNode selected = {0};
    AstNode *collection = cgen_pointer_collection_site(g, type, site, &selected);
    cgen_push_node(g, expressions, collection == &selected ? selected.as.select.base : collection);
}

static void definition_receiver_capture(Generator *g, Routine *routine,
    ModuleNamespace *definition, ModuleNamespace *receiver, AstNode *site)
{
    if (definition && definition->definition_owner_namespace) {
        if (receiver != definition->definition_owner_namespace)
            (void)cgen_add_receiver(g, &definition->definition_owner_namespace->receivers, receiver, site);
    } else (void)cgen_require_receiver(g, routine, receiver);
}

static void analyze_routine(Generator *g, Routine *r)
{
    for (Parameter *p = r->parameters; p; p = p->next)
        stored_module_receiver_captures(g, r, p->module, p->type_syntax);
    if (r->module_result)
        stored_module_receiver_captures(g, r, r->module_result,
            r->symbol->declaration->as.declaration.result->as.declaration.type);
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array && !p->array->layout.type_receiver) record_type_captures(g, r, cgen_array_element_type(g, &p->array->layout), p->name);
    if (r->array_result && !r->array_result->layout.type_receiver)
        record_type_captures(g, r, cgen_array_element_type(g, &r->array_result->layout), r->symbol->declaration);
    bool reference_formals = false;
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->module || (p->array ? p->array->reference : p->variable->reference)) {
            reference_formals = true;
        }
    AstNode *routine_body = r->symbol->definition->as.declaration.body;
    bool machine_body = routine_body && routine_body->kind == AST_ROUTINE_BODY && routine_body->as.routine.body &&
        routine_body->as.routine.body->kind == AST_CODE;
    analyze_import_references(g, r, r->symbol->declaration->scope->imports,
        reference_formals, machine_body);
    if (r->module && r == r->module->initial.routine &&
        r->symbol->declaration->scope != r->module->type->scope)
        analyze_import_references(g, r, r->module->type->scope->imports, false, false);
    NodeStack stack = {0}, expression_copies = {0};
    for (Parameter *p = r->parameters; p; p = p->next)
        scalar_profile_captures(g, r, p->variable, p->type_syntax, &stack, &expression_copies);
    if (r->result) scalar_profile_captures(g, r, r->result,
        r->symbol->declaration->as.declaration.result->as.declaration.type, &stack, &expression_copies);
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array) stored_record_receiver_captures(g, p->type_syntax, &stack);
    if (r->array_result)
        stored_record_receiver_captures(g,
            r->symbol->declaration->as.declaration.result->as.declaration.type, &stack);

    /* Entry checks and result descriptors need pointer type identities even
     * when a parameter is used only by a local type initializer. */
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->variable && p->variable->type.kind == TYPE_POINTER) {
            pointer_collection_captures(g, p->variable->type, p->name, &stack);
            cgen_pointer_collection_dependencies(g, p->name->symbol->declaration, &stack);
        }
    if (r->result_type.kind == TYPE_POINTER) {
        AstNode *result = r->symbol->declaration->as.declaration.result;
        pointer_collection_captures(g, r->result_type, result->as.declaration.names, &stack);
        cgen_pointer_collection_dependencies(g, r->symbol->declaration->as.declaration.result, &stack);
    }

    for (ModuleInstance *i = g->instances; i; i = i->next) {
        if (!i->array_symbol || i->array_symbol->kind == SYMBOL_CONSTANT) continue;
        bool field = i->array_symbol->scope->kind == SCOPE_MODULE && r->module &&
            i->array_symbol->scope->owner == r->module->type && r == r->module->initial.routine;
        if (i->owner != r && !field) continue;
        cgen_push_node(g, &stack, i->type_receiver);
        module_definition_captures(g, r, cgen_module_place(g, i).module->type, &stack);
        if (cgen_module_place(g, i).module->initial.routine) routine_call_edge(g, r, cgen_module_place(g, i).module->initial.routine, i->array_symbol->declaration);
        if (cgen_module_place(g, i).module->final.routine) routine_call_edge(g, r, cgen_module_place(g, i).module->final.routine, i->array_symbol->declaration);
    }
    if (r->symbol->declaration != r->symbol->definition) {
        AstNode *header = r->symbol->declaration->as.declaration.body;
        cgen_push_node(g, &stack, header->as.routine.pre);
        cgen_push_node(g, &stack, header->as.routine.post);
    }
    cgen_push_node(g, &stack, r->symbol->definition->as.declaration.body);
    for (Parameter *p = r->parameters; p; p = p->next) {
        AstNode *selection = p->module ? cgen_module_type_selection(g, p->type_syntax) : NULL;
        if (selection) cgen_push_node(g, &stack, selection->as.select.base);
        if (p->module) {
            pointer_type_dependencies(g, p->type_syntax, &stack);
            AstNode *qualifier = cgen_module_component_qualifier(g, p->type_syntax);
            if (qualifier) cgen_push_node(g, &stack, cgen_module_component_array(g, qualifier));
        }
    }
    if (r->module_result) {
        cgen_push_node(g, &stack, r->module_result->type_receiver);
        /* Match result definition emission even without optional checks. */
        if (!cgen_module_retained_type(g, r->symbol->declaration->as.declaration.result->as.declaration.type))
            module_definition_captures(g, r, cgen_module_place(g, r->module_result).module->type, &stack);
        if (r->module_result->type_receiver) {
            AstNode *syntax = r->symbol->declaration->as.declaration.result->as.declaration.type;
            while (syntax && syntax->kind == AST_APPLY) {
                cgen_push_node(g, &stack, syntax->as.apply.arguments);
                syntax = syntax->as.apply.callee;
            }
        }
        if (cgen_module_place(g, r->module_result).module->initial.routine)
            routine_call_edge(g, r, cgen_module_place(g, r->module_result).module->initial.routine,
                r->module_result->symbol->declaration->as.declaration.names);
    }
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->variable && cgen_runtime_scalar_range(g, p->variable->type)) {
            cgen_push_node(g, &stack, p->variable->type.range->as.range.lower);
            cgen_push_node(g, &stack, p->variable->type.range->as.range.upper);
        }
    if (g->context->has_type_preconditions && g->checks) {
        for (Parameter *p = r->parameters; p; p = p->next)
            cgen_record_constant_expressions(g, &stack, p->type_syntax);
        if (r->symbol->declaration->as.declaration.result)
            cgen_record_constant_expressions(g, &stack,
                r->symbol->declaration->as.declaration.result->as.declaration.type);
    }
    if (r->result && cgen_runtime_scalar_range(g, r->result->type)) {
        AstNode *receiver = cgen_type_component_receiver(
            r->symbol->declaration->as.declaration.result->as.declaration.type, "ItsType");
        if (receiver) cgen_push_node(g, &stack, receiver);
        else {
            cgen_push_node(g, &stack, r->result->type.range->as.range.lower);
            cgen_push_node(g, &stack, r->result->type.range->as.range.upper);
        }
    }
    /* Saved module results can elaborate these applications without checks.
     * Their lexical argument dependencies must still be available. */
    for (Parameter *p = r->parameters; p; p = p->next) {
        if (!p->module) continue;
        ModuleNamespace *context = p->module->declared_module;
        Symbol *prototype = cgen_module_context_identifier(context, cgen_module_type_identifier(p->type_syntax, NULL), NULL);
        NodeChain chain = {0};
        while (context && node_chain_visit(&chain, prototype) && !g->failed) {
            AstNode *arguments = context->type->type_arguments;
            Routine *activation = cgen_storage_owner(g, arguments ? cgen_module_argument_symbol(arguments) : cgen_module_definition_symbol(context));
            if (activation == r) cgen_push_node(g, &stack, context->type->type_preconditions);
            for (AstNode *a = context->type->type_arguments; a; a = a->next)
                if (cgen_storage_owner(g, cgen_module_argument_symbol(a)) == r)
                    cgen_push_node(g, &stack, a->as.declaration.value);
            context = cgen_module_identity_owner(g, prototype);
            prototype = context ? cgen_module_namespace_identifier(context, NULL) : NULL;
        }
    }
    if (r->module && r == r->module->initial.routine)
        for (AstNode *argument = r->module->type->type_arguments; argument; argument = argument->next)
            pointer_type_dependencies(g, argument->as.declaration.type, &stack);
    if (r->module && r == r->module->initial.routine)
        for (AstNode *d = r->module->type->as.type_form.members; d; d = d->next) {
            cgen_pointer_collection_dependencies(g, d, &stack);
            if (d->kind == AST_ASSERT || d->kind == AST_BIND_DECL) cgen_push_node(g, &stack, d);
            if (d->kind != AST_VAR_DECL) continue;
            cgen_push_node(g, &stack, d->as.declaration.value);
            ExpressionType field_type = semantic_expression_type(g->context, d->as.declaration.names);
            if (cgen_runtime_scalar_range(g, field_type))
                record_layout_expressions(g, r, field_type, d, &stack);
            cgen_record_constant_expressions(g, &stack, d->as.declaration.type);
            record_initializer_captures(g, r, semantic_expression_type(g->context, d->as.declaration.names), d, &stack);
            for (AstNode *name = d->as.declaration.names; name; name = name->next) {
                ModuleInstance *instance = cgen_module_instance(g, name->symbol);
                if (instance) cgen_push_node(g, &stack, instance->type_receiver);
                stored_module_receiver_captures(g, r, instance, d->as.declaration.type);
                if (instance && cgen_module_place(g, instance).module->initial.routine)
                    routine_call_edge(g, r, cgen_module_place(g, instance).module->initial.routine, name);
                AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
                if (!a) continue;
                for (TypeValue *t = a->types; t; t = t->next) cgen_push_node(g, &stack, t->argument);
                array_layout_captures(g, &stack, &a->layout);
            }
        }
    if (r->module && r == r->module->final.routine)
        for (ModuleInstance *i = g->instances; i; i = i->next)
            if (i->parent == r->module && !i->reference && cgen_module_place(g, i).module->final.routine)
                routine_call_edge(g, r, cgen_module_place(g, i).module->final.routine, i->symbol->declaration->as.declaration.names);
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array && !p->array->layout.type_receiver)
            type_argument_captures(g, p->array->types, &stack);
    if (r->array_result && !r->array_result->layout.type_receiver)
        type_argument_captures(g, r->array_result->types, &stack);
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array && p->array->record_type && !p->array->layout.type_receiver) {
            cgen_record_constant_expressions(g, &stack, p->type_syntax);
            record_initializer_captures(g, r, cgen_array_element_type(g, &p->array->layout), p->name, &stack);
        }
    if (r->array_result && r->array_result->record_type && !r->array_result->layout.type_receiver)
        cgen_record_constant_expressions(g, &stack, r->symbol->declaration->as.declaration.result->as.declaration.type);
    if (r->array_result && !r->array_result->layout.type_receiver)
        record_initializer_captures(g, r, cgen_array_element_type(g, &r->array_result->layout), r->symbol->declaration, &stack);
    /* Fixed dimensions can still contain pointers whose collection profile
     * belongs to the defining scope. Capture those inputs like dynamic bounds. */
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array) array_layout_captures(g, &stack, &p->array->layout);
    if (r->array_result)
        array_layout_captures(g, &stack, &r->array_result->layout);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        cgen_push_node(g, &stack, cgen_bound_counter_expression(g, n));
        Variable *type_parameter = cgen_scalar_type_parameter(g, n);
        if (type_parameter) {
            cgen_push_node(g, &stack, n->next);
            (void)add_capture(g, r, type_parameter->symbol, false);
            continue;
        }
        AstNode *standard = scalar_standard_callee(n);
        if (standard && n->kind == AST_APPLY) {
            AstNode *receiver = standard->symbol->standard_receiver;
            AstNode *saved = cgen_type_component_receiver(receiver, "ItsType");
            AstNode *base = saved ? saved : receiver;
            Variable *value = base && base->symbol ? cgen_variable(g, base->symbol) : NULL;
            ConstantValue lower, upper;
            if (cgen_scalar_receiver_call(g, receiver) ||
                (value && value->binding_bounds && value->binding_bounds->value_profile)) {
                cgen_push_node(g, &stack, n->next);
                cgen_push_node(g, &stack, n->as.apply.arguments);
                cgen_push_node(g, &stack, base);
                continue;
            }
            if (!receiver ||
                scalar_standard_bounds(standard, &lower, &upper, &g->context->diagnostics)) {
                /* Fixed intrinsic domains need arguments, not the value
                 * or call environment of a written receiver. */
                cgen_push_node(g, &stack, n->next);
                cgen_push_node(g, &stack, n->as.apply.arguments);
                continue;
            }
        }
        Variable *implicit = cgen_implicit_variable(g, n);
        if (implicit && implicit->owner != r) (void)add_capture(g, r, implicit->symbol, false);
        AstNode *receiver = standard ? standard->symbol->standard_receiver : NULL;
        if (receiver) {
            ExpressionType domain = semantic_expression_type(g->context, receiver);
            if (domain.range) {
                cgen_push_node(g, &stack, domain.range->as.range.lower);
                cgen_push_node(g, &stack, domain.range->as.range.upper);
            }
        }

        cgen_push_node(g, &stack, n->next);
        if ((n->kind == AST_ASSERT || n->kind == AST_PRECONDITION || n->kind == AST_POSTCONDITION) &&
            (!g->checks || !semantic_checking_enabled(n->scope))) continue;
        if (n->symbol && n->symbol->standard == STANDARD_COLLECTION_INPUT) {
            cgen_push_node(g, &stack, n->standard_argument);
            continue;
        }
        if (g->checks && n->kind == AST_APPLY) cgen_push_node(g, &stack, n->type_preconditions);
        if (n->kind == AST_DEREFERENCE) {
            AstNode *pointer = n->as.dereference.operand, selected = {0};
            AstNode *collection = cgen_pointer_collection_site(g, semantic_expression_type(g->context, pointer), pointer, &selected);
            if (!cgen_pointer_stored_expression(g, pointer))
                cgen_push_node(g, &stack, collection == &selected ? selected.as.select.base : collection);
        }
        if (n->kind == AST_SELECT && n->symbol && n->symbol->standard == STANDARD_COLLECTION_REF_COUNT) {
            cgen_push_node(g, &stack, n->as.select.base);
            continue; /* Metadata shares the object's existing binding. */
        }
        if (n->kind == AST_ASSIGN && cgen_module_type_identifier(
            cgen_module_value_type_syntax(g, n->as.assignment.target), n->scope))
            pointer_type_dependencies(g, n->as.assignment.target, &stack);
        if (n->kind == AST_BINARY && (n->as.binary.op == AST_EQUAL || n->as.binary.op == AST_NOT_EQUAL) &&
            cgen_module_type_identifier(cgen_module_value_type_syntax(g, n->as.binary.left), n->scope))
            pointer_type_dependencies(g, n->as.binary.left, &stack);
        if (n->kind == AST_NAME || n->kind == AST_SELECT || n->kind == AST_APPLY || n->kind == AST_DEREFERENCE) {
            ExpressionType value_type = semantic_expression_type(g->context, n);
            if (n->kind == AST_SELECT && n->symbol && n->symbol->standard == STANDARD_COLLECTION_NEW)
                pointer_type_dependencies(g, semantic_expression_type(g->context, n->as.select.base).identity, &stack);
            bool returned_profile = cgen_pointer_stored_expression(g, n);
            if (!returned_profile && value_type.kind == TYPE_POINTER && (!value_type.denotes_type ||
                    cgen_pointer_collection_binding(g, value_type)) &&
                !(n->symbol && n->symbol->standard == STANDARD_COLLECTION_NIL)) {
                pointer_collection_captures(g, value_type, n, &stack);
            }
        }
        if (constant_set_constructor(n))
            for (AstNode *item = n->as.apply.arguments; item; item = item->next)
                scalar_domain_captures(g, &stack, item);
        if (n->kind == AST_BINARY && (n->as.binary.op == AST_IN || n->as.binary.op == AST_NOT_IN))
            scalar_domain_captures(g, &stack, n->as.binary.right);

        if (n->kind == AST_SELECT && semantic_expression_type(g->context, n->as.select.base).denotes_type) {
            AstNode *qualifier = cgen_module_component_qualifier(g, n->as.select.base);
            if (qualifier) cgen_push_node(g, &stack, cgen_module_component_array(g, qualifier));
        }
        if (n->kind == AST_SELECT && semantic_expression_type(g->context, n->as.select.base).denotes_type) {
            AstNode *shape = semantic_component_shape(g->context, n->as.select.base);
            ModuleNamespace *module = shape ? cgen_module_namespace(g, shape) : NULL;
            if (module) add_saved_module_receivers(g, r, module);
        }
        if (n->kind == AST_MODULE_TYPE) {
            module_definition_captures(g, r, n, &stack);
            continue;
        }
        if (n->kind == AST_SELECT && (!strcmp(n->as.select.field, "first") || !strcmp(n->as.select.field, "last"))) {
            AstNode *base = n->as.select.base;
            AstNode *receiver = cgen_type_component_receiver(base, "ItsType");
            if (receiver) base = receiver;
            Variable *value = base->symbol ? cgen_variable(g, base->symbol) : NULL;
            AstNode *called = base->kind == AST_APPLY ? base->as.apply.callee : base;
            Routine *producer = called->symbol ? cgen_routine(g, called->symbol) : NULL;
            if (semantic_expression_type(g->context, base).range &&
                ((value && value->binding_bounds && value->binding_bounds->value_profile) ||
                (producer && producer->result && producer->result->binding_bounds))) {
                cgen_push_node(g, &stack, base);
                if (value) cgen_push_node(g, &stack, &value->binding_bounds->names[!strcmp(n->as.select.field, "last")]);
                continue;
            }
        }
        if (n->kind == AST_NAME && n->symbol) {
            Variable *value = cgen_variable(g, n->symbol);
            ScalarBindingBounds *binding = value ? value->binding_bounds : cgen_scalar_binding_bounds(g, n->symbol);
            if (binding) {
                if (g->checks || binding->value_profile || binding->range) {
                    for (TypeValue *t = binding->types; t; t = t->next)
                        cgen_push_node(g, &stack, &t->constant_name);
                    if (!binding->value_profile || binding->values[0]) {
                        cgen_push_node(g, &stack, &binding->names[0]);
                        cgen_push_node(g, &stack, &binding->names[1]);
                    }
                }
            } else if ((n->symbol->kind == SYMBOL_VARIABLE || n->symbol->kind == SYMBOL_PARAMETER) &&
                (!n->symbol->declaration || n->symbol->declaration->kind != AST_FOR)) {
                ExpressionType scalar = semantic_expression_type(g->context, n);
                if (cgen_ctype(scalar) && cgen_runtime_scalar_range(g, scalar)) {
                    cgen_push_node(g, &stack, scalar.range->as.range.lower);
                    cgen_push_node(g, &stack, scalar.range->as.range.upper);
                }
            }
        }
        if (n->kind == AST_FOR)
            scalar_domain_captures(g, &stack, n->as.for_stmt.generator);
        if (n->kind == AST_TYPE_DECL) {
            AstNode *type = n->as.declaration.type;
            if (n->as.declaration.parameters) continue;
            cgen_push_node(g, &stack, n->type_preconditions);
            if (type && type->kind == AST_MODULE_TYPE)
                module_definition_captures(g, r, type, &stack);
            else if (type && type->type_instance && type->type_instance->kind == AST_MODULE_TYPE)
                module_definition_captures(g, r, type->type_instance, &stack);
            cgen_record_constant_expressions(g, &stack, n->as.declaration.type);
            ExpressionType scalar = semantic_expression_type(g->context, n->as.declaration.names);
            PointerCollection *pointer = cgen_pointer_collection_binding(g, scalar);
            cgen_pointer_collection_dependencies(g, n, &stack);
            if (pointer && pointer->declaration != n) {
                pointer_collection_captures(g, scalar, n->as.declaration.names, &stack);
            }
            AstNode *scalar_receiver = cgen_type_component_receiver(type, "ItsType");
            if (cgen_ctype(scalar) && scalar_receiver) cgen_push_node(g, &stack, scalar_receiver);
            else if (cgen_ctype(scalar) && cgen_runtime_scalar_range(g, scalar)) {
                cgen_push_node(g, &stack, scalar.range->as.range.lower);
                cgen_push_node(g, &stack, scalar.range->as.range.upper);
            }
            continue;
        }
        if (n->kind == AST_APPLY && n->as.apply.callee->symbol &&
            n->as.apply.callee->symbol->kind == SYMBOL_CONVERTER) {
            AstNode *callee = n->as.apply.callee;
            if (callee->symbol->declaration->as.converter.source_type->kind == AST_SYMBOL) {
                cgen_push_node(g, &stack, callee);
                AstNode *addressed = n->as.apply.arguments;
                if (addressed && addressed->kind == AST_SELECT) cgen_push_node(g, &stack, addressed->as.select.base);
                record_layout_expressions(g, r, semantic_expression_type(g->context,
                    callee->symbol->declaration->as.converter.target_type), n, &stack);
                continue;
            }
            if (callee->kind != AST_SELECT || semantic_expression_type(g->context, callee->as.select.base).denotes_type) {
                AstNode *decl = callee->symbol->declaration;
                record_layout_expressions(g, r, semantic_expression_type(g->context, decl->as.converter.source_type), n, &stack);
                record_layout_expressions(g, r, semantic_expression_type(g->context, decl->as.converter.target_type), n, &stack);
            }
        }
        if (n->kind == AST_APPLY && n->type_instance && n->type_instance->kind == AST_MODULE_TYPE)
            module_definition_captures(g, r, n->type_instance, &stack);
        /* New elaborates its concrete object type at this call site. Calls
         * in bounds and initializers need the ordinary capture ABI too. */
        if (n->kind == AST_APPLY && n->allocation_type && n->allocation_type->kind != AST_MODULE_TYPE)
            allocation_expressions(g, r, n->allocation_type, &stack);
        if (n->kind == AST_PROCEDURE_DECL || n->kind == AST_FUNCTION_DECL ||
            n->kind == AST_IMPORT || n->kind == AST_EXPORTS) continue;
        if (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL)
            record_initializer_captures(g, r, semantic_expression_type(g->context, n->as.declaration.names), n, &stack);
        if (n->kind == AST_VAR_DECL)
            for (AstNode *name = n->as.declaration.names; name; name = name->next) {
                ModuleInstance *instance = cgen_module_instance(g, name->symbol);
                if (!instance) continue;
                cgen_push_node(g, &stack, instance->type_receiver);
                stored_module_receiver_captures(g, r, instance, n->as.declaration.type);
                if (cgen_module_place(g, instance).module->initial.routine) routine_call_edge(g, r, cgen_module_place(g, instance).module->initial.routine, name);
                if (cgen_module_place(g, instance).module->final.routine) routine_call_edge(g, r, cgen_module_place(g, instance).module->final.routine, name);
            }
        if (n->kind == AST_SELECT && semantic_expression_type(g->context, n->as.select.base).kind == TYPE_RECORD) {
            if (cgen_runtime_record_constant(g, n)) {
                ExpressionType receiver = semantic_expression_type(g->context, n->as.select.base);
                AstNode *shape = semantic_component_shape(g->context, n->as.select.base);
                if (shape && shape->kind == AST_RECORD_TYPE) receiver.identity = shape;
                RecordLayout *record = cgen_record_layout(g, receiver, n);
                if (record && !receiver.denotes_type &&
                    (cgen_record_has_environment(g, record) || record->dynamic || cgen_record_value_environment(g, n->as.select.base)))
                    cgen_push_node(g, &stack, n->as.select.base);
                else (void)add_capture(g, r, n->symbol, false);
                continue;
            }
            cgen_push_node(g, &stack, n->as.select.base);
            continue;
        }
        if (n->kind == AST_SELECT && (!strcmp(n->as.select.field, "first") || !strcmp(n->as.select.field, "last"))) {
            AstNode *receiver = cgen_array_index_receiver(n->as.select.base);
            if (receiver && !semantic_expression_type(g->context, receiver).denotes_type) {
                cgen_push_node(g, &stack, receiver);
                continue;
            }
        }
        if (cgen_string_length_selection(n)) {
            if (constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                constant_evaluate(n, &g->context->diagnostics).kind == CONSTANT_INTEGER) continue;
            bool literal;
            AstNode *argument = n->standard_argument ? n->standard_argument :
                semantic_string_length(n->as.select.base, &literal, NULL);
            ExpressionType receiver = semantic_expression_type(g->context, n->as.select.base);
            cgen_push_node(g, &stack, receiver.kind == TYPE_ARRAY && !receiver.denotes_type ? n->as.select.base : argument);
            continue;
        }
        if (n->kind == AST_SELECT && semantic_expression_type(g->context, n->as.select.base).kind == TYPE_ARRAY &&
            n->symbol && (n->symbol->kind == SYMBOL_CONSTANT || n->symbol->standard == STANDARD_STRING_LENGTH)) {
            cgen_push_node(g, &stack, n->as.select.base);
            continue;
        }
        if ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol) {
            ModuleNamespace *definition = cgen_definition_context(g, r, n);
            ModuleNamespace *self = cgen_module_self_namespace(g, n->symbol);
            if (self) (void)cgen_require_receiver(g, r, self);
            ModuleInstance *instance = cgen_module_instance(g, n->symbol);
            if (instance) {
                if (n->kind == AST_SELECT && n->symbol->kind == SYMBOL_CONSTANT &&
                    !semantic_expression_type(g->context, n->as.select.base).denotes_type) {
                    cgen_push_node(g, &stack, n->as.select.base);
                    continue;
                }
                if (n->kind == AST_NAME && instance->parent && instance->parent == r->module)
                    r->needs_receiver = true;
                if (n->kind == AST_NAME || !instance->parent) {
                    if (definition && !cgen_definition_owns(definition, instance->symbol))
                        (void)cgen_retain_module_capture(g, definition->definition_namespace, instance);
                    else (void)cgen_add_module_capture(g, r, instance);
                }
            }
            Variable *field = cgen_variable(g, n->symbol);
            if (field && field->module && n->kind == AST_NAME)
                definition_receiver_capture(g, r, definition, field->module, n);
            AggregateStorage *aggregate = cgen_aggregate_storage(g, n->symbol);
            if (aggregate && aggregate->module && n->kind == AST_NAME)
                definition_receiver_capture(g, r, definition, aggregate->module, n);
            if (n->kind == AST_SELECT && n->symbol->kind == SYMBOL_CONSTANT &&
                ((!semantic_expression_type(g->context, n->as.select.base).denotes_type &&
                  semantic_component_shape(g->context, n->as.select.base) &&
                  semantic_component_shape(g->context, n->as.select.base)->kind == AST_MODULE_TYPE) ||
                 cgen_module_retained_type(g, n->as.select.base))) {
                /* The selected instance supplies this value and its frozen
                 * descriptors. Do not also capture the caller's activation. */
                cgen_push_node(g, &stack, n->as.select.base);
                continue;
            }
            size_t components;
            AstNode *owner;
            AstNode *type_source = n->symbol->kind == SYMBOL_TYPE &&
                (semantic_expression_type(g->context, n).kind == TYPE_ARRAY ||
                 semantic_expression_type(g->context, n).kind == TYPE_RECORD) ?
                cgen_stored_type_receiver(g, n, &components, &owner) : NULL;
            if (type_source) { cgen_push_node(g, &stack, owner ? owner->as.select.base : type_source); continue; }
            Routine *typed_result = cgen_routine(g, n->symbol);
            if (!typed_result || !typed_result->array_result || !typed_result->array_result->layout.type_receiver)
                record_type_captures(g, r, semantic_expression_type(g->context, n), n);
            Variable *provided = definition ? cgen_module_formal_variable(g, definition->definition_owner_namespace, n->symbol) : NULL;
            ModuleNamespace *provider = definition ? definition->definition_owner_namespace : NULL;
            if (!provided && definition) {
                provider = definition->definition_namespace;
                provided = cgen_module_formal_variable(g, provider, n->symbol);
            }
            for (ModuleIntermediateReceiver *step = definition ? definition->intermediate_receivers : NULL;
                !provided && step; step = step->next) {
                provider = step->module;
                provided = cgen_module_formal_variable(g, provider, n->symbol);
            }
            /* A component-derived body reads enclosing formals from its
             * saved definition, not the producer's original argument recipe. */
            ModuleNamespace *context = definition ? definition : r->module;
            for (ModuleCapture *c = context && cgen_module_component_qualifier(g, context->application) ?
                context->type_captures : NULL;
                !provided && c; c = c->next) {
                provider = cgen_module_place(g, c->instance).module;
                provided = cgen_module_formal_variable(g, provider, n->symbol);
            }
            if (provided) {
                (void)cgen_retain_capture(g, provider, provided->symbol, false);
                if (definition) (void)cgen_retain_capture(g, definition, provided->symbol, false);
                else (void)add_capture(g, r, n->symbol, false);
                continue;
            }
            if (definition && n->symbol->kind == SYMBOL_CONSTANT && !cgen_module_storage(cgen_storage_symbol(n->symbol)) &&
                constant_evaluate(n, &g->context->diagnostics).kind == CONSTANT_UNKNOWN &&
                cgen_module_owner_supplies(g, definition, cgen_storage_symbol(n->symbol))) {
                (void)cgen_retain_capture(g, definition, cgen_storage_symbol(n->symbol), false);
                continue;
            }
            /* Retained values supply their snapshots, not their old recipes. */
            if (n->symbol->kind == SYMBOL_CONSTANT && n->symbol->standard == STANDARD_COMPONENT &&
                !n->symbol->constant_origin && !cgen_variable(g, n->symbol) && !aggregate && !instance && n->symbol->declaration &&
                n->symbol->declaration->kind == AST_CONST_DECL) {
                capture_expression(g, &stack, &expression_copies, n->symbol->declaration->as.declaration.value);
                continue;
            }
            Routine *callee = cgen_routine(g, n->symbol);
            if (callee) routine_call_edge(g, r, callee, n);
            Symbol *symbol = cgen_scalar_binding_bounds(g, n->symbol) ? n->symbol : cgen_storage_symbol(n->symbol);
            if (symbol && (semantic_symbol_is_variable(symbol) || symbol->kind == SYMBOL_CONSTANT ||
                           symbol->kind == SYMBOL_PARAMETER || (symbol->declaration &&
                           symbol->declaration->kind == AST_DISCRIMINANT)) && !cgen_module_storage(symbol) &&
                cgen_storage_owner(g, symbol) != r && (cgen_ctype(semantic_expression_type(g->context, n)) ||
                semantic_expression_type(g->context, n).kind == TYPE_ARRAY ||
                semantic_expression_type(g->context, n).kind == TYPE_RECORD)) {
                ConstantValue value = constant_evaluate(n, &g->context->diagnostics);
                ExpressionType captured_type = semantic_expression_type(g->context, n);
                bool metadata = (captured_type.kind == TYPE_RECORD &&
                    cgen_record_has_environment(g, cgen_record_layout(g, captured_type, n))) ||
                    (aggregate && aggregate->argument_snapshot);
                if (value.kind == CONSTANT_UNKNOWN || metadata) {
                    bool writable = false;
                    for (ScopeImport *i = r->symbol->declaration->scope->imports; i; i = i->next)
                        if ((cgen_scalar_binding_bounds(g, i->symbol) ? i->symbol : cgen_storage_symbol(i->symbol)) == symbol &&
                            (i->flags & AST_FLAG_VAR)) writable = true;
                    if (definition && !cgen_definition_owns(definition, symbol) && !cgen_module_identity_supplies(g, definition, symbol))
                        (void)cgen_retain_capture(g, definition->definition_namespace, symbol, writable);
                    else (void)add_capture(g, r, symbol, writable);
                }
            }
        }
        cgen_push_children(g, &stack, n);
    }
    ast_nodes_dispose(&stack);
    for (size_t i = 0; i < expression_copies.count; i++) {
        ast_release_constant_data(expression_copies.items[i]); free(expression_copies.items[i]);
    }
    ast_nodes_dispose(&expression_copies);
}

/* A projected type can still name the original owner's argument aliases.
 * The current enclosing instance already retains the corresponding formals. */
static bool module_supplies_type_capture(Generator *g, ModuleNamespace *owner, ModuleNamespace *type, Symbol *symbol)
{
    for (ModuleCapture *c = type->type_captures; c; c = c->next)
        if (cgen_module_environment_supplies(g, cgen_module_place(g, c->instance).module, symbol)) return true;
    if (symbol->type_formal && cgen_module_type_argument(owner->type, symbol->type_formal)) return true;
    Symbol *source = cgen_storage_symbol(symbol);
    for (Capture *c = type->environment; c; c = c->next) {
        if (!c->symbol->type_formal || !cgen_module_type_argument(owner->type, c->symbol->type_formal)) continue;
        if (cgen_storage_symbol(c->symbol) == source) return true;
        AstNode *d = c->symbol->declaration;
        AstNode *value = d && d->kind == AST_CONST_DECL ? d->as.declaration.value : NULL;
        if (value && value->kind == AST_NAME && cgen_storage_symbol(value->symbol) == source) return true;
    }
    return false;
}

static bool module_type_captures(Generator *g, ModuleNamespace *module)
{
    bool changed = false;
    for (AstNode *d = module->type->as.type_form.members; d && !g->failed; d = d->next) {
        if (d->kind != AST_TYPE_DECL || !d->as.declaration.type) continue;
        AstNode *shape = semantic_component_shape(g->context, d->as.declaration.names);
        if (!shape || shape->kind != AST_MODULE_TYPE) continue;
        ModuleNamespace *target = cgen_module_namespace(g, shape);
        for (Capture *c = target ? target->environment : NULL; c; c = c->next)
            if (!cgen_module_owner_supplies(g, target, c->symbol) &&
                !module_supplies_type_capture(g, module, target, c->symbol))
                changed |= cgen_retain_capture(g, module, c->symbol, c->writable);
        for (ModuleCapture *c = target ? target->environment_modules : NULL; c; c = c->next)
            changed |= cgen_retain_module_capture(g, module, c->instance);
        for (ModuleCapture *c = target ? target->type_captures : NULL; c; c = c->next) {
            if (!cgen_module_saved_receiver(target, c->instance)) continue;
            ModuleCapture *saved = module->type_captures;
            while (saved && saved->instance != c->instance) saved = saved->next;
            if (!saved) {
                saved = malloc(sizeof(*saved));
                if (!saved) { cgen_error(g, d, "out of memory while retaining an imported type receiver"); break; }
                *saved = (ModuleCapture){.instance = c->instance, .next = module->type_captures};
                module->type_captures = saved; changed = true;
            }
            if (module->initial.routine) changed |= cgen_add_module_capture(g, module->initial.routine, c->instance);
        }
        AstNode *selection = cgen_module_type_selection(g, d->as.declaration.type);
        if (selection) {
            AstNode *base = selection->as.select.base;
            while (base->kind == AST_SELECT) base = base->as.select.base;
            ModuleInstance *instance = cgen_module_instance(g, base->symbol);
            if (!instance) continue;
            if (instance->parent) {
                if (instance->parent != module && !cgen_fixed_entry(g, instance->parent))
                    changed |= cgen_add_receiver(g, &module->receivers, instance->parent, d);
            } else {
                ModuleCapture *capture = module->type_captures;
                while (capture && capture->instance != instance) capture = capture->next;
                if (!capture) {
                    capture = malloc(sizeof(*capture));
                    if (!capture) { cgen_error(g, d, "out of memory while retaining a module type environment"); break; }
                    *capture = (ModuleCapture){.instance = instance, .next = module->type_captures};
                    module->type_captures = capture;
                    changed = true;
                }
                AstNode *declaration = instance->symbol ? instance->symbol->declaration : NULL;
                if (!cgen_module_saved_receiver(module, instance) && declaration &&
                    (declaration->kind == AST_CONST_DECL ||
                     (declaration->kind == AST_PARAMETER &&
                      !(declaration->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)))))
                    changed |= cgen_retain_module_capture(g, module, instance);
                if (module->initial.routine)
                    changed |= cgen_add_module_capture(g, module->initial.routine, instance);
            }
        } else {
            ModuleNamespace *target = cgen_module_namespace(g, shape);
            for (ReceiverCapture *c = target ? target->receivers : NULL; c; c = c->next)
                if (c->module != module && !cgen_fixed_entry(g, c->module))
                    changed |= cgen_add_receiver(g, &module->receivers, c->module, d);
        }
    }
    return changed;
}

void cgen_prepare_capture_storage(Generator *g, Capture *c)
{
    if (c->symbol->standard == STANDARD_COLLECTION_INPUT) return;
    AggregateStorage *existing_array = cgen_aggregate_storage(g, c->symbol);
    if (cgen_variable(g, c->symbol) || existing_array) return;
    AstNode *d = c->symbol->declaration;
    AstNode *name = d->kind == AST_FOR ? d->as.for_stmt.name :
        d->kind == AST_BINDING || d->kind == AST_DISCRIMINANT ? d->as.binding.name : d->as.declaration.names;
    while (name && name->symbol != c->symbol) name = name->next;
    AstNode argument_name = {0};
    /* Projected formals borrow their source name rather than declaring it. */
    if (!name && d->kind == AST_CONST_DECL && (d->argument_scope || c->symbol->type_formal)) {
        argument_name = (AstNode){.kind = AST_NAME, .symbol = c->symbol, .scope = c->symbol->scope, .span = d->span};
        name = &argument_name;
    }
    if (!name) { cgen_error(g, d, "C generation cannot locate a captured declaration"); return; }
    ExpressionType t = cgen_prototype_value_type(g, name);
    if (d->kind == AST_CONST_DECL && d->argument_scope && cgen_module_type_value(t)) {
        if (cgen_module_instance(g, c->symbol)) return;
        /* The immutable input retains the completed value's frame. Its
         * declared domain is checked separately by the definition plan. */
        ModuleNamespace *declared = cgen_module_namespace(g, t.identity);
        if (!declared) { cgen_error(g, name, "prototype input has no prepared module type"); return; }
        ModuleNamespace *module = cgen_module_receiver_namespace(g, d->as.declaration.value);
        if (!module) module = declared;
        module->record_component = true;
        ModuleInstance *value = calloc(1, sizeof(*value));
        if (!value) { cgen_error(g, name, "out of memory while preparing a module input"); return; }
        *value = (ModuleInstance){.symbol = c->symbol, .module = module, .declared_module = module,
            .constant_type = declared,
            .reference = true, .shared_binding = true, .argument_snapshot = true,
            .owner = cgen_storage_owner(g, c->symbol), .id = ++g->serial, .next = g->instances};
        g->instances = value;
        return;
    }
    if (d->kind == AST_CONST_DECL && d->argument_scope && cgen_ctype(t)) {
        (void)cgen_prepare_argument_snapshot(g, c->symbol, d->as.declaration.value, t,
            cgen_storage_unsigned(g, t, name), cgen_storage_owner(g, c->symbol), true);
        return;
    }
    if (t.kind == TYPE_ARRAY || t.kind == TYPE_RECORD) {
        AggregateStorage *a = calloc(1, sizeof(*a));
        if (!a) { cgen_error(g, name, "out of memory while preparing captured array storage"); return; }
        *a = (AggregateStorage){.symbol = c->symbol, .id = ++g->serial, .captured = true,
                            .readonly = d->kind == AST_CONST_DECL || ((d->kind == AST_BINDING || d->kind == AST_DISCRIMINANT) && !(d->flags & AST_FLAG_VAR)),
                            .binding = d->kind == AST_BINDING || d->kind == AST_DISCRIMINANT,
                            .reference = d->kind == AST_BINDING || d->kind == AST_DISCRIMINANT,
                            .owner = cgen_storage_owner(g, c->symbol), .next = g->aggregates};
        g->aggregates = a;
        a->argument_snapshot = d->kind == AST_CONST_DECL && d->argument_scope;
        if (a->argument_snapshot) a->shared_binding = a->id;
        a->types = cgen_array_type_values(g, d->kind == AST_DISCRIMINANT ? semantic_discriminant_type(g->context, d) :
            d->kind == AST_BINDING ? d->as.binding.value :
            d->as.declaration.type ? d->as.declaration.type : d->as.declaration.value, a->owner, false);
        if (t.kind == TYPE_RECORD) {
            AstNode *shape = semantic_component_shape(g->context, name);
            if (shape && shape->kind == AST_RECORD_TYPE) t.identity = shape;
            a->layout = cgen_record_storage_layout(g, t, name);
        }
        else (void)cgen_array_layout(g, t, name, &a->layout);
        a->declared_element = cgen_array_element_type(g, &a->layout);
        RecordLayout *record = cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD ?
            cgen_record_layout(g, cgen_array_element_type(g, &a->layout), name) : NULL;
        /* Pointer arrays retain their collection descriptor across captures.
         * Record constants and module array snapshots copy their source type
         * descriptor in record_type_binding, even for a fixed native layout.
         * Prepare the slot before module frames and signatures are emitted. */
        if (cgen_runtime_aggregate(g, a) || cgen_array_element_type(g, &a->layout).kind == TYPE_POINTER ||
            (d->kind == AST_CONST_DECL && cgen_array_module_namespace(g, a->declared_element)) || (record &&
            (cgen_record_has_environment(g, record) || cgen_record_value_environment(g, name) ||
             (d->kind == AST_CONST_DECL && !d->as.declaration.type))))
            a->record_type = a->id;
        if (a->binding) {
            AstNode *value = d->as.binding.value;
            /* A captured scalar array can retain prototype inputs too.
             * Reserve its type slot before any capture signature is emitted. */
            if (a->types || cgen_record_value_environment(g, value)) a->record_type = a->id;
            if (cgen_aggregate_field_selection(g, value)) {
                a->record_type = a->id;
                a->types = NULL; /* Field views carry frozen dimensions and record metadata. */
            }
            if (cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD) {
                a->record_type = a->id;
                a->payload_type = ++g->serial;
            }
            AstNode *source = d->as.binding.value;
            while (source->kind == AST_APPLY) source = source->as.apply.callee;
            AggregateStorage *target = cgen_aggregate_storage(g, source->symbol);
            a->value_parameter = target && target->value_parameter &&
                (d->kind != AST_DISCRIMINANT || (d->flags & AST_FLAG_BOUND));
        }
        if (a->record_type) g->uses_record_runtime = true;
        return;
    }
    bool is_unsigned = cgen_inferred_constant_representation(g, d) ?
        cgen_expression_unsigned(g, d->as.declaration.value) :
        d->kind == AST_FOR ? cgen_expression_unsigned(g, name) : cgen_storage_unsigned(g, t, name);
    Variable *v = calloc(1, sizeof(*v));
    if (!v) { cgen_error(g, name, "out of memory while preparing captured storage"); return; }
    *v = (Variable){.symbol = c->symbol, .type = t, .id = ++g->serial,
                    .is_unsigned = is_unsigned, .captured = true, .track_initialization = true,
                    .reference = d->kind == AST_BINDING && (d->as.binding.value->kind == AST_APPLY ||
                        d->as.binding.value->kind == AST_SELECT || cgen_collection_access_node(g, d->as.binding.value)),
                    .readonly = d->kind == AST_BINDING && !(d->flags & AST_FLAG_VAR),
                    .owner = cgen_storage_owner(g, c->symbol), .next = g->variables};
    g->variables = v;
}

static void prepare_module_signature_context(Generator *g, Routine *r,
    ModuleNamespace *context, AstNode *syntax)
{
    /* Retain the externally visible contract even when this routine is defined
     * inside an exporting module, where some aliases can expand transparently. */
    if (!context || cgen_module_type_selection(g, syntax) || cgen_module_component_qualifier(g, syntax)) return;
    Symbol *prototype = cgen_module_context_identifier(context, cgen_module_type_identifier(syntax, NULL), NULL);
    NodeChain chain = {0};
    while (context && node_chain_visit(&chain, prototype) && !g->failed) {
        AstNode *parameters = prototype->declaration->as.declaration.parameters;
        for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
            for (AstNode *name = group->as.declaration.names; name; name = name->next) {
                AstNode *argument = cgen_module_type_argument(context->type, name->symbol);
                Symbol *symbol = argument ? cgen_module_argument_symbol(argument) : NULL;
                ModuleInstance *module = cgen_module_instance(g, symbol);
                if (module) (void)cgen_add_module_capture(g, r, module);
                else if (symbol && (cgen_variable(g, symbol) || cgen_aggregate_storage(g, symbol)))
                    (void)add_capture(g, r, symbol, false);
            }
        if (!cgen_module_identity_owner(g, prototype)) {
            DefinitionKey *key = context->definition_key;
            if (key && key->value) (void)add_capture(g, r, key->value->symbol, false);
        }
        context = cgen_module_identity_owner(g, prototype);
        prototype = context ? cgen_module_namespace_identifier(context, NULL) : NULL;
    }
}

/* Scalar profiles use ordinary native cells, so stored results and their
 * endpoints participate in the existing capture and module-frame protocol. */
static Variable *scalar_profile_cell(Generator *g, Variable *slot, AstNode *site,
    Symbol *symbol, AstNode *name, AstNode *declaration, ExpressionType type, bool is_unsigned)
{
    const char *label = "scalar profile input";
    type.range = NULL; type.denotes_type = false;
    *symbol = (Symbol){.name = (char *)label, .length = strlen(label), .kind = SYMBOL_CONSTANT,
        .scope = site->scope, .span = site->span, .declaration = declaration, .definition = declaration};
    *name = (AstNode){.kind = AST_NAME, .symbol = symbol, .scope = site->scope, .span = site->span,
        .expression_type = type, .expression_type_state = 2};
    *declaration = (AstNode){.kind = AST_CONST_DECL, .scope = site->scope, .span = site->span,
        .as.declaration = {.names = name}};
    Variable *cell = calloc(1, sizeof(*cell));
    if (!cell) { cgen_error(g, site, "out of memory while preparing a scalar profile cell"); return NULL; }
    *cell = (Variable){.symbol = symbol, .type = type, .id = ++g->serial,
        .is_unsigned = is_unsigned, .owner = slot->owner, .module = slot->module,
        .global = slot->global, .captured = slot->symbol != NULL,
        .track_initialization = true, .argument_snapshot = true, .next = g->variables};
    g->variables = cell;
    return cell;
}

bool cgen_scalar_profile_required(Generator *g, ExpressionType type, AstNode *syntax)
{
    if (cgen_runtime_scalar_range(g, type)) return true;
    AstNodes arguments = cgen_type_argument_nodes(g, syntax);
    bool required = false;
    for (size_t i = 0; i < arguments.count; i++)
        required |= constant_classify(arguments.items[i]->as.declaration.value,
            &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
    ast_nodes_dispose(&arguments);
    return required;
}

bool cgen_scalar_receiver_call(Generator *g, AstNode *receiver)
{
    AstNode *callee = receiver && receiver->kind == AST_APPLY ? receiver->as.apply.callee : receiver;
    return callee && callee->symbol && callee->symbol->kind == SYMBOL_FUNCTION &&
        cgen_scalar_profile_required(g, semantic_expression_type(g->context, receiver), receiver);
}

static ScalarBindingBounds *prepare_scalar_profile(Generator *g, Variable *slot, AstNode *syntax, AstNode *site)
{
    if (slot->binding_bounds && slot->binding_bounds->value_profile) return slot->binding_bounds;
    if (!cgen_scalar_profile_required(g, slot->type, syntax)) return NULL;
    TypeValue *inputs = cgen_array_type_values(g, syntax, slot->owner, false);
    ScalarBindingBounds *profile = calloc(1, sizeof(*profile));
    if (!profile) { cgen_error(g, site, "out of memory while preparing a scalar result profile"); return NULL; }
    profile->value_profile = true; profile->slot = slot; profile->alias = slot->symbol;
    profile->next = g->binding_bounds; g->binding_bounds = profile;
    slot->binding_bounds = profile;
    /* Full-domain scalars retain prototype inputs without range endpoints. */
    AstNode *expressions[] = {slot->type.range ? slot->type.range->as.range.lower : NULL,
        slot->type.range ? slot->type.range->as.range.upper : NULL};
    for (size_t i = 0; slot->type.range && i < 2; i++)
        profile->values[i] = scalar_profile_cell(g, slot, site, &profile->symbols[i], &profile->names[i],
            &profile->declarations[i], semantic_expression_type(g->context, expressions[i]),
            cgen_expression_unsigned(g, expressions[i]));
    TypeValue **tail = &profile->types;
    for (TypeValue *t = inputs; t && !g->failed;) {
        TypeValue *next = t->next;
        if (cgen_ctype(t->type) || cgen_structured_type_value(t->type)) {
            if (t->type.kind == TYPE_ARRAY) {
                ArrayLayout layout = {0};
                if (cgen_array_layout(g, t->type, site, &layout)) {
                    ModuleNamespace *module = cgen_array_module_namespace(g, cgen_array_element_type(g, &layout));
                    if (module) module->record_component = true;
                }
            }
            t->profile_binding = cgen_type_value_has_binding(g, t);
            /* A structured binding uses the existing native binding-address
             * capture protocol; its unused pointer cell is not a language value. */
            ExpressionType cell_type = cgen_structured_type_value(t->type) ?
                (ExpressionType){.kind = TYPE_POINTER} : t->type;
            t->implicit = scalar_profile_cell(g, slot, site, &t->constant_symbol, &t->constant_name,
                &t->constant_declaration, cell_type, t->is_unsigned);
            if (t->implicit) t->implicit->shared = t->profile_binding;
            *tail = t; tail = &t->next; t->next = NULL;
        }
        t = next;
    }
    cgen_integer_profile(g, slot, syntax);
    return profile;
}

Variable *cgen_scalar_result_buffer(Generator *g, Routine *routine, AstNode *site, size_t id)
{
    if (!routine->result || !routine->result->binding_bounds) return NULL;
    Variable *value = calloc(1, sizeof(*value));
    if (!value) { cgen_error(g, site, "out of memory while preparing a scalar result"); return NULL; }
    *value = (Variable){.id = id, .type = routine->result_type, .is_unsigned = routine->result_unsigned,
        .owner = g->current, .site = site, .initialized = true, .next = g->variables};
    g->variables = value;
    AstNode *syntax = routine->symbol->declaration->as.declaration.result->as.declaration.type;
    ScalarBindingBounds *profile = prepare_scalar_profile(g, value, syntax, site);
    if (!profile || g->failed) return value;
    for (size_t i = 0; i < 2; i++) {
        Variable *cell = profile->values[i];
        if (!cell) continue;
        fprintf(g->out, "%s euc_v_%zu = {0}; bool euc_i_%zu = true; (void)euc_i_%zu;\n",
            cgen_native_ctype(g, cell->type, cell->is_unsigned), cell->id, cell->id, cell->id);
        cell->initialized = true;
    }
    if (scalar_profile_has_bindings(profile)) {
        cgen_ensure_memory_scope(g);
        profile->memory_scope = g->cleanup->id;
    }
    for (TypeValue *t = profile->types; t; t = t->next) {
        Variable *cell = t->implicit;
        if (t->profile_binding) {
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = NULL; bool euc_i_%zu = true; "
                "EucSharedBindingHold *euc_context_%zu = NULL; (void)euc_i_%zu;\n",
                cell->id, cell->id, cell->id, cell->id);
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_CONTEXT_HOLD, value->id, true);
            if (cleanup) cleanup->context_hold = cell->id;
            cell->initialized = true;
            continue;
        }
        fprintf(g->out, "%s euc_v_%zu = {0}; bool euc_i_%zu = true; (void)euc_i_%zu;\n",
            cgen_native_ctype(g, cell->type, cell->is_unsigned), cell->id, cell->id, cell->id);
        cell->initialized = true;
    }
    return value;
}

void cgen_scalar_result_views(Generator *g, Routine *routine, Variable *result, size_t called)
{
    if (!result || !result->binding_bounds) return;
    RoutineVariant *saved = g->current_variant;
    g->current_variant = NULL;
    for (RoutineVariant *v = g->variants; v; v = v->next)
        if (v->id == called) { g->current_variant = v; break; }
    TypeValue *source = routine->result->binding_bounds->types;
    for (TypeValue *t = result->binding_bounds->types; t && source; t = t->next, source = source->next) {
        if (!t->module_slot) continue;
        ModuleInstance *input = cgen_module_instance(g, source->argument->symbol);
        if (input) {
            ModulePlace place = cgen_module_place(g, input);
            t->module_slot->module = place.module; t->module_slot->context = place.context;
            t->module_slot->identity = place.identity;
        } else {
            ModuleNamespace *module = cgen_module_receiver_namespace(g, source->argument);
            if (module) t->module_slot->module = module;
        }
    }
    g->current_variant = saved;
}

static void prepare_stored_scalar_profile(Generator *g, AstNode *node)
{
    bool inferred = node->kind == AST_CONST_DECL && !node->as.declaration.type && node->as.declaration.value;
    bool stored_type = (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) &&
        (cgen_type_component_receiver(node->as.declaration.type, "ItsType") ||
         semantic_type_identity(node->as.declaration.type, NULL));
    if (node->scope && (node->scope->kind == SCOPE_RECORD || node->scope->kind == SCOPE_VARIANT)) return;
    if (!inferred && !stored_type) return;
    for (AstNode *name = node->as.declaration.names; name && !g->failed; name = name->next) {
        ExpressionType type = semantic_expression_type(g->context, name);
        AstNode *syntax = inferred ? node->as.declaration.value : node->as.declaration.type;
        bool simple = (type.kind >= TYPE_INTEGER && type.kind <= TYPE_ENUM) || type.kind == TYPE_STORAGE_UNIT || type.kind == TYPE_REAL || type.kind == TYPE_SET;
        if (!inferred && !simple && !cgen_type_component_receiver(syntax, "ItsType")) continue;
        if (!cgen_ctype(type) || !cgen_scalar_profile_required(g, type, syntax) ||
            cgen_scalar_binding_bounds(g, name->symbol)) continue;
        Variable *slot = cgen_variable(g, name->symbol);
        if (!slot) {
            slot = calloc(1, sizeof(*slot));
            if (!slot) { cgen_error(g, name, "out of memory while preparing a stored scalar result"); return; }
            *slot = (Variable){.symbol = name->symbol, .type = type, .id = ++g->serial,
                .is_unsigned = inferred ? cgen_expression_unsigned(g, node->as.declaration.value) : cgen_storage_unsigned(g, type, name),
                .owner = cgen_storage_owner(g, name->symbol), .captured = true,
                .track_initialization = true, .readonly = node->kind == AST_CONST_DECL, .next = g->variables};
            if (name->symbol->scope->kind == SCOPE_MODULE) {
                if (node->kind == AST_VAR_DECL) slot->module = cgen_enclosing_module(g, name->symbol->scope);
                slot->global = slot->module || !slot->owner;
            }
            g->variables = slot;
        }
        (void)prepare_scalar_profile(g, slot, syntax, name);
    }
}

static void prepare_scalar_range_inputs(Generator *g, AstNode *node)
{
    if (node->kind != AST_TYPE_DECL || node->as.declaration.parameters ||
        !node->as.declaration.type || node->as.declaration.type->kind != AST_RANGE) return;
    AstNode *range = node->as.declaration.type, *name = node->as.declaration.names;
    if (!cgen_scalar_domain_runtime_arguments(g, range->as.range.lower) &&
        !cgen_scalar_domain_runtime_arguments(g, range->as.range.upper)) return;
    if (cgen_scalar_binding_bounds(g, name->symbol)) return;
    ScalarBindingBounds *inputs = calloc(1, sizeof(*inputs));
    if (!inputs) { cgen_error(g, node, "out of memory while preparing scalar interval inputs"); return; }
    inputs->range = range; inputs->alias = name->symbol;
    inputs->next = g->binding_bounds; g->binding_bounds = inputs;
    Variable owner = {.symbol = name->symbol, .owner = cgen_storage_owner(g, name->symbol)};
    if (name->symbol->scope->kind == SCOPE_MODULE) {
        owner.module = cgen_enclosing_module(g, name->symbol->scope);
        owner.global = owner.module != NULL;
    }
    AstNode *ends[] = {range->as.range.lower, range->as.range.upper};
    for (size_t i = 0; i < 2 && !g->failed; i++) {
        inputs->values[i] = scalar_profile_cell(g, &owner, name, &inputs->symbols[i], &inputs->names[i],
            &inputs->declarations[i], semantic_expression_type(g->context, ends[i]), cgen_expression_unsigned(g, ends[i]));
        inputs->declarations[i].as.declaration.value = ends[i];
        if (inputs->values[i]) (void)prepare_scalar_profile(g, inputs->values[i], ends[i], name);
    }
}

void cgen_prepare_scalar_binding_bounds(Generator *g)
{
    NodeStack nodes = {0};
    for (Routine *r = g->routines; r; r = r->next) {
        for (Parameter *p = r->parameters; p; p = p->next)
            if (p->variable) {
                ExpressionType type = p->variable->type;
                if (((type.kind >= TYPE_INTEGER && type.kind <= TYPE_ENUM) || type.kind == TYPE_STORAGE_UNIT || type.kind == TYPE_REAL) &&
                    semantic_type_identity(p->type_syntax, NULL))
                    (void)prepare_scalar_profile(g, p->variable, p->type_syntax, p->name);
                for (TypeValue *t = p->types; t; t = t->next)
                    if (cgen_type_value_has_binding(g, t)) {
                        ScalarBindingBounds *profile = prepare_scalar_profile(g, p->variable, p->type_syntax, p->name);
                        for (TypeValue *input = profile ? profile->types : NULL; input; input = input->next)
                            for (TypeValue *formal = p->types; formal; formal = formal->next)
                                if (cgen_module_original_symbol(input->formal) == cgen_module_original_symbol(formal->formal))
                                    input->module_slot = formal->module_slot;
                        break;
                    }
            }
        if (r->result) (void)prepare_scalar_profile(g, r->result,
            r->symbol->declaration->as.declaration.result->as.declaration.type,
            r->symbol->declaration->as.declaration.result->as.declaration.names);
        cgen_push_node(g, &nodes, r->symbol->definition->as.declaration.body);
    }
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        cgen_push_node(g, &nodes, m->type->as.type_form.members);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        if (node->kind == AST_MODULE_TYPE) continue;
        cgen_push_children(g, &nodes, node);
        prepare_stored_scalar_profile(g, node);
        prepare_scalar_range_inputs(g, node);
        if (node->kind != AST_BINDING || cgen_scalar_binding_bounds(g, node->as.binding.name->symbol)) continue;
        AstNode *name = node->as.binding.name;
        ExpressionType type = semantic_expression_type(g->context, name);
        if (!cgen_ctype(type)) continue;
        AstNodes arguments = cgen_type_argument_nodes(g, node->as.binding.value);
        bool profile = false;
        for (size_t i = 0; i < arguments.count; i++)
            profile |= constant_classify(arguments.items[i]->as.declaration.value,
                &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
        ast_nodes_dispose(&arguments);
        if (!profile && !cgen_runtime_scalar_range(g, type)) continue;
        ModuleNamespace *module = name->symbol->scope->kind == SCOPE_MODULE ? cgen_enclosing_module(g, name->symbol->scope) : NULL;
        Routine *owner = cgen_storage_owner(g, name->symbol);
        Variable *slot = cgen_variable(g, name->symbol);
        if (!slot || slot->symbol != name->symbol) {
            slot = calloc(1, sizeof(*slot));
            if (!slot) { cgen_error(g, node, "out of memory while preparing a scalar binding slot"); break; }
            *slot = (Variable){.symbol = name->symbol, .type = type, .id = ++g->serial,
                .is_unsigned = cgen_storage_unsigned(g, type, name), .owner = owner, .module = module,
                .global = module != NULL, .captured = true, .reference = true,
                .readonly = !(node->flags & AST_FLAG_VAR), .track_initialization = true, .next = g->variables};
            g->variables = slot;
        }
        if (profile) {
            (void)prepare_scalar_profile(g, slot, node->as.binding.value, name);
            continue;
        }
        ScalarBindingBounds *bounds = calloc(1, sizeof(*bounds));
        if (!bounds) { cgen_error(g, node, "out of memory while preparing scalar binding bounds"); break; }
        bounds->alias = name->symbol;
        bounds->slot = slot; slot->binding_bounds = bounds;
        bounds->next = g->binding_bounds; g->binding_bounds = bounds;
        if (!g->checks) continue;
        AstNode *expressions[] = {type.range->as.range.lower, type.range->as.range.upper};
        for (size_t i = 0; i < 2 && !g->failed; i++) {
            if (constant_classify(expressions[i], &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
                bounds->names[i] = *expressions[i];
                bounds->names[i].next = NULL;
                continue;
            }
            const char *label = i ? "binding upper bound" : "binding lower bound";
            bounds->symbols[i] = (Symbol){.name = (char *)label, .length = strlen(label), .kind = SYMBOL_VARIABLE,
                .scope = name->symbol->scope, .span = name->span, .declaration = &bounds->declarations[i], .definition = &bounds->declarations[i]};
            ExpressionType scalar = semantic_expression_type(g->context, expressions[i]); scalar.range = NULL; scalar.denotes_type = false;
            bounds->names[i] = (AstNode){.kind = AST_NAME, .symbol = &bounds->symbols[i], .scope = name->scope,
                .span = name->span, .expression_type = scalar, .expression_type_state = 2};
            bounds->declarations[i] = (AstNode){.kind = AST_VAR_DECL, .scope = name->scope, .span = name->span,
                .as.declaration = {.names = &bounds->names[i]}};
            Variable *value = calloc(1, sizeof(*value));
            if (!value) { cgen_error(g, node, "out of memory while preparing a binding bound value"); break; }
            *value = (Variable){.symbol = &bounds->symbols[i], .type = scalar, .id = ++g->serial,
                .is_unsigned = cgen_expression_unsigned(g, expressions[i]), .owner = owner, .module = module,
                .global = module != NULL, .captured = true, .track_initialization = true, .next = g->variables};
            bounds->values[i] = value; g->variables = value;
        }
    }
    ast_nodes_dispose(&nodes);
}

bool cgen_native_borrowed_input(Symbol *symbol)
{
    symbol = cgen_storage_symbol(symbol);
    AstNode *d = symbol ? symbol->declaration : NULL;
    return d && (d->kind == AST_VAR_DECL || d->kind == AST_BINDING ||
        (d->kind == AST_PARAMETER && (d->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))));
}

static bool native_type_reference_only(Generator *g, ModuleNamespace *module, Symbol *source)
{
    NodeStack nodes = {0};
    cgen_push_node(g, &nodes, module->type);
    bool only_types = true;
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        if (node->kind == AST_TYPE_DECL ||
            (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_TYPE)) continue;
        if (node->kind == AST_NAME && cgen_storage_symbol(node->symbol) == cgen_storage_symbol(source)) {
            only_types = false; break;
        }
        cgen_push_children(g, &nodes, node);
    }
    ast_nodes_dispose(&nodes);
    return only_types;
}

static bool native_definition_source(Generator *g, ModuleNamespace *consumer, ModuleNamespace *source)
{
    if (source->receivers) return false;
    for (AstNode *d = consumer->type->as.type_form.members; d; d = d->next) {
        if (d->kind != AST_TYPE_DECL) continue;
        ModuleNamespace *target = cgen_module_namespace(g, semantic_component_shape(g->context, d->as.declaration.names));
        if (target && target->receivers) return false;
    }
    for (Capture *c = source->environment; c; c = c->next) {
        AstNode *declaration = c->symbol->declaration;
        Variable *v = c->place.kind == VALUE_NATIVE ? c->place.storage.scalar : NULL;
        bool immutable = declaration && (declaration->kind == AST_CONST_DECL || declaration->kind == AST_ACTUAL ||
            (declaration->kind == AST_PARAMETER && !(declaration->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))));
        if (v && (v->argument_snapshot || v->definition_identity || v->type.kind == TYPE_COLLECTION)) immutable = true;
        if (c->writable || !immutable) return false;
        if (v && cgen_tracked_pointer(g, v->type) && !v->shared &&
            (declaration->kind != AST_CONST_DECL ||
             constant_evaluate(declaration->as.declaration.value, &g->context->diagnostics).kind != CONSTANT_NIL)) return false;
        AggregateStorage *a = c->place.kind == VALUE_AGGREGATE ? c->place.storage.aggregate : NULL;
        if (a && (a->reference || (!a->shared_binding && cgen_aggregate_tracks_pointers(g, a)))) return false;
    }
    ModuleCapture *lists[] = {source->environment_modules, source->type_captures};
    for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
        for (ModuleCapture *c = lists[k]; c; c = c->next)
            if (!c->instance->shared_binding && !c->definition_only) return false;
    return true;
}

/* Computed component constants need their own immutable value binding.
 * Mark every projection of the declaration before emitting any constructor. */
static bool prepare_record_constant_binding(Generator *g, Symbol *symbol)
{
    if (!symbol || symbol->kind != SYMBOL_CONSTANT ||
        (symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT)) return false;
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
    if (!cgen_module_instance(g, symbol) && !cgen_contains_tracked_pointers(g, &name)) return false;
    Symbol *origin = cgen_module_original_symbol(symbol);
    bool prepared = false;
    for (RecordLayout *owner = g->records; owner && !g->failed; owner = owner->next)
        for (RecordField *field = owner->fields; field; field = field->next) {
            Symbol *component = field->component->name->symbol;
            if (!field->component->is_constant || !field->runtime_constant ||
                cgen_module_original_symbol(component) != origin) continue;
            ModuleInstance *module = cgen_module_instance(g, component);
            Capture capture = {.symbol = component};
            if (!module) cgen_prepare_capture_storage(g, &capture);
            Variable *value = cgen_variable(g, component);
            AggregateStorage *aggregate = cgen_aggregate_storage(g, component);
            if (module) module->shared_binding = true;
            else if (value) value->captured = value->shared = true;
            else if (aggregate) {
                aggregate->captured = true;
                aggregate->shared_binding = aggregate->id;
                if (!aggregate->record_type) aggregate->record_type = aggregate->id;
            } else continue;
            field->shared_constant = prepared = true;
        }
    return prepared;
}

static void prepare_record_constant_bindings(Generator *g)
{
    /* Module constants are owned definition values even when no field
     * initializer reads them. Their descriptors must keep that binding. */
    for (RecordLayout *record = g->records; record; record = record->next)
        for (RecordField *field = record->fields; field; field = field->next) {
            if (!field->component->is_constant || !field->native || field->array) continue;
            ModuleInstance *value = cgen_module_instance(g, field->component->name->symbol);
            if (value) value->shared_binding = field->shared_constant = true;
        }
    for (RecordLayout *record = g->records; record && !g->failed; record = record->next)
        for (RecordDependency *dependency = record->dependencies; dependency; dependency = dependency->next)
            dependency->shared |= prepare_record_constant_binding(g,
                dependency->binding_source ? dependency->binding_source->symbol : dependency->name->symbol);
    /* Native child modules import the same component values as record
     * initializers. Both consumers must retain the component's binding. */
    for (ModuleNamespace *module = g->modules; module && !g->failed; module = module->next)
        for (Capture *capture = module->environment; capture; capture = capture->next)
            if (!capture->writable) (void)prepare_record_constant_binding(g, capture->symbol);
}

/* Explicit imports have one frame shape whether their value is manifest
 * or supplied at runtime. Materialize record constants before ABI proof. */
static void prepare_record_module_inputs(Generator *g)
{
    for (ModuleNamespace *module = g->modules; module && !g->failed; module = module->next) {
        Symbol *prototype = cgen_module_definition_symbol(module);
        if (module->declaration != &module->anonymous_declaration || !prototype ||
            (prototype->scope->kind != SCOPE_RECORD && prototype->scope->kind != SCOPE_VARIANT)) continue;
        for (ScopeImport *input = module->type->scope->imports; input && !g->failed; input = input->next) {
            Symbol *symbol = input->symbol;
            if (input->implicit || !symbol || symbol->kind != SYMBOL_CONSTANT ||
                (symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT)) continue;
            ExpressionType type = cgen_prototype_value_type(g, symbol->declaration->as.declaration.names);
            if (!cgen_ctype(type) && type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) continue;
            (void)cgen_retain_capture(g, module, symbol, false);
            if (module->initial.routine) (void)add_capture(g, module->initial.routine, symbol, false);
            Capture capture = {.symbol = symbol};
            cgen_prepare_capture_storage(g, &capture);
            for (RecordLayout *record = g->records; record; record = record->next)
                for (RecordField *field = record->fields; field; field = field->next)
                    if (field->component->is_constant && cgen_module_original_symbol(field->component->name->symbol) ==
                        cgen_module_original_symbol(symbol)) field->runtime_constant = record->runtime_constants = true;
        }
        /* The declaring module's opaque inputs remain part of a nested
         * declaration even when its body does not read those arguments. */
        for (Scope *scope = module->type->scope->parent; scope; scope = scope->parent) {
            if (scope->kind != SCOPE_MODULE) continue;
            ModuleNamespace *owner = cgen_module_namespace(g, scope->owner);
            if (!owner || owner == module) continue;
            for (AstNode *argument = owner->type->type_arguments; argument; argument = argument->next) {
                Symbol *symbol = cgen_module_argument_symbol(argument);
                (void)cgen_retain_capture(g, module, symbol, false);
                if (module->initial.routine) (void)add_capture(g, module->initial.routine, symbol, false);
            }
            if (owner->definition_key && owner->definition_key->value) {
                Symbol *symbol = owner->definition_key->value->symbol;
                (void)cgen_retain_capture(g, module, symbol, false);
                if (module->initial.routine) (void)add_capture(g, module->initial.routine, symbol, false);
            }
        }
    }
}

void cgen_prepare_captures(Generator *g)
{
    cgen_prepare_definition_arguments(g);
    cgen_prepare_definition_keys(g);
    prepare_record_module_inputs(g);
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
        /* Opaque identity follows declaring owners. Reexport namespaces
         * elaborate arguments, but their unused inputs are not captures. */
        ModuleNamespace *owner = m->definition_owner_namespace;
        NodeChain chain = {0};
        for (; node_chain_visit(&chain, owner) && !g->failed; owner = owner->definition_owner_namespace) {
            for (AstNode *a = owner->type->type_arguments; a; a = a->next) {
                Symbol *symbol = cgen_module_argument_symbol(a);
                if (cgen_variable(g, symbol) || cgen_aggregate_storage(g, symbol))
                    (void)cgen_retain_capture(g, m, symbol, false);
                else if (cgen_module_instance(g, symbol))
                    (void)cgen_retain_module_capture(g, m, cgen_module_instance(g, symbol));
            }
            DefinitionKey *key = owner->definition_key;
            if (g->checks && key && key->value) (void)cgen_retain_capture(g, m, key->value->symbol, false);
        }
    }
    for (Routine *r = g->routines; r && !g->failed; r = r->next) {
        if (g->checks) for (Parameter *p = r->parameters; p; p = p->next) {
            if (p->array && p->array->layout.type_receiver) continue;
            prepare_module_signature_context(g, r, p->module ? cgen_module_place(g, p->module).module :
                p->array ? cgen_array_module_namespace(g, p->array->declared_element) : NULL,
                p->array ? p->array->layout.module_syntax : p->type_syntax);
        }
        /* Results are constructed in the callee, also without runtime checks.
         * Their saved namespace inputs must not be reevaluated as recipes. */
        if (r->module_result)
            prepare_module_signature_context(g, r, cgen_module_place(g, r->module_result).module,
                r->symbol->declaration->as.declaration.result->as.declaration.type);
    }
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        if (m->initial.routine && m->invariant.routine)
            routine_call_edge(g, m->initial.routine, m->invariant.routine, m->declaration->as.declaration.names);
    for (Routine *r = g->routines; r && !g->failed; r = r->next) analyze_routine(g, r);
    bool changed;
    do {
        changed = false;
        for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
            for (AstNode *a = m->type->type_arguments; a; a = a->next) {
                /* Transparent alias inputs are bound before construction.
                 * Body uses and declaring owners retain their own captures. */
                if (!cgen_module_body_argument(m, a->as.declaration.names->symbol)) continue;
                Symbol *symbol = cgen_module_argument_symbol(a);
                if (cgen_variable(g, symbol))
                    changed |= cgen_retain_capture(g, m, symbol, false);
            }
            for (AstNode *d = m->type->as.type_form.members; d; d = d->next)
                if (d->kind == AST_CONST_DECL) {
                    for (AstNode *name = d->as.declaration.names; name; name = name->next)
                        if (cgen_module_instance(g, name->symbol))
                            changed |= cgen_retain_module_capture(g, m, cgen_module_instance(g, name->symbol));
                        else if (!cgen_module_storage(name->symbol) &&
                            constant_evaluate(name, &g->context->diagnostics).kind == CONSTANT_UNKNOWN)
                            changed |= cgen_retain_capture(g, m, name->symbol, false);
                }
            for (Routine *r = g->routines; r; r = r->next)
                if (r->module == m) {
                    for (Capture *c = r->captures; c; c = c->next)
                        changed |= cgen_retain_capture(g, m, c->symbol, c->writable);
                    for (ModuleCapture *c = r->module_captures; c; c = c->next)
                        if (!cgen_module_saved_receiver(m, c->instance))
                            changed |= cgen_retain_module_capture(g, m, c->instance);
                }
            changed |= module_type_captures(g, m);
            if (m->definition_namespace) {
                for (Capture *c = m->environment; c; c = c->next)
                    if (!cgen_definition_owns(m, c->symbol) && !cgen_module_owner_supplies(g, m, c->symbol) &&
                        !cgen_module_identity_supplies(g, m, c->symbol))
                        changed |= cgen_retain_capture(g, m->definition_namespace, c->symbol, c->writable);
                for (ModuleCapture *c = m->environment_modules; c; c = c->next)
                    if (!c->instance->symbol || !cgen_definition_owns(m, c->instance->symbol))
                        changed |= cgen_retain_module_capture(g, m->definition_namespace, c->instance);
            }
            if (m->initial.routine) {
                for (Capture *c = m->environment; c; c = c->next)
                    changed |= add_capture(g, m->initial.routine, c->symbol, c->writable);
                for (ModuleCapture *c = m->environment_modules; c; c = c->next)
                    changed |= cgen_add_module_capture(g, m->initial.routine, c->instance);
            }
            ModuleNamespace *parent = cgen_enclosing_module(g, m->type->scope->parent);
            if (!parent || cgen_fixed_entry(g, parent)) continue;
            for (ReceiverCapture *c = m->receivers; c; c = c->next)
                if (c->module != parent && !(m->owner_receiver.instance &&
                    cgen_module_saves_receiver(cgen_module_place(g, m->owner_receiver.instance).module, c->module)))
                    changed |= cgen_add_receiver(g, &parent->receivers, c->module, m->declaration);
        }
        for (Routine *r = g->routines; r && !g->failed; r = r->next)
            for (CallEdge *e = r->calls; e; e = e->next) {
                ModuleNamespace *definition = e->definition;
                if (!definition && e->callee->module && e->callee == e->callee->module->initial.routine &&
                    e->callee->module->definition_namespace) definition = e->callee->module;
                if (e->lexical_captures) {
                    for (Capture *c = e->callee->captures; c; c = c->next) {
                        if (e->retained_definition && cgen_module_definition_supplies(g, e->retained_definition, c->symbol)) continue;
                        /* The caller already owns these inputs, including
                         * namespace snapshots prepared for this call. */
                        if (cgen_storage_owner(g, c->symbol) == r ||
                            (definition && cgen_module_owner_supplies(g, definition, c->symbol))) continue;
                        if (definition && !cgen_definition_owns(definition, c->symbol) &&
                            !cgen_module_identity_supplies(g, definition, c->symbol))
                            changed |= cgen_retain_capture(g, definition->definition_namespace, c->symbol, c->writable);
                        else if (!e->callee->module || e->callee != e->callee->module->initial.routine ||
                                 !cgen_module_capture_source(g, e->callee->module, c->symbol))
                            changed |= add_capture(g, r, c->symbol, c->writable);
                    }
                    for (ModuleCapture *c = e->callee->module_captures; c; c = c->next)
                        if (definition && cgen_module_saved_receiver(definition, c->instance))
                            changed |= cgen_add_module_capture(g, r, c->instance);
                        else if (definition && (!c->instance->symbol || !cgen_definition_owns(definition, c->instance->symbol)))
                            changed |= cgen_retain_module_capture(g, definition->definition_namespace, c->instance);
                        else changed |= cgen_add_module_capture(g, r, c->instance);
                }
                bool action = e->callee->module && (e->callee == e->callee->module->initial.routine ||
                    e->callee == e->callee->module->final.routine || e->callee->check_module);
                if (!action && e->implicit_receiver && e->callee->needs_receiver) {
                    if (e->definition && e->definition->definition_owner_namespace) {
                        if (e->callee->module != e->definition->definition_owner_namespace)
                            changed |= cgen_add_receiver(g, &e->definition->definition_owner_namespace->receivers,
                                e->callee->module, e->definition->declaration);
                    } else changed |= cgen_require_receiver(g, r, e->callee->module);
                }
                if (e->constructor_environment)
                    for (ReceiverCapture *c = e->callee->module->receivers; c; c = c->next)
                        if (!(e->callee->module->owner_receiver.instance &&
                            cgen_module_saves_receiver(cgen_module_place(g, e->callee->module->owner_receiver.instance).module, c->module)))
                            changed |= cgen_require_receiver(g, r, c->module);
            }
    } while (changed && !g->failed);
    for (Routine *r = g->routines; r && !g->failed; r = r->next)
        for (Capture *c = r->captures; c && !g->failed; c = c->next)
            cgen_prepare_capture_storage(g, c);
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next)
        for (Capture *c = m->environment; c && !g->failed; c = c->next)
            cgen_prepare_capture_storage(g, c);
    /* A constant aggregate component owns a snapshot of its parameter source.
     * Its descriptor must be part of the parameter ABI before any prototype
     * or call is emitted, including native String and scalar-array inputs. */
    for (RecordLayout *record = g->records; record; record = record->next)
        for (RecordField *field = record->fields; field; field = field->next) {
            if (!field->component->is_constant || !field->array) continue;
            AstNode *value = field->component->declaration->as.declaration.value;
            AggregateStorage *source = value && value->kind == AST_NAME ?
                cgen_aggregate_storage(g, value->symbol) : NULL;
            AstNode *declaration = source && source->symbol ? source->symbol->declaration : NULL;
            if (declaration && declaration->kind == AST_PARAMETER) {
                source->record_type = source->id;
                g->uses_record_runtime = true;
            }
        }
    for (Routine *r = g->routines; r && !g->failed; r = r->next)
        for (Capture *c = r->captures; c; c = c->next) {
            AggregateStorage *array = cgen_aggregate_storage(g, c->symbol);
            Variable *scalar = cgen_variable(g, c->symbol);
            if (!array && !scalar) {
                cgen_error(g, r->symbol->declaration, "C generation cannot locate captured storage");
                break;
            }
            c->place = array ? cgen_aggregate_place(g, array) : cgen_native_place(g, scalar);
        }
    /* Initializer helpers can call routines that capture immutable values. */
    for (RecordLayout *record = g->records; record && !g->failed; record = record->next)
        for (RecordCall *call = record->calls; call; call = call->next) {
            Routine *called = cgen_routine(g, call->name->symbol);
            if (cgen_record_call_receiver(g, call->name)) continue;
            for (Capture *c = called ? called->captures : NULL; c; c = c->next) {
                AstNode *declaration = c->symbol->declaration;
                if (c->writable || !declaration ||
                    (declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER)) continue;
                AstNode *name = declaration->as.declaration.names;
                while (name && name->symbol != c->symbol) name = name->next;
                if (name && cgen_contains_tracked_pointers(g, name)) cgen_record_dependency(g, record, name);
            }
        }
    for (RecordLayout *record = g->records; record; record = record->next)
        for (RecordDependency *dependency = record->dependencies; dependency; dependency = dependency->next)
            if (!dependency->module && dependency->type.kind == TYPE_OTHER)
                dependency->module = cgen_module_instance(g, dependency->name->symbol);
    prepare_record_constant_bindings(g);
    do {
        changed = false;
        for (RecordLayout *record = g->records; record; record = record->next)
            for (RecordDependency *d = record->dependencies; d; d = d->next) {
                Symbol *symbol = cgen_storage_symbol(d->name->symbol);
                AstNode *declaration = symbol ? symbol->declaration : NULL;
                if (!declaration || (declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER)) continue;
                if (d->module) {
                    changed |= !d->module->shared_binding || !d->shared;
                    d->module->shared_binding = d->shared = true;
                    continue;
                }
                if (!cgen_contains_tracked_pointers(g, d->name) || symbol->standard == STANDARD_COLLECTION_INPUT) continue;
                if (!cgen_module_storage(symbol) && symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT) {
                    Capture capture = {.symbol = symbol};
                    cgen_prepare_capture_storage(g, &capture);
                }
                AggregateStorage *array = cgen_aggregate_storage(g, symbol);
                Variable *scalar = cgen_variable(g, symbol);
                if (array && !array->module && !array->reference &&
                    symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT &&
                    (cgen_aggregate_tracks_pointers(g, array) || cgen_module_array_tracks_pointers(g, array))) {
                    changed |= !array->shared_binding || !d->shared;
                    array->shared_binding = array->id;
                    d->shared = true;
                }
                if (scalar && !scalar->module && !scalar->reference && cgen_tracked_pointer(g, scalar->type) &&
                    (declaration->kind == AST_PARAMETER || constant_evaluate(declaration->as.declaration.value,
                        &g->context->diagnostics).kind != CONSTANT_NIL)) {
                    changed |= !scalar->shared || !d->shared;
                    scalar->captured |= declaration->kind == AST_CONST_DECL;
                    scalar->shared = d->shared = true;
                }
            }
    } while (changed && !g->failed);
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        for (Capture *c = m->environment; c; c = c->next) {
            AggregateStorage *array = cgen_aggregate_storage(g, c->symbol);
            Variable *scalar = cgen_variable(g, c->symbol);
            if (!array && !scalar) { cgen_error(g, m->declaration, "C generation cannot locate a retained module value"); break; }
            AstNode *declaration = c->symbol->declaration;
            if (array && !array->module && !array->reference &&
                (declaration->kind == AST_CONST_DECL || declaration->kind == AST_PARAMETER) &&
                c->symbol->scope->kind != SCOPE_RECORD && c->symbol->scope->kind != SCOPE_VARIANT &&
                (m->record_component || cgen_aggregate_tracks_pointers(g, array) || cgen_module_array_tracks_pointers(g, array))) {
                array->shared_binding = array->id;
                m->shared_contexts = m->memory = true;
            }
            if (scalar && !scalar->module &&
                (declaration->kind == AST_CONST_DECL || declaration->kind == AST_PARAMETER) &&
                !scalar->reference && cgen_tracked_pointer(g, scalar->type) &&
                (declaration->kind == AST_PARAMETER || constant_evaluate(declaration->as.declaration.value,
                    &g->context->diagnostics).kind != CONSTANT_NIL)) {
                scalar->shared = true;
                m->shared_contexts = m->memory = true;
            }
            c->place = array ? cgen_aggregate_place(g, array) : cgen_native_place(g, scalar);
        }
    /* One captured constant may serve native and ordinary initializer paths. */
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        for (Capture *c = m->environment; c; c = c->next)
            if (cgen_shared_capture_id(c)) m->shared_contexts = m->memory = true;
    for (RecordLayout *record = g->records; record; record = record->next)
        for (RecordDependency *dependency = record->dependencies; dependency; dependency = dependency->next) {
            AggregateStorage *value = cgen_aggregate_storage(g, cgen_storage_symbol(dependency->name->symbol));
            if (value && value->shared_binding) dependency->shared = true;
        }
    /* Captures can contain other captured module values. Reach the same owner
     * classification regardless of module declaration order. */
    do {
        changed = false;
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            for (Capture *c = m->environment; c; c = c->next) {
                AggregateStorage *array = c->place.kind == VALUE_AGGREGATE ? c->place.storage.aggregate : NULL;
                AstNode *declaration = c->symbol->declaration;
                if (array && !array->module && !array->reference &&
                    (declaration->kind == AST_CONST_DECL || declaration->kind == AST_PARAMETER) &&
                    (array->shared_binding || cgen_aggregate_has_contexts(g, array))) {
                    changed |= !array->shared_binding || !m->shared_contexts;
                    array->shared_binding = array->id;
                    m->shared_contexts = m->memory = true;
                }
            }
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            for (ModuleCapture *c = m->environment_modules; c; c = c->next) {
                ModuleInstance *instance = c->instance;
                if (!instance->parent && instance->symbol && !cgen_module_saved_receiver(m, instance) &&
                    (instance->symbol->declaration->kind == AST_CONST_DECL ||
                     (instance->symbol->declaration->kind == AST_PARAMETER &&
                      !(instance->symbol->declaration->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)))) &&
                    (instance->shared_binding || m->record_component ||
                     cgen_contains_tracked_pointers(g, cgen_module_place(g, instance).module->type))) {
                    changed |= !instance->shared_binding || !m->shared_contexts;
                    instance->shared_binding = true;
                    m->shared_contexts = m->memory = true;
                }
            }
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            if (m->record_component) {
                ModuleCapture *lists[] = {m->environment_modules, m->type_captures};
                for (size_t k = 0; k < sizeof lists / sizeof *lists; k++)
                    for (ModuleCapture *c = lists[k]; c; c = c->next)
                        if (!c->definition_only && cgen_native_borrowed_input(c->instance->symbol))
                            c->borrowed = true;
            }
        /* Computed type receivers use the same owned snapshot protocol even
         * when their consumer is an ordinary module rather than a record. */
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            for (ModuleCapture *c = m->type_captures; c; c = c->next) {
                ModuleNamespace *source = cgen_module_place(g, c->instance).module;
                if (c->instance->shared_binding || !cgen_module_saved_receiver(m, c->instance) ||
                    !cgen_contains_tracked_pointers(g, source->type) ||
                    cgen_contains_owned_values(g, source->type, OWNED_FINAL_ACTIONS)) continue;
                c->instance->shared_binding = true;
                m->shared_contexts = m->memory = changed = true;
                (void)cgen_retain_module_capture(g, m, c->instance);
            }
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            if (m->record_component || m->definition_context)
                for (ModuleCapture *c = m->type_captures; c; c = c->next) {
                    ModuleNamespace *source = cgen_module_place(g, c->instance).module;
                    if (!c->instance->symbol || c->instance->shared_binding || !native_type_reference_only(g, m, c->instance->symbol)) continue;
                    changed |= !source->definition_context;
                    source->definition_context = true;
                    if (!native_definition_source(g, m, source)) {
                        AstNode *declaration = c->instance->symbol->declaration;
                        if (cgen_module_saved_receiver(m, c->instance) && declaration && declaration->kind == AST_CONST_DECL &&
                            !declaration->as.declaration.value && !cgen_contains_owned_values(g, source->type, OWNED_FINAL_ACTIONS)) {
                            changed |= !c->instance->shared_binding;
                            c->instance->shared_binding = true;
                            m->shared_contexts = m->memory = true;
                            changed |= cgen_retain_module_capture(g, m, c->instance);
                        }
                        continue;
                    }
                    changed |= !c->definition_only || !m->shared_contexts;
                    c->definition_only = true; c->borrowed = false;
                    for (ModuleCapture *value = m->environment_modules; value; value = value->next)
                        if (value->instance == c->instance) { value->definition_only = true; value->borrowed = false; }
                    m->shared_contexts = m->memory = true;
                    Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(source));
                    for (ModuleNamespace *variant = g->modules; variant; variant = variant->next)
                        if (cgen_module_original_symbol(cgen_module_definition_symbol(variant)) == origin)
                            variant->definition_context = true;
                }
    } while (changed && !g->failed);
}

void cgen_captured_storage(Generator *g)
{
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->captured && !a->module && a->owner == g->current) {
            if (a->binding && a->symbol->declaration->kind == AST_BINDING)
                fprintf(g->out, "EucMemoryScope *euc_owner_%zu = NULL;\n(void)euc_owner_%zu;\n", a->id, a->id);
            if (g->write_hooks && a->binding && !a->readonly) {
                a->write_hook = a->id;
                fprintf(g->out, "EucInvariant euc_hook_%zu = {0};\n(void)euc_hook_%zu;\n", a->id, a->id);
            }
            if (a->record_type) fprintf(g->out, "const EucRecordType *euc_type_%zu = NULL;\n(void)euc_type_%zu;\n", a->record_type, a->record_type);
            if (a->payload_type) fprintf(g->out, "const EucRecordType *euc_type_%zu = NULL;\n(void)euc_type_%zu;\n", a->payload_type, a->payload_type);
            cgen_type_value_storage(g, g->out, a->types, "");
            for (TypeValue *t = a->types; t; t = t->next) fprintf(g->out, "(void)euc_t_%zu;\n", t->id);
            if (a->layout.dynamic || a->binding || cgen_dynamic_record(g, a)) {
                fprintf(g->out, "%s%s *euc_a_%zu = NULL;\n",
                        a->binding && a->readonly ? "const " : "",
                        a->payload_type ? "void" :
                        cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id);
                if (!a->value_parameter) fprintf(g->out, "%sbool *euc_ai_%zu = NULL;\n(void)euc_ai_%zu;\n",
                        a->binding && a->readonly ? "const " : "", a->id, a->id);
                cgen_dimension_storage(g->out, &a->layout, "");
                for (ArrayLayout *layout = &a->layout; layout; layout = layout->child)
                    if (layout->dynamic) fprintf(g->out, "(void)euc_shape_%zu;\n", layout->runtime_id);
                fprintf(g->out, "(void)euc_a_%zu;\n", a->id);
                continue;
            }
            fprintf(g->out, "%s euc_a_%zu[%zu] = {0};\nbool euc_ai_%zu[%zu] = {false};\n"
                    "(void)euc_a_%zu;\n(void)euc_ai_%zu;\n",
                    cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), a->id,
                    a->layout.count ? a->layout.count : 1, a->id,
                    a->layout.count && cgen_element_flags(g, cgen_array_element_type(g, &a->layout)) ? a->layout.count * cgen_element_flags(g, cgen_array_element_type(g, &a->layout)) : 1, a->id, a->id);
        }
    for (Variable *v = g->variables; v; v = v->next)
        if (v->captured && !v->module && !v->implicit_marker && v->owner == g->current) {
            if (g->checks && v->reference) {
                v->reference_origin = v->id;
                fprintf(v->global ? g->globals : g->out,
                    "%sEucReferenceOrigin euc_origin_%zu = {0};\n", v->global ? "static " : "", v->id);
                fprintf(g->out, "(void)euc_origin_%zu;\n", v->id);
            }
            if (v->global && !v->shared) {
                const char *qualifier = v->readonly && v->reference ? "const " : "";
                fprintf(g->globals, "static %s%s %seuc_v_%zu = {0};\nstatic %sbool %seuc_i_%zu = {0};\n",
                    qualifier, cgen_native_ctype(g, v->type, v->is_unsigned), v->reference ? "*" : "", v->id,
                    qualifier, v->reference ? "*" : "", v->id);
                fprintf(g->out, "(void)euc_v_%zu; (void)euc_i_%zu;\n", v->id, v->id);
                continue;
            }
            if (v->shared) {
                if (v->global) {
                    fprintf(g->globals, "static EucSharedBinding *euc_binding_%zu = NULL;\nstatic bool euc_i_%zu = false;\n", v->id, v->id);
                    fprintf(g->out, "(void)euc_binding_%zu; (void)euc_i_%zu;\n", v->id, v->id);
                    continue;
                }
                fprintf(g->out, "EucSharedBinding *euc_binding_%zu = NULL;\nbool euc_i_%zu = false;\n"
                    "(void)euc_binding_%zu; (void)euc_i_%zu;\n", v->id, v->id, v->id, v->id);
                continue;
            }
            if (g->write_hooks && v->reference && !v->readonly) {
                v->write_hook = v->id;
                fprintf(g->out, "EucInvariant euc_hook_%zu = {0};\n(void)euc_hook_%zu;\n", v->id, v->id);
            }
            fprintf(g->out, "%s%s %seuc_v_%zu = {0};\n%sbool %seuc_i_%zu = %s;\n"
                    "(void)euc_v_%zu;\n(void)euc_i_%zu;\n",
                    v->readonly && v->reference ? "const " : "", cgen_native_ctype(g, v->type, v->is_unsigned),
                    v->reference ? "*" : "", v->id, v->readonly && v->reference ? "const " : "",
                    v->reference ? "*" : "", v->id, v->reference ? "NULL" : "false", v->id, v->id);
        }
}

static void emit_machine_entry(Generator *g, Routine *r, AstNode *code)
{
    fputs("#pragma GCC diagnostic push\n"
        "#pragma GCC diagnostic ignored \"-Wunused-parameter\"\n"
        "__attribute__((naked, noinline)) ", g->functions);
    routine_signature(g, r, "euc_code");
    fputs(" {\n", g->functions);
    size_t column = 0;
    for (AstNode *item = code->as.list.items; item; item = item->next) {
        ConstantValue byte = constant_evaluate(item, &g->context->diagnostics);
        if (!column) fputs("__asm__(\".byte ", g->functions);
        else fputc(',', g->functions);
        fprintf(g->functions, "%" PRIu64, byte.magnitude);
        if (++column == 16 || !item->next) {
            fputs("\");\n", g->functions);
            column = 0;
        }
    }
    fputs("}\n#pragma GCC diagnostic pop\n", g->functions);
}

static void emit_machine_call(Generator *g, Routine *r)
{
    if (r->result) fprintf(g->out, "euc_v_%zu = ", r->result->id);
    fprintf(g->out, "euc_code_%zu(",
        g->current_variant && g->current_variant->routine == r ? g->current_variant->id : r->id);
    bool comma = r->array_result || r->module_result || (r->result && r->result->binding_bounds) ||
        cgen_pointer_result_context(g, r);
    cgen_emit_result_interface(g, r, r->array_result, r->module_result, NULL, INTERFACE_LOCAL);
    if (r->module) {
        if (comma) fputs(", ", g->out);
        fprintf(g->out, "euc_self_%zu", r->module->id);
        if (r == r->module->initial.routine) {
            fputs(", euc_construct", g->out);
            for (ReceiverCapture *c = r->module->receivers; c; c = c->next)
                fprintf(g->out, ", euc_self_%zu", c->module->id);
        }
        comma = true;
    }
    for (Parameter *p = r->parameters; p; p = p->next) {
        if (comma) fputs(", ", g->out);
        cgen_emit_parameter_interface(g, p, NULL, INTERFACE_LOCAL);
        comma = true;
    }
    for (Capture *c = r->captures; c; c = c->next) {
        if (comma) fputs(", ", g->out);
        cgen_emit_capture_interface(g, c, c->place, INTERFACE_LOCAL, NULL);
        comma = true;
    }
    for (ModuleCapture *c = r->module_captures; c; c = c->next) {
        if (comma) fputs(", ", g->out);
        cgen_emit_module_capture_interface(g, c->instance, INTERFACE_LOCAL, NULL);
        comma = true;
    }
    if (cgen_routine_needs_location(g, r)) {
        if (comma) fputs(", ", g->out);
        fputs("euc_call_file, euc_call_line, euc_call_column", g->out);
    }
    fputs(");\n", g->out);
    if (r->result) cgen_set_initialized(g, r->result);
    if (r->result_passing == RESULT_NATIVE_AGGREGATE)
        fprintf(g->out, "memset(euc_ai_%zu, 1, sizeof euc_ai_%zu);\n", r->array_result->id, r->array_result->id);
}

static void prepare_array_parameter(Generator *g, Routine *r, Parameter *p,
    size_t memory_scope)
{
    AggregateStorage *a = p->array;
    for (TypeValue *t = a->types; t; t = t->next)
        if (t->implicit) {
            fprintf(g->out, "(void)euc_v_%zu;\n", t->implicit->id);
            if (cgen_type_value_has_binding(g, t)) fprintf(g->out, "(void)euc_binding_%zu;\n", t->implicit->id);
        }
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_record_source(g, p->type_syntax, &type_view);
    if (type_source) {
        cgen_inherit_type_values(g, a->types, type_source->types);
    } else cgen_freeze_type_values(g, a->types, false);
    CallBinding *saved = g->call_bindings;
    cgen_bind_type_values(g, a->types);
    if (g->context->has_type_preconditions && !type_source && !a->record_type)
        cgen_define_type(g, p->type_syntax);
    if (a->layout.dynamic) cgen_runtime_array_bounds(g, &a->layout, p->name);
    if (a->record_type) {
        Parameter *first = r->parameters;
        while (first != p && first->type_syntax != p->type_syntax) first = first->next;
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout))) {
            /* The caller checked module contracts before copying.
             * Keep the supplied frame's descriptor, rather than
             * constructing its definition in a foreign scope. */
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_actual_type_%zu; (void)euc_type_%zu;\n",
                a->record_type, a->id, a->record_type);
        } else if (first == p) {
            AggregateStorage type_view;
            AggregateStorage *source = cgen_stored_record_source(g, p->type_syntax, &type_view);
            if (source && source->record_type) fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu;\n",
                a->record_type, source->record_type);
            else {
                cgen_define_type(g, p->type_syntax);
                RecordEmission emission = cgen_record_emission_begin(g, true);
                size_t type = cgen_record_component_type(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned,
                    NULL, p->name, &emission.types, 0);
                if (a->types && cgen_aggregate_alias_profile(g, a))
                    cgen_aggregate_type_profile(g, p->type_syntax, a->types, type, p->name, &emission.types);
                g->emit_type_environment = false;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n", a->record_type, type);
                cgen_record_emission_end(g, &emission);
            }
        } else fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_type_%zu;\n", a->record_type, first->array->record_type);
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)))
            fprintf(g->out, "(void)euc_type_site_%zu;\n", a->id);
        else fprintf(g->out, "%s(euc_type_%zu, euc_actual_type_%zu, %s, "
            "euc_type_site_%zu.file, euc_type_site_%zu.line, euc_type_site_%zu.column);\n",
            a->reference ? "euc_record_require_type_checked" : "euc_record_require_assignable_checked",
            a->record_type, a->id, cgen_checks_enabled(g, p->name) ? "true" : "false",
            a->id, a->id, a->id);
        if (a->payload_type) {
            if (a->value_parameter) {
                cgen_ensure_memory_scope(g);
                fprintf(g->out, "if (!euc_record_layout_equal(euc_type_%zu, euc_actual_type_%zu)) {\n", a->record_type, a->id);
                AggregateStorage actual = *a, expected = *a;
                actual.record_type = ++g->serial;
                actual.payload_type = 0;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_actual_type_%zu;\n", actual.record_type, a->id);
                expected.payload_type = 0;
                AggregateStorage target = cgen_aggregate_runtime_view(g, &expected, p->name);
                AggregateStorage source = cgen_aggregate_runtime_view(g, &actual, p->name);
                fprintf(g->out, "EucRecordValue euc_parameter_%zu = euc_record_value_allocate(&euc_memory_%zu, euc_type_%zu, ", a->id, memory_scope, target.record_type);
                cgen_location(g, p->name->span); fputs(");\neuc_record_value_snapshot_checked(", g->out);
                fprintf(g->out, "euc_parameter_%zu, ", a->id);
                cgen_record_value_expression(g, &source);
                fputs(", false, ", g->out); cgen_location(g, p->name->span);
                fprintf(g->out, ");\neuc_a_%zu = euc_parameter_%zu.data;\n"
                    "euc_owner_%zu = euc_parameter_%zu.owner;\n}\n", a->id, a->id, a->id, a->id);
            }
            fprintf(g->out, "const EucRecordType *euc_type_%zu = %s_%zu;\n(void)euc_type_%zu;\n",
                a->payload_type, a->value_parameter ? "euc_type" : "euc_actual_type",
                a->value_parameter ? a->record_type : a->id, a->payload_type);
        }
    }
    cgen_restore_call_bindings(g, saved);
    fprintf(g->out, "(void)euc_a_%zu;\n(void)euc_owner_%zu;\n", a->id, a->id);

    if (a->reference) fprintf(g->out, "(void)euc_ai_%zu;\n", a->id);
    bool native_array = cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)) != NULL;
    if (!a->reference && !native_array && cgen_aggregate_needs_cleanup(g, a))
        (void)cgen_register_aggregate_value(g, a, p->name, false, false);
    if (a->shared_binding) {
        if (native_array) cgen_preserve_module_array_binding(g, a, p->name);
        else cgen_preserve_aggregate_binding(g, a, p->name);
    } else if (!a->reference && cgen_module_array_tracks_pointers(g, a))
        cgen_register_module_array_cleanup(g, a, p->name, true);
}

static void prepare_scalar_parameter(Generator *g, Parameter *p)
{
    if (g->checks && p->variable->reference)
        fprintf(g->out, "(void)euc_origin_%zu;\n", p->variable->id);
    if (!p->variable->reference && cgen_tracked_pointer(g, p->variable->type)) cgen_pointer_cleanup(g, p->variable, 0, false);
    if (p->variable->shared) {
        fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_binding_create(", p->variable->id);
        cgen_location(g, p->name->span);
        fprintf(g->out, ");\neuc_binding_%zu->value = euc_v_%zu;\n", p->variable->id, p->variable->id);
    }
    CallBinding *scalar_bindings = g->call_bindings;
    cgen_freeze_type_values(g, p->types, false);
    cgen_bind_type_values(g, p->types);
    if (p->variable->binding_bounds && p->variable->binding_bounds->value_profile)
        cgen_initialize_scalar_profile(g, p->variable, p->type_syntax, p->name);
    else {
        if (p->types) cgen_define_type(g, p->type_syntax);
        else cgen_define_scalar_type(g, p->type_syntax, p->variable->type);
        cgen_freeze_scalar_range(g, p->variable->type);
    }
    AstNode *parameter_declaration = p->name->symbol->declaration;
    if (p->name == parameter_declaration->as.declaration.names)
        cgen_freeze_pointer_collection(g, parameter_declaration);
    cgen_restore_call_bindings(g, scalar_bindings);
    if (g->checks && cgen_pointer_profile(g, parameter_declaration))
        fprintf(g->out, "(void)euc_pointer_actual_%zu; (void)euc_pointer_site_%zu;\n",
            p->variable->id, p->variable->id);
    if (cgen_checks_enabled(g, p->name) && p->variable->type.kind == TYPE_POINTER) {
        PointerCollection *profile = cgen_pointer_profile(g, parameter_declaration);
        if (profile) {
            fputs("euc_collection_require_type_identity((", g->out);
            cgen_collection_address(g, profile->slot);
            fprintf(g->out, ")->identity, euc_pointer_actual_%zu, euc_pointer_site_%zu.file, "
                "euc_pointer_site_%zu.line, euc_pointer_site_%zu.column);\n",
                p->variable->id, p->variable->id, p->variable->id, p->variable->id);
        }
        if (p->variable->reference) {
            fputs("if (", g->out); cgen_initialized_value(g, p->variable); fputs(") {\n", g->out);
        }
        AstNode selected = {0};
        Variable *storage = cgen_collection_storage(g,
            cgen_pointer_collection_site(g, p->variable->type, p->name, &selected));
        fputs("euc_collection_require(", g->out);
        cgen_collection_address(g, storage);
        fputs(", ", g->out); cgen_variable_value(g, p->variable); fputs(", ", g->out);
        cgen_location(g, p->name->span); fputs(");\n", g->out);
        if (p->variable->reference) fputs("}\n", g->out);
    }
    fprintf(g->out, "(void)euc_v_%zu;\n", p->variable->id);
    if (p->variable->reference) fprintf(g->out, "(void)euc_i_%zu;\n", p->variable->id);
}

static void prepare_scalar_result(Generator *g, Routine *r)
{
    AstNode *syntax = r->symbol->declaration->as.declaration.result->as.declaration.type;
    if (r->result->binding_bounds) {
        cgen_initialize_scalar_profile(g, r->result, syntax, r->symbol->declaration);
        ScalarBindingBounds *profile = r->result->binding_bounds;
        for (size_t i = 0; i < 2; i++) {
            Variable *cell = profile->values[i];
            if (!cell) continue;
            fprintf(g->out, "*euc_scalar_out_%zu = euc_v_%zu;\n", cell->id, cell->id);
        }
        for (TypeValue *t = profile->types; t; t = t->next) {
            if (t->profile_binding) {
                fprintf(g->out, "*euc_scalar_hold_out_%zu = euc_shared_binding_hold(euc_profile_owner_%zu, "
                    "euc_binding_%zu, true, ", t->implicit->id, r->result->id, t->implicit->id);
                cgen_location(g, r->symbol->declaration->span); fputs(");\n", g->out);
            } else fprintf(g->out, "*euc_scalar_out_%zu = euc_v_%zu;\n", t->implicit->id, t->implicit->id);
        }
    } else {
        cgen_define_scalar_type(g, syntax, r->result->type);
        cgen_freeze_scalar_range(g, r->result->type);
    }
    AstNode *result = r->symbol->declaration->as.declaration.result;
    cgen_freeze_pointer_collection(g, result);
    if (cgen_pointer_result_context(g, r)) {
        AstNode selected = {0};
        Variable *collection = cgen_collection_storage(g,
            cgen_pointer_collection_site(g, r->result_type, result->as.declaration.names, &selected));
        fprintf(g->out, "*euc_pointer_out_%zu = ", r->result->id);
        cgen_collection_address(g, collection); fputs(";\n", g->out);
        fprintf(g->out, "*euc_pointer_context_out_%zu = euc_collection_context_acquire(*euc_pointer_out_%zu);\n",
            r->result->id, r->result->id);
    }
}

static void prepare_array_result(Generator *g, Routine *r)
{
    AggregateStorage *a = r->array_result;
    AggregateStorage type_view;
    AggregateStorage *type_source = cgen_stored_record_source(g,
        r->symbol->declaration->as.declaration.result->as.declaration.type, &type_view);
    a->element_type = type_source ? cgen_module_stored_type_source(g, type_source, r->symbol->declaration) : NULL;
    if (a->record_type || cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout))) {
        a->memory_scope = a->id;
        fprintf(g->globals, "#define euc_memory_%zu (*euc_type_owner_%zu)\n", a->id, a->id);
        fprintf(g->out, "(void)euc_type_owner_%zu;\n", a->id);
    }
    for (TypeValue *t = a->types; t; t = t->next) {
        fprintf(g->out, "(void)euc_t_%zu;\n", t->id);
        if (cgen_type_value_has_binding(g, t)) fprintf(g->out, "(void)euc_binding_%zu;\n", t->shared_binding);
        if (cgen_structured_type_value(t->type)) { t->aggregate = NULL; t->module = NULL; }
    }
    if (r->result_passing == RESULT_DYNAMIC_AGGREGATE)
        for (ArrayLayout *dimension = &a->layout; dimension; dimension = dimension->child)
            if (dimension->dynamic) fprintf(g->out, "(void)euc_shape_%zu;\n", dimension->runtime_id);
    CallBinding *saved = g->call_bindings;
    cgen_bind_type_values(g, a->types);
    if (g->context->has_type_preconditions && !type_source && !a->record_type)
        cgen_define_type(g, r->symbol->declaration->as.declaration.result->as.declaration.type);
    if (a->layout.dynamic && r->result_passing != RESULT_DYNAMIC_AGGREGATE)
        cgen_runtime_array_bounds(g, &a->layout, r->symbol->declaration->as.declaration.result);
    if (a->record_type) {
        if (!type_source) cgen_define_type(g, r->symbol->declaration->as.declaration.result->as.declaration.type);
        RecordEmission emission = cgen_record_emission_begin(g, true);
        size_t type = type_source ? 0 : cgen_record_component_type(g, cgen_array_element_type(g, &a->layout),
            a->layout.is_unsigned, NULL, r->symbol->declaration, &emission.types, 0);
        g->emit_type_environment = false;
        size_t leaf = 0;
        if (cgen_runtime_record_array(g, a)) {
            if (!type_source) {
                ArrayLayout *element = &a->layout;
                while (element->child) element = element->child;
                /* Match declarations of the written element type before
                 * wrapping its descriptor as a supplied array leaf. */
                cgen_scalar_domain_parameters(g, type, element->element_syntax, &emission.types);
            }
            leaf = ++g->serial;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = ", leaf);
            if (type_source) fprintf(g->out, "euc_type_%zu;\n", type_source->record_type);
            else fprintf(g->out, "&euc_rt_%zu;\n", type);
            type = cgen_record_component_type(g, (ExpressionType){.kind = TYPE_ARRAY}, false,
                &a->layout, r->symbol->declaration, &emission.types, leaf);
            cgen_type_argument_environment(g, a->types, type, r->symbol->declaration, &emission.types);
        }
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_record_type_capture(euc_type_owner_%zu, ", a->record_type, a->id);
        if (type_source && !leaf) fprintf(g->out, "euc_type_%zu, ", type_source->record_type);
        else fprintf(g->out, "&euc_rt_%zu, ", type);
        cgen_location(g, r->symbol->declaration->span);
        fputs(");\n", g->out);
        if (cgen_aggregate_has_contexts(g, a)) {
            fprintf(g->out, "((EucRecordType *)euc_type_%zu)->result_context = euc_record_context_hold(euc_type_owner_%zu, euc_type_%zu, ",
                a->record_type, a->id, a->record_type);
            cgen_location(g, r->symbol->span); fputs(");\n", g->out);
        }
        if (leaf) {
            fprintf(g->out, "const EucRecordType *euc_result_type_%zu = euc_type_%zu;\n", a->id, a->record_type);
            fprintf(g->out, "euc_type_%zu = euc_type_%zu", a->record_type, a->record_type);
            for (ArrayLayout *dimension = &a->layout; dimension; dimension = dimension->child) fputs("->element", g->out);
            fputs(";\n", g->out);
            if (cgen_aggregate_has_contexts(g, a))
                fprintf(g->out, "((EucRecordType *)euc_type_%zu)->result_context = euc_result_type_%zu->result_context;\n", a->record_type, a->id);
        }
        if (!cgen_runtime_aggregate(g, a))
            fprintf(g->out, "*euc_type_out_%zu = euc_type_%zu;\n", a->id, a->record_type);
        cgen_record_emission_end(g, &emission);
    }
    if (cgen_runtime_aggregate(g, a)) {
        const char *allocate = cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout)) ?
            "euc_record_external_allocate" : "euc_record_value_allocate";
        fprintf(g->out, "EucRecordValue euc_storage_%zu = %s(euc_type_owner_%zu, %s_%zu, ",
            a->id, allocate, a->id, cgen_runtime_record_array(g, a) ? "euc_result_type" : "euc_type",
            cgen_runtime_record_array(g, a) ? a->id : a->record_type);
        cgen_location(g, r->symbol->declaration->as.declaration.result->span);
        fprintf(g->out, ");\n%s *euc_a_%zu = euc_storage_%zu.data;\n"
            "bool *euc_ai_%zu = euc_storage_%zu.flags;\n", cgen_storage_element_ctype(g, a), a->id, a->id, a->id, a->id);
        if (a->runtime_value) fprintf(g->out, "EucRecordValue euc_field_%zu = euc_storage_%zu; (void)euc_field_%zu;\n",
            a->runtime_value, a->id, a->runtime_value);
    } else if (!a->layout.dynamic) fprintf(g->out, "bool euc_ai_%zu[%zu] = {false};\n(void)euc_a_%zu;\n(void)euc_ai_%zu;\n",
            a->id, a->layout.count && cgen_element_flags(g, cgen_array_element_type(g, &a->layout)) ? a->layout.count * cgen_element_flags(g, cgen_array_element_type(g, &a->layout)) : 1, a->id, a->id);
    fprintf(g->out, "(void)euc_a_%zu;\n(void)euc_ai_%zu;\n", a->id, a->id);
    bool borrowed = g->borrowed_values;
    bool owned = cgen_aggregate_tracks_pointers(g, a) || cgen_module_array_tracks_pointers(g, a);
    g->borrowed_values = !owned;
    if (cgen_dynamic_record(g, a)) cgen_dynamic_record_initialize(g, a,
        cgen_record_layout(g, cgen_array_element_type(g, &a->layout), r->symbol->declaration));
    else cgen_array_initialize(g, a);
    g->borrowed_values = borrowed;
    cgen_restore_call_bindings(g, saved);
}

static void emit_routine_body(Generator *g, Routine *r)
{
    g->result_epoch = ++g->result_generation;
    for (ModuleNamespace *m = g->modules; m; m = m->next) {
        Symbol *prototype = cgen_module_definition_symbol(m);
        Symbol *argument = m->type->type_arguments ? cgen_module_argument_symbol(m->type->type_arguments) : NULL;
        if ((argument && cgen_storage_owner(g, argument) == r) ||
            (prototype && cgen_storage_owner(g, prototype) == r) ||
            (m->owner_receiver.instance && m->owner_receiver.instance->owner == r)) m->prepared = false;
    }
    g->current = r;
    for (Parameter *p = r->parameters; p; p = p->next)
        if (p->array) p->array->memory_owner = p->array->id;
    g->loops = 0;
    AstNode *definition = r->symbol->definition->as.declaration.body;
    AstNode *code = definition && definition->kind == AST_ROUTINE_BODY ? definition->as.routine.body : NULL;
    if (code && code->kind == AST_CODE) emit_machine_entry(g, r, code);
    cgen_signature(g, r);
    fputs(" {\n", g->functions);
    FILE *body_output = tmpfile();
    if (!body_output) { cgen_error(g, r->symbol->declaration, "cannot create temporary routine output"); return; }
    g->out = body_output;
    CleanupScope *saved_cleanup = g->cleanup;
    CleanupScope routine_scope = {.id = ++g->serial};
    g->cleanup = &routine_scope;
    if (r->module_result)
        (void)cgen_check_owned_module_contexts(g, cgen_module_place(g, r->module_result).module, r->symbol->declaration, 0);
    if (r->array_result && cgen_module_array_tracks_pointers(g, r->array_result))
        (void)cgen_check_owned_module_contexts(g,
            cgen_array_module_namespace(g, cgen_array_element_type(g, &r->array_result->layout)), r->symbol->declaration, 0);
    if (r->array_result && cgen_array_element_type(g, &r->array_result->layout).kind == TYPE_RECORD) {
        RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &r->array_result->layout), r->symbol->declaration);
        for (RecordDependency *d = layout ? layout->dependencies : NULL; d && !g->failed; d = d->next)
            if (cgen_storage_owner(g, cgen_storage_symbol(d->name->symbol)) == r && cgen_contains_tracked_pointers(g, d->name) && !d->shared) {
                cgen_error(g, r->symbol->declaration, "C generation does not yet support owned references in saved record initializer contexts");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, d->name->symbol->span,
                    "initializer dependency '%s' is declared here", d->name->symbol->name);
            }
    }
    cgen_captured_storage(g);
    if (r->check_module) {
        if (r->module)
            fprintf(g->out, "EucModule_%zu *euc_self_%zu = euc_instance;\n(void)euc_self_%zu;\n",
                r->module->id, r->module->id, r->module->id);
        else fputs("(void)euc_instance;\n", g->out);
        cgen_receiver_environment(g, r);
        cgen_module_environment(g, r->check_module, MODULE_ENV_LOAD);
        size_t condition = cgen_expression(g, r->check_module->type->as.type_form.invariant->as.assertion.condition);
        cgen_release_scope(g, &routine_scope, r->symbol->span);
        fprintf(g->out, "if (EUC_CHECKS) if (!euc_t_%zu) euc_invariant_fail(file, line, column, ", condition);
        cgen_quoted(g->out, r->check_module->declaration->as.declaration.names->as.text.data);
        fputs(", phase, ", g->out); cgen_location(g, r->check_module->type->as.type_form.invariant->span);
        fputs(");\n}\n", g->out);
        g->out = g->functions;
        if (routine_scope.allocated) fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n", routine_scope.id);
        cgen_copy_output(g, body_output, g->functions, r->symbol->definition);
        goto routine_output_done;
    }
    cgen_receiver_environment(g, r);
    if (r->module) fprintf(g->out, "(void)euc_self_%zu;\n", r->module->id);
    if (r->module && r == r->module->initial.routine) {
        cgen_module_environment(g, r->module, MODULE_ENV_STORE);
        check_import_pairs(g, r, r->module->type->scope);
        fputs("if (!euc_construct) return;\n", g->out);
        cgen_module_constructor_inputs(g, r->module);
    }
    for (ModuleCapture *c = r->module_captures; c; c = c->next) {
        fprintf(g->out, "(void)euc_m_%zu;\n", c->instance->id);
        if (c->instance->shared_binding) fprintf(g->out, "(void)euc_binding_%zu;\n", c->instance->id);
        if (g->write_hooks) fprintf(g->out, "(void)euc_mh_%zu;\n", c->instance->id);
    }
    cgen_routine_invariant_call(g, r, true);
    for (Capture *c = r->captures; c; c = c->next) {
        AggregateStorage *a = cgen_aggregate_storage(g, c->symbol);
        if (a) {
            if (a->shared_binding) fprintf(g->out, "(void)euc_binding_%zu;\n", a->id);
            fprintf(g->out, "(void)euc_a_%zu;\n(void)euc_owner_%zu;\n", a->id, a->id);
            if (a->record_type) fprintf(g->out, "(void)euc_type_%zu;\n", a->record_type);
            if (a->payload_type) fprintf(g->out, "(void)euc_type_%zu;\n", a->payload_type);
            if (!a->value_parameter) fprintf(g->out, "(void)euc_ai_%zu;\n", a->id);
            for (ArrayLayout *layout = &a->layout; layout; layout = layout->child)
                if (layout->dynamic) fprintf(g->out, "(void)euc_shape_%zu;\n", layout->runtime_id);
            for (TypeValue *t = a->types; t; t = t->next) fprintf(g->out, "(void)euc_t_%zu;\n", t->id);
        } else {
            Variable *v = cgen_variable(g, c->symbol);
            fprintf(g->out, "(void)euc_c_%zu;\n(void)euc_ci_%zu;\n", v->id, v->id);
            if (g->checks) fprintf(g->out, "(void)euc_origin_%zu;\n", v->id);
        }
        if (g->write_hooks && c->writable)
            fprintf(g->out, "(void)euc_hook_%zu;\n", a ? a->id : cgen_variable(g, c->symbol)->id);
    }
    for (Parameter *p = r->parameters; p && !g->failed; p = p->next) {
        if (p->module) {
            if (p->module_value && (p->module->shared_binding ||
                cgen_contains_tracked_pointers(g, cgen_module_place(g, p->module).module->type))) {
                cgen_register_module_snapshot(g, p->module, p->name);
            }
            fprintf(g->out, "(void)euc_m_%zu;\n", p->module->id);
            if (g->write_hooks) fprintf(g->out, "(void)euc_mh_%zu;\n", p->module->id);
            continue;
        }
        if (g->write_hooks && (p->array ? p->array->reference && !p->array->readonly :
            p->variable->reference && !p->variable->readonly))
            fprintf(g->out, "(void)euc_hook_%zu;\n", p->array ? p->array->id : p->variable->id);
        if (p->array) {
            prepare_array_parameter(g, r, p, routine_scope.id);
            continue;
        }
        prepare_scalar_parameter(g, p);
    }
    if (r->result) prepare_scalar_result(g, r);
    if (r->array_result) prepare_array_result(g, r);
    if (r->module_result) {
        AstNode *result = r->symbol->declaration->as.declaration.result;
        if (!cgen_module_retained_type(g, result->as.declaration.type))
            cgen_module_definition(g, cgen_module_place(g, r->module_result).module->type, result);
        if (r->module_result->type_receiver) {
            r->module_result->type_owner = cgen_module_type_owner(g, result->as.declaration.type);
            r->module_result->type_environment = cgen_module_type_environment(g, result->as.declaration.type, NULL);
            r->module_result->stored_type = cgen_module_retained_type(g, result->as.declaration.type);
            if (!g->failed && (!r->module_result->type_owner || !r->module_result->type_environment))
                cgen_error(g, result, "module result type requires an addressable defining instance");
        }
        cgen_module_initialize(g, cgen_module_place(g, r->module_result).module, r->module_result, result->span, 0);
    }
    if (r->result)
        fprintf(g->out, "%s euc_v_%zu = {0};\nbool euc_i_%zu = false;\n",
                cgen_native_ctype(g, r->result_type, r->result_unsigned), r->result->id, r->result->id);
    AstNode *body = r->symbol->definition->as.declaration.body;
    if (!body || body->kind != AST_ROUTINE_BODY) {
        cgen_error(g, r->symbol->definition, "C generation requires an ordinary routine body");
        goto routine_output_done;
    }
    if (r->module && r == r->module->initial.routine) {
        CleanupScope fields_scope = {.id = r->module->id, .parent = &routine_scope};
        if (r->module->memory) g->cleanup = &fields_scope;
        bool entry = r->module->type == g->entry_module;
        if (entry && g->multiple_entry_instances)
            fprintf(g->out, "if (euc_self_%zu != &euc_start) {\n", r->module->id);
        if (!entry || g->multiple_entry_instances) {
            for (AstNode *d = r->module->type->as.type_form.members; d && !g->failed; d = d->next)
                if (d->kind == AST_TYPE_DECL) {
                    CallBinding *saved = g->call_bindings;
                    cgen_freeze_pointer_collection(g, d);
                    cgen_restore_call_bindings(g, saved);
                }
                else if (d->kind == AST_VAR_DECL || d->kind == AST_BIND_DECL || d->kind == AST_ASSERT) cgen_declaration(g, d);
        }
        if (entry && g->multiple_entry_instances) fputs("}\n", g->out);
        g->cleanup = &routine_scope;
    }
    if (!r->module || r != r->module->initial.routine ||
        r->symbol->declaration->scope != r->module->type->scope)
        check_import_pairs(g, r, r->symbol->declaration->scope);
    if (r->module && r == r->module->initial.routine)
        check_export_pairs(g, r);
    AstNode *contracts = r->symbol->declaration->as.declaration.body;
    cgen_statement(g, contracts->as.routine.pre);
    if (cgen_io_routine_body(g, r)) { /* Built-in body uses the ordinary call ABI. */ }
    else if (body->as.routine.body && body->as.routine.body->kind == AST_CODE) emit_machine_call(g, r);
    else cgen_statement(g, body->as.routine.body);
    fprintf(g->out, "goto euc_return_%zu;\neuc_return_%zu: ;\n", r->id, r->id);
    cgen_statement(g, contracts->as.routine.post);
    cgen_routine_invariant_call(g, r, false);
    if (r->module && r == r->module->final.routine)
        cgen_module_finalize_components(g, r->module);
    if (r->array_result)
        cgen_value_ready(g, cgen_aggregate_place(g, r->array_result), r->symbol->definition,
                    VALUE_RETURN);
    if (r->result_passing == RESULT_DESCRIBED_AGGREGATE)
        fprintf(g->out, "euc_storage_%zu.initialized = true; euc_storage_%zu.readonly = true;\n"
            "*euc_result_out_%zu = euc_storage_%zu;\n", r->array_result->id, r->array_result->id,
            r->array_result->id, r->array_result->id);
    if (r->module_result) cgen_module_result_finish(g, r);
    if (r->array_result && cgen_array_module_namespace(g, cgen_array_element_type(g, &r->array_result->layout))) {
        fputs("EucModuleFreeze euc_freeze_state = {0};\nEucModuleFreeze *euc_freeze = &euc_freeze_state;\n(void)euc_freeze;\n", g->out);
        cgen_module_array_result_environment(g, r->array_result, r->symbol->declaration->as.declaration.result,
            r->array_result->memory_scope);
        fputs("euc_memory_release(&euc_freeze_state.scratch);\n", g->out);
    }
    cgen_release_scope(g, &routine_scope, cgen_scope_end(r->symbol->definition->span));
    if (r->module_result) {
        AstNode *result = r->symbol->declaration->as.declaration.result;
        cgen_module_result_ready(g, result->as.declaration.names, result, 0);
    }
    if (r->result) {
        if (cgen_checks_enabled(g, r->symbol->definition)) {
            fprintf(g->out, "if (EUC_CHECKS) if (!euc_i_%zu) euc_check_fail(", r->result->id);
            cgen_location(g, r->symbol->definition->span);
            fputs(", \"function returned without an initialized result\");\n", g->out);
        }
        fprintf(g->out, "(void)euc_i_%zu;\nreturn euc_v_%zu;\n", r->result->id, r->result->id);
    } else fputs("return;\n", g->out);
    fputs("}\n", g->out);
    g->out = g->functions;
    if (routine_scope.allocated) fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n", routine_scope.id);
    cgen_copy_output(g, body_output, g->functions, r->symbol->definition);
routine_output_done:
    g->out = g->functions;
    fclose(body_output);
    g->cleanup = saved_cleanup;
}

/* ItsType results retain the actual parameter's native element representation.
 * Follow syntax only: preparing the ABI must not evaluate an argument. */
static AggregateStorage *array_binding_source(Generator *g, AstNode *source)
{
    AggregateStorage *fallback = NULL;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, source)) {
        if (source->kind == AST_APPLY && !cgen_routine(g, source->as.apply.callee->symbol) &&
            semantic_expression_type(g->context, source->as.apply.callee).kind == TYPE_ARRAY) {
            source = source->as.apply.callee;
            continue;
        }
        AggregateStorage *value = cgen_aggregate_storage(g, source->symbol);
        if (value) return value;
        AstNode *callee = source->kind == AST_APPLY ? source->as.apply.callee : source;
        Routine *called = cgen_routine(g, callee->symbol);
        if (!called || !called->array_result) return fallback;
        fallback = called->array_result;
        AstNode *receiver = fallback->layout.type_receiver, *next = NULL;
        if (receiver && receiver->kind == AST_NAME && source->kind == AST_APPLY) {
            AstNode *actual = source->as.apply.arguments;
            for (Parameter *p = called->parameters; p && actual; p = p->next, actual = actual->next)
                if (p->name->symbol == receiver->symbol) { next = actual; break; }
        }
        if (!next) return fallback;
        source = next;
    }
    return fallback;
}

/* Captured locals are declared in the C prologue. Resolve their native
 * element ABI from already specialized parameters before emitting it. */
void cgen_prepare_routine_array_bindings(Generator *g, Routine *owner)
{
    size_t remaining = 1;
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->captured) remaining++;
    bool changed;
    do {
        changed = false;
        for (AggregateStorage *a = g->aggregates; a; a = a->next) {
            if (!a->captured || a->module || !a->symbol ||
                (owner ? a->owner != owner : a->symbol->scope->kind != SCOPE_MODULE) ||
                !cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout))) continue;
            AstNode *d = a->symbol->declaration;
            AstNode *source = d->kind == AST_CONST_DECL ? d->as.declaration.value :
                d->kind == AST_BINDING ? d->as.binding.value : NULL;
            AggregateStorage *value = array_binding_source(g, source);
            if (value && !a->types && value->types)
                a->types = cgen_copy_type_values(g, value->types);
            if (!value || !cgen_array_module_namespace(g, cgen_array_element_type(g, &value->layout)) ||
                cgen_array_element_type(g, &value->layout).identity == cgen_array_element_type(g, &a->layout).identity) continue;
            cgen_set_array_element(a, cgen_array_element_type(g, &value->layout));
            changed = true;
        }
    } while (changed && --remaining);
    if (changed) cgen_error(g, owner ? owner->symbol->declaration : g->context->program,
        "recursive native module array bindings");
    if (!owner)
        for (AggregateStorage *a = g->aggregates; a; a = a->next)
            if (a->captured && !a->module && a->symbol && a->symbol->scope->kind == SCOPE_MODULE &&
                cgen_array_module_namespace(g, cgen_array_element_type(g, &a->layout))) a->declared_element = cgen_array_element_type(g, &a->layout);
}

static void emit_routine(Generator *g, Routine *r)
{
    for (Variable *value = g->variables; value; value = value->next)
        if (value->argument_snapshot && value->owner == r) value->initialized = false;
    for (AggregateStorage *value = g->aggregates; value; value = value->next)
        if (value->argument_snapshot && value->owner == r) value->initialized = false;
    for (ModuleInstance *value = g->instances; value; value = value->next)
        if (value->argument_snapshot && value->owner == r) value->initialized = false;
    cgen_prepare_routine_array_bindings(g, r);
    size_t count = 0;
    if (!g->current_variant)
        for (ModuleCapture *c = r->module_captures; c; c = c->next) count++;
    ModuleReferenceBinding *bindings = count ? calloc(count, sizeof(*bindings)) : NULL;
    if (count && !bindings) { cgen_error(g, r->symbol->declaration, "out of memory while preparing the declared module capture ABI"); return; }
    size_t index = 0;
    if (!g->current_variant)
        for (ModuleCapture *c = r->module_captures; c; c = c->next)
            bindings[index++] = (ModuleReferenceBinding){.instance = c->instance, .module = c->instance->declared_module};
    const ModuleReferenceBinding *previous = g->native_bindings;
    size_t previous_count = g->native_binding_count;
    g->native_bindings = bindings; g->native_binding_count = count;
    emit_routine_body(g, r);
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->owner == r && (i->profile_slot || (i->symbol &&
            i->symbol->kind != SYMBOL_PARAMETER && !i->parent && !i->receiver))) {
            i->module = i->declared_module; i->identity = NULL; i->context = NULL;
        }
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->owner == r && !a->module && a->symbol && a->symbol->kind != SYMBOL_PARAMETER &&
            cgen_array_module_namespace(g, a->declared_element))
            cgen_set_array_element(a, a->declared_element);
    g->native_bindings = previous; g->native_binding_count = previous_count;
    free(bindings);
}

static void emit_zone_adapter(Generator *g, ZoneAdapter *adapter)
{
    FILE *out = g->out;
    Routine *current = g->current;
    DefinitionContext definition = g->definition;
    ModuleInstance receiver = {.module = adapter->module, .self = true, .context = adapter->context};
    Routine callback = {.module = adapter->module, .symbol = adapter->module->initial.routine->symbol};
    g->current = &callback; g->out = g->functions;
    g->definition = (DefinitionContext){&receiver, &receiver};
    for (unsigned mode = 0; mode < 2 && !g->failed; mode++) {
        bool allocate = mode == 0;
        Symbol *symbol = (Symbol *)scope_find_local(adapter->module->type->scope,
            allocate ? "Allocate" : "Deallocate", allocate ? 8 : 10);
        Routine *called = cgen_routine(g, symbol);
        if (!called) { cgen_error(g, adapter->site, "C generation cannot locate zone allocation routines"); break; }
        size_t id = cgen_routine_call_variant(g, called, NULL, adapter->site, &receiver, NULL);
        if (allocate)
            fprintf(g->out, "static EucZoneAllocation euc_zone_allocate_%zu(void *receiver, size_t size, size_t alignment, const char *file, size_t line, size_t column) {\n"
                "EucPointer pointer = NULL; bool initialized = false; (void)initialized;\n", adapter->id);
        else fprintf(g->out, "static void euc_zone_deallocate_%zu(void *receiver, EucPointer pointer, size_t size, const char *file, size_t line, size_t column) {\n", adapter->id);
        fprintf(g->out, "EucModule_%zu *euc_self_%zu = receiver; (void)euc_self_%zu;\n"
            "(void)file; (void)line; (void)column;\n", adapter->module->id, adapter->module->id, adapter->module->id);
        if (!allocate && called->parameters && cgen_tracked_pointer(g, called->parameters->variable->type)) {
            fputs("euc_collection_retain_checked(pointer, ", g->out);
            cgen_reference_checking(g, called->parameters->name);
            fputs(", file, line, column);\n", g->out);
        }
        fprintf(g->out, "euc_r_%zu(", id);
        cgen_module_pointer(g, &receiver);
        if (allocate) {
            fputs(", (uint64_t)size, (uint64_t)alignment, &pointer, &initialized", g->out);
            if (g->checks) fputs(", (EucReferenceOrigin){0}", g->out);
            if (g->write_hooks) fputs(", (EucInvariant){0}", g->out);
        } else fputs(", pointer, (uint64_t)size", g->out);
        for (Capture *capture = called->captures; capture && !g->failed; capture = capture->next) {
            ModuleInstance *source = cgen_module_environment_supplies(g, adapter->module, capture->symbol) ?
                &receiver : cgen_module_capture_source(g, adapter->module, capture->symbol);
            fputs(", ", g->out);
            cgen_emit_capture_interface(g, capture, capture->place, INTERFACE_ARGUMENT, source);
        }
        for (ModuleCapture *capture = called->module_captures; capture; capture = capture->next) {
            fputs(", ", g->out);
            cgen_emit_module_capture_interface(g, capture->instance, INTERFACE_ARGUMENT, &receiver);
        }
        if (cgen_routine_checks_invariant(g, called)) fputs(", file, line, column", g->out);
        fputs(");\n", g->out);
        if (allocate)
            fputs("if (!initialized) euc_fail(file, line, column, \"zone Allocate did not initialize its result\");\n"
                "return (EucZoneAllocation){pointer, euc_collection_zone_storage(pointer, file, line, column)};\n", g->out);
        else if (called->parameters && cgen_tracked_pointer(g, called->parameters->variable->type))
            fputs("euc_collection_release(pointer, file, line, column);\n", g->out);
        fputs("}\n", g->out);
    }
    g->out = out; g->current = current; g->definition = definition;
}

void cgen_emit_routines(Generator *g)
{
    FILE *saved = g->out;
    CallBinding *outer_bindings = g->call_bindings;
    g->call_bindings = NULL;
    g->out = g->functions;
    for (Routine *r = g->routines; r && !g->failed; r = r->next) {
        IntegerScope scope = cgen_integer_enter(g, r, NULL);
        emit_routine(g, r);
        cgen_integer_leave(scope);
        cgen_restore_call_bindings(g, NULL);
    }
    bool progress;
    do {
        progress = false;
        for (ZoneAdapter *zone = g->zones; zone && !g->failed; zone = zone->next) {
            if (zone->emitted) continue;
            zone->emitted = progress = true;
            emit_zone_adapter(g, zone);
            cgen_restore_call_bindings(g, NULL);
        }
        for (RoutineVariant *v = g->variants; v && !g->failed; v = v->next) {
            if (v->emitted) continue;
            v->emitted = progress = true;
            bind_variant_arrays(v);
            g->current_variant = v;
            IntegerScope scope = cgen_integer_enter(g, v->routine, v->integers);
            emit_routine(g, v->routine);
            cgen_integer_leave(scope);
            cgen_restore_call_bindings(g, NULL);
            g->current_variant = NULL;
        }
        for (ModuleFreezeRoutine *f = g->freezers; f && !g->failed; f = f->next) {
            unsigned pending = cgen_module_helper_features(f) & ~f->emitted;
            if (!pending) continue;
            f->emitted |= pending; progress = true;
            cgen_emit_module_freezer(g, f, pending);
            cgen_restore_call_bindings(g, NULL);
            if ((pending & (1u << MODULE_NATIVE_HELPER)) && !g->failed) cgen_emit_native_module(g, f);
            cgen_restore_call_bindings(g, NULL);
            if ((pending & (1u << MODULE_EXTERNAL_HELPER)) && !g->failed) cgen_emit_machine_module(g, f);
            cgen_restore_call_bindings(g, NULL);
            if ((pending & (1u << MODULE_MEASURE_HELPER)) && !g->failed) cgen_emit_module_measure(g, f);
            cgen_restore_call_bindings(g, NULL);
        }
    } while (progress && !g->failed);
    for (ModuleNamespace *module = g->modules; module && !g->failed; module = module->next) {
        if (!module->invariant.routine) continue;
        fprintf(g->functions, "static void euc_w_%zu(void *euc_instance, const char *file, size_t line, size_t column, const char *phase) {\n", module->write_check);
        fprintf(g->functions, "if (((EucModule_%zu *)euc_instance)->invariant_live) ", module->id);
        fprintf(g->functions, "euc_r_%zu(euc_instance, file, line, column, phase);\n}\n", module->invariant.routine->id);
    }
    for (ModuleReferenceContext *c = g->reference_contexts; c && !g->failed; c = c->next) {
        if (!c->write_check) continue;
        fprintf(g->functions, "static void euc_w_%zu(void *instance, const char *file, size_t line, size_t column, const char *phase) {\n", c->write_check);
        fprintf(g->functions, "if (((EucModule_%zu *)instance)->invariant_live) euc_r_%zu(instance, file, line, column, phase);\n}\n",
            c->module->id, c->checker);
    }
    g->out = saved;
    g->current = NULL;
    g->call_bindings = outer_bindings;
}
