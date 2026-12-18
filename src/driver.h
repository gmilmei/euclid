#ifndef EUCLID_DRIVER_H
#define EUCLID_DRIVER_H

#include "semantic.h"

/* Return 0 on success, 1 on translation failure, 2 on driver/I/O failure. */
int driver_generate(SemanticContext *context, const char *source,
                    const char *output, const char *entry, bool emit_c, bool optimize, bool checks,
                    unsigned verbosity);

/* Human-readable progress goes to stderr, independently of diagnostics. */
void driver_progress(unsigned verbosity, unsigned level, const char *message);

#endif
