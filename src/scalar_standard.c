#include "type_access.h"
#include "scalar_standard.h"
#include "set_values.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

bool scalar_standard_symbol(const Symbol *symbol)
{
    return symbol && symbol->standard >= STANDARD_SCALAR_ABS && symbol->standard <= STANDARD_SCALAR_MAX;
}

EucScalarOperation scalar_standard_operation(const Symbol *symbol)
{
    return (EucScalarOperation)(symbol->standard - STANDARD_SCALAR_ABS);
}

static DiagnosticReportSection function_report_section(const Symbol *symbol)
{
    return symbol->standard_receiver ? REPORT_ENUMERATED_TYPES : REPORT_STANDARD_SIMPLE_TYPES;
}

AstNode *scalar_standard_callee(AstNode *node)
{
    AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
    return scalar_standard_symbol(callee->symbol) ? callee : NULL;
}

static AstNode *allocate(SemanticContext *c, AstKind kind, SourceSpan span)
{
    AstNode *n = calloc(1, sizeof(*n));
    if (!n) {
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, span, "out of memory while defining scalar standards");
        return NULL;
    }
    n->kind = kind; n->scope = c->current; n->span = span;
    n->next_allocated = c->ast.nodes; c->ast.nodes = n;
    return n;
}

static Symbol *declare(SemanticContext *c, const char *name, StandardKind kind,
    AstNode *receiver, SourceSpan span, AstNode *value)
{
    AstNode *decl = allocate(c, value ? AST_CONST_DECL : AST_FUNCTION_DECL, span);
    AstNode *id = allocate(c, AST_NAME, span);
    if (!decl || !id) return NULL;
    size_t length = strlen(name);
    id->as.text.data = malloc(length + 1);
    if (!id->as.text.data) {
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, span, "out of memory while defining scalar standards");
        return NULL;
    }
    memcpy(id->as.text.data, name, length + 1); id->as.text.length = length;
    Token token = {.kind = TOKEN_IDENTIFIER, .text = name, .length = length, .span = span};
    Symbol *symbol = semantic_declare(c, &token, value ? SYMBOL_CONSTANT : SYMBOL_FUNCTION);
    if (!symbol) return NULL;
    symbol->standard = kind; symbol->standard_receiver = receiver;
    symbol->declaration = symbol->definition = decl;
    decl->flags = AST_FLAG_PERVASIVE | AST_FLAG_DECLARATION;
    decl->symbol = id->symbol = symbol; decl->as.declaration.names = id;
    decl->as.declaration.value = value;
    return symbol;
}

bool semantic_define_scalar_standards(SemanticContext *c)
{
    return declare(c, "Abs", STANDARD_SCALAR_ABS, NULL, (SourceSpan){0}, NULL) &&
        declare(c, "Odd", STANDARD_SCALAR_ODD, NULL, (SourceSpan){0}, NULL) &&
        declare(c, "Chr", STANDARD_SCALAR_CHR, NULL, (SourceSpan){0}, NULL);
}

Symbol *semantic_scalar_standard_member(SemanticContext *c, AstNode *selection)
{
    static const char *const names[] = {"Succ", "Pred", "Ord", "Val", "Min", "Max"};
    const char *name = selection->as.select.field;
    size_t index = 0;
    while (index < sizeof names / sizeof *names && strcmp(name, names[index])) index++;
    bool bound = !strcmp(name, "first") || !strcmp(name, "last");
    if (!bound && index == sizeof names / sizeof *names) return NULL;
    AstNode *receiver = selection->as.select.base;
    ExpressionType type = semantic_expression_type(c, receiver);
    if (type.kind == TYPE_UNKNOWN || type.kind == TYPE_ERROR || type.kind == TYPE_OTHER) return NULL;
    if (type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM || (type.kind == TYPE_INTEGER && !type.range)) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, selection->as.select.field_span,
            type.kind == TYPE_REAL ? REPORT_NONE :
                type.kind == TYPE_INTEGER ? REPORT_STANDARD_SIMPLE_TYPES : REPORT_ENUMERATED_TYPES,
            "scalar standard component '%s' requires a finite simple type", name);
        return NULL;
    }
    if (bound && (type.range || (type.kind != TYPE_BOOLEAN && type.kind != TYPE_CHAR))) return NULL;
    Scope *outer = c->current;
    Scope *scope = semantic_push_scope(c, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = selection->scope;
    AstNode *value = NULL;
    if (bound) {
        value = allocate(c, type.kind == TYPE_BOOLEAN ? AST_NAME : AST_LITERAL, selection->span);
        if (value && type.kind == TYPE_BOOLEAN) {
            const char *boolean = !strcmp(name, "last") ? "true" : "false";
            value->symbol = (Symbol *)scope_find_local(c->predefined, boolean, strlen(boolean));
            value->as.text.length = strlen(boolean);
            value->as.text.data = malloc(value->as.text.length + 1);
            if (value->as.text.data) memcpy(value->as.text.data, boolean, value->as.text.length + 1);
        } else if (value) {
            unsigned char bytes[4];
            size_t count = euc_utf8_encode(!strcmp(name, "last") ? UINT32_C(0x10ffff) : 0, bytes);
            value->as.literal.kind = TOKEN_CHARACTER;
            value->as.literal.length = count + 1;
            value->as.literal.text = malloc(count + 2);
            if (value->as.literal.text) {
                value->as.literal.text[0] = '$'; memcpy(value->as.literal.text + 1, bytes, count);
                value->as.literal.text[count + 1] = 0;
            }
        }
        if (value && !(type.kind == TYPE_BOOLEAN ? value->as.text.data : value->as.literal.text)) {
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, selection->span, "out of memory while defining scalar bounds");
            value = NULL;
        }
    }
    Symbol *result = bound && !value ? NULL : declare(c, name,
        bound ? STANDARD_COMPONENT : (StandardKind)(STANDARD_SCALAR_SUCC + index), receiver, selection->span, value);
    if (result) scope->owner = result->declaration;
    c->current = outer;
    return result;
}

ExpressionType scalar_standard_type(SemanticContext *c, AstNode *node, bool check)
{
    AstNode *callee = scalar_standard_callee(node);
    if (!callee) return (ExpressionType){.kind = TYPE_UNKNOWN};
    Symbol *symbol = callee->symbol;
    EucScalarOperation op = scalar_standard_operation(symbol);
    ExpressionType domain = symbol->standard_receiver ? semantic_expression_type(c, symbol->standard_receiver) :
        (ExpressionType){.kind = op == EUC_SCALAR_CHR ? TYPE_CHAR : TYPE_INTEGER};
    domain.denotes_type = false;
    ExpressionType result = domain;
    if (op == EUC_SCALAR_ODD) result = (ExpressionType){.kind = TYPE_BOOLEAN};
    if (op == EUC_SCALAR_ABS || op == EUC_SCALAR_ORD) result = (ExpressionType){.kind = TYPE_INTEGER};
    if (!check) return result;
    AstNode *actual = node->kind == AST_APPLY ? node->as.apply.arguments : NULL;
    size_t count = 0, expected = op == EUC_SCALAR_MIN || op == EUC_SCALAR_MAX ? 2 : 1;
    for (AstNode *a = actual; a; a = a->next) count++;
    if (count != expected) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, node->span,
            function_report_section(symbol),
            "standard function '%s' expects %zu argument%s, found %zu", symbol->name, expected, expected == 1 ? "" : "s", count);
        return (ExpressionType){.kind = TYPE_ERROR};
    }
    ExpressionType argument = op == EUC_SCALAR_VAL || op == EUC_SCALAR_CHR ?
        (ExpressionType){.kind = TYPE_INTEGER} : domain;
    for (size_t i = 1; actual; actual = actual->next, i++) {
        ExpressionType t = semantic_expression_type(c, actual);
        if (t.kind == TYPE_ERROR || t.kind == TYPE_UNKNOWN) continue;
        if (t.denotes_type || t.kind != argument.kind ||
            (t.kind == TYPE_ENUM && !semantic_enum_equal(t.identity, argument.identity))) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, actual->span,
                t.kind == TYPE_REAL ? REPORT_NONE : function_report_section(symbol),
                "argument %zu of standard function '%s' requires %s %s value", i, symbol->name,
                argument.kind == TYPE_INTEGER || argument.kind == TYPE_ENUM ? "an" : "a", expression_type_name(argument));
            result.kind = TYPE_ERROR;
        }
    }
    return result;
}

bool scalar_standard_bounds(AstNode *callee, ConstantValue *lower,
    ConstantValue *upper, Diagnostics *diagnostics)
{
    EucScalarOperation op = scalar_standard_operation(callee->symbol);
    if (op == EUC_SCALAR_CHR) {
        *lower = (ConstantValue){.kind = CONSTANT_CHAR};
        *upper = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = UINT64_C(0x10ffff)};
        return true;
    }
    AstNode *receiver = callee->symbol->standard_receiver;
    if (!receiver) return false;
    ExpressionType t = receiver->expression_type;
    AstNode copy = *receiver;
    if (t.range) return constant_simple_bounds(t.range, lower, upper, diagnostics);
    if (t.kind == TYPE_BOOLEAN || t.kind == TYPE_CHAR) {
        ConstantKind kind = t.kind == TYPE_BOOLEAN ? CONSTANT_BOOLEAN : CONSTANT_CHAR;
        *lower = (ConstantValue){.kind = kind};
        *upper = (ConstantValue){.kind = kind, .boolean = t.kind == TYPE_BOOLEAN,
            .magnitude = t.kind == TYPE_CHAR ? UINT64_C(0x10ffff) : 0};
        return true;
    }
    if (t.kind == TYPE_ENUM && t.identity) return constant_simple_bounds(t.identity, lower, upper, diagnostics);
    if (!copy.symbol || copy.symbol->kind != SYMBOL_TYPE) {
        AstNode *decl = copy.symbol ? copy.symbol->declaration : NULL;
        if (decl && (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL || decl->kind == AST_PARAMETER))
            receiver = decl->as.declaration.type;
    }
    return receiver && constant_simple_bounds(receiver, lower, upper, diagnostics);
}

ConstantClass scalar_standard_class(AstNode *callee, Diagnostics *diagnostics)
{
    EucScalarOperation op = scalar_standard_operation(callee->symbol);
    if (op <= EUC_SCALAR_CHR) return CONSTANT_CLASS_MANIFEST;
    AstNode *receiver = callee->symbol->standard_receiver;
    if (!receiver) return CONSTANT_CLASS_UNKNOWN;
    /* Applying a domain also evaluates its contract. Manifest bounds do not
     * make an intrinsic manifest when that new contract needs runtime input. */
    if (receiver->kind == AST_APPLY)
        for (AstNode *pre = receiver->type_preconditions; pre; pre = pre->next)
            if (constant_classify(pre->as.assertion.condition, diagnostics) != CONSTANT_CLASS_MANIFEST)
                return CONSTANT_CLASS_FIXED;
    if (receiver->expression_type.range) return constant_classify(receiver->expression_type.range, diagnostics);
    ConstantValue lower, upper;
    return scalar_standard_bounds(callee, &lower, &upper, diagnostics) ? CONSTANT_CLASS_MANIFEST : CONSTANT_CLASS_FIXED;
}

static EucScalarWord word(ConstantValue value)
{
    return (EucScalarWord){value.kind == CONSTANT_BOOLEAN ? value.boolean : value.magnitude, value.negative};
}

/* Bound valid results without evaluating arguments or user routines. */
bool scalar_standard_result_bounds(SemanticContext *context, AstNode *node,
    ConstantValue *lower, ConstantValue *upper)
{
    AstNode *callee = scalar_standard_callee(node);
    if (!callee || node->kind != AST_APPLY) return false;
    EucScalarOperation operation = scalar_standard_operation(callee->symbol);
    if (operation == EUC_SCALAR_ODD) {
        *lower = (ConstantValue){.kind = CONSTANT_BOOLEAN};
        *upper = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
        return true;
    }
    if (operation == EUC_SCALAR_ABS) {
        AstNode *argument = node->as.apply.arguments;
        ExpressionType type = argument ? semantic_expression_type(context, argument) : (ExpressionType){0};
        ConstantValue low, high;
        if (!type.range || !constant_simple_bounds(type.range, &low, &high, &context->diagnostics)) return false;
        *lower = (ConstantValue){.kind = CONSTANT_INTEGER};
        *upper = (ConstantValue){.kind = CONSTANT_INTEGER,
            .magnitude = low.magnitude > high.magnitude ? low.magnitude : high.magnitude};
        return true;
    }
    if (!scalar_standard_bounds(callee, lower, upper, &context->diagnostics)) return false;
    if (operation == EUC_SCALAR_ORD) {
        EucScalarResult result = euc_scalar_evaluate(operation, word(*upper), word(*upper),
            word(*lower), word(*upper), lower->kind == CONSTANT_CHAR);
        if (result.error) return false;
        *lower = (ConstantValue){.kind = CONSTANT_INTEGER};
        *upper = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = result.value.magnitude};
    }
    return true;
}

/* Use known leaves and declared domains, never execute an argument call. */
bool scalar_value_bounds(SemanticContext *context, AstNode *node,
    ConstantValue *lower, ConstantValue *upper)
{
    ExpressionType type = semantic_expression_type(context, node);
    if (type.denotes_type || type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM) return false;
    bool leaf = node->kind == AST_LITERAL ||
        (node->symbol && node->symbol->kind == SYMBOL_ENUM_VALUE) ||
        ((node->kind == AST_NAME || node->kind == AST_SELECT) &&
            constant_classify(node, &context->diagnostics) == CONSTANT_CLASS_MANIFEST);
    if (leaf) {
        *lower = *upper = constant_evaluate(node, &context->diagnostics);
        int order;
        return constant_compare(*lower, *upper, &order);
    }
    if (type.range) {
        if (constant_classify(type.range->as.range.lower, &context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
            constant_classify(type.range->as.range.upper, &context->diagnostics) != CONSTANT_CLASS_MANIFEST) return false;
        return constant_simple_bounds(type.range, lower, upper, &context->diagnostics);
    }
    if (type.kind == TYPE_ENUM) return constant_simple_bounds(type.identity, lower, upper, &context->diagnostics);
    if (type.kind == TYPE_BOOLEAN || type.kind == TYPE_CHAR) {
        const char *name = type.kind == TYPE_BOOLEAN ? "Boolean" : "Char";
        AstNode domain = {.kind = AST_NAME,
            .symbol = (Symbol *)scope_find_local(context->predefined, name, strlen(name))};
        return constant_simple_bounds(&domain, lower, upper, &context->diagnostics);
    }
    return scalar_standard_result_bounds(context, node, lower, upper);
}

static ConstantValue scalar_result(EucScalarOperation operation, ConstantValue domain,
    EucScalarWord value)
{
    ConstantValue result = operation == EUC_SCALAR_ABS || operation == EUC_SCALAR_ORD ?
        (ConstantValue){.kind = CONSTANT_INTEGER} : operation == EUC_SCALAR_ODD ?
        (ConstantValue){.kind = CONSTANT_BOOLEAN} : domain;
    result.magnitude = value.magnitude; result.negative = value.negative;
    if (result.kind == CONSTANT_BOOLEAN) result.boolean = value.magnitude != 0;
    return result;
}

/* Standards are monotone in each input except Abs and Odd. Their special
 * interior extrema are handled explicitly, using the same scalar kernel. */
bool scalar_standard_interval(SemanticContext *context, AstNode *node,
    const ConstantValue x[2], const ConstantValue y[2], ConstantValue *lower, ConstantValue *upper)
{
    AstNode *callee = scalar_standard_callee(node);
    if (!callee || node->kind != AST_APPLY) return false;
    EucScalarOperation operation = scalar_standard_operation(callee->symbol);
    ConstantValue lo = {0}, hi = {0};
    if (operation > EUC_SCALAR_ODD &&
        !scalar_standard_bounds(callee, &lo, &hi, &context->diagnostics)) return false;
    ConstantKind expected = operation <= EUC_SCALAR_CHR || operation == EUC_SCALAR_VAL ?
        CONSTANT_INTEGER : lo.kind;
    int order;
    if (!constant_compare(x[0], x[1], &order) || order > 0 ||
        !constant_compare(y[0], y[1], &order) || order > 0) return false;
    for (size_t a = 0; a < 2; a++)
        for (size_t b = 0; b < 2; b++) {
            if (x[a].kind != expected || y[b].kind != expected ||
                (expected == CONSTANT_ENUM &&
                 (!semantic_enum_equal(x[a].enum_type, lo.enum_type) || !semantic_enum_equal(y[b].enum_type, lo.enum_type)))) return false;
            EucScalarResult value = euc_scalar_evaluate(operation, word(x[a]), word(y[b]),
                word(lo), word(hi), lo.kind == CONSTANT_CHAR);
            if (value.error) return false;
            ConstantValue result = scalar_result(operation, lo, value.value);
            if (!a && !b) { *lower = *upper = result; continue; }
            if (!constant_compare(result, *lower, &order)) return false;
            if (order < 0) *lower = result;
            if (!constant_compare(result, *upper, &order)) return false;
            if (order > 0) *upper = result;
        }
    if (operation == EUC_SCALAR_ABS && x[0].negative && !x[1].negative)
        *lower = (ConstantValue){.kind = CONSTANT_INTEGER};
    if (operation == EUC_SCALAR_ODD && !constant_equal(x[0], x[1])) {
        *lower = (ConstantValue){.kind = CONSTANT_BOOLEAN};
        *upper = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    }
    return true;
}

/* Child expressions still require their own execution-safety proof. */
bool scalar_standard_is_total(SemanticContext *context, AstNode *node)
{
    AstNode *callee = scalar_standard_callee(node);
    if (!callee || node->kind != AST_APPLY) return false;
    EucScalarOperation operation = scalar_standard_operation(callee->symbol);
    AstNode *first = node->as.apply.arguments;
    bool pair = operation == EUC_SCALAR_MIN || operation == EUC_SCALAR_MAX;
    if (!first || (pair ? !first->next || first->next->next : first->next != NULL)) return false;
    if (operation <= EUC_SCALAR_ODD) return true;
    ConstantValue x[2], y[2], lower, upper;
    if (!scalar_value_bounds(context, first, &x[0], &x[1])) return false;
    if (pair) {
        if (!scalar_value_bounds(context, first->next, &y[0], &y[1])) return false;
    } else { y[0] = x[0]; y[1] = x[1]; }
    return scalar_standard_interval(context, node, x, y, &lower, &upper);
}

ConstantValue scalar_standard_constant(AstNode *node, Diagnostics *diagnostics)
{
    AstNode *callee = scalar_standard_callee(node);
    AstNode *a = node->kind == AST_APPLY ? node->as.apply.arguments : NULL;
    if (!callee || !a) return (ConstantValue){0};
    if (scalar_standard_class(callee, diagnostics) != CONSTANT_CLASS_MANIFEST) return (ConstantValue){0};
    EucScalarOperation op = scalar_standard_operation(callee->symbol);
    bool pair = op == EUC_SCALAR_MIN || op == EUC_SCALAR_MAX;
    if ((pair && (!a->next || a->next->next)) || (!pair && a->next)) return (ConstantValue){0};
    ConstantValue x = a->constant, y = pair ? a->next->constant : x;
    if (x.kind == CONSTANT_ERROR || y.kind == CONSTANT_ERROR) return (ConstantValue){.kind = CONSTANT_ERROR};
    if (x.kind == CONSTANT_UNKNOWN || y.kind == CONSTANT_UNKNOWN) return (ConstantValue){0};
    ConstantValue lo = {0}, hi = {0};
    if (op > EUC_SCALAR_ODD && !scalar_standard_bounds(callee, &lo, &hi, diagnostics)) return (ConstantValue){0};
    ConstantKind expected = op <= EUC_SCALAR_CHR || op == EUC_SCALAR_VAL ? CONSTANT_INTEGER : lo.kind;
    if (x.kind != expected || y.kind != expected ||
        (expected == CONSTANT_ENUM && (!semantic_enum_equal(x.enum_type, lo.enum_type) || !semantic_enum_equal(y.enum_type, lo.enum_type)))) return (ConstantValue){0};
    EucScalarResult value = euc_scalar_evaluate(op, word(x), word(y), word(lo), word(hi), lo.kind == CONSTANT_CHAR);
    if (value.error) {
        /* Character domains are a compiler profile; Ord can also overflow the
         * native carrier. Neither shared failure path implies a Report rule. */
        DiagnosticReportSection section = lo.kind != CONSTANT_CHAR && op != EUC_SCALAR_ORD ?
            function_report_section(callee->symbol) : REPORT_NONE;
        diagnostic_emit_report(diagnostics, DIAGNOSTIC_ERROR, node->span, section,
            "standard function '%s': %s", callee->symbol->name, value.error);
        return (ConstantValue){.kind = CONSTANT_ERROR};
    }
    return scalar_result(op, lo, value.value);
}
