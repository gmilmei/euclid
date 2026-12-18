#ifndef EUCLID_SCALAR_OPERATIONS_H
#define EUCLID_SCALAR_OPERATIONS_H

#include <stdbool.h>
#include <stdint.h>

/* Mathematical scalar values shared by constant folding and runtime calls.
 * Magnitudes avoid signed overflow, including Abs(SignedInt.first). */
typedef enum EucScalarOperation {
    EUC_SCALAR_ABS, EUC_SCALAR_ODD, EUC_SCALAR_CHR, EUC_SCALAR_SUCC,
    EUC_SCALAR_PRED, EUC_SCALAR_ORD, EUC_SCALAR_VAL, EUC_SCALAR_MIN, EUC_SCALAR_MAX
} EucScalarOperation;
typedef struct EucScalarWord { uint64_t magnitude; bool negative; } EucScalarWord;
typedef struct EucScalarResult { EucScalarWord value; const char *error; } EucScalarResult;

static inline int euc_scalar_compare(EucScalarWord a, EucScalarWord b)
{
    if (a.negative != b.negative) return a.negative ? -1 : 1;
    int order = (a.magnitude > b.magnitude) - (a.magnitude < b.magnitude);
    return a.negative ? -order : order;
}

static inline EucScalarWord euc_scalar_word(uint64_t raw, bool is_unsigned)
{
    bool negative = !is_unsigned && raw > INT64_MAX;
    return (EucScalarWord){negative ? UINT64_C(0) - raw : raw, negative};
}

static inline uint64_t euc_scalar_raw(EucScalarWord word)
{
    return word.negative ? UINT64_C(0) - word.magnitude : word.magnitude;
}

static inline bool euc_scalar_character(EucScalarWord word)
{
    return !word.negative && word.magnitude <= UINT64_C(0x10ffff) &&
        (word.magnitude < UINT64_C(0xd800) || word.magnitude > UINT64_C(0xdfff));
}

static inline uint64_t euc_scalar_char_rank(uint64_t value)
{
    return value >= UINT64_C(0xe000) ? value - UINT64_C(0x800) : value;
}

static inline EucScalarResult euc_scalar_evaluate(EucScalarOperation op,
    EucScalarWord x, EucScalarWord y, EucScalarWord lower, EucScalarWord upper,
    bool characters)
{
    EucScalarResult result = {.value = x};
    if (op == EUC_SCALAR_ABS) { result.value.negative = false; return result; }
    if (op == EUC_SCALAR_ODD) {
        result.value = (EucScalarWord){x.magnitude & 1, false}; return result;
    }
    bool ordinal = op == EUC_SCALAR_VAL || op == EUC_SCALAR_CHR;
    if (euc_scalar_compare(lower, upper) > 0) result.error = "the scalar type is empty";
    else if (!ordinal && (euc_scalar_compare(x, lower) < 0 || euc_scalar_compare(x, upper) > 0 ||
             (characters && !euc_scalar_character(x)))) result.error = "argument is outside the scalar type";
    else if ((op == EUC_SCALAR_MIN || op == EUC_SCALAR_MAX) &&
        (euc_scalar_compare(y, lower) < 0 || euc_scalar_compare(y, upper) > 0 ||
         (characters && !euc_scalar_character(y)))) result.error = "second argument is outside the scalar type";
    if (result.error) return result;
    if (op == EUC_SCALAR_MIN || op == EUC_SCALAR_MAX) {
        int order = euc_scalar_compare(x, y);
        if ((op == EUC_SCALAR_MIN && order > 0) || (op == EUC_SCALAR_MAX && order < 0)) result.value = y;
    } else if (op == EUC_SCALAR_ORD) {
        result.value.negative = false;
        if (characters) result.value.magnitude = euc_scalar_char_rank(x.magnitude) - euc_scalar_char_rank(lower.magnitude);
        else if (x.negative) result.value.magnitude = lower.magnitude - x.magnitude;
        else if (!lower.negative) result.value.magnitude = x.magnitude - lower.magnitude;
        else {
            result.value.magnitude = x.magnitude + lower.magnitude;
            if (result.value.magnitude < x.magnitude) result.error = "ordinal exceeds the 64-bit target range";
        }
    } else if (ordinal) {
        if (x.negative) { result.error = "ordinal must not be negative"; return result; }
        EucScalarWord base = lower;
        if (characters) base.magnitude = euc_scalar_char_rank(base.magnitude);
        if (base.negative && x.magnitude < base.magnitude)
            result.value = (EucScalarWord){base.magnitude - x.magnitude, true};
        else if (base.negative) result.value = (EucScalarWord){x.magnitude - base.magnitude, false};
        else {
            result.value = (EucScalarWord){base.magnitude + x.magnitude, false};
            if (result.value.magnitude < x.magnitude) result.error = "ordinal is outside the scalar type";
        }
        if (characters) {
            uint64_t rank = result.value.magnitude;
            if (rank > UINT64_C(0x10f7ff)) result.error = "ordinal is outside the scalar type";
            else if (rank >= UINT64_C(0xd800)) result.value.magnitude += UINT64_C(0x800);
        }
        if (euc_scalar_compare(result.value, upper) > 0) result.error = "ordinal is outside the scalar type";
    } else {
        bool next = op == EUC_SCALAR_SUCC;
        if (euc_scalar_compare(x, next ? upper : lower) == 0) {
            result.error = next ? "successor is outside the scalar type" : "predecessor is outside the scalar type";
            return result;
        }
        if (x.negative) {
            if (next) { result.value.magnitude--; result.value.negative = result.value.magnitude != 0; }
            else result.value.magnitude++;
        } else if (next) result.value.magnitude++;
        else if (x.magnitude) result.value.magnitude--;
        else result.value = (EucScalarWord){1, true};
        if (characters && result.value.magnitude == (next ? UINT64_C(0xd800) : UINT64_C(0xdfff)))
            result.value.magnitude = next ? UINT64_C(0xe000) : UINT64_C(0xd7ff);
    }
    return result;
}

#endif
