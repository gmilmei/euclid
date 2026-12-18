#include "set_values.h"
#include "node_chain.h"
#include "semantic.h"
#include "set_runtime.h"
#include <stdlib.h>
#include <string.h>

static AstNode *declared_type(AstNode *node)
{
    Symbol *s = node->symbol;
    AstNode *d = s ? (s->definition ? s->definition : s->declaration) : NULL;
    if (!d) return NULL;
    if (d->kind == AST_FUNCTION_DECL) d = s->declaration->as.declaration.result;
    if (!d) return NULL;
    if (d->kind == AST_BINDING || d->kind == AST_DISCRIMINANT) return d->as.binding.value;
    return d->as.declaration.type ? d->as.declaration.type : d->as.declaration.value;
}

AstNode *constant_set_type(AstNode *node)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node)) {
        if (node->kind == AST_SET_TYPE) return node;
        if (node->expression_type_state == 2 && node->expression_type.kind == TYPE_SET)
            return node->expression_type.identity;
        if (node->kind == AST_APPLY) node = node->type_instance ? node->type_instance : node->as.apply.callee;
        else if (node->kind == AST_NAME || node->kind == AST_SELECT) node = declared_type(node);
        else return NULL;
    }
    return NULL;
}

static AstNode *simple_type(AstNode *syntax)
{
    NodeChain syntax_chain = {0};
    while (node_chain_visit(&syntax_chain, syntax)) {
        if (syntax->kind == AST_RANGE || syntax->kind == AST_ENUMERATION) return syntax;
        if (syntax->kind == AST_APPLY && syntax->type_instance) { syntax = syntax->type_instance; continue; }
        Symbol *s = syntax->symbol;
        if (!s || s->kind != SYMBOL_TYPE) return NULL;
        if (s->scope && !s->scope->parent &&
            (!strcmp(s->name, "Boolean") || !strcmp(s->name, "Char"))) return syntax;
        syntax = declared_type(syntax);
    }
    return NULL;
}

ConstantClass constant_simple_class(AstNode *syntax, Diagnostics *diagnostics)
{
    AstNode *type = simple_type(syntax);
    if (!type) return CONSTANT_CLASS_UNKNOWN;
    return type->kind == AST_RANGE ? constant_classify(type, diagnostics) : CONSTANT_CLASS_MANIFEST;
}

bool constant_simple_bounds(AstNode *syntax, ConstantValue *first,
                            ConstantValue *last, Diagnostics *diagnostics)
{
    AstNode *type = simple_type(syntax);
    if (!type) return false;
    if (type->kind == AST_RANGE) {
        *first = constant_evaluate(type->as.range.lower, diagnostics);
        *last = constant_evaluate(type->as.range.upper, diagnostics);
        int order;
        return constant_compare(*first, *last, &order);
    }
    if (type->kind == AST_ENUMERATION) {
        uint64_t count = 0;
        for (AstNode *n = type->as.enumeration.values; n; n = n->next) count++;
        *first = (ConstantValue){.kind = CONSTANT_ENUM, .enum_type = type};
        *last = *first;
        last->magnitude = count ? count - 1 : 0;
        return count != 0;
    }
    bool character = !strcmp(type->symbol->name, "Char");
    *first = (ConstantValue){.kind = character ? CONSTANT_CHAR : CONSTANT_BOOLEAN};
    *last = character ? (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = UINT64_C(0x10ffff)} :
        (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    return true;
}

uint64_t set_ordinal(ConstantValue value)
{
    if (value.kind == CONSTANT_BOOLEAN) return value.boolean;
    if (value.kind == CONSTANT_CHAR && value.magnitude >= UINT64_C(0xe000))
        return value.magnitude - UINT64_C(0x800);
    return value.negative ? UINT64_C(0) - value.magnitude : value.magnitude;
}

bool set_domain(AstNode *type, SetDomain *domain, Diagnostics *diagnostics)
{
    *domain = (SetDomain){.type = type};
    if (!type || type->kind != AST_SET_TYPE ||
        !constant_simple_bounds(type->as.type_form.element, &domain->first, &domain->last, diagnostics)) return false;
    int order;
    if (!constant_compare(domain->first, domain->last, &order)) return false;
    if (order > 0) return true;
    if (domain->first.kind == CONSTANT_INTEGER && domain->first.negative && !domain->last.negative &&
        domain->first.magnitude > UINT64_MAX - domain->last.magnitude) return false;
    uint64_t distance = set_ordinal(domain->last) - set_ordinal(domain->first);
    if (distance == UINT64_MAX || distance >= SIZE_MAX) {
        return false;
    }
    domain->bits = (size_t)distance + 1;
    domain->words = euc_set_word_count(domain->bits);
    return true;
}

/* Native C needs a placeholder word even for an empty set. */
bool set_storage_size(AstNode *type, size_t *size, Diagnostics *diagnostics)
{
    SetDomain domain;
    if (!set_domain(type, &domain, diagnostics)) return false;
    size_t words = domain.words ? domain.words : 1;
    if (words > (size_t)PTRDIFF_MAX / sizeof(uint64_t)) return false;
    *size = words * sizeof(uint64_t);
    return true;
}

static ConstantSet *payload(AstNode *owner, SetDomain domain, Diagnostics *diagnostics)
{
    if (domain.words > (SIZE_MAX - sizeof(ConstantSet)) / sizeof(uint64_t)) return NULL;
    ConstantSet *value = calloc(1, sizeof(*value) + domain.words * sizeof(uint64_t));
    if (!value) {
        diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, owner->span,
            "out of memory while evaluating a set constant");
        return NULL;
    }
    *value = (ConstantSet){.next = owner->set_constants, .type = domain.type, .bits = domain.bits};
    owner->set_constants = value;
    return value;
}

typedef struct SetElement { size_t first, last; bool full, empty; } SetElement;

static bool element(AstNode *node, SetDomain domain, SetElement *result, Diagnostics *diagnostics)
{
    *result = (SetElement){0};
    if (node->kind == AST_ALL) { result->full = true; return true; }
    ConstantValue first, last;
    bool range = node->kind == AST_RANGE || (node->symbol && node->symbol->kind == SYMBOL_TYPE);
    if (range) {
        if (!constant_simple_bounds(node, &first, &last, diagnostics)) return false;
    } else first = last = constant_evaluate(node, diagnostics);
    int order, lo, hi;
    if (!constant_compare(first, last, &order)) return false;
    if (order > 0) { result->empty = true; return true; }
    if (!constant_compare(first, domain.first, &lo) || !constant_compare(last, domain.last, &hi)) return false;
    if (lo < 0 || hi > 0 || !domain.bits) {
        diagnostic_emit_report(diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_EXPRESSIONS,
            "set element is outside the base type range");
        return false;
    }
    result->first = (size_t)(set_ordinal(first) - set_ordinal(domain.first));
    result->last = (size_t)(set_ordinal(last) - set_ordinal(domain.first));
    return true;
}

bool constant_set_constructor(AstNode *node)
{
    if (!node || node->kind != AST_APPLY || node->type_instance) return false;
    Symbol *s = node->as.apply.callee->symbol;
    return s && s->kind == SYMBOL_TYPE && s->declaration &&
        !s->declaration->as.declaration.parameters && constant_set_type(node->as.apply.callee);
}

bool constant_set_evaluate(AstNode *node, Diagnostics *diagnostics, ConstantValue *result)
{
    *result = (ConstantValue){0};
    if (node->kind == AST_APPLY) {
        AstNode *callee = node->as.apply.callee;
        if (!constant_set_constructor(node)) return false;
        AstNode *type = constant_set_type(callee);
        if (!type) return false;
        SetDomain domain;
        if (!set_domain(type, &domain, diagnostics)) return true;
        for (AstNode *n = node->as.apply.arguments; n; n = n->next) {
            SetElement e;
            if (!element(n, domain, &e, diagnostics)) return true;
        }
        ConstantSet *value = payload(node, domain, diagnostics);
        if (!value) return true;
        for (AstNode *n = node->as.apply.arguments; n; n = n->next) {
            SetElement e;
            if (!element(n, domain, &e, diagnostics)) return true;
            if (e.full) euc_set_fill(value->words, domain.bits);
            else if (!e.empty) (void)euc_set_include_range(value->words, domain.bits, e.first, e.last);
        }
        *result = (ConstantValue){.kind = CONSTANT_SET, .set = value};
        return true;
    }
    if (node->kind != AST_BINARY) return false;
    ConstantValue a = node->as.binary.left->constant, b = node->as.binary.right->constant;
    AstOperator op = node->as.binary.op;
    if ((op == AST_IN || op == AST_NOT_IN) && b.kind == CONSTANT_SET) {
        SetDomain domain;
        if (!set_domain(b.set->type, &domain, diagnostics)) return true;
        int lo, hi;
        if (!constant_compare(a, domain.first, &lo) || !constant_compare(a, domain.last, &hi)) return true;
        bool present = lo >= 0 && hi <= 0 && domain.bits &&
            euc_set_contains(b.set->words, domain.bits, (size_t)(set_ordinal(a) - set_ordinal(domain.first)));
        *result = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = present != (op == AST_NOT_IN)};
        return true;
    }
    if (a.kind != CONSTANT_SET || b.kind != CONSTANT_SET) return false;
    SetDomain left, right;
    if (!set_domain(a.set->type, &left, diagnostics) || !set_domain(b.set->type, &right, diagnostics)) return true;
    int lo, hi;
    if (!constant_compare(left.first, right.first, &lo) || !constant_compare(left.last, right.last, &hi) || lo || hi) return true;
    bool comparison = true, value = false;
    switch (op) {
    case AST_EQUAL: value = euc_set_equal(a.set->words, b.set->words, left.bits); break;
    case AST_NOT_EQUAL: value = !euc_set_equal(a.set->words, b.set->words, left.bits); break;
    case AST_LESS_EQUAL: value = euc_set_subset(a.set->words, b.set->words, left.bits); break;
    case AST_GREATER_EQUAL: value = euc_set_subset(b.set->words, a.set->words, left.bits); break;
    default: comparison = false; break;
    }
    if (comparison) { *result = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = value}; return true; }
    EucSetOperation operation;
    switch (op) {
    case AST_ADD: operation = EUC_SET_UNION; break;
    case AST_SUBTRACT: operation = EUC_SET_DIFFERENCE; break;
    case AST_MULTIPLY: operation = EUC_SET_INTERSECTION; break;
    case AST_XOR: operation = EUC_SET_XOR; break;
    default: return true;
    }
    ConstantSet *out = payload(node, left, diagnostics);
    if (out) {
        euc_set_combine(out->words, a.set->words, b.set->words, left.bits, operation);
        *result = (ConstantValue){.kind = CONSTANT_SET, .set = out};
    }
    return true;
}
