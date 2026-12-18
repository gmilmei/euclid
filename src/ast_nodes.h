#ifndef EUCLID_AST_NODES_H
#define EUCLID_AST_NODES_H

#include "ast.h"
#include "worklist.h"

typedef struct AstNodes {
    AstNode **items;
    size_t count, capacity;
} AstNodes;

static inline bool ast_nodes_push(AstNodes *nodes, AstNode *node)
{
    if (!node) return true;
    if (nodes->count == nodes->capacity) {
        AstNode **items = worklist_reserve(nodes->items, &nodes->capacity,
            nodes->count, 1, sizeof(*items));
        if (!items) return false;
        nodes->items = items;
    }
    nodes->items[nodes->count++] = node;
    return true;
}

/* Queue direct children in ast_compilation_children order, without visiting siblings.
 * The caller decides where traversal stops and when siblings are queued. */
static inline bool ast_nodes_push_compilation_children(AstNodes *nodes, AstNode *node)
{
    AstNode *children[AST_MAX_CHILDREN];
    size_t count = ast_compilation_children(node, children);
    if (!count) return true;
    AstNode **items = worklist_reserve(nodes->items, &nodes->capacity,
        nodes->count, count, sizeof(*items));
    if (!items) return false;
    nodes->items = items;
    for (size_t i = 0; i < count; i++) nodes->items[nodes->count++] = children[i];
    return true;
}

static inline void ast_nodes_dispose(AstNodes *nodes)
{
    free(nodes->items);
    *nodes = (AstNodes){0};
}

#endif
