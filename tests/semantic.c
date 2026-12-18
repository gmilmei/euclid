#include "semantic.h"
#include <stdlib.h>
#include <string.h>

static size_t checks;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return false; \
    } \
} while (0)

static Token name_token(const char *name, size_t length, size_t line)
{
    SourceSpan span = {"symbols.euc", {0, line, 1}, {length, line, length + 1}};
    return (Token){TOKEN_IDENTIFIER, name, length, span};
}

static bool scope_tests(void)
{
    SemanticContext context;
    CHECK(semantic_init(&context, NULL));
    Scope *global = context.current;
    CHECK(global && global->kind == SCOPE_GLOBAL && !global->parent);
    CHECK(!semantic_pop_scope(&context));
    Token name = name_token("value", 5, 1);
    Symbol *outer = semantic_declare(&context, &name, SYMBOL_CONSTANT);
    CHECK(outer && outer->scope == global);

    const ScopeKind kinds[] = {
        SCOPE_MODULE, SCOPE_ROUTINE, SCOPE_BLOCK, SCOPE_RECORD,
        SCOPE_VARIANT, SCOPE_PROTOTYPE
    };
    Scope *parent = global;
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
        Scope *scope = semantic_push_scope(&context, kinds[i], name.span);
        CHECK(scope && scope->kind == kinds[i] && scope->parent == parent);
        CHECK(scope->span.start.line == 1);
        CHECK(!scope_find_local(scope, "value", 5));
        CHECK(scope_find_enclosing(scope, "value", 5) == outer);
        parent = scope;
    }
    Symbol *inner = semantic_declare(&context, &name, SYMBOL_VARIABLE);
    CHECK(inner && inner != outer && inner->scope == parent);
    CHECK(scope_find_enclosing(parent, "value", 5) == inner);
    CHECK(scope_find_local(global, "value", 5) == outer);

    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++)
        CHECK(semantic_pop_scope(&context));
    CHECK(context.current == global);
    CHECK(scope_find_enclosing(context.current, "value", 5) == outer);
    CHECK(scope_find_local(parent, "value", 5) == inner);
    CHECK(!scope_find_enclosing(global, "missing", 7));
    CHECK(!scope_find_local(NULL, "value", 5));
    CHECK(!scope_find_enclosing(NULL, "value", 5));
    CHECK(context.diagnostics.errors == 0);
    semantic_destroy(&context);
    CHECK(!context.current && !context.scopes);
    semantic_destroy(&context);
    return true;
}

static bool name_tests(void)
{
    SemanticContext context;
    CHECK(semantic_init(&context, NULL));
    /* Names are slices, not necessarily terminated strings. */
    char source[] = "item extra";
    Token name = name_token(source, 4, 1);
    Symbol *symbol = semantic_declare(&context, &name, SYMBOL_VARIABLE);
    CHECK(symbol && strcmp(symbol->name, "item") == 0);
    memset(source, 'x', sizeof(source) - 1);
    CHECK(scope_find_local(context.current, "item", 4) == symbol);
    CHECK(!scope_find_local(context.current, "items", 5));
    CHECK(!scope_find_local(context.current, "ite", 3));
    CHECK(!scope_find_local(context.current, "Item", 4));
    name = name_token("Item", 4, 2);
    CHECK(semantic_declare(&context, &name, SYMBOL_TYPE));
    CHECK(context.diagnostics.errors == 0);
    semantic_destroy(&context);
    return true;
}

static bool declaration_tests(void)
{
    FILE *stream = tmpfile();
    CHECK(stream);
    SemanticContext context;
    CHECK(semantic_init(&context, stream));
    Token name = name_token("x", 1, 3);
    Symbol *symbol = semantic_declare(&context, &name, SYMBOL_PARAMETER);
    CHECK(symbol && symbol->kind == SYMBOL_PARAMETER);
    name.span.start.line = 8;
    CHECK(!semantic_declare(&context, &name, SYMBOL_VARIABLE));
    CHECK(context.diagnostics.errors == 1);
    CHECK(scope_find_local(context.current, "x", 1) == symbol);
    CHECK(symbol->kind == SYMBOL_PARAMETER && symbol->span.start.line == 3);
    rewind(stream);
    char line[256];
    CHECK(fgets(line, sizeof(line), stream));
    CHECK(strcmp(line, "symbols.euc:8:1: error: duplicate declaration of 'x' [Report 7.3.1]\n") == 0);
    CHECK(fgets(line, sizeof(line), stream));
    CHECK(strcmp(line, "symbols.euc:3:1: note: previous declaration of 'x' is here\n") == 0);
    CHECK(!fgets(line, sizeof(line), stream));

    name.kind = TOKEN_KEYWORD;
    CHECK(!semantic_declare(&context, &name, SYMBOL_TYPE));
    CHECK(context.diagnostics.errors == 2);
    name.kind = TOKEN_IDENTIFIER;
    name.length = 0;
    CHECK(!semantic_declare(&context, &name, SYMBOL_TYPE));
    CHECK(context.diagnostics.errors == 3);
    semantic_destroy(&context);
    fclose(stream);
    return true;
}

static bool lifetime_tests(void)
{
    SemanticContext context;
    CHECK(semantic_init(&context, NULL));
    Token name = name_token("first", 5, 1);
    Symbol *first = semantic_declare(&context, &name, SYMBOL_TYPE);
    CHECK(first);
    for (size_t i = 0; i < 1000; i++) {
        char text[32];
        int length = snprintf(text, sizeof(text), "item%zu", i);
        name = name_token(text, (size_t)length, i + 2);
        CHECK(semantic_declare(&context, &name, SYMBOL_CONSTANT));
    }
    CHECK(scope_find_local(context.current, "first", 5) == first);
    CHECK(scope_find_local(context.current, "item999", 7));
    Scope *root = context.current;
    for (size_t i = 0; i < 1000; i++)
        CHECK(semantic_push_scope(&context, SCOPE_BLOCK, name.span));
    CHECK(scope_find_enclosing(context.current, "first", 5) == first);
    for (size_t i = 0; i < 1000; i++) CHECK(semantic_pop_scope(&context));
    CHECK(context.current == root && !semantic_pop_scope(&context));
    CHECK(context.diagnostics.errors == 0);
    semantic_destroy(&context);
    return true;
}

static bool diagnostic_tests(void)
{
    Diagnostics diagnostics;
    diagnostics_init(&diagnostics, NULL);
    SourceSpan span = {0};
    diagnostic_emit(&diagnostics, DIAGNOSTIC_WARNING, span, "warning %d", 1);
    diagnostic_emit(&diagnostics, DIAGNOSTIC_NOTE, span, "a note");
    diagnostic_emit(&diagnostics, DIAGNOSTIC_ERROR, span, "an error");
    CHECK(diagnostics.errors == 1 && diagnostics.warnings == 1);
    diagnostic_emit_report(&diagnostics, DIAGNOSTIC_ERROR, span,
                           REPORT_DECLARING_IDENTIFIERS, "duplicate %s", "name");
    CHECK(diagnostics.errors == 2 && diagnostics.warnings == 1);
    FILE *stream = tmpfile();
    CHECK(stream);
    diagnostics_init(&diagnostics, stream);
    diagnostic_emit(&diagnostics, DIAGNOSTIC_NOTE, span, "value %d", 42);
    diagnostic_emit_report(&diagnostics, DIAGNOSTIC_ERROR, span,
                           REPORT_PROTOTYPES, "prototype %s needs %d arguments", "Box", 1);
    rewind(stream);
    char line[128];
    CHECK(fgets(line, sizeof(line), stream));
    CHECK(strcmp(line, "<input>:0:0: note: value 42\n") == 0);
    CHECK(fgets(line, sizeof(line), stream));
    CHECK(strcmp(line, "<input>:0:0: error: prototype Box needs 1 arguments [Report 6.3]\n") == 0);
    CHECK(diagnostics.errors == 1 && !diagnostics.warnings);
    fclose(stream);
    return true;
}

int main(void)
{
    bool ok = scope_tests();
    ok = name_tests() && ok;
    ok = declaration_tests() && ok;
    ok = lifetime_tests() && ok;
    ok = diagnostic_tests() && ok;
    printf("%zu scope, symbol and diagnostic checks: %s\n", checks,
           ok ? "passed" : "failed");
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
