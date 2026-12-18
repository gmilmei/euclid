#ifndef EUCLID_CGEN_IO_H
#define EUCLID_CGEN_IO_H

#include "cgen_internal.h"

bool cgen_io_routine_body(Generator *g, Routine *routine);
bool cgen_io_module(ModuleNamespace *module);
void cgen_io_flush_call(Generator *g, AstNode *call);
void cgen_io_data_call(Generator *g, AstNode *call);

#endif
