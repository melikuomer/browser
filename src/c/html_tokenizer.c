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

// Named references: the spec's full table (2231 keys), generated from the html5lib corpus
// (scripts/gen-entities.py). Keys carry their ';' when the spec's do; the ~100 legacy names
// that also match without it ("&copy 2024") are there a second time without it.
#include "html_entities.h"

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
    // The longest key that the input starts with ("&notit;" is "not" then "it;"): try each
    // length from the longest possible down, by binary search over the sorted keys. Only
    // runs at an '&', so the ~32 x 11 compares in the worst case do not show in parse time.
    size_t run = 0;
    while (1 + run < length && run < HTML_ENTITY_LONGEST && is_ascii_alphanumeric(input[1 + run]))
        run++;
    size_t longest = run + (1 + run < length && input[1 + run] == ';' && run < HTML_ENTITY_LONGEST ? 1 : 0);
    int found = -1;
    size_t best_length = 0;
    for (size_t candidate = longest; candidate > 0 && found < 0; candidate--) {
        size_t low = 0;
        size_t high = HTML_ENTITY_COUNT;
        while (low < high) {
            size_t middle = (low + high) / 2;
            const char *key = html_entities[middle].key;
            size_t key_length = strlen(key);
            size_t shorter = key_length < candidate ? key_length : candidate;
            int order = memcmp(key, input + 1, shorter);
            if (order == 0)
                order = key_length < candidate ? -1 : (key_length > candidate ? 1 : 0);
            if (order == 0) {
                found = (int)middle;
                best_length = candidate;
                break;
            }
            if (order < 0)
                low = middle + 1;
            else
                high = middle;
        }
    }
    if (found < 0)
        return 0;
    int best_has_semicolon = input[best_length] == ';';
    if (!best_has_semicolon && in_attribute) {
        size_t next = 1 + best_length;
        if (next < length && (input[next] == '=' || is_ascii_alphanumeric(input[next])))
            return 0;
    }
    const char *utf8 = html_entities[found].utf8;
    size_t utf8_length = strlen(utf8);
    memcpy(output, utf8, utf8_length);
    *output_length = utf8_length;
    return 1 + best_length;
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
    // CR and CRLF become LF. Copied in runs between CRs (most input has none): the byte loop
    // this replaced was 4 % of innerHTML's time on TodoMVC-jQuery (#62).
    size_t written = 0;
    size_t index = 0;
    while (index < length) {
        const char *carriage = memchr(input + index, '\r', length - index);
        size_t run = carriage ? (size_t)(carriage - (input + index)) : length - index;
        memcpy(tokenizer->input + written, input + index, run);
        written += run;
        index += run;
        if (!carriage)
            break;
        tokenizer->input[written] = '\n';
        written++;
        index++;
        if (index < length && input[index] == '\n')
            index++;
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
// Plain runs are copied in one go. NUL stays NUL here (the spec's data state emits it as
// is; the tree builder drops it in body and turns it into U+FFFD where text is kept).
static void read_data_text(HtmlTokenizer *tokenizer)
{
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        size_t run_start = tokenizer->position;
        while (tokenizer->position < tokenizer->length && tokenizer->input[tokenizer->position] != '<' &&
               tokenizer->input[tokenizer->position] != '&')
            tokenizer->position++;
        if (tokenizer->position > run_start)
            buffer_append(tokenizer, (const char *)tokenizer->input + run_start, tokenizer->position - run_start);
        if (tokenizer->position >= tokenizer->length)
            return;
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
        char decoded[8];
        size_t decoded_length = 0;
        size_t consumed = html_decode_reference(tokenizer->input + tokenizer->position, tokenizer->length - tokenizer->position, 0, decoded,
                                                &decoded_length);
        if (consumed > 0) {
            buffer_append(tokenizer, decoded, decoded_length);
            tokenizer->position += consumed;
            continue;
        }
        buffer_append(tokenizer, "&", 1);
        tokenizer->position++;
    }
}

// Is input at position "</name" followed by whitespace, '/' or '>' (or end of input)? The
// spec calls this an appropriate end tag; anything else ("</scriptx") is still raw text.
static int at_raw_end_tag(const HtmlTokenizer *tokenizer, size_t position)
{
    // No start tag yet (a tokenizer test starting in RCDATA): no end tag is appropriate.
    if (tokenizer->raw_end_tag_length == 0)
        return 0;
    if (position + 2 + tokenizer->raw_end_tag_length > tokenizer->length)
        return 0;
    if (tokenizer->input[position] != '<' || tokenizer->input[position + 1] != '/')
        return 0;
    for (size_t index = 0; index < tokenizer->raw_end_tag_length; index++) {
        if (ascii_lower(tokenizer->input[position + 2 + index]) != (unsigned char)tokenizer->raw_end_tag[index])
            return 0;
    }
    size_t after = position + 2 + tokenizer->raw_end_tag_length;
    // "</title" at the end of input is not an end tag (the tag never finished): text.
    if (after >= tokenizer->length)
        return 0;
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

// Script data with the spec's escape states: inside "<!--" a "<script>" opens a nested
// (double-escaped) region where "</script>" does not end the element, until "</script>"
// or "-->" closes it again. Everything is text; only an appropriate end tag outside the
// double-escaped region stops the run (position left at its '<').
static void read_script_data(HtmlTokenizer *tokenizer)
{
    enum {
        SCRIPT_DATA,
        ESCAPE_START,
        ESCAPE_START_DASH,
        ESCAPED,
        ESCAPED_DASH,
        ESCAPED_DASH_DASH,
        ESCAPED_LESS_THAN,
        DOUBLE_ESCAPE_START,
        DOUBLE_ESCAPED,
        DOUBLE_ESCAPED_DASH,
        DOUBLE_ESCAPED_DASH_DASH,
        DOUBLE_ESCAPED_LESS_THAN,
        DOUBLE_ESCAPE_END,
    } state = SCRIPT_DATA;
    // The spec's temporary buffer, only ever compared with "script".
    char word[8];
    size_t word_length = 0;
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        size_t position = tokenizer->position;
        unsigned char character = tokenizer->input[position];
        if (state == SCRIPT_DATA) {
            // Fast path: plain script text up to the next '<'.
            size_t run_end = position;
            while (run_end < tokenizer->length && tokenizer->input[run_end] != '<' && tokenizer->input[run_end] != 0)
                run_end++;
            if (run_end > position) {
                buffer_append(tokenizer, (const char *)tokenizer->input + position, run_end - position);
                tokenizer->position = run_end;
                continue;
            }
            if (character == 0) {
                buffer_append(tokenizer, "\xEF\xBF\xBD", 3);
                tokenizer->position++;
                continue;
            }
            if (at_raw_end_tag(tokenizer, position))
                return;
            buffer_append(tokenizer, "<", 1);
            tokenizer->position++;
            if (tokenizer->position < tokenizer->length && tokenizer->input[tokenizer->position] == '!') {
                buffer_append(tokenizer, "!", 1);
                tokenizer->position++;
                state = ESCAPE_START;
            }
            continue;
        }
        int dash = character == '-';
        int whitespace = is_html_whitespace(character) || character == '/' || character == '>';
        switch (state) {
        case ESCAPE_START:
        case ESCAPE_START_DASH:
            if (!dash) {
                state = SCRIPT_DATA;
                continue;  // reconsume
            }
            state = state == ESCAPE_START ? ESCAPE_START_DASH : ESCAPED_DASH_DASH;
            break;
        case ESCAPED:
        case ESCAPED_DASH:
        case ESCAPED_DASH_DASH:
            if (dash) {
                state = state == ESCAPED ? ESCAPED_DASH : ESCAPED_DASH_DASH;
            } else if (character == '<') {
                if (at_raw_end_tag(tokenizer, position))
                    return;
                state = ESCAPED_LESS_THAN;
            } else if (character == '>' && state == ESCAPED_DASH_DASH) {
                state = SCRIPT_DATA;
            } else {
                state = ESCAPED;
            }
            break;
        case ESCAPED_LESS_THAN:
            if (is_ascii_alpha(character)) {
                word_length = 0;
                state = DOUBLE_ESCAPE_START;
                continue;  // reconsume
            }
            state = ESCAPED;
            continue;  // reconsume ('/' not followed by our end tag is plain text too)
        case DOUBLE_ESCAPE_START:
        case DOUBLE_ESCAPE_END:
            if (whitespace) {
                int is_script = word_length == 6 && memcmp(word, "script", 6) == 0;
                if (state == DOUBLE_ESCAPE_START)
                    state = is_script ? DOUBLE_ESCAPED : ESCAPED;
                else
                    state = is_script ? ESCAPED : DOUBLE_ESCAPED;
            } else if (is_ascii_alpha(character)) {
                if (word_length < sizeof word)
                    word[word_length] = (char)ascii_lower(character);
                word_length++;
            } else {
                state = state == DOUBLE_ESCAPE_START ? ESCAPED : DOUBLE_ESCAPED;
                continue;  // reconsume
            }
            break;
        case DOUBLE_ESCAPED:
        case DOUBLE_ESCAPED_DASH:
        case DOUBLE_ESCAPED_DASH_DASH:
            if (dash) {
                state = state == DOUBLE_ESCAPED ? DOUBLE_ESCAPED_DASH : DOUBLE_ESCAPED_DASH_DASH;
            } else if (character == '<') {
                state = DOUBLE_ESCAPED_LESS_THAN;
            } else if (character == '>' && state == DOUBLE_ESCAPED_DASH_DASH) {
                state = SCRIPT_DATA;
            } else {
                state = DOUBLE_ESCAPED;
            }
            break;
        case DOUBLE_ESCAPED_LESS_THAN:
            if (character == '/') {
                word_length = 0;
                state = DOUBLE_ESCAPE_END;
                break;
            }
            state = DOUBLE_ESCAPED;
            continue;  // reconsume
        case SCRIPT_DATA:
            break;
        }
        if (character == 0)
            buffer_append(tokenizer, "\xEF\xBF\xBD", 3);
        else
            buffer_append(tokenizer, (const char *)&tokenizer->input[position], 1);
        tokenizer->position++;
    }
}

// After "<!--": the spec's comment states, start to end ("<!-->", "<!--->", "--!>",
// "<!--" nested inside, EOF anywhere). NUL becomes U+FFFD.
static const Token *read_comment(HtmlTokenizer *tokenizer)
{
    enum {
        START,
        START_DASH,
        COMMENT,
        LESS_THAN,
        LESS_THAN_BANG,
        LESS_THAN_BANG_DASH,
        LESS_THAN_BANG_DASH_DASH,
        END_DASH,
        END,
        END_BANG,
    } state = START;
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        unsigned char character = tokenizer->input[tokenizer->position];
        switch (state) {
        case START:
            if (character == '-') {
                state = START_DASH;
                break;
            }
            if (character == '>') {
                tokenizer->position++;
                return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
            }
            state = COMMENT;
            continue;
        case START_DASH:
            if (character == '-') {
                state = END;
                break;
            }
            if (character == '>') {
                tokenizer->position++;
                return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
            }
            buffer_append(tokenizer, "-", 1);
            state = COMMENT;
            continue;
        case COMMENT: {
            // Fast path: a run with no '<', '-' or NUL.
            size_t run_end = tokenizer->position;
            while (run_end < tokenizer->length && tokenizer->input[run_end] != '<' && tokenizer->input[run_end] != '-' && tokenizer->input[run_end] != 0)
                run_end++;
            if (run_end > tokenizer->position) {
                buffer_append(tokenizer, (const char *)tokenizer->input + tokenizer->position, run_end - tokenizer->position);
                tokenizer->position = run_end;
                continue;
            }
            if (character == '<') {
                buffer_append(tokenizer, "<", 1);
                state = LESS_THAN;
            } else if (character == '-') {
                state = END_DASH;
            } else {
                buffer_append_input_byte(tokenizer, character);
            }
            break;
        }
        case LESS_THAN:
            if (character == '!') {
                buffer_append(tokenizer, "!", 1);
                state = LESS_THAN_BANG;
            } else if (character == '<') {
                buffer_append(tokenizer, "<", 1);
            } else {
                state = COMMENT;
                continue;
            }
            break;
        case LESS_THAN_BANG:
            if (character == '-') {
                state = LESS_THAN_BANG_DASH;
                break;
            }
            state = COMMENT;
            continue;
        case LESS_THAN_BANG_DASH:
            if (character == '-') {
                state = LESS_THAN_BANG_DASH_DASH;
                break;
            }
            state = END_DASH;
            continue;
        case LESS_THAN_BANG_DASH_DASH:
            state = END;  // '>' ends the comment; anything else is a nested-comment error
            continue;
        case END_DASH:
            if (character == '-') {
                state = END;
                break;
            }
            buffer_append(tokenizer, "-", 1);
            state = COMMENT;
            continue;
        case END:
            if (character == '>') {
                tokenizer->position++;
                return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
            }
            if (character == '!') {
                state = END_BANG;
                break;
            }
            if (character == '-') {
                buffer_append(tokenizer, "-", 1);
                break;
            }
            buffer_append(tokenizer, "--", 2);
            state = COMMENT;
            continue;
        case END_BANG:
            if (character == '-') {
                buffer_append(tokenizer, "--!", 3);
                state = END_DASH;
                break;
            }
            if (character == '>') {
                tokenizer->position++;
                return emit(tokenizer, TOKEN_COMMENT, 0, tokenizer->buffer_length);
            }
            buffer_append(tokenizer, "--!", 3);
            state = COMMENT;
            continue;
        }
        tokenizer->position++;
    }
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

// After "<!doctype": the spec's DOCTYPE states. The name is lowercased; the public and
// system identifiers follow it in the buffer; force_quirks is set wherever the spec sets
// it (EOF, missing name, junk), which is what decides quirks mode in the tree builder.
static const Token *read_doctype(HtmlTokenizer *tokenizer)
{
    enum {
        BEFORE_NAME,
        NAME,
        AFTER_NAME,
        BEFORE_IDENTIFIER,
        IDENTIFIER_DOUBLE,
        IDENTIFIER_SINGLE,
        AFTER_IDENTIFIER,
        BOGUS,
    } state = BEFORE_NAME;
    int reading_system = 0;  // which identifier BEFORE_IDENTIFIER / IDENTIFIER_* / AFTER_IDENTIFIER are about
    int force_quirks = 0;
    size_t name_length = 0;
    uint32_t identifier_offset = 0;
    Token *token = &tokenizer->token;
    while (tokenizer->position < tokenizer->length && !tokenizer->out_of_memory) {
        unsigned char character = tokenizer->input[tokenizer->position];
        int whitespace = is_html_whitespace(character);
        switch (state) {
        case BEFORE_NAME:
            if (whitespace)
                break;
            if (character == '>') {
                tokenizer->position++;
                force_quirks = 1;
                goto done;
            }
            state = NAME;
            continue;
        case NAME:
            if (whitespace) {
                state = AFTER_NAME;
            } else if (character == '>') {
                tokenizer->position++;
                goto done;
            } else {
                buffer_append_input_byte(tokenizer, ascii_lower(character));
                name_length = tokenizer->buffer_length;
            }
            break;
        case AFTER_NAME:
            if (whitespace)
                break;
            if (character == '>') {
                tokenizer->position++;
                goto done;
            }
            if (input_starts_with(tokenizer, tokenizer->position, "public") || input_starts_with(tokenizer, tokenizer->position, "system")) {
                reading_system = ascii_lower(character) == 's';
                tokenizer->position += 6;
                // The keyword state: a quote straight after the keyword is an error but
                // still starts the identifier; whitespace leads to BEFORE_IDENTIFIER.
                state = BEFORE_IDENTIFIER;
                continue;
            }
            force_quirks = 1;
            state = BOGUS;
            continue;
        case BEFORE_IDENTIFIER:
            if (whitespace)
                break;
            if (character == '"' || character == '\'') {
                identifier_offset = (uint32_t)tokenizer->buffer_length;
                if (reading_system)
                    token->has_system = 1;
                else
                    token->has_public = 1;
                state = character == '"' ? IDENTIFIER_DOUBLE : IDENTIFIER_SINGLE;
                break;
            }
            if (character == '>') {
                tokenizer->position++;
                force_quirks = 1;
                goto done;
            }
            force_quirks = 1;
            state = BOGUS;
            continue;
        case IDENTIFIER_DOUBLE:
        case IDENTIFIER_SINGLE: {
            unsigned char quote = state == IDENTIFIER_DOUBLE ? '"' : '\'';
            if (character == quote || character == '>') {
                uint32_t identifier_length = (uint32_t)tokenizer->buffer_length - identifier_offset;
                if (reading_system) {
                    token->system_offset = identifier_offset;
                    token->system_length = identifier_length;
                } else {
                    token->public_offset = identifier_offset;
                    token->public_length = identifier_length;
                }
                if (character == '>') {
                    tokenizer->position++;
                    force_quirks = 1;
                    goto done;
                }
                state = AFTER_IDENTIFIER;
                break;
            }
            buffer_append_input_byte(tokenizer, character);
            break;
        }
        case AFTER_IDENTIFIER:
            if (whitespace) {
                // After the public identifier: "between public and system" (a quote starts
                // the system identifier). After the system identifier: only '>' counts.
                break;
            }
            if (character == '>') {
                tokenizer->position++;
                goto done;
            }
            if (!reading_system && (character == '"' || character == '\'')) {
                reading_system = 1;
                state = BEFORE_IDENTIFIER;
                continue;
            }
            if (!reading_system)
                force_quirks = 1;
            state = BOGUS;
            continue;
        case BOGUS:
            if (character == '>') {
                tokenizer->position++;
                goto done;
            }
            break;
        }
        tokenizer->position++;
    }
    // End of input inside the doctype: force-quirks, except in the bogus state (the
    // spec's bogus DOCTYPE state just emits what it has).
    if (state != BOGUS)
        force_quirks = 1;
    if (state == IDENTIFIER_DOUBLE || state == IDENTIFIER_SINGLE) {
        uint32_t identifier_length = (uint32_t)tokenizer->buffer_length - identifier_offset;
        if (reading_system) {
            token->system_offset = identifier_offset;
            token->system_length = identifier_length;
        } else {
            token->public_offset = identifier_offset;
            token->public_length = identifier_length;
        }
    }
done:;
    uint8_t has_public = token->has_public;
    uint8_t has_system = token->has_system;
    uint32_t public_offset = token->public_offset;
    uint32_t public_length = token->public_length;
    uint32_t system_offset = token->system_offset;
    uint32_t system_length = token->system_length;
    emit(tokenizer, TOKEN_DOCTYPE, 0, name_length);
    token->has_public = has_public;
    token->has_system = has_system;
    token->public_offset = public_offset;
    token->public_length = public_length;
    token->system_offset = system_offset;
    token->system_length = system_length;
    token->force_quirks = (uint8_t)(force_quirks || name_length == 0);
    return token;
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

// Name and value runs inside a tag, appended in one go instead of a byte per trip through
// read_tag's state switch (each byte paid the switch, a reserve check and a call: read_tag was
// 18 % of TodoMVC-jQuery's innerHTML time, #62). Each takes the run from the current position
// up to the first byte its state has to look at, which is left for the switch.
static int ends_name(unsigned char character, int stop_at_equals)
{
    return is_html_whitespace(character) || character == '/' || character == '>' || character == 0 || (stop_at_equals && character == '=');
}

// A tag or attribute name run, lowercased. Returns its length.
static size_t append_name_run(HtmlTokenizer *tokenizer, int stop_at_equals)
{
    size_t start = tokenizer->position;
    size_t end = start;
    while (end < tokenizer->length && !ends_name(tokenizer->input[end], stop_at_equals))
        end++;
    size_t run = end - start;
    if (run == 0 || !buffer_reserve(tokenizer, run))
        return 0;
    char *output = tokenizer->buffer + tokenizer->buffer_length;
    for (size_t index = 0; index < run; index++)
        output[index] = (char)ascii_lower(tokenizer->input[start + index]);
    tokenizer->buffer_length += run;
    tokenizer->position = end;
    return run;
}

// An attribute value run as written: up to the quote (0 for unquoted values, which also stop
// at whitespace and '>'), a character reference or a NUL. Returns its length.
static size_t append_value_run(HtmlTokenizer *tokenizer, unsigned char quote)
{
    size_t start = tokenizer->position;
    size_t end = start;
    while (end < tokenizer->length) {
        unsigned char character = tokenizer->input[end];
        if (character == '&' || character == 0 || (quote ? character == quote : (is_html_whitespace(character) || character == '>')))
            break;
        end++;
    }
    size_t run = end - start;
    if (run == 0)
        return 0;
    buffer_append(tokenizer, (const char *)tokenizer->input + start, run);
    tokenizer->position = end;
    return run;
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
            } else if (character != 0) {
                tokenizer->position--;
                append_name_run(tokenizer, 0);
                name_length = tokenizer->buffer_length;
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
            } else if (character != 0) {
                attribute->name_length += (uint32_t)append_name_run(tokenizer, 1);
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
            if (character != '&' && character != 0) {
                attribute->value_length += (uint32_t)append_value_run(tokenizer, quote);
                break;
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
            {"title", TOKENIZER_RCDATA},     {"textarea", TOKENIZER_RCDATA}, {"script", TOKENIZER_SCRIPT_DATA},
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
        if (tokenizer->state == TOKENIZER_RCDATA || tokenizer->state == TOKENIZER_RAWTEXT || tokenizer->state == TOKENIZER_SCRIPT_DATA) {
            if (tokenizer->state == TOKENIZER_SCRIPT_DATA)
                read_script_data(tokenizer);
            else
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
            if (name_start >= tokenizer->length) {
                // "</" at the end of input is text.
                buffer_append(tokenizer, "</", 2);
                tokenizer->position = name_start;
                return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
            }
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
            // "<![CDATA[" (case-sensitive) in svg/math: text up to "]]>" or the end.
            if (tokenizer->cdata_allowed && declaration + 7 <= tokenizer->length &&
                memcmp(tokenizer->input + declaration, "[CDATA[", 7) == 0) {
                size_t start = declaration + 7;
                size_t end = start;
                while (end < tokenizer->length && !(end + 2 < tokenizer->length && tokenizer->input[end] == ']' &&
                                                    tokenizer->input[end + 1] == ']' && tokenizer->input[end + 2] == '>'))
                    end++;
                buffer_append(tokenizer, (const char *)tokenizer->input + start, end - start);
                tokenizer->position = end < tokenizer->length ? end + 3 : end;
                if (tokenizer->buffer_length > 0)
                    return emit(tokenizer, TOKEN_TEXT, 0, tokenizer->buffer_length);
                continue;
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
