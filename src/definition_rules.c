#include "semantic.h"
#include "worklist.h"
#include <stdlib.h>
#include <string.h>

typedef struct Task {
    AstNode *node;
    bool collection_object, declaration_name;
} Task;
typedef struct RulePass {
    SemanticContext *context;
    Task *pending;
    size_t count, capacity;
    bool failed;
} RulePass;

static bool routine(AstNode *node)
{
    return node && (node->kind == AST_FUNCTION_DECL || node->kind == AST_PROCEDURE_DECL);
}

static bool forward_routine(AstNode *node)
{
    return routine(node) &&
        node->as.declaration.body->as.routine.body->kind == AST_FORWARD;
}

static bool incomplete(Symbol *symbol, SourceSpan use)
{
    if (!symbol || symbol->kind != SYMBOL_TYPE || !symbol->declaration) return false;
    if (symbol->standard == STANDARD_COMPONENT) return false;
    if (!source_same_file(symbol->span, use)) return false;
    AstNode *decl = symbol->declaration;
    AstNode *definition = symbol->definition;
    if (!definition) return true;
    size_t at = use.start.byte_offset;
    if (decl->as.declaration.type->kind == AST_FORWARD)
        return at < definition->span.end.byte_offset;
    return at >= definition->span.start.byte_offset && at < definition->span.end.byte_offset;
}

static void declaration_note(RulePass *p, Symbol *symbol)
{
    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, symbol->span,
                    "declaration of '%s' is here", symbol->name);
}

static bool variable(Symbol *symbol)
{
    return semantic_symbol_is_variable(symbol);
}

static AstNode *explicit_import(AstNode *clauses, Symbol *self)
{
    for (; clauses; clauses = clauses->next)
        for (AstNode *name = clauses->as.import.items; name; name = name->next)
            if (!self || name->symbol != self) return name;
    return NULL;
}

static AstNode *definition_import(Symbol *symbol, AstNode *decl)
{
    if (routine(decl))
        return explicit_import(decl->as.declaration.body->as.routine.imports, symbol);
    if (decl && decl->kind == AST_TYPE_DECL) {
        AstNode *definition = symbol && symbol->definition ? symbol->definition : decl;
        AstNode *type = definition->as.declaration.type;
        if (type->kind == AST_MODULE_TYPE)
            return explicit_import(type->as.type_form.imports, NULL);
    }
    return NULL;
}

static void pervasive(RulePass *p, AstNode *where, Symbol *symbol, AstNode *decl)
{
    if ((symbol && variable(symbol)) || (decl &&
        (decl->kind == AST_VAR_DECL || decl->kind == AST_BIND_DECL))) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, where->span, REPORT_SCOPE_RULES,
                        "a variable must not be declared pervasive");
        return;
    }
    AstNode *import = definition_import(symbol, decl);
    if (import) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, where->span, REPORT_SCOPE_RULES,
                        "a pervasive definition must not explicitly import identifiers other than its own routine name");
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, import->span,
                        "explicit import is here");
    }
}

static bool signature_local(Symbol *symbol, AstNode *type, Scope *formals)
{
    for (Scope *scope = symbol->scope; scope && formals; scope = scope->parent)
        if (scope == formals) return true;
    return source_same_file(symbol->span, type->span) &&
        symbol->span.start.byte_offset >= type->span.start.byte_offset &&
        symbol->span.start.byte_offset < type->span.end.byte_offset;
}

static bool module_exports_symbol(AstNode *module, Symbol *symbol)
{
    AstNode *exports = module->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next)
        if (item->as.export.target->symbol == symbol) return true;
    return false;
}

static void exported_type(RulePass *p, AstNode *module, AstNode *item,
                          AstNode *type, Scope *formals)
{
    if (!type) return;
    size_t count = 0, capacity = 0;
    AstNode **pending = worklist_reserve(NULL, &capacity, 0, 1, sizeof(*pending));
    if (!pending) goto memory_error;
    pending[count++] = type;
    while (count) {
        AstNode *node = pending[--count];
        Symbol *symbol = node->kind == AST_NAME ? node->symbol : NULL;
        if (symbol && !signature_local(symbol, type, formals) &&
            !module_exports_symbol(module, symbol) &&
            semantic_export_name(p->context, module->scope->parent,
                symbol->name, symbol->length) != symbol) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_MODULE_EXPORTING,
                "exported component '%s' uses inaccessible type dependency '%s'",
                item->as.export.target->symbol->name, symbol->name);
            declaration_note(p, symbol);
            break;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t length = ast_compilation_children(node, children);
        AstNode **grown = worklist_reserve(pending, &capacity, count,
            length + 1, sizeof(*grown));
        if (!grown) { free(pending); goto memory_error; }
        pending = grown;
        if (node != type && node->next) pending[count++] = node->next;
        for (size_t i = 0; i < length; i++) pending[count++] = children[i];
    }
    free(pending);
    return;
memory_error:
    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, type->span,
        "out of memory while checking exported type dependencies");
    p->failed = true;
}

static void module_signature_exports(RulePass *p, AstNode *module)
{
    AstNode *exports = module->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next) {
        Symbol *symbol = item->as.export.target->symbol;
        AstNode *decl = symbol ? symbol->declaration : NULL;
        if (!decl) continue;
        if (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL)
            exported_type(p, module, item, decl->as.declaration.type, NULL);
        else if (routine(decl)) {
            AstNode *params = decl->as.declaration.parameters;
            for (AstNode *group = params ? params->as.list.items : NULL; group; group = group->next)
                exported_type(p, module, item, group->as.declaration.type, decl->scope);
            AstNode *result = decl->as.declaration.result;
            if (result) exported_type(p, module, item, result->as.declaration.type, decl->scope);
        } else if (decl->kind == AST_CONVERTER_DECL) {
            exported_type(p, module, item, decl->as.converter.source_type, NULL);
            exported_type(p, module, item, decl->as.converter.target_type, NULL);
        }
    }
}

static void module_value_exports(RulePass *p, AstNode *module)
{
    AstNode *exports = module->as.type_form.exports;
    for (AstNode *e = exports ? exports->as.list.items : NULL; e; e = e->next) {
        AstNode *target = e->as.export.target;
        if (target->kind != AST_SYMBOL && target->kind != AST_NAME) continue;
        bool assignment = !strcmp(target->as.text.data, ":=");
        if (!assignment && strcmp(target->as.text.data, "=")) continue;
        if (assignment && module->as.type_form.final) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, target->span, REPORT_MODULE_EXPORTING,
                "assignment cannot be exported by a module with a final action");
            return;
        }
        for (ScopeImport *import = module->scope->imports; import; import = import->next)
            if (import->symbol->scope != module->scope && semantic_symbol_is_variable(import->symbol)) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, target->span, REPORT_MODULE_EXPORTING,
                    "'%s' cannot be exported by a module that imports variables", target->as.text.data);
                diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, import->span,
                    "variable '%s' is imported here", import->symbol->name);
                return;
            }
    }
}

static void imports(RulePass *p, AstNode *owner, AstNode *clauses)
{
    Scope *scope = owner->scope;
    bool is_module = owner->kind == AST_MODULE_TYPE;
    for (; clauses; clauses = clauses->next)
        for (AstNode *name = clauses->as.import.items; name; name = name->next) {
            Symbol *symbol = name->symbol;
            if (!symbol) continue;
            if (name->flags & AST_FLAG_FORWARD) {
                if (is_module || owner->as.routine.body->kind != AST_FORWARD ||
                    (symbol->kind != SYMBOL_PROCEDURE && symbol->kind != SYMBOL_FUNCTION)) {
                    diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, name->span, REPORT_ROUTINE_DECLARATIONS,
                        "a forward import requires a routine in a forward routine declaration");
                    declaration_note(p, symbol);
                }
            }
            if (incomplete(symbol, name->span)) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, name->span, REPORT_TYPES,
                                "incomplete type '%s' must not appear in an import list",
                                symbol->name);
                declaration_note(p, symbol);
            }
            if (is_module && forward_routine(symbol->declaration) &&
                symbol->definition &&
                source_same_file(name->span, symbol->span) &&
                name->span.start.byte_offset < symbol->definition->span.end.byte_offset) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, name->span, REPORT_MODULE_IMPORTING,
                                "a module must not import incomplete routine '%s'", symbol->name);
                declaration_note(p, symbol);
            }
            if (name->flags & AST_FLAG_PERVASIVE)
                pervasive(p, name, symbol, symbol->declaration);
        }
    if (scope->owner && routine(scope->owner) &&
        owner == scope->owner->as.declaration.body &&
        (scope->owner->flags & AST_FLAG_INLINE)) {
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
            if (entry->symbol == scope->owner->symbol) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, entry->span, REPORT_ROUTINE_DECLARATIONS,
                                "inline routine '%s' must not import its own name",
                                entry->symbol->name);
                declaration_note(p, entry->symbol);
                break;
            }
    }
}

static void completion_dependencies(RulePass *p)
{
    for (Scope *scope = p->context->scopes; scope; scope = scope->next_allocated) {
        AstNode *decl = scope->owner;
        if (scope->kind != SCOPE_ROUTINE || !forward_routine(decl) ||
            !decl->symbol || !decl->symbol->definition) continue;
        AstNode *definition = decl->symbol->definition;
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
            if (entry->symbol->declaration &&
                source_same_file(entry->symbol->span, definition->span) &&
                entry->symbol->span.start.byte_offset >= definition->span.start.byte_offset) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                    definition->as.declaration.names->span, REPORT_ROUTINE_DECLARATIONS,
                    "definition of '%s' precedes the declaration of imported identifier '%s'",
                    decl->symbol->name, entry->symbol->name);
                declaration_note(p, entry->symbol);
            }
    }
}

static void push(RulePass *p, Task task)
{
    if (!task.node || p->failed) return;
    if (p->count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 64;
        Task *pending = capacity < p->capacity ||
            capacity > (size_t)-1 / sizeof(*pending) ? NULL :
            realloc(p->pending, capacity * sizeof(*pending));
        if (!pending) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, task.node->span,
                            "out of memory while checking definition rules");
            p->failed = true;
            return;
        }
        p->pending = pending;
        p->capacity = capacity;
    }
    p->pending[p->count++] = task;
}

bool semantic_check_definition_rules(SemanticContext *context, bool components)
{
    RulePass p = {.context = context};
    push(&p, (Task){context->program, false, false});
    while (p.count && !p.failed) {
        Task task = p.pending[--p.count];
        AstNode *n = task.node;
        push(&p, (Task){n->next, task.collection_object, task.declaration_name});
        if (n->kind == AST_IMPORT || n->kind == AST_INCLUDE || n->kind == AST_EXPORTS) continue;
        if (components && n->kind == AST_MODULE_TYPE)
            module_signature_exports(&p, n);
        if (!task.declaration_name &&
            n->kind == (components ? AST_SELECT : AST_NAME) &&
            !task.collection_object && incomplete(n->symbol, n->span)) {
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR,
                n->kind == AST_SELECT ? n->as.select.field_span : n->span, REPORT_TYPES,
                "incomplete type '%s' may only be used as the object type of a collection",
                n->symbol->name);
            declaration_note(&p, n->symbol);
        }
        if (!components) {
            /* Literal context restrictions are static, including skipped operands.
             * Cache only literals; ordinary expression folding remains lazy. */
            if (n->kind == AST_LITERAL && n->constant_state != 2 &&
                (n->as.literal.kind == TOKEN_STRING || n->as.literal.kind == TOKEN_CHARACTER)) {
                n->constant = constant_literal(n, &context->diagnostics);
                n->constant_state = 2;
            }
            unsigned flags = n->flags;
            if (n->symbol && n->symbol->declaration &&
                (n->kind == AST_TYPE_DECL || routine(n)))
                flags |= n->symbol->declaration->flags;
            if ((flags & AST_FLAG_PERVASIVE) &&
                (n->flags & AST_FLAG_DECLARATION || n->kind == AST_PARAMETER) &&
                (!n->symbol || n->symbol->declaration == n))
                pervasive(&p, n, n->symbol, n);
            if (routine(n) && (flags & AST_FLAG_INLINE) && forward_routine(n))
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_ROUTINE_DECLARATIONS,
                                "an inline routine must not have a forward body");
            if (n->kind == AST_MODULE_TYPE) {
                imports(&p, n, n->as.type_form.imports);
                module_value_exports(&p, n);
            }
            if (n->kind == AST_ROUTINE_BODY) imports(&p, n, n->as.routine.imports);
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(n, children);
        for (size_t i = count; i > 0;) {
            AstNode *child = children[--i];
            bool object = (n->kind == AST_COLLECTION_TYPE && child == n->as.type_form.element) ||
                (n->kind == AST_APPLY && child == n->as.apply.callee && task.collection_object);
            bool name = n->kind == AST_TYPE_DECL && child == n->as.declaration.names;
            push(&p, (Task){child, object, name});
        }
    }
    if (!components && !p.failed) completion_dependencies(&p);
    free(p.pending);
    return !p.failed && context->diagnostics.errors == 0;
}
