#include "cgen_types.h"
#include "cgen_types_internal.h"
#include "cgen_record_helpers.h"
#include "legality.h"
#include "cgen_integer.h"
#include "worklist.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_module_frames.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "cgen_collections.h"
#include "cgen_machine.h"
#include "ast_pairs.h"
#include "type_access.h"
#include "native_storage.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef enum AggregateRepresentation {
    AGGREGATE_ABSENT,
    AGGREGATE_NATIVE_ARRAY, AGGREGATE_NATIVE_RECORD,
    AGGREGATE_DESCRIBED_ARRAY, AGGREGATE_DESCRIBED_RECORD
} AggregateRepresentation;

typedef struct RecordMatch {
    RecordLayout *a, *b;
    bool equal;
    struct RecordMatch *next;
} RecordMatch;

typedef struct ArrayPath {
    AstNode *shape;
    struct ArrayPath *parent;
} ArrayPath;

static bool record_fields_walk(Generator *g, RecordLayout *a, RecordLayout *b,
                               RecordEquality mode, RecordMatch **memo);
static void record_expression_dependencies(Generator *g, RecordLayout *record, RecordField *field);
static bool record_aggregate_initializer(Generator *g, RecordField *field);

RoutineVariant *cgen_aggregate_record_context(Generator *g, AggregateStorage *array)
{
    const ModuleReferenceBinding *binding = cgen_native_binding(g, NULL, array);
    return binding ? binding->record_context : array->layout.record_context;
}

ExpressionType cgen_array_element_type(Generator *g, const ArrayLayout *layout)
{
    const ModuleReferenceBinding *binding = cgen_native_binding(g, NULL, layout->binding_owner);
    return binding ? binding->element : layout->element;
}

RecordField *cgen_record_field_named(const RecordLayout *record, const char *name)
{
    for (RecordField *field = record->fields; field; field = field->next)
        if (!strcmp(field->component->name->symbol->name, name)) return field;
    return NULL;
}

bool cgen_wide(ExpressionType t)
{
    return t.kind == TYPE_INTEGER || t.kind == TYPE_ENUM;
}

const char *cgen_ctype(ExpressionType t)
{
    return t.kind == TYPE_REAL ? "double" : cgen_wide(t) ? "int64_t" : t.kind == TYPE_BOOLEAN ? "bool" :
        t.kind == TYPE_CHAR ? "uint32_t" : t.kind == TYPE_SET ? "EucSet" :
        t.kind == TYPE_STORAGE_UNIT ? "unsigned char" : t.kind == TYPE_POINTER ? "EucPointer" : t.kind == TYPE_COLLECTION ? "EucCollection" : NULL;
}

SetLayout *cgen_set_layout(Generator *g, ExpressionType type)
{
    for (SetLayout *s = g->sets; s; s = s->next)
        if (s->domain.type == type.identity) return s;
    SetLayout *layout = calloc(1, sizeof(*layout));
    if (!layout) { cgen_error(g, type.identity, "out of memory while preparing a set layout"); return NULL; }
    if (!set_domain(type.identity, &layout->domain, &g->context->diagnostics)) {
        free(layout);
        cgen_error(g, type.identity, "set base type exceeds the addressable native storage size");
        return NULL;
    }
    snprintf(layout->native_name, sizeof(layout->native_name), "EucSet_%zu", layout->domain.words);
    layout->next = g->sets; g->sets = layout;
    return layout;
}

const char *cgen_native_ctype(Generator *g, ExpressionType t, bool is_unsigned)
{
    if (t.kind == TYPE_POINTER || t.kind == TYPE_COLLECTION) {
        g->uses_collection_runtime = g->uses_record_runtime = true;
    }
    if (t.kind == TYPE_SET) {
        SetLayout *set = cgen_set_layout(g, t);
        return set ? set->native_name : "int64_t";
    }
    ModuleNamespace *module = cgen_array_module_namespace(g, t);
    if (module) return module->native_name;
    if (t.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, t, g->context->program);
        return record ? record->native_name : "int64_t";
    }
    return cgen_wide(t) && is_unsigned ? "uint64_t" : cgen_ctype(t);
}

/* Physical native storage includes the C placeholder for empty sets. */
size_t cgen_type_native_size(Generator *g, ExpressionType type)
{
    if (type.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, type, g->context->program);
        return record && !record->dynamic ? record->size : 1;
    }
    if (type.kind == TYPE_SET) {
        size_t size;
        if (!set_storage_size(type.identity, &size, &g->context->diagnostics)) {
            cgen_error(g, type.identity, "set storage exceeds the native domain"); return 1;
        }
        return size;
    }
    return type.kind == TYPE_STORAGE_UNIT ? 1 : type.kind == TYPE_BOOLEAN ? sizeof(bool) : type.kind == TYPE_CHAR ? sizeof(uint32_t) : sizeof(uint64_t);
}

size_t cgen_type_native_alignment(Generator *g, ExpressionType type)
{
    if (type.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, type, g->context->program);
        return record ? record->alignment : 1;
    }
    size_t alignment = scalar_storage_alignment(type);
    return alignment ? alignment : _Alignof(uint64_t);
}

bool cgen_unsigned_constant(ConstantValue value)
{
    return value.kind == CONSTANT_INTEGER && !value.negative && value.magnitude > INT64_MAX;
}

const char *cgen_comparison(bool a, bool b)
{
    return a ? (b ? "unsigned" : "unsigned_signed") : (b ? "signed_unsigned" : "signed");
}
bool cgen_runtime_type_arguments(Generator *g, AstNode *type)
{
    NodeChain type_chain = {0};
    while (node_chain_visit(&type_chain, type)) {
        for (AstNode *argument = type->type_arguments; argument; argument = argument->next)
            if (constant_classify(argument->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)
                return true;
        if (type->kind == AST_APPLY && type->type_instance) type = type->type_instance;
        else if (type->kind == AST_ARRAY_TYPE) type = type->as.type_form.element;
        else if ((type->kind == AST_NAME || type->kind == AST_SELECT) && type->symbol &&
                 type->symbol->kind == SYMBOL_TYPE && type->symbol->declaration)
            type = type->symbol->declaration->as.declaration.type;
        else break;
    }
    return false;
}

static bool array_has_dynamic_bounds(Generator *g, ExpressionType type)
{
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity)) {
        ExpressionType index = semantic_expression_type(g->context, type.identity->as.type_form.index);
        if (index.range &&
            (constant_evaluate(index.range->as.range.lower, &g->context->diagnostics).kind == CONSTANT_UNKNOWN ||
             constant_evaluate(index.range->as.range.upper, &g->context->diagnostics).kind == CONSTANT_UNKNOWN)) return true;
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    }
    return false;
}

bool cgen_runtime_record_constant(Generator *g, AstNode *node)
{
    Symbol *s = node->symbol;
    if (!s || s->kind != SYMBOL_CONSTANT ||
        (s->scope->kind != SCOPE_RECORD && s->scope->kind != SCOPE_VARIANT)) return false;
    Variable *scalar = cgen_variable(g, s);
    AggregateStorage *aggregate = cgen_aggregate_storage(g, s);
    if ((scalar && scalar->captured) || (aggregate && aggregate->captured)) return true;
    ExpressionType type = semantic_expression_type(g->context, node);
    if (type.kind == TYPE_OTHER) {
        AstNode *shape = semantic_component_shape(g->context, node);
        if (shape && shape->kind == AST_MODULE_TYPE) return true;
    }
    if (!cgen_ctype(type) && type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) return false;
    if (constant_classify(node, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) return true;
    if ((type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) &&
        cgen_runtime_type_arguments(g, s->declaration->as.declaration.type)) return true;
    if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
        AstNodes inputs = {0};
        bool runtime = false;
        if (!cgen_scalar_context_arguments(g, s->declaration->as.declaration.type, &inputs)) g->failed = true;
        for (size_t i = 0; i < inputs.count; i++)
            runtime |= constant_classify(inputs.items[i]->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
        ast_nodes_dispose(&inputs);
        if (runtime || g->failed) return true;
    }
    if (type.kind == TYPE_ARRAY) {
        if (array_has_dynamic_bounds(g, type)) return true;
        AstNode *source = s->declaration->as.declaration.value;
        /* Manifest strings retain the existing literal-length validation. */
        if (constant_evaluate(source, &g->context->diagnostics).kind != CONSTANT_STRING &&
            array_has_dynamic_bounds(g, semantic_expression_type(g->context, source))) return true;
    }
    AstNode *value = node;
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity)) {
        value = type.identity->as.type_form.element;
        type = semantic_expression_type(g->context, value);
    }
    if (type.kind != TYPE_RECORD) return false;
    AstNode *shape = semantic_component_shape(g->context, value);
    if (shape && shape->kind == AST_RECORD_TYPE) type.identity = shape;
    RecordLayout *record = cgen_record_layout(g, type, node);
    return record && (record->runtime_constants || record->dynamic || cgen_record_runtime_arguments(g, record));
}

bool cgen_string_length_selection(AstNode *node)
{
    if (node->kind != AST_SELECT || !node->symbol) return false;
    if (node->symbol->standard == STANDARD_STRING_LENGTH) return true;
    bool literal;
    return !strcmp(node->as.select.field, "length") &&
        semantic_string_length(node->as.select.base, &literal, NULL) != NULL;
}

/* Array endpoints and string lengths belong to their saved value bounds.
 * They are not free scalars that can be frozen before local fields exist. */
static AstNode *initializer_metadata_receiver(Generator *g, AstNode *node)
{
    if (cgen_string_length_selection(node)) return node->as.select.base;
    if (node->kind != AST_SELECT || (strcmp(node->as.select.field, "first") &&
        strcmp(node->as.select.field, "last"))) return NULL;
    AstNode *receiver = cgen_array_index_receiver(node->as.select.base);
    return receiver && !semantic_expression_type(g->context, receiver).denotes_type ? receiver : NULL;
}

static bool initializer_scalar_dependency(Generator *g, AstNode *node)
{
    if (node->kind != AST_NAME && node->kind != AST_SELECT) return false;
    if (initializer_metadata_receiver(g, node)) return false;
    /* A module component is selected through its stored value, not a free
     * scalar with the same declaration symbol in every module instance. */
    if (node->kind == AST_SELECT && node->symbol && node->symbol->scope->kind == SCOPE_MODULE &&
        !semantic_expression_type(g->context, node->as.select.base).denotes_type) return false;
    Symbol *symbol = cgen_storage_symbol(node->symbol);
    return symbol && (symbol->standard == STANDARD_NONE || symbol->standard == STANDARD_COMPONENT) &&
        (symbol->kind == SYMBOL_CONSTANT || symbol->kind == SYMBOL_PARAMETER) &&
        cgen_ctype(semantic_expression_type(g->context, node)) &&
        (constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_FIXED ||
         (constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_UNKNOWN &&
          (cgen_runtime_record_constant(g, node) || cgen_type_implicit_bound(g, node))));
}

static bool initializer_dependency(Generator *g, AstNode *node)
{
    if (initializer_scalar_dependency(g, node)) return true;
    if (node->kind != AST_NAME && node->kind != AST_SELECT) return false;
    Symbol *symbol = cgen_storage_symbol(node->symbol);
    ExpressionType type = semantic_expression_type(g->context, node);
    AstNode *shape = type.kind == TYPE_OTHER ? semantic_component_shape(g->context, node) : NULL;
    ConstantClass classification = constant_classify(node, &g->context->diagnostics);
    return symbol && (symbol->standard == STANDARD_NONE || symbol->standard == STANDARD_COMPONENT) &&
        (symbol->kind == SYMBOL_CONSTANT || symbol->kind == SYMBOL_PARAMETER) &&
        (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD ||
         (shape && shape->kind == AST_MODULE_TYPE)) &&
        (classification == CONSTANT_CLASS_FIXED ||
         (classification == CONSTANT_CLASS_UNKNOWN && (record_model_actual(node->symbol) ||
          cgen_runtime_record_constant(g, node) || cgen_type_implicit_bound(g, node))) ||
         (classification == CONSTANT_CLASS_MANIFEST &&
          ((symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT) ||
           cgen_runtime_record_constant(g, node))));
}

/* A selected module function reads its imports through this stored value.
 * Its field declarations are not independent initializer captures. */
AstNode *cgen_record_call_receiver(Generator *g, AstNode *name)
{
    if (name->kind != AST_SELECT || semantic_expression_type(g->context, name->as.select.base).denotes_type) return NULL;
    AstNode *shape = semantic_component_shape(g->context, name->as.select.base);
    return shape && shape->kind == AST_MODULE_TYPE ? name->as.select.base : NULL;
}

static bool record_initializer_function(Generator *g, AstNode *name)
{
    if (scalar_standard_symbol(name->symbol)) return true;
    Symbol *s = name->symbol;
    AstNode *d = s ? s->declaration : NULL;
    if (!d || s->standard != STANDARD_NONE || s->kind != SYMBOL_FUNCTION || !d->as.declaration.result) {
        DiagnosticReportSection section = d && s->standard == STANDARD_NONE && s->kind == SYMBOL_FUNCTION &&
            d->kind == AST_FUNCTION_DECL && !d->as.declaration.result ? REPORT_FUNCTION_DESIGNATORS : REPORT_NONE;
        cgen_error_report(g, name, section,
            "record field initializer requires an ordinary value-returning function"); return false;
    }
    ExpressionType result = semantic_expression_type(g->context, d->as.declaration.result->as.declaration.names);
    AstNode *result_shape = semantic_component_shape(g->context, d->as.declaration.result->as.declaration.type);
    if (!cgen_ctype(result) && result.kind != TYPE_ARRAY && result.kind != TYPE_RECORD &&
        (!result_shape || result_shape->kind != AST_MODULE_TYPE)) {
        cgen_error(g, name, "C generation requires a supported value result in record initializer functions"); return false;
    }
    AstNode *parameters = d->as.declaration.parameters;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next) {
        ExpressionType type = semantic_expression_type(g->context, group->as.declaration.names);
        AstNode *shape = semantic_component_shape(g->context, group->as.declaration.type);
        if ((group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)) ||
            (!cgen_ctype(type) && type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD &&
             (!shape || shape->kind != AST_MODULE_TYPE))) {
            cgen_error(g, name, "C generation requires supported value parameters in record initializer functions"); return false;
        }
    }
    return true;
}

/* Record descriptors follow lexical parameter order. Projection scopes also
 * contain field-type aliases, and copying them can reverse insertion order. */
Symbol *cgen_record_argument(RecordLayout *record, Symbol *previous)
{
    AstNode *shape = record->definition->syntax;
    if (!shape->type_template || !shape->scope->parent) return NULL;
    bool next = previous == NULL;
    Symbol *prior = previous ? cgen_module_original_symbol(
        previous->declaration->as.declaration.names->symbol) : NULL;
    for (Scope *scope = shape->type_template->scope; scope; scope = scope->parent) {
        if (scope->kind != SCOPE_PROTOTYPE || !scope->owner) continue;
        AstNode *parameters = scope->owner->as.declaration.parameters;
        for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
            for (AstNode *name = group->as.declaration.names; name; name = name->next) {
                Symbol *formal = cgen_module_original_symbol(name->symbol);
                if (!next) { if (formal == prior) next = true; continue; }
                for (Symbol *symbol = shape->scope->parent->symbols; symbol; symbol = symbol->next) {
                    if (!record_model_actual(symbol)) continue;
                    if (cgen_module_original_symbol(symbol->declaration->as.declaration.names->symbol) == formal)
                        return symbol;
                }
            }
    }
    return NULL;
}

bool cgen_record_argument_position(RecordLayout *record, Symbol *formal, size_t *position)
{
    *position = 0;
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
        if (cgen_module_original_symbol(s->declaration->as.declaration.names->symbol) ==
            cgen_module_original_symbol(formal)) return true;
        (*position)++;
    }
    return false;
}

/* Extra alias profiles describe inputs outside the native record arguments.
 * Planning and emission must agree before they classify captured storage. */
bool cgen_aggregate_alias_profile(Generator *g, AggregateStorage *value)
{
    ExpressionType element = cgen_array_element_type(g, &value->layout);
    if (cgen_array_module_namespace(g, element)) return false;
    if (value->layout.element_syntax || element.kind != TYPE_RECORD) return true;
    RecordLayout *record = cgen_record_layout(g, element, value->symbol ?
        value->symbol->declaration : g->context->program);
    if (!record) return true;
    for (TypeValue *input = value->types; input; input = input->next) {
        size_t position;
        if (!cgen_record_argument_position(record, input->formal, &position)) return true;
    }
    return false;
}

/* Unused component arguments still require a frozen record type environment.
 * Cache this property across nested record layouts. */
bool cgen_record_runtime_array_arguments(Generator *g, RecordLayout *record)
{
    if (record->argument_layout) return record->argument_layout == 2;
    record->argument_layout = 1;
    for (RecordField *field = record->fields; field; field = field->next) {
        AstNode *syntax = field->component->declaration->as.declaration.type;
        bool own = (field->component->type.kind == TYPE_ARRAY && cgen_runtime_type_arguments(g, syntax)) ||
            cgen_scalar_domain_runtime_arguments(g, syntax);
        bool nested = field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD &&
            cgen_record_runtime_array_arguments(g, cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name));
        if (field->component->type.kind == TYPE_RECORD)
            nested |= cgen_record_runtime_array_arguments(g, cgen_record_layout(g, field->component->type, field->component->name));
        if (own || nested) { record->argument_layout = 2; return true; }
    }
    return false;
}

/* A native layout can still carry constants, defaults and prototype values
 * whose lifetime belongs to the type rather than to its payload. */
bool cgen_record_has_environment(Generator *g, RecordLayout *record)
{
    return record->type_owner || record->runtime_constants || record->dependencies ||
        cgen_record_runtime_arguments(g, record);
}

bool cgen_record_runtime_arguments(Generator *g, RecordLayout *record)
{
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
        AstNode *actual = record_model_actual(s);
        ExpressionType argument = semantic_expression_type(g->context, actual);
        if (argument.kind == TYPE_ARRAY || argument.kind == TYPE_RECORD ||
            constant_classify(actual, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) return true;
    }
    return cgen_record_runtime_array_arguments(g, record);
}

/* Follow definitions written here, not references to previously defined types. */
void cgen_record_constant_expressions(Generator *g, NodeStack *expressions, AstNode *type)
{
    NodeStack types = {0};
    cgen_push_node(g, &types, type);
    while (types.count && !g->failed) {
        AstNode *n = types.items[--types.count];
        if (g->checks && n->kind == AST_APPLY)
            cgen_push_node(g, expressions, n->type_preconditions);
        AstNode *definition = cgen_projected_type_definition(g, n);
        if (definition) cgen_push_node(g, &types, definition);
        else if (n->kind == AST_APPLY && n->type_instance) cgen_push_node(g, &types, n->type_instance);
        else if (n->kind == AST_ARRAY_TYPE) {
            cgen_push_node(g, &types, n->as.type_form.element);
            if (g->context->has_type_preconditions) cgen_push_node(g, &types, n->as.type_form.index);
        }
        else if (n->kind == AST_RECORD_TYPE) cgen_push_node(g, &types, n->as.type_form.members);
        else if (n->kind == AST_VARIANT) {
            ConstantValue tag;
            AstNode *arm = semantic_known_variant_arm(g->context, n, &tag);
            if (arm) cgen_push_node(g, &types, arm->as.arm.body);
            cgen_push_node(g, &types, n->next);
        } else if (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL) {
            if (n->kind == AST_CONST_DECL && cgen_runtime_record_constant(g, n->as.declaration.names))
                cgen_push_node(g, expressions, n->as.declaration.value);
            cgen_push_node(g, &types, n->as.declaration.type);
            cgen_push_node(g, &types, n->next);
        }
    }
    ast_nodes_dispose(&types);
}

void cgen_record_routine_interface(Generator *g, AstNode *type, Routine *owner)
{
    NodeStack stack = {0};
    cgen_push_node(g, &stack, type);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        AstNode *definition = cgen_projected_type_definition(g, n);
        if (definition) cgen_push_node(g, &stack, definition);
        else if (n->kind == AST_APPLY && n->type_instance) cgen_push_node(g, &stack, n->type_instance);
        else if (n->kind == AST_ARRAY_TYPE) cgen_push_node(g, &stack, n->as.type_form.element);
        else if (n->kind == AST_RECORD_TYPE) {
            RecordLayout *record = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = n}, n);
            if (!record) break;
            if (record->native_components || record->definition->variant || ((record->runtime_constants || record->runtime_defaults) &&
                (!n->type_template || record->runtime_constants || record->dependencies)) ||
                cgen_record_runtime_arguments(g, record))
                record->type_owner = owner;
            AstNode *previous = NULL;
            for (RecordField *f = record->fields; f; f = f->next) {
                AstNode *d = f->component->declaration;
                if (d != previous) cgen_push_node(g, &stack, d->as.declaration.type);
                previous = d;
            }
        }
    }
    ast_nodes_dispose(&stack);
}

/* Derive the representation instead of maintaining another mutable flag.
 * Dynamic bounds alone do not require descriptor-based element access. */
static AggregateRepresentation aggregate_representation(Generator *g,
                                                        AggregateStorage *value)
{
    if (!value) return AGGREGATE_ABSENT;
    bool record = cgen_aggregate_is_record(value);
    bool described = value->runtime_value != 0;
    if (cgen_array_element_type(g, &value->layout).kind == TYPE_RECORD) {
        RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &value->layout), g->context->program);
        described |= layout && (layout->dynamic || value->payload_type);
    }
    if (described) return record ? AGGREGATE_DESCRIBED_RECORD : AGGREGATE_DESCRIBED_ARRAY;
    return record ? AGGREGATE_NATIVE_RECORD : AGGREGATE_NATIVE_ARRAY;
}

bool cgen_dynamic_record(Generator *g, AggregateStorage *value)
{
    return aggregate_representation(g, value) == AGGREGATE_DESCRIBED_RECORD;
}

bool cgen_runtime_record_array(Generator *g, AggregateStorage *value)
{
    return aggregate_representation(g, value) == AGGREGATE_DESCRIBED_ARRAY;
}

static bool record_dynamic_literals(Generator *g, RecordLayout *record)
{
    if (record->dynamic) return true;
    if (record->literal_layout) return record->literal_layout == 2;
    record->literal_layout = 1;
    for (RecordField *field = record->fields; field; field = field->next)
        if (field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD &&
            record_dynamic_literals(g, cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name))) {
            record->literal_layout = 2; return true;
        }
    return false;
}

bool cgen_aggregate_literal_needs_runtime(Generator *g, ExpressionType element, AstNode *value)
{
    if (element.kind == TYPE_RECORD && record_dynamic_literals(g, cgen_record_layout(g, element, value))) return true;
    NodeStack stack = {0};
    cgen_push_node(g, &stack, value);
    bool dynamic = false;
    while (stack.count && !g->failed && !dynamic) {
        AstNode *node = stack.items[--stack.count];
        if (node->kind == AST_NAME || node->kind == AST_SELECT) {
            ExpressionType type = semantic_expression_type(g->context, node);
            if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
                ConstantValue constant = constant_evaluate(node, &g->context->diagnostics);
                dynamic = type.kind == TYPE_ARRAY && array_has_dynamic_bounds(g, type) &&
                    constant.kind != CONSTANT_STRING;
                if (constant.array_value != node) cgen_push_node(g, &stack, constant.array_value);
            }
        }
        cgen_push_node(g, &stack, node->next);
        cgen_push_children(g, &stack, node);
    }
    ast_nodes_dispose(&stack);
    return dynamic;
}

bool cgen_runtime_aggregate(Generator *g, AggregateStorage *value)
{
    AggregateRepresentation representation = aggregate_representation(g, value);
    return representation == AGGREGATE_DESCRIBED_RECORD ||
        representation == AGGREGATE_DESCRIBED_ARRAY;
}

/* A descriptor carries type inputs independently of the payload's C shape.
 * Native module arrays still contain frames when their result is described. */
const char *cgen_storage_element_ctype(Generator *g, AggregateStorage *value)
{
    ExpressionType element = cgen_array_element_type(g, &value->layout);
    if (cgen_array_module_namespace(g, element) || !cgen_runtime_aggregate(g, value))
        return cgen_native_ctype(g, element, value->layout.is_unsigned);
    return "unsigned char";
}

void cgen_storage_element_size(Generator *g, AggregateStorage *value)
{
    if (cgen_runtime_aggregate(g, value)) {
        size_t type = cgen_aggregate_payload_type(value);
        if (!cgen_aggregate_is_record(value)) fprintf(g->out, "euc_record_align(euc_type_%zu->size, euc_type_%zu->alignment, ", type, type);
        else { fprintf(g->out, "euc_type_%zu->size", type); return; }
        cgen_location(g, g->context->program->span); fputc(')', g->out);
    }
    else fprintf(g->out, "sizeof(%s)", cgen_native_ctype(g, cgen_array_element_type(g, &value->layout), value->layout.is_unsigned));
}

void cgen_storage_element_flags(Generator *g, AggregateStorage *value)
{
    if (cgen_runtime_aggregate(g, value))
        fprintf(g->out, "euc_type_%zu->flags", cgen_aggregate_payload_type(value));
    else fprintf(g->out, "(size_t)%zu", cgen_element_flags(g, cgen_array_element_type(g, &value->layout)));
}

/* Runtime views describe contiguous payloads using their actual type graph.
 * Fixed local values retain native C storage. Semantic analysis checks
 * mutability; value copies also initialize constant snapshots. */
/* Frozen initializer sources are fully initialized. A captured local may
 * still use the ordinary flag-bearing ABI, so give that view real true flags. */
void cgen_prepare_initializer_capture(Generator *g, AggregateStorage *source, AggregateStorage *expected, AstNode *site)
{
    if (!source || !expected || expected->value_parameter || !source->value_parameter) return;
    AggregateStorage *view = calloc(1, sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while preparing an initializer capture"); return; }
    *view = *source;
    view->id = ++g->serial;
    view->value_parameter = view->literal = false;
    view->reference = view->view = view->readonly = true;
    view->owner = g->current;
    view->next = g->aggregates;
    g->aggregates = view;
    cgen_ensure_memory_scope(g);
    fprintf(g->out, "const size_t euc_capture_count_%zu = euc_array_count(", view->id);
    cgen_array_count(g, &source->layout); fputs(", ", g->out); cgen_storage_element_flags(g, source);
    fputs(", sizeof(bool), ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
    fprintf(g->out, "const %s *euc_a_%zu = euc_a_%zu;\n"
        "bool *euc_ai_%zu = euc_array_value_allocate(&euc_memory_%zu, euc_capture_count_%zu, sizeof(bool), ",
        cgen_native_ctype(g, cgen_array_element_type(g, &source->layout), source->layout.is_unsigned), view->id, source->id,
        view->id, g->cleanup->id, view->id);
    cgen_location(g, site->span); fprintf(g->out, ");\n(void)euc_a_%zu;\n", view->id);
    fprintf(g->out, "for (size_t euc_capture_%zu = 0; euc_capture_%zu < euc_capture_count_%zu; ++euc_capture_%zu) "
        "euc_ai_%zu[euc_capture_%zu] = true;\n", view->id, view->id, view->id, view->id, view->id, view->id);
}

void cgen_record_value_expression(Generator *g, AggregateStorage *value)
{
    fprintf(g->out, "(EucRecordValue){.type = euc_type_%zu, .data = (void *)euc_a_%zu, ", cgen_aggregate_payload_type(value), value->id);
    if (!value->value_parameter && !value->literal) fprintf(g->out, ".flags = (bool *)euc_ai_%zu, ", value->id);
    if (value->runtime_value) fprintf(g->out, ".bit_offset = euc_field_%zu.bit_offset, .owner = euc_field_%zu.owner, "
        ".field = euc_field_%zu.field, EUC_REPRESENTATION_VIEW(euc_field_%zu) ",
        value->runtime_value, value->runtime_value, value->runtime_value, value->runtime_value);
    else {
        fputs(".owner = ", g->out); cgen_aggregate_memory_owner(g, value); fputs(", ", g->out);
    }
    if (!value->runtime_value && value->reference && !value->literal)
        fputs("EUC_REPRESENTATION_REFERENCE ", g->out);
    if (g->write_hooks) {
        fputs(".write_hook = ", g->out);
        if (value->runtime_value && !cgen_value_write_hook(g, cgen_aggregate_place(g, value)))
            fprintf(g->out, "euc_field_%zu.write_hook", value->runtime_value);
        else cgen_write_hook_value(g, cgen_aggregate_place(g, value));
        fputs(", ", g->out);
    }
    fputs(".initialized = ", g->out);
    if (value->value_parameter || value->literal) fputs("true", g->out);
    else if (value->reference || value->view) fprintf(g->out, "(euc_ai_%zu == NULL)", value->id);
    else fputs("false", g->out);
    fputc('}', g->out);
}

size_t cgen_record_tag_value(Generator *g, AggregateStorage *record, ExpressionType type,
                                 bool is_unsigned, AstNode *site)
{
    g->uses_record_runtime = true;
    size_t id = ++g->serial;
    fprintf(g->out, "const EucRecordOrdinal euc_tag_%zu = euc_record_variant_tag(", id);
    cgen_record_value_expression(g, record); fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
    fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, type, is_unsigned), id);
    if (cgen_wide(type)) {
        fprintf(g->out, "%s(euc_tag_%zu, ", is_unsigned ? "euc_record_unsigned_ordinal" : "euc_record_signed_ordinal", id);
        cgen_location(g, site->span); fputc(')', g->out);
    } else fprintf(g->out, "euc_tag_%zu.magnitude", id);
    fputs(";\n", g->out); g->last_unsigned = is_unsigned;
    return id;
}

bool cgen_initializer_syntax_equal(Generator *g, AstNode *left, AstNode *right)
{
    RecordSyntaxEquality equality = record_model_initializer_equal(left, right);
    if (equality == RECORD_SYNTAX_NO_MEMORY)
        cgen_error(g, left, "out of memory while comparing record initializers");
    return equality == RECORD_SYNTAX_EQUAL;
}

static bool record_local_designator(AstNode *node, Scope *scope)
{
    while (node) {
        if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_APPLY) node = node->as.apply.callee;
        else {
            if (node->kind != AST_NAME || !node->symbol) return false;
            for (;;) {
                if (node->symbol->scope == scope) return true;
                if (!scope || scope->kind != SCOPE_VARIANT) return false;
                scope = scope->parent;
            }
        }
    }
    return false;
}

/* Enclosing record constants are extended inputs of a nested definition.
 * Corresponding projections can defer their values to descriptor checks. */
bool cgen_type_record_enclosing_constant(AstNode *node, Scope *scope)
{
    Symbol *symbol = node->kind == AST_NAME ? node->symbol : NULL;
    if (!symbol || symbol->kind != SYMBOL_CONSTANT || record_local_designator(node, scope)) return false;
    for (Scope *parent = scope ? scope->parent : NULL; parent; parent = parent->parent)
        if (parent == symbol->scope) return parent->kind == SCOPE_RECORD || parent->kind == SCOPE_VARIANT;
    return false;
}

static bool record_basic_initializer(Generator *g, AstNode *left, AstNode *right)
{
    RecordSyntaxEquality result = record_model_basic_initializer_equal(g->context, left, right);
    if (result == RECORD_SYNTAX_NO_MEMORY)
        cgen_error(g, left, "out of memory while comparing record initializer syntax");
    return result == RECORD_SYNTAX_EQUAL;
}

static bool record_local_tag(AstNode *node, Scope *scope)
{
    if (node->kind != AST_NAME) return false;
    while (scope && scope->kind == SCOPE_VARIANT) scope = scope->parent;
    if (!scope || scope->kind != SCOPE_RECORD || !scope->owner || scope->owner->kind != AST_RECORD_TYPE) return false;
    for (AstNode *member = scope->owner->as.type_form.members; member; member = member->next)
        if (member->kind == AST_VARIANT) return node->symbol == member->as.variant.tag->symbol;
    return false;
}

static bool runtime_initializer_values_equal(Generator *g, AstNode *left, AstNode *right,
                                              Scope *left_scope, Scope *right_scope, bool bound_values)
{
    AstPairs stack = {0};
    if (!ast_pairs_push(&stack, left, right)) goto no_memory;
    bool equal = true;
    while (stack.count && equal) {
        AstPair pair = stack.items[--stack.count];
        AstNode *a = pair.left, *b = pair.right;
        if (!a || !b) continue; /* Syntax was compared separately. */
        AstNode *actual_a = record_model_actual(a->symbol), *actual_b = record_model_actual(b->symbol);
        if (actual_a && actual_b) {
            if (bound_values && a->symbol->declaration->as.declaration.names->symbol ==
                b->symbol->declaration->as.declaration.names->symbol) {
                /* Corresponding prototype values are checked in the frozen
                 * descriptor after actual arguments have been bound. */
                if (!ast_pairs_push(&stack, a->next, b->next)) goto no_memory;
                continue;
            }
            /* Actual expressions supply extended parameter values; their
             * spelling is not part of the record initializer's syntax. */
            if (cgen_ctype(semantic_expression_type(g->context, a)) &&
                cgen_ctype(semantic_expression_type(g->context, b)) &&
                constant_classify(actual_a, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                constant_classify(actual_b, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
                ConstantValue x = constant_evaluate(actual_a, &g->context->diagnostics);
                ConstantValue y = constant_evaluate(actual_b, &g->context->diagnostics);
                if (x.kind != CONSTANT_UNKNOWN && y.kind != CONSTANT_UNKNOWN) {
                    equal = constant_equal(x, y);
                    if (!ast_pairs_push(&stack, a->next, b->next)) goto no_memory;
                    continue;
                }
            }
            if (record_local_tag(a, left_scope) && record_local_tag(b, right_scope) &&
                (cgen_type_implicit_bound(g, actual_a) || cgen_type_implicit_bound(g, actual_b))) {
                /* Both substitutions are the concrete tag checked by the type
                 * graph. A hidden tag need not be statically known here. */
                if (!ast_pairs_push(&stack, a->next, b->next)) goto no_memory;
                continue;
            }
            if (!cgen_initializer_syntax_equal(g, actual_a, actual_b)) { equal = false; break; }
            a = actual_a; b = actual_b;
        }
        bool known = false;
        bool local = record_local_designator(a, left_scope) && record_local_designator(b, right_scope);
        if (local) known = true; /* Local values belong to the extended field definitions. */
        AstNode *receiver_a = cgen_record_call_receiver(g, a), *receiver_b = cgen_record_call_receiver(g, b);
        if (receiver_a && receiver_b && a->symbol && b->symbol &&
            a->symbol->kind == SYMBOL_FUNCTION && b->symbol->kind == SYMBOL_FUNCTION) {
            equal = cgen_module_original_symbol(a->symbol) == cgen_module_original_symbol(b->symbol);
            if (equal && !ast_pairs_push(&stack, receiver_a, receiver_b)) goto no_memory;
            known = true;
        } else if ((!local && (initializer_dependency(g, a) || initializer_dependency(g, b))) ||
            ((a->kind == AST_NAME || a->kind == AST_SELECT) && a->symbol && a->symbol->kind == SYMBOL_FUNCTION)) {
            equal = cgen_storage_symbol(a->symbol) == cgen_storage_symbol(b->symbol) ||
                (bound_values && cgen_type_record_enclosing_constant(a, left_scope) && cgen_type_record_enclosing_constant(b, right_scope) &&
                 cgen_module_original_symbol(a->symbol) == cgen_module_original_symbol(b->symbol));
            known = true;
        }
        if (scalar_standard_symbol(a->symbol) && scalar_standard_symbol(b->symbol)) {
            AstNode *x = a->symbol->standard_receiver, *y = b->symbol->standard_receiver;
            equal = a->symbol->standard == b->symbol->standard &&
                ((!x && !y) || (x && y && cgen_initializer_syntax_equal(g, x, y)));
            known = true;
        }
        if (!known && cgen_ctype(semantic_expression_type(g->context, a)) && cgen_ctype(semantic_expression_type(g->context, b)) &&
            constant_classify(a, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
            constant_classify(b, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
            if ((a->kind == AST_NAME || a->kind == AST_SELECT) && a->symbol && b->symbol &&
                (a->symbol->kind == SYMBOL_CONSTANT || a->symbol->kind == SYMBOL_ENUM_VALUE) &&
                (b->symbol->kind == SYMBOL_CONSTANT || b->symbol->kind == SYMBOL_ENUM_VALUE)) {
                (void)constant_evaluate(a, &g->context->diagnostics);
                (void)constant_evaluate(b, &g->context->diagnostics);
            }
            known = a->constant_state == 2 && b->constant_state == 2 &&
                a->constant.kind != CONSTANT_UNKNOWN && b->constant.kind != CONSTANT_UNKNOWN;
            if (known) equal = constant_equal(a->constant, b->constant);
        }
        if (known) {
            if (!ast_pairs_push(&stack, a->next, b->next)) goto no_memory;
        } else {
            AstPairExpansion step = ast_pairs_expand(&stack, a, b);
            if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
            if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
        }
    }
    ast_pairs_dispose(&stack);
    return equal;
no_memory:
    ast_pairs_dispose(&stack);
    cgen_error(g, left, "out of memory while comparing record initializer dependencies");
    return false;
}

/* Validate known array domains even when an unused type needs no constructor
 * code. Dependent bounds remain checks at the eventual routine boundary. */
static bool record_initializer_call_arguments(Generator *g, AstNode *call)
{
    AstNode *declaration = call->as.apply.callee->symbol->declaration;
    AstNode *parameters = declaration->as.declaration.parameters;
    AstNode *actual = call->as.apply.arguments;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name && actual; name = name->next, actual = actual->next) {
            ExpressionType a = semantic_expression_type(g->context, name);
            ExpressionType b = semantic_expression_type(g->context, actual);
            bool array = a.kind == TYPE_ARRAY && b.kind == TYPE_ARRAY, incompatible = false;
            while (a.kind == TYPE_ARRAY && b.kind == TYPE_ARRAY) {
                AstNode *x = a.identity, *y = b.identity;
                ExpressionType ix = semantic_expression_type(g->context, x->as.type_form.index);
                ExpressionType iy = semantic_expression_type(g->context, y->as.type_form.index);
                if (((x->flags ^ y->flags) & AST_FLAG_PACKED) ||
                    semantic_scalar_type_equality(g->context, ix, iy) == SCALAR_TYPES_DIFFERENT) {
                    incompatible = true; break;
                }
                if (x == y) { array = false; break; }
                a = semantic_expression_type(g->context, x->as.type_form.element);
                b = semantic_expression_type(g->context, y->as.type_form.element);
            }
            if (array && !incompatible) {
                ScalarTypeEquality element = a.kind == TYPE_POINTER || b.kind == TYPE_POINTER ?
                    semantic_pointer_type_equality(g->context, a, b) : semantic_scalar_type_equality(g->context, a, b);
                incompatible = element == SCALAR_TYPES_DIFFERENT;
            }
            if (incompatible) {
                cgen_error_report(g, actual, cgen_type_compatibility_report_section(g, a, b),
                    "array argument requires identical index and component types, including packing");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                    "array parameter is declared here");
                return false;
            }
        }
    return true;
}

static bool record_runtime_initializer(Generator *g, RecordField *field)
{
    NodeStack stack = {0};
    cgen_push_node(g, &stack, field->initializer);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        cgen_push_node(g, &stack, n->next);
        AstNode *receiver = initializer_metadata_receiver(g, n);
        if (receiver) { cgen_push_node(g, &stack, receiver); continue; }

        if (initializer_dependency(g, n) || (record_model_actual(n->symbol) &&
            cgen_structured_type_value(cgen_prototype_value_type(g, n)))) continue;
        if ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol && n->symbol->kind == SYMBOL_FUNCTION) {
            (void)record_initializer_function(g, n);
            cgen_push_node(g, &stack, cgen_record_call_receiver(g, n));
            continue;
        }
        if (cgen_ctype(semantic_expression_type(g->context, n)) && n->constant_state == 2 &&
            n->constant.kind != CONSTANT_UNKNOWN && n->constant.kind != CONSTANT_ERROR &&
            constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        if (n->kind == AST_NAME) {
            Symbol *symbol = n->symbol;
            bool local = symbol && symbol->scope == field->component->name->symbol->scope;
            if (symbol && ((symbol->kind == SYMBOL_FIELD && local) || symbol->kind == SYMBOL_TYPE)) continue;
            if (symbol && (symbol->kind == SYMBOL_CONSTANT || symbol->kind == SYMBOL_ENUM_VALUE) &&
                (cgen_ctype(semantic_expression_type(g->context, n)) || local) &&
                constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
            cgen_error(g, n, "record field initializer requires fields of the containing record or constant values");
        } else if (n->kind == AST_APPLY) {
            if (constant_set_constructor(n)) { cgen_push_node(g, &stack, n->as.apply.arguments); continue; }
            if (n->as.apply.callee->symbol && n->as.apply.callee->symbol->kind == SYMBOL_FUNCTION) {
                if (record_initializer_function(g, n->as.apply.callee) && record_initializer_call_arguments(g, n)) {
                    cgen_push_node(g, &stack, n->as.apply.arguments);
                    cgen_push_node(g, &stack, cgen_record_call_receiver(g, n->as.apply.callee));
                }
                continue;
            }
            ExpressionType callee = semantic_expression_type(g->context, n->as.apply.callee);
            if (callee.kind != TYPE_ARRAY || callee.denotes_type)
                cgen_error(g, n, "C generation does not yet support routine calls or constructors in record field initializers");
            else cgen_push_children(g, &stack, n);
        } else if (n->kind == AST_DEREFERENCE) {
            cgen_push_node(g, &stack, n->as.dereference.operand);
        } else if (n->kind == AST_SELECT) {
            if (n->symbol && n->symbol->standard == STANDARD_COLLECTION_REF_COUNT) {
                cgen_push_children(g, &stack, n); continue;
            }
            if (n->symbol && n->symbol->kind == SYMBOL_CONSTANT &&
                constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                cgen_ctype(semantic_expression_type(g->context, n))) continue;
            if (n->symbol && n->symbol->scope->kind == SCOPE_MODULE &&
                !semantic_expression_type(g->context, n->as.select.base).denotes_type) {
                cgen_push_node(g, &stack, n->as.select.base); continue;
            }
            if (n->symbol && n->symbol->kind == SYMBOL_CONSTANT &&
                n->symbol->standard != STANDARD_TYPE_SIZE && n->symbol->standard != STANDARD_TYPE_ALIGNMENT) {
                cgen_error(g, n, "C generation does not yet support external aggregate or runtime metadata in record field initializers");
            } else cgen_push_children(g, &stack, n);
        } else if (n->kind == AST_LITERAL || n->kind == AST_ALL) continue;
        else if (n->kind == AST_UNARY || n->kind == AST_BINARY || n->kind == AST_RANGE) cgen_push_children(g, &stack, n);
        else cgen_error(g, n, "C generation does not yet support this record field initializer expression");
    }
    ast_nodes_dispose(&stack);
    if (g->failed) {
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        return false;
    }
    field->runtime_initializer = true;
    return true;
}

bool cgen_native_constant_matches(Generator *g, ExpressionType type, ConstantValue value)
{
    switch (type.kind) {
    case TYPE_REAL: return value.kind == CONSTANT_REAL;
    case TYPE_INTEGER: return value.kind == CONSTANT_INTEGER;
    case TYPE_BOOLEAN: return value.kind == CONSTANT_BOOLEAN;
    case TYPE_CHAR: return value.kind == CONSTANT_CHAR;
    case TYPE_ENUM: return value.kind == CONSTANT_ENUM && semantic_enum_equal(value.enum_type, type.identity);
    case TYPE_POINTER: return value.kind == CONSTANT_NIL && (!value.pointer_type ||
        semantic_pointer_type_equality(g->context, type, (ExpressionType){.kind = TYPE_POINTER, .identity = value.pointer_type}) != SCALAR_TYPES_DIFFERENT);
    case TYPE_SET: return value.kind == CONSTANT_SET && cgen_value_native_type_equality(g,
        (ValueTypeInstance){.semantic = type},
        (ValueTypeInstance){.semantic = {.kind = TYPE_SET, .identity = value.set->type}}) == SCALAR_TYPES_EQUAL;
    default: return false;
    }
}

/* Literal components and defaults obey the same storage limits. Callers keep
 * their own contextual messages and declaration notes. Type identity has
 * already been checked; Integer constants themselves remain mathematical. */
ScalarConstantBounds cgen_scalar_constant_bounds(Generator *g,
    ExpressionType type, bool is_unsigned, ConstantValue value)
{
    if (type.kind == TYPE_INTEGER && (is_unsigned ? value.negative :
        cgen_unsigned_constant(value) || (value.negative &&
            value.magnitude > UINT64_C(9223372036854775808))))
        return SCALAR_CONSTANT_NATIVE_LIMIT;
    if (!type.range) return SCALAR_CONSTANT_VALID;
    ConstantValue lower = constant_evaluate(type.range->as.range.lower, &g->context->diagnostics);
    ConstantValue upper = constant_evaluate(type.range->as.range.upper, &g->context->diagnostics);
    int low, high;
    if (!constant_compare(value, lower, &low) || !constant_compare(value, upper, &high))
        return SCALAR_CONSTANT_UNKNOWN_RANGE;
    return low < 0 || high > 0 ? SCALAR_CONSTANT_OUTSIDE_RANGE : SCALAR_CONSTANT_VALID;
}

static DiagnosticReportSection component_bounds_report_section(Generator *g, AstNode *range,
    ConstantValue lower, ConstantValue upper, DiagnosticReportSection section)
{
    if (lower.kind == CONSTANT_ERROR || upper.kind == CONSTANT_ERROR) return REPORT_NONE;
    AstNode *a = range->as.range.lower, *b = range->as.range.upper;
    ConstantClass first = a->constant_class_state == 2 ? a->constant_class : CONSTANT_CLASS_UNKNOWN;
    ConstantClass last = b->constant_class_state == 2 ? b->constant_class : CONSTANT_CLASS_UNKNOWN;
    AstNode *bound = first == CONSTANT_CLASS_VARIABLE || first == CONSTANT_CLASS_FIXED ? a :
        last == CONSTANT_CLASS_VARIABLE || last == CONSTANT_CLASS_FIXED ? b : NULL;
    return bound ? semantic_constant_report_section(g->context, bound, bound == a ? lower : upper, section) : REPORT_NONE;
}

static bool record_initializer(Generator *g, RecordField *field)
{
    AstNode *value = field->initializer;
    if ((field->array && (field->array->dynamic ||
         (cgen_array_element_type(g, field->array).kind == TYPE_RECORD &&
          record_dynamic_literals(g, cgen_record_layout(g, cgen_array_element_type(g, field->array), value))))) ||
        constant_classify(value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
        return record_runtime_initializer(g, field);
    }
    if (field->array) return record_aggregate_initializer(g, field);
    ConstantValue initial = constant_evaluate(value, &g->context->diagnostics);
    if (!cgen_native_constant_matches(g, field->component->type, initial)) {
        cgen_error_report(g, value,
            field->component->type.kind == TYPE_REAL || initial.kind == CONSTANT_UNKNOWN ? REPORT_NONE :
                semantic_constant_report_section(g->context, value, initial, REPORT_TYPE_COMPATIBILITY),
            "record field initializer requires a manifest constant of its field type"); return false;
    }
    ScalarConstantBounds bounds = cgen_scalar_constant_bounds(g, field->component->type, field->is_unsigned, initial);
    switch (bounds) {
    case SCALAR_CONSTANT_VALID: break;
    case SCALAR_CONSTANT_NATIVE_LIMIT:
        cgen_error(g, value, "record field initializer is outside the native field domain");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        return false;
    case SCALAR_CONSTANT_UNKNOWN_RANGE: case SCALAR_CONSTANT_OUTSIDE_RANGE:
        cgen_error_report(g, value,
            bounds == SCALAR_CONSTANT_OUTSIDE_RANGE && field->component->type.kind != TYPE_REAL ? REPORT_CONSTANTS_VARIABLES : REPORT_NONE,
            "record field initializer is outside the field subrange");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        return false;
    }
    field->initial = initial;
    return true;
}

static bool record_initializers_equal(Generator *g, RecordField *a, RecordField *b, bool bound_values)
{
    if (!record_basic_initializer(g, a->initializer, b->initializer)) return false;
    if (!a->initializer) return true;
    /* Folded aggregates have already passed component type checks. Compare
     * their complete value instead of the identities of referenced constants. */
    if (!a->runtime_initializer && !b->runtime_initializer &&
        (a->initial_data || b->initial_data))
        return a->initial_data && b->initial_data && !strcmp(a->initial_data, b->initial_data);
    if (!runtime_initializer_values_equal(g, a->initializer, b->initializer,
        a->component->name->symbol->scope, b->component->name->symbol->scope, bound_values)) return false;
    if (a->runtime_initializer || b->runtime_initializer) return true;
    return constant_equal(a->initial, b->initial);
}

static bool record_leaf_types_match(Generator *g, ExpressionType a, ExpressionType b, RecordEquality mode)
{
    if (cgen_aggregate_equal(g, a, b)) return true;
    bool runtime = mode == RECORD_POSSIBLE || mode == RECORD_ASSIGNABLE || mode == RECORD_FRAME;
    return runtime && a.kind == TYPE_POINTER && b.kind == TYPE_POINTER &&
        semantic_pointer_type_equality(g->context, a, b) != SCALAR_TYPES_DIFFERENT;
}

static bool record_arrays_match(Generator *g, ArrayLayout *a, ArrayLayout *b,
                                 RecordEquality mode, RecordMatch **memo)
{
    ScalarTypeEquality index = semantic_scalar_type_equality(g->context, a->index, b->index);
    if (a->packed != b->packed || a->is_unsigned != b->is_unsigned ||
        a->index.kind != b->index.kind || index == SCALAR_TYPES_DIFFERENT) return false;
    if (a->dynamic || b->dynamic) {
        if (mode != RECORD_POSSIBLE && mode != RECORD_ASSIGNABLE && mode != RECORD_FRAME) return false;
    } else if (a->length != b->length || a->count != b->count || index != SCALAR_TYPES_EQUAL) return false;
    if (a->child || b->child) return a->child && b->child && record_arrays_match(g, a->child, b->child, mode, memo);
    if (cgen_array_element_type(g, a).kind == TYPE_RECORD && cgen_array_element_type(g, b).kind == TYPE_RECORD)
        return record_fields_walk(g, cgen_record_layout(g, cgen_array_element_type(g, a), g->context->program),
            cgen_record_layout(g, cgen_array_element_type(g, b), g->context->program), mode, memo);
    if (mode == RECORD_FRAME || mode == RECORD_POSSIBLE || mode == RECORD_ASSIGNABLE) {
        ModuleNamespace *left = cgen_array_module_namespace(g, cgen_array_element_type(g, a));
        ModuleNamespace *right = cgen_array_module_namespace(g, cgen_array_element_type(g, b));
        if (left || right) return cgen_module_frame_equal(left, right);
    }
    return record_leaf_types_match(g, cgen_array_element_type(g, a), cgen_array_element_type(g, b), mode);
}

bool cgen_possible_array_layout(Generator *g, ArrayLayout *a, ArrayLayout *b)
{
    RecordMatch *matches = NULL;
    bool compatible = record_arrays_match(g, a, b, RECORD_POSSIBLE, &matches);
    while (matches) { RecordMatch *next = matches->next; free(matches); matches = next; }
    return compatible;
}

void cgen_type_record_variant_parameters(Generator *g, NodeStack *values, AstNode *variant)
{
    if (!variant) return;
    cgen_push_node(g, values, variant->as.variant.default_value);
    for (AstNode *arm = variant->as.variant.arms; arm; arm = arm->next)
        for (AstNode *label = arm->as.arm.labels ? arm->as.arm.labels->as.list.items : NULL; label; label = label->next) {
            cgen_push_node(g, values, label->kind == AST_RANGE ? label->as.range.lower : label);
            if (label->kind == AST_RANGE) cgen_push_node(g, values, label->as.range.upper);
        }
}

static bool record_variant_parameters_equal(Generator *g, AstNode *a, AstNode *b, RecordEquality mode)
{
    NodeStack left = {0}, right = {0};
    cgen_type_record_variant_parameters(g, &left, a); cgen_type_record_variant_parameters(g, &right, b);
    bool equal = left.count == right.count;
    for (size_t i = 0; equal && i < left.count; i++) {
        ConstantValue x = constant_evaluate(left.items[i], &g->context->diagnostics);
        ConstantValue y = constant_evaluate(right.items[i], &g->context->diagnostics);
        int order;
        if (x.kind == CONSTANT_UNKNOWN || y.kind == CONSTANT_UNKNOWN) equal = mode != RECORD_EXACT;
        else equal = constant_compare(x, y, &order) && !order;
    }
    ast_nodes_dispose(&left); ast_nodes_dispose(&right);
    return equal;
}

static bool record_fields_body(Generator *g, RecordLayout *a, RecordLayout *b,
                                RecordEquality mode, RecordMatch **memo)
{
    if (!a || !b || a->machine != b->machine) return false;
    if (a == b) return true;
    bool left_closed = a->definition->parameter && !a->definition->active_variant;
    bool right_closed = b->definition->parameter && !b->definition->active_variant;
    if (left_closed || right_closed) {
        if (mode == RECORD_FRAME && left_closed != right_closed) return false;
        if (mode == RECORD_EXACT || mode == RECORD_STORAGE || a->variant_family != b->variant_family) return false;
        if ((b->definition->any && !a->definition->any) ||
            (a->definition->any && mode != RECORD_ASSIGNABLE)) return false;
        if ((left_closed && (right_closed || b->definition->any)) ||
            (right_closed && (left_closed || a->definition->any))) {
            RecordAlternative *left = a->definition->alternatives, *right = b->definition->alternatives;
            for (; left && right; left = left->next, right = right->next)
                if (!record_fields_walk(g,
                    cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = left->shape}, left->arm),
                    cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = right->shape}, right->arm), mode, memo)) return false;
            return !left && !right;
        }
        RecordLayout *closed = left_closed ? a : b, *fixed = left_closed ? b : a;
        RecordVariantSelection selection = record_model_select_variant(closed->definition, fixed->definition->tag);
        if (selection.alternative && !selection.unresolved) {
            RecordAlternative *arm = selection.alternative;
            RecordLayout *selected = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, arm->arm);
            return record_fields_walk(g, left_closed ? selected : fixed, left_closed ? fixed : selected, mode, memo);
        }
        if (selection.unresolved)
            for (RecordAlternative *arm = closed->definition->alternatives; arm; arm = arm->next) {
                RecordLayout *selected = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, arm->arm);
                if (record_fields_walk(g, left_closed ? selected : fixed, left_closed ? fixed : selected, mode, memo)) return true;
            }
        return false;
    }
    bool widening = false;
    if (mode == RECORD_ASSIGNABLE && a->definition->any && !b->definition->any) {
        if (a->variant_family != b->variant_family) return false;
        RecordAlternative *selected = record_model_select_variant(a->definition, b->definition->tag).alternative;
        if (!selected) return false;
        a = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = selected->shape}, selected->arm);
        if (!a) return false;
        widening = true;
    }
    if (a->packed != b->packed || ((!a->dynamic && !b->dynamic) && a->flags != b->flags)) return false;
    if (mode == RECORD_STORAGE && a->dynamic != b->dynamic) return false;
    if (mode != RECORD_STORAGE && (a->definition->variant || b->definition->variant)) {
        if (!a->definition->variant || !b->definition->variant) return false;
        if (a->variant_family != b->variant_family) return false;
        if (!record_variant_parameters_equal(g, a->definition->variant, b->definition->variant, mode)) return false;
        if (a->definition->any != b->definition->any) return false;
        if (a->definition->any) {
            AstNode *x = a->definition->variant->as.variant.default_value;
            AstNode *y = b->definition->variant->as.variant.default_value;
            int order;
            if (!!x != !!y || (x && (!constant_compare(constant_evaluate(x, &g->context->diagnostics),
                constant_evaluate(y, &g->context->diagnostics), &order) || order))) return false;
            RecordAlternative *left = a->definition->alternatives, *right = b->definition->alternatives;
            for (; left && right; left = left->next, right = right->next) {
                if (left->otherwise != right->otherwise) return false;
                if (!left->otherwise && (!constant_compare(left->lower, right->lower, &order) || order ||
                    !constant_compare(left->upper, right->upper, &order) || order)) return false;
                if (!record_fields_walk(g,
                    cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = left->shape}, left->arm),
                    cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = right->shape}, right->arm), mode, memo)) return false;
            }
            if (left || right) return false;
        } else if (!widening) {
            int order;
            if (a->definition->tag.kind == CONSTANT_UNKNOWN || b->definition->tag.kind == CONSTANT_UNKNOWN) {
                if (mode == RECORD_EXACT) return false;
            } else if (!constant_compare(a->definition->tag, b->definition->tag, &order) || order) return false;
        }
    }

    RecordField *x = a->fields, *y = b->fields;
    for (; x && y; x = x->next, y = y->next) {
        if (strcmp(x->component->name->symbol->name, y->component->name->symbol->name) ||
            (!x->component->is_constant && x->is_unsigned != y->is_unsigned) ||
            x->component->is_constant != y->component->is_constant || !!x->array != !!y->array) return false;
        if (x->component->type.kind != y->component->type.kind) return false;
        if ((mode == RECORD_FRAME || mode == RECORD_POSSIBLE || mode == RECORD_ASSIGNABLE) && x->native && y->native) {
            if (!cgen_module_frame_equal(x->native, y->native)) return false;
        } else if (x->native != y->native) return false;
        if (mode == RECORD_STORAGE && x->component->is_constant) continue;
        bool inferred_simple = x->component->is_constant && cgen_ctype(x->component->type) &&
            !x->component->declaration->as.declaration.type && !y->component->declaration->as.declaration.type;
        if (inferred_simple && mode != RECORD_STORAGE && x->component->type.kind == TYPE_ENUM &&
            x->component->type.identity != y->component->type.identity) return false;
        if (mode != RECORD_STORAGE && x->component->is_constant &&
            !!x->component->declaration->as.declaration.type != !!y->component->declaration->as.declaration.type) return false;
        if (x->component->type.kind == TYPE_RECORD ? !record_fields_walk(g,
                cgen_record_layout(g, x->component->type, x->component->name),
                cgen_record_layout(g, y->component->type, y->component->name), mode, memo) :
            x->array ? !record_arrays_match(g, x->array, y->array, mode, memo) :
            (!x->native && (!inferred_simple || x->component->type.kind == TYPE_SET)) && !record_leaf_types_match(g, x->component->type, y->component->type, mode)) return false;
        if (mode == RECORD_STORAGE) continue;
        if (!record_initializers_equal(g, x, y, mode == RECORD_POSSIBLE || mode == RECORD_ASSIGNABLE || mode == RECORD_FRAME)) return false;
        if (x->runtime_constant || y->runtime_constant) {
            if (mode == RECORD_EXACT) return false;
            continue;
        }
        if (x->component->is_constant && (x->array ? strcmp(x->initial_data, y->initial_data) != 0 :
            !constant_equal(x->constant, y->constant))) return false;
    }
    return !x && !y;
}

static bool record_fields_walk(Generator *g, RecordLayout *a, RecordLayout *b,
                               RecordEquality mode, RecordMatch **memo)
{
    if (!a || !b) return false;
    if (a == b) return true;
    if (mode == RECORD_STORAGE &&
        (a->canonical ? a->canonical : a) == (b->canonical ? b->canonical : b)) return true;
    for (RecordMatch *p = *memo; p; p = p->next)
        if (p->a == a && p->b == b) return p->equal;
    RecordMatch *entry = calloc(1, sizeof(*entry));
    if (!entry) { cgen_error(g, a->definition->syntax, "out of memory while comparing record definitions"); return false; }
    *entry = (RecordMatch){.a = a, .b = b, .next = *memo}; *memo = entry;
    entry->equal = record_fields_body(g, a, b, mode, memo);
    return entry->equal;
}

bool cgen_record_fields_match(Generator *g, RecordLayout *a, RecordLayout *b, RecordEquality mode)
{
    RecordMatch *memo = NULL;
    bool equal = record_fields_walk(g, a, b, mode, &memo);
    while (memo) { RecordMatch *next = memo->next; free(memo); memo = next; }
    return equal;
}

/* A direct record-constant alias keeps the immutable input binding that
 * already owns its value. Descriptor copies share that binding. */
static AstNode *record_constant_binding_source(Generator *g, AstNode *name)
{
    AstNode *source = name;
    NodeChain source_chain = {0};
    while (node_chain_visit(&source_chain, source) && source->kind == AST_NAME && source->symbol) {
        Symbol *symbol = source->symbol;
        AstNode *declaration = symbol->declaration;
        if (symbol->kind != SYMBOL_CONSTANT ||
            (symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT) ||
            !declaration || declaration->kind != AST_CONST_DECL ||
            !declaration->as.declaration.value || declaration->as.declaration.value->kind != AST_NAME) break;
        source = declaration->as.declaration.value;
    }
    return source != name && cgen_contains_tracked_pointers(g, source) ? source : NULL;
}

void cgen_record_dependency(Generator *g, RecordLayout *record, AstNode *name)
{
    /* A local constant is part of this descriptor, not an outer capture.
     * Retain its defining inputs; construction reads the saved component. */
    for (RecordField *field = record->fields; name->kind == AST_NAME && field; field = field->next)
        if (field->component->is_constant && field->component->name->symbol == name->symbol) {
            record->inline_defaults = true;
            RecordField source = *field;
            source.initializer = field->component->declaration->as.declaration.value;
            record_expression_dependencies(g, record, &source);
            return;
        }
    /* The record's own owned inputs already occupy fixed argument slots.
     * Duplicating them as initializer imports changes those slots when an
     * unknown input becomes manifest at New. */
    ExpressionType input_type = cgen_prototype_value_type(g, name);
    if (cgen_structured_type_value(input_type) || cgen_tracked_pointer(g, input_type))
        for (Symbol *input = cgen_record_argument(record, NULL); input; input = cgen_record_argument(record, input))
            if (input == name->symbol) return;
    for (RecordDependency *d = record->dependencies; d; d = d->next)
        if (cgen_storage_symbol(d->name->symbol) == cgen_storage_symbol(name->symbol)) return;
    RecordDependency *d = calloc(1, sizeof(*d));
    if (!d) { cgen_error(g, name, "out of memory while preparing record initializer dependencies"); return; }
    ExpressionType type = semantic_expression_type(g->context, name);
    *d = (RecordDependency){.name = name, .type = type, .id = ++g->serial,
        .is_unsigned = cgen_expression_unsigned(g, name), .next = record->dependencies};
    Variable *scalar = cgen_variable(g, name->symbol);
    AggregateStorage *aggregate = cgen_aggregate_storage(g, name->symbol);
    d->module = cgen_module_instance(g, name->symbol);
    d->binding_source = record_constant_binding_source(g, name);
    d->shared = d->binding_source || (scalar && scalar->shared) || (aggregate && aggregate->shared_binding) ||
        (d->module && d->module->shared_binding);
    record->dependencies = d;
    if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
        d->array = calloc(1, sizeof(*d->array));
        if (!d->array) { cgen_error(g, name, "out of memory while preparing an aggregate initializer dependency"); return; }
        d->array->next_allocated = g->layouts; g->layouts = d->array;
        if (type.kind == TYPE_RECORD) {
            ArrayLayout *allocated = d->array->next_allocated;
            *d->array = cgen_record_storage_layout(g, type, name);
            d->array->next_allocated = allocated;
        } else (void)cgen_array_layout(g, type, name, d->array);
    }
}

static void record_call(Generator *g, RecordLayout *record, AstNode *name)
{
    if (scalar_standard_symbol(name->symbol)) { record->inline_defaults = true; return; }
    for (RecordCall *c = record->calls; c; c = c->next) if (c->name->symbol == name->symbol) return;
    RecordCall *c = malloc(sizeof(*c));
    if (!c) { cgen_error(g, name, "out of memory while preparing record initializer calls"); return; }
    *c = (RecordCall){.name = name, .next = record->calls}; record->calls = c;
}

static ExpressionType record_leaf_type(Generator *g, ExpressionType type)
{
    NodeChain type_chain = {0};
    while (type.kind == TYPE_ARRAY && node_chain_visit(&type_chain, type.identity))
        type = semantic_expression_type(g->context, type.identity->as.type_form.element);
    return type;
}

static void record_type_dependencies(Generator *g, RecordLayout *target, ExpressionType type)
{
    NodeStack records = {0};
    cgen_push_node(g, &records, type.identity);
    for (size_t i = 0; i < records.count && !g->failed; i++) {
        RecordLayout *record = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = records.items[i]}, target->definition->syntax);
        if (!record) break;
        for (RecordField *field = record->fields; field; field = field->next) {
            if (field->runtime_constant) cgen_record_dependency(g, target, field->component->name);
            ExpressionType child = field->array ? cgen_array_element_type(g, field->array) : field->component->type;
            if (child.kind != TYPE_RECORD) continue;
            size_t j = 0;
            while (j < records.count && records.items[j] != child.identity) j++;
            if (j == records.count) cgen_push_node(g, &records, child.identity);
        }
    }
    ast_nodes_dispose(&records);
}

static bool initializer_returned_value(AstNode *value)
{
    while (value) {
        if (value->kind == AST_SELECT) value = value->as.select.base;
        else if (value->kind == AST_APPLY) {
            value = value->as.apply.callee;
            if (value->symbol && value->symbol->kind == SYMBOL_FUNCTION) return true;
        } else return value->symbol && value->symbol->kind == SYMBOL_FUNCTION;
    }
    return false;
}

static void record_compatibility_dependencies(Generator *g, RecordLayout *target, ExpressionType a, ExpressionType b,
                                               bool required_environment, bool provided_environment)
{
    a = record_leaf_type(g, a); b = record_leaf_type(g, b);
    if (a.kind != TYPE_RECORD || b.kind != TYPE_RECORD || cgen_aggregate_equal(g, a, b)) return;
    if (!cgen_record_fields_match(g, cgen_record_layout(g, a, target->definition->syntax),
        cgen_record_layout(g, b, target->definition->syntax), RECORD_POSSIBLE)) return;
    if (required_environment) record_type_dependencies(g, target, a);
    if (provided_environment) record_type_dependencies(g, target, b);
}

static void record_expression_dependencies(Generator *g, RecordLayout *record, RecordField *field)
{
    AstNode *value = field->initializer;
    /* A returned value carries its own type environment. Its constants are
     * created by the call, so they cannot be frozen at this type definition. */
    record_compatibility_dependencies(g, record, field->component->type,
        semantic_expression_type(g->context, value), true, !initializer_returned_value(value));
    NodeStack stack = {0};
    cgen_push_node(g, &stack, value);
    while (stack.count && !g->failed) {
        AstNode *n = stack.items[--stack.count];
        cgen_push_node(g, &stack, n->next);
        AstNode *receiver = initializer_metadata_receiver(g, n);
        if (receiver) { cgen_push_node(g, &stack, receiver); continue; }

        if (n->kind == AST_BINARY && (n->as.binary.op == AST_EQUAL || n->as.binary.op == AST_NOT_EQUAL))
            record_compatibility_dependencies(g, record, semantic_expression_type(g->context, n->as.binary.left),
                semantic_expression_type(g->context, n->as.binary.right),
                !initializer_returned_value(n->as.binary.left), !initializer_returned_value(n->as.binary.right));
        if (cgen_ctype(semantic_expression_type(g->context, n)) && n->constant_state == 2 &&
            n->constant.kind != CONSTANT_UNKNOWN && n->constant.kind != CONSTANT_ERROR &&
            constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        if ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol && n->symbol->kind == SYMBOL_FUNCTION) {
            record_call(g, record, n);
            cgen_push_node(g, &stack, cgen_record_call_receiver(g, n));
        } else if (initializer_dependency(g, n)) cgen_record_dependency(g, record, n);
        else cgen_push_children(g, &stack, n);
    }
    ast_nodes_dispose(&stack);
}

static bool record_basic_equal(Generator *g, AstNode *left, AstNode *right)
{
    RecordSyntaxEquality result = record_model_basic_equal(g->context, left, right);
    if (result == RECORD_SYNTAX_NO_MEMORY)
        cgen_error(g, left, "out of memory while comparing record types");
    return result == RECORD_SYNTAX_EQUAL;
}

static void emit_record_layout(Generator *g, RecordLayout *r)
{
    fprintf(g->globals, "typedef struct %s {\n", r->native_name);
    for (RecordField *field = r->fields; field; field = field->next) {
        if (field->component->is_constant) continue;
        fprintf(g->globals, "%s euc_f_%zu", cgen_native_ctype(g, field->array ? cgen_array_element_type(g, field->array) : field->component->type,
                field->is_unsigned), field->slot);
        if (field->component->type.kind == TYPE_ARRAY) fprintf(g->globals, "[%zu]", field->array->count ? field->array->count : 1);
        fputs(";\n", g->globals);
    }
    if (!r->storage) fputs("unsigned char euc_empty;\n", g->globals);
    fprintf(g->globals, "} %s;\n", r->native_name);
}

static void machine_field_layout(Generator *g, RecordLayout *record, RecordField *field)
{
    AstNode *declaration = field->component->declaration;
    AstNode *address = declaration->as.declaration.address;
    if (!address) { cgen_error(g, declaration, "machine record variable fields require an at specification"); return; }
    ConstantValue at = constant_evaluate(address->as.address.value, &g->context->diagnostics);
    bool invalid_position = constant_classify(address->as.address.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
        at.kind != CONSTANT_INTEGER || at.negative;
    if (invalid_position || at.magnitude > (uint64_t)PTRDIFF_MAX) {
        cgen_error_report(g, address, invalid_position ?
            semantic_constant_report_section(g->context, address->as.address.value, at, REPORT_MACHINE_RECORD_TYPES) : REPORT_NONE,
            "machine record field position requires a nonnegative manifest Integer"); return;
    }
    field->machine_at = (size_t)at.magnitude;
    ExpressionType type = field->component->type;
    ArrayLayout *array = field->array;
    ExpressionType element = array ? cgen_array_element_type(g, array) : type;
    RecordLayout *nested = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, field->component->name) : NULL;
    if (nested && !nested->machine) {
        cgen_error(g, field->component->name, "ordinary record fields have no standard machine representation"); return;
    }
    size_t size = nested ? nested->size : cgen_type_native_size(g, element);
    if (array) {
        if (nested) {
            size_t padding = (nested->alignment - size % nested->alignment) % nested->alignment;
            if (padding > (size_t)PTRDIFF_MAX - size) { cgen_error(g, address, "machine record array stride exceeds the native domain"); return; }
            size += padding;
        }
        if (array->count && size > (size_t)PTRDIFF_MAX / array->count) {
            cgen_error(g, address, "machine record field size exceeds the native domain"); return;
        }
        size *= array->count;
    }
    SetLayout *set = type.kind == TYPE_SET ? cgen_set_layout(g, type) : NULL;
    size_t minimum = set ? set->domain.bits : size <= (size_t)PTRDIFF_MAX / 8 ? size * 8 : SIZE_MAX;
    if (!array && (type.kind == TYPE_INTEGER || type.kind == TYPE_ENUM ||
        type.kind == TYPE_BOOLEAN || type.kind == TYPE_CHAR)) {
        ConstantValue lower = type.range ? constant_evaluate(type.range->as.range.lower, &g->context->diagnostics) : (ConstantValue){0};
        ConstantValue upper = type.range ? constant_evaluate(type.range->as.range.upper, &g->context->diagnostics) :
            (ConstantValue){.magnitude = type.kind == TYPE_BOOLEAN ? 1 : type.kind == TYPE_CHAR ? 0x10ffff : 0};
        if (type.kind == TYPE_ENUM) {
            for (AstNode *name = type.identity->as.enumeration.values; name; name = name->next)
                upper = constant_evaluate(name, &g->context->diagnostics);
        }
        minimum = machine_scalar_bits(lower.magnitude, lower.negative, upper.negative ? 0 : upper.magnitude);
    }
    if (nested && (!array || array->dynamic || array->count) && nested->alignment > record->alignment)
        record->alignment = nested->alignment;
    size_t width = size <= (size_t)PTRDIFF_MAX / 8 ? size * 8 : SIZE_MAX;
    MachineSpanResult result;
    field->machine_bits = address->as.address.bits ? address->as.address.bits->as.single.value : NULL;
    if (field->machine_bits) {
        ExpressionType bits = semantic_expression_type(g->context, field->machine_bits);
        if (bits.kind != TYPE_INTEGER || !bits.range) {
            cgen_error_report(g, field->machine_bits, bits.kind == TYPE_INTEGER ? REPORT_NONE :
                semantic_constant_report_section(g->context, field->machine_bits,
                    (ConstantValue){.kind = CONSTANT_UNKNOWN}, REPORT_MACHINE_RECORD_TYPES),
                "machine record bits specification requires an Integer subrange"); return;
        }
        field->machine_bits = bits.range;
        ConstantValue low = constant_evaluate(bits.range->as.range.lower, &g->context->diagnostics);
        ConstantValue high = constant_evaluate(bits.range->as.range.upper, &g->context->diagnostics);
        if (low.kind == CONSTANT_UNKNOWN || high.kind == CONSTANT_UNKNOWN) {
            for (const RecordComponent *next = field->component->next; next; next = next->next)
                if (!next->is_constant) {
                    bool lower_unknown = low.kind == CONSTANT_UNKNOWN;
                    cgen_error_report(g, field->machine_bits,
                        semantic_constant_report_section(g->context,
                            lower_unknown ? bits.range->as.range.lower : bits.range->as.range.upper,
                            lower_unknown ? low : high, REPORT_MACHINE_RECORD_TYPES),
                        "only the last machine record variable field may have nonmanifest bit bounds"); return;
                }
            return;
        }
        if (low.kind != CONSTANT_INTEGER || high.kind != CONSTANT_INTEGER) {
            bool invalid_lower = low.kind != CONSTANT_INTEGER;
            cgen_error_report(g, field->machine_bits,
                semantic_constant_report_section(g->context,
                    invalid_lower ? bits.range->as.range.lower : bits.range->as.range.upper,
                    invalid_lower ? low : high, REPORT_MACHINE_RECORD_TYPES),
                "machine record first bit must be nonnegative and bit positions must fit the native domain"); return;
        }
        result = machine_span_bounds(field->machine_at, low.magnitude, low.negative,
            high.magnitude, high.negative, minimum, &field->machine_span);
        if (result == MACHINE_SPAN_BOUNDS) {
            cgen_error_report(g, field->machine_bits, low.negative ? REPORT_MACHINE_RECORD_TYPES : REPORT_NONE,
                "machine record first bit must be nonnegative and bit positions must fit the native domain"); return;
        }
        if (result == MACHINE_SPAN_SMALL) width = field->machine_span.width;
    } else result = machine_span(field->machine_at, 0, width, minimum, &field->machine_span);
    if (result != MACHINE_SPAN_OK) {
        if (result == MACHINE_SPAN_SMALL) {
            diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, address->span, REPORT_MACHINE_RECORD_TYPES,
                "machine record field is too small for its type (requires %zu bits, found %zu)", minimum, width);
            g->failed = true;
        } else cgen_error(g, address, "machine record field position exceeds the native domain");
        return;
    }
    if (nested && nested->alignment > 1 && (!array || array->dynamic || array->count) &&
        (field->machine_span.bit || field->machine_span.offset % nested->alignment)) {
        cgen_error_report(g, address, REPORT_TYPES, "machine record field violates its required alignment"); return;
    }
    for (RecordField *previous = record->fields; previous && previous != field; previous = previous->next)
        if (!previous->component->is_constant && machine_spans_overlap(field->machine_span, previous->machine_span)) {
            cgen_error_report(g, address, REPORT_MACHINE_RECORD_TYPES, "machine record fields overlap");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, previous->component->name->span,
                "overlapping field '%s' is declared here", previous->component->name->symbol->name);
            return;
        }
    if (field->machine_span.size > record->size) record->size = field->machine_span.size;
}

/* A nested prototype may forward its tag through several frozen aliases. */
static bool record_bound_tag(Generator *g, AstNode *tag)
{
    NodeChain tag_chain = {0};
    while (node_chain_visit(&tag_chain, tag)) {
        if (tag->symbol && cgen_call_binding(g, tag->symbol)) return true;
        AstNode *decl = tag->symbol ? tag->symbol->declaration : NULL;
        if (!decl || decl->kind != AST_CONST_DECL) break;
        tag = decl->as.declaration.value;
    }
    return false;
}

RecordLayout *cgen_record_layout(Generator *g, ExpressionType type, AstNode *site)
{
    for (RecordLayout *r = g->records; r; r = r->next)
        if (r->definition->syntax == type.identity) {
            if (r->building) {
                if (!g->failed) {
                    cgen_error(g, site, "recursive record type has no finite native storage layout");
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, r->definition->syntax->span,
                        "record layout dependency returns here");
                }
                return NULL;
            }
            return r;
        }
    AstNode *shape = type.identity;
    if (!shape || shape->kind != AST_RECORD_TYPE) { cgen_error(g, site, "C generation requires a plain record type"); return NULL; }
    for (Scope *scope = shape->scope; scope; scope = scope->parent)
        if (!shape->type_template && scope->kind == SCOPE_PROTOTYPE && scope->owner && scope->owner->as.declaration.parameters &&
            scope->owner->as.declaration.type == shape) {
            cgen_error(g, site, "C generation does not yet support record prototypes"); return NULL;
        }
    bool machine = (shape->flags & AST_FLAG_MACHINE) != 0;
    if (machine) {
        Scope *scope = shape->scope;
        while (scope && scope->kind != SCOPE_MODULE) scope = scope->parent;
        if (!scope || !(scope->owner->flags & AST_FLAG_MACHINE)) {
            cgen_error_report(g, shape, REPORT_MACHINE_DEPENDENCY,
                "machine-dependent record requires a machine-dependent enclosing module"); return NULL;
        }
        AstNode *origin = shape->type_template ? shape->type_template : shape;
        Scope *parent = origin->scope ? origin->scope->parent : NULL;
        if (parent && parent->kind == SCOPE_PROTOTYPE && parent->owner &&
            parent->owner->as.declaration.type == origin) {
            cgen_error_report(g, shape, REPORT_MACHINE_RECORD_TYPES,
                "machine-dependent record must not define a prototype"); return NULL;
        }
    }
    if (!machine && shape->as.type_form.alignment) { cgen_error(g, site, "C generation does not yet support explicitly aligned records"); return NULL; }
    RecordLayout *r = calloc(1, sizeof(*r));
    if (!r) { cgen_error(g, site, "out of memory while preparing a record layout"); return NULL; }
    RecordTemplate *definition = record_model_get(g->context, &g->record_templates, shape);
    if (!definition) {
        free(r);
        if (g->context->diagnostics.errors) g->failed = true;
        else cgen_error(g, site, "out of memory while preparing a record definition");
        return NULL;
    }
    /* An allocated alias can bind a runtime tag through another prototype.
     * Its frozen call input supplies the same dynamic descriptor contract. */
    if (definition->variant && !definition->active_variant && !definition->any &&
        record_bound_tag(g, definition->variant->as.variant.tag))
        definition->parameter = true;
    if (definition->variant && !definition->active_variant && !definition->any && !definition->parameter) {
        free(r);
        cgen_error(g, definition->variant, "C generation does not yet support records with unfixed variant tags");
        return NULL;
    }
    *r = (RecordLayout){.definition = definition, .id = ++g->serial, .alignment = 1,
        .packed = (shape->flags & AST_FLAG_PACKED) != 0, .building = true,
        .machine = machine, .dynamic = machine || definition->any || (definition->parameter && !definition->active_variant), .next = g->records};
    g->records = r;
    if (machine && shape->as.type_form.alignment) {
        AstNode *alignment = shape->as.type_form.alignment;
        ConstantValue value = constant_evaluate(alignment, &g->context->diagnostics);
        bool invalid_alignment = value.kind != CONSTANT_INTEGER || value.negative || !value.magnitude ||
            (value.magnitude & (value.magnitude - 1));
        if (invalid_alignment || value.magnitude > (uint64_t)PTRDIFF_MAX) {
            cgen_error_report(g, alignment, invalid_alignment ?
                semantic_constant_report_section(g->context, alignment, value, REPORT_MACHINE_RECORD_TYPES) : REPORT_NONE,
                "machine record alignment requires a positive manifest power of two"); return NULL;
        }
        r->alignment = (size_t)value.magnitude;
    }
    if (definition->variant) {
        AstNode *origin = shape->type_template ? shape->type_template : shape;
        VariantFamily *family = g->variant_families;
        while (family && family->origin != origin && !record_basic_equal(g, shape, family->shape)) family = family->next;
        if (!family) {
            family = calloc(1, sizeof(*family));
            if (!family) { cgen_error(g, site, "out of memory while preparing a variant family"); return NULL; }
            *family = (VariantFamily){.origin = origin, .shape = shape, .id = ++g->serial, .next = g->variant_families};
            g->variant_families = family;
        }
        r->variant_family = family->id;
    }
    RecordField **tail = &r->fields;
    size_t component_index = 0;
    for (const RecordComponent *component = definition->components; component && !g->failed; component = component->next) {
        AstNode *d = component->declaration, *name = component->name;
        bool is_constant = component->is_constant;
        if (!name || (!machine && d->as.declaration.address)) {
            cgen_error_report(g, d, name ? REPORT_CONSTANTS_VARIABLES : REPORT_NONE,
                "C generation currently requires plain record components without fixed addresses"); break;
        }
        ExpressionType field_type = component->type;
        AstNode *field_shape = semantic_component_shape(g->context, name);
        if (field_shape && field_shape->kind == AST_MODULE_TYPE && !cgen_module_namespace(g, field_shape))
            cgen_collect_module_type(g, field_shape, NULL);
        ModuleNamespace *native = field_shape && field_shape->kind == AST_MODULE_TYPE ?
            cgen_module_namespace(g, field_shape) : NULL;
        ArrayLayout *array = NULL;
        if (field_type.kind == TYPE_ARRAY) {
            ExpressionType leaf = field_type;
            NodeChain leaf_chain = {0};
            while (leaf.kind == TYPE_ARRAY && node_chain_visit(&leaf_chain, leaf.identity))
                leaf = semantic_expression_type(g->context, leaf.identity->as.type_form.element);
            AstNode *leaf_shape = field_shape;
            NodeChain leaf_shape_chain = {0};
            while (node_chain_visit(&leaf_shape_chain, leaf_shape) && leaf_shape->kind == AST_ARRAY_TYPE)
                leaf_shape = semantic_component_shape(g->context, leaf_shape->as.type_form.element);
            if (leaf_shape && leaf_shape->kind == AST_MODULE_TYPE) {
                if (!cgen_module_namespace(g, leaf_shape)) cgen_collect_module_type(g, leaf_shape, NULL);
                native = cgen_module_namespace(g, leaf_shape);
            }
            if (!native && !cgen_ctype(leaf) && leaf.kind != TYPE_RECORD) {
                cgen_error(g, name, "C generation currently requires scalar or plain record leaves in record array fields"); break;
            }
            array = calloc(1, sizeof(*array));
            if (!array) { cgen_error(g, name, "out of memory while preparing a record array field"); break; }
            array->next_allocated = g->layouts;
            g->layouts = array;
            if (!cgen_array_layout(g, field_type, name, array)) break;
            if (array->dynamic && !is_constant) r->dynamic = true;
        } else if (field_type.kind == TYPE_RECORD) {
            if (!cgen_record_layout(g, field_type, name)) break;
            array = calloc(1, sizeof(*array));
            if (!array) { cgen_error(g, name, "out of memory while preparing a nested record field"); break; }
            *array = cgen_record_storage_layout(g, field_type, name);
            array->next_allocated = g->layouts;
            g->layouts = array;
        } else if (!native && !cgen_ctype(field_type)) {
            cgen_error(g, name, "C generation currently requires scalar constants or plain scalar, array or record fields"); break;
        }
        if (native) {
            native->record_component = true;
            if (machine) {
                cgen_error(g, name, "module record components have no standard machine representation"); break;
            }
            r->dynamic = r->defaults = r->inline_defaults = r->native_components = true;
        }
        ConstantValue fixed = {0};
        bool runtime_constant = false;
        if (is_constant) {
            fixed = constant_evaluate(name, &g->context->diagnostics);
            runtime_constant = cgen_runtime_record_constant(g, name) && (native || array || fixed.kind == CONSTANT_UNKNOWN);
            if (!runtime_constant && (constant_classify(name, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
                (!array && fixed.kind == CONSTANT_UNKNOWN) || fixed.kind == CONSTANT_ERROR)) {
                cgen_error(g, name, "C generation does not yet support runtime-defined record constants"); break;
            }
        }
        bool is_unsigned = native ? false : array ? array->is_unsigned : runtime_constant ?
            (cgen_inferred_constant_representation(g, d) ? cgen_expression_unsigned(g, d->as.declaration.value) :
             cgen_storage_unsigned(g, field_type, name)) : is_constant ? cgen_unsigned_constant(fixed) : cgen_storage_unsigned(g, field_type, name);
        if (field_type.range) {
            ConstantValue lower = constant_evaluate(field_type.range->as.range.lower, &g->context->diagnostics);
            ConstantValue upper = constant_evaluate(field_type.range->as.range.upper, &g->context->diagnostics);
            int order;
            if (!constant_compare(lower, upper, &order)) {
                cgen_error_report(g, name, component_bounds_report_section(g, field_type.range, lower, upper, REPORT_RECORD_TYPES),
                    "record field subrange bounds must be manifest"); break;
            }
        }
        size_t flags = is_constant || native ? 0 : array ? cgen_element_flags(g, cgen_array_element_type(g, array)) : 1;
        if (array && flags && array->count > (size_t)PTRDIFF_MAX / flags) {
            cgen_error(g, name, "record initialization table is too large"); break;
        }
        if (array) flags *= array->count;
        RecordField *field = calloc(1, sizeof(*field));
        if (!field) { cgen_error(g, name, "out of memory while preparing a record field"); break; }
        *field = (RecordField){.component = component, .native = native, .component_index = component_index++,
            .is_unsigned = is_unsigned, .constant = fixed, .index = r->flags,
            .runtime_constant = runtime_constant,
            .slot = r->storage, .flags = flags, .array = array,
            .initializer = is_constant ? NULL : d->as.declaration.value};
        if (field->initializer && native) field->runtime_initializer = true;
        else if (field->initializer && !record_initializer(g, field)) { free(field); break; }
        if (is_constant && array && !runtime_constant) {
            RecordField aggregate = *field;
            aggregate.initializer = d->as.declaration.value;
            if (!record_aggregate_initializer(g, &aggregate)) { free(field); break; }
            field->initial_data = aggregate.initial_data;
        }
        if (runtime_constant) r->runtime_constants = true;
        if (!is_constant) {
            if (field->flags > (size_t)PTRDIFF_MAX - r->flags) {
                free(field->initial_data); free(field); cgen_error(g, name, "record initialization table is too large"); break;
            }
            r->flags += field->flags;
            r->storage++;
        }
        *tail = field;
        tail = &field->next;
        if (field->initializer && (field->flags || field->runtime_initializer)) r->defaults = true;
        if (field->runtime_initializer) r->runtime_defaults = true;
        if (field->runtime_initializer) record_expression_dependencies(g, r, field);
        if (is_constant) continue;
        ExpressionType element = array ? cgen_array_element_type(g, array) : field_type;
        RecordLayout *nested = element.kind == TYPE_RECORD ? cgen_record_layout(g, element, name) : NULL;
        if (nested && nested->dynamic) r->dynamic = true;
        if (nested && nested->native_components) r->native_components = true;
        if (nested && nested->runtime_constants) r->runtime_constants = true;
        if (nested && nested->defaults && (array->dynamic || array->count)) r->defaults = true;
        if (nested && nested->runtime_defaults && (array->dynamic || array->count)) r->runtime_defaults = true;
        if (nested && (array->dynamic || array->count))
            for (RecordDependency *d = nested->dependencies; d; d = d->next) cgen_record_dependency(g, r, d->name);
        if (nested && (array->dynamic || array->count))
            for (RecordCall *c = nested->calls; c; c = c->next) record_call(g, r, c->name);
        if (machine) { machine_field_layout(g, r, field); continue; }
        size_t size = native ? 0 : nested ? nested->size : cgen_type_native_size(g, element);
        size_t align = cgen_type_native_alignment(g, element);
        NativeStorage field_storage = {size, align}, storage = {r->size, r->alignment};
        if ((array && !native_storage_repeat(&field_storage, array->count ? array->count : 1)) ||
            !native_storage_append(&storage, field_storage)) {
            cgen_error(g, name, "record is too large for native storage"); break;
        }
        r->size = storage.size;
        r->alignment = storage.alignment;
    }
    if ((definition->any || (definition->parameter && !definition->active_variant)) && !g->failed) {
        if (!record_model_alternatives(g->context, definition)) {
            cgen_error(g, site, "cannot determine the concrete alternatives of this record");
            return NULL;
        }
        for (RecordAlternative *a = definition->alternatives; a && !g->failed; a = a->next) {
            RecordLayout *arm = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = a->shape}, site);
            if (!arm) break;
            if (arm->defaults) r->defaults = true;
            if (arm->runtime_defaults) r->runtime_defaults = true;
            if (arm->runtime_constants) r->runtime_constants = true;
            if (arm->native_components) r->native_components = true;
        }
        if (definition->variant->as.variant.default_value) r->defaults = true;
    }
    if (g->failed) return NULL;
    if (!machine) {
        NativeStorage storage = {r->size, r->alignment};
        if (!native_storage_finish_record(&storage, !r->storage)) {
            cgen_error(g, site, "record is too large for native storage"); return NULL;
        }
        r->size = storage.size;
    }
    r->building = false;
    if (r->dynamic) {
        strcpy(r->native_name, "unsigned char");
        cgen_record_constant_storage(g, r);
        cgen_ensure_record_helpers(g, r);
        return r;
    }
    for (RecordLayout *other = g->records; other; other = other->next)
        if (other != r && !other->building && !other->canonical && cgen_record_fields_match(g, r, other, RECORD_STORAGE)) {
            r->canonical = other;
            memcpy(r->native_name, other->native_name, sizeof r->native_name);
            cgen_ensure_record_helpers(g, r);
            return r;
        }
    snprintf(r->native_name, sizeof r->native_name, "EucRecord_%zu", r->id);
    emit_record_layout(g, r);
    cgen_ensure_record_helpers(g, r);
    return r;
}

void cgen_ensure_record_helpers(Generator *g, RecordLayout *record)
{
    if (!g->routines_ready || record->helpers_emitted || g->failed) return;
    record->helpers_emitted = true;
    record->inline_defaults |= record->native_components || record->calls != NULL || cgen_contains_tracked_pointers(g, record->definition->syntax);
    if (record->canonical) cgen_ensure_record_helpers(g, record->canonical);
    for (RecordField *f = record->fields; f && !g->failed; f = f->next)
        if (f->array && cgen_array_element_type(g, f->array).kind == TYPE_RECORD) {
            RecordLayout *child = cgen_record_layout(g, cgen_array_element_type(g, f->array), f->component->name);
            if (!child) break;
            cgen_ensure_record_helpers(g, child);
            record->inline_defaults |= child->inline_defaults;
            if (!f->component->is_constant && (f->array->dynamic || f->array->count))
                for (RecordDependency *d = child->dependencies; d; d = d->next) cgen_record_dependency(g, record, d->name);
        }
    for (RecordCall *c = record->calls; c && !g->failed; c = c->next) {
        Routine *called = cgen_routine(g, c->name->symbol);
        if (!called) { cgen_error(g, c->name, "C generation cannot locate a record initializer function"); break; }
        if (cgen_record_call_receiver(g, c->name)) continue;
        for (Capture *capture = called->captures; capture && !g->failed; capture = capture->next) {
            if (record->inline_defaults && capture->place.type.semantic.kind == TYPE_COLLECTION && !capture->writable)
                continue; /* Collection controls are borrowed type identities. */
            if (capture->place.kind == VALUE_NATIVE && capture->place.storage.scalar->definition_identity) {
                DefinitionKey *key = g->definition_keys;
                while (key && &key->capture != capture->symbol) key = key->next;
                if (key) { cgen_record_dependency(g, record, &key->name); continue; }
            }
            AstNode *declaration = capture->symbol->declaration;
            AstNode *name = declaration ? declaration->as.declaration.names : NULL;
            while (name && name->symbol != capture->symbol) name = name->next;
            if (!name || capture->writable ||
                (!initializer_scalar_dependency(g, name) && !initializer_dependency(g, name))) {
                cgen_error(g, c->name, "record initializer functions require immutable captured values");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, capture->symbol->span,
                    "captured value '%s' is declared here", capture->symbol->name);
                break;
            }
            cgen_record_dependency(g, record, name);
        }
    }
    for (RecordDependency *d = record->dependencies; d; d = d->next) {
        if (!d->array) continue;
        if (cgen_array_module_namespace(g, cgen_array_element_type(g, d->array)))
            record->inline_defaults = true;
        if (cgen_array_element_type(g, d->array).kind == TYPE_RECORD) {
            RecordLayout *dependency = cgen_record_layout(g, cgen_array_element_type(g, d->array), d->name);
            if (!dependency) break;
            cgen_ensure_record_helpers(g, dependency);
            record->inline_defaults |= dependency->native_components;
        }
        AggregateStorage *source = cgen_aggregate_storage(g, d->name->symbol);
        if (!source) continue;
        if (!d->types) d->types = cgen_copy_type_values(g, source->types);
        d->capture_type |= source->record_type != 0;
    }
    if (!g->failed && !record->dynamic) cgen_emit_record_helpers(g, record);
}

size_t cgen_element_flags(Generator *g, ExpressionType type)
{
    if (cgen_array_module_namespace(g, type)) return 0;
    if (type.kind != TYPE_RECORD) return 1;
    RecordLayout *record = cgen_record_layout(g, type, g->context->program);
    return record ? record->flags : 0;
}

bool cgen_aggregate_equal(Generator *g, ExpressionType a, ExpressionType b)
{
    if (cgen_array_module_namespace(g, a) || cgen_array_module_namespace(g, b))
        return cgen_array_module_namespace(g, a) == cgen_array_module_namespace(g, b);
    if (a.kind == TYPE_RECORD && b.kind == TYPE_RECORD) {
        RecordLayout *left = cgen_record_layout(g, a, g->context->program);
        RecordLayout *right = cgen_record_layout(g, b, g->context->program);
        if (!left || !right) return false;
        return cgen_record_fields_match(g, left, right, RECORD_EXACT);
    }
    return cgen_value_native_type_equality(g, (ValueTypeInstance){.semantic = a},
        (ValueTypeInstance){.semantic = b}) == SCALAR_TYPES_EQUAL;
}

ArrayLayout cgen_record_storage_layout(Generator *g, ExpressionType type, AstNode *site)
{
    RecordLayout *record = cgen_record_layout(g, type, site);
    ArrayLayout layout = {.element = type, .count = 1, .length = 1, .packed = record && record->packed};
    cgen_stored_layout_source(g, site, &layout);
    return layout;
}

LiteralSequence cgen_literal_sequence(AstNode *value, unsigned grouping)
{
    bool list = value->kind == AST_STRUCTURED_CONSTANT;
    return (LiteralSequence){list ? value->as.list.items : value, list ? 0 : grouping + 1, list};
}

AstNode *cgen_literal_next(const LiteralSequence *sequence, AstNode *item)
{
    return sequence->list ? item->next : NULL;
}

size_t cgen_literal_count(const LiteralSequence *sequence)
{
    size_t count = 0;
    for (AstNode *item = sequence->items; item; item = cgen_literal_next(sequence, item)) count++;
    return count;
}

AstNode *cgen_record_literal_initializer(Generator *g, RecordLayout *record, AstNode *value, unsigned *grouping)
{
    ExpressionType type = semantic_expression_type(g->context, value);
    if (type.kind == TYPE_RECORD && constant_classify(value, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
        cgen_aggregate_equal(g, (ExpressionType){.kind = TYPE_RECORD, .identity = record->definition->syntax}, type)) {
        ConstantValue constant = constant_evaluate(value, &g->context->diagnostics);
        if (constant.array_value) {
            *grouping = constant.array_grouping;
            return constant.array_value;
        }
    }
    return value;
}

DiagnosticReportSection cgen_type_compatibility_report_section(Generator *g, ExpressionType left, ExpressionType right)
{
    ExpressionType types[] = {left, right};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        NodeChain chain = {0};
        while (types[i].kind == TYPE_ARRAY && node_chain_visit(&chain, types[i].identity))
            types[i] = semantic_expression_type(g->context, types[i].identity->as.type_form.element);
        if (types[i].kind == TYPE_REAL || types[i].kind == TYPE_UNKNOWN ||
            types[i].kind == TYPE_ERROR || types[i].kind == TYPE_ARRAY) return REPORT_NONE;
    }
    return REPORT_TYPE_COMPATIBILITY;
}

DiagnosticReportSection cgen_array_type_report_section(Generator *g, ArrayLayout *left, ArrayLayout *right)
{
    return cgen_type_compatibility_report_section(g,
        cgen_array_element_type(g, left), cgen_array_element_type(g, right));
}

bool cgen_record_literal_scalar(Generator *g, RecordField *field, AstNode *item)
{
    AstNode *required = field->component->declaration->as.declaration.type;
    if (!required) required = semantic_value_type_syntax(field->component->name);
    if (!semantic_check_scalar_assignment(g->context, required, item, item)) { g->failed = true; return false; }
    ConstantValue component = constant_evaluate(item, &g->context->diagnostics);
    ConstantClass classification = constant_classify(item, &g->context->diagnostics);
    if (classification != CONSTANT_CLASS_MANIFEST ||
        !cgen_native_constant_matches(g, field->component->type, component)) {
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, item->span,
            field->component->type.kind == TYPE_REAL ||
                (classification == CONSTANT_CLASS_MANIFEST && component.kind == CONSTANT_UNKNOWN) ? REPORT_NONE :
                semantic_constant_report_section(g->context, item, component, REPORT_CONSTANTS_VARIABLES),
            "record field '%s' requires a manifest %s constant", field->component->name->symbol->name, expression_type_name(field->component->type));
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        g->failed = true;
        return false;
    }
    if (field->component->is_constant && !field->runtime_constant) {
        if (!constant_equal(component, field->constant)) {
            cgen_error_report(g, item, field->component->type.kind == TYPE_REAL ? REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
                "record constant component differs from its type-defined value");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span,
                "constant record component is defined here");
            return false;
        }
    }
    ScalarConstantBounds bounds = cgen_scalar_constant_bounds(g, field->component->type, field->is_unsigned, component);
    switch (bounds) {
    case SCALAR_CONSTANT_VALID: break;
    case SCALAR_CONSTANT_NATIVE_LIMIT:
        cgen_error(g, item, "record constant component is outside the native field domain");
        return false;
    case SCALAR_CONSTANT_UNKNOWN_RANGE: case SCALAR_CONSTANT_OUTSIDE_RANGE:
        cgen_error_report(g, item,
            bounds == SCALAR_CONSTANT_OUTSIDE_RANGE && field->component->type.kind != TYPE_REAL ? REPORT_CONSTANTS_VARIABLES : REPORT_NONE,
            "record constant component is outside the field subrange");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        return false;
    }
    return !g->failed;
}

bool cgen_record_literal_values(Generator *g, RecordLayout *record, AstNode *value)
{
    return cgen_record_literal_values_mode(g, record, value, 0, false);
}

bool cgen_record_literal_constant(Generator *g, RecordField *field, AstNode *item,
                                    unsigned grouping, bool runtime_type_check)
{
    RecordField candidate = *field;
    AggregateStorage *snapshot = cgen_aggregate_storage(g, field->component->name->symbol);
    if (snapshot) candidate.array = &snapshot->layout;
    candidate.initializer = item;
    candidate.initial_data = NULL;
    if (!cgen_record_aggregate_initializer_mode(g, &candidate, grouping, runtime_type_check)) return false;
    bool equal = field->runtime_constant || !strcmp(field->initial_data, candidate.initial_data);
    free(candidate.initial_data);
    if (!equal) {
        cgen_error_report(g, item,
            field->component->type.kind == TYPE_REAL || (field->array && cgen_array_element_type(g, field->array).kind == TYPE_REAL) ?
                REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
            "record constant component differs from its type-defined value");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span,
            "constant record component is defined here");
    }
    return equal;
}

/* Runtime literal construction validates operand types separately. Keep
 * recursive manifest payload validation independent of those saved bounds. */
bool cgen_record_literal_values_mode(Generator *g, RecordLayout *record, AstNode *value, unsigned grouping, bool runtime_types)
{
    if (record->dynamic) {
        cgen_error(g, value, "C generation does not yet support literals of records with dynamic fields");
        return false;
    }

    value = cgen_record_literal_initializer(g, record, value, &grouping);
    if (value->kind != AST_STRUCTURED_CONSTANT && value->parentheses <= grouping) {
        cgen_error_report(g, value, REPORT_CONSTANTS_VARIABLES,
            "record constant requires a parenthesized initializer for each record level"); return false;
    }
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    unsigned child_grouping = components.child_grouping;
    AstNode *item = components.items;
    RecordField *field = record->fields;
    for (; item && field && !g->failed; item = cgen_literal_next(&components, item), field = field->next) {
        if (field->component->is_constant && field->array) {
            if (!cgen_record_literal_constant(g, field, item, child_grouping, runtime_types)) return false;
            continue;
        }
        if (field->component->type.kind == TYPE_RECORD && !field->component->is_constant) {
            if (!cgen_record_literal_values_mode(g, cgen_record_layout(g, field->component->type, item), item, child_grouping, runtime_types)) return false;
            continue;
        }
        if (field->array) {
            if (!cgen_array_literal_values_mode(g, field->array, item, child_grouping, runtime_types)) return false;
            continue;
        }
        if (!cgen_record_literal_scalar(g, field, item)) return false;
    }
    if (field || item) {
        size_t count = cgen_literal_count(&components);
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, value->span, REPORT_CONSTANTS_VARIABLES,
            "record constant component count does not match its field count (expected %zu, found %zu)", record->definition->count, count);
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, record->definition->syntax->span, "record type is defined here");
        g->failed = true;
        return false;
    }
    return !g->failed;
}

void cgen_record_literal_data(Generator *g, RecordLayout *record, AstNode *value)
{
    unsigned grouping = 0;
    value = cgen_record_literal_initializer(g, record, value, &grouping);
    fputc('{', g->out);
    LiteralSequence components = cgen_literal_sequence(value, grouping);
    AstNode *item = components.items;
    bool first = true;
    for (RecordField *field = record->fields; field; field = field->next) {
        if (!field->component->is_constant) {
            if (!first) fputs(", ", g->out);
            if (field->component->type.kind == TYPE_RECORD) {
                cgen_record_literal_data(g, cgen_record_layout(g, field->component->type, item), item);
            } else if (field->array) {
                fputc('{', g->out);
                size_t index = 0;
                if (field->array->count) cgen_array_literal_data(g, field->array, item, 0, false, &index);
                else fputc('0', g->out);
                fputc('}', g->out);
            } else cgen_literal(g, constant_evaluate(item, &g->context->diagnostics));
            first = false;
        }
        item = cgen_literal_next(&components, item);
    }
    if (!record->storage) fputc('0', g->out);
    fputc('}', g->out);
}

/* Cache a typed, padding-independent initializer. Its canonical scalar
 * spellings also compare aggregate values when initializer syntax agrees. */
static bool record_aggregate_initializer(Generator *g, RecordField *field)
{
    return cgen_record_aggregate_initializer_mode(g, field, 0, false);
}

bool cgen_record_aggregate_initializer_mode(Generator *g, RecordField *field, unsigned grouping, bool runtime_types)
{
    AstNode *value = field->initializer, *source = value;
    ExpressionType actual = semantic_expression_type(g->context, value);
    ConstantValue constant = constant_evaluate(value, &g->context->diagnostics);
    bool valid = false;
    bool structured = field->component->is_constant && (value->kind == AST_STRUCTURED_CONSTANT || value->parentheses);
    if (field->component->type.kind == TYPE_RECORD) {
        if (!structured && (actual.kind != TYPE_RECORD || !cgen_aggregate_equal(g, field->component->type, actual))) {
            cgen_error_report(g, value, semantic_constant_report_section(g->context, value, constant, REPORT_TYPE_COMPATIBILITY),
                "record field initializer requires an identical record type, including field initializers");
        } else valid = cgen_record_literal_values_mode(g, cgen_record_layout(g, field->component->type, value), value, grouping, runtime_types);
    } else if (constant.kind == CONSTANT_STRING) {
        if (!field->array->packed || field->array->child || cgen_array_element_type(g, field->array).kind != TYPE_CHAR)
            cgen_error_report(g, value, cgen_array_element_type(g, field->array).kind == TYPE_REAL ?
                REPORT_NONE : REPORT_ARRAY_TYPES, "String record field initializer requires a packed Char array");
        else valid = cgen_array_literal_values(g, field->array, value);
    } else if (structured) {
        valid = cgen_array_literal_values_mode(g, field->array, value, grouping, runtime_types);
    } else if (actual.kind == TYPE_ARRAY) {
        ArrayLayout layout = {0};
        if (!cgen_array_layout(g, actual, value, &layout)) return false;
        /* Manifest elements do not imply manifest source index bounds. */
        if (layout.dynamic && !field->component->is_constant)
            return record_runtime_initializer(g, field);
        if (layout.dynamic && !runtime_types)
            cgen_error(g, value, "C generation does not yet support runtime-dependent array types in record field initializers");
        else if (!(runtime_types ? cgen_possible_array_layout(g, field->array, &layout) : cgen_same_array_layout(g, field->array, &layout)))
            cgen_error_report(g, value, cgen_array_type_report_section(g, field->array, &layout),
                "record field initializer requires an identical array type, including packing");
        else if (!constant.array_value)
            cgen_error(g, value, "record field initializer requires a manifest structured value");
        else {
            source = constant.array_value;
            valid = cgen_array_literal_values_mode(g, field->array, source, constant.array_grouping, runtime_types);
        }
    } else cgen_error_report(g, value, semantic_constant_report_section(g->context, value, constant, REPORT_TYPE_COMPATIBILITY),
        "record field initializer requires a manifest structured value");
    if (!valid || g->failed) {
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, field->component->name->span, "record field is declared here");
        return false;
    }
    FILE *stream = tmpfile();
    if (!stream) { cgen_error(g, value, "cannot stage a record field initializer"); return false; }
    FILE *saved = g->out;
    g->out = stream;
    if (field->component->type.kind == TYPE_RECORD)
        cgen_record_literal_data(g, cgen_record_layout(g, field->component->type, value), value);
    else {
        fputc('{', stream);
        size_t index = 0;
        if (field->array->count || field->array->dynamic) cgen_array_literal_data(g, field->array, source, 0, false, &index);
        else fputc('0', stream);
        fputc('}', stream);
    }
    g->out = saved;
    long length = ftell(stream);
    if (g->failed || ferror(stream) || length < 0 || (uintmax_t)length >= SIZE_MAX) {
        fclose(stream); cgen_error(g, value, "cannot stage a record field initializer"); return false;
    }
    char *data = malloc((size_t)length + 1);
    if (!data) { fclose(stream); cgen_error(g, value, "out of memory while preparing a record field initializer"); return false; }
    rewind(stream);
    bool read = fread(data, 1, (size_t)length, stream) == (size_t)length;
    fclose(stream);
    if (!read) { free(data); cgen_error(g, value, "cannot read a staged record field initializer"); return false; }
    data[length] = '\0';
    field->initial = constant;
    field->initial_data = data;
    return true;
}

bool cgen_inferred_constant_representation(Generator *g, AstNode *declaration)
{
    if (declaration->kind != AST_CONST_DECL) return false;
    if (!declaration->as.declaration.type) return true;
    ExpressionType type = semantic_expression_type(g->context, declaration->as.declaration.type);
    return type.kind == TYPE_INTEGER && !type.range;
}

uint64_t cgen_ordinal(ConstantValue value)
{
    if (value.kind == CONSTANT_BOOLEAN) return value.boolean ? 1 : 0;
    return value.negative ? UINT64_C(0) - value.magnitude : value.magnitude;
}

bool cgen_type_implicit_bound(Generator *g, AstNode *n)
{
    AstNodes pending = {0}, visited = {0};
    bool found = false;
    cgen_push_node(g, &pending, n);
    while (pending.count && !g->failed && !found) {
        n = pending.items[--pending.count];
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i] == n) { seen = true; break; }
        if (seen) continue;
        cgen_push_node(g, &visited, n);
        if (n->kind == AST_ACTUAL) {
            found = !strcmp(n->as.text.data, "parameter") || !strcmp(n->as.text.data, "unknown");
            continue;
        }
        AstNode *declaration = n->symbol ? n->symbol->declaration : NULL;
        bool constant = (n->kind == AST_NAME || n->kind == AST_SELECT) &&
            declaration && declaration->kind == AST_CONST_DECL;
        if (n->kind == AST_NAME && constant) {
            cgen_push_node(g, &pending, declaration->as.declaration.value);
            continue;
        }
        if (n->kind == AST_SELECT) {
            /* Generic value measures get their bounds from the actual type.
             * Its implicit inputs remain symbolic until the call executes. */
            AstNode *measured = constant_measure_receiver(n);
            if (measured) cgen_push_node(g, &pending, semantic_value_type_syntax(measured));
            /* LIFO order retains constant value, standard argument, receiver. */
            cgen_push_node(g, &pending, n->as.select.base);
            cgen_push_node(g, &pending, n->standard_argument);
            if (constant) cgen_push_node(g, &pending, declaration->as.declaration.value);
        } else if (n->kind == AST_RANGE) {
            cgen_push_node(g, &pending, n->as.range.upper);
            cgen_push_node(g, &pending, n->as.range.lower);
        } else if (n->kind == AST_BINARY) {
            cgen_push_node(g, &pending, n->as.binary.right);
            cgen_push_node(g, &pending, n->as.binary.left);
        } else if (n->kind == AST_UNARY) cgen_push_node(g, &pending, n->as.unary.operand);
        else if (n->kind == AST_APPLY) {
            /* Reverse only this argument segment, then visit the callee. */
            size_t first = pending.count;
            for (AstNode *argument = n->as.apply.arguments; argument; argument = argument->next)
                cgen_push_node(g, &pending, argument);
            for (size_t i = first, j = pending.count; i < j && i < --j; i++) {
                AstNode *swap = pending.items[i]; pending.items[i] = pending.items[j]; pending.items[j] = swap;
            }
            cgen_push_node(g, &pending, n->as.apply.callee);
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return found && !g->failed;
}

static bool array_layout_walk(Generator *g, ExpressionType type, AstNode *site,
                              ArrayLayout *layout, ArrayPath *path)
{
    AstNode *shape = type.identity;
    for (ArrayPath *p = path; p; p = p->parent)
        if (p->shape == shape) {
            cgen_error(g, site, "recursive array type has no finite native storage layout");
            return false;
        }
    ArrayPath current = {shape, path};
    ExpressionType index = semantic_expression_type(g->context, shape->as.type_form.index);
    layout->index = index;
    AstNode *receiver = cgen_array_index_receiver(shape->as.type_form.index);
    if (receiver && !semantic_expression_type(g->context, receiver).denotes_type) layout->index_receiver = receiver;
    layout->packed = (shape->flags & AST_FLAG_PACKED) != 0;
    layout->element = semantic_expression_type(g->context, shape->as.type_form.element);
    layout->element_syntax = shape->as.type_form.element;
    if (cgen_array_element_type(g, layout).kind == TYPE_RECORD) {
        AstNode *component = semantic_component_shape(g->context, shape->as.type_form.element);
        if (component && component->kind == AST_RECORD_TYPE) layout->element.identity = component;
    }
    if (cgen_array_element_type(g, layout).kind == TYPE_OTHER) {
        AstNode *component = semantic_component_shape(g->context, shape->as.type_form.element);
        if (component && component->kind == AST_MODULE_TYPE) {
            layout->element.identity = component;
            layout->module_syntax = shape->as.type_form.element;
            if (!cgen_module_namespace(g, component)) {
                AstNode *name = shape->as.type_form.element;
                if (name->kind == AST_APPLY) name = name->as.apply.callee;
                AstNode *definition = name->symbol ? name->symbol->declaration : NULL;
                cgen_collect_module_type(g, component, definition && definition->kind == AST_TYPE_DECL ? definition : NULL);
            }
        }
    }
    layout->element.denotes_type = false;
    if (cgen_array_element_type(g, layout).kind == TYPE_ARRAY) {
        ArrayLayout *child = calloc(1, sizeof(*child));
        if (!child) { cgen_error(g, site, "out of memory while preparing an array dimension"); return false; }
        child->next_allocated = g->layouts;
        g->layouts = child;
        layout->child = child;
        if (!array_layout_walk(g, cgen_array_element_type(g, layout), site, child, &current)) return false;
        layout->element = cgen_array_element_type(g, child);
        layout->module_syntax = child->module_syntax;
    }
    if (!cgen_ctype(cgen_array_element_type(g, layout)) && cgen_array_element_type(g, layout).kind != TYPE_RECORD && !cgen_array_module_namespace(g, cgen_array_element_type(g, layout))) {
        cgen_error(g, site, "C generation currently requires scalar or plain record array elements");
        return false;
    }
    if (cgen_array_element_type(g, layout).kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, layout), site);
        if (!record) return false;
        if (record->dynamic) {
            g->uses_record_runtime = true;
            layout->dynamic = true;
            layout->runtime_id = ++g->serial;
        }
    }
    if (cgen_array_module_namespace(g, cgen_array_element_type(g, layout))) {
        layout->dynamic = true;
        layout->runtime_id = ++g->serial;
    }
    layout->is_unsigned = cgen_array_module_namespace(g, cgen_array_element_type(g, layout)) ? false : cgen_storage_unsigned(g, cgen_array_element_type(g, layout), site);
    ExpressionType element = cgen_array_element_type(g, layout);
    if (element.range && !g->failed) {
        ConstantValue lower = constant_evaluate(element.range->as.range.lower, &g->context->diagnostics);
        ConstantValue upper = constant_evaluate(element.range->as.range.upper, &g->context->diagnostics);
        int order;
        if (!constant_compare(lower, upper, &order)) {
            cgen_error_report(g, site, component_bounds_report_section(g, element.range, lower, upper, REPORT_SUBRANGE_TYPES),
                "C generation requires manifest array component bounds");
            return false;
        }
    }
    if (index.range) {
        layout->lower_expression = index.range->as.range.lower;
        layout->upper_expression = index.range->as.range.upper;
        layout->lower = constant_evaluate(layout->lower_expression, &g->context->diagnostics);
        layout->upper = constant_evaluate(layout->upper_expression, &g->context->diagnostics);
        cgen_collection_capture_constant(g, layout->lower_expression, layout->lower);
        cgen_collection_capture_constant(g, layout->upper_expression, layout->upper);
    } else if (index.kind == TYPE_ENUM) {
        AstNode *first = index.identity->as.enumeration.values, *last = first;
        while (last && last->next) last = last->next;
        layout->lower = constant_evaluate(first, &g->context->diagnostics);
        layout->upper = constant_evaluate(last, &g->context->diagnostics);
    } else if (index.kind == TYPE_BOOLEAN) {
        layout->lower = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = false};
        layout->upper = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    } else if (index.kind == TYPE_CHAR) {
        layout->lower = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = 0};
        layout->upper = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = UINT64_C(0x10ffff)};
    } else {
        bool forbidden = index.kind == TYPE_STORAGE_UNIT || index.kind == TYPE_ARRAY ||
            index.kind == TYPE_RECORD || index.kind == TYPE_SET || index.kind == TYPE_POINTER ||
            index.kind == TYPE_COLLECTION;
        cgen_error_report(g, site, forbidden ? REPORT_ARRAY_TYPES : REPORT_NONE,
            "C generation requires a finite scalar array index type");
        return false;
    }
    ConstantKind expected = index.kind == TYPE_INTEGER ? CONSTANT_INTEGER :
        index.kind == TYPE_BOOLEAN ? CONSTANT_BOOLEAN : index.kind == TYPE_CHAR ? CONSTANT_CHAR :
        index.kind == TYPE_ENUM ? CONSTANT_ENUM : CONSTANT_UNKNOWN;
    int order;
    if (index.range && (layout->lower.kind == CONSTANT_UNKNOWN || layout->upper.kind == CONSTANT_UNKNOWN) &&
        (constant_classify(layout->lower_expression, &g->context->diagnostics) >= CONSTANT_CLASS_FIXED || cgen_type_implicit_bound(g, layout->lower_expression)) &&
        (constant_classify(layout->upper_expression, &g->context->diagnostics) >= CONSTANT_CLASS_FIXED || cgen_type_implicit_bound(g, layout->upper_expression))) {
        layout->variable_bounds = true;
        layout->dynamic = true;
        layout->runtime_id = ++g->serial;
        layout->lower_unsigned = cgen_expression_unsigned(g, layout->lower_expression);
        layout->upper_unsigned = cgen_expression_unsigned(g, layout->upper_expression);
        return !g->failed;
    }
    if (!expected || layout->lower.kind != expected || layout->upper.kind != expected ||
        !constant_compare(layout->lower, layout->upper, &order)) {
        cgen_error(g, site, "C generation requires manifest array index bounds");
        return false;
    }
    layout->count = 0;
    if (order <= 0) {
        uint64_t distance = cgen_ordinal(layout->upper) - cgen_ordinal(layout->lower);
        layout->char_gap = index.kind == TYPE_CHAR && layout->lower.magnitude <= UINT64_C(0xd7ff) &&
            layout->upper.magnitude >= UINT64_C(0xe000);
        if (layout->char_gap) distance -= UINT64_C(0x800);
        size_t element_size = cgen_type_native_size(g, cgen_array_element_type(g, layout));
        if (distance == UINT64_MAX || distance + 1 > (uint64_t)PTRDIFF_MAX / element_size) {
            cgen_error(g, site, "array index range is too large for native C storage");
            return false;
        }
        layout->count = (size_t)(distance + 1);
    }
    layout->length = layout->count;
    if (layout->dynamic) {
        layout->lower_unsigned = cgen_unsigned_constant(layout->lower);
        layout->upper_unsigned = cgen_unsigned_constant(layout->upper);
    }
    if (layout->child && layout->child->dynamic) {
        layout->dynamic = true;
        layout->runtime_id = ++g->serial;
        layout->lower_unsigned = cgen_unsigned_constant(layout->lower);
        layout->upper_unsigned = cgen_unsigned_constant(layout->upper);
    } else if (layout->child) {
        size_t stride = layout->child->count;
        size_t element_size = cgen_type_native_size(g, cgen_array_element_type(g, layout));
        if (stride && layout->count > (size_t)PTRDIFF_MAX / element_size / stride) {
            cgen_error(g, site, "array dimensions are too large for native C storage");
            return false;
        }
        layout->count *= stride;
    }
    return !g->failed;
}

bool cgen_array_layout(Generator *g, ExpressionType type, AstNode *site, ArrayLayout *layout)
{
    if (!array_layout_walk(g, type, site, layout, NULL)) return false;
    cgen_stored_layout_source(g, site, layout);
    return true;
}

/* Every evaluation owns its frozen dimension values, including child layouts. */
ArrayLayout cgen_copy_array_layout(Generator *g, ArrayLayout source)
{
    if (source.dynamic) source.runtime_id = ++g->serial;
    if (source.child) {
        ArrayLayout *child = calloc(1, sizeof(*child));
        if (!child) { cgen_error(g, g->context->program, "out of memory while copying an array dimension"); return source; }
        *child = cgen_copy_array_layout(g, *source.child);
        child->next_allocated = g->layouts;
        g->layouts = child;
        source.child = child;
    }
    return source;
}

bool cgen_same_array_layout(Generator *g, ArrayLayout *a, ArrayLayout *b)
{
    if ((!a->dynamic && !b->dynamic && (a->length != b->length || a->count != b->count)) || a->packed != b->packed ||
        a->is_unsigned != b->is_unsigned ||
        semantic_scalar_type_equality(g->context, a->index, b->index) != SCALAR_TYPES_EQUAL)
        return false;
    if (a->child || b->child) return a->child && b->child && cgen_same_array_layout(g, a->child, b->child);
    return cgen_aggregate_equal(g, cgen_array_element_type(g, a), cgen_array_element_type(g, b));
}

AggregateStorage *cgen_aggregate_root(AggregateStorage *a)
{
    return a->root ? a->root : a;
}

bool cgen_known_array_offset(AggregateStorage *a)
{
    return !a->view || a->offset_known;
}

void cgen_array_count(Generator *g, ArrayLayout *layout)
{
    if (layout->dynamic) fprintf(g->out, "euc_shape_%zu.count", layout->runtime_id);
    else fprintf(g->out, "(size_t)%zu", layout->count);
}

void cgen_array_flag_count(Generator *g, ArrayLayout *layout)
{
    cgen_array_count(g, layout);
    size_t fields = cgen_element_flags(g, cgen_array_element_type(g, layout));
    if (fields != 1) fprintf(g->out, " * (size_t)%zu", fields);
}

bool cgen_array_bound_unsigned(ArrayLayout *layout, bool upper)
{
    return layout->dynamic ? (upper ? layout->upper_unsigned : layout->lower_unsigned) :
        cgen_unsigned_constant(upper ? layout->upper : layout->lower);
}

void cgen_array_bound(Generator *g, ArrayLayout *layout, bool upper)
{
    if (layout->dynamic) fprintf(g->out, "(%s)euc_shape_%zu.%s",
        cgen_array_bound_unsigned(layout, upper) ? "uint64_t" : "int64_t", layout->runtime_id, upper ? "upper" : "lower");
    else cgen_literal(g, upper ? layout->upper : layout->lower);
}

bool cgen_record_initializer_notes(Generator *g, RecordLayout *required, RecordLayout *provided)
{
    RecordField *a = required->fields, *b = provided->fields;
    for (; a && b; a = a->next, b = b->next) {
        if (strcmp(a->component->name->symbol->name, b->component->name->symbol->name)) return false;
        if (!record_initializers_equal(g, a, b, false)) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                a->initializer ? a->initializer->span : a->component->name->span,
                "%s", a->initializer ? "required record field initializer is here" : "required record field has no initializer");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                b->initializer ? b->initializer->span : b->component->name->span,
                "%s", b->initializer ? "provided record field initializer is here" : "provided record field has no initializer");
            return true;
        }
        if (a->array && b->array && cgen_array_element_type(g, a->array).kind == TYPE_RECORD && cgen_array_element_type(g, b->array).kind == TYPE_RECORD &&
            cgen_record_initializer_notes(g, cgen_record_layout(g, cgen_array_element_type(g, a->array), a->component->name),
                                     cgen_record_layout(g, cgen_array_element_type(g, b->array), b->component->name))) return true;
    }
    return false;
}

static void runtime_array_bounds_from(Generator *g, ArrayLayout *layout, AstNode *site, ArrayLayout *source)
{
    if (!layout->dynamic) return;
    if (layout->child) runtime_array_bounds_from(g, layout->child, site, source ? source->child : NULL);
    if (layout->variable_bounds) {
        if (source || layout->index_receiver) {
            AggregateStorage *indexed = !source ? cgen_aggregate_value(g, layout->index_receiver) : NULL;
            if (!source && !indexed) return;
            ArrayLayout *bounds = source ? source : &indexed->layout;
            layout->lower_value = ++g->serial;
            layout->upper_value = ++g->serial;
            layout->lower_unsigned = cgen_array_bound_unsigned(bounds, false);
            layout->upper_unsigned = cgen_array_bound_unsigned(bounds, true);
            fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, layout->index, layout->lower_unsigned), layout->lower_value);
            cgen_array_bound(g, bounds, false); fputs(";\n", g->out);
            fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, layout->index, layout->upper_unsigned), layout->upper_value);
            cgen_array_bound(g, bounds, true); fputs(";\n", g->out);
        } else {
            layout->lower_value = cgen_expression(g, layout->lower_expression);
            layout->lower_unsigned = g->last_unsigned;
            layout->upper_value = cgen_expression(g, layout->upper_expression);
            layout->upper_unsigned = g->last_unsigned;
        }
    }
    if (g->failed) return;
    fprintf(g->out, "EucArrayDimension euc_shape_%zu = {", layout->runtime_id);
    if (layout->variable_bounds)
        fprintf(g->out, "(uint64_t)euc_t_%zu, (uint64_t)euc_t_%zu, 0, 0};\n",
                layout->lower_value, layout->upper_value);
    else {
        fputs("(uint64_t)", g->out); cgen_literal(g, layout->lower);
        fputs(", (uint64_t)", g->out); cgen_literal(g, layout->upper);
        fputs(", 0, 0};\n", g->out);
    }
    fprintf(g->out, "euc_shape_%zu.length = euc_array_length(euc_shape_%zu.lower, ",
            layout->runtime_id, layout->runtime_id);
    if (layout->index.kind == TYPE_INTEGER && !layout->lower_unsigned)
        fprintf(g->out, "(int64_t)euc_shape_%zu.lower < 0", layout->runtime_id);
    else fputs("false", g->out);
    fprintf(g->out, ", euc_shape_%zu.upper, ", layout->runtime_id);
    if (layout->index.kind == TYPE_INTEGER && !layout->upper_unsigned)
        fprintf(g->out, "(int64_t)euc_shape_%zu.upper < 0", layout->runtime_id);
    else fputs("false", g->out);
    fprintf(g->out, ", %s, sizeof(%s), ", layout->index.kind == TYPE_CHAR ? "true" : "false",
            cgen_native_ctype(g, cgen_array_element_type(g, layout), layout->is_unsigned));
    cgen_location(g, site->span);
    fprintf(g->out, ");\neuc_shape_%zu.count = euc_array_count(euc_shape_%zu.length, ",
            layout->runtime_id, layout->runtime_id);
    if (layout->child) cgen_array_count(g, layout->child); else fputs("(size_t)1", g->out);
    fprintf(g->out, ", sizeof(%s), ", cgen_native_ctype(g, cgen_array_element_type(g, layout), layout->is_unsigned));
    cgen_location(g, site->span);
    fprintf(g->out, ");\n(void)euc_shape_%zu;\n", layout->runtime_id);
}

void cgen_runtime_array_bounds(Generator *g, ArrayLayout *layout, AstNode *site)
{
    AggregateStorage *value = layout->type_receiver ? cgen_stored_type_value(g, layout->type_receiver, layout->type_owner) : NULL;
    if (g->failed) return;
    ArrayLayout *source = value ? &value->layout : NULL;
    for (size_t i = 0; source && i < layout->type_components; i++) source = source->child;
    if (source && cgen_array_module_namespace(g, cgen_array_element_type(g, source)))
        for (ArrayLayout *d = layout; d; d = d->child) d->element = cgen_array_element_type(g, source);
    runtime_array_bounds_from(g, layout, site, source);
}

void cgen_dimension_storage(FILE *out, ArrayLayout *layout, const char *prefix)
{
    for (; layout; layout = layout->child)
        if (layout->dynamic)
            fprintf(out, "%sEucArrayDimension euc_shape_%zu = {0};\n", prefix, layout->runtime_id);
}

void cgen_dimension_copy(Generator *g, ArrayLayout *target, ArrayLayout *source)
{
    for (; target; target = target->child, source = source->child)
        if (target->dynamic)
            fprintf(g->out, "euc_shape_%zu = euc_shape_%zu;\n", target->runtime_id, source->runtime_id);
}
