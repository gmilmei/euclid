#ifndef EUCLID_CONSTANTS_H
#define EUCLID_CONSTANTS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef enum ConstantKind {
    CONSTANT_UNKNOWN, CONSTANT_INTEGER, CONSTANT_BOOLEAN, CONSTANT_ERROR,
    CONSTANT_ENUM, CONSTANT_CHAR, CONSTANT_STRING, CONSTANT_SET, CONSTANT_NIL, CONSTANT_REAL
} ConstantKind;

/* UNKNOWN preserves unresolved semantic questions. Classification inspects
 * both operands even when value evaluation short-circuits.
 */
typedef enum ConstantClass {
    CONSTANT_CLASS_UNKNOWN, CONSTANT_CLASS_VARIABLE,
    CONSTANT_CLASS_FIXED, CONSTANT_CLASS_MANIFEST
} ConstantClass;

/* Initial 64-bit target: SignedInt and UnsignedInt share one mathematical
 * value representation. Integer negative zero is normalized away; Real
 * separately preserves its double value, including signed zero.
 * UNKNOWN includes valid expressions requiring runtime or later analysis.
 */
typedef struct ConstantValue {
    ConstantKind kind;
    uint64_t magnitude;
    bool negative;
    bool boolean;
    double real;
    struct AstNode *pointer_type; /* Type provenance of a nil pointer constant. */
    struct AstNode *enum_type;     /* Borrowed enum identity; magnitude is ordinal. */
    const char *string_text;       /* Borrowed AST literal, decoded on comparison. */
    size_t string_length;
    struct AstNode *array_value;   /* Borrowed initializer; kind remains UNKNOWN. */
    struct AstNode *record_value_type; /* Borrowed original record type and tag. */
    struct ConstantSet *set;      /* Borrowed immutable AST-owned words. */
    unsigned array_grouping;       /* Consumed singleton grouping layers. */
} ConstantValue;

/* Keep superseded cache payloads alive while other constant caches borrow
 * them. Each allocating AST node owns its chain until its context ends. */
typedef struct ConstantSet {
    struct ConstantSet *next;
    struct AstNode *type;
    size_t bits;
    uint64_t words[];
} ConstantSet;

/* Array and record initializer references retain UNKNOWN kind so consumers
 * cannot mistake an aggregate for a scalar value. They support further
 * selection without allocating aggregate data. Their AST and contextual
 * grouping must remain valid for the lifetime of the constant cache.
 * For Char, magnitude is the Unicode scalar. For String, magnitude is the
 * decoded character count; string_length includes quotes and counts bytes.
 * String payloads and enum identities remain valid while their AST lives.
 * Record provenance retains instantiated type syntax through aliases and
 * projections, including the actual tag of a value stored through any.
 */

struct AstNode;
struct Diagnostics;
/* Call after name resolution. Results, including unknown values, are cached
 * in the AST; bindings must remain stable for the lifetime of that cache.
 */
ConstantValue constant_evaluate(struct AstNode *node,
                                struct Diagnostics *diagnostics);
ConstantClass constant_classify(struct AstNode *node,
                                struct Diagnostics *diagnostics);
/* Isolate provisional self-measure assumptions from the ordinary cache. */
ConstantClass constant_classify_for_type(struct AstNode *node,
    struct Diagnostics *diagnostics, struct AstNode *type);
/* Manifest converter signatures may fold arguments without evaluating a receiver. */
bool constant_converter_manifest(struct AstNode *call, struct Diagnostics *diagnostics);
/* Resolve a nonparameterized array shape without evaluating its value. */
struct AstNode *constant_array_type(struct AstNode *node);
struct AstNode *constant_module_type(struct AstNode *node);
struct AstNode *constant_array_initializer(struct AstNode *node);
struct AstNode *constant_array_index_type(struct AstNode *array);
ConstantValue constant_type_measure(struct AstNode *receiver, bool alignment,
                                   struct Diagnostics *diagnostics);
ConstantClass constant_type_class(struct AstNode *syntax, struct Diagnostics *diagnostics);
struct AstNode *constant_measure_receiver(struct AstNode *node);
struct AstNode *constant_variant_arm(struct AstNode *variant, ConstantValue tag,
                                    struct Diagnostics *diagnostics);
bool constant_equal(ConstantValue a, ConstantValue b);
bool constant_compare(ConstantValue a, ConstantValue b, int *comparison);
ConstantValue constant_literal(struct AstNode *node, struct Diagnostics *diagnostics);
bool constant_string_compare(ConstantValue a, ConstantValue b, int *comparison);
/* Iterate a validated literal-backed String; initialize offset to zero. */
bool constant_string_next(ConstantValue value, size_t *offset, uint32_t *scalar);

#endif
