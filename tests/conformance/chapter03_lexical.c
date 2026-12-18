#include "lexer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t count, failures;

static void token(const char *source, TokenKind kind)
{
    TokenBuffer tokens;
    bool ok = lexer_scan("chapter03.euc", source, strlen(source), &tokens, NULL);
    ok = ok && tokens.count == 2 && tokens.tokens[0].kind == kind &&
        token_is(&tokens.tokens[0], source) && tokens.tokens[1].kind == TOKEN_EOF;
    if (!ok) { fprintf(stderr, "FAIL: token %s\n", source); failures++; }
    token_buffer_free(&tokens); count++;
}

static void equivalent(const char *plain, const char *commented)
{
    TokenBuffer a, b;
    bool ok = lexer_scan("plain.euc", plain, strlen(plain), &a, NULL);
    ok = lexer_scan("commented.euc", commented, strlen(commented), &b, NULL) && ok;
    ok = ok && a.count == b.count;
    for (size_t i = 0; ok && i < a.count; i++)
        ok = a.tokens[i].kind == b.tokens[i].kind && a.tokens[i].length == b.tokens[i].length &&
            !memcmp(a.tokens[i].text, b.tokens[i].text, a.tokens[i].length);
    if (!ok) { fprintf(stderr, "FAIL: comment boundary %s\n", commented); failures++; }
    token_buffer_free(&a); token_buffer_free(&b); count++;
}

static void invalid(const char *source)
{
    TokenBuffer tokens;
    bool accepted = lexer_scan("chapter03.euc", source, strlen(source), &tokens, NULL);
    if (accepted || !tokens.errors) { fprintf(stderr, "FAIL: invalid source %s\n", source); failures++; }
    token_buffer_free(&tokens); count++;
}

int main(void)
{
    /* Transcribed from printed page 9, not derived from the implementation. */
    static const char *const words[] = {
        "abstraction", "aligned", "and", "any", "array", "assert", "at", "begin",
        "bind", "bits", "bound", "case", "checkable", "checked", "code", "collection",
        "const", "converter", "counted", "decreasing", "default", "dependent", "div",
        "else", "elseif", "end", "exit", "exports", "finally", "for", "forward", "from",
        "function", "if", "imports", "in", "include", "initially", "inline", "invariant",
        "loop", "machine", "mod", "module", "not", "of", "or", "otherwise", "packed",
        "parameter", "pervasive", "post", "pre", "procedure", "readonly", "record",
        "return", "returns", "set", "then", "thus", "to", "type", "unknown", "var",
        "when", "with", "xor"
    };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) {
        token(words[i], TOKEN_KEYWORD);
        char upper[64], extended[64]; size_t n = strlen(words[i]);
        for (size_t j = 0; j <= n; j++) {
            char c = words[i][j]; upper[j] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
        }
        snprintf(extended, sizeof extended, "%s_value", words[i]);
        token(upper, TOKEN_IDENTIFIER); token(extended, TOKEN_IDENTIFIER);
    }
    token("all", TOKEN_KEYWORD); /* Confirmed terminal in the set productions. */
    for (char c = 'A'; c <= 'Z'; c++) { char text[] = {c, 0}; token(text, TOKEN_IDENTIFIER); }
    for (char c = 'a'; c <= 'z'; c++) { char text[] = {c, 0}; token(text, TOKEN_IDENTIFIER); }
    for (char c = '0'; c <= '9'; c++) { char text[] = {c, 0}; token(text, TOKEN_NUMBER); }
    static const char *const symbols[] = {
        "+", "-", "*", "=", "<", ">", "<=", ">=", "->", "(", ")", "..", ":=",
        ".", ",", ";", ":", "^", "=>", "#"
    };
    for (size_t i = 0; i < sizeof symbols / sizeof *symbols; i++) token(symbols[i], TOKEN_SYMBOL);
    token("alpha_Beta", TOKEN_IDENTIFIER);
    token("'\"'", TOKEN_STRING); token("$\"", TOKEN_CHARACTER);
    token("'a{b};c'", TOKEN_STRING); token("$}", TOKEN_CHARACTER);
    equivalent("name + 42", "{leading}name{one\n{two}+{}42{trailing}");
    equivalent("a b", "a{not an identifier join}b");
    equivalent(":= -> => <= >= ..", ":={a}->{b}=>{c}<={d}>={e}..");
    equivalent("'a{b};c' $}", "{x}'a{b};c'{y}$}{z}");
    equivalent("name", "{first { nested opening}name");
    invalid("\""); invalid("}"); invalid("{unterminated"); invalid("{one {two}three}");
    invalid("_leading"); invalid("@name");
    FILE *diagnostics = tmpfile();
    if (!diagnostics) return EXIT_FAILURE;
    TokenBuffer tokens;
    bool ok = !lexer_scan("project with spaces/quote é.euc", "\"", 1, &tokens, diagnostics);
    token_buffer_free(&tokens); rewind(diagnostics);
    char message[256]; size_t length = fread(message, 1, sizeof message - 1, diagnostics);
    message[length] = 0; fclose(diagnostics);
    ok = ok && !strcmp(message, "project with spaces/quote é.euc:1:1: error: unexpected source character\n");
    if (!ok) { fputs("FAIL: quote diagnostic location\n", stderr); failures++; }
    count++;
    printf("%zu chapter 3 lexical checks, %zu failures\n", count, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
