#define _XOPEN_SOURCE 700
#include "program.h"
#include <errno.h>
#include <stdlib.h>

struct ProgramUnit {
    char *path, *source;
    size_t length;
    AstNode *root, *wrapper, *next_include;
    struct ProgramUnit *parent, *next;
    bool done;
};

void program_context_init(ProgramContext *context, FILE *diagnostics)
{
    *context = (ProgramContext){0};
    ast_context_init(&context->ast, diagnostics);
    diagnostics_init(&context->diagnostics, diagnostics);
}

void program_context_destroy(ProgramContext *context)
{
    ast_context_destroy(&context->ast);
    ProgramUnit *unit = context->units;
    while (unit) {
        ProgramUnit *next = unit->next;
        free(unit->path);
        free(unit->source);
        free(unit);
        unit = next;
    }
    for (size_t i = 0; i < context->include_directory_count; i++)
        free(context->include_directories[i]);
    free(context->include_directories);
    *context = (ProgramContext){0};
}

bool program_add_include_directory(ProgramContext *context, const char *path)
{
    if (context->units || context->program || !path || !*path) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, (SourceSpan){0},
            "include directories must be nonempty and configured before loading");
        return false;
    }
    size_t count = context->include_directory_count;
    char *copy = strdup(path);
    char **directories = copy && count < SIZE_MAX / sizeof(*directories) ?
        realloc(context->include_directories, (count + 1) * sizeof(*directories)) : NULL;
    if (!directories) {
        free(copy);
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, (SourceSpan){0},
            "out of memory while recording include directory");
        return false;
    }
    context->include_directories = directories;
    context->include_directories[count] = copy;
    context->include_directory_count++;
    return true;
}

static AstNode *node(ProgramContext *context, AstKind kind, SourceSpan span)
{
    AstNode *result = calloc(1, sizeof(*result));
    if (!result) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while loading program");
        return NULL;
    }
    result->kind = kind;
    result->span = span;
    result->next_allocated = context->ast.nodes;
    context->ast.nodes = result;
    return result;
}

static char *filename(ProgramContext *context, AstNode *literal)
{
    size_t length = literal->as.literal.length;
    char *path = malloc(length + 1);
    if (!path) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, literal->span,
                        "out of memory while decoding include filename");
        return NULL;
    }
    size_t count = 0;
    for (size_t i = 1; i + 1 < length; i++) {
        unsigned value = (unsigned char)literal->as.literal.text[i];
        if (value == '$') {
            value = (unsigned char)literal->as.literal.text[++i];
            if (value >= '0' && value <= '9') {
                value = (value - '0') * 100 +
                    (unsigned)(literal->as.literal.text[i + 1] - '0') * 10 +
                    (unsigned)(literal->as.literal.text[i + 2] - '0');
                i += 2;
            } else if (value == 'S') value = ' ';
            else if (value == 'T') value = '\t';
            else if (value == 'N') value = '\n';
        }
        if (value < 32 || value == 127 || value > 255) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, literal->span,
                            "include filename must contain non-control bytes in the range 32..255");
            free(path);
            return NULL;
        }
        path[count++] = (char)value;
    }
    path[count] = 0;
    if (!count) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, literal->span,
                        "include filename must not be empty");
        free(path);
        return NULL;
    }
    return path;
}

static bool absent(int error)
{
    return error == ENOENT || error == ENOTDIR;
}

static char *resolve_path(ProgramContext *context, const char *path, SourceSpan via)
{
    SourceSpan where = via.file_name ? via :
        (SourceSpan){.file_name = path, .start = {0, 1, 1}, .end = {0, 1, 1}};
    char *canonical = realpath(path, NULL);
    if (canonical) return canonical;
    int error = errno;
    if (via.file_name && path[0] != '/' && absent(error)) {
        for (size_t i = 0; i < context->include_directory_count; i++) {
            const char *directory = context->include_directories[i];
            size_t prefix = strlen(directory), length = strlen(path);
            char *candidate = length < SIZE_MAX - 1 && prefix <= SIZE_MAX - length - 2 ?
                malloc(prefix + length + 2) : NULL;
            if (!candidate) {
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, where,
                    "out of memory while resolving include path");
                return NULL;
            }
            memcpy(candidate, directory, prefix);
            candidate[prefix] = '/';
            memcpy(candidate + prefix + 1, path, length + 1);
            canonical = realpath(candidate, NULL);
            int candidate_error = errno;
            if (!canonical && !absent(candidate_error)) {
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, where,
                    "cannot resolve source file '%s': %s", candidate, strerror(candidate_error));
                free(candidate);
                context->io_error = true;
                return NULL;
            }
            free(candidate);
            if (canonical) return canonical;
        }
    }
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, where,
        "cannot resolve source file '%s': %s", path, strerror(error));
    context->io_error = true;
    return NULL;
}

static ProgramUnit *load_unit(ProgramContext *context, const char *path, SourceSpan via)
{
    char *canonical = resolve_path(context, path, via);
    if (!canonical) return NULL;
    for (ProgramUnit *unit = context->units; unit; unit = unit->next)
        if (strcmp(unit->path, canonical) == 0) { free(canonical); return unit; }
    ProgramUnit *unit = calloc(1, sizeof(*unit));
    if (!unit) {
        SourceSpan where = via.file_name ? via :
            (SourceSpan){.file_name = canonical, .start = {0, 1, 1}, .end = {0, 1, 1}};
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, where,
                        "out of memory while recording compilation unit");
        free(canonical);
        return NULL;
    }
    unit->path = canonical;
    unit->next = context->units;
    context->units = unit;
    context->unit_count++;
    if (!source_read_file(unit->path, &unit->source, &unit->length, &context->diagnostics)) {
        context->io_error = true;
        return NULL;
    }
    TokenBuffer tokens = {0};
    if (lexer_scan_options(unit->path, unit->source, unit->length, &tokens,
        context->diagnostics.stream, context->enable_real))
        unit->root = ast_parse_program(&context->ast, &tokens);
    token_buffer_free(&tokens);
    if (!unit->root) return NULL;
    unit->wrapper = node(context, AST_UNIT, unit->root->span);
    if (!unit->wrapper) return NULL;
    unit->wrapper->as.single.value = unit->root;
    unit->next_include = unit->root->as.program.includes;
    return unit;
}

AstNode *program_load(ProgramContext *context, const char *path)
{
    if (context->units || context->program) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR,
            (SourceSpan){.file_name = path, .start = {0, 1, 1}, .end = {0, 1, 1}},
            "program loading requires a fresh context");
        return NULL;
    }
    ProgramUnit *main = load_unit(context, path, (SourceSpan){0});
    if (!main) return NULL;
    AstNode *program = node(context, AST_PROGRAM, main->root->span);
    if (!program) return NULL;
    AstNode **tail = &program->as.program.declarations;
    ProgramUnit *active = main;
    while (active) {
        AstNode *include = active->next_include;
        if (!include) {
            active->done = true;
            *tail = active->wrapper;
            tail = &active->wrapper->next;
            active = active->parent;
            continue;
        }
        active->next_include = include->next;
        char *name = filename(context, include->as.include.path);
        if (!name) return NULL;
        ProgramUnit *unit = load_unit(context, name, include->span);
        free(name);
        if (!unit) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE,
                            include->span, "included from here");
            return NULL;
        }
        include->as.include.unit = unit->wrapper;
        /* Keep the include edge even when its target is active. All unit
         * declarations are collected before resolving their namespaces. */
        if (unit->done || unit->parent || unit == main) continue;
        unit->parent = active;
        active = unit;
    }
    context->program = program;
    return program;
}

const char *program_source(const ProgramContext *context, const char *path, size_t *length)
{
    for (const ProgramUnit *unit = context->units; unit; unit = unit->next)
        if (!strcmp(unit->path, path)) { *length = unit->length; return unit->source; }
    *length = 0;
    return NULL;
}

bool program_visit_sources(const ProgramContext *context,
    ProgramSourceVisitor visitor, void *user)
{
    if (!context || !visitor) return false;
    for (const ProgramUnit *unit = context->units; unit; unit = unit->next)
        if (!visitor(unit->path, unit->source, unit->length, unit->wrapper, user))
            return false;
    return true;
}
