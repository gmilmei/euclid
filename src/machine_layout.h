#ifndef EUCLID_MACHINE_LAYOUT_H
#define EUCLID_MACHINE_LAYOUT_H

#include <stdbool.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

_Static_assert(CHAR_BIT == 8, "machine records require 8-bit StorageUnits");

/* Bit zero is the least significant bit of a StorageUnit (one byte).
 * Keeping byte and bit positions separate avoids overflowing absolute bits. */
typedef struct MachineSpan {
    size_t offset, bit, width, end_offset, end_bit, size;
} MachineSpan;

typedef enum MachineSpanResult {
    MACHINE_SPAN_OK, MACHINE_SPAN_SMALL, MACHINE_SPAN_OVERFLOW, MACHINE_SPAN_BOUNDS
} MachineSpanResult;

static inline MachineSpanResult machine_span(size_t at, size_t first,
                                             size_t width, size_t minimum,
                                             MachineSpan *span)
{
    if (width < minimum) return MACHINE_SPAN_SMALL;
    if (at > (size_t)PTRDIFF_MAX || first / 8 > (size_t)PTRDIFF_MAX - at ||
        width > (size_t)PTRDIFF_MAX - first % 8) return MACHINE_SPAN_OVERFLOW;
    size_t offset = at + first / 8, bits = first % 8 + width;
    size_t bytes = bits / 8 + (bits % 8 != 0);
    if (bytes > (size_t)PTRDIFF_MAX - offset) return MACHINE_SPAN_OVERFLOW;
    *span = (MachineSpan){offset, first % 8, width,
        offset + bits / 8, bits % 8, width ? offset + bytes : 0};
    return MACHINE_SPAN_OK;
}

static inline MachineSpanResult machine_span_bounds(size_t at,
    uint64_t first, bool first_negative, uint64_t last, bool last_negative,
    size_t minimum, MachineSpan *span)
{
    if (first_negative || first > (uint64_t)PTRDIFF_MAX ||
        (!last_negative && last >= (uint64_t)PTRDIFF_MAX)) return MACHINE_SPAN_BOUNDS;
    size_t width = last_negative || last < first ? 0 : (size_t)(last - first) + 1;
    span->width = width; /* Preserve the required diagnostic for a short field. */
    return machine_span(at, (size_t)first, width, minimum, span);
}

static inline bool machine_position_less(size_t a, size_t ab, size_t b, size_t bb)
{
    return a < b || (a == b && ab < bb);
}

static inline bool machine_spans_overlap(MachineSpan a, MachineSpan b)
{
    return a.width && b.width &&
        machine_position_less(a.offset, a.bit, b.end_offset, b.end_bit) &&
        machine_position_less(b.offset, b.bit, a.end_offset, a.end_bit);
}

static inline size_t machine_unsigned_bits(uint64_t magnitude)
{
    size_t bits = 0;
    do { bits++; magnitude >>= 1; } while (magnitude);
    return bits;
}

static inline size_t machine_scalar_bits(uint64_t lower, bool negative,
                                         uint64_t upper)
{
    if (!negative) return machine_unsigned_bits(upper);
    size_t a = lower > 1 ? machine_unsigned_bits(lower - 1) + 1 : 1;
    size_t b = upper ? machine_unsigned_bits(upper) + 1 : 1;
    return a > b ? a : b;
}

#endif
