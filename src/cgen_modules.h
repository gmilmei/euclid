#ifndef EUCLID_CGEN_MODULES_H
#define EUCLID_CGEN_MODULES_H

/* Backend-private interface:
 * module frames, receiver views, value operations and lifetime. */
#include "cgen_internal.h"

ModulePlace cgen_module_place(Generator *g, ModuleInstance *instance);
bool cgen_fixed_entry(Generator *g, ModuleNamespace *module);
ModuleNamespace *cgen_array_module_namespace(Generator *g, ExpressionType type);
void cgen_module_field(Generator *g, Variable *v, const char *prefix);
ModuleNamespace *cgen_module_namespace(Generator *g, AstNode *type);
ModuleNamespace *cgen_module_for_scope(Generator *g, Scope *scope);
bool cgen_module_exports(ModuleNamespace *module, Symbol *symbol);
ModuleNamespace *cgen_enclosing_module(Generator *g, Scope *scope);
ModuleNamespace *cgen_module_self_namespace(Generator *g, Symbol *symbol);
ModuleInstance *cgen_module_instance(Generator *g, Symbol *symbol);
ModuleInstance *cgen_module_by_id(Generator *g, size_t id);
void cgen_module_pointer(Generator *g, ModuleInstance *instance);
void cgen_module_reference_hook(Generator *g, ModuleInstance *instance);
void cgen_prepared_module_hook(Generator *g, ModuleInstance *instance,
    size_t id);
size_t cgen_prepare_module_reference_hook(Generator *g,
    ModuleInstance *instance, ModuleInstance *storage, size_t *index);
bool cgen_add_receiver(Generator *g, ReceiverCapture **captures,
    ModuleNamespace *module, AstNode *site);
bool cgen_require_receiver(Generator *g, Routine *r, ModuleNamespace *module);
void cgen_receiver_environment(Generator *g, Routine *r);
ModuleInstance *cgen_module_field_receiver(Generator *g, ModuleInstance *field,
    ModuleInstance *receiver, ModuleFieldKind kind, AstNode *site);
ModuleInstance *cgen_module_import_receiver(Generator *g, Routine *routine,
    AstNode *callee, Symbol *symbol);
bool cgen_module_saves_receiver(ModuleNamespace *module,
    ModuleNamespace *required);
CallBinding *cgen_module_constant_binding(Generator *g, AstNode *node);
Symbol *cgen_module_selected_symbol(Generator *g, AstNode *node);
AstNode *cgen_module_expression_node(Generator *g, AstNode *node);
ModuleInstance *cgen_module_self_view(Generator *g, ModuleNamespace *module,
    ModuleReferenceContext *context, AstNode *site);
ModuleInstance *cgen_module_receiver(Generator *g, AstNode *node);
void cgen_module_call_receiver(Generator *g, Routine *r, AstNode *callee,
    ModuleInstance *receiver);
Variable *cgen_module_formal_variable(Generator *g, ModuleNamespace *module,
    Symbol *symbol);
AstNode *cgen_definition_constant(Generator *g, Symbol *symbol);
Variable *cgen_definition_variable(Generator *g, Symbol *symbol);
Variable *cgen_selected_variable(Generator *g, AstNode *node);
AggregateStorage *cgen_module_aggregate_value(Generator *g, AstNode *node,
    AggregateStorage *field);
void cgen_check_reference_overlap(Generator *g, ReferencePlace actual,
    ReferencePlace other, AstNode *site, SourceSpan previous, DiagnosticReportSection section,
    const char *message, const char *note);
bool cgen_module_operation_visible(AstNode *syntax, Scope *use_scope,
    const char *operation);
DiagnosticReportSection cgen_module_export_report_section(AstNode *syntax, Scope *use_scope);
DiagnosticReportSection cgen_module_instance_report_section(Generator *g, AstNode *node,
    DiagnosticReportSection section);
DiagnosticReportSection cgen_module_identity_report_section(Symbol *left, Symbol *right);
ModuleNamespace *cgen_module_identity_owner(Generator *g, Symbol *prototype);
ModuleNamespace *cgen_module_contract_context(Generator *g, ModuleNamespace *module, Symbol *formal);
Symbol *cgen_module_namespace_identifier(ModuleNamespace *module,
    Scope *use_scope);
void cgen_bind_type_argument_recipes(Generator *g, Routine *callee,
    AstNode *value);
void cgen_bind_module_implicit_arguments(Generator *g, ModuleNamespace *expected,
    ModuleNamespace *provided, AstNode *actual);
void cgen_module_argument_preconditions(Generator *g, ModuleNamespace *context,
    Symbol *prototype, const ModuleTypeOperand *operand,
    ModuleInstance *actual, AstNode *site);
size_t cgen_module_definition_value(Generator *g, DefinitionKey *key,
    AstNode *receiver);
bool cgen_module_value_context(Generator *g, Symbol *prototype, Symbol *other,
    const ModuleTypeOperand *left, const ModuleTypeOperand *right,
    AstNode *site, ModuleNamespace *a, ModuleNamespace *b,
    ValueTransferMode mode, size_t depth);
size_t cgen_module_comparison(Generator *g, AstNode *node);
void cgen_module_call_owner_check(Generator *g, Routine *r,
    ModuleInstance *receiver, AstNode *site);
ModuleInstance *cgen_module_stored_type_source(Generator *g,
    AggregateStorage *array, AstNode *site);
ModuleInstance *cgen_module_component_source(Generator *g, AstNode *syntax);
void cgen_module_array_argument_type(Generator *g, ExprFrame *frame,
    AggregateStorage *source);
void cgen_module_array_constant_type(Generator *g, ArrayLayout *layout,
    AggregateStorage *source, AggregateStorage *type_source, AstNode *site);
void cgen_module_array_copy(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site, bool borrowed);
size_t cgen_module_array_comparison(Generator *g, AggregateStorage *left,
    AggregateStorage *right, AstNode *site);
void cgen_module_assign(Generator *g, AstNode *node, bool borrow_source);
AggregateStorage *cgen_prepare_module_aggregate(Generator *g,
    ModuleNamespace *module, AstNode *name, AstNode *syntax,
    ExpressionType type);
ModuleBindingOwner *cgen_prepare_module_binding_owner(Generator *g,
    ModuleNamespace *module, AstNode *binding, AstNode *declaration,
    Symbol *symbol);
void cgen_prepare_module_binding(Generator *g, ModuleNamespace *module,
    AstNode *b, bool instantiated);
bool cgen_add_module_capture(Generator *g, Routine *r, ModuleInstance *instance);
void cgen_module_action(Generator *g, ModuleNamespace *module,
    ModuleAction *action, AstNode *syntax, const char *name);
void cgen_prepare_invariant(Generator *g, ModuleNamespace *module);
ModuleReferenceContext *cgen_prepare_reference_context(Generator *g,
    ModuleInstance *instance, SourceSpan span);
size_t cgen_module_write_check(Generator *g, ModuleNamespace *module,
    ModuleInstance *instance);
void cgen_module_environment(Generator *g, ModuleNamespace *module,
    ModuleEnvironmentMode mode);
void cgen_module_constructor_inputs(Generator *g, ModuleNamespace *module);
void cgen_routine_invariant_call(Generator *g, Routine *r, bool entry);
bool cgen_module_has_components(Generator *g, ModuleNamespace *module);
void cgen_prepare_module_contracts(Generator *g);
void cgen_module_layout(Generator *g, ModuleNamespace *m, AstNode *site);
bool cgen_module_storage(Symbol *symbol);
void cgen_module_initialize(Generator *g, ModuleNamespace *module,
    ModuleInstance *instance, SourceSpan site, size_t origin);
void cgen_module_prepare_external(Generator *g, ModuleInstance *instance,
    SourceSpan site);
void cgen_module_activate_external(Generator *g, ModuleInstance *instance);
AggregateStorage *cgen_module_external_aggregate(Generator *g,
    ModuleInstance *instance, AstNode *name, size_t descriptor,
    ArrayLayout *bounds, TypeValue *types, AstNode *site);
void cgen_module_external_aggregate_binding(Generator *g, ModuleInstance *instance,
    AstNode *name, size_t value, ArrayLayout *bounds, TypeValue *types, AstNode *site);
void cgen_module_external_memory(Generator *g, ModuleInstance *instance,
    AstNode *site);
void cgen_begin_reference_transfer(Generator *g, size_t *transfer);
void cgen_module_array_references(Generator *g, AggregateStorage *array,
    size_t transfer, bool add, SourceSpan site, size_t depth);
void cgen_module_value_references(Generator *g, ModuleInstance *instance,
    size_t transfer, bool add, SourceSpan site, size_t depth);
void cgen_release_owned_module(Generator *g, ModuleInstance *value,
    SourceSpan site);
void cgen_register_module_snapshot(Generator *g, ModuleInstance *value,
    AstNode *site);
void cgen_register_module_array_cleanup(Generator *g, AggregateStorage *value,
    AstNode *site, bool snapshot);
bool cgen_check_owned_module_contexts(Generator *g, ModuleNamespace *module,
    AstNode *site, size_t depth);
void cgen_module_finalize(Generator *g, ModuleNamespace *module,
    ModuleInstance *instance, SourceSpan site);
void cgen_module_array_initialize(Generator *g, AggregateStorage *array);
void cgen_module_array_finalize(Generator *g, AggregateStorage *array,
    SourceSpan site);
void cgen_module_finalize_components(Generator *g, ModuleNamespace *module);
void cgen_module_declaration(Generator *g, AstNode *node);
size_t cgen_module_result_buffer(Generator *g, Routine *routine, AstNode *site);
void cgen_prepare_native_module(Generator *g, ModuleNamespace *module);
void cgen_prepare_native_array_modules(Generator *g);
ModuleInstance *cgen_module_measure_context(Generator *g, ExpressionType type,
    AstNode *site);
size_t cgen_native_module_type(Generator *g, ModuleNamespace *module,
    AstNode *site);
void cgen_module_result_ready(Generator *g, AstNode *target, AstNode *site,
    size_t depth);
void cgen_module_result_finish(Generator *g, Routine *routine);
void cgen_module_result_storage(Generator *g, ModuleNamespace *module);
bool cgen_module_result_captures(Generator *g, ModuleNamespace *module,
    size_t depth);
unsigned cgen_module_helper_features(const ModuleFreezeRoutine *helper);
void cgen_emit_module_freezer(Generator *g, ModuleFreezeRoutine *f,
    unsigned pending);
void cgen_module_snapshot_value(Generator *g, ModuleInstance *to,
    AstNode *target, AstNode *source, AstNode *site, bool global,
    const char *phase);
void cgen_module_array_snapshot(Generator *g, AggregateStorage *target,
    AggregateStorage *source, AstNode *site);
void cgen_module_array_snapshot_finish(Generator *g, AggregateStorage *array,
    AstNode *site, const char *phase);
void cgen_module_array_result_environment(Generator *g,
    AggregateStorage *array, AstNode *site, size_t owner);
void cgen_emit_native_module(Generator *g, ModuleFreezeRoutine *f);
void cgen_preserve_module_array_binding(Generator *g, AggregateStorage *value,
    AstNode *site);
void cgen_module_argument_snapshot(Generator *g, ExprFrame *frame,
    Argument *argument);
void cgen_module_constant(Generator *g, AstNode *node);
void cgen_module_layout_fields(Generator *g, ModuleNamespace *module);

#endif
