#ifndef EUCLID_AST_PAIRS_H
#define EUCLID_AST_PAIRS_H

#include "ast.h"
#include "worklist.h"

/* A comparison owns its worklist. Ordering and node equivalence remain the
 * caller's policy; this helper only queues matching structural positions. */
typedef struct AstPair {
    AstNode *left, *right;
} AstPair;

typedef struct AstPairs {
    AstPair *items;
    size_t count, capacity;
} AstPairs;

typedef enum AstPairExpansion {
    AST_PAIRS_READY, AST_PAIRS_DIFFERENT_SHAPE, AST_PAIRS_NO_MEMORY
} AstPairExpansion;

static inline bool ast_pairs_reserve(AstPairs *pairs, size_t additional)
{
    AstPair *items = worklist_reserve(pairs->items, &pairs->capacity,
        pairs->count, additional, sizeof(*items));
    if (!items) return false;
    pairs->items = items;
    return true;
}

static inline bool ast_pairs_push(AstPairs *pairs, AstNode *left, AstNode *right)
{
    if (pairs->count == pairs->capacity && !ast_pairs_reserve(pairs, 1)) return false;
    pairs->items[pairs->count++] = (AstPair){left, right};
    return true;
}

/* Siblings are queued before children, preserving the existing depth-first
 * LIFO order. Checking both child counts also prevents unpaired reads. */
static inline AstPairExpansion ast_pairs_expand(AstPairs *pairs, AstNode *left, AstNode *right)
{
    AstNode *a[AST_MAX_CHILDREN], *b[AST_MAX_CHILDREN];
    size_t count = ast_children(left, a);
    if (count != ast_children(right, b)) return AST_PAIRS_DIFFERENT_SHAPE;
    if (!ast_pairs_reserve(pairs, count + 1)) return AST_PAIRS_NO_MEMORY;
    pairs->items[pairs->count++] = (AstPair){left->next, right->next};
    for (size_t i = 0; i < count; i++) pairs->items[pairs->count++] = (AstPair){a[i], b[i]};
    return AST_PAIRS_READY;
}

static inline void ast_pairs_dispose(AstPairs *pairs)
{
    free(pairs->items);
    *pairs = (AstPairs){0};
}

#endif
