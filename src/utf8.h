#ifndef EUCLID_UTF8_H
#define EUCLID_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* Input is a validated Unicode scalar. */
static inline size_t euc_utf8_encode(uint32_t value, unsigned char bytes[4])
{
    if (value < 0x80) { bytes[0] = (unsigned char)value; return 1; }
    unsigned count = value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;
    for (unsigned i = count - 1; i; i--) {
        bytes[i] = (unsigned char)(0x80 | (value & 0x3f));
        value >>= 6;
    }
    bytes[0] = (unsigned char)((count == 2 ? 0xc0 : count == 3 ? 0xe0 : 0xf0) | value);
    return count;
}

#endif
