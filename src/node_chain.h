#ifndef EUCLID_NODE_CHAIN_H
#define EUCLID_NODE_CHAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Detect cycles in a deterministic node chain without storing the path or
 * imposing a length limit. The checkpoint advances at doubling intervals
 * (Brent's algorithm). A branching traversal needs its own visited set. */
typedef struct NodeChain {
    const void *checkpoint;
    size_t distance, period;
} NodeChain;

static inline bool node_chain_visit(NodeChain *chain, const void *node)
{
    if (!node || node == chain->checkpoint) return false;
    if (!chain->checkpoint) {
        chain->checkpoint = node;
        chain->period = 1;
    } else if (++chain->distance == chain->period) {
        chain->checkpoint = node;
        chain->distance = 0;
        if (chain->period <= SIZE_MAX / 2) chain->period *= 2;
    }
    return true;
}

#endif
