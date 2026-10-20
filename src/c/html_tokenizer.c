// See html_tokenizer.h for what this covers and what it leaves out.
//
// This is a trust boundary: every byte comes from the network. The rules every function
// here keeps: never read at or past tokenizer->length, every unexpected byte has a defined
// meaning (the spec gives one to all of them), and allocation failure ends the token
// stream instead of writing anywhere.
#include "html_tokenizer.h"

#include <stdlib.h>
#include <string.h>

size_t utf8_encode(uint32_t code_point, char *output)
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

// The named references real pages use. The full table has 2231 entries; these are the ones
// that turn up in ordinary text. legacy = the spec also accepts it without the ';'
// ("&copy 2024"), which old pages rely on.
typedef struct NamedReference {
    const char *name;
    const char *utf8;
    int legacy;
} NamedReference;

static const NamedReference named_references[] = {
    {"amp", "&", 1},
    {"lt", "<", 1},
    {"gt", ">", 1},
    {"quot", "\"", 1},
    {"apos", "'", 0},
    {"nbsp", "\xC2\xA0", 1},
    {"copy", "\xC2\xA9", 1},
    {"reg", "\xC2\xAE", 1},
    {"hellip", "\xE2\x80\xA6", 0},
    {"mdash", "\xE2\x80\x94", 0},
    {"ndash", "\xE2\x80\x93", 0},
    {"laquo", "\xC2\xAB", 1},
    {"raquo", "\xC2\xBB", 1},
    // Not in the brief's list, but common enough in article text to be worth eight lines.
    {"lsquo", "\xE2\x80\x98", 0},
    {"rsquo", "\xE2\x80\x99", 0},
    {"ldquo", "\xE2\x80\x9C", 0},
    {"rdquo", "\xE2\x80\x9D", 0},
    {"bull", "\xE2\x80\xA2", 0},
    {"middot", "\xC2\xB7", 1},
    {"times", "\xC3\x97", 1},
    {"trade", "\xE2\x84\xA2", 0},
    {"euro", "\xE2\x82\xAC", 0},
    {"deg", "\xC2\xB0", 1},
};

// Numeric references to 0x80..0x9F mean the windows-1252 character, because that is what
// pages typing "&#150;" meant. Zero entries keep the code point as is.
static const uint16_t windows_1252_c1[32] = {
    0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178,
};

static int is_ascii_alpha(unsigned char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

static int is_ascii_digit(unsigned char character)
{
    return character >= '0' && character <= '9';
}

static int is_ascii_alphanumeric(unsigned char character)
{
    return is_ascii_alpha(character) || is_ascii_digit(character);
}

static int hex_value(unsigned char character)
{
    if (is_ascii_digit(character))
        return character - '0';
    if (character >= 'a' && character <= 'f')
        return character - 'a' + 10;
    if (character >= 'A' && character <= 'F')
        return character - 'A' + 10;
    return -1;
}

static int is_html_whitespace(unsigned char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f';
}

static unsigned char ascii_lower(unsigned char character)
{
    if (character >= 'A' && character <= 'Z')
        return (unsigned char)(character + 32);
    return character;
}

size_t html_decode_reference(const unsigned char *input, size_t length, int in_attribute, char *output, size_t *output_length)
{
    *output_length = 0;
    if (length < 2 || input[0] != '&')
        return 0;
    if (input[1] == '#') {
        size_t position = 2;
        int hexadecimal = 0;
        if (position < length && (input[position] == 'x' || input[position] == 'X')) {
            hexadecimal = 1;
            position++;
        }
        size_t digits_start = position;
        uint32_t value = 0;
        while (position < length) {
            int digit;
            if (hexadecimal)
                digit = hex_value(input[position]);
            else
                digit = is_ascii_digit(input[position]) ? input[position] - '0' : -1;
            if (digit < 0)
                break;
            // Saturate: "&#99999999999;" must not wrap around into a valid character.
            if (value <= 0x10FFFF)
                value = value * (hexadecimal ? 16 : 10) + (uint32_t)digit;
            position++;
        }
        if (position == digits_start)
            return 0;
        if (position < length && input[position] == ';')
            position++;
        if (value == 0 || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            value = 0xFFFD;
        else if (value >= 0x80 && value <= 0x9F && windows_1252_c1[value - 0x80] != 0)
            value = windows_1252_c1[value - 0x80];
        *output_length = utf8_encode(value, output);
        return position;
    }
    if (!is_ascii_alphanumeric(input[1]))
        return 0;
    // Longest name that matches; "&laquo;" must not stop at a shorter entry.
    const NamedReference *best = NULL;
    size_t best_length = 0;
    int best_has_semicolon = 0;
    size_t count = sizeof named_references / sizeof named_references[0];
    for (size_t index = 0; index < count; index++) {
        const NamedReference *reference = &named_references[index];
        size_t name_length = strlen(reference->name);
        if (1 + name_length > length)
            continue;
        if (memcmp(input + 1, reference->name, name_length) != 0)
            continue;
        int has_semicolon = 1 + name_length < length && input[1 + name_length] == ';';
        if (!has_semicolon && !reference->legacy)
            continue;
        if (name_length > best_length) {
            best = reference;
            best_length = name_length;
            best_has_semicolon = has_semicolon;
        }
    }
    if (!best)
        return 0;
    if (!best_has_semicolon && in_attribute) {
        size_t next = 1 + best_length;
        if (next < length && (input[next] == '=' || is_ascii_alphanumeric(input[next])))
            return 0;
    }
    size_t utf8_length = strlen(best->utf8);
    memcpy(output, best->utf8, utf8_length);
    *output_length = utf8_length;
    return 1 + best_length + (best_has_semicolon ? 1 : 0);
}

static int buffer_reserve(HtmlTokenizer *tokenizer, size_t extra)
{
    if (tokenizer->out_of_memory)
        return 0;
    if (tokenizer->buffer_length + extra <= tokenizer->buffer_capacity)
        return 1;
    size_t capacity = tokenizer->buffer_capacity ? tokenizer->buffer_capacity : 256;
    while (capacity < tokenizer->buffer_length + extra)
        capacity *= 2;
    char *grown = arena_resize(tokenizer->arena, tokenizer->buffer, capacity);
    if (!grown) {
        tokenizer->out_of_memory = 1;
        return 0;
    }
    tokenizer->buffer = grown;
    tokenizer->buffer_capacity = capacity;
    return 1;
}

static void buffer_append(HtmlTokenizer *tokenizer, const char *bytes, size_t length)
{
    if (!buffer_reserve(tokenizer, length))
        return;
    memcpy(tokenizer->buffer + tokenizer->buffer_length, bytes, length);
    tokenizer->buffer_length += length;
}

// U+FFFD for NUL, everything else as it came. Lowercasing is the caller's choice.
static void buffer_append_input_byte(HtmlTokenizer *tokenizer, unsigned char character)
{
    if (character == 0) {
        buffer_append(tokenizer, "\xEF\xBF\xBD", 3);
        return;
    }
    char byte = (char)character;
    buffer_append(tokenizer, &byte, 1);
}

int html_tokenizer_init(HtmlTokenizer *tokenizer, const char *input, size_t length)
{
    memset(tokenizer, 0, sizeof *tokenizer);
    // Sized for the input copy plus a working buffer, so a typical page is one malloc.
    tokenizer->arena = arena_create(length + 16384);
    if (!tokenizer->arena)
        return -1;
    tokenizer->input = arena_push(tokenizer->arena, length ? length : 1);
    if (!tokenizer->input) {
        arena_destroy(tokenizer->arena);
        tokenizer->arena = NULL;
        return -1;
    }
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)input[index];
        if (character == '\r') {
            tokenizer->input[written] = '\n';
            written++;
            if (index + 1 < length && input[index + 1] == '\n')
                index++;
            continue;
        }
        tokenizer->input[written] = character;
        written++;
    }
    tokenizer->length = written;
    return 0;
}

void html_tokenizer_free(HtmlTokenizer *tokenizer)
{
    arena_destroy(tokenizer->arena);
    memset(tokenizer, 0, sizeof *tokenizer);
}

static const Token *emit(HtmlTokenizer *tokenizer, TokenKind kind, size_t data_offset, size_t data_length)
{
    Token *token = &tokenizer->token;
    token->kind = kind;
    token->data = tokenizer->buffer ? tokenizer->buffer + data_offset : "";
    token->length = data_length;
    token->buffer = tokenizer->buffer;
    token->attributes = tokenizer->attributes;
    return token;
}

static const Token *emit_end_of_file(HtmlTokenizer *tokenizer)
{
    Token *token = &tokenizer->token;
    memset(token, 0, sizeof *token);
    token->kind = TOKEN_END_OF_FILE;
    token->data = "";
    return token;
}

// Case-insensitive: does input at position start with the lowercase ASCII word?
static int input_starts_with(const HtmlTokenizer *tokenizer, size_t position, const char *word)
{
    size_t word_length = strlen(word);
    if (position + word_length > tokenizer->length)
        return 0;
    for (size_t index = 0; index < word_length; index++) {
        if (ascii_lower(tokenizer->input[position + index]) != (unsigned char)word[index])
            return 0;
    }
    return 1;
}

// Text up to the next '<' that opens real markup (data state), with references decoded.
// A '<' that opens nothing ("a < b") is text. Returns with position at the '<' that does.
static void read_data_text(HtmlTokenizer *tokenizer)
{
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        unsigned char character = tokenizer->input[tokenizer->position];
        if (character == '<') {
            size_t next = tokenizer->position + 1;
            if (next < tokenizer->length) {
                unsigned char after = tokenizer->input[next];
                if (is_ascii_alpha(after) || after == '!' || after == '?' || after == '/') {
                    // "</" at the very end of input is text; any other "</x" is markup.
                    if (!(after == '/' && next + 1 >= tokenizer->length))
                        return;
                }
            }
            buffer_append(tokenizer, "<", 1);
            tokenizer->position++;
            continue;
        }
        if (character == '&') {
            char decoded[8];
            size_t decoded_length = 0;
            size_t consumed = html_decode_reference(tokenizer->input + tokenizer->position,
                                                    tokenizer->length - tokenizer->position, 0, decoded, &decoded_length);
            if (consumed > 0) {
                buffer_append(tokenizer, decoded, decoded_length);
                tokenizer->position += consumed;
                continue;
            }
        }
        buffer_append_input_byte(tokenizer, character);
        tokenizer->position++;
    }
}

// Is input at position "</name" followed by whitespace, '/' or '>' (or end of input)? The
// spec calls this an appropriate end tag; anything else ("</scriptx") is still raw text.
static int at_raw_end_tag(const HtmlTokenizer *tokenizer, size_t position)
{
    if (position + 2 + tokenizer->raw_end_tag_length > tokenizer->length)
        return 0;
    if (tokenizer->input[position] != '<' || tokenizer->input[position + 1] != '/')
        return 0;
    for (size_t index = 0; index < tokenizer->raw_end_tag_length; index++) {
        if (ascii_lower(tokenizer->input[position + 2 + index]) != (unsigned char)tokenizer->raw_end_tag[index])
            return 0;
    }
    size_t after = position + 2 + tokenizer->raw_end_tag_length;
    if (after >= tokenizer->length)
        return 1;
    unsigned char character = tokenizer->input[after];
    return is_html_whitespace(character) || character == '/' || character == '>';
}

static void read_raw_text(HtmlTokenizer *tokenizer, int decode_references)
{
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        unsigned char character = tokenizer->input[tokenizer->position];
        if (character == '<' && at_raw_end_tag(tokenizer, tokenizer->position))
            return;
        if (character == '&' && decode_references) {
            char decoded[8];
            size_t decoded_length = 0;
            size_t consumed = html_decode_reference(tokenizer->input + tokenizer->position,
                                                    tokenizer->length - tokenizer->position, 0, decoded, &decoded_length);
            if (consumed > 0) {
                buffer_append(tokenizer, decoded, decoded_length);
                tokenizer->position += consumed;
                continue;
            }
        }
        buffer_append_input_byte(tokenizer, character);
        tokenizer->position++;
    }
}

// After "<!--". Handles "<!-->" and "<!--->" (empty comments that close at once), "-->"
// and "--!>". An unterminated comment runs to the end of input, as in the spec.
static const Token *read_comment(HtmlTokenizer *tokenizer)
{
    size_t position = tokenizer->position;
    size_t length = tokenizer->length;
    if (position < length && tokenizer->input[position] == '>') {
        tokenizer->position = position + 1;
        return emit(tokenizer, TOKEN_COMMENT, 0, 0);
    }
    if (position + 1 < length && tokenizer->input[position] == '-' && tokenizer->input[position + 1] == '>') {
        tokenizer->position = position + 2;
        return emit(tokenizer, TOKEN_COMMENT, 0, 0);
    }
    size_t end = position;
    size_t resume = length;
    while (end < length) {
        if (tokenizer->input[end] == '-' && end + 2 < length && tokenizer->input[end + 1] == '-') {
            if (tokenizer->input[end + 2] == '>') {
                resume = end + 3;
                break;
            }
            if (end + 3 < length && tokenizer->input[end + 2] == '!' && tokenizer->input[end + 3] == '>') {
                resume = end + 4;
                break;
            }
        }
        end++;
    }
    for (size_t index = position; index < end && index < length; index++)
        buffer_append_input_byte(tokenizer, tokenizer->input[index]);
    tokenizer->position = resume;
    return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
}

// "<?...>", "<!x...>", "</ ...>": everything up to the next '>' becomes a comment.
static const Token *read_bogus_comment(HtmlTokenizer *tokenizer)
{
    while (tokenizer->position < tokenizer->length) {
        unsigned char character = tokenizer->input[tokenizer->position];
        tokenizer->position++;
        if (character == '>')
            break;
        buffer_append_input_byte(tokenizer, character);
    }
    return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
}

// After "<!doctype". Keeps the lowercased name; identifiers and quirks are skipped.
static const Token *read_doctype(HtmlTokenizer *tokenizer)
{
    while (tokenizer->position < tokenizer->length && is_html_whitespace(tokenizer->input[tokenizer->position]))
        tokenizer->position++;
    while (tokenizer->position < tokenizer->length) {
        unsigned char character = tokenizer->input[tokenizer->position];
        if (character == '>' || is_html_whitespace(character))
            break;
        buffer_append_input_byte(tokenizer, ascii_lower(character));
        tokenizer->position++;
    }
    while (tokenizer->position < tokenizer->length) {
        unsigned char character = tokenizer->input[tokenizer->position];
        tokenizer->position++;
        if (character == '>')
            break;
    }
    return emit(tokenizer, TOKEN_DOCTYPE, 0, tokenizer->buffer_length);
}

static int attribute_push(HtmlTokenizer *tokenizer)
{
    if (tokenizer->out_of_memory)
        return 0;
    if (tokenizer->attribute_count == tokenizer->attribute_capacity) {
        uint32_t capacity = tokenizer->attribute_capacity ? tokenizer->attribute_capacity * 2 : 8;
        TokenAttribute *grown = arena_resize(tokenizer->arena, tokenizer->attributes, capacity * sizeof *grown);
        if (!grown) {
            tokenizer->out_of_memory = 1;
            return 0;
        }
        tokenizer->attributes = grown;
        tokenizer->attribute_capacity = capacity;
    }
    TokenAttribute *attribute = &tokenizer->attributes[tokenizer->attribute_count];
    attribute->name_offset = (uint32_t)tokenizer->buffer_length;
    attribute->name_length = 0;
    attribute->value_offset = (uint32_t)tokenizer->buffer_length;
    attribute->value_length = 0;
    tokenizer->attribute_count++;
    return 1;
}

// The attribute just finished: if an earlier one has the same name, the spec drops the
// new one. Its bytes stay in the buffer as dead space; the token is short-lived.
static void attribute_finish(HtmlTokenizer *tokenizer)
{
    if (tokenizer->attribute_count == 0)
        return;
    TokenAttribute *last = &tokenizer->attributes[tokenizer->attribute_count - 1];
    for (uint32_t index = 0; index + 1 < tokenizer->attribute_count; index++) {
        TokenAttribute *earlier = &tokenizer->attributes[index];
        if (earlier->name_length == last->name_length &&
            memcmp(tokenizer->buffer + earlier->name_offset, tokenizer->buffer + last->name_offset, last->name_length) == 0) {
            tokenizer->attribute_count--;
            return;
        }
    }
}

// Starts at the first character of the tag name (after "<" or "</"). Runs the tag name
// and attribute states as one loop. Input ending inside a tag drops the tag, per spec.
static const Token *read_tag(HtmlTokenizer *tokenizer, int is_end_tag)
{
    enum {
        TAG_NAME,
        BEFORE_ATTRIBUTE_NAME,
        ATTRIBUTE_NAME,
        AFTER_ATTRIBUTE_NAME,
        BEFORE_ATTRIBUTE_VALUE,
        ATTRIBUTE_VALUE_DOUBLE,
        ATTRIBUTE_VALUE_SINGLE,
        ATTRIBUTE_VALUE_UNQUOTED,
        AFTER_ATTRIBUTE_VALUE_QUOTED,
        SELF_CLOSING_START_TAG,
    } state = TAG_NAME;
    size_t name_length = 0;
    int self_closing = 0;
    tokenizer->attribute_count = 0;
    while (!tokenizer->out_of_memory) {
        if (tokenizer->position >= tokenizer->length)
            return emit_end_of_file(tokenizer);
        unsigned char character = tokenizer->input[tokenizer->position];
        TokenAttribute *attribute = tokenizer->attribute_count ? &tokenizer->attributes[tokenizer->attribute_count - 1] : NULL;
        switch (state) {
        case TAG_NAME:
            tokenizer->position++;
            if (is_html_whitespace(character)) {
                state = BEFORE_ATTRIBUTE_NAME;
            } else if (character == '/') {
                state = SELF_CLOSING_START_TAG;
            } else if (character == '>') {
                goto finished;
            } else {
                buffer_append_input_byte(tokenizer, ascii_lower(character));
                name_length = tokenizer->buffer_length;
            }
            break;
        case BEFORE_ATTRIBUTE_NAME:
            if (is_html_whitespace(character)) {
                tokenizer->position++;
            } else if (character == '/' || character == '>') {
                state = AFTER_ATTRIBUTE_NAME;
            } else {
                if (!attribute_push(tokenizer))
                    break;
                state = ATTRIBUTE_NAME;
                if (character == '=') {
                    // "<a =x>": the spec starts an attribute literally named "=".
                    buffer_append(tokenizer, "=", 1);
                    tokenizer->attributes[tokenizer->attribute_count - 1].name_length = 1;
                    tokenizer->position++;
                }
            }
            break;
        case ATTRIBUTE_NAME:
            if (is_html_whitespace(character) || character == '/' || character == '>') {
                attribute->value_offset = (uint32_t)tokenizer->buffer_length;
                state = AFTER_ATTRIBUTE_NAME;
            } else if (character == '=') {
                tokenizer->position++;
                attribute->value_offset = (uint32_t)tokenizer->buffer_length;
                state = BEFORE_ATTRIBUTE_VALUE;
            } else {
                tokenizer->position++;
                size_t before = tokenizer->buffer_length;
                buffer_append_input_byte(tokenizer, ascii_lower(character));
                attribute->name_length += (uint32_t)(tokenizer->buffer_length - before);
            }
            break;
        case AFTER_ATTRIBUTE_NAME:
            if (is_html_whitespace(character)) {
                tokenizer->position++;
            } else if (character == '/') {
                tokenizer->position++;
                attribute_finish(tokenizer);
                state = SELF_CLOSING_START_TAG;
            } else if (character == '=') {
                tokenizer->position++;
                if (attribute)
                    attribute->value_offset = (uint32_t)tokenizer->buffer_length;
                state = BEFORE_ATTRIBUTE_VALUE;
            } else if (character == '>') {
                tokenizer->position++;
                attribute_finish(tokenizer);
                goto finished;
            } else {
                attribute_finish(tokenizer);
                state = BEFORE_ATTRIBUTE_NAME;
            }
            break;
        case BEFORE_ATTRIBUTE_VALUE:
            if (is_html_whitespace(character)) {
                tokenizer->position++;
            } else if (character == '"') {
                tokenizer->position++;
                state = ATTRIBUTE_VALUE_DOUBLE;
            } else if (character == '\'') {
                tokenizer->position++;
                state = ATTRIBUTE_VALUE_SINGLE;
            } else if (character == '>') {
                tokenizer->position++;
                attribute_finish(tokenizer);
                goto finished;
            } else {
                state = ATTRIBUTE_VALUE_UNQUOTED;
            }
            break;
        case ATTRIBUTE_VALUE_DOUBLE:
        case ATTRIBUTE_VALUE_SINGLE:
        case ATTRIBUTE_VALUE_UNQUOTED: {
            unsigned char quote = state == ATTRIBUTE_VALUE_DOUBLE ? '"' : (state == ATTRIBUTE_VALUE_SINGLE ? '\'' : 0);
            if (quote && character == quote) {
                tokenizer->position++;
                attribute_finish(tokenizer);
                state = AFTER_ATTRIBUTE_VALUE_QUOTED;
                break;
            }
            if (!quote && is_html_whitespace(character)) {
                tokenizer->position++;
                attribute_finish(tokenizer);
                state = BEFORE_ATTRIBUTE_NAME;
                break;
            }
            if (!quote && character == '>') {
                tokenizer->position++;
                attribute_finish(tokenizer);
                goto finished;
            }
            size_t before = tokenizer->buffer_length;
            if (character == '&') {
                char decoded[8];
                size_t decoded_length = 0;
                size_t consumed = html_decode_reference(tokenizer->input + tokenizer->position,
                                                        tokenizer->length - tokenizer->position, 1, decoded, &decoded_length);
                if (consumed > 0) {
                    buffer_append(tokenizer, decoded, decoded_length);
                    tokenizer->position += consumed;
                    attribute->value_length += (uint32_t)(tokenizer->buffer_length - before);
                    break;
                }
            }
            tokenizer->position++;
            buffer_append_input_byte(tokenizer, character);
            attribute->value_length += (uint32_t)(tokenizer->buffer_length - before);
            break;
        }
        case AFTER_ATTRIBUTE_VALUE_QUOTED:
            if (is_html_whitespace(character)) {
                tokenizer->position++;
                state = BEFORE_ATTRIBUTE_NAME;
            } else if (character == '/') {
                tokenizer->position++;
                state = SELF_CLOSING_START_TAG;
            } else if (character == '>') {
                tokenizer->position++;
                goto finished;
            } else {
                // "<a href="x"title="y">": missing space, spec reconsumes as a new name.
                state = BEFORE_ATTRIBUTE_NAME;
            }
            break;
        case SELF_CLOSING_START_TAG:
            if (character == '>') {
                tokenizer->position++;
                self_closing = 1;
                goto finished;
            }
            state = BEFORE_ATTRIBUTE_NAME;
            break;
        }
    }
    return emit_end_of_file(tokenizer);

finished:
    if (is_end_tag) {
        // Attributes on end tags are a parse error and are dropped; so is "</br/>"'s slash.
        tokenizer->attribute_count = 0;
        self_closing = 0;
    }
    const Token *token = emit(tokenizer, is_end_tag ? TOKEN_END_TAG : TOKEN_START_TAG, 0, name_length);
    tokenizer->token.self_closing = self_closing;
    tokenizer->token.attribute_count = tokenizer->attribute_count;
    if (!is_end_tag && !tokenizer->standalone) {
        static const struct {
            const char *name;
            TokenizerState state;
        } raw_tags[] = {
            {"title", TOKENIZER_RCDATA},     {"textarea", TOKENIZER_RCDATA}, {"script", TOKENIZER_RAWTEXT},
            {"style", TOKENIZER_RAWTEXT},    {"xmp", TOKENIZER_RAWTEXT},     {"iframe", TOKENIZER_RAWTEXT},
            {"noembed", TOKENIZER_RAWTEXT},  {"noframes", TOKENIZER_RAWTEXT}, {"noscript", TOKENIZER_RAWTEXT},
            {"plaintext", TOKENIZER_PLAINTEXT},
        };
        for (size_t index = 0; index < sizeof raw_tags / sizeof raw_tags[0]; index++) {
            size_t raw_length = strlen(raw_tags[index].name);
            if (raw_length == name_length && memcmp(tokenizer->buffer, raw_tags[index].name, raw_length) == 0) {
                tokenizer->state = raw_tags[index].state;
                memcpy(tokenizer->raw_end_tag, raw_tags[index].name, raw_length);
                tokenizer->raw_end_tag_length = raw_length;
                break;
            }
        }
    }
    return token;
}

const Token *html_tokenizer_next(HtmlTokenizer *tokenizer)
{
    tokenizer->buffer_length = 0;
    tokenizer->attribute_count = 0;
    memset(&tokenizer->token, 0, sizeof tokenizer->token);
    for (;;) {
        if (tokenizer->out_of_memory || tokenizer->position >= tokenizer->length)
            return emit_end_of_file(tokenizer);
        if (tokenizer->state == TOKENIZER_PLAINTEXT) {
            // No end tag ends plaintext; the rest of the input is one text token.
            while (tokenizer->position < tokenizer->length) {
                buffer_append_input_byte(tokenizer, tokenizer->input[tokenizer->position]);
                tokenizer->position++;
            }
            return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
        }
        if (tokenizer->state == TOKENIZER_RCDATA || tokenizer->state == TOKENIZER_RAWTEXT) {
            read_raw_text(tokenizer, tokenizer->state == TOKENIZER_RCDATA);
            // The end tag that stopped the raw text is read by the data state next call.
            tokenizer->state = TOKENIZER_DATA;
            if (tokenizer->buffer_length > 0)
                return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
            continue;
        }
        unsigned char character = tokenizer->input[tokenizer->position];
        if (character != '<') {
            read_data_text(tokenizer);
            if (tokenizer->buffer_length > 0)
                return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
            continue;
        }
        // read_data_text only stops at a '<' with at least one byte after it.
        unsigned char after = tokenizer->position + 1 < tokenizer->length ? tokenizer->input[tokenizer->position + 1] : 0;
        if (is_ascii_alpha(after)) {
            tokenizer->position += 1;
            return read_tag(tokenizer, 0);
        }
        if (after == '/') {
            size_t name_start = tokenizer->position + 2;
            unsigned char first = name_start < tokenizer->length ? tokenizer->input[name_start] : 0;
            if (is_ascii_alpha(first)) {
                tokenizer->position = name_start;
                return read_tag(tokenizer, 1);
            }
            if (first == '>') {
                // "</>" is dropped entirely.
                tokenizer->position = name_start + 1;
                continue;
            }
            tokenizer->position = name_start;
            return read_bogus_comment(tokenizer);
        }
        if (after == '!') {
            size_t declaration = tokenizer->position + 2;
            if (input_starts_with(tokenizer, declaration, "--")) {
                tokenizer->position = declaration + 2;
                return read_comment(tokenizer);
            }
            if (input_starts_with(tokenizer, declaration, "doctype")) {
                tokenizer->position = declaration + 7;
                return read_doctype(tokenizer);
            }
            tokenizer->position = declaration;
            return read_bogus_comment(tokenizer);
        }
        if (after == '?') {
            tokenizer->position += 1;
            return read_bogus_comment(tokenizer);
        }
        // Not reachable through read_data_text, but a '<' must never stall the loop.
        buffer_append(tokenizer, "<", 1);
        tokenizer->position++;
        return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
    }
}
