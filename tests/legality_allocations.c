#include "legality.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void *buffers[16];
static size_t calls, fail_at, live;

void *legality_test_realloc(void *previous, size_t size)
{
    size_t slot = 0;
    if (previous) while (slot < 16 && buffers[slot] != previous) slot++;
    else while (slot < 16 && buffers[slot]) slot++;
    assert(slot < 16);
    if (++calls == fail_at) return NULL;
    void *grown = realloc(previous, size);
    if (grown) {
        if (!previous) live++;
        buffers[slot] = grown;
    }
    return grown;
}

void legality_test_free(void *buffer)
{
    if (buffer) {
        size_t slot = 0;
        while (slot < 16 && buffers[slot] != buffer) slot++;
        assert(slot < 16 && live);
        buffers[slot] = NULL; live--;
    }
    free(buffer);
}

static void construct(LegalityDocument *document)
{
    SourceSpan source = {.file_name = "allocation \"é.euc", .start = {0, 1, 1}, .end = {1, 1, 2}};
    LegalityId yes = legality_boolean(document, true, source);
    LegalityId scope = legality_scope(document, LEGALITY_NONE, "routine", true, source);
    LegalityId event = legality_event(document, scope, LEGALITY_NONE, yes, "after_call", source);
    LegalityId binding = legality_capture(document, event, LEGALITY_INTEGER);
    LegalityId value = legality_binding_value(document, binding);
    LegalityId lower = legality_integer(document, 1, false, source);
    LegalityId upper = legality_integer(document, UINT64_MAX, false, source);
    LegalityId inputs[] = {lower, upper};
    (void)legality_event_producer(document, event, LEGALITY_CALL, LEGALITY_NONE,
        LEGALITY_NONE, LEGALITY_NONE, inputs, 2);
    LegalityId snapshot = legality_event(document, scope, event, yes, "snapshot", source);
    (void)legality_event_producer(document, snapshot, LEGALITY_SNAPSHOT, LEGALITY_NONE,
        LEGALITY_NONE, LEGALITY_NONE, &value, 1);
    (void)legality_stored_capture(document, snapshot);
    LegalityId many[33];
    for (size_t i = 0; i < 33; i++) many[i] = value;
    LegalityId first = legality_event(document, scope, snapshot, yes, "many_inputs", source);
    (void)legality_event_producer(document, first, LEGALITY_CALL, LEGALITY_NONE,
        LEGALITY_NONE, LEGALITY_NONE, many, 33);
    if (!document->failed) {
        const LegalityId *borrowed = document->inputs + document->events[first].first_input;
        LegalityId second = legality_event(document, scope, first, yes, "reused_inputs", source);
        (void)legality_event_producer(document, second, LEGALITY_CALL, LEGALITY_NONE,
            LEGALITY_NONE, LEGALITY_NONE, borrowed, 33);
    }
    LegalityId condition = legality_range_contains(document, (LegalityRangeValues){value, lower, upper}, source);
    for (size_t i = 0; i < 4096; i++) {
        LegalityId pair[] = {condition, condition};
        condition = legality_operation(document, LEGALITY_AND, pair, 2, source);
    }
    (void)legality_require(document, "D03", false, event, condition);
}

int main(void)
{
    size_t total = 0;
    for (size_t attempt = 0;; attempt++) {
        calls = 0; fail_at = attempt;
        FILE *messages = tmpfile(), *output = tmpfile(); assert(messages && output);
        Diagnostics diagnostics; diagnostics_init(&diagnostics, messages);
        LegalityDocument document; legality_document_init(&document, &diagnostics);
        construct(&document);
        if (!attempt) {
            assert(!document.failed && !diagnostics.errors);
            total = calls;
            assert(legality_write_members(&document, output));
        } else {
            assert(document.failed && diagnostics.errors == 1);
            assert(!legality_write_members(&document, output) && ftell(output) == 0);
            rewind(messages);
            char line[512]; assert(fgets(line, sizeof line, messages));
            assert(strstr(line, "allocation \"é.euc:1:1: error: out of memory"));
            assert(!fgets(line, sizeof line, messages));
        }
        legality_document_destroy(&document);
        assert(!live);
        fclose(messages); fclose(output);
        if (attempt == total) break;
    }
    printf("%zu legality allocation failure points, all diagnosed and released\n", total);
    return 0;
}
