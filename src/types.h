#ifndef EUCLID_TYPES_H
#define EUCLID_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct AstNode;

typedef enum TypeKind {
    TYPE_UNKNOWN, TYPE_ERROR, TYPE_INTEGER, TYPE_BOOLEAN, TYPE_CHAR,
    TYPE_ENUM, TYPE_ARRAY, TYPE_RECORD, TYPE_OTHER, TYPE_VOID, TYPE_SET, TYPE_POINTER, TYPE_COLLECTION, TYPE_STORAGE_UNIT, TYPE_REAL
} TypeKind;

typedef struct ExpressionType {
    TypeKind kind;
    struct AstNode *identity; /* Enumeration identity or aggregate shape through aliases. */
    struct AstNode *collection; /* Pointer collection designator in this type use. */
    struct AstNode *range;    /* Declared subrange; arithmetic drops this constraint. */
    bool denotes_type;
} ExpressionType;

/* Native storage for concrete scalar types on the initial target. */
static inline size_t scalar_storage_size(ExpressionType type)
{
    return type.kind == TYPE_REAL ? sizeof(double) : type.kind == TYPE_STORAGE_UNIT ? 1 : type.kind == TYPE_BOOLEAN ? sizeof(bool) : type.kind == TYPE_CHAR ? sizeof(uint32_t) :
        type.kind == TYPE_ENUM || (type.kind == TYPE_INTEGER && type.range) ? sizeof(uint64_t) : 0;
}

static inline size_t scalar_storage_alignment(ExpressionType type)
{
    return type.kind == TYPE_REAL ? _Alignof(double) : type.kind == TYPE_STORAGE_UNIT ? _Alignof(unsigned char) :
        type.kind == TYPE_BOOLEAN ? _Alignof(bool) : type.kind == TYPE_CHAR ? _Alignof(uint32_t) :
        type.kind == TYPE_ENUM || (type.kind == TYPE_INTEGER && type.range) ? _Alignof(uint64_t) : 0;
}

typedef enum ScalarTypeEquality {
    SCALAR_TYPES_UNKNOWN, SCALAR_TYPES_EQUAL, SCALAR_TYPES_DIFFERENT
} ScalarTypeEquality;

const char *expression_type_name(ExpressionType type);

#endif
