#ifndef EUCLID_IO_RUNTIME_H
#define EUCLID_IO_RUNTIME_H

/* Private stream kernel, included by euclid_runtime.h after euc_fail.
 * euc_io_* entry points start an operation and return explicit status.
 * Stream/binary helpers share that status and preserve the first failure. */
#include <errno.h>

typedef enum EucStreamMode {
    EUC_STREAM_READ, EUC_STREAM_WRITE, EUC_STREAM_APPEND
} EucStreamMode;

typedef enum EucIOCode {
    EUC_IO_OK, EUC_IO_END, EUC_IO_INVALID_DATA, EUC_IO_RANGE,
    EUC_IO_NOT_OPEN, EUC_IO_WRONG_MODE, EUC_IO_ALREADY_OPEN,
    EUC_IO_INVALID_NAME, EUC_IO_NO_MEMORY, EUC_IO_HOST_ERROR
} EucIOCode;

typedef struct EucIOStatus {
    EucIOCode code;
    int host_error;
    const char *message, *source_file;
    size_t line, column;
    bool stream_name;
} EucIOStatus;

typedef struct EucStream {
    FILE *file;
    const char *name;
    bool readable, writable, owned, binary;
    EucIOStatus status;
} EucStream;

static inline EucStream euc_stream_standard_input(void)
{
    return (EucStream){.file = stdin, .name = "standard input", .readable = true};
}
static inline EucStream euc_stream_standard_output(void)
{
    return (EucStream){.file = stdout, .name = "standard output", .writable = true};
}

static inline void euc_stream_print_name(const unsigned char *name, size_t length)
{
    fputs("file '", stderr);
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = name[i];
        if (c == '\n') fputs("\\n", stderr);
        else if (c == '\r') fputs("\\r", stderr);
        else if (c == '\t') fputs("\\t", stderr);
        else if (c == '\\' || c == '\'') { fputc('\\', stderr); fputc(c, stderr); }
        else if (c < 32 || c == 127) fprintf(stderr, "\\x%02x", (unsigned)c);
        else fputc(c, stderr);
    }
    fputc('\'', stderr);
}

static inline bool euc_stream_error(EucStream *stream, EucIOCode code,
    const char *message, bool name, EUC_LOCATION)
{
    if (stream->status.code == EUC_IO_OK)
        stream->status = (EucIOStatus){.code = code, .message = message,
            .host_error = code == EUC_IO_HOST_ERROR ? errno : 0,
            .source_file = file, .line = line, .column = column, .stream_name = name};
    return false;
}

static inline void euc_stream_begin(EucStream *stream)
{
    stream->status = (EucIOStatus){0};
    if (stream->file) clearerr(stream->file);
}

/* Only compatibility adapters and implicit finalization choose to diagnose. */
static inline void euc_stream_check(const EucStream *stream, EUC_LOCATION)
{
    const EucIOStatus *status = &stream->status;
    if (status->code == EUC_IO_OK) return;
    fprintf(stderr, "%s:%zu:%zu: error: %s", file, line, column, status->message);
    if (status->stream_name) {
        fputc(' ', stderr);
        if (stream->owned && stream->name)
            euc_stream_print_name((const unsigned char *)stream->name, strlen(stream->name));
        else fputs(stream->name ? stream->name : "closed stream", stderr);
    }
    if (stream->owned && status->host_error) fprintf(stderr, ": %s", strerror(status->host_error));
    fputc('\n', stderr);
    exit(EXIT_FAILURE);
}

static inline FILE *euc_stream_file(EucStream *stream, bool reading, EUC_LOCATION)
{
    if (stream->status.code != EUC_IO_OK) return NULL;
    if (!stream->file) {
        euc_stream_error(stream, EUC_IO_NOT_OPEN, "file is not open", false, EUC_HERE);
        return NULL;
    }
    if (reading ? !stream->readable : !stream->writable) {
        euc_stream_error(stream, EUC_IO_WRONG_MODE,
            reading ? "file is not open for reading" : "file is not open for writing", false, EUC_HERE);
        return NULL;
    }
    return stream->file;
}

static inline EucIOStatus euc_stream_prepare_open(EucStream *stream, EucStreamMode mode, EUC_LOCATION)
{
    euc_stream_begin(stream);
    if (stream->file) euc_stream_error(stream, EUC_IO_ALREADY_OPEN, "file is already open", false, EUC_HERE);
    else if (mode != EUC_STREAM_READ && mode != EUC_STREAM_WRITE && mode != EUC_STREAM_APPEND)
        euc_stream_error(stream, EUC_IO_WRONG_MODE, "invalid file opening mode", false, EUC_HERE);
    return stream->status;
}

/* Transfer a validated, allocated path into the stream without copying it. */
static inline EucIOStatus euc_stream_open_path(EucStream *stream, char *path,
    EucStreamMode mode, bool binary, EUC_LOCATION)
{
    FILE *opened = fopen(path, mode == EUC_STREAM_READ ? "rb" : mode == EUC_STREAM_WRITE ? "wb" : "ab");
    if (!opened) {
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot open file", false, EUC_HERE);
        free(path);
        return stream->status;
    }
    *stream = (EucStream){.file = opened, .name = path, .readable = mode == EUC_STREAM_READ,
        .writable = mode != EUC_STREAM_READ, .owned = true, .binary = binary};
    return stream->status;
}

static inline EucIOStatus euc_io_open(EucStream *stream, const unsigned char *name,
    size_t length, EucStreamMode mode, bool binary, EUC_LOCATION)
{
    if (euc_stream_prepare_open(stream, mode, EUC_HERE).code != EUC_IO_OK) return stream->status;
    if (length == SIZE_MAX || (length && (!name || memchr(name, 0, length))))
        euc_stream_error(stream, EUC_IO_INVALID_NAME, "file name contains a null character or has an invalid length", false, EUC_HERE);
    if (stream->status.code != EUC_IO_OK) return stream->status;
    char *path = malloc(length + 1);
    if (!path) {
        euc_stream_error(stream, EUC_IO_NO_MEMORY, "out of memory while opening a file", false, EUC_HERE);
        return stream->status;
    }
    if (length) memcpy(path, name, length);
    path[length] = 0;
    return euc_stream_open_path(stream, path, mode, binary, EUC_HERE);
}

static inline EucIOStatus euc_io_close(EucStream *stream, EUC_LOCATION)
{
    euc_stream_begin(stream);
    if (!stream->file) return stream->status;
    if (!stream->owned) {
        euc_stream_error(stream, EUC_IO_WRONG_MODE, "cannot close a borrowed standard stream", false, EUC_HERE);
        return stream->status;
    }
    if (fclose(stream->file)) euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot close file", false, EUC_HERE);
    EucIOStatus status = stream->status;
    free((void *)stream->name);
    *stream = (EucStream){.status = status};
    return status;
}

static inline size_t euc_stream_read_bytes(EucStream *stream, unsigned char *buffer,
    size_t count, EUC_LOCATION)
{
    FILE *input = euc_stream_file(stream, true, EUC_HERE);
    if (!input || !count) return 0;
    size_t found = fread(buffer, 1, count, input);
    if (found != count) euc_stream_error(stream,
        ferror(input) ? EUC_IO_HOST_ERROR : EUC_IO_END,
        ferror(input) ? "cannot read" : "unexpected end of", true, EUC_HERE);
    return found;
}
static inline void euc_stream_write_bytes(EucStream *stream, const unsigned char *bytes, size_t length, EUC_LOCATION)
{
    FILE *output = euc_stream_file(stream, false, EUC_HERE);
    if (output && length && fwrite(bytes, 1, length, output) != length)
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot write", true, EUC_HERE);
}
static inline void euc_stream_write_signed(EucStream *stream, int64_t value, EUC_LOCATION)
{
    FILE *output = euc_stream_file(stream, false, EUC_HERE);
    if (output && fprintf(output, "%" PRId64, value) < 0)
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot write", true, EUC_HERE);
}
static inline void euc_stream_write_real(EucStream *stream, double value, EUC_LOCATION)
{
    FILE *output = euc_stream_file(stream, false, EUC_HERE);
    if (output && fprintf(output, "%.17g", value) < 0)
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot write", true, EUC_HERE);
}
static inline void euc_stream_write_unsigned(EucStream *stream, uint64_t value, EUC_LOCATION)
{
    FILE *output = euc_stream_file(stream, false, EUC_HERE);
    if (output && fprintf(output, "%" PRIu64, value) < 0)
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot write", true, EUC_HERE);
}
static inline void euc_stream_write_boolean(EucStream *stream, bool value, EUC_LOCATION)
{
    euc_stream_write_bytes(stream, (const unsigned char *)(value ? "true" : "false"), value ? 4 : 5, EUC_HERE);
}
static inline void euc_stream_write_char(EucStream *stream, uint32_t value, EUC_LOCATION)
{
    unsigned char bytes[4];
    size_t length = euc_utf8_encode(value, bytes);
    euc_stream_write_bytes(stream, bytes, length, EUC_HERE);
}
static inline void euc_stream_flush_output(EucStream *stream, EUC_LOCATION)
{
    FILE *output = euc_stream_file(stream, false, EUC_HERE);
    if (output && fflush(output)) euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot flush", true, EUC_HERE);
}
static inline void euc_stream_write_newline(EucStream *stream, EUC_LOCATION)
{
    euc_stream_write_bytes(stream, (const unsigned char *)"\n", 1, EUC_HERE);
    euc_stream_flush_output(stream, EUC_HERE);
}
static inline int euc_stream_input_get(EucStream *stream, EUC_LOCATION)
{
    FILE *input = euc_stream_file(stream, true, EUC_HERE);
    if (!input) return EOF;
    int c = fgetc(input);
    if (c == EOF && ferror(input)) euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot read", true, EUC_HERE);
    return c;
}
static inline bool euc_input_space(int c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}
static inline void euc_stream_input_unget(EucStream *stream, int c, EUC_LOCATION)
{
    if (c == EOF) return;
    FILE *input = euc_stream_file(stream, true, EUC_HERE);
    if (input && ungetc(c, input) == EOF)
        euc_stream_error(stream, EUC_IO_HOST_ERROR, "cannot buffer", true, EUC_HERE);
}
static inline int euc_stream_input_peek(EucStream *stream, EUC_LOCATION)
{
    if (stream->file == stdin) {
        EucStream output = euc_stream_standard_output();
        euc_stream_flush_output(&output, EUC_HERE);
        if (output.status.code != EUC_IO_OK) {
            output.status.message = "cannot flush standard output";
            output.status.stream_name = false;
            stream->status = output.status; return EOF;
        }
    }
    int c = euc_stream_input_get(stream, EUC_HERE);
    euc_stream_input_unget(stream, c, EUC_HERE);
    return c;
}
static inline bool euc_stream_input_eof(EucStream *stream, EUC_LOCATION)
{
    return euc_stream_input_peek(stream, EUC_HERE) == EOF;
}
static inline bool euc_stream_input_eoln(EucStream *stream, EUC_LOCATION)
{
    int c = euc_stream_input_peek(stream, EUC_HERE);
    return c == EOF || c == '\n' || c == '\r';
}
static inline int euc_stream_input_first(EucStream *stream, EUC_LOCATION)
{
    int c;
    do { c = euc_stream_input_get(stream, EUC_HERE); } while (euc_input_space(c));
    if (c == EOF) euc_stream_error(stream, EUC_IO_END, "unexpected end of", true, EUC_HERE);
    return c;
}
static inline uint64_t euc_stream_input_magnitude(EucStream *stream, bool is_unsigned, bool *negative, EUC_LOCATION)
{
    int c = euc_stream_input_first(stream, EUC_HERE);
    if (stream->status.code != EUC_IO_OK) return 0;
    bool minus = c == '-';
    if (c == '+' || c == '-') c = euc_stream_input_get(stream, EUC_HERE);
    if (is_unsigned && minus) return euc_stream_error(stream, EUC_IO_RANGE, "negative input is not allowed for an unsigned integer", false, EUC_HERE);
    if (c < '0' || c > '9') return euc_stream_error(stream, EUC_IO_INVALID_DATA, "expected a decimal integer on", true, EUC_HERE);
    uint64_t limit = is_unsigned ? UINT64_MAX : minus ? UINT64_C(9223372036854775808) : INT64_MAX;
    uint64_t cutoff = limit / 10, last = limit % 10, value = 0;
    do {
        unsigned digit = (unsigned)(c - '0');
        if (value > cutoff || (value == cutoff && digit > last))
            return euc_stream_error(stream, EUC_IO_RANGE, "integer input is outside the runtime type's range", false, EUC_HERE);
        value = value * 10 + digit;
        c = euc_stream_input_get(stream, EUC_HERE);
    } while (c >= '0' && c <= '9');
    if (c != EOF && !euc_input_space(c)) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "expected a decimal integer on", true, EUC_HERE);
    euc_stream_input_unget(stream, c, EUC_HERE);
    if (negative) *negative = minus;
    return value;
}
static inline int64_t euc_stream_input_signed(EucStream *stream, EUC_LOCATION)
{
    bool negative = false;
    uint64_t value = euc_stream_input_magnitude(stream, false, &negative, EUC_HERE);
    if (negative && value == UINT64_C(9223372036854775808)) return INT64_MIN;
    return negative ? -(int64_t)value : (int64_t)value;
}
static inline uint64_t euc_stream_input_unsigned(EucStream *stream, EUC_LOCATION)
{
    return euc_stream_input_magnitude(stream, true, NULL, EUC_HERE);
}
static inline double euc_stream_input_real(EucStream *stream, EUC_LOCATION)
{
    size_t length = 0, capacity = 64;
    char *word = malloc(capacity);
    if (!word) {
        euc_stream_error(stream, EUC_IO_NO_MEMORY, "cannot allocate Real input token", false, EUC_HERE);
        return 0.0;
    }
    int c = euc_stream_input_first(stream, EUC_HERE);
    while (c != EOF && !euc_input_space(c)) {
        if (length == capacity - 1) {
            char *larger = capacity <= SIZE_MAX / 2 ? realloc(word, capacity * 2) : NULL;
            if (!larger) {
                free(word);
                euc_stream_error(stream, EUC_IO_NO_MEMORY, "cannot allocate Real input token", false, EUC_HERE);
                return 0.0;
            }
            word = larger; capacity *= 2;
        }
        word[length++] = (char)c;
        c = euc_stream_input_get(stream, EUC_HERE);
    }
    euc_stream_input_unget(stream, c, EUC_HERE);
    word[length] = '\0';
    char *end;
    errno = 0;
    double value = strtod(word, &end);
    int error = errno;
    if (end == word || end != word + length)
        euc_stream_error(stream, EUC_IO_INVALID_DATA, "expected a Real value on", true, EUC_HERE);
    else if (error == ERANGE && isinf(value))
        euc_stream_error(stream, EUC_IO_RANGE, "Real input is outside the Binary64 range on", true, EUC_HERE);
    free(word);
    return value;
}
static inline bool euc_stream_input_boolean(EucStream *stream, EUC_LOCATION)
{
    char word[6];
    size_t length = 0;
    int c = euc_stream_input_first(stream, EUC_HERE);
    while (c != EOF && !euc_input_space(c)) {
        if (length == 5) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "expected true or false on", true, EUC_HERE);
        word[length++] = (char)c;
        c = euc_stream_input_get(stream, EUC_HERE);
    }
    word[length] = '\0';
    euc_stream_input_unget(stream, c, EUC_HERE);
    if (length == 4 && !memcmp(word, "true", 4)) return true;
    if (length == 5 && !memcmp(word, "false", 5)) return false;
    return euc_stream_error(stream, EUC_IO_INVALID_DATA, "expected true or false on", true, EUC_HERE);
    return false;
}
static inline uint32_t euc_stream_input_char(EucStream *stream, EUC_LOCATION)
{
    int first = euc_stream_input_get(stream, EUC_HERE);
    if (first == EOF) return euc_stream_error(stream, EUC_IO_END, "unexpected end of", true, EUC_HERE);
    if (first < 0x80) return (uint32_t)first;
    unsigned count = first >= 0xc2 && first <= 0xdf ? 2 :
        first >= 0xe0 && first <= 0xef ? 3 : first >= 0xf0 && first <= 0xf4 ? 4 : 0;
    if (!count) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "invalid UTF-8 character on", true, EUC_HERE);
    uint32_t value = (uint32_t)first & (count == 2 ? 0x1fu : count == 3 ? 0x0fu : 0x07u);
    for (unsigned i = 1; i < count; i++) {
        int c = euc_stream_input_get(stream, EUC_HERE);
        if (c == EOF) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "incomplete UTF-8 character on", true, EUC_HERE);
        if (c < 0x80 || c > 0xbf) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "invalid UTF-8 character on", true, EUC_HERE);
        value = (value << 6) | ((uint32_t)c & 0x3fu);
    }
    if ((count == 2 && value < 0x80) || (count == 3 && value < 0x800) ||
        (count == 4 && value < 0x10000) || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
        return euc_stream_error(stream, EUC_IO_INVALID_DATA, "invalid UTF-8 character on", true, EUC_HERE);
    return value;
}
static inline void euc_stream_input_line(EucStream *stream, bool had_arguments, EUC_LOCATION)
{
    bool consumed = false;
    for (;;) {
        int c = euc_stream_input_get(stream, EUC_HERE);
        if (c == '\n') return;
        if (c == '\r') {
            c = euc_stream_input_get(stream, EUC_HERE);
            if (c != '\n') euc_stream_input_unget(stream, c, EUC_HERE);
            return;
        }
        if (c == EOF) {
            if (!had_arguments && !consumed) euc_stream_error(stream, EUC_IO_END, "unexpected end of", true, EUC_HERE);
            return;
        }
        consumed = true;
    }
}

/* Binary values have a fixed wire format, independent of C object layout. */
static inline bool euc_binary_require(EucStream *stream, bool reading, EUC_LOCATION)
{
    if (!euc_stream_file(stream, reading, EUC_HERE)) return false;
    if (!stream->binary) return euc_stream_error(stream, EUC_IO_WRONG_MODE, "binary operation requires a binary file", false, EUC_HERE);
    return true;
}

static inline size_t euc_binary_read_bytes(EucStream *stream, unsigned char *buffer,
    size_t count, EUC_LOCATION)
{
    if (!euc_binary_require(stream, true, EUC_HERE)) return 0;
    return euc_stream_read_bytes(stream, buffer, count, EUC_HERE);
}
static inline void euc_binary_write_bytes(EucStream *stream, const unsigned char *buffer,
    size_t count, EUC_LOCATION)
{
    if (!euc_binary_require(stream, false, EUC_HERE)) return;
    euc_stream_write_bytes(stream, buffer, count, EUC_HERE);
}
static inline uint64_t euc_binary_read_word(EucStream *stream, size_t bytes, EUC_LOCATION)
{
    unsigned char buffer[8];
    if (euc_binary_read_bytes(stream, buffer, bytes, EUC_HERE) != bytes) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < bytes; ++i) value |= (uint64_t)buffer[i] << (8 * i);
    return value;
}
static inline void euc_binary_write_word(EucStream *stream, uint64_t value, size_t bytes, EUC_LOCATION)
{
    unsigned char buffer[8];
    for (size_t i = 0; i < bytes; ++i) buffer[i] = (unsigned char)(value >> (8 * i));
    euc_binary_write_bytes(stream, buffer, bytes, EUC_HERE);
}
static inline unsigned char euc_binary_read_byte(EucStream *stream, EUC_LOCATION)
{
    return (unsigned char)euc_binary_read_word(stream, 1, EUC_HERE);
}
static inline void euc_binary_write_byte(EucStream *stream, uint64_t value, EUC_LOCATION)
{
    if (value > 255) { euc_stream_error(stream, EUC_IO_RANGE, "binary byte must be in 0 .. 255", false, EUC_HERE); return; }
    euc_binary_write_word(stream, value, 1, EUC_HERE);
}
static inline uint64_t euc_binary_read_unsigned(EucStream *stream, EUC_LOCATION)
{
    return euc_binary_read_word(stream, 8, EUC_HERE);
}
static inline void euc_binary_write_unsigned(EucStream *stream, uint64_t value, EUC_LOCATION)
{
    euc_binary_write_word(stream, value, 8, EUC_HERE);
}
static inline int64_t euc_binary_read_signed(EucStream *stream, EUC_LOCATION)
{
    uint64_t value = euc_binary_read_unsigned(stream, EUC_HERE);
    return value <= INT64_MAX ? (int64_t)value : INT64_MIN + (int64_t)(value - (UINT64_C(1) << 63));
}
static inline void euc_binary_write_signed(EucStream *stream, int64_t value, EUC_LOCATION)
{
    euc_binary_write_unsigned(stream, (uint64_t)value, EUC_HERE);
}
static inline bool euc_binary_read_boolean(EucStream *stream, EUC_LOCATION)
{
    uint64_t value = euc_binary_read_word(stream, 1, EUC_HERE);
    if (value > 1) return euc_stream_error(stream, EUC_IO_INVALID_DATA, "binary Boolean must be 0 or 1", false, EUC_HERE);
    return value != 0;
}
static inline void euc_binary_write_boolean(EucStream *stream, bool value, EUC_LOCATION)
{
    euc_binary_write_word(stream, value ? 1 : 0, 1, EUC_HERE);
}
static inline bool euc_binary_check_char(EucStream *stream, uint32_t value, EUC_LOCATION)
{
    if (value > UINT32_C(0x10ffff) || (value >= UINT32_C(0xd800) && value <= UINT32_C(0xdfff)))
        return euc_stream_error(stream, EUC_IO_INVALID_DATA, "binary Char is not a Unicode scalar value", false, EUC_HERE);
    return true;
}
static inline uint32_t euc_binary_read_char(EucStream *stream, EUC_LOCATION)
{
    uint32_t value = (uint32_t)euc_binary_read_word(stream, 4, EUC_HERE);
    if (!euc_binary_check_char(stream, value, EUC_HERE)) return 0;
    return value;
}
static inline void euc_binary_write_char(EucStream *stream, uint32_t value, EUC_LOCATION)
{
    if (!euc_binary_check_char(stream, value, EUC_HERE)) return;
    euc_binary_write_word(stream, value, 4, EUC_HERE);
}

static inline double euc_binary_read_real(EucStream *stream, EUC_LOCATION)
{
    return euc_real_from_bits(euc_binary_read_word(stream, 8, EUC_HERE));
}
static inline void euc_binary_write_real(EucStream *stream, double value, EUC_LOCATION)
{
    euc_binary_write_word(stream, euc_real_bits(value), 8, EUC_HERE);
}

/* Typed adapters share status propagation, not a runtime value dispatcher. */
#define EUC_IO_READER(name, type, operation) \
static inline EucIOStatus name(EucStream *stream, type *output, EUC_LOCATION) \
{ \
    euc_stream_begin(stream); \
    type value = operation(stream, EUC_HERE); \
    if (stream->status.code == EUC_IO_OK) *output = value; \
    return stream->status; \
}
EUC_IO_READER(euc_io_read_real, double, euc_stream_input_real)
EUC_IO_READER(euc_io_read_binary_real, double, euc_binary_read_real)
EUC_IO_READER(euc_io_read_signed, int64_t, euc_stream_input_signed)
EUC_IO_READER(euc_io_read_unsigned, uint64_t, euc_stream_input_unsigned)
EUC_IO_READER(euc_io_read_boolean, bool, euc_stream_input_boolean)
EUC_IO_READER(euc_io_read_char, uint32_t, euc_stream_input_char)
EUC_IO_READER(euc_io_eof, bool, euc_stream_input_eof)
EUC_IO_READER(euc_io_eoln, bool, euc_stream_input_eoln)
EUC_IO_READER(euc_io_read_binary_signed, int64_t, euc_binary_read_signed)
EUC_IO_READER(euc_io_read_binary_unsigned, uint64_t, euc_binary_read_unsigned)
EUC_IO_READER(euc_io_read_binary_boolean, bool, euc_binary_read_boolean)
EUC_IO_READER(euc_io_read_binary_char, uint32_t, euc_binary_read_char)
EUC_IO_READER(euc_io_read_binary_byte, unsigned char, euc_binary_read_byte)
#undef EUC_IO_READER

#define EUC_IO_WRITER(name, type, operation) \
static inline EucIOStatus name(EucStream *stream, type value, EUC_LOCATION) \
{ \
    euc_stream_begin(stream); \
    operation(stream, value, EUC_HERE); \
    return stream->status; \
}
EUC_IO_WRITER(euc_io_write_real, double, euc_stream_write_real)
EUC_IO_WRITER(euc_io_write_binary_real, double, euc_binary_write_real)
EUC_IO_WRITER(euc_io_write_signed, int64_t, euc_stream_write_signed)
EUC_IO_WRITER(euc_io_write_unsigned, uint64_t, euc_stream_write_unsigned)
EUC_IO_WRITER(euc_io_write_boolean, bool, euc_stream_write_boolean)
static inline EucIOStatus euc_io_write_char(EucStream *stream, uint32_t value, EUC_LOCATION)
{
    euc_stream_begin(stream);
    if (value > UINT32_C(0x10ffff) || (value >= UINT32_C(0xd800) && value <= UINT32_C(0xdfff)))
        euc_stream_error(stream, EUC_IO_INVALID_DATA, "Char is not a Unicode scalar value", false, EUC_HERE);
    else euc_stream_write_char(stream, value, EUC_HERE);
    return stream->status;
}
EUC_IO_WRITER(euc_io_write_binary_signed, int64_t, euc_binary_write_signed)
EUC_IO_WRITER(euc_io_write_binary_unsigned, uint64_t, euc_binary_write_unsigned)
EUC_IO_WRITER(euc_io_write_binary_boolean, bool, euc_binary_write_boolean)
EUC_IO_WRITER(euc_io_write_binary_char, uint32_t, euc_binary_write_char)
EUC_IO_WRITER(euc_io_write_binary_byte, uint64_t, euc_binary_write_byte)
#undef EUC_IO_WRITER

static inline EucIOStatus euc_io_flush(EucStream *stream, EUC_LOCATION)
{
    euc_stream_begin(stream);
    euc_stream_flush_output(stream, EUC_HERE);
    return stream->status;
}
static inline EucIOStatus euc_io_flush_stdout(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    return euc_io_flush(&stream, EUC_HERE);
}
static inline EucIOStatus euc_io_newline(EucStream *stream, EUC_LOCATION)
{
    euc_stream_begin(stream);
    euc_stream_write_bytes(stream, (const unsigned char *)"\n", 1, EUC_HERE);
    return stream->status;
}
static inline EucIOStatus euc_io_read_bytes(EucStream *stream, unsigned char *output,
    size_t capacity, size_t *actual, EUC_LOCATION)
{
    euc_stream_begin(stream);
    *actual = euc_binary_read_bytes(stream, output, capacity, EUC_HERE);
    return stream->status;
}
static inline EucIOStatus euc_io_write_bytes(EucStream *stream, const unsigned char *input,
    size_t count, EUC_LOCATION)
{
    euc_stream_begin(stream);
    euc_binary_write_bytes(stream, input, count, EUC_HERE);
    return stream->status;
}

/* Preserve the generated-C interface for standard streams. */
static inline void euc_write_bytes(const unsigned char *bytes, size_t length, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_bytes(&stream, bytes, length, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_write_real(double value, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_real(&stream, value, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}
static inline double euc_input_real(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    double value = euc_stream_input_real(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return value;
}

static inline void euc_write_signed(int64_t value, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_signed(&stream, value, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_write_unsigned(uint64_t value, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_unsigned(&stream, value, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_write_boolean(bool value, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_boolean(&stream, value, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_write_char(uint32_t value, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_char(&stream, value, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_flush_output(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_flush_output(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline void euc_write_newline(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_output();
    euc_stream_write_newline(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline int euc_input_get(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    int result = euc_stream_input_get(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline void euc_input_unget(int c, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    euc_stream_input_unget(&stream, c, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

static inline int euc_input_peek(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    int result = euc_stream_input_peek(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline bool euc_input_eof(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    bool result = euc_stream_input_eof(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline bool euc_input_eoln(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    bool result = euc_stream_input_eoln(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline int euc_input_first(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    int result = euc_stream_input_first(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline uint64_t euc_input_magnitude(bool is_unsigned, bool *negative, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    uint64_t result = euc_stream_input_magnitude(&stream, is_unsigned, negative, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline int64_t euc_input_signed(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    int64_t result = euc_stream_input_signed(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline uint64_t euc_input_unsigned(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    uint64_t result = euc_stream_input_unsigned(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline bool euc_input_boolean(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    bool result = euc_stream_input_boolean(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline uint32_t euc_input_char(EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    uint32_t result = euc_stream_input_char(&stream, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
    return result;
}

static inline void euc_input_line(bool had_arguments, EUC_LOCATION)
{
    EucStream stream = euc_stream_standard_input();
    euc_stream_input_line(&stream, had_arguments, EUC_HERE);
    euc_stream_check(&stream, EUC_HERE);
}

#endif
