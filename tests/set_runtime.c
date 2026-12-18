#include "set_runtime.h"
#include <stdio.h>
#include <stdlib.h>

static size_t checks;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: error: failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void domain(size_t bits)
{
    uint64_t a[5] = {0}, b[5] = {0}, result[5] = {0};
    euc_set_clear(a, bits);
    euc_set_fill(b, bits);
    if (bits % 64) CHECK(!(b[euc_set_word_count(bits) - 1] >> (bits % 64)));
    CHECK(euc_set_subset(a, b, bits));
    CHECK(euc_set_equal(a, a, bits));
    CHECK(euc_set_equal(a, b, bits) == (bits == 0));
    CHECK(!euc_set_contains(b, bits, bits));
    CHECK(!euc_set_include(a, bits, bits));
    CHECK(euc_set_include_range(a, bits, 2, 1));
    CHECK(!euc_set_include_range(a, bits, 0, bits));
    CHECK(euc_set_equal(a, result, bits));
    for (size_t i = 0; i < bits; i++) {
        CHECK(!euc_set_contains(a, bits, i));
        CHECK(euc_set_contains(b, bits, i));
        if (i % 3 == 0) CHECK(euc_set_include(a, bits, i));
    }
    size_t cursor = 0, element, expected = 0;
    while (euc_set_next(a, bits, &cursor, &element)) {
        CHECK(element == expected);
        expected += 3;
    }
    CHECK(cursor == bits);
    CHECK(!euc_set_next(a, bits, &cursor, &element));
    euc_set_clear(b, bits);
    for (size_t i = 0; i < bits; i++) if (i % 5 == 0) CHECK(euc_set_include(b, bits, i));
    bool subset = true, equal = true;
    for (size_t i = 0; i < bits; i++) {
        if (i % 3 == 0 && i % 5 != 0) subset = false;
        if ((i % 3 == 0) != (i % 5 == 0)) equal = false;
    }
    CHECK(euc_set_subset(a, b, bits) == subset);
    CHECK(euc_set_equal(a, b, bits) == equal);
    for (EucSetOperation op = EUC_SET_UNION; op <= EUC_SET_XOR; op++) {
        euc_set_combine(result, a, b, bits, op);
        for (size_t i = 0; i < bits; i++) {
            bool x = i % 3 == 0, y = i % 5 == 0;
            bool wanted = op == EUC_SET_UNION ? x || y :
                op == EUC_SET_DIFFERENCE ? x && !y : op == EUC_SET_INTERSECTION ? x && y : x != y;
            CHECK(euc_set_contains(result, bits, i) == wanted);
        }
        uint64_t copy[5];
        memcpy(copy, a, sizeof(copy));
        euc_set_combine(copy, copy, b, bits, op);
        CHECK(euc_set_equal(copy, result, bits));
        memcpy(copy, b, sizeof(copy));
        euc_set_combine(copy, a, copy, bits, op);
        CHECK(euc_set_equal(copy, result, bits));
        if (bits % 64) CHECK(!(result[euc_set_word_count(bits) - 1] >> (bits % 64)));
    }
    euc_set_clear(result, bits);
    if (bits) {
        CHECK(euc_set_include(result, bits, bits - 1));
        cursor = 0;
        CHECK(euc_set_next(result, bits, &cursor, &element));
        CHECK(element == bits - 1);
        CHECK(!euc_set_next(result, bits, &cursor, &element));
    }
    /* Closed intervals, including those spanning several word edges. */
    for (size_t first = 0; first < bits; first++) {
        size_t last = bits - 1;
        euc_set_clear(result, bits);
        CHECK(euc_set_include_range(result, bits, first, last));
        for (size_t i = 0; i < bits; i++) CHECK(euc_set_contains(result, bits, i) == (i >= first));
    }
    /* Padding on input cannot introduce elements or change comparisons. */
    if (bits % 64) {
        euc_set_clear(a, bits);
        euc_set_clear(b, bits);
        a[euc_set_word_count(bits) - 1] = UINT64_MAX << (bits % 64);
        CHECK(euc_set_equal(a, b, bits));
        CHECK(euc_set_subset(a, b, bits));
        cursor = 0;
        CHECK(!euc_set_next(a, bits, &cursor, &element));
        euc_set_normalize(a, bits);
        CHECK(a[euc_set_word_count(bits) - 1] == 0);
        a[euc_set_word_count(bits) - 1] = UINT64_MAX << (bits % 64);
        CHECK(euc_set_include(a, bits, 0));
        CHECK(!(a[euc_set_word_count(bits) - 1] >> (bits % 64)));
        a[euc_set_word_count(bits) - 1] = UINT64_MAX << (bits % 64);
        CHECK(euc_set_include_range(a, bits, 0, 0));
        CHECK(!(a[euc_set_word_count(bits) - 1] >> (bits % 64)));
    }
}

static void iterator_starts(size_t bits)
{
    const uint64_t patterns[][3] = {
        {0, 0, 0},
        {UINT64_MAX, UINT64_MAX, UINT64_MAX},
        {UINT64_C(0x8000000000000001), 0, UINT64_MAX},
        {UINT64_C(0xa55a50f000030804), UINT64_C(0x0110000100000040), UINT64_MAX}
    };
    for (size_t pattern = 0; pattern < sizeof(patterns) / sizeof(*patterns); pattern++) {
        const uint64_t *words = patterns[pattern];
        for (size_t start = 0; start <= bits + 1; start++) {
            size_t cursor = start, element = SIZE_MAX;
            /* Membership is the independent oracle for every remaining value. */
            for (size_t expected = start; expected < bits; expected++) {
                if (!((words[expected / 64] >> (expected % 64)) & UINT64_C(1))) continue;
                CHECK(euc_set_next(words, bits, &cursor, &element));
                CHECK(element == expected);
                CHECK(cursor == expected + 1);
            }
            CHECK(!euc_set_next(words, bits, &cursor, &element));
            CHECK(cursor == bits);
        }
        size_t cursor = SIZE_MAX, element = 0;
        CHECK(!euc_set_next(words, bits, &cursor, &element));
        CHECK(cursor == bits);
    }
}

int main(void)
{
    const size_t sizes[] = {0, 1, 2, 10, 63, 64, 65, 127, 128, 129, 256, 257};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) domain(sizes[i]);
    for (size_t bits = 0; bits <= 129; bits++) iterator_starts(bits);
    CHECK(euc_set_word_count(SIZE_MAX) == SIZE_MAX / 64 + 1);
    size_t cursor = 0, element = 0;
    euc_set_clear(NULL, 0);
    euc_set_fill(NULL, 0);
    CHECK(euc_set_equal(NULL, NULL, 0));
    CHECK(euc_set_subset(NULL, NULL, 0));
    CHECK(!euc_set_next(NULL, 0, &cursor, &element));
    CHECK(!euc_set_include(NULL, 0, 0));
    CHECK(!euc_set_contains(NULL, 0, SIZE_MAX));
    CHECK(euc_set_include_range(NULL, 0, 1, 0));
    CHECK(!euc_set_include_range(NULL, 0, 0, 0));
    printf("%zu set runtime checks, 0 failures\n", checks);
    return EXIT_SUCCESS;
}
