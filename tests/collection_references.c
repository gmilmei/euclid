#include "collection_runtime.h"
#include <assert.h>

#define HERE "collection-references.euc", 23, 7
#define LOCATION {"collection-references.euc", 3, 5}
static const EucRecordDefinition integer_definition = {EUC_RECORD_INTEGER, "integer", NULL, LOCATION};
static const EucRecordDefinition boolean_definition = {EUC_RECORD_BOOLEAN, "Boolean", NULL, LOCATION};
static const EucRecordDefinition pointer_definition = {EUC_RECORD_POINTER, "pointer", NULL, LOCATION};
static const EucRecordDefinition array_definition = {EUC_RECORD_ARRAY, "array", NULL, LOCATION};
static const EucRecordDefinition record_definition = {EUC_RECORD_STRUCTURE, "record", NULL, LOCATION};

static void collection(EucCollection *value, EucCollectionMode mode, uint64_t maximum)
{
    euc_collection_initialize_control(value, "objects", mode, maximum, HERE);
}

static EucPointer object(EucCollection *value)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    return euc_collection_new(value, &integer, HERE);
}

static EucRecordType pointer_type(EucCollection *value)
{
    return (EucRecordType){.definition = &pointer_definition, .size = sizeof(EucPointer),
        .alignment = _Alignof(EucPointer), .flags = 1, .collection = value->identity,
        .contains_references = value->mode != EUC_COLLECTION_ORDINARY};
}

static void store(EucRecordValue target, EucPointer pointer)
{
    EucRecordValue source = {.type = target.type, .data = &pointer, .initialized = true};
    euc_collection_value_copy(target, source, HERE);
}

static void scalar(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucPointer alias = p; euc_collection_retain(alias, HERE);
    EucPointer binding = euc_collection_bind(&values, p, HERE);
    assert(euc_collection_ref_count(&values, p, HERE) == 3);
    euc_collection_release(binding, HERE); euc_collection_release(alias, HERE);
    assert(euc_collection_ref_count(&values, p, HERE) == 1);
    euc_collection_pointer_replace(&p, p, HERE);
    euc_collection_pointer_replace(&p, NULL, HERE);
    assert(!p && !values.recent_type);
    euc_collection_retain(NULL, HERE); euc_collection_release(NULL, HERE);
}

static void checkable(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_CHECKABLE, UINT64_MAX);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    euc_collection_release(p, HERE);
    assert(values.recent_type && p->references == 0);
    euc_collection_retain(p, HERE);
    EucPointer binding = euc_collection_bind(&values, p, HERE);
    assert(p->references == 2);
    euc_collection_release(binding, HERE);
    euc_collection_free(&values, p, HERE); p = NULL;
    assert(!values.recent_type);
}

static void overlapping_copy(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucRecordType pointer = pointer_type(&values);
    EucPointer a = object(&values), b = object(&values), data[] = {a, b, a};
    euc_collection_retain(a, HERE); euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType pair = euc_record_array_type(&array_definition, &integer, &pointer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    bool flags[] = {true, true, true};
    EucRecordValue source = {.type = &pair, .data = data, .flags = flags};
    EucRecordValue target = {.type = &pair, .data = data + 1, .flags = flags + 1};
    euc_collection_value_copy(target, source, HERE);
    assert(data[0] == a && data[1] == a && data[2] == b && a->references == 2 && b->references == 1);
    euc_collection_value_copy(target, target, HERE);
    EucRecordType triple = euc_record_array_type(&array_definition, &integer, &pointer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){3, false}, HERE);
    euc_collection_value_release((EucRecordValue){.type = &triple, .data = data, .flags = flags}, HERE);
    assert(!data[0] && !data[1] && !data[2] && !flags[0] && !flags[1] && !flags[2] && !values.recent_type);
}

static void shared_copy(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 4);
    EucRecordType pointer = pointer_type(&values);
    EucRecordField fields[] = {{.name = "first", .type = &pointer}, {.name = "second", .type = &pointer}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 2, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue a = euc_record_value_allocate(&memory, &record, HERE);
    EucRecordValue b = euc_record_value_allocate(&memory, &record, HERE);
    EucPointer p = object(&values);
    store(euc_record_field_view(a, 0, HERE), p); store(euc_record_field_view(a, 1, HERE), p);
    euc_collection_value_copy(b, a, HERE);
    assert(p->references == 4);
    euc_collection_value_release(a, HERE); assert(p->references == 2);
    euc_collection_value_release(b, HERE); assert(!values.recent_type);
    euc_memory_release(&memory);
}

static void hash_growth(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucRecordType pointer = pointer_type(&values), integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType array = euc_record_array_type(&array_definition, &integer, &pointer,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){257, false}, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue a = euc_record_value_allocate(&memory, &array, HERE);
    EucRecordValue b = euc_record_value_allocate(&memory, &array, HERE);
    for (size_t i = 1; i <= 257; i++) store(euc_record_element_view(a, (EucRecordOrdinal){i, false}, HERE), object(&values));
    euc_collection_value_copy(b, a, HERE);
    euc_collection_value_release(a, HERE);
    for (size_t i = 1; i <= 257; i++)
        assert(euc_record_pointer_value(euc_record_element_view(b, (EucRecordOrdinal){i, false}, HERE), HERE)->references == 1);
    euc_collection_value_release(b, HERE); assert(!values.recent_type);
    euc_memory_release(&memory);
}

static void parent_release(EucCollectionMode mode)
{
    EucCollection values, parents;
    collection(&values, EUC_COLLECTION_COUNTED, 1); collection(&parents, mode, 1);
    EucRecordType pointer = pointer_type(&values);
    EucPointer parent = euc_collection_new(&parents, &pointer, HERE);
    store(parent->value, object(&values));
    if (mode != EUC_COLLECTION_ORDINARY) euc_collection_retain(parent, HERE);
    if (mode == EUC_COLLECTION_COUNTED) euc_collection_release(parent, HERE);
    else euc_collection_free(&parents, parent, HERE);
    assert(!parents.recent_type && !values.recent_type);
}

static void long_list(void)
{
    EucCollection nodes; collection(&nodes, EUC_COLLECTION_COUNTED, 2);
    EucRecordType pointer = pointer_type(&nodes);
    EucPointer root = NULL;
    for (size_t i = 0; i < 100000; i++) {
        EucPointer next = euc_collection_new(&nodes, &pointer, HERE);
        store(next->value, root); euc_collection_pointer_replace(&root, next, HERE);
    }
    assert(root->type_owner->objects == 100000 && root->references == 1);
    euc_collection_pointer_replace(&root, NULL, HERE);
    assert(!nodes.recent_type);
}

static void cycle(void)
{
    EucCollection nodes; collection(&nodes, EUC_COLLECTION_COUNTED, 2);
    EucRecordType pointer = pointer_type(&nodes);
    EucPointer a = euc_collection_new(&nodes, &pointer, HERE);
    EucPointer b = euc_collection_new(&nodes, &pointer, HERE);
    euc_collection_retain(a, HERE); store(a->value, b); store(b->value, a);
    euc_collection_release(a, HERE);
    assert(a->references == 1 && b->references == 1 && nodes.recent_type->objects == 2);
    store(a->value, NULL); assert(!nodes.recent_type);
}

static void deep_components(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 1);
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false), types[201];
    types[0] = pointer_type(&values);
    for (size_t i = 1; i < 201; i++) types[i] = euc_record_array_type(&array_definition, &integer, &types[i - 1],
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){1, false}, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue value = euc_record_value_allocate(&memory, &types[200], HERE);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    memcpy(value.data, &p, sizeof p); *value.flags = true;
    euc_collection_value_release(value, HERE);
    assert(!values.recent_type && !*value.flags);
    euc_memory_release(&memory);
}

static void variants(void)
{
    static const char family;
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucRecordType pointer = pointer_type(&values), boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordField left_fields[] = {{.name = "common", .type = &pointer}, {.name = "next", .type = &pointer}};
    EucRecordField right_fields[] = {{.name = "common", .type = &pointer}};
    EucRecordType left = euc_record_structure_type(&record_definition, left_fields, 2, HERE);
    EucRecordType right = euc_record_structure_type(&record_definition, right_fields, 1, HERE);
    bool no = false, yes = true;
    left.variant_family = right.variant_family = &family;
    left.variant_tag = (EucRecordConstant){&boolean, &no}; right.variant_tag = (EucRecordConstant){&boolean, &yes};
    EucRecordAlternative alternatives[] = {{{0, false}, {0, false}, &left, false}, {{1, false}, {1, false}, &right, false}};
    EucRecordType any = euc_record_variant_type(&record_definition, &family, &boolean, alternatives, 2, 1, false,
        (EucRecordOrdinal){0, false}, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue value = euc_record_value_allocate(&memory, &any, HERE);
    store(euc_record_field_view(value, 0, HERE), object(&values));
    euc_collection_value_release(value, HERE); assert(!values.recent_type);
    euc_record_scalar_write((EucRecordValue){.type = &boolean,
        .data = (unsigned char *)value.data + any.tag_offset, .flags = value.flags + any.tag_flag},
        (EucRecordOrdinal){1, false}, HERE);
    store(euc_record_field_view(value, 0, HERE), object(&values));
    EucPointer poison = (EucPointer)(uintptr_t)1;
    memcpy((unsigned char *)value.data + left_fields[1].offset, &poison, sizeof poison);
    value.flags[left_fields[1].flag_offset] = true;
    euc_collection_value_release(value, HERE); assert(!values.recent_type);
    euc_memory_release(&memory);
}

static void variant_constants(void)
{
    static const char family;
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer a = object(&values), b = object(&values);
    euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
    EucRecordType pointer = pointer_type(&values), boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordField left_fields[] = {{.name = "constant", .type = &pointer, .constant = &a, .is_constant = true}};
    EucRecordField right_fields[] = {{.name = "constant", .type = &pointer, .constant = &b, .is_constant = true}};
    EucRecordType left = euc_record_structure_type(&record_definition, left_fields, 1, HERE);
    EucRecordType right = euc_record_structure_type(&record_definition, right_fields, 1, HERE);
    bool no = false, yes = true;
    left.variant_family = right.variant_family = &family;
    left.variant_tag = (EucRecordConstant){&boolean, &no}; right.variant_tag = (EucRecordConstant){&boolean, &yes};
    EucRecordAlternative alternatives[] = {{{0, false}, {0, false}, &left, false}, {{1, false}, {1, false}, &right, false}};
    EucRecordType any = euc_record_variant_type(&record_definition, &family, &boolean, alternatives, 2, 0, false,
        (EucRecordOrdinal){0, false}, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue value = euc_record_value_allocate(&memory, &any, HERE);
    char storage = 0;
    euc_collection_value_copy(value, (EucRecordValue){.type = &left, .data = &storage, .initialized = true}, HERE);
    assert(a->references == 2 && b->references == 1);
    euc_collection_value_copy(value, (EucRecordValue){.type = &right, .data = &storage, .initialized = true}, HERE);
    assert(a->references == 1 && b->references == 2);
    euc_collection_value_release(value, HERE);
    assert(a->references == 1 && b->references == 1);
    euc_collection_release(a, HERE); euc_collection_release(b, HERE);
    assert(!values.recent_type); euc_memory_release(&memory);
}

static EucPointer default_pointer;

static void pointer_default(EucRecordValue value, const char *file, size_t line, size_t column)
{
    euc_record_pointer_write(value, default_pointer, file, line, column);
}

static void initializers_and_constants(void)
{
    EucCollection values, parents;
    collection(&values, EUC_COLLECTION_COUNTED, 4); collection(&parents, EUC_COLLECTION_ORDINARY, 0);
    EucRecordType pointer = pointer_type(&values);
    default_pointer = object(&values); euc_collection_retain(default_pointer, HERE);
    pointer.initialize = pointer_default;
    EucPointer initialized = euc_collection_new(&parents, &pointer, HERE);
    assert(default_pointer->references == 2);
    euc_collection_free(&parents, initialized, HERE); assert(default_pointer->references == 1);
    pointer.initialize = NULL;
    EucRecordField fields[] = {{.name = "constant", .type = &pointer, .constant = &default_pointer, .is_constant = true}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 1, HERE);
    assert(record.contains_references);
    EucPointer a = euc_collection_new(&parents, &record, HERE), b = euc_collection_new(&parents, &record, HERE);
    assert(default_pointer->references == 3 && a->type_owner == b->type_owner);
    euc_collection_free(&parents, a, HERE); assert(default_pointer->references == 2);
    euc_collection_free(&parents, b, HERE); assert(default_pointer->references == 1);
    euc_collection_pointer_replace(&default_pointer, NULL, HERE);
    assert(!values.recent_type && !parents.recent_type);
}

static void construction_adoption(void)
{
    EucCollection values, parents;
    collection(&values, EUC_COLLECTION_COUNTED, 2); collection(&parents, EUC_COLLECTION_ORDINARY, 0);
    default_pointer = object(&values); euc_collection_retain(default_pointer, HERE);
    EucRecordType pointer = pointer_type(&values); pointer.initialize = pointer_default;
    EucPointer raw = euc_collection_new_uninitialized(&parents, &pointer, HERE);
    assert(!*raw->value.flags && default_pointer->references == 1);
    euc_record_value_initialize(raw->value, HERE);
    assert(*raw->value.flags && default_pointer->references == 1);
    euc_collection_value_retain(raw->value, HERE); assert(default_pointer->references == 2);
    euc_collection_free(&parents, raw, HERE); assert(default_pointer->references == 1);
    euc_collection_pointer_replace(&default_pointer, NULL, HERE);
    assert(!parents.recent_type && !values.recent_type);
}

static void native_pointer_cells(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucPointer target = (EucPointer)(uintptr_t)1; bool initialized = false;
    EucRecordType type = pointer_type(&values);
    EucRecordValue cell = {.type = &type, .data = &target, .flags = &initialized};
    euc_collection_pointer_store(cell, p, NULL, HERE);
    assert(initialized && target == p && p->references == 2);
    euc_collection_pointer_store(cell, p, NULL, HERE); assert(p->references == 2);
    EucPointer result = p; euc_collection_retain(result, HERE);
    euc_collection_pointer_store(cell, result, &result, HERE);
    assert(!result && target == p && p->references == 2);
    euc_collection_value_release(cell, HERE); assert(!target && p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void native_pointer_move(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 1);
    EucPointer result = object(&values); euc_collection_retain(result, HERE);
    EucPointer target = NULL;
    euc_collection_pointer_store((EucRecordValue){.data = &target, .initialized = true}, result, &result, HERE);
    assert(!result && target->references == 1);
    euc_collection_pointer_replace(&target, NULL, HERE); assert(!values.recent_type);
}

static void untracked_dangling(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_ORDINARY, 0);
    EucRecordType pointer = pointer_type(&values);
    EucPointer p = object(&values), alias = p; euc_collection_free(&values, p, HERE);
    euc_collection_value_release((EucRecordValue){.type = &pointer, .data = &alias, .initialized = true}, HERE);
    assert(!values.recent_type);
}

/* Moves validate the final ownership balance, including projected results. */
static void aggregate_moves(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 1);
    EucRecordType pointer = pointer_type(&values);
    EucRecordField fields[] = {{.name = "first", .type = &pointer}, {.name = "second", .type = &pointer}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 2, HERE);
    EucMemoryScope memory = {0};
    EucRecordValue source = euc_record_value_allocate(&memory, &record, HERE);
    EucRecordValue target = euc_record_value_allocate(&memory, &record, HERE);
    EucPointer a = object(&values), b = object(&values);
    store(euc_record_field_view(source, 0, HERE), a);
    store(euc_record_field_view(source, 1, HERE), b);
    euc_collection_value_transfer(target, source, &source, HERE);
    assert(a->references == 1 && b->references == 1);
    EucPointer projected = NULL; bool ready = false;
    EucRecordValue destination = {.type = &pointer, .data = &projected, .flags = &ready};
    euc_collection_value_transfer(destination, euc_record_field_view(target, 0, HERE), &target, HERE);
    assert(projected == a && ready && a->references == 1);
    euc_collection_value_release(destination, HERE);
    assert(!values.recent_type);
    euc_memory_release(&memory);
}

static void shared_binding_lifetime(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = euc_shared_binding_create(HERE);
    euc_collection_pointer_store((EucRecordValue){.data = &binding->value, .initialized = true}, p, NULL, HERE);
    EucMemoryScope context = {0};
    EucSharedBindingHold *hold = euc_shared_binding_hold_pointer(&context, &binding->value, true, HERE);
    euc_shared_binding_release(binding);
    assert(hold->binding->value == p && p->references == 2);
    euc_memory_release(&context);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static void shared_binding_transfer(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = euc_shared_binding_create(HERE);
    euc_collection_pointer_store((EucRecordValue){.data = &binding->value, .initialized = true}, p, NULL, HERE);
    EucMemoryScope context = {0}, borrowed = {0};
    EucSharedBindingHold *hold = euc_shared_binding_hold_pointer(&context, &binding->value, true, HERE);
    (void)euc_shared_binding_hold_pointer(&borrowed, &binding->value, false, HERE);
    euc_shared_binding_release(binding);
    EucReferenceTransfer transfer = {0};
    euc_collection_reference_change(&transfer, p, true, HERE);
    euc_shared_binding_transfer(hold, &transfer, false, HERE);
    euc_collection_reference_validate(&transfer, HERE);
    EucPointer result = p;
    euc_memory_release(&borrowed);
    euc_collection_reference_commit(&transfer, HERE);
    assert(p->references == 2 && !hold->owner);
    euc_memory_release(&context);
    assert(p->references == 2);
    euc_collection_release(result, HERE); euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static EucSharedBinding *shared_aggregate_value(EucCollection *values, EucPointer pointer)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType element = pointer_type(values);
    EucRecordType type = euc_record_array_type(&array_definition, &integer, &element,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, HERE);
    EucPointer data[] = {pointer, NULL};
    euc_collection_retain(pointer, HERE);
    return euc_shared_binding_adopt((EucRecordValue){.type = &type, .data = data, .initialized = true}, &element, NULL, HERE);
}

static EucSharedBinding *shared_static_matrix(bool empty)
{
    EucRecordType integer = euc_record_scalar_type(&integer_definition, false);
    EucRecordType boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordType row = euc_record_array_type(&array_definition, &integer, &boolean,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){1, false}, HERE);
    EucRecordType matrix = euc_record_array_type(&array_definition, &integer, &row,
        (EucRecordOrdinal){1, false}, (EucRecordOrdinal){empty ? 0 : 1, false}, HERE);
    bool data = true;
    return euc_shared_binding_adopt((EucRecordValue){.type = &matrix, .data = &data,
        .initialized = true}, NULL, NULL, HERE);
}

static void shared_static_metadata(void)
{
    for (int empty = 0; empty < 2; empty++) {
        EucSharedBinding *binding = shared_static_matrix(empty != 0);
        EucSharedAggregate *aggregate = binding->aggregate;
        const EucRecordType *leaf = aggregate->declared_type;
        assert(leaf == aggregate->value.type->element->element);
        assert(leaf->owner == &aggregate->memory && leaf->definition == &boolean_definition);
        assert(!aggregate->payload_type);
        if (!empty)
            assert(euc_record_scalar_read((EucRecordValue){.type = leaf, .data = aggregate->value.data,
                .initialized = true}, HERE).magnitude == 1);
        euc_shared_binding_release(binding);
    }
}

static void shared_aggregate_binding(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = shared_aggregate_value(&values, p);
    EucMemoryScope first = {0}, second = {0};
    EucSharedBindingHold *a = euc_shared_binding_hold(&first, binding, true, HERE);
    EucSharedBindingHold *b = euc_shared_binding_hold(&second, binding, false, HERE);
    euc_shared_binding_release(binding);
    EucRecordValue saved = a->binding->aggregate->value;
    assert(saved.type->length == 2 && saved.initialized && saved.readonly);
    assert(((EucPointer *)saved.data)[0] == p && !((EucPointer *)saved.data)[1]);
    EucReferenceTransfer transfer = {0};
    euc_shared_binding_transfer(b, &transfer, true, HERE);
    euc_shared_binding_transfer(a, &transfer, false, HERE);
    euc_collection_reference_commit(&transfer, HERE);
    assert(p->references == 2);
    euc_memory_release(&first);
    euc_shared_binding_transfer(b, &transfer, false, HERE);
    euc_collection_reference_change(&transfer, p, true, HERE);
    euc_collection_reference_validate(&transfer, HERE);
    EucPointer result = p;
    euc_collection_reference_commit(&transfer, HERE);
    euc_memory_release(&second);
    assert(p->references == 2);
    euc_collection_release(result, HERE); euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

/* Projections share language ownership, even through long binding chains. */
static void shared_aggregate_projection(size_t depth)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *root = shared_aggregate_value(&values, p);
    for (size_t i = 0; i < depth; ++i) {
        EucSharedBinding *next = euc_shared_binding_project(
            root->aggregate->value, root, NULL, NULL, HERE);
        euc_shared_binding_release(root);
        root = next;
        assert(p->references == 2);
    }
    EucMemoryScope first = {0}, second = {0};
    (void)euc_shared_binding_hold(&first, root, true, HERE);
    (void)euc_shared_binding_hold(&second, root, true, HERE);
    euc_shared_binding_release(root);
    euc_memory_release(&first);
    assert(p->references == 2);
    euc_memory_release(&second);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static void shared_record_projection(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values);
    euc_collection_retain(p, HERE);
    euc_collection_retain(p, HERE);
    euc_collection_retain(p, HERE);
    EucRecordType pointer = pointer_type(&values);
    EucRecordField fields[] = {{.name = "left", .type = &pointer}, {.name = "right", .type = &pointer}};
    EucRecordType record = euc_record_structure_type(&record_definition, fields, 2, HERE);
    EucPointer data[] = {p, p};
    EucSharedBinding *parent = euc_shared_binding_adopt(
        (EucRecordValue){.type = &record, .data = data, .initialized = true}, NULL, NULL, HERE);
    EucSharedBinding *child = euc_shared_binding_project(
        euc_record_field_view(parent->aggregate->value, 0, HERE), parent, NULL, NULL, HERE);
    euc_shared_binding_release(parent);
    assert(p->references == 3);
    euc_collection_release(p, HERE);
    assert(*(EucPointer *)child->aggregate->value.data == p && child->value == p && p->references == 2);
    EucMemoryScope saved = {0};
    EucSharedBindingHold *hold = euc_shared_binding_hold_pointer(&saved, &child->value, true, HERE);
    euc_shared_binding_release(child);
    assert(hold->binding->value == p && p->references == 2);
    euc_memory_release(&saved);
    assert(!values.recent_type);
}

static void shared_pointer_projection_chain(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *root = shared_aggregate_value(&values, p);
    EucRecordValue view = euc_record_element_view(root->aggregate->value, (EucRecordOrdinal){1, false}, HERE);
    for (size_t i = 0; i < 20000; ++i) {
        EucSharedBinding *next = euc_shared_binding_project(view, root, NULL, NULL, HERE);
        euc_shared_binding_release(root);
        root = next; view = root->aggregate->value;
        assert(root->value == p && p->references == 2);
    }
    euc_shared_binding_release(root);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static EucSharedBinding *shared_variant_value(EucCollection *values, EucPointer pointer)
{
    static const unsigned char family = 0;
    EucRecordType boolean = euc_record_scalar_type(&boolean_definition, false);
    EucRecordType element = pointer_type(values);
    EucRecordField fields[] = {{.name = "data", .type = &element}};
    EucRecordType left = euc_record_structure_type(&record_definition, fields, 1, HERE);
    EucRecordType right = left;
    bool no = false, yes = true;
    left.variant_family = right.variant_family = &family;
    left.variant_tag = (EucRecordConstant){&boolean, &no};
    right.variant_tag = (EucRecordConstant){&boolean, &yes};
    EucRecordAlternative alternatives[] = {{{0, false}, {0, false}, &left, false}, {{1, false}, {1, false}, &right, false}};
    EucRecordType any = euc_record_variant_type(&record_definition, &family, &boolean, alternatives, 2, 1, false,
        (EucRecordOrdinal){0, false}, HERE);
    euc_collection_retain(pointer, HERE);
    return euc_shared_binding_adopt((EucRecordValue){.type = &left, .data = &pointer, .initialized = true}, &any, &left, HERE);
}

static void shared_binding_type_profiles(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = shared_variant_value(&values, p);
    EucSharedAggregate *aggregate = binding->aggregate;
    assert(aggregate->declared_type->alternative_count == 2);
    assert(aggregate->payload_type == aggregate->value.type);
    assert(!aggregate->payload_type->alternative_count);
    assert(euc_record_variant_tag(aggregate->value, HERE).magnitude == 0);
    assert(p->references == 2);
    euc_shared_binding_release(binding);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

/* Native module frames use the same logical owners as scalar and aggregate
 * bindings. The callback contributes the complete value to one transaction. */
typedef struct SharedModuleFrame {
    EucPointer data;
    EucSharedBindingHold *left, *right;
} SharedModuleFrame;

static void shared_module_references(void *storage, EucReferenceTransfer *changes)
{
    SharedModuleFrame *frame = storage;
    euc_collection_reference_change(changes, frame->data, false, HERE);
    euc_shared_binding_transfer(frame->left, changes, false, HERE);
    euc_shared_binding_transfer(frame->right, changes, false, HERE);
}

static EucSharedBinding *shared_module(EucPointer data)
{
    EucSharedBinding *binding = euc_shared_module_create(sizeof(SharedModuleFrame),
        _Alignof(SharedModuleFrame), shared_module_references, HERE);
    SharedModuleFrame *frame = binding->module->frame;
    frame->data = data;
    euc_collection_retain(data, HERE);
    return binding;
}

static void shared_native_array_contexts(void *storage, EucReferenceTransfer *changes)
{
    SharedModuleFrame *frame = storage;
    euc_shared_binding_transfer(frame->left, changes, false, HERE);
}

static void shared_native_array_lifetime(bool empty)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = euc_shared_native_array_create(empty ? 0 : 2,
        sizeof(SharedModuleFrame), _Alignof(SharedModuleFrame), shared_module_references, shared_native_array_contexts, HERE);
    SharedModuleFrame *frames = binding->aggregate->value.data;
    if (!empty) { frames[1].data = p; euc_collection_retain(p, HERE); }
    EucSharedBinding *seed = shared_module(p);
    frames[0].left = euc_shared_binding_hold(&binding->aggregate->memory, seed, true, HERE);
    euc_shared_binding_release(seed);
    EucMemoryScope scope = {0};
    EucSharedBindingHold *copy = euc_shared_binding_hold(&scope, binding, true, HERE);
    euc_shared_binding_release(binding);
    assert(p->references == (empty ? 2 : 3));
    EucReferenceTransfer changes = {0};
    euc_shared_binding_transfer(copy, &changes, false, HERE);
    euc_collection_reference_commit(&changes, HERE);
    assert(p->references == 1);
    assert(frames[0].left && !frames[0].left->owner);
    euc_memory_release(&scope);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_native_array_chain(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = shared_module(p);
    for (size_t i = 0; i < 10000; i++) {
        EucSharedBinding *next = euc_shared_native_array_create(1, sizeof(SharedModuleFrame),
            _Alignof(SharedModuleFrame), shared_module_references, shared_native_array_contexts, HERE);
        SharedModuleFrame *frame = next->aggregate->value.data;
        frame->left = euc_shared_binding_hold(&next->aggregate->memory, binding, true, HERE);
        euc_shared_binding_release(binding); binding = next;
    }
    euc_shared_binding_release(binding);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_module_lifetime(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = shared_module(p);
    EucMemoryScope first = {0}, second = {0};
    (void)euc_shared_binding_hold(&first, binding, true, HERE);
    (void)euc_shared_binding_hold(&second, binding, true, HERE);
    euc_shared_binding_release(binding);
    euc_memory_release(&first);
    assert(p->references == 2);
    euc_memory_release(&second);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_module_net_transfer(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *binding = shared_module(p);
    EucMemoryScope scope = {0};
    EucSharedBindingHold *hold = euc_shared_binding_hold(&scope, binding, true, HERE);
    euc_shared_binding_release(binding);
    EucReferenceTransfer changes = {0};
    euc_shared_binding_transfer(hold, &changes, false, HERE);
    /* The pending callback pins its frame even if all physical views vanish. */
    euc_memory_release(&scope);
    euc_collection_reference_change(&changes, p, true, HERE);
    euc_collection_reference_validate(&changes, HERE);
    assert(!changes.bindings && p->references == 2);
    euc_collection_reference_validate(&changes, HERE); /* Idempotent. */
    euc_collection_reference_commit(&changes, HERE);
    assert(p->references == 2);
    euc_collection_release(p, HERE); euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static void shared_module_diamond(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *leaf = shared_module(p), *root = shared_module(NULL);
    SharedModuleFrame *frame = root->module->frame;
    frame->left = euc_shared_binding_hold(&root->module->memory, leaf, true, HERE);
    frame->right = euc_shared_binding_hold(&root->module->memory, leaf, true, HERE);
    euc_shared_binding_release(leaf);
    assert(p->references == 2);
    euc_shared_binding_release(root);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_module_deep_graph(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *root = shared_module(p);
    for (size_t i = 0; i < 100000; i++) {
        EucSharedBinding *parent = shared_module(NULL);
        SharedModuleFrame *frame = parent->module->frame;
        frame->left = euc_shared_binding_hold(&parent->module->memory, root, true, HERE);
        euc_shared_binding_release(root); root = parent;
    }
    euc_shared_binding_release(root);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static EucSharedBinding *context_value(EucSharedBinding *seed, EucPointer pointer, bool empty)
{
    EucRecordType address = euc_shared_binding_type();
    EucRecordConstant environment[] = {{&address, &seed}, {&address, &seed}};
    EucRecordType link = pointer ? pointer_type(pointer->collection) : euc_record_scalar_type(&integer_definition, false);
    EucRecordField field = {.name = "data", .type = &link};
    EucRecordType record = euc_record_structure_type(&record_definition, &field, pointer != NULL, HERE);
    record.environment = environment; record.environment_count = 2;
    EucRecordType array = {.definition = &array_definition, .element = &record, .alignment = record.alignment};
    if (!empty) euc_collection_retain(pointer, HERE);
    return euc_shared_binding_adopt((EucRecordValue){.type = empty ? &array : &record,
        .data = &pointer, .initialized = true}, NULL, NULL, HERE);
}

static EucSharedBinding *context_seed(EucPointer pointer)
{
    EucSharedBinding *seed = euc_shared_binding_create(HERE);
    seed->value = pointer; euc_collection_retain(pointer, HERE);
    return seed;
}

static void shared_initializer_context(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *seed = context_seed(p), *record = context_value(seed, p, false);
    euc_shared_binding_release(seed);
    assert(record->aggregate->declared_type == record->aggregate->value.type);
    assert(p->references == 3);
    euc_shared_binding_release(record);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_initializer_context_transfer(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *seed = context_seed(p), *record = context_value(seed, p, false);
    EucMemoryScope scope = {0};
    EucSharedBindingHold *hold = euc_shared_binding_hold(&scope, record, true, HERE);
    euc_shared_binding_release(seed); euc_shared_binding_release(record);
    EucReferenceTransfer changes = {0};
    euc_shared_binding_transfer(hold, &changes, false, HERE);
    euc_memory_release(&scope);
    euc_collection_reference_change(&changes, p, true, HERE);
    euc_collection_reference_commit(&changes, HERE);
    assert(p->references == 2);
    euc_collection_release(p, HERE); euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

static void shared_empty_initializer_context(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *seed = context_seed(p), *array = context_value(seed, NULL, true);
    assert(array->aggregate->declared_type == array->aggregate->value.type->element);
    euc_shared_binding_release(seed);
    assert(p->references == 2);
    euc_shared_binding_release(array);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void shared_initializer_context_chain(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *root = context_seed(p);
    for (size_t i = 0; i < 20000; i++) {
        EucSharedBinding *next = context_value(root, NULL, false);
        euc_shared_binding_release(root); root = next;
    }
    assert(p->references == 2);
    euc_shared_binding_release(root);
    assert(p->references == 1);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void returned_context_copy(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 2);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *seed = context_seed(p);
    EucRecordType address = euc_shared_binding_type();
    EucRecordConstant environment = {&address, &seed};
    EucRecordType record = euc_record_structure_type(&record_definition, NULL, 0, HERE);
    record.environment = &environment; record.environment_count = 1;
    EucMemoryScope returned = {0}, saved = {0};
    EucRecordType *type = (EucRecordType *)euc_record_type_capture(&returned, &record, HERE);
    EucSharedBindingHold *first = euc_record_context_hold(&returned, type, HERE);
    type->result_context = first;
    euc_shared_binding_release(seed);
    const EucRecordType *copy = euc_record_type_capture(&saved, type, HERE);
    assert(!copy->result_context);
    EucSharedBindingHold *second = euc_record_context_hold(&saved, copy, HERE);
    EucReferenceTransfer changes = {0};
    euc_shared_binding_transfer(first, &changes, false, HERE);
    euc_collection_reference_commit(&changes, HERE);
    euc_memory_release(&returned);
    assert(p->references == 2);
    euc_shared_binding_transfer(second, &changes, false, HERE);
    euc_collection_reference_commit(&changes, HERE);
    assert(p->references == 1);
    euc_memory_release(&saved);
    euc_collection_release(p, HERE); assert(!values.recent_type);
}

static void returned_context_projection(void)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 3);
    EucPointer p = object(&values); euc_collection_retain(p, HERE);
    EucSharedBinding *seed = context_seed(p);
    EucRecordType address = euc_shared_binding_type(), link = pointer_type(&values);
    EucRecordConstant environment = {&address, &seed};
    EucRecordField field = {.name = "data", .type = &link};
    EucRecordType record = euc_record_structure_type(&record_definition, &field, 1, HERE);
    record.environment = &environment; record.environment_count = 1;
    EucMemoryScope scope = {0};
    EucSharedBindingHold *context = euc_record_context_hold(&scope, &record, HERE);
    euc_shared_binding_release(seed);
    euc_collection_retain(p, HERE); /* The result owns its payload field. */
    EucReferenceTransfer changes = {0};
    euc_collection_value_references(&changes,
        (EucRecordValue){.type = &record, .data = &p, .initialized = true}, false, false, HERE);
    euc_shared_binding_transfer(context, &changes, false, HERE);
    euc_memory_release(&scope);
    euc_collection_reference_change(&changes, p, true, HERE);
    EucPointer result = p;
    euc_collection_reference_commit(&changes, HERE);
    assert(p->references == 2);
    euc_collection_release(result, HERE); euc_collection_release(p, HERE);
    assert(!values.recent_type);
}

/* Replacing a self-reference can retire the borrowed destination and its
 * type graph. Counts must be visible while checks still use that view. */
static void transfer_check_lifetime(unsigned mode)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, UINT64_MAX);
    EucRecordType pointer = pointer_type(&values);
    EucRecordField field = {.name = "link", .type = &pointer};
    EucRecordType record = euc_record_structure_type(&record_definition, &field, 1, HERE);
    EucPointer self = euc_collection_new_uninitialized(&values, &record, HERE);
    EucRecordValue target = self->value;
    euc_collection_pointer_store(euc_record_field_view(target, 0, HERE), self, NULL, HERE);
    EucPointer nil = NULL;
    EucRecordValue source = {.type = &record, .data = &nil, .initialized = true};
    if (!mode) euc_collection_value_transfer(target, source, NULL, HERE);
    else {
        EucReferenceTransfer transfer = {0};
        bool outer = mode == 2 ? euc_collection_reference_commit_guarded(&transfer, HERE) : false;
        euc_collection_value_references(&transfer, source, true, false, HERE);
        euc_collection_value_references(&transfer, target, false, false, HERE);
        euc_collection_reference_validate(&transfer, HERE);
        euc_record_value_copy_mode(target, source, false, HERE);
        bool guarded = euc_collection_reference_commit_guarded(&transfer, HERE);
        assert(values.recent_type && self->references == 0);
        assert(euc_collection_releases()->draining);
        euc_record_value_check(target, HERE);
        euc_collection_reference_guard_end(guarded, HERE);
        if (mode == 2) {
            assert(values.recent_type && euc_collection_releases()->draining);
            euc_collection_reference_guard_end(outer, HERE);
        }
    }
    assert(!values.recent_type && !euc_collection_releases()->draining);
}

static void scoped_reference_transfers(void)
{
    EucCollection values, other;
    collection(&values, EUC_COLLECTION_COUNTED, 1);
    collection(&other, EUC_COLLECTION_COUNTED, 1);
    EucPointer p = object(&values);
    euc_collection_retain(p, HERE);
    EucReferenceTransfer transfer = {.unchecked = true};
    for (unsigned i = 0; i < 2; i++) {
        euc_collection_reference_change(&transfer, p, true, HERE);
        euc_collection_reference_commit(&transfer, HERE);
        assert(transfer.unchecked && !transfer.count && !transfer.entries);
    }
    assert(p->references == 3);
    transfer.unchecked = false;
    euc_collection_reference_change(&transfer, p, false, HERE);
    euc_collection_reference_commit(&transfer, HERE);
    assert(p->references == 2);
    euc_collection_reference_change(&transfer, p, true, HERE);
    euc_collection_reference_change(&transfer, p, false, HERE);
    euc_collection_reference_commit(&transfer, HERE);
    assert(p->references == 2);

    EucRecordType pointer = pointer_type(&values);
    EucPointer alias = NULL;
    bool initialized = false;
    EucRecordValue target = {.type = &pointer, .data = &alias, .flags = &initialized};
    euc_collection_pointer_store_checked(target, p, NULL, false, HERE);
    euc_collection_pointer_store_checked(target, p, NULL, true, HERE);
    assert(p->references == 3 && alias == p && initialized);
    euc_collection_pointer_store_checked(target, NULL, NULL, true, HERE);
    assert(p->references == 2 && !alias);

    EucRecordType foreign = pointer_type(&other);
    EucRecordValue source = {.type = &foreign, .data = &p, .initialized = true};
    euc_collection_value_retain_checked(source, false, HERE);
    assert(p->references == 3);
    /* Release through the actual owner even when the unchecked descriptor
     * names another collection. Keep the source cell intact. */
    euc_collection_release(p, HERE);
    EucSharedBinding *binding = euc_collection_context_create(HERE);
    euc_collection_context_bind_checked(binding, &values, p, NULL, false, HERE);
    assert(p->references == 3);
    euc_shared_binding_release(binding);
    euc_collection_release(p, HERE);
    assert(p->references == 1);
    euc_collection_release(p, HERE);
    assert(!values.recent_type && !other.recent_type);
}

/* Completing another family's profile preserves closed captures, shares
 * cached concrete types, and survives retirement of the declaration scope. */
static unsigned contract_evaluations;

static void completed_profile_contract(const EucRecordType *object,
    const size_t *completed, size_t count, const char *file, size_t line, size_t column)
{
    (void)file; (void)line; (void)column;
    const EucRecordType *profile = object->collection_arguments;
    size_t index = euc_record_profile_index(profile, 0, "capture:second");
    assert(index != SIZE_MAX);
    assert(euc_record_signed_value_checked(euc_record_prototype_view(profile, index, HERE), true, HERE) == 17);
    if (!euc_collection_condition_done(completed, count, 71)) contract_evaluations++;
}

static void completed_collection_profile(bool keyed)
{
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, UINT64_MAX);
    EucMemoryScope scope = {0};
    EucRecordType word = euc_record_scalar_type(&integer_definition, false);
    int64_t first = 9, second = 17;
    EucRecordConstant inputs[] = {{&word, &first}, {&word, &first}, {&word, &second}, {&word, &second}};
    EucRecordField domains[] = {{.name = "capture:first", .type = &word}, {.name = "capture:second", .type = &word}};
    EucRecordType definition = {.definition = &record_definition, .alignment = 1,
        .environment = inputs, .environment_count = 4, .fields = domains, .field_count = 2};
    euc_collection_define(&values, &scope, &definition, HERE);
    euc_collection_require_domain(&values, 0, &word, HERE);
    EucRecordConstant arguments[] = {{&word, &first}, {&word, &first}};
    EucRecordType profile = {.definition = &record_definition, .alignment = 1,
        .environment = arguments, .environment_count = 2, .argument_count = 1,
        .fields = keyed ? domains : NULL, .field_count = keyed ? 1 : 0};
    EucRecordType payload = word; payload.collection_arguments = &profile;
    contract_evaluations = 0;
    values.validate = completed_profile_contract;
    const size_t completed[] = {71};
    assert(euc_collection_condition_done(completed, 1, 71));
    assert(!euc_collection_condition_done(completed, 1, 72));
    assert(!euc_collection_condition_done(NULL, 0, 71));
    EucPointer a = euc_collection_new_uninitialized_contract(&values, &payload, completed, 1, HERE);
    EucPointer b = euc_collection_new(&values, &payload, HERE);
    assert(contract_evaluations == (EUC_CHECKS ? 1u : 0u));
    euc_collection_retain(a, HERE); euc_collection_retain(b, HERE);
    assert(a->type_owner == b->type_owner);
    const EucRecordType *saved = a->value.type->collection_arguments;
    assert(saved->argument_count == (keyed ? 2 : 3));
    size_t index = euc_record_profile_index(saved, 0, "capture:second");
    assert(index == (keyed ? 1 : 2) && euc_record_profile_index(saved, 1, "absent") == SIZE_MAX);
    assert(euc_record_profile_index(saved, 1, NULL) == 1);
    values.definition = NULL;
    euc_memory_release(&scope);
    first = second = 99;
    assert(euc_record_signed_value_checked(euc_record_prototype_view(saved, index, HERE), true, HERE) == 17);
    assert(euc_record_signed_value_checked(euc_record_prototype_view(saved, 0, HERE), true, HERE) == 9);
    euc_collection_release(a, HERE); euc_collection_release(b, HERE);
    assert(!values.recent_type);
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        shared_native_array_lifetime(false); shared_native_array_lifetime(true); shared_native_array_chain();
        scalar(); checkable(); overlapping_copy(); shared_copy(); hash_growth();
        parent_release(EUC_COLLECTION_ORDINARY); parent_release(EUC_COLLECTION_COUNTED);
        parent_release(EUC_COLLECTION_CHECKABLE); long_list(); cycle(); deep_components(); variants(); untracked_dangling(); initializers_and_constants(); variant_constants(); native_pointer_cells(); native_pointer_move(); construction_adoption(); aggregate_moves();
        shared_binding_lifetime(); shared_binding_transfer(); shared_aggregate_binding(); shared_binding_type_profiles();
        shared_aggregate_projection(1); shared_aggregate_projection(20000); shared_record_projection(); shared_pointer_projection_chain();
        shared_module_lifetime(); shared_module_net_transfer(); shared_module_diamond(); shared_module_deep_graph();
        shared_static_metadata(); completed_collection_profile(false); completed_collection_profile(true);
        shared_initializer_context(); shared_initializer_context_transfer(); shared_empty_initializer_context(); shared_initializer_context_chain();
        returned_context_copy(); returned_context_projection();
        transfer_check_lifetime(0); transfer_check_lifetime(1); transfer_check_lifetime(2);
        scoped_reference_transfers();
        puts("47 collection reference integration scenarios passed"); return 0;
    }
    EucCollection values; collection(&values, EUC_COLLECTION_COUNTED, 1);
    EucPointer p = object(&values);
    if (!strcmp(argv[1], "underflow")) euc_collection_release(p, HERE);
    if (!strcmp(argv[1], "zero")) values.maximum_references = 0;
    euc_collection_retain(p, HERE);
    if (!strcmp(argv[1], "dead-binding")) {
        EucMemoryScope scope = {0};
        EucSharedBinding *binding = euc_shared_binding_create(HERE);
        (void)euc_shared_binding_hold(&scope, binding, false, HERE);
        euc_shared_binding_release(binding);
        (void)euc_shared_binding_hold(&scope, binding, true, HERE);
    } else if (!strcmp(argv[1], "maximum") || !strcmp(argv[1], "zero")) euc_collection_retain(p, HERE);
    else if (!strcmp(argv[1], "unchecked-overflow")) {
        p->references = UINT64_MAX;
        euc_collection_retain_checked(p, false, HERE);
    } else if (!strcmp(argv[1], "transfer-overflow") || !strcmp(argv[1], "transfer-underflow")) {
        EucReferenceTransfer transfer = {.unchecked = true};
        bool add = !strcmp(argv[1], "transfer-overflow");
        if (add) p->references = UINT64_MAX;
        euc_collection_reference_change(&transfer, p, add, HERE);
        if (!add) euc_collection_reference_change(&transfer, p, false, HERE);
        euc_collection_reference_commit(&transfer, HERE);
    }
    else if (!strcmp(argv[1], "overflow")) {
        values.maximum_references = UINT64_MAX; p->references = UINT64_MAX; euc_collection_retain(p, HERE);
    } else if (!strcmp(argv[1], "counted-free")) euc_collection_free(&values, p, HERE);
    else if (!strcmp(argv[1], "ordinary-query")) {
        values.mode = EUC_COLLECTION_ORDINARY; (void)euc_collection_ref_count(&values, p, HERE);
    } else if (!strcmp(argv[1], "nil")) (void)euc_collection_ref_count(&values, NULL, HERE);
    else if (!strcmp(argv[1], "bound-free") || !strcmp(argv[1], "alias-free")) {
        values.mode = EUC_COLLECTION_CHECKABLE; values.maximum_references = UINT64_MAX;
        if (!strcmp(argv[1], "bound-free")) (void)euc_collection_bind(&values, p, HERE);
        else euc_collection_retain(p, HERE);
        euc_collection_free(&values, p, HERE);
    } else if (!strcmp(argv[1], "adoption-type")) {
        EucCollection other; collection(&other, EUC_COLLECTION_COUNTED, 2);
        EucRecordType pointer = pointer_type(&other);
        euc_collection_value_retain((EucRecordValue){.type = &pointer, .data = &p, .initialized = true}, HERE);
    } else if (!strcmp(argv[1], "copy-maximum")) {
        EucRecordType pointer = pointer_type(&values); EucPointer target = NULL; bool initialized = false;
        store((EucRecordValue){.type = &pointer, .data = &target, .flags = &initialized}, p);
    } else return 2;
    if (!EUC_CHECKS && (!strcmp(argv[1], "maximum") || !strcmp(argv[1], "zero") ||
        !strcmp(argv[1], "copy-maximum"))) {
        assert(p->references == 2);
        euc_collection_release(p, HERE); euc_collection_release(p, HERE);
        assert(!values.recent_type);
        puts("reference limit bypass passed"); return 0;
    }
    return 2;
}
