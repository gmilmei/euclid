#ifndef EUCLID_WORKLIST_H
#define EUCLID_WORKLIST_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* Reserve a positive number of additional work items. Failure leaves both
 * buffer and capacity unchanged. Item interpretation belongs to the caller. */
static inline void *worklist_reserve(void *items, size_t *capacity,
                                     size_t count, size_t additional, size_t item_size)
{
    if (!item_size) return NULL;
    size_t limit = SIZE_MAX / item_size;
    if (count > limit || additional > limit - count) return NULL;
    size_t needed = count + additional;
    if (needed <= *capacity) return items;
    size_t next = *capacity ? *capacity : 32;
    if (next > limit) next = needed;
    while (next < needed) next = next > limit / 2 ? needed : next * 2;
    void *grown = realloc(items, next * item_size);
    if (grown) *capacity = next;
    return grown;
}

#endif
