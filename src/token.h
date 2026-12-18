#ifndef EUCLID_TOKEN_H
#define EUCLID_TOKEN_H
#include "source.h"
#include <stdbool.h>

typedef enum TokenKind {
    TOKEN_EOF, TOKEN_IDENTIFIER, TOKEN_NUMBER, TOKEN_STRING,
    TOKEN_CHARACTER, TOKEN_KEYWORD, TOKEN_SYMBOL, TOKEN_REAL
} TokenKind;

typedef struct Token {
    TokenKind kind;
    const char *text;
    size_t length;
    SourceSpan span;
} Token;

bool token_is(const Token *token, const char *text);
const char *token_kind_name(TokenKind kind);
#endif
