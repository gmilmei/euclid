#ifndef EUCLID_LEXER_H
#define EUCLID_LEXER_H
#include "token.h"
#include <stdio.h>

/* Tokens borrow the source buffer, which must outlive them. */
typedef struct TokenBuffer {
    Token *tokens;
    size_t count, capacity, errors;
} TokenBuffer;

bool lexer_scan(const char *file, const char *source, size_t length,
                TokenBuffer *buffer, FILE *diagnostics);
bool lexer_scan_options(const char *file, const char *source, size_t length,
    TokenBuffer *buffer, FILE *diagnostics, bool enable_real);
void token_buffer_free(TokenBuffer *buffer);
#endif
