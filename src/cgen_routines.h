#ifndef EUCLID_CGEN_ROUTINES_H
#define EUCLID_CGEN_ROUTINES_H

/* Backend-private interface:
 * routine interfaces, captures, specializations and body emission. */
#include "cgen_internal.h"

bool cgen_scalar_profile_required(Generator *g, ExpressionType type, AstNode *syntax);
bool cgen_scalar_receiver_call(Generator *g, AstNode *receiver);

const ModuleReferenceBinding *cgen_native_binding(Generator *g,
    ModuleInstance *instance, AggregateStorage *array);
Routine *cgen_routine(Generator *g, Symbol *symbol);
Variable *cgen_scalar_result_buffer(Generator *g, Routine *routine,
    AstNode *site, size_t id);
void cgen_scalar_result_views(Generator *g, Routine *routine, Variable *result,
    size_t called);
size_t cgen_shared_capture_id(const Capture *capture);
void cgen_capture_argument(Generator *g, FILE *out,
    ModuleInstance *environment, const char *prefix, size_t id);
void cgen_emit_capture_interface(Generator *g, const Capture *capture,
    ValuePlace place, InterfaceOutput output, ModuleInstance *environment);
int cgen_module_overlap(ModuleInstance *a, ModuleInstance *b);
void cgen_check_value_overlap(Generator *g, ValuePlace a, ValuePlace b,
    AstNode *site, SourceSpan previous, DiagnosticReportSection section, const char *message, const char *note);
AstNode *cgen_module_value_type_syntax(Generator *g, AstNode *value);
bool cgen_record_value_environment(Generator *g, AstNode *value);
Symbol *cgen_module_body_identifier(AstNode *type);
Symbol *cgen_module_type_identifier(AstNode *syntax, Scope *use_scope);
Symbol *cgen_module_original_symbol(Symbol *symbol);
Symbol *cgen_module_context_identifier(ModuleNamespace *module, Symbol *symbol,
    Scope *scope);
Symbol *cgen_module_instance_identifier(Generator *g, AstNode *value,
    Scope *scope);
AstNode *cgen_module_type_argument(AstNode *type, Symbol *formal);
bool cgen_module_manifest_arguments_differ(Generator *g, Symbol *prototype,
    AstNode *expected, AstNode *actual);
void cgen_module_definition_failure(Generator *g, DefinitionKey *key,
    SourceSpan site);
void cgen_module_argument(Generator *g, ExprFrame *frame);
Variable *cgen_reference_argument(Generator *g, ExprFrame *f);
void cgen_emit_module_capture_interface(Generator *g, ModuleInstance *instance,
    InterfaceOutput output, ModuleInstance *environment);
void cgen_emit_parameter_interface(Generator *g, const Parameter *parameter,
    const Argument *actual, InterfaceOutput output);
void cgen_emit_result_interface(Generator *g, Routine *routine,
    AggregateStorage *actual, ModuleInstance *module, Variable *scalar,
    InterfaceOutput output);
void cgen_bind_call_actuals(Generator *g, ExprFrame *frame);
void cgen_emit_argument_snapshot(Generator *g, AggregateStorage *formal,
    Argument *argument, AstNode *site);
void cgen_array_argument(Generator *g, ExprFrame *f);
bool cgen_routine_copied_import(Generator *g, Routine *routine, AstNode *site);
bool cgen_routine_checks_invariant(Generator *g, Routine *routine);
bool cgen_routine_needs_location(Generator *g, Routine *routine);
void cgen_signature(Generator *g, Routine *r);
const ModuleReferenceBinding *cgen_reference_context_array(ModuleReferenceContext *context,
    AggregateStorage *array);
const ModuleReferenceBinding *cgen_reference_context_binding(ModuleReferenceContext *context,
    ModuleInstance *instance);
ModuleReferenceBinding cgen_reference_binding(Generator *g,
    ModuleInstance *instance);
bool cgen_same_reference_binding(ModuleReferenceBinding a,
    ModuleReferenceBinding b);
ModuleReferenceBinding cgen_array_reference_binding(Generator *g,
    AggregateStorage *array);
void cgen_set_array_element(AggregateStorage *array, ExpressionType element);
size_t cgen_routine_call_variant(Generator *g, Routine *r, Argument *arguments,
    AstNode *site, ModuleInstance *receiver, AggregateStorage *result);
size_t cgen_converter_routine_address(Generator *g, AstNode *call);
void cgen_register_routine(Generator *g, AstNode *n);
void cgen_collect_routines(Generator *g, AstNode *root);
Routine *cgen_storage_owner(Generator *g, Symbol *symbol);
bool cgen_retain_capture(Generator *g, ModuleNamespace *module, Symbol *symbol,
    bool writable);
bool cgen_retain_module_capture(Generator *g, ModuleNamespace *module,
    ModuleInstance *instance);
void cgen_prepare_capture_storage(Generator *g, Capture *c);
void cgen_prepare_scalar_binding_bounds(Generator *g);
bool cgen_native_borrowed_input(Symbol *symbol);
void cgen_prepare_captures(Generator *g);
void cgen_captured_storage(Generator *g);
void cgen_prepare_routine_array_bindings(Generator *g, Routine *owner);
void cgen_emit_routines(Generator *g);

#endif
