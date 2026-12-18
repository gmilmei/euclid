#include "ast_pairs.h"
#include "node_chain.h"
#include <assert.h>
#include <stdio.h>

static void rejected_growth_preserves_storage(void)
{
    size_t capacity = 0;
    int *items = worklist_reserve(NULL, &capacity, 0, 1, sizeof(*items));
    assert(items);
    items[0] = 42;
    size_t previous = capacity;
    assert(!worklist_reserve(items, &capacity, 1, SIZE_MAX, sizeof(*items)));
    assert(capacity == previous && items[0] == 42);
    assert(!worklist_reserve(items, &capacity, 1, 1, 0));
    assert(capacity == previous && items[0] == 42);
    free(items);
}

static void mismatched_children_preserve_pending_pairs(void)
{
    AstNode leaf = {.kind = AST_LITERAL};
    AstNode left = {.kind = AST_BINARY, .as.binary = {.left = &leaf, .right = &leaf}};
    AstNode right = {.kind = AST_BINARY, .as.binary = {.left = &leaf}};
    AstPairs pairs = {0};
    assert(ast_pairs_push(&pairs, &left, &right));
    AstPair *previous = pairs.items;
    assert(ast_pairs_expand(&pairs, &left, &right) == AST_PAIRS_DIFFERENT_SHAPE);
    assert(pairs.items == previous && pairs.count == 1);
    assert(pairs.items[0].left == &left && pairs.items[0].right == &right);
    ast_pairs_dispose(&pairs);
    assert(!pairs.items && !pairs.count && !pairs.capacity);
}

static void long_chains_and_cycles(void)
{
    enum { LENGTH = 1025 };
    AstNode *nodes = calloc(LENGTH, sizeof(*nodes));
    assert(nodes);
    for (size_t i = 0; i + 1 < LENGTH; i++) nodes[i].next = &nodes[i + 1];
    NodeChain chain = {0};
    AstNode *node = nodes;
    size_t visited = 0;
    while (node_chain_visit(&chain, node)) { visited++; node = node->next; }
    assert(!node && visited == LENGTH);
    const size_t tails[] = {0, LENGTH / 2, LENGTH - 1};
    for (size_t i = 0; i < sizeof(tails) / sizeof(*tails); i++) {
        nodes[LENGTH - 1].next = &nodes[tails[i]];
        chain = (NodeChain){0}; node = nodes; visited = 0;
        while (node_chain_visit(&chain, node)) {
            assert(++visited <= 4 * LENGTH);
            node = node->next;
        }
        assert(node && visited >= LENGTH);
    }
    free(nodes);
}

int main(void)
{
    rejected_growth_preserves_storage();
    mismatched_children_preserve_pending_pairs();
    long_chains_and_cycles();
    puts("3 worklist safety tests, 0 failures");
    return 0;
}
