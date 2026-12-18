#include "semantic.h"
#include "node_chain.h"
#include "ast_nodes.h"
#include <string.h>

static bool manifest(SemanticContext *context, AstNode *node,
                      const char *role, ConstantValue *value, DiagnosticReportSection section)
{
    if ((node->kind == AST_NAME || node->kind == AST_SELECT) && node->symbol &&
        (node->symbol->kind == SYMBOL_TYPE || node->symbol->kind == SYMBOL_MODULE ||
         node->symbol->kind == SYMBOL_PROCEDURE || node->symbol->kind == SYMBOL_CONVERTER)) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, section,
                        "%s must denote a manifest constant", role);
        return false;
    }
    ConstantClass classification = constant_classify(node, &context->diagnostics);
    if (classification == CONSTANT_CLASS_UNKNOWN) {
        context->deferred_bounds++;
        return false;
    }
    if (classification != CONSTANT_CLASS_MANIFEST) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, section,
                        "%s must be manifest", role);
        if (node->symbol)
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, node->symbol->span,
                            "identifier '%s' is declared here", node->symbol->name);
        return false;
    }
    *value = constant_evaluate(node, &context->diagnostics);
    if (value->kind == CONSTANT_UNKNOWN) context->deferred_bounds++;
    return value->kind != CONSTANT_UNKNOWN && value->kind != CONSTANT_ERROR;
}

static bool interval(SemanticContext *context, AstNode *node, const char *role,
                      ConstantValue *lower, ConstantValue *upper, DiagnosticReportSection section)
{
    AstNode *a = node->kind == AST_RANGE ? node->as.range.lower : node;
    AstNode *b = node->kind == AST_RANGE ? node->as.range.upper : node;
    bool first = manifest(context, a, role, lower, section);
    bool last = b == a ? (*upper = *lower, first) : manifest(context, b, role, upper, section);
    if (!first || !last) return false;
    if (node->kind != AST_RANGE) return true;
    if (lower->kind != CONSTANT_INTEGER && lower->kind != CONSTANT_BOOLEAN &&
        lower->kind != CONSTANT_CHAR && lower->kind != CONSTANT_ENUM) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, section,
                        "%s range must use a simple type", role);
        return false;
    }
    int order;
    if (!constant_compare(*lower, *upper, &order)) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, section,
                        "%s range bounds have incompatible types", role);
        return false;
    }
    return true;
}

/* This entry receives an application-specific temporary arm, or a copy in
 * which unbound prototype formals retain unknown manifestness.
 */
bool semantic_check_end_marker(SemanticContext *context, AstNode *arm)
{
    if (!arm->as.arm.end_label || !arm->as.arm.labels ||
        (arm->flags & AST_FLAG_OTHERWISE)) return true;
    AstNode *marker = arm->as.arm.end_label;
    DiagnosticReportSection section = arm->kind == AST_CASE_ARM ? REPORT_CASE_STATEMENTS :
        arm->kind == AST_VARIANT_ARM ? REPORT_RECORD_TYPES : REPORT_NONE;
    ConstantValue first = {0}, last = {0};
    bool marker_known = interval(context, marker, "case end marker", &first, &last, section);
    bool all_known = marker_known, matched = false, compatible = false;
    for (AstNode *label = arm->as.arm.labels->as.list.items;
         label && !context->diagnostics.errors; label = label->next) {
        ConstantValue lower = {0}, upper = {0};
        if (!interval(context, label, "case label", &lower, &upper, section)) {
            all_known = false;
            continue;
        }
        if (!marker_known) continue;
        if (marker->kind != AST_RANGE && label->kind != AST_RANGE &&
            first.kind == lower.kind && (first.kind == CONSTANT_SET || first.kind == CONSTANT_NIL)) {
            compatible = true;
            if (constant_equal(first, lower)) matched = true;
            continue;
        }
        int start, end, empty;
        if (!constant_compare(first, lower, &start) || !constant_compare(last, upper, &end))
            continue;
        compatible = true;
        if (marker->kind == AST_RANGE) {
            if (label->kind == AST_RANGE && start == 0 && end == 0) matched = true;
        } else if (constant_compare(lower, upper, &empty) && empty <= 0 &&
                   start >= 0 && end <= 0) matched = true;
    }
    if (!context->diagnostics.errors && !matched && all_known) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, marker->span, section,
                        compatible ? "case end marker does not match any opening label" :
                        "case end marker has an incompatible type for the opening labels");
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, arm->as.arm.labels->span,
                        "opening case labels are specified here");
    }
    return context->diagnostics.errors == 0;
}

/* Bound checking validates coverage and disjointness. Consumers use the same
 * manifest selection without evaluating the fields of inactive alternatives. */
AstNode *constant_variant_arm(AstNode *variant, ConstantValue tag, Diagnostics *diagnostics)
{
    if (tag.kind == CONSTANT_UNKNOWN || tag.kind == CONSTANT_ERROR) return NULL;
    AstNode *fallback = NULL;
    for (AstNode *arm = variant->as.variant.arms; arm; arm = arm->next) {
        if (arm->flags & AST_FLAG_OTHERWISE) { fallback = arm; continue; }
        for (AstNode *label = arm->as.arm.labels ? arm->as.arm.labels->as.list.items : NULL;
             label; label = label->next) {
            AstNode *lower = label->kind == AST_RANGE ? label->as.range.lower : label;
            AstNode *upper = label->kind == AST_RANGE ? label->as.range.upper : label;
            ConstantValue a = constant_evaluate(lower, diagnostics);
            ConstantValue b = constant_evaluate(upper, diagnostics);
            int lo, hi;
            if (constant_compare(tag, a, &lo) && lo >= 0 &&
                constant_compare(tag, b, &hi) && hi <= 0) return arm;
        }
    }
    return fallback;
}

AstNode *semantic_known_variant_arm(SemanticContext *context, AstNode *variant,
                                     ConstantValue *tag)
{
    *tag = constant_evaluate(variant->as.variant.tag, &context->diagnostics);
    return variant->as.variant.selected ? variant->as.variant.selected : constant_variant_arm(variant, *tag, &context->diagnostics);
}

static ConstantValue successor(ConstantValue value)
{
    if (value.kind == CONSTANT_BOOLEAN) value.boolean = true;
    else if (value.negative) {
        value.magnitude--;
        if (!value.magnitude) value.negative = false;
    } else {
        value.magnitude++;
        if (value.kind == CONSTANT_CHAR && value.magnitude == 0xd800) value.magnitude = 0xe000;
    }
    return value;
}

static bool label_values(SemanticContext *context, AstNode *label,
                           ConstantValue *lower, ConstantValue *upper)
{
    *lower = constant_evaluate(label->kind == AST_RANGE ? label->as.range.lower : label, &context->diagnostics);
    *upper = constant_evaluate(label->kind == AST_RANGE ? label->as.range.upper : label, &context->diagnostics);
    int order;
    return constant_compare(*lower, *upper, &order);
}

static bool tag_domain(SemanticContext *context, AstNode *variant,
                         ConstantValue *lower, ConstantValue *upper)
{
    AstNode *type = semantic_component_shape(context, variant->as.variant.tag);
    AstNode *name = variant->as.variant.tag;
    ConstantValue tag = constant_evaluate(name, &context->diagnostics);
    NodeChain name_chain = {0};
    while (node_chain_visit(&name_chain, name)) {
        if (name->kind != AST_NAME && name->kind != AST_SELECT) break;
        if (!name->symbol || !name->symbol->declaration) break;
        AstNode *declaration = name->symbol->declaration;
        if (declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER &&
            declaration->kind != AST_TYPE_DECL) break;
        name = declaration->as.declaration.type ? declaration->as.declaration.type : declaration->as.declaration.value;
    }
    const char *standard = name && name->symbol && name->symbol->scope == context->predefined ? name->symbol->name : "";
    if (type && type->kind == AST_RANGE) {
        *lower = constant_evaluate(type->as.range.lower, &context->diagnostics);
        *upper = constant_evaluate(type->as.range.upper, &context->diagnostics);
    } else if (tag.kind == CONSTANT_BOOLEAN || !strcmp(standard, "Boolean")) {
        *lower = (ConstantValue){.kind = CONSTANT_BOOLEAN};
        *upper = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    } else if (tag.kind == CONSTANT_CHAR || !strcmp(standard, "Char")) {
        *lower = (ConstantValue){.kind = CONSTANT_CHAR};
        *upper = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = 0x10ffff};
    } else if (type && type->kind == AST_ENUMERATION) {
        *lower = (ConstantValue){.kind = CONSTANT_ENUM, .enum_type = type};
        *upper = *lower;
        for (AstNode *item = type->as.enumeration.values; item; item = item->next)
            *upper = constant_evaluate(item, &context->diagnostics);
    } else if (tag.kind == CONSTANT_INTEGER || !strcmp(standard, "Integer")) {
        *lower = (ConstantValue){.kind = CONSTANT_INTEGER, .negative = true, .magnitude = UINT64_C(9223372036854775808)};
        *upper = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = UINT64_MAX};
    } else return false;
    int order;
    return constant_compare(*lower, *upper, &order);
}

/* Find the first point not covered by case labels (and, for a fallback
 * variant, by any explicit variant label). The cursor only moves forward. */
static bool uncovered_tag(SemanticContext *context, AstNode *case_arms, AstNode *excluded,
                            ConstantValue lower, ConstantValue upper, ConstantValue *value)
{
    *value = lower;
    bool moved;
    do {
        moved = false;
        AstNode *lists[] = {case_arms, excluded};
        for (size_t i = 0; i < 2; i++)
            for (AstNode *arm = lists[i]; arm; arm = arm->next) {
                if (arm->flags & AST_FLAG_OTHERWISE) continue;
                for (AstNode *label = arm->as.arm.labels ? arm->as.arm.labels->as.list.items : NULL; label; label = label->next) {
                    ConstantValue a, b;
                    int low, high, end;
                    if (!label_values(context, label, &a, &b)) return false;
                    if (!constant_compare(*value, a, &low) || !constant_compare(*value, b, &high)) return false;
                    if (low < 0 || high > 0) continue;
                    if (!constant_compare(b, upper, &end) || end >= 0) return false;
                    *value = successor(b); moved = true;
                }
            }
    } while (moved);
    return true;
}

static bool uniform_variant(SemanticContext *context, AstNode *variant,
                               ConstantValue lower, ConstantValue upper, AstNode *expected)
{
    AstNode *fallback = NULL;
    for (AstNode *arm = variant->as.variant.arms; arm; arm = arm->next) {
        if (arm->flags & AST_FLAG_OTHERWISE) { fallback = arm; continue; }
        for (AstNode *label = arm->as.arm.labels->as.list.items; label; label = label->next) {
            ConstantValue a, b;
            int before, after;
            if (!label_values(context, label, &a, &b) ||
                !constant_compare(lower, b, &before) || !constant_compare(upper, a, &after)) return false;
            if (before <= 0 && after >= 0 && arm != expected) return false;
        }
    }
    if (fallback == expected) return true;
    ConstantValue cursor = lower;
    for (;;) {
        bool found = false;
        for (AstNode *label = expected->as.arm.labels ? expected->as.arm.labels->as.list.items : NULL; label; label = label->next) {
            ConstantValue a, b;
            int low, high, end;
            if (!label_values(context, label, &a, &b) || !constant_compare(cursor, a, &low) ||
                !constant_compare(cursor, b, &high)) return false;
            if (low < 0 || high > 0) continue;
            if (!constant_compare(b, upper, &end)) return false;
            if (end >= 0) return true;
            cursor = successor(b); found = true; break;
        }
        if (!found) return false;
    }
}

typedef struct ParameterTag { bool valid, parameter; } ParameterTag;

/* Search declarations owned by this prototype, never a referenced type's
 * body. Anonymous records and array elements retain the enclosing formal. */
static bool type_uses_tag(SemanticContext *context, AstNode *node, Symbol *formal)
{
    AstNodes pending = {0}, visited = {0};
    bool found = false;
    AstNode *site = node;
    if (!ast_nodes_push(&pending, node)) goto exhausted;
    while (pending.count) {
        node = pending.items[--pending.count];
        site = node;
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i] == node) { seen = true; break; }
        if (seen) continue;
        if (!ast_nodes_push(&visited, node)) goto exhausted;
        AstNode *child = NULL;
        if (node->kind == AST_RECORD_TYPE) child = node->as.type_form.members;
        else if (node->kind == AST_ARRAY_TYPE) child = node->as.type_form.element;
        else if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL)
            child = node->as.declaration.type;
        else if (node->kind == AST_VARIANT) {
            if (node->as.variant.tag->symbol == formal) { found = true; break; }
            child = node->as.variant.arms;
        } else if (node->kind == AST_VARIANT_ARM) child = node->as.arm.body;
        if (!ast_nodes_push(&pending, node->next) || !ast_nodes_push(&pending, child)) goto exhausted;
    }
    ast_nodes_dispose(&pending);
    ast_nodes_dispose(&visited);
    return found;
exhausted:
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->span,
        "out of memory while finding variant tag ownership");
    ast_nodes_dispose(&pending);
    ast_nodes_dispose(&visited);
    return false;
}

static bool tag_formal(SemanticContext *context, Symbol *symbol)
{
    AstNode *decl = symbol ? symbol->declaration : NULL;
    Symbol *formal = symbol && symbol->type_formal ? symbol->type_formal :
        decl && decl->kind == AST_CONST_DECL && decl->as.declaration.names ? decl->as.declaration.names->symbol : NULL;
    if (!formal || formal->kind != SYMBOL_PARAMETER || formal->scope->kind != SCOPE_PROTOTYPE) return false;
    AstNode *owner = formal->scope->owner;
    AstNode *type = owner && owner->kind == AST_TYPE_DECL ? owner->as.declaration.type : NULL;
    if (!type || type->kind != AST_RECORD_TYPE) return false;
    return type_uses_tag(context, type, formal);
}

/* Hidden tag actuals retain the manifest requirement of their constructor.
 * Ordinary routine values and unconstrained size parameters do not. */
typedef struct TagFrame {
    struct TagFrame *next, *parent, *child;
    AstNode *node;
    ParameterTag result, left;
    unsigned stage; /* 0: new, 1: first child, 2: right child, 3: complete. */
    bool marker;
} TagFrame;

static TagFrame *tag_frame(SemanticContext *context, TagFrame **entries,
    AstNode *node, bool marker, AstNode *site)
{
    for (TagFrame *entry = *entries; entry; entry = entry->next)
        if (entry->node == node && entry->marker == marker) return entry;
    TagFrame *entry = calloc(1, sizeof(*entry));
    if (!entry) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->span,
            "out of memory while resolving a variant tag expression");
        return NULL;
    }
    entry->node = node; entry->marker = marker;
    entry->next = *entries; *entries = entry;
    return entry;
}

/* A node's marker context affects validity, so memoize both. Active child
 * edges yield an invalid result; completed shared expressions are reused. */
static ParameterTag parameter_tag(SemanticContext *context, AstNode *node)
{
    if (!node) return (ParameterTag){0};
    TagFrame *entries = NULL;
    TagFrame *root = tag_frame(context, &entries, node, false, node);
    TagFrame *top = root;
    bool failed = !root;
    while (top && !failed) {
        AstNode *child = NULL;
        bool marker = false;
        node = top->node;
        if (!top->stage) {
            if (!node) { top->stage = 3; continue; }
            if (constant_classify(node, &context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
                top->result = (ParameterTag){.valid = true}; top->stage = 3; continue;
            }
            if (node->kind == AST_ACTUAL) {
                top->result = (ParameterTag){.valid = top->marker && !strcmp(node->as.text.data, "parameter"), .parameter = true};
                top->stage = 3; continue;
            }
            if (node->kind == AST_NAME || node->kind == AST_SELECT) {
                AstNode *decl = node->symbol ? node->symbol->declaration : NULL;
                if (!decl || decl->kind != AST_CONST_DECL) { top->stage = 3; continue; }
                marker = tag_formal(context, node->symbol);
                child = decl->as.declaration.value;
            } else if (node->kind == AST_UNARY) child = node->as.unary.operand;
            else if (node->kind == AST_BINARY) child = node->as.binary.left;
            else { top->stage = 3; continue; }
            top->stage = 1;
        } else if (top->stage == 1) {
            ParameterTag value = top->child->stage == 3 ? top->child->result : (ParameterTag){0};
            if (node->kind != AST_BINARY) { top->result = value; top->stage = 3; continue; }
            top->left = value;
            child = node->as.binary.right;
            top->stage = 2;
        } else if (top->stage == 2) {
            ParameterTag value = top->child->stage == 3 ? top->child->result : (ParameterTag){0};
            top->result = (ParameterTag){top->left.valid && value.valid, top->left.parameter || value.parameter};
            top->stage = 3; continue;
        } else { top = top->parent; continue; }
        top->child = tag_frame(context, &entries, child, marker, node);
        if (!top->child) { failed = true; break; }
        if (!top->child->stage) {
            top->child->parent = top;
            top = top->child;
        }
    }
    ParameterTag result = !failed && root ? root->result : (ParameterTag){0};
    while (entries) {
        TagFrame *next = entries->next;
        free(entries); entries = next;
    }
    return result;
}

bool semantic_parameter_tag(SemanticContext *context, AstNode *value)
{
    ParameterTag tag = parameter_tag(context, value);
    return tag.valid && tag.parameter;
}

AstNode *semantic_discriminant_type(SemanticContext *context, AstNode *binding)
{
    if (binding->type_instance || binding->type_instance_checked) return binding->type_instance;
    AstNode *source = semantic_component_shape(context, binding->as.binding.value);
    if (!source || source->kind != AST_RECORD_TYPE) return NULL;
    AstNode *variant = source->as.type_form.members;
    while (variant && variant->kind != AST_VARIANT) variant = variant->next;
    if (!variant) return NULL;
    AstNode *case_arm = binding->as.binding.arm, *selected = NULL;
    ConstantValue representative = {0};
    bool valid = true;
    if (!(case_arm->flags & AST_FLAG_OTHERWISE)) {
        for (AstNode *label = case_arm->as.arm.labels->as.list.items; label; label = label->next) {
            ConstantValue lower, upper;
            int order;
            if (!label_values(context, label, &lower, &upper)) return NULL;
            constant_compare(lower, upper, &order);
            if (order > 0) continue;
            AstNode *arm = constant_variant_arm(variant, lower, &context->diagnostics);
            if (!arm || (selected && selected != arm) || !uniform_variant(context, variant, lower, upper, arm)) {
                valid = false; break;
            }
            selected = arm; representative = lower;
        }
    } else {
        Scope *scope = case_arm->scope->parent;
        AstNode *case_statement = scope->owner;
        ConstantValue first, last;
        if (!tag_domain(context, variant, &first, &last)) return NULL;
        for (AstNode *arm = variant->as.variant.arms; arm && valid; arm = arm->next) {
            bool fallback = (arm->flags & AST_FLAG_OTHERWISE) != 0;
            AstNode *label = fallback ? NULL : arm->as.arm.labels->as.list.items;
            do {
                ConstantValue lower = first, upper = last, candidate;
                if (label && !label_values(context, label, &lower, &upper)) return NULL;
                int order;
                if (!constant_compare(lower, first, &order)) return NULL;
                if (order < 0) lower = first;
                if (!constant_compare(upper, last, &order)) return NULL;
                if (order > 0) upper = last;
                if (!constant_compare(lower, upper, &order)) return NULL;
                if (order <= 0 && uncovered_tag(context, case_statement->as.case_stmt.arms,
                    fallback ? variant->as.variant.arms : NULL, lower, upper, &candidate)) {
                    if (selected && selected != arm) { valid = false; break; }
                    selected = arm; representative = candidate;
                }
                label = label ? label->next : NULL;
            } while (label);
        }
    }
    if (!valid) {
        binding->type_instance_checked = true;
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, case_arm->span, REPORT_CASE_STATEMENTS,
            "discriminating case labels must select exactly one record variant");
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, variant->span,
            "record alternatives are defined here");
        return NULL;
    }
    if (!selected) return NULL; /* Empty labels have no live entry. */
    bool parameter = semantic_parameter_tag(context, variant->as.variant.tag);
    AstNode *result = parameter ? semantic_refine_parameter_variant(context, source, selected) :
        semantic_refine_record_variant(context, source, representative);
    if (result) {
        binding->type_instance = result;
        case_arm->type_instance = result;
    }
    return result;
}
