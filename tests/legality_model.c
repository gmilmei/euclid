#include "legality.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static SourceSpan site(void)
{
    return (SourceSpan){.file_name = "proof \"é.euc",
        .start = {17, 3, 7}, .end = {21, 3, 11}};
}

static void invalid_model(void)
{
    Diagnostics diagnostics;
    FILE *stream = tmpfile(); assert(stream);
    diagnostics_init(&diagnostics, stream);
    LegalityDocument document;
    legality_document_init(&document, &diagnostics);
    LegalityId value = legality_integer(&document, 7, false, site());
    LegalityId arguments[] = {value};
    assert(legality_operation(&document, LEGALITY_NOT, arguments, 1, site()) == LEGALITY_NONE);
    assert(document.failed && diagnostics.errors == 1);
    size_t count = document.expression_count;
    assert(legality_boolean(&document, true, site()) == LEGALITY_NONE);
    assert(document.expression_count == count && diagnostics.errors == 1);
    assert(!legality_write_members(&document, stream));
    legality_document_destroy(&document);
    fclose(stream);
}

static void invalid_evaluations(void)
{
    for (unsigned mode = 0; mode < 4; mode++) {
        FILE *messages = tmpfile(), *output = tmpfile(); assert(messages && output);
        Diagnostics diagnostics; diagnostics_init(&diagnostics, messages);
        LegalityDocument document; legality_document_init(&document, &diagnostics);
        SourceSpan source = site();
        LegalityId yes = legality_boolean(&document, true, source);
        LegalityId scope = legality_scope(&document, LEGALITY_NONE, "routine", true, source);
        LegalityId event = legality_event(&document, scope, LEGALITY_NONE, yes, "after_call", source);
        if (mode == 0) {
            LegalityId value = legality_binding_value(&document,
                legality_capture(&document, event, LEGALITY_INTEGER));
            assert(!legality_event_producer(&document, event, LEGALITY_CALL,
                LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, &value, 1));
        } else if (mode == 1) {
            LegalityId later = legality_event(&document, scope, event, yes, "later", source);
            LegalityId value = legality_binding_value(&document,
                legality_capture(&document, later, LEGALITY_BOOLEAN));
            LegalityId condition = legality_operation(&document, LEGALITY_NOT, &value, 1, source);
            assert(!legality_require(&document, "A01", true, event, condition));
        } else if (mode == 2) {
            assert(legality_event_producer(&document, event, LEGALITY_CALL,
                LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, NULL, 0));
            assert(!legality_event_producer(&document, event, LEGALITY_CALL,
                LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, NULL, 0));
        } else {
            assert(legality_event_producer(&document, event, LEGALITY_SNAPSHOT,
                LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, &yes, 1));
            assert(legality_stored_capture(&document, event) == LEGALITY_NONE);
        }
        assert(document.failed && diagnostics.errors == 1);
        assert(!legality_write_members(&document, output) && ftell(output) == 0);
        rewind(messages);
        char line[1024]; assert(fgets(line, sizeof line, messages));
        assert(strstr(line, "proof \"é.euc:3:7: error:"));
        assert(!fgets(line, sizeof line, messages));
        legality_document_destroy(&document);
        fclose(messages); fclose(output);
    }
}

int main(void)
{
    invalid_model();
    invalid_evaluations();
    Diagnostics diagnostics; diagnostics_init(&diagnostics, stderr);
    LegalityDocument document;
    legality_document_init(&document, &diagnostics);
    SourceSpan source = site();
    LegalityId yes = legality_boolean(&document, true, source);
    LegalityId scope = legality_scope(&document, LEGALITY_NONE, "routine", false, source);
    LegalityId evaluation = legality_event(&document, scope, LEGALITY_NONE, yes, "after_call", source);
    LegalityId capture = legality_capture(&document, evaluation, LEGALITY_INTEGER);
    LegalityId index = legality_binding_value(&document, capture);
    LegalityId lower = legality_integer(&document, 1, false, source);
    LegalityId upper = legality_integer(&document, 2, false, source);
    LegalityId arguments[] = {lower, upper};
    assert(legality_event_producer(&document, evaluation, LEGALITY_CALL,
        LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, arguments, 2));
    LegalityId bounds = legality_range_contains(&document, (LegalityRangeValues){index, lower, upper}, source);
    LegalityId use = legality_event(&document, scope, evaluation, yes, "before_index_use", source);
    assert(legality_event_producer(&document, use, LEGALITY_SNAPSHOT,
        LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, &index, 1));
    LegalityId stored = legality_stored_capture(&document, use);
    assert(stored != LEGALITY_NONE && document.bindings[stored].stored_from == capture);
    LegalityId many[33];
    for (size_t i = 0; i < 33; i++) many[i] = index;
    LegalityId first = legality_event(&document, scope, use, yes, "many_inputs", source);
    assert(legality_event_producer(&document, first, LEGALITY_CALL,
        LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, many, 33));
    LegalityId second = legality_event(&document, scope, first, yes, "reused_inputs", source);
    assert(legality_event_producer(&document, second, LEGALITY_CALL,
        LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE,
        document.inputs + document.events[first].first_input, 33));
    for (size_t i = 0; i < 33; i++)
        assert(document.inputs[document.events[second].first_input + i] == index);
    assert(legality_require(&document, "D05", false, use, bounds));
    assert(legality_integer(&document, UINT64_MAX, false, source) != LEGALITY_NONE);
    assert(legality_integer(&document, UINT64_C(9223372036854775808), true, source) != LEGALITY_NONE);
    /* Reuse an existing argument slice across growth of its owning buffer. */
    while (document.argument_count + 1 < document.argument_capacity) {
        LegalityId pair[] = {yes, yes};
        assert(legality_operation(&document, LEGALITY_AND, pair, 2, source) != LEGALITY_NONE);
    }
    if (document.argument_count < document.argument_capacity)
        assert(legality_operation(&document, LEGALITY_NOT, &yes, 1, source) != LEGALITY_NONE);
    const LegalityId *borrowed = document.arguments + 4;
    LegalityId expected[] = {borrowed[0], borrowed[1]};
    LegalityId reused = legality_operation(&document, LEGALITY_AND, borrowed, 2, source);
    assert(reused != LEGALITY_NONE);
    assert(document.arguments[document.expressions[reused].first_argument] == expected[0]);
    assert(document.arguments[document.expressions[reused].first_argument + 1] == expected[1]);
    LegalityId path = bounds;
    for (size_t i = 0; i < 4096; i++) {
        LegalityId children[] = {path, path};
        path = legality_operation(&document, LEGALITY_AND, children, 2, source);
    }
    assert(legality_require(&document, "A01", true, use, path));
    assert(!document.failed && !diagnostics.errors);
    const char string_probe[] = {'a', '"', '\\', 0, '\n', '\t', (char)0xc3, (char)0xa9};
    fputs("{\"string_probe\":", stdout);
    assert(legality_json_string(stdout, string_probe, sizeof string_probe));
    fputc(',', stdout);
    assert(legality_write_members(&document, stdout));
    fputs("}\n", stdout);
    legality_document_destroy(&document);
    assert(!document.expressions && !document.arguments && !document.bindings);
    return 0;
}
