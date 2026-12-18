#define _XOPEN_SOURCE 700
#include "legality_program.h"
#include <assert.h>
#include <stdlib.h>

#ifdef LEGALITY_PROVENANCE_ALLOCATIONS
static void *buffers[4];
static size_t calls, fail_at, live, tested_failures;

void *legality_provenance_test_realloc(void *previous, size_t size)
{
    size_t slot = 0;
    if (previous) while (slot < 4 && buffers[slot] != previous) slot++;
    else while (slot < 4 && buffers[slot]) slot++;
    assert(slot < 4);
    if (++calls == fail_at) return NULL;
    bool existed = previous != NULL;
    void *grown = realloc(previous, size);
    if (grown) {
        if (!existed) live++;
        buffers[slot] = grown;
    }
    return grown;
}

void *legality_provenance_test_calloc(size_t count, size_t size)
{
    size_t slot = 0;
    while (slot < 4 && buffers[slot]) slot++;
    assert(slot < 4);
    if (++calls == fail_at) return NULL;
    void *result = calloc(count, size);
    if (result) { buffers[slot] = result; live++; }
    return result;
}

void legality_provenance_test_free(void *buffer)
{
    if (buffer) {
        size_t slot = 0;
        while (slot < 4 && buffers[slot] != buffer) slot++;
        assert(slot < 4 && live);
        buffers[slot] = NULL; live--;
    }
    free(buffer);
}

static void allocation_failures(ProgramContext *program, SemanticContext *semantic)
{
    size_t total = 0;
    for (size_t attempt = 0;; attempt++) {
        calls = 0; fail_at = attempt;
        FILE *errors = tmpfile(), *output = tmpfile(); assert(errors && output);
        Diagnostics diagnostics; diagnostics_init(&diagnostics, errors);
        LegalityProgram provenance; legality_program_init(&provenance, &diagnostics);
        bool ok = legality_program_collect(&provenance, program, semantic);
        if (!attempt) {
            assert(ok && !diagnostics.errors);
            total = calls;
        } else {
            assert(!ok && provenance.failed && diagnostics.errors == 1);
            assert(!legality_program_write_members(&provenance, output) && ftell(output) == 0);
            assert(legality_program_scope(&provenance, semantic->scopes) == LEGALITY_NONE);
            rewind(errors);
            char line[4096]; assert(fgets(line, sizeof line, errors));
            if (!strstr(line, ".euc:") || !strstr(line, "error: out of memory"))
                fprintf(stderr, "Unexpected allocation diagnostic at %zu: %s", attempt, line);
            assert(strstr(line, ".euc:") && strstr(line, "error: out of memory"));
            assert(!fgets(line, sizeof line, errors));
        }
        legality_program_destroy(&provenance);
        assert(!live && !provenance.records && !provenance.slots);
        fclose(errors); fclose(output);
        if (attempt == total) break;
    }
    calls = fail_at = 0;
    tested_failures = total;
}
#endif

static bool stop(const char *path, const char *bytes, size_t length,
    const AstNode *unit, void *user)
{
    size_t *count = user;
    assert(path && bytes && length && unit);
    (*count)++;
    return false;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    ProgramContext program;
    program_context_init(&program, stderr);
    SemanticContext semantic = {0};
    LegalityProgram provenance;
    legality_program_init(&provenance, &program.diagnostics);
    bool ok = program_load(&program, argv[1]) != NULL;
    if (ok) ok = semantic_init(&semantic, stderr);
    if (ok) ok = semantic_check_ast(&semantic, program.program);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (!ok) goto cleanup;
#ifdef LEGALITY_PROVENANCE_ALLOCATIONS
    allocation_failures(&program, &semantic);
#endif
    ok = legality_program_collect(&provenance, &program, &semantic);
    if (!ok) goto cleanup;
    for (const Scope *scope = semantic.scopes; scope; scope = scope->next_allocated) {
        assert(legality_program_scope(&provenance, scope) != LEGALITY_NONE);
        for (const Symbol *symbol = scope->symbols; symbol; symbol = symbol->next)
            assert(legality_program_symbol(&provenance, symbol) != LEGALITY_NONE);
    }
    assert(legality_program_symbol(&provenance, NULL) == LEGALITY_NONE);
    for (const AstNode *unit = program.program->as.program.declarations; unit; unit = unit->next)
        assert(legality_program_unit(&provenance, unit) != LEGALITY_NONE);
    size_t visits = 0;
    assert(!program_visit_sources(&program, stop, &visits) && visits == 1);
    assert(!program_visit_sources(&program, NULL, NULL));

    /* The harness owns this temporary fixture. Preserve its original bytes,
     * then replace the on-disk file after loading and resolving it. */
    size_t length = strlen(argv[1]);
    char *saved = malloc(length + sizeof ".original"); assert(saved);
    memcpy(saved, argv[1], length);
    memcpy(saved + length, ".original", sizeof ".original");
    assert(rename(argv[1], saved) == 0);
    free(saved);
    FILE *replacement = fopen(argv[1], "wb"); assert(replacement);
    assert(fputs("replacement after loading\n", replacement) >= 0);
    assert(fclose(replacement) == 0);

    /* A foreign resolved context must fail before writing any JSON members. */
    FILE *errors = tmpfile(), *output = tmpfile(); assert(errors && output);
    Diagnostics diagnostics; diagnostics_init(&diagnostics, errors);
    AstNode *root = semantic.program;
    semantic.program = NULL;
    LegalityProgram invalid;
    legality_program_init(&invalid, &diagnostics);
    assert(!legality_program_collect(&invalid, &program, &semantic));
    assert(!legality_program_write_members(&invalid, output));
    assert(ftell(output) == 0 && diagnostics.errors == 1);
    legality_program_destroy(&invalid);
    semantic.program = root;
    fclose(errors); fclose(output);

    fputc('{', stdout);
#ifdef LEGALITY_PROVENANCE_ALLOCATIONS
    fprintf(stdout, "\"tested_allocation_failures\":%zu,", tested_failures);
#endif
    ok = legality_program_write_members(&provenance, stdout);
    fputs("}\n", stdout);
cleanup:
    legality_program_destroy(&provenance);
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    return ok ? 0 : 1;
}
