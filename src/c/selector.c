// See selector.h for the subset. Matching is right to left over the element's ancestor
// chain, as a table instead of backtracking: "a b > c d" against a 500-deep tree costs
// compounds x depth, where naive recursion on descendant combinators can go exponential.
#include "selector.h"

#include <string.h>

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
    if (parser->text[parser->position] == ']') {
        parser->position++;
        return 0;
    }
    if (parser->text[parser->position] != '=')
        return -1;  // ~= |= ^= $= *= are outside the subset
    parser->position++;
    skip_whitespace(parser);
    if (parser->position >= parser->length)
        return -1;
    part->kind = SELECTOR_ATTRIBUTE_EQUALS;
    char quote = parser->text[parser->position];
    if (quote == '"' || quote == '\'') {
        parser->position++;
        size_t begin = parser->position;
        while (parser->position < parser->length && parser->text[parser->position] != quote) {
            if (parser->text[parser->position] == '\\')
                return -1;  // escapes are outside the subset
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
    if (parser->position >= parser->length || parser->text[parser->position] != ']')
        return -1;
    parser->position++;
    return 0;
}

static int parse_compound(Parser *parser, uint8_t combinator)
{
    SelectorList *list = parser->list;
    if (list->compound_count >= SELECTOR_MAXIMUM_COMPOUNDS)
        return -1;
    SelectorCompound *compound = &list->compounds[list->compound_count];
    list->compound_count++;
    compound->first_part = (uint8_t)list->part_count;
    compound->combinator = combinator;
    int empty = 1;
    if (parser->position < parser->length && parser->text[parser->position] == '*') {
        parser->position++;
        empty = 0;
    } else if (parser->position < parser->length && is_identifier_byte((unsigned char)parser->text[parser->position])) {
        SelectorPart *part = new_part(parser, SELECTOR_TAG);
        if (!part || read_identifier(parser, &part->name, &part->name_length) != 0)
            return -1;
        empty = 0;
    }
    while (parser->position < parser->length) {
        char character = parser->text[parser->position];
        if (character == '#' || character == '.') {
            parser->position++;
            SelectorPart *part = new_part(parser, character == '#' ? SELECTOR_ID : SELECTOR_CLASS);
            if (!part || read_identifier(parser, &part->name, &part->name_length) != 0)
                return -1;
        } else if (character == '[') {
            if (parse_attribute(parser) != 0)
                return -1;
        } else {
            break;
        }
        empty = 0;
    }
    if (empty)
        return -1;
    compound->part_count = (uint8_t)(list->part_count - compound->first_part);
    return 0;
}

int selector_parse(const char *text, size_t length, SelectorList *list)
{
    memset(list, 0, sizeof *list);
    Parser parser = { text, length, 0, list };
    for (;;) {
        if (list->complex_count >= SELECTOR_MAXIMUM_COMPLEX)
            return -1;
        SelectorComplex *complex = &list->complexes[list->complex_count];
        list->complex_count++;
        complex->first_compound = (uint8_t)list->compound_count;
        skip_whitespace(&parser);
        uint8_t combinator = COMBINATOR_NONE;
        for (;;) {
            if (parse_compound(&parser, combinator) != 0)
                return -1;
            size_t before_space = parser.position;
            skip_whitespace(&parser);
            if (parser.position >= parser.length || parser.text[parser.position] == ',')
                break;
            if (parser.text[parser.position] == '>') {
                parser.position++;
                skip_whitespace(&parser);
                combinator = COMBINATOR_CHILD;
            } else if (parser.position > before_space) {
                combinator = COMBINATOR_DESCENDANT;
            } else {
                return -1;  // ':' '+' '~' and anything else outside the subset
            }
        }
        complex->compound_count = (uint8_t)(list->compound_count - complex->first_compound);
        if (parser.position >= parser.length)
            return 0;
        parser.position++;  // ','
    }
}

static int has_class(const Document *document, uint32_t element, const char *name, size_t name_length)
{
    size_t length;
    const char *classes = document_attribute(document, element, "class", &length);
    if (!classes)
        return 0;
    size_t position = 0;
    while (position < length) {
        while (position < length && is_whitespace(classes[position]))
            position++;
        size_t start = position;
        while (position < length && !is_whitespace(classes[position]))
            position++;
        if (position - start == name_length && memcmp(classes + start, name, name_length) == 0)
            return 1;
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

static int compound_matches(const Document *document, const SelectorList *list, const SelectorCompound *compound, uint32_t element)
{
    if (document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    for (uint32_t index = 0; index < compound->part_count; index++) {
        const SelectorPart *part = &list->parts[compound->first_part + index];
        size_t length;
        const char *value;
        switch (part->kind) {
        case SELECTOR_TAG:
            value = document_element_name(document, element, &length);
            if (!equals_ignoring_case(value, length, part->name, part->name_length))
                return 0;
            break;
        case SELECTOR_ID:
            value = document_attribute(document, element, "id", &length);
            if (!value || length != part->name_length || memcmp(value, part->name, length) != 0)
                return 0;
            break;
        case SELECTOR_CLASS:
            if (!has_class(document, element, part->name, part->name_length))
                return 0;
            break;
        case SELECTOR_ATTRIBUTE_EXISTS:
            if (!attribute_named(document, element, part->name, part->name_length, &length))
                return 0;
            break;
        case SELECTOR_ATTRIBUTE_EQUALS:
            value = attribute_named(document, element, part->name, part->name_length, &length);
            if (!value || length != part->value_length || memcmp(value, part->value, length) != 0)
                return 0;
            break;
        default:
            return 0;
        }
    }
    return 1;
}

static int complex_matches(const Document *document, const SelectorList *list, const SelectorComplex *complex, uint32_t element)
{
    const SelectorCompound *compounds = &list->compounds[complex->first_compound];
    uint32_t last = complex->compound_count - 1u;
    if (!compound_matches(document, list, &compounds[last], element))
        return 0;
    if (complex->compound_count == 1)
        return 1;
    // chain[0] is the element, chain[k] its k-th ancestor element. The depth cap bounds it.
    uint32_t chain[DOM_MAXIMUM_DEPTH + 2];
    uint32_t chain_length = 0;
    for (uint32_t node = element; node != NODE_NONE && chain_length < DOM_MAXIMUM_DEPTH + 2; node = document->nodes[node].parent) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            break;
        chain[chain_length] = node;
        chain_length++;
    }
    // reachable[j]: compounds 0..i match with compound i at chain[j]. Built from the left
    // (outermost) compound, so each step only needs the previous row and its suffix OR.
    uint8_t previous[DOM_MAXIMUM_DEPTH + 3];
    uint8_t current[DOM_MAXIMUM_DEPTH + 3];
    uint8_t any_above[DOM_MAXIMUM_DEPTH + 3];
    for (uint32_t index = 0; index <= complex->compound_count - 1u; index++) {
        const SelectorCompound *compound = &compounds[index];
        if (index > 0) {
            any_above[chain_length] = 0;
            for (uint32_t j = chain_length; j-- > 0;)
                any_above[j] = (uint8_t)(any_above[j + 1] | previous[j]);
        }
        for (uint32_t j = 0; j < chain_length; j++) {
            // The rightmost compound must sit on the element itself.
            if (index == last && j > 0) {
                current[j] = 0;
                continue;
            }
            uint8_t left_ok = 1;
            if (index > 0) {
                if (j + 1 >= chain_length)
                    left_ok = 0;
                else if (compound->combinator == COMBINATOR_CHILD)
                    left_ok = previous[j + 1];
                else
                    left_ok = any_above[j + 1];
            }
            current[j] = (uint8_t)(left_ok && compound_matches(document, list, compound, chain[j]));
        }
        memcpy(previous, current, chain_length);
    }
    return previous[0];
}

int selector_matches(const Document *document, const SelectorList *list, uint32_t element)
{
    if (element >= document->node_count || document->nodes[element].kind != NODE_ELEMENT)
        return 0;
    for (uint32_t index = 0; index < list->complex_count; index++) {
        if (complex_matches(document, list, &list->complexes[index], element))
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
