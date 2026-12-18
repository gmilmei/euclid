#ifndef EUCLID_LEGALITY_REPORT_H
#define EUCLID_LEGALITY_REPORT_H

#include "program.h"
#include "semantic.h"

/* Source-oriented report of the currently observed scalar range checks.
 * Always identifies partial coverage. Output is staged until generation and
 * formatting succeed; C output is discarded, with no C compiler invocation.
 */
bool legality_report_write(const ProgramContext *program, SemanticContext *semantic,
    FILE *output, const char *entry, bool text);

#endif
