// CSS sheet parsing into flat arrays. See css.h. Structure is found by matching braces,
// brackets, parentheses and strings over a comment-free copy, which is also how the CSS
// Syntax spec recovers from bad input: a broken rule or declaration is dropped up to the
// end of its block or its ';', and parsing goes on.
#include "css.h"

#include <string.h>

static const char *const property_names[CSS_PROPERTY_COUNT] = {
    [CSS_DISPLAY] = "display", [CSS_VISIBILITY] = "visibility", [CSS_COLOR] = "color", [CSS_BACKGROUND] = "background",
    [CSS_BACKGROUND_COLOR] = "background-color", [CSS_FONT] = "font", [CSS_FONT_SIZE] = "font-size",
    [CSS_FONT_WEIGHT] = "font-weight", [CSS_FONT_STYLE] = "font-style", [CSS_FONT_FAMILY] = "font-family",
    [CSS_LINE_HEIGHT] = "line-height", [CSS_TEXT_ALIGN] = "text-align", [CSS_TEXT_DECORATION] = "text-decoration",
    [CSS_TEXT_DECORATION_LINE] = "text-decoration-line", [CSS_TEXT_TRANSFORM] = "text-transform", [CSS_WHITE_SPACE] = "white-space",
    [CSS_LETTER_SPACING] = "letter-spacing", [CSS_MARGIN] = "margin", [CSS_MARGIN_TOP] = "margin-top",
    [CSS_MARGIN_RIGHT] = "margin-right", [CSS_MARGIN_BOTTOM] = "margin-bottom", [CSS_MARGIN_LEFT] = "margin-left",
    [CSS_PADDING] = "padding", [CSS_PADDING_TOP] = "padding-top", [CSS_PADDING_RIGHT] = "padding-right",
    [CSS_PADDING_BOTTOM] = "padding-bottom", [CSS_PADDING_LEFT] = "padding-left", [CSS_BORDER] = "border",
    [CSS_BORDER_TOP] = "border-top", [CSS_BORDER_RIGHT] = "border-right", [CSS_BORDER_BOTTOM] = "border-bottom",
    [CSS_BORDER_LEFT] = "border-left", [CSS_BORDER_WIDTH] = "border-width", [CSS_BORDER_STYLE] = "border-style",
    [CSS_BORDER_COLOR] = "border-color", [CSS_BORDER_TOP_WIDTH] = "border-top-width", [CSS_BORDER_RIGHT_WIDTH] = "border-right-width",
    [CSS_BORDER_BOTTOM_WIDTH] = "border-bottom-width", [CSS_BORDER_LEFT_WIDTH] = "border-left-width",
    [CSS_BORDER_TOP_STYLE] = "border-top-style", [CSS_BORDER_RIGHT_STYLE] = "border-right-style",
    [CSS_BORDER_BOTTOM_STYLE] = "border-bottom-style", [CSS_BORDER_LEFT_STYLE] = "border-left-style",
    [CSS_BORDER_TOP_COLOR] = "border-top-color", [CSS_BORDER_RIGHT_COLOR] = "border-right-color",
    [CSS_BORDER_BOTTOM_COLOR] = "border-bottom-color", [CSS_BORDER_LEFT_COLOR] = "border-left-color",
    [CSS_BORDER_RADIUS] = "border-radius", [CSS_WIDTH] = "width", [CSS_HEIGHT] = "height", [CSS_MIN_WIDTH] = "min-width",
    [CSS_MAX_WIDTH] = "max-width", [CSS_MIN_HEIGHT] = "min-height", [CSS_MAX_HEIGHT] = "max-height",
    [CSS_BOX_SIZING] = "box-sizing", [CSS_OVERFLOW] = "overflow", [CSS_OVERFLOW_X] = "overflow-x", [CSS_OVERFLOW_Y] = "overflow-y",
    [CSS_LIST_STYLE] = "list-style", [CSS_LIST_STYLE_TYPE] = "list-style-type", [CSS_OPACITY] = "opacity",
    [CSS_POSITION] = "position", [CSS_TOP] = "top", [CSS_RIGHT] = "right", [CSS_BOTTOM] = "bottom", [CSS_LEFT] = "left",
    [CSS_INSET] = "inset", [CSS_Z_INDEX] = "z-index", [CSS_FLEX_DIRECTION] = "flex-direction", [CSS_FLEX_WRAP] = "flex-wrap",
    [CSS_FLEX_FLOW] = "flex-flow", [CSS_JUSTIFY_CONTENT] = "justify-content", [CSS_ALIGN_ITEMS] = "align-items",
    [CSS_ALIGN_SELF] = "align-self", [CSS_GAP] = "gap", [CSS_ROW_GAP] = "row-gap", [CSS_COLUMN_GAP] = "column-gap",
    [CSS_FLEX] = "flex", [CSS_FLEX_GROW] = "flex-grow", [CSS_FLEX_SHRINK] = "flex-shrink", [CSS_FLEX_BASIS] = "flex-basis",
    [CSS_ORDER] = "order", [CSS_CONTENT] = "content", [CSS_FLOAT] = "float", [CSS_CLEAR] = "clear",
    [CSS_VERTICAL_ALIGN] = "vertical-align", [CSS_TRANSFORM] = "transform",
    [CSS_BORDER_SPACING] = "border-spacing",
};

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

CssProperty css_property_lookup(const char *name, size_t length)
{
    if (length >= 2 && name[0] == '-' && name[1] == '-')
        return CSS_CUSTOM;
    for (int property = CSS_DISPLAY; property < CSS_PROPERTY_COUNT; property++) {
        const char *candidate = property_names[property];
        size_t candidate_length = strlen(candidate);
        if (candidate_length != length)
            continue;
        size_t index = 0;
        while (index < length && lower(name[index]) == candidate[index])
            index++;
        if (index == length)
            return (CssProperty)property;
    }
    return CSS_UNKNOWN;
}

const char *css_property_name(CssProperty property)
{
    return property > CSS_CUSTOM && property < CSS_PROPERTY_COUNT ? property_names[property] : "";
}

void css_style_init(CssStyle *style, Arena *arena)
{
    memset(style, 0, sizeof *style);
    style->arena = arena;
    style->media_count = 1;  // index 0 means "no media query"
}

// Grows an arena array; 0 on success.
static int grow(Arena *arena, void **array, uint32_t *capacity, uint32_t needed, size_t element_size)
{
    if (needed <= *capacity)
        return 0;
    uint32_t grown_capacity = *capacity ? *capacity : 64;
    while (grown_capacity < needed) {
        if (grown_capacity > UINT32_MAX / 2)
            return -1;
        grown_capacity *= 2;
    }
    void *grown = arena_resize(arena, *array, (size_t)grown_capacity * element_size);
    if (!grown)
        return -1;
    *array = grown;
    *capacity = grown_capacity;
    return 0;
}

// The sheet's text in its own arena block, comments turned into spaces (strings kept as they
// are: "/*" inside a string is not a comment).
static char *copy_without_comments(Arena *arena, const char *text, size_t length)
{
    char *copy = arena_alloc(arena, length + 1);
    if (!copy)
        return NULL;
    size_t index = 0;
    while (index < length) {
        char character = text[index];
        if (character == '"' || character == '\'') {
            copy[index] = character;
            index++;
            while (index < length && text[index] != character && text[index] != '\n') {
                if (text[index] == '\\' && index + 1 < length) {
                    copy[index] = text[index];
                    index++;
                }
                copy[index] = text[index];
                index++;
            }
            if (index < length) {
                copy[index] = text[index];
                index++;
            }
            continue;
        }
        if (character == '/' && index + 1 < length && text[index + 1] == '*') {
            size_t end = index + 2;
            while (end + 1 < length && !(text[end] == '*' && text[end + 1] == '/'))
                end++;
            end = end + 1 < length ? end + 2 : length;  // an unclosed comment runs to the end
            memset(copy + index, ' ', end - index);
            index = end;
            continue;
        }
        copy[index] = character;
        index++;
    }
    copy[length] = 0;
    return copy;
}

// The index of the first of `stops` at depth 0 from position (strings, (), [] skipped), or
// end. A '}' at depth 0 also stops when it is in stops.
static size_t find_at_depth_zero(const char *text, size_t position, size_t end, const char *stops)
{
    int depth = 0;
    while (position < end) {
        char character = text[position];
        if (character == '"' || character == '\'') {
            position++;
            while (position < end && text[position] != character && text[position] != '\n') {
                if (text[position] == '\\')
                    position++;
                position++;
            }
            position++;
            continue;
        }
        if (character == '(' || character == '[')
            depth++;
        else if ((character == ')' || character == ']') && depth > 0)
            depth--;
        else if (depth == 0 && strchr(stops, character))
            return position;
        position++;
    }
    return end;
}

// The matching '}' for the '{' at open, or end when it is never closed.
static size_t matching_brace(const char *text, size_t open, size_t end)
{
    int depth = 0;
    size_t position = open;
    while (position < end) {
        char character = text[position];
        if (character == '"' || character == '\'') {
            position++;
            while (position < end && text[position] != character && text[position] != '\n') {
                if (text[position] == '\\')
                    position++;
                position++;
            }
            position++;
            continue;
        }
        if (character == '{')
            depth++;
        else if (character == '}' && --depth == 0)
            return position;
        position++;
    }
    return end;
}

static void trim(const char *text, size_t *start, size_t *end)
{
    while (*start < *end && is_space(text[*start]))
        (*start)++;
    while (*end > *start && is_space(text[*end - 1]))
        (*end)--;
}

static int contains_ignoring_case(const char *text, size_t length, const char *needle)
{
    size_t needle_length = strlen(needle);
    for (size_t index = 0; index + needle_length <= length; index++) {
        size_t matched = 0;
        while (matched < needle_length && lower(text[index + matched]) == needle[matched])
            matched++;
        if (matched == needle_length)
            return 1;
    }
    return 0;
}

// Declarations of one block (start..end), appended. Returns -1 out of memory.
static int parse_declarations(CssStyle *style, const char *text, size_t start, size_t end)
{
    size_t position = start;
    while (position < end) {
        size_t stop = find_at_depth_zero(text, position, end, ";");
        size_t colon = find_at_depth_zero(text, position, stop, ":");
        size_t name_start = position;
        size_t name_end = colon;
        position = stop + 1;
        if (colon >= stop)
            continue;  // no ':' - not a declaration (or a nested rule we do not support): dropped
        trim(text, &name_start, &name_end);
        size_t value_start = colon + 1;
        size_t value_end = stop;
        trim(text, &value_start, &value_end);
        if (name_end == name_start)
            continue;
        CssProperty property = css_property_lookup(text + name_start, name_end - name_start);
        if (property == CSS_UNKNOWN)
            continue;
        int important = 0;
        // "!important" (also "! important") at the end.
        size_t bang = value_end;
        while (bang > value_start && text[bang - 1] != '!')
            bang--;
        if (bang > value_start) {
            size_t word_start = bang;
            size_t word_end = value_end;
            trim(text, &word_start, &word_end);
            if (word_end - word_start == 9 && contains_ignoring_case(text + word_start, 9, "important")) {
                important = 1;
                value_end = bang - 1;
                trim(text, &value_start, &value_end);
            }
        }
        if (value_end == value_start && property != CSS_CUSTOM)
            continue;  // "color: ;" is invalid
        if (grow(style->arena, (void **)&style->declarations, &style->declaration_capacity, style->declaration_count + 1,
                 sizeof *style->declarations) != 0)
            return -1;
        CssDeclaration *declaration = &style->declarations[style->declaration_count++];
        declaration->property = (uint16_t)property;
        declaration->important = (uint8_t)important;
        declaration->has_var = (uint8_t)contains_ignoring_case(text + value_start, value_end - value_start, "var(");
        declaration->name = property == CSS_CUSTOM ? text + name_start : NULL;
        declaration->name_length = property == CSS_CUSTOM ? (uint32_t)(name_end - name_start) : 0;
        declaration->value = text + value_start;
        declaration->value_length = (uint32_t)(value_end - value_start);
    }
    return 0;
}

// Appends one parsed complex selector (out of a one-selector SelectorList) to the style's
// arrays; returns its index or UINT32_MAX.
static uint32_t append_complex(CssStyle *style, const SelectorList *list)
{
    const SelectorComplex *complex = &list->complexes[0];
    if (grow(style->arena, (void **)&style->parts, &style->part_capacity, style->part_count + list->part_count, sizeof *style->parts) ||
        grow(style->arena, (void **)&style->compounds, &style->compound_capacity, style->compound_count + list->compound_count,
             sizeof *style->compounds) ||
        grow(style->arena, (void **)&style->complexes, &style->complex_capacity, style->complex_count + 1, sizeof *style->complexes))
        return UINT32_MAX;
    uint32_t part_base = style->part_count;
    uint32_t compound_base = style->compound_count;
    // "*" and "::before" have no parts: parts may still be NULL, and memcpy(NULL, p, 0) is
    // undefined (found by tests/fuzz_css.c under UBSan).
    if (list->part_count)
        memcpy(style->parts + part_base, list->parts, list->part_count * sizeof *list->parts);
    for (uint32_t index = 0; index < list->compound_count; index++) {
        style->compounds[compound_base + index] = list->compounds[index];
        style->compounds[compound_base + index].first_part += part_base;
    }
    style->part_count += list->part_count;
    style->compound_count += list->compound_count;
    SelectorComplex *copy = &style->complexes[style->complex_count];
    *copy = *complex;
    copy->first_compound = compound_base + complex->first_compound;
    return style->complex_count++;
}

// One qualified rule: prelude (selectors) and block (declarations).
static int parse_rule(CssStyle *style, const char *text, size_t prelude_start, size_t prelude_end, size_t block_start,
                      size_t block_end, uint32_t media, uint8_t origin)
{
    uint32_t first_declaration = style->declaration_count;
    if (parse_declarations(style, text, block_start, block_end) != 0)
        return -1;
    uint32_t declaration_count = style->declaration_count - first_declaration;
    if (declaration_count == 0)
        return 0;  // nothing to apply: no rule needed
    // Each selector of the comma list is parsed on its own, so long lists (resets name 80
    // elements) pass the per-list limits of SelectorList. One invalid selector still drops the
    // whole rule, as the spec says ("invalid selector list").
    size_t position = prelude_start;
    uint32_t first_rule = style->rule_count;
    while (position <= prelude_end) {
        size_t comma = find_at_depth_zero(text, position, prelude_end, ",");
        size_t start = position;
        size_t end = comma;
        trim(text, &start, &end);
        SelectorList list;
        if (end == start || selector_parse(text + start, end - start, &list) != 0) {
            // One bad selector invalidates the whole rule (CSS Selectors 4, "invalid selector list").
            style->rule_count = first_rule;
            style->dropped_rules++;
            return 0;
        }
        uint32_t complex = append_complex(style, &list);
        if (complex == UINT32_MAX ||
            grow(style->arena, (void **)&style->rules, &style->rule_capacity, style->rule_count + 1, sizeof *style->rules))
            return -1;
        CssRule *rule = &style->rules[style->rule_count++];
        rule->complex = complex;
        rule->specificity = style->complexes[complex].specificity;
        rule->first_declaration = first_declaration;
        rule->declaration_count = declaration_count;
        rule->media = media;
        rule->origin = origin;
        rule->pseudo_element = style->complexes[complex].pseudo_element;
        rule->order = 0;  // set below, once the rule is known to stay
        position = comma + 1;
    }
    for (uint32_t index = first_rule; index < style->rule_count; index++)
        style->rules[index].order = style->next_order++;
    return 0;
}

static int parse_rules(CssStyle *style, const char *text, size_t start, size_t end, uint32_t media, uint8_t origin, int depth)
{
    size_t position = start;
    while (position < end) {
        while (position < end && (is_space(text[position]) || text[position] == ';'))
            position++;
        if (position >= end)
            break;
        // "<!--" and "-->" at the top level of a sheet are ignored (old HTML habit).
        if (end - position >= 4 && memcmp(text + position, "<!--", 4) == 0) {
            position += 4;
            continue;
        }
        if (end - position >= 3 && memcmp(text + position, "-->", 3) == 0) {
            position += 3;
            continue;
        }
        if (text[position] == '}') {
            position++;  // stray close brace: skipped
            continue;
        }
        size_t stop = find_at_depth_zero(text, position, end, "{;}");
        if (text[position] == '@') {
            size_t name_start = position + 1;
            size_t name_end = name_start;
            while (name_end < stop && !is_space(text[name_end]) && text[name_end] != '(')
                name_end++;
            size_t name_length = name_end - name_start;
            if (stop >= end || text[stop] != '{') {
                position = stop + 1;  // @import, @charset, @namespace...: statements, ignored
                continue;
            }
            size_t close = matching_brace(text, stop, end);
            size_t inner_start = stop + 1;
            int is_media = name_length == 5 && contains_ignoring_case(text + name_start, 5, "media");
            int is_supports = name_length == 8 && contains_ignoring_case(text + name_start, 8, "supports");
            int is_layer = name_length == 5 && contains_ignoring_case(text + name_start, 5, "layer");
            if ((is_media || is_supports || is_layer) && depth < 16) {
                uint32_t inner_media = media;
                size_t prelude_start = name_end;
                size_t prelude_end = stop;
                trim(text, &prelude_start, &prelude_end);
                if (is_media && prelude_end > prelude_start) {
                    if (grow(style->arena, (void **)&style->media, &style->media_capacity, style->media_count + 1, sizeof *style->media))
                        return -1;
                    CssMedia *entry = &style->media[style->media_count];
                    entry->text = text + prelude_start;
                    entry->length = (uint32_t)(prelude_end - prelude_start);
                    entry->parent = media;
                    inner_media = style->media_count++;
                }
                // @supports: taken as true unless it is a "not (...)" condition; we cannot
                // evaluate feature support well, and most @supports guard modern features we
                // half-support anyway. @layer: contents apply, layer order is not modelled.
                int skip = is_supports && prelude_end - prelude_start >= 3 && contains_ignoring_case(text + prelude_start, 3, "not");
                if (!skip && parse_rules(style, text, inner_start, close, inner_media, origin, depth + 1) != 0)
                    return -1;
            }
            // @font-face, @keyframes, @page, @font-feature-values...: skipped whole.
            position = close + 1;
            continue;
        }
        if (stop >= end || text[stop] != '{') {
            position = stop + 1;  // garbage up to a ';' or '}': dropped
            continue;
        }
        size_t close = matching_brace(text, stop, end);
        if (parse_rule(style, text, position, stop, stop + 1, close, media, origin) != 0)
            return -1;
        position = close + 1;
    }
    return 0;
}

int css_parse_sheet(CssStyle *style, const char *text, size_t length, uint8_t origin)
{
    char *copy = copy_without_comments(style->arena, text, length);
    if (!copy)
        return -1;
    return parse_rules(style, copy, 0, length, 0, origin, 0);
}

int css_parse_inline(CssStyle *style, const char *text, size_t length, uint32_t *first, uint32_t *count)
{
    *first = style->declaration_count;
    *count = 0;
    char *copy = copy_without_comments(style->arena, text, length);
    if (!copy)
        return -1;
    int status = parse_declarations(style, copy, 0, length);
    *count = style->declaration_count - *first;
    return status;
}
