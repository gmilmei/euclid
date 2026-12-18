#ifndef EUCLID_FILE_RUNTIME_H
#define EUCLID_FILE_RUNTIME_H

/* Private resources of opaque built-in file modules; never language values. */
typedef struct EucFileResource {
    EucStream stream;
    const char *source_file;
    size_t line, column;
} EucFileResource;

static inline EucFileResource *euc_file_resource(uint64_t *handle,
    EucFileResource *closed, EUC_LOCATION)
{
    EucFileResource *resource = *handle ? (EucFileResource *)(uintptr_t)*handle : closed;
    resource->source_file = file; resource->line = line; resource->column = column;
    return resource;
}

static inline EucIOStatus euc_file_open(uint64_t *handle, const uint32_t *name,
    size_t count, EucStreamMode mode, bool binary, EUC_LOCATION)
{
    EucFileResource closed = {0};
    EucFileResource *resource = euc_file_resource(handle, &closed, EUC_HERE);
    EucStream *stream = &resource->stream;
    if (euc_stream_prepare_open(stream, mode, EUC_HERE).code != EUC_IO_OK) return stream->status;
    size_t bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t c = name[i];
        if (!c || c > UINT32_C(0x10ffff) || (c >= 0xd800 && c <= 0xdfff)) {
            euc_stream_error(stream, EUC_IO_INVALID_NAME, "file name requires nonzero Unicode scalar values", false, EUC_HERE);
            return stream->status;
        }
        size_t size = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (bytes > SIZE_MAX - size - 1) {
            euc_stream_error(stream, EUC_IO_INVALID_NAME, "file name is too long", false, EUC_HERE);
            return stream->status;
        }
        bytes += size;
    }
    char *path = malloc(bytes + 1);
    if (!path) {
        euc_stream_error(stream, EUC_IO_NO_MEMORY, "out of memory while opening a file", false, EUC_HERE);
        return stream->status;
    }
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        unsigned char encoded[4];
        size_t length = euc_utf8_encode(name[i], encoded);
        memcpy(path + offset, encoded, length); offset += length;
    }
    path[offset] = 0;
    EucFileResource *owned = malloc(sizeof *owned);
    if (!owned) {
        free(path);
        euc_stream_error(stream, EUC_IO_NO_MEMORY, "out of memory while opening a file", false, EUC_HERE);
        return stream->status;
    }
    *owned = *resource;
    EucIOStatus status = euc_stream_open_path(&owned->stream, path, mode, binary, EUC_HERE);
    if (status.code != EUC_IO_OK) { free(owned); return status; }
    *handle = (uint64_t)(uintptr_t)owned;
    return status;
}

static inline EucIOStatus euc_file_close(uint64_t *handle, EUC_LOCATION)
{
    if (!*handle) return (EucIOStatus){0};
    EucFileResource *resource = (EucFileResource *)(uintptr_t)*handle;
    EucIOStatus status = euc_io_close(&resource->stream, EUC_HERE);
    free(resource); *handle = 0;
    return status;
}
static inline EucIOStatus euc_file_flush(uint64_t *handle, EUC_LOCATION)
{
    EucFileResource closed = {0};
    return euc_io_flush(&euc_file_resource(handle, &closed, EUC_HERE)->stream, EUC_HERE);
}
static inline EucIOStatus euc_file_is_open(uint64_t *handle, bool *opened, EUC_LOCATION)
{
    (void)file; (void)line; (void)column;
    *opened = *handle != 0;
    return (EucIOStatus){0};
}
static inline EucIOStatus euc_file_eof(uint64_t *handle, bool *ended, EUC_LOCATION)
{
    EucFileResource closed = {0};
    return euc_io_eof(&euc_file_resource(handle, &closed, EUC_HERE)->stream, ended, EUC_HERE);
}
static inline EucIOStatus euc_file_eoln(uint64_t *handle, bool *ended, EUC_LOCATION)
{
    EucFileResource closed = {0};
    return euc_io_eoln(&euc_file_resource(handle, &closed, EUC_HERE)->stream, ended, EUC_HERE);
}
static inline void euc_file_finalize(uint64_t *handle)
{
    if (!*handle) return;
    EucFileResource *resource = (EucFileResource *)(uintptr_t)*handle;
    const char *file = resource->source_file;
    size_t line = resource->line, column = resource->column;
    EucIOStatus status = euc_file_close(handle, file, line, column);
    if (status.code != EUC_IO_OK) {
        fprintf(stderr, "%s:%zu:%zu: error: %s: %s\n", file, line, column,
            status.message, strerror(status.host_error));
        exit(EXIT_FAILURE);
    }
}

#endif
