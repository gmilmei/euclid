#ifndef EUCLID_REAL_RUNTIME_H
#define EUCLID_REAL_RUNTIME_H

#include <float.h>
#include <math.h>

#if defined(EUC_REAL) && EUC_REAL
_Static_assert(sizeof(double) == 8 && FLT_RADIX == 2 &&
    DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024,
    "Real requires IEEE-754 binary64 double");
#endif

/* Described scalar storage transports the representation, never a numeric cast. */
static inline uint64_t euc_real_bits(double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static inline double euc_real_from_bits(uint64_t bits)
{
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static inline double euc_read_real(double value, bool initialized, EUC_LOCATION)
{
    if (EUC_CHECKS && !initialized)
        euc_fail(EUC_HERE, "read of an uninitialized variable");
    return value;
}

/* These checks are mandatory: an invalid C floating-to-integer cast is undefined. */
static inline int64_t euc_real_to_signed(double value, EUC_LOCATION)
{
    if (!isfinite(value) || value < -0x1p63 || value >= 0x1p63)
        euc_fail(EUC_HERE, "Real value is outside the SignedInt conversion range");
    return (int64_t)value;
}

static inline uint64_t euc_real_to_unsigned(double value, EUC_LOCATION)
{
    if (!isfinite(value) || value <= -1.0 || value >= 0x1p64)
        euc_fail(EUC_HERE, "Real value is outside the UnsignedInt conversion range");
    return (uint64_t)value;
}

#endif
