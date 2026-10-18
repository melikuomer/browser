// See selector.h for what is supported. Matching runs right to left with four outcomes,
// so descendant and sibling combinators never go exponential: a failed ancestor search
// fails the whole selector (no other ancestor can do better), a failed sibling search
// fails every sibling arrangement. Cost is compounds x (depth + siblings) at worst.
#include "selector.h"

#include <stdlib.h>
#include <string.h>

#include "form.h"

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

static int read_identifier(Parser *parser, const char **start, uint32_t *length)
{
    size_t begin = parser->position;
    while (parser->position < parser->length && is_identifier_byte((unsigned char)parser->text[parser->position]))
        parser->position++;
    if (parser->position == begin)
        return -1;
    *start = parser->text + begin;
    *length = (uint32_t)(parser->position - begin);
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
        while (parser->position < parser->length && parser->text[parser->position] != quote) {
            if (parser->text[parser->position] == '\\')
                return -1;  // escapes are not supported
            parser->position++;
        }
        if (parser->position >= parser->length)
            return -1;
        part->value = parser->text + begin;
        part->value_length = (uint32_t)(parser->position - begin);
        parser->position++;
    } else if (read_identifier(parser, &part->value, &part->value_length) != 0) {
        return -1;
    }
    skip_whitespace(parser);
    // The case-insensitivity flag ([a=b i]) is accepted and honoured for =.
    if (parser->position < parser->length && (parser->text[parser->position] == 'i' || parser->text[parser->position] == 'I')) {
        part->a = 1;
        parser->position++;
        skip_whitespace(parser);
    }
    if (parser->position >= parser->length || parser->text[parser->position] != ']')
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
    if (element)
        return -1;  // other pseudo-elements (::marker, ::placeholder, ...) are not supported
    static const struct {
        const char *name;
        SelectorPartKind kind;
    } simple[] = {
        {"first-child", SELECTOR_FIRST_CHILD}, {"last-child", SELECTOR_LAST_CHILD}, {"only-child", SELECTOR_ONLY_CHILD},
        {"root", SELECTOR_ROOT},               {"empty", SELECTOR_EMPTY},           {"link", SELECTOR_LINK},
        {"visited", SELECTOR_NEVER},           {"any-link", SELECTOR_LINK},         {"checked", SELECTOR_CHECKED},
        {"disabled", SELECTOR_DISABLED},       {"enabled", SELECTOR_ENABLED},       {"hover", SELECTOR_NEVER},
        {"focus", SELECTOR_NEVER},             {"active", SELECTOR_NEVER},          {"focus-within", SELECTOR_NEVER},
        {"focus-visible", SELECTOR_NEVER},     {"target", SELECTOR_NEVER},
    };
    if (!function) {
        for (size_t index = 0; index < sizeof simple / sizeof simple[0]; index++) {
            if (equals_ignoring_case(name, name_length, simple[index].name, strlen(simple[index].name)))
                return new_part(parser, simple[index].kind) ? 0 : -1;
        }
        return -1;
    }
    if (equals_ignoring_case(name, name_length, "nth-child", 9) || equals_ignoring_case(name, name_length, "nth-last-child", 14)) {
        SelectorPart *part = new_part(parser, name_length == 9 ? SELECTOR_NTH_CHILD : SELECTOR_NTH_LAST_CHILD);
        if (!part)
            return -1;
        return parse_nth(parser, &part->a, &part->b);
    }
    if (equals_ignoring_case(name, name_length, "not", 3) && !inside_not) {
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
    return -1;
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
    } else if (parser->position < parser->length && is_identifier_byte((unsigned char)parser->text[parser->position])) {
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
            else if (kind != SELECTOR_NOT)  // :not counts as its argument, which is counted itself
                classes++;
        }
    }
    ids = ids > 1023 ? 1023 : ids;
    classes = classes > 1023 ? 1023 : classes;
    tags = tags > 1023 ? 1023 : tags;
    return ids << 20 | classes << 10 | tags;
}

int selector_parse(const char *text, size_t length, SelectorList *list)
{
    // Counts only: every part, compound and complex is written in full before it is read
    // (new_part zeroes a part; the stylesheet parser calls this once per selector, and
    // clearing the whole 3.5 KB list each time was a measurable share of sheet parsing).
    list->part_count = 0;
    list->compound_count = 0;
    list->complex_count = 0;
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
            return 0;
        parser.position++;  // ','
    }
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
        const char *found = memmem(at, (size_t)(end - at), word, word_length);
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

static int part_matches(const Document *document, const SelectorPart *part, uint32_t element)
{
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
        if (part->kind == SELECTOR_ATTRIBUTE_EQUALS)
            return part->a ? equals_ignoring_case(value, length, part->value, wanted) : length == wanted && memcmp(value, part->value, wanted) == 0;
        if (wanted == 0)
            return 0;  // [a^=""] and friends match nothing
        if (part->kind == SELECTOR_ATTRIBUTE_PREFIX)
            return length >= wanted && memcmp(value, part->value, wanted) == 0;
        if (part->kind == SELECTOR_ATTRIBUTE_SUFFIX)
            return length >= wanted && memcmp(value + length - wanted, part->value, wanted) == 0;
        if (part->kind == SELECTOR_ATTRIBUTE_SUBSTRING)
            return length >= wanted && memmem(value, length, part->value, wanted) != NULL;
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
    case SELECTOR_ROOT:
        return document->nodes[element].parent == DOCUMENT_NODE_INDEX;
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
    default:
        return 0;  // NEVER and anything unknown
    }
}

static int compound_matches(const Document *document, const SelectorPart *parts, const SelectorCompound *compound, uint32_t element)
{
    if (element >= document->node_count || document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    uint32_t end = compound->first_part + compound->part_count;
    for (uint32_t index = compound->first_part; index < end; index++) {
        const SelectorPart *part = &parts[index];
        if (part->kind == SELECTOR_NOT) {
            uint32_t inner_end = index + 1 + (uint32_t)part->b;
            int all = 1;
            for (uint32_t inner = index + 1; inner < inner_end && all; inner++)
                all = part_matches(document, &parts[inner], element);
            if (all)
                return 0;
            index = inner_end - 1;
            continue;
        }
        if (!part_matches(document, part, element))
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

// Compound `index` (and everything left of it) against element.
static int match_from(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds, uint32_t index,
                      uint32_t element)
{
    if (!compound_matches(document, parts, &compounds[index], element))
        return FAILS_LOCALLY;
    if (index == 0)
        return MATCH;
    switch (compounds[index].combinator) {
    case COMBINATOR_DESCENDANT:
        for (uint32_t ancestor = document->nodes[element].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
            if (document->nodes[ancestor].kind != NODE_ELEMENT)
                break;
            int result = match_from(document, parts, compounds, index - 1, ancestor);
            if (result == MATCH || result == FAILS_COMPLETELY)
                return result;
        }
        return FAILS_COMPLETELY;
    case COMBINATOR_CHILD: {
        uint32_t parent = document->nodes[element].parent;
        if (parent == NODE_NONE || document->nodes[parent].kind != NODE_ELEMENT)
            return FAILS_COMPLETELY;
        int result = match_from(document, parts, compounds, index - 1, parent);
        return result == MATCH || result == FAILS_COMPLETELY ? result : FAILS_ALL_SIBLINGS;
    }
    case COMBINATOR_ADJACENT: {
        uint32_t sibling = previous_element(document, element);
        if (sibling == NODE_NONE)
            return FAILS_ALL_SIBLINGS;
        return match_from(document, parts, compounds, index - 1, sibling);
    }
    case COMBINATOR_SIBLING:
        for (uint32_t sibling = previous_element(document, element); sibling != NODE_NONE; sibling = previous_element(document, sibling)) {
            int result = match_from(document, parts, compounds, index - 1, sibling);
            if (result == MATCH || result == FAILS_ALL_SIBLINGS || result == FAILS_COMPLETELY)
                return result;
        }
        return FAILS_ALL_SIBLINGS;
    default:
        return FAILS_COMPLETELY;
    }
}

int selector_complex_matches(const Document *document, const SelectorPart *parts, const SelectorCompound *compounds,
                             const SelectorComplex *complex, uint32_t element)
{
    if (complex->compound_count == 0)
        return 0;
    return match_from(document, parts, compounds + complex->first_compound, complex->compound_count - 1u, element) == MATCH;
}

int selector_matches(const Document *document, const SelectorList *list, uint32_t element)
{
    if (element >= document->node_count || document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    for (uint32_t index = 0; index < list->complex_count; index++) {
        const SelectorComplex *complex = &list->complexes[index];
        if (!complex->pseudo_element && selector_complex_matches(document, list->parts, list->compounds, complex, element))
            return 1;
    }
    return 0;
}

uint32_t selector_query_first(const Document *document, const SelectorList *list, uint32_t root)
{
    for (uint32_t node = document->nodes[root].first_child; node != NODE_NONE; node = document_next_in_subtree(document, root, node)) {
        if (selector_matches(document, list, node))
            return node;
    }
    return NODE_NONE;
}
