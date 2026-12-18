#ifndef EUCLID_SCALAR_STANDARD_H
#define EUCLID_SCALAR_STANDARD_H

#include "semantic.h"
#include "scalar_operations.h"

static inline bool scalar_standard_returns_domain(StandardKind kind)
{
    return kind >= STANDARD_SCALAR_SUCC && kind <= STANDARD_SCALAR_MAX && kind != STANDARD_SCALAR_ORD;
}

static inline bool scalar_standard_uses_domain(StandardKind kind)
{
    return kind >= STANDARD_SCALAR_SUCC && kind <= STANDARD_SCALAR_MAX && kind != STANDARD_SCALAR_VAL;
}

bool scalar_standard_symbol(const Symbol *symbol);
EucScalarOperation scalar_standard_operation(const Symbol *symbol);
AstNode *scalar_standard_callee(AstNode *node);
/* A domain-preserving standard has no written result declaration. */
static inline AstNode *scalar_standard_domain_receiver(AstNode *node)
{
    if (!node || node->kind != AST_APPLY) return NULL;
    Symbol *symbol = node->as.apply.callee->symbol;
    return symbol && scalar_standard_returns_domain(symbol->standard) ? symbol->standard_receiver : NULL;
}
bool semantic_define_scalar_standards(SemanticContext *context);
Symbol *semantic_scalar_standard_member(SemanticContext *context, AstNode *selection);
ExpressionType scalar_standard_type(SemanticContext *context, AstNode *node, bool check);
ConstantValue scalar_standard_constant(AstNode *node, Diagnostics *diagnostics);
ConstantClass scalar_standard_class(AstNode *callee, Diagnostics *diagnostics);
bool scalar_standard_bounds(AstNode *callee, ConstantValue *lower,
    ConstantValue *upper, Diagnostics *diagnostics);
bool scalar_standard_result_bounds(SemanticContext *context, AstNode *node,
    ConstantValue *lower, ConstantValue *upper);
bool scalar_value_bounds(SemanticContext *context, AstNode *node,
    ConstantValue *lower, ConstantValue *upper);
bool scalar_standard_interval(SemanticContext *context, AstNode *node,
    const ConstantValue x[2], const ConstantValue y[2], ConstantValue *lower, ConstantValue *upper);
bool scalar_standard_is_total(SemanticContext *context, AstNode *node);

#endif
