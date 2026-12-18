#ifndef EUCLID_CGEN_DEFINITIONS_H
#define EUCLID_CGEN_DEFINITIONS_H

/* Backend-private interface:
 * selected definitions, module type environments and preparation. */
#include "cgen_internal.h"

AstNode *cgen_type_component_receiver(AstNode *type, const char *component);
AstNode *cgen_array_index_receiver(AstNode *type);
AstNode *cgen_stored_type_receiver(Generator *g, AstNode *type,
    size_t *components, AstNode **owner);
AstNode *cgen_stored_record_receiver(Generator *g, AstNode *syntax,
    size_t *components, AstNode **owner);
void cgen_stored_layout_source(Generator *g, AstNode *site, ArrayLayout *layout);
AstNode *cgen_projected_type_definition(Generator *g, AstNode *syntax);
AstNode *cgen_module_component_array(Generator *g, AstNode *type);
ModuleNamespace *cgen_module_component_definition(Generator *g, AstNode *type);
AstNode *cgen_module_component_qualifier(Generator *g, AstNode *type);
Variable *cgen_implicit_variable(Generator *g, AstNode *marker);
bool cgen_definition_selected(Generator *g, AstNode *declaration);
void cgen_select_definitions(Generator *g, AstNode *main);
void cgen_collect_module(Generator *g, AstNode *declaration);
void cgen_collect_module_type(Generator *g, AstNode *type, AstNode *declaration);
void cgen_collect_module_domain(Generator *g, AstNode *type, AstNode *declaration);
void cgen_module_definition_qualifier(Generator *g, ModuleNamespace *module);
void cgen_reset_module_definition(Generator *g, ModuleNamespace *module);
AstNode *cgen_module_definition_argument(Generator *g, ModuleNamespace *module,
    Symbol *formal);
AstNode *cgen_module_type_selection(Generator *g, AstNode *syntax);
AstNode *cgen_module_its_type_value(Generator *g, AstNode *syntax);
bool cgen_module_retained_type(Generator *g, AstNode *syntax);
ModuleInstance *cgen_module_type_environment(Generator *g, AstNode *syntax,
    ModuleInstance *environment);
ModuleInstance *cgen_module_type_owner(Generator *g, AstNode *syntax);
Capture *cgen_environment_capture(ModuleNamespace *module, Symbol *symbol);
bool cgen_environment_has_module(Generator *g, ModuleInstance *environment,
    ModuleInstance *instance);
ModuleInstance *cgen_call_environment(Generator *g, Routine *routine,
    AstNode *callee);
bool cgen_module_environment_supplies(Generator *g, ModuleNamespace *module,
    Symbol *symbol);
ModuleInstance *cgen_module_capture_source(Generator *g,
    ModuleNamespace *module, Symbol *symbol);
Symbol *cgen_module_argument_symbol(AstNode *argument);
ModuleNamespace *cgen_definition_context(Generator *g, Routine *routine,
    AstNode *site);
bool cgen_definition_owns(ModuleNamespace *module, Symbol *symbol);
bool cgen_module_definition_supplies(Generator *g, ModuleNamespace *module,
    Symbol *symbol);
bool cgen_module_owner_supplies(Generator *g, ModuleNamespace *module,
    Symbol *symbol);
bool cgen_module_identity_supplies(Generator *g, ModuleNamespace *module,
    Symbol *symbol);
bool cgen_module_receiver_requires_snapshot(Generator *g, AstNode *receiver);
Variable *cgen_prepare_argument_snapshot(Generator *g, Symbol *symbol,
    AstNode *argument, ExpressionType type, bool is_unsigned, Routine *owner,
    bool retain_manifest);
void cgen_prepare_definition_arguments(Generator *g);
Symbol *cgen_module_definition_symbol(ModuleNamespace *module);
bool cgen_module_body_argument(ModuleNamespace *module, Symbol *symbol);
void cgen_prepare_definition_keys(Generator *g);
ModuleNamespace *cgen_module_selected_type(Generator *g, AstNode *syntax,
    ModuleInstance *owner);
ModuleNamespace *cgen_module_receiver_namespace(Generator *g, AstNode *node);
bool cgen_module_saved_receiver(ModuleNamespace *module,
    ModuleInstance *instance);
void cgen_prepare_modules(Generator *g);
void cgen_prepare_definition_plans(Generator *g);
void cgen_argument_binding(Generator *g, Variable *value, AstNode *site);
void cgen_module_application(Generator *g, AstNode *type,
    ModuleInstance *environment, ModuleInstance *owner);
void cgen_bind_module_receiver_arguments(Generator *g, AstNode *type,
    AstNode *receiver, ModuleInstance *caller_environment,
    ModuleInstance *caller_owner, Routine *callee);
void cgen_module_definition_identity(Generator *g, AstNode *declaration);
void cgen_module_definition(Generator *g, AstNode *type, AstNode *site);
bool cgen_type_input_deferred(Generator *g, AstNode *expression);
void cgen_module_precondition(Generator *g, AstNode *pre);
void cgen_type_precondition(Generator *g, AstNode *pre, bool module);

#endif
