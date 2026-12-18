#ifndef EUCLID_CGEN_CASE_VALUES_H
#define EUCLID_CGEN_CASE_VALUES_H

#include "cgen_internal.h"

/* Manifest contents only; ordinary value comparison checks language types. */
typedef struct CaseValuePart {
    ConstantValue value;
    TypeKind shape;
    size_t count;
} CaseValuePart;

typedef struct CaseValueKey {
    CaseValuePart *items;
    size_t count, capacity;
} CaseValueKey;

bool cgen_case_value_key(Generator *g, AstNode *node,
    AggregateStorage *storage, CaseValueKey *key);
bool cgen_case_value_equal(const CaseValueKey *left, const CaseValueKey *right);

#endif
