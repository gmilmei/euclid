#ifndef EUCLID_IMPORT_LISTING_H
#define EUCLID_IMPORT_LISTING_H

#include "program.h"
#include "semantic.h"

/* Print source units with resolved imports and implicit formal annotations. */
bool import_listing_write(const ProgramContext *program, SemanticContext *context, FILE *stream);

#endif
