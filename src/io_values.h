#ifndef EUCLID_IO_VALUES_H
#define EUCLID_IO_VALUES_H

/* Value adapters use existing array descriptors, flags and scalar codecs. */
#include "record_runtime.h"

#define EUC_IO_LOCATION const char *file, size_t line, size_t column
#define EUC_IO_HERE file, line, column

static inline bool euc_io_value_fits(EucStream *stream, EucRecordValue target,
    EucRecordOrdinal value, EUC_IO_LOCATION)
{
    if (target.type->has_range &&
        (euc_record_ordinal_compare(value, target.type->lower) < 0 ||
         euc_record_ordinal_compare(value, target.type->upper) > 0))
        return euc_stream_error(stream, EUC_IO_RANGE, "input is outside the destination subrange", false, EUC_IO_HERE);
    return true;
}

static inline bool euc_io_nonnegative(EucStream *stream, uint64_t value,
    bool is_unsigned, EUC_IO_LOCATION)
{
    if (!is_unsigned && (value >> 63))
        return euc_stream_error(stream, EUC_IO_RANGE, "length or width must be nonnegative", false, EUC_IO_HERE);
    return true;
}

static inline void euc_io_padding(EucStream *stream, uint64_t count, EUC_IO_LOCATION)
{
    static const unsigned char spaces[] = "                                ";
    while (count && stream->status.code == EUC_IO_OK) {
        size_t chunk = count < sizeof spaces - 1 ? (size_t)count : sizeof spaces - 1;
        euc_stream_write_bytes(stream, spaces, chunk, EUC_IO_HERE);
        count -= chunk;
    }
}

static inline EucIOStatus euc_io_field(EucStream *stream, const unsigned char *bytes,
    size_t length, size_t characters, uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    if (!euc_stream_file(stream, false, EUC_IO_HERE) ||
        !euc_io_nonnegative(stream, width, width_unsigned, EUC_IO_HERE)) return stream->status;
    if (width > characters) euc_io_padding(stream, width - characters, EUC_IO_HERE);
    euc_stream_write_bytes(stream, bytes, length, EUC_IO_HERE);
    return stream->status;
}

static inline EucIOStatus euc_io_write_signed_field(EucStream *stream, int64_t value,
    uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    unsigned char text[32];
    int length = snprintf((char *)text, sizeof text, "%" PRId64, value);
    return euc_io_field(stream, text, (size_t)length, (size_t)length, width, width_unsigned, EUC_IO_HERE);
}
static inline EucIOStatus euc_io_write_real_field(EucStream *stream, double value,
    uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    unsigned char text[32];
    int length = snprintf((char *)text, sizeof text, "%.17g", value);
    return euc_io_field(stream, text, (size_t)length, (size_t)length, width, width_unsigned, EUC_IO_HERE);
}
static inline EucIOStatus euc_io_write_unsigned_field(EucStream *stream, uint64_t value,
    uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    unsigned char text[32];
    int length = snprintf((char *)text, sizeof text, "%" PRIu64, value);
    return euc_io_field(stream, text, (size_t)length, (size_t)length, width, width_unsigned, EUC_IO_HERE);
}
static inline EucIOStatus euc_io_write_boolean_field(EucStream *stream, bool value,
    uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    return euc_io_field(stream, (const unsigned char *)(value ? "true" : "false"),
        value ? 4 : 5, value ? 4 : 5, width, width_unsigned, EUC_IO_HERE);
}
static inline EucIOStatus euc_io_write_char_field(EucStream *stream, uint32_t value,
    uint64_t width, bool width_unsigned, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    if (!euc_binary_check_char(stream, value, EUC_IO_HERE)) return stream->status;
    unsigned char bytes[4]; size_t length = euc_utf8_encode(value, bytes);
    return euc_io_field(stream, bytes, length, 1, width, width_unsigned, EUC_IO_HERE);
}

static inline EucIOStatus euc_io_write_text(EucStream *stream, EucRecordValue text,
    uint64_t width, bool width_unsigned, bool checked, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    if (!euc_stream_file(stream, false, EUC_IO_HERE) ||
        !euc_io_nonnegative(stream, width, width_unsigned, EUC_IO_HERE)) return stream->status;
    if (width > text.type->length) euc_io_padding(stream, width - text.type->length, EUC_IO_HERE);
    for (size_t i = 0; i < text.type->length && stream->status.code == EUC_IO_OK; i++) {
        EucRecordValue element = euc_record_element_view_at_offset(text, i, checked, EUC_IO_HERE);
        uint32_t value = (uint32_t)euc_record_unsigned_value_checked(element, checked, EUC_IO_HERE);
        if (!euc_binary_check_char(stream, value, EUC_IO_HERE)) break;
        euc_stream_write_char(stream, value, EUC_IO_HERE);
    }
    return stream->status;
}

static inline EucIOStatus euc_io_write_text_prefix(EucStream *stream, EucRecordValue text,
    uint64_t count, bool count_unsigned, bool checked, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    if (!euc_stream_file(stream, false, EUC_IO_HERE) ||
        !euc_io_nonnegative(stream, count, count_unsigned, EUC_IO_HERE)) return stream->status;
    if (count > text.type->length) {
        euc_stream_error(stream, EUC_IO_RANGE, "text length exceeds the array capacity", false, EUC_IO_HERE);
        return stream->status;
    }
    EucRecordType prefix = *text.type;
    prefix.length = (size_t)count;
    text.type = &prefix;
    return euc_io_write_text(stream, text, 0, false, checked, EUC_IO_HERE);
}

/* A full buffer leaves the next character unread. No terminator is stored. */
static inline EucIOStatus euc_io_read_line(EucStream *stream, EucRecordValue text,
    size_t *actual, bool checked, EUC_IO_LOCATION)
{
    euc_stream_begin(stream); *actual = 0;
    if (!euc_stream_file(stream, true, EUC_IO_HERE)) return stream->status;
    while (stream->status.code == EUC_IO_OK) {
        int next = euc_stream_input_peek(stream, EUC_IO_HERE);
        if (stream->status.code != EUC_IO_OK) break;
        if (next == EOF) {
            if (!*actual) euc_stream_error(stream, EUC_IO_END, "unexpected end of", true, EUC_IO_HERE);
            break;
        }
        if (next == '\n' || next == '\r') {
            euc_stream_input_line(stream, true, EUC_IO_HERE); break;
        }
        if (*actual == text.type->length) {
            euc_stream_error(stream, EUC_IO_RANGE, "line exceeds the destination capacity", false, EUC_IO_HERE); break;
        }
        uint32_t value = euc_stream_input_char(stream, EUC_IO_HERE);
        if (stream->status.code != EUC_IO_OK) break;
        EucRecordValue element = euc_record_element_view_at_offset(text, *actual, checked, EUC_IO_HERE);
        EucRecordOrdinal ordinal = {value, false};
        if (!euc_io_value_fits(stream, element, ordinal, EUC_IO_HERE)) break;
        euc_record_scalar_write_checked(element, ordinal, false, EUC_IO_HERE);
        ++*actual;
    }
    return stream->status;
}

static inline EucIOStatus euc_io_skip_line(EucStream *stream, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    euc_stream_input_line(stream, false, EUC_IO_HERE);
    return stream->status;
}

static inline bool euc_io_block_count(EucStream *stream, EucRecordValue buffer,
    uint64_t requested, bool count_unsigned, bool reading, EUC_IO_LOCATION)
{
    euc_stream_begin(stream);
    if (!euc_binary_require(stream, reading, EUC_IO_HERE) ||
        !euc_io_nonnegative(stream, requested, count_unsigned, EUC_IO_HERE)) return false;
    if (requested > buffer.type->length)
        return euc_stream_error(stream, EUC_IO_RANGE, "byte count exceeds the array capacity", false, EUC_IO_HERE);
    return true;
}

static inline EucIOStatus euc_io_read_array_bytes(EucStream *stream, EucRecordValue buffer,
    uint64_t requested, bool count_unsigned, size_t *actual, bool checked, EUC_IO_LOCATION)
{
    *actual = 0;
    if (!euc_io_block_count(stream, buffer, requested, count_unsigned, true, EUC_IO_HERE)) return stream->status;
    while (*actual < requested) {
        unsigned char value = euc_binary_read_byte(stream, EUC_IO_HERE);
        if (stream->status.code != EUC_IO_OK) break;
        EucRecordValue element = euc_record_element_view_at_offset(buffer, *actual, checked, EUC_IO_HERE);
        EucRecordOrdinal ordinal = {value, false};
        if (!euc_io_value_fits(stream, element, ordinal, EUC_IO_HERE)) break;
        euc_record_scalar_write_checked(element, ordinal, false, EUC_IO_HERE);
        ++*actual;
    }
    return stream->status;
}
static inline EucIOStatus euc_io_write_array_bytes(EucStream *stream, EucRecordValue buffer,
    uint64_t requested, bool count_unsigned, bool checked, EUC_IO_LOCATION)
{
    if (!euc_io_block_count(stream, buffer, requested, count_unsigned, false, EUC_IO_HERE)) return stream->status;
    for (size_t i = 0; i < requested && stream->status.code == EUC_IO_OK; i++) {
        EucRecordValue element = euc_record_element_view_at_offset(buffer, i, checked, EUC_IO_HERE);
        EucRecordOrdinal value = euc_record_scalar_read_checked(element, checked, EUC_IO_HERE);
        if (value.negative || value.magnitude > 255) {
            euc_stream_error(stream, EUC_IO_RANGE, "binary byte must be in 0 .. 255", false, EUC_IO_HERE); break;
        }
        euc_binary_write_byte(stream, value.magnitude, EUC_IO_HERE);
    }
    return stream->status;
}

#undef EUC_IO_LOCATION
#undef EUC_IO_HERE
#endif
