#include "source.h"
#include "diagnostics.h"
#include <errno.h>
#include <stdlib.h>

bool source_read_file(const char *path, char **source, size_t *length,
                       Diagnostics *diagnostics)
{
    SourceSpan span = {.file_name = path, .start = {0, 1, 1}, .end = {0, 1, 1}};
    *source = NULL;
    *length = 0;
    FILE *file = fopen(path, "rb");
    if (!file) {
        diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, span,
                        "cannot open source file: %s", strerror(errno));
        return false;
    }
    size_t capacity = 4096;
    char *text = malloc(capacity);
    if (!text) goto memory_error;
    for (;;) {
        size_t n = fread(text + *length, 1, capacity - *length, file);
        *length += n;
        if (!n) break;
        if (*length == capacity) {
            if (capacity > (size_t)-1 / 2) {
                diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, span,
                                "source file is too large");
                free(text); fclose(file); return false;
            }
            capacity *= 2;
            char *grown = realloc(text, capacity);
            if (!grown) { free(text); goto memory_error; }
            text = grown;
        }
    }
    if (ferror(file)) {
        diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, span,
                        "cannot read source file: %s", strerror(errno));
        free(text); fclose(file); return false;
    }
    fclose(file);
    *source = text;
    return true;
memory_error:
    diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, span,
                    "out of memory while reading source");
    fclose(file);
    return false;
}
