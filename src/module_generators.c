#include "semantic.h"
#include "ast_nodes.h"
#include "type_access.h"
#include <stdlib.h>
#include <string.h>

/* Manual 9.2.3.2 defines a module generator by an ordinary local instance,
 * loop and constant copy. Expand it while name resolution is still open so
 * exports, imports and routine contracts use the usual semantic passes. */
typedef struct GeneratorExpansion {
    SemanticContext *context;
    Scope *scope;
    SourceSpan span;
    bool failed;
} GeneratorExpansion;

static AstNode *node(GeneratorExpansion *e, AstKind kind)
{
    AstNode *n = e->failed ? NULL : calloc(1, sizeof(*n));
    if (!n) { e->failed = true; return NULL; }
    *n = (AstNode){.kind = kind, .scope = e->scope, .span = e->span,
        .next_allocated = e->context->ast.nodes};
    e->context->ast.nodes = n;
    return n;
}

static char *copy_text(GeneratorExpansion *e, const char *text)
{
    size_t length = strlen(text) + 1;
    char *copy = e->failed ? NULL : malloc(length);
    if (!copy) { e->failed = true; return NULL; }
    memcpy(copy, text, length);
    return copy;
}

static AstNode *name(GeneratorExpansion *e, Symbol *symbol)
{
    AstNode *n = node(e, AST_NAME);
    if (n) {
        n->symbol = symbol;
        n->as.text.data = copy_text(e, symbol->name);
        n->as.text.length = symbol->length;
    }
    return n;
}

static AstNode *selection(GeneratorExpansion *e, Symbol *instance, const char *field)
{
    AstNode *n = node(e, AST_SELECT);
    if (n) {
        n->as.select.base = name(e, instance);
        n->as.select.field = copy_text(e, field);
        n->as.select.length = strlen(field);
        n->as.select.field_span = e->span;
    }
    return n;
}

static bool component(SemanticContext *c, AstNode *site, AstNode *module,
                      const char *name, bool procedure)
{
    const Symbol *s = scope_find_local(module->scope, name, strlen(name));
    if (s && (procedure ? s->kind == SYMBOL_PROCEDURE : semantic_symbol_is_variable(s))) return true;
    diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, site->span, REPORT_FOR_STATEMENTS,
        "module generator requires a %s component '%s'", procedure ? "procedure" : "variable", name);
    diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, s ? s->span : module->span,
        s ? "component is declared here" : "module type is declared here");
    return false;
}

static bool expand(SemanticContext *c, AstNode *statement, AstNode *module)
{
    AstNode *generator = statement->as.for_stmt.generator;
    if (statement->flags & AST_FLAG_DECREASING) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, generator->span, REPORT_FOR_STATEMENTS,
            "decreasing requires an index type generator");
        return false;
    }
    if (!component(c, generator, module, "value", false) ||
        !component(c, generator, module, "stop", false) ||
        !component(c, generator, module, "Next", true)) return false;
    const Symbol *value_component = scope_find_local(module->scope, "value", 5);
    AstNode *value_type = semantic_declaration_type_syntax(value_component->declaration);
    if (semantic_type_has_collection_state(c, value_type)) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, generator->span, REPORT_FOR_STATEMENTS,
            "module generator component 'value' must have an assignable type");
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, value_component->span,
            "component 'value' is declared here");
        return false;
    }
    const Symbol *stop_component = scope_find_local(module->scope, "stop", 4);
    AstNode *stop_type = semantic_declaration_type_syntax(stop_component->declaration);
    ExpressionType stop_value_type = semantic_expression_type(c, stop_type);
    if (stop_value_type.kind != TYPE_UNKNOWN && stop_value_type.kind != TYPE_ERROR &&
        stop_value_type.kind != TYPE_BOOLEAN) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, generator->span, REPORT_FOR_STATEMENTS,
            "module generator component 'stop' requires Boolean");
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, stop_component->span,
            "component 'stop' is declared here");
        return false;
    }
    const Symbol *next_component = scope_find_local(module->scope, "Next", 4);
    AstNode *parameters = next_component->declaration->as.declaration.parameters;
    if (parameters && parameters->as.list.items) {
        diagnostic_emit_report(&c->diagnostics, DIAGNOSTIC_ERROR, generator->span, REPORT_FOR_STATEMENTS,
            "module generator procedure 'Next' must have no parameters");
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_NOTE, next_component->span,
            "procedure 'Next' is declared here");
        return false;
    }

    Scope *iteration_scope = statement->scope, *saved = c->current;
    c->current = iteration_scope->parent;
    Scope *outer = semantic_push_scope(c, SCOPE_BLOCK, statement->span);
    if (!outer) { c->current = saved; return false; }
    /* The spelling cannot occur in Euclid source; each instance has its own
     * lexical scope and the ordinary symbol allocator owns the name. */
    Token token = {.kind = TOKEN_IDENTIFIER, .text = "$generator", .length = 10, .span = generator->span};
    Symbol *instance = semantic_declare(c, &token, SYMBOL_VARIABLE);
    c->current = saved;
    if (!instance) return false;
    GeneratorExpansion e = {.context = c, .scope = outer, .span = generator->span};
    AstNode *declaration = node(&e, AST_VAR_DECL);
    AstNode *instance_name = name(&e, instance);
    AstNode *loop = node(&e, AST_LOOP);
    AstNode *loop_body = node(&e, AST_SCOPE);
    AstNode *stop = node(&e, AST_EXIT);
    AstNode *stop_value = selection(&e, instance, "stop");
    AstNode *iteration = node(&e, AST_SCOPE);
    e.scope = iteration_scope;
    AstNode *constant = node(&e, AST_CONST_DECL);
    AstNode *value = selection(&e, instance, "value");
    e.scope = outer;
    AstNode *next = node(&e, AST_CALL_STATEMENT);
    AstNode *next_value = selection(&e, instance, "Next");
    if (e.failed) {
        diagnostic_emit(&c->diagnostics, DIAGNOSTIC_ERROR, generator->span,
            "out of memory while expanding a module generator");
        return false;
    }
    declaration->as.declaration.names = instance_name;
    declaration->as.declaration.type = generator;
    instance->declaration = instance->definition = declaration;
    loop->as.single.value = loop_body;
    loop_body->as.scope.statements = stop;
    stop->as.transfer.guard = stop_value;
    stop->next = iteration;
    iteration->scope = iteration_scope;
    iteration->as.scope.declarations = constant;
    iteration->as.scope.statements = statement->as.for_stmt.body;
    iteration->next = next;
    next->as.single.value = next_value;
    constant->as.declaration.names = statement->as.for_stmt.name;
    constant->as.declaration.value = value;
    Symbol *controlled = constant->as.declaration.names->symbol;
    controlled->kind = SYMBOL_CONSTANT;
    controlled->declaration = controlled->definition = constant;
    iteration_scope->parent = outer;
    iteration_scope->owner = iteration;
    outer->owner = statement;
    statement->kind = AST_SCOPE;
    statement->scope = outer;
    statement->as.scope.declarations = declaration;
    statement->as.scope.statements = loop;
    return true;
}

bool semantic_expand_module_generators(SemanticContext *context, size_t *changes)
{
    AstNodes nodes = {0};
    if (!ast_nodes_push(&nodes, context->program)) goto memory;
    for (size_t i = 0; i < nodes.count; i++) {
        AstNode *n = nodes.items[i];
        if (!ast_nodes_push(&nodes, n->next) || !ast_nodes_push_compilation_children(&nodes, n)) goto memory;
    }
    /* The loaded source tree can belong to ProgramContext. Semantic copies
     * and prototype expansions are owned separately by this context. */
    for (AstNode *n = context->ast.nodes; n; n = n->next_allocated)
        if (!(n->flags & AST_FLAG_ANNOTATION) && !ast_nodes_push(&nodes, n)) goto memory;
    bool changed = false;
    for (size_t i = 0; i < nodes.count; i++) {
        AstNode *n = nodes.items[i];
        if (n->kind != AST_FOR) continue;
        SemanticTypeView view = semantic_type_view(context, n->as.for_stmt.generator);
        if (!view.denotes_type || !view.shape || view.shape->kind != AST_MODULE_TYPE) continue;
        if (!expand(context, n, view.shape)) { ast_nodes_dispose(&nodes); return false; }
        changed = true;
        (*changes)++;
    }
    if (changed) {
        /* Earlier member inference may have seen the controlled name before
         * its generator's module shape became available. */
        for (size_t i = 0; i < nodes.count; i++) nodes.items[i]->expression_type_state = 0;
    }
    ast_nodes_dispose(&nodes);
    return true;
memory:
    ast_nodes_dispose(&nodes);
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, context->program->span,
        "out of memory while finding module generators");
    return false;
}
