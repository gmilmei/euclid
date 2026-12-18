#ifndef EUCLID_SOURCE_H
#define EUCLID_SOURCE_H

#include <stddef.h>
#include <stdbool.h>
#include <string.h>

typedef struct SourcePosition {
    size_t byte_offset;
    size_t line;
    size_t column;
} SourcePosition;

typedef struct SourceSpan {
    const char *file_name;
    SourcePosition start;
    SourcePosition end;
} SourceSpan;

static inline bool source_same_file(SourceSpan a, SourceSpan b)
{
    return a.file_name == b.file_name ||
        (a.file_name && b.file_name && strcmp(a.file_name, b.file_name) == 0);
}

struct Diagnostics;
bool source_read_file(const char *path, char **source, size_t *length,
                       struct Diagnostics *diagnostics);

#endif
