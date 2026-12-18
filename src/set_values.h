#ifndef EUCLID_SET_VALUES_H
#define EUCLID_SET_VALUES_H

#include "ast.h"

typedef struct SetDomain {
    AstNode *type;
    ConstantValue first, last;
    size_t bits, words;
} SetDomain;

bool constant_set_constructor(AstNode *node);
AstNode *constant_set_type(AstNode *node);
ConstantClass constant_simple_class(AstNode *syntax, Diagnostics *diagnostics);
bool constant_simple_bounds(AstNode *syntax, ConstantValue *first,
                            ConstantValue *last, Diagnostics *diagnostics);
bool set_domain(AstNode *type, SetDomain *domain, Diagnostics *diagnostics);
bool set_storage_size(AstNode *type, size_t *size, Diagnostics *diagnostics);
uint64_t set_ordinal(ConstantValue value);
bool constant_set_evaluate(AstNode *node, Diagnostics *diagnostics, ConstantValue *result);

#endif
