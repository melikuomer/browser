// HTML tokenizer: bytes in, one token at a time out. Page-load lifetime: it exists while
// html_parse runs and is gone before the document is handed to anyone.
//
// Input is UTF-8 (the Java side re-encodes whatever charset the page declared). Bytes that
// are not valid UTF-8 pass through untouched; whoever measures or draws text decodes with
// replacement, so a bad byte costs one U+FFFD, never a crash.
//
// Follows the WHATWG tokenizer for the states that matter on real pages: data, tag open,
// tag name, the attribute states with all three value styles, comments (including the
// abrupt "<!-->" forms and "--!>"), doctype (name only), bogus comments, RCDATA (title,
// textarea), RAWTEXT (script, style, xmp, iframe, noembed, noframes, noscript) and
// PLAINTEXT. Not done: the script-data escape states ("<!--" inside a script hiding a
// "</script>"), doctype public/system identifiers, quirks mode, and foreign content (svg
// and math get HTML rules, so a <title> inside <svg> is RCDATA here).
//
// Switching into RCDATA/RAWTEXT is the tree builder's call in the spec; here the tokenizer
// does it itself on the start tag. Same answer for every tag outside svg/math.
#ifndef BROWSER_HTML_TOKENIZER_H
#define BROWSER_HTML_TOKENIZER_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

typedef enum TokenKind {
    TOKEN_END_OF_FILE = 0,
    TOKEN_START_TAG,
    TOKEN_END_TAG,
    TOKEN_TEXT,
    TOKEN_COMMENT,
    TOKEN_DOCTYPE,
} TokenKind;

// Offsets into Token.buffer, so the attribute table survives the buffer growing while the
// tag is still being read.
typedef struct TokenAttribute {
    uint32_t name_offset;
    uint32_t name_length;
    uint32_t value_offset;
    uint32_t value_length;
} TokenAttribute;

// Valid until the next html_tokenizer_next call.
typedef struct Token {
    TokenKind kind;
    const char *data;     // tag name (ASCII-lowercased), decoded text, comment body, doctype name
    size_t length;
    uint16_t tag;         // start/end tags: the tree builder's TagId for data, filled in by it once per token
    int self_closing;     // start tags only: "<br/>"
    const char *buffer;   // base for attribute offsets
    const TokenAttribute *attributes;
    uint32_t attribute_count;  // duplicates already dropped (first one wins, as in the spec)
    // DOCTYPE only: the identifiers (offsets into buffer, present only when has_* is set)
    // and the spec's force-quirks flag. A missing name is length 0.
    uint32_t public_offset;
    uint32_t public_length;
    uint32_t system_offset;
    uint32_t system_length;
    uint8_t has_public;
    uint8_t has_system;
    uint8_t force_quirks;
} Token;

typedef enum TokenizerState {
    TOKENIZER_DATA = 0,
    TOKENIZER_RCDATA,     // text with character references, ends at the matching end tag
    TOKENIZER_RAWTEXT,    // text taken literally, ends at the matching end tag
    TOKENIZER_PLAINTEXT,  // everything to the end of input is text
    TOKENIZER_SCRIPT_DATA,  // RAWTEXT plus the escape states: "<!--<script>" hides a "</script>"
} TokenizerState;

typedef struct HtmlTokenizer {
    // Page-load lifetime: the input copy, the token buffer and the attribute array all
    // live here and go in one arena_destroy at html_tokenizer_free.
    Arena *arena;
    // Private copy of the input with CR and CRLF turned into LF (the spec's input stream
    // preprocessing), so no state below has to think about carriage returns.
    unsigned char *input;
    size_t length;
    size_t position;
    TokenizerState state;
    char raw_end_tag[16];    // lowercase tag name whose end tag closes RCDATA/RAWTEXT
    size_t raw_end_tag_length;
    char *buffer;
    size_t buffer_length;
    size_t buffer_capacity;
    TokenAttribute *attributes;
    uint32_t attribute_count;
    uint32_t attribute_capacity;
    int out_of_memory;       // set once; the tokenizer then reports end of file
    // Set by the html5lib tokenizer tests, which run the tokenizer without a tree builder:
    // start tags then never switch to RCDATA/RAWTEXT/PLAINTEXT (in the spec that switch is
    // the tree builder's). Real parsing leaves it 0.
    int standalone;
    // Set by the tree builder while the adjusted current node is foreign (svg, math):
    // "<![CDATA[...]]>" is then text instead of a bogus comment.
    int cdata_allowed;
    Token token;
} HtmlTokenizer;

// Returns 0 on success, -1 if the arena or the input copy could not be allocated.
int html_tokenizer_init(HtmlTokenizer *tokenizer, const char *input, size_t length);
void html_tokenizer_free(HtmlTokenizer *tokenizer);
const Token *html_tokenizer_next(HtmlTokenizer *tokenizer);

// Decodes the character reference at input[0] == '&'. Writes the UTF-8 result to output
// (at least 8 bytes) and returns how many input bytes it consumed, or 0 when the text is
// not a reference and the '&' stays literal. in_attribute applies the spec's legacy rule:
// "&ampx" or "&amp=" inside an attribute value stays as written.
size_t html_decode_reference(const unsigned char *input, size_t length, int in_attribute, char *output, size_t *output_length);

// Encodes a code point as UTF-8 into output (at least 4 bytes); returns the byte count.
size_t utf8_encode(uint32_t code_point, char *output);

#endif
