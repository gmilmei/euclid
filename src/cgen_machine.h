#ifndef EUCLID_CGEN_MACHINE_H
#define EUCLID_CGEN_MACHINE_H

/* External payload layouts are independent of native module frames. */
#include "cgen_internal.h"

typedef struct ModuleMachineField {
    AstNode *name;
    ExpressionType type;
    size_t offset, size, alignment;
    bool binding, dynamic;
    struct ModuleMachineField *next;
} ModuleMachineField;

struct ModuleMachineLayout {
    AstNode *type;
    ModuleMachineField *fields;
    size_t size, alignment;
    bool building, known, requested;
    struct ModuleMachineLayout *next;
};

ModuleMachineLayout *cgen_machine_module_layout(Generator *g,
    ExpressionType type, AstNode *site);
bool cgen_machine_module_payload_supported(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_machine_native_module_payload_supported(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_machine_payload_supported(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_machine_native_aggregate(Generator *g, ExpressionType type,
    AstNode *site);
bool cgen_machine_module_requested(Generator *g, AstNode *type);
size_t cgen_machine_module_measure(Generator *g, ExpressionType type, AstNode *site,
    ModuleInstance *stored, bool alignment);
void cgen_prepare_record_measure(Generator *g, ExpressionType type, AstNode *site);
void cgen_emit_module_measure(Generator *g, ModuleFreezeRoutine *helper);
void cgen_emit_machine_module(Generator *g, ModuleFreezeRoutine *helper);
AggregateStorage *cgen_machine_module_encode(Generator *g, AstNode *call);
size_t cgen_machine_module_decode(Generator *g, AstNode *call, bool pointers);
void cgen_machine_dispose(Generator *g);

#endif
