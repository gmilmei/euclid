#ifndef EUCLID_CGEN_STATEMENTS_H
#define EUCLID_CGEN_STATEMENTS_H

/* Backend-private interface:
 * declarations, control flow and scope cleanup. */
#include "cgen_internal.h"

void cgen_declaration(Generator *g, AstNode *n);
void cgen_release_scope(Generator *g, CleanupScope *scope, SourceSpan site);
void cgen_statement(Generator *g, AstNode *node);

#endif
