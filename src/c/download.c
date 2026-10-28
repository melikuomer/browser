// Downloads (#134): see download.h. Headers and names come from servers and pages: every read
// is bounded by the lengths passed in, and nothing here allocates.
#include "download.h"

#include <string.h>

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int same_ignoring_case(const char *left, const char *right, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        if (lower(left[index]) != lower(right[index]))
            return 0;
    }
    return 1;
}

// The value of the first header named name, trimmed; NULL when there is none.
static const char *header_value(const char *headers, size_t length, const char *name, size_t *value_length)
{
    size_t name_length = strlen(name);
    size_t start = 0;
    while (headers && start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > name_length && headers[start + name_length] == ':' && same_ignoring_case(headers + start, name, name_length)) {
            size_t value = start + name_length + 1;
            while (value < end && (headers[value] == ' ' || headers[value] == '\t'))
                value++;
            size_t value_end = end;
            while (value_end > value && (headers[value_end - 1] == '\r' || headers[value_end - 1] == ' ' || headers[value_end - 1] == '\t'))
                value_end--;
            *value_length = value_end - value;
            return headers + value;
        }
        start = end + 1;
    }
    return NULL;
}

static int starts_with(const char *text, size_t length, const char *prefix)
{
    size_t prefix_length = strlen(prefix);
    return length >= prefix_length && same_ignoring_case(text, prefix, prefix_length);
}

int download_reason(int status, const char *headers, size_t headers_length)
{
    if (status < 200 || status >= 300)
        return DOWNLOAD_NO;
    size_t length = 0;
    const char *disposition = header_value(headers, headers_length, "content-disposition", &length);
    if (disposition && starts_with(disposition, length, "attachment"))
        return DOWNLOAD_ATTACHMENT;
    const char *type = header_value(headers, headers_length, "content-type", &length);
    if (!type || length == 0)
        return DOWNLOAD_NO;
    static const char *const shown[] = {"text/", "image/", "application/xhtml+xml", "application/xml", "application/json", "application/javascript",
                                        "application/x-javascript", "application/ecmascript", "application/rss+xml", "application/atom+xml"};
    for (size_t index = 0; index < sizeof shown / sizeof shown[0]; index++) {
        if (starts_with(type, length, shown[index]))
            return DOWNLOAD_NO;
    }
    return DOWNLOAD_TYPE;
}

// ---- names -----------------------------------------------------------------------------------------

typedef struct NameBuilder {
    char *out;
    size_t capacity;  // bytes for the name, the terminator not counted
    size_t length;
} NameBuilder;

static void put_byte(NameBuilder *builder, unsigned char byte)
{
    if (builder->length < builder->capacity)
        builder->out[builder->length++] = (char)byte;
}

static int hex_value(char character)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    if (character >= 'a' && character <= 'f')
        return character - 'a' + 10;
    if (character >= 'A' && character <= 'F')
        return character - 'A' + 10;
    return -1;
}

// Raw bytes of the candidate name, before cleaning: percent-decoded when asked, ISO-8859-1 bytes
// turned into UTF-8 when asked.
static void put_raw(NameBuilder *builder, const char *text, size_t length, int percent, int latin1)
{
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        if (percent && byte == '%' && index + 2 < length && hex_value(text[index + 1]) >= 0 && hex_value(text[index + 2]) >= 0) {
            byte = (unsigned char)(hex_value(text[index + 1]) * 16 + hex_value(text[index + 2]));
            index += 2;
        }
        if (latin1 && byte >= 0x80) {
            put_byte(builder, (unsigned char)(0xC0 | (byte >> 6)));
            put_byte(builder, (unsigned char)(0x80 | (byte & 0x3F)));
        } else {
            put_byte(builder, byte);
        }
    }
}

// A Content-Disposition parameter's value (quoted-string unescaped into builder), searched by
// name; 1 when found.
static int disposition_parameter(const char *value, size_t length, const char *name, NameBuilder *builder)
{
    size_t name_length = strlen(name);
    size_t position = 0;
    while (position < length) {
        // Parameters start after ';'.
        while (position < length && value[position] != ';') {
            if (value[position] == '"') {
                position++;
                while (position < length && value[position] != '"')
                    position += value[position] == '\\' ? 2 : 1;
            }
            position++;
        }
        position++;
        while (position < length && (value[position] == ' ' || value[position] == '\t'))
            position++;
        if (position + name_length >= length || !same_ignoring_case(value + position, name, name_length))
            continue;
        size_t at = position + name_length;
        while (at < length && value[at] == ' ')
            at++;
        if (at >= length || value[at] != '=')
            continue;
        at++;
        while (at < length && value[at] == ' ')
            at++;
        builder->length = 0;
        if (name[name_length - 1] == '*') {
            // RFC 5987: charset'language'percent-encoded
            size_t first = at;
            while (first < length && value[first] != '\'')
                first++;
            size_t second = first + 1;
            while (second < length && value[second] != '\'')
                second++;
            if (second >= length)
                return 0;
            int latin1 = first - at == 10 && same_ignoring_case(value + at, "iso-8859-1", 10);
            if (!latin1 && !(first - at == 5 && same_ignoring_case(value + at, "utf-8", 5)))
                return 0;  // another charset: not understood, the plain filename is used
            size_t end = second + 1;
            while (end < length && value[end] != ';' && value[end] != ' ')
                end++;
            put_raw(builder, value + second + 1, end - second - 1, 1, latin1);
            return builder->length > 0;
        }
        if (at < length && value[at] == '"') {
            at++;
            while (at < length && value[at] != '"') {
                if (value[at] == '\\' && at + 1 < length)
                    at++;
                put_byte(builder, (unsigned char)value[at]);
                at++;
            }
        } else {
            size_t end = at;
            while (end < length && value[end] != ';' && value[end] != ' ')
                end++;
            put_raw(builder, value + at, end - at, 0, 0);
        }
        return builder->length > 0;
    }
    return 0;
}

static int is_reserved(unsigned char byte)
{
    return byte < 0x20 || byte == 0x7F || strchr("<>:\"|?*", byte) != NULL;
}

static int is_device_name(const char *name, size_t length)
{
    // CON, PRN, AUX, NUL, COM1-9, LPT1-9 before the first dot, any case: Windows opens the device.
    size_t stem = 0;
    while (stem < length && name[stem] != '.')
        stem++;
    static const char *const devices[] = {"con", "prn", "aux", "nul"};
    for (size_t index = 0; index < 4; index++) {
        if (stem == 3 && same_ignoring_case(name, devices[index], 3))
            return 1;
    }
    return stem == 4 && (same_ignoring_case(name, "com", 3) || same_ignoring_case(name, "lpt", 3)) && name[3] >= '1' && name[3] <= '9';
}

// Where the extension starts (the last '.' not at the start), or length when there is none.
static size_t extension_start(const char *name, size_t length)
{
    for (size_t index = length; index > 1; index--) {
        if (name[index - 1] == '.')
            return index - 1;
    }
    return length;
}

// Cleans raw (length bytes) into out: the last path component, reserved bytes as '_', ends trimmed,
// device names prefixed, cut to the cap with the extension kept. Returns the length (0: nothing left).
#define NAME_MAXIMUM 200
static size_t clean_name(const char *raw, size_t length, char *out, size_t capacity)
{
    size_t start = 0;
    for (size_t index = 0; index < length; index++) {
        if (raw[index] == '/' || raw[index] == '\\')
            start = index + 1;
    }
    char work[4 * NAME_MAXIMUM];
    size_t used = 0;
    for (size_t index = start; index < length && used < sizeof work - 1; index++) {
        unsigned char byte = (unsigned char)raw[index];
        work[used++] = is_reserved(byte) ? '_' : (char)byte;
    }
    size_t first = 0;
    while (first < used && (work[first] == ' ' || work[first] == '.'))
        first++;
    while (used > first && (work[used - 1] == ' ' || work[used - 1] == '.'))
        used--;
    size_t name_length = used - first;
    const char *name = work + first;
    if (name_length == 0)
        return 0;
    size_t limit = capacity - 1 < NAME_MAXIMUM ? capacity - 1 : NAME_MAXIMUM;
    int device = is_device_name(name, name_length);
    size_t written = 0;
    if (device)
        out[written++] = '_';
    size_t room = limit - written;
    if (name_length <= room) {
        memcpy(out + written, name, name_length);
        written += name_length;
    } else {
        size_t dot = extension_start(name, name_length);
        size_t extension = name_length - dot;
        if (extension > 16 || extension >= room)
            extension = 0;  // not an extension worth keeping
        size_t stem = room - extension;
        // Cut on a UTF-8 boundary: back off continuation bytes.
        while (stem > 0 && ((unsigned char)name[stem] & 0xC0) == 0x80)
            stem--;
        memcpy(out + written, name, stem);
        written += stem;
        memcpy(out + written, name + name_length - extension, extension);
        written += extension;
    }
    out[written] = 0;
    return written;
}

size_t download_file_name(const char *url, const char *headers, size_t headers_length, const char *suggested, char *out, size_t capacity)
{
    char raw[4 * NAME_MAXIMUM];
    NameBuilder builder = {raw, sizeof raw, 0};
    size_t length = 0;
    const char *disposition = header_value(headers, headers_length, "content-disposition", &length);
    size_t written = 0;
    if (disposition && disposition_parameter(disposition, length, "filename*", &builder))
        written = clean_name(raw, builder.length, out, capacity);
    if (!written && disposition && disposition_parameter(disposition, length, "filename", &builder))
        written = clean_name(raw, builder.length, out, capacity);
    if (!written && suggested && *suggested)
        written = clean_name(suggested, strlen(suggested), out, capacity);
    if (!written && url) {
        // The path's last segment: after the authority, before ? and #.
        const char *path = strstr(url, "://");
        path = path ? strchr(path + 3, '/') : NULL;
        if (path) {
            size_t end = strcspn(path, "?#");
            size_t segment = end;
            while (segment > 0 && path[segment - 1] != '/')
                segment--;
            builder.length = 0;
            put_raw(&builder, path + segment, end - segment, 1, 0);
            written = clean_name(raw, builder.length, out, capacity);
        }
    }
    if (!written) {
        memcpy(out, "download", 9);
        written = 8;
    }
    return written;
}

size_t download_numbered_name(const char *name, uint32_t number, char *out, size_t capacity)
{
    size_t length = strlen(name);
    if (capacity == 0)
        return 0;
    size_t dot = extension_start(name, length);
    // "data.tar.gz": the number goes before ".tar", as people name such files.
    if (dot >= 4 && dot < length && same_ignoring_case(name + dot - 4, ".tar", 4))
        dot -= 4;
    char number_text[16];
    size_t number_length = 0;
    if (number > 0) {
        char digits[12];
        size_t count = 0;
        uint32_t value = number;
        while (value > 0) {
            digits[count++] = (char)('0' + value % 10);
            value /= 10;
        }
        number_text[number_length++] = ' ';
        number_text[number_length++] = '(';
        while (count > 0)
            number_text[number_length++] = digits[--count];
        number_text[number_length++] = ')';
    }
    size_t total = length + number_length;
    if (total >= capacity)
        total = capacity - 1;
    size_t written = 0;
    for (size_t index = 0; index < dot && written < total; index++)
        out[written++] = name[index];
    for (size_t index = 0; index < number_length && written < total; index++)
        out[written++] = number_text[index];
    for (size_t index = dot; index < length && written < total; index++)
        out[written++] = name[index];
    out[written] = 0;
    return written;
}
