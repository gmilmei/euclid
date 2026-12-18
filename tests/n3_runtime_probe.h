#ifndef EUCLID_N3_RUNTIME_PROBE_H
#define EUCLID_N3_RUNTIME_PROBE_H

#include <stdio.h>
#include <stdlib.h>

/* Acceptance-only instrumentation; never linked into compiler or runtime. */
static size_t n3_calls, n3_allocations, n3_reallocations, n3_frees;

static inline void *n3_malloc(size_t size)
{
    void *result = malloc(size);
    if (result) ++n3_allocations;
    return result;
}

static inline void *n3_calloc(size_t count, size_t size)
{
    void *result = calloc(count, size);
    if (result) ++n3_allocations;
    return result;
}

static inline void *n3_realloc(void *pointer, size_t size)
{
    ++n3_reallocations;
    return realloc(pointer, size);
}

static inline void n3_free(void *pointer)
{
    if (pointer) ++n3_frees;
    free(pointer);
}

static inline void n3_verify(void)
{
    if (n3_calls != N3_EXPECT_CALLS || (N3_EXPECT_ALLOCATIONS >= 0 &&
        (n3_allocations != (size_t)N3_EXPECT_ALLOCATIONS ||
         n3_frees != n3_allocations || n3_reallocations))) {
        fprintf(stderr, "N3 probe failed: calls=%zu allocations=%zu frees=%zu reallocations=%zu\n",
            n3_calls, n3_allocations, n3_frees, n3_reallocations);
        abort();
    }
}

#define malloc(size) n3_malloc(size)
#define calloc(count, size) n3_calloc(count, size)
#define realloc(pointer, size) n3_realloc(pointer, size)
#define free(pointer) n3_free(pointer)

#endif
