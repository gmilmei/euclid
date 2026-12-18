#include "type_access.h"
#include "constants.h"
#include "ast_nodes.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include "semantic.h"
#include "set_values.h"
#include "set_runtime.h"
#include "native_storage.h"
#include "machine_layout.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>

typedef struct Frame {
    AstNode *node;
    unsigned stage;
    AstNode *array, *lower, *upper, *selected, *next;
    ConstantValue low, high;
    unsigned selected_grouping;
    bool record;
} Frame;

static ConstantValue boolean(bool value)
{
    return (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = value};
}

static ConstantValue integer(uint64_t magnitude, bool negative)
{
    return (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = magnitude,
                           .negative = negative && magnitude != 0};
}

static ConstantValue error_report(Diagnostics *diagnostics, SourceSpan span,
                                  DiagnosticReportSection section, const char *message)
{
    diagnostic_emit_report(diagnostics, DIAGNOSTIC_ERROR, span, section, "%s", message);
    return (ConstantValue){.kind = CONSTANT_ERROR};
}

static ConstantValue error(Diagnostics *diagnostics, SourceSpan span,
                           const char *message)
{
    return error_report(diagnostics, span, REPORT_NONE, message);
}

static ConstantValue number(AstNode *node, Diagnostics *diagnostics)
{
    const char *text = node->as.literal.text;
    size_t length = node->as.literal.length;
    const char *suffix = memchr(text, '#', length);
    unsigned base = suffix ? (suffix[1] == '8' ? 8 : 16) : 10;
    if (suffix) length = (size_t)(suffix - text);
    uint64_t magnitude = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned digit = text[i] <= '9' ? (unsigned)(text[i] - '0') :
            (unsigned)(text[i] - 'A' + 10);
        if (magnitude > (UINT64_MAX - digit) / base)
            return error(diagnostics, node->span,
                         "integer literal exceeds the 64-bit target range");
        magnitude = magnitude * base + digit;
    }
    return integer(magnitude, false);
}

static ConstantValue arithmetic(AstNode *node, ConstantValue a, ConstantValue b,
                                Diagnostics *diagnostics)
{
    AstOperator op = node->as.binary.op;
    uint64_t magnitude = 0;
    bool negative = a.negative;
    bool overflow = false;
    if (op == AST_SUBTRACT) b.negative = !b.negative;
    if (op == AST_ADD || op == AST_SUBTRACT) {
        if (a.negative == b.negative) {
            overflow = a.magnitude > UINT64_MAX - b.magnitude;
            if (!overflow) magnitude = a.magnitude + b.magnitude;
        } else if (a.magnitude >= b.magnitude) {
            magnitude = a.magnitude - b.magnitude;
        } else {
            magnitude = b.magnitude - a.magnitude;
            negative = b.negative;
        }
    } else if (op == AST_MULTIPLY) {
        negative = a.negative != b.negative;
        overflow = b.magnitude && a.magnitude > UINT64_MAX / b.magnitude;
        if (!overflow) magnitude = a.magnitude * b.magnitude;
    } else {
        if (!b.magnitude)
            return error_report(diagnostics, node->operator_span, REPORT_MULTIPLYING_OPERATORS,
                         "division by zero in constant expression");
        if (op == AST_DIVIDE) {
            magnitude = a.magnitude / b.magnitude;
            negative = a.negative != b.negative;
        } else {
            magnitude = a.magnitude % b.magnitude;
        }
    }
    if (overflow || (negative && magnitude > UINT64_C(9223372036854775808)))
        return error(diagnostics, node->operator_span,
                     "constant arithmetic exceeds the 64-bit target range");
    return integer(magnitude, negative);
}

static bool short_circuit(AstNode *node)
{
    ConstantValue left = node->as.binary.left->constant;
    if (left.kind != CONSTANT_BOOLEAN) return false;
    AstOperator op = node->as.binary.op;
    return (op == AST_OR && left.boolean) ||
        ((op == AST_AND || op == AST_IMPLIES) && !left.boolean);
}

bool constant_equal(ConstantValue a, ConstantValue b)
{
    if (a.kind == CONSTANT_NIL && b.kind == CONSTANT_NIL) return true;
    if (a.kind == CONSTANT_SET && b.kind == CONSTANT_SET) {
        SetDomain x, y;
        if (!set_domain(a.set->type, &x, NULL) || !set_domain(b.set->type, &y, NULL)) return false;
        int lo, hi;
        if (!constant_compare(x.first, y.first, &lo) || !constant_compare(x.last, y.last, &hi) || lo || hi) return false;
        return euc_set_equal(a.set->words, b.set->words, a.set->bits);
    }
    int order;
    return constant_compare(a, b, &order) && !order;
}

bool constant_compare(ConstantValue a, ConstantValue b, int *comparison)
{
    if (a.kind != b.kind) return false;
    if (a.kind == CONSTANT_REAL) {
        if (isnan(a.real) || isnan(b.real)) return false;
        *comparison = (a.real > b.real) - (a.real < b.real);
        return true;
    }
    if (a.kind == CONSTANT_STRING)
        return a.magnitude == b.magnitude && constant_string_compare(a, b, comparison);
    if (a.kind == CONSTANT_BOOLEAN) {
        *comparison = (a.boolean > b.boolean) - (a.boolean < b.boolean);
        return true;
    }
    if (a.kind != CONSTANT_INTEGER && a.kind != CONSTANT_CHAR &&
        (a.kind != CONSTANT_ENUM || !semantic_enum_equal(a.enum_type, b.enum_type))) return false;
    if (a.kind == CONSTANT_INTEGER && a.negative != b.negative)
        *comparison = a.negative ? -1 : 1;
    else {
        *comparison = (a.magnitude > b.magnitude) - (a.magnitude < b.magnitude);
        if (a.negative) *comparison = -*comparison;
    }
    return true;
}

static ConstantValue binary(AstNode *node, Diagnostics *diagnostics)
{
    ConstantValue a = node->as.binary.left->constant;
    AstOperator op = node->as.binary.op;
    if (a.kind == CONSTANT_ERROR) return a;
    if (short_circuit(node)) return boolean(op != AST_AND);
    if ((op == AST_AND || op == AST_OR || op == AST_IMPLIES) &&
        a.kind != CONSTANT_BOOLEAN) return (ConstantValue){0};
    if ((op == AST_IN || op == AST_NOT_IN) && node->as.binary.right->expression_type.denotes_type) {
        ConstantValue lower, upper;
        int low, high;
        if (constant_simple_bounds(node->as.binary.right, &lower, &upper, diagnostics) &&
            constant_compare(a, lower, &low) && constant_compare(a, upper, &high)) {
            bool inside = low >= 0 && high <= 0;
            return boolean(op == AST_NOT_IN ? !inside : inside);
        }
        return (ConstantValue){0};
    }
    ConstantValue b = node->as.binary.right->constant;
    if (b.kind == CONSTANT_ERROR) return b;
    if (a.kind == CONSTANT_REAL && b.kind == CONSTANT_REAL) {
        switch (op) {
        case AST_EQUAL: return boolean(a.real == b.real);
        case AST_NOT_EQUAL: return boolean(a.real != b.real);
        case AST_LESS: return boolean(a.real < b.real);
        case AST_LESS_EQUAL: return boolean(a.real <= b.real);
        case AST_GREATER: return boolean(a.real > b.real);
        case AST_GREATER_EQUAL: return boolean(a.real >= b.real);
        case AST_ADD: return (ConstantValue){.kind = CONSTANT_REAL, .real = a.real + b.real};
        case AST_SUBTRACT: return (ConstantValue){.kind = CONSTANT_REAL, .real = a.real - b.real};
        case AST_MULTIPLY: return (ConstantValue){.kind = CONSTANT_REAL, .real = a.real * b.real};
        case AST_REAL_DIVIDE: return (ConstantValue){.kind = CONSTANT_REAL, .real = a.real / b.real};
        default: return (ConstantValue){0};
        }
    }
    if (a.kind == CONSTANT_INTEGER && b.kind == CONSTANT_INTEGER) {
        if (op >= AST_ADD && op <= AST_MODULO)
            return arithmetic(node, a, b, diagnostics);
    }
    int comparison;
    if (constant_compare(a, b, &comparison)) {
        if (a.kind == CONSTANT_STRING && op != AST_EQUAL && op != AST_NOT_EQUAL)
            return (ConstantValue){0};
        switch (op) {
        case AST_EQUAL: return boolean(comparison == 0);
        case AST_NOT_EQUAL: return boolean(comparison != 0);
        case AST_LESS: return boolean(comparison < 0);
        case AST_LESS_EQUAL: return boolean(comparison <= 0);
        case AST_GREATER: return boolean(comparison > 0);
        case AST_GREATER_EQUAL: return boolean(comparison >= 0);
        default: break;
        }
    }
    if (a.kind == CONSTANT_BOOLEAN && b.kind == CONSTANT_BOOLEAN) {
        switch (op) {
        case AST_EQUAL: return boolean(a.boolean == b.boolean);
        case AST_NOT_EQUAL: return boolean(a.boolean != b.boolean);
        case AST_AND: return boolean(a.boolean && b.boolean);
        case AST_OR: return boolean(a.boolean || b.boolean);
        case AST_IMPLIES: return boolean(!a.boolean || b.boolean);
        default: break;
        }
    }
    /* Operand compatibility belongs to type checking. In particular, xor
     * denotes set symmetric difference, not integer bitwise exclusive-or.
     */
    return (ConstantValue){0};
}

static AstNode *definition(AstNode *node)
{
    Symbol *symbol = node->symbol;
    if (node->kind == AST_SELECT && symbol && symbol->standard == STANDARD_STRING_LENGTH) {
        if (node->standard_argument) return node->standard_argument;
        bool literal;
        return semantic_string_length(node->as.select.base, &literal, NULL);
    }
    if (!symbol || symbol->kind != SYMBOL_CONSTANT || !symbol->declaration)
        return NULL;
    AstNode *declaration = symbol->declaration;
    return declaration->kind == AST_CONST_DECL ? declaration->as.declaration.value : NULL;
}

static AstNode *type_definition(AstNode *node)
{
    if (!node) return NULL;
    if (node->kind == AST_APPLY) return node->type_instance ? node->type_instance : node->as.apply.callee;
    if ((node->kind != AST_NAME && node->kind != AST_SELECT) || !node->symbol ||
        node->symbol->kind != SYMBOL_TYPE) return NULL;
    AstNode *decl = node->symbol->definition ? node->symbol->definition : node->symbol->declaration;
    return decl && decl->kind == AST_TYPE_DECL ? decl->as.declaration.type : NULL;
}

static bool array_type(AstNode *node)
{
    AstNode *slow = node, *fast = node;
    while (node) {
        if (node->kind == AST_ARRAY_TYPE) return true;
        node = type_definition(node);
        slow = type_definition(slow);
        fast = type_definition(type_definition(fast));
        if (slow && slow == fast) return false;
    }
    return false;
}

static AstNode *array_type_step(AstNode *node)
{
    if (!node || (node->kind != AST_NAME && node->kind != AST_SELECT) || !node->symbol)
        return NULL;
    Symbol *symbol = node->symbol;
    AstNode *d = symbol->definition ? symbol->definition : symbol->declaration;
    if (!d) return NULL;
    if (d->kind == AST_TYPE_DECL) {
        if (d->as.declaration.parameters) return NULL;
        return d->as.declaration.type;
    }
    if (d->kind == AST_CONST_DECL || d->kind == AST_VAR_DECL ||
        d->kind == AST_PARAMETER || d->kind == AST_RESULT)
        return d->as.declaration.type ? d->as.declaration.type : d->as.declaration.value;
    if (d->kind == AST_BINDING) return d->as.binding.value;
    return NULL;
}

typedef struct ArrayCursor {
    AstNode *node;
    size_t selections;
} ArrayCursor;

static void array_type_advance(ArrayCursor *cursor)
{
    AstNode *node = cursor->node;
    if (!node) return;
    if (node->kind == AST_APPLY) {
        if (node->type_instance) { cursor->node = node->type_instance; return; }
        AstNode *callee = node->as.apply.callee;
        Symbol *symbol = callee->symbol;
        if ((symbol && (symbol->kind == SYMBOL_FUNCTION || symbol->kind == SYMBOL_TYPE)) ||
            !node->as.apply.arguments || node->as.apply.arguments->next) {
            cursor->node = NULL;
            return;
        }
        cursor->selections++;
        cursor->node = callee;
    } else if (node->kind == AST_ARRAY_TYPE && cursor->selections) {
        cursor->selections--;
        cursor->node = node->as.type_form.element;
    } else cursor->node = array_type_step(node);
}

static AstNode *aggregate_type(AstNode *node, AstKind kind)
{
    ArrayCursor current = {.node = node}, slow = current, fast = current;
    while (current.node) {
        if (current.node->kind == kind && !current.selections) return current.node;
        array_type_advance(&current);
        array_type_advance(&slow);
        array_type_advance(&fast);
        array_type_advance(&fast);
        /* Repeated syntax implies a cyclic alias or recursive value shape. */
        if (slow.node && slow.node == fast.node) return NULL;
    }
    return NULL;
}

AstNode *constant_array_type(AstNode *node)
{
    return aggregate_type(node, AST_ARRAY_TYPE);
}

AstNode *constant_module_type(AstNode *node)
{
    return aggregate_type(node, AST_MODULE_TYPE);
}

static AstNode *constant_record_type(AstNode *node)
{
    return aggregate_type(node, AST_RECORD_TYPE);
}

typedef struct AggregatePair {
    AstNode *left, *right;
    struct AggregatePair *parent;
} AggregatePair;

/* Distinguish a parenthesized record value from a singleton initializer
 * containing another record. Scalar compatibility is checked separately;
 * only aggregate structure is needed to distinguish the grouping layers. */
static bool same_aggregate_form(AstNode *left, AstNode *right, AggregatePair *path)
{
    AstNode *a = constant_array_type(left), *b = constant_array_type(right);
    if (a || b) {
        if (!a || !b) return false;
    } else {
        a = constant_record_type(left); b = constant_record_type(right);
        if (!a || !b) return !a && !b;
    }
    if (a == b) return true;
    for (AggregatePair *p = path; p; p = p->parent)
        if (p->left == a && p->right == b) return false;
    AggregatePair pair = {a, b, path};
    if (a->kind == AST_ARRAY_TYPE)
        return same_aggregate_form(a->as.type_form.element, b->as.type_form.element, &pair);
    AstNode *x = a->as.type_form.members, *y = b->as.type_form.members;
    AstNode *xn = NULL, *yn = NULL;
    while (x && y) {
        if ((x->kind != AST_CONST_DECL && x->kind != AST_VAR_DECL) || x->kind != y->kind) return false;
        if (!xn) xn = x->as.declaration.names;
        if (!yn) yn = y->as.declaration.names;
        if (!xn || !yn || strcmp(xn->symbol->name, yn->symbol->name) ||
            !same_aggregate_form(x->as.declaration.type ? x->as.declaration.type : x->as.declaration.value,
                                 y->as.declaration.type ? y->as.declaration.type : y->as.declaration.value, &pair)) return false;
        xn = xn->next; yn = yn->next;
        if (!xn) x = x->next;
        if (!yn) y = y->next;
    }
    return !x && !y;
}

static size_t array_rank(AstNode *shape)
{
    size_t rank = 0;
    AstNode *slow = shape, *fast = shape;
    while (shape) {
        rank++;
        shape = constant_array_type(shape->as.type_form.element);
        slow = slow ? constant_array_type(slow->as.type_form.element) : NULL;
        fast = fast ? constant_array_type(fast->as.type_form.element) : NULL;
        fast = fast ? constant_array_type(fast->as.type_form.element) : NULL;
        if (slow && slow == fast) return 0;
    }
    return rank;
}

AstNode *constant_array_initializer(AstNode *node)
{
    if (node && node->constant_state == 2 && node->constant.array_value)
        return node->constant.array_value;
    AstNode *slow = node, *fast = node;
    while (node && (node->kind == AST_NAME || node->kind == AST_SELECT)) {
        node = definition(node);
        slow = slow ? definition(slow) : NULL;
        fast = fast ? definition(fast) : NULL;
        fast = fast ? definition(fast) : NULL;
        if (slow && slow == fast) return NULL;
    }
    if (node && node->kind == AST_APPLY && node->constant_state == 2)
        return node->constant.array_value;
    return node && (node->kind == AST_STRUCTURED_CONSTANT || node->parentheses) ? node : NULL;
}

AstNode *constant_array_index_type(AstNode *array)
{
    AstNode *node = array->as.type_form.index;
    AstNode *slow = node, *fast = node;
    while (node) {
        if (node->kind == AST_APPLY && !node->type_instance) return NULL;
        AstNode *next = type_definition(node);
        if (!next) return node;
        node = next;
        slow = type_definition(slow);
        fast = type_definition(type_definition(fast));
        if (slow && slow == fast) return NULL;
    }
    return NULL;
}

static void array_domain(Frame *f)
{
    AstNode *node = constant_array_index_type(f->array);
    if (!node) return;
    if (node->kind == AST_RANGE) {
        f->lower = node->as.range.lower;
        f->upper = node->as.range.upper;
    } else if (node->kind == AST_ENUMERATION) {
        f->lower = f->upper = node->as.enumeration.values;
        while (f->upper && f->upper->next) f->upper = f->upper->next;
    } else {
        Symbol *s = (node->kind == AST_NAME || node->kind == AST_SELECT) ? node->symbol : NULL;
        if (!s || s->kind != SYMBOL_TYPE || s->declaration || !s->scope || s->scope->parent) return;
        if (!strcmp(s->name, "Boolean")) {
            f->low = boolean(false); f->high = boolean(true);
        } else if (!strcmp(s->name, "Char")) {
            f->low = (ConstantValue){.kind = CONSTANT_CHAR};
            f->high = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = UINT64_C(0x10ffff)};
        } else if (!strcmp(s->name, "Integer")) {
            f->low = integer(UINT64_C(9223372036854775808), true);
            f->high = integer(INT64_MAX, false);
        }
    }
}

static bool distance(ConstantValue low, ConstantValue high, uint64_t *result)
{
    int comparison;
    if (!constant_compare(low, high, &comparison) || comparison > 0) return false;
    if (low.kind == CONSTANT_BOOLEAN) {
        *result = (uint64_t)high.boolean - (uint64_t)low.boolean;
        return true;
    }
    if (low.negative && !high.negative && high.magnitude > UINT64_MAX - low.magnitude)
        return false;
    uint64_t a = low.negative ? UINT64_C(0) - low.magnitude : low.magnitude;
    uint64_t b = high.negative ? UINT64_C(0) - high.magnitude : high.magnitude;
    if (low.kind == CONSTANT_CHAR) {
        if (a >= UINT64_C(0xe000)) a -= UINT64_C(2048);
        if (b >= UINT64_C(0xe000)) b -= UINT64_C(2048);
    }
    *result = b - a;
    return true;
}

static AstNode *array_component(Frame *f, Diagnostics *diagnostics)
{
    AstNode *index = f->node->as.apply.arguments;
    ConstantValue key = index->constant;
    if (f->lower) f->low = f->lower->constant;
    if (f->upper) f->high = f->upper->constant;
    if (key.kind == CONSTANT_ERROR || f->low.kind == CONSTANT_ERROR || f->high.kind == CONSTANT_ERROR) {
        f->node->constant = (ConstantValue){.kind = CONSTANT_ERROR};
        return NULL;
    }
    int comparison;
    if (!constant_compare(key, f->low, &comparison)) return NULL;
    bool outside = comparison < 0;
    if (!constant_compare(key, f->high, &comparison)) return NULL;
    outside |= comparison > 0;
    if (outside) {
        f->node->constant = error_report(diagnostics, index->span, REPORT_INDEXED_VARIABLES,
                                 "constant array index is outside the declared bounds");
        diagnostic_emit(diagnostics, DIAGNOSTIC_NOTE, f->array->as.type_form.index->span,
                        "array index domain is declared here");
        return NULL;
    }
    ConstantValue source = f->node->as.apply.callee->constant;
    AstNode *value = source.array_value;
    if (!value) return NULL;
    bool list = value->kind == AST_STRUCTURED_CONSTANT;
    if (!list && source.array_grouping >= value->parentheses) {
        f->node->constant = error_report(diagnostics, value->span, REPORT_CONSTANTS_VARIABLES,
                                 "array constant requires a parenthesized initializer for each dimension");
        return NULL;
    }
    AstNode *items = list ? value->as.list.items : value;
    size_t count = 0;
    for (AstNode *item = items; item; item = list ? item->next : NULL) count++;
    f->selected_grouping = list ? 0 : source.array_grouping + 1;
    uint64_t extent, offset;
    if (!distance(f->low, f->high, &extent) || extent == UINT64_MAX || extent + 1 != count) {
        f->node->constant = error_report(diagnostics, value->span, REPORT_CONSTANTS_VARIABLES,
                                 "array constant component count does not match its index domain");
        return NULL;
    }
    if (!distance(f->low, key, &offset)) return NULL;
    while (offset--) items = items->next;
    return items;
}

/* Only manifest aggregate values can be projected. A snapshot of a variable
 * retains its runtime value, even if the variable once had a literal seed. */
static AstNode *record_component(Frame *f, Diagnostics *diagnostics)
{
    AstNode *base = f->node->as.select.base;
    if (base->constant.kind == CONSTANT_ERROR) {
        f->node->constant = base->constant;
        return NULL;
    }
    if (constant_classify(base, diagnostics) != CONSTANT_CLASS_MANIFEST) return NULL;
    AstNode *value = base->constant.array_value;
    if (!value) return NULL;
    bool list = value->kind == AST_STRUCTURED_CONSTANT;
    if (!list && base->constant.array_grouping >= value->parentheses) {
        f->node->constant = error_report(diagnostics, value->span, REPORT_CONSTANTS_VARIABLES,
            "record constant requires a parenthesized initializer");
        return NULL;
    }
    AstNode *item = list ? value->as.list.items : value;
    AstNode *selected = NULL;
    f->selected_grouping = list ? 0 : base->constant.array_grouping + 1;
    bool mismatch = false;
    for (AstNode *d = f->array->as.type_form.members; d; d = d->next) {
        if (d->kind != AST_VAR_DECL && d->kind != AST_CONST_DECL) return NULL;
        for (AstNode *name = d->as.declaration.names; name; name = name->next) {
            if (!item) mismatch = true;
            if (!strcmp(name->symbol->name, f->node->as.select.field)) selected = item;
            if (item) item = list ? item->next : NULL;
        }
    }
    if (mismatch || item) {
        f->node->constant = error_report(diagnostics, value->span, REPORT_CONSTANTS_VARIABLES,
            "record constant component count does not match its field count");
        diagnostic_emit(diagnostics, DIAGNOSTIC_NOTE, f->array->span,
            "record type is defined here");
        return NULL;
    }
    return selected;
}

/* Resolve storage leaves from syntax: member and bound passes invalidate
 * expression caches while retaining type bindings. */
static AstNode *storage_type_step(AstNode *syntax)
{
    return syntax->kind == AST_APPLY ? syntax->type_instance : array_type_step(syntax);
}

static bool storage_leaf(AstNode *syntax, size_t *width, size_t *alignment,
                         Diagnostics *diagnostics)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        AstNode *next = storage_type_step(syntax);
        if (next) { syntax = next; continue; }
        ExpressionType type = {0};
        if (syntax->kind == AST_POINTER_TYPE) {
            *width = sizeof(void *); *alignment = _Alignof(void *);
            return true;
        }
        if (syntax->kind == AST_SET_TYPE) {
            if (!set_storage_size(syntax, width, diagnostics)) return false;
            *alignment = _Alignof(uint64_t);
            return true;
        }
        if (syntax->kind == AST_ENUMERATION) type.kind = TYPE_ENUM;
        else if (syntax->kind == AST_RANGE) {
            ConstantValue lower = constant_evaluate(syntax->as.range.lower, diagnostics);
            type.kind = lower.kind == CONSTANT_BOOLEAN ? TYPE_BOOLEAN : lower.kind == CONSTANT_CHAR ? TYPE_CHAR :
                lower.kind == CONSTANT_ENUM ? TYPE_ENUM : lower.kind == CONSTANT_INTEGER ? TYPE_INTEGER : TYPE_UNKNOWN;
            type.range = syntax;
        } else if (syntax->kind == AST_SYMBOL ||
                   ((syntax->kind == AST_NAME || syntax->kind == AST_SELECT) && syntax->symbol &&
                    syntax->symbol->scope && !syntax->symbol->scope->parent)) {
            const char *name = syntax->symbol ? syntax->symbol->name : syntax->as.text.data;
            type.kind = !strcmp(name, "Boolean") ? TYPE_BOOLEAN : !strcmp(name, "Char") ? TYPE_CHAR :
                !strcmp(name, "StorageUnit") ? TYPE_STORAGE_UNIT : TYPE_UNKNOWN;
        }
        *width = scalar_storage_size(type);
        *alignment = scalar_storage_alignment(type);
        return *width != 0;
    }
    return false;
}

/* A query may share subrecords, but later binding passes can replace them. */
typedef struct TypeMeasureMemo {
    AstNode *shape;
    NativeStorage storage;
    ConstantClass classification;
    struct TypeMeasureMemo *next;
} TypeMeasureMemo;

static void free_type_measures(TypeMeasureMemo *memo)
{
    while (memo) {
        TypeMeasureMemo *next = memo->next;
        free(memo); memo = next;
    }
}

static AstNode *storage_shape(AstNode *syntax)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        AstNode *next = storage_type_step(syntax);
        if (!next) return syntax;
        syntax = next;
    }
    return NULL;
}

typedef struct MeasuredMachineField {
    MachineSpan span;
    struct MeasuredMachineField *next;
} MeasuredMachineField;

static bool storage_machine_begin(AstNode *record, NativeStorage *result, Diagnostics *diagnostics)
{
    Scope *scope = record->scope;
    while (scope && scope->kind != SCOPE_MODULE) scope = scope->parent;
    if (!scope || !(scope->owner->flags & AST_FLAG_MACHINE)) return false;
    AstNode *origin = record->type_template ? record->type_template : record;
    Scope *parent = origin->scope ? origin->scope->parent : NULL;
    if (parent && parent->kind == SCOPE_PROTOTYPE && parent->owner &&
        parent->owner->as.declaration.type == origin) return false;
    AstNode *alignment = record->as.type_form.alignment;
    if (alignment) {
        ConstantValue value = constant_evaluate(alignment, diagnostics);
        if (constant_classify(alignment, diagnostics) != CONSTANT_CLASS_MANIFEST ||
            value.kind != CONSTANT_INTEGER || value.negative || !value.magnitude ||
            value.magnitude > (uint64_t)PTRDIFF_MAX || (value.magnitude & (value.magnitude - 1))) return false;
        result->alignment = (size_t)value.magnitude;
    }
    return true;
}

static bool storage_machine_field(AstNode *decl, NativeStorage field, ConstantValue at,
    NativeStorage *result, MeasuredMachineField **fields, Diagnostics *diagnostics)
{
    AstNode *type = decl->as.declaration.type;
    AstNode *address = decl->as.declaration.address;
    AstNode *leaf = storage_shape(type);
    bool array = leaf && leaf->kind == AST_ARRAY_TYPE;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, leaf) && leaf->kind == AST_ARRAY_TYPE) {
        leaf = storage_shape(leaf->as.type_form.element);
    }
    if (!leaf || leaf->kind == AST_MODULE_TYPE ||
        (leaf->kind == AST_RECORD_TYPE && !(leaf->flags & AST_FLAG_MACHINE))) return false;
    size_t minimum = field.size <= (size_t)PTRDIFF_MAX / 8 ? field.size * 8 : SIZE_MAX;
    ConstantValue lower, upper;
    if (!array && leaf->kind == AST_SET_TYPE) {
        SetDomain domain;
        if (!set_domain(leaf, &domain, diagnostics)) return false;
        minimum = domain.bits;
    } else if (!array && constant_simple_bounds(type, &lower, &upper, diagnostics)) {
        if (upper.kind == CONSTANT_BOOLEAN) upper.magnitude = upper.boolean;
        minimum = machine_scalar_bits(lower.magnitude, lower.negative, upper.negative ? 0 : upper.magnitude);
    }
    AstNode *bits = address->as.address.bits;
    MachineSpan span;
    MachineSpanResult status;
    if (bits) {
        if (!constant_simple_bounds(bits->as.single.value, &lower, &upper, diagnostics) ||
            lower.kind != CONSTANT_INTEGER || upper.kind != CONSTANT_INTEGER) return false;
        status = machine_span_bounds((size_t)at.magnitude, lower.magnitude, lower.negative,
            upper.magnitude, upper.negative, minimum, &span);
    } else status = machine_span((size_t)at.magnitude, 0, field.size <= (size_t)PTRDIFF_MAX / 8 ?
        field.size * 8 : SIZE_MAX, minimum, &span);
    if (status != MACHINE_SPAN_OK) return false;
    if (leaf->kind == AST_RECORD_TYPE) {
        if (span.bit || span.offset % field.alignment) return false;
        if (field.alignment > result->alignment) result->alignment = field.alignment;
    }
    for (AstNode *name = decl->as.declaration.names; name; name = name->next) {
        for (MeasuredMachineField *old = *fields; old; old = old->next)
            if (machine_spans_overlap(span, old->span)) return false;
        MeasuredMachineField *entry = malloc(sizeof(*entry));
        if (!entry) {
            diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, name->span,
                "out of memory while measuring a machine record");
            return false;
        }
        *entry = (MeasuredMachineField){span, *fields}; *fields = entry;
        if (span.size > result->size) result->size = span.size;
    }
    return true;
}

typedef enum StorageStage { STORAGE_START, STORAGE_ARRAY, STORAGE_FIELDS,
    STORAGE_FIELD_RESULT, STORAGE_MACHINE, STORAGE_MACHINE_RESULT } StorageStage;
typedef enum StorageStep { STORAGE_COMPLETE, STORAGE_DESCEND, STORAGE_UNKNOWN, STORAGE_MEMORY } StorageStep;

typedef struct StorageFrame {
    struct StorageFrame *parent;
    AstNode *receiver, *record, *decl, *name, *child, *site;
    AstNodes members;
    MeasuredMachineField *machine_fields;
    NativeStorage result, field;
    ConstantValue at;
    StorageStage stage;
    uint64_t count;
    bool alignment, field_array, module, empty, known_count;
    bool child_alignment, child_field_array;
} StorageFrame;

static StorageStep storage_child(StorageFrame *f, StorageStage stage,
    AstNode *node, bool alignment, bool field_array)
{
    f->stage = stage; f->child = node;
    f->child_alignment = alignment; f->child_field_array = field_array;
    return STORAGE_DESCEND;
}

static StorageStep finish_storage_record(StorageFrame *f, TypeMeasureMemo **memo)
{
    TypeMeasureMemo *entry = malloc(sizeof(*entry));
    if (!entry) return STORAGE_MEMORY;
    *entry = (TypeMeasureMemo){.shape = f->record, .storage = f->result, .next = *memo};
    *memo = entry;
    return STORAGE_COMPLETE;
}

static StorageStep storage_step(StorageFrame *f, Diagnostics *diagnostics, TypeMeasureMemo **memo)
{
    for (;;) switch (f->stage) {
    case STORAGE_START: {
        AstNode *receiver = f->receiver;
        if (storage_leaf(receiver, &f->result.size, &f->result.alignment, diagnostics)) return STORAGE_COMPLETE;
        AstNode *array = constant_array_type(receiver);
        if (array) {
            f->count = 1; f->known_count = true;
            NodeChain chain = {0};
            while (node_chain_visit(&chain, array)) {
                Frame domain = {.array = array}; array_domain(&domain);
                if (domain.lower) domain.low = constant_evaluate(domain.lower, diagnostics);
                if (domain.upper) domain.high = constant_evaluate(domain.upper, diagnostics);
                int order; uint64_t length = 0;
                if (!constant_compare(domain.low, domain.high, &order)) f->known_count = false;
                else if (order <= 0) {
                    if (!distance(domain.low, domain.high, &length) || length == UINT64_MAX) return STORAGE_UNKNOWN;
                    length++;
                }
                if (length && f->count > (uint64_t)PTRDIFF_MAX / length) return STORAGE_UNKNOWN;
                f->count *= length;
                AstNode *element = array->as.type_form.element;
                array = constant_array_type(element);
                if (array) continue;
                return storage_child(f, STORAGE_ARRAY, element, f->alignment, false);
            }
            return STORAGE_UNKNOWN;
        }
        AstNode *record = constant_record_type(receiver);
        f->module = !record;
        if (!record) record = aggregate_type(receiver, AST_MODULE_TYPE);
        if (!record || (!f->module && !(record->flags & AST_FLAG_MACHINE) && record->as.type_form.alignment)) return STORAGE_UNKNOWN;
        for (StorageFrame *at = f->parent; at; at = at->parent)
            if (at->record == record) return STORAGE_UNKNOWN;
        for (TypeMeasureMemo *entry = *memo; entry; entry = entry->next)
            if (entry->shape == record) { f->result = entry->storage; return STORAGE_COMPLETE; }
        f->record = record; f->result = (NativeStorage){.alignment = 1}; f->empty = true;
        if (!f->module && (record->flags & AST_FLAG_MACHINE)) {
            if (!storage_machine_begin(record, &f->result, diagnostics)) return STORAGE_UNKNOWN;
            f->decl = record->as.type_form.members; f->stage = STORAGE_MACHINE;
        } else {
            if (!ast_nodes_push(&f->members, record->as.type_form.members)) return STORAGE_MEMORY;
            f->stage = STORAGE_FIELDS;
        }
        break;
    }
    case STORAGE_ARRAY:
        f->result = f->field;
        if (f->alignment) {
            f->result.size = f->known_count && !f->count && !f->field_array ? 0 : 1;
            return STORAGE_COMPLETE;
        }
        if (!f->known_count || !native_storage_repeat(&f->result,
            f->field_array && !f->count ? 1 : (size_t)f->count)) return STORAGE_UNKNOWN;
        return STORAGE_COMPLETE;
    case STORAGE_FIELD_RESULT:
        if (f->module && !f->field.size) f->field.alignment = 1;
        if (!native_storage_append(&f->result, f->field)) return STORAGE_UNKNOWN;
        f->empty = false; f->name = f->name->next; f->stage = STORAGE_FIELDS;
        break;
    case STORAGE_FIELDS:
        if (f->name) {
            if (f->module && f->decl->as.declaration.address) {
                f->field = (NativeStorage){2 * sizeof(uint64_t), _Alignof(uint64_t)};
                f->stage = STORAGE_FIELD_RESULT; break;
            }
            AstNode *type = f->decl->as.declaration.type;
            return storage_child(f, STORAGE_FIELD_RESULT, type ? type : f->name,
                f->module ? false : f->alignment, !f->module);
        }
        if (!f->members.count) {
            if (!(f->module ? native_storage_repeat(&f->result, 1) : native_storage_finish_record(&f->result, f->empty))) return STORAGE_UNKNOWN;
            return finish_storage_record(f, memo);
        }
        f->decl = f->members.items[--f->members.count];
        if (!ast_nodes_push(&f->members, f->decl->next)) return STORAGE_MEMORY;
        if (f->module && f->decl->kind == AST_BIND_DECL) {
            for (AstNode *binding = f->decl->as.list.items; binding; binding = binding->next)
                if (!native_storage_append(&f->result, (NativeStorage){2 * sizeof(uint64_t), _Alignof(uint64_t)})) return STORAGE_UNKNOWN;
            break;
        }
        if (f->module && f->decl->kind != AST_VAR_DECL) break;
        if (f->decl->kind == AST_VARIANT) {
            ConstantValue tag = constant_evaluate(f->decl->as.variant.tag, diagnostics);
            AstNode *arm = f->decl->as.variant.selected ? f->decl->as.variant.selected :
                constant_variant_arm(f->decl, tag, diagnostics);
            if (!arm) return STORAGE_UNKNOWN;
            if (!ast_nodes_push(&f->members, arm->as.arm.body)) return STORAGE_MEMORY;
            break;
        }
        if (f->decl->kind == AST_CONST_DECL) break;
        if (f->decl->kind != AST_VAR_DECL || (!f->module && f->decl->as.declaration.address)) return STORAGE_UNKNOWN;
        f->name = f->decl->as.declaration.names;
        break;
    case STORAGE_MACHINE:
        if (!f->decl) return finish_storage_record(f, memo);
        if (f->decl->kind == AST_CONST_DECL) { f->decl = f->decl->next; break; }
        if (f->decl->kind != AST_VAR_DECL || !f->decl->as.declaration.address) return STORAGE_UNKNOWN;
        f->at = constant_evaluate(f->decl->as.declaration.address->as.address.value, diagnostics);
        if (constant_classify(f->decl->as.declaration.address->as.address.value, diagnostics) != CONSTANT_CLASS_MANIFEST ||
            f->at.kind != CONSTANT_INTEGER || f->at.negative || f->at.magnitude > (uint64_t)PTRDIFF_MAX) return STORAGE_UNKNOWN;
        return storage_child(f, STORAGE_MACHINE_RESULT, f->decl->as.declaration.type, false, false);
    case STORAGE_MACHINE_RESULT:
        if (!storage_machine_field(f->decl, f->field, f->at, &f->result, &f->machine_fields, diagnostics)) return STORAGE_UNKNOWN;
        f->decl = f->decl->next; f->stage = STORAGE_MACHINE;
        break;
    }
}

static void free_storage_frame(StorageFrame *f)
{
    ast_nodes_dispose(&f->members);
    while (f->machine_fields) {
        MeasuredMachineField *next = f->machine_fields->next;
        free(f->machine_fields); f->machine_fields = next;
    }
    free(f);
}

static bool storage_measure(AstNode *receiver, bool alignment, bool field_array,
    NativeStorage *result, Diagnostics *diagnostics, TypeMeasureMemo **memo)
{
    if (!receiver) return false;
    StorageFrame *top = calloc(1, sizeof(*top));
    bool known = false;
    if (!top) goto memory;
    *top = (StorageFrame){.receiver = receiver, .site = receiver, .alignment = alignment, .field_array = field_array};
    while (top) {
        StorageStep step = storage_step(top, diagnostics, memo);
        if (step == STORAGE_UNKNOWN) goto done;
        if (step == STORAGE_MEMORY) goto memory;
        if (step == STORAGE_DESCEND) {
            StorageFrame *child = calloc(1, sizeof(*child));
            if (!child) goto memory;
            *child = (StorageFrame){.parent = top, .receiver = top->child,
                .site = top->child ? top->child : top->site,
                .alignment = top->child_alignment, .field_array = top->child_field_array};
            top = child; continue;
        }
        NativeStorage value = top->result;
        StorageFrame *parent = top->parent;
        free_storage_frame(top); top = parent;
        if (top) top->field = value;
        else { *result = value; known = true; }
    }
    goto done;
memory:
    diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, top ? top->site->span : receiver->span,
        "out of memory while measuring a native type");
done:
    while (top) { StorageFrame *parent = top->parent; free_storage_frame(top); top = parent; }
    return known;
}


ConstantValue constant_type_measure(AstNode *receiver, bool alignment, Diagnostics *diagnostics)
{
    NativeStorage storage;
    TypeMeasureMemo *memo = NULL;
    bool known = storage_measure(receiver, alignment, false, &storage, diagnostics, &memo);
    free_type_measures(memo);
    if (known) return integer(alignment ? storage.alignment : storage.size, false);
    ConstantValue string = constant_evaluate(receiver, diagnostics);
    return string.kind == CONSTANT_STRING ? integer(alignment ? _Alignof(uint32_t) :
        string.magnitude * sizeof(uint32_t), false) : (ConstantValue){0};
}

AstNode *constant_measure_receiver(AstNode *node)
{
    Symbol *symbol = node->symbol;
    if (!symbol || (symbol->standard != STANDARD_TYPE_SIZE &&
                    symbol->standard != STANDARD_TYPE_ALIGNMENT)) return NULL;
    /* Inferred scalar values carry their normalized type, not initializer
     * expressions. Module values still need their actual saved receiver. */
    if (symbol->standard_receiver && symbol->standard_receiver->kind != AST_MODULE_TYPE)
        return symbol->standard_receiver;
    return node->kind == AST_SELECT ? node->as.select.base : symbol->standard_receiver;
}

static ConstantClass type_class_combine(ConstantClass a, ConstantClass b)
{
    if (a == CONSTANT_CLASS_VARIABLE || b == CONSTANT_CLASS_VARIABLE ||
        a == CONSTANT_CLASS_FIXED || b == CONSTANT_CLASS_FIXED) return CONSTANT_CLASS_FIXED;
    if (a == CONSTANT_CLASS_UNKNOWN || b == CONSTANT_CLASS_UNKNOWN) return CONSTANT_CLASS_UNKNOWN;
    return a < b ? a : b;
}

typedef enum TypeClassKind { CLASS_TYPE, CLASS_FIELDS, CLASS_DEFINITION } TypeClassKind;
typedef enum TypeClassState {
    CLASS_START, CLASS_FORWARD, CLASS_SINGLE, CLASS_ARRAY_INDEX, CLASS_ARRAY_ELEMENT,
    CLASS_BODY, CLASS_IMPORTS, CLASS_IMPORT_RESULT, CLASS_PARTS, CLASS_PART_RESULT,
    CLASS_FINISH_RECORD, CLASS_FIELD_TYPE, CLASS_FIELD_VALUES, CLASS_FIELD_BITS,
    CLASS_FIELD_ARMS, CLASS_FIELD_ARM_RESULT, CLASS_DEFINITION_RESULT
} TypeClassState;
typedef enum TypeClassStep { CLASS_COMPLETE, CLASS_DESCEND, CLASS_MEMORY } TypeClassStep;

typedef struct TypeClassFrame {
    struct TypeClassFrame *parent;
    TypeClassKind kind, child_kind;
    TypeClassState state;
    AstNode *node, *anchor, *owner, *cursor, *item, *arm, *child, *child_owner, *site;
    AstNodes pending;
    NodeChain aliases;
    ConstantClass result, prefix, child_result;
    unsigned part;
    bool module;
} TypeClassFrame;

static TypeClassStep class_child(TypeClassFrame *frame, TypeClassState state,
    TypeClassKind kind, AstNode *node, AstNode *owner)
{
    frame->state = state; frame->child_kind = kind;
    frame->child = node; frame->child_owner = owner;
    return CLASS_DESCEND;
}

static TypeClassStep classify_type_step(TypeClassFrame *f, Diagnostics *diagnostics,
    TypeMeasureMemo **memo)
{
    for (;;) switch (f->state) {
    case CLASS_START: {
        AstNode *syntax = f->node;
        if (!syntax) { f->result = CONSTANT_CLASS_UNKNOWN; return CLASS_COMPLETE; }
        for (TypeClassFrame *at = f->parent; at; at = at->parent)
            if (at->kind == CLASS_TYPE && at->anchor == syntax) {
                f->result = CONSTANT_CLASS_UNKNOWN; return CLASS_COMPLETE;
            }
        f->anchor = syntax;
        while (node_chain_visit(&f->aliases, syntax)) {
            if (syntax->kind == AST_APPLY) {
                if (!syntax->type_instance) {
                    AstNode *array = constant_array_type(syntax);
                    if (!array) { f->result = CONSTANT_CLASS_UNKNOWN; return CLASS_COMPLETE; }
                    return class_child(f, CLASS_FORWARD, CLASS_TYPE, array, NULL);
                }
                for (AstNode *arg = syntax->as.apply.arguments; arg; arg = arg->next)
                    f->result = type_class_combine(f->result, constant_classify(arg, diagnostics));
                syntax = syntax->type_instance; continue;
            }
            AstNode *next = array_type_step(syntax);
            if (next) { syntax = next; continue; }
            f->node = syntax; f->prefix = f->result;
            if (syntax->kind == AST_ARRAY_TYPE)
                return class_child(f, CLASS_ARRAY_INDEX, CLASS_TYPE, syntax->as.type_form.index, NULL);
            if (syntax->kind == AST_SET_TYPE)
                return class_child(f, CLASS_SINGLE, CLASS_TYPE, syntax->as.type_form.element, NULL);
            if (syntax->kind == AST_RECORD_TYPE || syntax->kind == AST_MODULE_TYPE) {
                f->anchor = syntax;
                for (TypeMeasureMemo *entry = *memo; entry; entry = entry->next)
                    if (entry->shape == syntax) {
                        f->result = type_class_combine(f->prefix, entry->classification); return CLASS_COMPLETE;
                    }
                f->module = syntax->kind == AST_MODULE_TYPE;
                return class_child(f, CLASS_BODY, f->module ? CLASS_DEFINITION : CLASS_FIELDS,
                    syntax->as.type_form.members, syntax);
            }
            ConstantClass value = CONSTANT_CLASS_UNKNOWN;
            if (syntax->kind == AST_ENUMERATION || syntax->kind == AST_LITERAL || syntax->kind == AST_SYMBOL)
                value = CONSTANT_CLASS_MANIFEST;
            else if (syntax->kind == AST_RANGE) value = constant_classify(syntax, diagnostics);
            else if (syntax->kind == AST_POINTER_TYPE) value = CONSTANT_CLASS_FIXED;
            else if ((syntax->kind == AST_NAME || syntax->kind == AST_SELECT) &&
                syntax->symbol && syntax->symbol->kind == SYMBOL_TYPE &&
                syntax->symbol->scope && !syntax->symbol->scope->parent) value = CONSTANT_CLASS_MANIFEST;
            f->result = type_class_combine(f->prefix, value); return CLASS_COMPLETE;
        }
        f->result = CONSTANT_CLASS_UNKNOWN; return CLASS_COMPLETE;
    }
    case CLASS_FORWARD: f->result = f->child_result; return CLASS_COMPLETE;
    case CLASS_SINGLE:
        f->result = type_class_combine(f->prefix, f->child_result); return CLASS_COMPLETE;
    case CLASS_ARRAY_INDEX:
        f->result = f->child_result;
        return class_child(f, CLASS_ARRAY_ELEMENT, CLASS_TYPE, f->node->as.type_form.element, NULL);
    case CLASS_ARRAY_ELEMENT:
        f->result = type_class_combine(f->prefix, type_class_combine(f->result, f->child_result));
        return CLASS_COMPLETE;
    case CLASS_BODY:
        f->result = f->child_result;
        if (f->node->as.type_form.alignment)
            f->result = type_class_combine(f->result, constant_classify(f->node->as.type_form.alignment, diagnostics));
        f->cursor = f->node->as.type_form.imports;
        f->item = f->cursor ? f->cursor->as.import.items : NULL;
        f->state = f->module ? CLASS_IMPORTS : CLASS_FINISH_RECORD;
        break;
    case CLASS_IMPORT_RESULT:
        f->result = type_class_combine(f->result, f->child_result);
        f->state = CLASS_IMPORTS;
        break;
    case CLASS_IMPORTS:
        while (f->cursor) {
            if (!f->item) {
                f->cursor = f->cursor->next;
                f->item = f->cursor ? f->cursor->as.import.items : NULL;
                continue;
            }
            AstNode *name = f->item; f->item = name->next;
            if (name->symbol && name->symbol->kind == SYMBOL_TYPE)
                return class_child(f, CLASS_IMPORT_RESULT, CLASS_TYPE, name, NULL);
            f->result = type_class_combine(f->result, constant_classify(name, diagnostics));
        }
        f->state = CLASS_PARTS;
        break;
    case CLASS_PART_RESULT:
        f->result = type_class_combine(f->result, f->child_result);
        f->state = CLASS_PARTS;
        break;
    case CLASS_PARTS: {
        AstNode *parts[] = {f->node->as.type_form.initial, f->node->as.type_form.final,
            f->node->as.type_form.invariant, f->node->as.type_form.exports};
        if (f->part < sizeof parts / sizeof *parts)
            return class_child(f, CLASS_PART_RESULT, CLASS_DEFINITION, parts[f->part++], f->anchor);
        f->state = CLASS_FINISH_RECORD;
        break;
    }
    case CLASS_FINISH_RECORD: {
        TypeMeasureMemo *entry = malloc(sizeof(*entry));
        if (!entry) return CLASS_MEMORY;
        *entry = (TypeMeasureMemo){.shape = f->node, .classification = f->result, .next = *memo};
        *memo = entry;
        f->result = type_class_combine(f->prefix, f->result); return CLASS_COMPLETE;
    }
    default: return CLASS_MEMORY;
    }
}

static TypeClassStep classify_fields_step(TypeClassFrame *f, Diagnostics *diagnostics)
{
    for (;;) {
        AstNode *declaration = f->node;
        switch (f->state) {
        case CLASS_START:
            if (!declaration) return CLASS_COMPLETE;
            if (declaration->kind == AST_VARIANT) {
                f->result = type_class_combine(f->result, constant_classify(declaration->as.variant.tag, diagnostics));
                f->arm = declaration->as.variant.arms; f->state = CLASS_FIELD_ARMS; break;
            }
            if (declaration->kind != AST_VAR_DECL && declaration->kind != AST_CONST_DECL) {
                f->result = CONSTANT_CLASS_UNKNOWN; return CLASS_COMPLETE;
            }
            if (declaration->as.declaration.type)
                return class_child(f, CLASS_FIELD_TYPE, CLASS_TYPE, declaration->as.declaration.type, NULL);
            f->state = CLASS_FIELD_VALUES;
            break;
        case CLASS_FIELD_TYPE:
            f->result = type_class_combine(f->result, f->child_result); f->state = CLASS_FIELD_VALUES;
            break;
        case CLASS_FIELD_VALUES: {
            if (declaration->as.declaration.value)
                f->result = type_class_combine(f->result, constant_classify(declaration->as.declaration.value, diagnostics));
            AstNode *address = declaration->as.declaration.address;
            if (address) {
                f->result = type_class_combine(f->result, constant_classify(address->as.address.value, diagnostics));
                if (address->as.address.bits)
                    return class_child(f, CLASS_FIELD_BITS, CLASS_TYPE, address->as.address.bits->as.single.value, NULL);
            }
            f->node = declaration->next; f->state = CLASS_START;
            break;
        }
        case CLASS_FIELD_BITS:
            f->result = type_class_combine(f->result, f->child_result);
            f->node = declaration->next; f->state = CLASS_START;
            break;
        case CLASS_FIELD_ARM_RESULT:
            f->result = type_class_combine(f->result, f->child_result); f->state = CLASS_FIELD_ARMS;
            break;
        case CLASS_FIELD_ARMS:
            if (f->arm) {
                AstNode *arm = f->arm; f->arm = arm->next;
                return class_child(f, CLASS_FIELD_ARM_RESULT, CLASS_FIELDS, arm->as.arm.body, f->owner);
            }
            f->node = declaration->next; f->state = CLASS_START;
            break;
        default: return CLASS_MEMORY;
        }
    }
}

static TypeClassStep classify_definition_step(TypeClassFrame *f, Diagnostics *diagnostics)
{
    if (f->state == CLASS_DEFINITION_RESULT) {
        f->result = type_class_combine(f->result, f->child_result); f->state = CLASS_START;
    }
    while (f->pending.count) {
        AstNode *node = f->pending.items[--f->pending.count];
        if (!ast_nodes_push(&f->pending, node->next)) return CLASS_MEMORY;
        if (node->flags & AST_FLAG_ANNOTATION) continue;
        ConstantClass value;
        switch (node->kind) {
        case AST_ARRAY_TYPE: case AST_SET_TYPE: case AST_POINTER_TYPE:
        case AST_COLLECTION_TYPE: case AST_RECORD_TYPE: case AST_MODULE_TYPE: case AST_ENUMERATION:
            return class_child(f, CLASS_DEFINITION_RESULT, CLASS_TYPE, node, NULL);
        case AST_NAME: case AST_SELECT: case AST_APPLY: {
            AstNode *name = node->kind == AST_APPLY ? node->as.apply.callee : node;
            if (name->symbol && name->symbol->kind == SYMBOL_TYPE)
                return class_child(f, CLASS_DEFINITION_RESULT, CLASS_TYPE, node, NULL);
            value = name->symbol && name->symbol->kind == SYMBOL_PROCEDURE ? CONSTANT_CLASS_FIXED :
                constant_classify_for_type(node, diagnostics, f->owner);
            f->result = type_class_combine(f->result, value); continue;
        }
        case AST_LITERAL: case AST_UNARY: case AST_BINARY: case AST_DEREFERENCE:
        case AST_RANGE: case AST_STRUCTURED_CONSTANT:
            f->result = type_class_combine(f->result, constant_classify_for_type(node, diagnostics, f->owner)); continue;
        case AST_ALL: case AST_ACTUAL:
            f->result = type_class_combine(f->result, CONSTANT_CLASS_FIXED); continue;
        default: break;
        }
        AstNode *binder = NULL;
        switch (node->kind) {
        case AST_TYPE_DECL: case AST_CONST_DECL: case AST_VAR_DECL:
        case AST_PROCEDURE_DECL: case AST_FUNCTION_DECL: case AST_PARAMETER: case AST_RESULT:
            binder = node->as.declaration.names; break;
        case AST_BINDING: case AST_DISCRIMINANT: binder = node->as.binding.name; break;
        case AST_FOR: binder = node->as.for_stmt.name; break;
        case AST_CONVERTER_DECL: binder = node->as.converter.name; break;
        case AST_EXPORT_ITEM:
            if (node->as.export.target->kind != AST_RANGE) binder = node->as.export.target;
            break;
        default: break;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t length = ast_compilation_children(node, children);
        for (size_t i = 0; i < length; i++)
            if (children[i] != binder && !ast_nodes_push(&f->pending, children[i])) return CLASS_MEMORY;
    }
    return CLASS_COMPLETE;
}

static TypeClassFrame *new_type_class_frame(TypeClassFrame *parent, TypeClassKind kind,
    AstNode *node, AstNode *owner, AstNode *site)
{
    TypeClassFrame *frame = calloc(1, sizeof(*frame));
    if (!frame) return NULL;
    *frame = (TypeClassFrame){.parent = parent, .kind = kind, .node = node, .owner = owner,
        .site = node ? node : site, .result = CONSTANT_CLASS_MANIFEST};
    if (kind == CLASS_DEFINITION && !ast_nodes_push(&frame->pending, node)) { free(frame); return NULL; }
    return frame;
}

ConstantClass constant_type_class(AstNode *syntax, Diagnostics *diagnostics)
{
    if (!syntax) return CONSTANT_CLASS_UNKNOWN;
    TypeMeasureMemo *memo = NULL;
    TypeClassFrame *top = new_type_class_frame(NULL, CLASS_TYPE, syntax, NULL, syntax);
    ConstantClass result = CONSTANT_CLASS_UNKNOWN;
    if (!top) goto memory;
    while (top) {
        TypeClassStep step = top->kind == CLASS_TYPE ? classify_type_step(top, diagnostics, &memo) :
            top->kind == CLASS_FIELDS ? classify_fields_step(top, diagnostics) : classify_definition_step(top, diagnostics);
        if (step == CLASS_MEMORY) goto memory;
        if (step == CLASS_DESCEND) {
            TypeClassFrame *child = new_type_class_frame(top, top->child_kind, top->child, top->child_owner, top->site);
            if (!child) goto memory;
            top = child; continue;
        }
        result = top->result;
        TypeClassFrame *parent = top->parent;
        ast_nodes_dispose(&top->pending); free(top); top = parent;
        if (top) top->child_result = result;
    }
    free_type_measures(memo);
    return result;
memory:
    diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, top ? top->site->span : syntax->span,
        "out of memory while classifying a type");
    while (top) {
        TypeClassFrame *parent = top->parent;
        ast_nodes_dispose(&top->pending); free(top); top = parent;
    }
    free_type_measures(memo);
    return CONSTANT_CLASS_UNKNOWN;
}


bool constant_converter_manifest(AstNode *call, Diagnostics *diagnostics)
{
    if (!call || call->kind != AST_APPLY) return false;
    AstNode *callee = call->as.apply.callee;
    if (!callee->symbol || callee->symbol->kind != SYMBOL_CONVERTER) return false;
    if (callee->kind == AST_SELECT) {
        AstNode *base = callee->as.select.base;
        if (!base->symbol || base->symbol->kind != SYMBOL_TYPE) return false;
    }
    AstNode *d = callee->symbol->declaration;
    AstNode *types[] = {d->as.converter.source_type, d->as.converter.target_type};
    for (size_t i = 0; i < 2; i++) {
        if (types[i]->expression_type_state != 2 || !scalar_storage_size(types[i]->expression_type)) return false;
        AstNode *range = types[i]->expression_type.range;
        if (range && (constant_classify(range->as.range.lower, diagnostics) != CONSTANT_CLASS_MANIFEST ||
                      constant_classify(range->as.range.upper, diagnostics) != CONSTANT_CLASS_MANIFEST)) return false;
    }
    return true;
}

static bool converter_domain(ConstantValue value, ExpressionType type, Diagnostics *diagnostics)
{
    ConstantKind kind = type.kind == TYPE_INTEGER ? CONSTANT_INTEGER : type.kind == TYPE_BOOLEAN ?
        CONSTANT_BOOLEAN : type.kind == TYPE_CHAR ? CONSTANT_CHAR : CONSTANT_ENUM;
    if (value.kind != kind || (kind == CONSTANT_ENUM && !semantic_enum_equal(value.enum_type, type.identity))) return false;
    if (type.range) {
        int low, high;
        ConstantValue lower = constant_evaluate(type.range->as.range.lower, diagnostics);
        ConstantValue upper = constant_evaluate(type.range->as.range.upper, diagnostics);
        return constant_compare(value, lower, &low) && constant_compare(value, upper, &high) && low >= 0 && high <= 0;
    }
    if (kind == CONSTANT_ENUM) {
        size_t count = 0;
        for (AstNode *v = type.identity->as.enumeration.values; v; v = v->next) count++;
        return !value.negative && value.magnitude < count;
    }
    return true;
}

static ConstantValue converter_constant(AstNode *call, Diagnostics *diagnostics)
{
    if (!constant_converter_manifest(call, diagnostics)) return (ConstantValue){0};
    AstNode *argument = call->as.apply.arguments;
    if (!argument || argument->next) return (ConstantValue){0};
    ConstantValue value = argument->constant;
    if (value.kind == CONSTANT_UNKNOWN || value.kind == CONSTANT_ERROR) return value;
    AstNode *d = call->as.apply.callee->symbol->declaration;
    ExpressionType source = d->as.converter.source_type->expression_type;
    ExpressionType target = d->as.converter.target_type->expression_type;
    if (scalar_storage_size(source) != scalar_storage_size(target)) return (ConstantValue){0};
    /* Leave wrong-kind arguments to expression type diagnostics. */
    ConstantKind expected = source.kind == TYPE_INTEGER ? CONSTANT_INTEGER : source.kind == TYPE_BOOLEAN ?
        CONSTANT_BOOLEAN : source.kind == TYPE_CHAR ? CONSTANT_CHAR : CONSTANT_ENUM;
    if (value.kind != expected || (source.kind == TYPE_ENUM && !semantic_enum_equal(value.enum_type, source.identity))) return (ConstantValue){0};
    DiagnosticReportSection section = source.kind == TYPE_REAL || target.kind == TYPE_REAL ?
        REPORT_NONE : REPORT_EXPLICIT_CONVERSIONS;
    if (!converter_domain(value, source, diagnostics))
        return error_report(diagnostics, argument->span, section, "converter argument is outside the source type");
    uint64_t word = value.kind == CONSTANT_BOOLEAN ? (uint64_t)value.boolean :
        value.negative ? UINT64_C(0) - value.magnitude : value.magnitude;
    ConstantValue result = target.kind == TYPE_BOOLEAN ? boolean(word != 0) :
        (ConstantValue){.kind = target.kind == TYPE_CHAR ? CONSTANT_CHAR :
            target.kind == TYPE_ENUM ? CONSTANT_ENUM : CONSTANT_INTEGER, .magnitude = word,
            .enum_type = target.kind == TYPE_ENUM ? target.identity : NULL};
    if (target.kind == TYPE_INTEGER) {
        ConstantValue lower = constant_evaluate(target.range->as.range.lower, diagnostics);
        if (lower.negative && word > INT64_MAX) result = integer(UINT64_C(0) - word, true);
    }
    if (!converter_domain(result, target, diagnostics))
        return error_report(diagnostics, call->span, section, "converter result is outside the target type");
    return result;
}

static ConstantValue finish(AstNode *node, Diagnostics *diagnostics)
{
    if (node->symbol && node->symbol->standard == STANDARD_COLLECTION_NIL) return (ConstantValue){.kind = CONSTANT_NIL, .pointer_type = node->symbol->declaration->as.declaration.type};
    ConstantValue set;
    if (constant_set_evaluate(node, diagnostics, &set))
        return diagnostics->errors ? (ConstantValue){.kind = CONSTANT_ERROR} : set;
    switch (node->kind) {
    case AST_LITERAL:
        if (node->as.literal.kind == TOKEN_REAL) {
            char *end;
            errno = 0;
            double value = strtod(node->as.literal.text, &end);
            if (end != node->as.literal.text + node->as.literal.length)
                return error(diagnostics, node->span, "invalid real literal");
            if (errno == ERANGE && isinf(value))
                return error(diagnostics, node->span, "real literal exceeds the Binary64 range");
            return (ConstantValue){.kind = CONSTANT_REAL, .real = value};
        }
        return node->as.literal.kind == TOKEN_NUMBER ? number(node, diagnostics) :
            constant_literal(node, diagnostics);
    case AST_NAME: case AST_SELECT: {
        if (constant_measure_receiver(node))
            return constant_type_measure(constant_measure_receiver(node), node->symbol->standard == STANDARD_TYPE_ALIGNMENT, diagnostics);
        if (node->kind == AST_SELECT && node->symbol &&
            node->symbol->standard == STANDARD_STRING_LENGTH) {
            bool literal;
            AstNode *application;
            AstNode *length = semantic_string_length(node->as.select.base, &literal, &application);
            if (node->standard_argument) length = node->standard_argument;
            if (application && (application->kind != AST_APPLY || !length || length->next))
                return error_report(diagnostics, application->span, REPORT_ARRAY_TYPES,
                             "String prototype requires exactly one length argument");
            if (!length) return (ConstantValue){0};
            ConstantValue result = length->constant;
            if (literal && result.kind == CONSTANT_STRING) return integer(result.magnitude, false);
            if (!semantic_check_string_argument(diagnostics, length, result))
                return (ConstantValue){.kind = CONSTANT_ERROR};
            return result;
        }
        AstNode *value = definition(node);
        if (value) {
            AstNode *decl = node->symbol->declaration;
            if (value->constant.kind == CONSTANT_ERROR) return value->constant;
            AstNode *record = constant_record_type(node);
            if (record) {
                if (constant_record_type(value) &&
                    (!value->parentheses || same_aggregate_form(record, value, NULL))) return value->constant;
                if (value->kind == AST_STRUCTURED_CONSTANT || value->parentheses)
                    return (ConstantValue){.array_value = value};
                return (ConstantValue){0};
            }
            if (value->constant.kind == CONSTANT_STRING) return value->constant;
            AstNode *shape = constant_array_type(node);
            if (shape) {
                AstNode *source_shape = constant_array_type(value);
                if (source_shape && array_rank(source_shape) == array_rank(shape))
                    return (ConstantValue){.array_value = value->constant.array_value,
                                           .array_grouping = value->constant.array_grouping};
                if (value->kind == AST_STRUCTURED_CONSTANT || value->parentheses)
                    return (ConstantValue){.array_value = value};
                return (ConstantValue){0};
            }
            if (array_type(decl->as.declaration.type)) return (ConstantValue){0};
            return value->constant;
        }
        Symbol *symbol = node->symbol;
        if (symbol && symbol->kind == SYMBOL_ENUM_VALUE && symbol->declaration &&
            symbol->declaration->kind == AST_ENUMERATION) {
            uint64_t ordinal = 0;
            for (AstNode *name = symbol->declaration->as.enumeration.values;
                 name; name = name->next, ordinal++)
                if (name->symbol == symbol)
                    return (ConstantValue){.kind = CONSTANT_ENUM, .magnitude = ordinal,
                                           .enum_type = symbol->declaration};
        }
        if (symbol && symbol->kind == SYMBOL_CONSTANT && !symbol->declaration &&
            symbol->scope && !symbol->scope->parent) {
            if (!strcmp(symbol->name, "true")) return boolean(true);
            if (!strcmp(symbol->name, "false")) return boolean(false);
        }
        return (ConstantValue){0};
    }
    case AST_APPLY: return scalar_standard_callee(node) ? scalar_standard_constant(node, diagnostics) :
        converter_constant(node, diagnostics);
    case AST_STRUCTURED_CONSTANT:
        for (AstNode *item = node->as.list.items; item; item = item->next)
            if (item->constant.kind == CONSTANT_ERROR) return item->constant;
        return (ConstantValue){.array_value = node};
    case AST_BINARY: return binary(node, diagnostics);
    case AST_UNARY: {
        ConstantValue value = node->as.unary.operand->constant;
        if (node->as.unary.op == AST_NOT && value.kind == CONSTANT_BOOLEAN)
            return boolean(!value.boolean);
        if (node->as.unary.op == AST_NEGATE && value.kind == CONSTANT_REAL)
            return (ConstantValue){.kind = CONSTANT_REAL, .real = -value.real};
        if (node->as.unary.op == AST_NEGATE && value.kind == CONSTANT_INTEGER) {
            if (!value.negative && value.magnitude > UINT64_C(9223372036854775808))
                return error(diagnostics, node->operator_span,
                             "constant arithmetic exceeds the 64-bit target range");
            return integer(value.magnitude, !value.negative);
        }
        return value.kind == CONSTANT_ERROR ? value : (ConstantValue){0};
    }
    default: return (ConstantValue){0};
    }
}

ConstantValue constant_evaluate(AstNode *node, Diagnostics *diagnostics)
{
    if (node && node->constant_state == 1) return (ConstantValue){0};
    if (!node) return (ConstantValue){0};
    size_t count = 0, capacity = 64;
    Frame *stack = malloc(capacity * sizeof(*stack));
    if (!stack) return error(diagnostics, node->span,
                            "out of memory while evaluating constant expression");
    stack[count++] = (Frame){.node = node};
    while (count) {
        Frame *frame = &stack[count - 1];
        AstNode *current = frame->node;
        if (current->constant_state == 2) { count--; continue; }
        if (frame->stage == 0) current->constant_state = 1;
        AstNode *child = NULL;
        if (current->kind == AST_BINARY) {
            if (frame->stage == 0) child = current->as.binary.left;
            else if (frame->stage == 1 &&
                     current->as.binary.left->constant.kind != CONSTANT_ERROR &&
                     !short_circuit(current) &&
                     ((current->as.binary.op != AST_AND &&
                       current->as.binary.op != AST_OR &&
                       current->as.binary.op != AST_IMPLIES) ||
                      current->as.binary.left->constant.kind == CONSTANT_BOOLEAN))
                child = current->as.binary.right;
        } else if (current->kind == AST_APPLY && scalar_standard_callee(current)) {
            AstNode *argument = current->as.apply.arguments;
            if (frame->stage == 0) child = argument;
            else if (frame->stage == 1 && argument) child = argument->next;
        } else if (current->kind == AST_APPLY) {
            if (frame->stage == 0) {
                frame->array = constant_array_type(current->as.apply.callee);
                AstNode *index = current->as.apply.arguments;
                if (!index || index->next) frame->array = NULL;
                if (frame->array) { array_domain(frame); child = current->as.apply.callee; }
                else if (constant_converter_manifest(current, diagnostics) && index && !index->next) child = index;
            } else if (frame->array) {
                if (frame->stage == 1) {
                    if (current->as.apply.callee->constant.kind == CONSTANT_ERROR) {
                        current->constant = current->as.apply.callee->constant;
                        frame->array = NULL;
                    } else if (constant_classify(current->as.apply.callee, diagnostics) != CONSTANT_CLASS_MANIFEST)
                        frame->array = NULL;
                    else child = current->as.apply.arguments;
                }
                else if (frame->stage == 2) child = frame->lower;
                else if (frame->stage == 3) child = frame->upper;
                else if (frame->stage == 4) {
                    frame->selected = array_component(frame, diagnostics);
                    child = frame->selected;
                }
            }
        } else if (current->kind == AST_SELECT && current->symbol && current->symbol->kind == SYMBOL_FIELD) {
            if (frame->stage == 0) {
                frame->array = constant_record_type(current->as.select.base);
                frame->record = frame->array != NULL;
                if (frame->record) child = current->as.select.base;
            } else if (frame->record && frame->stage == 1) {
                frame->selected = record_component(frame, diagnostics);
                child = frame->selected;
            }
        } else if (current->kind == AST_STRUCTURED_CONSTANT) {
            if (frame->stage == 0) frame->next = current->as.list.items;
            child = frame->next;
            if (child) frame->next = child->next;
        } else if (frame->stage == 0) {
            if (current->kind == AST_UNARY) child = current->as.unary.operand;
            else if (current->kind == AST_NAME || current->kind == AST_SELECT)
                child = definition(current);
        }
        frame->stage++;
        if (!child && frame->array && !frame->record && frame->stage <= 4) continue;
        if (child) {
            if (child->constant_state == 1) {
                current->constant = error(diagnostics, current->span,
                                          "cyclic constant value dependency");
                diagnostic_emit(diagnostics, DIAGNOSTIC_NOTE, child->span,
                                "constant value dependency returns here");
                current->constant_state = 2;
                count--;
                continue;
            }
            if (count == capacity) {
                size_t next = capacity * 2;
                Frame *grown = next < capacity || next > (size_t)-1 / sizeof(*grown) ?
                    NULL : realloc(stack, next * sizeof(*grown));
                if (!grown) {
                    ConstantValue failure = error(diagnostics, current->span,
                        "out of memory while evaluating constant expression");
                    for (size_t i = 0; i < count; i++) {
                        stack[i].node->constant = failure;
                        stack[i].node->constant_state = 2;
                    }
                    free(stack);
                    return failure;
                }
                stack = grown;
                capacity = next;
            }
            stack[count++] = (Frame){.node = child};
        } else {
            if (frame->selected) {
                ConstantValue selected = frame->selected->constant;
                if (frame->record && selected.kind != CONSTANT_ERROR &&
                    (constant_array_type(current) || constant_record_type(current))) {
                    if (frame->selected->kind == AST_STRUCTURED_CONSTANT || constant_array_type(frame->selected) ||
                        constant_record_type(frame->selected) ||
                        selected.kind == CONSTANT_STRING) current->constant = selected;
                    else current->constant = (ConstantValue){.array_value = frame->selected,
                                                            .array_grouping = frame->selected_grouping};
                } else if (!frame->record && selected.kind != CONSTANT_ERROR &&
                    (constant_array_type(frame->array->as.type_form.element) ||
                     constant_record_type(frame->array->as.type_form.element))) {
                    AstNode *selected_shape = constant_array_type(frame->selected);
                    AstNode *element_shape = constant_array_type(frame->array->as.type_form.element);
                    if (frame->selected->kind == AST_STRUCTURED_CONSTANT ||
                        (selected_shape && element_shape && array_rank(selected_shape) == array_rank(element_shape)) ||
                        constant_record_type(frame->selected))
                        current->constant = (ConstantValue){.array_value = selected.array_value,
                                                           .record_value_type = selected.record_value_type,
                                                           .array_grouping = selected.array_grouping};
                    else current->constant = (ConstantValue){.array_value = frame->selected,
                                                            .array_grouping = frame->selected_grouping};
                } else current->constant = selected;
            }
            else if (current->constant.kind != CONSTANT_ERROR)
                current->constant = finish(current, diagnostics);
            if (current->constant.array_value && !current->constant.record_value_type)
                current->constant.record_value_type = constant_record_type(current);
            current->constant_state = 2;
            count--;
        }
    }
    free(stack);
    return node->constant;
}

bool semantic_check_constants(SemanticContext *context)
{
    /* Evaluate written constant declarations only. Synthetic components
     * are lazy queries, including projected built-ins that retain their kind.
     * Executable expressions require reachability before folding is safe.
     */
    for (Scope *scope = context->scopes; scope; scope = scope->next_allocated)
        for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next) {
            AstNode *declaration = symbol->declaration;
            if (symbol->kind == SYMBOL_CONSTANT && symbol->standard == STANDARD_NONE && declaration &&
                declaration->kind == AST_CONST_DECL)
                constant_evaluate(declaration->as.declaration.value, &context->diagnostics);
        }
    return context->diagnostics.errors == 0 && semantic_check_bounds(context);
}
