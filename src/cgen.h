#ifndef EUCLID_CGEN_H
#define EUCLID_CGEN_H

#include "semantic.h"

/* Emit only after successful name and expression checks. Output is staged;
 * unsupported constructs produce source diagnostics and no partial C file.
 * A null entry selects Main; otherwise entry names a visible module type.
 * The checks argument controls optional runtime checks; semantic checking
 * is unchanged.
 */
bool cgen_program(SemanticContext *context, FILE *output, const char *entry, bool checks);

#endif
