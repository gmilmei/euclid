#include "euclid_runtime.h"
#include <assert.h>

#define HERE "stream-test.euc", 12, 7

static EucStream stream(const unsigned char *bytes, size_t count, bool binary)
{
    FILE *file = tmpfile(); assert(file);
    if (count) assert(fwrite(bytes, 1, count, file) == count);
    rewind(file);
    return (EucStream){.file = file, .name = "test input", .readable = true, .binary = binary};
}

static void text_streams(void)
{
    const unsigned char text[] = "42 true \xce\xa9\r\nnext\rlast\n";
    EucStream first = stream(text, sizeof(text) - 1, false);
    EucStream second = stream((const unsigned char *)"-7 false", 8, false);
    assert(!euc_stream_input_eof(&first, HERE));
    assert(euc_stream_input_signed(&first, HERE) == 42);
    assert(euc_stream_input_signed(&second, HERE) == -7);
    assert(euc_stream_input_boolean(&first, HERE));
    assert(!euc_stream_input_boolean(&second, HERE));
    assert(euc_stream_input_eof(&second, HERE));
    assert(euc_stream_input_char(&first, HERE) == ' ');
    assert(euc_stream_input_char(&first, HERE) == 0x3a9);
    assert(euc_stream_input_eoln(&first, HERE));
    assert(euc_stream_input_eoln(&first, HERE));
    euc_stream_input_line(&first, true, HERE);
    assert(euc_stream_input_char(&first, HERE) == 'n');
    euc_stream_input_line(&first, false, HERE);
    assert(euc_stream_input_char(&first, HERE) == 'l');
    euc_stream_input_line(&first, false, HERE);
    assert(euc_stream_input_eof(&first, HERE));
    assert(euc_stream_input_eoln(&first, HERE));
    fclose(first.file); fclose(second.file);
}

static void binary_values(void)
{
    EucStream file = stream(NULL, 0, true);
    file.writable = true;
    euc_binary_write_signed(&file, INT64_MIN, HERE);
    euc_binary_write_unsigned(&file, UINT64_MAX, HERE);
    euc_binary_write_boolean(&file, true, HERE);
    euc_binary_write_char(&file, 0x3a9, HERE);
    const unsigned char payload[] = {0, 255, 127};
    euc_binary_write_bytes(&file, payload, sizeof payload, HERE);
    euc_binary_write_bytes(&file, NULL, 0, HERE);
    euc_stream_flush_output(&file, HERE);
    rewind(file.file);
    unsigned char bytes[24];
    assert(fread(bytes, 1, sizeof bytes, file.file) == sizeof bytes);
    for (size_t i = 0; i < 7; i++) assert(bytes[i] == 0);
    assert(bytes[7] == 128);
    for (size_t i = 8; i < 16; i++) assert(bytes[i] == 255);
    const unsigned char tail[] = {1, 0xa9, 3, 0, 0, 0, 255, 127};
    assert(!memcmp(bytes + 16, tail, sizeof tail));
    rewind(file.file);
    assert(euc_binary_read_signed(&file, HERE) == INT64_MIN);
    assert(euc_binary_read_unsigned(&file, HERE) == UINT64_MAX);
    assert(euc_binary_read_boolean(&file, HERE));
    assert(euc_binary_read_char(&file, HERE) == 0x3a9);
    unsigned char block[8] = {0};
    assert(euc_binary_read_bytes(&file, block, sizeof block, HERE) == 3);
    assert(!memcmp(block, payload, sizeof payload));
    assert(euc_binary_read_bytes(&file, NULL, 0, HERE) == 0);
    assert(euc_stream_input_eof(&file, HERE));
    fclose(file.file);
    const uint64_t values[] = {0, 1, INT64_MAX, UINT64_C(1) << 63, UINT64_MAX};
    file = stream(NULL, 0, true); file.writable = true;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++)
        euc_binary_write_unsigned(&file, values[i], HERE);
    rewind(file.file);
    for (size_t i = 0; i < sizeof values / sizeof *values; i++)
        assert(euc_binary_read_unsigned(&file, HERE) == values[i]);
    fclose(file.file);
    const int64_t signed_values[] = {INT64_MIN, -1, 0, 1, INT64_MAX};
    file = stream(NULL, 0, true); file.writable = true;
    for (size_t i = 0; i < sizeof signed_values / sizeof *signed_values; i++)
        euc_binary_write_signed(&file, signed_values[i], HERE);
    euc_binary_write_boolean(&file, false, HERE);
    const uint32_t characters[] = {0, 0xd7ff, 0xe000, 0x10ffff};
    for (size_t i = 0; i < sizeof characters / sizeof *characters; i++)
        euc_binary_write_char(&file, characters[i], HERE);
    euc_binary_write_byte(&file, 0, HERE); euc_binary_write_byte(&file, 255, HERE);
    rewind(file.file);
    for (size_t i = 0; i < sizeof signed_values / sizeof *signed_values; i++)
        assert(euc_binary_read_signed(&file, HERE) == signed_values[i]);
    assert(!euc_binary_read_boolean(&file, HERE));
    for (size_t i = 0; i < sizeof characters / sizeof *characters; i++)
        assert(euc_binary_read_char(&file, HERE) == characters[i]);
    assert(euc_binary_read_byte(&file, HERE) == 0);
    assert(euc_binary_read_byte(&file, HERE) == 255);
    fclose(file.file);
}

static void file_lifecycle(const char *path)
{
    EucStream file = {0};
    euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_WRITE, true, HERE);
    euc_binary_write_unsigned(&file, 42, HERE);
    euc_io_close(&file, HERE);
    assert(!file.file && !file.name && !file.owned);
    euc_io_close(&file, HERE);
    euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_APPEND, true, HERE);
    euc_binary_write_signed(&file, -7, HERE);
    euc_io_close(&file, HERE);
    euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_READ, true, HERE);
    assert(euc_binary_read_unsigned(&file, HERE) == 42);
    assert(euc_binary_read_signed(&file, HERE) == -7);
    assert(euc_stream_input_eof(&file, HERE));
    euc_io_close(&file, HERE);
    assert(remove(path) == 0);
    EucIOStatus status = euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_READ, false, HERE);
    assert(status.code == EUC_IO_HOST_ERROR && status.host_error && !file.file && !file.name);

    euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_WRITE, false, HERE);
    euc_stream_write_signed(&file, -42, HERE);
    euc_stream_write_bytes(&file, (const unsigned char *)" ", 1, HERE);
    euc_stream_write_unsigned(&file, UINT64_MAX, HERE);
    euc_stream_write_bytes(&file, (const unsigned char *)" ", 1, HERE);
    euc_stream_write_boolean(&file, true, HERE);
    euc_stream_write_bytes(&file, (const unsigned char *)" ", 1, HERE);
    euc_stream_write_char(&file, 0x3a9, HERE);
    euc_stream_write_newline(&file, HERE);
    euc_io_close(&file, HERE);
    euc_io_open(&file, (const unsigned char *)path, strlen(path), EUC_STREAM_READ, false, HERE);
    assert(euc_stream_input_signed(&file, HERE) == -42);
    assert(euc_stream_input_unsigned(&file, HERE) == UINT64_MAX);
    assert(euc_stream_input_boolean(&file, HERE));
    assert(euc_stream_input_char(&file, HERE) == ' ');
    assert(euc_stream_input_char(&file, HERE) == 0x3a9);
    euc_stream_input_line(&file, true, HERE);
    assert(euc_stream_input_eof(&file, HERE));
    euc_io_close(&file, HERE);
    assert(remove(path) == 0);
}

static void status_recovery(void)
{
    EucStream file = {0};
    int64_t value = 99;
    assert(euc_io_read_binary_signed(&file, &value, HERE).code == EUC_IO_NOT_OPEN);
    assert(value == 99);
    bool end = false;
    assert(euc_io_eof(&file, &end, HERE).code == EUC_IO_NOT_OPEN && !end);
    const unsigned char bytes[] = {2, 0};
    file = stream(bytes, sizeof bytes, true);
    bool flag = true;
    EucIOStatus invalid = euc_io_read_binary_boolean(&file, &flag, HERE);
    assert(invalid.code == EUC_IO_INVALID_DATA && flag);
    assert(euc_io_read_binary_boolean(&file, &flag, HERE).code == EUC_IO_OK && !flag);
    assert(invalid.code == EUC_IO_INVALID_DATA && !strcmp(invalid.message, "binary Boolean must be 0 or 1"));
    assert(euc_io_read_binary_signed(&file, &value, HERE).code == EUC_IO_END && value == 99);
    assert(euc_io_eof(&file, &end, HERE).code == EUC_IO_OK && end);
    fclose(file.file);
    file = stream(NULL, 0, true); file.writable = true;
    file.binary = false;
    assert(euc_io_write_char(&file, 0xd800, HERE).code == EUC_IO_INVALID_DATA);
    assert(ftell(file.file) == 0);
    file.binary = true;
    assert(euc_io_write_binary_byte(&file, 256, HERE).code == EUC_IO_RANGE);
    assert(ftell(file.file) == 0);
    assert(euc_io_write_binary_byte(&file, 255, HERE).code == EUC_IO_OK);
    assert(ftell(file.file) == 1);
    fclose(file.file);
}

static void file_modules(const char *path)
{
    uint32_t name[4096]; size_t count = 0;
    EucStream characters = stream((const unsigned char *)path, strlen(path), false);
    while (count < sizeof name / sizeof *name &&
        euc_io_read_char(&characters, &name[count], HERE).code == EUC_IO_OK) count++;
    assert(count < sizeof name / sizeof *name && characters.status.code == EUC_IO_END);
    fclose(characters.file);
    uint64_t handle = 0;
    assert(euc_file_open(&handle, name, count, EUC_STREAM_WRITE, false, HERE).code == EUC_IO_OK);
    EucFileResource *resource = (EucFileResource *)(uintptr_t)handle;
    assert(euc_io_write_signed(&resource->stream, 42, HERE).code == EUC_IO_OK);
    euc_file_finalize(&handle);
    assert(handle == 0);
    euc_file_finalize(&handle);
    assert(euc_file_open(&handle, name, count, EUC_STREAM_READ, false, HERE).code == EUC_IO_OK);
    resource = (EucFileResource *)(uintptr_t)handle;
    int64_t value = 0;
    assert(euc_io_read_signed(&resource->stream, &value, HERE).code == EUC_IO_OK && value == 42);
    assert(euc_file_close(&handle, HERE).code == EUC_IO_OK && handle == 0);
    uint32_t invalid[] = {'a', 0, 'b'};
    assert(euc_file_open(&handle, invalid, 3, EUC_STREAM_WRITE, false, HERE).code == EUC_IO_INVALID_NAME);
    assert(handle == 0);
    assert(remove(path) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    const char *test = argv[1];
    if (!strcmp(test, "flush-error")) {
        static char buffer[4096];
        assert(setvbuf(stdout, buffer, _IOFBF, sizeof buffer) == 0);
        EucStream output = euc_stream_standard_output();
        assert(euc_io_write_signed(&output, 42, HERE).code == EUC_IO_OK);
        assert(euc_io_newline(&output, HERE).code == EUC_IO_OK);
        EucIOStatus status = euc_io_flush_stdout(HERE);
        assert(status.code == EUC_IO_HOST_ERROR && status.host_error);
        assert(!strcmp(status.source_file, "stream-test.euc") && status.line == 12 && status.column == 7);
        return 0;
    }
    if (!strcmp(test, "positive")) {
        text_streams(); binary_values(); file_lifecycle(argv[2]); status_recovery(); file_modules(argv[2]);
        puts("stream text, binary wire format and lifecycle tests passed"); return 0;
    }
    EucStream file = {0};
    if (!strcmp(test, "closed")) (void)euc_stream_input_eof(&file, HERE);
    else if (!strcmp(test, "borrowed")) { file = euc_stream_standard_input(); euc_io_close(&file, HERE); }
    else if (!strcmp(test, "null-name")) {
        const unsigned char name[] = {'a', 0, 'b'};
        euc_io_open(&file, name, sizeof name, EUC_STREAM_READ, false, HERE);
    } else if (!strcmp(test, "missing"))
        euc_io_open(&file, (const unsigned char *)argv[2], strlen(argv[2]), EUC_STREAM_READ, false, HERE);
    else if (!strcmp(test, "wrong-mode")) {
        file = stream(NULL, 0, true); file.readable = false; file.writable = true;
        (void)euc_binary_read_unsigned(&file, HERE);
    } else if (!strcmp(test, "reopen")) {
        file = euc_stream_standard_input();
        euc_io_open(&file, (const unsigned char *)argv[2], strlen(argv[2]), EUC_STREAM_READ, false, HERE);
    } else if (!strcmp(test, "binary-kind")) {
        file = stream(NULL, 0, false); (void)euc_binary_read_unsigned(&file, HERE);
    } else if (!strcmp(test, "boolean")) {
        file = stream((const unsigned char *)"\2", 1, true); (void)euc_binary_read_boolean(&file, HERE);
    } else if (!strcmp(test, "char")) {
        const unsigned char bytes[] = {0, 0xd8, 0, 0};
        file = stream(bytes, sizeof bytes, true); (void)euc_binary_read_char(&file, HERE);
    } else if (!strcmp(test, "byte")) {
        file = stream(NULL, 0, true); file.writable = true;
        euc_binary_write_byte(&file, 256, HERE);
    } else if (!strcmp(test, "char-high")) {
        file = stream(NULL, 0, true); file.writable = true;
        euc_binary_write_char(&file, 0x110000, HERE);
    } else if (!strcmp(test, "short")) {
        file = stream((const unsigned char *)"123", 3, true); (void)euc_binary_read_unsigned(&file, HERE);
    } else if (!strcmp(test, "utf8")) {
        file = stream((const unsigned char *)"\xc0\x80", 2, false); (void)euc_stream_input_char(&file, HERE);
    } else assert(false);
    EucIOCode expected = !strcmp(test, "closed") ? EUC_IO_NOT_OPEN :
        !strcmp(test, "null-name") ? EUC_IO_INVALID_NAME :
        !strcmp(test, "missing") ? EUC_IO_HOST_ERROR :
        !strcmp(test, "reopen") ? EUC_IO_ALREADY_OPEN :
        !strcmp(test, "byte") ? EUC_IO_RANGE :
        !strcmp(test, "short") ? EUC_IO_END :
        !strcmp(test, "boolean") || !strcmp(test, "char") || !strcmp(test, "char-high") ||
        !strcmp(test, "utf8") ? EUC_IO_INVALID_DATA : EUC_IO_WRONG_MODE;
    assert(file.status.code == expected);
    assert(!strcmp(file.status.source_file, "stream-test.euc") && file.status.line == 12 && file.status.column == 7);
    if (expected == EUC_IO_HOST_ERROR) assert(file.status.host_error);
    printf("status: %s\n", file.status.message);
    if (file.file && file.file != stdin && file.file != stdout) fclose(file.file);
    return 0;
}
