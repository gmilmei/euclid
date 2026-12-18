#ifndef EUCLID_TEST_FIXED_MEMORY_H
#define EUCLID_TEST_FIXED_MEMORY_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* Test-only hosted storage; the compiler never maps fixed addresses. */
__attribute__((constructor)) static void euclid_test_fixed_memory(void)
{
    void *requested = (void *)(uintptr_t)UINT64_C(1073741824);
    void *memory = mmap(requested, 65536, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (memory == MAP_FAILED) { perror("fixed test memory"); exit(1); }
    const int64_t words[] = {21, 42, 63, 84};
    memcpy(memory, words, sizeof(words));
    *((bool *)memory + 256) = true;
    uint32_t character = 0x3a9;
    memcpy((unsigned char *)memory + 260, &character, sizeof(character));
    *((unsigned char *)memory + 264) = 0x5a;
}

#endif
