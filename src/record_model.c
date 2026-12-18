#include "record_model.h"
#include "type_access.h"
#include "node_chain.h"
#include "ast_pairs.h"
#include <stdlib.h>
#include <string.h>

void record_model_destroy(RecordTemplate *templates)
{
    while (templates) {
        RecordTemplate *next = templates->next;
        while (templates->components) {
            RecordComponent *component = templates->components;
            templates->components = component->next;
            free(component);
        }
        while (templates->alternatives) {
            RecordAlternative *next = templates->alternatives->next;
            free(templates->alternatives); templates->alternatives = next;
        }
        free(templates);
        templates = next;
    }
}

static bool record_components(SemanticContext *context, RecordTemplate *type,
                               RecordComponent ***tail, AstNode *declaration)
{
    for (; declaration; declaration = declaration->next) {
        if (declaration->kind == AST_VARIANT) {
            type->variant = declaration;
            type->active_variant = semantic_known_variant_arm(context, declaration, &type->tag);
            Symbol *symbol = declaration->as.variant.tag->symbol;
            AstNode *actual = symbol && symbol->declaration &&
                symbol->declaration->kind == AST_CONST_DECL ?
                symbol->declaration->as.declaration.value : NULL;
            NodeChain actual_chain = {0};
            while (node_chain_visit(&actual_chain, actual) && actual->kind == AST_NAME && actual->symbol) {
                AstNode *decl = actual->symbol->declaration;
                if (!decl || decl->kind != AST_CONST_DECL) break;
                actual = decl->as.declaration.value;
            }
            type->any = actual && actual->kind == AST_ACTUAL &&
                !strcmp(actual->as.text.data, "any");
            /* A nested record can forward an outer prototype's tag before
             * the containing application has installed its frozen actuals. */
            Symbol *forwarded = actual && actual->kind == AST_NAME ? actual->symbol :
                symbol && symbol->kind == SYMBOL_PARAMETER ? symbol : NULL;
            type->parameter = semantic_parameter_tag(context, declaration->as.variant.tag) ||
                (actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "unknown")) ||
                (forwarded && forwarded->kind == SYMBOL_PARAMETER &&
                 forwarded->scope && forwarded->scope->kind == SCOPE_PROTOTYPE);
            if (type->active_variant &&
                !record_components(context, type, tail, type->active_variant->as.arm.body)) return false;
            continue;
        }
        bool fields = declaration->kind == AST_VAR_DECL || declaration->kind == AST_CONST_DECL;
        AstNode *name = fields ? declaration->as.declaration.names : NULL;
        do {
            RecordComponent *component = calloc(1, sizeof(*component));
            if (!component) return false;
            *component = (RecordComponent){.declaration = declaration,
                .name = name, .is_constant = declaration->kind == AST_CONST_DECL};
            if (name) {
                component->type = semantic_expression_type(context, name);
                if (component->type.kind == TYPE_RECORD) {
                    AstNode *shape = semantic_component_shape(context, name);
                    if (shape && shape->kind == AST_RECORD_TYPE) component->type.identity = shape;
                }
            }
            **tail = component;
            *tail = &component->next;
            type->count++;
            name = name ? name->next : NULL;
        } while (name);
    }
    return true;
}

RecordTemplate *record_model_get(SemanticContext *context,
                                RecordTemplate **templates, AstNode *syntax)
{
    for (RecordTemplate *type = *templates; type; type = type->next)
        if (type->syntax == syntax) return type;
    /* Lazy prototype copies must bind their selected bounds before their
     * component types become part of a cached record model. */
    if (!semantic_bind_type_members(context, syntax)) return NULL;
    RecordTemplate *type = calloc(1, sizeof(*type));
    if (!type) return NULL;
    type->syntax = syntax;
    RecordComponent **tail = &type->components;
    if (!record_components(context, type, &tail, syntax->as.type_form.members)) {
        record_model_destroy(type); return NULL;
    }
    type->next = *templates;
    *templates = type;
    return type;
}

/* An any tag cannot be used in field definitions. One concrete instance per
 * arm therefore supplies its whole field graph, even for interval labels.
 * A selected arm is already refined and must not create alternatives again. */
bool record_model_alternatives(SemanticContext *context, RecordTemplate *type)
{
    if ((!type->any && !type->parameter) || type->active_variant || type->alternatives) return true;
    AstNode *variant = type->variant;
    ExpressionType tag_type = semantic_expression_type(context, variant->as.variant.tag);
    ConstantValue first = {.kind = CONSTANT_INTEGER, .negative = true,
        .magnitude = UINT64_C(9223372036854775808)};
    ConstantValue last = {.kind = CONSTANT_INTEGER, .magnitude = UINT64_MAX};
    if (tag_type.range) {
        first = constant_evaluate(tag_type.range->as.range.lower, &context->diagnostics);
        last = constant_evaluate(tag_type.range->as.range.upper, &context->diagnostics);
    } else if (tag_type.kind == TYPE_BOOLEAN) {
        first = (ConstantValue){.kind = CONSTANT_BOOLEAN};
        last = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    } else if (tag_type.kind == TYPE_CHAR) {
        first = (ConstantValue){.kind = CONSTANT_CHAR};
        last = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = 0x10ffff};
    } else if (tag_type.kind == TYPE_ENUM) {
        first = (ConstantValue){.kind = CONSTANT_ENUM, .enum_type = tag_type.identity};
        last = first;
        for (AstNode *item = tag_type.identity->as.enumeration.values; item; item = item->next)
            last = constant_evaluate(item, &context->diagnostics);
    }
    bool labels_known = first.kind != CONSTANT_UNKNOWN && last.kind != CONSTANT_UNKNOWN;
    for (AstNode *arm = variant->as.variant.arms; arm && labels_known; arm = arm->next) {
        if (arm->flags & AST_FLAG_OTHERWISE) continue;
        for (AstNode *label = arm->as.arm.labels->as.list.items; label; label = label->next) {
            ConstantValue lower = constant_evaluate(label->kind == AST_RANGE ? label->as.range.lower : label, &context->diagnostics);
            ConstantValue upper = constant_evaluate(label->kind == AST_RANGE ? label->as.range.upper : label, &context->diagnostics);
            int order;
            if (!constant_compare(lower, upper, &order)) { labels_known = false; break; }
        }
    }
    RecordAlternative **tail = &type->alternatives;
    for (AstNode *arm = variant->as.variant.arms; arm; arm = arm->next) {
        bool otherwise = (arm->flags & AST_FLAG_OTHERWISE) != 0;
        AstNode *label = otherwise ? NULL : arm->as.arm.labels->as.list.items;
        ConstantValue representative = otherwise ? first : constant_evaluate(
            label->kind == AST_RANGE ? label->as.range.lower : label, &context->diagnostics);
        bool reachable = true;
        if (otherwise && (!type->parameter || labels_known)) {
            bool moved;
            do {
                moved = false;
                for (AstNode *other = variant->as.variant.arms; other && reachable; other = other->next) {
                    if (other->flags & AST_FLAG_OTHERWISE) continue;
                    for (AstNode *item = other->as.arm.labels->as.list.items; item; item = item->next) {
                        ConstantValue a = constant_evaluate(item->kind == AST_RANGE ? item->as.range.lower : item, &context->diagnostics);
                        ConstantValue b = constant_evaluate(item->kind == AST_RANGE ? item->as.range.upper : item, &context->diagnostics);
                        int low, high;
                        if (!constant_compare(representative, a, &low) ||
                            !constant_compare(representative, b, &high)) return false;
                        if (low < 0 || high > 0) continue;
                        representative = b;
                        int end;
                        if (!constant_compare(representative, last, &end)) return false;
                        if (end >= 0) { reachable = false; break; }
                        if (representative.kind == CONSTANT_BOOLEAN) representative.boolean = true;
                        else if (representative.negative) {
                            representative.magnitude--;
                            if (!representative.magnitude) representative.negative = false;
                        } else {
                            representative.magnitude++;
                            if (representative.kind == CONSTANT_CHAR && representative.magnitude == 0xd800)
                                representative.magnitude = 0xe000;
                        }
                        moved = true;
                    }
                }
            } while (moved && reachable);
        }
        if (!reachable) continue;
        AstNode *shape = type->parameter ? semantic_refine_parameter_variant(context, type->syntax, arm) :
            semantic_refine_record_variant(context, type->syntax, representative);
        if (!shape) return false;
        arm->type_instance = shape;
        do {
            RecordAlternative *alternative = calloc(1, sizeof(*alternative));
            if (!alternative) return false;
            *alternative = (RecordAlternative){.arm = arm, .shape = shape, .label = label, .otherwise = otherwise};
            if (!otherwise) {
                alternative->lower = constant_evaluate(label->kind == AST_RANGE ? label->as.range.lower : label, &context->diagnostics);
                alternative->upper = constant_evaluate(label->kind == AST_RANGE ? label->as.range.upper : label, &context->diagnostics);
            }
            *tail = alternative; tail = &alternative->next;
            label = label ? label->next : NULL;
        } while (label);
    }
    return type->alternatives && semantic_bind_members(context, false) && semantic_instantiate_types(context);
}

RecordVariantSelection record_model_select_variant(const RecordTemplate *type,
                                                    ConstantValue tag)
{
    RecordVariantSelection selection = {0};
    for (RecordAlternative *arm = type->alternatives; arm; arm = arm->next) {
        if (arm->otherwise) { selection.alternative = arm; continue; }
        int lower, upper;
        if (!constant_compare(tag, arm->lower, &lower) ||
            !constant_compare(tag, arm->upper, &upper)) {
            selection.unresolved = true;
            continue;
        }
        if (lower >= 0 && upper <= 0) return (RecordVariantSelection){arm, false};
    }
    return selection;
}

typedef struct RecordComparison {
    SemanticContext *context;
    struct RecordBasicPair *types;
    bool failed;
} RecordComparison;

AstNode *record_model_actual(Symbol *symbol)
{
    AstNode *d = symbol && symbol->standard == STANDARD_COMPONENT ? symbol->declaration : NULL;
    Symbol *formal = d && d->kind == AST_CONST_DECL && d->as.declaration.names ?
        d->as.declaration.names->symbol : NULL;
    AstNode *actual = formal && formal->kind == SYMBOL_PARAMETER && formal->scope->kind == SCOPE_PROTOTYPE ?
        d->as.declaration.value : NULL;
    AstNode *marker = semantic_actual_marker(actual);
    return marker && !strcmp(marker->as.text.data, "any") ? NULL : actual;
}

static bool initializer_equal(RecordComparison *comparison, AstNode *left, AstNode *right)
{
    if (left == right) return true;
    if (!left || !right) return false;
    AstPairs stack = {0};
    if (!ast_pairs_push(&stack, left, right)) goto no_memory;
    bool equal = true;
    while (stack.count && equal) {
        AstPair pair = stack.items[--stack.count];
        AstNode *a = pair.left, *b = pair.right;
        if (a == b) continue;
        if (!a || !b || a->kind != b->kind || a->parentheses != b->parentheses) { equal = false; break; }
        switch (a->kind) {
        case AST_LITERAL:
            equal = a->as.literal.kind == b->as.literal.kind && a->as.literal.length == b->as.literal.length &&
                !memcmp(a->as.literal.text, b->as.literal.text, a->as.literal.length); break;
        case AST_NAME:
            if (comparison->context && record_model_actual(a->symbol) && record_model_actual(b->symbol))
                equal = semantic_expression_type(comparison->context, a).kind == semantic_expression_type(comparison->context, b).kind;
            else equal = !strcmp(a->as.text.data, b->as.text.data);
            if (comparison->context && a->symbol && a->symbol->kind == SYMBOL_FUNCTION) equal = equal && a->symbol == b->symbol;
            break;
        case AST_SELECT: equal = !strcmp(a->as.select.field, b->as.select.field); break;
        case AST_UNARY: equal = a->as.unary.op == b->as.unary.op; break;
        case AST_BINARY: equal = a->as.binary.op == b->as.binary.op; break;
        case AST_APPLY: break;
        default: equal = false; break;
        }
        if (!equal) break;
        AstPairExpansion step = ast_pairs_expand(&stack, a, b);
        if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
        if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
    }
    ast_pairs_dispose(&stack);
    return equal;
no_memory:
    ast_pairs_dispose(&stack);
    comparison->failed = true;
    return false;
}

typedef struct RecordBasicPair {
    ExpressionType left, right;
    struct RecordBasicPair *next;
} RecordBasicPair;

static ExpressionType record_basic_component(RecordComparison *comparison, AstNode *name)
{
    ExpressionType type = semantic_expression_type(comparison->context, name);
    if (type.kind == TYPE_RECORD || type.kind == TYPE_OTHER) {
        AstNode *shape = semantic_component_shape(comparison->context, name);
        if (shape && (shape->kind == AST_RECORD_TYPE || shape->kind == AST_MODULE_TYPE)) type.identity = shape;
    }
    return type;
}

typedef enum BasicTaskKind {
    BASIC_TYPE, BASIC_SYNTAX_TYPE, BASIC_COMPONENT, BASIC_DECLARATIONS,
    BASIC_ARMS, BASIC_INITIALIZER
} BasicTaskKind;

typedef struct BasicTask {
    BasicTaskKind kind;
    AstNode *left, *right, *left_name, *right_name;
    ExpressionType left_type, right_type;
} BasicTask;

typedef struct BasicTasks {
    BasicTask *items;
    size_t count, capacity;
} BasicTasks;

static bool basic_push(RecordComparison *comparison, BasicTasks *tasks, BasicTask task)
{
    BasicTask *items = worklist_reserve(tasks->items, &tasks->capacity,
        tasks->count, 1, sizeof(*items));
    if (!items) { comparison->failed = true; return false; }
    tasks->items = items;
    tasks->items[tasks->count++] = task;
    return true;
}

/* Family identity includes inactive arms. Each queued condition must hold;
 * closing a recursive pair never suppresses its other pending conditions. */
static bool record_basic_type(RecordComparison *comparison, ExpressionType left, ExpressionType right)
{
    BasicTasks tasks = {0};
    bool equal = basic_push(comparison, &tasks,
        (BasicTask){.kind = BASIC_TYPE, .left_type = left, .right_type = right});
    while (tasks.count && equal) {
        BasicTask task = tasks.items[--tasks.count];
        AstNode *a = task.left, *b = task.right;
        if (task.kind == BASIC_INITIALIZER) {
            equal = initializer_equal(comparison, a, b);
            continue;
        }
        if (task.kind == BASIC_ARMS) {
            if (!a || !b) { equal = !a && !b; continue; }
            if ((a->flags & AST_FLAG_OTHERWISE) != (b->flags & AST_FLAG_OTHERWISE)) { equal = false; continue; }
            AstNode *u = a->as.arm.labels ? a->as.arm.labels->as.list.items : NULL;
            AstNode *v = b->as.arm.labels ? b->as.arm.labels->as.list.items : NULL;
            for (; u && v; u = u->next, v = v->next)
                if ((u->kind == AST_RANGE) != (v->kind == AST_RANGE)) break;
            if (u || v) { equal = false; continue; }
            equal = basic_push(comparison, &tasks,
                (BasicTask){.kind = BASIC_ARMS, .left = a->next, .right = b->next}) &&
                basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_DECLARATIONS,
                    .left = a->as.arm.body, .right = b->as.arm.body});
            continue;
        }
        if (task.kind == BASIC_DECLARATIONS) {
            if (!a || !b) { equal = !a && !b; continue; }
            if (a->kind != b->kind) { equal = false; continue; }
            if (a->kind == AST_VARIANT) {
                if (!!a->as.variant.default_value != !!b->as.variant.default_value) { equal = false; continue; }
                equal = basic_push(comparison, &tasks,
                    (BasicTask){.kind = BASIC_DECLARATIONS, .left = a->next, .right = b->next}) &&
                    basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_ARMS,
                        .left = a->as.variant.arms, .right = b->as.variant.arms}) &&
                    basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_SYNTAX_TYPE,
                        .left = a->as.variant.tag, .right = b->as.variant.tag});
                continue;
            }
            if (a->kind != AST_VAR_DECL && a->kind != AST_CONST_DECL) { equal = false; continue; }
            AstNode *x = task.left_name ? task.left_name : a->as.declaration.names;
            AstNode *y = task.right_name ? task.right_name : b->as.declaration.names;
            if (!x || !y || strcmp(x->as.text.data, y->as.text.data) ||
                !!a->as.declaration.type != !!b->as.declaration.type ||
                !!a->as.declaration.address != !!b->as.declaration.address ||
                (a->as.declaration.address &&
                 !!a->as.declaration.address->as.address.bits != !!b->as.declaration.address->as.address.bits)) {
                equal = false; continue;
            }
            equal = basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_DECLARATIONS,
                .left = x->next ? a : a->next, .right = y->next ? b : b->next,
                .left_name = x->next, .right_name = y->next});
            if (equal && a->kind == AST_VAR_DECL)
                equal = basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_INITIALIZER,
                    .left = a->as.declaration.value, .right = b->as.declaration.value});
            if (equal && (a->kind == AST_VAR_DECL || a->as.declaration.type))
                equal = basic_push(comparison, &tasks,
                    (BasicTask){.kind = BASIC_COMPONENT, .left = x, .right = y});
            continue;
        }
        left = task.left_type; right = task.right_type;
        if (task.kind == BASIC_SYNTAX_TYPE) {
            left = semantic_expression_type(comparison->context, a);
            right = semantic_expression_type(comparison->context, b);
        } else if (task.kind == BASIC_COMPONENT) {
            left = record_basic_component(comparison, a);
            right = record_basic_component(comparison, b);
        }
        if (left.kind != right.kind) { equal = false; continue; }
        if (left.kind == TYPE_INTEGER || left.kind == TYPE_ENUM ||
            left.kind == TYPE_BOOLEAN || left.kind == TYPE_CHAR) {
            equal = !!left.range == !!right.range &&
                (left.kind != TYPE_ENUM || semantic_enum_equal(left.identity, right.identity));
            continue;
        }
        if (left.kind == TYPE_STORAGE_UNIT || left.kind == TYPE_REAL) continue;
        if (left.kind == TYPE_POINTER) {
            equal = semantic_pointer_type_equality(comparison->context, left, right) != SCALAR_TYPES_DIFFERENT;
            continue;
        }
        a = left.identity; b = right.identity;
        if (a && a == b) continue;
        if (!a || !b || a->kind != b->kind || a->flags != b->flags) { equal = false; continue; }
        if (left.kind == TYPE_OTHER && a->kind == AST_MODULE_TYPE) {
            equal = (a->type_template ? a->type_template : a) == (b->type_template ? b->type_template : b);
            continue;
        }
        if (left.kind != TYPE_ARRAY && left.kind != TYPE_RECORD && left.kind != TYPE_SET) { equal = false; continue; }
        bool seen = false;
        for (RecordBasicPair *pair = comparison->types; pair; pair = pair->next)
            if (pair->left.kind == left.kind && pair->left.identity == a && pair->right.identity == b) { seen = true; break; }
        if (seen) continue;
        RecordBasicPair *pair = malloc(sizeof(*pair));
        if (!pair) { comparison->failed = true; equal = false; continue; }
        *pair = (RecordBasicPair){left, right, comparison->types};
        comparison->types = pair;
        if (left.kind == TYPE_ARRAY)
            equal = basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_COMPONENT,
                .left = a->as.type_form.element, .right = b->as.type_form.element}) &&
                basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_SYNTAX_TYPE,
                    .left = a->as.type_form.index, .right = b->as.type_form.index});
        else if (left.kind == TYPE_SET)
            equal = basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_SYNTAX_TYPE,
                .left = a->as.type_form.element, .right = b->as.type_form.element});
        else equal = basic_push(comparison, &tasks, (BasicTask){.kind = BASIC_DECLARATIONS,
            .left = a->as.type_form.members, .right = b->as.type_form.members});
    }
    free(tasks.items);
    return equal;
}

/* Initializer spelling is part of type identity. Basic comparison additionally
 * recognizes corresponding prototype formals and bound routine identities. */
RecordSyntaxEquality record_model_initializer_equal(AstNode *left, AstNode *right)
{
    RecordComparison comparison = {0};
    bool equal = initializer_equal(&comparison, left, right);
    return comparison.failed ? RECORD_SYNTAX_NO_MEMORY :
        equal ? RECORD_SYNTAX_EQUAL : RECORD_SYNTAX_DIFFERENT;
}

RecordSyntaxEquality record_model_basic_initializer_equal(SemanticContext *context,
                                                         AstNode *left, AstNode *right)
{
    RecordComparison comparison = {.context = context};
    bool equal = initializer_equal(&comparison, left, right);
    return comparison.failed ? RECORD_SYNTAX_NO_MEMORY :
        equal ? RECORD_SYNTAX_EQUAL : RECORD_SYNTAX_DIFFERENT;
}

RecordSyntaxEquality record_model_basic_equal(SemanticContext *context,
                                             AstNode *left, AstNode *right)
{
    RecordComparison comparison = {.context = context};
    bool equal = record_basic_type(&comparison,
        (ExpressionType){.kind = TYPE_RECORD, .identity = left},
        (ExpressionType){.kind = TYPE_RECORD, .identity = right});
    while (comparison.types) {
        RecordBasicPair *next = comparison.types->next;
        free(comparison.types);
        comparison.types = next;
    }
    return comparison.failed ? RECORD_SYNTAX_NO_MEMORY :
        equal ? RECORD_SYNTAX_EQUAL : RECORD_SYNTAX_DIFFERENT;
}
