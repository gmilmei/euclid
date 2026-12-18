#include "semantic.h"
#include "scalar_standard.h"
#include "set_values.h"
#include "worklist.h"
#include "ast_nodes.h"
#include <stdlib.h>

typedef struct ClassFrame {
    AstNode *node, *next, *domain;
    ConstantClass result;
    bool started, list, membership;
} ClassFrame;

static ConstantClass combine(ConstantClass a, ConstantClass b)
{
    if (a == CONSTANT_CLASS_VARIABLE || b == CONSTANT_CLASS_VARIABLE)
        return CONSTANT_CLASS_VARIABLE;
    if (a == CONSTANT_CLASS_UNKNOWN || b == CONSTANT_CLASS_UNKNOWN)
        return CONSTANT_CLASS_UNKNOWN;
    return a < b ? a : b;
}

static ConstantClass function_class(Symbol *symbol)
{
    if (!symbol || !symbol->declaration) return CONSTANT_CLASS_UNKNOWN;
    Scope *scope = symbol->declaration->scope;
    if (!scope) return CONSTANT_CLASS_UNKNOWN;
    for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
        if (semantic_symbol_is_variable(entry->symbol)) return CONSTANT_CLASS_VARIABLE;
    return CONSTANT_CLASS_FIXED;
}

/* Runtime function results have a known array shape but no manifest
 * initializer. Classify indexing through their receiver and index values. */
static AstNode *array_value_type(AstNode *node)
{
    AstNode *shape = constant_array_type(node);
    if (!shape && node->expression_type_state == 2 && node->expression_type.kind == TYPE_ARRAY &&
        !node->expression_type.denotes_type) shape = node->expression_type.identity;
    return shape;
}

static void start(ClassFrame *f, Diagnostics *diagnostics, AstNode *type)
{
    AstNode *n = f->node;
    f->result = CONSTANT_CLASS_UNKNOWN;
    switch (n->kind) {
    case AST_LITERAL: f->result = CONSTANT_CLASS_MANIFEST; break;
    case AST_NAME: case AST_SELECT: {
        Symbol *s = n->symbol;
        if (!s) break;
        if (s->standard == STANDARD_COLLECTION_REF_COUNT) { f->result = CONSTANT_CLASS_VARIABLE; break; }
        if (s->standard == STANDARD_STORAGE_ADDRESS) { f->result = CONSTANT_CLASS_VARIABLE; break; }
        if (s->standard == STANDARD_COLLECTION_INPUT) { f->result = CONSTANT_CLASS_FIXED; break; }
        if (s->standard == STANDARD_COLLECTION_NIL) { f->result = CONSTANT_CLASS_MANIFEST; break; }
        if (constant_measure_receiver(n)) {
            AstNode *receiver = constant_measure_receiver(n);
            if (type && constant_module_type(receiver) == type) {
                f->result = constant_type_measure(type, s->standard == STANDARD_TYPE_ALIGNMENT,
                    diagnostics).kind == CONSTANT_INTEGER ? CONSTANT_CLASS_MANIFEST : CONSTANT_CLASS_FIXED;
                break;
            }
            ConstantClass domain = constant_type_class(receiver, diagnostics);
            if (domain == CONSTANT_CLASS_UNKNOWN) {
                f->result = CONSTANT_CLASS_UNKNOWN;
                break;
            }
            if (domain == CONSTANT_CLASS_FIXED || domain == CONSTANT_CLASS_VARIABLE) {
                f->result = CONSTANT_CLASS_FIXED;
                break;
            }
            ConstantValue value = constant_type_measure(receiver, s->standard == STANDARD_TYPE_ALIGNMENT, diagnostics);
            f->result = value.kind == CONSTANT_INTEGER ? CONSTANT_CLASS_MANIFEST : CONSTANT_CLASS_FIXED;
            break;
        }
        if (n->kind == AST_SELECT && s->standard == STANDARD_STRING_LENGTH) {
            bool literal;
            f->next = semantic_string_length(n->as.select.base, &literal, NULL);
            if (n->standard_argument) f->next = n->standard_argument;
            if (f->next) f->result = CONSTANT_CLASS_MANIFEST;
            break;
        }
        AstNode *decl = s->declaration;
        if (s->kind == SYMBOL_ENUM_VALUE) f->result = CONSTANT_CLASS_MANIFEST;
        else if (s->kind == SYMBOL_CONSTANT) {
            f->result = CONSTANT_CLASS_FIXED;
            if (!decl) f->result = CONSTANT_CLASS_MANIFEST;
            else if (decl->kind == AST_CONST_DECL) {
                f->next = decl->as.declaration.value;
                /* A constant copies its defining value, even a variable's
                 * value. Only manifestness propagates from that definition.
                 */
            }
        } else if (s->kind == SYMBOL_FUNCTION) f->result = function_class(s);
        else if (semantic_symbol_is_variable(s)) {
            if (n->kind == AST_SELECT) {
                f->result = s->kind == SYMBOL_FIELD ? CONSTANT_CLASS_MANIFEST : CONSTANT_CLASS_FIXED;
                f->next = n->as.select.base;
            } else f->result = CONSTANT_CLASS_VARIABLE;
        } else if (s->kind == SYMBOL_PARAMETER ||
                   (decl && decl->kind == AST_DISCRIMINANT))
            f->result = CONSTANT_CLASS_FIXED;
        break;
    }
    case AST_UNARY:
        f->result = CONSTANT_CLASS_MANIFEST;
        f->next = n->as.unary.operand;
        break;
    case AST_BINARY:
        f->membership = (n->as.binary.op == AST_IN || n->as.binary.op == AST_NOT_IN) &&
            n->as.binary.right->expression_type.denotes_type;
        f->result = f->membership ? constant_simple_class(n->as.binary.right, diagnostics) : CONSTANT_CLASS_MANIFEST;
        f->next = n->as.binary.left;
        break;
    case AST_RANGE:
        f->result = CONSTANT_CLASS_MANIFEST;
        f->next = n->as.range.lower;
        break;
    case AST_APPLY:
        if (scalar_standard_callee(n)) {
            f->result = scalar_standard_class(n->as.apply.callee, diagnostics);
            f->next = n->as.apply.arguments; f->list = true;
        } else if (constant_set_constructor(n)) {
            f->result = CONSTANT_CLASS_MANIFEST;
            for (AstNode *a = n->as.apply.arguments; a; a = a->next) {
                if (a->kind == AST_ALL) continue;
                ConstantClass kind;
                if (a->symbol && a->symbol->kind == SYMBOL_TYPE) {
                    kind = constant_simple_class(a, diagnostics);
                } else kind = type ? constant_classify_for_type(a, diagnostics, type) : constant_classify(a, diagnostics);
                if (kind < f->result) f->result = kind;
            }
        } else if (n->as.apply.callee->symbol && n->as.apply.callee->symbol->kind == SYMBOL_CONVERTER) {
            f->result = constant_converter_manifest(n, diagnostics) ? CONSTANT_CLASS_MANIFEST : CONSTANT_CLASS_FIXED;
            /* A routine address does not call the routine or read its imports. */
            if (n->as.apply.callee->symbol->declaration->as.converter.source_type->kind != AST_SYMBOL) {
                f->next = n->as.apply.arguments;
                f->list = true;
            }
        } else if (n->as.apply.callee->symbol &&
            n->as.apply.callee->symbol->kind == SYMBOL_FUNCTION) {
            f->result = function_class(n->as.apply.callee->symbol);
            f->next = n->as.apply.arguments;
            f->list = true;
        } else if (array_value_type(n->as.apply.callee)) {
            f->result = CONSTANT_CLASS_MANIFEST;
            f->next = n->as.apply.callee;
            AstNode *domain = constant_array_index_type(array_value_type(n->as.apply.callee));
            if (domain && domain->kind == AST_RANGE) f->domain = domain;
            else if (!domain) f->result = CONSTANT_CLASS_UNKNOWN;
        } else {
            /* Type/prototype application and standard
             * function components need further type inference.
             */
            f->result = CONSTANT_CLASS_UNKNOWN;
        }
        break;
    case AST_STRUCTURED_CONSTANT:
        f->result = CONSTANT_CLASS_MANIFEST;
        f->next = n->as.list.items;
        f->list = true;
        break;
    case AST_DEREFERENCE: f->result = CONSTANT_CLASS_VARIABLE; break;
    default: break;
    }
}

static ConstantClass classify(AstNode *node, Diagnostics *diagnostics, AstNode *type)
{
    if (!node) return CONSTANT_CLASS_UNKNOWN;
    if (node->constant_class_state == 1) return CONSTANT_CLASS_UNKNOWN;
    if (node->constant_class_state == 2) return node->constant_class;
    size_t count = 1, capacity = 64;
    ClassFrame *stack = calloc(capacity, sizeof(*stack));
    if (!stack) {
        diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, node->span,
                        "out of memory while classifying constant expressions");
        return CONSTANT_CLASS_UNKNOWN;
    }
    stack[0].node = node;
    while (count) {
        ClassFrame *f = &stack[count - 1];
        AstNode *n = f->node;
        if (!f->started && n->constant_class_state != 2) {
            n->constant_class_state = 1;
            f->started = true;
            start(f, diagnostics, type);
        }
        if (n->constant_class_state == 2 || !f->next) {
            if (n->constant_class_state != 2) {
                n->constant_class = f->result;
                n->constant_class_state = 2;
            }
            count--;
            continue;
        }
        AstNode *child = f->next;
        if (child->constant_class_state == 0) {
            if (count == capacity) {
                ClassFrame *grown = worklist_reserve(stack, &capacity, count, 1, sizeof(*grown));
                if (!grown) {
                    diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, child->span,
                                    "out of memory while classifying constant expressions");
                    for (size_t i = 0; i < count; i++) stack[i].node->constant_class_state = 0;
                    free(stack);
                    return CONSTANT_CLASS_UNKNOWN;
                }
                stack = grown;
            }
            stack[count++] = (ClassFrame){.node = child};
            continue;
        }
        ConstantClass value = child->constant_class_state == 1 ?
            CONSTANT_CLASS_UNKNOWN : child->constant_class;
        if ((n->kind == AST_NAME || n->kind == AST_SELECT) &&
            n->symbol && n->symbol->kind == SYMBOL_CONSTANT)
            f->result = value == CONSTANT_CLASS_UNKNOWN ? value :
                (value == CONSTANT_CLASS_MANIFEST ? value : CONSTANT_CLASS_FIXED);
        else f->result = combine(f->result, value);
        if (f->list) f->next = child->next;
        else if (n->kind == AST_BINARY && child == n->as.binary.left)
            f->next = f->membership ? NULL : n->as.binary.right;
        else if (n->kind == AST_RANGE && child == n->as.range.lower)
            f->next = n->as.range.upper;
        else if (n->kind == AST_APPLY && child == n->as.apply.callee) {
            f->next = n->as.apply.arguments;
            f->list = true;
        }
        else f->next = NULL;
        if (!f->next && f->domain) {
            f->next = f->domain;
            f->domain = NULL;
            f->list = false;
        }
    }
    free(stack);
    return node->constant_class;
}

ConstantClass constant_classify(AstNode *node, Diagnostics *diagnostics)
{
    return classify(node, diagnostics, NULL);
}

ConstantClass constant_classify_for_type(AstNode *node, Diagnostics *diagnostics, AstNode *type)
{
    if (!node) return CONSTANT_CLASS_MANIFEST;
    typedef struct SavedClass {
        AstNode *node;
        ConstantClass value;
        unsigned state;
    } SavedClass;
    SavedClass *saved = NULL;
    size_t count = 0, capacity = 0;
    AstNodes pending = {0};
    bool ok = ast_nodes_push(&pending, node);
    /* No classification runs during collection. This temporary state is a
     * visited mark for shared constant definitions and recursive aliases. */
    enum { SNAPSHOT = 3 };
    while (ok && pending.count) {
        AstNode *n = pending.items[--pending.count];
        if (n->constant_class_state == SNAPSHOT) continue;
        SavedClass *grown = worklist_reserve(saved, &capacity, count, 1, sizeof(*saved));
        if (!grown) { ok = false; break; }
        saved = grown;
        saved[count++] = (SavedClass){n, n->constant_class, n->constant_class_state};
        n->constant_class_state = SNAPSHOT;
        AstNode *children[AST_MAX_CHILDREN];
        size_t length = ast_compilation_children(n, children);
        for (size_t i = 0; i < length && ok; i++)
            for (AstNode *child = children[i]; child && ok; child = child->next)
                ok = ast_nodes_push(&pending, child);
        Symbol *symbol = n->symbol;
        AstNode *decl = symbol && symbol->kind == SYMBOL_CONSTANT ? symbol->declaration : NULL;
        if (ok && decl && decl->kind == AST_CONST_DECL)
            ok = ast_nodes_push(&pending, decl->as.declaration.value);
    }
    for (size_t i = 0; i < count; i++) saved[i].node->constant_class_state = 0;
    ConstantClass result = ok ? classify(node, diagnostics, type) : CONSTANT_CLASS_UNKNOWN;
    for (size_t i = 0; i < count; i++) {
        saved[i].node->constant_class = saved[i].value;
        saved[i].node->constant_class_state = saved[i].state;
    }
    ast_nodes_dispose(&pending);
    free(saved);
    if (!ok) diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, node->span,
        "out of memory while classifying a type definition expression");
    return result;
}

typedef struct BoundTask { AstNode *node; bool type; } BoundTask;

void semantic_check_bound(SemanticContext *context, AstNode *value,
                  AstNode *site, const char *which, const char *component)
{
    ConstantClass classification = constant_classify(value, &context->diagnostics);
    if (classification == CONSTANT_CLASS_UNKNOWN) { context->deferred_bounds++; return; }
    if (!component && classification == CONSTANT_CLASS_VARIABLE) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, value->span, REPORT_SUBRANGE_TYPES,
                        "subrange %s bound must be a constant expression", which);
        if (value->kind == AST_NAME && semantic_symbol_is_variable(value->symbol))
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, value->symbol->span,
                            "variable '%s' is declared here", value->symbol->name);
    } else if (component && classification == CONSTANT_CLASS_FIXED) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, site->span, REPORT_SUBRANGE_TYPES,
                        "subrange %s bound of %s must be manifest", which, component);
        if (site != value)
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, value->span,
                            "nonmanifest bound is defined here");
    }
    if (classification == CONSTANT_CLASS_MANIFEST || classification == CONSTANT_CLASS_FIXED)
        constant_evaluate(value, &context->diagnostics);
}

bool semantic_check_bounds(SemanticContext *context)
{
    size_t count = 1, capacity = 64;
    BoundTask *stack = malloc(capacity * sizeof(*stack));
    if (!stack) goto memory_error;
    stack[0] = (BoundTask){context->program, false};
    while (count && !context->diagnostics.errors) {
        BoundTask task = stack[--count];
        AstNode *n = task.node;
        if (!n) continue;
        if (n->kind == AST_CASE_ARM) semantic_check_case_end(context, n);
        if (n->kind == AST_VARIANT)
            semantic_check_applied_bounds(context, n, NULL);
        if (task.type && (n->kind == AST_APPLY ||
            ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol &&
             n->symbol->standard == STANDARD_STRING)))
            semantic_check_applied_bounds(context, n, NULL);
        if (task.type && n->kind == AST_RANGE) {
            semantic_check_bound(context, n->as.range.lower, n->as.range.lower, "lower", NULL);
            semantic_check_bound(context, n->as.range.upper, n->as.range.upper, "upper", NULL);
        }
        if (n->kind == AST_ARRAY_TYPE)
            semantic_check_applied_bounds(context, n->as.type_form.element, "an array component");
        bool declaration = n->kind == AST_TYPE_DECL || n->kind == AST_VAR_DECL ||
            n->kind == AST_CONST_DECL || n->kind == AST_PARAMETER || n->kind == AST_RESULT;
        if (declaration && (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL) && n->scope &&
            (n->scope->kind == SCOPE_RECORD || n->scope->kind == SCOPE_VARIANT))
            semantic_check_applied_bounds(context, n->as.declaration.type, "a record component");
        AstNode *children[AST_MAX_CHILDREN];
        size_t length = n->kind == AST_VARIANT ? 0 : ast_compilation_children(n, children);
        /* Reserve all direct child-list heads and one sibling. */
        BoundTask *grown = worklist_reserve(stack, &capacity, count, length + 1, sizeof(*grown));
        if (!grown) { free(stack); goto memory_error; }
        stack = grown;
        if (n->next) stack[count++] = (BoundTask){n->next, task.type};
        for (size_t i = 0; i < length; i++) {
            AstNode *child = children[i];
            bool type = declaration && child == n->as.declaration.type;
            if (task.type && n->kind == AST_SELECT && child == n->as.select.base) type = true;
            if (n->kind == AST_ARRAY_TYPE)
                type = child == n->as.type_form.index || child == n->as.type_form.element;
            if (n->kind == AST_SET_TYPE || n->kind == AST_COLLECTION_TYPE)
                type = child == n->as.type_form.element;
            if (n->kind == AST_CONVERTER_DECL)
                type = child == n->as.converter.source_type || child == n->as.converter.target_type;
            stack[count++] = (BoundTask){child, type};
        }
    }
    free(stack);
    return context->diagnostics.errors == 0;
memory_error:
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, context->program->span,
                    "out of memory while checking subrange bounds");
    return false;
}
