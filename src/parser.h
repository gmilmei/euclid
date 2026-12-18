#ifndef EUCLID_PARSER_H
#define EUCLID_PARSER_H
#include "lexer.h"
#include "parse_events.h"

/* Input must be a lexer-produced token buffer with a final EOF token.
 * Tokens and source text remain owned by the caller throughout parsing.
 * Events are optional; no AST is constructed. On failure, discard results.
 * Suspended grammar rules use a growable work stack. Source nesting does not
 * consume recursive C calls or a fixed number of construction frames.
 */
bool parser_program(const TokenBuffer *tokens, ParseEvents *events,
                    FILE *diagnostics);
/* Standalone expression entry point for expression AST development. */
bool parser_expression(const TokenBuffer *tokens, ParseEvents *events,
                       FILE *diagnostics);
#endif
