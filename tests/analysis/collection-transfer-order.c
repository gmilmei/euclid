/* Diagnostic reproducer for the C implementation review. This is not part of
 * the regular suite: --unguarded intentionally demonstrates a failing order. */
#include "collection_runtime.h"
#include <assert.h>

#define HERE __FILE__, __LINE__, 1

static const EucRecordDefinition pointer_definition = {
    .kind = EUC_RECORD_POINTER, .symbols = "pointer"
};
static const EucRecordDefinition record_definition = {
    .kind = EUC_RECORD_STRUCTURE, .symbols = "record"
};

int main(int argc, char **argv)
{
    bool unguarded = argc == 2 && !strcmp(argv[1], "--unguarded");
    if (argc > 2 || (argc == 2 && !unguarded)) {
        fputs("Usage: collection-transfer-order [--unguarded]\n", stderr);
        return 2;
    }
    EucCollection objects;
    euc_collection_initialize_control(&objects, "objects",
        EUC_COLLECTION_COUNTED, UINT64_MAX, HERE);
    EucRecordType pointer = {.definition = &pointer_definition,
        .size = sizeof(EucPointer), .alignment = _Alignof(EucPointer),
        .flags = 1, .collection = objects.identity, .contains_references = true};
    EucRecordField field = {.name = "link", .type = &pointer};
    EucRecordType record = euc_record_structure_type(
        &record_definition, &field, 1, HERE);
    EucPointer self = euc_collection_new_uninitialized(&objects, &record, HERE);
    EucRecordValue target = self->value;
    /* The object owns its only reference through its own pointer field.
     * target is a borrowed runtime view, not another language reference. */
    euc_collection_pointer_store(
        euc_record_field_view(target, 0, HERE), self, NULL, HERE);
    EucPointer nil = NULL;
    EucRecordValue source = {
        .type = &record, .data = &nil, .initialized = true
    };
    if (!unguarded) {
        euc_collection_value_transfer(target, source, NULL, HERE);
    } else {
        EucReferenceTransfer transfer = {0};
        euc_collection_value_references(&transfer, source, true, false, HERE);
        euc_collection_value_references(&transfer, target, false, false, HERE);
        euc_collection_reference_validate(&transfer, HERE);
        euc_record_value_copy_mode(target, source, false, HERE);
        euc_collection_reference_commit(&transfer, HERE);
        /* Mirrors the unguarded backend sequence; target.type is now dead. */
        euc_record_value_check(target, HERE);
    }
    assert(!objects.recent_type);
    return 0;
}
