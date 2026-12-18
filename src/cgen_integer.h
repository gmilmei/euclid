#ifndef EUCLID_CGEN_INTEGER_H
#define EUCLID_CGEN_INTEGER_H

#include "cgen_internal.h"

typedef struct IntegerScope { struct IntegerSave *values; } IntegerScope;

bool cgen_integer_result_unsigned(Generator *g, AstNode *node, bool left, bool right);
bool cgen_integer_parameter(const Parameter *parameter);
IntegerRepresentation *cgen_integer_arguments(Generator *g, Routine *routine, Argument *arguments, AstNode *site);
bool cgen_same_integer_arguments(IntegerRepresentation *a, IntegerRepresentation *b);
void cgen_free_integer_arguments(IntegerRepresentation *values);
IntegerScope cgen_integer_enter(Generator *g, Routine *routine, IntegerRepresentation *arguments);
void cgen_integer_leave(IntegerScope scope);
bool cgen_integer_profile(Generator *g, Variable *value, AstNode *syntax);

#endif
