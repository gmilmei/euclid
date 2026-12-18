#ifndef EUCLID_COLLECTION_RUNTIME_H
#define EUCLID_COLLECTION_RUNTIME_H

#include "record_runtime.h"

typedef struct EucObjectType {
    EucMemoryScope memory;
    const EucRecordType *type;
    size_t objects;
    struct EucSharedBindingHold *context;
} EucObjectType;

static inline void euc_collection_type_context(EucObjectType *, bool,
    const char *, size_t, size_t);

typedef enum EucCollectionMode {
    EUC_COLLECTION_ORDINARY, EUC_COLLECTION_COUNTED, EUC_COLLECTION_CHECKABLE
} EucCollectionMode;

typedef struct EucZoneAllocation {
    EucPointer block;
    void *data;
} EucZoneAllocation;

typedef struct EucZone {
    void *receiver;
    EucZoneAllocation (*allocate)(void *, size_t, size_t, const char *, size_t, size_t);
    void (*deallocate)(void *, EucPointer, size_t, const char *, size_t, size_t);
} EucZone;

typedef struct EucCollection {
    const char *name;
    uint64_t identity;
    EucReferenceOrigin parent_origin;
    EucObjectType *recent_type;
    EucObjectType *definition;
    EucCollectionMode mode;
    uint64_t maximum_references;
    EucZone zone;
    struct EucSharedBinding *context;
    const struct EucCollection *source;
    void (*validate)(const EucRecordType *, const size_t *, size_t, const char *, size_t, size_t);
} EucCollection;

/* The allocator has already checked these equivalent application conditions.
 * A declaration contract executes only the remaining assertions. */
static inline bool euc_collection_condition_done(const size_t *conditions, size_t count, size_t key)
{
    for (size_t i = 0; i < count; i++) if (conditions[i] == key) return true;
    return false;
}

static inline void euc_collection_initialize(EucCollection *collection, const char *name,
    const char *file, size_t line, size_t column)
{
    static uint64_t next_identity;
    if (next_identity == UINT64_MAX) euc_fail(file, line, column, "collection identity space is exhausted");
    *collection = (EucCollection){.name = name, .identity = ++next_identity};
}

/* A pointer is one word. The payload and its initialization flags share the
 * allocation; equal concrete types share an owner retained by live objects. */
struct EucObject {
    EucCollection *collection;
    uint64_t collection_identity;
    EucRecordValue value;
    EucObjectType *type_owner;
    EucMemoryScope memory;
    size_t allocation_size;
    uint64_t references;
    EucPointer release_next;
    EucZone zone;
    EucPointer zone_block;
#if EUC_POINTER_CONVERTERS
    EucPointer address_next;
    /* Foreign collection entries share one backing allocation. The owner
     * survives its language entry until the final storage view retires. */
    EucPointer storage_owner;
    size_t storage_views;
    bool storage_retired, storage_external;
#endif
};

/* New objects and typed storage views capture metadata through one cache. */
static inline EucObjectType *euc_collection_object_type(EucCollection *collection,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    EucObjectType *owner = collection->recent_type;
    if (!owner || !euc_record_metadata_equal(owner->type, type)) {
        owner = calloc(1, sizeof(*owner));
        if (!owner) euc_fail(file, line, column, "out of memory while retaining a collection object type");
        owner->type = euc_record_type_capture(&owner->memory, type, file, line, column);
        euc_collection_type_context(owner, true, file, line, column);
        collection->recent_type = owner;
    }
    if (owner->objects == SIZE_MAX) euc_fail(file, line, column, "collection object count exceeds the native domain");
    owner->objects++;
    return owner;
}

#if EUC_POINTER_CONVERTERS
_Static_assert(sizeof(uintptr_t) == sizeof(uint64_t), "pointer converters require 64-bit native addresses");
/* Index payload addresses, never administrative object addresses. The table
 * is present only in programs that actually use pointer converters. */
typedef struct EucAddressRegistry {
    EucPointer *buckets;
    size_t count, capacity;
} EucAddressRegistry;

static inline EucAddressRegistry *euc_pointer_addresses(void)
{
    static EucAddressRegistry registry;
    return &registry;
}

static inline size_t euc_pointer_address_bucket(const void *data, size_t capacity)
{
    uintptr_t key = (uintptr_t)data;
    key ^= key >> 33;
    key *= UINT64_C(0xff51afd7ed558ccd);
    key ^= key >> 33;
    return (size_t)key & (capacity - 1);
}

static inline void euc_pointer_address_add(EucPointer object,
    const char *file, size_t line, size_t column)
{
    EucAddressRegistry *registry = euc_pointer_addresses();
    if (!registry->capacity || registry->count >= registry->capacity - registry->capacity / 4) {
        size_t capacity = registry->capacity ? registry->capacity * 2 : 64;
        if (capacity < registry->capacity || capacity > (size_t)PTRDIFF_MAX / sizeof(EucPointer))
            euc_fail(file, line, column, "pointer address index exceeds the native domain");
        EucPointer *buckets = calloc(capacity, sizeof(*buckets));
        if (!buckets) euc_fail(file, line, column, "out of memory while indexing pointer addresses");
        for (size_t i = 0; i < registry->capacity; i++) {
            EucPointer entry = registry->buckets[i];
            while (entry) {
                EucPointer next = entry->address_next;
                size_t bucket = euc_pointer_address_bucket(entry->value.data, capacity);
                entry->address_next = buckets[bucket]; buckets[bucket] = entry;
                entry = next;
            }
        }
        free(registry->buckets); registry->buckets = buckets; registry->capacity = capacity;
    }
    size_t bucket = euc_pointer_address_bucket(object->value.data, registry->capacity);
    object->address_next = registry->buckets[bucket]; registry->buckets[bucket] = object;
    registry->count++;
}

static inline EucPointer euc_pointer_address_find(uint64_t identity, uintptr_t address)
{
    EucAddressRegistry *registry = euc_pointer_addresses();
    if (!address || !registry->capacity) return NULL;
    size_t bucket = euc_pointer_address_bucket((void *)address, registry->capacity);
    for (EucPointer entry = registry->buckets[bucket]; entry; entry = entry->address_next)
        if ((uintptr_t)entry->value.data == address && entry->collection_identity == identity) return entry;
    return NULL;
}

static inline void euc_pointer_address_remove(EucPointer object)
{
    EucAddressRegistry *registry = euc_pointer_addresses();
    size_t bucket = euc_pointer_address_bucket(object->value.data, registry->capacity);
    EucPointer *entry = &registry->buckets[bucket];
    while (*entry && *entry != object) entry = &(*entry)->address_next;
    if (*entry) { *entry = object->address_next; registry->count--; }
}

static inline uint64_t euc_pointer_to_address(EucPointer pointer)
{
    return pointer ? (uint64_t)(uintptr_t)pointer->value.data : 0;
}

static inline EucPointer euc_pointer_from_address(uint64_t identity, uint64_t address,
    const char *file, size_t line, size_t column)
{
    if (!address) return NULL;
    EucPointer pointer = euc_pointer_address_find(identity, (uintptr_t)address);
    if (!pointer) euc_fail(file, line, column, "address does not identify a live object in the target collection");
    return pointer;
}

/* Host storage is known through instantiated fixed declarations. Registration
 * owns no bytes; static nodes survive module copies and lexical scopes. */
typedef struct EucExternalRegion {
    uint64_t address;
    size_t size;
    bool registered;
    struct EucExternalRegion *next;
} EucExternalRegion;

static inline EucExternalRegion **euc_pointer_external_regions(void)
{
    static EucExternalRegion *regions;
    return &regions;
}

static inline void euc_pointer_register_external(EucExternalRegion *region, uint64_t address, size_t size,
    const char *file, size_t line, size_t column)
{
    if (region->registered) return;
    if (size && address > UINT64_MAX - (size - 1))
        euc_fail(file, line, column, "external storage region extends beyond the address space");
    *region = (EucExternalRegion){.address = address, .size = size, .registered = true,
        .next = *euc_pointer_external_regions()};
    *euc_pointer_external_regions() = region;
}

static inline const EucExternalRegion *euc_pointer_external_region(uint64_t address)
{
    for (const EucExternalRegion *region = *euc_pointer_external_regions(); region; region = region->next)
        if (address >= region->address && (address - region->address < region->size ||
            (!region->size && address == region->address))) return region;
    return NULL;
}

static inline EucPointer euc_pointer_external_view(const EucCollection *collection, const EucRecordType *type,
    uint64_t address, const EucExternalRegion *region, const char *file, size_t line, size_t column)
{
    if (!type || type->contains_pointers || type->contains_references || type->contains_native ||
        type->contains_variants)
        euc_fail(file, line, column, "external pointer view requires a standard native layout without pointer, module or runtime variant components");
    if (!type->alignment || address % type->alignment)
        euc_fail(file, line, column, "external pointer address does not satisfy the target type's alignment");
    if (type->size > region->size - (size_t)(address - region->address))
        euc_fail(file, line, column, "external pointer view extends beyond its registered storage region");
    size_t flags = euc_record_product(type->flags, sizeof(bool), file, line, column);
    if (flags > (size_t)PTRDIFF_MAX - sizeof(struct EucObject))
        euc_fail(file, line, column, "external pointer initialization state exceeds the native domain");
    EucPointer view = calloc(1, sizeof(*view) + flags);
    if (!view) euc_fail(file, line, column, "out of memory while creating an external pointer view");
    view->collection = (EucCollection *)collection; view->collection_identity = collection->identity;
    view->type_owner = euc_collection_object_type(view->collection, type, file, line, column);
    view->value = (EucRecordValue){.type = view->type_owner->type, .data = (void *)(uintptr_t)address,
        .flags = (bool *)(view + 1), .owner = &view->memory, .initialized = true, .representation_view = true};
    memset(view->value.flags, 1, flags);
    view->storage_external = true;
    euc_pointer_address_add(view, file, line, column);
    return view;
}

/* Find complete components or a contiguous window without reading payloads.
 * Byte addresses cannot select bit-encoded fields or distinguish zero-stride
 * elements. Variant frames are indivisible; native frames keep their own
 * layout rules. */
static inline bool euc_pointer_subobject(EucRecordValue value, const EucRecordType *target,
    uintptr_t address, EucRecordValue *result, const char *file, size_t line, size_t column)
{
    uintptr_t base = (uintptr_t)value.data;
    if (value.bit_offset || value.bit_width || address < base || address - base > value.type->size ||
        target->size > value.type->size - (size_t)(address - base) ||
        value.type->contains_native) return false;
    if (address == base && target->alignment && !(address % target->alignment) &&
        euc_record_storage_compatible(target, value.type)) {
        *result = value;
        return true;
    }
    if (value.type->variant_family || value.type->alternative_count) return false;
    size_t first;
    if (target->alignment && !(address % target->alignment) &&
        euc_record_storage_window(target, value.type, (size_t)(address - base), &first)) {
        value.type = target;
        value.data = (void *)address;
        value.flags = value.flags ? value.flags + first : NULL;
        *result = value;
        return true;
    }
    EucRecordKind kind = value.type->definition->kind;
    if (kind == EUC_RECORD_ARRAY) {
        if (!value.type->stride) return false;
        size_t index = (size_t)(address - base) / value.type->stride;
        if (index >= value.type->length) return false;
        EucRecordValue element = value;
        element.data = (unsigned char *)value.data + index * value.type->stride;
        element.flags = value.flags ? value.flags + index * value.type->element->flags : NULL;
        element.type = value.type->element;
        element.bit_width = 0;
        return euc_pointer_subobject(element, target, address, result, file, line, column);
    }
    if (kind == EUC_RECORD_STRUCTURE)
        for (size_t i = 0; i < value.type->field_count; i++)
            if (!value.type->fields[i].is_constant &&
                euc_pointer_subobject(euc_record_field_view(value, i, file, line, column),
                    target, address, result, file, line, column)) return true;
    return false;
}

static inline EucPointer euc_pointer_view_from_address(const EucCollection *collection, const EucRecordType *type, uint64_t address,
    const char *file, size_t line, size_t column)
{
    if (collection->source) collection = collection->source;
    if (!address) return NULL;
    EucPointer existing = euc_pointer_address_find(collection->identity, (uintptr_t)address);
    if (existing) return existing;
    EucAddressRegistry *registry = euc_pointer_addresses();
    EucPointer source = NULL;
    if (!type) {
        /* Unknown inputs do not authorize guessing a foreign layout. Only
         * this collection's original allocation proves its concrete type.
         * An interior surviving view can keep that original owner alive. */
        for (size_t bucket = 0; bucket < registry->capacity && !source; bucket++)
            for (EucPointer entry = registry->buckets[bucket]; entry; entry = entry->address_next) {
                EucPointer owner = entry->storage_owner ? entry->storage_owner : entry;
                if (!owner->storage_external && owner->collection_identity == collection->identity &&
                    (uintptr_t)owner->value.data == (uintptr_t)address && owner->type_owner) {
                    source = owner;
                    type = owner->value.type;
                    break;
                }
            }
        if (!source) euc_fail(file, line, column, "address has no retained object type in the target collection");
    } else if (registry->capacity)
        for (EucPointer entry = registry->buckets[euc_pointer_address_bucket((void *)(uintptr_t)address, registry->capacity)];
             entry; entry = entry->address_next)
            if ((uintptr_t)entry->value.data == (uintptr_t)address) { source = entry; break; }
    const EucExternalRegion *external = euc_pointer_external_region(address);
    bool same = source && type && euc_record_metadata_equal(type, source->value.type) &&
        euc_record_layout_equal(type, source->value.type);
    bool compatible = same || (source && type && euc_record_storage_compatible(type, source->value.type));
    EucRecordValue value = source ? source->value : (EucRecordValue){0};
    bool live_storage = false;
    if (!compatible && source && type) {
        EucPointer owner = source->storage_owner ? source->storage_owner : source;
        if (!owner->storage_external)
            compatible = euc_pointer_subobject(source->value, type, (uintptr_t)address, &value, file, line, column) ||
                (source != owner && euc_pointer_subobject(owner->value, type, (uintptr_t)address, &value, file, line, column));
    }
    if (!compatible && type)
        for (size_t bucket = 0; bucket < registry->capacity && !compatible; bucket++)
            for (EucPointer entry = registry->buckets[bucket]; entry; entry = entry->address_next) {
                EucPointer owner = entry->storage_owner ? entry->storage_owner : entry;
                uintptr_t base = (uintptr_t)owner->value.data;
                if (owner->storage_external || address < base || address - base > owner->value.type->size) continue;
                live_storage = true;
                if (euc_pointer_subobject(entry->value, type, (uintptr_t)address, &value, file, line, column) ||
                    (entry != owner && euc_pointer_subobject(owner->value, type, (uintptr_t)address, &value, file, line, column))) {
                    source = entry;
                    compatible = true;
                    break;
                }
            }
    if (!compatible) {
        EucPointer owner = source ? source->storage_owner ? source->storage_owner : source : NULL;
        if (external && (!owner || owner->storage_external))
            return euc_pointer_external_view(collection, type, address, external, file, line, column);
        if (source) euc_fail(file, line, column, "foreign pointer view requires compatible object storage and initialization layout");
        if (live_storage) euc_fail(file, line, column, "address does not identify a compatible complete subobject of live collection storage");
        euc_fail(file, line, column, "address does not identify live collection storage or a registered external region");
    }
    EucPointer owner = source->storage_owner ? source->storage_owner : source;
    if (owner->storage_views == SIZE_MAX || source->type_owner->objects == SIZE_MAX)
        euc_fail(file, line, column, "pointer storage view count exceeds the native domain");
    EucPointer view = calloc(1, sizeof(*view));
    if (!view) euc_fail(file, line, column, "out of memory while creating a pointer storage view");
    view->collection = (EucCollection *)collection; view->collection_identity = collection->identity;
    view->value = value;
    /* This is a new collection root, not a borrowed field declaration. Its
     * source view's descriptor can disappear before the backing allocation. */
    view->value.field = NULL;
    if (same) {
        view->type_owner = source->type_owner;
        view->type_owner->objects++;
    } else {
        view->type_owner = euc_collection_object_type(view->collection, type, file, line, column);
        view->value.type = view->type_owner->type;
    }
    view->storage_owner = owner;
    owner->storage_views++;
    euc_pointer_address_add(view, file, line, column);
    return view;
}

static inline EucPointer euc_pointer_decode(const EucRecordType *type, uint64_t address,
    const char *file, size_t line, size_t column)
{
    return type->pointer_collection ?
        euc_pointer_view_from_address(type->pointer_collection, type->pointer_object, address, file, line, column) :
        euc_pointer_from_address(type->collection, address, file, line, column);
}

static inline uint64_t euc_pointer_encode_checked(uint64_t identity, EucPointer pointer, bool checked,
    const char *file, size_t line, size_t column)
{
    if (EUC_CHECKS && checked && pointer && pointer->collection_identity != identity)
        euc_check_fail(file, line, column, "pointer belongs to a different collection instance");
    return euc_pointer_to_address(pointer);
}

static inline uint64_t euc_pointer_encode(uint64_t identity, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    return euc_pointer_encode_checked(identity, pointer, true, file, line, column);
}

static inline const EucPointerCodec *euc_pointer_operations(void)
{
    static const EucPointerCodec codec = {euc_pointer_encode_checked, euc_pointer_decode};
    return &codec;
}
#endif

static inline void euc_collection_initialize_control(EucCollection *collection, const char *name,
    EucCollectionMode mode, uint64_t maximum, const char *file, size_t line, size_t column)
{
    euc_collection_initialize(collection, name, file, line, column);
    collection->mode = mode;
    collection->maximum_references = maximum;
}

static inline void euc_collection_value_retain(EucRecordValue value,
    const char *file, size_t line, size_t column);

/* An allocator from another family can omit closed domain captures. Keep
 * those immutable definition inputs with the resulting object's profile. */
static inline EucObjectType *euc_collection_complete_profile(EucCollection *collection,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    const EucRecordType *profile = type->collection_arguments;
    const EucRecordType *definition = collection->definition ? collection->definition->type : NULL;
    size_t extra = 0;
    for (size_t i = 0; profile && definition && i < definition->field_count; i++) {
        const char *key = definition->fields[i].name;
        if (key && *key && euc_record_profile_index(profile, 0, key) == SIZE_MAX) extra++;
    }
    if (!extra) return euc_collection_object_type(collection, type, file, line, column);
    if (extra > SIZE_MAX - profile->argument_count)
        euc_fail(file, line, column, "collection profile count exceeds the native domain");
    size_t count = profile->argument_count + extra;
    size_t bytes = euc_record_product(count, 2 * sizeof(EucRecordConstant) + sizeof(EucRecordField), file, line, column);
    void *memory = calloc(1, bytes);
    if (!memory) euc_fail(file, line, column, "out of memory while retaining collection domain inputs");
    EucRecordConstant *arguments = memory;
    EucRecordField *fields = (void *)(arguments + 2 * count);
    for (size_t i = 0; i < profile->argument_count; i++) {
        arguments[i] = profile->environment[i];
        arguments[count + i] = profile->environment[profile->argument_count + i];
        fields[i] = i < profile->field_count ? profile->fields[i] :
            (EucRecordField){.name = "", .type = arguments[i].type};
    }
    size_t next = profile->argument_count;
    for (size_t i = 0; i < definition->field_count; i++) {
        const char *key = definition->fields[i].name;
        if (!key || !*key || euc_record_profile_index(profile, 0, key) != SIZE_MAX) continue;
        arguments[next] = definition->environment[2 * i];
        arguments[count + next] = definition->environment[2 * i + 1];
        fields[next] = definition->fields[i];
        fields[next].type = arguments[next].type;
        next++;
    }
    EucRecordType inputs = *profile, object = *type;
    inputs.environment = arguments; inputs.environment_count = 2 * count; inputs.argument_count = count;
    inputs.fields = fields; inputs.field_count = count;
    object.collection_arguments = &inputs;
    EucObjectType *owner = euc_collection_object_type(collection, &object, file, line, column);
    free(memory);
    return owner;
}

static inline EucPointer euc_collection_new_uninitialized_contract(EucCollection *collection,
    const EucRecordType *type, const size_t *conditions, size_t condition_count,
    const char *file, size_t line, size_t column)
{
    EucObjectType *owner = euc_collection_complete_profile(collection, type, file, line, column);
    if (EUC_CHECKS && collection->validate) collection->validate(owner->type, conditions, condition_count, file, line, column);
    size_t alignment = type->alignment, size = type->size ? type->size : 1;
    size_t flags = euc_record_product(type->flags, sizeof(bool), file, line, column);
    if (!alignment || (alignment & (alignment - 1)) || alignment > (size_t)PTRDIFF_MAX ||
        flags > (size_t)PTRDIFF_MAX - sizeof(struct EucObject) ||
        alignment - 1 > (size_t)PTRDIFF_MAX - sizeof(struct EucObject) - flags ||
        size > (size_t)PTRDIFF_MAX - sizeof(struct EucObject) - flags - (alignment - 1))
        euc_fail(file, line, column, "collection object storage exceeds the native domain");
    size_t allocation = sizeof(struct EucObject) + flags +
        (collection->zone.allocate ? 0 : alignment - 1 + size);
    EucPointer object = calloc(1, allocation);
    if (!object) euc_fail(file, line, column, "out of memory while allocating a collection object");
    bool *initialized = (bool *)(object + 1);
    unsigned char *start = (unsigned char *)initialized + flags;
    size_t padding = (alignment - (uintptr_t)start % alignment) % alignment;
    object->collection = collection; object->collection_identity = collection->identity;
    object->memory.reference_origin = euc_reference_extend(&object->memory,
        collection->identity, collection->parent_origin, file, line, column);
    object->allocation_size = allocation;
    void *data = collection->zone.allocate ? NULL : start + padding;
    if (collection->zone.allocate) {
        object->zone = collection->zone;
        EucZoneAllocation block = object->zone.allocate(object->zone.receiver, size, alignment, file, line, column);
        if (!block.block || !block.data) euc_fail(file, line, column, "zone Allocate returned a nil storage block");
        if ((uintptr_t)block.data % alignment) euc_fail(file, line, column, "zone Allocate returned misaligned storage");
        object->zone_block = block.block;
        object->allocation_size = size;
        data = block.data;
        memset(data, 0, size);
    }
    object->type_owner = owner;
    object->value = (EucRecordValue){.type = owner->type, .data = data, .flags = initialized, .owner = &object->memory
#if EUC_POINTER_CONVERTERS
        , .representation_view = !type->contains_native
#endif
    };
    euc_record_variant_default(object->value, file, line, column);
#if EUC_POINTER_CONVERTERS
    euc_pointer_address_add(object, file, line, column);
#endif
    return object;
}

static inline EucPointer euc_collection_new_uninitialized(EucCollection *collection,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    return euc_collection_new_uninitialized_contract(collection, type, NULL, 0, file, line, column);
}

static inline EucPointer euc_collection_new(EucCollection *collection,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    EucPointer object = euc_collection_new_uninitialized(collection, type, file, line, column);
    euc_record_value_initialize(object->value, file, line, column);
    euc_collection_value_retain(object->value, file, line, column);
    return object;
}

static inline EucRecordValue euc_collection_access_identity_checked(uint64_t identity, EucPointer pointer,
    bool checked, const char *file, size_t line, size_t column)
{
    if (EUC_CHECKS && checked && !pointer) euc_check_fail(file, line, column, "dereference of a nil collection pointer");
    if (EUC_CHECKS && checked && pointer->collection_identity != identity)
        euc_check_fail(file, line, column, "pointer belongs to a different collection instance");
    return pointer->value;
}

static inline EucRecordValue euc_collection_access_checked(const EucCollection *collection, EucPointer pointer,
    bool checked, const char *file, size_t line, size_t column)
{
    return euc_collection_access_identity_checked(EUC_CHECKS && checked && pointer ? collection->identity : 0,
        pointer, checked, file, line, column);
}

static inline EucRecordValue euc_collection_access_identity(uint64_t identity, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    return euc_collection_access_identity_checked(identity, pointer, true, file, line, column);
}

static inline EucRecordValue euc_collection_access(const EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    return euc_collection_access_checked(collection, pointer, true, file, line, column);
}

static inline void euc_collection_require_type_identity(uint64_t expected, uint64_t actual,
    const char *file, size_t line, size_t column)
{
    if (EUC_CHECKS && expected != actual)
        euc_check_fail(file, line, column, "pointer type belongs to a different collection instance");
}

static inline void euc_collection_require_type(const EucCollection *expected, const EucCollection *actual,
    const char *file, size_t line, size_t column)
{
    euc_collection_require_type_identity(expected->identity, actual->identity, file, line, column);
}

static inline void euc_collection_require_identity(uint64_t identity, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    if (EUC_CHECKS && pointer && pointer->collection_identity != identity)
        euc_check_fail(file, line, column, "pointer belongs to a different collection instance");
}

static inline void euc_collection_require(const EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    euc_collection_require_identity(collection->identity, pointer, file, line, column);
}

/* Release type metadata and physical allocation only after backing views end. */
static inline void euc_collection_destroy_entry(EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    EucObjectType *owner = pointer->type_owner;
    euc_memory_release(&pointer->memory);
    if (!--owner->objects) {
        euc_collection_type_context(owner, false, file, line, column);
#if EUC_POINTER_CONVERTERS
        if (!pointer->storage_retired && pointer->collection->recent_type == owner)
#else
        if (pointer->collection->recent_type == owner)
#endif
            pointer->collection->recent_type = NULL;
        euc_memory_release(&owner->memory); free(owner);
    }
    if (pointer->zone.deallocate)
        pointer->zone.deallocate(pointer->zone.receiver, pointer->zone_block, pointer->allocation_size, file, line, column);
    free(pointer);
}

/* The backing value owns its fields once, independently of collection views. */
static inline EucRecordValue euc_collection_retiring_value(EucPointer pointer)
{
#if EUC_POINTER_CONVERTERS
    EucPointer owner = pointer->storage_owner ? pointer->storage_owner : pointer;
    if (owner->storage_views != (pointer != owner ? 1u : 0u) ||
        (pointer != owner && !owner->storage_retired)) {
        static const EucRecordDefinition definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "<shared storage>"};
        static const EucRecordType empty = {.definition = &definition, .alignment = 1};
        return (EucRecordValue){.type = &empty, .initialized = true};
    }
    return owner->value;
#else
    return pointer->value;
#endif
}

static inline void euc_collection_dispose(EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    (void)euc_collection_access(collection, pointer, file, line, column);
#if EUC_POINTER_CONVERTERS
    euc_pointer_address_remove(pointer);
    if (pointer->storage_owner) {
        EucPointer owner = pointer->storage_owner;
        /* A third collection may share this view's type owner. Detach this
         * collection's cache before its own entry or scope disappears. */
        if (collection->recent_type == pointer->type_owner) collection->recent_type = NULL;
        owner->storage_views--;
        euc_collection_destroy_entry(pointer, file, line, column);
        if (!owner->storage_views && owner->storage_retired)
            euc_collection_destroy_entry(owner, file, line, column);
        return;
    }
    if (pointer->storage_views) {
        /* The originating collection may leave scope before its storage.
         * Detach its cache now; final backing release must not access it. */
        if (collection->recent_type == pointer->type_owner) collection->recent_type = NULL;
        pointer->storage_retired = true;
        return;
    }
#endif
    euc_collection_destroy_entry(pointer, file, line, column);
}

static inline void *euc_collection_zone_storage(EucPointer block,
    const char *file, size_t line, size_t column)
{
    if (!block) euc_fail(file, line, column, "zone Allocate returned a nil storage block");
    EucRecordValue record = block->value;
    for (size_t i = 0; i < record.type->field_count; i++) {
        if (strcmp(record.type->fields[i].name, "theStorage")) continue;
        EucRecordValue storage = euc_record_field_view(record, i, file, line, column);
        if (storage.bit_offset || (storage.bit_width && storage.bit_width != 8))
            euc_fail(file, line, column, "zone theStorage must designate a complete StorageUnit");
        return storage.data;
    }
    euc_fail(file, line, column, "zone storage block has no theStorage component");
    return NULL;
}

/* Reference transactions count language values, not borrowed compiler
 * temporaries. They validate the net change before modifying any count. */
typedef struct EucReferenceChange {
    EucPointer object;
    uint64_t added, removed;
} EucReferenceChange;

typedef struct EucReferenceTransfer {
    EucReferenceChange *entries;
    struct EucSharedBinding *bindings;
    size_t count, capacity;
    bool unchecked;
    EucReferenceChange local[16];
} EucReferenceTransfer;

typedef struct EucReferenceRelease {
    EucPointer pending;
    bool draining;
} EucReferenceRelease;

static inline EucReferenceRelease *euc_collection_releases(void)
{
    static EucReferenceRelease state;
    return &state;
}

static inline size_t euc_collection_reference_hash(EucPointer pointer, size_t capacity)
{
    uintptr_t word = (uintptr_t)pointer >> 3;
    word ^= word >> 17;
    word *= (uintptr_t)UINT64_C(0x9e3779b97f4a7c15);
    return (size_t)word & (capacity - 1);
}

static inline void euc_collection_reference_change(EucReferenceTransfer *transfer,
    EucPointer pointer, bool add, const char *file, size_t line, size_t column)
{
    if (!pointer || pointer->collection->mode == EUC_COLLECTION_ORDINARY) return;
    if (transfer->count >= transfer->capacity / 2) {
        size_t capacity = transfer->capacity ? transfer->capacity * 2 : 16;
        if (capacity < transfer->capacity || capacity > (size_t)PTRDIFF_MAX / sizeof(*transfer->entries))
            euc_fail(file, line, column, "reference transfer exceeds the native domain");
        EucReferenceChange *entries = capacity == sizeof transfer->local / sizeof transfer->local[0] ?
            transfer->local : calloc(capacity, sizeof(*entries));
        if (!entries) euc_fail(file, line, column, "out of memory while preparing a reference transfer");
        for (size_t i = 0; i < transfer->capacity; i++) {
            EucReferenceChange entry = transfer->entries[i];
            if (!entry.object) continue;
            size_t slot = euc_collection_reference_hash(entry.object, capacity);
            while (entries[slot].object) slot = (slot + 1) & (capacity - 1);
            entries[slot] = entry;
        }
        if (transfer->entries != transfer->local) free(transfer->entries);
        transfer->entries = entries; transfer->capacity = capacity;
    }
    size_t slot = euc_collection_reference_hash(pointer, transfer->capacity);
    while (transfer->entries[slot].object && transfer->entries[slot].object != pointer)
        slot = (slot + 1) & (transfer->capacity - 1);
    EucReferenceChange *entry = &transfer->entries[slot];
    if (!entry->object) { entry->object = pointer; transfer->count++; }
    uint64_t *count = add ? &entry->added : &entry->removed;
    if (*count == UINT64_MAX) euc_fail(file, line, column, "reference transfer exceeds the native domain");
    (*count)++;
}

/* Walk storage by depth rather than by array length or object graph depth.
 * An uninitialized variant still owns its initialized common fields. */
static inline void euc_collection_value_references(EucReferenceTransfer *transfer,
    EucRecordValue value, bool add, bool clear,
    const char *file, size_t line, size_t column)
{
    typedef struct Frame { EucRecordValue value; size_t next; bool entered; } Frame;
    Frame local[16], *stack = local;
    size_t depth = 1, capacity = sizeof local / sizeof local[0];
    stack[0] = (Frame){.value = value};
    while (depth) {
        Frame *frame = &stack[depth - 1];
        EucRecordValue current = frame->value;
        if (!current.type->contains_references) { depth--; continue; }
        if (!frame->entered) {
            frame->entered = true;
            if (current.type->alternative_count && euc_record_variant_tag_initialized(current)) {
                current.type = euc_record_variant_alternative(current.type,
                    euc_record_variant_tag_checked(current, !transfer->unchecked, file, line, column), file, line, column);
                frame->value = current;
            }
        }
        EucRecordKind kind = current.type->definition->kind;
        if (kind == EUC_RECORD_POINTER) {
            if (current.initialized || (current.flags && *current.flags)) {
                EucPointer pointer; memcpy(&pointer, current.data, sizeof pointer);
                if (EUC_CHECKS && !transfer->unchecked && add && pointer && pointer->collection_identity != current.type->collection)
                    euc_check_fail(file, line, column, "pointer belongs to a different collection instance");
                euc_collection_reference_change(transfer, pointer, add, file, line, column);
                if (clear && !current.readonly) {
                    pointer = NULL; memcpy(current.data, &pointer, sizeof pointer);
                    if (current.flags) *current.flags = false;
                }
            }
            depth--; continue;
        }
        if (current.type->native) {
            current.type->native->references(current, transfer, add, clear, file, line, column);
            depth--; continue;
        }
        EucRecordValue child;
        if (kind == EUC_RECORD_STRUCTURE && frame->next < current.type->field_count) {
            size_t index = frame->next++;
            child = euc_record_field_view(current, index, file, line, column);
        } else if (kind == EUC_RECORD_ARRAY && frame->next < current.type->length) {
            size_t index = frame->next++;
            child = current; child.type = current.type->element;
            child.data = (unsigned char *)current.data + index * current.type->stride;
            child.flags = current.flags ? current.flags + index * child.type->flags : NULL;
        } else { depth--; continue; }
        if (depth == capacity) {
            if (capacity > (size_t)PTRDIFF_MAX / 2 / sizeof(*stack))
                euc_fail(file, line, column, "reference traversal exceeds the native domain");
            capacity *= 2;
            Frame *grown = malloc(capacity * sizeof(*grown));
            if (!grown) euc_fail(file, line, column, "out of memory while traversing pointer components");
            memcpy(grown, stack, depth * sizeof(*stack));
            if (stack != local) free(stack);
            stack = grown;
        }
        stack[depth++] = (Frame){.value = child};
    }
    if (stack != local) free(stack);
}

static inline uint64_t euc_collection_reference_result_checked(EucReferenceChange entry, bool checked,
    const char *file, size_t line, size_t column)
{
    uint64_t count = entry.object->references;
    if (entry.removed > count) euc_fail(file, line, column, "reference ownership underflow");
    count -= entry.removed;
    if (entry.added > UINT64_MAX - count)
        euc_fail(file, line, column, "reference count exceeds the native domain");
    count += entry.added;
    if (EUC_CHECKS && checked && entry.added > entry.removed &&
        count > entry.object->collection->maximum_references)
        euc_fail(file, line, column, "maximum collection reference count exceeded");
    return count;
}

static inline uint64_t euc_collection_reference_result(EucReferenceChange entry,
    const char *file, size_t line, size_t column)
{
    return euc_collection_reference_result_checked(entry, true, file, line, column);
}

static inline void euc_shared_bindings_drain(EucReferenceTransfer *transfer);

static inline void euc_collection_reference_validate(EucReferenceTransfer *transfer,
    const char *file, size_t line, size_t column)
{
    euc_shared_bindings_drain(transfer);
    for (size_t i = 0; i < transfer->capacity; i++)
        if (transfer->entries[i].object)
            (void)euc_collection_reference_result_checked(transfer->entries[i], !transfer->unchecked, file, line, column);
}

static inline void euc_collection_reference_drain(const char *file, size_t line, size_t column);

static inline void euc_collection_reference_commit(EucReferenceTransfer *transfer,
    const char *file, size_t line, size_t column)
{
    EucReferenceRelease *state = euc_collection_releases();
    euc_collection_reference_validate(transfer, file, line, column);
    /* Publish every new count before any zero-count object can be destroyed. */
    for (size_t i = 0; i < transfer->capacity; i++) {
        EucReferenceChange entry = transfer->entries[i];
        if (entry.object) entry.object->references =
            euc_collection_reference_result_checked(entry, !transfer->unchecked, file, line, column);
    }
    for (size_t i = 0; i < transfer->capacity; i++) {
        EucPointer object = transfer->entries[i].object;
        if (object && !object->references && object->collection->mode == EUC_COLLECTION_COUNTED) {
            object->release_next = state->pending; state->pending = object;
        }
    }
    if (transfer->entries != transfer->local) free(transfer->entries);
    *transfer = (EucReferenceTransfer){.unchecked = transfer->unchecked};
    euc_collection_reference_drain(file, line, column);
}

/* Publish net counts while keeping queued objects and their type data live
 * through subsequent checks. Nested callers restore the enclosing guard. */
static inline bool euc_collection_reference_commit_guarded(EucReferenceTransfer *transfer,
    const char *file, size_t line, size_t column)
{
    EucReferenceRelease *state = euc_collection_releases();
    bool draining = state->draining;
    state->draining = true;
    euc_collection_reference_commit(transfer, file, line, column);
    return draining;
}

static inline void euc_collection_reference_guard_end(bool draining,
    const char *file, size_t line, size_t column)
{
    EucReferenceRelease *state = euc_collection_releases();
    state->draining = draining;
    if (!draining) euc_collection_reference_drain(file, line, column);
}

static inline void euc_collection_reference_drain(const char *file, size_t line, size_t column)
{
    EucReferenceRelease *state = euc_collection_releases();
    if (state->draining) return;
    state->draining = true;
    while (state->pending) {
        EucPointer object = state->pending;
        state->pending = object->release_next;
        EucRecordValue value = euc_collection_retiring_value(object);
        euc_record_value_finalize(value, file, line, column);
        if (value.type->contains_references) {
            EucReferenceTransfer children = {0};
            euc_collection_value_references(&children, value, false, false, file, line, column);
            euc_collection_reference_commit(&children, file, line, column);
        }
        euc_collection_dispose(object->collection, object, file, line, column);
    }
    state->draining = false;
}

/* A module containing collections must finish its queued children before
 * their collection state or zone receiver retires. Ordinary reference chains
 * still use the iterative outer drain. Preserve that caller's active guard. */
static inline void euc_collection_reference_finish(const char *file, size_t line, size_t column)
{
    EucReferenceRelease *state = euc_collection_releases();
    bool draining = state->draining;
    state->draining = false;
    euc_collection_reference_drain(file, line, column);
    state->draining = draining;
}

static inline void euc_collection_retain_checked(EucPointer pointer, bool checked,
    const char *file, size_t line, size_t column)
{
    if (!pointer || pointer->collection->mode == EUC_COLLECTION_ORDINARY) return;
    if (pointer->references == UINT64_MAX)
        euc_fail(file, line, column, "reference count exceeds the native domain");
    if (EUC_CHECKS && checked && pointer->references >= pointer->collection->maximum_references)
        euc_fail(file, line, column, "maximum collection reference count exceeded");
    pointer->references++;
}

static inline void euc_collection_retain(EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    euc_collection_retain_checked(pointer, true, file, line, column);
}

/* Counter views are borrowed from the object header, never from a copy. */
static inline EucPointer euc_collection_counter_object(const uint64_t *counter)
{
    return (EucPointer)((const unsigned char *)counter - offsetof(struct EucObject, references));
}

static inline void euc_collection_release(EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    if (!pointer || pointer->collection->mode == EUC_COLLECTION_ORDINARY) return;
    if (!pointer->references) euc_fail(file, line, column, "reference ownership underflow");
    if (!--pointer->references && pointer->collection->mode == EUC_COLLECTION_COUNTED) {
        EucReferenceRelease *state = euc_collection_releases();
        pointer->release_next = state->pending; state->pending = pointer;
        euc_collection_reference_drain(file, line, column);
    }
}

static inline void euc_collection_pointer_replace(EucPointer *target, EucPointer value,
    const char *file, size_t line, size_t column)
{
    if (*target == value) return;
    EucPointer old = *target;
    euc_collection_retain(value, file, line, column);
    *target = value;
    euc_collection_release(old, file, line, column);
}

/* Native cells and described fields share the same initialized-state rule.
 * A moved result already owns its reference; a borrowed value must retain. */
static inline void euc_collection_pointer_store_checked(EucRecordValue target, EucPointer value,
    EucPointer *move, bool checked, const char *file, size_t line, size_t column)
{
    if (EUC_CHECKS && target.readonly) euc_check_fail(file, line, column, "assignment requires a writable value");
    EucPointer old = NULL;
    if (target.initialized || (target.flags && *target.flags)) memcpy(&old, target.data, sizeof old);
    if (!move && old == value) { euc_record_pointer_write(target, value, file, line, column); return; }
    if (!move) euc_collection_retain_checked(value, checked, file, line, column);
    euc_record_pointer_write(target, value, file, line, column);
    if (move) *move = NULL;
    euc_collection_release(old, file, line, column);
}

static inline void euc_collection_pointer_store(EucRecordValue target, EucPointer value,
    EucPointer *move, const char *file, size_t line, size_t column)
{
    euc_collection_pointer_store_checked(target, value, move, true, file, line, column);
}

/* A consumed source may be the entire temporary owning a projected subvalue.
 * Its physical bytes remain borrowed; the caller retires its ownership token. */
static inline void euc_collection_value_transfer_checked(EucRecordValue target, EucRecordValue value,
    const EucRecordValue *consumed, bool checked, const char *file, size_t line, size_t column)
{
    euc_record_copy_ready(target, value, checked, file, line, column);
    EucReferenceTransfer transfer = {.unchecked = !checked};
    euc_collection_value_references(&transfer, value, true, false, file, line, column);
    euc_collection_value_references(&transfer, target, false, false, file, line, column);
    if (consumed) euc_collection_value_references(&transfer, *consumed, false, false, file, line, column);
    euc_collection_reference_validate(&transfer, file, line, column);
    euc_record_copy_prepared(target, value, false, checked, file, line, column);
    /* A destination view can be inside an object whose last reference is
     * removed by this transfer. Publish counts before invariant checks, but
     * keep the pending objects and their type data alive through those checks. */
    bool draining = euc_collection_reference_commit_guarded(&transfer, file, line, column);
    euc_record_value_check(target, file, line, column);
    euc_collection_reference_guard_end(draining, file, line, column);
}

static inline void euc_collection_value_copy_checked(EucRecordValue target, EucRecordValue value,
    bool checked, const char *file, size_t line, size_t column)
{
    if (!target.type->contains_references && !value.type->contains_references) {
        euc_record_value_copy_checked(target, value, checked, file, line, column); return;
    }
    euc_collection_value_transfer_checked(target, value, NULL, checked, file, line, column);
}

static inline void euc_collection_value_transfer(EucRecordValue target, EucRecordValue value,
    const EucRecordValue *consumed, const char *file, size_t line, size_t column)
{
    euc_collection_value_transfer_checked(target, value, consumed, true, file, line, column);
}

static inline void euc_collection_value_copy(EucRecordValue target, EucRecordValue value,
    const char *file, size_t line, size_t column)
{
    euc_collection_value_copy_checked(target, value, true, file, line, column);
}

/* Adopt a newly constructed borrowed value, including constant components.
 * Raw descriptor snapshots remain borrowed until this explicit operation. */
static inline void euc_collection_value_retain_checked(EucRecordValue value, bool checked,
    const char *file, size_t line, size_t column)
{
    if (!value.type->contains_references) return;
    EucReferenceTransfer transfer = {.unchecked = !checked};
    euc_collection_value_references(&transfer, value, true, false, file, line, column);
    euc_collection_reference_commit(&transfer, file, line, column);
    euc_record_value_check(value, file, line, column);
}

static inline void euc_collection_value_retain(EucRecordValue value,
    const char *file, size_t line, size_t column)
{
    euc_collection_value_retain_checked(value, true, file, line, column);
}

static inline void euc_collection_value_release(EucRecordValue value,
    const char *file, size_t line, size_t column)
{
    if (!value.type->contains_references) return;
    EucReferenceTransfer transfer = {0};
    euc_collection_value_references(&transfer, value, false, true, file, line, column);
    euc_collection_reference_commit(&transfer, file, line, column);
}

static inline EucPointer euc_collection_bind(EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    (void)euc_collection_access(collection, pointer, file, line, column);
    euc_collection_retain(pointer, file, line, column);
    return pointer;
}

static inline uint64_t euc_collection_ref_count_checked(const EucCollection *collection, EucPointer pointer, bool checked,
    const char *file, size_t line, size_t column)
{
    (void)euc_collection_access_checked(collection, pointer, checked, file, line, column);
    if (collection->mode == EUC_COLLECTION_ORDINARY)
        euc_fail(file, line, column, "refCount requires a counted or checkable collection");
    return pointer->references;
}

static inline uint64_t euc_collection_ref_count(const EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    return euc_collection_ref_count_checked(collection, pointer, true, file, line, column);
}

/* Free consumes the caller's sole pointer. The caller clears that cell
 * without releasing the already destroyed object a second time. */
static inline void euc_collection_free_checked(EucCollection *collection, EucPointer pointer,
    bool checked, const char *file, size_t line, size_t column)
{
    (void)euc_collection_access_checked(collection, pointer, checked, file, line, column);
    if (collection->mode == EUC_COLLECTION_COUNTED)
        euc_fail(file, line, column, "counted collections do not have a Free operation");
    if (EUC_CHECKS && checked && collection->mode == EUC_COLLECTION_CHECKABLE && pointer->references != 1)
        euc_check_fail(file, line, column, "Free requires exactly one reference to the object");
    EucRecordValue value = euc_collection_retiring_value(pointer);
    euc_record_value_finalize(value, file, line, column);
    euc_collection_value_release(value, file, line, column);
    /* Physical storage and its type cache belong to the object's owner. */
    euc_collection_dispose(pointer->collection, pointer, file, line, column);
}

static inline void euc_collection_free(EucCollection *collection, EucPointer pointer,
    const char *file, size_t line, size_t column)
{
    euc_collection_free_checked(collection, pointer, true, file, line, column);
}

/* One language binding owns its pointer leaves once. Contexts share the binding;
 * physical views may survive a logical transfer until their scope is freed. */
typedef struct EucSharedAggregate {
    EucRecordValue value;
    const EucRecordType *declared_type, *payload_type;
    EucMemoryScope memory;
    struct EucSharedBindingHold *dependencies;
    /* Native module arrays use their existing generated field visitor. */
    void (*references)(void *, EucReferenceTransfer *);
    void (*empty_references)(void *, EucReferenceTransfer *);
    size_t count, stride;
    bool projection;
} EucSharedAggregate;

typedef struct EucSharedModule {
    void *frame;
    EucMemoryScope memory;
    void (*references)(void *, EucReferenceTransfer *);
} EucSharedModule;

typedef struct EucSharedBinding {
    EucPointer value;
    EucSharedAggregate *aggregate;
    EucSharedModule *module;
    const EucRecordType *profile_type;
    struct EucSharedBinding *pending_next;
    size_t owners, storage;
    const char *file;
    size_t line, column;
} EucSharedBinding;

typedef struct EucSharedBindingHold {
    EucSharedBinding *binding;
    bool owner;
    struct EucSharedBindingHold *next;
} EucSharedBindingHold;

static inline EucSharedBinding *euc_shared_binding_create(const char *file, size_t line, size_t column)
{
    EucSharedBinding *binding = calloc(1, sizeof(*binding));
    if (!binding) euc_fail(file, line, column, "out of memory while preserving a constant binding");
    *binding = (EucSharedBinding){.owners = 1, .storage = 1,
        .file = file, .line = line, .column = column};
    return binding;
}

static inline EucSharedBinding *euc_shared_binding_from_pointer(const EucPointer *value)
{
    return (EucSharedBinding *)(void *)value; /* The value is the first member. */
}

static inline void euc_shared_binding_drop_owner(EucSharedBinding *binding,
    EucReferenceTransfer *transfer)
{
    if (!binding->owners) euc_fail(binding->file, binding->line, binding->column, "constant binding ownership underflow");
    if (--binding->owners) return;
    if (binding->module || binding->aggregate) {
        EucReferenceTransfer local = {0};
        EucReferenceTransfer *pending = transfer ? transfer : &local;
        if (binding->storage == SIZE_MAX)
            euc_fail(binding->file, binding->line, binding->column, "too many saved constant contexts");
        /* Pin the frame until its references have joined the transaction. */
        binding->storage++;
        binding->pending_next = pending->bindings; pending->bindings = binding;
        if (!transfer) euc_collection_reference_commit(&local, binding->file, binding->line, binding->column);
    } else if (transfer) euc_collection_reference_change(transfer, binding->value, false,
        binding->file, binding->line, binding->column);
    else euc_collection_release(binding->value, binding->file, binding->line, binding->column);
}

static inline void euc_shared_binding_free(EucSharedBinding *binding)
{
    typedef struct Release { EucSharedBinding *pending; bool draining; } Release;
    static Release state;
    if (--binding->storage) return;
    binding->pending_next = state.pending; state.pending = binding;
    if (state.draining) return;
    state.draining = true;
    while (state.pending) {
        EucSharedBinding *next = state.pending;
        state.pending = next->pending_next;
        if (next->aggregate) {
            euc_memory_release(&next->aggregate->memory);
            free(next->aggregate);
        }
        if (next->module) {
            euc_memory_release(&next->module->memory);
            free(next->module);
        }
        free(next);
    }
    state.draining = false;
}

static inline void euc_shared_binding_transfer(EucSharedBindingHold *hold,
    EucReferenceTransfer *transfer, bool add, const char *file, size_t line, size_t column);

/* An aggregate or module may retire further bindings. Drain them before
 * validating net object counts, so graph depth never consumes the C stack. */
static inline void euc_shared_bindings_drain(EucReferenceTransfer *transfer)
{
    while (transfer->bindings) {
        EucSharedBinding *binding = transfer->bindings;
        transfer->bindings = binding->pending_next;
        binding->pending_next = NULL;
        if (binding->module) {
            /* An open prototype input has storage but no language value. */
            if (binding->module->references)
                binding->module->references(binding->module->frame, transfer);
        } else {
            EucSharedAggregate *aggregate = binding->aggregate;
            if (!aggregate->projection) {
                if (aggregate->references) {
                    unsigned char *data = aggregate->value.data;
                    if (!aggregate->count) aggregate->empty_references(data, transfer);
                    for (size_t i = 0; i < aggregate->count; i++)
                        aggregate->references(data + i * aggregate->stride, transfer);
                } else euc_collection_value_references(transfer, aggregate->value, false, false,
                    binding->file, binding->line, binding->column);
            }
            for (EucSharedBindingHold *hold = aggregate->dependencies; hold; hold = hold->next)
                euc_shared_binding_transfer(hold, transfer, false, binding->file, binding->line, binding->column);
        }
        euc_shared_binding_free(binding);
    }
}

static inline EucSharedBinding *euc_shared_module_create(size_t size, size_t alignment,
    void (*references)(void *, EucReferenceTransfer *), const char *file, size_t line, size_t column)
{
    EucSharedBinding *binding = euc_shared_binding_create(file, line, column);
    binding->module = calloc(1, sizeof(*binding->module));
    if (!binding->module) euc_fail(file, line, column, "out of memory while preserving a module binding");
    binding->module->references = references;
    binding->module->frame = euc_array_allocate_fields_aligned(&binding->module->memory,
        1, size, 0, alignment, file, line, column);
    return binding;
}

static inline void euc_shared_binding_preserve_contexts(EucSharedBinding *binding);

/* Native arrays retain their frame layout and supply the common reference
 * transaction with a generated visitor. The empty descriptor has no payload
 * leaves of its own; its data pointer names the independently owned frames. */
static inline EucSharedBinding *euc_shared_native_array_create(size_t count,
    size_t size, size_t alignment, void (*references)(void *, EucReferenceTransfer *),
    void (*empty_references)(void *, EucReferenceTransfer *), const char *file, size_t line, size_t column)
{
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "<native array binding>"};
    static const EucRecordType empty = {.definition = &definition, .alignment = 1};
    EucSharedBinding *binding = euc_shared_binding_create(file, line, column);
    binding->aggregate = calloc(1, sizeof(*binding->aggregate));
    if (!binding->aggregate) euc_fail(file, line, column, "out of memory while preserving a native array binding");
    EucSharedAggregate *aggregate = binding->aggregate;
    aggregate->count = count; aggregate->stride = size;
    aggregate->references = references; aggregate->empty_references = empty_references;
    aggregate->value = (EucRecordValue){.type = &empty, .initialized = true};
    aggregate->value.data = euc_array_allocate_fields_aligned(&aggregate->memory,
        count ? count : 1, size, 0, alignment, file, line, column);
    return binding;
}

/* The source binding already owns its references. Clone its immutable storage
 * and type graph without creating a second language value. */
static inline EucSharedBinding *euc_shared_binding_adopt(EucRecordValue value,
    const EucRecordType *declared, const EucRecordType *payload,
    const char *file, size_t line, size_t column)
{
    EucSharedBinding *binding = euc_shared_binding_create(file, line, column);
    binding->aggregate = calloc(1, sizeof(*binding->aggregate));
    if (!binding->aggregate) euc_fail(file, line, column, "out of memory while preserving an aggregate binding");
    EucSharedAggregate *aggregate = binding->aggregate;
    aggregate->value = euc_record_value_clone(&aggregate->memory, value, file, line, column);
    aggregate->value.initialized = aggregate->value.readonly = true;
    if (aggregate->value.flags) memset(aggregate->value.flags, true, aggregate->value.type->flags * sizeof(bool));
    const EucRecordType *source_leaf = value.type, *frozen_leaf = aggregate->value.type;
    while (source_leaf->definition->kind == EUC_RECORD_ARRAY) {
        source_leaf = source_leaf->element; frozen_leaf = frozen_leaf->element;
    }
    /* A static source may not need a separate declared descriptor yet.
     * Later native captures still require its frozen element type. */
    aggregate->declared_type = !declared || declared == source_leaf ? frozen_leaf :
        euc_record_type_freeze(&aggregate->memory, declared, file, line, column);
    if (payload) aggregate->payload_type = payload == source_leaf ? frozen_leaf :
        euc_record_type_freeze(&aggregate->memory, payload, file, line, column);
    euc_shared_binding_preserve_contexts(binding);
    return binding;
}

/* A scalar profile shares its argument binding, including its native frame.
 * Freeze only the descriptor; the binding already owns the language value. */
static inline void euc_shared_binding_describe(EucSharedBinding *binding,
    EucRecordValue value, const char *file, size_t line, size_t column)
{
    if (!binding || (!binding->aggregate && !binding->module))
        euc_fail(file, line, column, "scalar profile requires a structured constant binding");
    if (!binding->profile_type) {
        EucMemoryScope *memory = binding->module ? &binding->module->memory : &binding->aggregate->memory;
        binding->profile_type = euc_record_type_freeze(memory, value.type, file, line, column);
    }
}

static inline EucRecordValue euc_shared_binding_profile_value(EucSharedBinding *binding,
    const char *file, size_t line, size_t column)
{
    if (!binding || !binding->profile_type)
        euc_fail(file, line, column, "scalar profile type is unavailable");
    return (EucRecordValue){.type = binding->profile_type,
        .data = binding->module ? binding->module->frame : binding->aggregate->value.data,
        .initialized = true, .readonly = true};
}

static inline void euc_shared_binding_release(EucSharedBinding *binding)
{
    if (!binding) return;
    euc_shared_binding_drop_owner(binding, NULL);
    euc_shared_binding_free(binding);
}

static inline void euc_shared_binding_hold_release(EucMemoryBlock *block)
{
    EucSharedBindingHold *hold = (void *)(block + 1);
    EucSharedBinding *binding = hold->binding;
    if (hold->owner) euc_shared_binding_drop_owner(binding, NULL);
    euc_shared_binding_free(binding);
}

static inline EucSharedBindingHold *euc_shared_binding_hold(EucMemoryScope *scope,
    EucSharedBinding *binding, bool owner, const char *file, size_t line, size_t column)
{
    if (owner && !binding->owners) euc_fail(file, line, column, "constant binding is no longer live");
    if (binding->storage == SIZE_MAX || binding->owners == SIZE_MAX)
        euc_fail(file, line, column, "too many saved constant contexts");
    EucSharedBindingHold *hold = euc_array_value_allocate(scope, 1, sizeof(*hold), file, line, column);
    *hold = (EucSharedBindingHold){.binding = binding, .owner = owner};
    scope->blocks->release = euc_shared_binding_hold_release;
    binding->storage++;
    if (owner) binding->owners++;
    return hold;
}

static inline EucSharedBindingHold *euc_shared_binding_hold_pointer(EucMemoryScope *scope,
    const EucPointer *value, bool owner, const char *file, size_t line, size_t column)
{
    return euc_shared_binding_hold(scope, euc_shared_binding_from_pointer(value), owner, file, line, column);
}

static inline void euc_shared_binding_transfer(EucSharedBindingHold *hold,
    EucReferenceTransfer *transfer, bool add, const char *file, size_t line, size_t column)
{
    if (!hold || hold->owner == add) return;
    EucSharedBinding *binding = hold->binding;
    if (add) {
        if (!binding->owners) euc_fail(file, line, column, "constant binding is no longer live");
        if (binding->owners == SIZE_MAX) euc_fail(file, line, column, "too many saved constant contexts");
        binding->owners++;
    } else euc_shared_binding_drop_owner(binding, transfer);
    hold->owner = add;
}

/* A projected constant shares its containing language binding. Keep an
 * immutable storage image for the ordinary value ABI without retaining its
 * pointer leaves a second time. Parent retirement uses the common queue. */
static inline EucSharedBinding *euc_shared_binding_project(EucRecordValue value,
    EucSharedBinding *parent, const EucRecordType *declared, const EucRecordType *payload,
    const char *file, size_t line, size_t column)
{
    if (!parent || !parent->owners || (!parent->aggregate && !parent->module))
        euc_fail(file, line, column, "projected constant requires a live containing binding");
    EucSharedBinding *binding = euc_shared_binding_adopt(value, declared, payload, file, line, column);
    binding->aggregate->projection = true;
    if (value.type->definition->kind == EUC_RECORD_POINTER)
        memcpy(&binding->value, binding->aggregate->value.data, sizeof binding->value);
    EucSharedBindingHold *hold = euc_shared_binding_hold(&binding->aggregate->memory,
        parent, true, file, line, column);
    hold->next = binding->aggregate->dependencies;
    binding->aggregate->dependencies = hold;
    return binding;
}

/* Compiler-private environment slots carry a borrowed binding address. The
 * enclosing shared value retains the binding, not another copy of its leaves. */
static const EucRecordDefinition euc_shared_binding_definition = {
    .kind = EUC_RECORD_INTEGER, .symbols = "<constant binding>"
};

static inline EucRecordType euc_shared_binding_type(void)
{
    return (EucRecordType){.definition = &euc_shared_binding_definition,
        .size = sizeof(EucSharedBinding *), .alignment = _Alignof(EucSharedBinding *),
        .flags = 1, .unsigned_integer = true};
}

static inline EucSharedBinding *euc_shared_record_binding(const EucRecordType *type,
    size_t position, const char *file, size_t line, size_t column)
{
    if (!type || position >= type->environment_count ||
        type->environment[position].type->definition != &euc_shared_binding_definition)
        euc_fail(file, line, column, "record initializer binding is unavailable");
    EucSharedBinding *binding;
    memcpy(&binding, type->environment[position].data, sizeof binding);
    return binding;
}

static inline void euc_shared_binding_depend(EucSharedBinding *binding,
    EucSharedBinding *dependency)
{
    EucSharedAggregate *aggregate = binding->aggregate;
    for (EucSharedBindingHold *hold = aggregate->dependencies; hold; hold = hold->next)
        if (hold->binding == dependency) return;
    EucSharedBindingHold *hold = euc_shared_binding_hold(&aggregate->memory, dependency,
        true, binding->file, binding->line, binding->column);
    hold->next = aggregate->dependencies; aggregate->dependencies = hold;
}

/* One implicit binding owns its dynamic receivers. Copies share that binding. */
static inline EucSharedBinding *euc_shared_binding_acquire(EucSharedBinding *binding)
{
    if (!binding) return NULL;
    if (!binding->owners) euc_fail(binding->file, binding->line, binding->column, "constant binding is no longer live");
    if (binding->owners == SIZE_MAX || binding->storage == SIZE_MAX)
        euc_fail(binding->file, binding->line, binding->column, "too many saved constant contexts");
    binding->owners++; binding->storage++;
    return binding;
}

static inline void euc_shared_binding_change(EucSharedBinding *binding,
    EucReferenceTransfer *transfer, bool add)
{
    if (!binding) return;
    if (add) (void)euc_shared_binding_acquire(binding);
    else { euc_shared_binding_drop_owner(binding, transfer); euc_shared_binding_free(binding); }
}

static inline EucSharedBinding *euc_collection_context_create(const char *file, size_t line, size_t column)
{
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "<collection binding>"};
    static const EucRecordType empty = {.definition = &definition, .alignment = 1};
    EucSharedBinding *binding = euc_shared_binding_create(file, line, column);
    binding->aggregate = calloc(1, sizeof(*binding->aggregate));
    if (!binding->aggregate) euc_fail(file, line, column, "out of memory while retaining a collection binding");
    binding->aggregate->value = (EucRecordValue){.type = &empty, .initialized = true};
    return binding;
}

static inline void euc_collection_context_bind_checked(EucSharedBinding *binding,
    const EucCollection *collection, EucPointer pointer, EucPointer *consumed, bool checked,
    const char *file, size_t line, size_t column)
{
    if (collection && collection->context) euc_shared_binding_depend(binding, collection->context);
    EucSharedBinding *receiver = euc_shared_binding_create(file, line, column);
    receiver->value = pointer;
    if (consumed) *consumed = NULL;
    else euc_collection_retain_checked(pointer, checked, file, line, column);
    euc_shared_binding_depend(binding, receiver);
    euc_shared_binding_release(receiver);
}

static inline void euc_collection_context_bind(EucSharedBinding *binding,
    const EucCollection *collection, EucPointer pointer, EucPointer *consumed,
    const char *file, size_t line, size_t column)
{
    euc_collection_context_bind_checked(binding, collection, pointer, consumed, true, file, line, column);
}

static inline const EucCollection *euc_collection_context_save(EucSharedBinding *binding,
    const EucCollection *source, const char *file, size_t line, size_t column)
{
    if (source->context) euc_shared_binding_depend(binding, source->context);
    EucCollection *copy = euc_array_value_allocate(&binding->aggregate->memory, 1, sizeof(*copy), file, line, column);
    *copy = *source; copy->context = binding; copy->source = source->source ? source->source : source;
    return copy;
}

static inline EucSharedBinding *euc_collection_context_acquire(const EucCollection *collection)
{
    return euc_shared_binding_acquire(collection ? collection->context : NULL);
}

/* Visit the immutable type graph once, including empty-array element types and
 * inactive alternatives. A dependency can be needed by a later initializer. */
static inline void euc_shared_binding_preserve_contexts(EucSharedBinding *binding)
{
    const EucRecordType *local[16], **types = local;
    size_t count = 1, capacity = sizeof local / sizeof local[0];
    types[0] = binding->aggregate->value.type;
    if (binding->aggregate->declared_type && binding->aggregate->declared_type != types[0])
        types[count++] = binding->aggregate->declared_type;
    if (binding->aggregate->payload_type && binding->aggregate->payload_type != types[0] &&
        binding->aggregate->payload_type != binding->aggregate->declared_type)
        types[count++] = binding->aggregate->payload_type;
    for (size_t i = 0; i < count; i++) {
        const EucRecordType *type = types[i];
        if (type->pointer_collection && type->pointer_collection->context)
            euc_shared_binding_depend(binding, type->pointer_collection->context);
        for (size_t j = 0; j < type->environment_count; j++)
            if (type->environment[j].type->definition == &euc_shared_binding_definition)
                euc_shared_binding_depend(binding, euc_shared_record_binding(type, j,
                    binding->file, binding->line, binding->column));
        size_t children = type->field_count + type->alternative_count + type->environment_count +
            (type->element != NULL) + (type->collection_arguments != NULL);
        for (size_t j = 0; j < children; j++) {
            const EucRecordType *child = j < type->field_count ? type->fields[j].type :
                j < type->field_count + type->alternative_count ? type->alternatives[j - type->field_count].type :
                j < type->field_count + type->alternative_count + type->environment_count ?
                    type->environment[j - type->field_count - type->alternative_count].type :
                j == type->field_count + type->alternative_count + type->environment_count && type->element ?
                    type->element : type->collection_arguments;
            size_t known = 0;
            while (known < count && types[known] != child) known++;
            if (known < count) continue;
            if (count == capacity) {
                if (capacity > (size_t)PTRDIFF_MAX / 2 / sizeof(*types))
                    euc_fail(binding->file, binding->line, binding->column, "record context graph exceeds the native domain");
                capacity *= 2;
                const EucRecordType **grown = malloc(capacity * sizeof(*grown));
                if (!grown) euc_fail(binding->file, binding->line, binding->column, "out of memory while preserving record contexts");
                memcpy(grown, types, count * sizeof(*types));
                if (types != local) free(types);
                types = grown;
            }
            types[count++] = child;
        }
    }
    if (types != local) free(types);
}

/* A type context owns only its initializer bindings, independently of payload
 * assignment. Its hold can retire before the physical type buffer is freed. */
static inline EucSharedBindingHold *euc_record_context_hold(EucMemoryScope *scope,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "<type context>"};
    static const EucRecordType empty = {.definition = &definition, .alignment = 1};
    EucSharedBinding *binding = euc_shared_binding_create(file, line, column);
    binding->aggregate = calloc(1, sizeof(*binding->aggregate));
    if (!binding->aggregate) euc_fail(file, line, column, "out of memory while preserving a type context");
    binding->aggregate->value = (EucRecordValue){.type = &empty, .initialized = true};
    binding->aggregate->declared_type = type;
    euc_shared_binding_preserve_contexts(binding);
    binding->aggregate->declared_type = NULL;
    EucSharedBindingHold *hold = binding->aggregate->dependencies ?
        euc_shared_binding_hold(scope, binding, true, file, line, column) : NULL;
    euc_shared_binding_release(binding);
    return hold;
}

/* Concrete object types keep the same initializer bindings as stored record
 * types. Their last object retires logical ownership before physical storage. */
static inline void euc_collection_type_context(EucObjectType *type, bool retain,
    const char *file, size_t line, size_t column)
{
    if (retain) type->context = euc_record_context_hold(&type->memory, type->type, file, line, column);
    else if (type->context) {
        EucReferenceTransfer transfer = {0};
        euc_shared_binding_transfer(type->context, &transfer, false, file, line, column);
        euc_collection_reference_commit(&transfer, file, line, column);
    }
}

static inline void euc_collection_definition_release(EucMemoryBlock *block)
{
    EucObjectType *definition = (void *)(block + 1);
    euc_memory_release(&definition->memory);
}

/* Definition inputs are evaluated at the collection declaration. Their owner
 * is the declaring value scope; allocated objects capture their own type data. */
static inline void euc_collection_define(EucCollection *collection, EucMemoryScope *scope,
    const EucRecordType *type, const char *file, size_t line, size_t column)
{
    EucObjectType *definition = euc_array_value_allocate(scope, 1, sizeof(*definition), file, line, column);
    *definition = (EucObjectType){0};
    scope->blocks->release = euc_collection_definition_release;
    definition->type = euc_record_type_capture(&definition->memory, type, file, line, column);
    euc_collection_type_context(definition, true, file, line, column);
    collection->definition = definition;
}

static inline EucRecordValue euc_collection_argument(const EucCollection *collection, size_t index,
    const char *file, size_t line, size_t column)
{
    if (!collection->definition || index >= collection->definition->type->environment_count / 2)
        euc_fail(file, line, column, "collection object type argument is unavailable");
    EucRecordConstant value = collection->definition->type->environment[2 * index];
    return (EucRecordValue){.type = value.type, .data = (void *)value.data, .initialized = true, .readonly = true};
}

static inline EucSharedBinding *euc_collection_argument_binding(const EucCollection *collection, size_t index,
    const char *file, size_t line, size_t column)
{
    (void)euc_collection_argument(collection, index, file, line, column);
    return euc_shared_record_binding(collection->definition->type, 2 * index + 1, file, line, column);
}

/* Domains are type-only witnesses, independent of placeholder input bytes. */
static inline void euc_collection_require_domain(const EucCollection *collection,
    size_t index, const EucRecordType *required, const char *file, size_t line, size_t column)
{
    if (!EUC_CHECKS) return;
    if (!collection || !collection->definition || index >= collection->definition->type->field_count)
        euc_fail(file, line, column, "collection argument domain is unavailable");
    euc_record_require_type(required, collection->definition->type->fields[index].type,
        file, line, column);
}

static inline void euc_collection_require_input(EucRecordConstant required,
    const EucCollection *provided, size_t provided_index, const char *name,
    const char *file, size_t line, size_t column)
{
    if (!EUC_CHECKS) return;
    EucRecordValue b = euc_collection_argument(provided, provided_index, file, line, column);
    if (euc_record_constants_equal(&required, &(EucRecordConstant){b.type, b.data})) return;
    fprintf(stderr, "%s:%zu:%zu: error: collection reference has a different fixed argument '%s'\n", file, line, column, name);
    EucRecordLocation declaration = required.type->definition->location;
    fprintf(stderr, "%s:%zu:%zu: note: fixed argument is required here\n", declaration.file, declaration.line, declaration.column);
    exit(EXIT_FAILURE);
}

#endif
