#ifndef EUCLID_CGEN_TYPES_H
#define EUCLID_CGEN_TYPES_H

/* Backend-private interface:
 * native layouts, type descriptors, ranges and frozen prototype inputs. */
#include "cgen_internal.h"

RoutineVariant *cgen_aggregate_record_context(Generator *g,
    AggregateStorage *array);
ExpressionType cgen_array_element_type(Generator *g, const ArrayLayout *layout);
RecordField *cgen_record_field_named(const RecordLayout *record,
    const char *name);
bool cgen_for_unsigned(Generator *g, AstNode *loop);
bool cgen_wide(ExpressionType t);
const char *cgen_ctype(ExpressionType t);
SetLayout *cgen_set_layout(Generator *g, ExpressionType type);
const char *cgen_native_ctype(Generator *g, ExpressionType t, bool is_unsigned);
bool cgen_unsigned_constant(ConstantValue value);
const char *cgen_comparison(bool a, bool b);
bool cgen_runtime_type_arguments(Generator *g, AstNode *type);
bool cgen_runtime_record_constant(Generator *g, AstNode *node);
bool cgen_string_length_selection(AstNode *node);
AstNode *cgen_record_call_receiver(Generator *g, AstNode *name);
Symbol *cgen_record_argument(RecordLayout *record, Symbol *previous);
bool cgen_record_argument_position(RecordLayout *record, Symbol *formal,
    size_t *position);
bool cgen_record_runtime_array_arguments(Generator *g, RecordLayout *record);
bool cgen_record_has_environment(Generator *g, RecordLayout *record);
bool cgen_record_runtime_arguments(Generator *g, RecordLayout *record);
void cgen_record_constant_expressions(Generator *g, NodeStack *expressions,
    AstNode *type);
void cgen_record_routine_interface(Generator *g, AstNode *type, Routine *owner);
bool cgen_dynamic_record(Generator *g, AggregateStorage *value);
bool cgen_runtime_record_array(Generator *g, AggregateStorage *value);
bool cgen_aggregate_literal_needs_runtime(Generator *g, ExpressionType element,
    AstNode *value);
bool cgen_runtime_aggregate(Generator *g, AggregateStorage *value);
const char *cgen_storage_element_ctype(Generator *g, AggregateStorage *value);
void cgen_storage_element_size(Generator *g, AggregateStorage *value);
void cgen_storage_element_flags(Generator *g, AggregateStorage *value);
void cgen_prepare_initializer_capture(Generator *g, AggregateStorage *source,
    AggregateStorage *expected, AstNode *site);
void cgen_record_value_expression(Generator *g, AggregateStorage *value);
size_t cgen_record_tag_value(Generator *g, AggregateStorage *record,
    ExpressionType type, bool is_unsigned, AstNode *site);
bool cgen_runtime_scalar_range(Generator *g, ExpressionType type);
ScalarBounds cgen_scalar_range_bounds(Generator *g, ExpressionType type,
    bool snapshot);
ScalarBounds cgen_scalar_domain_bounds(Generator *g, AstNode *domain);
void cgen_freeze_scalar_range(Generator *g, ExpressionType type);
size_t cgen_storage_range_bound(Generator *g, Variable *value, AstNode *site,
    bool upper);
void cgen_initialize_scalar_profile(Generator *g, Variable *value,
    AstNode *syntax, AstNode *site);
Variable *cgen_scalar_type_parameter(Generator *g, AstNode *selection);
void cgen_release_scalar_profile(Generator *g, Variable *value, SourceSpan site);
void cgen_copy_scalar_profile(Generator *g, Variable *target, Variable *source,
    AstNode *site);
void cgen_check_actual_type_arguments(Generator *g, AstNode *required,
    AstNode *actual, size_t value, Variable *source);
void cgen_check_aggregate_type_arguments(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site);
void cgen_check_scalar_type_arguments(Generator *g, AstNode *required,
    AstNode *provided, Variable *target, Variable *source, AstNode *site);
void cgen_preserve_type_bindings(Generator *g, TypeValue *values, size_t owner, AstNode *site);
void cgen_emit_scalar_range_check(Generator *g, ScalarBounds bounds,
    size_t value, bool is_unsigned, AstNode *site);
void cgen_check_reference_range(Generator *g, ExprFrame *frame,
    Variable *actual, Variable *formal);
void cgen_check_range_for(Generator *g, ExpressionType type, size_t value,
    bool is_unsigned, AstNode *site, CgenRangePurpose purpose);
void cgen_check_storage_range_for(Generator *g, Variable *target, size_t value,
    AstNode *site, CgenRangePurpose purpose);
void cgen_check_range(Generator *g, ExpressionType t, size_t value,
    bool value_unsigned, AstNode *site);
void cgen_check_storage_read(Generator *g, Variable *value, size_t result,
    AstNode *site);
void cgen_check_storage_range(Generator *g, Variable *target, size_t value,
    AstNode *site);
bool cgen_storage_unsigned(Generator *g, ExpressionType t, AstNode *site);
bool cgen_converter_unsigned(Generator *g, ExpressionType type, AstNode *site);
void cgen_converter_range_check(Generator *g, ExpressionType type,
    size_t value, bool is_unsigned, AstNode *site, bool source);
size_t cgen_converter_alignment(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_converter_size(Generator *g, ExpressionType type, AstNode *site,
    size_t *size);
bool cgen_converter_payload_supported(Generator *g, ExpressionType type,
    AstNode *site, bool *pointers);
bool cgen_converter_dynamic_layout(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_converter_needs_normalization(Generator *g, ExpressionType type,
    AstNode *site);
ExpressionType cgen_converter_source_type(Generator *g, AstNode *converter);
bool cgen_check_converter(Generator *g, AstNode *converter, bool required,
    bool *pointers);
bool cgen_initializer_syntax_equal(Generator *g, AstNode *left, AstNode *right);
bool cgen_native_constant_matches(Generator *g, ExpressionType type,
    ConstantValue value);
ScalarConstantBounds cgen_scalar_constant_bounds(Generator *g,
    ExpressionType type, bool is_unsigned, ConstantValue value);
bool cgen_possible_array_layout(Generator *g, ArrayLayout *a, ArrayLayout *b);
bool cgen_record_fields_match(Generator *g, RecordLayout *a, RecordLayout *b,
    RecordEquality mode);
void cgen_record_dependency(Generator *g, RecordLayout *record, AstNode *name);
bool cgen_aggregate_alias_profile(Generator *g, AggregateStorage *value);
RecordLayout *cgen_record_layout(Generator *g, ExpressionType type,
    AstNode *site);
void cgen_ensure_record_helpers(Generator *g, RecordLayout *record);
size_t cgen_record_dependency_type_position(RecordLayout *record,
    RecordDependency *dependency);
void cgen_record_argument_scalar(Generator *g, TypeValue *type,
    size_t environment, size_t position);
size_t cgen_record_argument_binding_position(Generator *g, RecordLayout *record,
    Symbol *formal);
void cgen_record_environment_scalar(Generator *g, TypeValue *type,
    size_t environment, size_t position);
void cgen_record_dependency_binding(Generator *g, RecordLayout *record,
    RecordDependency *dependency, size_t environment);
void cgen_record_initializer_arguments(Generator *g, RecordLayout *record,
    size_t environment);
size_t cgen_element_flags(Generator *g, ExpressionType type);
bool cgen_aggregate_equal(Generator *g, ExpressionType a, ExpressionType b);
ArrayLayout cgen_record_storage_layout(Generator *g, ExpressionType type,
    AstNode *site);
LiteralSequence cgen_literal_sequence(AstNode *value, unsigned grouping);
AstNode *cgen_literal_next(const LiteralSequence *sequence, AstNode *item);
size_t cgen_literal_count(const LiteralSequence *sequence);
AstNode *cgen_record_literal_initializer(Generator *g, RecordLayout *record,
    AstNode *value, unsigned *grouping);
bool cgen_record_literal_scalar(Generator *g, RecordField *field, AstNode *item);
bool cgen_record_literal_values(Generator *g, RecordLayout *record,
    AstNode *value);
bool cgen_record_literal_constant(Generator *g, RecordField *field,
    AstNode *item, unsigned grouping, bool runtime_type_check);
bool cgen_record_literal_values_mode(Generator *g, RecordLayout *record,
    AstNode *value, unsigned grouping, bool runtime_types);
void cgen_record_literal_data(Generator *g, RecordLayout *record,
    AstNode *value);
bool cgen_record_aggregate_initializer_mode(Generator *g, RecordField *field,
    unsigned grouping, bool runtime_types);
bool cgen_inferred_constant_representation(Generator *g, AstNode *declaration);
uint64_t cgen_ordinal(ConstantValue value);
bool cgen_array_layout(Generator *g, ExpressionType type, AstNode *site,
    ArrayLayout *layout);
ArrayLayout cgen_copy_array_layout(Generator *g, ArrayLayout source);
DiagnosticReportSection cgen_array_type_report_section(Generator *g, ArrayLayout *left, ArrayLayout *right);
DiagnosticReportSection cgen_type_compatibility_report_section(Generator *g, ExpressionType left, ExpressionType right);
bool cgen_same_array_layout(Generator *g, ArrayLayout *a, ArrayLayout *b);
AggregateStorage *cgen_aggregate_root(AggregateStorage *a);
bool cgen_known_array_offset(AggregateStorage *a);
void cgen_array_count(Generator *g, ArrayLayout *layout);
void cgen_array_flag_count(Generator *g, ArrayLayout *layout);
bool cgen_array_bound_unsigned(ArrayLayout *layout, bool upper);
void cgen_array_bound(Generator *g, ArrayLayout *layout, bool upper);
bool cgen_record_initializer_notes(Generator *g, RecordLayout *required,
    RecordLayout *provided);
RecordEmission cgen_record_emission_begin(Generator *g, bool environment);
void cgen_record_emission_end(Generator *g, RecordEmission *emission);
void cgen_record_ordinal(Generator *g, ConstantValue value);
void cgen_record_temporary_ordinal(Generator *g, size_t value, bool is_unsigned);
void cgen_record_definition(Generator *g, size_t id, const char *kind,
    const char *symbols, SourceSpan span);
size_t cgen_record_component_type(Generator *g, ExpressionType type,
    bool is_unsigned, ArrayLayout *array, AstNode *site,
    RecordTypeEmission **memo, size_t provided);
size_t cgen_record_input_constant(Generator *g, AstNode *value,
    RecordTypeEmission **memo);
void cgen_type_argument_environment(Generator *g, TypeValue *arguments,
    size_t descriptor, AstNode *site, RecordTypeEmission **memo);
bool cgen_scalar_context_arguments(Generator *g, AstNode *syntax,
    AstNodes *arguments);
bool cgen_scalar_domain_runtime_arguments(Generator *g, AstNode *syntax);
void cgen_scalar_domain_parameters(Generator *g, size_t descriptor,
    AstNode *syntax, RecordTypeEmission **memo);
size_t cgen_record_type_emission(Generator *g, RecordLayout *record,
    RecordTypeEmission **memo);
ExpressionType cgen_prototype_value_type(Generator *g, AstNode *syntax);
bool cgen_module_type_value(ExpressionType type);
bool cgen_structured_type_value(ExpressionType type);
const char *cgen_type_value_ctype(Generator *g, const TypeValue *value);
bool cgen_type_value_has_binding(Generator *g, TypeValue *value);
TypeValue *cgen_new_type_value(Generator *g);
/* Ordered recipes only; callers dispose the returned node list. */
AstNodes cgen_declared_type_argument_nodes(Generator *g, AstNode *arguments);
AstNodes cgen_type_argument_nodes(Generator *g, AstNode *type);
TypeValue *cgen_type_argument_values(Generator *g, AstNode *arguments,
    Routine *owner, bool formals);
TypeValue *cgen_array_type_values(Generator *g, AstNode *type, Routine *owner,
    bool formals);
TypeValue *cgen_prepare_type_values(Generator *g, AstNodes *arguments,
    Routine *owner, bool formals);
TypeValue *cgen_copy_type_values(Generator *g, TypeValue *source);
/* Project saved inputs by formal identity; owner inputs come from the saved
 * exporting instance, never from replaying its application recipe. */
TypeValue *cgen_stored_type_values(Generator *g, AstNode *syntax,
    TypeValue *source, bool whole);
void cgen_type_value_storage(Generator *g, FILE *out, TypeValue *types,
    const char *prefix);
void cgen_type_value_copy(Generator *g, TypeValue *target, TypeValue *source);
void cgen_inherit_type_input(Generator *g, TypeValue *target, TypeValue *source);
void cgen_inherit_type_values(Generator *g, TypeValue *target,
    TypeValue *source);
void cgen_restore_call_bindings(Generator *g, CallBinding *saved);
void cgen_bind_type_value(Generator *g, Symbol *symbol, TypeValue *type);
void cgen_bind_type_input(Generator *g, TypeValue *value);
void cgen_bind_type_values(Generator *g, TypeValue *types);
size_t cgen_type_argument_binding(Generator *g, TypeValue *value, AstNode *site);
void cgen_alias_argument_binding(Generator *g, Variable *target, size_t source,
    AstNode *site);
ModuleInstance *cgen_type_value_module_view(Generator *g, TypeValue *value,
    size_t descriptor);
ModuleInstance *cgen_module_argument_view(Generator *g, ExpressionType type,
    AstNode *site, size_t descriptor);
void cgen_freeze_type_value(Generator *g, TypeValue *value, bool assign,
    bool definition);
void cgen_remember_type_input(Generator *g, TypeValue *value);
TypeValue *cgen_prepared_type_input(Generator *g, Symbol *symbol);
void cgen_freeze_type_values_mode(Generator *g, TypeValue *types, bool assign,
    bool definition);
void cgen_freeze_type_values(Generator *g, TypeValue *types, bool assign);
void cgen_open_type_value(Generator *g, TypeValue *value, AstNode *site,
    RecordTypeEmission **types);
TypeValue *cgen_implicit_actuals(Generator *g, Parameter *parameter,
    AggregateStorage *source, AstNode *site);
TypeValue *cgen_scalar_implicit_actuals(Generator *g, Parameter *parameter,
    Variable *source, AstNode *site);
void cgen_runtime_array_bounds(Generator *g, ArrayLayout *layout, AstNode *site);
void cgen_dimension_storage(FILE *out, ArrayLayout *layout, const char *prefix);
void cgen_dimension_copy(Generator *g, ArrayLayout *target, ArrayLayout *source);
void cgen_release_type_binding(Generator *g, TypeValue *value);
bool cgen_expression_unsigned(Generator *g, AstNode *root);
bool cgen_scalar_standard_unsigned(Generator *g, AstNode *node);

#endif
