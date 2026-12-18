#include "collection_runtime.h"
#include <assert.h>
#include <string.h>

#define HERE "native-components.euc", 23, 7
#define LOCATION "native-components.euc", 3, 5

typedef struct NativeFrame {
    int64_t *data;
    size_t length;
    EucPointer pointer;
    struct NativeFrame *self;
    bool initialized;
} NativeFrame;

static size_t initializations, copies, visits, assignments, snapshots;
static const EucRecordDefinition native_definition = {
    .kind = EUC_RECORD_NATIVE, .symbols = "native frame", .location = {LOCATION}
};
static const EucRecordDefinition structure_definition = {
    .kind = EUC_RECORD_STRUCTURE, .symbols = "record", .location = {LOCATION}
};
static const EucRecordDefinition integer_definition = {
    .kind = EUC_RECORD_INTEGER, .symbols = "SignedInt", .location = {LOCATION}
};
static const EucRecordDefinition array_definition = {
    .kind = EUC_RECORD_ARRAY, .symbols = "array", .location = {LOCATION}
};
static const EucRecordDefinition pointer_definition = {
    .kind = EUC_RECORD_POINTER, .symbols = "pointer", .location = {LOCATION}
};

static EucRecordType integer_type(void)
{
    return (EucRecordType){.definition = &integer_definition, .size = sizeof(int64_t),
        .alignment = _Alignof(int64_t), .flags = 1};
}

static void frame_ready(EucRecordValue value, const char *message,
    const char *file, size_t line, size_t column)
{
    const NativeFrame *frame = value.data;
    if (!frame->initialized)
        euc_check_fail(file, line, column, message ? message : "read of an uninitialized native component");
}

static void frame_initialize(EucRecordValue value, const char *file, size_t line, size_t column)
{
    NativeFrame *frame = value.data;
    frame->length = (size_t)euc_record_unsigned_value((EucRecordValue){
        .type = value.type->environment[0].type,
        .data = (void *)value.type->environment[0].data, .initialized = true}, file, line, column);
    frame->data = euc_array_value_allocate(value.owner, frame->length, sizeof(*frame->data), file, line, column);
    for (size_t i = 0; i < frame->length; i++) frame->data[i] = (int64_t)i + 21;
    frame->self = frame; frame->initialized = true;
    initializations++;
}

/* Snapshot storage and bindings only. The enclosing transaction adopts the
 * language references; calling initializers here would change the value. */
static void frame_copy(EucRecordValue destination, EucRecordValue source,
    EucRecordCopyContext *context, const char *file, size_t line, size_t column)
{
    if (context->snapshot) snapshots++; else assignments++;
    NativeFrame *to = destination.data;
    const NativeFrame *from = source.data;
    *to = *from;
    to->data = euc_array_value_allocate(destination.owner, to->length, sizeof(*to->data), file, line, column);
    memcpy(to->data, from->data, to->length * sizeof(*to->data));
    to->self = to;
    copies++;
}

static bool frame_equal(EucRecordValue left, EucRecordValue right,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    const NativeFrame *a = left.data, *b = right.data;
    return a->length == b->length && a->pointer == b->pointer &&
        !memcmp(a->data, b->data, a->length * sizeof(*a->data));
}

static void frame_references(EucRecordValue value, EucReferenceTransfer *changes,
    bool add, bool clear, const char *file, size_t line, size_t column)
{
    NativeFrame *frame = value.data;
    if (!frame->initialized) return;
    EucRecordValue pointer = {.type = value.type->environment[1].type,
        .data = &frame->pointer, .initialized = true, .readonly = value.readonly};
    euc_collection_value_references(changes, pointer, add, clear, file, line, column);
    visits++;
}

static const EucRecordNativeOperations operations = {
    .initialize = frame_initialize, .ready = frame_ready, .copy = frame_copy,
    .equal = frame_equal, .references = frame_references
};

typedef struct Fixture {
    EucMemoryScope memory;
    EucCollection collection;
    EucRecordType integer, pointer, native, array, record;
    EucRecordConstant environment[2];
    EucRecordField fields[2];
    uint64_t length;
} Fixture;

static void fixture(Fixture *f, size_t count)
{
    memset(f, 0, sizeof(*f));
    f->integer = integer_type();
    euc_collection_initialize_control(&f->collection, "objects", EUC_COLLECTION_COUNTED, 4, HERE);
    f->pointer = (EucRecordType){.definition = &pointer_definition, .size = sizeof(EucPointer),
        .alignment = _Alignof(EucPointer), .flags = 1, .collection = f->collection.identity,
        .contains_references = true};
    f->length = 2;
    f->environment[0] = (EucRecordConstant){&f->integer, &f->length};
    f->environment[1] = (EucRecordConstant){&f->pointer,
        euc_array_value_allocate(&f->memory, 1, sizeof(EucPointer), HERE)};
    f->native = euc_record_native_type(&native_definition, &operations,
        sizeof(NativeFrame), _Alignof(NativeFrame), HERE);
    f->native.environment = f->environment; f->native.environment_count = 2;
    f->array = euc_record_array_type(&array_definition, &f->integer, &f->native,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){count, false}, HERE);
    f->fields[0] = (EucRecordField){.name = "values", .type = &f->array, .location = {LOCATION}};
    f->record = euc_record_structure_type(&structure_definition, f->fields, 1, HERE);
}

static EucRecordValue instance(Fixture *f, const EucRecordType *type)
{
    EucRecordValue value = euc_record_value_allocate(&f->memory, type, HERE);
    euc_record_value_initialize(value, HERE);
    return value;
}

static void direct_copy(void)
{
    Fixture f; fixture(&f, 2);
    EucRecordValue a = instance(&f, &f.native), b = instance(&f, &f.native);
    NativeFrame *first = a.data, *second = b.data;
    size_t before = initializations, assigned = assignments;
    first->data[1] = 42;
    assert(!euc_record_value_equal(a, b, HERE));
    euc_record_value_copy(b, a, HERE);
    assert(initializations == before && euc_record_value_equal(a, b, HERE));
    assert(assignments == assigned + 1);
    assert(first->data != second->data && first->self == first && second->self == second);
    second->data[1] = 99;
    assert(first->data[1] == 42);
    euc_record_value_copy(a, a, HERE);
    assert(first->self == first && first->data[1] == 42);
    euc_memory_release(&f.memory);
}

static void nested_copy(void)
{
    Fixture f; fixture(&f, 2);
    assert(f.array.contains_native && f.record.contains_native);
    EucRecordValue a = instance(&f, &f.record), b = instance(&f, &f.record);
    EucRecordValue values = euc_record_field_view(a, 0, HERE);
    NativeFrame *first = values.data;
    NativeFrame *second = (NativeFrame *)((unsigned char *)values.data + f.array.stride);
    first->data[0] = 42; second->data[0] = 84;
    size_t before = initializations;
    euc_record_value_copy(b, a, HERE);
    assert(euc_record_value_equal(a, b, HERE) && initializations == before);
    EucRecordValue copied = euc_record_field_view(b, 0, HERE);
    NativeFrame *target = copied.data;
    assert(target->data != first->data && target->data[0] == 42 && target->self == target);
    euc_memory_release(&f.memory);
}

static void frozen_environment(void)
{
    Fixture f; fixture(&f, 1);
    EucMemoryScope saved = {0};
    const EucRecordType *type = euc_record_type_capture(&saved, &f.native, HERE);
    f.length = 7;
    euc_memory_release(&f.memory);
    EucRecordValue value = euc_record_value_allocate(&saved, type, HERE);
    euc_record_value_initialize(value, HERE);
    assert(((NativeFrame *)value.data)->length == 2);
    assert(type->native == &operations && type->contains_native);
    euc_memory_release(&saved);
}

static void constant_environment(void)
{
    Fixture f; fixture(&f, 1);
    EucRecordValue native = instance(&f, &f.native);
    EucRecordField field = {.name = "constant", .type = &f.native,
        .constant = native.data, .is_constant = true, .location = {LOCATION}};
    EucRecordType record = euc_record_structure_type(&structure_definition, &field, 1, HERE);
    EucMemoryScope saved = {0};
    const EucRecordType *type = euc_record_type_capture(&saved, &record, HERE);
    NativeFrame *copy = (NativeFrame *)type->fields[0].constant;
    ((NativeFrame *)native.data)->data[0] = 99;
    euc_memory_release(&f.memory);
    assert(copy->data[0] == 21 && copy->self == copy);
    euc_memory_release(&saved);
}

static void empty_array(void)
{
    Fixture f; fixture(&f, 0);
    size_t before = initializations;
    EucRecordValue a = instance(&f, &f.record);
    size_t captured = snapshots;
    EucRecordValue b = euc_record_value_clone(&f.memory, a, HERE);
    assert(snapshots == captured);
    assert(initializations == before && euc_record_value_equal(a, b, HERE));
    assert(!f.array.length && f.record.contains_native && f.record.contains_references);
    euc_memory_release(&f.memory);
}

static void pointer_transfer(bool checkable)
{
    Fixture f; fixture(&f, 1);
    if (checkable) f.collection.mode = EUC_COLLECTION_CHECKABLE;
    EucPointer p = euc_collection_new(&f.collection, &f.integer, HERE);
    euc_collection_retain(p, HERE);
    EucRecordValue a = instance(&f, &f.record), b = instance(&f, &f.record);
    EucRecordValue field = euc_record_field_view(a, 0, HERE);
    NativeFrame *frame = field.data;
    frame->pointer = p; euc_collection_value_retain(a, HERE);
    assert(p->references == 2);
    euc_collection_value_copy(b, a, HERE);
    assert(p->references == 3);
    size_t captured = snapshots, assigned = assignments;
    EucRecordValue snapshot = euc_record_value_clone(&f.memory, a, HERE);
    assert(snapshots == captured + 1 && assignments == assigned);
    assert(p->references == 3); /* Physical snapshots do not adopt references. */
    euc_collection_value_retain(snapshot, HERE); assert(p->references == 4);
    euc_collection_value_release(a, HERE); assert(p->references == 3 && !frame->pointer);
    euc_collection_value_release(b, HERE); assert(p->references == 2);
    euc_collection_value_release(snapshot, HERE); assert(p->references == 1);
    if (checkable) euc_collection_free(&f.collection, p, HERE);
    else euc_collection_release(p, HERE);
    assert(!f.collection.recent_type);
    euc_memory_release(&f.memory);
}

static void borrowed_release(void)
{
    Fixture f; fixture(&f, 1);
    EucPointer p = euc_collection_new(&f.collection, &f.integer, HERE);
    euc_collection_retain(p, HERE);
    EucRecordValue value = instance(&f, &f.native);
    NativeFrame *frame = value.data;
    frame->pointer = p; euc_collection_value_retain(value, HERE);
    value.readonly = true;
    euc_collection_value_release(value, HERE);
    assert(frame->pointer == p && p->references == 1);
    euc_collection_release(p, HERE);
    euc_memory_release(&f.memory);
}

static void overlapping_array(void)
{
    Fixture f; fixture(&f, 3);
    EucRecordValue storage = instance(&f, &f.array);
    NativeFrame *first = storage.data;
    NativeFrame *middle = (NativeFrame *)((unsigned char *)storage.data + f.array.stride);
    first->data[0] = 42; middle->data[0] = 84;
    EucRecordType pair = euc_record_array_type(&array_definition, &f.integer, &f.native,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucRecordValue source = storage, target = storage;
    source.type = target.type = &pair;
    target.data = (unsigned char *)storage.data + f.array.stride;
    size_t before = initializations;
    euc_record_value_copy(target, source, HERE);
    NativeFrame *last = (NativeFrame *)((unsigned char *)storage.data + 2 * f.array.stride);
    assert(middle->data[0] == 42 && last->data[0] == 84);
    assert(middle->self == middle && last->self == last && initializations == before);
    euc_memory_release(&f.memory);
}

static void constant_references(void)
{
    Fixture f; fixture(&f, 1);
    EucPointer p = euc_collection_new(&f.collection, &f.integer, HERE);
    euc_collection_retain(p, HERE);
    EucRecordValue value = instance(&f, &f.native);
    NativeFrame *frame = value.data;
    frame->pointer = p; euc_collection_value_retain(value, HERE);
    EucRecordField field = {.name = "saved", .type = &f.native,
        .constant = value.data, .is_constant = true, .location = {LOCATION}};
    EucRecordType record = euc_record_structure_type(&structure_definition, &field, 1, HERE);
    EucRecordValue a = instance(&f, &record);
    EucRecordValue b = euc_record_value_clone(&f.memory, a, HERE);
    euc_collection_value_retain(a, HERE); euc_collection_value_retain(b, HERE);
    assert(p->references == 4);
    euc_collection_value_release(a, HERE); euc_collection_value_release(b, HERE);
    assert(p->references == 2 && frame->pointer == p);
    euc_collection_value_release(value, HERE); assert(p->references == 1);
    euc_collection_release(p, HERE);
    euc_memory_release(&f.memory);
}

static void representation_identity(void)
{
    Fixture f; fixture(&f, 1);
    EucRecordNativeOperations different = operations;
    EucRecordType type = euc_record_native_type(&native_definition, &different,
        sizeof(NativeFrame), _Alignof(NativeFrame), HERE);
    type.environment = f.environment; type.environment_count = 2;
    assert(!euc_record_type_equal(&f.native, &type));
    assert(!euc_record_layout_equal(&f.native, &type));
    static const unsigned char abi = 0;
    EucRecordNativeOperations first = operations;
    first.abi = different.abi = &abi;
    f.native.native = &first;
    assert(euc_record_type_equal(&f.native, &type));
    assert(euc_record_layout_equal(&f.native, &type));
    assert(euc_record_storage_compatible(&f.native, &type));
    assert(!euc_record_metadata_equal(&f.native, &type));
    uint64_t left_argument = 21, right_argument = 22;
    EucRecordConstant left_parameter = {&f.integer, &left_argument};
    EucRecordConstant right_parameter = {&f.integer, &right_argument};
    f.native.parameters = &left_parameter; type.parameters = &right_parameter;
    f.native.parameter_count = type.parameter_count = 1;
    assert(!euc_record_type_equal(&f.native, &type));
    assert(euc_record_layout_equal(&f.native, &type));
    assert(!euc_record_storage_compatible(&f.native, &type));
    right_argument = left_argument;
    assert(euc_record_storage_compatible(&f.native, &type));
    type.alignment *= 2;
    assert(!euc_record_type_equal(&f.native, &type));
    assert(!euc_record_layout_equal(&f.native, &type));
    type.alignment /= 2;
    EucPointer a = euc_collection_new(&f.collection, &f.native, HERE);
    EucPointer b = euc_collection_new(&f.collection, &type, HERE);
    assert(a->type_owner != b->type_owner);
    assert(a->value.type->native == &first && b->value.type->native == &different);
    euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
    euc_collection_release(a, HERE); euc_collection_release(b, HERE);
    f.native.native = &operations;
    type.native = &operations;
    assert(euc_record_type_equal(&f.native, &type) && euc_record_layout_equal(&f.native, &type));
    euc_memory_release(&f.memory);
}

static void variant_components(void)
{
    Fixture f; fixture(&f, 1);
    static const unsigned char family;
    EucRecordField native_field = {.name = "native", .type = &f.native};
    EucRecordType left = euc_record_structure_type(&structure_definition, &native_field, 1, HERE);
    EucRecordType right = euc_record_structure_type(&structure_definition, NULL, 0, HERE);
    int64_t zero = 0, one = 1;
    left.variant_family = right.variant_family = &family;
    left.variant_tag = (EucRecordConstant){&f.integer, &zero};
    right.variant_tag = (EucRecordConstant){&f.integer, &one};
    EucRecordAlternative alternatives[] = {
        {{0, false}, {0, false}, &left, false},
        {{1, false}, {1, false}, &right, false}
    };
    EucRecordType any = euc_record_variant_type(&structure_definition, &family, &f.integer,
        alternatives, 2, 0, true, (EucRecordOrdinal){0, false}, HERE);
    assert(any.contains_native);
    EucRecordValue value = instance(&f, &any);
    EucRecordValue copy = euc_record_value_clone(&f.memory, value, HERE);
    assert(euc_record_value_equal(value, copy, HERE));
    size_t before = copies;
    EucRecordValue empty = instance(&f, &right);
    euc_record_value_copy(value, empty, HERE);
    assert(copies == before && euc_record_variant_tag(value, HERE).magnitude == 1);
    euc_memory_release(&f.memory);
}

static void shared_binding(void)
{
    Fixture f; fixture(&f, 1);
    EucPointer p = euc_collection_new(&f.collection, &f.integer, HERE);
    euc_collection_retain(p, HERE);
    EucRecordValue value = instance(&f, &f.record);
    ((NativeFrame *)euc_record_field_view(value, 0, HERE).data)->pointer = p;
    euc_collection_value_retain(value, HERE);
    EucSharedBinding *binding = euc_shared_binding_adopt(value, &f.record, NULL, HERE);
    EucMemoryScope saved = {0};
    (void)euc_shared_binding_hold(&saved, binding, true, HERE);
    euc_shared_binding_release(binding);
    /* Adoption moved ownership. Dispose only the original physical scope. */
    euc_memory_release(&f.memory);
    assert(p->references == 2);
    euc_memory_release(&saved);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!f.collection.recent_type);
}

typedef struct RelocationFrame {
    int64_t value;
    struct RelocationFrame *alias;
} RelocationFrame;

typedef struct Relocation {
    const RelocationFrame *source;
    RelocationFrame *target;
    struct Relocation *next;
} Relocation;

static size_t completed_copies;

static void relocation_finish(void *state, const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    for (Relocation *entry = state; entry; entry = entry->next)
        for (Relocation *other = state; other; other = other->next)
            if (entry->target->alias == other->source) {
                entry->target->alias = other->target;
                break;
            }
    completed_copies++;
}

static void relocation_copy(EucRecordValue destination, EucRecordValue source,
    EucRecordCopyContext *context, const char *file, size_t line, size_t column)
{
    Relocation *entry = euc_array_value_allocate(&context->scratch, 1, sizeof(*entry), file, line, column);
    *entry = (Relocation){source.data, destination.data, context->state};
    context->state = entry; context->finish = relocation_finish;
    *(RelocationFrame *)destination.data = *(RelocationFrame *)source.data;
}

static void relocation_ready(EucRecordValue value, const char *message,
    const char *file, size_t line, size_t column)
{
    (void)value; (void)message; (void)file; (void)line; (void)column;
}

static bool relocation_equal(EucRecordValue a, EucRecordValue b,
    const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    return ((RelocationFrame *)a.data)->value == ((RelocationFrame *)b.data)->value;
}

static void whole_copy_relocation(void)
{
    static const EucRecordNativeOperations ops = {
        .ready = relocation_ready, .copy = relocation_copy, .equal = relocation_equal
    };
    Fixture f; fixture(&f, 2);
    EucRecordType native = euc_record_native_type(&native_definition, &ops,
        sizeof(RelocationFrame), _Alignof(RelocationFrame), HERE);
    EucRecordType array = euc_record_array_type(&array_definition, &f.integer, &native,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    RelocationFrame original[] = {{21, NULL}, {42, NULL}};
    original[0].alias = &original[1]; original[1].alias = &original[0];
    EucRecordValue source = {.type = &array, .data = original, .initialized = true};
    size_t before = completed_copies;
    EucRecordValue target = euc_record_value_clone(&f.memory, source, HERE);
    RelocationFrame *copy = target.data;
    assert(completed_copies == before + 1);
    assert(copy[0].alias == &copy[1] && copy[1].alias == &copy[0]);
    RelocationFrame external = {84, NULL};
    original[0].alias = &external;
    euc_record_value_copy(target, source, HERE);
    assert(copy[0].alias == &external && copy[1].alias == &copy[0]);
    euc_memory_release(&f.memory);
}

typedef struct RelocationOwnerProbe {
    EucMemoryScope *expected;
    uint64_t *data;
} RelocationOwnerProbe;

static void relocation_owner(void *frame, EucMemoryScope *owner,
    const EucModuleRelocations *map, const char *file, size_t line, size_t column)
{
    RelocationOwnerProbe *probe = frame;
    (void)map;
    assert(owner == probe->expected);
    probe->data = euc_array_value_allocate(owner, 1, sizeof(*probe->data), file, line, column);
    *probe->data = 42;
}

static void copy_relocation_owners(void)
{
    EucMemoryScope first = {0}, second = {0};
    RelocationOwnerProbe a = {.expected = &first}, b = {.expected = &second};
    EucRecordCopyContext context = {.snapshot = true};
    euc_record_module_copy_frame(&context, &a, &first, relocation_owner, HERE);
    euc_record_module_copy_frame(&context, &b, &second, relocation_owner, HERE);
    context.finish(context.state, HERE);
    euc_memory_release(&context.scratch);
    assert(*a.data == 42 && *b.data == 42);
    euc_memory_release(&first);
    assert(*b.data == 42);
    euc_memory_release(&second);
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        direct_copy(); nested_copy(); frozen_environment(); constant_environment();
        empty_array(); pointer_transfer(false); pointer_transfer(true); borrowed_release();
        overlapping_array(); constant_references(); representation_identity();
        variant_components(); shared_binding(); whole_copy_relocation();
        copy_relocation_owners();
        assert(initializations && copies && visits);
        puts("15 native component integration scenarios passed");
        return 0;
    }
    Fixture f; fixture(&f, 1);
    EucRecordValue value = euc_record_value_allocate(&f.memory, &f.record, HERE);
    if (!strcmp(argv[1], "uninitialized")) euc_record_value_ready(value, HERE);
    else if (!strcmp(argv[1], "result")) euc_record_result_ready(value, HERE);
    else if (!strcmp(argv[1], "readonly")) {
        value.readonly = true; euc_record_value_initialize(value, HERE);
    } else if (!strcmp(argv[1], "converter")) euc_record_convert_into(value, value, NULL, HERE);
    else if (!strcmp(argv[1], "machine")) {
        EucRecordField field = {.type = &f.native};
        euc_record_machine_field(&field, 0, (EucRecordOrdinal){0}, (EucRecordOrdinal){0}, false, HERE);
    } else if (!strcmp(argv[1], "layout")) {
        (void)euc_record_native_type(&native_definition, &operations, sizeof(NativeFrame), 3, HERE);
    } else if (!strcmp(argv[1], "operations")) {
        EucRecordNativeOperations incomplete = {0};
        (void)euc_record_native_type(&native_definition, &incomplete, sizeof(NativeFrame), _Alignof(NativeFrame), HERE);
    } else if (!strcmp(argv[1], "maximum")) {
        f.collection.maximum_references = 1;
        EucPointer p = euc_collection_new(&f.collection, &f.integer, HERE);
        euc_collection_retain(p, HERE);
        euc_record_value_initialize(value, HERE);
        ((NativeFrame *)euc_record_field_view(value, 0, HERE).data)->pointer = p;
        euc_collection_value_retain(value, HERE);
    } else return 2;
    return 2;
}
