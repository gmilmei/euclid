#include "semantic.h"
#include <stdlib.h>
#include <string.h>

bool semantic_resource_error(SemanticContext *context, AstNode *site, size_t limit, const char *operation)
{
    if (!context->diagnostics.errors)
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->span,
            "compiler resource limit: %s exceeds %zu traversal steps", operation, limit);
    return false;
}

Scope *semantic_push_scope(SemanticContext *context, ScopeKind kind,
                           SourceSpan span)
{
    Scope *scope = malloc(sizeof(*scope));
    if (!scope) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while creating scope");
        return NULL;
    }
    *scope = (Scope){.kind = kind, .span = span, .parent = context->current,
                     .next_allocated = context->scopes};
    context->scopes = scope;
    context->current = scope;
    return scope;
}

bool semantic_init(SemanticContext *context, FILE *diagnostics)
{
    *context = (SemanticContext){0};
    diagnostics_init(&context->diagnostics, diagnostics);
    ast_context_init(&context->ast, diagnostics);
    SourceSpan span = {0};
    return semantic_push_scope(context, SCOPE_GLOBAL, span) != NULL;
}

void semantic_destroy(SemanticContext *context)
{
    TypeExpansion **expansions[] = {&context->record_expansions, &context->module_expansions};
    for (size_t i = 0; i < sizeof expansions / sizeof expansions[0]; i++)
        while (*expansions[i]) {
            TypeExpansion *entry = *expansions[i];
            *expansions[i] = entry->next;
            free(entry);
        }
    NameDependency *dependency = context->dependencies;
    while (dependency) {
        NameDependency *next = dependency->next_allocated;
        free(dependency);
        dependency = next;
    }
    MemberPolicy *policy = context->member_policies;
    while (policy) {
        MemberPolicy *next = policy->next_allocated;
        free(policy);
        policy = next;
    }
    Scope *scope = context->scopes;
    while (scope) {
        ScopeImport *import = scope->imports;
        while (import) {
            ScopeImport *next = import->next;
            free(import);
            import = next;
        }
        Symbol *symbol = scope->symbols;
        while (symbol) {
            Symbol *next = symbol->next;
            free(symbol->name);
            free(symbol);
            symbol = next;
        }
        Scope *next = scope->next_allocated;
        free(scope);
        scope = next;
    }
    ast_context_destroy(&context->ast);
    *context = (SemanticContext){0};
}

bool semantic_pop_scope(SemanticContext *context)
{
    if (!context->current || !context->current->parent) return false;
    context->current = context->current->parent;
    return true;
}

const Symbol *scope_find_local(const Scope *scope, const char *name,
                               size_t length)
{
    if (!scope) return NULL;
    for (const Symbol *symbol = scope->symbols; symbol; symbol = symbol->next)
        if (symbol->length == length &&
            memcmp(symbol->name, name, length) == 0) return symbol;
    return NULL;
}

const Symbol *scope_find_enclosing(const Scope *scope, const char *name,
                                   size_t length)
{
    for (; scope; scope = scope->parent) {
        const Symbol *symbol = scope_find_local(scope, name, length);
        if (symbol) return symbol;
    }
    return NULL;
}

bool semantic_symbol_is_variable(const Symbol *symbol)
{
    if (!symbol) return false;
    const AstNode *decl = symbol->declaration;
    if (decl && decl->kind == AST_DISCRIMINANT && (decl->flags & AST_FLAG_CONST))
        return false;
    if (symbol->kind == SYMBOL_VARIABLE || symbol->kind == SYMBOL_FIELD ||
        symbol->kind == SYMBOL_RESULT) return true;
    return symbol->kind == SYMBOL_PARAMETER && decl && decl->kind == AST_PARAMETER &&
        (decl->flags & (AST_FLAG_VAR | AST_FLAG_READONLY));
}

DiagnosticReportSection semantic_call_report_section(const Symbol *symbol)
{
    if (!symbol || symbol->standard != STANDARD_NONE) return REPORT_NONE;
    if (symbol->kind == SYMBOL_FUNCTION) return REPORT_FUNCTION_DESIGNATORS;
    if (symbol->kind == SYMBOL_PROCEDURE) return REPORT_PROCEDURE_STATEMENTS;
    return REPORT_NONE;
}

DiagnosticReportSection semantic_prototype_report_section(const Symbol *symbol)
{
    if (symbol && symbol->kind == SYMBOL_TYPE && symbol->standard == STANDARD_STRING)
        return REPORT_ARRAY_TYPES;
    return symbol && symbol->kind == SYMBOL_TYPE && symbol->standard == STANDARD_NONE ?
        REPORT_PROTOTYPES : REPORT_NONE;
}

DiagnosticReportSection semantic_converter_report_section(SemanticContext *context, AstNode *converter)
{
    ExpressionType source = semantic_expression_type(context, converter->as.converter.source_type);
    ExpressionType target = semantic_expression_type(context, converter->as.converter.target_type);
    return source.kind == TYPE_REAL || target.kind == TYPE_REAL ? REPORT_NONE : REPORT_EXPLICIT_CONVERSIONS;
}

DiagnosticReportSection semantic_constant_report_section(SemanticContext *context,
    AstNode *expression, ConstantValue value, DiagnosticReportSection section)
{
    if (value.kind == CONSTANT_REAL || value.kind == CONSTANT_ERROR) return REPORT_NONE;
    TypeKind kind = semantic_expression_type(context, expression).kind;
    return kind == TYPE_REAL || kind == TYPE_ERROR || kind == TYPE_UNKNOWN ? REPORT_NONE : section;
}

Symbol *semantic_declare(SemanticContext *context, const Token *name,
                         SymbolKind kind)
{
    if (!context->current || name->kind != TOKEN_IDENTIFIER || !name->length) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                        "declaration requires an identifier and an active scope");
        return NULL;
    }
    const Symbol *previous = scope_find_local(context->current, name->text,
                                              name->length);
    if (previous) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                        REPORT_DECLARING_IDENTIFIERS,
                        "duplicate declaration of '%s'", previous->name);
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, previous->span,
                        "previous declaration of '%s' is here", previous->name);
        return NULL;
    }

    Symbol *symbol = malloc(sizeof(*symbol));
    char *copy = name->length == (size_t)-1 ? NULL : malloc(name->length + 1);
    if (!symbol || !copy) {
        free(symbol);
        free(copy);
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                        "out of memory while declaring identifier");
        return NULL;
    }
    memcpy(copy, name->text, name->length);
    copy[name->length] = '\0';
    *symbol = (Symbol){.name = copy, .length = name->length, .kind = kind,
                       .span = name->span, .scope = context->current,
                       .next = context->current->symbols};
    context->current->symbols = symbol;
    return symbol;
}

bool semantic_checking_enabled(Scope *scope)
{
    for (; scope; scope = scope->parent) {
        AstNode *owner = scope->owner;
        /* A routine or block shares its semantic scope with the executable
         * scope that actually carries the checked clause. */
        while (owner) {
            if (owner->flags & AST_FLAG_UNCHECKED) return false;
            if (owner->flags & AST_FLAG_CHECKED) return true;
            if (owner->kind == AST_PROCEDURE_DECL || owner->kind == AST_FUNCTION_DECL) {
                /* Forward headers share their scope with the completed body. */
                AstNode *definition = owner->symbol && owner->symbol->definition ?
                    owner->symbol->definition : owner;
                owner = definition->as.declaration.body;
            } else if (owner->kind == AST_ROUTINE_BODY) owner = owner->as.routine.body;
            else if (owner->kind == AST_BLOCK) owner = owner->as.single.value;
            else break;
        }
    }
    return true; /* The implementation starts with runtime checking enabled. */
}
