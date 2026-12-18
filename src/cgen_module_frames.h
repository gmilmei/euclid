#ifndef EUCLID_CGEN_MODULE_FRAMES_H
#define EUCLID_CGEN_MODULE_FRAMES_H

#include "cgen_internal.h"

void cgen_prepare_module_frames(Generator *g);
bool cgen_module_frame_equal(ModuleNamespace *a, ModuleNamespace *b);
/* Compare declaring owner chains, excluding the component itself. */
bool cgen_module_declaring_types_equal(ModuleNamespace *a, ModuleNamespace *b);
bool cgen_record_module_dependencies(Generator *g, RecordLayout *record, NodeStack *path,
    bool (*visit)(Generator *, ModuleNamespace *, const NodeStack *, void *), void *state);
void cgen_module_value_dependencies(Generator *g, ModuleNamespace *module,
    void (*visit)(Generator *, ModuleNamespace *, AstNode *));
void cgen_emit_module_frame(Generator *g, ModuleNamespace *module);
void cgen_module_frame_field(Generator *g, ModuleNamespace *module,
    const char *type, const char *role, size_t id, Symbol *origin);
void cgen_module_frame_member(Generator *g, ModuleNamespace *module,
    const char *type, const char *role, size_t id, Symbol *origin,
    size_t count, size_t index);

#endif
