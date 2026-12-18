#include "external_bindings.h"
#include <assert.h>
#include <string.h>

#define HERE "binding \"é.euc", 17, 9
static const EucExternalBindingSite site = {"alias", {"binding \"é.euc", 4, 7}};
static const EucRecordDefinition integer = {EUC_RECORD_INTEGER, "simple", NULL, {"types.euc", 1, 1}};
static const EucRecordDefinition array = {EUC_RECORD_ARRAY, "array", NULL, {"types.euc", 2, 1}};
static const EucRecordDefinition native = {EUC_RECORD_NATIVE, "empty module", NULL, {"types.euc", 3, 1}};
static const EucRecordNativeOperations native_operations = {0};

typedef struct External {
    uint64_t address;
    EucRecordValue value;
    size_t calls;
} External;

static EucRecordValue resolve(void *context, uint64_t address,
    const EucRecordType *type, bool writable, const char *file, size_t line, size_t column)
{
    External *external = context;
    (void)type; (void)writable; (void)file; (void)line; (void)column;
    external->calls++;
    return address == external->address ? external->value : (EucRecordValue){0};
}

static void hook(void *context, const char *file, size_t line, size_t column, const char *phase)
{
    (void)context; (void)file; (void)line; (void)column; (void)phase;
}

static EucRecordValue saved_view(EucMemoryScope *owner, int64_t *data)
{
    EucRecordType type = euc_record_scalar_type(&integer, false);
    EucRecordField field = {.name = "saved", .type = &type, .location = {"types.euc", 3, 5}};
    return euc_record_binding_capture(owner,
        (EucRecordValue){.type = &type, .field = &field, .data = data, .initialized = true}, HERE);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "roundtrip";
    EucRecordType word = euc_record_scalar_type(&integer, false);
    EucRecordType narrow = word; narrow.upper = (EucRecordOrdinal){10, false};
    EucRecordType empty = euc_record_array_type(&array, &word, &word,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){0, false}, HERE);
    int64_t source[] = {21, 42}, target[] = {21, 42};
    bool flags[] = {true, true};
    EucMemoryScope owner = {0};
    EucRecordValue original = {.type = &word, .data = &source[1], .flags = &flags[1]};
    EucExternalBindingObject objects[] = {
        {{.type = &word, .data = &source[0], .flags = &flags[0]}, 0, 0, 0, false},
        {original, 0, 8, 1, false},
        {{.type = &word, .data = &source[1], .flags = &flags[1], .readonly = true}, 2, 0, 0, false},
        {{.type = &empty, .data = source}, 0, 16, 2, true},
        {{.type = &empty, .data = source}, 0, 16, 3, true}
    };
    External external = {(uint64_t)(uintptr_t)original.data, original, 0};
    EucExternalBindings plan = euc_external_bindings(objects, 5, NULL, NULL, HERE);
    EucExternalBindingDescriptor descriptor = {0, 8};
    const EucRecordType *expected = &word;
    if (!strcmp(mode, "unknown-slot")) descriptor.root = 7;
    if (!strcmp(mode, "interior-byte")) descriptor.position = 1;
    if (!strcmp(mode, "one-past")) descriptor.position = 16;
    if (!strcmp(mode, "missing-logical")) descriptor.position = EUC_EXTERNAL_BINDING_LOGICAL | 99;
    if (!strcmp(mode, "wrong-type")) expected = &narrow;
    if (!strcmp(mode, "constant-writable")) {
        descriptor = (EucExternalBindingDescriptor){2, 0};
        objects[2].value.readonly = false;
    }
    if (!strcmp(mode, "readonly")) objects[1].value.readonly = true;
    if (!strcmp(mode, "external-unproven")) descriptor = (EucExternalBindingDescriptor){1, external.address};
    if (!strcmp(mode, "external-unknown")) {
        plan.resolve = resolve; plan.context = &external;
        descriptor = (EucExternalBindingDescriptor){1, 0};
    }
    if (!strcmp(mode, "external-wrong-type")) {
        plan.resolve = resolve; plan.context = &external; external.value.type = &narrow;
        descriptor = (EucExternalBindingDescriptor){1, external.address};
    }
    if (!strcmp(mode, "external-readonly")) {
        plan.resolve = resolve; plan.context = &external; external.value.readonly = true;
        descriptor = (EucExternalBindingDescriptor){1, external.address};
    }
    if (!strcmp(mode, "ambiguous-bits")) {
        objects[0] = objects[1]; objects[0].value.bit_offset = 1;
    }
    if (!strcmp(mode, "ambiguous-flags")) {
        objects[0] = objects[1]; objects[0].value.flags = &flags[0];
    }
    if (!strcmp(mode, "invalid-plan")) {
        objects[0].root = 1;
        (void)euc_external_bindings(objects, 5, NULL, NULL, HERE);
    }
    if (!strcmp(mode, "overflow-position") || !strcmp(mode, "overflow-logical")) {
        if (!strcmp(mode, "overflow-position")) objects[0].position = UINT64_MAX;
        else objects[0].logical = UINT64_MAX;
        (void)euc_external_bindings(objects, 5, NULL, NULL, HERE);
    }
    if (!strcmp(mode, "encode-unproven")) {
        original.data = target;
        (void)euc_external_binding_encode(&plan, original, SIZE_MAX, true, site, HERE);
    }
    if (!strcmp(mode, "external-different-target")) {
        EucExternalBindings outside = euc_external_bindings(NULL, 0, resolve, &external, HERE);
        external.value.data = target;
        (void)euc_external_binding_encode(&outside, original, SIZE_MAX, true, site, HERE);
    }
    if (!strcmp(mode, "empty-ambiguous"))
        (void)euc_external_binding_encode(&plan, objects[3].value, SIZE_MAX, false, site, HERE);
    if (!strcmp(mode, "invalid-selection"))
        (void)euc_external_binding_encode(&plan, original, 9, true, site, HERE);
    if (!strcmp(mode, "different-selection"))
        (void)euc_external_binding_encode(&plan, original, 0, true, site, HERE);
    if (!strcmp(mode, "encode-ambiguous-bits")) {
        objects[0] = objects[1]; objects[0].value.bit_offset = 1;
        (void)euc_external_binding_encode(&plan, original, SIZE_MAX, true, site, HERE);
    }
    unsigned char bytes[40] = {0};
    if (!strcmp(mode, "short-read"))
        (void)euc_external_binding_read(bytes, 15, site, HERE);
    if (!strcmp(mode, "short-write"))
        euc_external_binding_write(bytes, 15, descriptor, site, HERE);
    EucRecordValue decoded = euc_external_binding_decode(&plan, descriptor, expected, true, site, HERE);
    assert(decoded.data == original.data && decoded.flags == original.flags);

    /* The saved selection, not a changed index, determines the new target. */
    size_t index = 1;
    EucRecordValue selected = objects[index].value;
    index = 0;
    descriptor = euc_external_binding_encode(&plan, selected, SIZE_MAX, true, site, HERE);
    assert(descriptor.root == 0 && descriptor.position == 8 && external.calls == 0);
    euc_external_binding_write(bytes + 24, 16, descriptor, site, HERE);
    uint64_t words[2]; memcpy(words, bytes + 24, sizeof words);
    assert(words[0] == 0 && words[1] == 8);
    objects[1].value.data = &target[1]; objects[1].value.owner = &owner;
    objects[1].value.write_hook = (EucInvariant){hook, target};
    decoded = euc_external_binding_decode(&plan,
        euc_external_binding_read(bytes + 24, 16, site, HERE), &word, true, site, HERE);
    assert(decoded.data == &target[1] && decoded.data != &target[index]);
    assert(decoded.flags == &flags[1] && decoded.owner == &owner);
    assert(decoded.write_hook.check == hook && decoded.write_hook.instance == target);
    euc_record_scalar_write(decoded, (EucRecordOrdinal){7, false}, HERE);
    assert(target[1] == 7 && source[1] == 42);

    /* The context slot uses its retained value and cannot be confused with
     * an equally positioned field belonging to the converted object. */
    descriptor = (EucExternalBindingDescriptor){2, 0};
    decoded = euc_external_binding_decode(&plan, descriptor, &word, false, site, HERE);
    assert(decoded.data == &source[1] && decoded.readonly);
    for (size_t i = 3; i < 5; i++) {
        descriptor = euc_external_binding_encode(&plan, objects[i].value, i, false, site, HERE);
        assert(descriptor.root == 0 && descriptor.position == (EUC_EXTERNAL_BINDING_LOGICAL | objects[i].logical));
        decoded = euc_external_binding_decode(&plan, descriptor, &empty, false, site, HERE);
        assert(decoded.type == &empty && decoded.data == source);
    }
    EucExternalBindingObject priority[] = {
        {original, 2, 0, 0, false}, {original, 2, 8, 1, false}, {original, 0, 24, 0, false}
    };
    EucExternalBindings reordered = euc_external_bindings(priority, 3, NULL, NULL, HERE);
    descriptor = euc_external_binding_encode(&reordered, original, SIZE_MAX, true, site, HERE);
    assert(descriptor.root == 0 && descriptor.position == 24);
    EucExternalBindingObject slots[] = {
        {objects[0].value, 2, 0, 0, false}, {original, 3, 0, 0, false}, {objects[3].value, 3, 8, 1, true}
    };
    EucExternalBindings constants = euc_external_bindings(slots, 3, NULL, NULL, HERE);
    decoded = euc_external_binding_decode(&constants,
        (EucExternalBindingDescriptor){3, 0}, &word, false, site, HERE);
    assert(decoded.data == original.data && decoded.readonly);
    descriptor = euc_external_binding_encode(&constants, slots[2].value, 2, false, site, HERE);
    assert(descriptor.root == 3 && descriptor.position == (EUC_EXTERNAL_BINDING_LOGICAL | 1));
    decoded = euc_external_binding_decode(&constants, descriptor, &empty, false, site, HERE);
    assert(decoded.readonly && decoded.type == &empty);

    unsigned char packed = 0;
    EucRecordType bits = euc_record_scalar_type(&integer, true);
    bits.upper = (EucRecordOrdinal){7, false};
    EucExternalBindingObject bit_object = {
        {.type = &bits, .data = &packed, .flags = flags, .bit_offset = 3, .bit_width = 3}, 0, 0, 0, false
    };
    EucExternalBindings bit_plan = euc_external_bindings(&bit_object, 1, NULL, NULL, HERE);
    descriptor = euc_external_binding_encode(&bit_plan, bit_object.value, SIZE_MAX, true, site, HERE);
    decoded = euc_external_binding_decode(&bit_plan, descriptor, &bits, true, site, HERE);
    euc_record_scalar_write(decoded, (EucRecordOrdinal){5, false}, HERE);
    assert(packed == 40 && decoded.bit_offset == 3 && decoded.bit_width == 3);

    /* An empty external module can still have a nonempty private C frame. */
    uint64_t frames[2][4] = {{0}};
    EucRecordType native_empty = {.definition = &native, .size = sizeof frames[0],
        .alignment = _Alignof(uint64_t), .native = &native_operations, .contains_native = true};
    EucExternalBindingObject modules[] = {
        {{.type = &native_empty, .data = frames[0]}, 0, 0, 4, true},
        {{.type = &native_empty, .data = frames[1]}, 0, 0, 5, true}
    };
    EucExternalBindings module_plan = euc_external_bindings(modules, 2, NULL, NULL, HERE);
    for (size_t i = 0; i < 2; i++) {
        descriptor = euc_external_binding_encode(&module_plan, modules[i].value, SIZE_MAX, true, site, HERE);
        assert(descriptor.position == (EUC_EXTERNAL_BINDING_LOGICAL | (4 + i)));
        decoded = euc_external_binding_decode(&module_plan, descriptor, &native_empty, true, site, HERE);
        assert(decoded.data == frames[i]);
    }

    /* External addresses use all bits. Only the supplied storage resolver
     * interprets them, and it returns existing ownership and view metadata. */
    EucExternalBindings outside = euc_external_bindings(NULL, 0, resolve, &external, HERE);
    descriptor = euc_external_binding_encode(&outside, original, SIZE_MAX, true, site, HERE);
    assert(descriptor.root == 1 && descriptor.position == external.address);
    external.address = UINT64_MAX;
    descriptor = (EucExternalBindingDescriptor){1, UINT64_MAX};
    decoded = euc_external_binding_decode(&outside, descriptor, &word, true, site, HERE);
    assert(decoded.data == original.data);
    euc_external_binding_write(bytes + 1, 16, descriptor, site, HERE);
    descriptor = euc_external_binding_read(bytes + 1, 16, site, HERE);
    assert(descriptor.root == 1 && descriptor.position == UINT64_MAX);
    EucRecordValue retained = saved_view(&owner, &target[1]);
    assert(retained.type == retained.field->type && !strcmp(retained.field->name, "saved"));
    assert(retained.field->location.line == 3 && euc_record_signed_value(retained, HERE) == 7);
    euc_memory_release(&owner);
    return 0;
}
