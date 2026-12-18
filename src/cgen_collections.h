#ifndef EUCLID_CGEN_COLLECTIONS_H
#define EUCLID_CGEN_COLLECTIONS_H

/* Backend-private interface:
 * collection object operations, zones and argument metadata. */
#include "cgen_internal.h"

/* Includes native module fields as well as ordinary aggregate projections. */
AstNode *cgen_collection_projection_root(Generator *g, AstNode *node);
bool cgen_collection_access_node(Generator *g, AstNode *node);
void cgen_prepare_pointer_collections(Generator *g);
void cgen_prepare_collection_definitions(Generator *g);
void cgen_prepare_collection_closures(Generator *g);
/* Keeps evaluated type inputs bound until the caller restores its scope. */
void cgen_freeze_pointer_collection(Generator *g, AstNode *declaration);
void cgen_pointer_collection_dependencies(Generator *g, AstNode *declaration, NodeStack *nodes);
PointerCollection *cgen_pointer_collection_binding(Generator *g, ExpressionType type);
PointerCollection *cgen_pointer_collection_owner(Generator *g, AstNode *object);
void cgen_pointer_binding_context(Generator *g, PointerCollection *binding);
PointerCollection *cgen_pointer_profile(Generator *g, AstNode *declaration);
bool cgen_pointer_result_context(Generator *g, Routine *routine);
bool cgen_pointer_context_type(Generator *g, ExpressionType type);
bool cgen_pointer_stored_expression(Generator *g, AstNode *node);
size_t cgen_pointer_argument_identity(Generator *g, Parameter *parameter,
    AstNode *source, Variable *storage, size_t identity);
void cgen_bind_pointer_value_collection(Generator *g, AstNode *declaration, size_t collection);
AstNode *cgen_pointer_collection(Generator *g, ExpressionType type);
AstNode *cgen_pointer_collection_site(Generator *g, ExpressionType type,
    AstNode *site, AstNode *selection);
AstNode *cgen_collection_binding_root(Generator *g, AstNode *source);
Variable *cgen_pointer_collection_storage(Generator *g, Variable *pointer,
    ExpressionType type, AstNode *site);
size_t cgen_pointer_array_type(Generator *g, Variable *pointer);
void cgen_pointer_type_identity(Generator *g, Variable *pointer,
    Variable *collection);
Variable *cgen_collection_storage(Generator *g, AstNode *node);
/* Pure emitter; prepare storage before writing the surrounding expression. */
void cgen_collection_address(Generator *g, Variable *collection);
void cgen_check_pointer_value_types(Generator *g, ExpressionType expected,
    AstNode *target, ExpressionType actual, AstNode *source, ExprFrame *frame,
    size_t target_identity, size_t source_identity);
void cgen_check_pointer_types(Generator *g, ExpressionType expected,
    AstNode *target, ExpressionType actual, AstNode *source, ExprFrame *frame);
size_t cgen_collection_object_view(Generator *g, AstNode *node);
size_t cgen_collection_object_input(Generator *g, AstNode *node);
size_t cgen_collection_prototype_index(Generator *g, AstNode *object, Symbol *formal);
TypeValue *cgen_collection_object_values(Generator *g, AstNode *object,
    size_t descriptor);
Variable *cgen_collection_scalar(Generator *g, AstNode *node);
AggregateStorage *cgen_collection_aggregate(Generator *g, AstNode *node);
size_t cgen_collection_index(Generator *g, AstNode *node);
void cgen_collection_zone(Generator *g, Variable *collection, AstNode *zone);
size_t cgen_collection_input_descriptor(Generator *g, AstNode *node);
size_t cgen_collection_input_binding(Generator *g, AstNode *node);
size_t cgen_collection_input(Generator *g, AstNode *node);
/* Retain the completed public and private inputs of an aggregate type. */
TypeValue *cgen_aggregate_profile_values(Generator *g, AstNode *syntax);
void cgen_aggregate_type_profile(Generator *g, AstNode *object, TypeValue *values,
    size_t descriptor, AstNode *site, RecordTypeEmission **memo);
void cgen_collection_definition(Generator *g, Variable *collection,
    AstNode *syntax, AstNode *site);
size_t cgen_pointer_object_type(Generator *g, AstNode *collection,
    Variable *storage, AstNode *site);
void cgen_check_collection_reference(Generator *g, ExprFrame *frame,
    Variable *actual, ScalarTypeEquality equality);
TypeValue *cgen_collection_reference_inputs(Generator *g, Variable *storage,
    AstNode *site);
TypeValue *cgen_collection_inferred_input(Generator *g, Parameter *parameter,
    Symbol *formal, Variable *source, TypeValue *provided);
TypeValue *cgen_collection_parameter_values(Generator *g, AstNode *syntax,
    Routine *owner);
ModuleInstance *cgen_collection_captured_module(Generator *g, AstNode *node);
size_t cgen_collection_captured_value(Generator *g, AstNode *node, bool *is_unsigned);
void cgen_collection_capture_value(Generator *g, AstNode *node, size_t value);
size_t cgen_collection_capture_binding(Generator *g, AstNode *node);
void cgen_collection_capture_constant(Generator *g, AstNode *node, ConstantValue value);
void cgen_collection_call(Generator *g, AstNode *node);
void cgen_collection_inputs_dispose(Generator *g);
bool cgen_collection_condition_guard(Generator *g, AstNode *pre);
size_t cgen_collection_recipe_index(Generator *g, AstNode *object, AstNode *expression);

#endif
