#include "content_encoding.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

// Defined in image.c's stb_image, which every build that has an HTTP stack to distrust links
// anyway. Not declared in a header of ours: stb_image.h must stay private to image.c.
char *stbi_zlib_decode_noheader_malloc(const char *buffer, int len, int *outlen);
char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen, int parse_header);

static int lower(int character)
{
    return character >= 'A' && character <= 'Z' ? character + 32 : character;
}

static int line_is(const char *line, size_t length, const char *name)
{
    size_t name_length = strlen(name);
    if (length <= name_length || line[name_length] != ':')
        return 0;
    for (size_t index = 0; index < name_length; index++) {
        if (lower((unsigned char)line[index]) != name[index])
            return 0;
    }
    return 1;
}

// The one encoding named, 1 gzip, 2 deflate, 0 anything else (identity, br, a list: "gzip, br"
// is not something one inflate undoes).
static int encoding_of(const char *headers, size_t length)
{
    size_t at = 0;
    while (at < length) {
        const char *line = headers + at;
        const char *newline = memchr(line, '\n', length - at);
        size_t line_length = newline ? (size_t)(newline - line) : length - at;
        at += line_length + 1;
        if (!line_is(line, line_length, "content-encoding"))
            continue;
        const char *value = line + 17;
        size_t value_length = line_length - 17;
        while (value_length > 0 && (*value == ' ' || *value == '\t')) {
            value++;
            value_length--;
        }
        while (value_length > 0 && (value[value_length - 1] == ' ' || value[value_length - 1] == '\t' || value[value_length - 1] == '\r'))
            value_length--;
        char word[8];
        if (value_length >= sizeof word)
            return 0;
        for (size_t index = 0; index < value_length; index++)
            word[index] = (char)lower((unsigned char)value[index]);
        word[value_length] = 0;
        if (strcmp(word, "gzip") == 0 || strcmp(word, "x-gzip") == 0)
            return 1;
        if (strcmp(word, "deflate") == 0)
            return 2;
        return 0;
    }
    return 0;
}

int content_encoding_undo(char *headers, size_t *headers_length, uint8_t **body, size_t *body_length)
{
    int encoding = encoding_of(headers, *headers_length);
    if (encoding == 0 || *body_length == 0 || *body_length > INT_MAX)
        return 0;
    const uint8_t *bytes = *body;
    size_t length = *body_length;
    char *inflated = NULL;
    int inflated_length = 0;
    if (encoding == 1) {
        // RFC 1952: ten fixed bytes, then the optional fields the flags name, then raw deflate
        // and an eight byte trailer (CRC32, size). Only the first member is read.
        if (length < 18 || bytes[0] != 0x1f || bytes[1] != 0x8b || bytes[2] != 8)
            return 0;
        int flags = bytes[3];
        size_t at = 10;
        if (flags & 4) {
            if (at + 2 > length)
                return 0;
            at += 2 + ((size_t)bytes[at] | ((size_t)bytes[at + 1] << 8));
        }
        for (int bit = 8; bit <= 16; bit <<= 1) {
            if (!(flags & bit))
                continue;
            while (at < length && bytes[at] != 0)
                at++;
            at++;
        }
        if (flags & 2)
            at += 2;
        if (at + 8 > length)
            return 0;
        inflated = stbi_zlib_decode_noheader_malloc((const char *)bytes + at, (int)(length - at - 8), &inflated_length);
    } else if (length >= 2 && (bytes[0] & 0x0f) == 8 && ((bytes[0] << 8) | bytes[1]) % 31 == 0) {
        // "deflate" is zlib-wrapped by the book and raw by a good many servers.
        inflated = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)bytes, (int)length, (int)length * 4, &inflated_length, 1);
    } else {
        inflated = stbi_zlib_decode_noheader_malloc((const char *)bytes, (int)length, &inflated_length);
    }
    if (!inflated)
        return 0;
    size_t read = 0;
    size_t written = 0;
    while (read < *headers_length) {
        char *newline = memchr(headers + read, '\n', *headers_length - read);
        size_t line_length = newline ? (size_t)(newline - (headers + read)) + 1 : *headers_length - read;
        if (!line_is(headers + read, line_length, "content-encoding") && !line_is(headers + read, line_length, "content-length")) {
            memmove(headers + written, headers + read, line_length);
            written += line_length;
        }
        read += line_length;
    }
    headers[written] = 0;
    *headers_length = written;
    free(*body);
    *body = (uint8_t *)inflated;
    *body_length = (size_t)inflated_length;
    return 1;
}
