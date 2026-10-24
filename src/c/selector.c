// See selector.h for what is supported. Matching runs right to left with four outcomes,
// so descendant and sibling combinators never go exponential: a failed ancestor search
// fails the whole selector (no other ancestor can do better), a failed sibling search
// fails every sibling arrangement. Cost is compounds x (depth + siblings) at worst.
#include "selector.h"

#include <stdlib.h>
#include <string.h>

#include "form.h"
#include "os.h"

static int is_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

static int is_identifier_byte(unsigned char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '-' || character == '_' || character >= 0x80;
}

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int equals_ignoring_case(const char *left, size_t left_length, const char *right, size_t right_length)
{
    if (left_length != right_length)
        return 0;
    for (size_t index = 0; index < left_length; index++) {
        if (lower(left[index]) != lower(right[index]))
            return 0;
    }
    return 1;
}

// ---- parsing -----------------------------------------------------------------------------

typedef struct Parser {
    const char *text;
    size_t length;
    size_t position;
    SelectorList *list;
} Parser;

static void skip_whitespace(Parser *parser)
{
    while (parser->position < parser->length && is_whitespace(parser->text[parser->position]))
        parser->position++;
}

// A backslash starts an escape unless a newline follows it (CSS Syntax 3, 4.3.8). At the end
// of the text it still does, and stands for U+FFFD.
static int starts_escape(const Parser *parser, size_t position)
{
    if (position >= parser->length || parser->text[position] != '\\')
        return 0;
    if (position + 1 >= parser->length)
        return 1;
    char next = parser->text[position + 1];
    return next != '\n' && next != '\r' && next != '\f';
}

static int append_unescaped(Parser *parser, const char *bytes, size_t count)
{
    SelectorList *list = parser->list;
    if (count > SELECTOR_MAXIMUM_UNESCAPED - list->unescaped_length)
        return -1;
    memcpy(list->unescaped + list->unescaped_length, bytes, count);
    list->unescaped_length += (uint32_t)count;
    return 0;
}

static int hex_digit(char character)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    character = lower(character);
    if (character >= 'a' && character <= 'f')
        return character - 'a' + 10;
    return -1;
}

// The escape whose backslash is at parser->position, appended as UTF-8 (CSS Syntax 3, 4.3.7):
// up to six hex digits and one whitespace after them (CRLF counts as one), where 0, a
// surrogate and anything past U+10FFFF become U+FFFD; otherwise the next code point itself,
// all of its UTF-8 bytes.
static int consume_escape(Parser *parser)
{
    parser->position++;
    if (parser->position >= parser->length)
        return append_unescaped(parser, "\xef\xbf\xbd", 3);
    if (hex_digit(parser->text[parser->position]) >= 0) {
        uint32_t value = 0;
        int digits = 0;
        while (digits < 6 && parser->position < parser->length && hex_digit(parser->text[parser->position]) >= 0) {
            value = value * 16 + (uint32_t)hex_digit(parser->text[parser->position]);
            parser->position++;
            digits++;
        }
        if (parser->position < parser->length && is_whitespace(parser->text[parser->position])) {
            int crlf = parser->text[parser->position] == '\r' && parser->position + 1 < parser->length && parser->text[parser->position + 1] == '\n';
            parser->position += crlf ? 2 : 1;
        }
        if (value == 0 || (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF)
            value = 0xFFFD;
        char utf8[4];
        size_t count;
        if (value < 0x80) {
            utf8[0] = (char)value;
            count = 1;
        } else if (value < 0x800) {
            utf8[0] = (char)(0xC0 | (value >> 6));
            utf8[1] = (char)(0x80 | (value & 0x3F));
            count = 2;
        } else if (value < 0x10000) {
            utf8[0] = (char)(0xE0 | (value >> 12));
            utf8[1] = (char)(0x80 | ((value >> 6) & 0x3F));
            utf8[2] = (char)(0x80 | (value & 0x3F));
            count = 3;
        } else {
            utf8[0] = (char)(0xF0 | (value >> 18));
            utf8[1] = (char)(0x80 | ((value >> 12) & 0x3F));
            utf8[2] = (char)(0x80 | ((value >> 6) & 0x3F));
            utf8[3] = (char)(0x80 | (value & 0x3F));
            count = 4;
        }
        return append_unescaped(parser, utf8, count);
    }
    size_t count = 1;
    if ((unsigned char)parser->text[parser->position] >= 0x80) {
        while (parser->position + count < parser->length && ((unsigned char)parser->text[parser->position + count] & 0xC0) == 0x80)
            count++;
    }
    int status = append_unescaped(parser, parser->text + parser->position, count);
    parser->position += count;
    return status;
}

// A name: identifier bytes and escapes. Without escapes it points into the text; with them it
// is decoded, from its first byte, into the list's unescaped buffer and points there.
static int read_identifier(Parser *parser, const char **start, uint32_t *length)
{
    size_t begin = parser->position;
    while (parser->position < parser->length && is_identifier_byte((unsigned char)parser->text[parser->position]))
        parser->position++;
    if (!starts_escape(parser, parser->position)) {
        if (parser->position == begin)
            return -1;
        *start = parser->text + begin;
        *length = (uint32_t)(parser->position - begin);
        return 0;
    }
    uint32_t decoded = parser->list->unescaped_length;
    if (append_unescaped(parser, parser->text + begin, parser->position - begin) != 0)
        return -1;
    for (;;) {
        if (starts_escape(parser, parser->position)) {
            if (consume_escape(parser) != 0)
                return -1;
        } else if (parser->position < parser->length && is_identifier_byte((unsigned char)parser->text[parser->position])) {
            if (append_unescaped(parser, parser->text + parser->position, 1) != 0)
                return -1;
            parser->position++;
        } else {
            break;
        }
    }
    *start = parser->list->unescaped + decoded;
    *length = parser->list->unescaped_length - decoded;
    return 0;
}

static SelectorPart *new_part(Parser *parser, SelectorPartKind kind)
{
    if (parser->list->part_count >= SELECTOR_MAXIMUM_PARTS)
        return NULL;
    SelectorPart *part = &parser->list->parts[parser->list->part_count];
    parser->list->part_count++;
    memset(part, 0, sizeof *part);
    part->kind = (uint8_t)kind;
    return part;
}

static int parse_attribute(Parser *parser)
{
    parser->position++;  // '['
    skip_whitespace(parser);
    SelectorPart *part = new_part(parser, SELECTOR_ATTRIBUTE_EXISTS);
    if (!part || read_identifier(parser, &part->name, &part->name_length) != 0)
        return -1;
    skip_whitespace(parser);
    if (parser->position >= parser->length)
        return -1;
    char operator = parser->text[parser->position];
    if (operator == ']') {
        parser->position++;
        return 0;
    }
    if (operator == '=') {
        part->kind = SELECTOR_ATTRIBUTE_EQUALS;
        parser->position++;
    } else if ((operator == '^' || operator == '$' || operator == '*' || operator == '~' || operator == '|') &&
               parser->position + 1 < parser->length && parser->text[parser->position + 1] == '=') {
        part->kind = operator == '^' ? SELECTOR_ATTRIBUTE_PREFIX : operator == '$' ? SELECTOR_ATTRIBUTE_SUFFIX
                     : operator == '*' ? SELECTOR_ATTRIBUTE_SUBSTRING : operator == '~' ? SELECTOR_ATTRIBUTE_WORD
                                                                                         : SELECTOR_ATTRIBUTE_DASH;
        parser->position += 2;
    } else {
        return -1;
    }
    skip_whitespace(parser);
    if (parser->position >= parser->length)
        return -1;
    char quote = parser->text[parser->position];
    if (quote == '"' || quote == '\'') {
        parser->position++;
        size_t begin = parser->position;
        while (parser->position < parser->length && parser->text[parser->position] != quote && parser->text[parser->position] != '\\')
            parser->position++;
        // End of input closes an open string (CSS Syntax: EOF in a string is a parse error
        // that still yields the string); see the ']' below.
        part->value = parser->text + begin;
        part->value_length = (uint32_t)(parser->position - begin);
        if (parser->position < parser->length && parser->text[parser->position] == '\\') {
            // Escapes: the string is decoded into the list's buffer. A backslash before a
            // newline continues the string on the next line; one at the end adds nothing.
            uint32_t decoded = parser->list->unescaped_length;
            if (append_unescaped(parser, part->value, part->value_length) != 0)
                return -1;
            while (parser->position < parser->length && parser->text[parser->position] != quote) {
                if (parser->text[parser->position] != '\\') {
                    if (append_unescaped(parser, parser->text + parser->position, 1) != 0)
                        return -1;
                    parser->position++;
                } else if (parser->position + 1 >= parser->length) {
                    parser->position++;
                } else if (!starts_escape(parser, parser->position)) {
                    int crlf = parser->text[parser->position + 1] == '\r' && parser->position + 2 < parser->length &&
                               parser->text[parser->position + 2] == '\n';
                    parser->position += crlf ? 3 : 2;
                } else if (consume_escape(parser) != 0) {
                    return -1;
                }
            }
            part->value = parser->list->unescaped + decoded;
            part->value_length = parser->list->unescaped_length - decoded;
        }
        if (parser->position < parser->length)
            parser->position++;
    } else if (read_identifier(parser, &part->value, &part->value_length) != 0) {
        return -1;
    }
    skip_whitespace(parser);
    // The flags: i compares the value ASCII case-insensitively, s case-sensitively (the
    // default for every attribute here).
    if (parser->position < parser->length && (lower(parser->text[parser->position]) == 'i' || lower(parser->text[parser->position]) == 's')) {
        part->a = lower(parser->text[parser->position]) == 'i';
        parser->position++;
        skip_whitespace(parser);
    }
    // End of input closes the bracket, as CSS closes every open block at EOF: Chrome accepts
    // '*[data-target="#report-issue-modal"' (dotnet.microsoft.com's report-an-issue script
    // passes exactly that to jQuery).
    if (parser->position >= parser->length)
        return 0;
    if (parser->text[parser->position] != ']')
        return -1;
    parser->position++;
    return 0;
}

// an+b as in :nth-child(): "odd", "even", "3", "2n", "-n+3", "2n+1", "+5", " 2n - 1 ".
static int parse_nth(Parser *parser, int32_t *a, int32_t *b)
{
    skip_whitespace(parser);
    size_t start = parser->position;
    while (parser->position < parser->length && parser->text[parser->position] != ')')
        parser->position++;
    if (parser->position >= parser->length)
        return -1;
    // Copy without spaces, lowercase.
    char compact[32];
    size_t length = 0;
    for (size_t index = start; index < parser->position; index++) {
        if (is_whitespace(parser->text[index]))
            continue;
        if (length + 1 >= sizeof compact)
            return -1;
        compact[length++] = lower(parser->text[index]);
    }
    compact[length] = 0;
    parser->position++;  // ')'
    if (strcmp(compact, "odd") == 0) {
        *a = 2;
        *b = 1;
        return 0;
    }
    if (strcmp(compact, "even") == 0) {
        *a = 2;
        *b = 0;
        return 0;
    }
    char *n = strchr(compact, 'n');
    if (!n) {
        char *end;
        long value = strtol(compact, &end, 10);
        if (end == compact || *end || value > 1000000 || value < -1000000)
            return -1;
        *a = 0;
        *b = (int32_t)value;
        return 0;
    }
    long a_value;
    if (n == compact || (n == compact + 1 && compact[0] == '+'))
        a_value = 1;
    else if (n == compact + 1 && compact[0] == '-')
        a_value = -1;
    else {
        char *end;
        *n = 0;
        a_value = strtol(compact, &end, 10);
        if (*end)
            return -1;
        *n = 'n';
    }
    long b_value = 0;
    if (n[1]) {
        if (n[1] != '+' && n[1] != '-')
            return -1;
        char *end;
        b_value = strtol(n + 1, &end, 10);
        if (end == n + 2 || *end)
            return -1;
    }
    if (a_value > 1000000 || a_value < -1000000 || b_value > 1000000 || b_value < -1000000)
        return -1;
    *a = (int32_t)a_value;
    *b = (int32_t)b_value;
    return 0;
}

static int parse_simple_parts(Parser *parser, int inside_not, int *empty, uint8_t *pseudo_element);
static int parse_inline_not(Parser *parser);

static int parse_pseudo(Parser *parser, int inside_not, uint8_t *pseudo_element)
{
    parser->position++;  // ':'
    int element = 0;
    if (parser->position < parser->length && parser->text[parser->position] == ':') {
        parser->position++;
        element = 1;
    }
    const char *name;
    uint32_t name_length;
    if (read_identifier(parser, &name, &name_length) != 0)
        return -1;
    int function = parser->position < parser->length && parser->text[parser->position] == '(';
    if (function)
        parser->position++;
    if (!function && (equals_ignoring_case(name, name_length, "before", 6) || equals_ignoring_case(name, name_length, "after", 5))) {
        if (inside_not)
            return -1;
        *pseudo_element = equals_ignoring_case(name, name_length, "before", 6) ? SELECTOR_PSEUDO_BEFORE : SELECTOR_PSEUDO_AFTER;
        return 0;
    }
    if (!function && equals_ignoring_case(name, name_length, "first-letter", 12)) {
        if (inside_not)
            return -1;
        *pseudo_element = SELECTOR_PSEUDO_FIRST_LETTER;
        return 0;
    }
    if (element)
        return -1;  // other pseudo-elements (::marker, ::placeholder, ...) are not supported
    static const struct {
        const char *name;
        SelectorPartKind kind;
    } simple[] = {
        {"first-child", SELECTOR_FIRST_CHILD},   {"last-child", SELECTOR_LAST_CHILD},     {"only-child", SELECTOR_ONLY_CHILD},
        {"root", SELECTOR_ROOT},                 {"empty", SELECTOR_EMPTY},               {"link", SELECTOR_LINK},
        {"visited", SELECTOR_NEVER},             {"any-link", SELECTOR_LINK},             {"checked", SELECTOR_CHECKED},
        {"disabled", SELECTOR_DISABLED},         {"enabled", SELECTOR_ENABLED},           {"hover", SELECTOR_NEVER},
        {"focus", SELECTOR_NEVER},               {"active", SELECTOR_NEVER},              {"focus-within", SELECTOR_NEVER},
        {"focus-visible", SELECTOR_NEVER},       {"target", SELECTOR_NEVER},              {"first-of-type", SELECTOR_FIRST_OF_TYPE},
        {"last-of-type", SELECTOR_LAST_OF_TYPE}, {"only-of-type", SELECTOR_ONLY_OF_TYPE}, {"scope", SELECTOR_SCOPE},
        {"placeholder-shown", SELECTOR_PLACEHOLDER_SHOWN}, {"required", SELECTOR_REQUIRED}, {"optional", SELECTOR_OPTIONAL},
        {"defined", SELECTOR_ALWAYS},            {"read-only", SELECTOR_NEVER},           {"read-write", SELECTOR_NEVER},
        {"invalid", SELECTOR_NEVER},             {"valid", SELECTOR_ALWAYS},              {"autofill", SELECTOR_NEVER},
        {"-webkit-autofill", SELECTOR_NEVER},    {"fullscreen", SELECTOR_NEVER},          {"modal", SELECTOR_NEVER},
        {"popover-open", SELECTOR_NEVER},        {"user-invalid", SELECTOR_NEVER},        {"focus-visible", SELECTOR_NEVER},
    };
    if (!function && equals_ignoring_case(name, name_length, "host", 4)) {
        SelectorPart *part = new_part(parser, SELECTOR_HOST);
        if (!part)
            return -1;
        part->a = 0;
        part->b = 0;  // no argument list
        part->name_length = 1;  // specificity: one pseudo-class
        return 0;
    }
    if (!function) {
        for (size_t index = 0; index < sizeof simple / sizeof simple[0]; index++) {
            if (equals_ignoring_case(name, name_length, simple[index].name, strlen(simple[index].name)))
                return new_part(parser, simple[index].kind) ? 0 : -1;
        }
        return -1;
    }
    if (equals_ignoring_case(name, name_length, "nth-child", 9) || equals_ignoring_case(name, name_length, "nth-last-child", 14) ||
        equals_ignoring_case(name, name_length, "nth-of-type", 11) || equals_ignoring_case(name, name_length, "nth-last-of-type", 16)) {
        SelectorPartKind kind = name_length == 9 ? SELECTOR_NTH_CHILD : name_length == 14 ? SELECTOR_NTH_LAST_CHILD
                                : name_length == 11 ? SELECTOR_NTH_OF_TYPE : SELECTOR_NTH_LAST_OF_TYPE;
        SelectorPart *part = new_part(parser, kind);
        if (!part)
            return -1;
        return parse_nth(parser, &part->a, &part->b);
    }
    // Selector-list arguments: the text is kept here and parsed after the whole selector
    // (parse_nested), so this compound's parts stay one contiguous run.
    int is_list = equals_ignoring_case(name, name_length, "is", 2) || equals_ignoring_case(name, name_length, "where", 5) ||
                  equals_ignoring_case(name, name_length, "matches", 7) || equals_ignoring_case(name, name_length, "-webkit-any", 11);
    int is_has = equals_ignoring_case(name, name_length, "has", 3);
    int is_not = equals_ignoring_case(name, name_length, "not", 3);
    int is_host = equals_ignoring_case(name, name_length, "host", 4);
    if (is_not && !inside_not) {
        // :not(compound) keeps its inline form (style.c reads it); anything longer becomes a
        // nested list.
        size_t saved_position = parser->position;
        uint32_t saved_parts = parser->list->part_count;
        if (parse_inline_not(parser) == 0)
            return 0;
        parser->position = saved_position;
        parser->list->part_count = saved_parts;
    }
    if (is_list || is_has || is_not || is_host) {
        size_t start = parser->position;
        int depth = 1;
        // Parentheses inside strings and escaped ones do not count; parse_nested decodes both.
        while (parser->position < parser->length && depth > 0) {
            char character = parser->text[parser->position];
            if (character == '"' || character == '\'') {
                parser->position++;
                while (parser->position < parser->length && parser->text[parser->position] != character)
                    parser->position += parser->text[parser->position] == '\\' ? 2 : 1;
            } else if (character == '\\') {
                parser->position++;
            } else if (character == '(') {
                depth++;
            } else if (character == ')') {
                depth--;
            }
            parser->position++;
        }
        if (parser->position > parser->length)
            parser->position = parser->length;
        // An unclosed '(' at the end of input is closed by it (CSS Syntax).
        int closed = depth == 0;
        SelectorPart *part = new_part(parser, is_host ? SELECTOR_HOST : is_has ? SELECTOR_HAS : is_not ? SELECTOR_NOT_LIST : SELECTOR_IS);
        if (!part)
            return -1;
        part->value = parser->text + start;
        part->value_length = (uint32_t)(parser->position - (closed ? 1 : 0) - start);
        part->a = -1;  // not parsed yet
        // :where() adds no specificity; the others count as one class here (CSS takes the
        // most specific argument; one class is the common case).
        part->name_length = equals_ignoring_case(name, name_length, "where", 5) ? 0 : 1;
        return 0;
    }
    int lang = equals_ignoring_case(name, name_length, "lang", 4);
    if (lang || equals_ignoring_case(name, name_length, "dir", 3)) {
        uint32_t start = (uint32_t)parser->position;
        while (parser->position < parser->length && parser->text[parser->position] != ')')
            parser->position++;
        if (parser->position >= parser->length)
            return -1;
        const char *argument = parser->text + start;
        size_t argument_length = parser->position - start;
        parser->position++;
        while (argument_length > 0 && (argument[0] == ' ' || argument[0] == '\t' || argument[0] == '\n')) {
            argument++;
            argument_length--;
        }
        while (argument_length > 0 && (argument[argument_length - 1] == ' ' || argument[argument_length - 1] == '\t' || argument[argument_length - 1] == '\n'))
            argument_length--;
        if (argument_length == 0)
            return -1;
        if (!lang && !equals_ignoring_case(argument, argument_length, "ltr", 3) && !equals_ignoring_case(argument, argument_length, "rtl", 3))
            return -1;
        // :lang() takes identifiers or strings, comma separated: "0" or a bare "*" makes
        // the whole selector invalid (\* and "*" are the wildcard).
        for (size_t position = 0; lang && position < argument_length;) {
            while (position < argument_length && (argument[position] == ' ' || argument[position] == '\t' || argument[position] == '\n'))
                position++;
            char first = position < argument_length ? argument[position] : 0;
            if (first == '"' || first == '\'') {
                size_t close = position + 1;
                while (close < argument_length && argument[close] != first)
                    close++;
                if (close >= argument_length)
                    return -1;
                position = close + 1;
            } else {
                unsigned char start = (unsigned char)first;
                int ident_start = ((start | 0x20) >= 'a' && (start | 0x20) <= 'z') || start == '_' || start == '-' || start == '\\' || start >= 0x80;
                if (!ident_start)
                    return -1;
                while (position < argument_length && argument[position] != ',' && argument[position] != ' ') {
                    unsigned char character = (unsigned char)argument[position];
                    if (character == '\\') {
                        position += 2;
                        continue;
                    }
                    int ident = ((character | 0x20) >= 'a' && (character | 0x20) <= 'z') || (character >= '0' && character <= '9') ||
                                character == '_' || character == '-' || character >= 0x80;
                    if (!ident)
                        return -1;
                    position++;
                }
            }
            while (position < argument_length && (argument[position] == ' ' || argument[position] == '\t' || argument[position] == '\n'))
                position++;
            if (position < argument_length) {
                if (argument[position] != ',')
                    return -1;
                position++;
                if (position >= argument_length)
                    return -1;
            }
        }
        SelectorPart *part = new_part(parser, lang ? SELECTOR_LANG : SELECTOR_DIR);
        if (!part)
            return -1;
        part->value = argument;
        part->value_length = (uint32_t)argument_length;
        part->a = !lang && equals_ignoring_case(argument, argument_length, "rtl", 3);
        part->name_length = 1;  // specificity: one pseudo-class
        return 0;
    }
    if (equals_ignoring_case(name, name_length, "host-context", 12) || equals_ignoring_case(name, name_length, "state", 5)) {
        // Parsed so a rule using them is not dropped whole; they never match here.
        while (parser->position < parser->length && parser->text[parser->position] != ')')
            parser->position++;
        if (parser->position >= parser->length)
            return -1;
        parser->position++;
        return new_part(parser, SELECTOR_NEVER) ? 0 : -1;
    }
    return -1;
}

static int parse_inline_not(Parser *parser)
{
    SelectorPart *part = new_part(parser, SELECTOR_NOT);
    if (!part)
        return -1;
    uint32_t index = (uint32_t)(part - parser->list->parts);
    skip_whitespace(parser);
    int empty = 1;
    uint8_t ignored = 0;
    if (parse_simple_parts(parser, 1, &empty, &ignored) != 0 || empty)
        return -1;
    skip_whitespace(parser);
    if (parser->position >= parser->length || parser->text[parser->position] != ')')
        return -1;
    parser->position++;
    parser->list->parts[index].b = (int32_t)(parser->list->part_count - index - 1);
    return 0;
}

uint32_t selector_name_hash(const char *name, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++)
        hash = (hash ^ (unsigned char)name[index]) * 16777619u;
    return hash ? hash : 1;
}

// Tag/universal then any #id .class [attr] :pseudo parts.
static int parse_simple_parts(Parser *parser, int inside_not, int *empty, uint8_t *pseudo_element)
{
    if (parser->position < parser->length && parser->text[parser->position] == '*') {
        parser->position++;
        *empty = 0;
    } else if (parser->position < parser->length &&
               (is_identifier_byte((unsigned char)parser->text[parser->position]) || starts_escape(parser, parser->position))) {
        SelectorPart *part = new_part(parser, SELECTOR_TAG);
        if (!part || read_identifier(parser, &part->name, &part->name_length) != 0)
            return -1;
        // Known tags compare as TagIds; tag_lookup wants lowercase, selectors are not.
        char lowered[16];
        part->tag = TAG_UNKNOWN;
        if (part->name_length < sizeof lowered) {
            for (uint32_t index = 0; index < part->name_length; index++)
                lowered[index] = lower(part->name[index]);
            part->tag = (uint16_t)tag_lookup(lowered, part->name_length);
        }
        *empty = 0;
    }
    while (parser->position < parser->length) {
        char character = parser->text[parser->position];
        if (*pseudo_element)
            return character == ':' || character == '.' || character == '#' || character == '[' ? -1 : 0;  // nothing after ::before
        if (character == '#' || character == '.') {
            parser->position++;
            SelectorPart *part = new_part(parser, character == '#' ? SELECTOR_ID : SELECTOR_CLASS);
            if (!part || read_identifier(parser, &part->name, &part->name_length) != 0)
                return -1;
            part->hash = selector_name_hash(part->name, part->name_length);
        } else if (character == '[') {
            if (parse_attribute(parser) != 0)
                return -1;
        } else if (character == ':') {
            if (parse_pseudo(parser, inside_not, pseudo_element) != 0)
                return -1;
        } else {
            break;
        }
        *empty = 0;
    }
    return 0;
}

static int parse_compound(Parser *parser, uint8_t combinator, uint8_t *pseudo_element)
{
    SelectorList *list = parser->list;
    if (list->compound_count >= SELECTOR_MAXIMUM_COMPOUNDS)
        return -1;
    SelectorCompound *compound = &list->compounds[list->compound_count];
    list->compound_count++;
    compound->first_part = list->part_count;
    compound->combinator = combinator;
    compound->leading = 0;
    int empty = 1;
    if (parse_simple_parts(parser, 0, &empty, pseudo_element) != 0)
        return -1;
    if (empty && !*pseudo_element)
        return -1;
    compound->part_count = (uint16_t)(list->part_count - compound->first_part);
    return 0;
}

// ids << 20 | classes << 10 | tags, each saturating at 1023.
static uint32_t specificity_of(const SelectorList *list, const SelectorComplex *complex)
{
    uint32_t ids = 0;
    uint32_t classes = 0;
    uint32_t tags = complex->pseudo_element ? 1 : 0;
    for (uint32_t index = 0; index < complex->compound_count; index++) {
        const SelectorCompound *compound = &list->compounds[complex->first_compound + index];
        for (uint32_t part = 0; part < compound->part_count; part++) {
            uint8_t kind = list->parts[compound->first_part + part].kind;
            if (kind == SELECTOR_ID)
                ids++;
            else if (kind == SELECTOR_TAG)
                tags++;
            else if (kind == SELECTOR_IS || kind == SELECTOR_NOT_LIST || kind == SELECTOR_HAS || kind == SELECTOR_HOST)
                classes += list->parts[compound->first_part + part].name_length;  // 0 for :where
            else if (kind != SELECTOR_NOT)  // :not counts as its argument, which is counted itself
                classes++;
        }
    }
    ids = ids > 1023 ? 1023 : ids;
    classes = classes > 1023 ? 1023 : classes;
    tags = tags > 1023 ? 1023 : tags;
    return ids << 20 | classes << 10 | tags;
}

// The selector-list arguments parse_pseudo set aside, each into a run of compounds after
// everything parsed so far (a run's own nested lists are found later in the same loop).
static int parse_nested(SelectorList *list)
{
    for (uint32_t index = 0; index < list->part_count; index++) {
        SelectorPart *part = &list->parts[index];
        if ((part->kind != SELECTOR_IS && part->kind != SELECTOR_NOT_LIST && part->kind != SELECTOR_HAS && part->kind != SELECTOR_HOST) ||
            part->a != -1)
            continue;
        Parser parser = {part->value, part->value_length, 0, list};
        uint32_t first = list->compound_count;
        int relative = part->kind == SELECTOR_HAS;
        for (;;) {
            skip_whitespace(&parser);
            uint8_t leading = COMBINATOR_NONE;
            if (relative) {
                leading = COMBINATOR_DESCENDANT;
                char character = parser.position < parser.length ? parser.text[parser.position] : 0;
                if (character == '>' || character == '+' || character == '~') {
                    leading = character == '>' ? COMBINATOR_CHILD : character == '+' ? COMBINATOR_ADJACENT : COMBINATOR_SIBLING;
                    parser.position++;
                    skip_whitespace(&parser);
                }
            }
            uint32_t complex_first = list->compound_count;
            uint8_t combinator = leading;
            uint8_t pseudo_element = 0;
            for (;;) {
                if (parse_compound(&parser, combinator, &pseudo_element) != 0 || pseudo_element)
                    return -1;
                size_t before_space = parser.position;
                skip_whitespace(&parser);
                if (parser.position >= parser.length || parser.text[parser.position] == ',')
                    break;
                char character = parser.text[parser.position];
                if (character == '>' || character == '+' || character == '~') {
                    parser.position++;
                    skip_whitespace(&parser);
                    combinator = character == '>' ? COMBINATOR_CHILD : character == '+' ? COMBINATOR_ADJACENT : COMBINATOR_SIBLING;
                } else if (parser.position > before_space) {
                    combinator = COMBINATOR_DESCENDANT;
                } else {
                    return -1;
                }
            }
            list->compounds[complex_first].leading = 1;
            if (parser.position >= parser.length)
                break;
            parser.position++;  // ','
        }
        part->a = (int32_t)first;
        part->b = (int32_t)(list->compound_count - first);
    }
    return 0;
}

int selector_parse(const char *text, size_t length, SelectorList *list)
{
    // Counts only: every part, compound and complex is written in full before it is read
    // (new_part zeroes a part; the stylesheet parser calls this once per selector, and
    // clearing the whole 3.5 KB list each time was a measurable share of sheet parsing).
    list->part_count = 0;
    list->compound_count = 0;
    list->complex_count = 0;
    list->unescaped_length = 0;
    Parser parser = {text, length, 0, list};
    for (;;) {
        if (list->complex_count >= SELECTOR_MAXIMUM_COMPLEX)
            return -1;
        SelectorComplex *complex = &list->complexes[list->complex_count];
        list->complex_count++;
        complex->first_compound = list->compound_count;
        skip_whitespace(&parser);
        uint8_t combinator = COMBINATOR_NONE;
        uint8_t pseudo_element = 0;
        for (;;) {
            if (parse_compound(&parser, combinator, &pseudo_element) != 0)
                return -1;
            size_t before_space = parser.position;
            skip_whitespace(&parser);
            if (parser.position >= parser.length || parser.text[parser.position] == ',')
                break;
            if (pseudo_element)
                return -1;  // a pseudo-element ends the selector
            char character = parser.text[parser.position];
            if (character == '>' || character == '+' || character == '~') {
                parser.position++;
                skip_whitespace(&parser);
                combinator = character == '>' ? COMBINATOR_CHILD : character == '+' ? COMBINATOR_ADJACENT : COMBINATOR_SIBLING;
            } else if (parser.position > before_space) {
                combinator = COMBINATOR_DESCENDANT;
            } else {
                return -1;
            }
        }
        complex->compound_count = (uint16_t)(list->compound_count - complex->first_compound);
        complex->pseudo_element = pseudo_element;
        complex->specificity = specificity_of(list, complex);
        if (parser.position >= parser.length)
            break;
        parser.position++;  // ','
    }
    return parse_nested(list);
}

// ---- matching ----------------------------------------------------------------------------

// A whitespace-separated word in list. memmem finds candidates and only those get their
// boundaries checked: tokenizing the whole class attribute per test was a fifth of the
// cascade's time on wikipedia (class lists run 50+ characters there).
static int has_word(const char *list, size_t length, const char *word, size_t word_length)
{
    if (word_length == 0)
        return 0;
    const char *end = list + length;
    const char *at = list;
    while ((size_t)(end - at) >= word_length) {
        const char *found = os_find_bytes(at, (size_t)(end - at), word, word_length);
        if (!found)
            return 0;
        int starts_word = found == list || is_whitespace(found[-1]);
        int ends_word = found + word_length == end || is_whitespace(found[word_length]);
        if (starts_word && ends_word)
            return 1;
        at = found + 1;
    }
    return 0;
}

static const char *attribute_named(const Document *document, uint32_t element, const char *name, size_t name_length,
                                   size_t *value_length)
{
    const Node *node = &document->nodes[element];
    for (uint32_t index = 0; index < node->attribute_count; index++) {
        const Attribute *attribute = &document->attributes[node->first_attribute + index];
        if (equals_ignoring_case(document->strings + attribute->name_offset, attribute->name_length, name, name_length)) {
            *value_length = attribute->value_length;
            return document->strings + attribute->value_offset;
        }
    }
    return NULL;
}

static uint32_t previous_element(const Document *document, uint32_t node)
{
    for (uint32_t sibling = document->nodes[node].previous_sibling; sibling != NODE_NONE; sibling = document->nodes[sibling].previous_sibling) {
        if (document->nodes[sibling].kind == NODE_ELEMENT)
            return sibling;
    }
    return NODE_NONE;
}

static uint32_t next_element(const Document *document, uint32_t node)
{
    for (uint32_t sibling = document->nodes[node].next_sibling; sibling != NODE_NONE; sibling = document->nodes[sibling].next_sibling) {
        if (document->nodes[sibling].kind == NODE_ELEMENT)
            return sibling;
    }
    return NODE_NONE;
}

// 1-based position among element siblings, from the start or the end.
static int32_t element_position(const Document *document, uint32_t element, int from_end)
{
    int32_t position = 1;
    for (uint32_t sibling = from_end ? next_element(document, element) : previous_element(document, element); sibling != NODE_NONE;
         sibling = from_end ? next_element(document, sibling) : previous_element(document, sibling))
        position++;
    return position;
}

static int nth_matches(int32_t a, int32_t b, int32_t position)
{
    if (a == 0)
        return position == b;
    int32_t difference = position - b;
    return difference % a == 0 && difference / a >= 0;
}

// What a match needs besides the element: the arrays the selector lives in (nested runs
// index the whole compounds array) and the :scope element.
typedef struct MatchContext {
    const Document *document;
    const SelectorPart *parts;
    const SelectorCompound *compounds;  // the whole array, not a complex's slice
    uint32_t scope;                     // NODE_NONE: :scope is :root
    uint32_t shadow_host;               // host of the shadow tree the rule is from, or NODE_NONE
} MatchContext;

// An element's parent as a selector sees it: the parent node, except that the top of the
// rule's own shadow tree leads to its host (so `:host .item` can match).
static uint32_t match_parent(const MatchContext *context, uint32_t node)
{
    const Document *document = context->document;
    uint32_t parent = document->nodes[node].parent;
    if (parent != NODE_NONE && context->shadow_host != NODE_NONE && (document->nodes[parent].flags & NODE_FLAG_SHADOW_ROOT) &&
        document->nodes[parent].data_offset == context->shadow_host)
        return context->shadow_host;
    return parent;
}

static int match_from(const MatchContext *context, const SelectorCompound *compounds, uint32_t index, uint32_t element, uint32_t anchor);

// Elements of the same tag before (or after) element among its siblings, + 1.
static int32_t type_position(const Document *document, uint32_t element, int from_end)
{
    int32_t position = 1;
    size_t length;
    const char *name = document_element_name(document, element, &length);
    for (uint32_t sibling = from_end ? next_element(document, element) : previous_element(document, element); sibling != NODE_NONE;
         sibling = from_end ? next_element(document, sibling) : previous_element(document, sibling)) {
        size_t other_length;
        const char *other = document_element_name(document, sibling, &other_length);
        if (document->nodes[sibling].tag == document->nodes[element].tag && equals_ignoring_case(name, length, other, other_length))
            position++;
    }
    return position;
}

// A nested run (a, b of an :is/:not/:has part): does any of its complexes match element? For
// :has the element is the anchor, and a complex matches when some element related to the
// anchor by the run's leading combinator chain matches it.
static int run_matches(const MatchContext *context, const SelectorPart *part, uint32_t element)
{
    const Document *document = context->document;
    uint32_t first = (uint32_t)part->a;
    uint32_t end = first + (uint32_t)part->b;
    uint32_t start = first;
    while (start < end) {
        uint32_t stop = start + 1;
        while (stop < end && !context->compounds[stop].leading)
            stop++;
        const SelectorCompound *complex = context->compounds + start;
        uint32_t last = stop - start - 1;
        if (part->kind != SELECTOR_HAS) {
            if (match_from(context, complex, last, element, NODE_NONE) == 0)
                return 1;
        } else {
            // Candidates: descendants for a descendant/child relation, later siblings (and
            // their descendants, for longer chains) for + and ~.
            uint8_t relation = complex[0].combinator;
            if (relation == COMBINATOR_DESCENDANT || relation == COMBINATOR_CHILD) {
                for (uint32_t node = document->nodes[element].first_child; node != NODE_NONE; node = document_next_in_subtree(document, element, node)) {
                    if (document->nodes[node].kind == NODE_ELEMENT && match_from(context, complex, last, node, element) == 0)
                        return 1;
                }
            } else {
                for (uint32_t sibling = next_element(document, element); sibling != NODE_NONE; sibling = next_element(document, sibling)) {
                    if (match_from(context, complex, last, sibling, element) == 0)
                        return 1;
                    for (uint32_t node = document->nodes[sibling].first_child; node != NODE_NONE && last > 0;
                         node = document_next_in_subtree(document, sibling, node)) {
                        if (document->nodes[node].kind == NODE_ELEMENT && match_from(context, complex, last, node, element) == 0)
                            return 1;
                    }
                    if (relation == COMBINATOR_ADJACENT)
                        break;
                }
            }
        }
        start = stop;
    }
    return 0;
}

// The language an element is in: its own or its nearest ancestor's lang (xml:lang too).
// NULL when none says (no Content-Language fallback here).
// The cascade asks once per :lang() rule for the same element (wikipedia: 34 rules, 2294
// elements; walking to the root each time cost ~0.5 ms of 10.4, measured): which node
// answered is kept for the last element while the document is unchanged (layout_generation
// moves on every attribute or tree change). Only a node index is kept, never a pointer,
// so a stale entry can give a wrong answer at worst, not a dangling read.
static const char *element_language(const Document *document, uint32_t element, size_t *length)
{
    static _Thread_local const Document *cached_document;
    static _Thread_local const char *cached_strings;
    static _Thread_local uint32_t cached_element = NODE_NONE;
    static _Thread_local uint32_t cached_generation;
    static _Thread_local uint32_t cached_answer = NODE_NONE;
    *length = 0;
    uint32_t answer = NODE_NONE;
    if (cached_document == document && cached_strings == document->strings && cached_element == element &&
        cached_generation == document->layout_generation) {
        answer = cached_answer;
    } else {
        for (uint32_t node = element; node != NODE_NONE && node < document->node_count; node = document->nodes[node].parent) {
            if (document->nodes[node].kind == NODE_ELEMENT &&
                (document_has_attribute(document, node, "xml:lang") || document_has_attribute(document, node, "lang"))) {
                answer = node;
                break;
            }
        }
        cached_document = document;
        cached_strings = document->strings;
        cached_element = element;
        cached_generation = document->layout_generation;
        cached_answer = answer;
    }
    if (answer == NODE_NONE || answer >= document->node_count)
        return NULL;
    const char *value = document_attribute(document, answer, "xml:lang", length);
    return value ? value : document_attribute(document, answer, "lang", length);
}

// :lang(ranges): any comma-separated range (quoted or not) that the language matches
// (equal, or a prefix followed by '-', ASCII case-insensitive; "*" matches any language).
static int lang_matches(const Document *document, uint32_t element, const char *ranges, size_t ranges_length)
{
    size_t language_length;
    const char *language = element_language(document, element, &language_length);
    if (!language)
        return 0;
    size_t position = 0;
    while (position < ranges_length) {
        while (position < ranges_length && (ranges[position] == ' ' || ranges[position] == ',' || ranges[position] == '"' || ranges[position] == '\''))
            position++;
        size_t start = position;
        while (position < ranges_length && ranges[position] != ',' && ranges[position] != ' ' && ranges[position] != '"' && ranges[position] != '\'')
            position++;
        size_t range_length = position - start;
        if (range_length == 0)
            continue;
        const char *range = ranges + start;
        if (range_length == 2 && range[0] == '\\') {  // an escaped character: \* is the wildcard
            range++;
            range_length = 1;
        }
        if (range_length == 1 && range[0] == '*') {
            if (language_length > 0)
                return 1;
            continue;
        }
        if (language_length >= range_length && equals_ignoring_case(language, range_length, range, range_length) &&
            (language_length == range_length || language[range_length] == '-'))
            return 1;
    }
    return 0;
}

// Directionality for :dir(): the nearest dir="ltr"/"rtl" on the element or above;
// dir="auto" and no dir at all are taken as ltr (text direction is not measured).
static int element_is_rtl(const Document *document, uint32_t element)
{
    for (uint32_t node = element; node != NODE_NONE && node < document->node_count; node = document->nodes[node].parent) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t length;
        const char *value = document_attribute(document, node, "dir", &length);
        if (value && equals_ignoring_case(value, length, "rtl", 3))
            return 1;
        if (value && (equals_ignoring_case(value, length, "ltr", 3) || equals_ignoring_case(value, length, "auto", 4)))
            return 0;
    }
    return 0;
}

static int part_matches(const MatchContext *context, const SelectorPart *part, uint32_t element)
{
    const Document *document = context->document;
    size_t length;
    const char *value;
    switch (part->kind) {
    case SELECTOR_TAG:
        if (part->tag != TAG_UNKNOWN)
            return document->nodes[element].tag == part->tag;
        value = document_element_name(document, element, &length);
        return equals_ignoring_case(value, length, part->name, part->name_length);
    case SELECTOR_ID:
        if (document->selector_cache) {
            value = document->selector_cache->id_value[element];
            length = document->selector_cache->id_length[element];
        } else {
            value = document_attribute(document, element, "id", &length);
        }
        return value && length == part->name_length && memcmp(value, part->name, length) == 0;
    case SELECTOR_CLASS: {
        const SelectorCache *cache = document->selector_cache;
        if (!cache) {
            value = document_attribute(document, element, "class", &length);
            return value && has_word(value, length, part->name, part->name_length);
        }
        // Hash hit, then the real word test: a colliding name must not match.
        const uint32_t *hashes = cache->class_hashes + cache->class_first[element];
        uint32_t count = cache->class_count[element];
        for (uint32_t index = 0; index < count; index++) {
            if (hashes[index] == part->hash)
                return has_word(cache->class_value[element], cache->class_length[element], part->name, part->name_length);
        }
        return 0;
    }
    case SELECTOR_ATTRIBUTE_EXISTS:
        return attribute_named(document, element, part->name, part->name_length, &length) != NULL;
    case SELECTOR_ATTRIBUTE_EQUALS:
    case SELECTOR_ATTRIBUTE_PREFIX:
    case SELECTOR_ATTRIBUTE_SUFFIX:
    case SELECTOR_ATTRIBUTE_SUBSTRING:
    case SELECTOR_ATTRIBUTE_WORD:
    case SELECTOR_ATTRIBUTE_DASH: {
        value = attribute_named(document, element, part->name, part->name_length, &length);
        if (!value)
            return 0;
        size_t wanted = part->value_length;
        if (part->a) {
            // [a op v i]: ASCII case folded. Plain loops: the flag is rare, so none of the fast
            // paths below are worth repeating for it.
            if (part->kind == SELECTOR_ATTRIBUTE_EQUALS)
                return equals_ignoring_case(value, length, part->value, wanted);
            if (wanted == 0 || length < wanted)
                return 0;
            if (part->kind == SELECTOR_ATTRIBUTE_PREFIX)
                return equals_ignoring_case(value, wanted, part->value, wanted);
            if (part->kind == SELECTOR_ATTRIBUTE_SUFFIX)
                return equals_ignoring_case(value + length - wanted, wanted, part->value, wanted);
            if (part->kind == SELECTOR_ATTRIBUTE_DASH)
                return equals_ignoring_case(value, wanted, part->value, wanted) && (length == wanted || value[wanted] == '-');
            for (size_t at = 0; at + wanted <= length; at++) {
                if (!equals_ignoring_case(value + at, wanted, part->value, wanted))
                    continue;
                if (part->kind == SELECTOR_ATTRIBUTE_SUBSTRING)
                    return 1;
                int starts_word = at == 0 || is_whitespace(value[at - 1]);
                int ends_word = at + wanted == length || is_whitespace(value[at + wanted]);
                if (starts_word && ends_word)
                    return 1;
            }
            return 0;
        }
        if (part->kind == SELECTOR_ATTRIBUTE_EQUALS)
            return length == wanted && memcmp(value, part->value, wanted) == 0;
        if (wanted == 0)
            return 0;  // [a^=""] and friends match nothing
        if (part->kind == SELECTOR_ATTRIBUTE_PREFIX)
            return length >= wanted && memcmp(value, part->value, wanted) == 0;
        if (part->kind == SELECTOR_ATTRIBUTE_SUFFIX)
            return length >= wanted && memcmp(value + length - wanted, part->value, wanted) == 0;
        if (part->kind == SELECTOR_ATTRIBUTE_SUBSTRING)
            return length >= wanted && os_find_bytes(value, length, part->value, wanted) != NULL;
        if (part->kind == SELECTOR_ATTRIBUTE_WORD)
            return has_word(value, length, part->value, wanted);
        return (length == wanted && memcmp(value, part->value, wanted) == 0) ||
               (length > wanted && memcmp(value, part->value, wanted) == 0 && value[wanted] == '-');
    }
    case SELECTOR_FIRST_CHILD:
        return previous_element(document, element) == NODE_NONE && document->nodes[element].parent != NODE_NONE;
    case SELECTOR_LAST_CHILD:
        return next_element(document, element) == NODE_NONE && document->nodes[element].parent != NODE_NONE;
    case SELECTOR_ONLY_CHILD:
        return previous_element(document, element) == NODE_NONE && next_element(document, element) == NODE_NONE &&
               document->nodes[element].parent != NODE_NONE;
    case SELECTOR_NTH_CHILD:
        return nth_matches(part->a, part->b, element_position(document, element, 0));
    case SELECTOR_NTH_LAST_CHILD:
        return nth_matches(part->a, part->b, element_position(document, element, 1));
    case SELECTOR_FIRST_OF_TYPE:
        return type_position(document, element, 0) == 1;
    case SELECTOR_LAST_OF_TYPE:
        return type_position(document, element, 1) == 1;
    case SELECTOR_ONLY_OF_TYPE:
        return type_position(document, element, 0) == 1 && type_position(document, element, 1) == 1;
    case SELECTOR_NTH_OF_TYPE:
        return nth_matches(part->a, part->b, type_position(document, element, 0));
    case SELECTOR_NTH_LAST_OF_TYPE:
        return nth_matches(part->a, part->b, type_position(document, element, 1));
    case SELECTOR_ROOT:
        return document->nodes[element].parent == DOCUMENT_NODE_INDEX;
    case SELECTOR_LANG:
        return lang_matches(document, element, part->value, part->value_length);
    case SELECTOR_DIR:
        return element_is_rtl(document, element) == part->a;
    case SELECTOR_SCOPE:
        return context->scope != NODE_NONE ? element == context->scope : document->nodes[element].parent == DOCUMENT_NODE_INDEX;
    case SELECTOR_EMPTY:
        for (uint32_t child = document->nodes[element].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (document->nodes[child].kind == NODE_ELEMENT || (document->nodes[child].kind == NODE_TEXT && document->nodes[child].data_length))
                return 0;
        }
        return 1;
    case SELECTOR_LINK:
        return document->nodes[element].tag == TAG_A && document_has_attribute(document, element, "href");
    case SELECTOR_CHECKED: {
        // form_checked only reads (it never makes a control): the cast is safe.
        FormKind kind = form_kind(document, element);
        if (kind == FORM_KIND_CHECKBOX || kind == FORM_KIND_RADIO)
            return form_checked((Document *)document, element);
        if (kind == FORM_KIND_OPTION)
            return form_option_selected((Document *)document, element);
        return 0;
    }
    case SELECTOR_DISABLED:
    case SELECTOR_ENABLED: {
        FormKind kind = form_kind(document, element);
        if (kind == FORM_KIND_NONE)
            return 0;
        int disabled = form_disabled(document, element);
        return part->kind == SELECTOR_DISABLED ? disabled : !disabled;
    }
    case SELECTOR_REQUIRED:
    case SELECTOR_OPTIONAL: {
        FormKind kind = form_kind(document, element);
        if (kind == FORM_KIND_NONE || kind == FORM_KIND_OPTION)
            return 0;
        int required = document_has_attribute(document, element, "required");
        return part->kind == SELECTOR_REQUIRED ? required : !required;
    }
    case SELECTOR_PLACEHOLDER_SHOWN: {
        TagId tag = (TagId)document->nodes[element].tag;
        if ((tag != TAG_INPUT && tag != TAG_TEXTAREA) || !document_has_attribute(document, element, "placeholder"))
            return 0;
        size_t value_length = 0;
        form_value((Document *)document, element, &value_length);
        return value_length == 0;
    }
    case SELECTOR_ALWAYS:
        return 1;
    case SELECTOR_IS:
    case SELECTOR_HAS:
        return part->a >= 0 && run_matches(context, part, element);
    case SELECTOR_NOT_LIST:
        return part->a >= 0 && !run_matches(context, part, element);
    case SELECTOR_HOST:
        return context->shadow_host != NODE_NONE && element == context->shadow_host && (part->b == 0 || run_matches(context, part, element));
    default:
        return 0;  // NEVER and anything unknown
    }
}

static int compound_matches(const MatchContext *context, const SelectorCompound *compound, uint32_t element)
{
    const Document *document = context->document;
    if (element >= document->node_count || document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    const SelectorPart *parts = context->parts;
    uint32_t end = compound->first_part + compound->part_count;
    for (uint32_t index = compound->first_part; index < end; index++) {
        const SelectorPart *part = &parts[index];
        if (part->kind == SELECTOR_NOT) {
            uint32_t inner_end = index + 1 + (uint32_t)part->b;
            int all = 1;
            for (uint32_t inner = index + 1; inner < inner_end && all; inner++)
                all = part_matches(context, &parts[inner], element);
            if (all)
                return 0;
            index = inner_end - 1;
            continue;
        }
        if (!part_matches(context, part, element))
            return 0;
    }
    return 1;
}

enum {
    MATCH = 0,
    FAILS_LOCALLY,
    FAILS_ALL_SIBLINGS,
    FAILS_COMPLETELY,
};

// Compound `index` of compounds (and everything left of it) against element. anchor is
// NODE_NONE, or for a :has() argument the element the leftmost compound must relate to by
// its combinator (a failed relation fails only locally: another candidate may relate).
static int match_from(const MatchContext *context, const SelectorCompound *compounds, uint32_t index, uint32_t element, uint32_t anchor)
{
    const Document *document = context->document;
    if (!compound_matches(context, &compounds[index], element))
        return FAILS_LOCALLY;
    if (index == 0) {
        if (anchor == NODE_NONE)
            return MATCH;
        switch (compounds[0].combinator) {
        case COMBINATOR_CHILD:
            return document->nodes[element].parent == anchor ? MATCH : FAILS_LOCALLY;
        case COMBINATOR_ADJACENT:
            return previous_element(document, element) == anchor ? MATCH : FAILS_LOCALLY;
        case COMBINATOR_SIBLING:
            for (uint32_t sibling = previous_element(document, element); sibling != NODE_NONE; sibling = previous_element(document, sibling)) {
                if (sibling == anchor)
                    return MATCH;
            }
            return FAILS_LOCALLY;
        default:
            return element != anchor && document_is_inclusive_ancestor(document, anchor, element) ? MATCH : FAILS_LOCALLY;
        }
    }
    // With an anchor, the early outs below are not sound (a failure here may be the
    // relation, not the selector): such matches report FAILS_LOCALLY and keep searching.
    int relative = anchor != NODE_NONE;
    switch (compounds[index].combinator) {
    case COMBINATOR_DESCENDANT:
        for (uint32_t ancestor = match_parent(context, element); ancestor != NODE_NONE; ancestor = match_parent(context, ancestor)) {
            if (document->nodes[ancestor].kind != NODE_ELEMENT)
                break;
            int result = match_from(context, compounds, index - 1, ancestor, anchor);
            if (result == MATCH || (result == FAILS_COMPLETELY && !relative))
                return result;
        }
        return relative ? FAILS_LOCALLY : FAILS_COMPLETELY;
    case COMBINATOR_CHILD: {
        uint32_t parent = match_parent(context, element);
        if (parent == NODE_NONE || document->nodes[parent].kind != NODE_ELEMENT)
            return relative ? FAILS_LOCALLY : FAILS_COMPLETELY;
        int result = match_from(context, compounds, index - 1, parent, anchor);
        if (relative)
            return result == MATCH ? MATCH : FAILS_LOCALLY;
        return result == MATCH || result == FAILS_COMPLETELY ? result : FAILS_ALL_SIBLINGS;
    }
    case COMBINATOR_ADJACENT: {
        uint32_t sibling = previous_element(document, element);
        if (sibling == NODE_NONE)
            return relative ? FAILS_LOCALLY : FAILS_ALL_SIBLINGS;
        int result = match_from(context, compounds, index - 1, sibling, anchor);
        return relative && result != MATCH ? FAILS_LOCALLY : result;
    }
    case COMBINATOR_SIBLING:
        for (uint32_t sibling = previous_element(document, element); sibling != NODE_NONE; sibling = previous_element(document, sibling)) {
            int result = match_from(context, compounds, index - 1, sibling, anchor);
            if (result == MATCH || (!relative && (result == FAILS_ALL_SIBLINGS || result == FAILS_COMPLETELY)))
                return result;
        }
        return relative ? FAILS_LOCALLY : FAILS_ALL_SIBLINGS;
    default:
        return FAILS_COMPLETELY;
    }
}

int selector_complex_matches(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                             const SelectorComplex *complex, uint32_t element)
{
    return selector_complex_matches_in(document, parts, compounds, complex, element, NODE_NONE);
}

int selector_complex_matches_in(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                                const SelectorComplex *complex, uint32_t element, uint32_t shadow_host)
{
    if (complex->compound_count == 0)
        return 0;
    MatchContext context = {document, parts, compounds, NODE_NONE, shadow_host};
    return match_from(&context, compounds + complex->first_compound, complex->compound_count - 1u, element, NODE_NONE) == MATCH;
}

int selector_matches_scoped(const Document *document, const SelectorList *list, uint32_t element, uint32_t scope)
{
    if (element >= document->node_count || document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    MatchContext context = {document, list->parts, list->compounds, scope, NODE_NONE};
    for (uint32_t index = 0; index < list->complex_count; index++) {
        const SelectorComplex *complex = &list->complexes[index];
        if (complex->pseudo_element || complex->compound_count == 0)
            continue;
        if (match_from(&context, list->compounds + complex->first_compound, complex->compound_count - 1u, element, NODE_NONE) == MATCH)
            return 1;
    }
    return 0;
}

int selector_matches(const Document *document, const SelectorList *list, uint32_t element)
{
    return selector_matches_scoped(document, list, element, NODE_NONE);
}

uint32_t selector_query_first(const Document *document, const SelectorList *list, uint32_t root)
{
    for (uint32_t node = document->nodes[root].first_child; node != NODE_NONE; node = document_next_queryable(document, root, node)) {
        if (selector_matches_scoped(document, list, node, root == DOCUMENT_NODE_INDEX ? NODE_NONE : root))
            return node;
    }
    return NODE_NONE;
}
