#include "cgen.h"
#include "cgen_internal.h"
#include "cgen_types.h"
#include "cgen_routines.h"
#include "program.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static FILE *files[64];
static size_t calls, fail_at, live, flush_calls, seek_calls, checks, failures;
static bool fail_flush, fail_seek;

FILE *cgen_test_tmpfile(void)
{
    if (++calls == fail_at) { errno = EMFILE; return NULL; }
    FILE *file = tmpfile();
    assert(file);
    size_t i = 0;
    while (i < 64 && files[i]) i++;
    assert(i < 64);
    files[i] = file; live++;
    return file;
}

int cgen_test_fclose(FILE *file)
{
    size_t i = 0;
    while (i < 64 && files[i] != file) i++;
    assert(i < 64 && live);
    files[i] = NULL; live--;
    return fclose(file);
}

int cgen_test_fflush(FILE *file)
{
    flush_calls++;
    if (fail_flush) { fail_flush = false; errno = ENOSPC; return EOF; }
    return fflush(file);
}

int cgen_test_fseek(FILE *file, long offset, int origin)
{
    seek_calls++;
    if (fail_seek) { fail_seek = false; errno = EIO; return -1; }
    return fseek(file, offset, origin);
}

static void reset(size_t failure)
{
    assert(!live);
    calls = flush_calls = seek_calls = 0;
    fail_at = failure;
    fail_flush = fail_seek = false;
}

static void check(bool condition, const char *message)
{
    checks++;
    if (!condition) { fprintf(stderr, "FAIL: %s\n", message); failures++; }
}

static long length(FILE *file)
{
    assert(!fflush(file) && !fseek(file, 0, SEEK_END));
    long result = ftell(file); assert(result >= 0); return result;
}

static const SourceSpan span = {.file_name = "resource-state.euc", .start = {0, 1, 1}, .end = {1, 1, 2}};

typedef struct Fixture {
    SemanticContext context;
    Generator generator;
    FILE *diagnostics, *output, *globals, *functions;
} Fixture;

static void open_fixture(Fixture *f)
{
    *f = (Fixture){0};
    f->diagnostics = tmpfile(); f->output = tmpfile();
    f->globals = tmpfile(); f->functions = tmpfile();
    assert(f->diagnostics && f->output && f->globals && f->functions);
    diagnostics_init(&f->context.diagnostics, f->diagnostics);
    f->generator = (Generator){.context = &f->context, .out = f->output,
        .globals = f->globals, .functions = f->functions};
}

static void close_fixture(Fixture *f)
{
    check(!live, "every backend temporary stream must be closed");
    fclose(f->diagnostics); fclose(f->output); fclose(f->globals); fclose(f->functions);
}

static void record_state(void)
{
    for (unsigned borrowed = 0; borrowed < 2; borrowed++)
        for (unsigned mode = 0; mode < 4; mode++) {
            reset(mode == 1 ? 1 : 0);
            Fixture f; open_fixture(&f);
            AstNode syntax = {.kind = AST_RECORD_TYPE, .span = span};
            RecordTemplate definition = {.syntax = &syntax};
            RecordLayout record = {.definition = &definition, .id = 1,
                .defaults = true, .native_name = "TestRecord"};
            CleanupScope outer = {.id = 9};
            f.generator.cleanup = &outer;
            f.generator.borrowed_values = borrowed != 0;
            f.generator.routines_ready = true;
            fail_flush = mode == 2; fail_seek = mode == 3;
            cgen_ensure_record_helpers(&f.generator, &record);
            check(calls == 1, "record helper must attempt its staging file");
            check(f.generator.failed == (mode != 0), "record staging failure must be reported");
            check(f.context.diagnostics.errors == (mode != 0), "record failure must report one diagnostic");
            check(f.generator.out == f.output, "record helper must restore the output stream");
            check(f.generator.cleanup == &outer, "record helper must restore the cleanup scope");
            check(f.generator.borrowed_values == (borrowed != 0), "record helper must restore borrowed-values mode");
            close_fixture(&f);
        }
}

static void routine_state(void)
{
    for (unsigned nested = 0; nested < 2; nested++)
        for (unsigned mode = 0; mode < 5; mode++) {
            reset(mode == 1 ? 1 : 0);
            Fixture f; open_fixture(&f);
            Scope scope = {0};
            AstNode body = {.kind = AST_ROUTINE_BODY, .span = span};
            AstNode declaration = {.kind = AST_PROCEDURE_DECL, .span = span, .scope = &scope,
                .as.declaration.body = mode == 2 ? NULL : &body};
            Symbol symbol = {.kind = SYMBOL_PROCEDURE, .name = "Test", .span = span,
                .declaration = &declaration, .definition = &declaration};
            Routine routine = {.id = 1, .symbol = &symbol};
            CleanupScope outer = {.id = 9};
            CleanupScope *previous = nested ? &outer : NULL;
            f.generator.cleanup = previous;
            f.generator.routines = &routine;
            fail_flush = mode == 3; fail_seek = mode == 4;
            cgen_emit_routines(&f.generator);
            check(calls == 1, "routine must attempt its staging file");
            check(f.generator.failed == (mode != 0), "routine failure must be reported");
            check(f.context.diagnostics.errors == (mode != 0), "routine failure must report one diagnostic");
            check(f.generator.out == f.output, "routine emission must restore the output stream");
            check(f.generator.cleanup == previous, "routine emission must restore the incoming cleanup scope");
            close_fixture(&f);
        }
}

static void staged_copy(const char *source)
{
    for (unsigned mode = 0; mode < 5; mode++) {
        reset(0);
        Fixture f; open_fixture(&f);
        AstNode root = {.span = span};
        FILE *input = mode == 1 ? fopen(source, "rb") : tmpfile(); assert(input);
        if (mode == 1) assert(fputc('x', input) == EOF && ferror(input));
        else { fputs("complete staged output\n", input); }
        FILE *output = mode == 4 ? fopen(source, "rb") : f.output; assert(output);
        fail_flush = mode == 2; fail_seek = mode == 3;
        cgen_copy_output(&f.generator, input, output, &root);
        check(f.generator.failed == (mode != 0), "staged I/O errors must be reported");
        check(f.context.diagnostics.errors == (mode != 0), "staged I/O failure must report one diagnostic");
        if (mode == 0) check(length(output) == 23, "a successful staged copy must contain all bytes");
        else if (mode != 4) check(length(output) == 0, "a rejected input must not copy a partial fragment");
        if (mode == 2) check(!fail_flush, "flush fault must reach the staging boundary");
        if (mode == 3) check(!fail_seek, "seek fault must reach the staging boundary");
        if (output != f.output) fclose(output);
        fclose(input); close_fixture(&f);
    }
}

static size_t pipeline(const char *path, size_t failure)
{
    reset(failure);
    FILE *diagnostics = tmpfile(), *output = tmpfile(); assert(diagnostics && output);
    ProgramContext program; program_context_init(&program, diagnostics);
    SemanticContext context = {0};
    assert(program_load(&program, path));
    assert(semantic_init(&context, diagnostics));
    assert(semantic_check_ast(&context, program.program));
    assert(semantic_resolve_names(&context) && semantic_check_expressions(&context));
    bool ok = cgen_program(&context, output, NULL, true);
    check(ok == (failure == 0), "pipeline must fail at every injected temporary-file failure");
    check(context.diagnostics.errors == (failure != 0), "pipeline must report one resource error");
    check(length(output) == 0 ? failure != 0 : failure == 0, "failed generation must not publish partial C");
    check(!live, "pipeline must close all successful temporary-file acquisitions");
    size_t total = calls;
    if (failure) check(total >= failure, "the requested failure point must be reached");
    semantic_destroy(&context); program_context_destroy(&program);
    fclose(output); fclose(diagnostics);
    return total;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    record_state(); routine_state(); staged_copy(argv[1]);
    size_t total = pipeline(argv[1], 0);
    assert(total >= 6); /* Top-level files, record staging, and routine bodies. */
    for (size_t i = 1; i <= total; i++) pipeline(argv[1], i);
    printf("%zu compiler resource/state checks, %zu failures; %zu temporary-file failure points\n", checks, failures, total);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
