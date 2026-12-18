#include "legality_report.h"
#include <assert.h>
#include <stdlib.h>

static void *buffers[64];
static size_t calls, fail_at, live;

void *report_test_realloc(void *previous, size_t size)
{
    size_t slot = 0;
    if (previous) while (slot < 64 && buffers[slot] != previous) slot++;
    else while (slot < 64 && buffers[slot]) slot++;
    assert(slot < 64);
    if (++calls == fail_at) return NULL;
    bool existed = previous != NULL;
    void *result = realloc(previous, size);
    if (result) {
        buffers[slot] = result;
        if (!existed) live++;
    }
    return result;
}

void *report_test_calloc(size_t count, size_t size)
{
    size_t slot = 0;
    while (slot < 64 && buffers[slot]) slot++;
    assert(slot < 64);
    if (++calls == fail_at) return NULL;
    void *result = calloc(count, size);
    if (result) { buffers[slot] = result; live++; }
    return result;
}

void report_test_free(void *buffer)
{
    if (buffer) {
        size_t slot = 0;
        while (slot < 64 && buffers[slot] != buffer) slot++;
        assert(slot < 64 && live);
        buffers[slot] = NULL; live--;
    }
    free(buffer);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    size_t totals[2] = {0};
    for (size_t text = 0; text < 2; text++) {
        for (size_t attempt = 0;; attempt++) {
            calls = 0; fail_at = attempt;
            FILE *messages = tmpfile(), *output = tmpfile(); assert(messages && output);
            ProgramContext program; program_context_init(&program, messages);
            SemanticContext semantic = {0};
            assert(program_load(&program, argv[1]));
            assert(semantic_init(&semantic, messages));
            assert(semantic_check_ast(&semantic, program.program));
            assert(semantic_resolve_names(&semantic));
            assert(semantic_check_expressions(&semantic));
            bool ok = legality_report_write(&program, &semantic, output, NULL, text != 0);
            if (!attempt) {
                assert(ok && !semantic.diagnostics.errors && ftell(output) > 0);
                totals[text] = calls;
            } else {
                assert(!ok && semantic.diagnostics.errors == 1 && ftell(output) == 0);
                rewind(messages);
                char line[8192]; assert(fgets(line, sizeof line, messages));
                assert(strstr(line, ".euc:") && strstr(line, "error: out of memory"));
                assert(!fgets(line, sizeof line, messages));
            }
            assert(!live);
            semantic_destroy(&semantic); program_context_destroy(&program);
            fclose(messages); fclose(output);
            if (attempt == totals[text]) break;
        }
    }
    printf("%zu JSON and %zu listing allocation failures: one diagnosis, no partial output, no retained buffers\n",
        totals[0], totals[1]);
    return 0;
}
