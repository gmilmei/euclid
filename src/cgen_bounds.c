#include "cgen_bounds.h"
#include "cgen_types.h"
#include "scalar_standard.h"

static bool fits(ConstantValue value, bool is_unsigned)
{
    if (value.kind != CONSTANT_INTEGER) return false;
    if (value.negative) return !is_unsigned && value.magnitude <= UINT64_C(9223372036854775808);
    return is_unsigned || value.magnitude <= INT64_MAX;
}

/* Evaluate isolated endpoint arithmetic through the existing constant kernel.
 * Failed proof attempts must neither change source caches nor emit errors. */
static ConstantValue endpoint(AstOperator operation, ConstantValue left, ConstantValue right)
{
    AstNode a = {.kind = AST_LITERAL, .constant_state = 2, .constant = left};
    AstNode b = {.kind = AST_LITERAL, .constant_state = 2, .constant = right};
    AstNode expression = operation == AST_NEGATE ?
        (AstNode){.kind = AST_UNARY, .as.unary = {.op = operation, .operand = &a}} :
        (AstNode){.kind = AST_BINARY, .as.binary = {.op = operation, .left = &a, .right = &b}};
    Diagnostics quiet = {0};
    return constant_evaluate(&expression, &quiet);
}

static bool bounds(Generator *g, AstNode *node, ConstantValue *lower,
    ConstantValue *upper, size_t depth)
{
    if (!node || depth > 512) return false;
    ExpressionType type = semantic_expression_type(g->context, node);
    if (type.denotes_type || type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM) return false;
    AstNode *callee = scalar_standard_callee(node);
    if (callee && node->kind == AST_APPLY) {
        AstNode *first = node->as.apply.arguments;
        EucScalarOperation operation = scalar_standard_operation(callee->symbol);
        bool pair = operation == EUC_SCALAR_MIN || operation == EUC_SCALAR_MAX;
        if (!first || (pair ? !first->next || first->next->next : first->next != NULL)) return false;
        ConstantValue x[2], y[2];
        if (!bounds(g, first, &x[0], &x[1], depth + 1)) return false;
        if (pair) {
            if (!bounds(g, first->next, &y[0], &y[1], depth + 1)) return false;
        } else { y[0] = x[0]; y[1] = x[1]; }
        return scalar_standard_interval(g->context, node, x, y, lower, upper);
    }
    bool unary = node->kind == AST_UNARY && node->as.unary.op == AST_NEGATE;
    bool binary = node->kind == AST_BINARY && node->as.binary.op >= AST_ADD && node->as.binary.op <= AST_MODULO;
    if (!unary && !binary) {
        int order;
        return scalar_value_bounds(g->context, node, lower, upper) &&
            constant_compare(*lower, *upper, &order) && order <= 0;
    }
    if (type.kind != TYPE_INTEGER) return false;
    AstOperator operation = unary ? AST_NEGATE : node->as.binary.op;
    ConstantValue x[2], y[2];
    if (!bounds(g, unary ? node->as.unary.operand : node->as.binary.left, &x[0], &x[1], depth + 1)) return false;
    if (unary) { y[0] = y[1] = x[0]; }
    else if (!bounds(g, node->as.binary.right, &y[0], &y[1], depth + 1)) return false;
    bool is_unsigned = cgen_expression_unsigned(g, node);
    if (!unary)
        for (size_t i = 0; i < 2; i++)
            if (!fits(x[i], is_unsigned) || !fits(y[i], is_unsigned)) return false;
    if (operation == AST_DIVIDE || operation == AST_MODULO) {
        ConstantValue zero = {.kind = CONSTANT_INTEGER};
        int first, last;
        if (!constant_compare(y[0], zero, &first) || !constant_compare(y[1], zero, &last) ||
            (first <= 0 && last >= 0)) return false;
    }
    if (operation == AST_MODULO) {
        /* Remainders have interior extrema, so corner sampling is insufficient. */
        uint64_t dividend = x[0].magnitude > x[1].magnitude ? x[0].magnitude : x[1].magnitude;
        uint64_t divisor = y[0].magnitude > y[1].magnitude ? y[0].magnitude : y[1].magnitude;
        uint64_t limit = dividend < divisor - 1 ? dividend : divisor - 1;
        *lower = (ConstantValue){.kind = CONSTANT_INTEGER,
            .magnitude = x[0].negative ? limit : 0, .negative = x[0].negative && limit != 0};
        *upper = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = x[1].negative ? 0 : limit};
        return fits(*lower, is_unsigned) && fits(*upper, is_unsigned);
    }
    bool first = true;
    for (size_t a = 0; a < 2; a++)
        for (size_t b = 0; b < (unary ? 1 : 2); b++) {
            ConstantValue result = endpoint(operation, x[a], y[b]);
            if (!fits(result, is_unsigned)) return false;
            int order;
            if (first) { *lower = *upper = result; first = false; continue; }
            if (!constant_compare(result, *lower, &order)) return false;
            if (order < 0) *lower = result;
            if (!constant_compare(result, *upper, &order)) return false;
            if (order > 0) *upper = result;
        }
    return true;
}

bool cgen_scalar_recipe_bounds(Generator *g, AstNode *node,
    ConstantValue *lower, ConstantValue *upper)
{
    return bounds(g, node, lower, upper, 0);
}
