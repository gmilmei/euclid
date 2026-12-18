#include "lexer.h"
#include "diagnostics.h"
#include <stdlib.h>
#include <string.h>

typedef struct Scanner {
    const char *file;
    const unsigned char *source;
    size_t length;
    SourcePosition pos;
    TokenBuffer *buffer;
    FILE *diagnostics;
} Scanner;

static bool letter(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
static bool digit(unsigned char c) { return c >= '0' && c <= '9'; }
static bool hex_digit(unsigned char c)
{
    return digit(c) || (c >= 'A' && c <= 'F');
}
static unsigned char peek(const Scanner *s, size_t ahead)
{
    return ahead < s->length - s->pos.byte_offset ?
        s->source[s->pos.byte_offset + ahead] : 0;
}
static void advance(Scanner *s)
{
    unsigned char c = s->source[s->pos.byte_offset++];
    if (c == '\n') { s->pos.line++; s->pos.column = 1; }
    else s->pos.column++;
}
static void error_report(Scanner *s, SourcePosition pos,
    DiagnosticReportSection section, const char *message)
{
    s->buffer->errors++;
    Diagnostics diagnostics;
    diagnostics_init(&diagnostics, s->diagnostics);
    diagnostic_emit_report(&diagnostics, DIAGNOSTIC_ERROR,
        (SourceSpan){s->file, pos, pos}, section, "%s", message);
}
static void error(Scanner *s, SourcePosition pos, const char *message)
{
    error_report(s, pos, REPORT_NONE, message);
}
static bool emit(Scanner *s, TokenKind kind, SourcePosition start)
{
    TokenBuffer *b = s->buffer;
    if (b->count == b->capacity) {
        size_t capacity = b->capacity ? b->capacity * 2 : 128;
        if (capacity < b->capacity || capacity > (size_t)-1 / sizeof(Token)) {
            error(s, start, "token buffer is too large");
            return false;
        }
        Token *tokens = realloc(b->tokens, capacity * sizeof(*tokens));
        if (!tokens) { error(s, start, "out of memory"); return false; }
        b->tokens = tokens;
        b->capacity = capacity;
    }
    b->tokens[b->count++] = (Token){
        kind, (const char *)s->source + start.byte_offset,
        s->pos.byte_offset - start.byte_offset, {s->file, start, s->pos}
    };
    return true;
}
static bool keyword(const Token *t)
{
    static const char *const words[] = {
        "abstraction", "aligned", "all", "and", "any", "array", "assert", "at",
        "begin", "bind", "bits", "bound", "case", "checkable", "checked",
        "code", "collection", "const", "converter", "counted", "decreasing",
        "default", "dependent", "div", "else", "elseif", "end", "exit",
        "exports", "finally", "for", "forward", "from", "function", "if",
        "imports", "in", "include", "initially", "inline", "invariant",
        "loop", "machine", "mod", "module", "not", "of", "or", "otherwise",
        "packed", "parameter", "pervasive", "post", "pre", "procedure",
        "readonly", "record", "return", "returns", "set", "then", "thus",
        "to", "type", "unknown", "var", "when", "with", "xor"
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (token_is(t, words[i])) return true;
    return false;
}
/* Validate one Unicode scalar; source columns count bytes. */
static bool character(Scanner *s)
{
    if (s->pos.byte_offset == s->length) return false;
    unsigned char c = peek(s, 0);
    size_t n;
    unsigned value;
    if (c < 0x80) {
        advance(s);
        return true;
    }
    if (c >= 0xc2 && c <= 0xdf) { n = 2; value = c & 31; }
    else if (c >= 0xe0 && c <= 0xef) { n = 3; value = c & 15; }
    else if (c >= 0xf0 && c <= 0xf4) { n = 4; value = c & 7; }
    else return false;
    for (size_t i = 1; i < n; i++) {
        c = peek(s, i);
        if ((c & 0xc0) != 0x80) return false;
        value = (value << 6) | (c & 63);
    }
    if ((n == 3 && value < 0x800) || (n == 4 && value < 0x10000) ||
        (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
        return false;
    for (size_t i = 0; i < n; i++) advance(s);
    return true;
}
static bool extended_character(Scanner *s)
{
    if (peek(s, 0) != '$') return character(s);
    advance(s);
    unsigned char c = peek(s, 0);
    if (digit(c)) {
        for (int i = 0; i < 3; i++) {
            if (!digit(peek(s, 0))) return false;
            advance(s);
        }
        return true;
    }
    if (c && strchr("STN$'", c)) { advance(s); return true; }
    return false;
}
/* Literal controls have source spellings; CRLF is one source line ending. */
static bool literal_control(Scanner *s, bool string)
{
    unsigned char c = peek(s, 0);
    if (c != '\t' && c != '\n' && !(c == '\r' && peek(s, 1) == '\n')) return false;
    error_report(s, s->pos, REPORT_LITERAL_SYNTAX, c == '\t' ?
        (string ? "tab in string literal requires $T" : "tab in character literal requires $$T") :
        (string ? "newline in string literal requires $N" : "newline in character literal requires $$N"));
    advance(s);
    if (c == '\r' && peek(s, 0) == '\n') advance(s);
    return true;
}
static void number(Scanner *s, SourcePosition start)
{
    bool octal = true, decimal = true;
    while (hex_digit(peek(s, 0))) {
        unsigned char c = peek(s, 0);
        if (c > '7') octal = false;
        if (!digit(c)) decimal = false;
        advance(s);
    }
    if (peek(s, 0) == '#') {
        advance(s);
        if (peek(s, 0) == '8') {
            advance(s);
            if (!octal) error_report(s, start, REPORT_LITERAL_SYNTAX, "invalid octal number");
        } else if (peek(s, 0) == '1' && peek(s, 1) == '6') {
            advance(s); advance(s);
        } else error_report(s, start, REPORT_LITERAL_SYNTAX, "expected base suffix #8 or #16");
    } else if (!decimal) error_report(s, start, REPORT_LITERAL_SYNTAX, "hexadecimal number requires #16");
    if (letter(peek(s, 0)) || digit(peek(s, 0)) || peek(s, 0) == '_') {
        error_report(s, start, REPORT_LITERAL_SYNTAX, "invalid number suffix");
        while (letter(peek(s, 0)) || digit(peek(s, 0)) || peek(s, 0) == '_')
            advance(s);
    }
}
static TokenKind extended_number(Scanner *s, SourcePosition start)
{
    /* A radix suffix wins over the exponent interpretation of E. */
    size_t ahead = 0;
    while (hex_digit(peek(s, ahead))) ahead++;
    if (peek(s, ahead) == '#') { number(s, start); return TOKEN_NUMBER; }
    while (digit(peek(s, 0))) advance(s);
    bool real = false;
    if (peek(s, 0) == '.' && digit(peek(s, 1))) {
        real = true; advance(s);
        while (digit(peek(s, 0))) advance(s);
    }
    if (peek(s, 0) == 'e' || peek(s, 0) == 'E') {
        real = true; advance(s);
        if (peek(s, 0) == '+' || peek(s, 0) == '-') advance(s);
        if (!digit(peek(s, 0))) error(s, start, "expected digits in real exponent");
        while (digit(peek(s, 0))) advance(s);
    }
    if (!real) { s->pos = start; number(s, start); return TOKEN_NUMBER; }
    if (letter(peek(s, 0)) || digit(peek(s, 0)) || peek(s, 0) == '_' || peek(s, 0) == '#') {
        error(s, start, "invalid real literal suffix");
        while (letter(peek(s, 0)) || digit(peek(s, 0)) || peek(s, 0) == '_' || peek(s, 0) == '#') advance(s);
    }
    return TOKEN_REAL;
}

bool lexer_scan_options(const char *file, const char *source, size_t length,
    TokenBuffer *buffer, FILE *diagnostics, bool enable_real)
{
    *buffer = (TokenBuffer){0};
    Scanner s = {file, (const unsigned char *)source, length,
                 {0, 1, 1}, buffer, diagnostics};
    while (s.pos.byte_offset < length) {
        SourcePosition start = s.pos;
        unsigned char c = peek(&s, 0);
        if (c && strchr(" \t\r\n\f\v", c)) { advance(&s); continue; }
        if (c == '{') {
            advance(&s);
            while (s.pos.byte_offset < length && peek(&s, 0) != '}')
                advance(&s);
            if (s.pos.byte_offset == length)
                error_report(&s, start, REPORT_VOCABULARY, "unterminated comment");
            else advance(&s);
            continue;
        }
        TokenKind kind;
        if (letter(c)) {
            kind = TOKEN_IDENTIFIER;
            do { advance(&s); }
            while (letter(peek(&s, 0)) || digit(peek(&s, 0)) ||
                   peek(&s, 0) == '_');
        } else if (digit(c)) {
            kind = TOKEN_NUMBER;
            if (enable_real) kind = extended_number(&s, start);
            else number(&s, start);
        } else if (c == '\'') {
            kind = TOKEN_STRING;
            advance(&s);
            while (s.pos.byte_offset < length && peek(&s, 0) != '\'') {
                if (literal_control(&s, true)) continue;
                SourcePosition at = s.pos;
                bool escape = peek(&s, 0) == '$';
                if (!extended_character(&s)) {
                    error_report(&s, at, escape ? REPORT_LITERAL_SYNTAX : REPORT_NONE,
                        "invalid string character or escape");
                    if (s.pos.byte_offset < length) advance(&s);
                }
            }
            if (s.pos.byte_offset == length)
                error_report(&s, start, REPORT_LITERAL_SYNTAX, "unterminated string literal");
            else advance(&s);
        } else if (c == '$') {
            kind = TOKEN_CHARACTER;
            advance(&s);
            if (!literal_control(&s, false)) {
                bool syntax = s.pos.byte_offset == length || peek(&s, 0) == '\'' || peek(&s, 0) == '$';
                if (s.pos.byte_offset == length || peek(&s, 0) == '\'' || !extended_character(&s))
                    error_report(&s, start, syntax ? REPORT_LITERAL_SYNTAX : REPORT_NONE, "invalid character literal");
            }
        } else if ((c && strchr("+-*=<>()->.,;:^#", c)) || (enable_real && c == '/')) {
            kind = TOKEN_SYMBOL;
            advance(&s);
            unsigned char next = peek(&s, 0);
            if ((c == ':' && next == '=') || (c == '=' && next == '>') ||
                (c == '-' && next == '>') || (c == '.' && next == '.') ||
                ((c == '<' || c == '>') && next == '=')) advance(&s);
        } else {
            error_report(&s, start, c && c < 0x80 && c != '/' ? REPORT_VOCABULARY : REPORT_NONE,
                "unexpected source character");
            advance(&s);
            continue;
        }
        if (!emit(&s, kind, start)) return false;
        Token *t = &buffer->tokens[buffer->count - 1];
        if (kind == TOKEN_IDENTIFIER && keyword(t)) t->kind = TOKEN_KEYWORD;
    }
    if (!emit(&s, TOKEN_EOF, s.pos)) return false;
    return buffer->errors == 0;
}
bool lexer_scan(const char *file, const char *source, size_t length,
    TokenBuffer *buffer, FILE *diagnostics)
{
    return lexer_scan_options(file, source, length, buffer, diagnostics, false);
}

void token_buffer_free(TokenBuffer *buffer)
{
    free(buffer->tokens);
    *buffer = (TokenBuffer){0};
}
