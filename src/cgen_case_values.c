#include "cgen_case_values.h"
#include "cgen_types.h"
#include "worklist.h"

typedef struct CaseValueTask {
    AstNode *node;
    ArrayLayout *array;
    ExpressionType type;
    unsigned grouping;
    ConstantValue value;
    bool ready;
} CaseValueTask;

typedef struct CaseValueTasks {
    CaseValueTask *items;
    size_t count, capacity;
} CaseValueTasks;

static bool task_push(CaseValueTasks *tasks, CaseValueTask task)
{
    CaseValueTask *items = worklist_reserve(tasks->items, &tasks->capacity,
        tasks->count, 1, sizeof(*items));
    if (!items) return false;
    tasks->items = items;
    items[tasks->count++] = task;
    return true;
}

static bool part_push(CaseValueKey *key, CaseValuePart part)
{
    CaseValuePart *items = worklist_reserve(key->items, &key->capacity,
        key->count, 1, sizeof(*items));
    if (!items) return false;
    key->items = items;
    items[key->count++] = part;
    return true;
}

static size_t array_rank(const ArrayLayout *array)
{
    size_t rank = 0;
    for (; array; array = array->child) rank++;
    return rank;
}

bool cgen_case_value_equal(const CaseValueKey *left, const CaseValueKey *right)
{
    if (left->count != right->count) return false;
    for (size_t i = 0; i < left->count; i++) {
        const CaseValuePart *a = &left->items[i], *b = &right->items[i];
        if (a->shape != b->shape || a->count != b->count) return false;
        if (a->shape == TYPE_UNKNOWN && !constant_equal(a->value, b->value)) return false;
    }
    return true;
}

bool cgen_case_value_key(Generator *g, AstNode *node,
    AggregateStorage *storage, CaseValueKey *key)
{
    CaseValueTasks tasks = {0};
    CaseValueTask root = {.node = node};
    if (storage) {
        if (storage->layout.index.kind != TYPE_UNKNOWN) root.array = &storage->layout;
        else root.type = cgen_array_element_type(g, &storage->layout);
    }
    if (!task_push(&tasks, root)) goto no_memory;
    /* Breadth-first traversal preserves aggregate boundaries without C recursion.
     * Borrowed constant payloads remain owned by the program AST. */
    for (size_t cursor = 0; cursor < tasks.count && !g->failed; cursor++) {
        CaseValueTask task = tasks.items[cursor];
        ConstantValue value = task.ready ? task.value :
            constant_evaluate(task.node, &g->context->diagnostics);
        if (!task.array && task.type.kind != TYPE_RECORD) {
            if (value.kind == CONSTANT_UNKNOWN || value.kind == CONSTANT_ERROR) {
                cgen_error(g, task.node, "cannot determine the manifest case label component");
                break;
            }
            if (!part_push(key, (CaseValuePart){.value = value})) goto no_memory;
            continue;
        }
        if (task.array && value.kind == CONSTANT_STRING) {
            if (!part_push(key, (CaseValuePart){.shape = TYPE_ARRAY, .count = (size_t)value.magnitude})) goto no_memory;
            size_t offset = 0;
            uint32_t character;
            while (constant_string_next(value, &offset, &character))
                if (!task_push(&tasks, (CaseValueTask){.node = task.node, .ready = true,
                    .value = {.kind = CONSTANT_CHAR, .magnitude = character}})) goto no_memory;
            continue;
        }
        RecordLayout *record = NULL;
        ConstantValue tag = {0};
        if (!task.array) {
            record = cgen_record_layout(g, task.type, task.node);
            if (!record) break;
            task.node = cgen_record_literal_initializer(g, record, task.node, &task.grouping);
            if (record->definition->any || record->definition->parameter) {
                if (value.record_value_type) {
                    ExpressionType actual = {.kind = TYPE_RECORD, .identity = value.record_value_type};
                    RecordLayout *original = cgen_record_layout(g, actual, task.node);
                    if (!original) break;
                    record = original;
                }
            }
            if (record->definition->any || record->definition->parameter) {
                AstNode *fallback = record->definition->variant->as.variant.default_value;
                if (fallback) tag = constant_evaluate(fallback, &g->context->diagnostics);
                RecordAlternative *arm = record_model_select_variant(record->definition, tag).alternative;
                if (!arm) {
                    cgen_error(g, task.node, "cannot determine the manifest record variant for case label");
                    break;
                }
                record = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, task.node);
                if (!record) break;
            } else if (record->definition->variant) tag = record->definition->tag;
        } else if (value.array_value && value.array_value != task.node) {
            ExpressionType type = semantic_expression_type(g->context, task.node);
            ArrayLayout source = {0};
            if (type.kind == TYPE_ARRAY && cgen_array_layout(g, type, task.node, &source) &&
                array_rank(&source) == array_rank(task.array)) {
                task.node = value.array_value;
                task.grouping = value.array_grouping;
            }
        }
        LiteralSequence sequence = cgen_literal_sequence(task.node, task.grouping);
        size_t count = cgen_literal_count(&sequence);
        bool tagged = tag.kind != CONSTANT_UNKNOWN;
        if (!part_push(key, (CaseValuePart){.shape = task.array ? TYPE_ARRAY : TYPE_RECORD,
            .count = count + (size_t)tagged})) goto no_memory;
        if (tagged && !task_push(&tasks, (CaseValueTask){.node = task.node, .ready = true, .value = tag})) goto no_memory;
        RecordField *field = record ? record->fields : NULL;
        for (AstNode *item = sequence.items; item; item = cgen_literal_next(&sequence, item)) {
            CaseValueTask child = {.node = item, .grouping = sequence.child_grouping};
            if (task.array) {
                child.array = task.array->child;
                child.type = cgen_array_element_type(g, task.array);
            } else {
                if (!field) { cgen_error_report(g, item, REPORT_CONSTANTS_VARIABLES,
                    "case label has too many record components"); break; }
                child.type = field->component->type;
                if (child.type.kind == TYPE_ARRAY) child.array = field->array;
                field = field->next;
            }
            if (!task_push(&tasks, child)) goto no_memory;
        }
    }
    free(tasks.items);
    return !g->failed;
no_memory:
    free(tasks.items);
    cgen_error(g, node, "out of memory while preparing manifest case contents");
    return false;
}
