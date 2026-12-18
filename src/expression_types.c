#include "semantic.h"
#include "scalar_standard.h"
#include "set_values.h"
#include "type_access.h"
#include "record_model.h"
#include "ast_pairs.h"
#include <stdlib.h>
#include <string.h>

typedef struct TypeFrame {
    AstNode *node, *dependencies[2];
    size_t count, next;
} TypeFrame;

static ExpressionType type(TypeKind kind)
{
    return (ExpressionType){.kind = kind};
}

const char *expression_type_name(ExpressionType t)
{
    static const char *const names[] = {
        "unknown", "invalid", "Integer", "Boolean", "Char", "enumeration", "array",
        "record", "unsupported type", "routine without a result", "set", "pointer", "collection", "StorageUnit", "Real"
    };
    return names[t.kind];
}

static bool scalar(ExpressionType t)
{
    return t.kind >= TYPE_INTEGER && t.kind <= TYPE_ENUM;
}

static bool aggregate(ExpressionType t)
{
    return t.kind == TYPE_ARRAY || t.kind == TYPE_RECORD || t.kind == TYPE_SET;
}

static bool compatible(SemanticContext *c, ExpressionType a, ExpressionType b)
{
    if (a.kind == TYPE_COLLECTION && b.kind == TYPE_COLLECTION)
        return semantic_collection_type_equality(c, a, b) != SCALAR_TYPES_DIFFERENT;
    if (a.kind == TYPE_POINTER && b.kind == TYPE_POINTER)
        return semantic_pointer_type_equality(c, a, b) != SCALAR_TYPES_DIFFERENT;
    if (a.kind == TYPE_SET && b.kind == TYPE_SET) {
        if ((a.identity->flags ^ b.identity->flags) & AST_FLAG_PACKED) return false;
        ExpressionType x = semantic_expression_type(c, a.identity->as.type_form.element);
        ExpressionType y = semantic_expression_type(c, b.identity->as.type_form.element);
        return semantic_scalar_type_equality(c, x, y) != SCALAR_TYPES_DIFFERENT;
    }
    return a.kind == b.kind && (a.kind != TYPE_ENUM || semantic_enum_equal(a.identity, b.identity));
}

ScalarTypeEquality semantic_scalar_type_equality(SemanticContext *c,
                                                ExpressionType a, ExpressionType b)
{
    if (a.kind == TYPE_REAL || b.kind == TYPE_REAL)
        return a.kind == b.kind ? SCALAR_TYPES_EQUAL : SCALAR_TYPES_DIFFERENT;
    if (a.kind == TYPE_STORAGE_UNIT && b.kind == TYPE_STORAGE_UNIT) return SCALAR_TYPES_EQUAL;
    if (!scalar(a) || !scalar(b)) return SCALAR_TYPES_UNKNOWN;
    if (!compatible(c, a, b) || (!a.range != !b.range)) return SCALAR_TYPES_DIFFERENT;
    if (a.range == b.range) return SCALAR_TYPES_EQUAL;
    AstNode *left[] = {a.range->as.range.lower, a.range->as.range.upper};
    AstNode *right[] = {b.range->as.range.lower, b.range->as.range.upper};
    bool known = true;
    for (size_t i = 0; i < 2; i++) {
        ConstantValue x = constant_evaluate(left[i], &c->diagnostics);
        ConstantValue y = constant_evaluate(right[i], &c->diagnostics);
        int comparison;
        if (!constant_compare(x, y, &comparison)) known = false;
        else if (comparison) return SCALAR_TYPES_DIFFERENT;
    }
    return known ? SCALAR_TYPES_EQUAL : SCALAR_TYPES_UNKNOWN;
}

static const char *operator_name(AstOperator op)
{
    static const char *const names[] = {
        "-", "not", "+", "-", "*", "div", "mod", "xor", "=", "not =",
        "<", "<=", ">", ">=", "in", "not in", "and", "or", "->"
    };
    return names[op];
}

static AstNode *definition(Symbol *s)
{
    if (!s) return NULL;
    AstNode *d = s->definition ? s->definition : s->declaration;
    if (!d) return NULL;
    switch (d->kind) {
    case AST_CONVERTER_DECL: return d->as.converter.target_type;
    case AST_MODULE_TYPE: return d; /* The optional module identifier denotes self. */
    case AST_TYPE_DECL: return d->as.declaration.type;
    case AST_CONST_DECL: case AST_VAR_DECL: case AST_PARAMETER: case AST_RESULT:
        return d->as.declaration.type ? d->as.declaration.type : d->as.declaration.value;
    case AST_DISCRIMINANT: return d->type_instance ? d->type_instance : d->as.binding.value;
    case AST_BINDING: return d->as.binding.value;
    case AST_FOR: return d->as.for_stmt.generator;
    case AST_FUNCTION_DECL:
        d = s->declaration->as.declaration.result;
        return d ? d->as.declaration.type : NULL;
    default: return NULL;
    }
}

static TypeFrame frame(AstNode *n)
{
    TypeFrame f = {.node = n};
    if (n->kind == AST_UNARY) f.dependencies[f.count++] = n->as.unary.operand;
    else if (n->kind == AST_BINARY) {
        f.dependencies[f.count++] = n->as.binary.left;
        f.dependencies[f.count++] = n->as.binary.right;
    } else if (n->kind == AST_RANGE) {
        f.dependencies[f.count++] = n->as.range.lower;
        f.dependencies[f.count++] = n->as.range.upper;
    } else if (n->kind == AST_NAME || n->kind == AST_SELECT) {
        AstNode *d = n->type_instance ? n->type_instance : definition(n->symbol);
        if (d) f.dependencies[f.count++] = d;
    } else if (n->kind == AST_APPLY) {
        f.dependencies[f.count++] = n->type_instance ? n->type_instance : n->as.apply.callee;
    } else if (n->kind == AST_DEREFERENCE) {
        f.dependencies[f.count++] = n->as.dereference.operand;
    } else if (n->kind == AST_ARRAY_TYPE) {
        f.dependencies[f.count++] = n->as.type_form.element;
    }
    return f;
}

static ExpressionType value_type(AstNode *n)
{
    return n ? n->expression_type : type(TYPE_UNKNOWN);
}

static DiagnosticReportSection operator_report_section(AstOperator op)
{
    switch (op) {
    case AST_MULTIPLY: case AST_DIVIDE: case AST_MODULO:
        return REPORT_MULTIPLYING_OPERATORS;
    case AST_NEGATE: case AST_ADD: case AST_SUBTRACT: case AST_XOR:
        return REPORT_ADDING_OPERATORS;
    case AST_EQUAL: case AST_NOT_EQUAL: case AST_LESS: case AST_LESS_EQUAL:
    case AST_GREATER: case AST_GREATER_EQUAL: case AST_IN: case AST_NOT_IN:
        return REPORT_RELATIONAL_OPERATORS;
    case AST_NOT: case AST_AND: case AST_OR: case AST_IMPLIES:
        return REPORT_LOGICAL_OPERATORS;
    default: return REPORT_NONE;
    }
}

static ExpressionType expected_operand(SemanticContext *c, AstNode *n,
                                       AstNode *operand, TypeKind expected)
{
    ExpressionType t = value_type(operand);
    if (t.kind == TYPE_ERROR) return t;
    if (t.denotes_type || t.kind == TYPE_VOID || t.kind == TYPE_ARRAY || t.kind == TYPE_RECORD || t.kind == TYPE_SET || t.kind == TYPE_POINTER || t.kind == TYPE_COLLECTION || t.kind == TYPE_STORAGE_UNIT || (scalar(t) && t.kind != expected)) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                        operator_report_section(n->kind == AST_UNARY ? n->as.unary.op : n->as.binary.op),
                        "operator '%s' requires %s operands; found %s%s",
                        operator_name(n->kind == AST_UNARY ? n->as.unary.op : n->as.binary.op),
                        expression_type_name(type(expected)), t.denotes_type ? "type " : "",
                        expression_type_name(t));
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, operand->span,
                        "incompatible operand is here");
        return type(TYPE_ERROR);
    }
    return t.kind == expected ? type(expected) : type(TYPE_UNKNOWN);
}

static ExpressionType finish(SemanticContext *c, TypeFrame *f)
{
    AstNode *n = f->node;
    switch (n->kind) {
    case AST_SYMBOL:
        if (n->scope == c->predefined && !strcmp(n->as.text.data, "Real"))
            return (ExpressionType){.kind = TYPE_REAL, .denotes_type = true};
        if (n->scope == c->predefined && !strcmp(n->as.text.data, "StorageUnit"))
            return (ExpressionType){.kind = TYPE_STORAGE_UNIT, .denotes_type = true};
        return type(TYPE_OTHER);
    case AST_LITERAL:
        if (n->as.literal.kind == TOKEN_STRING)
            return (ExpressionType){.kind = TYPE_ARRAY, .identity = semantic_literal_string_type(c, n)};
        return type(n->as.literal.kind == TOKEN_REAL ? TYPE_REAL : n->as.literal.kind == TOKEN_NUMBER ? TYPE_INTEGER :
                    n->as.literal.kind == TOKEN_CHARACTER ? TYPE_CHAR : TYPE_OTHER);
    case AST_NAME: case AST_SELECT: {
        Symbol *s = n->symbol;
        if (!s) return type(TYPE_UNKNOWN);
        if (scalar_standard_symbol(s)) return scalar_standard_type(c, n, false);
        if (s->kind == SYMBOL_PROCEDURE || (s->kind == SYMBOL_FUNCTION &&
            s->declaration && !s->declaration->as.declaration.result)) return type(TYPE_VOID);
        if (s->standard == STANDARD_STRING_LENGTH) return type(TYPE_INTEGER);
        if (s->kind == SYMBOL_ENUM_VALUE)
            return (ExpressionType){.kind = TYPE_ENUM, .identity = s->declaration};
        if (s->scope == c->predefined && !s->declaration) {
            ExpressionType t = type(!strcmp(s->name, "Real") ? TYPE_REAL : !strcmp(s->name, "Integer") ? TYPE_INTEGER :
                !strcmp(s->name, "Boolean") || !strcmp(s->name, "true") ||
                !strcmp(s->name, "false") ? TYPE_BOOLEAN :
                !strcmp(s->name, "Char") ? TYPE_CHAR : !strcmp(s->name, "StorageUnit") ? TYPE_STORAGE_UNIT : TYPE_OTHER);
            t.denotes_type = s->kind == SYMBOL_TYPE;
            return t;
        }
        ExpressionType t = value_type(f->count ? f->dependencies[0] : NULL);
        if (s->declaration && s->declaration->kind == AST_FOR) {
            /* Module generators become a local instance and a constant
             * copy before their controlled value has its final type. */
            if (t.kind == TYPE_OTHER) return type(TYPE_UNKNOWN);
            if (t.kind == TYPE_SET) t = semantic_expression_type(c, t.identity->as.type_form.element);
        }
        t.denotes_type = s->kind == SYMBOL_TYPE;
        if (t.kind == TYPE_POINTER && s->kind == SYMBOL_TYPE && n->kind == AST_SELECT)
            t.collection = semantic_pointer_collection_projection(c, t, n);
        return t;
    }
    case AST_ENUMERATION:
        return (ExpressionType){.kind = TYPE_ENUM, .identity = n, .denotes_type = true};
    case AST_RANGE: {
        ExpressionType a = value_type(n->as.range.lower), b = value_type(n->as.range.upper);
        if (a.kind == TYPE_ERROR || b.kind == TYPE_ERROR) return type(TYPE_ERROR);
        if ((a.kind != TYPE_UNKNOWN && !scalar(a)) || (b.kind != TYPE_UNKNOWN && !scalar(b))) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span,
                a.kind == TYPE_REAL || b.kind == TYPE_REAL ? REPORT_NONE : REPORT_SUBRANGE_TYPES,
                "subrange bounds require ordered simple values; found %s and %s",
                expression_type_name(a), expression_type_name(b));
            return type(TYPE_ERROR);
        }
        if (!scalar(a) || !scalar(b)) return type(TYPE_UNKNOWN);
        if (a.denotes_type || b.denotes_type || !compatible(c, a, b)) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_SUBRANGE_TYPES,
                            "subrange bounds must be values of the same simple type");
            return type(TYPE_ERROR);
        }
        a.denotes_type = true;
        a.range = n;
        return a;
    }
    case AST_UNARY:
        if (n->as.unary.op == AST_NEGATE && value_type(n->as.unary.operand).kind == TYPE_REAL)
            return type(TYPE_REAL);
        return expected_operand(c, n, n->as.unary.operand,
            n->as.unary.op == AST_NOT ? TYPE_BOOLEAN : TYPE_INTEGER);
    case AST_BINARY: {
        AstOperator op = n->as.binary.op;
        ExpressionType a = value_type(n->as.binary.left), b = value_type(n->as.binary.right);
        if (a.kind == TYPE_ERROR || b.kind == TYPE_ERROR) return type(TYPE_ERROR);
        if (a.kind == TYPE_REAL || b.kind == TYPE_REAL || op == AST_REAL_DIVIDE) {
            if (a.kind != TYPE_REAL || b.kind != TYPE_REAL || a.denotes_type || b.denotes_type) {
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                    "real operators require two Real values; convert integers explicitly");
                return type(TYPE_ERROR);
            }
            if (op >= AST_EQUAL && op <= AST_GREATER_EQUAL) return type(TYPE_BOOLEAN);
            if (op == AST_ADD || op == AST_SUBTRACT || op == AST_MULTIPLY || op == AST_REAL_DIVIDE)
                return type(TYPE_REAL);
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                "this operator is not defined for Real values");
            return type(TYPE_ERROR);
        }
        if (a.kind == TYPE_STORAGE_UNIT || b.kind == TYPE_STORAGE_UNIT) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                REPORT_STANDARD_SIMPLE_TYPES, "StorageUnit values have no value operators");
            return type(TYPE_ERROR);
        }
        if (a.kind == TYPE_COLLECTION || b.kind == TYPE_COLLECTION) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                REPORT_POINTER_COLLECTION_TYPES, "collections have no value operators");
            return type(TYPE_ERROR);
        }
        if (op == AST_IN || op == AST_NOT_IN) {
            if (b.kind == TYPE_SET) {
                ExpressionType base = semantic_expression_type(c, b.identity->as.type_form.element);
                if (!a.denotes_type && !b.denotes_type && scalar(a) && compatible(c, a, base))
                    return type(TYPE_BOOLEAN);
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                    "set membership requires a simple value compatible with the set base type");
                return type(TYPE_ERROR);
            }
            if (a.kind == TYPE_POINTER || b.kind == TYPE_POINTER) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                    "membership does not accept pointer operands"); return type(TYPE_ERROR);
            }
            if (b.denotes_type && scalar(b)) {
                bool compatible_value = !a.denotes_type && scalar(a) && compatible(c, a, b);
                if (compatible_value && (b.range || b.kind != TYPE_INTEGER)) return type(TYPE_BOOLEAN);
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span,
                    compatible_value ? REPORT_NONE : REPORT_RELATIONAL_OPERATORS,
                    "range membership requires a compatible simple value and a finite index type");
                return type(TYPE_ERROR);
            }
            if (a.kind == TYPE_UNKNOWN || b.kind == TYPE_UNKNOWN ||
                (b.kind == TYPE_OTHER && !semantic_component_shape(c, n->as.binary.right)))
                return type(TYPE_UNKNOWN);
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                "membership requires a set value or an index type");
            return type(TYPE_ERROR);
        }
        if (a.kind == TYPE_POINTER || b.kind == TYPE_POINTER) {
            if (a.kind != TYPE_POINTER || b.kind != TYPE_POINTER || a.denotes_type || b.denotes_type ||
                !compatible(c, a, b) || (op != AST_EQUAL && op != AST_NOT_EQUAL)) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                    "pointer comparison requires '=' or 'not =' and pointers into the same collection");
                return type(TYPE_ERROR);
            }
            return type(TYPE_BOOLEAN);
        }
        if (a.kind == TYPE_SET || b.kind == TYPE_SET) {
            if (a.kind != TYPE_SET || b.kind != TYPE_SET || a.denotes_type || b.denotes_type ||
                !compatible(c, a, b)) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, operator_report_section(op),
                    "operator '%s' requires values of the same set type", operator_name(op));
                return type(TYPE_ERROR);
            }
            if (op == AST_ADD || op == AST_SUBTRACT || op == AST_MULTIPLY || op == AST_XOR) return a;
            if (op == AST_EQUAL || op == AST_NOT_EQUAL || op == AST_LESS_EQUAL || op == AST_GREATER_EQUAL)
                return type(TYPE_BOOLEAN);
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, operator_report_section(op),
                "operator '%s' is not defined for sets", operator_name(op));
            return type(TYPE_ERROR);
        }
        if (op == AST_XOR) {
            if (!scalar(a) && !scalar(b) && a.kind != TYPE_VOID && b.kind != TYPE_VOID &&
                a.kind != TYPE_ARRAY && b.kind != TYPE_ARRAY && a.kind != TYPE_RECORD && b.kind != TYPE_RECORD) return type(TYPE_UNKNOWN);
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_ADDING_OPERATORS,
                            "operator 'xor' requires set operands");
            return type(TYPE_ERROR);
        }
        if (op >= AST_EQUAL && op <= AST_GREATER_EQUAL) {
            AstNode *left_shape = a.kind == TYPE_OTHER ? semantic_component_shape(c, n->as.binary.left) : NULL;
            AstNode *right_shape = b.kind == TYPE_OTHER ? semantic_component_shape(c, n->as.binary.right) : NULL;
            bool left_module = left_shape && left_shape->kind == AST_MODULE_TYPE;
            bool right_module = right_shape && right_shape->kind == AST_MODULE_TYPE;
            if ((left_module || right_module) &&
                (a.denotes_type || b.denotes_type ||
                 (!left_module && a.kind != TYPE_UNKNOWN && a.kind != TYPE_ERROR) ||
                 (!right_module && b.kind != TYPE_UNKNOWN && b.kind != TYPE_ERROR))) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                    "module comparison requires two module values");
                return type(TYPE_ERROR);
            }
            if (left_module && right_module) {
                if (op != AST_EQUAL && op != AST_NOT_EQUAL) {
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                        "modules support only '=' and 'not =' comparisons");
                    return type(TYPE_ERROR);
                }
                return type(TYPE_BOOLEAN);
            }
            if (a.denotes_type || b.denotes_type || a.kind == TYPE_VOID || b.kind == TYPE_VOID ||
                ((scalar(a) || a.kind == TYPE_ARRAY || a.kind == TYPE_RECORD) && (scalar(b) || b.kind == TYPE_ARRAY || b.kind == TYPE_RECORD) && !compatible(c, a, b))) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                                "comparison requires compatible values; found %s%s and %s%s",
                                a.denotes_type ? "type " : "", expression_type_name(a),
                                b.denotes_type ? "type " : "", expression_type_name(b));
                if (a.kind == TYPE_ENUM && b.kind == TYPE_ENUM && !semantic_enum_equal(a.identity, b.identity))
                    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, b.identity->span,
                                    "right operand belongs to a different enumeration");
                return type(TYPE_ERROR);
            }
            if ((a.kind == TYPE_ARRAY && b.kind == TYPE_ARRAY) || (a.kind == TYPE_RECORD && b.kind == TYPE_RECORD)) {
                if (op != AST_EQUAL && op != AST_NOT_EQUAL) {
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->operator_span, REPORT_RELATIONAL_OPERATORS,
                                    "%s support only '=' and 'not =' comparisons", a.kind == TYPE_RECORD ? "records" : "arrays");
                    return type(TYPE_ERROR);
                }
                return type(TYPE_BOOLEAN);
            }
            return type(scalar(a) && scalar(b) ? TYPE_BOOLEAN : TYPE_UNKNOWN);
        }
        TypeKind expected = op == AST_AND || op == AST_OR || op == AST_IMPLIES ?
            TYPE_BOOLEAN : TYPE_INTEGER;
        a = expected_operand(c, n, n->as.binary.left, expected);
        if (a.kind == TYPE_ERROR) return a;
        b = expected_operand(c, n, n->as.binary.right, expected);
        if (b.kind == TYPE_ERROR) return b;
        return type(a.kind == expected && b.kind == expected ? expected : TYPE_UNKNOWN);
    }
    case AST_APPLY: {
        if (scalar_standard_callee(n)) return scalar_standard_type(c, n, false);
        ExpressionType t = value_type(n->type_instance ? n->type_instance : n->as.apply.callee);
        if (n->type_instance) return t;
        if (t.kind == TYPE_SET && t.denotes_type) { t.denotes_type = false; return t; }
        if (t.kind == TYPE_COLLECTION && !t.denotes_type) {
            t = semantic_expression_type(c, t.identity->as.type_form.element);
            t.denotes_type = false; return t;
        }
        if (t.kind == TYPE_ARRAY && !t.denotes_type &&
            !(n->as.apply.callee->symbol && (n->as.apply.callee->symbol->kind == SYMBOL_FUNCTION ||
              n->as.apply.callee->symbol->kind == SYMBOL_CONVERTER))) {
            t = value_type(t.identity->as.type_form.element);
            t.denotes_type = false;
        }
        return t;
    }
    case AST_ARRAY_TYPE:
        return (ExpressionType){.kind = TYPE_ARRAY, .identity = n, .denotes_type = true};
    case AST_RECORD_TYPE:
        return (ExpressionType){.kind = TYPE_RECORD, .identity = n, .denotes_type = true};
    case AST_SET_TYPE:
        return (ExpressionType){.kind = TYPE_SET, .identity = n, .denotes_type = true};
    case AST_POINTER_TYPE:
        return (ExpressionType){.kind = TYPE_POINTER, .identity = n, .collection = n->as.type_form.element, .denotes_type = true};
    case AST_COLLECTION_TYPE:
        return (ExpressionType){.kind = TYPE_COLLECTION, .identity = n, .denotes_type = true};
    case AST_DEREFERENCE: {
        ExpressionType pointer = value_type(n->as.dereference.operand);
        AstNode *collection = semantic_pointer_collection(pointer);
        AstNode *shape = collection ? semantic_component_shape(c, collection) : NULL;
        if (pointer.kind == TYPE_ERROR || pointer.kind == TYPE_UNKNOWN) return pointer;
        if (!shape || shape->kind != AST_COLLECTION_TYPE || pointer.denotes_type) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span,
                pointer.kind == TYPE_REAL || (pointer.kind == TYPE_POINTER && !pointer.denotes_type) ?
                    REPORT_NONE : REPORT_REFERENCED_VARIABLES,
                "dereference requires a pointer value");
            return type(TYPE_ERROR);
        }
        ExpressionType result = semantic_expression_type(c, shape->as.type_form.element);
        result.denotes_type = false; return result;
    }
    case AST_MODULE_TYPE:
        return (ExpressionType){.kind = TYPE_OTHER, .denotes_type = true};
    default: return type(TYPE_OTHER);
    }
}

ExpressionType semantic_expression_type(SemanticContext *c, AstNode *node)
{
    if (!node) return type(TYPE_UNKNOWN);
    TypeFrame *stack = NULL;
    size_t count = 0, capacity = 0;
    AstNode *pending = node;
    for (;;) {
        if (pending && !pending->expression_type_state) {
            if (count == capacity) {
                size_t size = capacity ? capacity * 2 : 32;
                TypeFrame *grown = size < capacity || size > (size_t)-1 / sizeof(*grown) ?
                    NULL : realloc(stack, size * sizeof(*grown));
                if (!grown) {
                    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, pending->span,
                                    "out of memory while checking expression types");
                    for (size_t i = 0; i < count; i++) stack[i].node->expression_type_state = 0;
                    free(stack);
                    return type(TYPE_ERROR);
                }
                stack = grown;
                capacity = size;
            }
            pending->expression_type_state = 1;
            stack[count++] = frame(pending);
        }
        if (!count) break;
        TypeFrame *f = &stack[count - 1];
        if (f->next < f->count) { pending = f->dependencies[f->next++]; continue; }
        f->node->expression_type = finish(c, f);
        f->node->expression_type_state = 2;
        count--;
        pending = NULL;
    }
    free(stack);
    return node->expression_type;
}

static bool value_operation(SemanticContext *c, AstNode *value,
                              AstNode *syntax, AstNode *site, const char *operation)
{
    ExpressionType type = semantic_expression_type(c, value);
    if (!scalar(type) && type.kind != TYPE_REAL && type.kind != TYPE_STORAGE_UNIT && !aggregate(type)) return true;
    if (!syntax) syntax = semantic_value_type_syntax(value);
    if (!syntax || semantic_type_operation_visible(syntax, site->scope, operation)) return true;
    SourceSpan span = type.kind == TYPE_SET && (site->kind == AST_UNARY || site->kind == AST_BINARY) ?
        site->operator_span : site->span;
    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, span,
        type.kind == TYPE_REAL ? REPORT_NONE : REPORT_MODULE_EXPORTING,
        "opaque %s type does not export operation '%s' in this scope",
        type.kind == TYPE_SET ? "set" : aggregate(type) ? "aggregate" : "scalar", operation);
    return false;
}

/* Inspect written component types, independently of native layout and of
 * whether a containing assertion is emitted. Unknown values remain deferred. */
static bool aggregate_domains(SemanticContext *c, AstNode *required,
                              AstNode *provided, AstNode *site)
{
    /* Record member binding requires a valid semantic context. Do not turn
     * an earlier type error into a spurious allocation failure here. */
    if (c->diagnostics.errors) return false;
    AstPairs pending = {0}, seen = {0};
    RecordTemplate *records = NULL;
    size_t errors = c->diagnostics.errors;
    if (!ast_pairs_push(&pending, required, provided)) goto no_memory;
    while (pending.count && c->diagnostics.errors == errors) {
        AstPair pair = pending.items[--pending.count];
        if (!pair.left || !pair.right) continue;
        bool visited = false;
        for (size_t i = 0; i < seen.count; i++)
            if (seen.items[i].left == pair.left && seen.items[i].right == pair.right) { visited = true; break; }
        if (visited) continue;
        if (!ast_pairs_push(&seen, pair.left, pair.right)) goto no_memory;
        ExpressionType x = semantic_expression_type(c, pair.left);
        ExpressionType y = semantic_expression_type(c, pair.right);
        if (x.kind != y.kind) continue;
        if (aggregate(x) && !semantic_require_value_domain(c, pair.left, pair.right, site)) continue;
        if (x.kind == TYPE_SET) {
            if (!ast_pairs_push(&pending, x.identity->as.type_form.element, y.identity->as.type_form.element)) goto no_memory;
        } else if (x.kind == TYPE_ARRAY) {
            if (!ast_pairs_push(&pending, x.identity->as.type_form.index, y.identity->as.type_form.index) ||
                !ast_pairs_push(&pending, x.identity->as.type_form.element, y.identity->as.type_form.element)) goto no_memory;
        } else if (x.kind == TYPE_RECORD) {
            RecordTemplate *rx = record_model_get(c, &records, x.identity);
            RecordTemplate *ry = record_model_get(c, &records, y.identity);
            if (!rx || !ry || !record_model_alternatives(c, rx) || !record_model_alternatives(c, ry)) goto no_memory;
            for (RecordComponent *fx = rx->components, *fy = ry->components; fx && fy; fx = fx->next, fy = fy->next) {
                if (!fx->name || !fy->name || strcmp(fx->name->symbol->name, fy->name->symbol->name)) break;
                AstNode *tx = fx->declaration->as.declaration.type;
                AstNode *ty = fy->declaration->as.declaration.type;
                if (!tx) tx = semantic_value_type_syntax(fx->name);
                if (!ty) ty = semantic_value_type_syntax(fy->name);
                if (!ast_pairs_push(&pending, tx, ty)) goto no_memory;
            }
            for (RecordAlternative *ax = rx->alternatives, *ay = ry->alternatives;
                 ax && ay; ax = ax->next, ay = ay->next)
                if (!ast_pairs_push(&pending, ax->shape, ay->shape)) goto no_memory;
        } else if ((x.kind >= TYPE_INTEGER && x.kind <= TYPE_ENUM) || x.kind == TYPE_STORAGE_UNIT) {
            if (!semantic_require_value_domain(c, pair.left, pair.right, site)) {
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, pair.left->span,
                    "required aggregate component type is declared here");
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, pair.right->span,
                    "provided aggregate component type is declared here");
            }
        }
    }
    ast_pairs_dispose(&pending); ast_pairs_dispose(&seen); record_model_destroy(records);
    return c->diagnostics.errors == errors;
no_memory:
    ast_pairs_dispose(&pending); ast_pairs_dispose(&seen); record_model_destroy(records);
    if (c->diagnostics.errors == errors)
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, site->span,
            "out of memory while checking aggregate scalar domains");
    return false;
}

static bool value_domain(SemanticContext *c, AstNode *required,
                           AstNode *value, AstNode *site, bool copy)
{
    ExpressionType actual = semantic_expression_type(c, value);
    ExpressionType expected = required ? semantic_expression_type(c, required) : actual;
    AstNode *provided = semantic_value_type_syntax(value);
    if (aggregate(actual) && expected.kind == actual.kind) {
        if (copy && (!value_operation(c, value, required, site, ":=") ||
                     !value_operation(c, value, provided, site, ":="))) return false;
        return aggregate_domains(c, required, provided, site);
    }
    if ((!scalar(actual) && actual.kind != TYPE_REAL && actual.kind != TYPE_STORAGE_UNIT) ||
        (!scalar(expected) && expected.kind != TYPE_REAL && expected.kind != TYPE_STORAGE_UNIT)) return true;
    if (copy && (!value_operation(c, value, required, site, ":=") ||
                 !value_operation(c, value, provided, site, ":="))) return false;
    return semantic_require_value_domain(c, required, provided, site);
}

/* Case labels and end markers compare values; they do not copy them. */
static bool case_value_domain(SemanticContext *c, AstNode *selector, AstNode *label)
{
    if (label->kind == AST_RANGE &&
        !value_operation(c, selector, NULL, label, "case range")) return false;
    AstNode *bounds[] = {label->kind == AST_RANGE ? label->as.range.lower : label,
        label->kind == AST_RANGE ? label->as.range.upper : NULL};
    for (size_t i = 0; i < 2 && bounds[i]; i++) {
        if (!value_domain(c, semantic_value_type_syntax(selector), bounds[i], bounds[i], false) ||
            !value_operation(c, bounds[i], NULL, bounds[i], "=")) return false;
    }
    return true;
}

static DiagnosticReportSection compatibility_report_section(SemanticContext *c,
    AstNode *required, AstNode *provided)
{
    return semantic_expression_type(c, required).kind == TYPE_REAL ||
        semantic_expression_type(c, provided).kind == TYPE_REAL ? REPORT_NONE : REPORT_TYPE_COMPATIBILITY;
}

static bool scalar_manifest_arguments(SemanticContext *c, Symbol *prototype,
    AstNode *required, AstNode *provided, AstNode *site, bool owner, const char *category)
{
    AstNode *parameters = prototype && prototype->declaration ? prototype->declaration->as.declaration.parameters : NULL;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            AstNode *a = semantic_type_argument(required, name->symbol);
            AstNode *b = semantic_type_argument(provided, name->symbol);
            if (!a || !b) continue;
            AstNode *av = a->as.declaration.value, *bv = b->as.declaration.value;
            if (constant_classify(av, &c->diagnostics) != CONSTANT_CLASS_MANIFEST ||
                constant_classify(bv, &c->diagnostics) != CONSTANT_CLASS_MANIFEST) continue;
            ConstantValue x = constant_evaluate(av, &c->diagnostics), y = constant_evaluate(bv, &c->diagnostics);
            if (x.kind == CONSTANT_UNKNOWN || y.kind == CONSTANT_UNKNOWN ||
                x.kind == CONSTANT_ERROR || y.kind == CONSTANT_ERROR || constant_equal(x, y)) continue;
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, site->span,
                compatibility_report_section(c, required, provided),
                owner ? "opaque %s exporting module argument '%s' does not match" :
                "opaque %s prototype argument '%s' does not match", category, name->as.text.data);
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, name->span,
                "prototype parameter is declared here");
            return false;
        }
    return true;
}

bool semantic_require_value_domain(SemanticContext *c, AstNode *required,
                                    AstNode *provided, AstNode *site)
{
    const char *category = aggregate(semantic_expression_type(c, required ? required : provided)) ? "aggregate" : "scalar";
    Symbol *left = semantic_type_identity(required, site->scope);
    Symbol *right = semantic_type_identity(provided, site->scope);
    if (left && left->projection_origin) left = left->projection_origin;
    if (right && right->projection_origin) right = right->projection_origin;
    if (left == right) {
        if (!scalar_manifest_arguments(c, left, required, provided, site, false, category)) return false;
        AstNode *a = left ? semantic_scalar_exporting_module(c, required) : NULL;
        AstNode *b = left ? semantic_scalar_exporting_module(c, provided) : NULL;
        for (; a && b; a = semantic_enclosing_module(a), b = semantic_enclosing_module(b)) {
            Symbol *prototype = semantic_module_body_identifier(a);
            if (!scalar_manifest_arguments(c, prototype, a, b, site, true, category)) return false;
        }
        return true;
    }
    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, site->span,
        compatibility_report_section(c, required, provided),
        "%s value requires the same opaque type", category);
    if (left) diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, left->span,
        "required opaque type '%s' is declared here", left->name);
    if (right) diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, right->span,
        "provided opaque type '%s' is declared here", right->name);
    return false;
}


bool semantic_check_scalar_assignment(SemanticContext *c, AstNode *required,
                                      AstNode *value, AstNode *site)
{
    return value_domain(c, required, value, site, true);
}

static void require_value_report(SemanticContext *c, AstNode *n, ExpressionType expected,
                                  const char *purpose, DiagnosticReportSection section)
{
    ExpressionType actual = semantic_expression_type(c, n);
    if (actual.kind == TYPE_ERROR || expected.kind == TYPE_ERROR) return;
    if (actual.kind == TYPE_REAL || expected.kind == TYPE_REAL) {
        if (actual.kind != TYPE_REAL || expected.kind != TYPE_REAL || actual.denotes_type)
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, n->span,
                "%s requires %s; found %s; convert Real and integer values explicitly",
                purpose, expression_type_name(expected), expression_type_name(actual));
        return;
    }
    if (actual.kind == TYPE_VOID) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, section,
                        "%s requires a value; this routine has no result", purpose);
        return;
    }
    if (actual.kind == TYPE_POINTER && expected.kind == TYPE_POINTER && !compatible(c, actual, expected)) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, section,
            "%s requires pointers into the same collection", purpose);
        AstNode *destination = semantic_pointer_collection(expected), *source = semantic_pointer_collection(actual);
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, destination->symbol ? destination->symbol->span : destination->span,
            "destination collection is declared here");
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, source->symbol ? source->symbol->span : source->span,
            "source collection is declared here"); return;
    }
    if (actual.kind == TYPE_SET && expected.kind == TYPE_SET && !compatible(c, actual, expected)) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, section,
            "%s requires a set with the same base type", purpose);
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, expected.identity->as.type_form.element->span,
            "destination set base type is defined here");
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, actual.identity->as.type_form.element->span,
            "source set base type is defined here");
        return;
    }
    if (actual.denotes_type || ((scalar(actual) || actual.kind == TYPE_ARRAY || actual.kind == TYPE_RECORD || actual.kind == TYPE_SET || actual.kind == TYPE_POINTER || actual.kind == TYPE_COLLECTION) &&
        (scalar(expected) || expected.kind == TYPE_ARRAY || expected.kind == TYPE_RECORD || expected.kind == TYPE_SET || expected.kind == TYPE_POINTER || expected.kind == TYPE_COLLECTION) && !compatible(c, actual, expected))) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, section,
                        "%s requires %s; found %s%s", purpose,
                        expression_type_name(expected), actual.denotes_type ? "type " : "",
                        expression_type_name(actual));
        if (actual.kind == TYPE_ENUM && expected.kind == TYPE_ENUM && !semantic_enum_equal(actual.identity, expected.identity)) {
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, expected.identity->span,
                            "destination enumeration is defined here");
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, actual.identity->span,
                            "source enumeration is defined here");
        }
    } else if (actual.kind == TYPE_SET && expected.kind == TYPE_SET) {
        /* Manifest base types completely determine structural set identity. */
    } else if (actual.kind == TYPE_POINTER && expected.kind == TYPE_POINTER &&
               semantic_pointer_type_equality(c, actual, expected) == SCALAR_TYPES_EQUAL) {
    } else if (actual.kind == TYPE_COLLECTION && expected.kind == TYPE_COLLECTION &&
               semantic_collection_type_equality(c, actual, expected) == SCALAR_TYPES_EQUAL) {
    } else if (!scalar(actual) || !scalar(expected) ||
               (expected.range && semantic_scalar_type_equality(c, expected, actual) != SCALAR_TYPES_EQUAL))
        c->deferred_types++; /* Subrange value checks belong to lowering. */
}

static DiagnosticReportSection prototype_argument_report_section(AstNode *formal)
{
    Scope *scope = formal->symbol ? formal->symbol->scope : formal->scope;
    AstNode *declaration = scope && scope->kind == SCOPE_PROTOTYPE ? scope->owner : NULL;
    return semantic_prototype_report_section(declaration && declaration->kind == AST_TYPE_DECL ? declaration->symbol : NULL);
}

static void prototype_argument_types(SemanticContext *c, AstNode *instance)
{
    if (instance->type_arguments_checked) return;
    instance->type_arguments_checked = true;
    for (AstNode *argument = instance->type_arguments; argument; argument = argument->next) {
        AstNode *actual = argument->as.declaration.value;
        AstNode *formal = argument->as.declaration.names;
        DiagnosticReportSection section = prototype_argument_report_section(formal);
        if (!actual || actual->kind == AST_ACTUAL) { c->deferred_types++; continue; }
        ExpressionType expected = semantic_expression_type(c, argument->as.declaration.type);
        size_t errors = c->diagnostics.errors;
        char purpose[256];
        snprintf(purpose, sizeof(purpose), "argument for prototype parameter '%s'", formal->as.text.data);
        value_domain(c, argument->as.declaration.type, actual, actual, true);
        require_value_report(c, actual, expected, purpose, section);
        if (c->diagnostics.errors == errors && expected.range) {
            ConstantValue value = constant_evaluate(actual, &c->diagnostics);
            ConstantValue lower = constant_evaluate(expected.range->as.range.lower, &c->diagnostics);
            ConstantValue upper = constant_evaluate(expected.range->as.range.upper, &c->diagnostics);
            int lo, hi;
            if (constant_compare(value, lower, &lo) && constant_compare(value, upper, &hi) && (lo < 0 || hi > 0))
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, actual->span,
                                expected.kind == TYPE_REAL ? REPORT_NONE : section,
                                "%s is outside the declared subrange", purpose);
        }
        if (c->diagnostics.errors != errors)
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, formal->span,
                            "prototype parameter '%s' is declared here", formal->as.text.data);
    }
}

/* Grouping/count checks remain with literal lowering. This walk checks
 * scalar domains even when a surrounding branch produces no target code. */
static void structured_constant_domains(SemanticContext *c, AstNode *required, AstNode *value)
{
    if (c->diagnostics.errors) return;
    c->deferred_types++; /* Grouping, component counts and native bounds remain with lowering. */
    AstPairs pending = {0};
    RecordTemplate *records = NULL;
    size_t errors = c->diagnostics.errors;
    if (!ast_pairs_push(&pending, required, value)) goto no_memory;
    while (pending.count && c->diagnostics.errors == errors) {
        AstPair pair = pending.items[--pending.count];
        if (!pair.left || !pair.right) continue;
        ExpressionType expected = semantic_expression_type(c, pair.left);
        ExpressionType actual = semantic_expression_type(c, pair.right);
        bool list = pair.right->kind == AST_STRUCTURED_CONSTANT;
        AstNode *item = list ? pair.right->as.list.items : pair.right;
        if (expected.kind == TYPE_RECORD && (list || (pair.right->parentheses && actual.kind != TYPE_RECORD))) {
            RecordTemplate *record = record_model_get(c, &records, expected.identity);
            if (!record) goto no_memory;
            for (RecordComponent *field = record->components; field && item; field = field->next) {
                if (!field->name) continue;
                AstNode *type = field->declaration->as.declaration.type;
                if (!type) type = semantic_value_type_syntax(field->name);
                if (!ast_pairs_push(&pending, type, item)) goto no_memory;
                item = list ? item->next : NULL;
            }
        } else if (expected.kind == TYPE_ARRAY && (list || (pair.right->parentheses && actual.kind != TYPE_ARRAY))) {
            for (; item; item = list ? item->next : NULL)
                if (!ast_pairs_push(&pending, expected.identity->as.type_form.element, item)) goto no_memory;
        } else (void)value_domain(c, pair.left, pair.right, pair.right, true);
    }
    ast_pairs_dispose(&pending); record_model_destroy(records);
    return;
no_memory:
    ast_pairs_dispose(&pending); record_model_destroy(records);
    if (c->diagnostics.errors == errors)
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, value->span,
            "out of memory while checking structured constant domains");
}

static void array_constant_items(SemanticContext *c, AstNode *value, ExpressionType array)
{
    c->deferred_types++; /* Component count and native layout are checked during lowering. */
    ExpressionType element = semantic_expression_type(c, array.identity->as.type_form.element);
    AstNode *items = value->kind == AST_STRUCTURED_CONSTANT ? value->as.list.items : value;
    for (AstNode *item = items; item; item = value->kind == AST_STRUCTURED_CONSTANT ? item->next : NULL) {
        if (element.kind == TYPE_RECORD && (item->kind == AST_STRUCTURED_CONSTANT ||
            (item->parentheses && semantic_expression_type(c, item).kind != TYPE_RECORD)))
            structured_constant_domains(c, element.identity, item);
        else if (element.kind == TYPE_ARRAY && (item->kind == AST_STRUCTURED_CONSTANT ||
            (item->parentheses && scalar(semantic_expression_type(c, item)))))
            array_constant_items(c, item, element);
        else if (item->kind == AST_STRUCTURED_CONSTANT && scalar(element))
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, item->span,
                            element.kind == TYPE_REAL ? REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
                            "array constant component requires %s; found a structured constant",
                            expression_type_name(element));
        else {
            value_domain(c, array.identity->as.type_form.element, item, item, true);
            require_value_report(c, item, element, "array constant component", REPORT_CONSTANTS_VARIABLES);
        }
        ConstantClass classification = constant_classify(item, &c->diagnostics);
        if (classification == CONSTANT_CLASS_UNKNOWN) c->deferred_types++;
        else if (classification != CONSTANT_CLASS_MANIFEST)
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, item->span,
                            semantic_expression_type(c, item).kind == TYPE_REAL ? REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
                            "array constant components must be manifest");
    }
}

/* Sets have manifest simple domains. Their storage width is a lowering
 * decision; the semantic check imposes no machine-word cardinality limit. */
static void set_type_rules(SemanticContext *c, AstNode *set)
{
    AstNode *syntax = set->as.type_form.element;
    ExpressionType base = semantic_expression_type(c, syntax);
    if (base.kind == TYPE_ERROR || base.kind == TYPE_UNKNOWN) return;
    bool unbounded_integer = base.kind == TYPE_INTEGER && !base.range;
    if (!base.denotes_type || !scalar(base) || unbounded_integer) {
        DiagnosticReportSection section = base.kind == TYPE_REAL ||
            (base.denotes_type && unbounded_integer) ? REPORT_NONE : REPORT_SET_TYPES;
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, syntax->span, section,
            "set base requires a finite simple type other than StorageUnit");
        return;
    }
    /* Template formals are checked after actual substitution. A copied set
     * lives in its application scope, including inside record prototypes. */
    for (Scope *scope = set->scope; scope; scope = scope->parent)
        if (scope->kind == SCOPE_PROTOTYPE && scope->owner &&
            scope->owner->kind == AST_TYPE_DECL && scope->owner->as.declaration.parameters) return;
    bool manifest = constant_type_class(syntax, &c->diagnostics) == CONSTANT_CLASS_MANIFEST;
    AstNodes arguments = {0};
    if (!semantic_scalar_context_arguments(c, syntax, &arguments)) manifest = false;
    for (size_t i = 0; i < arguments.count; i++)
        manifest &= constant_classify(arguments.items[i]->as.declaration.value, &c->diagnostics) == CONSTANT_CLASS_MANIFEST;
    ast_nodes_dispose(&arguments);
    if (!manifest)
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, syntax->span, REPORT_SET_TYPES,
            "set base type must be manifest");
}

static void set_element_bound(SemanticContext *c, AstNode *site, ConstantValue value,
                               ConstantValue lower, ConstantValue upper)
{
    int lo, hi;
    if (constant_compare(value, lower, &lo) && constant_compare(value, upper, &hi) && (lo < 0 || hi > 0))
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, site->span, REPORT_EXPRESSIONS,
            "set element is outside the base type range");
}

static void set_element_domain(SemanticContext *c, AstNode *base, AstNode *item)
{
    ExpressionType value = semantic_expression_type(c, item);
    if (value.denotes_type && value.range && !semantic_type_identity(item, item->scope)) {
        value_domain(c, base, value.range->as.range.lower, item, false);
        value_domain(c, base, value.range->as.range.upper, item, false);
    } else semantic_require_value_domain(c, base,
        value.denotes_type ? item : semantic_value_type_syntax(item), item);
}

static void set_constructor(SemanticContext *c, ExpressionType set, AstNode *actual, bool conditional)
{
    ExpressionType base = semantic_expression_type(c, set.identity->as.type_form.element);
    ConstantValue lower, upper;
    bool bounded = !conditional && constant_simple_bounds(set.identity->as.type_form.element, &lower, &upper, &c->diagnostics);
    for (AstNode *item = actual; item; item = item->next) {
        if (item->kind == AST_ALL) continue;
        ExpressionType value = semantic_expression_type(c, item);
        if (value.kind == TYPE_ERROR) continue;
        if (!scalar(value) || !compatible(c, value, base)) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, item->span,
                value.kind == TYPE_REAL ? REPORT_NONE : REPORT_EXPRESSIONS,
                "set element requires a value or simple type compatible with the base type");
            continue;
        }
        set_element_domain(c, set.identity->as.type_form.element, item);
        if (value.denotes_type) {
            if (value.kind == TYPE_INTEGER && !value.range) {
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, item->span, REPORT_EXPRESSIONS,
                    "set element type requires a finite simple type");
                continue;
            }
            ConstantValue first, last;
            if (bounded && constant_simple_bounds(item, &first, &last, &c->diagnostics)) {
                int comparison;
                /* Empty intervals add no elements, even outside the domain. */
                if (constant_compare(first, last, &comparison) && comparison <= 0) {
                    set_element_bound(c, item, first, lower, upper);
                    set_element_bound(c, item, last, lower, upper);
                }
            }
        } else if (bounded) set_element_bound(c, item, constant_evaluate(item, &c->diagnostics), lower, upper);
    }
}

static void file_call_types(SemanticContext *c, AstNode *callee, AstNode *actual,
    const FileDataOperation *operation)
{
    StandardKind kind = operation->kind;
    AstNode *shape = semantic_component_shape(c, callee->as.select.base);
    Symbol *receiver = shape ? semantic_module_body_identifier(shape) : NULL;
    bool binary = receiver && receiver->standard == STANDARD_BINARY_FILE_TYPE;
    size_t position = 0;
    for (AstNode *arg = actual; arg && position < operation->arguments; arg = arg->next, position++) {
        ExpressionType supplied = semantic_expression_type(c, arg);
        if (position == operation->arguments - 1) {
            AstNode *status = c->builtin_program->as.program.declarations->as.declaration.type;
            if (supplied.kind != TYPE_ERROR && supplied.kind != TYPE_UNKNOWN &&
                (supplied.denotes_type || semantic_component_shape(c, arg) != status))
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, arg->span,
                    "file status parameter requires an IO.Status variable");
            continue;
        }
        bool array = position == 0 && (kind == STANDARD_FILE_READ_LINE ||
            kind == STANDARD_FILE_READ_BYTES || kind == STANDARD_FILE_WRITE_BYTES || kind == STANDARD_FILE_WRITE_TEXT);
        bool integer = position > 0 || kind == STANDARD_FILE_READ_BYTE || kind == STANDARD_FILE_WRITE_BYTE;
        bool text = !binary && (kind == STANDARD_FILE_WRITE || kind == STANDARD_FILE_WRITE_FIELD || kind == STANDARD_FILE_WRITE_TEXT);
        bool valid = !supplied.denotes_type;
        if (supplied.kind == TYPE_UNKNOWN || supplied.kind == TYPE_ERROR) continue;
        if (array || (text && supplied.kind == TYPE_ARRAY)) {
            ExpressionType element = supplied.kind == TYPE_ARRAY ?
                semantic_expression_type(c, supplied.identity ? supplied.identity->as.type_form.element : NULL) : type(TYPE_ERROR);
            bool bytes = kind == STANDARD_FILE_READ_BYTES || kind == STANDARD_FILE_WRITE_BYTES;
            bool literal = text && constant_evaluate(arg, &c->diagnostics).kind == CONSTANT_STRING;
            valid &= literal || (element.kind == (bytes ? TYPE_INTEGER : TYPE_CHAR) && (!bytes || element.range));
        } else if (integer) valid &= supplied.kind == TYPE_INTEGER;
        else valid &= supplied.kind == TYPE_INTEGER || supplied.kind == TYPE_BOOLEAN || supplied.kind == TYPE_CHAR || supplied.kind == TYPE_REAL;
        if (!valid)
            diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, arg->span,
                "file operation '%s' argument %zu requires %s", operation->name, position + 1,
                array ? (kind == STANDARD_FILE_READ_LINE || kind == STANDARD_FILE_WRITE_TEXT ? "a one-dimensional Char array" : "a one-dimensional integer array") :
                integer ? "an integer value" : text ? "a simple value or Char array" : "an integer, Boolean or Char value");
    }
}

static void call_types(SemanticContext *c, AstNode *callee, AstNode *actual, bool conditional)
{
    if (scalar_standard_symbol(callee->symbol)) {
        Symbol *standard = callee->symbol;
        bool domain = scalar_standard_uses_domain(standard->standard);
        AstNode *required = domain ? standard->standard_receiver : NULL;
        if (required && !semantic_expression_type(c, required).denotes_type)
            required = semantic_value_type_syntax(required);
        for (AstNode *argument = actual; argument; argument = argument->next)
            value_domain(c, required, argument, argument, false);
        AstNode call = {.kind = AST_APPLY, .span = callee->span, .as.apply = {.callee = callee, .arguments = actual}};
        (void)scalar_standard_type(c, &call, true); return;
    }
    ExpressionType selected = semantic_expression_type(c, callee);
    if (selected.kind == TYPE_COLLECTION && !selected.denotes_type) {
        if (!actual || actual->next) diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, callee->span,
            REPORT_REFERENCED_VARIABLES,
            "collection access requires exactly one pointer");
        else {
            AstNode pointer = {.kind = AST_POINTER_TYPE, .as.type_form = {.element = callee}};
            require_value_report(c, actual, (ExpressionType){.kind = TYPE_POINTER, .identity = &pointer},
                                 "collection index", REPORT_REFERENCED_VARIABLES);
        }
        return;
    }
    bool prototype = callee->symbol && callee->symbol->kind == SYMBOL_TYPE &&
        callee->symbol->declaration && callee->symbol->declaration->kind == AST_TYPE_DECL &&
        callee->symbol->declaration->as.declaration.parameters;
    if (selected.kind == TYPE_SET && selected.denotes_type && !prototype) {
        if (value_operation(c, callee, callee, callee, "set constructor"))
            set_constructor(c, selected, actual, conditional);
        return;
    }
    if (selected.kind == TYPE_ARRAY && !selected.denotes_type &&
        !(callee->symbol && (callee->symbol->kind == SYMBOL_FUNCTION || callee->symbol->kind == SYMBOL_CONVERTER))) {
        if (!actual || actual->next) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, callee->span, REPORT_INDEXED_VARIABLES,
                            "array access requires exactly one index");
            return;
        }
        ExpressionType index = semantic_expression_type(c, selected.identity->as.type_form.index);
        value_domain(c, selected.identity->as.type_form.index, actual, actual, false);
        require_value_report(c, actual, index, "array index", REPORT_INDEXED_VARIABLES);
        return;
    }
    Symbol *s = callee->symbol;
    if (s && s->kind == SYMBOL_CONVERTER) {
        size_t count = 0;
        for (AstNode *a = actual; a; a = a->next) count++;
        if (count != 1) {
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, callee->span,
                semantic_converter_report_section(c, s->declaration),
                "converter '%s' expects 1 argument, found %zu", s->name, count);
            return;
        }
        AstNode *source = s->declaration->as.converter.source_type;
        if (source->kind != AST_SYMBOL) {
            value_domain(c, source, actual, actual, false);
            require_value_report(c, actual, semantic_expression_type(c, source), "converter argument",
                semantic_converter_report_section(c, s->declaration));
        } else {
            SymbolKind expected = !strcmp(source->as.text.data, "function") ? SYMBOL_FUNCTION : SYMBOL_PROCEDURE;
            if ((actual->kind != AST_NAME && actual->kind != AST_SELECT) || !actual->symbol || actual->symbol->kind != expected)
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, actual->span,
                    semantic_expression_type(c, actual).kind == TYPE_REAL ? REPORT_NONE :
                        semantic_converter_report_section(c, s->declaration),
                    "converter argument requires a %s identifier", source->as.text.data);
        }
        return;
    }
    if (!s || (s->kind != SYMBOL_PROCEDURE && s->kind != SYMBOL_FUNCTION)) {
        c->deferred_types++;
        return;
    }
    if (s->standard >= STANDARD_COLLECTION_INDEX && s->standard <= STANDARD_COLLECTION_FREE) return;
    const FileDataOperation *file = semantic_file_data_operation(s->standard);
    if (file && callee->kind == AST_SELECT) {
        size_t position = 0;
        for (AstNode *argument = actual; argument; argument = argument->next, position++)
            value_operation(c, argument, NULL, argument,
                position + 1 == file->arguments ? ":=" : "file operation");
        file_call_types(c, callee, actual, file); return;
    }
    if (s->standard == STANDARD_READ || s->standard == STANDARD_READ_LN) {
        for (AstNode *a = actual; a; a = a->next) {
            value_operation(c, a, NULL, a, "IO.Read");
            ExpressionType t = semantic_expression_type(c, a);
            if (t.kind != TYPE_ERROR && t.kind != TYPE_INTEGER && t.kind != TYPE_BOOLEAN && t.kind != TYPE_CHAR && t.kind != TYPE_REAL)
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, a->span,
                                "IO input supports integer subrange, Boolean and Char variables");
        }
        return;
    }
    if (s->standard == STANDARD_WRITE || s->standard == STANDARD_WRITE_LN) {
        for (AstNode *a = actual; a; a = a->next) {
            value_operation(c, a, NULL, a, "IO.Write");
            ExpressionType t = semantic_expression_type(c, a);
            if (t.kind == TYPE_ERROR || t.kind == TYPE_INTEGER || t.kind == TYPE_BOOLEAN || t.kind == TYPE_CHAR || t.kind == TYPE_REAL) {
                if (t.denotes_type)
                    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, a->span,
                                    "IO output requires a value, found a type");
                continue;
            }
            ConstantValue value = constant_evaluate(a, &c->diagnostics);
            bool string_array = t.kind == TYPE_ARRAY && t.identity && (t.identity->flags & AST_FLAG_PACKED) &&
                semantic_expression_type(c, t.identity->as.type_form.element).kind == TYPE_CHAR;
            if (!string_array && value.kind != CONSTANT_STRING && value.kind != CONSTANT_ERROR)
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, a->span,
                                "IO output supports Integer, Boolean, Char and literal String values");
        }
        return;
    }
    AstNode *parameters = s->declaration->as.declaration.parameters;
    DiagnosticReportSection section = semantic_call_report_section(s);
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name && actual; name = name->next) {
            ExpressionType expected = semantic_expression_type(c, group->as.declaration.type);
            size_t errors = c->diagnostics.errors;
            char purpose[256];
            snprintf(purpose, sizeof(purpose), "argument for parameter '%s'", name->as.text.data);
            value_domain(c, group->as.declaration.type, actual, actual,
                !(group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)));
            require_value_report(c, actual, expected, purpose, section);
            if (group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)) {
                ExpressionType supplied = semantic_expression_type(c, actual);
                if (scalar(expected) && scalar(supplied) && compatible(c, expected, supplied) &&
                    semantic_scalar_type_equality(c, expected, supplied) == SCALAR_TYPES_DIFFERENT)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, actual->span,
                                    section == REPORT_NONE ? REPORT_NONE : REPORT_BINDING,
                                    "reference parameter requires identical scalar types, including subrange bounds");
            }
            if (c->diagnostics.errors != errors)
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, name->span,
                                "parameter '%s' of '%s' is declared here", name->as.text.data, s->name);
            actual = actual->next;
        }
}

static void return_type(SemanticContext *c, AstNode *n)
{
    if (n->as.transfer.guard) {
        value_operation(c, n->as.transfer.guard, NULL, n->as.transfer.guard, "Boolean context");
        require_value_report(c, n->as.transfer.guard, type(TYPE_BOOLEAN), "return condition", REPORT_ESCAPE_STATEMENTS);
    }
    Scope *scope = n->scope;
    while (scope && scope->kind != SCOPE_ROUTINE) scope = scope->parent;
    AstNode *owner = scope ? scope->owner : NULL;
    if (!n->as.transfer.value) return; /* The result may have been assigned separately. */
    if (!owner || owner->kind != AST_FUNCTION_DECL || !owner->as.declaration.result) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_ESCAPE_STATEMENTS,
                        "return with a value requires a function result declaration");
        return;
    }
    AstNode *result = owner->as.declaration.result;
    size_t errors = c->diagnostics.errors;
    value_domain(c, result->as.declaration.type, n->as.transfer.value, n, true);
    require_value_report(c, n->as.transfer.value,
                  semantic_expression_type(c, result->as.declaration.type), "function return", REPORT_ESCAPE_STATEMENTS);
    if (c->diagnostics.errors != errors)
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, result->span,
                        "function result is declared here");
}

static bool mathematical_integer(ExpressionType t)
{
    return t.kind == TYPE_INTEGER && !t.range;
}

static void integer_storage_error(SemanticContext *c, AstNode *type, const char *message)
{
    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, type->span, "%s", message);
    Symbol *symbol = (type->kind == AST_NAME || type->kind == AST_SELECT) ? type->symbol : NULL;
    if (symbol && symbol->kind == SYMBOL_TYPE && symbol->declaration)
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, symbol->span,
                        "type '%s' is an alias of Integer", symbol->name);
}

bool semantic_check_expressions(SemanticContext *c)
{
    if (!c->names_started || c->diagnostics.errors) return false;
    c->deferred_types = 0;
    typedef struct ExpressionTask { AstNode *node; bool conditional; } ExpressionTask;
    ExpressionTask *nodes = NULL;
    size_t count = 0, capacity = 0;
    AstNode *n = c->program;
    bool conditional = false;
    while (n) {
        semantic_collection_rules(c, n);
        if (n->type_arguments) prototype_argument_types(c, n);
        if (n->kind == AST_CONVERTER_DECL) {
            AstNode *types[] = {n->as.converter.source_type, n->as.converter.target_type};
            for (size_t i = 0; i < 2; i++) {
                if (!i && types[i]->kind == AST_SYMBOL) continue;
                ExpressionType t = semantic_expression_type(c, types[i]);
                if (t.kind != TYPE_UNKNOWN && t.kind != TYPE_ERROR && !t.denotes_type)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, types[i]->span,
                        semantic_converter_report_section(c, n),
                        "converter %s requires a type, found a value", i ? "target" : "source");
                if (mathematical_integer(t))
                    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, types[i]->span,
                        "converter %s type Integer has no storage representation", i ? "target" : "source");
            }
        }
        if (n->kind == AST_TYPE_DECL || n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL ||
            n->kind == AST_PARAMETER || n->kind == AST_RESULT) {
            AstNode *declared = n->as.declaration.type;
            if (declared && declared->kind != AST_FORWARD) {
                if (declared->kind == AST_SELECT && declared->symbol &&
                    !strcmp(declared->as.select.field, "ObjectType") &&
                    declared->symbol->declaration->as.declaration.parameters)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, declared->span, REPORT_PROTOTYPES,
                        "collection object type prototype requires actual parameters");
                ExpressionType t = semantic_expression_type(c, declared);
                if (mathematical_integer(t)) {
                    if (n->kind == AST_VAR_DECL)
                        integer_storage_error(c, declared,
                            "variables of type Integer are not allowed; declare an integer subrange");
                    else if (n->kind == AST_RESULT)
                        integer_storage_error(c, declared, "function result variable requires an Integer subrange");
                    else if (n->kind == AST_PARAMETER && (n->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)))
                        integer_storage_error(c, declared, "variable parameter requires an Integer subrange");
                }
                if (t.kind != TYPE_UNKNOWN && t.kind != TYPE_ERROR && !t.denotes_type)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, declared->span,
                                    t.kind == TYPE_REAL ? REPORT_NONE : REPORT_TYPES,
                                    "declaration requires a type, found a value of type %s",
                                    expression_type_name(t));
                if (n->kind == AST_RESULT && semantic_type_has_final_action(c, declared))
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR,
                        n->as.declaration.names->span, REPORT_FUNCTION_DECLARATIONS,
                        "function result type containing final actions is not assignable");
            }
            if ((n->kind == AST_PARAMETER && !(n->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))) ||
                n->kind == AST_RESULT)
                value_operation(c, n->as.declaration.names, declared, n, ":=");
        }
        if (n->kind == AST_SET_TYPE) set_type_rules(c, n);
        if (n->kind == AST_ARRAY_TYPE) {
            ExpressionType index = semantic_expression_type(c, n->as.type_form.index);
            ExpressionType element = semantic_expression_type(c, n->as.type_form.element);
            AstNode *index_shape = index.kind == TYPE_OTHER ?
                semantic_component_shape(c, n->as.type_form.index) : NULL;
            if (mathematical_integer(index))
                integer_storage_error(c, n->as.type_form.index, "array index type requires a finite Integer subrange");
            if (mathematical_integer(element))
                integer_storage_error(c, n->as.type_form.element, "array component type requires an Integer subrange");
            if (index.kind != TYPE_UNKNOWN && index.kind != TYPE_ERROR &&
                (!index.denotes_type || index.kind == TYPE_ARRAY || index.kind == TYPE_RECORD || index.kind == TYPE_SET || index.kind == TYPE_POINTER || index.kind == TYPE_COLLECTION || index.kind == TYPE_STORAGE_UNIT ||
                 (index_shape && index_shape->kind == AST_MODULE_TYPE)))
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->as.type_form.index->span,
                                REPORT_ARRAY_TYPES,
                                "array index declaration requires a simple type");
            if (element.kind != TYPE_UNKNOWN && element.kind != TYPE_ERROR && !element.denotes_type)
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->as.type_form.element->span,
                                REPORT_ARRAY_TYPES,
                                "array component declaration requires a type");
        }
        if (n->kind == AST_FOR) {
            ExpressionType generator = semantic_expression_type(c, n->as.for_stmt.generator);
            value_operation(c, n->as.for_stmt.generator,
                generator.denotes_type ? n->as.for_stmt.generator : NULL,
                n->as.for_stmt.generator, "for generator");
            if (generator.kind == TYPE_SET) {
                if (generator.denotes_type)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->as.for_stmt.generator->span,
                        REPORT_FOR_STATEMENTS,
                        "set generator requires a set value, found a type");
                if (n->flags & AST_FLAG_DECREASING)
                    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->as.for_stmt.generator->span,
                        REPORT_FOR_STATEMENTS,
                        "decreasing requires an index type generator");
            } else if (!generator.denotes_type || !scalar(generator) ||
                (generator.kind == TYPE_INTEGER && !generator.range)) c->deferred_types++;
        } else if (n->kind == AST_CASE) {
            if (n->as.case_stmt.selector->kind != AST_DISCRIMINANT) {
                ExpressionType selector = semantic_expression_type(c, n->as.case_stmt.selector);
                if (value_operation(c, n->as.case_stmt.selector, NULL,
                    n->as.case_stmt.selector, "=")) {
                    for (AstNode *arm = n->as.case_stmt.arms; arm && !c->diagnostics.errors; arm = arm->next) {
                        for (AstNode *label = arm->as.arm.labels ? arm->as.arm.labels->as.list.items : NULL;
                            label && !c->diagnostics.errors; label = label->next) {
                            if (scalar(selector) || aggregate(selector)) case_value_domain(c, n->as.case_stmt.selector, label);
                            else if (label->kind == AST_RANGE)
                                value_operation(c, n->as.case_stmt.selector, NULL, label, "case range");
                        }
                        if ((scalar(selector) || aggregate(selector)) && arm->as.arm.end_label && !c->diagnostics.errors)
                            case_value_domain(c, n->as.case_stmt.selector, arm->as.arm.end_label);
                    }
                }
                require_value_report(c, n->as.case_stmt.selector, selector, "case selector", REPORT_CASE_STATEMENTS);
            }
            c->deferred_types++; /* Label domains and overlaps are checked during lowering. */
        } else if (n->kind == AST_ASSIGN) {
            ExpressionType target = semantic_expression_type(c, n->as.assignment.target);
            ExpressionType value = semantic_expression_type(c, n->as.assignment.value);
            AstNode *a = target.kind == TYPE_OTHER ? semantic_component_shape(c, n->as.assignment.target) : NULL;
            AstNode *b = value.kind == TYPE_OTHER ? semantic_component_shape(c, n->as.assignment.value) : NULL;
            bool am = a && a->kind == AST_MODULE_TYPE, bm = b && b->kind == AST_MODULE_TYPE;
            value_domain(c, semantic_value_type_syntax(n->as.assignment.target),
                n->as.assignment.value, n, true);
            if ((am || bm) && (am != bm || target.denotes_type || value.denotes_type))
                diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->as.assignment.value->span,
                    target.kind == TYPE_REAL || value.kind == TYPE_REAL ? REPORT_NONE : REPORT_ASSIGNMENT_STATEMENTS,
                    "module assignment requires two module values");
            else require_value_report(c, n->as.assignment.value, target, "assignment", REPORT_ASSIGNMENT_STATEMENTS);
        } else if (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL) {
            AstNode *value = n->as.declaration.value;
            if (value) {
                AstNode *syntax = n->as.declaration.type ? n->as.declaration.type : semantic_value_type_syntax(value);
                value_domain(c, syntax, value, value, true);
                ExpressionType expected = n->as.declaration.type ?
                    semantic_expression_type(c, n->as.declaration.type) : semantic_expression_type(c, value);
                if (n->kind == AST_CONST_DECL && expected.kind == TYPE_RECORD &&
                    (value->kind == AST_STRUCTURED_CONSTANT ||
                     (value->parentheses && semantic_expression_type(c, value).kind != TYPE_RECORD)))
                    structured_constant_domains(c, syntax, value);
                else if (n->kind == AST_CONST_DECL && expected.kind == TYPE_ARRAY &&
                    (value->kind == AST_STRUCTURED_CONSTANT ||
                     (value->parentheses && scalar(semantic_expression_type(c, value)))))
                    array_constant_items(c, value, expected);
                else require_value_report(c, value, expected, "initializer",
                    n->kind == AST_CONST_DECL ? REPORT_CONSTANTS_VARIABLES : REPORT_NONE);
            }
        } else if (n->kind == AST_BRANCH && n->as.branch.condition) {
            value_operation(c, n->as.branch.condition, NULL, n->as.branch.condition, "Boolean context");
            require_value_report(c, n->as.branch.condition, type(TYPE_BOOLEAN), "if condition", REPORT_IF_STATEMENTS);
        } else if (n->kind == AST_EXIT && n->as.transfer.guard) {
            value_operation(c, n->as.transfer.guard, NULL, n->as.transfer.guard, "Boolean context");
            require_value_report(c, n->as.transfer.guard, type(TYPE_BOOLEAN), "exit condition", REPORT_ESCAPE_STATEMENTS);
        } else if (n->kind == AST_ASSERT || n->kind == AST_PRECONDITION ||
                 n->kind == AST_POSTCONDITION || n->kind == AST_INVARIANT) {
            if (n->as.assertion.condition) {
                value_operation(c, n->as.assertion.condition, NULL, n->as.assertion.condition, "Boolean context");
                require_value_report(c, n->as.assertion.condition, type(TYPE_BOOLEAN), "assertion condition",
                    n->kind == AST_ASSERT ? REPORT_ASSERT_STATEMENTS : REPORT_NONE);
            }
        } else if (n->kind == AST_UNARY || n->kind == AST_BINARY) {
            bool equality = n->kind == AST_BINARY &&
                (n->as.binary.op == AST_EQUAL || n->as.binary.op == AST_NOT_EQUAL);
            AstNode *left = n->kind == AST_BINARY ? n->as.binary.left : n->as.unary.operand;
            const char *operation = equality ? "=" : "built-in operator";
            bool membership = n->kind == AST_BINARY &&
                (n->as.binary.op == AST_IN || n->as.binary.op == AST_NOT_IN) &&
                semantic_expression_type(c, n->as.binary.right).kind == TYPE_SET;
            bool allowed = membership || value_operation(c, left, NULL, n, operation);
            if (n->kind == AST_BINARY && allowed) {
                allowed = value_operation(c, n->as.binary.right, NULL, n, operation);
                if (membership) {
                    ExpressionType set = semantic_expression_type(c, n->as.binary.right);
                    value_domain(c, set.identity->as.type_form.element, left, left, false);
                } else if (allowed && n->kind == AST_BINARY &&
                    (n->as.binary.op == AST_IN || n->as.binary.op == AST_NOT_IN) &&
                    semantic_expression_type(c, n->as.binary.right).denotes_type &&
                    semantic_expression_type(c, n).kind == TYPE_BOOLEAN) {
                    set_element_domain(c, semantic_value_type_syntax(left), n->as.binary.right);
                } else if (allowed && (equality || (semantic_expression_type(c, left).kind == TYPE_SET &&
                    semantic_expression_type(c, n->as.binary.right).kind == TYPE_SET)))
                    value_domain(c, semantic_value_type_syntax(left), n->as.binary.right, n, false);
            }
            ExpressionType t = semantic_expression_type(c, n);
            if (t.kind == TYPE_UNKNOWN || t.kind == TYPE_OTHER) c->deferred_types++;
        } else if (n->kind == AST_APPLY)
            call_types(c, n->as.apply.callee, n->as.apply.arguments, conditional);
        else if (n->kind == AST_CALL_STATEMENT && n->as.single.value->kind != AST_APPLY)
            call_types(c, n->as.single.value, NULL, conditional);
        else if (n->kind == AST_RETURN) return_type(c, n);

        AstNode *children[AST_MAX_CHILDREN];
        size_t child_count = n->kind == AST_IMPORT || n->kind == AST_EXPORTS ||
            n->kind == AST_INCLUDE ? 0 : ast_compilation_children(n, children);
        size_t needed = count + child_count + (n->next != NULL);
        if (needed > capacity) {
            size_t size = needed < (size_t)-1 / 2 ? needed * 2 : needed;
            ExpressionTask *grown = size > (size_t)-1 / sizeof(*grown) ? NULL :
                realloc(nodes, size * sizeof(*grown));
            if (!grown) {
                diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, n->span,
                                "out of memory while checking expression types");
                free(nodes);
                return false;
            }
            nodes = grown;
            capacity = size;
        }
        if (n->next) nodes[count++] = (ExpressionTask){n->next, conditional};
        bool lazy = n->kind == AST_BINARY && (n->as.binary.op == AST_AND ||
            n->as.binary.op == AST_OR || n->as.binary.op == AST_IMPLIES);
        bool guarded = conditional;
        if (lazy && !conditional) {
            ConstantValue guard = n->as.binary.left->constant_state == 2 ?
                n->as.binary.left->constant : (ConstantValue){0};
            guarded = guard.kind != CONSTANT_BOOLEAN ||
                (n->as.binary.op == AST_OR ? guard.boolean : !guard.boolean);
        }
        while (child_count) {
            AstNode *child = children[--child_count];
            nodes[count++] = (ExpressionTask){child,
                conditional || (lazy && child == n->as.binary.right && guarded)};
        }
        if (count) { ExpressionTask task = nodes[--count]; n = task.node; conditional = task.conditional; }
        else n = NULL;
    }
    free(nodes);
    for (AstNode *instance = c->ast.nodes; instance && !c->diagnostics.errors; instance = instance->next_allocated)
        if (!(instance->flags & AST_FLAG_ANNOTATION) && instance->type_arguments) prototype_argument_types(c, instance);
    /* Expanded types are not ordinary child edges of the source tree. */
    for (AstNode *instance = c->ast.nodes; instance && !c->diagnostics.errors; instance = instance->next_allocated)
        if (!(instance->flags & AST_FLAG_ANNOTATION) && instance->kind == AST_SET_TYPE) set_type_rules(c, instance);
    return c->diagnostics.errors == 0;
}
