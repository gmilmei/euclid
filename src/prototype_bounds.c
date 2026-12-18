#include "semantic.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

typedef enum ActualMarker { MARKER_NONE, MARKER_ANY, MARKER_UNKNOWN, MARKER_PARAMETER } ActualMarker;

typedef struct ActualBinding {
    Symbol *formal;
    ConstantValue value;
    ConstantClass classification;
    ActualMarker marker;
    struct ActualBinding *next, *next_allocated;
} ActualBinding;

/* Temporary expression graphs borrow text and semantic identities. Each
 * query owns its graph and caches, so one application cannot change another.
 */
typedef struct ExpressionCopy {
    AstNode *source;
    AstNode node;
    Symbol symbol;
    struct ExpressionCopy *next, *bucket_next;
} ExpressionCopy;

typedef struct Substitution {
    SemanticContext *context;
    ActualBinding *bindings;
    ExpressionCopy *copies, *last;
    ExpressionCopy *buckets[1024];
    bool failed;
} Substitution;

static void memory_error(Substitution *s, SourceSpan span)
{
    if (!s->failed)
        diagnostic_emit(&s->context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while substituting prototype parameters");
    s->failed = true;
}

static ActualBinding *binding(ActualBinding *list, Symbol *formal)
{
    for (; list; list = list->next) if (list->formal == formal) return list;
    return NULL;
}

static AstNode *copy(Substitution *s, AstNode *source)
{
    if (!source || s->failed) return NULL;
    size_t bucket = ((uintptr_t)source >> 4) % 1024;
    for (ExpressionCopy *c = s->buckets[bucket]; c; c = c->bucket_next)
        if (c->source == source) return &c->node;
    ExpressionCopy *c = calloc(1, sizeof(*c));
    if (!c) { memory_error(s, source->span); return NULL; }
    c->source = source;
    c->node = *source;
    c->node.constant_state = c->node.constant_class_state = 0;
    c->node.type_instance = c->node.type_arguments = c->node.allocation_type = NULL;
    c->node.type_instance_checked = c->node.type_arguments_checked = false;
    c->node.expression_type_state = 0;
    c->node.expression_type = (ExpressionType){0};
    c->node.constant = (ConstantValue){0};
    c->node.set_constants = NULL;
    c->node.constant_class = CONSTANT_CLASS_UNKNOWN;
    c->node.next = c->node.next_allocated = NULL;
    c->bucket_next = s->buckets[bucket];
    s->buckets[bucket] = c;
    if (s->last) s->last->next = c;
    else s->copies = c;
    s->last = c;
    return &c->node;
}

static AstNode *substitute(Substitution *s, AstNode *source)
{
    AstNode *root = copy(s, source);
    /* New dependencies append to the work list, including shared constant
     * definitions. The source graph is never changed or recursively walked.
     */
    for (ExpressionCopy *c = s->copies; c && !s->failed; c = c->next) {
        AstNode *n = &c->node;
        n->standard_argument = NULL;
        ActualBinding *actual = n->kind == AST_NAME ? binding(s->bindings, n->symbol) : NULL;
        if (actual) {
            n->constant = actual->value;
            n->constant_class = actual->classification;
            n->constant_state = n->constant_class_state = 2;
        } else {
            if (n->symbol && n->symbol->kind == SYMBOL_PARAMETER &&
                n->symbol->scope && n->symbol->scope->kind == SCOPE_PROTOTYPE &&
                !(n->kind == AST_SELECT && n->symbol->standard == STANDARD_STRING_LENGTH)) {
                /* An enclosing prototype has not been instantiated here. */
                n->constant_class_state = 2;
            }
            if ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol &&
                n->symbol->kind == SYMBOL_CONSTANT && n->symbol->declaration &&
                n->symbol->declaration->kind == AST_CONST_DECL) {
                c->symbol = *n->symbol;
                c->symbol.declaration = copy(s, n->symbol->declaration);
                c->symbol.definition = c->symbol.declaration;
                n->symbol = &c->symbol;
            }
            if (n->kind == AST_SELECT && n->symbol &&
                n->symbol->standard == STANDARD_STRING_LENGTH) {
                bool literal;
                AstNode *argument = semantic_string_length(c->source->as.select.base, &literal, NULL);
                n->standard_argument = copy(s, argument);
            }
#define COPY(child) do { (child) = copy(s, (child)); } while (0)
            switch (n->kind) {
            case AST_UNARY: COPY(n->as.unary.operand); break;
            case AST_BINARY: COPY(n->as.binary.left); COPY(n->as.binary.right); break;
            case AST_SELECT: COPY(n->as.select.base); break;
            case AST_APPLY: COPY(n->as.apply.callee); COPY(n->as.apply.arguments); break;
            case AST_DEREFERENCE: COPY(n->as.dereference.operand); break;
            case AST_RANGE: COPY(n->as.range.lower); COPY(n->as.range.upper); break;
            case AST_CONST_DECL: COPY(n->as.declaration.value); break;
            case AST_STRUCTURED_CONSTANT: COPY(n->as.list.items); break;
            case AST_ENUMERATION: COPY(n->as.enumeration.values); break;
            case AST_LABELS: COPY(n->as.list.items); break;
            case AST_CASE_ARM: case AST_VARIANT_ARM:
                COPY(n->as.arm.labels);
                COPY(n->as.arm.end_label);
                n->as.arm.body = NULL;
                break;
            default: break;
            }
#undef COPY
        }
        if (n->kind != AST_CONST_DECL && n->kind != AST_CASE_ARM && n->kind != AST_VARIANT_ARM)
            n->next = copy(s, c->source->next);
    }
    return s->failed ? NULL : root;
}

static void destroy(Substitution *s)
{
    ExpressionCopy *c = s->copies;
    while (c) { ExpressionCopy *next = c->next; ast_release_constant_data(&c->node); free(c); c = next; }
}

static bool case_end(SemanticContext *context, AstNode *arm, ActualBinding *bindings)
{
    if (!arm->as.arm.end_label || (arm->flags & AST_FLAG_OTHERWISE)) return true;
    Substitution s = {.context = context, .bindings = bindings};
    AstNode *temporary = substitute(&s, arm);
    bool ok = temporary && semantic_check_end_marker(context, temporary);
    destroy(&s);
    return ok;
}

bool semantic_check_case_end(SemanticContext *context, AstNode *arm)
{
    return case_end(context, arm, NULL);
}

static bool same_value(ConstantValue a, ConstantValue b)
{
    if (a.kind != b.kind) return false;
    if (a.array_value || b.array_value)
        return a.array_value == b.array_value && a.array_grouping == b.array_grouping;
    if (a.kind == CONSTANT_UNKNOWN || a.kind == CONSTANT_ERROR) return true;
    int order;
    return constant_compare(a, b, &order) && order == 0;
}

static bool arguments(SemanticContext *context, AstNode *application,
                       Symbol *prototype, ActualBinding **bindings,
                       ActualBinding **allocated, ExpressionCopy **retained)
{
    AstNode *parameters = prototype->declaration->as.declaration.parameters;
    DiagnosticReportSection section = semantic_prototype_report_section(prototype);
    AstNode *actual = application->as.apply.arguments;
    ActualBinding *caller = *bindings;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL;
         group; group = group->next) {
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            if (!actual) {
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, application->span, section,
                                "too few actual parameters for prototype '%s'", prototype->name);
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                                "parameter '%s' requires an actual value", name->as.text.data);
                return false;
            }
            Substitution s = {.context = context, .bindings = caller};
            AstNode *expression = substitute(&s, actual);
            ActualBinding *entry = expression ? calloc(1, sizeof(*entry)) : NULL;
            if (expression && !entry) memory_error(&s, actual->span);
            if (!entry) { destroy(&s); return false; }
            entry->formal = name->symbol;
            if (actual->kind == AST_ACTUAL) {
                if (!strcmp(actual->as.text.data, "any")) entry->marker = MARKER_ANY;
                else if (!strcmp(actual->as.text.data, "unknown")) entry->marker = MARKER_UNKNOWN;
                else if (!strcmp(actual->as.text.data, "parameter")) entry->marker = MARKER_PARAMETER;
            } else if (actual->kind == AST_NAME) {
                ActualBinding *forwarded = binding(caller, actual->symbol);
                if (forwarded) entry->marker = forwarded->marker;
            }
            entry->classification = constant_classify(expression, &context->diagnostics);
            if (entry->classification == CONSTANT_CLASS_VARIABLE) {
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, actual->span, section,
                                "actual parameter '%s' of prototype '%s' must be a constant expression",
                                name->as.text.data, prototype->name);
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                                "constant formal parameter is declared here");
            } else entry->value = constant_evaluate(expression, &context->diagnostics);
            if (prototype->standard == STANDARD_STRING) {
                if (entry->value.kind == CONSTANT_UNKNOWN) context->deferred_bounds++;
                semantic_check_string_argument(&context->diagnostics, actual, entry->value);
            }
            entry->next = *bindings;
            ActualBinding *existing;
            for (existing = *allocated; existing; existing = existing->next_allocated)
                if (existing->formal == entry->formal && existing->next == entry->next &&
                    existing->classification == entry->classification &&
                    existing->marker == entry->marker &&
                    same_value(existing->value, entry->value)) break;
            if (existing) { free(entry); entry = existing; }
            else { entry->next_allocated = *allocated; *allocated = entry; }
            *bindings = entry;
            /* Aggregate constants borrow nodes of this substitution. Keep
             * their backing graph until every dependent bound is checked. */
            if (s.copies) { s.last->next = *retained; *retained = s.copies; }
            if (context->diagnostics.errors) return false;
            actual = actual->next;
        }
    }
    if (actual) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, actual->span, section,
                        "too many actual parameters for prototype '%s'", prototype->name);
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, prototype->span,
                        "prototype is declared here");
        return false;
    }
    return true;
}

typedef struct ExpansionPath {
    Symbol *symbol;
    struct ExpansionPath *parent, *next_allocated;
} ExpansionPath;

typedef struct ExpansionTask {
    AstNode *type, *site;
    ActualBinding *bindings;
    ExpansionPath *path;
    const char *component;
} ExpansionTask;

typedef struct SeenExpansion {
    AstNode *type;
    ActualBinding *bindings;
    bool manifest;
    struct SeenExpansion *next;
} SeenExpansion;

typedef struct Expansion {
    SemanticContext *context;
    ExpansionTask *tasks;
    size_t count, capacity;
    ActualBinding *bindings;
    ExpansionPath *paths;
    ExpressionCopy *retained;
    SeenExpansion *seen[1024];
    bool failed, applied;
} Expansion;

static void expansion_memory(Expansion *p, AstNode *node)
{
    if (!p->failed)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                        "out of memory while expanding structured prototype bounds");
    p->failed = true;
}

static void push(Expansion *p, ExpansionTask task)
{
    if (!task.type || p->failed) return;
    if (p->count == p->capacity) {
        size_t next = p->capacity ? p->capacity * 2 : 64;
        ExpansionTask *grown = next < p->capacity || next > (size_t)-1 / sizeof(*grown) ?
            NULL : realloc(p->tasks, next * sizeof(*grown));
        if (!grown) { expansion_memory(p, task.type); return; }
        p->tasks = grown;
        p->capacity = next;
    }
    p->tasks[p->count++] = task;
}

static bool seen(Expansion *p, ExpansionTask task)
{
    size_t bucket = (((uintptr_t)task.type >> 4) ^ ((uintptr_t)task.bindings >> 4)) % 1024;
    for (SeenExpansion *entry = p->seen[bucket]; entry; entry = entry->next)
        if (entry->type == task.type && entry->bindings == task.bindings &&
            entry->manifest == (task.component != NULL)) return true;
    SeenExpansion *entry = malloc(sizeof(*entry));
    if (!entry) { expansion_memory(p, task.type); return true; }
    *entry = (SeenExpansion){task.type, task.bindings, task.component != NULL, p->seen[bucket]};
    p->seen[bucket] = entry;
    return false;
}

static void fields(Expansion *p, ExpansionTask task, AstNode *members)
{
    for (AstNode *member = members; member; member = member->next) {
        if (member->kind == AST_VAR_DECL || member->kind == AST_CONST_DECL) {
            ExpansionTask child = task;
            child.type = member->as.declaration.type;
            child.site = child.type;
            child.component = "a record component";
            push(p, child);
        } else if (member->kind == AST_VARIANT) {
            ExpansionTask child = task;
            child.type = child.site = member;
            child.component = NULL;
            push(p, child);
        }
    }
}

static bool manifest_value(Expansion *p, ExpansionTask task, AstNode *source,
                           const char *role, ConstantValue *value)
{
    Substitution s = {.context = p->context, .bindings = task.bindings};
    AstNode *expression = substitute(&s, source);
    bool known = false;
    if (expression) {
        ConstantClass classification = constant_classify(expression, &p->context->diagnostics);
        if (classification == CONSTANT_CLASS_UNKNOWN) p->context->deferred_bounds++;
        else if (classification != CONSTANT_CLASS_MANIFEST)
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, source->span, REPORT_RECORD_TYPES,
                            "%s must be manifest", role);
        else {
            *value = constant_evaluate(expression, &p->context->diagnostics);
            known = value->kind != CONSTANT_UNKNOWN && value->kind != CONSTANT_ERROR;
            if (value->kind == CONSTANT_UNKNOWN) p->context->deferred_bounds++;
        }
    }
    destroy(&s);
    return known;
}

typedef struct VariantInterval {
    ConstantValue lower, upper;
    AstNode *label, *arm;
    struct VariantInterval *next;
} VariantInterval;

typedef struct TagDomain {
    ConstantValue lower, upper;
    AstNode *source;
    bool bounded;
} TagDomain;

static AstNode *declared_tag_type(Symbol *symbol)
{
    /* Constant aliases can inherit an explicitly declared subrange. */
    Symbol *slow = symbol;
    size_t steps = 0;
    while (symbol && symbol->declaration) {
        AstNode *declaration = symbol->declaration;
        if (symbol->kind == SYMBOL_ENUM_VALUE) return declaration;
        if (declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER)
            return NULL;
        if (declaration->as.declaration.type) return declaration->as.declaration.type;
        AstNode *value = declaration->as.declaration.value;
        if (!value || (value->kind != AST_NAME && value->kind != AST_SELECT)) return NULL;
        symbol = value->symbol;
        if (++steps % 2 == 0 && slow && slow->declaration) {
            AstNode *v = slow->declaration->as.declaration.value;
            slow = v && (v->kind == AST_NAME || v->kind == AST_SELECT) ? v->symbol : NULL;
        }
        if (symbol && symbol == slow) return NULL;
    }
    return NULL;
}

static TagDomain value_domain(ConstantValue value, AstNode *source)
{
    TagDomain domain = {.source = source, .lower = value, .upper = value};
    if (value.kind == CONSTANT_BOOLEAN) {
        domain.lower.boolean = false;
        domain.upper.boolean = true;
        domain.bounded = true;
    } else if (value.kind == CONSTANT_ENUM && value.enum_type) {
        uint64_t count = 0;
        for (AstNode *v = value.enum_type->as.enumeration.values; v; v = v->next) count++;
        domain.lower.magnitude = 0;
        domain.upper.magnitude = count ? count - 1 : 0;
        domain.bounded = count != 0;
    } else if (value.kind == CONSTANT_INTEGER) {
        domain.lower.magnitude = UINT64_C(9223372036854775808);
        domain.lower.negative = true;
        domain.upper.magnitude = UINT64_MAX;
        domain.upper.negative = false;
        domain.bounded = true;
    } else if (value.kind == CONSTANT_CHAR) {
        domain.lower.magnitude = 0;
        domain.upper.magnitude = UINT64_C(0x10ffff);
        domain.bounded = true;
    }
    return domain;
}

static TagDomain tag_domain(Expansion *p, ExpansionTask task, ConstantValue tag)
{
    AstNode *type = declared_tag_type(task.type->as.variant.tag->symbol);
    if (!type) {
        if (tag.kind == CONSTANT_STRING)
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                            task.type->as.variant.tag->span, REPORT_RECORD_TYPES,
                            "variant tag must have a simple type");
        return value_domain(tag, task.type->as.variant.tag);
    }
    AstNode *source = type;
    ExpansionPath *path = NULL;
    for (;;) {
        if (type->kind == AST_ENUMERATION)
            return value_domain((ConstantValue){.kind = CONSTANT_ENUM, .enum_type = type}, source);
        if (type->kind == AST_RANGE) {
            ConstantValue lower = {0}, upper = {0};
            bool a = manifest_value(p, task, type->as.range.lower, "variant tag type lower bound", &lower);
            bool b = manifest_value(p, task, type->as.range.upper, "variant tag type upper bound", &upper);
            if ((a && lower.kind == CONSTANT_STRING) || (b && upper.kind == CONSTANT_STRING))
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, type->span, REPORT_RECORD_TYPES,
                                "variant tag must have a simple type");
            int order;
            if (a && b && !constant_compare(lower, upper, &order))
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, type->span, REPORT_RECORD_TYPES,
                                "variant tag type has incompatible subrange bounds");
            return (TagDomain){.lower = a ? lower : upper, .upper = upper,
                               .source = source, .bounded = a && b};
        }
        AstNode *application = type->kind == AST_APPLY ? type : NULL;
        if (type->kind == AST_ARRAY_TYPE || type->kind == AST_RECORD_TYPE ||
            type->kind == AST_MODULE_TYPE || type->kind == AST_SET_TYPE ||
            type->kind == AST_COLLECTION_TYPE || type->kind == AST_POINTER_TYPE) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, type->span, REPORT_RECORD_TYPES,
                            "variant tag must have a simple type");
            return (TagDomain){.source = source};
        }
        AstNode *name = application ? type->as.apply.callee : type;
        Symbol *symbol = (name->kind == AST_NAME || name->kind == AST_SELECT) ? name->symbol : NULL;
        if (!symbol || symbol->kind != SYMBOL_TYPE) break;
        if (symbol->scope == p->context->predefined) {
            if (!strcmp(symbol->name, "Boolean"))
                return value_domain((ConstantValue){.kind = CONSTANT_BOOLEAN}, source);
            if (!strcmp(symbol->name, "Integer"))
                return value_domain((ConstantValue){.kind = CONSTANT_INTEGER}, source);
            if (!strcmp(symbol->name, "Char"))
                return value_domain((ConstantValue){.kind = CONSTANT_CHAR}, source);
            if (!symbol->definition) break;
        }
        if (!symbol->definition) break;
        for (ExpansionPath *previous = path; previous; previous = previous->parent)
            if (previous->symbol == symbol) return (TagDomain){.source = source};
        ExpansionPath *entry = malloc(sizeof(*entry));
        if (!entry) { expansion_memory(p, type); break; }
        *entry = (ExpansionPath){symbol, path, p->paths};
        p->paths = path = entry;
        if (symbol->declaration->as.declaration.parameters) {
            if (!application || !arguments(p->context, application, symbol, &task.bindings, &p->bindings, &p->retained)) break;
        } else if (application) break;
        type = symbol->definition->as.declaration.type;
        if (!type) break;
    }
    p->context->deferred_bounds++;
    return (TagDomain){.source = source};
}

static bool domain_value(Expansion *p, TagDomain domain, ConstantValue value,
                          AstNode *source, const char *role)
{
    int order;
    if (domain.lower.kind == CONSTANT_UNKNOWN) { p->context->deferred_bounds++; return false; }
    if (!constant_compare(value, domain.lower, &order)) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, source->span, REPORT_RECORD_TYPES,
                        "%s has an incompatible type for the variant tag", role);
    } else if (domain.bounded) {
        int upper;
        if (!constant_compare(value, domain.upper, &upper)) {
            p->context->deferred_bounds++;
            return false;
        }
        if (order >= 0 && upper <= 0) return true;
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, source->span, REPORT_RECORD_TYPES,
                        "%s is outside the variant tag type's range", role);
    } else return true;
    if (domain.source)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, domain.source->span,
                        "variant tag type is specified here");
    return false;
}

static AstNode *matching_arm(VariantInterval *intervals, ConstantValue value)
{
    for (VariantInterval *entry = intervals; entry; entry = entry->next) {
        int lower, upper;
        if (constant_compare(value, entry->lower, &lower) &&
            constant_compare(value, entry->upper, &upper) && lower >= 0 && upper <= 0)
            return entry->arm;
    }
    return NULL;
}

static bool domain_covered(VariantInterval *intervals, TagDomain domain,
                            ConstantValue *missing)
{
    ConstantValue cursor = domain.lower;
    int empty;
    if (!constant_compare(domain.lower, domain.upper, &empty) || empty > 0) return true;
    for (;;) {
        VariantInterval *found = NULL;
        for (VariantInterval *entry = intervals; entry; entry = entry->next) {
            int lower, upper;
            if (constant_compare(cursor, entry->lower, &lower) &&
                constant_compare(cursor, entry->upper, &upper) && lower >= 0 && upper <= 0) {
                found = entry;
                break;
            }
        }
        if (!found) { *missing = cursor; return false; }
        int end;
        if (!constant_compare(found->upper, domain.upper, &end)) {
            *missing = cursor;
            return false;
        }
        if (end >= 0) return true;
        cursor = found->upper;
        if (cursor.kind == CONSTANT_BOOLEAN) cursor.boolean = true;
        else {
            cursor.magnitude++;
            if (cursor.kind == CONSTANT_CHAR && cursor.magnitude == 0xd800)
                cursor.magnitude = 0xe000;
        }
    }
}

static void missing_value(Expansion *p, AstNode *variant, TagDomain domain,
                           ConstantValue missing)
{
    const char *name = missing.boolean ? "true" : "false";
    if (missing.kind == CONSTANT_ENUM) {
        AstNode *value = missing.enum_type->as.enumeration.values;
        for (uint64_t i = 0; value && i < missing.magnitude; i++) value = value->next;
        if (value) name = value->as.text.data;
    }
    if (missing.kind == CONSTANT_CHAR)
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, variant->span, REPORT_RECORD_TYPES,
                        "variant labels do not cover Char value U+%04llX",
                        (unsigned long long)missing.magnitude);
    else diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, variant->span, REPORT_RECORD_TYPES,
                         "variant labels do not cover tag value '%s'", name);
    if (domain.source)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, domain.source->span,
                        "variant tag type is specified here");
}

static void variant(Expansion *p, ExpansionTask task)
{
    AstNode *node = task.type;
    ActualBinding *tag_binding = binding(task.bindings, node->as.variant.tag->symbol);
    ActualMarker marker = tag_binding ? tag_binding->marker : MARKER_NONE;
    ConstantValue tag = {0}, default_value = {0};
    bool tag_known = marker == MARKER_NONE &&
        manifest_value(p, task, node->as.variant.tag, "variant tag", &tag);
    if (marker == MARKER_UNKNOWN || marker == MARKER_PARAMETER) p->context->deferred_bounds++;
    TagDomain domain = tag_domain(p, task, tag);
    if (p->context->diagnostics.errors || p->failed) return;
    if (tag_known) domain_value(p, domain, tag, node->as.variant.tag, "variant tag value");
    bool default_known = node->as.variant.default_value &&
        manifest_value(p, task, node->as.variant.default_value, "variant default", &default_value);
    if (default_known)
        domain_value(p, domain, default_value, node->as.variant.default_value, "variant default");
    VariantInterval *intervals = NULL;
    AstNode *fallback = NULL, *selected = NULL;
    bool complete = true;
    for (AstNode *arm = node->as.variant.arms; arm && !p->context->diagnostics.errors;
         arm = arm->next) {
        if (arm->flags & AST_FLAG_OTHERWISE) { fallback = arm; continue; }
        for (AstNode *label = arm->as.arm.labels ? arm->as.arm.labels->as.list.items : NULL;
             label && !p->context->diagnostics.errors; label = label->next) {
            AstNode *lower = label->kind == AST_RANGE ? label->as.range.lower : label;
            AstNode *upper = label->kind == AST_RANGE ? label->as.range.upper : label;
            ConstantValue a = {0}, b = {0};
            bool a_known = manifest_value(p, task, lower, "variant case label", &a);
            bool b_known = upper == lower ? (b = a, a_known) :
                manifest_value(p, task, upper, "variant case label", &b);
            int order;
            if (!a_known || !b_known) {
                complete = false;
                continue;
            }
            if (!constant_compare(a, b, &order)) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, upper->span, REPORT_RECORD_TYPES,
                                "variant case label range bounds have incompatible types");
                break;
            }
            if (!domain_value(p, domain, a, lower, "variant case label") ||
                !domain_value(p, domain, b, upper, "variant case label")) {
                complete = false;
                continue;
            }
            if (order > 0) continue; /* Empty subrange label. */
            for (VariantInterval *other = intervals; other; other = other->next) {
                int left, right;
                if (constant_compare(a, other->upper, &left) &&
                    constant_compare(b, other->lower, &right) && left <= 0 && right >= 0) {
                    diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, label->span, REPORT_RECORD_TYPES,
                                    "variant case labels overlap");
                    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, other->label->span,
                                    "overlapping case label is defined here");
                    break;
                }
            }
            VariantInterval *entry = malloc(sizeof(*entry));
            if (!entry) { expansion_memory(p, label); break; }
            *entry = (VariantInterval){a, b, label, arm, intervals};
            intervals = entry;
            if (tag_known) {
                int left, right;
                if (!constant_compare(tag, a, &left) || !constant_compare(tag, b, &right)) {
                    complete = false;
                    p->context->deferred_bounds++;
                } else if (left >= 0 && right <= 0) selected = arm;
            }
        }
        if (!p->context->diagnostics.errors) case_end(p->context, arm, task.bindings);
    }
    int empty_domain;
    bool finite_covered = domain.bounded &&
        constant_compare(domain.lower, domain.upper, &empty_domain) && empty_domain > 0;
    if (complete && !p->failed && !p->context->diagnostics.errors && domain.bounded &&
        (domain.lower.kind == CONSTANT_ENUM || domain.lower.kind == CONSTANT_BOOLEAN ||
         domain.lower.kind == CONSTANT_CHAR)) {
        ConstantValue missing;
        finite_covered = domain_covered(intervals, domain, &missing);
        if (!fallback && !finite_covered) missing_value(p, node, domain, missing);
    }
    if (default_known && complete && !fallback && !p->context->diagnostics.errors &&
        !matching_arm(intervals, default_value))
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.variant.default_value->span, REPORT_RECORD_TYPES,
                        "variant default does not match any variant");
    if (!p->failed && !p->context->diagnostics.errors) {
        if (marker == MARKER_ANY && complete) {
            for (AstNode *arm = node->as.variant.arms; arm; arm = arm->next) {
                if ((arm->flags & AST_FLAG_OTHERWISE) && finite_covered) continue;
                VariantInterval *only = NULL;
                bool singleton = true;
                for (VariantInterval *entry = intervals; entry; entry = entry->next)
                    if (entry->arm == arm) {
                        int order;
                        if (only || !constant_compare(entry->lower, entry->upper, &order) || order)
                            singleton = false;
                        only = entry;
                    }
                if (!only && !(arm->flags & AST_FLAG_OTHERWISE)) continue;
                ActualBinding *refined = calloc(1, sizeof(*refined));
                if (!refined) { expansion_memory(p, arm); break; }
                refined->formal = tag_binding->formal;
                if (only && singleton) {
                    refined->value = only->lower;
                    refined->classification = CONSTANT_CLASS_MANIFEST;
                }
                refined->next = task.bindings;
                refined->next_allocated = p->bindings;
                p->bindings = refined;
                ExpansionTask child = task;
                child.bindings = refined;
                fields(p, child, arm->as.arm.body);
            }
        } else if (tag_known && complete) {
            if (!selected) selected = fallback;
            if (selected) fields(p, task, selected->as.arm.body);
            else diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                                 node->as.variant.tag->span, REPORT_RECORD_TYPES,
                                 "no variant matches the manifest tag value");
        }
    }
    while (intervals) { VariantInterval *next = intervals->next; free(intervals); intervals = next; }
}

static void expand(Expansion *p, ExpansionTask task)
{
    AstNode *type = task.type;
    if (seen(p, task)) return;
    if (type->kind == AST_VARIANT) { variant(p, task); return; }
    if (type->kind == AST_RANGE) {
        Substitution s = {.context = p->context, .bindings = task.bindings};
        AstNode *range = substitute(&s, type);
        if (range) {
            semantic_check_bound(p->context, range->as.range.lower, task.site, "lower", task.component);
            semantic_check_bound(p->context, range->as.range.upper, task.site, "upper", task.component);
        }
        destroy(&s);
        return;
    }
    if (type->kind == AST_ARRAY_TYPE) {
        ExpansionTask child = task;
        child.type = type->as.type_form.element;
        child.site = child.type;
        child.component = "an array component";
        push(p, child);
        child.type = type->as.type_form.index;
        child.site = child.type;
        child.component = NULL;
        push(p, child);
        return;
    }
    if (type->kind == AST_RECORD_TYPE) {
        fields(p, task, type->as.type_form.members);
        return;
    }
    if (type->kind != AST_NAME && type->kind != AST_SELECT && type->kind != AST_APPLY) {
        if (type->kind == AST_FORWARD || (task.bindings &&
            (type->kind == AST_MODULE_TYPE || type->kind == AST_SET_TYPE ||
             type->kind == AST_COLLECTION_TYPE || type->kind == AST_POINTER_TYPE)))
            p->context->deferred_bounds++;
        return;
    }
    AstNode *application = type->kind == AST_APPLY ? type : NULL;
    AstNode *callee = application ? type->as.apply.callee : type;
    if (callee->kind != AST_NAME && callee->kind != AST_SELECT) {
        p->context->deferred_bounds++;
        return;
    }
    Symbol *symbol = callee->symbol;
    if (!symbol) { p->context->deferred_bounds++; return; }
    if (symbol->kind != SYMBOL_TYPE || !symbol->definition) return;
    for (ExpansionPath *path = task.path; path; path = path->parent)
        if (path->symbol == symbol) { p->context->deferred_bounds++; return; }
    ExpansionPath *path = malloc(sizeof(*path));
    if (!path) { expansion_memory(p, type); return; }
    *path = (ExpansionPath){symbol, task.path, p->paths};
    p->paths = task.path = path;
    if (symbol->declaration->as.declaration.parameters) {
        if (!application) {
            if (symbol->standard == STANDARD_STRING)
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, callee->span, REPORT_ARRAY_TYPES,
                                "String prototype requires one length argument");
            else p->context->deferred_bounds++;
            return;
        }
        p->applied = true;
        if (!arguments(p->context, application, symbol, &task.bindings, &p->bindings, &p->retained)) return;
    } else if (application) { p->context->deferred_bounds++; return; }
    task.type = symbol->definition->as.declaration.type;
    push(p, task);
}

void semantic_check_applied_bounds(SemanticContext *context, AstNode *type,
                                   const char *component)
{
    if (!type) return;
    Expansion p = {.context = context};
    size_t before = context->diagnostics.errors;
    push(&p, (ExpansionTask){.type = type, .site = type, .component = component});
    while (p.count && !p.failed && context->diagnostics.errors == before)
        expand(&p, p.tasks[--p.count]);
    if (p.applied && context->diagnostics.errors > before)
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, type->span,
                        "while checking this prototype application");
    free(p.tasks);
    while (p.bindings) {
        ActualBinding *next = p.bindings->next_allocated;
        free(p.bindings);
        p.bindings = next;
    }
    Substitution retained = {.copies = p.retained};
    destroy(&retained);
    while (p.paths) {
        ExpansionPath *next = p.paths->next_allocated;
        free(p.paths);
        p.paths = next;
    }
    for (size_t i = 0; i < 1024; i++)
        while (p.seen[i]) {
            SeenExpansion *next = p.seen[i]->next;
            free(p.seen[i]);
            p.seen[i] = next;
        }
}
