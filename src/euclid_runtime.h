#ifndef EUCLID_RUNTIME_H
#define EUCLID_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>
#include "utf8.h"
#include "scalar_operations.h"

/* Generated C selects this once for all optional language checks. */
#ifndef EUC_CHECKS
#define EUC_CHECKS 1
#endif

/* Fixed declarations register their native storage only in converter-enabled
 * programs. Types and functions are supplied by collection_runtime.h before
 * expansion in generated routines. Ordinary programs keep no region index. */
#if defined(EUC_POINTER_CONVERTERS) && EUC_POINTER_CONVERTERS
#define EUC_EXTERNAL_REGION(name, address, size, ...) do { \
    static EucExternalRegion name; \
    euc_pointer_register_external(&name, address, size, __VA_ARGS__); \
} while (0)
#else
#define EUC_EXTERNAL_REGION(name, address, size, ...) ((void)0)
#endif

#define EUC_LOCATION const char *file, size_t line, size_t column
#define EUC_HERE file, line, column

static inline void euc_fail(EUC_LOCATION, const char *message)
{
    fprintf(stderr, "%s:%zu:%zu: error: %s\n", file, line, column, message);
    exit(EXIT_FAILURE);
}

static inline EucScalarWord euc_scalar_call(EucScalarOperation operation,
    EucScalarWord x, EucScalarWord y, EucScalarWord lower, EucScalarWord upper,
    bool characters, const char *name, bool checked, EUC_LOCATION)
{
    EucScalarResult result = euc_scalar_evaluate(operation, x, y, lower, upper, characters);
    if (EUC_CHECKS && checked && result.error) {
        fprintf(stderr, "%s:%zu:%zu: error: standard function '%s': %s\n", file, line, column, name, result.error);
        exit(EXIT_FAILURE);
    }
    return result.value;
}

static inline int64_t euc_scalar_signed(EucScalarWord value)
{
    uint64_t raw = euc_scalar_raw(value);
    int64_t result;
    memcpy(&result, &raw, sizeof result);
    return result;
}

#define euc_check_fail(...) do { if (EUC_CHECKS) euc_fail(__VA_ARGS__); } while (0)

/* Local opaque declarations are generative. Values snapshot the key instead
 * of retaining an address into a possibly repeated declaration's activation. */
static inline uint64_t euc_definition_identity(EUC_LOCATION)
{
    static uint64_t last;
    if (last == UINT64_MAX) euc_fail(EUC_HERE, "module definition identity space exhausted");
    return ++last;
}

static inline void euc_definition_mismatch(EUC_LOCATION, const char *type,
                                            const char *declaration_file, size_t declaration_line,
                                            size_t declaration_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: local module type '%s' belongs to a different declaration execution\n",
        file, line, column, type);
    fprintf(stderr, "%s:%zu:%zu: note: local module type is declared here\n",
        declaration_file, declaration_line, declaration_column);
    exit(EXIT_FAILURE);
}

/* Signed native words arrive modulo 2^64. Decode their magnitude without a
 * narrowing cast or negating INT64_MIN. Unsigned values retain all 64 bits. */
static inline void euc_diagnostic_integer(uint64_t value, bool is_unsigned)
{
    if (!is_unsigned && value > INT64_MAX) {
        fputc('-', stderr);
        value = UINT64_C(0) - value;
    }
    fprintf(stderr, "%" PRIu64, value);
}

static inline void euc_subrange_fail(EUC_LOCATION, uint64_t value, bool value_unsigned,
    uint64_t lower, bool lower_unsigned, uint64_t upper, bool upper_unsigned)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: value is outside the destination subrange (value ", file, line, column);
    euc_diagnostic_integer(value, value_unsigned);
    fputs(", range ", stderr);
    euc_diagnostic_integer(lower, lower_unsigned);
    fputs(" .. ", stderr);
    euc_diagnostic_integer(upper, upper_unsigned);
    fputs(")\n", stderr);
    exit(EXIT_FAILURE);
}

static inline void euc_subrange_mismatch(EUC_LOCATION, const char *parameter,
    const char *bound, uint64_t actual, bool actual_unsigned, uint64_t expected, bool expected_unsigned,
    const char *declaration_file, size_t declaration_line,
    size_t declaration_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: reference parameter subrange bounds do not match for '%s' (%s bound: actual ",
        file, line, column, parameter, bound);
    euc_diagnostic_integer(actual, actual_unsigned);
    fputs(", expected ", stderr);
    euc_diagnostic_integer(expected, expected_unsigned);
    fputs(")\n", stderr);
    fprintf(stderr, "%s:%zu:%zu: note: reference parameter is declared here\n",
        declaration_file, declaration_line, declaration_column);
    exit(EXIT_FAILURE);
}

typedef struct EucInvariant {
    void (*check)(void *, EUC_LOCATION, const char *);
    void *instance;
} EucInvariant;

static inline void euc_invariant_check(EucInvariant invariant, EUC_LOCATION)
{
    if (!EUC_CHECKS) return;
    if (invariant.check) invariant.check(invariant.instance, EUC_HERE, "after assignment");
}

/* A binding borrows its source check and may add the exporting module's
 * invariant. Contexts live in module frames, just like the borrowed storage. */
typedef struct EucInvariantBinding {
    EucInvariant source, owner;
} EucInvariantBinding;

static inline void euc_invariant_binding_check(void *context, EUC_LOCATION, const char *phase);

static inline bool euc_invariant_contains(EucInvariant invariant, EucInvariant member)
{
    if (invariant.check == member.check && invariant.instance == member.instance) return true;
    if (invariant.check != euc_invariant_binding_check) return false;
    EucInvariantBinding *binding = invariant.instance;
    return euc_invariant_contains(binding->source, member) || euc_invariant_contains(binding->owner, member);
}

/* Owner paths can share subtrees. Suppress each concrete check already
 * present in an earlier path, while keeping distinct receiver instances. */
static inline void euc_invariant_check_filtered(EucInvariant invariant, EucInvariant own,
                                                EucInvariant seen, EUC_LOCATION, const char *phase)
{
    if (!EUC_CHECKS || !invariant.check || euc_invariant_contains(seen, invariant)) return;
    if (invariant.check == euc_invariant_binding_check) {
        EucInvariantBinding *binding = invariant.instance;
        euc_invariant_check_filtered(binding->source, own, seen, EUC_HERE, phase);
        EucInvariantBinding previous = {.source = seen, .owner = binding->source};
        euc_invariant_check_filtered(binding->owner, own,
            (EucInvariant){euc_invariant_binding_check, &previous}, EUC_HERE, phase);
    } else if (invariant.check != own.check || invariant.instance != own.instance)
        invariant.check(invariant.instance, EUC_HERE, phase);
}

static inline void euc_invariant_binding_check(void *context, EUC_LOCATION, const char *phase)
{
    euc_invariant_check_filtered((EucInvariant){euc_invariant_binding_check, context},
        (EucInvariant){0}, (EucInvariant){0}, EUC_HERE, phase);
}

static inline void euc_invariant_check_except(EucInvariant invariant, EucInvariant own, EUC_LOCATION)
{
    euc_invariant_check_filtered(invariant, own, (EucInvariant){0}, EUC_HERE, "after assignment");
}

static inline void euc_invariant_fail(EUC_LOCATION, const char *module, const char *phase,
                                      const char *invariant_file,
                                      size_t invariant_line, size_t invariant_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: module invariant '%s' failed %s\n", file, line, column, module, phase);
    fprintf(stderr, "%s:%zu:%zu: note: invariant is declared here\n",
            invariant_file, invariant_line, invariant_column);
    exit(EXIT_FAILURE);
}
static inline void euc_array_assignment_fail(EUC_LOCATION,
                                              const char *destination_file,
                                              size_t destination_line, size_t destination_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: array assignment requires identical runtime index bounds\n",
            file, line, column);
    fprintf(stderr, "%s:%zu:%zu: note: destination array is declared here\n",
            destination_file, destination_line, destination_column);
    exit(EXIT_FAILURE);
}

static inline void euc_array_argument_fail(EUC_LOCATION,
                                            const char *formal_file, size_t formal_line, size_t formal_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: array argument requires identical runtime index bounds\n", file, line, column);
    fprintf(stderr, "%s:%zu:%zu: note: array parameter is declared here\n", formal_file, formal_line, formal_column);
    exit(EXIT_FAILURE);
}

static inline void euc_array_comparison_fail(const char *file, size_t line, size_t column,
                                             const char *left_file, size_t left_line, size_t left_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: array comparison requires identical runtime index bounds\n", file, line, column);
    fprintf(stderr, "%s:%zu:%zu: note: left array is declared here\n", left_file, left_line, left_column);
    exit(EXIT_FAILURE);
}

static inline void euc_record_field_fail(const char *file, size_t line, size_t column,
                                          const char *message, const char *field,
                                          const char *declaration_file, size_t declaration_line,
                                          size_t declaration_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: %s '%s'\n", file, line, column, message, field);
    fprintf(stderr, "%s:%zu:%zu: note: record field is declared here\n",
            declaration_file, declaration_line, declaration_column);
    exit(EXIT_FAILURE);
}

typedef struct EucMemoryBlock {
    struct EucMemoryBlock *next;
    void (*release)(struct EucMemoryBlock *);
    max_align_t alignment;
} EucMemoryBlock;

/* Reference origins describe language containment, not storage ownership. */
typedef struct EucReferenceOrigin {
    uint64_t collection;
    const struct EucReferenceOrigin *parent;
} EucReferenceOrigin;

typedef struct EucMemoryScope {
    EucMemoryBlock *blocks;
    EucReferenceOrigin reference_origin;
} EucMemoryScope;

static inline EucReferenceOrigin euc_reference_origin(const EucMemoryScope *scope)
{
    return scope ? scope->reference_origin : (EucReferenceOrigin){0};
}

static inline uint64_t euc_reference_collection(const EucMemoryScope *scope)
{
    return euc_reference_origin(scope).collection;
}

static inline bool euc_reference_contains(EucReferenceOrigin origin, uint64_t collection)
{
    for (const EucReferenceOrigin *part = &origin; part; part = part->parent)
        if (part->collection && part->collection == collection) return true;
    return false;
}

typedef struct EucArrayDimension {
    uint64_t lower, upper;
    size_t length, count;
} EucArrayDimension;

/* A module snapshot preserves existing interior bindings. The compiler lists
 * the frame and every separately allocated payload; external pointers stay
 * unchanged. This table exists only while constructing the snapshot. */
typedef struct EucModuleRelocation {
    const void *source;
    void *target;
    size_t size;
} EucModuleRelocation;

static inline void *euc_module_relocate(const void *pointer,
                                       const EucModuleRelocation *map, size_t count)
{
    if (!pointer) return NULL;
    uintptr_t address = (uintptr_t)pointer;
    for (size_t i = 0; i < count; i++) {
        uintptr_t base = (uintptr_t)map[i].source;
        if (address >= base && address - base < map[i].size)
            return (unsigned char *)map[i].target + (address - base);
    }
    return (void *)pointer;
}

/* A complete value can contain runtime-sized arrays of owned frames. Keep
 * every payload range until cloning is complete, then relocate references. */
typedef struct EucModuleRelocations {
    EucModuleRelocation *items;
    size_t count, capacity;
} EucModuleRelocations;

static inline void euc_module_relocations_append(EucModuleRelocations *table,
    const EucModuleRelocation *items, size_t count, EUC_LOCATION)
{
    if (count > (size_t)PTRDIFF_MAX / sizeof(*items) - table->count)
        euc_fail(EUC_HERE, "module relocation table exceeds native storage");
    size_t required = table->count + count;
    if (required > table->capacity) {
        size_t capacity = table->capacity ? table->capacity : 16;
        while (capacity < required) {
            if (capacity > (size_t)PTRDIFF_MAX / sizeof(*items) / 2) { capacity = required; break; }
            capacity *= 2;
        }
        EucModuleRelocation *grown = realloc(table->items, capacity * sizeof(*items));
        if (!grown) euc_fail(EUC_HERE, "out of memory while relocating a module value");
        table->items = grown;
        table->capacity = capacity;
    }
    if (count) memcpy(table->items + table->count, items, count * sizeof(*items));
    table->count = required;
}

static inline size_t euc_array_count(size_t length, size_t stride,
                                    size_t element_size, EUC_LOCATION)
{
    if (stride && length > (size_t)PTRDIFF_MAX / element_size / stride)
        euc_fail(EUC_HERE, "array dimensions are too large for native storage");
    return length * stride;
}

static inline void euc_memory_restore(EucMemoryScope *scope, EucMemoryBlock *checkpoint)
{
    while (scope->blocks != checkpoint) {
        EucMemoryBlock *block = scope->blocks;
        scope->blocks = block->next;
        if (block->release) block->release(block);
        free(block);
    }
}

static inline void euc_memory_release(EucMemoryScope *scope)
{
    euc_memory_restore(scope, NULL);
}

static inline size_t euc_array_length(uint64_t lower, bool lower_negative,
                                     uint64_t upper, bool upper_negative,
                                     bool characters, size_t element_size, EUC_LOCATION)
{
    if ((!lower_negative && upper_negative) ||
        (lower_negative == upper_negative && lower > upper)) return 0;
    if (lower_negative && !upper_negative && upper >= lower)
        euc_fail(EUC_HERE, "array index range is too large for native storage");
    uint64_t distance = upper - lower;
    if (characters && lower <= UINT64_C(0xd7ff) && upper >= UINT64_C(0xe000))
        distance -= UINT64_C(2048);
    if (distance == UINT64_MAX || distance + 1 > (uint64_t)PTRDIFF_MAX / element_size)
        euc_fail(EUC_HERE, "array index range is too large for native storage");
    return (size_t)(distance + 1);
}

static inline void *euc_array_allocate_mode(EucMemoryScope *scope, size_t count,
                                            size_t element_size, size_t fields, EUC_LOCATION)
{
    size_t physical = count ? count : 1;
    if (fields > ((size_t)PTRDIFF_MAX - element_size) / sizeof(bool))
        euc_fail(EUC_HERE, "array initialization state is too large for native storage");
    size_t stride = element_size + fields * sizeof(bool);
    if (physical > ((size_t)PTRDIFF_MAX - sizeof(EucMemoryBlock)) / stride)
        euc_fail(EUC_HERE, "array allocation is too large for native storage");
    EucMemoryBlock *block = calloc(1, sizeof(*block) + physical * stride);
    if (!block) euc_fail(EUC_HERE, "out of memory while allocating an array");
    block->next = scope->blocks;
    scope->blocks = block;
    return block + 1;
}

static inline void *euc_array_allocate_fields(EucMemoryScope *scope, size_t count,
                                              size_t element_size, size_t fields,
                                              EUC_LOCATION)
{
    return euc_array_allocate_mode(scope, count, element_size, fields, EUC_HERE);
}

static inline void *euc_array_allocate(EucMemoryScope *scope, size_t count,
                                       size_t element_size, EUC_LOCATION)
{
    return euc_array_allocate_mode(scope, count, element_size, true, EUC_HERE);
}

static inline void *euc_array_value_allocate(EucMemoryScope *scope, size_t count,
                                             size_t element_size, EUC_LOCATION)
{
    /* Empty snapshots have no element whose full layout needs storage. */
    return euc_array_allocate_mode(scope, count, count ? element_size : 1, false, EUC_HERE);
}

/* Each object owns its ancestry metadata. Releasing an outer allocation
 * cannot leave dangling origin links in a surviving inner object. */
static inline EucReferenceOrigin euc_reference_extend(EucMemoryScope *scope,
    uint64_t collection, EucReferenceOrigin parent, EUC_LOCATION)
{
    if (!EUC_CHECKS) return (EucReferenceOrigin){0};
    size_t count = 0;
    for (const EucReferenceOrigin *part = &parent; part && part->collection; part = part->parent) {
        if (count == SIZE_MAX) euc_fail(EUC_HERE, "reference ancestry exceeds the native domain");
        count++;
    }
    EucReferenceOrigin *saved = count ?
        euc_array_value_allocate(scope, count, sizeof(*saved), EUC_HERE) : NULL;
    const EucReferenceOrigin *part = &parent;
    for (size_t i = 0; i < count; i++, part = part->parent)
        saved[i] = (EucReferenceOrigin){part->collection, i + 1 < count ? &saved[i + 1] : NULL};
    return (EucReferenceOrigin){collection, saved};
}

/* A freeze table preserves shared captured values and exists only while
 * closing an environment. Copies belong to the returned value's scope. */
typedef struct EucModuleFreezeEntry {
    const void *source;
    void *copy;
    size_t layout;
    struct EucModuleFreezeEntry *next;
} EucModuleFreezeEntry;

typedef struct EucModuleFreeze {
    EucMemoryScope scratch;
    EucModuleFreezeEntry *entries;
} EucModuleFreeze;

static inline void *euc_module_freeze_find(EucModuleFreeze *freeze,
                                          const void *source, size_t layout)
{
    for (EucModuleFreezeEntry *entry = freeze->entries; entry; entry = entry->next)
        if (entry->source == source && entry->layout == layout) return entry->copy;
    return NULL;
}

static inline void euc_module_freeze_remember(EucModuleFreeze *freeze,
                                              const void *source, void *copy,
                                              size_t layout, EUC_LOCATION)
{
    EucModuleFreezeEntry *entry = euc_array_value_allocate(&freeze->scratch, 1, sizeof(*entry), EUC_HERE);
    *entry = (EucModuleFreezeEntry){source, copy, layout, freeze->entries};
    freeze->entries = entry;
}

static inline void *euc_array_allocate_fields_aligned(EucMemoryScope *scope,
    size_t count, size_t element_size, size_t fields, size_t alignment, EUC_LOCATION)
{
    if (!alignment || (alignment & (alignment - 1)) || alignment > (size_t)PTRDIFF_MAX)
        euc_fail(EUC_HERE, "record alignment must be a positive power of two in the native domain");
    if (element_size > (size_t)PTRDIFF_MAX) euc_fail(EUC_HERE, "record size exceeds the native domain");
    if (alignment <= _Alignof(max_align_t) && (element_size || fields))
        return euc_array_allocate_fields(scope, count, element_size, fields, EUC_HERE);
    size_t physical = count ? count : 1;
    if (fields > ((size_t)PTRDIFF_MAX - element_size) / sizeof(bool) ||
        (element_size + fields * sizeof(bool) &&
         physical > ((size_t)PTRDIFF_MAX - (alignment - 1)) / (element_size + fields * sizeof(bool))))
        euc_fail(EUC_HERE, "aligned record allocation exceeds the native domain");
    size_t bytes = physical * (element_size + fields * sizeof(bool));
    size_t allocated = bytes + alignment - 1;
    void *storage = euc_array_value_allocate(scope, 1, allocated ? allocated : 1, EUC_HERE);
    uintptr_t address = (uintptr_t)storage;
    size_t padding = (size_t)(((uintptr_t)0 - address) & (alignment - 1));
    return (unsigned char *)storage + padding;
}

static inline bool *euc_array_flags(void *data, size_t count, size_t element_size)
{
    return (bool *)((unsigned char *)data + (count ? count : 1) * element_size);
}

static inline void euc_overflow(EUC_LOCATION)
{
    euc_fail(EUC_HERE, "integer arithmetic exceeds the runtime type's range");
}
static inline int64_t euc_to_signed(uint64_t value, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (value > INT64_MAX)) euc_fail(EUC_HERE, "value is outside the signed runtime range");
    return (int64_t)value;
}
static inline uint64_t euc_to_unsigned(int64_t value, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (value < 0)) euc_fail(EUC_HERE, "value is outside the unsigned runtime range");
    return (uint64_t)value;
}
static inline int64_t euc_add_signed(int64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b))) euc_overflow(EUC_HERE);
    return (EUC_CHECKS && checked) ? a + b : (int64_t)((uint64_t)a + (uint64_t)b);
}
static inline int64_t euc_subtract_signed(int64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && ((b > 0 && a < INT64_MIN + b) || (b < 0 && a > INT64_MAX + b))) euc_overflow(EUC_HERE);
    return (EUC_CHECKS && checked) ? a - b : (int64_t)((uint64_t)a - (uint64_t)b);
}
static inline int64_t euc_multiply_signed(int64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (a > 0)) {
        if ((b > 0 && a > INT64_MAX / b) || (b < 0 && b < INT64_MIN / a)) euc_overflow(EUC_HERE);
    } else if (EUC_CHECKS && checked && (a < 0)) {
        if ((b > 0 && a < INT64_MIN / b) || (b < 0 && a < INT64_MAX / b)) euc_overflow(EUC_HERE);
    }
    return (EUC_CHECKS && checked) ? a * b : (int64_t)((uint64_t)a * (uint64_t)b);
}
static inline int64_t euc_divide_signed(int64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (!b)) euc_fail(EUC_HERE, "division by zero");
    if (EUC_CHECKS && checked && (a == INT64_MIN && b == -1)) euc_overflow(EUC_HERE);
    return a / b;
}
static inline int64_t euc_modulo_signed(int64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (!b)) euc_fail(EUC_HERE, "division by zero");
    if (a == INT64_MIN && b == -1) return 0;
    return a % b;
}
static inline int64_t euc_negate_signed(int64_t a, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (a == INT64_MIN)) euc_overflow(EUC_HERE);
    return (EUC_CHECKS && checked) ? -a : (int64_t)(UINT64_C(0) - (uint64_t)a);
}
static inline int64_t euc_negate_unsigned(uint64_t a, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (a > UINT64_C(9223372036854775808))) euc_overflow(EUC_HERE);
    if (!EUC_CHECKS || !checked) return (int64_t)(UINT64_C(0) - a);
    return a == UINT64_C(9223372036854775808) ? INT64_MIN : -(int64_t)a;
}
static inline uint64_t euc_add_unsigned(uint64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (UINT64_MAX - a < b)) euc_overflow(EUC_HERE);
    return a + b;
}
static inline uint64_t euc_subtract_unsigned(uint64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (a < b)) euc_overflow(EUC_HERE);
    return a - b;
}
/* Extended sums and differences constrain the result, not each operand.
 * Unsigned magnitudes also handle INT64_MIN without signed negation. */
static inline uint64_t euc_add_unsigned_signed(uint64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    return b < 0 ? euc_subtract_unsigned(a, UINT64_C(0) - (uint64_t)b, checked, EUC_HERE) :
        euc_add_unsigned(a, (uint64_t)b, checked, EUC_HERE);
}
static inline uint64_t euc_add_signed_unsigned(int64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    return euc_add_unsigned_signed(b, a, checked, EUC_HERE);
}
static inline uint64_t euc_subtract_unsigned_signed(uint64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    return b < 0 ? euc_add_unsigned(a, UINT64_C(0) - (uint64_t)b, checked, EUC_HERE) :
        euc_subtract_unsigned(a, (uint64_t)b, checked, EUC_HERE);
}
static inline uint64_t euc_subtract_signed_unsigned(int64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && a < 0) euc_overflow(EUC_HERE);
    return euc_subtract_unsigned((uint64_t)a, b, checked, EUC_HERE);
}
static inline uint64_t euc_multiply_unsigned(uint64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (b && a > UINT64_MAX / b)) euc_overflow(EUC_HERE);
    return a * b;
}
static inline uint64_t euc_divide_unsigned(uint64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (!b)) euc_fail(EUC_HERE, "division by zero");
    return a / b;
}
static inline uint64_t euc_modulo_unsigned(uint64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && (!b)) euc_fail(EUC_HERE, "division by zero");
    return a % b;
}
/* Mixed products use signed results when the sign is not known statically.
 * Magnitudes keep INT64_MIN and wide unsigned operands out of signed arithmetic. */
static inline uint64_t euc_signed_magnitude(int64_t value)
{
    return value < 0 ? UINT64_C(0) - (uint64_t)value : (uint64_t)value;
}
static inline int64_t euc_signed_result(uint64_t magnitude, bool negative, bool checked, EUC_LOCATION)
{
    if (EUC_CHECKS && checked && magnitude > (negative ? UINT64_C(9223372036854775808) : INT64_MAX))
        euc_overflow(EUC_HERE);
    return (int64_t)(negative ? UINT64_C(0) - magnitude : magnitude);
}
static inline int64_t euc_multiply_unsigned_signed(uint64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    return euc_signed_result(euc_multiply_unsigned(a, euc_signed_magnitude(b), checked, EUC_HERE),
        b < 0, checked, EUC_HERE);
}
static inline int64_t euc_multiply_signed_unsigned(int64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    return euc_multiply_unsigned_signed(b, a, checked, EUC_HERE);
}
static inline int64_t euc_divide_unsigned_signed(uint64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    return euc_signed_result(euc_divide_unsigned(a, euc_signed_magnitude(b), checked, EUC_HERE),
        b < 0, checked, EUC_HERE);
}
static inline int64_t euc_divide_signed_unsigned(int64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    return euc_signed_result(euc_divide_unsigned(euc_signed_magnitude(a), b, checked, EUC_HERE),
        a < 0, checked, EUC_HERE);
}
static inline uint64_t euc_modulo_unsigned_signed(uint64_t a, int64_t b, bool checked, EUC_LOCATION)
{
    return euc_modulo_unsigned(a, euc_signed_magnitude(b), checked, EUC_HERE);
}
static inline int64_t euc_modulo_signed_unsigned(int64_t a, uint64_t b, bool checked, EUC_LOCATION)
{
    return euc_signed_result(euc_modulo_unsigned(euc_signed_magnitude(a), b, checked, EUC_HERE),
        a < 0, checked, EUC_HERE);
}
/* Native scalar values encoded for equality of saved prototype contracts. */
typedef struct EucTypeArgument {
    uint64_t bits;
    bool negative, valid;
} EucTypeArgument;

static inline bool euc_type_argument_equal(EucTypeArgument a, EucTypeArgument b)
{
    return a.bits == b.bits && a.negative == b.negative;
}

static inline int euc_compare_signed(int64_t a, int64_t b) { return (a > b) - (a < b); }
static inline int euc_compare_unsigned(uint64_t a, uint64_t b) { return (a > b) - (a < b); }
static inline int euc_compare_signed_unsigned(int64_t a, uint64_t b)
{
    return a < 0 ? -1 : euc_compare_unsigned((uint64_t)a, b);
}
static inline int euc_compare_unsigned_signed(uint64_t a, int64_t b)
{
    return -euc_compare_signed_unsigned(b, a);
}
static inline int64_t euc_read_signed(int64_t value, bool initialized, EUC_LOCATION)
{
    if (EUC_CHECKS && (!initialized)) euc_fail(EUC_HERE, "read of an uninitialized variable");
    return value;
}
static inline uint64_t euc_read_unsigned(uint64_t value, bool initialized, EUC_LOCATION)
{
    if (EUC_CHECKS && (!initialized)) euc_fail(EUC_HERE, "read of an uninitialized variable");
    return value;
}
static inline bool euc_read_boolean(bool value, bool initialized, EUC_LOCATION)
{
    if (EUC_CHECKS && (!initialized)) euc_fail(EUC_HERE, "read of an uninitialized variable");
    return value;
}
static inline uint32_t euc_read_char(uint32_t value, bool initialized, EUC_LOCATION)
{
    if (EUC_CHECKS && (!initialized)) euc_fail(EUC_HERE, "read of an uninitialized variable");
    return value;
}

#include "real_runtime.h"
#include "io_runtime.h"
#include "file_runtime.h"

#undef EUC_LOCATION
#undef EUC_HERE
#endif
