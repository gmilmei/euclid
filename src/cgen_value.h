#ifndef EUCLID_CGEN_VALUE_H
#define EUCLID_CGEN_VALUE_H

#include "record_model.h"

struct Variable;
struct AggregateStorage;
struct ArrayLayout;
struct RecordLayout;
struct RecordField;
struct TypeValue;
struct Routine;

/* These are compiler views, not descriptors added to generated values.
 * Parameters and layouts describe this evaluation of the type. The shared
 * record definition contains only semantic source information. */
typedef struct ValueTypeInstance {
    ExpressionType semantic;
    const RecordTemplate *definition;
    const struct RecordLayout *record;
    struct ArrayLayout *array;
    const struct TypeValue *parameters;
    bool is_unsigned;
} ValueTypeInstance;

typedef enum ValueReadReason { VALUE_READ, VALUE_RETURN } ValueReadReason;

/* Native places hold one C value, including a fixed set structure. Aggregate
 * places hold existing array/record views. Language simple types stay distinct. */
typedef enum ValuePlaceKind { VALUE_NATIVE, VALUE_AGGREGATE } ValuePlaceKind;

typedef struct ValuePlace {
    ValueTypeInstance type;
    ValuePlaceKind kind;
    union {
        struct Variable *scalar;
        struct AggregateStorage *aggregate;
    } storage;
    struct RecordField *inline_field;
    const struct Routine *owner;
    bool readonly, initialized, has_flags, global;
} ValuePlace;

/* Scalar expressions have already been evaluated and destination-checked.
 * Aggregate operands retain a place so readiness and copies use its flags.
 * Preserve the use site for diagnostics emitted by nested value transfers. */
typedef struct ValueOperand {
    ValuePlace place;
    AstNode *site;
    size_t temporary;
    ConstantValue literal;
    bool is_literal, borrowed;
} ValueOperand;

#endif
