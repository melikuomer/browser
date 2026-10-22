// Response bytes to UTF-8 (#67; the m18 shell did new String(bytes, charset) in Java). The
// parser, CSS and QuickJS all take UTF-8, so every document, sheet and script goes through
// here once.
//
// Decoded in C: UTF-8 (malformed sequences become U+FFFD, one per maximal invalid subpart, as
// Java's decoder did), UTF-16LE/BE (and "utf-16": BOM, else big-endian), and the single-byte
// charsets in charsets.h. Labels follow the WHATWG Encoding table where it differs from Java:
// latin1/ascii mean windows-1252 and latin5 means windows-1254, which is what browsers do and
// what servers that say "iso-8859-1" actually send.
//
// Everything else (Shift_JIS, EUC-JP, ISO-2022-JP, GBK/GB18030, Big5, EUC-KR, and any label
// this file does not know) goes to the platform's decoder: those tables are hundreds of KB
// each, and every platform already ships them (Java's Charset, Win32's MultiByteToWideChar,
// the host's iconv). A platform that cannot decode it gets UTF-8 with replacements.
#ifndef BROWSER_TEXT_DECODE_H
#define BROWSER_TEXT_DECODE_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

enum {
    TEXT_UTF8 = 0,
    TEXT_UTF16 = 1,     // BOM decides, big-endian without one
    TEXT_UTF16LE = 2,
    TEXT_UTF16BE = 3,
    TEXT_SINGLE_BYTE = 4,
    TEXT_PLATFORM = 5,  // label is passed to the platform decoder
};

typedef struct TextCharset {
    int kind;
    int table;          // TEXT_SINGLE_BYTE: index into charsets.h
    char label[48];     // lowercase, as found (TEXT_PLATFORM decodes by it)
} TextCharset;

// The charset a label names. -1 for an empty label.
int text_charset_from_label(const char *label, size_t length, TextCharset *charset);
// The charset= parameter of a Content-Type value. -1 when there is none.
int text_charset_from_content_type(const char *value, size_t length, TextCharset *charset);
// The m18 sniff for HTML without a header charset: "charset=" anywhere in the first 2048
// bytes, else UTF-8.
void text_charset_from_meta(const uint8_t *body, size_t length, TextCharset *charset);

// The platform's decoder: utf8 malloc'd (the caller frees). 0 on success.
typedef int TextPlatformDecode(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length);

// bytes as UTF-8 with a NUL after it. Returns bytes itself when it is already valid UTF-8 and
// NUL-terminated is not needed (borrow 1), else a copy in arena. NULL only when out of memory.
const char *text_decode(Arena *arena, const TextCharset *charset, const uint8_t *bytes, size_t length, int borrow, size_t *output_length,
                        TextPlatformDecode *platform, void *context);

// 1 when bytes are valid UTF-8 (no overlongs, no surrogates, nothing past U+10FFFF).
int text_is_utf8(const uint8_t *bytes, size_t length);

#endif
