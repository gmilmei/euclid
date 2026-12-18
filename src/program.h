#ifndef EUCLID_PROGRAM_H
#define EUCLID_PROGRAM_H

#include "ast.h"

typedef struct ProgramUnit ProgramUnit;
typedef struct ProgramContext {
    AstContext ast;
    Diagnostics diagnostics;
    ProgramUnit *units;
    AstNode *program;
    size_t unit_count;
    char **include_directories;
    size_t include_directory_count;
    bool io_error;
    bool enable_real;
} ProgramContext;

/* Owns unit ASTs and canonical file-name strings, including partial loads.
 * A semantic context using the resulting program must be destroyed first.
 * Loading is one-shot; inspect/destroy the context after any failure.
 */
void program_context_init(ProgramContext *context, FILE *diagnostics);
void program_context_destroy(ProgramContext *context);
/* Copy a search directory; configure before loading. Relative directories
 * are interpreted against the compiler process working directory. */
bool program_add_include_directory(ProgramContext *context, const char *path);
AstNode *program_load(ProgramContext *context, const char *path);

/* Borrow the original bytes retained with the loaded unit until destruction. */
const char *program_source(const ProgramContext *context, const char *path, size_t *length);

typedef bool (*ProgramSourceVisitor)(const char *path, const char *bytes,
    size_t length, const AstNode *unit, void *user);

/* Visit retained source buffers without rereading files. Also usable after
 * a failed load: bytes or unit may then be null. False stops the visit.
 * The callback must not mutate/destroy the context. Borrowed values remain
 * valid until context destruction.
 */
bool program_visit_sources(const ProgramContext *context,
    ProgramSourceVisitor visitor, void *user);

#endif
