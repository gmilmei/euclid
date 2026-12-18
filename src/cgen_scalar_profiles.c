#include "cgen_types.h"
#include "cgen_types_internal.h"
#include "legality.h"
#include "cgen_integer.h"
#include "worklist.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_collections.h"
#include "cgen_machine.h"
#include "type_access.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Scalar ranges, stored scalar profiles, converter domains and signedness. */
bool cgen_runtime_scalar_range(Generator *g, ExpressionType type)
{
    return type.range &&
        (constant_evaluate(type.range->as.range.lower, &g->context->diagnostics).kind == CONSTANT_UNKNOWN ||
         constant_evaluate(type.range->as.range.upper, &g->context->diagnostics).kind == CONSTANT_UNKNOWN);
}

ScalarBounds *cgen_type_frozen_scalar_bounds(Generator *g, ExpressionType type)
{
    for (ScalarBounds *b = g->scalar_bounds; b; b = b->next)
        if (b->range == type.range && b->owner == g->current && b->epoch == g->result_epoch) return b;
    return NULL;
}

static ScalarBindingBounds *scalar_range_inputs(Generator *g, AstNode *range)
{
    for (ScalarBindingBounds *inputs = g->binding_bounds; inputs; inputs = inputs->next)
        if (inputs->range == range) return inputs;
    return NULL;
}

/* Local type declarations and routine activations evaluate their bounds once.
 * Other lexical activations read the same immutable inputs through captures. */
ScalarBounds cgen_scalar_range_bounds(Generator *g, ExpressionType type, bool snapshot)
{
    ScalarBounds *saved = snapshot && !g->definition.environment ? cgen_type_frozen_scalar_bounds(g, type) : NULL;
    if (saved) {
        cgen_collection_capture_value(g, type.range->as.range.lower, saved->lower);
        cgen_collection_capture_value(g, type.range->as.range.upper, saved->upper);
        return *saved;
    }
    ScalarBindingBounds *inputs = scalar_range_inputs(g, type.range);
    if (inputs && (snapshot || inputs->values[0]->owner != g->current)) {
        ScalarBounds bounds = {.range = type.range, .owner = g->current, .epoch = g->result_epoch,
            .lower_profile = inputs->values[0], .upper_profile = inputs->values[1]};
        bounds.lower = cgen_expression(g, &inputs->names[0]); bounds.lower_unsigned = g->last_unsigned;
        bounds.upper = cgen_expression(g, &inputs->names[1]); bounds.upper_unsigned = g->last_unsigned;
        return bounds;
    }
    if (g->range_callee) {
        cgen_bind_type_argument_recipes(g, g->range_callee, type.range->as.range.lower);
        cgen_bind_type_argument_recipes(g, g->range_callee, type.range->as.range.upper);
    }
    ScalarBounds bounds = {.range = type.range, .owner = g->current, .epoch = g->result_epoch};
    AstNode *ends[] = {type.range->as.range.lower, type.range->as.range.upper};
    size_t values[2]; bool unsigned_values[2]; Variable *profiles[2] = {0};
    for (size_t i = 0; i < 2; i++) {
        if (cgen_scalar_domain_runtime_arguments(g, ends[i])) {
            ScalarResult value = cgen_expression_value(g, ends[i]);
            values[i] = value.value; profiles[i] = value.source;
        } else values[i] = cgen_expression(g, ends[i]);
        unsigned_values[i] = g->last_unsigned;
    }
    bounds.lower = values[0]; bounds.lower_unsigned = unsigned_values[0]; bounds.lower_profile = profiles[0];
    bounds.upper = values[1]; bounds.upper_unsigned = unsigned_values[1]; bounds.upper_profile = profiles[1];
    return bounds;
}

static size_t scalar_literal_bound(Generator *g, ExpressionType base, ConstantValue value)
{
    size_t id = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, base, cgen_unsigned_constant(value)), id);
    cgen_literal(g, value); fputs(";\n", g->out);
    return id;
}

/* Domain queries share the frozen bounds used by set constructors. */
ScalarBounds cgen_scalar_domain_bounds(Generator *g, AstNode *domain)
{
    ExpressionType type = semantic_expression_type(g->context, domain);
    ScalarBounds bounds = {0};
    AstNode *receiver = cgen_array_index_receiver(domain);
    if (receiver && !semantic_expression_type(g->context, receiver).denotes_type) {
        AggregateStorage *array = cgen_aggregate_value(g, receiver);
        if (!array) return bounds;
        bounds.lower_unsigned = cgen_array_bound_unsigned(&array->layout, false);
        bounds.upper_unsigned = cgen_array_bound_unsigned(&array->layout, true);
        bounds.lower = ++g->serial; bounds.upper = ++g->serial;
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, type, bounds.lower_unsigned), bounds.lower);
        cgen_array_bound(g, &array->layout, false); fputs(";\n", g->out);
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, type, bounds.upper_unsigned), bounds.upper);
        cgen_array_bound(g, &array->layout, true); fputs(";\n", g->out);
    } else if (type.range) {
        AstNode *stored = cgen_type_component_receiver(domain, "ItsType");
        Variable *source = stored ? cgen_scalar_target(g, stored) : NULL;
        if (source) {
            bounds.range = type.range;
            bounds.lower = cgen_storage_range_bound(g, source, domain, false);
            bounds.lower_unsigned = g->last_unsigned;
            bounds.upper = cgen_storage_range_bound(g, source, domain, true);
            bounds.upper_unsigned = g->last_unsigned;
            bounds.lower_profile = bounds.upper_profile = source;
        } else bounds = cgen_scalar_range_bounds(g, type, domain->kind != AST_RANGE);
    } else {
        ConstantValue first, last;
        if (!constant_simple_bounds(domain, &first, &last, &g->context->diagnostics)) {
            cgen_error(g, domain, "cannot determine the bounds of this index type"); return bounds;
        }
        bounds.lower = scalar_literal_bound(g, type, first);
        bounds.upper = scalar_literal_bound(g, type, last);
        bounds.lower_unsigned = cgen_unsigned_constant(first);
        bounds.upper_unsigned = cgen_unsigned_constant(last);
    }
    return bounds;
}

void cgen_freeze_scalar_range(Generator *g, ExpressionType type)
{
    if (!cgen_runtime_scalar_range(g, type) || g->failed) return;
    if (cgen_type_frozen_scalar_bounds(g, type)) return;
    ScalarBounds *bounds = malloc(sizeof(*bounds));
    if (!bounds) { cgen_error(g, type.range, "out of memory while retaining scalar subrange bounds"); return; }
    *bounds = cgen_scalar_range_bounds(g, type, false);
    ScalarBindingBounds *inputs = scalar_range_inputs(g, type.range);
    if (inputs && inputs->values[0]->owner == g->current) {
        Variable *profiles[] = {bounds->lower_profile, bounds->upper_profile};
        AstNode *ends[] = {type.range->as.range.lower, type.range->as.range.upper};
        size_t values[] = {bounds->lower, bounds->upper};
        for (size_t i = 0; i < 2 && !g->failed; i++) {
            cgen_value_copy(g, cgen_native_place(g, inputs->values[i]), (ValueOperand){.temporary = values[i], .site = ends[i]});
            cgen_copy_scalar_profile(g, inputs->values[i], profiles[i], ends[i]);
            inputs->values[i]->initialized = true;
        }
        bounds->lower_profile = inputs->values[0]; bounds->upper_profile = inputs->values[1];
    }
    bounds->next = g->scalar_bounds; g->scalar_bounds = bounds;
    fprintf(g->out, "(void)euc_t_%zu; (void)euc_t_%zu;\n", bounds->lower, bounds->upper);
}

size_t cgen_storage_range_bound(Generator *g, Variable *value, AstNode *site, bool upper)
{
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    ModuleInstance self = {.self = true, .module = value->module};
    ModuleInstance *receiver = value->receiver ? value->receiver : value->module ? &self : NULL;
    if (receiver) g->definition = (DefinitionContext){receiver, receiver};
    ScalarBounds *saved = !g->definition.environment ? cgen_type_frozen_scalar_bounds(g, value->type) : NULL;
    size_t result;
    if (value->binding_bounds) {
        AstNode bound = value->binding_bounds->names[upper]; bound.span = site->span;
        result = cgen_expression(g, &bound);
    } else if (value->runtime_value) {
        result = ++g->serial;
        fprintf(g->out, "const %s euc_t_%zu = %s(euc_field_%zu.type->%s, ",
            cgen_native_ctype(g, value->type, value->is_unsigned), result,
            value->is_unsigned ? "euc_record_unsigned_ordinal" : "euc_record_signed_ordinal",
            value->runtime_value, upper ? "upper" : "lower");
        cgen_location(g, site->span); fputs(");\n", g->out);
        g->last_unsigned = value->is_unsigned;
    } else if (saved) {
        result = upper ? saved->upper : saved->lower;
        g->last_unsigned = upper ? saved->upper_unsigned : saved->lower_unsigned;
    } else result = cgen_expression(g, upper ? value->type.range->as.range.upper : value->type.range->as.range.lower);
    g->definition = (DefinitionContext){environment, owner};
    return result;
}

Variable *cgen_scalar_type_parameter(Generator *g, AstNode *selection)
{
    if (selection->kind != AST_SELECT || !selection->symbol || !record_model_actual(selection->symbol)) return NULL;
    AstNode *base = selection->as.select.base;
    AstNode *receiver = cgen_type_component_receiver(base, "ItsType");
    if (receiver) base = receiver;
    Variable *value = cgen_variable(g, base->symbol);
    ScalarBindingBounds *profile = value ? value->binding_bounds : NULL;
    if (!profile || !profile->value_profile) return NULL;
    Symbol *formal = selection->symbol->type_formal ? selection->symbol->type_formal :
        selection->symbol->declaration->as.declaration.names->symbol;
    for (TypeValue *t = profile->types; t; t = t->next)
        if (cgen_module_original_symbol(t->formal) == cgen_module_original_symbol(formal)) return t->implicit;
    return NULL;
}

static void copy_scalar_profile_binding(Generator *g, Variable *target, TypeValue *input, AstNode *site)
{
    if (!input->shared_binding) {
        cgen_error(g, site, "scalar profile input has no constant binding");
        return;
    }
    if (cgen_structured_type_value(input->type)) {
        fprintf(g->out, "euc_shared_binding_describe(euc_binding_%zu, euc_t_%zu, ", input->shared_binding, input->id);
        cgen_location(g, site->span); fputs(");\n", g->out);
    }
    cgen_alias_argument_binding(g, target, input->shared_binding, site);
}

void cgen_initialize_scalar_profile(Generator *g, Variable *value, AstNode *syntax, AstNode *site)
{
    ScalarBindingBounds *profile = value->binding_bounds;
    if (!profile || !profile->value_profile) return;
    AstNode *receiver = cgen_type_component_receiver(syntax, "ItsType");
    if (receiver) {
        cgen_copy_scalar_profile(g, value, cgen_scalar_target(g, receiver), receiver);
        return;
    }
    CallBinding *saved = g->call_bindings;
    for (TypeValue *t = profile->types; t && !g->failed; t = t->next) {
        TypeValue schema = *t; schema.next = NULL;
        TypeValue *recipe = cgen_copy_type_values(g, &schema);
        if (!recipe) break;
        recipe->implicit = NULL; recipe->profile_binding = false;
        cgen_freeze_type_value(g, recipe, false, false);
        if (g->failed) break;
        if (t->profile_binding) copy_scalar_profile_binding(g, t->implicit, recipe, site);
        else cgen_value_copy(g, cgen_native_place(g, t->implicit), (ValueOperand){.temporary = recipe->id, .site = site});
        t->implicit->initialized = true;
        cgen_bind_type_input(g, recipe);
    }
    cgen_define_type(g, syntax);
    cgen_freeze_scalar_range(g, value->type);
    ScalarBounds bounds = value->type.range ? cgen_scalar_range_bounds(g, value->type, true) : (ScalarBounds){0};
    for (size_t i = 0; i < 2; i++) {
        Variable *cell = profile->values[i];
        if (!cell) continue;
        size_t bound = i ? bounds.upper : bounds.lower;
        bound = cgen_convert(g, bound, i ? bounds.upper_unsigned : bounds.lower_unsigned, cell->is_unsigned, site);
        cgen_value_copy(g, cgen_native_place(g, cell), (ValueOperand){.temporary = bound, .site = site});
        cell->initialized = true;
    }
    cgen_restore_call_bindings(g, saved);
}

TypeValue *cgen_type_scalar_profile_inputs(Generator *g, Variable *source, AstNode *site)
{
    if (source && source->runtime_value && cgen_collection_access_node(g, source->site))
        return cgen_collection_object_values(g, source->site, source->runtime_value);
    if (!source || !source->binding_bounds || !source->binding_bounds->value_profile)
        return cgen_array_type_values(g, site, g->current, false);
    TypeValue *inputs = cgen_copy_type_values(g, source->binding_bounds->types);
    /* These cells were checked when stored. A departed definition's bounds
     * must not be evaluated again; the receiving formal checks its own type. */
    for (TypeValue *t = inputs; t; t = t->next) t->type.range = NULL;
    return inputs;
}

TypeValue *cgen_type_scalar_argument(TypeValue *values, Symbol *formal)
{
    for (; values; values = values->next)
        if (cgen_module_original_symbol(values->formal) == cgen_module_original_symbol(formal)) return values;
    return NULL;
}

bool cgen_type_stored_owner_input(const TypeValue *value)
{
    return value->selected_argument.kind == AST_SELECT || value->definition_receiver;
}

static void scalar_argument_value(Generator *g, TypeValue *value, Variable *storage)
{
    DefinitionContext saved = g->definition;
    ModuleInstance self = {.self = true, .module = storage ? storage->module : NULL};
    ModuleInstance *receiver = storage ? storage->receiver ? storage->receiver : storage->module ? &self : NULL : NULL;
    if (receiver) g->definition = (DefinitionContext){receiver, receiver};
    cgen_freeze_type_value(g, value, false, false);
    g->definition = saved;
}

/* Within its defining scope an exported alias expands to its underlying
 * opaque domain. Public profile inputs belong to a different boundary. */
static AstNode *scalar_visible_context(Generator *g, AstNode *syntax, Scope *scope, AstNode *view)
{
    AstNode *original = syntax;
    if (syntax && !semantic_expression_type(g->context, syntax).denotes_type)
        syntax = semantic_value_type_syntax(syntax);
    Symbol *visible = cgen_module_original_symbol(semantic_type_identity(syntax, scope));
    if (!visible || visible == cgen_module_original_symbol(semantic_type_identity(syntax, NULL))) return original;
    AstNode *arguments = syntax ? syntax->type_arguments : NULL;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        if (visible == cgen_module_original_symbol(semantic_type_identity(syntax, NULL))) {
            *view = *syntax;
            if (arguments) view->type_arguments = arguments;
            return view;
        }
        if (syntax->kind == AST_APPLY) {
            AstNode *definition = cgen_projected_type_definition(g, syntax);
            syntax = definition ? definition : syntax->as.apply.callee;
        } else if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType"))
            syntax = semantic_value_type_syntax(syntax->as.select.base);
        else syntax = semantic_type_alias_target(syntax);
    }
    return original;
}

/* Read completed aggregate inputs without visiting a producer's recipe. */
static TypeValue *aggregate_context_inputs(Generator *g, AggregateStorage *storage, AstNode *syntax, AstNode *site)
{
    TypeValue *schema = cgen_array_type_values(g, syntax, g->current, false);
    TypeValue *values = storage->types ? cgen_copy_type_values(g, storage->types) : schema;
    TypeValue **tail = &values;
    while (*tail) tail = &(*tail)->next;
    for (TypeValue *t = schema; t; t = t->next) {
        if (!t->definition_key || cgen_type_scalar_argument(values, t->formal)) continue;
        TypeValue input = *t; input.next = NULL;
        *tail = cgen_copy_type_values(g, &input);
        if (*tail) tail = &(*tail)->next;
    }
    bool record = cgen_aggregate_is_record(storage);
    RecordLayout *layout = record ? cgen_record_layout(g, cgen_array_element_type(g, &storage->layout), syntax) : NULL;
    size_t descriptor = storage->record_type;
    if (!record && storage->runtime_value && !storage->profile_arguments) {
        descriptor = ++g->serial;
        fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_field_%zu.type;\n", descriptor, storage->runtime_value);
    }
    size_t position = 0;
    for (TypeValue *t = values; t && !g->failed; t = t->next, position++) {
        t->type.range = NULL;
        if (t->definition_key) {
            TypeValue *original = cgen_type_scalar_argument(storage->types, t->formal);
            if (original) t->id = original->id;
            else cgen_freeze_type_value(g, t, false, false);
            continue;
        }
        if (constant_classify(t->argument, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
            cgen_freeze_type_value(g, t, false, false);
            continue;
        }
        if (!storage->record_type || (!record && (storage->profile_arguments || !storage->runtime_value))) {
            /* These inputs already belong to the value. Fresh schema IDs
             * describe its syntax but have no emitted storage. */
            TypeValue *original = cgen_type_scalar_argument(storage->types, t->formal);
            if (original) t->id = original->id;
            else cgen_freeze_type_value(g, t, false, false);
            continue;
        }
        size_t index = position;
        if (record && !cgen_record_argument_position(layout, t->formal, &index)) {
            TypeValue *original = cgen_type_scalar_argument(storage->types, t->formal);
            /* Exporter inputs belong to the saved profile, not the record's
             * own parameter table. Their values have already been bound. */
            if (original) {
                t->id = original->id;
                continue;
            }
            cgen_error(g, site, "aggregate type has no stored context argument"); break;
        }
        fprintf(g->out, "const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
        if (record) cgen_record_argument_scalar(g, t, storage->record_type, index);
        else cgen_record_environment_scalar(g, t, descriptor, index);
        fprintf(g->out, "; (void)euc_t_%zu;\n", t->id);
    }
    return values;
}

static void check_type_arguments(Generator *g, AstNode *required,
    AstNode *provided, Variable *target, Variable *source,
    AggregateStorage *target_aggregate, AggregateStorage *source_aggregate, AstNode *site)
{
    if (g->failed || !required || !provided || !cgen_checks_enabled(g, site)) return;
    ExpressionType type = semantic_expression_type(g->context, required);
    if (type.kind != TYPE_INTEGER && type.kind != TYPE_BOOLEAN && type.kind != TYPE_CHAR &&
        type.kind != TYPE_ENUM && type.kind != TYPE_STORAGE_UNIT && type.kind != TYPE_REAL && type.kind != TYPE_SET &&
        type.kind != TYPE_RECORD && type.kind != TYPE_ARRAY) return;
    const char *category = type.kind == TYPE_SET || type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY ? "aggregate" : "scalar";
    AstNode *required_type = type.denotes_type ? required : semantic_value_type_syntax(required);
    if (!semantic_type_identity(required_type, site->scope)) return;
    AstNode required_view = {0}, provided_view = {0};
    AstNode *visible_required = scalar_visible_context(g, required, site->scope, &required_view);
    AstNode *visible_provided = scalar_visible_context(g, provided, site->scope, &provided_view);
    bool expand_required = visible_required != required, expand_provided = visible_provided != provided;
    required = visible_required; provided = visible_provided;
    TypeValue *left = NULL, *right = NULL;
    bool saved_unsigned = g->last_unsigned;
    ScalarResult saved_read = g->last_read, saved_result = g->expression_result;
    AstNodes arguments = {0}, source_arguments = {0};
    if (!cgen_scalar_context_arguments(g, required, &arguments) ||
        !cgen_scalar_context_arguments(g, provided, &source_arguments)) g->failed = true;
    for (size_t i = 0; i < arguments.count && !g->failed; i++) {
        AstNode *a = arguments.items[i], *b = NULL;
        AstNode *name = a->as.declaration.names;
        Symbol *formal = cgen_module_original_symbol(name->symbol);
        for (size_t j = 0; j < source_arguments.count; j++)
            if (cgen_module_original_symbol(source_arguments.items[j]->as.declaration.names->symbol) == formal) b = source_arguments.items[j];
        if (!b) { cgen_error(g, site, type.kind == TYPE_SET || type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY ?
            "opaque aggregate type is missing a context argument" : "opaque scalar type is missing a context argument"); break; }
        AstNode *av = a->as.declaration.value, *bv = b->as.declaration.value;
        if (av->kind == AST_ACTUAL && !strcmp(av->as.text.data, "parameter")) continue;
        if (constant_classify(av, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
            constant_classify(bv, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
            ConstantValue x = constant_evaluate(av, &g->context->diagnostics);
            ConstantValue y = constant_evaluate(bv, &g->context->diagnostics);
            if (x.kind != CONSTANT_UNKNOWN && x.kind != CONSTANT_ERROR &&
                y.kind != CONSTANT_UNKNOWN && y.kind != CONSTANT_ERROR && constant_equal(x, y)) continue;
        }
        if (!left && target_aggregate && !expand_required) left = aggregate_context_inputs(g, target_aggregate, required, site);
        if (!right && source_aggregate && !expand_provided) right = aggregate_context_inputs(g, source_aggregate, provided, site);
        if (!left) left = !expand_required && target && ((target->binding_bounds && target->binding_bounds->value_profile) ||
            (target->runtime_value && cgen_collection_access_node(g, target->site))) ?
            cgen_type_scalar_profile_inputs(g, target, required) : cgen_array_type_values(g, required, g->current, false);
        if (!right) right = cgen_type_scalar_profile_inputs(g, expand_provided ? NULL : source, provided);
        TypeValue *x = cgen_type_scalar_argument(left, name->symbol), *y = cgen_type_scalar_argument(right, name->symbol);
        if (!x || !y) { cgen_error(g, site, type.kind == TYPE_SET || type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY ?
            "opaque aggregate type has no stored prototype argument" : "opaque scalar type has no stored prototype argument"); break; }
        if (!target_aggregate || expand_required) scalar_argument_value(g, x, target);
        if (!source_aggregate || expand_provided) scalar_argument_value(g, y, source);
        if (g->failed) break;
        if (cgen_structured_type_value(x->type)) {
            fprintf(g->out, "if (!euc_record_constants_equal(&(EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data}, "
                "&(EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data})) ", x->id, x->id, y->id, y->id);
        } else if (x->type.kind == TYPE_SET) {
            SetLayout *set = cgen_set_layout(g, x->type);
            if (!set) break;
            fprintf(g->out, "if (!euc_set_equal(euc_t_%zu.words, euc_t_%zu.words, (size_t)%zu)) ", x->id, y->id, set->domain.bits);
        } else if (x->type.kind == TYPE_REAL)
            fprintf(g->out, "if (euc_t_%zu != euc_t_%zu) ", x->id, y->id);
        else if (x->type.kind == TYPE_POINTER)
            fprintf(g->out, "if (euc_t_%zu != euc_t_%zu) ", x->id, y->id);
        else if (x->definition_key)
            fprintf(g->out, "if (!euc_t_%zu || euc_t_%zu != euc_t_%zu) ", x->id, x->id, y->id);
        else fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) != 0) ",
            cgen_comparison(x->is_unsigned, y->is_unsigned), x->id, y->id);
        if (x->definition_key) {
            cgen_module_definition_failure(g, x->definition_key, site->span);
            continue;
        }
        fputs("euc_check_fail(", g->out); cgen_location(g, site->span);
        fprintf(g->out, ", \"opaque %s prototype argument '\" ", category);
        cgen_quoted(g->out, name->as.text.data);
        fputs(" \"' does not match\");\n", g->out);
    }
    ast_nodes_dispose(&arguments); ast_nodes_dispose(&source_arguments);
    g->last_unsigned = saved_unsigned;
    g->last_read = saved_read; g->expression_result = saved_result;
}

void cgen_check_scalar_type_arguments(Generator *g, AstNode *required,
    AstNode *provided, Variable *target, Variable *source, AstNode *site)
{
    check_type_arguments(g, required, provided, target, source, NULL, NULL, site);
}

/* The actual has already been evaluated. Preserve aggregate profiles just
 * as scalar reads preserve their stored bounds; never call its producer. */
void cgen_check_actual_type_arguments(Generator *g, AstNode *required,
    AstNode *actual, size_t value, Variable *source)
{
    check_type_arguments(g, required, actual, NULL, source, NULL,
        cgen_aggregate_by_id(g, value), actual);
}

static AstNode *aggregate_domain(AggregateStorage *storage)
{
    if (storage->type_syntax) return storage->type_syntax;
    if (storage->symbol) return semantic_declaration_type_syntax(storage->symbol->declaration);
    return storage->field ? storage->field->component->declaration->as.declaration.type : NULL;
}

void cgen_check_aggregate_type_arguments(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site)
{
    AstNode *declaration = target->symbol ? target->symbol->declaration : NULL;
    bool formal = declaration && declaration->kind == AST_PARAMETER && target->owner != g->current;
    /* A caller binds the expected domain from earlier actual arguments;
     * the callee's parameter descriptor does not exist in this activation. */
    check_type_arguments(g, aggregate_domain(target), aggregate_domain(source), NULL, NULL,
        formal ? NULL : target, source, site);
}

void cgen_copy_scalar_profile(Generator *g, Variable *target, Variable *source, AstNode *site)
{
    if (!target) return;
    ScalarBindingBounds *profile = target->binding_bounds;
    if (!profile || !profile->value_profile) return;
    /* Scalar converters produce a value without a routine result buffer.
     * Its type still supplies the immutable inputs of an inferred constant. */
    Variable expression = {.type = semantic_expression_type(g->context, site), .owner = g->current};
    if (!source) source = &expression;
    for (size_t i = 0; i < 2; i++) {
        Variable *cell = profile->values[i];
        if (!cell) continue;
        size_t bound = cgen_storage_range_bound(g, source, site, i != 0);
        bound = cgen_convert(g, bound, g->last_unsigned, cell->is_unsigned, site);
        cgen_value_copy(g, cgen_native_place(g, cell), (ValueOperand){.temporary = bound, .site = site});
        cell->initialized = true;
    }
    CallBinding *saved = g->call_bindings;
    TypeValue *schema = cgen_type_scalar_profile_inputs(g, source, site);
    for (TypeValue *t = profile->types; t && !g->failed; t = t->next) {
        TypeValue *input = schema;
        while (input && cgen_module_original_symbol(input->formal) != cgen_module_original_symbol(t->formal)) input = input->next;
        if (!input) { cgen_error(g, site, "scalar result is missing a stored prototype argument"); break; }
        cgen_freeze_type_value(g, input, false, false);
        if (g->failed) break;
        if (t->module_slot && input->module) {
            ModulePlace actual = cgen_module_place(g, input->module);
            t->module_slot->module = actual.module; t->module_slot->context = actual.context;
            t->module_slot->identity = actual.identity;
        }
        if (t->profile_binding) {
            copy_scalar_profile_binding(g, t->implicit, input, site);
        } else {
            size_t data = cgen_convert(g, input->id, input->is_unsigned, t->is_unsigned, site);
            cgen_value_copy(g, cgen_native_place(g, t->implicit), (ValueOperand){.temporary = data, .site = site});
        }
        t->implicit->initialized = true;
        cgen_bind_type_input(g, input);
    }
    cgen_restore_call_bindings(g, saved);
}

void cgen_release_scalar_profile(Generator *g, Variable *value, SourceSpan site)
{
    if (!value || value->symbol || !value->binding_bounds || !value->binding_bounds->value_profile) return;
    for (ValueCleanup *entry = g->value_cleanups; entry; entry = entry->allocated_next)
        if (entry->ephemeral && !entry->consumed && entry->temporary == value->id && entry->kind == CLEANUP_CONTEXT_HOLD) {
            cgen_release_value_cleanup(g, entry, site);
            entry->consumed = true;
        }
}

ScalarBounds cgen_type_storage_range_bounds(Generator *g, Variable *value, AstNode *site)
{
    ScalarBounds bounds = {.range = value->type.range};
    bounds.lower = cgen_storage_range_bound(g, value, site, false); bounds.lower_unsigned = g->last_unsigned;
    bounds.upper = cgen_storage_range_bound(g, value, site, true); bounds.upper_unsigned = g->last_unsigned;
    return bounds;
}

static void emit_scalar_range_check(Generator *g, ScalarBounds bounds, size_t value, bool is_unsigned, AstNode *site, CgenRangePurpose purpose)
{
    if (g->failed || !cgen_checks_enabled(g, site)) return;
    cgen_observe_range(g, site, bounds.range,
        (CgenScalarOperand){.temporary = value, .is_unsigned = is_unsigned},
        (CgenScalarOperand){.temporary = bounds.lower, .is_unsigned = bounds.lower_unsigned},
        (CgenScalarOperand){.temporary = bounds.upper, .is_unsigned = bounds.upper_unsigned}, purpose);
    if (g->failed) return;
    fputs("if (", g->out);
    legality_native_range_outside(g->out, (LegalityRangeValues){value, bounds.lower, bounds.upper},
        cgen_comparison(is_unsigned, bounds.lower_unsigned), cgen_comparison(is_unsigned, bounds.upper_unsigned));
    fputs(") euc_subrange_fail(", g->out);
    cgen_location(g, site->span);
    fprintf(g->out, ", (uint64_t)euc_t_%zu, %s, (uint64_t)euc_t_%zu, %s, (uint64_t)euc_t_%zu, %s);\n",
        value, is_unsigned ? "true" : "false", bounds.lower, bounds.lower_unsigned ? "true" : "false",
        bounds.upper, bounds.upper_unsigned ? "true" : "false");
}

void cgen_emit_scalar_range_check(Generator *g, ScalarBounds bounds, size_t value, bool is_unsigned, AstNode *site)
{
    emit_scalar_range_check(g, bounds, value, is_unsigned, site, CGEN_RANGE_UNCLASSIFIED);
}

void cgen_check_reference_range(Generator *g, ExprFrame *frame, Variable *actual, Variable *formal)
{
    if (!actual->type.range || !formal->type.range || actual->type.kind != formal->type.kind ||
        (actual->type.kind == TYPE_ENUM && !semantic_enum_equal(actual->type.identity, formal->type.identity))) {
        DiagnosticReportSection section = actual->type.kind == TYPE_REAL || formal->type.kind == TYPE_REAL ||
            semantic_call_report_section(frame->callee->symbol) == REPORT_NONE ? REPORT_NONE : REPORT_BINDING;
        cgen_error_report(g, frame->actual, section,
            "reference parameter requires identical scalar types, including subrange bounds");
        return;
    }
    if (!cgen_checks_enabled(g, frame->actual)) return;
    ScalarBounds actual_bounds = cgen_type_storage_range_bounds(g, actual, frame->actual);
    AstNode *formal_bounds[] = {formal->type.range->as.range.lower, formal->type.range->as.range.upper};
    for (size_t i = 0; i < 2 && !g->failed; i++) {
        size_t a = i ? actual_bounds.upper : actual_bounds.lower;
        bool au = i ? actual_bounds.upper_unsigned : actual_bounds.lower_unsigned;
        CallBinding *bindings = g->call_bindings;
        cgen_bind_call_actuals(g, frame);
        ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
        AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
        g->definition = (DefinitionContext){cgen_call_environment(g, frame->callee, callee), cgen_call_environment(g, frame->callee, callee)};
        cgen_bind_type_argument_recipes(g, frame->callee, formal_bounds[i]);
        size_t b = cgen_expression(g, formal_bounds[i]);
        bool bu = g->last_unsigned;
        g->definition = (DefinitionContext){environment, owner};
        cgen_restore_call_bindings(g, bindings);
        if (g->failed) break;
        fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) != 0) euc_subrange_mismatch(", cgen_comparison(au, bu), a, b);
        cgen_location(g, frame->actual->span); fputs(", ", g->out);
        cgen_quoted(g->out, frame->parameter->name->symbol->name); fputs(", ", g->out);
        cgen_quoted(g->out, i ? "upper" : "lower");
        fprintf(g->out, ", (uint64_t)euc_t_%zu, %s, (uint64_t)euc_t_%zu, %s, ",
            a, au ? "true" : "false", b, bu ? "true" : "false");
        cgen_location(g, frame->parameter->name->span); fputs(");\n", g->out);
    }
}

void cgen_check_range_for(Generator *g, ExpressionType t, size_t value, bool value_unsigned, AstNode *site, CgenRangePurpose purpose)
{
    if (!t.range || g->failed) return;
    if (cgen_type_input_deferred(g, site)) return;
    if (site->expression_type_state == 2 &&
        (!cgen_runtime_scalar_range(g, t) || (!g->range_callee && !g->definition.environment)) &&
        semantic_scalar_type_equality(g->context, site->expression_type, t) == SCALAR_TYPES_EQUAL) return;
    ConstantValue lower = constant_evaluate(t.range->as.range.lower, &g->context->diagnostics);
    ConstantValue upper = constant_evaluate(t.range->as.range.upper, &g->context->diagnostics);
    if (cgen_runtime_scalar_range(g, t)) {
        if (!cgen_checks_enabled(g, site)) return;
        ScalarBounds bounds = cgen_scalar_range_bounds(g, t, g->range_callee == NULL);
        emit_scalar_range_check(g, bounds, value, value_unsigned, site, purpose);
        return;
    }
    ConstantKind expected = t.kind == TYPE_INTEGER ? CONSTANT_INTEGER : t.kind == TYPE_CHAR ?
        CONSTANT_CHAR : t.kind == TYPE_BOOLEAN ? CONSTANT_BOOLEAN : CONSTANT_ENUM;
    if (lower.kind != expected || upper.kind != expected) {
        cgen_error(g, site, "subrange bounds have no prepared scalar representation");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, t.range->span,
            "required subrange is defined here");
        return;
    }
    /* Full native domains need no additional destination range check. */
    if (t.kind == TYPE_INTEGER &&
        ((value_unsigned && !lower.negative && lower.magnitude == 0 && upper.magnitude == UINT64_MAX) ||
         (!value_unsigned && lower.negative && lower.magnitude == UINT64_C(9223372036854775808) &&
          !upper.negative && upper.magnitude == INT64_MAX))) return;
    if (!cgen_checks_enabled(g, site) || (t.kind == TYPE_BOOLEAN && !lower.boolean && upper.boolean)) return;
    cgen_observe_range(g, site, t.range,
        (CgenScalarOperand){.temporary = value, .is_unsigned = value_unsigned},
        (CgenScalarOperand){.literal = lower, .is_unsigned = cgen_unsigned_constant(lower)},
        (CgenScalarOperand){.literal = upper, .is_unsigned = cgen_unsigned_constant(upper)}, purpose);
    if (g->failed) return;
    fputs("if (", g->out);
    if (t.kind == TYPE_BOOLEAN) {
        if (lower.boolean && !upper.boolean) fputs("true", g->out);
        else fprintf(g->out, "%seuc_t_%zu", lower.boolean ? "!" : "", value);
    } else if (cgen_wide(t)) {
        fprintf(g->out, "euc_compare_%s(euc_t_%zu, ", cgen_comparison(value_unsigned, cgen_unsigned_constant(lower)), value);
        cgen_literal(g, lower);
        fprintf(g->out, ") < 0 || euc_compare_%s(euc_t_%zu, ", cgen_comparison(value_unsigned, cgen_unsigned_constant(upper)), value);
        cgen_literal(g, upper);
        fputs(") > 0", g->out);
    } else {
        if (lower.magnitude) {
            fprintf(g->out, "euc_t_%zu < ", value);
            cgen_literal(g, lower);
            fputs(" || ", g->out);
        }
        fprintf(g->out, "euc_t_%zu > ", value);
        cgen_literal(g, upper);
    }
    fputs(") euc_subrange_fail(", g->out);
    cgen_location(g, site->span);
    fprintf(g->out, ", (uint64_t)euc_t_%zu, %s, (uint64_t)(", value, value_unsigned ? "true" : "false");
    cgen_literal(g, lower);
    fprintf(g->out, "), %s, (uint64_t)(", cgen_unsigned_constant(lower) ? "true" : "false");
    cgen_literal(g, upper);
    fprintf(g->out, "), %s);\n", cgen_unsigned_constant(upper) ? "true" : "false");
}

void cgen_check_range(Generator *g, ExpressionType type, size_t value, bool is_unsigned, AstNode *site)
{
    cgen_check_range_for(g, type, value, is_unsigned, site, CGEN_RANGE_UNCLASSIFIED);
}

/* A field's bounds belong to its value instance, including frozen results. */
void cgen_check_storage_range_for(Generator *g, Variable *target, size_t value, AstNode *site, CgenRangePurpose purpose)
{
    /* Described writes check the concrete object's bounds, which may differ
     * from the collection's unknown prototype schema. */
    if (target->runtime_value) return;
    if (target->binding_bounds && target->type.range) {
        if (cgen_checks_enabled(g, site)) emit_scalar_range_check(g, cgen_type_storage_range_bounds(g, target, site), value, target->is_unsigned, site, purpose);
        return;
    }
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    ModuleInstance self = {.self = true, .module = target->module};
    ModuleInstance *receiver = target->receiver ? target->receiver : target->module ? &self : NULL;
    if (receiver) g->definition = (DefinitionContext){receiver, receiver};
    cgen_check_range_for(g, target->type, value, target->is_unsigned, site, purpose);
    g->definition = (DefinitionContext){environment, owner};
}

void cgen_check_storage_range(Generator *g, Variable *target, size_t value, AstNode *site)
{
    cgen_check_storage_range_for(g, target, value, site, CGEN_RANGE_ASSIGNMENT);
}

static bool runtime_range_unsigned(Generator *g, ExpressionType type, AstNode *site, bool converter)
{
    AstNode *low = type.range->as.range.lower, *high = type.range->as.range.upper;
    ConstantValue lower = constant_evaluate(low, &g->context->diagnostics);
    bool result = cgen_expression_unsigned(g, low) || cgen_expression_unsigned(g, high);
    if (result) {
        ExpressionType low_type = semantic_expression_type(g->context, low);
        ConstantValue minimum = low_type.range ? constant_evaluate(low_type.range->as.range.lower, &g->context->diagnostics) : lower;
        if ((minimum.kind != CONSTANT_INTEGER || minimum.negative) && !cgen_expression_unsigned(g, low))
            cgen_error(g, site, converter ? "converter subrange may span both signed and unsigned runtime domains" :
                "subrange may span both signed and unsigned runtime domains");
    }
    return result;
}

bool cgen_storage_unsigned(Generator *g, ExpressionType t, AstNode *site)
{
    if (t.kind != TYPE_INTEGER || !t.range) return false;
    ConstantValue lower = constant_evaluate(t.range->as.range.lower, &g->context->diagnostics);
    ConstantValue upper = constant_evaluate(t.range->as.range.upper, &g->context->diagnostics);
    if (lower.kind != CONSTANT_INTEGER || upper.kind != CONSTANT_INTEGER) {
        return runtime_range_unsigned(g, t, site, false);
    }
    if (lower.negative && cgen_unsigned_constant(upper)) {
        cgen_error(g, site, "subrange spans both signed and unsigned runtime domains");
        return false;
    }
    return cgen_unsigned_constant(lower) || cgen_unsigned_constant(upper);
}

/* Converter bounds may be fixed at runtime. Their native word domain still
 * has to be established while generating C. */
bool cgen_converter_unsigned(Generator *g, ExpressionType type, AstNode *site)
{
    if (type.kind != TYPE_INTEGER || !type.range) return false;
    if (!cgen_runtime_scalar_range(g, type)) return cgen_storage_unsigned(g, type, site);
    return runtime_range_unsigned(g, type, site, true);
}

void cgen_converter_range_check(Generator *g, ExpressionType type, size_t value,
                                    bool is_unsigned, AstNode *site, bool source)
{
    if (g->failed) return;
    if (type.kind == TYPE_ENUM && !type.range) {
        if (!cgen_checks_enabled(g, site)) return;
        size_t count = 0;
        for (AstNode *v = type.identity->as.enumeration.values; v; v = v->next) count++;
        fprintf(g->out, "if (euc_t_%zu < 0 || (uint64_t)euc_t_%zu >= UINT64_C(%zu)) euc_check_fail(",
            value, value, count);
        cgen_location(g, site->span);
        fputs(source ? ", \"converter argument is outside the source enumeration\");\n" :
            ", \"converter result is outside the target enumeration\");\n", g->out);
        return;
    }
    if (!type.range) return;
    ConstantValue lower = constant_evaluate(type.range->as.range.lower, &g->context->diagnostics);
    ConstantValue upper = constant_evaluate(type.range->as.range.upper, &g->context->diagnostics);
    if (lower.kind != CONSTANT_UNKNOWN && upper.kind != CONSTANT_UNKNOWN) {
        AstNode check = {.span = site->span, .scope = site->scope};
        cgen_check_range(g, type, value, is_unsigned, &check);
        return;
    }
    if (!cgen_checks_enabled(g, site)) return;
    size_t low = cgen_expression(g, type.range->as.range.lower);
    bool low_unsigned = g->last_unsigned;
    size_t high = cgen_expression(g, type.range->as.range.upper);
    bool high_unsigned = g->last_unsigned;
    if (cgen_wide(type))
        fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) < 0 || euc_compare_%s(euc_t_%zu, euc_t_%zu) > 0)",
            cgen_comparison(is_unsigned, low_unsigned), value, low,
            cgen_comparison(is_unsigned, high_unsigned), value, high);
    else fprintf(g->out, "if (euc_t_%zu < euc_t_%zu || euc_t_%zu > euc_t_%zu)", value, low, value, high);
    fputs(" euc_check_fail(", g->out); cgen_location(g, site->span);
    fputs(", ", g->out);
    cgen_quoted(g->out, source ? "converter argument is outside the source type" : "converter result is outside the target type");
    fputs(");\n", g->out);
}

size_t cgen_converter_alignment(Generator *g, ExpressionType type, AstNode *site)
{
    while (type.kind == TYPE_ARRAY)
        type = cgen_prototype_value_type(g, type.identity->as.type_form.element);
    if (cgen_module_type_value(type)) {
        ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, site);
        return layout && layout->known ? layout->alignment : 0;
    }
    if (type.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, type, site);
        return record ? record->alignment : 1;
    }
    return type.kind == TYPE_POINTER ? _Alignof(void *) :
        type.kind == TYPE_SET ? cgen_type_native_alignment(g, type) : scalar_storage_size(type);
}

bool cgen_converter_size(Generator *g, ExpressionType type, AstNode *site, size_t *size)
{
    if (cgen_module_type_value(type)) {
        ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, site);
        *size = layout && layout->known ? layout->size : 0;
        return layout && layout->known;
    }
    *size = type.kind == TYPE_POINTER ? sizeof(void *) :
        type.kind == TYPE_SET ? cgen_type_native_size(g, type) : scalar_storage_size(type);
    if (*size) return true;
    if (type.kind == TYPE_ARRAY) {
        ArrayLayout layout = {0};
        if (!cgen_array_layout(g, type, site, &layout) || layout.variable_bounds) return false;
        ExpressionType element = cgen_prototype_value_type(g, type.identity->as.type_form.element);
        size_t stride;
        if (!cgen_converter_size(g, element, site, &stride)) return false;
        size_t alignment = cgen_converter_alignment(g, element, site);
        if (!alignment || stride > (size_t)PTRDIFF_MAX - (alignment - 1)) return false;
        stride = (stride + alignment - 1) / alignment * alignment;
        if (stride && layout.length > (size_t)PTRDIFF_MAX / stride) return false;
        *size = layout.length * stride;
        return true;
    }
    if (type.kind != TYPE_RECORD) return false;
    RecordLayout *record = cgen_record_layout(g, type, site);
    if (!record || record->native_components || (!record->machine && record->dynamic)) return false;
    *size = record->size;
    for (RecordField *field = record->fields; field; field = field->next) {
        if (field->component->is_constant) continue;
        if (field->machine_bits &&
            (constant_evaluate(field->machine_bits->as.range.lower, &g->context->diagnostics).kind == CONSTANT_UNKNOWN ||
             constant_evaluate(field->machine_bits->as.range.upper, &g->context->diagnostics).kind == CONSTANT_UNKNOWN)) return false;
        for (ArrayLayout *array = field->array; array; array = array->child)
            if (array->dynamic) return false;
        ExpressionType element = field->array ? cgen_array_element_type(g, field->array) : field->component->type;
        size_t nested;
        if (element.kind == TYPE_RECORD && !cgen_converter_size(g, element, site, &nested)) return false;
    }
    return true;
}

bool cgen_converter_payload_supported(Generator *g, ExpressionType type, AstNode *site, bool *pointers)
{
    if (cgen_module_type_value(type)) return cgen_machine_payload_supported(g, type, site);
    if (type.kind == TYPE_POINTER) { *pointers = true; return true; }
    if (type.kind == TYPE_SET) return cgen_set_layout(g, type) != NULL;
    if (scalar_storage_size(type)) return true;
    if (type.kind == TYPE_ARRAY)
        return cgen_converter_payload_supported(g, cgen_prototype_value_type(g, type.identity->as.type_form.element), site, pointers);
    RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, site) : NULL;
    if (!record) return false;
    if (record->definition->variant && !record->definition->active_variant &&
        !record->definition->parameter && !record->definition->any) return false;
    for (RecordField *field = record->fields; field; field = field->next)
        if (!field->component->is_constant && !cgen_converter_payload_supported(g, field->native ?
            (ExpressionType){.kind = TYPE_OTHER, .identity = field->native->type} : field->component->type, site, pointers)) return false;
    if ((record->definition->parameter || record->definition->any) && !record->definition->active_variant)
        for (RecordAlternative *arm = record->definition->alternatives; arm; arm = arm->next)
            if (!cgen_converter_payload_supported(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, site, pointers)) return false;
    return true;
}

bool cgen_converter_dynamic_layout(Generator *g, ExpressionType type, AstNode *site)
{
    while (type.kind == TYPE_ARRAY)
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, site) : NULL;
    return record && record->dynamic;
}

bool cgen_converter_needs_normalization(Generator *g, ExpressionType type, AstNode *site)
{
    if (type.kind == TYPE_BOOLEAN || type.kind == TYPE_SET) return true;
    if (type.kind == TYPE_ARRAY)
        return cgen_converter_needs_normalization(g, semantic_expression_type(g->context, type.identity->as.type_form.element), site);
    if (type.kind != TYPE_RECORD) return false;
    RecordLayout *record = cgen_record_layout(g, type, site);
    if (!record) return false;
    for (RecordField *field = record->fields; field; field = field->next)
        if (!field->component->is_constant && cgen_converter_needs_normalization(g, field->component->type, site)) return true;
    if ((record->definition->parameter || record->definition->any) && !record->definition->active_variant)
        for (RecordAlternative *arm = record->definition->alternatives; arm; arm = arm->next)
            if (cgen_converter_needs_normalization(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, site)) return true;
    return false;
}

ExpressionType cgen_converter_source_type(Generator *g, AstNode *converter)
{
    AstNode *source = converter->as.converter.source_type;
    if (source->kind != AST_SYMBOL) return cgen_prototype_value_type(g, source);
    Symbol *word = (Symbol *)scope_find_local(g->context->predefined, "UnsignedInt", 11);
    AstNode name = {.kind = AST_NAME, .symbol = word, .scope = source->scope, .span = source->span};
    return semantic_expression_type(g->context, &name);
}

static void converter_size_error(Generator *g, AstNode *converter, size_t source, size_t target)
{
    diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, converter->span,
        semantic_converter_report_section(g->context, converter),
        "converter source and target must have the same size (source %zu, target %zu StorageUnits)", source, target);
    g->failed = true;
}

bool cgen_check_converter(Generator *g, AstNode *converter, bool required, bool *pointers)
{
    ExpressionType source = cgen_converter_source_type(g, converter);
    ExpressionType target = cgen_prototype_value_type(g, converter->as.converter.target_type);
    bool module_source = cgen_module_type_value(source);
    bool module_target = cgen_module_type_value(target);
    if (module_source || module_target) {
        size_t from, to;
        if (cgen_converter_size(g, source, converter, &from) &&
            cgen_converter_size(g, target, converter, &to) && from != to) {
            converter_size_error(g, converter, from, to);
            return false;
        }
    }
    bool found = false;
    bool source_supported = module_source ? cgen_machine_module_payload_supported(g, source, converter) :
        cgen_converter_payload_supported(g, source, converter, &found);
    bool target_supported = module_target ? cgen_machine_module_payload_supported(g, target, converter) :
        cgen_converter_payload_supported(g, target, converter, &found);
    if (!source_supported || !target_supported) {
        if (!required) return true;
        cgen_error(g, converter, module_target ? "C generation does not yet support decoding external module values" :
            module_source ? "C generation does not yet support encoding these external module fields" :
            "C generation does not yet support converters with variant or opaque storage representations");
        return false;
    }
    if (pointers) *pointers = found;
    if (found && ((cgen_machine_native_aggregate(g, source, converter) && !cgen_machine_payload_supported(g, source, converter)) ||
        (cgen_machine_native_aggregate(g, target, converter) && !cgen_machine_payload_supported(g, target, converter)))) {
        if (!required) return true;
        cgen_error(g, converter, "C generation does not yet support pointer payloads in native aggregate converters");
        return false;
    }
    size_t from, to;
    bool from_known = cgen_converter_size(g, source, converter, &from), to_known = cgen_converter_size(g, target, converter, &to);
    if (from_known && to_known && from != to) {
        converter_size_error(g, converter, from, to);
        return false;
    }
    if (required) {
        if (!module_source) (void)cgen_converter_unsigned(g, source, converter);
        if (!module_target) (void)cgen_converter_unsigned(g, target, converter);
    }
    return !g->failed;
}

/* Share the result domain between emission and saved-value planning.
 * Known small nonnegative results still fit signed native storage. */
bool cgen_scalar_standard_unsigned(Generator *g, AstNode *node)
{
    ExpressionType type = scalar_standard_type(g->context, node, false);
    if (type.kind != TYPE_INTEGER) return false;
    AstNode *callee = scalar_standard_callee(node);
    EucScalarOperation operation = scalar_standard_operation(callee->symbol);
    if (operation == EUC_SCALAR_ABS || operation == EUC_SCALAR_ORD) {
        ConstantValue lower, upper;
        return !scalar_standard_result_bounds(g->context, node, &lower, &upper) || cgen_unsigned_constant(upper);
    }
    return cgen_storage_unsigned(g, type, node);
}

/* Captured iteration constants use the same frozen word domains as their
 * generator, rather than the departed producer's formal parameters. */
bool cgen_for_unsigned(Generator *g, AstNode *loop)
{
    AstNode *domain = loop->as.for_stmt.generator;
    AstNode *receiver = cgen_type_component_receiver(domain, "ItsType");
    Variable *source = receiver ? cgen_variable(g, receiver->symbol) : NULL;
    ScalarBindingBounds *profile = source ? source->binding_bounds : NULL;
    if (profile && profile->values[0] && profile->values[1])
        return profile->values[0]->is_unsigned || profile->values[1]->is_unsigned;
    if (domain->kind == AST_RANGE)
        return cgen_expression_unsigned(g, domain->as.range.lower) ||
            cgen_expression_unsigned(g, domain->as.range.upper);
    return cgen_storage_unsigned(g, semantic_expression_type(g->context, loop->as.for_stmt.name), domain);
}

/* Resolve result domains bottom-up, without recursively walking deep sums.
 * Planning and emission share the same native Integer result policy. */
typedef struct IntegerDomainFrame {
    AstNode *node, *right;
    bool arithmetic, left, started;
} IntegerDomainFrame;

bool cgen_type_expression_unsigned(Generator *g, AstNode *root, bool bindings)
{
    IntegerDomainFrame *stack = NULL;
    size_t count = 0, capacity = 0;
    AstNode *node = root;
    bool result = false;
    while ((node || count) && !g->failed) {
        if (!node) {
            IntegerDomainFrame *frame = &stack[count - 1];
            if (!frame->started) {
                frame->left = result; frame->started = true;
                node = frame->right;
            } else {
                result = frame->arithmetic ? cgen_integer_result_unsigned(g, frame->node, frame->left, result) :
                    frame->left || result;
                count--;
            }
            continue;
        }
        AstNode *n = node;
        node = NULL; result = false;
        ConstantValue value = constant_evaluate(n, &g->context->diagnostics);
        if (value.kind != CONSTANT_UNKNOWN && value.kind != CONSTANT_ERROR) {
            result = cgen_unsigned_constant(value); continue;
        }
        Variable *implicit = bindings ? cgen_implicit_variable(g, n) : NULL;
        if (implicit && implicit->type.kind == TYPE_INTEGER) { result = implicit->is_unsigned; continue; }
        if (semantic_expression_type(g->context, n).kind != TYPE_INTEGER) continue;
        AstNode *left = NULL, *right = NULL;
        bool arithmetic = n->kind == AST_BINARY && n->as.binary.op >= AST_ADD && n->as.binary.op <= AST_MODULO;
        if (arithmetic) {
            left = n->as.binary.left; right = n->as.binary.right;
        } else if (n->kind == AST_DEREFERENCE) {
            if (bindings) result = cgen_storage_unsigned(g, semantic_expression_type(g->context, n), n);
        } else if (n->kind == AST_NAME || n->kind == AST_SELECT || n->kind == AST_APPLY) {
            AstNode *callee = n->kind == AST_APPLY ? n->as.apply.callee : n;
            if (scalar_standard_symbol(callee->symbol)) {
                result = cgen_scalar_standard_unsigned(g, n); continue;
            }
            if (n->kind == AST_APPLY && semantic_expression_type(g->context, callee).kind == TYPE_ARRAY) {
                result = cgen_storage_unsigned(g, semantic_expression_type(g->context, n), n); continue;
            }
            if (!bindings) {
                result = cgen_storage_unsigned(g, semantic_expression_type(g->context, n), n); continue;
            }
            Symbol *symbol = cgen_storage_symbol(callee->symbol);
            AstNode *d = symbol ? symbol->declaration : NULL;
            Variable *stored = cgen_variable(g, symbol);
            CallBinding *bound = cgen_call_binding(g, callee->symbol);
            if (d && d->kind == AST_CONVERTER_DECL)
                result = cgen_converter_unsigned(g, semantic_expression_type(g->context, d->as.converter.target_type), n);
            else if (bound) result = bound->is_unsigned;
            else if (stored) result = stored->is_unsigned;
            else if (d && cgen_inferred_constant_representation(g, d)) node = d->as.declaration.value;
            else if (d && d->kind == AST_FOR) result = cgen_for_unsigned(g, d);
            else result = cgen_storage_unsigned(g, semantic_expression_type(g->context, n), n);
        }
        if (left) {
            IntegerDomainFrame *grown = worklist_reserve(stack, &capacity, count, 1, sizeof(*stack));
            if (!grown) { cgen_error(g, n, "out of memory while planning Integer result domains"); break; }
            stack = grown;
            stack[count++] = (IntegerDomainFrame){.node = n, .right = right, .arithmetic = arithmetic};
            node = left;
        }
    }
    free(stack);
    return result;
}

bool cgen_expression_unsigned(Generator *g, AstNode *root)
{
    return cgen_type_expression_unsigned(g, root, true);
}
