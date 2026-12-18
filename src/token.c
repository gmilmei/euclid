#include "token.h"
#include <string.h>

bool token_is(const Token *t, const char *text)
{
    return t->length == strlen(text) && memcmp(t->text, text, t->length) == 0;
}

const char *token_kind_name(TokenKind kind)
{
    static const char *const names[] = {
        "end of file", "identifier", "number", "string", "character",
        "keyword", "symbol", "real number"
    };
    return names[kind];
}
