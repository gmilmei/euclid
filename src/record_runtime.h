#ifndef EUCLID_RECORD_RUNTIME_H
#define EUCLID_RECORD_RUNTIME_H

#ifndef EUC_POINTER_CONVERTERS
#define EUC_POINTER_CONVERTERS 0
#endif

#include "euclid_runtime.h"
#include "machine_layout.h"
#include "native_storage.h"
#include "set_runtime.h"

#define EUC_RECORD_LOCATION const char *file, size_t line, size_t column
#define EUC_RECORD_HERE file, line, column

typedef struct EucObject *EucPointer;
typedef struct EucRecordType EucRecordType;
typedef struct EucRecordField EucRecordField;
typedef struct EucRecordAlternative EucRecordAlternative;
typedef struct EucRecordNativeOperations EucRecordNativeOperations;
struct EucReferenceTransfer;

#if EUC_POINTER_CONVERTERS
typedef struct EucPointerCodec {
    uint64_t (*encode)(uint64_t, EucPointer, bool, EUC_RECORD_LOCATION);
    EucPointer (*decode)(const EucRecordType *, uint64_t, EUC_RECORD_LOCATION);
} EucPointerCodec;
#define EUC_REPRESENTATION_REFERENCE .representation_view = true,
#define EUC_REPRESENTATION_VIEW(value) .representation_view = (value).representation_view,
#define EUC_POINTER_METADATA .pointer_codec = euc_pointer_operations(), .contains_pointers = true,
#define EUC_POINTER_COLLECTION(type, instance) ((type).pointer_collection = (instance))
#else
#define EUC_REPRESENTATION_REFERENCE
#define EUC_REPRESENTATION_VIEW(value)
#define EUC_POINTER_METADATA
#define EUC_POINTER_COLLECTION(type, instance) ((type).pointer_collection = (instance))
#endif

typedef struct EucRecordLocation {
    const char *file;
    size_t line, column;
} EucRecordLocation;

typedef enum EucRecordKind {
    EUC_RECORD_INTEGER, EUC_RECORD_BOOLEAN, EUC_RECORD_CHAR,
    EUC_RECORD_ENUM, EUC_RECORD_ARRAY, EUC_RECORD_STRUCTURE, EUC_RECORD_SET, EUC_RECORD_POINTER, EUC_RECORD_NATIVE, EUC_RECORD_STORAGE, EUC_RECORD_REAL
} EucRecordKind;

/* Definitions, symbols, names and source locations have static lifetime.
 * Definition strings describe expanded basic symbols, without the values
 * of extended parameters. Exported identities are supplied separately. */
typedef struct EucRecordDefinition {
    EucRecordKind kind;
    const char *symbols;
    const void *identity;
    EucRecordLocation location;
} EucRecordDefinition;

typedef struct EucRecordOrdinal {
    uint64_t magnitude;
    bool negative;
} EucRecordOrdinal;

typedef struct EucRecordConstant {
    const EucRecordType *type;
    const void *data;
} EucRecordConstant;

typedef struct EucRecordArgument {
    EucRecordConstant value;
    bool valid;
} EucRecordArgument;

typedef struct EucRecordValue {
    const EucRecordType *type;
    void *data;
    bool *flags;
    const EucRecordField *field;
    EucMemoryScope *owner;
    EucInvariant write_hook;
    bool readonly, initialized;
#if EUC_POINTER_CONVERTERS
    bool representation_view;
#endif
    size_t bit_offset, bit_width;
} EucRecordValue;

/* A complete aggregate copy shares one relocation session across all native
 * leaves. Native adapters may defer binding relocation until every target
 * has been registered. Scratch allocations never become language owners. */
typedef struct EucRecordCopyContext {
    EucMemoryScope scratch;
    void *state;
    void (*finish)(void *, EUC_RECORD_LOCATION);
    bool snapshot, checked;
} EucRecordCopyContext;

typedef struct EucRecordModuleRelocation {
    void *frame;
    EucMemoryScope *owner;
    void (*relocate)(void *, EucMemoryScope *, const EucModuleRelocations *, EUC_RECORD_LOCATION);
    struct EucRecordModuleRelocation *next;
} EucRecordModuleRelocation;

typedef struct EucRecordModuleCopy {
    EucModuleRelocations map;
    EucRecordModuleRelocation *frames;
} EucRecordModuleCopy;

static inline void euc_record_module_copy_finish(void *state, EUC_RECORD_LOCATION)
{
    EucRecordModuleCopy *copy = state;
    for (EucRecordModuleRelocation *frame = copy->frames; frame; frame = frame->next)
        frame->relocate(frame->frame, frame->owner, &copy->map, EUC_RECORD_HERE);
    free(copy->map.items);
}

static inline EucRecordModuleCopy *euc_record_module_copy(EucRecordCopyContext *context,
    EUC_RECORD_LOCATION)
{
    if (context->finish && context->finish != euc_record_module_copy_finish)
        euc_fail(EUC_RECORD_HERE, "incompatible native copy adapters");
    if (!context->state) {
        context->state = euc_array_value_allocate(&context->scratch, 1, sizeof(EucRecordModuleCopy), EUC_RECORD_HERE);
        context->finish = euc_record_module_copy_finish;
    }
    return context->state;
}

static inline void euc_record_module_copy_frame(EucRecordCopyContext *context, void *frame, EucMemoryScope *owner,
    void (*relocate)(void *, EucMemoryScope *, const EucModuleRelocations *, EUC_RECORD_LOCATION), EUC_RECORD_LOCATION)
{
    EucRecordModuleCopy *copy = euc_record_module_copy(context, EUC_RECORD_HERE);
    EucRecordModuleRelocation *entry = euc_array_value_allocate(&context->scratch, 1, sizeof(*entry), EUC_RECORD_HERE);
    *entry = (EucRecordModuleRelocation){frame, owner, relocate, copy->frames};
    copy->frames = entry;
}

typedef struct EucRecordModuleMemory {
    EucMemoryScope *source;
    EucMemoryScope saved;
} EucRecordModuleMemory;

static inline void euc_record_module_memory_release(EucMemoryBlock *block)
{
    EucRecordModuleMemory *memory = (EucRecordModuleMemory *)(block + 1);
    euc_memory_release(memory->source ? memory->source : &memory->saved);
}

/* A variant may overwrite its old inline frame before the value scope ends.
 * Detach its physical allocation scope without dropping language references. */
static inline void euc_record_module_memory_detach(EucMemoryScope *owner, EucMemoryScope *memory)
{
    for (EucMemoryBlock *block = owner->blocks; block; block = block->next) {
        if (block->release != euc_record_module_memory_release) continue;
        EucRecordModuleMemory *entry = (EucRecordModuleMemory *)(block + 1);
        if (entry->source != memory) continue;
        entry->saved = *memory; entry->source = NULL;
        *memory = (EucMemoryScope){0};
        return;
    }
}

/* Every frame keeps a registered scope for allocations made after its
 * construction, including frames whose snapshot payload uses the value owner. */
static inline void euc_record_module_memory(EucMemoryScope *owner, EucMemoryScope *memory,
    EUC_RECORD_LOCATION)
{
    if (!owner) euc_fail(EUC_RECORD_HERE, "native module storage requires an owning value scope");
    EucRecordModuleMemory *entry = euc_array_value_allocate(owner, 1, sizeof(*entry), EUC_RECORD_HERE);
    *entry = (EucRecordModuleMemory){.source = memory};
    owner->blocks->release = euc_record_module_memory_release;
}

/* Native language components keep their own frame representation. Operations
 * have static lifetime and join the surrounding value's existing copy and
 * reference transaction; a snapshot never adopts references by itself. */
typedef struct EucRecordExternalOperations {
    const EucRecordType *(*type)(const EucRecordType *, EucMemoryScope *, EUC_RECORD_LOCATION);
    void (*transfer)(EucRecordValue, EucRecordValue, bool, bool, EUC_RECORD_LOCATION);
} EucRecordExternalOperations;

typedef struct EucRecordMeasureOperations {
    NativeStorage (*apply)(const EucRecordType *, EUC_RECORD_LOCATION);
} EucRecordMeasureOperations;

struct EucRecordNativeOperations {
    /* Non-null only when both adapters use the very same C frame type. */
    const void *abi;
    void (*initialize)(EucRecordValue, EUC_RECORD_LOCATION);
    void (*ready)(EucRecordValue, const char *, EUC_RECORD_LOCATION);
    void (*finalize)(EucRecordValue, EUC_RECORD_LOCATION);
    void (*detach_storage)(EucRecordValue, EUC_RECORD_LOCATION);
    void (*copy)(EucRecordValue, EucRecordValue, EucRecordCopyContext *, EUC_RECORD_LOCATION);
    bool (*equal)(EucRecordValue, EucRecordValue, EUC_RECORD_LOCATION);
    void (*check)(EucRecordValue, EUC_RECORD_LOCATION);
    void (*references)(EucRecordValue, struct EucReferenceTransfer *, bool, bool, EUC_RECORD_LOCATION);
    /* Definition metadata is frozen without constructing a language value. */
    void *(*copy_context)(const void *, EucMemoryScope *, EUC_RECORD_LOCATION);
    bool (*equal_context)(const void *, const void *);
    const EucRecordExternalOperations *external;
    const EucRecordMeasureOperations *measure;
};

static inline bool euc_record_native_abi_equal(const EucRecordNativeOperations *a,
                                               const EucRecordNativeOperations *b)
{
    return a == b || (a && b && a->abi && a->abi == b->abi);
}

struct EucRecordField {
    const char *name;
    const EucRecordType *type;
    const void *constant;
    size_t offset, flag_offset;
    size_t bit_offset, bit_width;
    EucRecordLocation location;
    bool is_constant;
};

struct EucRecordAlternative {
    EucRecordOrdinal lower, upper;
    const EucRecordType *type;
    bool otherwise;
};

struct EucRecordType {
    const EucRecordDefinition *definition;
    uint64_t collection;
    size_t size, alignment, flags;
    bool unsigned_integer, has_range, machine;
    EucRecordOrdinal lower, upper;
    const EucRecordType *index, *element;
    /* Collection inputs use structural slots, independently of payload captures. */
    const EucRecordType *collection_arguments;
    size_t length, stride;
    const EucRecordField *fields;
    size_t field_count;
    const EucRecordConstant *parameters, *environment;
    size_t parameter_count, environment_count;
    /* Public prototype inputs are independent of optimized initializer captures. */
    size_t argument_offset, argument_count, argument_binding_offset;
    const void *variant_family;
    EucRecordConstant variant_tag;
    size_t variant_index;
    const EucRecordAlternative *alternatives;
    size_t alternative_count;
    const EucRecordType *tag_type;
    size_t tag_offset, tag_flag, binding_offset;
    EucRecordOrdinal default_tag;
    bool has_default_tag, contains_variants, contains_references, contains_native, contains_packed;
    const EucRecordNativeOperations *native;
    const void *native_context;
    /* A callback handles the complete declaration-order initialization,
     * including child defaults and grouped initializer evaluation. */
    void (*initialize)(EucRecordValue, EUC_RECORD_LOCATION);
    /* Non-null only when this entire immutable type graph and its constant
     * payloads belong to the scope. Borrowed stack metadata has no owner. */
    EucMemoryScope *owner;
    /* A returned value hands off a logical context token. Type copies clear it. */
    void *result_context;
    const struct EucCollection *pointer_collection;
#if EUC_POINTER_CONVERTERS
    const EucRecordType *pointer_object;
    const EucPointerCodec *pointer_codec;
    bool contains_pointers;
#endif
};

/* Private captures are keyed by their declaration, independently of a
 * family's optional trailing slots. Public recipe positions remain direct. */
static inline size_t euc_record_profile_index(const EucRecordType *type, size_t fallback, const char *key)
{
    if (!key) return fallback;
    for (size_t i = 0; type && i < type->field_count; i++)
        if (type->fields[i].name && !strcmp(type->fields[i].name, key)) return i;
    return SIZE_MAX;
}

static inline EucRecordValue euc_record_prototype_view(const EucRecordType *type,
    size_t index, EUC_RECORD_LOCATION)
{
    if (!type || !type->environment || index >= type->argument_count || type->argument_offset > type->environment_count ||
        index >= type->environment_count - type->argument_offset)
        euc_fail(EUC_RECORD_HERE, "record prototype argument is unavailable");
    EucRecordConstant value = type->environment[type->argument_offset + index];
    return (EucRecordValue){.type = value.type, .data = (void *)value.data,
        .initialized = true, .readonly = true};
}

static inline void euc_record_native_uninitialized(EUC_RECORD_LOCATION,
    const char *message, const char *name, const char *declaration_file,
    size_t declaration_line, size_t declaration_column)
{
    fprintf(stderr, "%s:%zu:%zu: error: %s '%s'\n", file, line, column,
        message ? message : "read of an uninitialized module component", name);
    fprintf(stderr, "%s:%zu:%zu: note: module component is declared here\n",
        declaration_file, declaration_line, declaration_column);
    exit(EXIT_FAILURE);
}

/* Native frames are private implementation values, never machine records. */
static inline EucRecordType euc_record_native_type(const EucRecordDefinition *definition,
    const EucRecordNativeOperations *operations, size_t size, size_t alignment, EUC_RECORD_LOCATION)
{
    if (!definition || definition->kind != EUC_RECORD_NATIVE || !operations ||
        !operations->copy || !operations->equal || !operations->ready ||
        !alignment || (alignment & (alignment - 1)) || size > (size_t)PTRDIFF_MAX ||
        alignment > (size_t)PTRDIFF_MAX || size % alignment)
        euc_fail(EUC_RECORD_HERE, "native component definition is incomplete or has an invalid layout");
    return (EucRecordType){.definition = definition, .native = operations,
        .size = size, .alignment = alignment, .contains_native = true,
        .contains_references = operations->references != NULL, .initialize = operations->initialize};
}

static inline int euc_record_ordinal_compare(EucRecordOrdinal a, EucRecordOrdinal b)
{
    a.negative &= a.magnitude != 0;
    b.negative &= b.magnitude != 0;
    if (a.negative != b.negative) return a.negative ? -1 : 1;
    int order = (a.magnitude > b.magnitude) - (a.magnitude < b.magnitude);
    return a.negative ? -order : order;
}

static inline size_t euc_record_product(size_t count, size_t size, EUC_RECORD_LOCATION)
{
    if (size && count > (size_t)PTRDIFF_MAX / size)
        euc_fail(EUC_RECORD_HERE, "record storage size exceeds the native domain");
    return count * size;
}

static inline size_t euc_record_align(size_t offset, size_t alignment, EUC_RECORD_LOCATION)
{
    if (!alignment || (alignment & (alignment - 1)))
        euc_fail(EUC_RECORD_HERE, "record alignment is not supported by the native allocator");
    size_t padding = (alignment - offset % alignment) % alignment;
    if (offset > (size_t)PTRDIFF_MAX - padding)
        euc_fail(EUC_RECORD_HERE, "record layout offset exceeds the native domain");
    return offset + padding;
}

static inline EucRecordType euc_record_scalar_type(const EucRecordDefinition *definition,
                                                   bool unsigned_integer)
{
    EucRecordKind kind = definition->kind;
    return (EucRecordType){.definition = definition, .unsigned_integer = unsigned_integer || kind == EUC_RECORD_REAL,
        .size = kind == EUC_RECORD_STORAGE ? 1 : kind == EUC_RECORD_BOOLEAN ? sizeof(bool) : kind == EUC_RECORD_CHAR ? sizeof(uint32_t) : sizeof(uint64_t),
        .alignment = kind == EUC_RECORD_STORAGE ? 1 : kind == EUC_RECORD_BOOLEAN ? _Alignof(bool) : kind == EUC_RECORD_CHAR ? _Alignof(uint32_t) : _Alignof(uint64_t),
        .flags = 1, .has_range = kind != EUC_RECORD_REAL,
        .lower = {kind == EUC_RECORD_INTEGER && !unsigned_integer ? UINT64_C(9223372036854775808) : 0,
            kind == EUC_RECORD_INTEGER && !unsigned_integer},
        .upper = {kind == EUC_RECORD_STORAGE ? 255 : kind == EUC_RECORD_BOOLEAN ? 1 : kind == EUC_RECORD_CHAR ? UINT32_C(0x10ffff) :
            kind == EUC_RECORD_INTEGER && unsigned_integer ? UINT64_MAX : (uint64_t)INT64_MAX, false}};
}

static inline EucRecordType euc_record_array_type(const EucRecordDefinition *definition,
                                                  const EucRecordType *index,
                                                  const EucRecordType *element,
                                                  EucRecordOrdinal lower, EucRecordOrdinal upper,
                                                  EUC_RECORD_LOCATION)
{
    size_t stride = euc_record_align(element->size, element->alignment, EUC_RECORD_HERE);
    size_t length = euc_array_length(lower.negative ? UINT64_C(0) - lower.magnitude : lower.magnitude,
        lower.negative && lower.magnitude, upper.negative ? UINT64_C(0) - upper.magnitude : upper.magnitude,
        upper.negative && upper.magnitude, index->definition->kind == EUC_RECORD_CHAR,
        stride ? stride : 1, EUC_RECORD_HERE);
    return (EucRecordType){.definition = definition, .index = index, .element = element,
        .lower = lower, .upper = upper, .length = length, .stride = stride,
        .size = euc_record_product(length, stride, EUC_RECORD_HERE), .alignment = element->alignment,
        .flags = euc_record_product(length, element->flags, EUC_RECORD_HERE),
        .contains_variants = element->contains_variants, .contains_references = element->contains_references,
        .contains_packed = element->contains_packed,
        .contains_native = element->contains_native
#if EUC_POINTER_CONVERTERS
        , .contains_pointers = element->contains_pointers
#endif
    };
}

static inline EucRecordType euc_record_structure_type(const EucRecordDefinition *definition,
                                                       EucRecordField *fields, size_t count,
                                                       EUC_RECORD_LOCATION)
{
    EucRecordType type = {.definition = definition, .fields = fields, .field_count = count, .alignment = 1};
    for (size_t i = 0; i < count; i++) {
        EucRecordField *field = &fields[i];
        field->offset = field->flag_offset = 0;
        type.contains_references |= field->type->contains_references;
        type.contains_native |= field->type->contains_native;
        if (field->is_constant) continue;
        type.contains_packed |= field->type->contains_packed || field->bit_width || field->bit_offset;
#if EUC_POINTER_CONVERTERS
        type.contains_pointers |= field->type->contains_pointers;
#endif
        type.size = euc_record_align(type.size, field->type->alignment, EUC_RECORD_HERE);
        field->offset = type.size;
        field->flag_offset = type.flags;
        if (field->type->size > (size_t)PTRDIFF_MAX - type.size ||
            field->type->flags > (size_t)PTRDIFF_MAX - type.flags)
            euc_fail(EUC_RECORD_HERE, "record layout exceeds the native domain");
        type.size += field->type->size;
        type.flags += field->type->flags;
        type.contains_variants |= field->type->contains_variants;
        if (field->type->alignment > type.alignment) type.alignment = field->type->alignment;
    }
    type.size = euc_record_align(type.size ? type.size : 1, type.alignment, EUC_RECORD_HERE);
    return type;
}

/* Module wire fields omit constants and keep empty components byte-free. */
static inline EucRecordType euc_record_module_payload_type(const EucRecordDefinition *definition,
    EucRecordField *fields, size_t count, EUC_RECORD_LOCATION)
{
    EucRecordType type = {.definition = definition, .fields = fields, .field_count = count, .alignment = 1};
    for (size_t i = 0; i < count; i++) {
        EucRecordField *field = &fields[i];
        size_t alignment = field->type->size ? field->type->alignment : 1;
        type.size = euc_record_align(type.size, alignment, EUC_RECORD_HERE);
        field->offset = type.size; field->flag_offset = type.flags;
        if (field->type->size > (size_t)PTRDIFF_MAX - type.size ||
            field->type->flags > (size_t)PTRDIFF_MAX - type.flags)
            euc_fail(EUC_RECORD_HERE, "external module layout exceeds the native domain");
        type.size += field->type->size; type.flags += field->type->flags;
        if (alignment > type.alignment) type.alignment = alignment;
        type.contains_variants |= field->type->contains_variants;
        type.contains_packed |= field->type->contains_packed;
        type.contains_references |= field->type->contains_references;
        type.contains_native |= field->type->contains_native;
#if EUC_POINTER_CONVERTERS
        type.contains_pointers |= field->type->contains_pointers;
#endif
    }
    type.size = euc_record_align(type.size, type.alignment, EUC_RECORD_HERE);
    return type;
}

static inline size_t euc_record_machine_alignment(const EucRecordType *type)
{
    const EucRecordType *leaf = type;
    while (leaf->definition->kind == EUC_RECORD_ARRAY) {
        if (!leaf->length) return 1;
        leaf = leaf->element;
    }
    return leaf->machine ? type->alignment : 1;
}

static inline void euc_record_machine_field_checked(EucRecordField *field, size_t at,
    EucRecordOrdinal first, EucRecordOrdinal last, bool explicit_bits, bool checked, EUC_RECORD_LOCATION)
{
    const EucRecordType *type = field->type;
    if (type->contains_native)
        euc_fail(EUC_RECORD_HERE, "native components have no standard machine representation");
    bool scalar = type->definition->kind <= EUC_RECORD_ENUM || type->definition->kind == EUC_RECORD_STORAGE;
    size_t minimum = 0;
    /* Set kernels access every domain bit, including in unchecked code. */
    if (type->definition->kind == EUC_RECORD_SET) minimum = type->length;
    else if (EUC_CHECKS && checked)
        minimum = scalar ? machine_scalar_bits(type->lower.magnitude, type->lower.negative,
            type->upper.negative ? 0 : type->upper.magnitude) : euc_record_product(type->size, 8, EUC_RECORD_HERE);
    if (first.negative || first.magnitude > (uint64_t)PTRDIFF_MAX ||
        (!last.negative && last.magnitude > (uint64_t)PTRDIFF_MAX))
        euc_fail(EUC_RECORD_HERE, "machine record first bit must be nonnegative and bit positions must fit the native domain");
    bool empty = last.negative || last.magnitude < first.magnitude;
    size_t width = explicit_bits ? empty ? 0 : (size_t)(last.magnitude - first.magnitude) + 1 :
        euc_record_product(type->size, 8, EUC_RECORD_HERE);
    MachineSpan span;
    MachineSpanResult result = machine_span(at, explicit_bits ? (size_t)first.magnitude : 0,
        width, minimum, &span);
    if (result == MACHINE_SPAN_SMALL) {
        char message[160];
        snprintf(message, sizeof(message), "machine record field is too small for its type (requires %zu bits, found %zu)", minimum, width);
        euc_record_field_fail(EUC_RECORD_HERE, message, field->name,
            field->location.file, field->location.line, field->location.column);
    }
    if (result != MACHINE_SPAN_OK) euc_fail(EUC_RECORD_HERE, "machine record field position exceeds the native domain");
    size_t alignment = euc_record_machine_alignment(type);
    if (EUC_CHECKS && checked && alignment > 1 && (span.bit || span.offset % alignment))
        euc_record_field_fail(EUC_RECORD_HERE, "machine record field violates its required alignment", field->name,
            field->location.file, field->location.line, field->location.column);
    field->offset = span.offset; field->bit_offset = span.bit;
    field->bit_width = explicit_bits || scalar || type->definition->kind == EUC_RECORD_SET ? width : 0;
}

static inline void euc_record_machine_field(EucRecordField *field, size_t at,
    EucRecordOrdinal first, EucRecordOrdinal last, bool explicit_bits, EUC_RECORD_LOCATION)
{
    euc_record_machine_field_checked(field, at, first, last, explicit_bits, true, EUC_RECORD_HERE);
}

static inline EucRecordType euc_record_machine_type_checked(const EucRecordDefinition *definition,
    EucRecordField *fields, size_t count, size_t alignment, bool checked, EUC_RECORD_LOCATION)
{
    if (!alignment || alignment > (size_t)PTRDIFF_MAX || (alignment & (alignment - 1))) euc_fail(EUC_RECORD_HERE, "record alignment must be a power of two");
    EucRecordType type = {.definition = definition, .fields = fields, .field_count = count, .alignment = alignment, .machine = true, .contains_packed = true};
    for (size_t i = 0; i < count; i++) {
        EucRecordField *field = &fields[i];
        if (field->type->contains_native)
            euc_fail(EUC_RECORD_HERE, "native components have no standard machine representation");
        type.contains_references |= field->type->contains_references;
        type.contains_native |= field->type->contains_native;
        if (field->is_constant) continue;
        type.contains_packed |= field->type->contains_packed || field->bit_width || field->bit_offset;
#if EUC_POINTER_CONVERTERS
        type.contains_pointers |= field->type->contains_pointers;
#endif
        MachineSpan span;
        size_t width = field->bit_width ? field->bit_width : euc_record_product(field->type->size, 8, EUC_RECORD_HERE);
        if (machine_span(field->offset, field->bit_offset, width, 0, &span) != MACHINE_SPAN_OK)
            euc_fail(EUC_RECORD_HERE, "machine record field position exceeds the native domain");
        for (size_t j = 0; EUC_CHECKS && checked && j < i; j++) {
            const EucRecordField *other = &fields[j];
            if (other->is_constant) continue;
            MachineSpan previous;
            size_t bits = other->bit_width ? other->bit_width : euc_record_product(other->type->size, 8, EUC_RECORD_HERE);
            if (machine_span(other->offset, other->bit_offset, bits, 0, &previous) != MACHINE_SPAN_OK ||
                machine_spans_overlap(span, previous))
                euc_record_field_fail(field->location.file, field->location.line, field->location.column,
                    "machine record fields overlap at", field->name,
                    other->location.file, other->location.line, other->location.column);
        }
        field->flag_offset = type.flags;
        if (field->type->flags > (size_t)PTRDIFF_MAX - type.flags)
            euc_fail(EUC_RECORD_HERE, "record initialization state exceeds the native domain");
        type.flags += field->type->flags;
        size_t required_alignment = euc_record_machine_alignment(field->type);
        if (required_alignment > type.alignment) type.alignment = required_alignment;
        if (span.size > type.size) type.size = span.size;
    }
    return type;
}

static inline EucRecordType euc_record_machine_type(const EucRecordDefinition *definition,
    EucRecordField *fields, size_t count, size_t alignment, EUC_RECORD_LOCATION)
{
    return euc_record_machine_type_checked(definition, fields, count, alignment, true, EUC_RECORD_HERE);
}

static inline EucRecordOrdinal euc_record_scalar_read_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION);
static inline EucRecordOrdinal euc_record_scalar_read(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_scalar_read_checked(value, true, EUC_RECORD_HERE);
}

static inline bool euc_record_type_equal(const EucRecordType *a, const EucRecordType *b);
static inline bool euc_record_layout_equal(const EucRecordType *a, const EucRecordType *b);

static inline const EucRecordType *euc_record_variant_alternative(const EucRecordType *type,
                                                                  EucRecordOrdinal tag, EUC_RECORD_LOCATION)
{
    const EucRecordType *fallback = NULL;
    for (size_t i = 0; i < type->alternative_count; i++) {
        const EucRecordAlternative *arm = &type->alternatives[i];
        if (arm->otherwise) fallback = arm->type;
        else if (euc_record_ordinal_compare(tag, arm->lower) >= 0 &&
                 euc_record_ordinal_compare(tag, arm->upper) <= 0) return arm->type;
    }
    if (fallback) return fallback;
    euc_check_fail(EUC_RECORD_HERE, "record variant tag does not select an alternative");
    return NULL;
}

static inline EucRecordType euc_record_variant_type(const EucRecordDefinition *definition,
    const void *family, const EucRecordType *tag_type, const EucRecordAlternative *alternatives,
    size_t count, size_t common, bool has_default, EucRecordOrdinal default_tag, EUC_RECORD_LOCATION)
{
    if (!family || !count || !alternatives || !tag_type)
        euc_fail(EUC_RECORD_HERE, "record variant definition is incomplete");
    EucRecordType type = {.definition = definition, .variant_family = family,
        .tag_type = tag_type, .alternatives = alternatives, .alternative_count = count,
        .has_default_tag = has_default, .default_tag = default_tag, .contains_variants = true,
        .alignment = tag_type->alignment, .fields = alternatives[0].type->fields, .field_count = common};
    for (size_t i = 0; i < count; i++) {
        const EucRecordType *arm = alternatives[i].type;
        type.contains_references |= arm->contains_references;
        type.contains_native |= arm->contains_native;
        type.contains_packed |= arm->contains_packed;
#if EUC_POINTER_CONVERTERS
        type.contains_pointers |= arm->contains_pointers;
#endif
        if (arm->variant_family != family || !arm->variant_tag.type || arm->field_count < common)
            euc_fail(EUC_RECORD_HERE, "record variant alternative has an incompatible definition");
        if (!euc_record_type_equal(tag_type, arm->variant_tag.type))
            euc_fail(EUC_RECORD_HERE, "record variant alternative has an incompatible tag type");
        for (size_t j = 0; j < common; j++) {
            const EucRecordField *a = &type.fields[j], *b = &arm->fields[j];
            if (strcmp(a->name, b->name) || a->is_constant != b->is_constant ||
                a->offset != b->offset || a->flag_offset != b->flag_offset ||
                !euc_record_type_equal(a->type, b->type) || !euc_record_layout_equal(a->type, b->type))
                euc_fail(EUC_RECORD_HERE, "record variant common fields have incompatible layouts");
        }
        if (arm->size > type.size) type.size = arm->size;
        if (arm->flags > type.flags) type.flags = arm->flags;
        if (arm->alignment > type.alignment) type.alignment = arm->alignment;
    }
    type.tag_offset = euc_record_align(type.size, tag_type->alignment, EUC_RECORD_HERE);
    type.tag_flag = type.flags;
    if (tag_type->size > (size_t)PTRDIFF_MAX - type.tag_offset || type.flags == (size_t)PTRDIFF_MAX)
        euc_fail(EUC_RECORD_HERE, "record variant layout exceeds the native domain");
    type.binding_offset = euc_record_align(type.tag_offset + tag_type->size, _Alignof(size_t), EUC_RECORD_HERE);
    if (sizeof(size_t) > (size_t)PTRDIFF_MAX - type.binding_offset)
        euc_fail(EUC_RECORD_HERE, "record variant layout exceeds the native domain");
    if (_Alignof(size_t) > type.alignment) type.alignment = _Alignof(size_t);
    type.size = euc_record_align(type.binding_offset + sizeof(size_t), type.alignment, EUC_RECORD_HERE);
    type.flags++;
    if (has_default) (void)euc_record_variant_alternative(&type, default_tag, EUC_RECORD_HERE);
    return type;
}

/* Query logical storage from saved metadata; never inspect a payload value. */
static inline NativeStorage euc_record_storage_measure(const EucRecordType *type,
    bool field_array, size_t depth, EUC_RECORD_LOCATION)
{
    if (depth >= 128) euc_fail(EUC_RECORD_HERE, "type measure nesting exceeds the supported depth");
    if (type->native) {
        const EucRecordMeasureOperations *operations = type->native->measure;
        if (!operations || !operations->apply)
            euc_fail(EUC_RECORD_HERE, "module component has no prepared storage measure");
        return operations->apply(type, EUC_RECORD_HERE);
    }
    if (!type->contains_native && !(field_array && type->definition->kind == EUC_RECORD_ARRAY))
        return (NativeStorage){type->size, type->alignment};
    NativeStorage result = {.alignment = 1};
    bool ok = true;
    if (type->alternative_count) {
        for (size_t i = 0; i < type->alternative_count; i++) {
            NativeStorage arm = euc_record_storage_measure(type->alternatives[i].type,
                false, depth + 1, EUC_RECORD_HERE);
            if (arm.size > result.size) result.size = arm.size;
            if (arm.alignment > result.alignment) result.alignment = arm.alignment;
        }
        ok = native_storage_append(&result,
            (NativeStorage){type->tag_type->size, type->tag_type->alignment}) &&
            native_storage_append(&result, (NativeStorage){sizeof(size_t), _Alignof(size_t)}) &&
            native_storage_repeat(&result, 1);
    } else if (type->definition->kind == EUC_RECORD_ARRAY) {
        size_t count = 1;
        const EucRecordType *element = type;
        while (element->definition->kind == EUC_RECORD_ARRAY) {
            if (element->length && count > (size_t)PTRDIFF_MAX / element->length)
                euc_fail(EUC_RECORD_HERE, "array type measure exceeds the native domain");
            count *= element->length;
            element = element->element;
        }
        result = euc_record_storage_measure(element, false, depth + 1, EUC_RECORD_HERE);
        ok = native_storage_repeat(&result, field_array && !count ? 1 : count);
    } else if (type->definition->kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < type->field_count && ok; i++) {
            const EucRecordField *field = &type->fields[i];
            if (field->is_constant) continue;
            NativeStorage storage = euc_record_storage_measure(field->type, true, depth + 1, EUC_RECORD_HERE);
            ok = native_storage_append(&result, storage);
        }
        ok = ok && native_storage_finish_record(&result, !result.size);
    } else result = (NativeStorage){type->size, type->alignment};
    if (!ok) euc_fail(EUC_RECORD_HERE, "type measure exceeds the native domain");
    return result;
}

static inline bool euc_record_variant_tag_initialized(EucRecordValue value)
{
    return value.initialized || (value.flags && value.flags[value.type->tag_flag]);
}

static inline EucRecordOrdinal euc_record_variant_tag_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    if (!value.type->alternative_count) {
        if (EUC_CHECKS && checked && (!value.type->variant_family || !value.type->variant_tag.type))
            euc_check_fail(EUC_RECORD_HERE, "tag selection requires a variant record");
        return euc_record_scalar_read_checked((EucRecordValue){.type = value.type->variant_tag.type,
            .data = (void *)value.type->variant_tag.data, .initialized = true}, checked, EUC_RECORD_HERE);
    }
    if (EUC_CHECKS && checked && (!euc_record_variant_tag_initialized(value)))
        euc_check_fail(EUC_RECORD_HERE, "read of an uninitialized record variant tag");
    return euc_record_scalar_read_checked((EucRecordValue){.type = value.type->tag_type,
        .data = (unsigned char *)value.data + value.type->tag_offset, .initialized = true}, checked, EUC_RECORD_HERE);
}

static inline EucRecordOrdinal euc_record_variant_tag(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_variant_tag_checked(value, true, EUC_RECORD_HERE);
}

/* The caller owns the short-lived metadata view; its children remain in the
 * immutable family graph. The actual tag participates in type compatibility. */
static inline EucRecordValue euc_record_variant_view_checked(EucRecordValue value,
    EucRecordType *concrete, EucRecordConstant *tag, bool checked, EUC_RECORD_LOCATION)
{
    if (!value.type->alternative_count) return value;
    EucRecordOrdinal selected = euc_record_variant_tag_checked(value, checked, EUC_RECORD_HERE);
    const EucRecordType *alternative = euc_record_variant_alternative(value.type, selected, EUC_RECORD_HERE);
    if (!alternative) euc_fail(EUC_RECORD_HERE, "record variant tag does not select an alternative");
    *concrete = *alternative;
    *tag = (EucRecordConstant){value.type->tag_type, (unsigned char *)value.data + value.type->tag_offset};
    concrete->variant_tag = *tag;
    value.type = concrete;
    return value;
}

static inline EucRecordValue euc_record_variant_view(EucRecordValue value,
    EucRecordType *concrete, EucRecordConstant *tag, EUC_RECORD_LOCATION)
{
    return euc_record_variant_view_checked(value, concrete, tag, true, EUC_RECORD_HERE);
}

static inline EucRecordValue euc_record_field_view(EucRecordValue record, size_t index, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (record.type->definition->kind != EUC_RECORD_STRUCTURE || index >= record.type->field_count))
        euc_check_fail(EUC_RECORD_HERE, "record field index is outside its type definition");
    const EucRecordField *field = &record.type->fields[index];
    if (field->is_constant)
        return (EucRecordValue){.type = field->type, .data = (void *)field->constant,
            .readonly = true, .initialized = true, .owner = record.type->owner, .field = field};
    return (EucRecordValue){.type = field->type, .data = (unsigned char *)record.data +
        ((field->type->size || field->bit_width) ? field->offset + (record.bit_offset + field->bit_offset) / 8 : 0),
        .bit_offset = (record.bit_offset + field->bit_offset) % 8, .bit_width = field->bit_width,
        .flags = record.flags ? record.flags + field->flag_offset : NULL, .field = field,
        .owner = record.owner, .write_hook = record.write_hook,
        .readonly = record.readonly, .initialized = record.initialized
#if EUC_POINTER_CONVERTERS
        , .representation_view = record.representation_view
#endif
    };
}

static inline EucRecordValue euc_record_element_view_at_offset(EucRecordValue array, size_t offset, bool checked, EUC_RECORD_LOCATION)
{
    const EucRecordType *type = array.type;
    if (EUC_CHECKS && checked && (type->definition->kind != EUC_RECORD_ARRAY || offset >= type->length))
        euc_check_fail(EUC_RECORD_HERE, "array index is outside the declared bounds");
    return (EucRecordValue){.type = type->element, .data = (unsigned char *)array.data + offset * type->stride,
        .flags = array.flags ? array.flags + offset * type->element->flags : NULL,
        .field = array.field, .owner = array.owner, .write_hook = array.write_hook,
        .readonly = array.readonly, .initialized = array.initialized,
        .bit_offset = array.bit_offset
#if EUC_POINTER_CONVERTERS
        , .representation_view = array.representation_view
#endif
    };
}

static inline EucRecordValue euc_record_element_view_checked(EucRecordValue array, EucRecordOrdinal index, bool checked, EUC_RECORD_LOCATION)
{
    const EucRecordType *type = array.type;
    if (EUC_CHECKS && checked && (type->definition->kind != EUC_RECORD_ARRAY ||
        euc_record_ordinal_compare(index, type->lower) < 0 || euc_record_ordinal_compare(index, type->upper) > 0))
        euc_check_fail(EUC_RECORD_HERE, "array index is outside the declared bounds");
    if (EUC_CHECKS && checked && (type->index->definition->kind == EUC_RECORD_CHAR && (index.negative ||
        index.magnitude > UINT32_C(0x10ffff) || (index.magnitude >= UINT32_C(0xd800) && index.magnitude <= UINT32_C(0xdfff)))))
        euc_check_fail(EUC_RECORD_HERE, "array index is outside the declared bounds");
    uint64_t value = index.negative ? UINT64_C(0) - index.magnitude : index.magnitude;
    uint64_t lower = type->lower.negative ? UINT64_C(0) - type->lower.magnitude : type->lower.magnitude;
    size_t offset = (size_t)(value - lower);
    if (type->index->definition->kind == EUC_RECORD_CHAR && lower <= UINT64_C(0xd7ff) && value >= UINT64_C(0xe000))
        offset -= 2048;
    return euc_record_element_view_at_offset(array, offset, checked, EUC_RECORD_HERE);
}

/* Runtime-internal traversals use the global setting; source selections pass
 * their lexical setting explicitly without storing it in the borrowed view. */
static inline EucRecordValue euc_record_element_view(EucRecordValue array, EucRecordOrdinal index, EUC_RECORD_LOCATION)
{
    return euc_record_element_view_checked(array, index, true, EUC_RECORD_HERE);
}

static inline void euc_record_ready_message(EucRecordValue value, const char *message, EUC_RECORD_LOCATION)
{
    if (!EUC_CHECKS) return;
    if (!value.type->contains_native && (value.initialized || !value.type->flags)) return;
    if (value.type->native) {
        value.type->native->ready(value, message, EUC_RECORD_HERE);
        return;
    }
    if (value.type->alternative_count) {
        EucRecordType concrete;
        EucRecordConstant tag;
        euc_record_ready_message(euc_record_variant_view(value, &concrete, &tag, EUC_RECORD_HERE), message, EUC_RECORD_HERE);
        return;
    }
    EucRecordKind kind = value.type->definition->kind;
    if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_ready_message(euc_record_field_view(value, i, EUC_RECORD_HERE), message, EUC_RECORD_HERE);
        return;
    }
    if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < value.type->length; i++) {
            EucRecordValue element = value;
            element.type = value.type->element;
            element.data = (unsigned char *)value.data + i * value.type->stride;
            element.flags = value.flags ? value.flags + i * element.type->flags : NULL;
            euc_record_ready_message(element, message, EUC_RECORD_HERE);
        }
        return;
    }
    if (value.flags && *value.flags) return;
    if (value.field) {
        EucRecordLocation declaration = value.field->location;
        euc_record_field_fail(EUC_RECORD_HERE, message ? message : "read of an uninitialized record field", value.field->name,
            declaration.file, declaration.line, declaration.column);
    }
    euc_check_fail(EUC_RECORD_HERE, message ? message : "read of an uninitialized value");
}

static inline void euc_record_view_ready_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION);
static inline void euc_record_view_ready(EucRecordValue value, EUC_RECORD_LOCATION);

static inline void euc_record_value_ready_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    if (checked) euc_record_ready_message(value, NULL, EUC_RECORD_HERE);
    euc_record_view_ready_checked(value, checked, EUC_RECORD_HERE);
}

static inline void euc_record_value_ready(EucRecordValue value, EUC_RECORD_LOCATION)
{
    euc_record_value_ready_checked(value, true, EUC_RECORD_HERE);
}

static inline void euc_record_result_ready(EucRecordValue value, EUC_RECORD_LOCATION)
{
    euc_record_ready_message(value, "function returned with an uninitialized record field", EUC_RECORD_HERE);
    euc_record_view_ready(value, EUC_RECORD_HERE);
}

/* Machine fields use the same low-bit order as simple machine values.
 * Native sets retain whole words; described fields may occupy fewer bits. */
static inline uint64_t euc_record_set_word(EucRecordValue value, size_t word)
{
    uint64_t result = 0;
    size_t first = word * 64, count = value.type->length - first;
    if (count > 64) count = 64;
    if (!value.bit_offset && !value.bit_width) {
        memcpy(&result, (const unsigned char *)value.data + word * sizeof result, sizeof result);
        return result & euc_set_last_mask(count);
    }
    for (size_t i = 0; i < count; i++) {
        size_t position = value.bit_offset + first + i;
        if (((const unsigned char *)value.data)[position / 8] & (1u << (position % 8)))
            result |= UINT64_C(1) << i;
    }
    return result;
}

static inline void euc_record_set_store_word(EucRecordValue value, size_t word, uint64_t bits)
{
    size_t first = word * 64, count = value.type->length - first;
    if (count > 64) count = 64;
    bits &= euc_set_last_mask(count);
    if (!value.bit_offset && !value.bit_width) {
        memcpy((unsigned char *)value.data + word * sizeof bits, &bits, sizeof bits); return;
    }
    unsigned char *data = value.data;
    for (size_t i = 0; i < count; i++) {
        size_t position = value.bit_offset + first + i;
        unsigned char mask = (unsigned char)(1u << (position % 8));
        data[position / 8] = (unsigned char)((data[position / 8] & ~mask) | ((bits & (UINT64_C(1) << i)) ? mask : 0));
    }
}

static inline void euc_record_set_padding(EucRecordValue value)
{
    if (!value.bit_offset && !value.bit_width) return;
    size_t width = value.bit_width ? value.bit_width : value.type->size * 8;
    unsigned char *data = value.data;
    for (size_t i = value.type->length; i < width; i++) {
        size_t position = value.bit_offset + i;
        data[position / 8] &= (unsigned char)~(1u << (position % 8));
    }
}

static inline void euc_record_set_read_checked(EucRecordValue value, void *native, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_value_ready_checked(value, checked, EUC_RECORD_HERE);
    if (!value.type->length) memset(native, 0, value.type->size);
    for (size_t i = 0; i < euc_set_word_count(value.type->length); i++) {
        uint64_t word = euc_record_set_word(value, i);
        memcpy((unsigned char *)native + i * sizeof word, &word, sizeof word);
    }
}

static inline void euc_record_set_read(EucRecordValue value, void *native, EUC_RECORD_LOCATION)
{
    euc_record_set_read_checked(value, native, true, EUC_RECORD_HERE);
}

static inline void euc_record_set_write(EucRecordValue value, const void *native, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && value.readonly) euc_check_fail(EUC_RECORD_HERE, "assignment requires a writable value");
    for (size_t i = 0; i < euc_set_word_count(value.type->length); i++) {
        uint64_t word;
        memcpy(&word, (const unsigned char *)native + i * sizeof word, sizeof word);
        euc_record_set_store_word(value, i, word);
    }
    euc_record_set_padding(value);
    if (value.flags) *value.flags = true;
}

static inline EucPointer euc_record_pointer_value_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_value_ready_checked(value, checked, EUC_RECORD_HERE);
    EucPointer result; memcpy(&result, value.data, sizeof result); return result;
}

static inline EucPointer euc_record_pointer_value(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_pointer_value_checked(value, true, EUC_RECORD_HERE);
}

static inline void euc_record_pointer_write(EucRecordValue value, EucPointer pointer, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && value.readonly) euc_check_fail(EUC_RECORD_HERE, "assignment requires a writable value");
    memcpy(value.data, &pointer, sizeof pointer);
    if (value.flags) *value.flags = true;
}

static inline EucRecordOrdinal euc_record_native_scalar_checked(EucRecordValue value, EucRecordOrdinal scalar,
    bool checked, EUC_RECORD_LOCATION)
{
#if EUC_POINTER_CONVERTERS
    if (EUC_CHECKS && checked && value.representation_view &&
        ((value.type->has_range && (euc_record_ordinal_compare(scalar, value.type->lower) < 0 ||
          euc_record_ordinal_compare(scalar, value.type->upper) > 0)) ||
         (value.type->definition->kind == EUC_RECORD_CHAR &&
          (scalar.magnitude > UINT32_C(0x10ffff) ||
           (scalar.magnitude >= UINT32_C(0xd800) && scalar.magnitude <= UINT32_C(0xdfff))))))
        euc_check_fail(EUC_RECORD_HERE, "storage view representation is outside its declared type");
#else
    (void)value; (void)checked; (void)file; (void)line; (void)column;
#endif
    return scalar;
}

static inline EucRecordOrdinal euc_record_native_scalar(EucRecordValue value, EucRecordOrdinal scalar,
    EUC_RECORD_LOCATION)
{
    return euc_record_native_scalar_checked(value, scalar, true, EUC_RECORD_HERE);
}

#if EUC_POINTER_CONVERTERS
/* Native var/readonly parameters retain their C ABI. Check the scalar already
 * read under that reference's frozen bounds, without rereading its storage. */
static inline void euc_record_reference_read(EucRecordOrdinal scalar, EucRecordOrdinal lower,
    EucRecordOrdinal upper, bool character, EUC_RECORD_LOCATION)
{
    EucRecordDefinition definition = {.kind = character ? EUC_RECORD_CHAR : EUC_RECORD_INTEGER};
    EucRecordType type = {.definition = &definition, .has_range = true, .lower = lower, .upper = upper};
    (void)euc_record_native_scalar((EucRecordValue){.type = &type, .representation_view = true}, scalar, EUC_RECORD_HERE);
}
#endif

static inline void euc_record_packed_fail(EucRecordValue value, const char *message, EUC_RECORD_LOCATION)
{
    if (value.field) {
        EucRecordLocation declaration = value.field->location;
        euc_record_field_fail(EUC_RECORD_HERE, message, value.field->name,
            declaration.file, declaration.line, declaration.column);
    }
    euc_check_fail(EUC_RECORD_HERE, message);
}

static inline EucRecordOrdinal euc_record_scalar_decode(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    EucRecordKind kind = value.type->definition->kind;
    if (EUC_CHECKS && (kind > EUC_RECORD_ENUM && kind != EUC_RECORD_STORAGE && kind != EUC_RECORD_REAL)) euc_check_fail(EUC_RECORD_HERE, "scalar operation requires a simple value");
    if (value.bit_width || value.bit_offset) {
        size_t width = value.bit_width ? value.bit_width : value.type->size * 8;
        uint64_t raw = 0;
        bool signed_value = kind == EUC_RECORD_INTEGER && value.type->lower.negative;
        for (size_t i = 0; i < width;) {
            size_t position = value.bit_offset + i, shift = position % 8;
            size_t take = width - i < 8 - shift ? width - i : 8 - shift;
            unsigned chunk = (((const unsigned char *)value.data)[position / 8] >> shift) & ((1u << take) - 1);
            size_t significant = i < 64 ? (take < 64 - i ? take : 64 - i) : 0;
            if (significant) raw |= (uint64_t)(chunk & ((1u << significant) - 1)) << i;
            if (EUC_CHECKS && checked && (take > significant && (chunk >> significant) !=
                (signed_value && (raw >> 63) ? (1u << (take - significant)) - 1 : 0)))
                euc_record_packed_fail(value, "machine field has an invalid extended representation", EUC_RECORD_HERE);
            i += take;
        }
        if (signed_value && width < 64 && ((raw >> (width - 1)) & 1)) raw |= UINT64_MAX << width;
        bool negative = signed_value && (raw >> 63);
        EucRecordOrdinal result = {negative ? UINT64_C(0) - raw : raw, negative};
        if (EUC_CHECKS && checked && ((value.type->has_range && (euc_record_ordinal_compare(result, value.type->lower) < 0 ||
            euc_record_ordinal_compare(result, value.type->upper) > 0)) ||
            (kind == EUC_RECORD_CHAR && result.magnitude >= 0xd800 && result.magnitude <= 0xdfff)))
            euc_record_packed_fail(value, "machine field representation is outside its declared type", EUC_RECORD_HERE);
        return result;
    }
    if (kind == EUC_RECORD_BOOLEAN) {
        unsigned char b; memcpy(&b, value.data, sizeof b);
        if (EUC_CHECKS && checked && b > 1) euc_check_fail(EUC_RECORD_HERE, "Boolean representation is outside its declared type");
        return euc_record_native_scalar_checked(value, (EucRecordOrdinal){b != 0, false}, checked, EUC_RECORD_HERE);
    }
    if (kind == EUC_RECORD_STORAGE) { unsigned char unit; memcpy(&unit, value.data, 1); return euc_record_native_scalar_checked(value, (EucRecordOrdinal){unit, false}, checked, EUC_RECORD_HERE); }
    if (kind == EUC_RECORD_CHAR) { uint32_t c; memcpy(&c, value.data, sizeof c); return euc_record_native_scalar_checked(value, (EucRecordOrdinal){c, false}, checked, EUC_RECORD_HERE); }
    if (EUC_CHECKS && (kind != EUC_RECORD_INTEGER && kind != EUC_RECORD_ENUM && kind != EUC_RECORD_REAL)) euc_check_fail(EUC_RECORD_HERE, "scalar operation requires a simple value");
    if (value.type->unsigned_integer) { uint64_t n; memcpy(&n, value.data, sizeof n); return euc_record_native_scalar_checked(value, (EucRecordOrdinal){n, false}, checked, EUC_RECORD_HERE); }
    int64_t n; memcpy(&n, value.data, sizeof n);
    return euc_record_native_scalar_checked(value,
        (EucRecordOrdinal){n < 0 ? UINT64_C(0) - (uint64_t)n : (uint64_t)n, n < 0}, checked, EUC_RECORD_HERE);
}

static inline EucRecordOrdinal euc_record_scalar_read_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    /* Scalar decoding validates representation directly, without a second walk. */
    if (checked) euc_record_ready_message(value, NULL, EUC_RECORD_HERE);
    return euc_record_scalar_decode(value, checked, EUC_RECORD_HERE);
}

static inline int64_t euc_record_signed_ordinal(EucRecordOrdinal n, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (n.magnitude > (n.negative ? UINT64_C(9223372036854775808) : (uint64_t)INT64_MAX)))
        euc_check_fail(EUC_RECORD_HERE, "value is outside the signed runtime range");
    return n.negative ? n.magnitude == UINT64_C(9223372036854775808) ? INT64_MIN : -(int64_t)n.magnitude : (int64_t)n.magnitude;
}

static inline uint64_t euc_record_unsigned_ordinal(EucRecordOrdinal n, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (n.negative)) euc_check_fail(EUC_RECORD_HERE, "value is outside the unsigned runtime range");
    return n.magnitude;
}

static inline int64_t euc_record_signed_value_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    return euc_record_signed_ordinal(euc_record_scalar_read_checked(value, checked, EUC_RECORD_HERE), EUC_RECORD_HERE);
}

static inline int64_t euc_record_signed_value(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_signed_value_checked(value, true, EUC_RECORD_HERE);
}

static inline uint64_t euc_record_unsigned_value_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    return euc_record_unsigned_ordinal(euc_record_scalar_read_checked(value, checked, EUC_RECORD_HERE), EUC_RECORD_HERE);
}

static inline uint64_t euc_record_unsigned_value(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_unsigned_value_checked(value, true, EUC_RECORD_HERE);
}

static inline void euc_record_scalar_write_checked(EucRecordValue destination, EucRecordOrdinal value, bool checked, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (destination.readonly)) euc_check_fail(EUC_RECORD_HERE, "assignment requires a writable value");
    EucRecordKind kind = destination.type->definition->kind;
    value.negative &= value.magnitude != 0;
    if (EUC_CHECKS && checked && (destination.type->has_range && (euc_record_ordinal_compare(value, destination.type->lower) < 0 ||
        euc_record_ordinal_compare(value, destination.type->upper) > 0)))
        euc_check_fail(EUC_RECORD_HERE, "value is outside the destination subrange");
    if (kind == EUC_RECORD_BOOLEAN) {
        if (EUC_CHECKS && checked && (value.negative || value.magnitude > 1)) euc_check_fail(EUC_RECORD_HERE, "value is outside the Boolean domain");
    } else if (kind == EUC_RECORD_CHAR) {
        if (EUC_CHECKS && checked && (value.negative || value.magnitude > UINT32_C(0x10ffff) ||
            (value.magnitude >= UINT32_C(0xd800) && value.magnitude <= UINT32_C(0xdfff))))
            euc_check_fail(EUC_RECORD_HERE, "value is outside the Char domain");
    } else if (kind == EUC_RECORD_STORAGE) {
        if (EUC_CHECKS && checked && (value.negative || value.magnitude > 255)) euc_check_fail(EUC_RECORD_HERE, "invalid StorageUnit representation");
    } else if (kind == EUC_RECORD_REAL) {
        value.negative = false;
    } else if (kind == EUC_RECORD_INTEGER || kind == EUC_RECORD_ENUM) {
        if (destination.type->unsigned_integer) {
            if (EUC_CHECKS && checked && (value.negative)) euc_check_fail(EUC_RECORD_HERE, "value is outside the unsigned runtime range");
        } else if (EUC_CHECKS && checked && (value.magnitude > (value.negative ? UINT64_C(9223372036854775808) : (uint64_t)INT64_MAX)))
            euc_check_fail(EUC_RECORD_HERE, "value is outside the signed runtime range");
    } else euc_check_fail(EUC_RECORD_HERE, "scalar operation requires a simple value");
    uint64_t raw = value.negative ? UINT64_C(0) - value.magnitude : value.magnitude;
    if (destination.bit_width || destination.bit_offset) {
        size_t width = destination.bit_width ? destination.bit_width : destination.type->size * 8;
        for (size_t i = 0; i < width;) {
            size_t position = destination.bit_offset + i, shift = position % 8;
            size_t take = width - i < 8 - shift ? width - i : 8 - shift;
            unsigned mask = (1u << take) - 1;
            uint64_t chunk = i < 64 ? raw >> i : value.negative ? UINT64_MAX : 0;
            if (value.negative && i < 64 && take > 64 - i) chunk |= UINT64_MAX << (64 - i);
            unsigned char *byte = (unsigned char *)destination.data + position / 8;
            *byte = (unsigned char)((*byte & ~(mask << shift)) | ((chunk & mask) << shift));
            i += take;
        }
    } else if (kind == EUC_RECORD_BOOLEAN) {
        bool b = raw != 0; memcpy(destination.data, &b, sizeof b);
    } else if (kind == EUC_RECORD_STORAGE) {
        unsigned char unit = (unsigned char)raw; memcpy(destination.data, &unit, 1);
    } else if (kind == EUC_RECORD_CHAR) {
        /* Completed native widths keep generic writes within their field,
         * including narrow fields in a dynamically described record. */
        uint32_t c = (uint32_t)raw; memcpy(destination.data, &c, destination.type->size);
    } else memcpy(destination.data, &raw, destination.type->size);
    if (destination.flags) *destination.flags = true;
}

static inline void euc_record_scalar_write(EucRecordValue destination, EucRecordOrdinal value, EUC_RECORD_LOCATION)
{
    euc_record_scalar_write_checked(destination, value, true, EUC_RECORD_HERE);
}

static inline void euc_record_variant_default(EucRecordValue value, EUC_RECORD_LOCATION)
{
    if (!value.type->alternative_count || !value.type->has_default_tag || euc_record_variant_tag_initialized(value)) return;
    euc_record_scalar_write((EucRecordValue){.type = value.type->tag_type,
        .data = (unsigned char *)value.data + value.type->tag_offset,
        .flags = value.flags ? value.flags + value.type->tag_flag : NULL}, value.type->default_tag, EUC_RECORD_HERE);
}

typedef struct EucRecordVariantBinding {
    EucRecordValue value;
    bool active;
} EucRecordVariantBinding;

static inline EucRecordVariantBinding euc_record_variant_bind(EucRecordValue value, EUC_RECORD_LOCATION)
{
    (void)euc_record_variant_tag(value, EUC_RECORD_HERE);
    EucRecordVariantBinding binding = {.value = value, .active = EUC_CHECKS && value.type->alternative_count != 0};
    if (binding.active) {
        size_t count;
        memcpy(&count, (unsigned char *)value.data + value.type->binding_offset, sizeof count);
        if (EUC_CHECKS && (count == SIZE_MAX)) euc_check_fail(EUC_RECORD_HERE, "record variant binding count exceeds the native domain");
        count++;
        memcpy((unsigned char *)value.data + value.type->binding_offset, &count, sizeof count);
    }
    return binding;
}

static inline void euc_record_variant_unbind(EucRecordVariantBinding *binding, EUC_RECORD_LOCATION)
{
    if (!binding->active) return;
    size_t count;
    memcpy(&count, (unsigned char *)binding->value.data + binding->value.type->binding_offset, sizeof count);
    if (EUC_CHECKS && (!count)) euc_check_fail(EUC_RECORD_HERE, "record variant binding state is inconsistent");
    count--;
    memcpy((unsigned char *)binding->value.data + binding->value.type->binding_offset, &count, sizeof count);
    binding->active = false;
}

static inline bool euc_record_type_equal(const EucRecordType *a, const EucRecordType *b);
static inline bool euc_record_payload_equal(EucRecordValue a, EucRecordValue b, EUC_RECORD_LOCATION);

static inline bool euc_record_constants_equal(const EucRecordConstant *a, const EucRecordConstant *b)
{
    if (!euc_record_type_equal(a->type, b->type)) return false;
    return euc_record_payload_equal((EucRecordValue){.type = a->type, .data = (void *)a->data, .initialized = true},
        (EucRecordValue){.type = b->type, .data = (void *)b->data, .initialized = true}, "<type>", 1, 1);
}

typedef struct EucRecordTypePair {
    const EucRecordType *a, *b;
    bool equal;
} EucRecordTypePair;

typedef struct EucRecordComparison {
    EucRecordTypePair *pairs, *local;
    size_t count, capacity;
    bool layout_only, assignment, metadata, storage_view;
} EucRecordComparison;

static inline bool euc_record_type_walk(const EucRecordType *a, const EucRecordType *b,
                                         EucRecordComparison *comparison);
static inline bool euc_record_storage_payloads(const EucRecordType *a, const EucRecordType *b,
    EucRecordComparison *comparison);

static inline bool euc_record_type_body(const EucRecordType *a, const EucRecordType *b,
                                         EucRecordComparison *comparison)
{
    if (a == b) return true;
    if (comparison->metadata) {
        if ((a->collection_arguments != NULL) != (b->collection_arguments != NULL)) return false;
        if (a->collection_arguments &&
            !euc_record_type_walk(a->collection_arguments, b->collection_arguments, comparison)) return false;
        if (a->definition->kind == EUC_RECORD_POINTER && a->pointer_collection != b->pointer_collection) return false;
        if (a->environment_count != b->environment_count) return false;
        for (size_t i = 0; i < a->environment_count; i++)
            if (!euc_record_constants_equal(&a->environment[i], &b->environment[i]) ||
                !euc_record_type_walk(a->environment[i].type, b->environment[i].type, comparison)) return false;
    }
    if (comparison->storage_view && (a->variant_family || b->variant_family)) {
        if (!a->variant_family || !b->variant_family || a->alternative_count != b->alternative_count) return false;
        if (!a->alternative_count) {
            if (!euc_record_constants_equal(&a->variant_tag, &b->variant_tag)) return false;
            /* The immutable tag was checked above. Compare its concrete
             * payload through the same regrouping rules as other records. */
            return euc_record_storage_payloads(a, b, comparison);
        }
        if (!euc_record_type_equal(a->tag_type, b->tag_type)) return false;
    }
    if (comparison->assignment && a->alternative_count && !b->alternative_count &&
        a->variant_family == b->variant_family && b->variant_tag.type) {
        if (!euc_record_type_walk(a->tag_type, b->variant_tag.type, comparison)) return false;
        EucRecordOrdinal tag = euc_record_scalar_read((EucRecordValue){.type = b->variant_tag.type,
            .data = (void *)b->variant_tag.data, .initialized = true}, "<record type>", 1, 1);
        const EucRecordType *arm = NULL, *fallback = NULL;
        for (size_t i = 0; i < a->alternative_count; i++) {
            const EucRecordAlternative *entry = &a->alternatives[i];
            if (entry->otherwise) fallback = entry->type;
            else if (euc_record_ordinal_compare(tag, entry->lower) >= 0 &&
                     euc_record_ordinal_compare(tag, entry->upper) <= 0) { arm = entry->type; break; }
        }
        if (!arm) arm = fallback;
        if (!arm) return false;
        EucRecordType concrete = *arm;
        concrete.variant_tag = b->variant_tag;
        return euc_record_type_body(&concrete, b, comparison);
    }
    if (a->alternative_count != b->alternative_count) return false;
    if (!comparison->layout_only && a->variant_family != b->variant_family) return false;
    if (!comparison->layout_only && a->variant_family) {
        if (!a->alternative_count && !euc_record_constants_equal(&a->variant_tag, &b->variant_tag)) return false;
        if (a->has_default_tag != b->has_default_tag || (a->has_default_tag &&
            euc_record_ordinal_compare(a->default_tag, b->default_tag))) return false;
    }
    if (a->alternative_count && !euc_record_type_walk(a->tag_type, b->tag_type, comparison)) return false;
    for (size_t i = 0; i < a->alternative_count; i++) {
        const EucRecordAlternative *x = &a->alternatives[i], *y = &b->alternatives[i];
        if (x->otherwise != y->otherwise || ((!comparison->layout_only || comparison->storage_view) &&
            (euc_record_ordinal_compare(x->lower, y->lower) || euc_record_ordinal_compare(x->upper, y->upper))) ||
            !euc_record_type_walk(x->type, y->type, comparison)) return false;
    }
    if (comparison->layout_only) {
        if (a->tag_offset != b->tag_offset || a->binding_offset != b->binding_offset ||
            a->tag_flag != b->tag_flag || a->definition->kind != b->definition->kind || a->size != b->size ||
            a->alignment != b->alignment || a->flags != b->flags ||
            (!comparison->storage_view && a->unsigned_integer != b->unsigned_integer) ||
            !euc_record_native_abi_equal(a->native, b->native)) return false;
        if (comparison->storage_view) {
            if (a->native || b->native) return euc_record_type_equal(a, b);
            if (a->contains_native || b->contains_native ||
                a->contains_references != b->contains_references) return false;
            if (a->definition->kind == EUC_RECORD_POINTER && a->collection != b->collection) return false;
            if (a->definition->kind == EUC_RECORD_SET && !euc_record_type_equal(a, b)) return false;
        }
        if (a->definition->kind == EUC_RECORD_ARRAY)
            return a->length == b->length && a->stride == b->stride &&
                euc_record_type_walk(a->element, b->element, comparison);
        if (a->definition->kind == EUC_RECORD_STRUCTURE) {
            if (a->field_count != b->field_count) return false;
            for (size_t i = 0; i < a->field_count; i++) {
                const EucRecordField *x = &a->fields[i], *y = &b->fields[i];
                if (x->is_constant != y->is_constant) return false;
                if (comparison->storage_view && !x->is_constant && x->bit_width > 64 &&
                    x->type->definition->kind == EUC_RECORD_INTEGER &&
                    (x->type->unsigned_integer != y->type->unsigned_integer ||
                     x->type->lower.negative != y->type->lower.negative)) return false;
                if (!x->is_constant && (x->offset != y->offset || x->flag_offset != y->flag_offset ||
                    x->bit_offset != y->bit_offset || x->bit_width != y->bit_width ||
                    !euc_record_type_walk(x->type, y->type, comparison))) return false;
            }
        }
        return true;
    }
    if (a->definition->kind != b->definition->kind || a->definition->identity != b->definition->identity ||
        strcmp(a->definition->symbols, b->definition->symbols) || a->has_range != b->has_range ||
        a->parameter_count != b->parameter_count) return false;
    if (a->has_range && (euc_record_ordinal_compare(a->lower, b->lower) || euc_record_ordinal_compare(a->upper, b->upper))) return false;
    for (size_t i = 0; i < a->parameter_count; i++)
        if (!euc_record_constants_equal(&a->parameters[i], &b->parameters[i])) return false;
    if (a->definition->kind == EUC_RECORD_NATIVE)
        return (!comparison->metadata || a->native == b->native) &&
            euc_record_native_abi_equal(a->native, b->native) &&
            a->size == b->size && a->alignment == b->alignment &&
            (!a->native->equal_context || a->native->equal_context(a->native_context, b->native_context)) &&
            (a->native == b->native || !b->native->equal_context ||
             b->native->equal_context(b->native_context, a->native_context));
    if (a->definition->kind == EUC_RECORD_POINTER) return a->collection == b->collection;
    if (a->definition->kind == EUC_RECORD_SET)
        return a->length == b->length && euc_record_type_walk(a->element, b->element, comparison);
    if (a->definition->kind == EUC_RECORD_ARRAY)
        return !euc_record_ordinal_compare(a->lower, b->lower) && !euc_record_ordinal_compare(a->upper, b->upper) &&
            euc_record_type_walk(a->index, b->index, comparison) && euc_record_type_walk(a->element, b->element, comparison);
    if (a->definition->kind == EUC_RECORD_STRUCTURE) {
        if (a->field_count != b->field_count) return false;
        for (size_t i = 0; i < a->field_count; i++) {
            const EucRecordField *x = &a->fields[i], *y = &b->fields[i];
            if (strcmp(x->name, y->name) || x->is_constant != y->is_constant || !euc_record_type_walk(x->type, y->type, comparison)) return false;
            if (x->is_constant && !euc_record_constants_equal(&(EucRecordConstant){x->type, x->constant},
                &(EucRecordConstant){y->type, y->constant})) return false;
        }
    }
    return true;
}

static inline bool euc_record_type_walk(const EucRecordType *a, const EucRecordType *b,
                                         EucRecordComparison *comparison)
{
    if (a == b) return true;
    EucRecordKind kind = a->definition->kind;
    if (kind != EUC_RECORD_STRUCTURE && kind != EUC_RECORD_ARRAY)
        return euc_record_type_body(a, b, comparison);
    for (size_t i = 0; i < comparison->count; i++)
        if (comparison->pairs[i].a == a && comparison->pairs[i].b == b) return comparison->pairs[i].equal;
    if (comparison->count == comparison->capacity) {
        size_t capacity = comparison->capacity * 2;
        EucRecordLocation where = a->definition->location;
        if (capacity < comparison->capacity || capacity > (size_t)PTRDIFF_MAX / sizeof(*comparison->pairs))
            euc_fail(where.file, where.line, where.column, "record type comparison exceeds the native domain");
        EucRecordTypePair *pairs = comparison->pairs == comparison->local ?
            malloc(capacity * sizeof(*pairs)) : realloc(comparison->pairs, capacity * sizeof(*pairs));
        if (!pairs) euc_fail(where.file, where.line, where.column, "out of memory while comparing record types");
        if (comparison->pairs == comparison->local)
            memcpy(pairs, comparison->local, comparison->count * sizeof(*pairs));
        comparison->pairs = pairs; comparison->capacity = capacity;
    }
    size_t index = comparison->count++;
    comparison->pairs[index] = (EucRecordTypePair){a, b, false};
    bool equal = euc_record_type_body(a, b, comparison);
    comparison->pairs[index].equal = equal;
    return equal;
}

static inline bool euc_record_type_equal(const EucRecordType *a, const EucRecordType *b)
{
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16};
    bool equal = euc_record_type_walk(a, b, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    return equal;
}

/* Object type caches preserve observable inputs even when those inputs do
 * not participate in the language's structural type equality. */
static inline bool euc_record_metadata_equal(const EucRecordType *a, const EucRecordType *b)
{
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16, .metadata = true};
    bool equal = euc_record_type_walk(a, b, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    return equal;
}

/* After language type compatibility is established, an identical physical
 * layout allows a value parameter to reuse its existing private snapshot. */
static inline bool euc_record_layout_equal(const EucRecordType *a, const EucRecordType *b)
{
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16, .layout_only = true};
    bool equal = euc_record_type_walk(a, b, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    return equal;
}

typedef struct EucStorageCell {
    const EucRecordType *type;
    size_t offset, bit_offset, bit_width;
} EucStorageCell;

static inline EucStorageCell euc_record_storage_field(EucStorageCell cell, const EucRecordField *field)
{
    if (field->type->size || field->bit_width)
        cell.offset += field->offset + (cell.bit_offset + field->bit_offset) / 8;
    cell.bit_offset = (cell.bit_offset + field->bit_offset) % 8;
    cell.bit_width = field->bit_width;
    cell.type = field->type;
    return cell;
}

static inline EucStorageCell euc_record_storage_element(EucStorageCell cell, size_t index)
{
    cell.offset += index * cell.type->stride;
    cell.type = cell.type->element;
    cell.bit_width = 0;
    return cell;
}

static inline bool euc_record_storage_complete(EucStorageCell cell)
{
    EucRecordKind kind = cell.type->definition->kind;
    return !cell.bit_width || (kind != EUC_RECORD_ARRAY && kind != EUC_RECORD_STRUCTURE) ||
        cell.bit_width / 8 >= cell.type->size;
}

/* Initialization flags identify physical cells independently of aggregate
 * grouping. Resolve one flag without reading values or allocating metadata. */
static inline bool euc_record_storage_cell(const EucRecordType *type, size_t flag, EucStorageCell *cell)
{
    *cell = (EucStorageCell){.type = type};
    for (;;) {
        type = cell->type;
        if (type->native || flag >= type->flags || !euc_record_storage_complete(*cell)) return false;
        /* A variant frame includes shared control state. It is one storage
         * block regardless of the currently selected payload alternative. */
        if (type->variant_family || type->alternative_count) return flag == 0;
        if (type->definition->kind == EUC_RECORD_ARRAY) {
            if (!type->element->flags) return false;
            *cell = euc_record_storage_element(*cell, flag / type->element->flags);
            flag %= type->element->flags;
        } else if (type->definition->kind == EUC_RECORD_STRUCTURE) {
            const EucRecordField *field = NULL;
            for (size_t i = 0; i < type->field_count; i++) {
                const EucRecordField *candidate = &type->fields[i];
                if (!candidate->is_constant && flag >= candidate->flag_offset &&
                    flag - candidate->flag_offset < candidate->type->flags) {
                    field = candidate;
                    break;
                }
            }
            if (!field) return false;
            flag -= field->flag_offset;
            *cell = euc_record_storage_field(*cell, field);
        } else return type->flags == 1;
    }
}

/* Match the same physical cells in either a whole layout or a contiguous
 * window. Flag positions, byte offsets and bit encodings stay coupled. */
static inline bool euc_record_storage_cells_match(const EucRecordType *target, const EucRecordType *source,
    size_t offset, size_t first, EucRecordComparison *comparison)
{
    if (first > source->flags || target->flags > source->flags - first) return false;
    for (size_t flag = 0; flag < target->flags;) {
        EucStorageCell x, y;
        if (!euc_record_storage_cell(target, flag, &x) || !euc_record_storage_cell(source, first + flag, &y) ||
            x.type->flags != y.type->flags || y.offset < offset || x.offset != y.offset - offset ||
            x.bit_offset != y.bit_offset || x.bit_width != y.bit_width ||
            (x.bit_width > 64 && x.type->definition->kind == EUC_RECORD_INTEGER &&
             (x.type->unsigned_integer != y.type->unsigned_integer || x.type->lower.negative != y.type->lower.negative)) ||
            !euc_record_type_walk(x.type, y.type, comparison)) return false;
        size_t step = x.type->variant_family || x.type->alternative_count ? x.type->flags : 1;
        if (step > target->flags - flag) return false;
        flag += step;
    }
    return true;
}

static inline bool euc_record_storage_regrouped(const EucRecordType *a, const EucRecordType *b,
    EucRecordComparison *comparison)
{
    return a->size == b->size && a->alignment == b->alignment && a->flags == b->flags &&
        !a->contains_native && !b->contains_native &&
        !a->variant_family && !b->variant_family && euc_record_storage_cells_match(a, b, 0, 0, comparison);
}

static inline bool euc_record_storage_payloads(const EucRecordType *a, const EucRecordType *b,
    EucRecordComparison *comparison)
{
    EucRecordType x = *a, y = *b;
    x.variant_family = y.variant_family = NULL;
    /* Keep the graph memo, but never cache addresses of these local roots. */
    return euc_record_type_body(&x, &y, comparison) || euc_record_storage_regrouped(&x, &y, comparison);
}

/* A live storage view shares both bytes and initialization flags. Compare
 * ordinary shapes symbolically first; regrouped aggregates must expose the
 * same physical cell for each shared flag. Pointer identities stay intact. */
static inline bool euc_record_storage_compatible(const EucRecordType *a, const EucRecordType *b)
{
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16,
        .layout_only = true, .storage_view = true};
    bool equal = euc_record_type_walk(a, b, &comparison);
    if (!equal) equal = euc_record_storage_regrouped(a, b, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    return equal;
}

typedef struct EucStorageRange {
    size_t first, end, count;
    bool starts;
} EucStorageRange;

static inline void euc_record_storage_include(EucStorageRange *range, size_t first, size_t count)
{
    if (!count) return;
    if (first < range->first) range->first = first;
    if (first + count > range->end) range->end = first + count;
    range->count += count;
}

/* Select all cells touched by a byte window, including bit cells sharing a
 * byte. Partial leaves are invalid; aggregate grouping does not constrain
 * selection. Full subtrees contribute their flags without expansion. */
static inline bool euc_record_storage_range(EucStorageCell cell, size_t flag,
    size_t begin, size_t end, EucStorageRange *range)
{
    const EucRecordType *type = cell.type;
    size_t size = cell.bit_width ? cell.bit_width / 8 + (cell.bit_width % 8 + cell.bit_offset + 7) / 8 :
        type->size ? type->size + (cell.bit_offset != 0) : 0;
    if (cell.offset >= end || (size ? cell.offset + size <= begin : cell.offset < begin)) return true;
    if (!euc_record_storage_complete(cell) || type->native) return false;
    range->starts |= cell.offset == begin && size != 0;
    if (cell.offset >= begin && size <= end - cell.offset) {
        euc_record_storage_include(range, flag, type->flags);
        return true;
    }
    if (type->variant_family || type->alternative_count) return false;
    EucRecordKind kind = type->definition->kind;
    if (kind == EUC_RECORD_ARRAY) {
        if (!type->stride) return false;
        size_t first = begin > cell.offset ? (begin - cell.offset) / type->stride : 0;
        if (first && cell.bit_offset) first--;
        size_t limit = (end - cell.offset) / type->stride + ((end - cell.offset) % type->stride != 0);
        if (limit > type->length) limit = type->length;
        if (first >= limit) return true;
        if (!euc_record_storage_range(euc_record_storage_element(cell, first),
            flag + first * type->element->flags, begin, end, range)) return false;
        if (limit - first > 1 && !euc_record_storage_range(euc_record_storage_element(cell, limit - 1),
            flag + (limit - 1) * type->element->flags, begin, end, range)) return false;
        if (limit - first > 2)
            euc_record_storage_include(range, flag + (first + 1) * type->element->flags,
                (limit - first - 2) * type->element->flags);
        return true;
    }
    if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < type->field_count; i++) {
            const EucRecordField *field = &type->fields[i];
            if (!field->is_constant && !euc_record_storage_range(euc_record_storage_field(cell, field),
                flag + field->flag_offset, begin, end, range)) return false;
        }
        return true;
    }
    return false;
}

/* A window shares a contiguous flag range as well as its bytes. Compare all
 * selected physical cells so padding cannot conceal an unselected owner. */
static inline bool euc_record_storage_window(const EucRecordType *target, const EucRecordType *source,
    size_t offset, size_t *first)
{
    if (!target->size || !target->flags || target->size == source->size ||
        offset > source->size || target->size > source->size - offset ||
        target->contains_native || source->contains_native || source->variant_family) return false;
    EucStorageRange range = {.first = SIZE_MAX};
    if (!euc_record_storage_range((EucStorageCell){.type = source}, 0, offset, offset + target->size, &range) ||
        !range.starts || !range.count || range.end - range.first != range.count || target->flags != range.count) return false;
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16,
        .layout_only = true, .storage_view = true};
    bool equal = euc_record_storage_cells_match(target, source, offset, range.first, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    if (equal) *first = range.first;
    return equal;
}

static inline bool euc_record_type_assignable(const EucRecordType *destination, const EucRecordType *source)
{
    if (!destination || !source) return false;
    EucRecordTypePair local[16];
    EucRecordComparison comparison = {.pairs = local, .local = local, .capacity = 16, .assignment = true};
    bool compatible = euc_record_type_walk(destination, source, &comparison);
    if (comparison.pairs != local) free(comparison.pairs);
    return compatible;
}

static inline const char *euc_record_type_difference(const EucRecordType *a, const EucRecordType *b,
                                                      const EucRecordField **field)
{
    if (a->variant_family != b->variant_family) return "record variant definitions differ";
    if (a->alternative_count != b->alternative_count) return "record variant tag constraints differ";
    if (a->variant_family && !a->alternative_count &&
        !euc_record_constants_equal(&a->variant_tag, &b->variant_tag)) return "record variant tag values differ";
    if (a->definition->kind != b->definition->kind) return "type constructors differ";
    if (a->definition->kind == EUC_RECORD_POINTER && a->collection != b->collection)
        return "pointer collections differ";
    if (a->definition->identity != b->definition->identity) return "nominal type identities differ";
    if (strcmp(a->definition->symbols, b->definition->symbols)) return "expanded type definitions differ";
    if (a->has_range != b->has_range || (a->has_range &&
        (euc_record_ordinal_compare(a->lower, b->lower) || euc_record_ordinal_compare(a->upper, b->upper))))
        return "subrange bounds differ";
    if (a->parameter_count != b->parameter_count) return "extended parameter counts differ";
    if (a->alternative_count) {
        if (!euc_record_type_equal(a->tag_type, b->tag_type)) return "record variant tag types differ";
        if (a->has_default_tag != b->has_default_tag || (a->has_default_tag &&
            euc_record_ordinal_compare(a->default_tag, b->default_tag))) return "record variant defaults differ";
        for (size_t i = 0; i < a->alternative_count; i++) {
            const EucRecordAlternative *x = &a->alternatives[i], *y = &b->alternatives[i];
            if (x->otherwise != y->otherwise || euc_record_ordinal_compare(x->lower, y->lower) ||
                euc_record_ordinal_compare(x->upper, y->upper)) return "record variant labels differ";
            if (!euc_record_type_equal(x->type, y->type))
                return euc_record_type_difference(x->type, y->type, field);
        }
    }
    if (a->definition->kind == EUC_RECORD_NATIVE && euc_record_native_abi_equal(a->native, b->native) &&
        a->native->equal_context && !a->native->equal_context(a->native_context, b->native_context))
        return "module type identities or arguments differ";
    if (a->definition->kind == EUC_RECORD_ARRAY) {
        if (euc_record_ordinal_compare(a->lower, b->lower) || euc_record_ordinal_compare(a->upper, b->upper))
            return "array bounds differ";
        if (!euc_record_type_equal(a->index, b->index)) return "array index types differ";
        if (!euc_record_type_equal(a->element, b->element))
            return euc_record_type_difference(a->element, b->element, field);
    }
    if (a->definition->kind == EUC_RECORD_STRUCTURE) {
        if (a->field_count != b->field_count) return "record component counts differ";
        for (size_t i = 0; i < a->field_count; i++) {
            const EucRecordField *x = &a->fields[i], *y = &b->fields[i];
            if (strcmp(x->name, y->name)) { *field = x; return "record field names differ"; }
            if (x->is_constant != y->is_constant) { *field = x; return "record component modes differ"; }
            if (!euc_record_type_equal(x->type, y->type)) {
                *field = x; return euc_record_type_difference(x->type, y->type, field);
            }
            if (x->is_constant && !euc_record_constants_equal(&(EucRecordConstant){x->type, x->constant},
                &(EucRecordConstant){y->type, y->constant})) { *field = x; return "constant record component values differ"; }
        }
    }
    for (size_t i = 0; i < a->parameter_count; i++)
        if (!euc_record_constants_equal(&a->parameters[i], &b->parameters[i])) return "extended parameter values differ";
    return "type definitions differ";
}

static inline void euc_record_require_type_for_checked(const EucRecordType *required,
    const EucRecordType *provided, const char *value_kind, bool checked, EUC_RECORD_LOCATION)
{
    if (!EUC_CHECKS || !checked) return;
    if (!required || !provided) euc_fail(EUC_RECORD_HERE, "record type environment is not initialized");
    if (euc_record_type_equal(required, provided)) return;
    const EucRecordField *field = NULL;
    const char *difference = euc_record_type_difference(required, provided, &field);
    EucRecordLocation declaration = field ? field->location : required->definition->location;
    fprintf(stderr, "%s:%zu:%zu: error: %s value requires an identical runtime type: %s\n", file, line, column, value_kind, difference);
    if (field) fprintf(stderr, "%s:%zu:%zu: note: required record field '%s' is declared here\n",
        declaration.file, declaration.line, declaration.column, field->name);
    else fprintf(stderr, "%s:%zu:%zu: note: required type is defined here\n", declaration.file, declaration.line, declaration.column);
    exit(EXIT_FAILURE);
}

static inline void euc_record_require_type_for(const EucRecordType *required,
    const EucRecordType *provided, const char *value_kind, EUC_RECORD_LOCATION)
{
    euc_record_require_type_for_checked(required, provided, value_kind, true, EUC_RECORD_HERE);
}

static inline void euc_record_require_type_checked(const EucRecordType *required,
    const EucRecordType *provided, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_require_type_for_checked(required, provided, "record", checked, EUC_RECORD_HERE);
}

static inline void euc_record_require_type(const EucRecordType *required, const EucRecordType *provided, EUC_RECORD_LOCATION)
{
    euc_record_require_type_checked(required, provided, true, EUC_RECORD_HERE);
}

static inline void euc_record_require_assignable_checked(const EucRecordType *destination,
    const EucRecordType *source, bool checked, EUC_RECORD_LOCATION)
{
    if (!EUC_CHECKS || !checked) return;
    if (!destination || !source) euc_record_require_type(destination, source, EUC_RECORD_HERE);
    if (euc_record_type_assignable(destination, source)) return;
    if (destination->alternative_count && !source->alternative_count &&
        destination->variant_family == source->variant_family && source->variant_tag.type) {
        EucRecordOrdinal tag = euc_record_scalar_read((EucRecordValue){.type = source->variant_tag.type,
            .data = (void *)source->variant_tag.data, .initialized = true}, EUC_RECORD_HERE);
        EucRecordType concrete = *euc_record_variant_alternative(destination, tag, EUC_RECORD_HERE);
        concrete.variant_tag = source->variant_tag;
        euc_record_require_assignable_checked(&concrete, source, checked, EUC_RECORD_HERE);
    }
    euc_record_require_type(destination, source, EUC_RECORD_HERE);
}

static inline void euc_record_require_assignable(const EucRecordType *destination,
    const EucRecordType *source, EUC_RECORD_LOCATION)
{
    euc_record_require_assignable_checked(destination, source, true, EUC_RECORD_HERE);
}

static inline void euc_record_literal_fail(EUC_RECORD_LOCATION, const char *name,
                                            const char *defined_file, size_t defined_line, size_t defined_column)
{
    if (!EUC_CHECKS) return;
    fprintf(stderr, "%s:%zu:%zu: error: record constant component '%s' differs from its type-defined value\n",
        file, line, column, name);
    fprintf(stderr, "%s:%zu:%zu: note: constant record component is defined here\n",
        defined_file, defined_line, defined_column);
    exit(EXIT_FAILURE);
}

static inline bool euc_record_payload_equal(EucRecordValue a, EucRecordValue b, EUC_RECORD_LOCATION)
{
    if (a.type->alternative_count || b.type->alternative_count) {
        if (euc_record_ordinal_compare(euc_record_variant_tag(a, EUC_RECORD_HERE), euc_record_variant_tag(b, EUC_RECORD_HERE))) return false;
        EucRecordType x, y;
        EucRecordConstant xtag, ytag;
        return euc_record_payload_equal(euc_record_variant_view(a, &x, &xtag, EUC_RECORD_HERE),
            euc_record_variant_view(b, &y, &ytag, EUC_RECORD_HERE), EUC_RECORD_HERE);
    }
    if (a.type->native) return a.type->native->equal(a, b, EUC_RECORD_HERE);
    EucRecordKind kind = a.type->definition->kind;
    if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < a.type->field_count; i++)
            if (!a.type->fields[i].is_constant && !euc_record_payload_equal(
                euc_record_field_view(a, i, EUC_RECORD_HERE), euc_record_field_view(b, i, EUC_RECORD_HERE), EUC_RECORD_HERE)) return false;
        return true;
    }
    if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < a.type->length; i++) {
            EucRecordValue x = {.type = a.type->element, .bit_offset = a.bit_offset, .data = (unsigned char *)a.data + i * a.type->stride, .initialized = true};
            EucRecordValue y = {.type = b.type->element, .bit_offset = b.bit_offset, .data = (unsigned char *)b.data + i * b.type->stride, .initialized = true};
            if (!euc_record_payload_equal(x, y, EUC_RECORD_HERE)) return false;
        }
        return true;
    }
    if (kind == EUC_RECORD_POINTER)
        return euc_record_pointer_value_checked(a, false, EUC_RECORD_HERE) == euc_record_pointer_value_checked(b, false, EUC_RECORD_HERE);
    if (kind == EUC_RECORD_SET) {
        for (size_t i = 0; i < euc_set_word_count(a.type->length); i++)
            if (euc_record_set_word(a, i) != euc_record_set_word(b, i)) return false;
        return true;
    }
    if (a.type->definition->kind == EUC_RECORD_REAL)
        return euc_real_from_bits(euc_record_scalar_read_checked(a, false, EUC_RECORD_HERE).magnitude) ==
            euc_real_from_bits(euc_record_scalar_read_checked(b, false, EUC_RECORD_HERE).magnitude);
    return !euc_record_ordinal_compare(euc_record_scalar_read_checked(a, false, EUC_RECORD_HERE), euc_record_scalar_read_checked(b, false, EUC_RECORD_HERE));
}

static inline bool euc_record_value_equal_checked(EucRecordValue a, EucRecordValue b, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_require_type_checked(a.type, b.type, checked, EUC_RECORD_HERE);
    euc_record_value_ready_checked(a, checked, EUC_RECORD_HERE);
    euc_record_value_ready_checked(b, checked, EUC_RECORD_HERE);
    return euc_record_payload_equal(a, b, EUC_RECORD_HERE);
}

static inline bool euc_record_value_equal(EucRecordValue a, EucRecordValue b, EUC_RECORD_LOCATION)
{
    return euc_record_value_equal_checked(a, b, true, EUC_RECORD_HERE);
}

/* Walk variable components backwards. Detaching retires physical frame views
 * during variant replacement; finalization runs the language lifecycle. */
static inline void euc_record_value_retire(EucRecordValue value, bool detach, EUC_RECORD_LOCATION)
{
    if (!value.type->contains_native) return;
    if (value.type->alternative_count && euc_record_variant_tag_initialized(value))
        value.type = euc_record_variant_alternative(value.type,
            euc_record_variant_tag(value, EUC_RECORD_HERE), EUC_RECORD_HERE);
    if (value.type->native) {
        void (*operation)(EucRecordValue, EUC_RECORD_LOCATION) =
            detach ? value.type->native->detach_storage : value.type->native->finalize;
        if (operation) operation(value, EUC_RECORD_HERE);
    } else if (value.type->definition->kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = value.type->field_count; i; i--)
            if (!value.type->fields[i - 1].is_constant)
                euc_record_value_retire(euc_record_field_view(value, i - 1, EUC_RECORD_HERE), detach, EUC_RECORD_HERE);
    } else if (value.type->definition->kind == EUC_RECORD_ARRAY) {
        for (size_t i = value.type->length; i; i--) {
            EucRecordValue element = value;
            element.type = value.type->element;
            element.data = (unsigned char *)value.data + (i - 1) * value.type->stride;
            element.flags = value.flags ? value.flags + (i - 1) * element.type->flags : NULL;
            euc_record_value_retire(element, detach, EUC_RECORD_HERE);
        }
    }
}

static inline void euc_record_value_finalize(EucRecordValue value, EUC_RECORD_LOCATION)
{
    euc_record_value_retire(value, false, EUC_RECORD_HERE);
}

/* The operation entry validates source readiness once. Payload traversal
 * must not reintroduce initialization checks at individual leaves. */
static inline void euc_record_copy_payload_in(EucRecordValue destination, EucRecordValue source,
    EucRecordCopyContext *context, bool checked, EUC_RECORD_LOCATION)
{
    if (destination.type->alternative_count) {
        EucRecordOrdinal selected = euc_record_variant_tag(source, EUC_RECORD_HERE);
        size_t bindings;
        memcpy(&bindings, (unsigned char *)destination.data + destination.type->binding_offset, sizeof bindings);
        if (EUC_CHECKS && checked && (bindings && euc_record_ordinal_compare(euc_record_variant_tag(destination, EUC_RECORD_HERE), selected)))
            euc_check_fail(EUC_RECORD_HERE, "record variant cannot change while a discriminating binding is active");
        EucRecordType provided;
        EucRecordConstant provided_tag;
        EucRecordValue concrete_source = euc_record_variant_view(source, &provided, &provided_tag, EUC_RECORD_HERE);
        EucRecordType required = *euc_record_variant_alternative(destination.type, selected, EUC_RECORD_HERE);
        required.variant_tag = concrete_source.type->variant_tag;
        EucRecordValue concrete_destination = destination;
        concrete_destination.type = &required;
        euc_record_require_assignable_checked(&required, concrete_source.type, checked, EUC_RECORD_HERE);
        bool rebuild = context && !context->snapshot && destination.type->contains_native &&
            (!euc_record_variant_tag_initialized(destination) ||
             euc_record_ordinal_compare(euc_record_variant_tag(destination, EUC_RECORD_HERE), selected));
        if (rebuild) euc_record_value_retire(destination, true, EUC_RECORD_HERE);
        bool snapshot = context && context->snapshot;
        if (context) context->snapshot |= rebuild;
        euc_record_copy_payload_in(concrete_destination, concrete_source, context, checked, EUC_RECORD_HERE);
        if (context) context->snapshot = snapshot;
        euc_record_scalar_write((EucRecordValue){.type = destination.type->tag_type,
            .data = (unsigned char *)destination.data + destination.type->tag_offset,
            .flags = destination.flags ? destination.flags + destination.type->tag_flag : NULL}, selected, EUC_RECORD_HERE);
        return;
    }
    if (destination.type->native) {
        destination.type->native->copy(destination, source, context, EUC_RECORD_HERE);
        return;
    }
    EucRecordKind kind = destination.type->definition->kind;
    if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < destination.type->field_count; i++)
            if (!destination.type->fields[i].is_constant)
                euc_record_copy_payload_in(euc_record_field_view(destination, i, EUC_RECORD_HERE), euc_record_field_view(source, i, EUC_RECORD_HERE), context, checked, EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < destination.type->length; i++) {
            EucRecordValue d = {.type = destination.type->element, .owner = destination.owner,
                .write_hook = destination.write_hook, .bit_offset = destination.bit_offset, .data = (unsigned char *)destination.data + i * destination.type->stride,
                .flags = destination.flags ? destination.flags + i * destination.type->element->flags : NULL};
            EucRecordValue s = {.type = source.type->element, .bit_offset = source.bit_offset, .data = (unsigned char *)source.data + i * source.type->stride, .initialized = true};
            euc_record_copy_payload_in(d, s, context, checked, EUC_RECORD_HERE);
        }
    } else if (kind == EUC_RECORD_POINTER) {
        euc_record_pointer_write(destination, euc_record_pointer_value_checked(source, false, EUC_RECORD_HERE), EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_SET) {
        for (size_t i = 0; i < euc_set_word_count(destination.type->length); i++)
            euc_record_set_store_word(destination, i, euc_record_set_word(source, i));
        euc_record_set_padding(destination);
        if (destination.flags) *destination.flags = true;
    } else euc_record_scalar_write_checked(destination, euc_record_scalar_read_checked(source, false, EUC_RECORD_HERE), checked, EUC_RECORD_HERE);
}

/* Every snapshot is one copy operation, including overlapping assignments. */
static inline void euc_record_copy_payload_mode(EucRecordValue destination, EucRecordValue source,
    bool snapshot, bool checked, EUC_RECORD_LOCATION)
{
    if (!destination.type->contains_native && !source.type->contains_native) {
        euc_record_copy_payload_in(destination, source, NULL, checked, EUC_RECORD_HERE);
        return;
    }
    EucRecordCopyContext context = {.snapshot = snapshot, .checked = checked};
    euc_record_copy_payload_in(destination, source, &context, checked, EUC_RECORD_HERE);
    if (context.finish) context.finish(context.state, EUC_RECORD_HERE);
    euc_memory_release(&context.scratch);
}

static inline void euc_record_copy_payload(EucRecordValue destination, EucRecordValue source, EUC_RECORD_LOCATION)
{
    euc_record_copy_payload_mode(destination, source, true, true, EUC_RECORD_HERE);
}

static inline EucRecordValue euc_record_value_allocate(EucMemoryScope *scope, const EucRecordType *type, EUC_RECORD_LOCATION)
{
    void *data = euc_array_allocate_fields_aligned(scope, 1, type->size ? type->size : 1,
        type->flags, type->alignment, EUC_RECORD_HERE);
    EucRecordValue value = {.type = type, .data = data, .owner = scope,
        .flags = (bool *)((unsigned char *)data + (type->size ? type->size : 1))};
    euc_record_variant_default(value, EUC_RECORD_HERE);
    return value;
}

/* Empty native module arrays retain a physical definition-context slot.
 * This slot never acquires a language value or runs an initializer. */
static inline EucRecordValue euc_record_external_allocate(EucMemoryScope *owner,
    const EucRecordType *type, EUC_RECORD_LOCATION)
{
    EucRecordValue value = euc_record_value_allocate(owner, type, EUC_RECORD_HERE);
    if (type->definition->kind == EUC_RECORD_ARRAY && type->contains_native && !type->size) {
        const EucRecordType *leaf = type;
        while (leaf->element) leaf = leaf->element;
        if (leaf->native) {
            if (leaf->native->copy_context) value.data = leaf->native->copy_context(leaf->native_context, owner, EUC_RECORD_HERE);
            else {
                value.data = euc_array_value_allocate(owner, 1, leaf->size, EUC_RECORD_HERE);
                memset(value.data, 0, leaf->size);
            }
        }
    }
    return value;
}

/* Check native invariants only after the complete payload and reference move. */
static inline void euc_record_value_check(EucRecordValue value, EUC_RECORD_LOCATION)
{
    if (!EUC_CHECKS || !value.type->contains_native) return;
    if (value.type->alternative_count) {
        if (!euc_record_variant_tag_initialized(value)) return;
        value.type = euc_record_variant_alternative(value.type,
            euc_record_variant_tag(value, EUC_RECORD_HERE), EUC_RECORD_HERE);
    }
    if (value.type->native) {
        if (value.type->native->check) value.type->native->check(value, EUC_RECORD_HERE);
    } else if (value.type->definition->kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_value_check(euc_record_field_view(value, i, EUC_RECORD_HERE), EUC_RECORD_HERE);
    } else if (value.type->definition->kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < value.type->length; i++) {
            EucRecordValue element = value;
            element.type = value.type->element;
            element.data = (unsigned char *)value.data + i * value.type->stride;
            element.flags = value.flags ? value.flags + i * element.type->flags : NULL;
            euc_record_value_check(element, EUC_RECORD_HERE);
        }
    }
}

static inline void euc_record_copy_ready(EucRecordValue destination, EucRecordValue source, bool checked, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (destination.readonly)) euc_check_fail(EUC_RECORD_HERE, "assignment requires a writable value");
    euc_record_require_assignable_checked(destination.type, source.type, checked, EUC_RECORD_HERE);
    euc_record_value_ready_checked(source, checked, EUC_RECORD_HERE);
}

static inline void euc_record_copy_prepared(EucRecordValue destination, EucRecordValue source,
    bool snapshot, bool checked, EUC_RECORD_LOCATION)
{
    bool native_copy = true;
#if EUC_POINTER_CONVERTERS
    /* Unchecked views still decode Boolean bytes into valid C values. */
    native_copy = !source.representation_view || (EUC_CHECKS && checked);
#endif
    if (native_copy && !destination.bit_offset && !source.bit_offset && !destination.bit_width && !source.bit_width &&
        !destination.type->contains_native && !source.type->contains_native &&
        !destination.type->contains_variants && !source.type->contains_variants && euc_record_layout_equal(destination.type, source.type)) {
        memmove(destination.data, source.data, source.type->size);
        if (destination.flags)
            for (size_t i = 0; i < destination.type->flags; i++) destination.flags[i] = true;
        return;
    }
    uintptr_t a = (uintptr_t)destination.data, b = (uintptr_t)source.data;
    bool overlap = a >= b ? a - b < source.type->size + (source.bit_offset != 0) :
        b - a < destination.type->size + (destination.bit_offset != 0);
    EucMemoryScope temporary = {0};
    /* Equal language types may have different offsets or representations,
     * even when both views start at the same address. */
    if (overlap) {
        EucRecordValue snapshot = euc_record_value_allocate(&temporary, source.type, EUC_RECORD_HERE);
        euc_record_copy_payload_mode(snapshot, source, true, checked, EUC_RECORD_HERE);
        source = snapshot;
    }
    euc_record_copy_payload_mode(destination, source, snapshot, checked, EUC_RECORD_HERE);
    euc_memory_release(&temporary);
}

/* Native payload adapters inherit legality policy after source preflight. */
static inline void euc_record_value_copy_prepared_checked(EucRecordValue destination, EucRecordValue source,
    bool snapshot, bool checked, EUC_RECORD_LOCATION)
{
    if (snapshot) destination.readonly = false;
    if (EUC_CHECKS && destination.readonly) euc_check_fail(EUC_RECORD_HERE, "assignment requires a writable value");
    euc_record_copy_prepared(destination, source, snapshot, checked, EUC_RECORD_HERE);
    if (!snapshot) euc_record_value_check(destination, EUC_RECORD_HERE);
}

static inline void euc_record_value_copy_mode_checked(EucRecordValue destination, EucRecordValue source,
    bool snapshot, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_copy_ready(destination, source, checked, EUC_RECORD_HERE);
    euc_record_copy_prepared(destination, source, snapshot, checked, EUC_RECORD_HERE);
}

static inline void euc_record_value_copy_checked(EucRecordValue destination, EucRecordValue source, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_value_copy_mode_checked(destination, source, false, checked, EUC_RECORD_HERE);
    euc_record_value_check(destination, EUC_RECORD_HERE);
}

static inline void euc_record_value_snapshot_checked(EucRecordValue destination, EucRecordValue source, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_value_copy_mode_checked(destination, source, true, checked, EUC_RECORD_HERE);
}

static inline void euc_record_value_copy_mode(EucRecordValue destination, EucRecordValue source,
    bool snapshot, EUC_RECORD_LOCATION)
{
    euc_record_value_copy_mode_checked(destination, source, snapshot, true, EUC_RECORD_HERE);
}

static inline void euc_record_value_copy(EucRecordValue destination, EucRecordValue source, EUC_RECORD_LOCATION)
{
    euc_record_value_copy_checked(destination, source, true, EUC_RECORD_HERE);
}

static inline void euc_record_value_snapshot(EucRecordValue destination, EucRecordValue source, EUC_RECORD_LOCATION)
{
    euc_record_value_snapshot_checked(destination, source, true, EUC_RECORD_HERE);
}

static inline void euc_record_value_initialize(EucRecordValue value, EUC_RECORD_LOCATION)
{
    if (EUC_CHECKS && (value.readonly)) euc_check_fail(EUC_RECORD_HERE, "initialization requires a writable value");
    euc_record_variant_default(value, EUC_RECORD_HERE);
    if (value.type->alternative_count && euc_record_variant_tag_initialized(value)) {
        EucRecordType concrete;
        EucRecordConstant tag;
        euc_record_value_initialize(euc_record_variant_view(value, &concrete, &tag, EUC_RECORD_HERE), EUC_RECORD_HERE);
        return;
    }
    if (value.type->initialize) { value.type->initialize(value, EUC_RECORD_HERE); return; }
    if (value.type->definition->kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_value_initialize(euc_record_field_view(value, i, EUC_RECORD_HERE), EUC_RECORD_HERE);
    } else if (value.type->definition->kind == EUC_RECORD_ARRAY)
        for (size_t i = 0; i < value.type->length; i++) {
            EucRecordValue element = {.type = value.type->element, .bit_offset = value.bit_offset, .data = (unsigned char *)value.data + i * value.type->stride,
                .flags = value.flags ? value.flags + i * value.type->element->flags : NULL,
                .owner = value.owner, .write_hook = value.write_hook};
            euc_record_value_initialize(element, EUC_RECORD_HERE);
        }
}

typedef struct EucRecordTypeMemo {
    const EucRecordType *source;
    EucRecordType *copy;
} EucRecordTypeMemo;

typedef struct EucRecordConstantMemo {
    EucRecordConstant source, copy;
} EucRecordConstantMemo;

typedef struct EucRecordFreeze {
    EucMemoryScope *owner;
    EucRecordTypeMemo *types;
    size_t count, capacity;
    EucRecordConstantMemo *constants;
    size_t constant_count, constant_capacity;
} EucRecordFreeze;

static inline EucRecordType *euc_record_freeze_type(EucRecordFreeze *freeze,
                                                   const EucRecordType *source, EUC_RECORD_LOCATION);

static inline EucRecordConstant euc_record_freeze_constant(EucRecordFreeze *freeze,
                                                           EucRecordConstant source, EUC_RECORD_LOCATION)
{
    for (size_t i = 0; i < freeze->constant_count; i++)
        if (freeze->constants[i].source.type == source.type && freeze->constants[i].source.data == source.data)
            return freeze->constants[i].copy;
    const EucRecordType *type = euc_record_freeze_type(freeze, source.type, EUC_RECORD_HERE);
    EucRecordValue copy = euc_record_external_allocate(freeze->owner, type, EUC_RECORD_HERE);
    euc_record_copy_payload(copy, (EucRecordValue){.type = source.type, .data = (void *)source.data, .initialized = true}, EUC_RECORD_HERE);
    if (freeze->constant_count == freeze->constant_capacity) {
        size_t capacity = freeze->constant_capacity ? freeze->constant_capacity * 2 : 16;
        if (capacity < freeze->constant_capacity || capacity > (size_t)PTRDIFF_MAX / sizeof(*freeze->constants))
            euc_fail(EUC_RECORD_HERE, "record constant environment exceeds the native domain");
        EucRecordConstantMemo *constants = realloc(freeze->constants, capacity * sizeof(*constants));
        if (!constants) euc_fail(EUC_RECORD_HERE, "out of memory while freezing record constants");
        freeze->constants = constants; freeze->constant_capacity = capacity;
    }
    EucRecordConstant result = {type, copy.data};
    freeze->constants[freeze->constant_count++] = (EucRecordConstantMemo){source, result};
    return result;
}

static inline void euc_record_fill_type(EucRecordFreeze *freeze, EucRecordType *copy,
                                         const EucRecordType *source, EUC_RECORD_LOCATION)
{
    *copy = *source; copy->owner = freeze->owner; copy->result_context = NULL;
    if (source->native && source->native->copy_context)
        copy->native_context = source->native->copy_context(source->native_context, freeze->owner, EUC_RECORD_HERE);
    if (source->variant_tag.type)
        copy->variant_tag = euc_record_freeze_constant(freeze, source->variant_tag, EUC_RECORD_HERE);
    if (source->tag_type) copy->tag_type = euc_record_freeze_type(freeze, source->tag_type, EUC_RECORD_HERE);
    if (source->alternative_count) {
        EucRecordAlternative *alternatives = euc_array_value_allocate(freeze->owner, source->alternative_count, sizeof(*alternatives), EUC_RECORD_HERE);
        copy->alternatives = alternatives;
        for (size_t i = 0; i < source->alternative_count; i++) {
            alternatives[i] = source->alternatives[i];
            alternatives[i].type = euc_record_freeze_type(freeze, source->alternatives[i].type, EUC_RECORD_HERE);
        }
    }
    if (source->index) copy->index = euc_record_freeze_type(freeze, source->index, EUC_RECORD_HERE);
    if (source->element) copy->element = euc_record_freeze_type(freeze, source->element, EUC_RECORD_HERE);
    if (source->collection_arguments)
        copy->collection_arguments = euc_record_freeze_type(freeze, source->collection_arguments, EUC_RECORD_HERE);
    if (source->field_count) {
        EucRecordField *fields = euc_array_value_allocate(freeze->owner, source->field_count, sizeof(*fields), EUC_RECORD_HERE);
        copy->fields = fields;
        for (size_t i = 0; i < source->field_count; i++) {
            fields[i] = source->fields[i];
            fields[i].type = euc_record_freeze_type(freeze, source->fields[i].type, EUC_RECORD_HERE);
            if (fields[i].is_constant) fields[i].constant = euc_record_freeze_constant(freeze,
                (EucRecordConstant){source->fields[i].type, source->fields[i].constant}, EUC_RECORD_HERE).data;
        }
    }
    if (source->parameter_count) {
        EucRecordConstant *parameters = euc_array_value_allocate(freeze->owner, source->parameter_count, sizeof(*parameters), EUC_RECORD_HERE);
        copy->parameters = parameters;
        for (size_t i = 0; i < source->parameter_count; i++)
            parameters[i] = euc_record_freeze_constant(freeze, source->parameters[i], EUC_RECORD_HERE);
    }
    if (source->environment_count) {
        EucRecordConstant *environment = euc_array_value_allocate(freeze->owner, source->environment_count, sizeof(*environment), EUC_RECORD_HERE);
        copy->environment = environment;
        for (size_t i = 0; i < source->environment_count; i++)
            environment[i] = euc_record_freeze_constant(freeze, source->environment[i], EUC_RECORD_HERE);
    }
}

static inline EucRecordType *euc_record_freeze_type(EucRecordFreeze *freeze,
                                                   const EucRecordType *source, EUC_RECORD_LOCATION)
{
    if (source->owner && source->owner == freeze->owner) return (EucRecordType *)source;
    for (size_t i = 0; i < freeze->count; i++)
        if (freeze->types[i].source == source) return freeze->types[i].copy;
    if (freeze->count == freeze->capacity) {
        size_t capacity = freeze->capacity ? freeze->capacity * 2 : 16;
        if (capacity < freeze->capacity || capacity > (size_t)PTRDIFF_MAX / sizeof(*freeze->types))
            euc_fail(EUC_RECORD_HERE, "record type environment exceeds the native domain");
        EucRecordTypeMemo *types = realloc(freeze->types, capacity * sizeof(*types));
        if (!types) euc_fail(EUC_RECORD_HERE, "out of memory while freezing a record type");
        freeze->types = types; freeze->capacity = capacity;
    }
    EucRecordType *copy = euc_array_value_allocate(freeze->owner, 1, sizeof(*copy), EUC_RECORD_HERE);
    *copy = *source; copy->owner = freeze->owner;
    /* Register the root before freezing children: a tag can itself grow
     * the memo table or refer back to a descriptor already being copied. */
    freeze->types[freeze->count++] = (EucRecordTypeMemo){source, copy};
    euc_record_fill_type(freeze, copy, source, EUC_RECORD_HERE);
    return copy;
}

static inline const EucRecordType *euc_record_type_freeze(EucMemoryScope *owner, const EucRecordType *source, EUC_RECORD_LOCATION)
{
    if (!owner) euc_fail(EUC_RECORD_HERE, "record type environment requires an owning memory scope");
    if (source->owner && source->owner == owner) return source;
    EucRecordFreeze freeze = {.owner = owner};
    EucRecordType *copy = euc_record_freeze_type(&freeze, source, EUC_RECORD_HERE);
    free(freeze.types); free(freeze.constants);
    return copy;
}

/* Unlike freeze's owned-graph reuse, capture always creates a fresh root.
 * This contract lets generated routines return type data without returning
 * the address of a borrowed local descriptor on any path. */
static inline const EucRecordType *euc_record_type_capture(EucMemoryScope *owner,
                                                           const EucRecordType *source, EUC_RECORD_LOCATION)
{
    if (!owner) euc_fail(EUC_RECORD_HERE, "record type environment requires an owning memory scope");
    EucRecordType *copy = euc_array_value_allocate(owner, 1, sizeof(*copy), EUC_RECORD_HERE);
    EucRecordFreeze freeze = {.owner = owner, .count = 1, .capacity = 16};
    freeze.types = malloc(freeze.capacity * sizeof(*freeze.types));
    if (!freeze.types) euc_fail(EUC_RECORD_HERE, "out of memory while capturing a record type");
    freeze.types[0] = (EucRecordTypeMemo){source, copy};
    euc_record_fill_type(&freeze, copy, source, EUC_RECORD_HERE);
    free(freeze.types); free(freeze.constants);
    return copy;
}

/* A stored binding borrows data but must retain its own type and diagnostic
 * metadata when its defining converter or snapshot scope ends. */
static inline EucRecordValue euc_record_binding_capture(EucMemoryScope *owner,
    EucRecordValue value, EUC_RECORD_LOCATION)
{
    if (!value.type) return value;
    if (value.field) {
        static const EucRecordDefinition definition = {EUC_RECORD_STRUCTURE, "binding metadata", NULL, {"", 0, 0}};
        EucRecordType wrapper = {.definition = &definition, .fields = value.field, .field_count = 1};
        const EucRecordType *saved = euc_record_type_capture(owner, &wrapper, EUC_RECORD_HERE);
        value.field = saved->fields; value.type = saved->fields[0].type;
    } else value.type = euc_record_type_capture(owner, value.type, EUC_RECORD_HERE);
    return value;
}

static inline EucRecordValue euc_record_value_clone_checked(EucMemoryScope *owner, EucRecordValue source, bool checked, EUC_RECORD_LOCATION)
{
    euc_record_value_ready_checked(source, checked, EUC_RECORD_HERE);
    const EucRecordType *type = euc_record_type_freeze(owner, source.type, EUC_RECORD_HERE);
    EucRecordValue copy = euc_record_value_allocate(owner, type, EUC_RECORD_HERE);
    euc_record_copy_payload_mode(copy, source, true, checked, EUC_RECORD_HERE);
    return copy;
}

static inline EucRecordValue euc_record_value_clone(EucMemoryScope *owner, EucRecordValue source, EUC_RECORD_LOCATION)
{
    return euc_record_value_clone_checked(owner, source, true, EUC_RECORD_HERE);
}

/* Follow only the selected payload. Structural tag validity remains necessary
 * without optional checks, since later copies must select a real layout. */
typedef enum EucRepresentationMode {
    EUC_REPRESENTATION_READ, EUC_REPRESENTATION_CONVERTER, EUC_REPRESENTATION_NORMALIZE,
    EUC_REPRESENTATION_PACKED
} EucRepresentationMode;

static inline void euc_record_representation_finish_checked(EucRecordValue value, EucRepresentationMode mode,
    const char *message, bool checked, EUC_RECORD_LOCATION)
{
    bool normalize = mode == EUC_REPRESENTATION_NORMALIZE;
    bool packed = mode == EUC_REPRESENTATION_PACKED;
    if (packed && !value.type->contains_packed && !value.bit_width && !value.bit_offset) return;
    if (packed && value.type->native) return;
    if (!packed && value.type->contains_native)
        euc_fail(EUC_RECORD_HERE, "native components have no standard machine representation");
    /* Normalization initializes private result storage, including readonly views. */
    if (normalize) value.readonly = false;
    if (value.type->alternative_count) {
        EucRecordValue tag = {.type = value.type->tag_type, .initialized = true,
            .data = (unsigned char *)value.data + value.type->tag_offset};
        euc_record_representation_finish_checked(tag, mode, message, checked, EUC_RECORD_HERE);
        EucRecordOrdinal selected = euc_record_scalar_read_checked(tag, checked, EUC_RECORD_HERE);
        const EucRecordType *alternative = NULL, *fallback = NULL;
        for (size_t i = 0; i < value.type->alternative_count; i++) {
            const EucRecordAlternative *arm = &value.type->alternatives[i];
            if (arm->otherwise) fallback = arm->type;
            else if (euc_record_ordinal_compare(selected, arm->lower) >= 0 &&
                     euc_record_ordinal_compare(selected, arm->upper) <= 0) {
                alternative = arm->type;
                break;
            }
        }
        if (!alternative) alternative = fallback;
        if (!alternative) euc_fail(EUC_RECORD_HERE, "converter tag does not select a record alternative");
        if (normalize) {
            size_t zero = 0;
            memcpy((unsigned char *)value.data + value.type->binding_offset, &zero, sizeof zero);
        }
        value.type = alternative;
    }
    if (!(EUC_CHECKS && checked) && !normalize && !value.type->contains_variants) return;
    EucRecordKind kind = value.type->definition->kind;
    if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_representation_finish_checked(euc_record_field_view(value, i, EUC_RECORD_HERE), mode, message, checked, EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < value.type->length; i++) {
            EucRecordValue element = value;
            element.type = value.type->element;
            element.bit_width = 0;
            element.data = (unsigned char *)value.data + i * value.type->stride;
            element.flags = value.flags ? value.flags + i * element.type->flags : NULL;
            euc_record_representation_finish_checked(element, mode, message, checked, EUC_RECORD_HERE);
        }
    } else if (kind == EUC_RECORD_SET) {
        if (mode != EUC_REPRESENTATION_READ && !packed) {
            for (size_t i = 0; i < euc_set_word_count(value.type->length); i++)
                euc_record_set_store_word(value, i, euc_record_set_word(value, i));
            euc_record_set_padding(value);
        }
    } else if (kind != EUC_RECORD_POINTER && ((EUC_CHECKS && checked) || (normalize && kind == EUC_RECORD_BOOLEAN))) {
        if (!packed && checked) euc_record_ready_message(value, NULL, EUC_RECORD_HERE);
        EucRecordOrdinal scalar = euc_record_scalar_decode(value, checked, EUC_RECORD_HERE);
        if (packed) return;
        if (EUC_CHECKS && checked && ((value.type->has_range && (euc_record_ordinal_compare(scalar, value.type->lower) < 0 ||
            euc_record_ordinal_compare(scalar, value.type->upper) > 0)) ||
            (kind == EUC_RECORD_CHAR && (scalar.magnitude > UINT32_C(0x10ffff) ||
                (scalar.magnitude >= UINT32_C(0xd800) && scalar.magnitude <= UINT32_C(0xdfff))))))
            euc_check_fail(EUC_RECORD_HERE, message);
        if (normalize && kind == EUC_RECORD_BOOLEAN)
            euc_record_scalar_write_checked(value, (EucRecordOrdinal){scalar.magnitude != 0, false}, checked, EUC_RECORD_HERE);
    }
}

static inline void euc_record_representation_finish(EucRecordValue value, EucRepresentationMode mode,
    const char *message, EUC_RECORD_LOCATION)
{
    euc_record_representation_finish_checked(value, mode, message, true, EUC_RECORD_HERE);
}

/* Decode bytes before forming typed C values. Legality assertions follow the
 * ordinary converter policy; Boolean reads still produce canonical values. */
static inline void euc_record_external_scalar_error(EucRecordValue value,
    EucRecordOrdinal scalar, const char *message, bool range, EUC_RECORD_LOCATION)
{
    fprintf(stderr, "%s:%zu:%zu: error: %s", file, line, column, message);
    if (value.field) fprintf(stderr, " for field '%s'", value.field->name);
    fputs(" (value ", stderr);
    euc_diagnostic_integer(scalar.negative ? UINT64_C(0) - scalar.magnitude : scalar.magnitude, !scalar.negative);
    if (range && value.type->has_range) {
        fputs(", range ", stderr);
        EucRecordOrdinal lower = value.type->lower, upper = value.type->upper;
        euc_diagnostic_integer(lower.negative ? UINT64_C(0) - lower.magnitude : lower.magnitude, !lower.negative);
        fputs(" .. ", stderr);
        euc_diagnostic_integer(upper.negative ? UINT64_C(0) - upper.magnitude : upper.magnitude, !upper.negative);
    }
    fputs(")\n", stderr);
    if (value.field) {
        EucRecordLocation declaration = value.field->location;
        fprintf(stderr, "%s:%zu:%zu: note: module field '%s' is declared here\n",
            declaration.file, declaration.line, declaration.column, value.field->name);
    }
    exit(EXIT_FAILURE);
}

static inline EucRecordOrdinal euc_record_external_scalar_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
    if (checked) euc_record_ready_message(value, NULL, EUC_RECORD_HERE);
    EucRecordKind kind = value.type->definition->kind;
    if (EUC_CHECKS && checked && kind == EUC_RECORD_BOOLEAN && !value.bit_width && !value.bit_offset &&
        *(const unsigned char *)value.data > 1)
        euc_record_external_scalar_error(value, (EucRecordOrdinal){*(const unsigned char *)value.data, false},
            "invalid Boolean representation in external module value", true, EUC_RECORD_HERE);
    EucRecordOrdinal scalar = euc_record_scalar_decode(value, checked, EUC_RECORD_HERE);
    if (EUC_CHECKS && checked && value.type->has_range && (euc_record_ordinal_compare(scalar, value.type->lower) < 0 ||
        euc_record_ordinal_compare(scalar, value.type->upper) > 0))
        euc_record_external_scalar_error(value, scalar,
            "scalar representation is outside the external module field type", true, EUC_RECORD_HERE);
    if (EUC_CHECKS && checked && kind == EUC_RECORD_CHAR && (scalar.magnitude > UINT32_C(0x10ffff) ||
        (scalar.magnitude >= UINT32_C(0xd800) && scalar.magnitude <= UINT32_C(0xdfff))))
        euc_record_external_scalar_error(value, scalar,
            "invalid Unicode scalar value in external module field", false, EUC_RECORD_HERE);
    return scalar;
}

static inline EucRecordOrdinal euc_record_external_scalar(EucRecordValue value, EUC_RECORD_LOCATION)
{
    return euc_record_external_scalar_checked(value, true, EUC_RECORD_HERE);
}

static inline void euc_record_converter_finish_checked(EucRecordValue value, bool normalize,
    bool checked, EUC_RECORD_LOCATION)
{
    euc_record_representation_finish_checked(value, normalize ? EUC_REPRESENTATION_NORMALIZE : EUC_REPRESENTATION_CONVERTER,
        "converter result is outside the target type", checked, EUC_RECORD_HERE);
}

static inline void euc_record_converter_finish(EucRecordValue value, bool normalize, EUC_RECORD_LOCATION)
{
    euc_record_converter_finish_checked(value, normalize, true, EUC_RECORD_HERE);
}

static inline void euc_record_view_ready_checked(EucRecordValue value, bool checked, EUC_RECORD_LOCATION)
{
#if EUC_POINTER_CONVERTERS
    EucRecordKind kind = value.type->definition->kind;
    if (EUC_CHECKS && checked && value.representation_view && !value.type->contains_native &&
        (kind == EUC_RECORD_ARRAY || kind == EUC_RECORD_STRUCTURE)) {
        value.representation_view = false;
        euc_record_representation_finish(value, EUC_REPRESENTATION_READ,
            "storage view representation is outside its declared type", EUC_RECORD_HERE);
        return;
    }
#else
    (void)value; (void)checked; (void)file; (void)line; (void)column;
#endif
    if (EUC_CHECKS && checked && (value.type->contains_packed || value.bit_width || value.bit_offset))
        euc_record_representation_finish(value, EUC_REPRESENTATION_PACKED,
            "machine field representation is outside its declared type", EUC_RECORD_HERE);
}

static inline void euc_record_view_ready(EucRecordValue value, EUC_RECORD_LOCATION)
{
    euc_record_view_ready_checked(value, true, EUC_RECORD_HERE);
}

/* Normalize unchecked Boolean bytes and set padding before native aggregate
 * copies preserve their representations. Open variants also need fresh state. */
static inline void euc_record_converter_normalize_booleans(EucRecordValue value, EUC_RECORD_LOCATION)
{
    euc_record_converter_finish(value, true, EUC_RECORD_HERE);
}

static inline void euc_record_converter_bytes(void *destination, EucRecordValue source, size_t count)
{
    if (!count) return;
    const unsigned char *input = (const unsigned char *)source.data + source.bit_offset / 8;
    unsigned shift = (unsigned)(source.bit_offset % 8);
    if (!shift) { if (destination != input) memcpy(destination, input, count); }
    else for (size_t i = 0; i < count; i++) {
        unsigned raw = input[i] >> shift;
        raw |= (unsigned)input[i + 1] << (8 - shift);
        ((unsigned char *)destination)[i] = (unsigned char)raw;
    }
}

#if EUC_POINTER_CONVERTERS
/* This walks only physical pointer leaves of private converter storage.
 * Neither numeric addresses nor scratch bytes own language references. */
static inline void euc_record_converter_pointers_checked(EucRecordValue value, bool encode, bool checked, EUC_RECORD_LOCATION)
{
    if (!value.type->contains_pointers) return;
    EucRecordType concrete;
    EucRecordConstant tag;
    value = euc_record_variant_view_checked(value, &concrete, &tag, checked, EUC_RECORD_HERE);
    value.readonly = false;
    EucRecordKind kind = value.type->definition->kind;
    if (kind == EUC_RECORD_POINTER) {
        const EucPointerCodec *codec = value.type->pointer_codec;
        if (!codec) euc_fail(EUC_RECORD_HERE, "pointer converter requires address metadata");
        static const EucRecordDefinition definition = {EUC_RECORD_INTEGER, "address", NULL, {"<pointer converter>", 1, 1}};
        EucRecordType type = euc_record_scalar_type(&definition, true);
        EucRecordValue word = value; word.type = &type;
        uint64_t bits = euc_record_unsigned_value_checked(word, checked, EUC_RECORD_HERE);
        EucPointer pointer;
        if (encode) {
            memcpy(&pointer, &bits, sizeof pointer);
            bits = codec->encode(value.type->collection, pointer, checked, EUC_RECORD_HERE);
        } else {
            pointer = codec->decode(value.type, bits, EUC_RECORD_HERE);
            memcpy(&bits, &pointer, sizeof bits);
        }
        euc_record_scalar_write_checked(word, (EucRecordOrdinal){bits, false}, checked, EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_converter_pointers_checked(euc_record_field_view(value, i, EUC_RECORD_HERE), encode, checked, EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < value.type->length; i++) {
            EucRecordValue element = value;
            element.type = value.type->element; element.bit_width = 0;
            element.data = (unsigned char *)value.data + i * value.type->stride;
            element.flags = value.flags ? value.flags + i * element.type->flags : NULL;
            euc_record_converter_pointers_checked(element, encode, checked, EUC_RECORD_HERE);
        }
    }
}
static inline void euc_record_converter_pointers(EucRecordValue value, bool encode, EUC_RECORD_LOCATION)
{
    euc_record_converter_pointers_checked(value, encode, true, EUC_RECORD_HERE);
}

#endif

static inline void euc_record_convert_into_checked(EucRecordValue destination, EucRecordValue source,
    const EucRecordType *source_type, bool checked, EUC_RECORD_LOCATION)
{
    if (!source_type) source_type = source.type;
    if (destination.type->contains_native || source.type->contains_native || source_type->contains_native)
        euc_fail(EUC_RECORD_HERE, "native components have no standard machine representation");
    if (EUC_CHECKS && checked && destination.type->size != source_type->size)
        euc_check_fail(EUC_RECORD_HERE, "converter source and target have different sizes");
    euc_record_value_ready_checked(source, checked, EUC_RECORD_HERE);
    EucMemoryScope temporary = {0};
    if (source_type->contains_variants || source.type->contains_variants ||
        (source_type != source.type && !euc_record_layout_equal(source_type, source.type))) {
        /* Copy into the declared representation, zeroing padding, inactive
         * payload and binding counters without modifying the live source. */
        if (!euc_record_type_assignable(source_type, source.type))
            euc_fail(EUC_RECORD_HERE, "converter source has an incompatible storage representation");
        euc_record_converter_finish_checked(source, false, checked, EUC_RECORD_HERE);
        EucRecordValue snapshot = euc_record_value_allocate(&temporary, source_type, EUC_RECORD_HERE);
        euc_record_copy_payload_mode(snapshot, source, false, checked, EUC_RECORD_HERE);
        source = snapshot;
    }
#if EUC_POINTER_CONVERTERS
    if (source.type->contains_pointers) {
        EucRecordValue encoded = source;
        /* Converter results have private storage. Encode there directly
         * when it fits; only an unchecked size mismatch needs scratch space. */
        encoded.data = destination.type->size >= source.type->size ? destination.data :
            euc_array_value_allocate(&temporary, 1, source.type->size ? source.type->size : 1, EUC_RECORD_HERE);
        encoded.flags = NULL; encoded.initialized = true; encoded.readonly = false;
        encoded.bit_offset = encoded.bit_width = 0; encoded.write_hook = (EucInvariant){0};
        euc_record_converter_bytes(encoded.data, source, source.type->size);
        euc_record_converter_pointers_checked(encoded, true, checked, EUC_RECORD_HERE);
        source = encoded;
    }
#endif
    size_t count = destination.type->size < source.type->size ? destination.type->size : source.type->size;
    euc_record_converter_bytes(destination.data, source, count);
    euc_memory_release(&temporary);
    if (destination.flags)
        for (size_t i = 0; i < destination.type->flags; i++) destination.flags[i] = true;
    destination.initialized = true;
#if EUC_POINTER_CONVERTERS
    euc_record_converter_pointers_checked(destination, false, checked, EUC_RECORD_HERE);
#endif
    euc_record_converter_finish_checked(destination, destination.type->contains_variants, checked, EUC_RECORD_HERE);
    if (destination.type->definition->kind == EUC_RECORD_BOOLEAN) {
        bool normalized = ((const unsigned char *)destination.data)[0] != 0;
        memcpy(destination.data, &normalized, sizeof normalized);
    }
}

static inline void euc_record_convert_into(EucRecordValue destination, EucRecordValue source,
    const EucRecordType *source_type, EUC_RECORD_LOCATION)
{
    euc_record_convert_into_checked(destination, source, source_type, true, EUC_RECORD_HERE);
}

/* Rebuild only branches whose physical leaves include native module frames.
 * Semantic arguments and constants stay in their original type context. */
static inline EucRecordType *euc_record_external_type_walk(EucRecordFreeze *context,
    const EucRecordType *source, size_t depth, EUC_RECORD_LOCATION)
{
    if (depth >= 128) euc_fail(EUC_RECORD_HERE, "external aggregate type nesting exceeds the supported depth");
    for (size_t i = 0; i < context->count; i++)
        if (context->types[i].source == source) return context->types[i].copy;
    if (context->count == context->capacity) {
        size_t capacity = context->capacity ? context->capacity * 2 : 16;
        EucRecordTypeMemo *types = realloc(context->types, capacity * sizeof(*types));
        if (!types) euc_fail(EUC_RECORD_HERE, "out of memory while preparing external aggregate types");
        context->types = types; context->capacity = capacity;
    }
    EucRecordType *copy = euc_array_value_allocate(context->owner, 1, sizeof(*copy), EUC_RECORD_HERE);
    context->types[context->count++] = (EucRecordTypeMemo){source, copy};
    *copy = *source;
    if (source->native) {
        const EucRecordExternalOperations *operations = source->native->external;
        if (!operations || !operations->type) euc_fail(EUC_RECORD_HERE, "module component has no external payload adapter");
        *copy = *operations->type(source, context->owner, EUC_RECORD_HERE);
        if (source->parameter_count > SIZE_MAX - copy->parameter_count)
            euc_fail(EUC_RECORD_HERE, "external module parameter count exceeds the native domain");
        size_t count = source->parameter_count + copy->parameter_count;
        if (count) {
            EucRecordConstant *parameters = euc_array_value_allocate(context->owner, count, sizeof(*parameters), EUC_RECORD_HERE);
            if (source->parameter_count) memcpy(parameters, source->parameters, source->parameter_count * sizeof(*parameters));
            if (copy->parameter_count) memcpy(parameters + source->parameter_count, copy->parameters, copy->parameter_count * sizeof(*parameters));
            copy->parameters = parameters; copy->parameter_count = count;
        }
        copy->environment = source->environment;
        copy->environment_count = source->environment_count;
        copy->argument_offset = source->argument_offset;
        copy->argument_count = source->argument_count;
        copy->argument_binding_offset = source->argument_binding_offset;
        copy->collection_arguments = source->collection_arguments;
        return copy;
    }
    EucRecordType layout = *source;
    if (source->alternative_count) {
        EucRecordAlternative *arms = euc_array_value_allocate(context->owner, source->alternative_count, sizeof(*arms), EUC_RECORD_HERE);
        for (size_t i = 0; i < source->alternative_count; i++) {
            arms[i] = source->alternatives[i];
            if (arms[i].type->contains_native)
                arms[i].type = euc_record_external_type_walk(context, arms[i].type, depth + 1, EUC_RECORD_HERE);
        }
        layout = euc_record_variant_type(source->definition, source->variant_family, source->tag_type,
            arms, source->alternative_count, source->field_count, source->has_default_tag, source->default_tag, EUC_RECORD_HERE);
        copy->alternatives = arms; copy->fields = layout.fields;
        copy->tag_offset = layout.tag_offset; copy->tag_flag = layout.tag_flag;
        copy->binding_offset = layout.binding_offset;
    } else if (source->definition->kind == EUC_RECORD_ARRAY) {
        const EucRecordType *element = source->element->contains_native ?
            euc_record_external_type_walk(context, source->element, depth + 1, EUC_RECORD_HERE) : source->element;
        layout = euc_record_array_type(source->definition, source->index, element, source->lower, source->upper, EUC_RECORD_HERE);
        copy->element = element; copy->stride = layout.stride;
    } else if (source->definition->kind == EUC_RECORD_STRUCTURE) {
        EucRecordField *fields = euc_array_value_allocate(context->owner, source->field_count, sizeof(*fields), EUC_RECORD_HERE);
        for (size_t i = 0; i < source->field_count; i++) {
            fields[i] = source->fields[i];
            if (!fields[i].is_constant && fields[i].type->contains_native)
                fields[i].type = euc_record_external_type_walk(context, fields[i].type, depth + 1, EUC_RECORD_HERE);
        }
        layout = euc_record_structure_type(source->definition, fields, source->field_count, EUC_RECORD_HERE);
        copy->fields = fields;
    }
    copy->size = layout.size; copy->alignment = layout.alignment; copy->flags = layout.flags;
    copy->contains_packed = layout.contains_packed;
    copy->contains_native = false; copy->contains_references = false;
    copy->owner = NULL; copy->result_context = NULL; copy->initialize = NULL;
    return copy;
}

static inline const EucRecordType *euc_record_external_type(EucMemoryScope *owner,
    const EucRecordType *source, EUC_RECORD_LOCATION)
{
    if (!source->contains_native) return source;
    EucRecordFreeze context = {.owner = owner};
    EucRecordType *type = euc_record_external_type_walk(&context, source, 0, EUC_RECORD_HERE);
    free(context.types);
    return type;
}

static inline EucRecordValue euc_record_external_element(EucRecordValue value, size_t index)
{
    value.data = (unsigned char *)value.data + index * value.type->stride;
    if (value.flags) value.flags += index * value.type->element->flags;
    value.type = value.type->element;
    return value;
}

/* The native and wire trees have the same language fields but different
 * offsets and strides. Never copy a native frame as representation bytes. */
static inline void euc_record_external_transfer_checked(EucRecordValue value, EucRecordValue wire,
    bool decoding, bool checked, EUC_RECORD_LOCATION)
{
    value.readonly = wire.readonly = false;
    if (value.type->native) {
        const EucRecordExternalOperations *operations = value.type->native->external;
        if (!operations || !operations->transfer) euc_fail(EUC_RECORD_HERE, "module component has no external payload adapter");
        operations->transfer(value, wire, decoding, checked, EUC_RECORD_HERE);
        if (decoding && value.flags)
            for (size_t i = 0; i < value.type->flags; i++) value.flags[i] = true;
        return;
    }
    if (value.type->alternative_count) {
        EucRecordValue source = decoding ? wire : value;
        EucRecordOrdinal tag = euc_record_variant_tag_checked(source, checked, EUC_RECORD_HERE);
        EucRecordValue destination = decoding ? value : wire;
        euc_record_scalar_write_checked((EucRecordValue){.type = destination.type->tag_type,
            .data = (unsigned char *)destination.data + destination.type->tag_offset,
            .flags = destination.flags ? destination.flags + destination.type->tag_flag : NULL}, tag, checked, EUC_RECORD_HERE);
        value.type = euc_record_variant_alternative(value.type, tag, EUC_RECORD_HERE);
        wire.type = euc_record_variant_alternative(wire.type, tag, EUC_RECORD_HERE);
    }
    EucRecordKind kind = value.type->definition->kind;
    if (kind == EUC_RECORD_ARRAY) {
        for (size_t i = 0; i < value.type->length; i++)
            euc_record_external_transfer_checked(euc_record_external_element(value, i), euc_record_external_element(wire, i), decoding, checked, EUC_RECORD_HERE);
    } else if (kind == EUC_RECORD_STRUCTURE) {
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant)
                euc_record_external_transfer_checked(euc_record_field_view(value, i, EUC_RECORD_HERE),
                    euc_record_field_view(wire, i, EUC_RECORD_HERE), decoding, checked, EUC_RECORD_HERE);
    } else if (decoding) {
        euc_record_convert_into_checked(value, wire, NULL, checked, EUC_RECORD_HERE);
        if (kind == EUC_RECORD_SET) euc_record_converter_finish_checked(value, true, false, EUC_RECORD_HERE);
    } else euc_record_copy_payload_mode(wire, value, false, checked, EUC_RECORD_HERE);
}

static inline void euc_record_external_transfer(EucRecordValue value, EucRecordValue wire,
    bool decoding, EUC_RECORD_LOCATION)
{
    euc_record_external_transfer_checked(value, wire, decoding, true, EUC_RECORD_HERE);
}

/* Native storage and external bytes can have unrelated sizes. Adapt each
 * side independently, keeping declared source checks in the ordinary codec. */
static inline void euc_record_convert_external_checked(EucRecordValue destination, EucRecordValue source,
    const EucRecordType *provided, bool checked, EUC_RECORD_LOCATION)
{
    EucMemoryScope temporary = {0};
    if (!provided) provided = source.type;
    bool native_source = source.type->contains_native;
    if (source.type->contains_native) {
        euc_record_value_ready_checked(source, checked, EUC_RECORD_HERE);
        const EucRecordType *type = euc_record_external_type(&temporary, source.type, EUC_RECORD_HERE);
        EucRecordValue wire = euc_record_value_allocate(&temporary, type, EUC_RECORD_HERE);
        wire.flags = NULL; wire.initialized = true;
        euc_record_external_transfer_checked(source, wire, false, checked, EUC_RECORD_HERE);
        source = wire;
    }
    if (provided->contains_native)
        provided = euc_record_external_type(&temporary, provided, EUC_RECORD_HERE);
    if (EUC_CHECKS && checked && native_source)
        euc_record_require_assignable(provided, source.type, EUC_RECORD_HERE);
    if (destination.type->contains_native) {
        const EucRecordType *type = euc_record_external_type(&temporary, destination.type, EUC_RECORD_HERE);
        EucRecordValue wire = euc_record_value_allocate(&temporary, type, EUC_RECORD_HERE);
        wire.flags = NULL; wire.initialized = true;
        EucRecordType bytes_type = {.definition = type->definition, .size = type->size, .alignment = type->alignment};
        EucRecordValue bytes = wire; bytes.type = &bytes_type;
        euc_record_convert_into_checked(bytes, source, provided, checked, EUC_RECORD_HERE);
        euc_record_external_transfer_checked(destination, wire, true, checked, EUC_RECORD_HERE);
        euc_record_value_check(destination, EUC_RECORD_HERE);
    } else euc_record_convert_into_checked(destination, source, provided, checked, EUC_RECORD_HERE);
    euc_memory_release(&temporary);
}

static inline void euc_record_convert_external(EucRecordValue destination, EucRecordValue source,
    const EucRecordType *provided, EUC_RECORD_LOCATION)
{
    euc_record_convert_external_checked(destination, source, provided, true, EUC_RECORD_HERE);
}

#undef EUC_RECORD_HERE
#undef EUC_RECORD_LOCATION

#endif
