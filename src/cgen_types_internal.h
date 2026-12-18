#ifndef EUCLID_CGEN_TYPES_INTERNAL_H
#define EUCLID_CGEN_TYPES_INTERNAL_H

/* Shared implementation helpers for structural layouts, scalar profiles,
 * frozen type inputs and record descriptors. Consumers use cgen_types.h. */
#include "cgen_internal.h"

size_t cgen_type_native_size(Generator *g, ExpressionType type);
size_t cgen_type_native_alignment(Generator *g, ExpressionType type);
ScalarBounds *cgen_type_frozen_scalar_bounds(Generator *g, ExpressionType type);
TypeValue *cgen_type_scalar_profile_inputs(Generator *g, Variable *source, AstNode *site);
TypeValue *cgen_type_scalar_argument(TypeValue *values, Symbol *formal);
bool cgen_type_stored_owner_input(const TypeValue *value);
ScalarBounds cgen_type_storage_range_bounds(Generator *g, Variable *value, AstNode *site);
bool cgen_type_record_enclosing_constant(AstNode *node, Scope *scope);
void cgen_type_record_variant_parameters(Generator *g, NodeStack *values, AstNode *variant);
bool cgen_type_implicit_bound(Generator *g, AstNode *n);
DefinitionKey *cgen_type_scalar_definition_key(Generator *g, Symbol *formal);
AstNode *cgen_type_scalar_export_receiver(Generator *g, AstNode *syntax);
bool cgen_type_scalar_export_argument(Generator *g, AstNode *syntax, Symbol *formal);
AstNode cgen_type_scalar_export_selection(AstNode *receiver, Symbol *symbol, SourceSpan span);
bool cgen_type_expression_unsigned(Generator *g, AstNode *root, bool bindings);

#endif
