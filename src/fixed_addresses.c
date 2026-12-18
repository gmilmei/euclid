#include "semantic.h"
#include "ast_nodes.h"
#include "type_access.h"
#include <string.h>

AstNode *semantic_fixed_address(AstNode *declaration)
{
    return declaration && declaration->kind == AST_VAR_DECL && declaration->scope &&
        declaration->scope->kind == SCOPE_MODULE ? declaration->as.declaration.address : NULL;
}

bool semantic_type_has_fixed_address(SemanticContext *context, AstNode *syntax)
{
    if (!context->has_fixed_addresses) return false;
    AstNodes pending = {0}, seen = {0};
    bool result = false;
    if (!ast_nodes_push(&pending, syntax)) goto memory;
    while (pending.count) {
        AstNode *shape = pending.items[--pending.count];
        if (!shape) continue;
        bool visited = false;
        for (size_t i = 0; i < seen.count; i++) if (seen.items[i] == shape) { visited = true; break; }
        if (visited) continue;
        if (!ast_nodes_push(&seen, shape)) goto memory;
        if (shape->kind == AST_ARRAY_TYPE) {
            if (!ast_nodes_push(&pending, shape->as.type_form.element)) goto memory;
        } else if (shape->kind == AST_MODULE_TYPE || shape->kind == AST_RECORD_TYPE) {
            for (AstNode *field = shape->as.type_form.members; field; field = field->next) {
                if (field->kind != AST_VAR_DECL) continue;
                if (semantic_fixed_address(field)) { result = true; goto done; }
                if (!ast_nodes_push(&pending, field->as.declaration.type)) goto memory;
            }
        } else {
            /* This storage property must not instantiate a receiver-derived
             * type merely to find out whether it contains absolute storage. */
            AstNode *source = shape->type_instance;
            if (!source && shape->kind == AST_APPLY) source = shape->as.apply.callee;
            if (!source && (shape->kind == AST_NAME || shape->kind == AST_SELECT)) {
                source = semantic_type_alias_target(shape);
                if (!source && shape->symbol)
                    source = semantic_declaration_type_syntax(shape->symbol->definition ?
                        shape->symbol->definition : shape->symbol->declaration);
            }
            if (!ast_nodes_push(&pending, source)) goto memory;
        }
    }
done:
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
    return result;
memory:
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, syntax->span,
        "out of memory while checking fixed-address components");
    goto done;
}

static bool manifest_expression(SemanticContext *c, AstNode *n)
{
    return !n || constant_classify(n, &c->diagnostics) == CONSTANT_CLASS_MANIFEST;
}

typedef struct ManifestVisit {
    AstNode *node;
    Symbol *symbol;
    bool active;
    struct ManifestVisit *next;
} ManifestVisit;

typedef enum ManifestTaskKind { MANIFEST_TYPE, MANIFEST_EXPRESSION,
    MANIFEST_MEMBERS, MANIFEST_ARMS, MANIFEST_IMPORTS, MANIFEST_LEAVE } ManifestTaskKind;

typedef struct ManifestTask {
    ManifestTaskKind kind;
    AstNode *node;
    Symbol *symbol;
    ScopeImport *imports;
    ManifestVisit *visit;
} ManifestTask;

typedef struct ManifestTasks {
    ManifestTask *items;
    size_t count, capacity;
} ManifestTasks;

static bool manifest_push(ManifestTasks *tasks, ManifestTask task)
{
    ManifestTask *items = worklist_reserve(tasks->items, &tasks->capacity,
        tasks->count, 1, sizeof(*items));
    if (!items) return false;
    tasks->items = items; tasks->items[tasks->count++] = task;
    return true;
}

static bool manifest_type(SemanticContext *c, AstNode *syntax)
{
    ManifestTasks tasks = {0};
    ManifestVisit *visits = NULL;
    bool valid = false;
    if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_TYPE, .node = syntax})) goto memory;
    while (tasks.count) {
        ManifestTask task = tasks.items[--tasks.count];
        AstNode name = {.kind = AST_NAME, .symbol = task.symbol};
        if (task.symbol) {
            name.span = task.symbol->span;
            name.as.text.data = task.symbol->name; name.as.text.length = task.symbol->length;
        }
        AstNode *node = task.symbol ? &name : task.node;
        if (task.kind == MANIFEST_LEAVE) { task.visit->active = false; continue; }
        if (task.kind == MANIFEST_EXPRESSION) {
            if (!manifest_expression(c, node)) goto done;
            continue;
        }
        if (task.kind == MANIFEST_IMPORTS) {
            ScopeImport *entry = task.imports;
            if (!entry) continue;
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_IMPORTS, .imports = entry->next})) goto memory;
            if (entry->implicit) continue;
            if (semantic_symbol_is_variable(entry->symbol)) goto done;
            if (entry->symbol->kind == SYMBOL_CONSTANT || entry->symbol->kind == SYMBOL_TYPE)
                if (!manifest_push(&tasks, (ManifestTask){.kind = entry->symbol->kind == SYMBOL_TYPE ?
                    MANIFEST_TYPE : MANIFEST_EXPRESSION, .symbol = entry->symbol})) goto memory;
            continue;
        }
        if (task.kind == MANIFEST_ARMS) {
            if (!node) continue;
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_ARMS, .node = node->next}) ||
                !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_MEMBERS, .node = node->as.arm.body})) goto memory;
            continue;
        }
        if (task.kind == MANIFEST_MEMBERS) {
            if (!node) continue;
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_MEMBERS, .node = node->next})) goto memory;
            if (node->kind == AST_BIND_DECL) goto done;
            if (node->kind == AST_VARIANT) {
                if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_ARMS, .node = node->as.variant.arms}) ||
                    !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = node->as.variant.default_value}) ||
                    !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = node->as.variant.tag})) goto memory;
            } else if (node->kind == AST_TYPE_DECL) {
                Symbol *symbol = node->as.declaration.names->symbol;
                if (symbol && symbol->definition != node) continue;
                if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_TYPE, .node = node->as.declaration.type})) goto memory;
            } else if (node->kind == AST_CONST_DECL) {
                if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = node->as.declaration.value})) goto memory;
            } else if (node->kind == AST_VAR_DECL) {
                AstNode *address = node->as.declaration.address;
                AstNode *bits = address && address->as.address.bits ? address->as.address.bits->as.single.value : NULL;
                if ((bits && (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = bits->as.range.upper}) ||
                              !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = bits->as.range.lower}))) ||
                    (address && !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = address->as.address.value})) ||
                    !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_EXPRESSION, .node = node->as.declaration.value}) ||
                    !manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_TYPE, .node = node->as.declaration.type})) goto memory;
            }
            continue;
        }
        if (!node) goto done;
        ManifestVisit *visit = visits;
        for (; visit; visit = visit->next)
            if (visit->node == task.node && visit->symbol == task.symbol) break;
        if (visit) { if (visit->active) goto done; continue; }
        visit = malloc(sizeof(*visit));
        if (!visit) goto memory;
        *visit = (ManifestVisit){task.node, task.symbol, true, visits}; visits = visit;
        if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_LEAVE, .visit = visit})) goto memory;
        AstNode *alias = semantic_type_alias_target(node);
        if (alias) {
            if (node->symbol->declaration->as.declaration.parameters) goto done;
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_TYPE, .node = alias})) goto memory;
            continue;
        }
        if (node->kind == AST_APPLY)
            for (AstNode *argument = node->as.apply.arguments; argument; argument = argument->next)
                if (!manifest_expression(c, argument)) goto done;
        AstNode *shape = semantic_component_shape(c, node);
        if (!shape || shape->kind == AST_NAME || shape->kind == AST_SYMBOL) {
            ExpressionType type = semantic_expression_type(c, shape ? shape : node);
            if (!type.denotes_type || (type.kind != TYPE_BOOLEAN && type.kind != TYPE_CHAR && type.kind != TYPE_STORAGE_UNIT)) goto done;
        } else if (shape->kind == AST_ENUMERATION) continue;
        else if (shape->kind == AST_RANGE) {
            if (!manifest_expression(c, shape->as.range.lower) || !manifest_expression(c, shape->as.range.upper)) goto done;
        } else if (shape->kind == AST_ARRAY_TYPE || shape->kind == AST_SET_TYPE) {
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_TYPE, .node = shape->as.type_form.element}) ||
                (shape->kind == AST_ARRAY_TYPE && !manifest_push(&tasks,
                    (ManifestTask){.kind = MANIFEST_TYPE, .node = shape->as.type_form.index}))) goto memory;
        } else if (shape->kind == AST_MODULE_TYPE || shape->kind == AST_RECORD_TYPE) {
            if (!manifest_expression(c, shape->as.type_form.alignment)) goto done;
            if (!manifest_push(&tasks, (ManifestTask){.kind = MANIFEST_MEMBERS, .node = shape->as.type_form.members}) ||
                (shape->kind == AST_MODULE_TYPE && !manifest_push(&tasks,
                    (ManifestTask){.kind = MANIFEST_IMPORTS, .imports = shape->scope->imports}))) goto memory;
        } else goto done;
    }
    valid = true;
    goto done;
memory:
    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, syntax->span,
        "out of memory while checking a fixed-address type");
done:
    free(tasks.items);
    while (visits) { ManifestVisit *next = visits->next; free(visits); visits = next; }
    return valid;
}

void semantic_fixed_address_rules(SemanticContext *c, AstNode *n)
{
    if (!c->has_fixed_addresses) return;
    if (n->kind == AST_ARRAY_TYPE || n->kind == AST_COLLECTION_TYPE) {
        if (semantic_type_has_fixed_address(c, n->as.type_form.element))
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_CONSTANTS_VARIABLES,
                "fixed-address components must belong directly to a machine-dependent module");
        return;
    }
    if (n->kind != AST_VAR_DECL && n->kind != AST_RESULT) return;
    AstNode *address = n->as.declaration.address;
    /* An at specification in a machine record is a relative field offset. */
    if (address && n->scope->kind == SCOPE_RECORD &&
        n->scope->owner && (n->scope->owner->flags & AST_FLAG_MACHINE)) return;
    AstNode *type = n->as.declaration.type;
    if (!address && !semantic_type_has_fixed_address(c, type)) return;
    if (n->scope->kind != SCOPE_MODULE || !(n->scope->owner->flags & AST_FLAG_MACHINE))
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_CONSTANTS_VARIABLES,
            "fixed-address component requires a machine-dependent module component declaration");
    size_t errors = c->diagnostics.errors;
    if (!manifest_type(c, type))
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, type->span,
            c->diagnostics.errors == errors ? semantic_constant_report_section(c, type,
                (ConstantValue){.kind = CONSTANT_UNKNOWN}, REPORT_CONSTANTS_VARIABLES) : REPORT_NONE,
            "fixed-address component requires a manifest type");
    if (address) {
        ConstantValue value = constant_evaluate(address->as.address.value, &c->diagnostics);
        if (!manifest_expression(c, address->as.address.value) || value.kind != CONSTANT_INTEGER || value.negative)
            diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, address->span,
                semantic_constant_report_section(c, address->as.address.value, value, REPORT_CONSTANTS_VARIABLES),
                "fixed address requires a nonnegative manifest Integer");
    }
}
