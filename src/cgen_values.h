#ifndef EUCLID_CGEN_VALUES_H
#define EUCLID_CGEN_VALUES_H

/* Backend-private interface:
 * value places, initialization, copies, bindings and reference ownership. */
#include "cgen_internal.h"

void cgen_aggregate_memory_owner(Generator *g, AggregateStorage *value);
void cgen_reference_origin(Generator *g, ValuePlace place);
bool cgen_aggregate_field_selection(Generator *g, AstNode *node);

bool cgen_tracked_pointer(Generator *g, ExpressionType type);
bool cgen_contains_owned_values(Generator *g, AstNode *syntax,
    OwnedValueKind kind);
bool cgen_contains_tracked_pointers(Generator *g, AstNode *syntax);
bool cgen_aggregate_tracks_pointers(Generator *g, AggregateStorage *value);
bool cgen_module_array_tracks_pointers(Generator *g, AggregateStorage *value);
ValueCleanup *cgen_register_value_cleanup(Generator *g, CleanupKind kind,
    size_t temporary, bool ephemeral);
void cgen_release_value_cleanup(Generator *g, ValueCleanup *entry,
    SourceSpan site);
ValueCleanup *cgen_pointer_cleanup(Generator *g, Variable *scalar,
    size_t temporary, bool ephemeral);
bool cgen_structured_temporary(const ValueCleanup *entry);
ValueCleanup *cgen_owned_temporary(Generator *g, size_t id);
void cgen_release_value_temporaries(Generator *g, ValueCleanup *saved,
    size_t kept, SourceSpan site);
size_t cgen_convert(Generator *g, size_t value, bool from_unsigned,
    bool to_unsigned, AstNode *site);
Symbol *cgen_storage_symbol(Symbol *symbol);
ScalarBindingBounds *cgen_scalar_binding_bounds(Generator *g, Symbol *symbol);
Variable *cgen_variable(Generator *g, Symbol *symbol);
CallBinding *cgen_call_binding(Generator *g, Symbol *symbol);
CallBinding *cgen_call_binding_exact(Generator *g, Symbol *symbol);
AggregateStorage *cgen_declared_aggregate(Generator *g, Symbol *symbol);
AggregateStorage *cgen_aggregate_storage(Generator *g, Symbol *symbol);
Capture *cgen_array_capture(Generator *g, AggregateStorage *a);
bool cgen_aggregate_accessible(Generator *g, AggregateStorage *a);
ValuePlace cgen_native_place(Generator *g, Variable *v);
bool cgen_aggregate_is_record(const AggregateStorage *value);
size_t cgen_aggregate_payload_type(const AggregateStorage *value);
ValuePlace cgen_aggregate_place(Generator *g, AggregateStorage *a);
ScalarTypeEquality cgen_value_native_type_equality(Generator *g,
    ValueTypeInstance a, ValueTypeInstance b);
void cgen_aggregate_reference(Generator *g, AggregateStorage *a);
size_t cgen_value_write_hook(Generator *g, ValuePlace place);
void cgen_write_hook_value(Generator *g, ValuePlace place);
void cgen_check_written_value(Generator *g, ValuePlace place, SourceSpan site);
void cgen_variable_value(Generator *g, Variable *v);
void cgen_initialized_value(Generator *g, Variable *v);
void cgen_set_initialized(Generator *g, Variable *v);
void cgen_value_reference(Generator *g, ValuePlace place);
void cgen_reference_value(Generator *g, Variable *v);
void cgen_variable_address(Generator *g, Variable *v);
void cgen_variable_flags_address(Generator *g, Variable *v);
/* Emit a native read around a caller-supplied EucRecordValue expression. */
void cgen_record_native_read_begin(Generator *g, ExpressionType type,
    bool is_unsigned);
void cgen_record_native_temporary_begin(Generator *g, ExpressionType type,
    bool is_unsigned, size_t id);
void cgen_record_native_read_end(Generator *g, ExpressionType type,
    AstNode *site);
size_t cgen_read_storage(Generator *g, Variable *v, AstNode *n,
    ExpressionType t, size_t id);
AggregateStorage cgen_record_typed_view(Generator *g, AggregateStorage *value,
    AstNode *site);
AggregateStorage cgen_aggregate_runtime_view(Generator *g,
    AggregateStorage *value, AstNode *site);
void cgen_aggregate_lifecycle(Generator *g, AggregateStorage *view,
    AggregateLifecycleOperation operation, SourceSpan site);
bool cgen_aggregate_has_contexts(Generator *g, AggregateStorage *value);
size_t cgen_retain_aggregate_context(Generator *g, AggregateStorage *value,
    AstNode *site);
void cgen_release_context(Generator *g, size_t hold, size_t transfer,
    SourceSpan site);
void cgen_release_aggregate_owner(Generator *g, AggregateStorage *value,
    size_t context, SourceSpan site);
bool cgen_aggregate_has_native_components(Generator *g, AggregateStorage *value);
bool cgen_aggregate_needs_cleanup(Generator *g, AggregateStorage *value);
ValueCleanup *cgen_register_aggregate_value(Generator *g,
    AggregateStorage *value, AstNode *site, bool retain, bool ephemeral);
void cgen_adopt_aggregate_value(Generator *g, AggregateStorage *value,
    AstNode *site);
void cgen_reference_value_change(Generator *g, size_t transfer,
    AggregateStorage *value, bool add, SourceSpan site);
size_t cgen_reference_commit_guarded(Generator *g, size_t transfer,
    SourceSpan site);
void cgen_reference_guard_end(Generator *g, size_t guard, SourceSpan site);
void cgen_consume_owned_temporary(Generator *g, ValueCleanup *entry,
    size_t transfer, SourceSpan site);
bool cgen_consume_value_temporaries(Generator *g, ValueCleanup *saved,
    size_t transfer, SourceSpan site);
size_t cgen_secure_pointer_projection(Generator *g, size_t value,
    ValueCleanup *saved, AstNode *site);
void cgen_preserve_aggregate_binding(Generator *g, AggregateStorage *value,
    AstNode *site);
void cgen_adopt_aggregate_declarations(Generator *g, AstNode *declaration,
    ValueCleanup *saved);
size_t cgen_aggregate_leaf_type(Generator *g, AggregateStorage *view);
void cgen_converter_normalize_aggregate(Generator *g, ExpressionType type,
    AggregateStorage *value, AstNode *site);
size_t cgen_converter_aggregate_value(Generator *g, AstNode *call,
    size_t value, bool value_unsigned, bool pointers);
bool cgen_record_native_operation(Generator *g, RecordLayout *record,
    AstNode *site, const char *operation);
bool cgen_array_compatible_mode(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site, ValueTransferMode mode);
bool cgen_array_compatible(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site);
void cgen_record_constant_dimensions(Generator *g, ArrayLayout *array,
    size_t type, bool global);
AggregateStorage *cgen_described_aggregate_view(Generator *g, ExpressionType type,
    AstNode *site, size_t descriptor, bool readonly);
Variable *cgen_described_scalar_view(Generator *g, ExpressionType type,
    AstNode *site, size_t descriptor, bool readonly);
AggregateStorage *cgen_described_constant_view(Generator *g,
    ExpressionType type, AstNode *site, size_t id);
AggregateStorage *cgen_record_constant_value(Generator *g, AstNode *node);
AggregateStorage *cgen_aggregate_value(Generator *g, AstNode *value);
AggregateStorage *cgen_stored_type_value(Generator *g, AstNode *receiver,
    AstNode *owner);
AggregateStorage *cgen_stored_type_source(Generator *g, AstNode *syntax,
    AggregateStorage *view);
AggregateStorage *cgen_stored_record_source(Generator *g, AstNode *syntax,
    AggregateStorage *view);
void cgen_value_initialize(Generator *g, ValuePlace place);
void cgen_array_initialize(Generator *g, AggregateStorage *array);
void cgen_value_ready(Generator *g, ValuePlace place, AstNode *site,
    ValueReadReason reason);
void cgen_array_ready(Generator *g, AggregateStorage *source, AstNode *site);
AggregateStorage *cgen_aggregate_by_id(Generator *g, size_t id);
void cgen_complete_result_type(Generator *g, Routine *routine, size_t value,
                               AstNode *site);
size_t cgen_result_buffer(Generator *g, AggregateStorage *result,
    AstNode *site, ExprFrame *frame);
void cgen_value_copy(Generator *g, ValuePlace target, ValueOperand source);
void cgen_value_assign(Generator *g, ValuePlace target, AstNode *source);
void cgen_array_copy(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site);
size_t cgen_array_comparison(Generator *g, AstNode *node);
void cgen_check_array_overlap(Generator *g, AggregateStorage *a,
    AggregateStorage *b, AstNode *site, SourceSpan previous, DiagnosticReportSection section,
    const char *message, const char *note);
void cgen_check_array_scalar_overlap(Generator *g, AggregateStorage *array,
    Variable *scalar, AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message,
    const char *note);
bool cgen_array_literal_values(Generator *g, ArrayLayout *layout,
    AstNode *value);
bool cgen_array_literal_values_mode(Generator *g, ArrayLayout *layout,
    AstNode *value, unsigned grouping, bool runtime_types);
void cgen_array_literal_data(Generator *g, ArrayLayout *layout, AstNode *value,
    size_t id, bool assignments, size_t *index);
void cgen_ensure_memory_scope(Generator *g);
void cgen_array_declaration(Generator *g, AstNode *n, ExpressionType t);
size_t cgen_indexed_array(Generator *g, AstNode *node, size_t index,
    bool is_unsigned, AggregateStorage *array);
bool cgen_module_result_matches(Generator *g, ModuleInstance *value,
    AstNode *site);
void cgen_module_component_hook(Generator *g, ModuleInstance *instance,
    size_t runtime_value, ValuePlace place);
ModuleInstance *cgen_indexed_module(Generator *g, AstNode *node);
Variable *cgen_indexed_storage(Generator *g, AstNode *node, size_t index,
    bool index_unsigned, AggregateStorage *array);
size_t cgen_indexed_record(Generator *g, AstNode *node, size_t index,
    bool is_unsigned, AggregateStorage *array);
size_t cgen_record_field_view(Generator *g, AggregateStorage *record,
    RecordField *field, AstNode *site);
AggregateStorage *cgen_record_array_field(Generator *g, AstNode *node);
size_t cgen_aggregate_type_constant(Generator *g, AstNode *node, bool *handled);
size_t cgen_array_argument_descriptor(Generator *g, AstNode *node, TypeValue **argument);
Variable *cgen_record_field(Generator *g, AstNode *node);
Variable *cgen_record_storage_field(Generator *g, AggregateStorage *record,
    const char *name, AstNode *site);
Variable *cgen_scalar_target(Generator *g, AstNode *node);
void cgen_aggregate_source_profile(Generator *g, AggregateStorage *source,
    AstNode *site);
void cgen_aggregate_stored_inputs(Generator *g, AggregateStorage *source,
    TypeValue *schema, AstNode *site);
void cgen_dynamic_record_initialize(Generator *g, AggregateStorage *record,
    RecordLayout *layout);
void cgen_record_declaration(Generator *g, AstNode *node, ExpressionType type);
void cgen_define_type(Generator *g, AstNode *type);
void cgen_define_scalar_type(Generator *g, AstNode *syntax, ExpressionType type);
void cgen_type_preconditions(Generator *g, AstNode *syntax);
void cgen_bind_declarations(Generator *g, AstNode *bindings);
AstNode *cgen_aggregate_projection_root(Generator *g, AstNode *node);
void cgen_module_argument_range(Generator *g, Variable *target, size_t value,
    AstNode *site);

void cgen_reference_checking(Generator *g, AstNode *site);
void cgen_reference_declaration(Generator *g, size_t transfer);

#endif
