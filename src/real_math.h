#ifndef EUCLID_REAL_MATH_H
#define EUCLID_REAL_MATH_H

#include "semantic.h"
#include <string.h>

typedef struct RealMathOperation {
    const char *name, *native;
    unsigned arguments;
    bool location, is_unsigned;
} RealMathOperation;

static inline const RealMathOperation *real_math_operation(const Symbol *symbol)
{
    static const RealMathOperation operations[] = {
        {"ToReal", "", 1, false, false},
        {"ToSigned", "euc_real_to_signed", 1, true, false},
        {"ToUnsigned", "euc_real_to_unsigned", 1, true, true},
        {"Abs", "fabs", 1, false, false},
        {"Sqrt", "sqrt", 1, false, false},
        {"Exp", "exp", 1, false, false},
        {"Log", "log", 1, false, false},
        {"Log10", "log10", 1, false, false},
        {"Sin", "sin", 1, false, false},
        {"Cos", "cos", 1, false, false},
        {"Tan", "tan", 1, false, false},
        {"Asin", "asin", 1, false, false},
        {"Acos", "acos", 1, false, false},
        {"Atan", "atan", 1, false, false},
        {"Atan2", "atan2", 2, false, false},
        {"Pow", "pow", 2, false, false},
        {"Hypot", "hypot", 2, false, false},
        {"Floor", "floor", 1, false, false},
        {"Ceil", "ceil", 1, false, false},
        {"Round", "round", 1, false, false},
        {"Trunc", "trunc", 1, false, false},
        {"IsNaN", "isnan", 1, false, false},
        {"IsFinite", "isfinite", 1, false, false},
        {"IsInfinite", "isinf", 1, false, false},
    };
    if (!symbol || symbol->standard != STANDARD_REAL_FUNCTION) return NULL;
    for (size_t i = 0; i < sizeof operations / sizeof *operations; i++)
        if (!strcmp(symbol->name, operations[i].name)) return &operations[i];
    return NULL;
}

static inline bool real_math_member(const Symbol *symbol)
{
    return symbol && (symbol->standard == STANDARD_REAL_FUNCTION ||
        symbol->standard == STANDARD_REAL_CONSTANT);
}
#endif
