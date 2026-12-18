#ifndef EUCLID_EXTERNAL_BINDINGS_H
#define EUCLID_EXTERNAL_BINDINGS_H

#include "record_runtime.h"

#define EUC_EXTERNAL_LOCATION const char *file, size_t line, size_t column
#define EUC_EXTERNAL_HERE file, line, column

/* The field plan supplies logical objects, never ranges of private frames.
 * Entries and their type contexts are borrowed for one conversion session. */
typedef struct EucExternalBindingObject {
    EucRecordValue value;
    uint64_t root, position, logical;
    bool empty_payload; /* External size can be zero despite a native frame. */
} EucExternalBindingObject;

typedef struct EucExternalBindingDescriptor {
    uint64_t root, position;
} EucExternalBindingDescriptor;

_Static_assert(sizeof(EucExternalBindingDescriptor) == 2 * sizeof(uint64_t),
    "external binding descriptors require two adjacent address words");
_Static_assert(sizeof(uintptr_t) == sizeof(uint64_t),
    "external binding descriptors require native 64-bit address words");

#define EUC_EXTERNAL_BINDING_LOGICAL (UINT64_C(1) << 63)

typedef struct EucExternalBindingSite {
    const char *name;
    EucRecordLocation declaration;
} EucExternalBindingSite;

/* The address bridge must prove type, access and lifetime. The codec never
 * obtains a host pointer by casting an untrusted descriptor word. */
typedef EucRecordValue (*EucExternalBindingResolver)(void *, uint64_t,
    const EucRecordType *, bool, EUC_EXTERNAL_LOCATION);

typedef struct EucExternalBindings {
    const EucExternalBindingObject *objects;
    size_t count;
    EucExternalBindingResolver resolve;
    void *context;
} EucExternalBindings;

static inline _Noreturn void euc_external_binding_fail(EucExternalBindingSite site,
    const char *message, EUC_EXTERNAL_LOCATION)
{
    fprintf(stderr, "%s:%zu:%zu: error: external binding '%s': %s\n",
        file, line, column, site.name, message);
    fprintf(stderr, "%s:%zu:%zu: note: binding is declared here\n",
        site.declaration.file, site.declaration.line, site.declaration.column);
    exit(EXIT_FAILURE);
}

static inline uint64_t euc_external_binding_position(const EucExternalBindingObject *object)
{
    return object->empty_payload || !object->value.type->size ?
        EUC_EXTERNAL_BINDING_LOGICAL | object->logical : object->position;
}

static inline bool euc_external_binding_same(EucRecordValue a, EucRecordValue b)
{
    return a.data == b.data && a.bit_offset == b.bit_offset &&
        a.bit_width == b.bit_width && a.type && b.type &&
        euc_record_type_equal(a.type, b.type);
}

static inline EucExternalBindings euc_external_bindings(
    const EucExternalBindingObject *objects, size_t count,
    EucExternalBindingResolver resolve, void *context, EUC_EXTERNAL_LOCATION)
{
    if (count && !objects) euc_fail(EUC_EXTERNAL_HERE, "external binding plan has no objects");
    for (size_t i = 0; i < count; i++) {
        const EucExternalBindingObject *object = &objects[i];
        if (object->root == 1 || !object->value.type ||
            (object->value.type->size && !object->value.data) ||
            object->position >= EUC_EXTERNAL_BINDING_LOGICAL ||
            object->logical >= EUC_EXTERNAL_BINDING_LOGICAL)
            euc_fail(EUC_EXTERNAL_HERE, "external binding plan contains an invalid logical object");
    }
    return (EucExternalBindings){objects, count, resolve, context};
}

static inline EucRecordValue euc_external_binding_target(EucRecordValue value,
    const EucRecordType *type, bool writable, EucExternalBindingSite site, EUC_EXTERNAL_LOCATION)
{
    if (!value.type)
        euc_external_binding_fail(site, "target has no proven storage", EUC_EXTERNAL_HERE);
    if (!type || !euc_record_type_equal(value.type, type))
        euc_external_binding_fail(site, "target type does not match the binding type", EUC_EXTERNAL_HERE);
    if (value.type->size && !value.data)
        euc_external_binding_fail(site, "target has no proven storage", EUC_EXTERNAL_HERE);
    if (writable && value.readonly)
        euc_external_binding_fail(site, "writable binding requires a writable target", EUC_EXTERNAL_HERE);
    if (!writable) value.readonly = true;
    return value;
}

/* Ordinary aggregate offsets describe language storage. Descend by the
 * selected array index instead of materializing a table entry per element.
 * Native frames require their own field-plan entries. */
static inline unsigned euc_external_binding_at(EucRecordValue value, size_t offset,
    const EucRecordType *type, EucRecordValue *found, size_t depth, EUC_EXTERNAL_LOCATION)
{
    if (depth >= 128) euc_fail(EUC_EXTERNAL_HERE, "external binding target nesting exceeds the supported depth");
    if (!offset && (!type || euc_record_type_equal(value.type, type))) {
        *found = value; return 1;
    }
    /* A selected variant field needs an explicit plan entry carrying its
     * persistent arm hold. Do not infer such a lifetime from an offset. */
    if (value.type->contains_native || value.type->alternative_count ||
        value.type->variant_family || value.bit_width) return 0;
    if (value.type->definition->kind == EUC_RECORD_ARRAY) {
        if (!value.type->stride || offset >= value.type->size) return 0;
        size_t index = offset / value.type->stride;
        if (index >= value.type->length) return 0;
        size_t stride = value.type->stride;
        return euc_external_binding_at(euc_record_external_element(value, index),
            offset % stride, type, found, depth + 1, EUC_EXTERNAL_HERE);
    }
    if (value.type->definition->kind != EUC_RECORD_STRUCTURE) return 0;
    unsigned count = 0;
    for (size_t i = 0; i < value.type->field_count; i++) {
        const EucRecordField *field = &value.type->fields[i];
        if (field->is_constant || offset < field->offset) continue;
        EucRecordValue candidate;
        unsigned matches = euc_external_binding_at(euc_record_field_view(value, i, EUC_EXTERNAL_HERE),
            offset - field->offset, type, &candidate, depth + 1, EUC_EXTERNAL_HERE);
        if (!matches) continue;
        if (matches > 1 || (count && (!euc_external_binding_same(*found, candidate) ||
            found->flags != candidate.flags))) return 2;
        *found = candidate; count = 1;
    }
    return count;
}

static inline EucRecordValue euc_external_binding_decode(const EucExternalBindings *plan,
    EucExternalBindingDescriptor descriptor, const EucRecordType *type,
    bool writable, EucExternalBindingSite site, EUC_EXTERNAL_LOCATION)
{
    if (descriptor.root == 1) {
        if (!plan->resolve)
            euc_external_binding_fail(site, "external address has no storage resolver", EUC_EXTERNAL_HERE);
        EucRecordValue value = plan->resolve(plan->context, descriptor.position, type, writable, EUC_EXTERNAL_HERE);
        return euc_external_binding_target(value, type, writable, site, EUC_EXTERNAL_HERE);
    }
    EucRecordValue found = {0};
    bool root = descriptor.root == 0, position = false;
    for (size_t i = 0; i < plan->count; i++) {
        const EucExternalBindingObject *object = &plan->objects[i];
        if (object->root != descriptor.root) continue;
        root = true;
        EucRecordValue candidate = {0};
        unsigned matches = 0;
        if (euc_external_binding_position(object) == descriptor.position) {
            position = true;
            if (type && euc_record_type_equal(object->value.type, type)) { candidate = object->value; matches = 1; }
        }
        if (!(descriptor.position & EUC_EXTERNAL_BINDING_LOGICAL) && !object->empty_payload &&
            descriptor.position >= object->position) {
            uint64_t offset = descriptor.position - object->position;
            if (offset < object->value.type->size) {
                EucRecordValue ignored;
                position |= euc_external_binding_at(object->value, (size_t)offset, NULL, &ignored, 0, EUC_EXTERNAL_HERE) != 0;
                if (!matches) matches = euc_external_binding_at(object->value, (size_t)offset, type, &candidate, 0, EUC_EXTERNAL_HERE);
            }
        }
        if (!matches) continue;
        if (matches > 1 || (found.type && (!euc_external_binding_same(found, candidate) ||
            found.flags != candidate.flags || found.readonly != candidate.readonly)))
            euc_external_binding_fail(site, "descriptor selects more than one logical target", EUC_EXTERNAL_HERE);
        found = candidate;
    }
    if (!root) euc_external_binding_fail(site, "unknown constant context slot", EUC_EXTERNAL_HERE);
    if (!position) euc_external_binding_fail(site, "position is not a logical target", EUC_EXTERNAL_HERE);
    if (!found.type) euc_external_binding_fail(site, "target type does not match the binding type", EUC_EXTERNAL_HERE);
    EucRecordValue value = found;
    if (descriptor.root >= 2) value.readonly = true;
    return euc_external_binding_target(value, type, writable, site, EUC_EXTERNAL_HERE);
}

/* A known selection preserves declaration provenance for empty objects that
 * share an address. SIZE_MAX requests lookup of the existing stored target.
 * In particular, no original binding expression is evaluated again. */
static inline bool euc_external_binding_object_position(const EucExternalBindingObject *object,
    EucRecordValue value, uint64_t *position, EUC_EXTERNAL_LOCATION)
{
    if (euc_external_binding_same(value, object->value)) {
        *position = euc_external_binding_position(object); return true;
    }
    uintptr_t address = (uintptr_t)value.data, base = (uintptr_t)object->value.data;
    if (object->empty_payload || address < base || address - base >= object->value.type->size) return false;
    EucRecordValue found;
    size_t offset = address - base;
    if (euc_external_binding_at(object->value, offset, value.type, &found, 0, EUC_EXTERNAL_HERE) != 1 ||
        !euc_external_binding_same(found, value)) return false;
    if (offset >= EUC_EXTERNAL_BINDING_LOGICAL - object->position)
        euc_fail(EUC_EXTERNAL_HERE, "external binding position exceeds the native domain");
    *position = object->position + offset;
    return true;
}

static inline EucExternalBindingDescriptor euc_external_binding_encode(
    const EucExternalBindings *plan, EucRecordValue value, size_t selection,
    bool writable, EucExternalBindingSite site, EUC_EXTERNAL_LOCATION)
{
    (void)euc_external_binding_target(value, value.type, writable, site, EUC_EXTERNAL_HERE);
    const EucExternalBindingObject *found = NULL;
    uint64_t position = 0;
    if (selection != SIZE_MAX) {
        if (selection >= plan->count || !euc_external_binding_same(value, plan->objects[selection].value))
            euc_external_binding_fail(site, "selection does not identify the stored target", EUC_EXTERNAL_HERE);
        found = &plan->objects[selection];
        position = euc_external_binding_position(found);
    } else {
        for (size_t i = 0; i < plan->count; i++) {
            const EucExternalBindingObject *object = &plan->objects[i];
            uint64_t candidate;
            if (!euc_external_binding_object_position(object, value, &candidate, EUC_EXTERNAL_HERE)) continue;
            if (!found || object->root < found->root) { found = object; position = candidate; }
        }
        for (size_t i = 0; found && i < plan->count; i++) {
            const EucExternalBindingObject *object = &plan->objects[i];
            uint64_t candidate;
            if (object->root == found->root &&
                euc_external_binding_object_position(object, value, &candidate, EUC_EXTERNAL_HERE) && candidate != position)
                euc_external_binding_fail(site, "stored target requires a logical selection", EUC_EXTERNAL_HERE);
        }
    }
    if (found) {
        EucExternalBindingDescriptor descriptor = {found->root, position};
        (void)euc_external_binding_decode(plan, descriptor, value.type, writable, site, EUC_EXTERNAL_HERE);
        return descriptor;
    }
    if (!plan->resolve)
        euc_external_binding_fail(site, "stored target has no proven external address", EUC_EXTERNAL_HERE);
    uint64_t address = (uint64_t)(uintptr_t)value.data;
    EucRecordValue resolved = plan->resolve(plan->context, address, value.type, writable, EUC_EXTERNAL_HERE);
    resolved = euc_external_binding_target(resolved, value.type, writable, site, EUC_EXTERNAL_HERE);
    if (!euc_external_binding_same(value, resolved))
        euc_external_binding_fail(site, "address resolver selected a different target", EUC_EXTERNAL_HERE);
    return (EucExternalBindingDescriptor){1, address};
}

/* memcpy also handles descriptor slots in unaligned byte buffers. */
static inline EucExternalBindingDescriptor euc_external_binding_read(
    const void *bytes, size_t available, EucExternalBindingSite site, EUC_EXTERNAL_LOCATION)
{
    if (!bytes || available < sizeof(EucExternalBindingDescriptor))
        euc_external_binding_fail(site, "descriptor storage is too small", EUC_EXTERNAL_HERE);
    EucExternalBindingDescriptor descriptor;
    memcpy(&descriptor, bytes, sizeof descriptor);
    return descriptor;
}

static inline void euc_external_binding_write(void *bytes, size_t available,
    EucExternalBindingDescriptor descriptor, EucExternalBindingSite site, EUC_EXTERNAL_LOCATION)
{
    if (!bytes || available < sizeof descriptor)
        euc_external_binding_fail(site, "descriptor storage is too small", EUC_EXTERNAL_HERE);
    memcpy(bytes, &descriptor, sizeof descriptor);
}

#undef EUC_EXTERNAL_LOCATION
#undef EUC_EXTERNAL_HERE

#endif
