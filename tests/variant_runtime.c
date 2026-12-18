#include "record_runtime.h"
#include <assert.h>
#include <string.h>

#define HERE "variant-runtime.euc", 17, 9
#define LOCATION {"variant-runtime.euc", 3, 5}

static const unsigned char family, other_family;
static const EucRecordDefinition integer_definition = {EUC_RECORD_INTEGER, "SignedInt", NULL, LOCATION};
static const EucRecordDefinition boolean_definition = {EUC_RECORD_BOOLEAN, "Boolean", NULL, LOCATION};
static const EucRecordDefinition array_definition = {EUC_RECORD_ARRAY, "array", NULL, LOCATION};
static const EucRecordDefinition record_definition = {EUC_RECORD_STRUCTURE, "record", NULL, LOCATION};

static void initialize_left(EucRecordValue value, const char *file, size_t line, size_t column)
{
    euc_record_scalar_write(euc_record_field_view(value, 0, file, line, column), (EucRecordOrdinal){7, false}, file, line, column);
    euc_record_scalar_write(euc_record_field_view(value, 1, file, line, column), (EucRecordOrdinal){21, false}, file, line, column);
}

static EucRecordValue make(EucMemoryScope *owner, bool default_tag)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &integer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){3, false}, HERE);
    EucRecordField left_fields[] = {
        {.name = "common", .type = &integer, .location = LOCATION},
        {.name = "value", .type = &integer, .location = LOCATION}
    };
    EucRecordField right_fields[] = {
        {.name = "common", .type = &integer, .location = LOCATION},
        {.name = "data", .type = &array, .location = LOCATION}
    };
    EucRecordType left = euc_record_structure_type(&record_definition, left_fields, 2, HERE);
    EucRecordType right = euc_record_structure_type(&record_definition, right_fields, 2, HERE);
    bool false_value = false, true_value = true;
    left.variant_family = right.variant_family = &family;
    left.variant_tag = (EucRecordConstant){&boolean, &false_value};
    right.variant_tag = (EucRecordConstant){&boolean, &true_value};
    left.initialize = initialize_left;
    EucRecordAlternative alternatives[] = {
        {{0, false}, {0, false}, &left, false},
        {{1, false}, {1, false}, &right, false}
    };
    EucRecordType any = euc_record_variant_type(&record_definition, &family, &boolean,
        alternatives, 2, 1, default_tag, (EucRecordOrdinal){0, false}, HERE);
    const EucRecordType *type = euc_record_type_capture(owner, &any, HERE);
    return euc_record_value_allocate(owner, type, HERE);
}

static EucRecordValue fixed(EucMemoryScope *owner, const EucRecordType *any, bool tag)
{
    const EucRecordType *type = euc_record_variant_alternative(any, (EucRecordOrdinal){tag, false}, HERE);
    EucRecordValue value = euc_record_value_allocate(owner, type, HERE);
    euc_record_scalar_write(euc_record_field_view(value, 0, HERE), (EucRecordOrdinal){42, false}, HERE);
    if (tag) {
        EucRecordValue data = euc_record_field_view(value, 1, HERE);
        for (size_t i = 1; i <= 3; i++)
            euc_record_scalar_write(euc_record_element_view(data, (EucRecordOrdinal){i, false}, HERE),
                (EucRecordOrdinal){i * 14, false}, HERE);
    } else euc_record_scalar_write(euc_record_field_view(value, 1, HERE), (EucRecordOrdinal){21, false}, HERE);
    return value;
}

/* A converter must neither leak nor alter live binding state. A decoded
 * representation gets fresh state even when reserved bytes are forged. */
static void convert_bound(EucMemoryScope *owner, EucRecordValue value, EucRecordValue other)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    assert(value.type->size % integer.size == 0);
    EucRecordType words = euc_record_array_type(&array_definition, &integer, &integer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){value.type->size / integer.size, false}, HERE);
    EucRecordValue encoded = euc_record_value_allocate(owner, &words, HERE);
    EucRecordType active;
    EucRecordConstant active_tag;
    EucRecordValue view = euc_record_variant_view(value, &active, &active_tag, HERE);
    for (size_t i = view.type->size; i < value.type->tag_offset; i++)
        ((unsigned char *)value.data)[i] = 0xa5;
    for (size_t i = value.type->tag_offset + value.type->tag_type->size; i < value.type->binding_offset; i++)
        ((unsigned char *)value.data)[i] = 0xa5;
    unsigned char *original = malloc(value.type->size);
    assert(original);
    memcpy(original, value.data, value.type->size);
    euc_record_convert_into(encoded, value, value.type, HERE);
    assert(!memcmp(original, value.data, value.type->size));
    free(original);
    size_t bindings;
    memcpy(&bindings, (unsigned char *)encoded.data + value.type->binding_offset, sizeof bindings);
    assert(bindings == 0);
    for (size_t i = view.type->size; i < value.type->tag_offset; i++)
        assert(((unsigned char *)encoded.data)[i] == 0);
    for (size_t i = value.type->tag_offset + value.type->tag_type->size; i < value.type->binding_offset; i++)
        assert(((unsigned char *)encoded.data)[i] == 0);
    bindings = SIZE_MAX;
    memcpy((unsigned char *)encoded.data + value.type->binding_offset, &bindings, sizeof bindings);
    EucRecordValue decoded = euc_record_value_allocate(owner, value.type, HERE);
    euc_record_convert_into(decoded, encoded, encoded.type, HERE);
    assert(euc_record_value_equal(decoded, value, HERE));
    memcpy(&bindings, (unsigned char *)decoded.data + value.type->binding_offset, sizeof bindings);
    assert(bindings == 0);
    euc_record_value_copy(decoded, other, HERE);
    EucRecordType concrete;
    EucRecordConstant tag;
    EucRecordValue selected = euc_record_variant_view(decoded, &concrete, &tag, HERE);
    assert(euc_record_value_equal(selected, other, HERE));
}

int main(int argc, char **argv)
{
    EucMemoryScope owner = {0};
    EucRecordValue value = make(&owner, true);
    EucRecordValue left = fixed(&owner, value.type, false), right = fixed(&owner, value.type, true);
    if (argc > 1) {
        if (!strcmp(argv[1], "tag")) {
            EucRecordValue missing = make(&owner, false);
            (void)euc_record_variant_tag(missing, HERE);
        } else if (!strcmp(argv[1], "ready")) {
            EucRecordValue missing = make(&owner, false);
            euc_record_value_ready(missing, HERE);
        } else if (!strcmp(argv[1], "field")) {
            euc_record_scalar_write(euc_record_field_view(value, 0, HERE), (EucRecordOrdinal){7, false}, HERE);
            euc_record_value_ready(value, HERE);
        } else if (!strcmp(argv[1], "bound")) {
            EucRecordVariantBinding binding = euc_record_variant_bind(value, HERE);
            (void)binding;
            euc_record_value_copy(value, right, HERE);
        } else if (!strcmp(argv[1], "family")) {
            EucRecordType other = *left.type;
            other.variant_family = &other_family;
            left.type = &other;
            euc_record_value_copy(value, left, HERE);
        } else if (!strcmp(argv[1], "narrow")) {
            euc_record_value_initialize(value, HERE);
            euc_record_value_copy(left, value, HERE);
        } else return 2;
        return 3;
    }
    assert(euc_record_type_assignable(value.type, left.type));
    assert(euc_record_type_assignable(value.type, right.type));
    assert(!euc_record_type_assignable(left.type, value.type));
    assert(!euc_record_type_equal(left.type, right.type));
    assert(!euc_record_variant_tag(value, HERE).magnitude);
    euc_record_value_initialize(value, HERE);
    euc_record_value_ready(value, HERE);
    void *address = value.data;
    euc_record_value_copy(value, right, HERE);
    assert(value.data == address && euc_record_variant_tag(value, HERE).magnitude == 1);
    EucRecordType concrete;
    EucRecordConstant tag;
    EucRecordValue view = euc_record_variant_view(value, &concrete, &tag, HERE);
    assert(euc_record_type_equal(view.type, right.type));
    assert(euc_record_signed_value(euc_record_element_view(euc_record_field_view(view, 1, HERE),
        (EucRecordOrdinal){3, false}, HERE), HERE) == 42);
    EucRecordVariantBinding first = euc_record_variant_bind(value, HERE);
    EucRecordVariantBinding second = euc_record_variant_bind(value, HERE);
    convert_bound(&owner, value, left);
    euc_record_value_copy(value, right, HERE);
    EucRecordValue snapshot = make(&owner, true);
    euc_record_value_copy(snapshot, value, HERE);
    assert(euc_record_value_equal(snapshot, value, HERE));
    euc_record_value_copy(snapshot, left, HERE);
    assert(!euc_record_value_equal(snapshot, value, HERE));
    euc_record_variant_unbind(&second, HERE);
    euc_record_variant_unbind(&first, HERE);
    euc_record_variant_unbind(&first, HERE);
    euc_record_value_copy(value, left, HERE);
    assert(euc_record_value_equal(snapshot, value, HERE));
    convert_bound(&owner, value, right);
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType triple = euc_record_array_type(&array_definition, &integer, value.type,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){3, false}, HERE);
    EucRecordType pair = euc_record_array_type(&array_definition, &integer, value.type,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucRecordValue data = euc_record_value_allocate(&owner, &triple, HERE);
    euc_record_value_initialize(data, HERE);
    euc_record_value_copy(euc_record_element_view(data, (EucRecordOrdinal){2, false}, HERE), right, HERE);
    EucRecordValue source = data, destination = data;
    source.type = destination.type = &pair;
    destination.data = (unsigned char *)data.data + triple.stride;
    destination.flags = data.flags + value.type->flags;
    euc_record_value_copy(destination, source, HERE);
    assert(!euc_record_variant_tag(euc_record_element_view(data, (EucRecordOrdinal){2, false}, HERE), HERE).magnitude);
    assert(euc_record_variant_tag(euc_record_element_view(data, (EucRecordOrdinal){3, false}, HERE), HERE).magnitude);
    euc_record_value_ready(data, HERE);
    EucRecordValue relaxed = make(&owner, true);
    euc_record_value_initialize(relaxed, HERE);
    EucRecordVariantBinding relaxed_binding = euc_record_variant_bind(relaxed, HERE);
    euc_record_value_copy_checked(relaxed, right, false, HERE);
    assert(euc_record_variant_tag(relaxed, HERE).magnitude == 1);
    size_t active;
    memcpy(&active, (unsigned char *)relaxed.data + relaxed.type->binding_offset, sizeof active);
    assert(active == 1);
    euc_record_variant_unbind(&relaxed_binding, HERE);
    memcpy(&active, (unsigned char *)relaxed.data + relaxed.type->binding_offset, sizeof active);
    assert(active == 0);
    euc_record_value_copy_checked(relaxed, left, true, HERE);
    assert(!euc_record_variant_tag(relaxed, HERE).magnitude);
    euc_memory_release(&owner);
    return 0;
}
