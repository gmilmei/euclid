#include "scalar_operations.h"
#include <assert.h>
#include <stdio.h>

static EucScalarWord signed_word(int64_t value)
{
    return euc_scalar_word((uint64_t)value, false);
}

static EucScalarWord evaluate(EucScalarOperation op, EucScalarWord x,
    EucScalarWord y, EucScalarWord lower, EucScalarWord upper, bool characters)
{
    EucScalarResult result = euc_scalar_evaluate(op, x, y, lower, upper, characters);
    assert(!result.error);
    return result.value;
}

int main(void)
{
    size_t count = 0;
    for (int64_t lo = -4; lo <= 4; lo++) {
        for (int64_t hi = lo; hi <= 4; hi++) {
            EucScalarWord lower = signed_word(lo), upper = signed_word(hi);
            for (int64_t x = lo; x <= hi; x++) {
                EucScalarWord value = signed_word(x);
                EucScalarWord ordinal = evaluate(EUC_SCALAR_ORD, value, value, lower, upper, false);
                assert(!ordinal.negative && ordinal.magnitude == (uint64_t)(x - lo));
                assert(euc_scalar_compare(value, evaluate(EUC_SCALAR_VAL, ordinal, ordinal, lower, upper, false)) == 0);
                if (x < hi) assert(euc_scalar_compare(evaluate(EUC_SCALAR_SUCC, value, value, lower, upper, false), signed_word(x + 1)) == 0);
                if (x > lo) assert(euc_scalar_compare(evaluate(EUC_SCALAR_PRED, value, value, lower, upper, false), signed_word(x - 1)) == 0);
                for (int64_t y = lo; y <= hi; y++) {
                    assert(euc_scalar_compare(evaluate(EUC_SCALAR_MIN, value, signed_word(y), lower, upper, false), signed_word(x < y ? x : y)) == 0);
                    assert(euc_scalar_compare(evaluate(EUC_SCALAR_MAX, value, signed_word(y), lower, upper, false), signed_word(x > y ? x : y)) == 0);
                    count++;
                }
            }
        }
    }
    EucScalarWord low = signed_word(INT64_MIN), high = signed_word(INT64_MAX), zero = {0};
    assert(evaluate(EUC_SCALAR_ABS, low, zero, zero, zero, false).magnitude == UINT64_C(9223372036854775808));
    EucScalarWord largest = evaluate(EUC_SCALAR_ORD, high, zero, low, high, false);
    assert(largest.magnitude == UINT64_MAX && !largest.negative);
    assert(euc_scalar_compare(evaluate(EUC_SCALAR_VAL, largest, zero, low, high, false), high) == 0);
    assert(euc_scalar_evaluate(EUC_SCALAR_SUCC, high, zero, low, high, false).error);
    assert(euc_scalar_evaluate(EUC_SCALAR_PRED, low, zero, low, high, false).error);
    assert(euc_scalar_evaluate(EUC_SCALAR_VAL, zero, zero, high, low, false).error);
    const uint64_t characters[] = {0, 65, 0xd7fe, 0xd7ff, 0xe000, 0xe001, 0x10ffff};
    high = (EucScalarWord){UINT64_C(0x10ffff), false};
    for (size_t i = 0; i < sizeof characters / sizeof *characters; i++) {
        EucScalarWord value = {characters[i], false};
        EucScalarWord ordinal = evaluate(EUC_SCALAR_ORD, value, zero, zero, high, true);
        assert(euc_scalar_compare(value, evaluate(EUC_SCALAR_VAL, ordinal, zero, zero, high, true)) == 0);
        if (i && characters[i] < high.magnitude) {
            EucScalarWord next = evaluate(EUC_SCALAR_SUCC, value, zero, zero, high, true);
            assert(euc_scalar_compare(value, evaluate(EUC_SCALAR_PRED, next, zero, zero, high, true)) == 0);
        }
    }
    assert(euc_scalar_evaluate(EUC_SCALAR_VAL, (EucScalarWord){0x10f800, false}, zero, zero, high, true).error);
    printf("%zu scalar domain pairs and scalar boundary properties passed\n", count);
    return 0;
}
