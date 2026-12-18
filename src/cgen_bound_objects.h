#ifndef EUCLID_CGEN_BOUND_OBJECTS_H
#define EUCLID_CGEN_BOUND_OBJECTS_H

#include "cgen_internal.h"

void cgen_prepare_bound_counters(Generator *g);
AstNode *cgen_bound_counter_expression(Generator *g, AstNode *property);
void cgen_bound_counter_begin(Generator *g, AstNode *binding);
void cgen_bound_counter_object(Generator *g, AstNode *object, size_t pointer);
void cgen_bound_counter_case(Generator *g, AstNode *binding, AggregateStorage *source);
void cgen_bound_counter_bind(Generator *g, AstNode *binding, ReferencePlace place);
void cgen_bound_counters_dispose(Generator *g);

#endif
