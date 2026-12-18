#ifndef EUCLID_CGEN_MODULE_WALK_H
#define EUCLID_CGEN_MODULE_WALK_H

#include "cgen_internal.h"

/* Frames own stable selections: descendants borrow their parents' AST nodes.
 * Only the active path is checked, so siblings may share a module type. */
typedef struct ModuleFieldFrame {
    struct ModuleFieldFrame *parent;
    AstNode left, right;
    AstNode *left_source, *right_source;
    ModuleNamespace *module, *other;
    AstNode *declaration, *name;
    size_t result;
    bool close_loop;
    FILE *snapshot_map;
    size_t snapshot_id;
    unsigned state;
} ModuleFieldFrame;

typedef struct ModuleFieldWalk {
    ModuleFieldFrame *top;
    bool bindings, constants;
} ModuleFieldWalk;

typedef enum ModuleFieldEvent {
    MODULE_FIELD_END, MODULE_FIELD_ENTER, MODULE_FIELD_ITEM, MODULE_FIELD_LEAVE
} ModuleFieldEvent;

bool cgen_module_fields_push(Generator *g, ModuleFieldWalk *walk,
    AstNode *left, AstNode *right, ModuleNamespace *module, ModuleNamespace *other,
    AstNode *site);
ModuleFieldEvent cgen_module_fields_next(ModuleFieldWalk *walk);
void cgen_module_fields_dispose(ModuleFieldWalk *walk);

/* Test each reachable owned namespace once; shared subgraphs are harmless. */
bool cgen_module_tree_test(Generator *g, ModuleNamespace *root,
    bool (*test)(Generator *, ModuleNamespace *, void *), void *data);

typedef struct ModuleReceiverFrame {
    struct ModuleReceiverFrame *parent;
    ModuleInstance *instance, *child;
    AstNode name;
    unsigned state;
    bool prune;
} ModuleReceiverFrame;

typedef struct ModuleReceiverWalk {
    ModuleReceiverFrame *top;
    bool references;
} ModuleReceiverWalk;

bool cgen_module_receivers_push(Generator *g, ModuleReceiverWalk *walk,
    ModuleInstance *instance, AstNode *name, AstNode *site);
ModuleFieldEvent cgen_module_receivers_next(Generator *g, ModuleReceiverWalk *walk, AstNode *site);
void cgen_module_receivers_dispose(ModuleReceiverWalk *walk);

#endif
