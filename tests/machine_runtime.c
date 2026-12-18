#include "record_runtime.h"
#include <assert.h>
#include <string.h>

#define HERE "machine-runtime.euc", 17, 9
static const EucRecordDefinition integer = {EUC_RECORD_INTEGER, "Integer", NULL, {"machine-runtime.euc", 1, 1}};
static const EucRecordDefinition array_definition = {EUC_RECORD_ARRAY, "array", NULL, {"machine-runtime.euc", 2, 1}};
static const EucRecordDefinition structure = {EUC_RECORD_STRUCTURE, "machine record", NULL, {"machine-runtime.euc", 2, 1}};

static void scoped_machine_layout(const char *failure)
{
    EucRecordType small = euc_record_scalar_type(&integer, true);
    small.upper = (EucRecordOrdinal){7, false};
    EucRecordField fields[] = {{.name = "first", .type = &small, .location = {"machine-runtime.euc", 3, 5}},
        {.name = "last", .type = &small, .location = {"machine-runtime.euc", 4, 5}}};
    euc_record_machine_field_checked(&fields[0], 0, (EucRecordOrdinal){0, false},
        (EucRecordOrdinal){1, false}, true, false, HERE);
    EucRecordType narrow = euc_record_machine_type_checked(&structure, fields, 1, 1, false, HERE);
    assert(fields[0].bit_width == 2 && narrow.size == 1 && narrow.flags == 1);
    euc_record_machine_field_checked(&fields[0], 0, (EucRecordOrdinal){0, false},
        (EucRecordOrdinal){2, false}, true, true, HERE);
    euc_record_machine_field_checked(&fields[1], 0, (EucRecordOrdinal){2, false},
        (EucRecordOrdinal){4, false}, true, true, HERE);
    EucRecordType overlapping = euc_record_machine_type_checked(&structure, fields, 2, 1, false, HERE);
    assert(overlapping.size == 1 && overlapping.flags == 2);
    if (failure && !strcmp(failure, "checked-overlap"))
        (void)euc_record_machine_type_checked(&structure, fields, 2, 1, true, HERE);
    EucRecordType aligned = euc_record_machine_type_checked(&structure, fields, 1, 2, true, HERE);
    EucRecordField child = {.name = "child", .type = &aligned, .location = {"machine-runtime.euc", 5, 5}};
    euc_record_machine_field_checked(&child, 1, (EucRecordOrdinal){0, false},
        (EucRecordOrdinal){7, false}, true, false, HERE);
    EucRecordType unaligned = euc_record_machine_type_checked(&structure, &child, 1, 1, false, HERE);
    assert(child.offset == 1 && unaligned.size == 2 && unaligned.alignment == 2);
    if (failure && !strcmp(failure, "checked-alignment"))
        euc_record_machine_field_checked(&child, 1, (EucRecordOrdinal){0, false},
            (EucRecordOrdinal){7, false}, true, true, HERE);
    if (failure && !strcmp(failure, "unchecked-set-width")) {
        const EucRecordDefinition definition = {EUC_RECORD_SET, "set", NULL, {"machine-runtime.euc", 5, 1}};
        EucRecordType set = {.definition = &definition, .length = 16, .size = sizeof(uint64_t)};
        EucRecordField bits = {.name = "setBits", .type = &set, .location = {"machine-runtime.euc", 5, 5}};
        euc_record_machine_field_checked(&bits, 0, (EucRecordOrdinal){0, false},
            (EucRecordOrdinal){7, false}, true, false, HERE);
    }
    if (failure && !strcmp(failure, "unchecked-record-alignment"))
        (void)euc_record_machine_type_checked(&structure, fields, 1, 3, false, HERE);
    if (failure && !strcmp(failure, "unchecked-position"))
        euc_record_machine_field_checked(&fields[0], 0, (EucRecordOrdinal){1, true},
            (EucRecordOrdinal){7, false}, true, false, HERE);
    if (failure && !strcmp(failure, "unchecked-overflow"))
        euc_record_machine_field_checked(&fields[0], (size_t)PTRDIFF_MAX, (EucRecordOrdinal){0, false},
            (EucRecordOrdinal){7, false}, true, false, HERE);
}

static void scoped_packed_reads(const char *failure)
{
    EucRecordType small = euc_record_scalar_type(&integer, true);
    small.upper = (EucRecordOrdinal){7, false};
    EucRecordField fields[] = {{.name = "first", .type = &small, .location = {"machine-runtime.euc", 3, 5}},
        {.name = "last", .type = &small, .location = {"machine-runtime.euc", 4, 5}}};
    euc_record_machine_field(&fields[0], 0, (EucRecordOrdinal){0, false}, (EucRecordOrdinal){3, false}, true, HERE);
    euc_record_machine_field(&fields[1], 0, (EucRecordOrdinal){4, false}, (EucRecordOrdinal){7, false}, true, HERE);
    EucRecordType packed = euc_record_machine_type(&structure, fields, 2, 1, HERE);
    unsigned char bytes = 0x91, other_bytes = 0x72;
    EucRecordValue source = {.type = &packed, .data = &bytes, .initialized = true};
    EucRecordValue other = {.type = &packed, .data = &other_bytes, .initialized = true};
    EucMemoryScope owner = {0};
    EucRecordValue copy = euc_record_value_clone_checked(&owner, source, false, HERE);
    assert(*(const unsigned char *)copy.data == bytes && bytes == 0x91);
    assert(euc_record_scalar_read_checked(euc_record_field_view(source, 1, HERE), false, HERE).magnitude == 9);
    assert(!euc_record_value_equal_checked(source, other, false, HERE));
    if (failure && !strcmp(failure, "packed-copy")) euc_record_value_copy_checked(copy, source, true, HERE);
    if (failure && !strcmp(failure, "packed-equal")) (void)euc_record_value_equal_checked(source, other, true, HERE);
    EucRecordField child = {.name = "item", .type = &packed};
    EucRecordType wrapper = euc_record_structure_type(&structure, &child, 1, HERE);
    EucRecordType index = euc_record_scalar_type(&integer, false);
    EucRecordType nested = euc_record_array_type(&array_definition, &index, &wrapper,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){1, false}, HERE);
    assert(packed.contains_packed && wrapper.contains_packed && nested.contains_packed);
    EucRecordField wire_field = {.name = "item", .type = &packed};
    EucRecordType wire = euc_record_module_payload_type(&structure, &wire_field, 1, HERE);
    assert(wire.contains_packed);
    EucRecordValue array = {.type = &nested, .data = &bytes, .initialized = true};
    if (failure && !strcmp(failure, "packed-nested")) euc_record_value_ready_checked(array, true, HERE);
    assert(!euc_record_type_capture(&owner, &nested, HERE)->contains_native);
    assert(euc_record_type_capture(&owner, &nested, HERE)->contains_packed);
    euc_memory_release(&owner);
}

int main(int argc, char **argv)
{
    scoped_machine_layout(argc > 1 ? argv[1] : NULL);
    scoped_packed_reads(argc > 1 ? argv[1] : NULL);
    EucRecordType small = euc_record_scalar_type(&integer, true);
    small.upper = (EucRecordOrdinal){7, false};
    EucRecordType signed_small = euc_record_scalar_type(&integer, false);
    signed_small.lower = (EucRecordOrdinal){16, true};
    signed_small.upper = (EucRecordOrdinal){15, false};
    EucRecordField fields[] = {
        {.name = "low", .type = &small, .location = {"machine-runtime.euc", 3, 5}},
        {.name = "high", .type = &signed_small, .location = {"machine-runtime.euc", 4, 5}}
    };
    euc_record_machine_field(&fields[0], 0, (EucRecordOrdinal){0, false}, (EucRecordOrdinal){2, false}, true, HERE);
    euc_record_machine_field(&fields[1], 0, (EucRecordOrdinal){3, false}, (EucRecordOrdinal){7, false}, true, HERE);
    if (argc > 1 && !strcmp(argv[1], "overlap")) fields[1].bit_offset = 2;
    EucRecordType type = euc_record_machine_type(&structure, fields, 2, 64, HERE);
    assert(type.size == 1 && type.alignment == 64 && type.flags == 2);
    EucMemoryScope memory = {0};
    EucRecordValue value = euc_record_value_allocate(&memory, &type, HERE);
    assert((uintptr_t)value.data % 64 == 0);
    EucRecordValue low = euc_record_field_view(value, 0, HERE);
    EucRecordValue high = euc_record_field_view(value, 1, HERE);
    if (argc > 1 && !strcmp(argv[1], "uninitialized")) (void)euc_record_scalar_read(high, HERE);
    if (argc > 1 && !strcmp(argv[1], "range")) euc_record_scalar_write(low, (EucRecordOrdinal){8, false}, HERE);
    euc_record_scalar_write(low, (EucRecordOrdinal){5, false}, HERE);
    euc_record_scalar_write(high, (EucRecordOrdinal){7, true}, HERE);
    assert(*(unsigned char *)value.data == 0xcd);
    assert(euc_record_signed_value(high, HERE) == -7);
    euc_record_scalar_write(high, (EucRecordOrdinal){16, true}, HERE);
    assert(*(unsigned char *)value.data == 0x85 && euc_record_unsigned_value(low, HERE) == 5);
    if (argc > 1 && !strcmp(argv[1], "narrow"))
        euc_record_machine_field(&fields[0], 0, (EucRecordOrdinal){0, false}, (EucRecordOrdinal){1, false}, true, HERE);
    /* Unaligned words crossing a StorageUnit, and extension beyond 64 bits. */
    unsigned char data[24] = {0};
    EucRecordType word = euc_record_scalar_type(&integer, false);
    EucRecordValue wide = {.type = &word, .data = data, .bit_offset = 3, .bit_width = 128, .initialized = true};
    euc_record_scalar_write(wide, (EucRecordOrdinal){UINT64_C(9223372036854775808), true}, HERE);
    assert(euc_record_signed_value(wide, HERE) == INT64_MIN && (data[0] & 7) == 0);
    data[10] = 0;
    assert(euc_record_scalar_read_checked(wide, false, HERE).magnitude == UINT64_C(9223372036854775808));
    if (argc > 1 && !strcmp(argv[1], "extension-copy")) (void)euc_record_value_clone_checked(&memory, wide, true, HERE);
    data[10] = 0xff;
    if (argc > 1 && !strcmp(argv[1], "extension")) { data[10] = 0; (void)euc_record_scalar_read(wide, HERE); }
    euc_record_scalar_write(wide, (EucRecordOrdinal){42, false}, HERE);
    assert(euc_record_signed_value(wide, HERE) == 42 && data[10] == 0);
    euc_memory_release(&memory);
    return 0;
}
