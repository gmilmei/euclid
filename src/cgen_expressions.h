#ifndef EUCLID_CGEN_EXPRESSIONS_H
#define EUCLID_CGEN_EXPRESSIONS_H

/* Backend-private interface:
 * expression evaluation, set operations, literals and standard I/O. */
#include "cgen_internal.h"

void cgen_literal(Generator *g, ConstantValue value);
size_t cgen_expression_mode(Generator *g, AstNode *root, bool discard);
ScalarResult cgen_expression_value(Generator *g, AstNode *root);
size_t cgen_expression(Generator *g, AstNode *root);
AggregateStorage *cgen_literal_string_array(Generator *g, AstNode *site,
    ConstantValue value);
void cgen_output_call(Generator *g, AstNode *call, Symbol *operation);
void cgen_input_call(Generator *g, AstNode *call, Symbol *operation);

#endif
