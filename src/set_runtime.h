#ifndef EUCLID_SET_RUNTIME_H
#define EUCLID_SET_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The caller owns the words. Bit zero denotes the first base value.
 * Zero-bit sets need no storage. Exact in-place operations are supported;
 * partially overlapping buffers are not. Unused high bits are insignificant
 * on input and are cleared on output. No allocation or type identity lives
 * in the payload. */
static inline size_t euc_set_word_count(size_t bits)
{
    return bits / 64 + (bits % 64 != 0);
}

static inline uint64_t euc_set_last_mask(size_t bits)
{
    return bits % 64 ? (UINT64_C(1) << (bits % 64)) - 1 : UINT64_MAX;
}

static inline void euc_set_normalize(uint64_t *words, size_t bits)
{
    size_t count = euc_set_word_count(bits);
    if (count) words[count - 1] &= euc_set_last_mask(bits);
}

static inline void euc_set_clear(uint64_t *words, size_t bits)
{
    size_t count = euc_set_word_count(bits);
    if (count) memset(words, 0, count * sizeof(*words));
}

static inline void euc_set_fill(uint64_t *words, size_t bits)
{
    size_t count = euc_set_word_count(bits);
    for (size_t i = 0; i < count; i++) words[i] = UINT64_MAX;
    euc_set_normalize(words, bits);
}

static inline bool euc_set_contains(const uint64_t *words, size_t bits, size_t index)
{
    return index < bits && (words[index / 64] & (UINT64_C(1) << (index % 64))) != 0;
}

static inline bool euc_set_include(uint64_t *words, size_t bits, size_t index)
{
    if (index >= bits) return false;
    words[index / 64] |= UINT64_C(1) << (index % 64);
    euc_set_normalize(words, bits);
    return true;
}

/* Closed intervals may be empty. Validate a nonempty interval before any
 * write, so the caller can diagnose a failed insertion without partial data. */
static inline bool euc_set_include_range(uint64_t *words, size_t bits, size_t first, size_t last)
{
    if (first > last) { euc_set_normalize(words, bits); return true; }
    if (last >= bits) return false;
    size_t a = first / 64, b = last / 64;
    uint64_t lower = UINT64_MAX << (first % 64);
    uint64_t upper = UINT64_MAX >> (63 - last % 64);
    /* Single-word sets address their only storage slot directly. */
    if (bits <= 64) words[0] |= lower & upper;
    else if (a == b) words[a] |= lower & upper;
    else {
        words[a] |= lower;
        for (size_t i = a + 1; i < b; i++) words[i] = UINT64_MAX;
        words[b] |= upper;
    }
    euc_set_normalize(words, bits);
    return true;
}

typedef enum EucSetOperation {
    EUC_SET_UNION, EUC_SET_DIFFERENCE, EUC_SET_INTERSECTION, EUC_SET_XOR
} EucSetOperation;

static inline void euc_set_combine(uint64_t *result, const uint64_t *left,
    const uint64_t *right, size_t bits, EucSetOperation operation)
{
    size_t count = euc_set_word_count(bits);
    switch (operation) {
    case EUC_SET_UNION:
        for (size_t i = 0; i < count; i++) result[i] = left[i] | right[i];
        break;
    case EUC_SET_DIFFERENCE:
        for (size_t i = 0; i < count; i++) result[i] = left[i] & ~right[i];
        break;
    case EUC_SET_INTERSECTION:
        for (size_t i = 0; i < count; i++) result[i] = left[i] & right[i];
        break;
    case EUC_SET_XOR:
        for (size_t i = 0; i < count; i++) result[i] = left[i] ^ right[i];
        break;
    }
    euc_set_normalize(result, bits);
}

static inline bool euc_set_subset(const uint64_t *left, const uint64_t *right, size_t bits)
{
    size_t count = euc_set_word_count(bits);
    for (size_t i = 0; i < count; i++) {
        uint64_t difference = left[i] & ~right[i];
        if (i + 1 == count) difference &= euc_set_last_mask(bits);
        if (difference) return false;
    }
    return true;
}

static inline bool euc_set_equal(const uint64_t *left, const uint64_t *right, size_t bits)
{
    size_t count = euc_set_word_count(bits);
    for (size_t i = 0; i < count; i++) {
        uint64_t difference = left[i] ^ right[i];
        if (i + 1 == count) difference &= euc_set_last_mask(bits);
        if (difference) return false;
    }
    return true;
}

/* The cursor is the next position to inspect. Each successful call returns
 * an increasing ordinal and advances the cursor, including at the last bit.
 * Skip empty words without compiler-specific bit-scan intrinsics. */
static inline bool euc_set_next(const uint64_t *words, size_t bits, size_t *cursor, size_t *element)
{
    size_t position = *cursor;
    while (position < bits) {
        size_t word = position / 64;
        uint64_t candidates = words[word];
        if (word + 1 == euc_set_word_count(bits)) candidates &= euc_set_last_mask(bits);
        size_t offset = position % 64;
        candidates >>= offset;
        if (candidates) {
            while (!(candidates & UINT64_C(1))) { candidates >>= 1; offset++; }
            *element = word * 64 + offset;
            *cursor = *element + 1;
            return true;
        }
        if (bits - position <= 64 - position % 64) break;
        position += 64 - position % 64;
    }
    *cursor = bits;
    return false;
}

#endif
