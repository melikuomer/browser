// See text_decode.h.
#include "text_decode.h"

#include <stdlib.h>
#include <string.h>

#include "charsets.h"

typedef struct Label {
    const char *name;
    int kind;
    int table;
} Label;

// WHATWG labels for what this file decodes itself; anything not here goes to the platform.
static const Label labels[] = {
    {"utf-8", TEXT_UTF8, 0},
    {"utf8", TEXT_UTF8, 0},
    {"unicode-1-1-utf-8", TEXT_UTF8, 0},
    {"x-unicode20utf8", TEXT_UTF8, 0},
    {"utf-16", TEXT_UTF16, 0},
    {"utf-16le", TEXT_UTF16LE, 0},
    {"utf-16be", TEXT_UTF16BE, 0},
    {"unicode", TEXT_UTF16LE, 0},
    {"windows-1252", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"cp1252", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"x-cp1252", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso-8859-1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso8859-1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso88591", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso_8859-1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso_8859-1:1987", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"latin1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"l1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"us-ascii", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"ascii", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"ansi_x3.4-1968", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"cp819", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"ibm819", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"csisolatin1", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"iso-ir-100", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1252},
    {"windows-1250", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1250},
    {"cp1250", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1250},
    {"x-cp1250", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1250},
    {"windows-1251", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1251},
    {"cp1251", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1251},
    {"x-cp1251", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1251},
    {"windows-1253", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1253},
    {"cp1253", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1253},
    {"x-cp1253", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1253},
    {"windows-1254", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"cp1254", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"x-cp1254", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso-8859-9", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso8859-9", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso88599", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso_8859-9", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso_8859-9:1989", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"latin5", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"l5", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"csisolatin5", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"iso-ir-148", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1254},
    {"windows-1255", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1255},
    {"cp1255", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1255},
    {"windows-1256", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1256},
    {"cp1256", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1256},
    {"windows-1257", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1257},
    {"cp1257", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1257},
    {"windows-1258", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1258},
    {"cp1258", TEXT_SINGLE_BYTE, SINGLE_BYTE_WINDOWS_1258},
    {"iso-8859-2", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_2},
    {"iso8859-2", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_2},
    {"iso_8859-2", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_2},
    {"latin2", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_2},
    {"l2", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_2},
    {"iso-8859-3", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_3},
    {"latin3", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_3},
    {"iso-8859-4", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_4},
    {"latin4", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_4},
    {"iso-8859-5", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_5},
    {"iso8859-5", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_5},
    {"cyrillic", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_5},
    {"iso-8859-6", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_6},
    {"arabic", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_6},
    {"iso-8859-7", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_7},
    {"greek", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_7},
    {"iso-8859-8", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_8},
    {"iso-8859-8-i", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_8},
    {"hebrew", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_8},
    {"iso-8859-13", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_13},
    {"iso-8859-15", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_15},
    {"iso8859-15", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_15},
    {"latin9", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_15},
    {"iso-8859-16", TEXT_SINGLE_BYTE, SINGLE_BYTE_ISO_8859_16},
    {"koi8-r", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_R},
    {"koi8_r", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_R},
    {"koi8", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_R},
    {"koi", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_R},
    {"cskoi8r", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_R},
    {"koi8-u", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_U},
    {"koi8-ru", TEXT_SINGLE_BYTE, SINGLE_BYTE_KOI8_U},
    {"ibm866", TEXT_SINGLE_BYTE, SINGLE_BYTE_IBM866},
    {"cp866", TEXT_SINGLE_BYTE, SINGLE_BYTE_IBM866},
    {"866", TEXT_SINGLE_BYTE, SINGLE_BYTE_IBM866},
    {"macintosh", TEXT_SINGLE_BYTE, SINGLE_BYTE_MACINTOSH},
    {"mac", TEXT_SINGLE_BYTE, SINGLE_BYTE_MACINTOSH},
    {"x-mac-roman", TEXT_SINGLE_BYTE, SINGLE_BYTE_MACINTOSH},
    {"x-mac-cyrillic", TEXT_SINGLE_BYTE, SINGLE_BYTE_MAC_CYRILLIC},
    {"x-mac-ukrainian", TEXT_SINGLE_BYTE, SINGLE_BYTE_MAC_CYRILLIC},
};

int text_charset_from_label(const char *label, size_t length, TextCharset *charset)
{
    memset(charset, 0, sizeof *charset);
    while (length > 0 && (unsigned char)label[0] <= 0x20) {
        label++;
        length--;
    }
    while (length > 0 && (unsigned char)label[length - 1] <= 0x20)
        length--;
    if (length == 0)
        return -1;
    size_t kept = 0;
    for (size_t index = 0; index < length && kept + 1 < sizeof charset->label; index++) {
        char character = label[index];
        if (character == '"' || character == '\'')
            continue;
        charset->label[kept++] = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
    }
    charset->label[kept] = 0;
    if (kept == 0)
        return -1;
    for (size_t index = 0; index < sizeof labels / sizeof labels[0]; index++) {
        if (strcmp(labels[index].name, charset->label) == 0) {
            charset->kind = labels[index].kind;
            charset->table = labels[index].table;
            return 0;
        }
    }
    charset->kind = TEXT_PLATFORM;
    return 0;
}

static int find_charset_parameter(const char *text, size_t length, size_t *start)
{
    static const char needle[] = "charset=";
    for (size_t index = 0; index + 8 <= length; index++) {
        size_t matched = 0;
        while (matched < 8) {
            char character = text[index + matched];
            if (character >= 'A' && character <= 'Z')
                character = (char)(character + 32);
            if (character != needle[matched])
                break;
            matched++;
        }
        if (matched == 8) {
            *start = index + 8;
            return 1;
        }
    }
    return 0;
}

int text_charset_from_content_type(const char *value, size_t length, TextCharset *charset)
{
    size_t start;
    if (!value || !find_charset_parameter(value, length, &start))
        return -1;
    size_t end = start;
    while (end < length && value[end] != ';')
        end++;
    return text_charset_from_label(value + start, end - start, charset);
}

void text_charset_from_meta(const uint8_t *body, size_t length, TextCharset *charset)
{
    size_t window = length < 2048 ? length : 2048;
    size_t start;
    if (find_charset_parameter((const char *)body, window, &start)) {
        while (start < window && (body[start] == '"' || body[start] == '\''))
            start++;
        size_t end = start;
        while (end < window) {
            uint8_t character = body[end];
            int name = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9')
                       || character == '-' || character == '_';
            if (!name)
                break;
            end++;
        }
        if (text_charset_from_label((const char *)body + start, end - start, charset) == 0)
            return;
    }
    memset(charset, 0, sizeof *charset);
    charset->kind = TEXT_UTF8;
    memcpy(charset->label, "utf-8", 6);
}

// ---- UTF-8 -------------------------------------------------------------------------------------

// Bytes of the well-formed sequence at bytes[0..], or 0 with *bad set to the length of the
// maximal invalid subpart (at least 1) to replace with one U+FFFD.
static size_t utf8_sequence(const uint8_t *bytes, size_t remaining, size_t *bad)
{
    uint8_t lead = bytes[0];
    if (lead < 0x80)
        return 1;
    size_t needed;
    uint8_t low = 0x80;
    uint8_t high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) {
        needed = 1;
    } else if (lead == 0xE0) {
        needed = 2;
        low = 0xA0;
    } else if ((lead >= 0xE1 && lead <= 0xEC) || lead == 0xEE || lead == 0xEF) {
        needed = 2;
    } else if (lead == 0xED) {
        needed = 2;
        high = 0x9F;
    } else if (lead == 0xF0) {
        needed = 3;
        low = 0x90;
    } else if (lead >= 0xF1 && lead <= 0xF3) {
        needed = 3;
    } else if (lead == 0xF4) {
        needed = 3;
        high = 0x8F;
    } else {
        *bad = 1;
        return 0;
    }
    for (size_t index = 1; index <= needed; index++) {
        if (index >= remaining) {
            *bad = index;
            return 0;
        }
        uint8_t byte = bytes[index];
        uint8_t minimum = index == 1 ? low : 0x80;
        uint8_t maximum = index == 1 ? high : 0xBF;
        if (byte < minimum || byte > maximum) {
            *bad = index;
            return 0;
        }
    }
    return needed + 1;
}

int text_is_utf8(const uint8_t *bytes, size_t length)
{
    size_t index = 0;
    while (index < length) {
        // ASCII runs are most of most pages: eight bytes at a time.
        while (index + 8 <= length) {
            uint64_t word;
            memcpy(&word, bytes + index, 8);
            if (word & 0x8080808080808080ull)
                break;
            index += 8;
        }
        if (index >= length)
            break;
        size_t bad = 0;
        size_t step = utf8_sequence(bytes + index, length - index, &bad);
        if (step == 0)
            return 0;
        index += step;
    }
    return 1;
}

static size_t put_code_point(char *output, uint32_t code_point)
{
    if (code_point < 0x80) {
        output[0] = (char)code_point;
        return 1;
    }
    if (code_point < 0x800) {
        output[0] = (char)(0xC0 | (code_point >> 6));
        output[1] = (char)(0x80 | (code_point & 0x3F));
        return 2;
    }
    if (code_point < 0x10000) {
        output[0] = (char)(0xE0 | (code_point >> 12));
        output[1] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        output[2] = (char)(0x80 | (code_point & 0x3F));
        return 3;
    }
    output[0] = (char)(0xF0 | (code_point >> 18));
    output[1] = (char)(0x80 | ((code_point >> 12) & 0x3F));
    output[2] = (char)(0x80 | ((code_point >> 6) & 0x3F));
    output[3] = (char)(0x80 | (code_point & 0x3F));
    return 4;
}

static char *sanitize_utf8(Arena *arena, const uint8_t *bytes, size_t length, size_t *output_length)
{
    // A replacement (3 bytes) stands for at least one input byte: 3x is the worst case.
    char *output = arena_push(arena, length * 3 + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    size_t index = 0;
    while (index < length) {
        size_t bad = 0;
        size_t step = utf8_sequence(bytes + index, length - index, &bad);
        if (step == 0) {
            written += put_code_point(output + written, 0xFFFD);
            index += bad;
            continue;
        }
        memcpy(output + written, bytes + index, step);
        written += step;
        index += step;
    }
    output[written] = 0;
    *output_length = written;
    return output;
}

static char *decode_utf16(Arena *arena, const uint8_t *bytes, size_t length, int little_endian, size_t *output_length)
{
    char *output = arena_push(arena, length * 2 + 4);
    if (!output)
        return NULL;
    size_t written = 0;
    size_t index = 0;
    while (index + 1 < length) {
        uint32_t unit = little_endian ? (uint32_t)bytes[index] | ((uint32_t)bytes[index + 1] << 8) : ((uint32_t)bytes[index] << 8) | bytes[index + 1];
        index += 2;
        if (unit >= 0xD800 && unit <= 0xDBFF && index + 1 < length) {
            uint32_t next = little_endian ? (uint32_t)bytes[index] | ((uint32_t)bytes[index + 1] << 8) : ((uint32_t)bytes[index] << 8) | bytes[index + 1];
            if (next >= 0xDC00 && next <= 0xDFFF) {
                index += 2;
                written += put_code_point(output + written, 0x10000 + ((unit - 0xD800) << 10) + (next - 0xDC00));
                continue;
            }
        }
        if (unit >= 0xD800 && unit <= 0xDFFF)
            unit = 0xFFFD;
        written += put_code_point(output + written, unit);
    }
    if (index < length)
        written += put_code_point(output + written, 0xFFFD);  // an odd last byte
    output[written] = 0;
    *output_length = written;
    return output;
}

const char *text_decode(Arena *arena, const TextCharset *charset, const uint8_t *bytes, size_t length, int borrow, size_t *output_length,
                        TextPlatformDecode *platform, void *context)
{
    int kind = charset ? charset->kind : TEXT_UTF8;
    if (kind == TEXT_UTF16) {
        if (length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE)
            return decode_utf16(arena, bytes + 2, length - 2, 1, output_length);
        if (length >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF)
            return decode_utf16(arena, bytes + 2, length - 2, 0, output_length);
        return decode_utf16(arena, bytes, length, 0, output_length);
    }
    if (kind == TEXT_UTF16LE || kind == TEXT_UTF16BE)
        return decode_utf16(arena, bytes, length, kind == TEXT_UTF16LE, output_length);
    if (kind == TEXT_SINGLE_BYTE) {
        const uint16_t *upper = single_byte_upper[charset->table];
        char *output = arena_push(arena, length * 3 + 1);
        if (!output)
            return NULL;
        size_t written = 0;
        for (size_t index = 0; index < length; index++) {
            uint8_t byte = bytes[index];
            if (byte < 0x80)
                output[written++] = (char)byte;
            else
                written += put_code_point(output + written, upper[byte - 0x80]);
        }
        output[written] = 0;
        *output_length = written;
        return output;
    }
    if (kind == TEXT_PLATFORM && platform) {
        char *decoded = NULL;
        size_t decoded_length = 0;
        if (platform(context, charset->label, bytes, length, &decoded, &decoded_length) == 0 && decoded) {
            // The platform's output is UTF-8 by contract; sanitized anyway, it came from outside.
            const char *result = sanitize_utf8(arena, (const uint8_t *)decoded, decoded_length, output_length);
            free(decoded);
            return result;
        }
    }
    if (text_is_utf8(bytes, length)) {
        if (borrow) {
            *output_length = length;
            return (const char *)bytes;
        }
        char *copy = arena_push(arena, length + 1);
        if (!copy)
            return NULL;
        memcpy(copy, bytes, length);
        copy[length] = 0;
        *output_length = length;
        return copy;
    }
    return sanitize_utf8(arena, bytes, length, output_length);
}
