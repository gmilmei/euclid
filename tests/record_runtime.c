#define EUC_POINTER_CONVERTERS 1
#include "record_runtime.h"
#include <assert.h>

#define HERE "record-runtime.euc", 17, 9
#define LOCATION {"record-runtime.euc", 3, 5}

static const EucRecordDefinition integer_definition = {EUC_RECORD_INTEGER, "integer", NULL, LOCATION};
static const EucRecordDefinition bool_definition = {EUC_RECORD_BOOLEAN, "Boolean", NULL, LOCATION};
static const EucRecordDefinition char_definition = {EUC_RECORD_CHAR, "Char", NULL, LOCATION};
static const EucRecordDefinition array_definition = {EUC_RECORD_ARRAY, "array(range)of(T)", NULL, LOCATION};
static const EucRecordDefinition record_definition = {EUC_RECORD_STRUCTURE, "record(const tag;var marker;var values)", NULL, LOCATION};

static EucRecordOrdinal ordinal(int64_t n)
{
    return (EucRecordOrdinal){n < 0 ? UINT64_C(0) - (uint64_t)n : (uint64_t)n, n < 0};
}

static int64_t number(EucRecordValue value)
{
    EucRecordOrdinal n = euc_record_scalar_read(value, HERE);
    assert(n.magnitude <= (n.negative ? UINT64_C(9223372036854775808) : (uint64_t)INT64_MAX));
    return n.negative ? n.magnitude == UINT64_C(9223372036854775808) ? INT64_MIN : -(int64_t)n.magnitude : (int64_t)n.magnitude;
}

static EucRecordValue field(EucRecordValue value, size_t index)
{
    return euc_record_field_view(value, index, HERE);
}

static EucRecordValue element(EucRecordValue value, int64_t index)
{
    return euc_record_element_view(value, ordinal(index), HERE);
}

static void initialize(EucRecordValue value, const char *file, size_t line, size_t column)
{
    EucRecordConstant seed = value.type->environment[0];
    int64_t start = number((EucRecordValue){.type = seed.type, .data = (void *)seed.data, .initialized = true});
    euc_record_scalar_write(field(value, 1), ordinal(1), file, line, column);
    EucRecordValue values = field(value, 2);
    for (size_t i = 0; i < values.type->length; i++)
        euc_record_scalar_write(element(values, (int64_t)i + 1), ordinal(start + (int64_t)i), file, line, column);
}

static EucRecordType structure(EucRecordField fields[3], EucRecordType *integer,
                                EucRecordType *boolean, EucRecordType *array, int64_t *tag)
{
    fields[0] = (EucRecordField){.name = "tag", .type = integer, .is_constant = true, .constant = tag, .location = LOCATION};
    fields[1] = (EucRecordField){.name = "marker", .type = boolean, .location = LOCATION};
    fields[2] = (EucRecordField){.name = "values", .type = array, .location = LOCATION};
    return euc_record_structure_type(&record_definition, fields, 3, HERE);
}

static EucRecordValue escaped_value(EucMemoryScope *recipient)
{
    EucMemoryScope producer = {0};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
    int64_t tag = 99, seed = 21, parameter = 3;
    EucRecordField fields[3];
    EucRecordType type = structure(fields, &integer, &boolean, &array, &tag);
    EucRecordConstant environment = {&integer, &seed}, actual = {&integer, &parameter};
    type.environment = &environment; type.environment_count = 1;
    type.parameters = &actual; type.parameter_count = 1; type.initialize = initialize;
    EucRecordValue value = euc_record_value_allocate(&producer, &type, HERE);
    euc_record_value_initialize(value, HERE);
    euc_record_scalar_write(element(field(value, 2), 2), ordinal(42), HERE);
    EucRecordValue copy = euc_record_value_clone(recipient, value, HERE);
    tag = seed = parameter = -1;
    euc_record_scalar_write(element(field(value, 2), 2), ordinal(-7), HERE);
    euc_memory_release(&producer);
    return copy;
}

/* A concrete variant tag adds a descriptor while the type memo is full.
 * Both entry points must reserve the parent before descending into it. */
static void test_variant_type_memo_growth(void)
{
    EucRecordType members[15];
    EucRecordField fields[15];
    for (size_t i = 0; i < 14; i++)
        members[i] = euc_record_scalar_type(&bool_definition, false);
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    int64_t tag = 42;
    members[14] = euc_record_structure_type(&record_definition, NULL, 0, HERE);
    members[14].variant_tag = (EucRecordConstant){&integer, &tag};
    for (size_t i = 0; i < 15; i++)
        fields[i] = (EucRecordField){.name = "member", .type = &members[i], .location = LOCATION};
    EucRecordType root = euc_record_structure_type(&record_definition, fields, 15, HERE);
    for (int capture = 0; capture < 2; capture++) {
        EucMemoryScope owner = {0};
        const EucRecordType *copy = capture ? euc_record_type_capture(&owner, &root, HERE) :
            euc_record_type_freeze(&owner, &root, HERE);
        assert(copy != &root && copy->field_count == 15 && copy->owner == &owner);
        for (size_t i = 0; i < 15; i++)
            assert(copy->fields[i].type != &members[i] && copy->fields[i].type->owner == &owner);
        EucRecordConstant saved = copy->fields[14].type->variant_tag;
        assert(saved.type != &integer && saved.data != &tag);
        assert(number((EucRecordValue){.type = saved.type, .data = (void *)saved.data,
            .initialized = true}) == 42);
        euc_memory_release(&owner);
    }
}

static void test_values_and_ownership(void)
{
    EucMemoryScope owner = {0};
    EucRecordValue first = escaped_value(&owner);
    assert(first.type->owner == &owner);
    const EucRecordType *captured = euc_record_type_capture(&owner, first.type, HERE);
    assert(captured != first.type && captured->owner == &owner);
    assert(euc_record_type_equal(captured, first.type));
    EucMemoryScope recipient = {0};
    const EucRecordType *escaped = euc_record_type_capture(&recipient, captured, HERE);
    assert(euc_record_type_freeze(&owner, first.type, HERE) == first.type);
    assert(first.type->fields[2].type->element == first.type->fields[0].type);
    assert(first.type->parameters[0].type == first.type->fields[0].type);
    assert(number(field(first, 0)) == 99);
    assert(number(element(field(first, 2), 2)) == 42);
    assert(number((EucRecordValue){.type = first.type->parameters[0].type,
        .data = (void *)first.type->parameters[0].data, .initialized = true}) == 3);
    EucRecordValue second = euc_record_value_allocate(&owner, first.type, HERE);
    euc_record_value_initialize(second, HERE);
    assert(number(element(field(second, 2), 2)) == 22);
    assert(!euc_record_value_equal(first, second, HERE));
    euc_record_value_copy(second, first, HERE);
    assert(euc_record_value_equal(first, second, HERE));
    euc_record_scalar_write(element(field(second, 2), 2), ordinal(7), HERE);
    assert(!euc_record_value_equal(first, second, HERE));
    euc_record_value_copy(second, first, HERE);
    assert(euc_record_value_equal(first, second, HERE));
    EucRecordValue readonly = first; readonly.readonly = true;
    assert(!readonly.initialized && readonly.flags);
    assert(field(readonly, 2).readonly && field(readonly, 2).flags);
    assert(field(first, 0).readonly && field(first, 0).initialized && !field(first, 0).flags);
    for (size_t i = 0; i < first.type->flags; i++) assert(first.flags[i] && second.flags[i]);
    for (size_t i = 1; i < first.type->fields[2].offset; i++) {
        ((unsigned char *)first.data)[i] = 0x55;
        ((unsigned char *)second.data)[i] = 0xaa;
    }
    assert(euc_record_value_equal(first, second, HERE));
    euc_memory_release(&owner);
    EucRecordValue restored = euc_record_value_allocate(&recipient, escaped, HERE);
    euc_record_value_initialize(restored, HERE);
    assert(number(field(restored, 0)) == 99);
    assert(number(element(field(restored, 2), 2)) == 22);
    euc_memory_release(&recipient);
}

static void test_layouts_and_types(void)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    EucRecordType a = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
    EucRecordType b = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(5), HERE);
    EucRecordField af[3], bf[3]; int64_t tag = 7;
    EucRecordType x = structure(af, &integer, &boolean, &a, &tag);
    EucRecordType y = structure(bf, &integer, &boolean, &b, &tag);
    assert(x.flags == 4 && y.flags == 6);
    assert(af[1].offset == 0 && af[2].offset % _Alignof(int64_t) == 0);
    assert(y.size - x.size == 2 * sizeof(int64_t));
    assert(!euc_record_type_equal(&x, &y));
    EucRecordField cf[3]; EucRecordType z = structure(cf, &integer, &boolean, &a, &tag);
    assert(euc_record_type_equal(&x, &z));
    const EucRecordDefinition another_definition = {EUC_RECORD_STRUCTURE, "record(const tag;var marker;var values)", NULL, LOCATION};
    z.definition = &another_definition;
    assert(euc_record_type_equal(&x, &z));
    int64_t other = 8; cf[0].constant = &other;
    assert(!euc_record_type_equal(&x, &z));
    cf[0].constant = &tag;
    EucRecordConstant xp = {&integer, &tag}, zp = {&integer, &other};
    x.parameters = &xp; x.parameter_count = 1; z.parameters = &zp; z.parameter_count = 1;
    assert(!euc_record_type_equal(&x, &z));
    static const int nominal_a = 0, nominal_b = 0;
    EucRecordDefinition da = another_definition, db = another_definition;
    da.identity = &nominal_a; db.identity = &nominal_b;
    x.definition = &da; z.definition = &db;
    assert(!euc_record_type_equal(&x, &z));
}

static void test_physical_layouts(void)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
    EucRecordField af[3], bf[3]; int64_t first = 7, second = 8;
    EucRecordType a = structure(af, &integer, &boolean, &array, &first);
    EucRecordType b = structure(bf, &integer, &boolean, &array, &second);
    assert(!euc_record_type_equal(&a, &b));
    assert(euc_record_layout_equal(&a, &b));
    bf[2].offset++;
    assert(!euc_record_layout_equal(&a, &b));
    bf[2].offset--;
    bf[2].flag_offset++;
    assert(!euc_record_layout_equal(&a, &b));
    bf[2].flag_offset--;
    EucRecordType nested = array;
    bf[2].type = &nested;
    nested.stride++;
    assert(!euc_record_layout_equal(&a, &b));
    nested.stride--;
    assert(euc_record_layout_equal(&a, &b));
}

static size_t measure_calls;

static NativeStorage measure_native(const EucRecordType *type,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    measure_calls++;
    return *(const NativeStorage *)type->native_context;
}

static void test_logical_storage_measures(void)
{
    static const EucRecordDefinition native_definition = {EUC_RECORD_NATIVE, "private frame", NULL, LOCATION};
    static const EucRecordMeasureOperations measure = {measure_native};
    static const EucRecordNativeOperations native = {.measure = &measure};
    NativeStorage context = {12, 4};
    EucRecordType child = {.definition = &native_definition, .native = &native,
        .native_context = &context, .size = 128, .alignment = 16, .contains_native = true};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    EucRecordType children = euc_record_array_type(&array_definition, &integer, &child, ordinal(1), ordinal(2), HERE);
    NativeStorage size = euc_record_storage_measure(&children, false, 0, HERE);
    assert(size.size == 24 && size.alignment == 4 && measure_calls == 1);
    EucRecordField fields[] = {{.name = "flag", .type = &boolean}, {.name = "children", .type = &children}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 2, HERE);
    size = euc_record_storage_measure(&record, false, 0, HERE);
    assert(size.size == 28 && size.alignment == 4);
    children.length = 0;
    size = euc_record_storage_measure(&children, false, 0, HERE);
    assert(size.size == 0 && size.alignment == 4);
    size = euc_record_storage_measure(&record, false, 0, HERE);
    assert(size.size == 16 && size.alignment == 4);
    context = (NativeStorage){0, 1};
    fields[0].is_constant = true;
    size = euc_record_storage_measure(&record, false, 0, HERE);
    assert(size.size == 1 && size.alignment == 1);
    fields[1].is_constant = true;
    size_t calls = measure_calls;
    size = euc_record_storage_measure(&record, false, 0, HERE);
    assert(size.size == 1 && size.alignment == 1 && calls == measure_calls);
}

static void test_arrays_and_scalars(void)
{
    EucMemoryScope owner = {0};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType a = euc_record_array_type(&array_definition, &integer, &integer, ordinal(-2), ordinal(2), HERE);
    EucRecordValue v = euc_record_value_allocate(&owner, &a, HERE);
    for (int64_t i = -2; i <= 2; i++) euc_record_scalar_write(element(v, i), ordinal(i * 21), HERE);
    assert(number(element(v, -2)) == -42 && number(element(v, 0)) == 0 && number(element(v, 2)) == 42);
    euc_record_value_ready(v, HERE);
    EucRecordType empty = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(0), HERE);
    assert(!empty.size && !empty.flags && !empty.length);
    euc_record_value_ready(euc_record_value_allocate(&owner, &empty, HERE), HERE);
    EucRecordType character = euc_record_scalar_type(&char_definition, false);
    EucRecordType gap = euc_record_array_type(&array_definition, &character, &integer,
        (EucRecordOrdinal){0xd7ff, false}, (EucRecordOrdinal){0xe000, false}, HERE);
    assert(gap.length == 2);
    EucRecordValue chars = euc_record_value_allocate(&owner, &gap, HERE);
    euc_record_scalar_write(euc_record_element_view(chars, (EucRecordOrdinal){0xe000, false}, HERE), ordinal(42), HERE);
    assert(number(euc_record_element_view(chars, (EucRecordOrdinal){0xe000, false}, HERE)) == 42);
    EucRecordValue scalar = euc_record_value_allocate(&owner, &integer, HERE);
    euc_record_scalar_write(scalar, ordinal(INT64_MIN), HERE);
    assert(number(scalar) == INT64_MIN);
    assert(euc_record_signed_value(scalar, HERE) == INT64_MIN);
    EucRecordType word = euc_record_scalar_type(&integer_definition, true);
    EucRecordValue unsigned_value = euc_record_value_allocate(&owner, &word, HERE);
    euc_record_scalar_write(unsigned_value, (EucRecordOrdinal){UINT64_MAX, false}, HERE);
    assert(euc_record_unsigned_value(unsigned_value, HERE) == UINT64_MAX);
    EucRecordType limited_signed = integer, limited_unsigned = word;
    limited_signed.lower = limited_unsigned.lower = ordinal(0);
    limited_signed.upper = limited_unsigned.upper = ordinal(100);
    assert(euc_record_type_equal(&limited_signed, &limited_unsigned));
    EucRecordValue s = euc_record_value_allocate(&owner, &limited_signed, HERE);
    EucRecordValue d = euc_record_value_allocate(&owner, &limited_unsigned, HERE);
    euc_record_scalar_write(s, ordinal(42), HERE); euc_record_value_copy(d, s, HERE);
    assert(euc_record_value_equal(d, s, HERE));
    euc_memory_release(&owner);
}

static void test_overlapping_copy(void)
{
    EucMemoryScope owner = {0};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType type = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(4), HERE);
    int64_t data[6] = {1, 2, 3, 4, 5, 6}; bool flags[6] = {true, true, true, true, true, true};
    EucRecordValue source = {.type = &type, .data = data, .flags = flags};
    EucRecordValue destination = {.type = &type, .data = data + 1, .flags = flags + 1};
    euc_record_value_copy(destination, source, HERE);
    assert(data[0] == 1 && data[1] == 1 && data[2] == 2 && data[3] == 3 && data[4] == 4 && data[5] == 6);
    euc_record_value_copy(source, destination, HERE);
    assert(data[0] == 1 && data[1] == 2 && data[2] == 3 && data[3] == 4);
    bool fresh_flags[4] = {false};
    destination = source; destination.flags = fresh_flags;
    euc_record_value_copy(destination, source, HERE);
    for (size_t i = 0; i < 4; i++) assert(fresh_flags[i]);

    static const EucRecordDefinition pair_definition = {
        EUC_RECORD_STRUCTURE, "record(var first;var second)", NULL, LOCATION
    };
    EucRecordField forward[2] = {
        {.name = "first", .type = &integer, .location = LOCATION},
        {.name = "second", .type = &integer, .location = LOCATION}
    };
    EucRecordType normal = euc_record_structure_type(&pair_definition, forward, 2, HERE);
    EucRecordField reverse[2] = {forward[0], forward[1]};
    reverse[0].offset = forward[1].offset;
    reverse[1].offset = forward[0].offset;
    EucRecordType reversed = normal; reversed.fields = reverse;
    assert(euc_record_type_equal(&normal, &reversed));
    int64_t pair[2] = {11, 22};
    source = (EucRecordValue){.type = &reversed, .data = pair, .initialized = true};
    destination = (EucRecordValue){.type = &normal, .data = pair, .flags = flags};
    euc_record_value_copy(destination, source, HERE);
    assert(number(field(destination, 0)) == 22 && number(field(destination, 1)) == 11);
    euc_memory_release(&owner);
}

static const EucRecordDefinition constants_definition = {
    EUC_RECORD_STRUCTURE, "record(const template:A;var data:A)", NULL, LOCATION
};

static void initialize_constant_array(EucRecordValue value, const char *file, size_t line, size_t column)
{
    EucRecordConstant source = value.type->environment[0];
    euc_record_value_copy(field(value, 1), (EucRecordValue){.type = source.type,
        .data = (void *)source.data, .initialized = true, .readonly = true}, file, line, column);
}

static EucRecordValue escaped_constants(EucMemoryScope *recipient)
{
    EucMemoryScope producer = {0};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
    int64_t values[3] = {21, 42, 84};
    EucRecordField fields[2] = {
        {.name = "template", .type = &array, .constant = values, .is_constant = true, .location = LOCATION},
        {.name = "data", .type = &array, .location = LOCATION}
    };
    EucRecordType type = euc_record_structure_type(&constants_definition, fields, 2, HERE);
    EucRecordConstant snapshot = {&array, values};
    type.parameters = type.environment = &snapshot; type.parameter_count = type.environment_count = 1;
    type.initialize = initialize_constant_array;
    EucRecordValue source = euc_record_value_allocate(&producer, &type, HERE);
    euc_record_value_initialize(source, HERE);
    euc_record_scalar_write(element(field(source, 1), 2), ordinal(7), HERE);
    EucRecordValue result = euc_record_value_clone(recipient, source, HERE);
    values[0] = values[1] = values[2] = -1;
    euc_memory_release(&producer);
    return result;
}

static void test_structured_constants(void)
{
    EucMemoryScope owner = {0};
    EucRecordValue value = escaped_constants(&owner);
    assert(number(element(field(value, 0), 2)) == 42);
    assert(number(element(field(value, 1), 3)) == 84);
    assert(number(element(field(value, 1), 2)) == 7);
    assert(value.type->fields[0].constant == value.type->parameters[0].data);
    assert(value.type->fields[0].constant == value.type->environment[0].data);
    EucRecordValue second = euc_record_value_allocate(&owner, value.type, HERE);
    euc_record_value_initialize(second, HERE);
    euc_record_scalar_write(element(field(value, 1), 2), ordinal(7), HERE);
    assert(number(element(field(value, 0), 2)) == 42);
    assert(number(element(field(second, 1), 2)) == 42);
    assert(!euc_record_value_equal(value, second, HERE));
    euc_memory_release(&owner);
}

static void test_arrays_of_records(void)
{
    EucMemoryScope owner = {0};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
    int64_t tag = 7, seed = 21; EucRecordField fields[3];
    EucRecordType record = structure(fields, &integer, &boolean, &array, &tag);
    EucRecordConstant environment = {&integer, &seed};
    record.environment = &environment; record.environment_count = 1; record.initialize = initialize;
    EucRecordType outer = euc_record_array_type(&array_definition, &integer, &record, ordinal(1), ordinal(2), HERE);
    EucRecordValue values = euc_record_value_allocate(&owner, &outer, HERE);
    assert(owner.blocks && !owner.blocks->next);
    euc_record_value_initialize(values, HERE);
    assert(!owner.blocks->next);
    assert(number(element(field(element(values, 2), 2), 3)) == 23);
    euc_record_scalar_write(element(field(element(values, 1), 2), 3), ordinal(42), HERE);
    assert(number(element(field(element(values, 2), 2), 3)) == 23);
    EucRecordValue copy = euc_record_value_clone(&owner, values, HERE);
    assert(euc_record_value_equal(copy, values, HERE));
    euc_record_scalar_write(element(field(element(copy, 1), 2), 3), ordinal(7), HERE);
    assert(number(element(field(element(values, 1), 2), 3)) == 42);
    EucRecordType character = euc_record_scalar_type(&char_definition, false);
    EucRecordValue letter = euc_record_value_allocate(&owner, &character, HERE);
    euc_record_scalar_write(letter, (EucRecordOrdinal){0x1f600, false}, HERE);
    assert(euc_record_scalar_read(letter, HERE).magnitude == 0x1f600);
    euc_memory_release(&owner);
}

static void test_shared_type_graph(void)
{
    enum { DEPTH = 48 };
    static const EucRecordDefinition branch = {
        EUC_RECORD_STRUCTURE, "record(var left;var right)", NULL, LOCATION
    };
    EucRecordType a[DEPTH], b[DEPTH];
    EucRecordField af[DEPTH][2], bf[DEPTH][2];
    EucRecordType x = euc_record_scalar_type(&integer_definition, false), y = x;
    for (size_t i = 0; i < DEPTH; i++) {
        af[i][0] = (EucRecordField){.name = "left", .type = i ? &a[i - 1] : &x, .location = LOCATION};
        af[i][1] = af[i][0]; af[i][1].name = "right";
        bf[i][0] = (EucRecordField){.name = "left", .type = i ? &b[i - 1] : &y, .location = LOCATION};
        bf[i][1] = bf[i][0]; bf[i][1].name = "right";
        a[i] = euc_record_structure_type(&branch, af[i], 2, HERE);
        b[i] = euc_record_structure_type(&branch, bf[i], 2, HERE);
    }
    assert(euc_record_type_equal(&a[DEPTH - 1], &b[DEPTH - 1]));
    assert(euc_record_layout_equal(&a[DEPTH - 1], &b[DEPTH - 1]));
    bf[DEPTH / 2][1].offset++;
    assert(!euc_record_layout_equal(&a[DEPTH - 1], &b[DEPTH - 1]));
    bf[DEPTH / 2][1].offset--;
    y.upper = ordinal(42);
    assert(!euc_record_type_equal(&a[DEPTH - 1], &b[DEPTH - 1]));
    y = x;
    bf[DEPTH / 2][1].name = "other";
    assert(!euc_record_type_equal(&a[DEPTH - 1], &b[DEPTH - 1]));
}

static void test_sets(void)
{
    static const EucRecordDefinition definition = {EUC_RECORD_SET, "set", NULL, LOCATION};
    const size_t sizes[] = {0, 1, 63, 64, 65, 127, 128, 129};
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucMemoryScope owner = {0};
    for (size_t k = 0; k < sizeof sizes / sizeof *sizes; k++) {
        size_t bits = sizes[k], words = euc_set_word_count(bits);
        EucRecordType type = {.definition = &definition, .element = &integer, .length = bits,
            .size = (words ? words : 1) * sizeof(uint64_t), .alignment = _Alignof(uint64_t), .flags = 1};
        uint64_t native[3] = {0}, result[3] = {0};
        euc_set_fill(native, bits);
        EucRecordValue value = euc_record_value_allocate(&owner, &type, HERE);
        euc_record_set_write(value, native, HERE);
        EucRecordValue clone = euc_record_value_clone(&owner, value, HERE);
        assert(euc_record_value_equal(value, clone, HERE));
        assert(clone.type->element != &integer && euc_record_type_equal(&type, clone.type));
        for (size_t offset = 0; offset < 8; offset++) {
            unsigned char storage[32]; memset(storage, 0xa5, sizeof storage);
            bool initialized = false;
            EucRecordValue field = {.type = &type, .data = storage, .flags = &initialized,
                .bit_offset = offset, .bit_width = bits ? bits : 1};
            euc_record_set_write(field, native, HERE);
            assert(initialized);
            euc_record_set_read(field, result, HERE);
            assert(euc_set_equal(native, result, bits));
            assert(euc_record_value_equal(value, field, HERE));
            for (size_t bit = 0; bit < offset; bit++)
                assert(((storage[0] >> bit) & 1) == ((0xa5u >> bit) & 1));
            size_t limit = offset + (bits ? bits : 1);
            for (size_t bit = limit; bit < sizeof storage * 8; bit++)
                assert(((storage[bit / 8] >> (bit % 8)) & 1) == ((0xa5u >> (bit % 8)) & 1));
            memset(native, 0, sizeof native);
            euc_record_set_write(value, native, HERE);
            euc_record_copy_payload(value, field, HERE);
            assert(euc_record_value_equal(value, clone, HERE));
            euc_set_fill(native, bits);
        }
        if (words && bits % 64) {
            ((uint64_t *)value.data)[words - 1] |= ~euc_set_last_mask(bits);
            assert(euc_record_value_equal(value, clone, HERE));
            euc_record_set_read(value, result, HERE);
            assert(!(result[words - 1] & ~euc_set_last_mask(bits)));
            euc_record_converter_finish(value, false, HERE);
            assert(!(((uint64_t *)value.data)[words - 1] & ~euc_set_last_mask(bits)));
        }
        EucRecordType other = type, base = integer;
        other.element = &base; base.lower = ordinal(1);
        assert(!euc_record_type_equal(&type, &other));
    }
    euc_memory_release(&owner);
}

static void scoped_type_checks(void)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType first = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(2), HERE);
    EucRecordType last = euc_record_array_type(&array_definition, &integer, &integer, ordinal(2), ordinal(3), HERE);
    EucMemoryScope owner = {0};
    EucRecordValue target = euc_record_value_allocate(&owner, &first, HERE);
    EucRecordValue source = euc_record_value_allocate(&owner, &last, HERE);
    euc_record_scalar_write(element(source, 2), ordinal(21), HERE);
    euc_record_scalar_write(element(source, 3), ordinal(42), HERE);
    assert(!euc_record_type_equal(&first, &last));
    euc_record_require_type_checked(&first, &last, false, HERE);
    euc_record_require_assignable_checked(&first, &last, false, HERE);
    euc_record_value_copy_checked(target, source, false, HERE);
    assert(number(element(target, 1)) == 21 && number(element(target, 2)) == 42);
    assert(euc_record_value_equal_checked(target, source, false, HERE));
    assert(!euc_record_type_equal(target.type, source.type));
    euc_memory_release(&owner);
}

static void scoped_storage_reads(const char *failure)
{
    EucRecordType boolean = euc_record_scalar_type(&bool_definition, false);
    unsigned char bytes[] = {2, 0};
    EucRecordValue scalar = {.type = &boolean, .data = bytes, .initialized = true, .representation_view = true};
    assert(euc_record_scalar_read_checked(scalar, false, HERE).magnitude == 1);
    if (failure && !strcmp(failure, "view-Boolean")) (void)euc_record_scalar_read_checked(scalar, true, HERE);
    EucRecordType character = euc_record_scalar_type(&char_definition, false);
    uint32_t codepoint = UINT32_C(0xd800);
    EucRecordValue char_view = {.type = &character, .data = &codepoint, .initialized = true, .representation_view = true};
    assert(euc_record_scalar_read_checked(char_view, false, HERE).magnitude == codepoint);
    if (failure && !strcmp(failure, "view-Char")) (void)euc_record_scalar_read_checked(char_view, true, HERE);
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &boolean, ordinal(1), ordinal(2), HERE);
    EucRecordValue source = {.type = &array, .data = bytes, .initialized = true, .representation_view = true};
    if (failure && !strcmp(failure, "view-array")) euc_record_value_ready_checked(source, true, HERE);
    EucMemoryScope owner = {0};
    EucRecordValue copy = euc_record_value_allocate(&owner, &array, HERE);
    euc_record_value_copy_checked(copy, source, false, HERE);
    assert(((const bool *)copy.data)[0] && !((const bool *)copy.data)[1]);
    assert(bytes[0] == 2 && bytes[1] == 0);
    assert(euc_record_value_equal_checked(copy, source, false, HERE));
    EucRecordValue snapshot = euc_record_value_clone_checked(&owner, source, false, HERE);
    assert(((const bool *)snapshot.data)[0] && !((const bool *)snapshot.data)[1]);
    assert(bytes[0] == 2 && bytes[1] == 0);
    EucRecordType limited = integer;
    limited.lower = ordinal(0); limited.upper = ordinal(10);
    EucRecordType numbers = euc_record_array_type(&array_definition, &integer, &limited, ordinal(1), ordinal(2), HERE);
    int64_t values[] = {5, 42};
    EucRecordValue view = {.type = &numbers, .data = values, .initialized = true, .representation_view = true};
    euc_record_value_ready_checked(view, false, HERE);
    EucRecordValue saved = euc_record_value_clone_checked(&owner, view, false, HERE);
    assert(euc_record_scalar_read_checked(element(saved, 2), false, HERE).magnitude == 42);
    if (failure && !strcmp(failure, "view-range")) euc_record_value_ready_checked(view, true, HERE);
    assert(values[0] == 5 && values[1] == 42);
    euc_memory_release(&owner);
}

static size_t external_policy_calls[2];

static const EucRecordType *external_test_type(const EucRecordType *type,
    EucMemoryScope *owner, const char *file, size_t line, size_t column)
{
    (void)owner; (void)file; (void)line; (void)column;
    return type->native_context;
}

static void external_test_ready(EucRecordValue value, const char *message,
    const char *file, size_t line, size_t column)
{
    value.type = value.type->native_context;
    euc_record_ready_message(value, message, file, line, column);
}

static void external_test_transfer(EucRecordValue value, EucRecordValue wire,
    bool decoding, bool checked, const char *file, size_t line, size_t column)
{
    external_policy_calls[checked]++;
    value.type = value.type->native_context;
    EucRecordOrdinal scalar = euc_record_external_scalar_checked(decoding ? wire : value,
        checked, file, line, column);
    euc_record_scalar_write_checked(decoding ? value : wire, scalar, false, file, line, column);
}

static void scoped_native_converters(const char *failure)
{
    static const EucRecordExternalOperations external = {external_test_type, external_test_transfer};
    static const EucRecordNativeOperations operations = {.ready = external_test_ready, .external = &external};
    EucRecordType word = euc_record_scalar_type(&integer_definition, true);
    EucRecordType small = euc_record_scalar_type(&integer_definition, false);
    small.lower = ordinal(0); small.upper = ordinal(10);
    EucRecordType native = {.definition = &record_definition, .size = sizeof(uint64_t),
        .alignment = _Alignof(uint64_t), .flags = 1, .native = &operations,
        .native_context = &small, .contains_native = true};
    uint64_t input = 42, output = 0, encoded = 0;
    bool initialized = false;
    EucRecordValue source = {.type = &word, .data = &input, .initialized = true};
    EucRecordValue value = {.type = &native, .data = &output, .flags = &initialized};
    EucRecordValue destination = {.type = &word, .data = &encoded, .initialized = true};
    euc_record_convert_external_checked(value, source, NULL, false, HERE);
    assert(initialized && input == 42 && output == 42 && external_policy_calls[false] == 1);
    initialized = false;
    euc_record_convert_external_checked(destination, value, NULL, false, HERE);
    assert(!initialized && encoded == 42 && output == 42 && external_policy_calls[false] == 2);
    initialized = true;
    if (failure && !strcmp(failure, "native-converter-decode"))
        euc_record_convert_external_checked(value, source, NULL, true, HERE);
    if (failure && !strcmp(failure, "native-converter-encode"))
        euc_record_convert_external_checked(destination, value, NULL, true, HERE);
    EucRecordType flag = euc_record_scalar_type(&bool_definition, false);
    unsigned char packed_byte = 128;
    EucRecordValue packed = {.type = &flag, .data = &packed_byte, .initialized = true,
        .bit_offset = 7, .bit_width = 1};
    assert(euc_record_external_scalar_checked(packed, true, HERE).magnitude == 1);
    assert(euc_record_external_scalar_checked(packed, false, HERE).magnitude == 1);
    input = 7;
    euc_record_convert_external_checked(value, source, NULL, true, HERE);
    euc_record_convert_external_checked(destination, value, NULL, true, HERE);
    assert(output == 7 && encoded == 7 && external_policy_calls[true] == 2);
}

static void scoped_converters(const char *failure)
{
    EucRecordType word = euc_record_scalar_type(&integer_definition, true);
    EucRecordType flag = euc_record_scalar_type(&bool_definition, false);
    EucRecordType index = euc_record_scalar_type(&integer_definition, false);
    EucRecordType flags = euc_record_array_type(&array_definition, &index, &flag, ordinal(1), ordinal(8), HERE);
    uint64_t bits = 200;
    bool initialized = false;
    EucRecordValue source = {.type = &word, .data = &bits, .flags = &initialized};
    EucMemoryScope owner = {0};
    EucRecordValue destination = euc_record_value_allocate(&owner, &flags, HERE);
    if (failure && !strcmp(failure, "converter-initialization"))
        euc_record_convert_into_checked(destination, source, NULL, true, HERE);
    euc_record_convert_into_checked(destination, source, NULL, false, HERE);
    assert(!initialized && bits == 200);
    euc_record_converter_finish_checked(destination, true, false, HERE);
    assert(*(unsigned char *)destination.data == 1);
    assert(euc_record_scalar_read(element(destination, 1), HERE).magnitude == 1);
    assert(euc_record_scalar_read(element(destination, 2), HERE).magnitude == 0);
    source.initialized = true;
    if (failure && !strcmp(failure, "converter-Boolean"))
        euc_record_convert_into_checked(destination, source, NULL, true, HERE);
    EucRecordType larger = euc_record_array_type(&array_definition, &index, &flag, ordinal(1), ordinal(16), HERE);
    EucRecordValue padded = euc_record_value_allocate(&owner, &larger, HERE);
    if (failure && !strcmp(failure, "converter-size"))
        euc_record_convert_into_checked(padded, source, NULL, true, HERE);
    euc_record_convert_into_checked(padded, source, NULL, false, HERE);
    euc_record_converter_finish_checked(padded, true, false, HERE);
    assert(euc_record_scalar_read(element(padded, 1), HERE).magnitude == 1);
    assert(euc_record_scalar_read(element(padded, 16), HERE).magnitude == 0);
    euc_memory_release(&owner);
}

int main(int argc, char **argv)
{
    scoped_type_checks();
    scoped_storage_reads(argc == 2 ? argv[1] : NULL);
    scoped_converters(argc == 2 ? argv[1] : NULL);
    scoped_native_converters(argc == 2 ? argv[1] : NULL);
    if (argc == 2) {
        EucMemoryScope owner = {0};
        EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
        EucRecordValue v = euc_record_value_allocate(&owner, &integer, HERE);
        if (!strcmp(argv[1], "uninitialized")) euc_record_value_ready(v, HERE);
        else if (!strcmp(argv[1], "readonly")) { v.readonly = true; euc_record_scalar_write(v, ordinal(1), HERE); }
        else if (!strcmp(argv[1], "range")) { integer.lower = ordinal(0); integer.upper = ordinal(10); euc_record_scalar_write(v, ordinal(42), HERE); }
        else if (!strcmp(argv[1], "overflow")) (void)euc_record_product((size_t)PTRDIFF_MAX, 2, HERE);
        else if (!strcmp(argv[1], "alignment")) (void)euc_record_align(0, 3, HERE);
        else if (!strcmp(argv[1], "bounds")) {
            EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(2), HERE);
            v.type = &array; (void)element(v, 3);
        } else if (!strcmp(argv[1], "type")) {
            EucRecordType other = integer; other.upper = ordinal(42); euc_record_require_type(&integer, &other, HERE);
        } else if (!strcmp(argv[1], "field")) {
            EucRecordField member = {.name = "missing", .type = &integer, .location = LOCATION};
            EucRecordType record = euc_record_structure_type(&constants_definition, &member, 1, HERE);
            EucRecordValue instance = euc_record_value_allocate(&owner, &record, HERE);
            euc_record_value_ready(instance, HERE);
        } else if (!strcmp(argv[1], "result")) {
            EucRecordField member = {.name = "missing", .type = &integer, .location = LOCATION};
            EucRecordType record = euc_record_structure_type(&constants_definition, &member, 1, HERE);
            EucRecordValue instance = euc_record_value_allocate(&owner, &record, HERE);
            euc_record_result_ready(instance, HERE);
        } else if (!strcmp(argv[1], "char")) {
            EucRecordType character = euc_record_scalar_type(&char_definition, false);
            EucRecordType array = euc_record_array_type(&array_definition, &character, &integer,
                (EucRecordOrdinal){0xd7ff, false}, (EucRecordOrdinal){0xe000, false}, HERE);
            EucRecordValue instance = euc_record_value_allocate(&owner, &array, HERE);
            (void)euc_record_element_view(instance, (EucRecordOrdinal){0xd800, false}, HERE);
        } else if (!strcmp(argv[1], "arraytype")) {
            EucRecordType a = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(2), HERE);
            EucRecordType b = euc_record_array_type(&array_definition, &integer, &integer, ordinal(1), ordinal(3), HERE);
            euc_record_require_type(&a, &b, HERE);
        } else if (!strcmp(argv[1], "fieldtype")) {
            EucRecordType limited = integer; limited.lower = ordinal(1); limited.upper = ordinal(10);
            EucRecordField a = {.name = "count", .type = &limited, .location = LOCATION};
            EucRecordField b = {.name = "count", .type = &integer, .location = LOCATION};
            EucRecordType x = euc_record_structure_type(&constants_definition, &a, 1, HERE);
            EucRecordType y = euc_record_structure_type(&constants_definition, &b, 1, HERE);
            euc_record_require_type(&x, &y, HERE);
        } else if (!strcmp(argv[1], "literal")) {
            euc_record_literal_fail(HERE, "tag", "record-runtime.euc", 3, 5);
        } else if (!strcmp(argv[1], "signed-read")) {
            EucRecordType word = euc_record_scalar_type(&integer_definition, true);
            v.type = &word;
            euc_record_scalar_write(v, (EucRecordOrdinal){UINT64_MAX, false}, HERE);
            (void)euc_record_signed_value(v, HERE);
        } else if (!strcmp(argv[1], "unsigned-read")) {
            euc_record_scalar_write(v, ordinal(-1), HERE);
            (void)euc_record_unsigned_value(v, HERE);
        } else if (!strcmp(argv[1], "owner")) {
            (void)euc_record_type_freeze(NULL, &integer, HERE);
        } else if (!strcmp(argv[1], "capture-owner")) {
            (void)euc_record_type_capture(NULL, &integer, HERE);
        } else if (!strcmp(argv[1], "missing-type")) {
            euc_record_require_type(NULL, &integer, HERE);
        } else return 2;
        euc_memory_release(&owner);
        return 2;
    }
    test_layouts_and_types();
    test_physical_layouts();
    test_logical_storage_measures(); test_values_and_ownership();
    test_arrays_and_scalars(); test_overlapping_copy();
    test_structured_constants();
    test_arrays_of_records();
    test_shared_type_graph();
    test_variant_type_memo_growth();
    test_sets();
    puts("Record runtime integration tests passed");
    return 0;
}
