#include "ast.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test {
    const char *source;
    const char *expected;
} Test;

static const Test cases[] = {
    {"0", "(number \"0\")"},
    {"0CAD1#16", "(number \"0CAD1#16\")"},
    {"'hello'", "(string \"'hello'\")"},
    {"$é", "(character \"$é\")"},
    {"'$N'", "(string \"'$N'\")"},
    {"x", "(name \"x\")"},
    {"((x))", "(name \"x\" grouped=2)"},
    {"-x", "(negate (name \"x\"))"},
    {"not x", "(not (name \"x\"))"},
    {"a + b * c", "(add (name \"a\") (multiply (name \"b\") (name \"c\")))"},
    {"(a + b) * c", "(multiply (add grouped=1 (name \"a\") (name \"b\")) (name \"c\"))"},
    {"a - b - c", "(subtract (subtract (name \"a\") (name \"b\")) (name \"c\"))"},
    {"a div b", "(divide (name \"a\") (name \"b\"))"},
    {"a mod b", "(modulo (name \"a\") (name \"b\"))"},
    {"a xor b", "(xor (name \"a\") (name \"b\"))"},
    {"a = b", "(equal (name \"a\") (name \"b\"))"},
    {"a not = b", "(not-equal (name \"a\") (name \"b\"))"},
    {"a < b", "(less (name \"a\") (name \"b\"))"},
    {"a <= b", "(less-equal (name \"a\") (name \"b\"))"},
    {"a > b", "(greater (name \"a\") (name \"b\"))"},
    {"a >= b", "(greater-equal (name \"a\") (name \"b\"))"},
    {"not a = b", "(not (equal (name \"a\") (name \"b\")))"},
    {"a and b or c -> d", "(implies (or (and (name \"a\") (name \"b\")) "
        "(name \"c\")) (name \"d\"))"},
    {"x in T", "(in (name \"x\") (name \"T\"))"},
    {"x not in 1 .. 4", "(not-in (name \"x\") (range (number \"1\") "
        "(number \"4\")))"},
    {"x in (red, green)", "(in (name \"x\") (enumeration "
        "(name \"red\") (name \"green\")))"},
    {"x in (only)", "(in (name \"x\") (enumeration (name \"only\")))"},
    {"x in Range(any)", "(in (name \"x\") (apply (name \"Range\") "
        "(actual \"any\")))"},
    {"F(x, y)", "(apply (name \"F\") (name \"x\") (name \"y\"))"},
    {"a(i).field", "(select (apply (name \"a\") (name \"i\")) \"field\")"},
    {"p^", "(dereference (name \"p\"))"},
    {"p^.field", "(select (dereference (name \"p\")) \"field\")"},
    {"f(x)(y)", "(apply (apply (name \"f\") (name \"x\")) (name \"y\"))"},
    {"M.f(a, g(b))", "(apply (select (name \"M\") \"f\") (name \"a\") "
        "(apply (name \"g\") (name \"b\")))"},
    {"S()", "(apply (name \"S\"))"},
    {"S(all)", "(apply (name \"S\") (all))"},
    {"S(-4 .. -1, 2)", "(apply (name \"S\") (range (negate (number \"4\")) "
        "(negate (number \"1\"))) (number \"2\"))"},
    {"S(T(any, unknown, parameter))", "(apply (name \"S\") "
        "(apply (name \"T\") (actual \"any\") (actual \"unknown\") "
        "(actual \"parameter\")))"},
    {"S((a, b), 1 .. 2)", "(apply (name \"S\") (enumeration (name \"a\") "
        "(name \"b\")) (range (number \"1\") (number \"2\")))"},
    {"(x)", "(name \"x\" grouped=1)"},
    {"", NULL}, {"a +", NULL}, {"f(", NULL}, {"a b", NULL},
    {"type T = I", NULL}, {"T(any)", NULL}, {"S(all).field", NULL},
    {"a -> b -> c", NULL}, {"f(a,", NULL}, {"f(a).", NULL},
    {"1 + f(a", NULL}, {"S(R(any), )", NULL}
};

static bool check(const Test *test)
{
    TokenBuffer tokens;
    AstContext context;
    ast_context_init(&context, NULL);
    bool lexical = lexer_scan("expression.euc", test->source,
                              strlen(test->source), &tokens, NULL);
    AstNode *root = lexical ? ast_parse_expression(&context, &tokens) : NULL;
    bool ok = (root != NULL) == (test->expected != NULL);
    if (root && test->expected) {
        FILE *stream = tmpfile();
        ok = stream && ast_dump(stream, root) && ok;
        if (stream) {
            rewind(stream);
            char output[4096];
            size_t length = fread(output, 1, sizeof(output), stream);
            size_t expected = strlen(test->expected);
            ok = ok && !ferror(stream) && length == expected + 1 &&
                output[length - 1] == '\n' &&
                memcmp(output, test->expected, expected) == 0;
            if (!ok) {
                fputs("AST dump: ", stderr);
                fwrite(output, 1, length, stderr);
            }
            fclose(stream);
        }
    }
    if (!ok) fprintf(stderr, "FAIL: expression AST for %s\n", test->source);
    token_buffer_free(&tokens);
    ast_context_destroy(&context);
    return ok;
}

static bool ownership_test(void)
{
    const char *source = "\n  F('text', variable).field";
    char *copy = malloc(strlen(source) + 1);
    if (!copy) return false;
    strcpy(copy, source);
    TokenBuffer tokens;
    AstContext context;
    ast_context_init(&context, NULL);
    bool ok = lexer_scan("ownership.euc", copy, strlen(copy), &tokens, NULL);
    AstNode *root = ok ? ast_parse_expression(&context, &tokens) : NULL;
    size_t length = strlen(copy);
    memset(copy, 'x', length);
    token_buffer_free(&tokens);
    free(copy);
    ok = root && root->kind == AST_SELECT &&
        strcmp(root->as.select.field, "field") == 0 &&
        root->span.start.byte_offset == 3 && root->span.start.line == 2 &&
        root->span.start.column == 3 && root->span.end.byte_offset == length;
    if (ok) {
        AstNode *apply = root->as.select.base;
        AstNode *first = apply->as.apply.arguments;
        ok = apply->kind == AST_APPLY && apply->as.apply.callee->kind == AST_NAME &&
            strcmp(apply->as.apply.callee->as.text.data, "F") == 0 &&
            first && first->kind == AST_LITERAL && first->next &&
            strcmp(first->as.literal.text, "'text'") == 0 &&
            first->next->kind == AST_NAME &&
            strcmp(first->next->as.text.data, "variable") == 0;
    }
    ast_context_destroy(&context);
    if (context.nodes) ok = false;
    ast_context_destroy(&context);
    if (!ok) fputs("FAIL: AST ownership or source spans\n", stderr);
    return ok;
}

static bool long_chain_test(void)
{
    size_t terms = 5000;
    char *source = malloc(terms * 2);
    if (!source) return false;
    for (size_t i = 0; i < terms; i++) {
        source[i * 2] = 'a';
        source[i * 2 + 1] = i + 1 == terms ? '\0' : '+';
    }
    TokenBuffer tokens;
    AstContext context;
    ast_context_init(&context, NULL);
    bool ok = lexer_scan("chain.euc", source, terms * 2 - 1, &tokens, NULL);
    AstNode *root = ok ? ast_parse_expression(&context, &tokens) : NULL;
    ok = root != NULL;
    size_t count = 0;
    const AstNode *cursor = root;
    while (cursor && cursor->kind == AST_BINARY) {
        ok = ok && cursor->as.binary.op == AST_ADD &&
            cursor->as.binary.right->kind == AST_NAME;
        count++;
        cursor = cursor->as.binary.left;
    }
    ok = ok && count == terms - 1 && cursor && cursor->kind == AST_NAME;
    FILE *stream = tmpfile();
    ok = stream && root && ast_dump(stream, root) && ok;
    if (stream) fclose(stream);
    token_buffer_free(&tokens);
    free(source);
    ast_context_destroy(&context);
    if (!ok) fputs("FAIL: long left-associated AST chain\n", stderr);
    return ok;
}

int main(void)
{
    size_t failures = !ownership_test() + !long_chain_test();
    size_t count = sizeof(cases) / sizeof(*cases);
    for (size_t i = 0; i < count; i++) failures += !check(&cases[i]);
    printf("%zu expression AST tests, %zu failures\n", count + 2, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
