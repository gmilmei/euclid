#ifndef EUCLID_NATIVE_STORAGE_H
#define EUCLID_NATIVE_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct NativeStorage {
    size_t size, alignment;
} NativeStorage;

/* Keep all native aggregate arithmetic within the addressable domain. */
static inline bool native_storage_repeat(NativeStorage *storage, size_t count)
{
    if (!storage->alignment || storage->size > (size_t)PTRDIFF_MAX) return false;
    size_t padding = (storage->alignment - storage->size % storage->alignment) % storage->alignment;
    if (padding > (size_t)PTRDIFF_MAX - storage->size) return false;
    size_t stride = storage->size + padding;
    if (count && stride > (size_t)PTRDIFF_MAX / count) return false;
    storage->size = stride * count;
    return true;
}

static inline bool native_storage_append(NativeStorage *record, NativeStorage field)
{
    if (!field.alignment || field.size > (size_t)PTRDIFF_MAX || record->size > (size_t)PTRDIFF_MAX) return false;
    size_t padding = (field.alignment - record->size % field.alignment) % field.alignment;
    if (padding > (size_t)PTRDIFF_MAX - record->size) return false;
    size_t offset = record->size + padding;
    if (field.size > (size_t)PTRDIFF_MAX - offset) return false;
    record->size = offset + field.size;
    if (field.alignment > record->alignment) record->alignment = field.alignment;
    return true;
}

static inline bool native_storage_finish_record(NativeStorage *record, bool empty)
{
    /* Keep a native minimum byte even when every logical field is empty. */
    if (empty || !record->size) record->size = 1;
    return native_storage_repeat(record, 1);
}

#endif
