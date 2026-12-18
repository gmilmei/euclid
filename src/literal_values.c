#include "semantic.h"

/* The lexer has already validated UTF-8 and escape syntax. Decoding retains
 * scalar values, including embedded NUL, without allocating another buffer.
 */
static uint32_t character(const char *text, size_t *at, bool *numeric)
{
    unsigned char first = (unsigned char)text[(*at)++];
    *numeric = false;
    if (first == '$') {
        unsigned char escape = (unsigned char)text[(*at)++];
        if (escape >= '0' && escape <= '9') {
            uint32_t value = (uint32_t)(escape - '0') * 100;
            value += (uint32_t)(text[(*at)++] - '0') * 10;
            value += (uint32_t)(text[(*at)++] - '0');
            *numeric = true;
            return value;
        }
        switch (escape) {
        case 'S': return ' ';
        case 'T': return '\t';
        case 'N': return '\n';
        default: return escape;
        }
    }
    if (first < 0x80) return first;
    unsigned following = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    uint32_t value = first & (following == 1 ? 0x1fu : following == 2 ? 0x0fu : 0x07u);
    for (unsigned i = 0; i < following; i++)
        value = (value << 6) | ((unsigned char)text[(*at)++] & 0x3fu);
    return value;
}

static bool machine_module(const Scope *scope)
{
    for (; scope; scope = scope->parent)
        if (scope->kind == SCOPE_MODULE)
            return scope->owner && (scope->owner->flags & AST_FLAG_MACHINE);
    return false;
}

bool constant_string_next(ConstantValue value, size_t *offset, uint32_t *scalar)
{
    if (value.kind != CONSTANT_STRING) return false;
    if (!*offset) *offset = 1;
    if (*offset >= value.string_length - 1) return false;
    bool numeric;
    *scalar = character(value.string_text, offset, &numeric);
    return true;
}

static SourceSpan escape_span(AstNode *node, size_t offset)
{
    SourceSpan span = node->as.literal.spelling_span;
    if (!span.file_name) span = node->span;
    for (size_t i = 0; i < offset; i++) {
        span.start.byte_offset++;
        if (node->as.literal.text[i] == '\n') { span.start.line++; span.start.column = 1; }
        else span.start.column++;
    }
    span.end = span.start;
    span.end.byte_offset += 4;
    span.end.column += 4;
    return span;
}

ConstantValue constant_literal(AstNode *node, Diagnostics *diagnostics)
{
    bool string = node->as.literal.kind == TOKEN_STRING;
    const char *text = node->as.literal.text;
    size_t at = 1, end = node->as.literal.length - (string ? 1 : 0);
    uint64_t length = 0;
    uint32_t value = 0;
    while (at < end) {
        size_t offset = at;
        bool numeric;
        value = character(text, &at, &numeric);
        if (numeric && !machine_module(node->scope)) {
            diagnostic_emit_report(diagnostics, DIAGNOSTIC_ERROR, escape_span(node, offset), REPORT_MACHINE_DEPENDENCY,
                            "numeric character escape requires a machine-dependent module");
            return (ConstantValue){.kind = CONSTANT_ERROR};
        }
        length++;
    }
    return string ? (ConstantValue){.kind = CONSTANT_STRING, .magnitude = length,
        .string_text = text, .string_length = node->as.literal.length} :
        (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = value};
}

bool constant_string_compare(ConstantValue a, ConstantValue b, int *comparison)
{
    size_t left = 1, right = 1;
    size_t left_end = a.string_length - 1, right_end = b.string_length - 1;
    while (left < left_end && right < right_end) {
        bool numeric;
        uint32_t x = character(a.string_text, &left, &numeric);
        uint32_t y = character(b.string_text, &right, &numeric);
        if (x != y) { *comparison = x > y ? 1 : -1; return true; }
    }
    *comparison = (left < left_end) - (right < right_end);
    return true;
}
