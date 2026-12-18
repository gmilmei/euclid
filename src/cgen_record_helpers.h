#ifndef EUCLID_CGEN_RECORD_HELPERS_H
#define EUCLID_CGEN_RECORD_HELPERS_H

/* Backend implementation boundary between layout preparation and emission
 * of native record constants, initializers, readiness checks and equality. */
#include "cgen_internal.h"

void cgen_record_constant_storage(Generator *g, RecordLayout *record);
void cgen_emit_record_helpers(Generator *g, RecordLayout *record);

#endif
