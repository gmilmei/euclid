#ifndef EUCLID_CGEN_BOUNDS_H
#define EUCLID_CGEN_BOUNDS_H

#include "cgen_internal.h"

/* Conservative scalar results; integer arithmetic must fit its emitted word domain. */
bool cgen_scalar_recipe_bounds(Generator *g, AstNode *node,
    ConstantValue *lower, ConstantValue *upper);

#endif
