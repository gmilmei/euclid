#define EUC_POINTER_CONVERTERS 1
#include "collection_runtime.h"
#include <assert.h>

#define HERE "pointer-addresses.euc", 17, 9

static size_t retained_initializations, retained_finalizations, retained_contexts;

static void retained_initialize(EucRecordValue value, const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    memcpy(value.data, value.type->native_context, sizeof(uint64_t));
    *value.flags = true;
    retained_initializations++;
}

static void retained_ready(EucRecordValue value, const char *message,
    const char *file, size_t line, size_t column)
{
    if (!*value.flags) euc_check_fail(file, line, column, message ? message : "uninitialized native value");
}

static void retained_finalize(EucRecordValue value, const char *file, size_t line, size_t column)
{
    retained_ready(value, NULL, file, line, column);
    retained_finalizations++;
}

static void retained_copy(EucRecordValue target, EucRecordValue source,
    EucRecordCopyContext *context, const char *file, size_t line, size_t column)
{
    (void)context;
    retained_ready(source, NULL, file, line, column);
    memcpy(target.data, source.data, sizeof(uint64_t));
    *target.flags = true;
}

static bool retained_equal(EucRecordValue a, EucRecordValue b,
    const char *file, size_t line, size_t column)
{
    retained_ready(a, NULL, file, line, column);
    retained_ready(b, NULL, file, line, column);
    return !memcmp(a.data, b.data, sizeof(uint64_t));
}

static void *retained_context(const void *source, EucMemoryScope *owner,
    const char *file, size_t line, size_t column)
{
    void *copy = euc_array_value_allocate(owner, 1, sizeof(uint64_t), file, line, column);
    memcpy(copy, source, sizeof(uint64_t));
    retained_contexts++;
    return copy;
}

static bool retained_context_equal(const void *a, const void *b)
{
    return !memcmp(a, b, sizeof(uint64_t));
}

static void retained_native_type(void)
{
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_NATIVE, .symbols = "retained frame"};
    static const EucRecordNativeOperations operations = {
        .initialize = retained_initialize, .ready = retained_ready, .finalize = retained_finalize,
        .copy = retained_copy, .equal = retained_equal,
        .copy_context = retained_context, .equal_context = retained_context_equal
    };
    uint64_t seed = 42;
    EucRecordType type = euc_record_native_type(&definition, &operations,
        sizeof(uint64_t), _Alignof(uint64_t), HERE);
    type.flags = 1; type.native_context = &seed;
    EucCollection original, foreign;
    euc_collection_initialize_control(&original, "original", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&foreign, "foreign", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucPointer first = euc_collection_new(&original, &type, HERE);
    euc_collection_retain(first, HERE);
    EucPointer alias = euc_pointer_view_from_address(&foreign, first->value.type,
        euc_pointer_to_address(first), HERE);
    euc_collection_retain(alias, HERE);
    EucObjectType *owner = first->type_owner;
    bool *flags = first->value.flags;
    size_t contexts = retained_contexts;
    seed = 99;
    euc_collection_release(first, HERE);
    assert(!retained_finalizations);
    for (size_t i = 0; i < 3; i++) {
        EucPointer restored = euc_pointer_view_from_address(&original, NULL,
            euc_pointer_to_address(alias), HERE);
        euc_collection_retain(restored, HERE);
        assert(restored->type_owner == owner && restored->value.flags == flags);
        assert(*(const uint64_t *)restored->value.type->native_context == 42);
        assert(*(const uint64_t *)restored->value.data == 42);
        assert(retained_initializations == 1 && retained_contexts == contexts);
        if (i == 2) euc_collection_release(alias, HERE);
        euc_collection_release(restored, HERE);
        assert(retained_finalizations == (i == 2 ? 1u : 0u));
    }
}

static void aggregate_conversions(EucCollection *collection, EucPointer first, EucPointer second)
{
    static const EucRecordDefinition pointer_definition = {EUC_RECORD_POINTER, "pointer", NULL, {"pointer-addresses.euc", 2, 1}};
    static const EucRecordDefinition word_definition = {EUC_RECORD_INTEGER, "address", NULL, {"pointer-addresses.euc", 3, 1}};
    static const EucRecordDefinition array_definition = {EUC_RECORD_ARRAY, "array", NULL, {"pointer-addresses.euc", 4, 1}};
    static const EucRecordDefinition record_definition = {EUC_RECORD_STRUCTURE, "record", NULL, {"pointer-addresses.euc", 5, 1}};
    static const EucRecordDefinition boolean_definition = {EUC_RECORD_BOOLEAN, "Boolean", NULL, {"pointer-addresses.euc", 6, 1}};
    EucRecordType pointer = {.definition = &pointer_definition, .size = sizeof(EucPointer),
        .alignment = _Alignof(EucPointer), .flags = 1, EUC_POINTER_METADATA .collection = collection->identity};
    EucRecordType word = euc_record_scalar_type(&word_definition, true);
    EucRecordType boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordType pointers = euc_record_array_type(&array_definition, &word, &pointer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){4, false}, HERE);
    EucRecordType words = euc_record_array_type(&array_definition, &word, &word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){4, false}, HERE);
    EucPointer source[] = {first, NULL, first, second}, decoded[4] = {0};
    uint64_t encoded[4] = {0};
    EucRecordValue input = {.type = &pointers, .data = source, .initialized = true, .readonly = true};
    EucRecordValue output = {.type = &words, .data = encoded, .initialized = true};
    euc_record_convert_into(output, input, &pointers, HERE);
    assert(encoded[0] == euc_pointer_to_address(first) && encoded[1] == 0);
    assert(encoded[2] == encoded[0] && encoded[3] == euc_pointer_to_address(second));
    assert(source[0] == first && source[2] == first && source[3] == second);
    bool flags[4] = {0};
    EucRecordValue restored = {.type = &pointers, .data = decoded, .flags = flags};
    euc_record_convert_into(restored, output, &words, HERE);
    for (size_t i = 0; i < 4; i++) assert(decoded[i] == source[i] && flags[i]);

    EucRecordField fields[] = {{.name = "left", .type = &pointer}, {.name = "ready", .type = &boolean},
        {.name = "right", .type = &pointer}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 3, HERE);
    unsigned char shifted[32] = {0}, before[32], bytes[32] = {0};
    EucRecordValue value = {.type = &record, .data = shifted, .bit_offset = 3, .initialized = true};
    for (size_t i = 0; i < 3; i++) {
        EucRecordValue field = euc_record_field_view(value, i, HERE);
        uint64_t bits;
        if (i == 1) bits = 1;
        else { EucPointer p = i == 0 ? first : second; memcpy(&bits, &p, sizeof bits); field.type = &word; }
        euc_record_scalar_write(field, (EucRecordOrdinal){bits, false}, HERE);
    }
    memcpy(before, shifted, sizeof before);
    EucRecordType raw = euc_record_array_type(&array_definition, &word, &word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){record.size / sizeof(uint64_t), false}, HERE);
    output = (EucRecordValue){.type = &raw, .data = bytes, .initialized = true};
    euc_record_convert_into(output, value, &record, HERE);
    assert(!memcmp(before, shifted, sizeof before));
    uint64_t left, right;
    memcpy(&left, bytes + fields[0].offset, sizeof left);
    memcpy(&right, bytes + fields[2].offset, sizeof right);
    assert(left == euc_pointer_to_address(first) && right == euc_pointer_to_address(second));

    static const unsigned char true_tag = 1, false_tag = 0;
    static const int family = 0;
    EucRecordField pointer_field = {.name = "item", .type = &pointer};
    EucRecordField numeric_field = {.name = "number", .type = &word};
    EucRecordType pointer_arm = euc_record_structure_type(&record_definition, &pointer_field, 1, HERE);
    EucRecordType numeric_arm = euc_record_structure_type(&record_definition, &numeric_field, 1, HERE);
    pointer_arm.variant_family = numeric_arm.variant_family = &family;
    pointer_arm.variant_tag = (EucRecordConstant){&boolean, &true_tag};
    numeric_arm.variant_tag = (EucRecordConstant){&boolean, &false_tag};
    EucRecordAlternative arms[] = {
        {.lower = {1, false}, .upper = {1, false}, .type = &pointer_arm},
        {.lower = {0, false}, .upper = {0, false}, .type = &numeric_arm}
    };
    EucRecordType variant = euc_record_variant_type(&record_definition, &family, &boolean,
        arms, 2, 0, false, (EucRecordOrdinal){0}, HERE);
    raw = euc_record_array_type(&array_definition, &word, &word, (EucRecordOrdinal){1, false},
        (EucRecordOrdinal){variant.size / sizeof(uint64_t), false}, HERE);
    unsigned char variant_data[64] = {0}, restored_data[64] = {0};
    assert(variant.size <= sizeof variant_data && variant.size <= sizeof bytes);
    for (size_t active = 0; active < 2; active++) {
        memset(variant_data, 0, sizeof variant_data);
        uint64_t contents = 1;
        if (active) memcpy(&contents, &first, sizeof contents);
        memcpy(variant_data, &contents, sizeof contents);
        variant_data[variant.tag_offset] = (unsigned char)active;
        input = (EucRecordValue){.type = &variant, .data = variant_data, .initialized = true};
        output = (EucRecordValue){.type = &raw, .data = bytes, .initialized = true};
        euc_record_convert_into(output, input, &variant, HERE);
        memcpy(&contents, bytes, sizeof contents);
        assert(contents == (active ? euc_pointer_to_address(first) : 1));
        restored = (EucRecordValue){.type = &variant, .data = restored_data, .initialized = true};
        euc_record_convert_into(restored, output, &raw, HERE);
        memcpy(&contents, restored_data, sizeof contents);
        uint64_t expected = 1;
        if (active) memcpy(&expected, &first, sizeof expected);
        assert(contents == expected && restored_data[variant.tag_offset] == active);
    }
}

typedef struct TestZone {
    struct EucObject block;
    void *data;
    size_t releases;
} TestZone;

static EucZoneAllocation zone_allocate(void *receiver, size_t size, size_t alignment,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    TestZone *zone = receiver;
    size_t unit = alignment > _Alignof(max_align_t) ? alignment : _Alignof(max_align_t);
    zone->data = aligned_alloc(unit, (size + unit - 1) / unit * unit);
    assert(zone->data);
    return (EucZoneAllocation){&zone->block, zone->data};
}

static void zone_deallocate(void *receiver, EucPointer block, size_t size,
    const char *file, size_t line, size_t column)
{
    (void)size; (void)file; (void)line; (void)column;
    TestZone *zone = receiver;
    assert(block == &zone->block);
    free(zone->data); zone->data = NULL; zone->releases++;
}

static void shared_storage_views(void)
{
    static const EucRecordDefinition word_definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition pointer_definition = {.kind = EUC_RECORD_POINTER, .symbols = "pointer"};
    static const EucRecordDefinition record_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "box"};
    EucRecordType word = euc_record_scalar_type(&word_definition, false);
    EucCollection children, first, second, third;
    euc_collection_initialize_control(&children, "children", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&first, "first", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "second", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&third, "third", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucRecordType pointer = {.definition = &pointer_definition, .size = sizeof(EucPointer),
        .alignment = _Alignof(EucPointer), .flags = 1, .contains_references = true,
        EUC_POINTER_METADATA .collection = children.identity};
    EucRecordField field = {.name = "child", .type = &pointer};
    EucRecordType box = euc_record_structure_type(&record_definition, &field, 1, HERE);
    EucMemoryScope types = {0};
    euc_collection_define(&second, &types, &box, HERE);
    euc_collection_define(&third, &types, &box, HERE);
    for (size_t order = 0; order < 3; order++) {
        EucPointer child = euc_collection_new(&children, &word, HERE);
        euc_collection_retain(child, HERE);
        EucPointer original = euc_collection_new(&first, &box, HERE);
        euc_collection_retain(original, HERE);
        EucRecordValue slot = euc_record_field_view(original->value, 0, HERE);
        euc_collection_pointer_store(slot, child, NULL, HERE);
        uint64_t address = euc_pointer_to_address(original);
        EucPointer a = euc_pointer_view_from_address(&second, &box, address, HERE);
        EucPointer b = euc_pointer_view_from_address(&third, &box, address, HERE);
        euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
        assert(euc_pointer_view_from_address(&second, &box, address, HERE) == a);
        assert(child->references == 2 && original->references == 1 && a->references == 1);
        EucPointer entries[] = {original, a, b};
        euc_collection_release(entries[order], HERE);
        assert(child->references == 2);
        euc_collection_release(entries[(order + 1) % 3], HERE);
        assert(child->references == 2);
        EucPointer last = entries[(order + 2) % 3];
        assert(euc_pointer_to_address(last) == address);
        EucPointer stored;
        memcpy(&stored, last->value.data, sizeof stored);
        assert(stored == child);
        euc_collection_release(last, HERE);
        assert(child->references == 1);
        assert(!euc_pointer_address_find(first.identity, address));
        assert(!euc_pointer_address_find(second.identity, address));
        assert(!euc_pointer_address_find(third.identity, address));
        euc_collection_release(child, HERE);
    }
    TestZone zone = {0};
    first.zone = (EucZone){&zone, zone_allocate, zone_deallocate};
    EucPointer original = euc_collection_new(&first, &word, HERE);
    euc_collection_retain(original, HERE);
    euc_record_scalar_write(original->value, (EucRecordOrdinal){42, false}, HERE);
    EucPointer view = euc_pointer_view_from_address(&second, &word, euc_pointer_to_address(original), HERE);
    euc_collection_retain(view, HERE);
    euc_collection_release(original, HERE);
    assert(zone.releases == 0 && euc_record_unsigned_value(view->value, HERE) == 42);
    euc_collection_release(view, HERE);
    assert(zone.releases == 1);
    euc_memory_release(&types);
}

static void typed_storage_views(void)
{
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    EucRecordType signed_word = euc_record_scalar_type(&definition, false);
    EucRecordType unsigned_word = euc_record_scalar_type(&definition, true);
    EucRecordType narrow = unsigned_word; narrow.upper.magnitude = 10;
    assert(euc_record_storage_compatible(&signed_word, &unsigned_word));
    assert(euc_record_storage_compatible(&signed_word, &narrow));
    static const EucRecordDefinition record_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "extended word"};
    static const EucRecordDefinition array_definition = {.kind = EUC_RECORD_ARRAY, .symbols = "words"};
    EucRecordType words = euc_record_array_type(&array_definition, &unsigned_word, &signed_word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucRecordField pair_fields[] = {{.name = "left", .type = &unsigned_word}, {.name = "right", .type = &unsigned_word}};
    EucRecordType pair = euc_record_structure_type(&record_definition, pair_fields, 2, HERE);
    assert(euc_record_storage_compatible(&words, &pair));
    assert(euc_record_storage_compatible(&pair, &words));
    size_t first;
    assert(euc_record_storage_window(&signed_word, &words, sizeof(uint64_t), &first) && first == 1);
    assert(euc_record_storage_window(&signed_word, &pair, sizeof(uint64_t), &first) && first == 1);
    assert(!euc_record_storage_window(&words, &pair, sizeof(uint64_t), &first));
    EucRecordType byte = signed_word; byte.size = byte.alignment = 1;
    assert(!euc_record_storage_window(&byte, &words, 1, &first));
    EucStorageRange truncated = {.first = SIZE_MAX};
    assert(!euc_record_storage_range((EucStorageCell){.type = &words, .bit_width = 8}, 0, 0, 1, &truncated));
    EucRecordType matrix = euc_record_array_type(&array_definition, &unsigned_word, &words,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){3, false}, HERE);
    assert(euc_record_storage_window(&words, &matrix, sizeof(uint64_t), &first) && first == 1);
    EucRecordField packed_fields[] = {
        {.name = "head", .type = &narrow, .offset = 0, .bit_width = 8},
        {.name = "low", .type = &narrow, .offset = 1, .bit_width = 4},
        {.name = "high", .type = &narrow, .offset = 1, .bit_offset = 4, .bit_width = 4},
        {.name = "tail", .type = &narrow, .offset = 2, .bit_width = 8}};
    EucRecordType packed = euc_record_machine_type(&record_definition, packed_fields, 4, 1, HERE);
    EucRecordField selected_fields[] = {
        {.name = "low", .type = &narrow, .offset = 0, .bit_width = 4},
        {.name = "high", .type = &narrow, .offset = 0, .bit_offset = 4, .bit_width = 4}};
    EucRecordType selected = euc_record_machine_type(&record_definition, selected_fields, 2, 1, HERE);
    assert(euc_record_storage_window(&selected, &packed, 1, &first) && first == 1);
    EucRecordType hidden = selected; hidden.field_count = hidden.flags = 1;
    assert(!euc_record_storage_window(&hidden, &packed, 1, &first));
    /* Equal byte coverage is insufficient if a flag now names another cell. */
    pair_fields[0].offset = sizeof(uint64_t); pair_fields[1].offset = 0;
    assert(!euc_record_storage_compatible(&words, &pair));
    pair_fields[0].offset = 0; pair_fields[1].offset = sizeof(uint64_t);
    pair_fields[1].bit_width = 63;
    assert(!euc_record_storage_compatible(&words, &pair));
    pair_fields[1].bit_width = 0;
    EucRecordType short_words = words; short_words.length = 1;
    short_words.size = sizeof(uint64_t); short_words.flags = 1;
    assert(!euc_record_storage_compatible(&short_words, &pair));
    EucRecordField signed_field = {.name = "word", .type = &signed_word, .bit_width = 96};
    EucRecordField unsigned_field = {.name = "word", .type = &unsigned_word, .bit_width = 96};
    EucRecordType signed_extended = euc_record_machine_type(&record_definition, &signed_field, 1, 1, HERE);
    EucRecordType unsigned_extended = euc_record_machine_type(&record_definition, &unsigned_field, 1, 1, HERE);
    assert(!euc_record_storage_compatible(&signed_extended, &unsigned_extended));
    EucRecordType signed_small = signed_word, positive_small = signed_word;
    signed_small.lower = (EucRecordOrdinal){10, true}; signed_small.upper = (EucRecordOrdinal){10, false};
    positive_small.lower = (EucRecordOrdinal){0, false}; positive_small.upper = (EucRecordOrdinal){10, false};
    signed_field.type = &signed_small; unsigned_field.type = &positive_small;
    assert(!euc_record_storage_compatible(&signed_extended, &unsigned_extended));
    EucCollection source, second, third;
    euc_collection_initialize_control(&source, "source", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "second", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&third, "third", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucPointer original = euc_collection_new(&source, &signed_word, HERE);
    euc_collection_retain(original, HERE);
    euc_record_scalar_write(original->value, (EucRecordOrdinal){1, true}, HERE);
    uint64_t address = euc_pointer_to_address(original);
    EucPointer a = euc_pointer_view_from_address(&second, &unsigned_word, address, HERE);
    EucPointer b = euc_pointer_view_from_address(&third, &unsigned_word, address, HERE);
    euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
    assert(a->value.type->unsigned_integer && a->type_owner != original->type_owner);
    assert(a->type_owner == b->type_owner && euc_record_unsigned_value(b->value, HERE) == UINT64_MAX);
    euc_collection_release(a, HERE);
    assert(!second.recent_type);
    EucPointer replacement = euc_collection_new(&second, &unsigned_word, HERE);
    euc_collection_retain(replacement, HERE);
    euc_record_scalar_write(replacement->value, (EucRecordOrdinal){21, false}, HERE);
    assert(euc_record_unsigned_value(b->value, HERE) == UINT64_MAX);
    euc_collection_release(original, HERE);
    euc_record_scalar_write(b->value, (EucRecordOrdinal){42, false}, HERE);
    assert(euc_record_unsigned_value(b->value, HERE) == 42);
    euc_collection_release(b, HERE);
    assert(euc_record_unsigned_value(replacement->value, HERE) == 21);
    euc_collection_release(replacement, HERE);
}

static void registered_external_views(void)
{
    static int64_t words[] = {21, 42, 63, 84};
    static EucExternalRegion region;
    uint64_t address = (uint64_t)(uintptr_t)words;
    euc_pointer_register_external(&region, address, sizeof words, HERE);
    euc_pointer_register_external(&region, address, sizeof words, HERE);
    assert(euc_pointer_external_region(address + 8) == &region);
    assert(!euc_pointer_external_region(address + sizeof words));
    static const EucRecordDefinition definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition array_definition = {.kind = EUC_RECORD_ARRAY, .symbols = "words"};
    EucRecordType word = euc_record_scalar_type(&definition, false);
    EucRecordType unsigned_word = euc_record_scalar_type(&definition, true);
    EucRecordType array = euc_record_array_type(&array_definition, &word, &word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucCollection first, second, arrays;
    euc_collection_initialize_control(&first, "first", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "second", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&arrays, "arrays", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucPointer p = euc_pointer_view_from_address(&first, &word, address, HERE);
    EucPointer q = euc_pointer_view_from_address(&second, &unsigned_word, address, HERE);
    EucPointer a = euc_pointer_view_from_address(&arrays, &array, address, HERE);
    euc_collection_retain(p, HERE); euc_collection_retain(q, HERE); euc_collection_retain(a, HERE);
    assert(p->storage_external && a->storage_external && q->storage_owner == p);
    assert(a->value.flags[0] && a->value.flags[1]);
    assert(euc_record_unsigned_value(q->value, HERE) == 21);
    euc_record_scalar_write(q->value, (EucRecordOrdinal){99, false}, HERE);
    assert(words[0] == 99);
    euc_collection_release(p, HERE);
    assert(euc_record_unsigned_value(q->value, HERE) == 99);
    euc_collection_release(a, HERE); euc_collection_release(q, HERE);
    assert(words[0] == 99 && words[1] == 42);
    p = euc_pointer_view_from_address(&first, &word, address, HERE);
    euc_collection_retain(p, HERE);
    assert(euc_record_unsigned_value(p->value, HERE) == 99);
    euc_collection_release(p, HERE);
}

static void subobject_storage_views(void)
{
    static const EucRecordDefinition word_definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition array_definition = {.kind = EUC_RECORD_ARRAY, .symbols = "words"};
    EucRecordType word = euc_record_scalar_type(&word_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &word, &word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){3, false}, HERE);
    EucCollection roots, cells, groups;
    euc_collection_initialize_control(&roots, "roots", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&cells, "cells", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&groups, "groups", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    TestZone zone = {0};
    roots.zone = (EucZone){&zone, zone_allocate, zone_deallocate};
    EucPointer original = euc_collection_new(&roots, &array, HERE);
    euc_collection_retain(original, HERE);
    uint64_t address = euc_pointer_to_address(original);
    EucRecordValue encoded = original->value, selected;
    encoded.bit_width = 8;
    assert(!euc_pointer_subobject(encoded, &word, (uintptr_t)address, &selected, HERE));
    static const EucRecordDefinition group_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "group"};
    EucRecordField fields[] = {{.name = "first", .type = &word}, {.name = "middle", .type = &word},
        {.name = "last", .type = &word}};
    EucRecordType group = euc_record_structure_type(&group_definition, fields, 3, HERE);
    EucPointer grouped = euc_pointer_view_from_address(&groups, &group, address, HERE);
    euc_collection_retain(grouped, HERE);
    EucPointer middle = euc_pointer_view_from_address(&cells, &word, address + sizeof(uint64_t), HERE);
    euc_collection_retain(middle, HERE);
    assert(middle->storage_owner == original && middle->value.flags == original->value.flags + 1 && !middle->value.field);
    euc_collection_release(grouped, HERE);
    assert(!original->value.flags[0] && !original->value.flags[1] && !original->value.flags[2]);
    euc_record_scalar_write(middle->value, (EucRecordOrdinal){42, false}, HERE);
    assert(!original->value.flags[0] && original->value.flags[1] && !original->value.flags[2]);
    euc_collection_release(original, HERE);
    assert(zone.releases == 0);
    EucPointer last = euc_pointer_view_from_address(&cells, &word, address + 2 * sizeof(uint64_t), HERE);
    euc_collection_retain(last, HERE);
    euc_record_scalar_write(last->value, (EucRecordOrdinal){21, false}, HERE);
    EucPointer restored = euc_pointer_view_from_address(&roots, &array, address, HERE);
    euc_collection_retain(restored, HERE);
    assert(restored != original && restored->storage_owner == original);
    assert(euc_pointer_to_address(last) == address + 2 * sizeof(uint64_t));
    assert(euc_record_unsigned_value(euc_record_element_view(restored->value, (EucRecordOrdinal){2, false}, HERE), HERE) == 42);
    euc_collection_release(middle, HERE);
    euc_collection_release(restored, HERE);
    assert(zone.releases == 0 && euc_record_unsigned_value(last->value, HERE) == 21);
    euc_collection_release(last, HERE);
    assert(zone.releases == 1 && !roots.recent_type && !cells.recent_type);
}

static void storage_window_properties(void)
{
    static const EucRecordDefinition word_definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition array_definition = {.kind = EUC_RECORD_ARRAY, .symbols = "array"};
    static const EucRecordDefinition record_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "bits"};
    EucRecordType word = euc_record_scalar_type(&word_definition, false);
    /* Every word-aligned flat interval must work for every matrix grouping. */
    for (size_t rows = 1; rows <= 5; rows++)
        for (size_t columns = 1; columns <= 5; columns++) {
            EucRecordType row = euc_record_array_type(&array_definition, &word, &word,
                (EucRecordOrdinal){1, false}, (EucRecordOrdinal){columns, false}, HERE);
            EucRecordType matrix = euc_record_array_type(&array_definition, &word, &row,
                (EucRecordOrdinal){1, false}, (EucRecordOrdinal){rows, false}, HERE);
            for (size_t start = 0; start < rows * columns; start++)
                for (size_t count = 1; count <= rows * columns - start; count++) {
                    EucRecordType target = euc_record_array_type(&array_definition, &word, &word,
                        (EucRecordOrdinal){7, false}, (EucRecordOrdinal){6 + count, false}, HERE);
                    size_t first = SIZE_MAX;
                    if (!start && count == rows * columns)
                        assert(euc_record_storage_compatible(&target, &matrix));
                    else assert(euc_record_storage_window(&target, &matrix, start * sizeof(uint64_t), &first) && first == start);
                    assert(!euc_record_storage_window(&target, &matrix, start * sizeof(uint64_t) + 1, &first));
                }
        }
    /* All 24 declaration orders of four nibbles: byte views are possible
     * exactly when their two flags are adjacent in declaration order. */
    EucRecordType nibble = euc_record_scalar_type(&word_definition, true);
    nibble.upper = (EucRecordOrdinal){15, false};
    for (size_t a = 0; a < 4; a++)
        for (size_t b = 0; b < 4; b++) if (b != a)
            for (size_t c = 0; c < 4; c++) if (c != a && c != b) {
                size_t order[] = {a, b, c, 6 - a - b - c};
                EucRecordField fields[4] = {0};
                for (size_t i = 0; i < 4; i++) fields[i] = (EucRecordField){.name = "cell", .type = &nibble,
                    .offset = order[i] / 2, .bit_offset = (order[i] % 2) * 4, .bit_width = 4};
                EucRecordType source = euc_record_machine_type(&record_definition, fields, 4, 1, HERE);
                for (size_t byte = 0; byte < 2; byte++) {
                    EucRecordField selected[2]; size_t indices[2], count = 0;
                    for (size_t i = 0; i < 4; i++) if (order[i] / 2 == byte) {
                        indices[count] = i; selected[count] = fields[i]; selected[count++].offset = 0;
                    }
                    EucRecordType target = euc_record_machine_type(&record_definition, selected, 2, 1, HERE);
                    size_t first = SIZE_MAX;
                    bool adjacent = indices[1] == indices[0] + 1;
                    assert(euc_record_storage_window(&target, &source, byte, &first) == adjacent);
                    if (adjacent) assert(first == indices[0]);
                }
            }
}

static void variant_storage_views(void)
{
    static const EucRecordDefinition word_definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition tag_definition = {.kind = EUC_RECORD_BOOLEAN, .symbols = "Boolean"};
    static const EucRecordDefinition source_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "Source"};
    static const EucRecordDefinition target_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "Target"};
    static const EucRecordDefinition array_definition = {.kind = EUC_RECORD_ARRAY, .symbols = "empty"};
    static const int source_family, target_family;
    static const unsigned char tags[] = {1, 0};
    EucRecordType word = euc_record_scalar_type(&word_definition, false);
    EucRecordType unsigned_word = euc_record_scalar_type(&word_definition, true);
    EucRecordType boolean = euc_record_scalar_type(&tag_definition, false);
    EucRecordField source_fields[] = {{.name = "left", .type = &word}, {.name = "right", .type = &word}};
    EucRecordField target_fields[] = {{.name = "word", .type = &unsigned_word}, {.name = "other", .type = &unsigned_word}};
    EucRecordType source_arms[2], target_arms[2];
    EucRecordAlternative source_alternatives[2], target_alternatives[2];
    for (size_t i = 0; i < 2; i++) {
        source_arms[i] = euc_record_structure_type(&source_definition, &source_fields[i], 1, HERE);
        target_arms[i] = euc_record_structure_type(&target_definition, &target_fields[i], 1, HERE);
        source_arms[i].variant_family = &source_family; target_arms[i].variant_family = &target_family;
        source_arms[i].variant_tag = target_arms[i].variant_tag = (EucRecordConstant){&boolean, &tags[i]};
        source_alternatives[i] = (EucRecordAlternative){.lower = {tags[i], false}, .upper = {tags[i], false}, .type = &source_arms[i]};
        target_alternatives[i] = (EucRecordAlternative){.lower = {tags[i], false}, .upper = {tags[i], false}, .type = &target_arms[i]};
    }
    EucRecordType source = euc_record_variant_type(&source_definition, &source_family, &boolean,
        source_alternatives, 2, 0, true, (EucRecordOrdinal){1, false}, HERE);
    EucRecordType target = euc_record_variant_type(&target_definition, &target_family, &boolean,
        target_alternatives, 2, 0, true, (EucRecordOrdinal){0, false}, HERE);
    assert(euc_record_storage_compatible(&target, &source) && euc_record_storage_compatible(&source, &target));
    assert(!euc_record_metadata_equal(&target, &source));
    target_alternatives[0].lower = target_alternatives[0].upper = (EucRecordOrdinal){0, false};
    target_alternatives[1].lower = target_alternatives[1].upper = (EucRecordOrdinal){1, false};
    assert(!euc_record_storage_compatible(&target, &source));
    for (size_t i = 0; i < 2; i++) target_alternatives[i].lower = target_alternatives[i].upper = (EucRecordOrdinal){tags[i], false};
    EucCollection first, second;
    euc_collection_initialize_control(&first, "source", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "target", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucPointer original = euc_collection_new(&first, &source, HERE);
    euc_collection_retain(original, HERE);
    EucRecordType concrete; EucRecordConstant tag;
    EucRecordValue active = euc_record_variant_view(original->value, &concrete, &tag, HERE);
    euc_record_scalar_write(euc_record_field_view(active, 0, HERE), (EucRecordOrdinal){42, false}, HERE);
    EucPointer view = euc_pointer_view_from_address(&second, &target, euc_pointer_to_address(original), HERE);
    euc_collection_retain(view, HERE);
    assert(view->value.data == original->value.data && view->value.flags == original->value.flags);
    assert(view->type_owner != original->type_owner && view->value.type->variant_family == &target_family);
    assert(euc_record_variant_tag(view->value, HERE).magnitude == 1);
    EucRecordVariantBinding binding = euc_record_variant_bind(view->value, HERE);
    size_t bindings;
    memcpy(&bindings, (unsigned char *)original->value.data + source.binding_offset, sizeof bindings);
    assert(bindings == 1);
    euc_record_variant_unbind(&binding, HERE);
    uint64_t replacement = 99;
    euc_record_value_copy(view->value, (EucRecordValue){.type = &target_arms[1], .data = &replacement, .initialized = true}, HERE);
    assert(euc_record_variant_tag(original->value, HERE).magnitude == 0);
    euc_collection_release(original, HERE);
    active = euc_record_variant_view(view->value, &concrete, &tag, HERE);
    assert(euc_record_unsigned_value(euc_record_field_view(active, 0, HERE), HERE) == 99);
    euc_collection_release(view, HERE);

    EucRecordType row = euc_record_array_type(&array_definition, &word, &source,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucRecordType matrix = euc_record_array_type(&array_definition, &word, &row,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucRecordType window = euc_record_array_type(&array_definition, &word, &target,
        (EucRecordOrdinal){7, false}, (EucRecordOrdinal){8, false}, HERE);
    size_t first_flag;
    assert(euc_record_storage_window(&window, &matrix, source.size, &first_flag) && first_flag == source.flags);
    EucStorageCell block;
    assert(euc_record_storage_cell(&matrix, first_flag, &block) && block.type->variant_family == &source_family);
    assert(!euc_record_storage_cell(&matrix, first_flag + 1, &block));
    assert(!euc_record_storage_window(&word, &matrix, source.size, &first_flag));
    EucRecordField groups[] = {{.name = "first", .type = &target}, {.name = "second", .type = &target}};
    EucRecordType grouped = euc_record_structure_type(&target_definition, groups, 2, HERE);
    assert(euc_record_storage_compatible(&grouped, &row));
    original = euc_collection_new(&first, &matrix, HERE);
    euc_collection_retain(original, HERE);
    for (size_t i = 0; i < 4; i++) {
        EucRecordValue selected_row = euc_record_element_view(original->value, (EucRecordOrdinal){1 + i / 2, false}, HERE);
        EucRecordValue frame = euc_record_element_view(selected_row, (EucRecordOrdinal){1 + i % 2, false}, HERE);
        active = euc_record_variant_view(frame, &concrete, &tag, HERE);
        euc_record_scalar_write(euc_record_field_view(active, 0, HERE), (EucRecordOrdinal){21 + i, false}, HERE);
    }
    view = euc_pointer_view_from_address(&second, &window, euc_pointer_to_address(original) + source.size, HERE);
    euc_collection_retain(view, HERE);
    assert(view->value.flags == original->value.flags + source.flags);
    euc_collection_release(original, HERE);
    EucRecordValue frame = euc_record_element_view(view->value, (EucRecordOrdinal){7, false}, HERE);
    binding = euc_record_variant_bind(frame, HERE);
    memcpy(&bindings, (unsigned char *)original->value.data + source.size + source.binding_offset, sizeof bindings);
    assert(bindings == 1);
    euc_record_variant_unbind(&binding, HERE);
    euc_record_value_copy(frame, (EucRecordValue){.type = &target_arms[1], .data = &replacement, .initialized = true}, HERE);
    assert(euc_record_variant_tag(frame, HERE).magnitude == 0);
    assert(euc_record_variant_tag(euc_record_element_view(view->value, (EucRecordOrdinal){8, false}, HERE), HERE).magnitude == 1);
    euc_collection_release(view, HERE);

    /* A recursive zero-length payload must reuse the comparison memo rather
     * than recursively starting a fresh comparison for every closed arm. */
    EucRecordType recursive_source = source_arms[0], recursive_target = target_arms[0];
    EucRecordType empty_source = euc_record_array_type(&array_definition, &word, &recursive_source,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){0, false}, HERE);
    EucRecordType empty_target = euc_record_array_type(&array_definition, &word, &recursive_target,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){0, false}, HERE);
    EucRecordField recursive_fields[2][2] = {
        {{.name = "value", .type = &word}, {.name = "empty", .type = &empty_source}},
        {{.name = "word", .type = &unsigned_word}, {.name = "empty", .type = &empty_target}}};
    recursive_source = euc_record_structure_type(&source_definition, recursive_fields[0], 2, HERE);
    recursive_target = euc_record_structure_type(&target_definition, recursive_fields[1], 2, HERE);
    recursive_source.variant_family = &source_family; recursive_target.variant_family = &target_family;
    recursive_source.variant_tag = recursive_target.variant_tag = (EucRecordConstant){&boolean, &tags[0]};
    assert(euc_record_storage_compatible(&recursive_target, &recursive_source));
}

static void readonly_view_validation(void)
{
    static const EucRecordDefinition word_definition = {.kind = EUC_RECORD_INTEGER, .symbols = "word"};
    static const EucRecordDefinition set_definition = {.kind = EUC_RECORD_SET, .symbols = "set"};
    static const EucRecordDefinition record_definition = {.kind = EUC_RECORD_STRUCTURE, .symbols = "record"};
    EucRecordType base = euc_record_scalar_type(&word_definition, false);
    base.lower = (EucRecordOrdinal){0, false}; base.upper = (EucRecordOrdinal){2, false};
    EucRecordType set = {.definition = &set_definition, .element = &base, .length = 3,
        .size = sizeof(uint64_t), .alignment = _Alignof(uint64_t), .flags = 1};
    EucRecordField field = {.name = "items", .type = &set};
    EucRecordType record = euc_record_structure_type(&record_definition, &field, 1, HERE);
    static const uint64_t bits = UINT64_MAX;
    EucRecordValue value = {.type = &record, .data = (void *)&bits, .readonly = true,
        .initialized = true, .representation_view = true};
    euc_record_value_ready(value, HERE);
    assert(bits == UINT64_MAX);
}

static void scoped_pointer_codecs(void)
{
    static const EucRecordDefinition word_definition = {EUC_RECORD_INTEGER, "word", NULL, {"pointer-addresses.euc", 2, 1}};
    static const EucRecordDefinition pointer_definition = {EUC_RECORD_POINTER, "pointer", NULL, {"pointer-addresses.euc", 3, 1}};
    EucRecordType word = euc_record_scalar_type(&word_definition, true);
    EucCollection first, second;
    euc_collection_initialize_control(&first, "first", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    euc_collection_initialize_control(&second, "second", EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucPointer source = euc_collection_new(&second, &word, HERE);
    euc_collection_retain(source, HERE);
    assert(euc_collection_ref_count_checked(&first, source, false, HERE) == 1);
    assert(euc_collection_ref_count_checked(&second, source, true, HERE) == 1);
    assert(euc_pointer_encode_checked(first.identity, source, false, HERE) == euc_pointer_to_address(source));
    assert(euc_pointer_encode_checked(first.identity, NULL, true, HERE) == 0);
    EucRecordType pointer = {.definition = &pointer_definition, .size = sizeof(EucPointer),
        .alignment = _Alignof(EucPointer), .flags = 1, EUC_POINTER_METADATA
        .collection = first.identity, .pointer_collection = &first, .pointer_object = &word};
    bool initialized = false;
    EucRecordValue value = {.type = &pointer, .data = &source, .flags = &initialized};
    uint64_t address = 0;
    EucRecordValue encoded = {.type = &word, .data = &address, .initialized = true};
    euc_record_convert_into_checked(encoded, value, NULL, false, HERE);
    assert(!initialized && source->references == 1 && address == euc_pointer_to_address(source));
    EucPointer decoded = NULL;
    EucRecordValue result = {.type = &pointer, .data = &decoded, .initialized = true};
    euc_record_convert_into_checked(result, encoded, NULL, true, HERE);
    assert(decoded && decoded->collection_identity == first.identity);
    assert(decoded->value.data == source->value.data && source->references == 1);
    euc_collection_retain(decoded, HERE);
    euc_collection_release(source, HERE);
    /* The decoded view owns shared storage after the original view retires. */
    euc_record_scalar_write(decoded->value, (EucRecordOrdinal){42, false}, HERE);
    assert(euc_record_unsigned_value(decoded->value, HERE) == 42);
    euc_collection_release(decoded, HERE);
}

int main(void)
{
    static const EucRecordDefinition definition = {EUC_RECORD_INTEGER, "word", NULL, {"pointer-addresses.euc", 1, 1}};
    EucRecordType type = euc_record_scalar_type(&definition, false);
    type.alignment = 64;
    EucCollection first, second;
    euc_collection_initialize(&first, "first", HERE);
    euc_collection_initialize(&second, "second", HERE);
    assert(!euc_pointer_address_find(first.identity, 0));
    assert(euc_pointer_to_address(NULL) == 0);
    assert(!euc_pointer_from_address(first.identity, 0, HERE));

    enum { COUNT = 1024 };
    EucPointer objects[COUNT];
    uintptr_t addresses[COUNT];
    for (size_t i = 0; i < COUNT; i++) {
        objects[i] = euc_collection_new(&first, &type, HERE);
        addresses[i] = (uintptr_t)objects[i]->value.data;
        assert(addresses[i] % 64 == 0 && addresses[i] != (uintptr_t)objects[i]);
        euc_record_scalar_write(objects[i]->value, (EucRecordOrdinal){i, false}, HERE);
    }
    assert(euc_pointer_addresses()->count == COUNT);
    aggregate_conversions(&first, objects[0], objects[1]);
    for (size_t i = 0; i < COUNT; i++) {
        EucPointer object = euc_pointer_address_find(first.identity, addresses[i]);
        assert(object == objects[i]);
        assert(euc_pointer_to_address(object) == addresses[i]);
        assert(euc_pointer_from_address(first.identity, addresses[i], HERE) == object);
        assert(euc_record_unsigned_value(object->value, HERE) == i);
        assert(!euc_pointer_address_find(second.identity, addresses[i]));
        assert(!euc_pointer_address_find(first.identity, addresses[i] + 1));
    }

    struct EucObject alias = {.collection = &second, .collection_identity = second.identity,
        .value = objects[0]->value};
    euc_pointer_address_add(&alias, HERE);
    assert(euc_pointer_address_find(first.identity, addresses[0]) == objects[0]);
    assert(euc_pointer_address_find(second.identity, addresses[0]) == &alias);
    euc_pointer_address_remove(&alias);
    assert(!euc_pointer_address_find(second.identity, addresses[0]));

    for (size_t step = 0; step < 2; step++)
        for (size_t i = step; i < COUNT; i += 2) {
            euc_collection_free(&first, objects[i], HERE);
            assert(!euc_pointer_address_find(first.identity, addresses[i]));
        }
    scoped_pointer_codecs();
    shared_storage_views();
    typed_storage_views();
    registered_external_views();
    subobject_storage_views();
    storage_window_properties();
    variant_storage_views();
    readonly_view_validation();
    retained_native_type();
    assert(!euc_pointer_addresses()->count);
    free(euc_pointer_addresses()->buckets);
    *euc_pointer_addresses() = (EucAddressRegistry){0};
    puts("pointer address index: allocation, growth, identities and removal passed");
    return 0;
}
