#include "collection_runtime.h"
#include <assert.h>

#define HERE "collection-runtime.euc", 17, 9
static const EucRecordDefinition integer_definition = {
    EUC_RECORD_INTEGER, "integer", NULL, {"collection-runtime.euc", 3, 5}};

static EucRecordType integer_type(void)
{
    return euc_record_scalar_type(&integer_definition, false);
}

typedef struct TestZone {
    size_t allocated, released;
    bool nil, misaligned;
} TestZone;

typedef struct TestBlock { size_t size; } TestBlock;

static EucZoneAllocation zone_allocate(void *receiver, size_t size, size_t alignment,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    TestZone *zone = receiver;
    zone->allocated++;
    if (zone->nil) return (EucZoneAllocation){0};
    TestBlock *block = malloc(sizeof(*block) + size + alignment);
    assert(block);
    block->size = size;
    unsigned char *data = (unsigned char *)(block + 1);
    data += (alignment - (uintptr_t)data % alignment) % alignment;
    if (zone->misaligned) data++;
    return (EucZoneAllocation){(EucPointer)block, data};
}

static void zone_deallocate(void *receiver, EucPointer original, size_t size,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    TestZone *zone = receiver;
    TestBlock *block = (TestBlock *)original;
    assert(block->size == size);
    zone->released++;
    free(block);
}

static void zone_integration(void)
{
    TestZone zone = {0};
    EucCollection collection;
    euc_collection_initialize(&collection, "zoned", HERE);
    collection.zone = (EucZone){&zone, zone_allocate, zone_deallocate};
    for (size_t alignment = 1; alignment <= 4096; alignment *= 2) {
        EucRecordType type = integer_type();
        type.alignment = alignment;
        EucPointer first = euc_collection_new(&collection, &type, HERE);
        assert((uintptr_t)first->value.data % alignment == 0);
        EucPointer second = euc_collection_new(&collection, &type, HERE);
        euc_record_scalar_write(first->value, (EucRecordOrdinal){42, false}, HERE);
        assert(euc_record_signed_value(first->value, HERE) == 42);
        euc_collection_free(&collection, first, HERE);
        euc_collection_free(&collection, second, HERE);
    }
    assert(zone.allocated == 26 && zone.released == 26);
}

static void collection_context_cache(void)
{
    EucCollection parents = {0}, cells = {0}, objects = {0};
    euc_collection_initialize_control(&parents, "parents", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize(&cells, "cells", HERE);
    euc_collection_initialize(&objects, "objects", HERE);
    EucRecordType integer = integer_type();
    EucPointer parent = euc_collection_new(&parents, &integer, HERE);
    euc_collection_retain(parent, HERE);
    EucSharedBinding *first = euc_collection_context_create(HERE);
    EucSharedBinding *second = euc_collection_context_create(HERE);
    euc_collection_context_bind(first, &parents, parent, NULL, HERE);
    euc_collection_context_bind(second, &parents, parent, NULL, HERE);
    static const EucRecordDefinition definition = {EUC_RECORD_POINTER, "link", NULL, {"collection-runtime.euc", 3, 5}};
    EucRecordType a = {.definition = &definition, .size = sizeof(EucPointer), .alignment = _Alignof(EucPointer),
        .flags = 1, .contains_references = true, .collection = cells.identity,
        .pointer_collection = euc_collection_context_save(first, &cells, HERE)};
    EucRecordType alias = a, b = a;
    b.pointer_collection = euc_collection_context_save(second, &cells, HERE);
    assert(euc_record_type_equal(&a, &b));
    EucPointer x = euc_collection_new(&objects, &a, HERE);
    EucPointer y = euc_collection_new(&objects, &alias, HERE);
    EucPointer z = euc_collection_new(&objects, &b, HERE);
    assert(x->type_owner == y->type_owner);
    euc_shared_binding_release(first); euc_shared_binding_release(second);
    assert(parent->references == 3);
    assert(x->type_owner != z->type_owner);
    euc_collection_free(&objects, x, HERE);
    assert(parent->references == 3);
    euc_collection_free(&objects, z, HERE);
    assert(parent->references == 2);
    euc_collection_free(&objects, y, HERE);
    assert(parent->references == 1);
    euc_collection_release(parent, HERE);
}

static void integration(void)
{
    assert(sizeof(EucPointer) == sizeof(void *));
    EucCollection first = {0}, second = {0};
    euc_collection_initialize(&first, "first", HERE);
    euc_collection_initialize(&second, "second", HERE);
    assert(first.identity && first.identity != second.identity);
    EucRecordType type = integer_type();
    EucPointer a = euc_collection_new(&first, &type, HERE);
    EucPointer b = euc_collection_new(&first, &type, HERE);
    assert(a != b && a->type_owner == b->type_owner && a->type_owner->objects == 2);
    assert(a->value.type != &type && a->value.flags && !*a->value.flags);
    EucRecordValue value = euc_collection_access(&first, a, HERE);
    euc_record_scalar_write(value, (EucRecordOrdinal){42, false}, HERE);
    assert(euc_record_signed_value(euc_collection_access(&first, a, HERE), HERE) == 42);
    euc_collection_free(&first, a, HERE);
    assert(first.recent_type == b->type_owner && b->type_owner->objects == 1);
    EucRecordType small = integer_type(); small.upper.magnitude = 7;
    EucPointer c = euc_collection_new(&first, &small, HERE);
    assert(c->type_owner != b->type_owner && c->value.type->upper.magnitude == 7);
    euc_collection_free(&first, b, HERE);
    assert(first.recent_type == c->type_owner);
    euc_collection_free(&first, c, HERE);
    assert(!first.recent_type);
    uint64_t previous = first.identity;
    euc_collection_initialize(&first, "first", HERE);
    assert(first.identity != previous && first.identity != second.identity);
    for (size_t alignment = 1; alignment <= 4096; alignment *= 2) {
        EucRecordType aligned = integer_type(); aligned.alignment = alignment;
        EucPointer p = euc_collection_new(&first, &aligned, HERE);
        assert((uintptr_t)p->value.data % alignment == 0);
        assert(euc_reference_collection(p->value.owner) == first.identity);
        assert(euc_reference_collection(NULL) == 0);
        assert((unsigned char *)p->value.data >= (unsigned char *)p->value.flags + p->value.type->flags);
        euc_record_scalar_write(p->value, (EucRecordOrdinal){alignment, false}, HERE);
        assert(euc_record_unsigned_ordinal(euc_record_scalar_read(p->value, HERE), HERE) == alignment);
        euc_collection_free(&first, p, HERE);
        assert(!first.recent_type);
    }
    euc_collection_require(&first, NULL, HERE);
    puts("Collection runtime integration tests passed");
}

static void reference_ancestry(void)
{
    EucMemoryScope ordinary = {0};
    assert(!euc_reference_contains(euc_reference_origin(&ordinary), 0));
    EucCollection first, second, third;
    euc_collection_initialize(&first, "first", HERE);
    euc_collection_initialize(&second, "second", HERE);
    euc_collection_initialize(&third, "third", HERE);
    EucRecordType type = integer_type();
    EucPointer p = euc_collection_new(&first, &type, HERE);
    second.parent_origin = euc_reference_origin(p->value.owner);
    EucPointer q = euc_collection_new(&second, &type, HERE);
    third.parent_origin = euc_reference_origin(q->value.owner);
    EucPointer r = euc_collection_new(&third, &type, HERE);
    EucReferenceOrigin origin = euc_reference_origin(r->value.owner);
    assert(euc_reference_contains(origin, first.identity));
    assert(euc_reference_contains(origin, second.identity));
    assert(euc_reference_contains(origin, third.identity));
    assert(!euc_reference_contains(origin, 0));
    euc_collection_free(&second, q, HERE);
    euc_collection_free(&first, p, HERE);
    /* The inner object's ancestry is an independent metadata snapshot. */
    assert(euc_reference_contains(origin, first.identity));
    assert(euc_reference_contains(origin, second.identity));
    euc_collection_free(&third, r, HERE);
}

static void scoped_free(void)
{
    TestZone zone = {0};
    EucCollection first, second;
    euc_collection_initialize_control(&first, "first", EUC_COLLECTION_CHECKABLE, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "second", EUC_COLLECTION_CHECKABLE, UINT64_MAX, HERE);
    first.zone = second.zone = (EucZone){&zone, zone_allocate, zone_deallocate};
    EucRecordType type = integer_type();
    EucPointer kept = euc_collection_new(&first, &type, HERE);
    EucPointer retired = euc_collection_new(&second, &type, HERE);
    euc_collection_retain(kept, HERE);
    euc_collection_retain(retired, HERE);
    /* A synthetic count tests suppression without leaving a dangling alias. */
    euc_collection_retain(retired, HERE);
    EucObjectType *saved = first.recent_type;
    euc_collection_free_checked(&first, retired, false, HERE);
    assert(zone.allocated == 2 && zone.released == 1);
    assert(first.recent_type == saved && !second.recent_type);
    euc_collection_free_checked(&first, kept, true, HERE);
    assert(zone.released == 2 && !first.recent_type);
}

int main(int argc, char **argv)
{
    if (argc == 1) { scoped_free(); reference_ancestry(); integration(); zone_integration(); collection_context_cache(); return 0; }
    EucCollection first = {0}, second = {0};
    euc_collection_initialize(&first, "first", HERE);
    euc_collection_initialize(&second, "second", HERE);
    EucRecordType type = integer_type();
    if (!strcmp(argv[1], "free-count") || !strcmp(argv[1], "free-foreign")) {
        first.mode = second.mode = EUC_COLLECTION_CHECKABLE;
        first.maximum_references = second.maximum_references = UINT64_MAX;
        bool foreign = !strcmp(argv[1], "free-foreign");
        EucPointer value = euc_collection_new(foreign ? &second : &first, &type, HERE);
        euc_collection_retain(value, HERE);
        if (!foreign) euc_collection_retain(value, HERE);
        euc_collection_free_checked(&first, value, true, HERE);
        return 2;
    }
    if (!strcmp(argv[1], "refCount-wrong")) {
        first.mode = second.mode = EUC_COLLECTION_COUNTED;
        first.maximum_references = second.maximum_references = UINT64_MAX;
        EucPointer value = euc_collection_new(&second, &type, HERE);
        euc_collection_retain(value, HERE);
        (void)euc_collection_ref_count_checked(&first, value, true, HERE);
        return 2;
    }
    if (!strcmp(argv[1], "zone-nil") || !strcmp(argv[1], "zone-alignment")) {
        TestZone zone = {.nil = !strcmp(argv[1], "zone-nil"), .misaligned = !strcmp(argv[1], "zone-alignment")};
        first.zone = (EucZone){&zone, zone_allocate, zone_deallocate};
        (void)euc_collection_new(&first, &type, HERE);
        return 2;
    }
    EucPointer p = euc_collection_new(&first, &type, HERE);
    if (!strcmp(argv[1], "nil")) (void)euc_collection_access(&first, NULL, HERE);
    else if (!strcmp(argv[1], "wrong")) (void)euc_collection_access(&second, p, HERE);
    else if (!strcmp(argv[1], "type")) euc_collection_require_type(&first, &second, HERE);
    else if (!strcmp(argv[1], "require")) euc_collection_require(&second, p, HERE);
    else if (!strcmp(argv[1], "reused")) {
        euc_collection_initialize(&first, "first", HERE);
        (void)euc_collection_access(&first, p, HERE);
    } else if (!strcmp(argv[1], "uninitialized")) (void)euc_record_signed_value(p->value, HERE);
    else if (!strcmp(argv[1], "size")) {
        type.size = (size_t)PTRDIFF_MAX;
        (void)euc_collection_new(&first, &type, HERE);
    } else if (!strcmp(argv[1], "alignment")) {
        type.alignment = 3;
        (void)euc_collection_new(&first, &type, HERE);
    } else return 2;
    return 2;
}
