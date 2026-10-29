// CSS sheet parsing into flat arrays. See css.h. Structure is found by matching braces,
// brackets, parentheses and strings over a comment-free copy, which is also how the CSS
// Syntax spec recovers from bad input: a broken rule or declaration is dropped up to the
// end of its block or its ';', and parsing goes on.
#include "css.h"

#include <stdlib.h>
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
    [CSS_BORDER_SPACING] = "border-spacing", [CSS_BACKGROUND_IMAGE] = "background-image",
    [CSS_BACKGROUND_REPEAT] = "background-repeat", [CSS_BACKGROUND_POSITION] = "background-position",
    [CSS_BACKGROUND_ATTACHMENT] = "background-attachment", [CSS_WORD_BREAK] = "word-break", [CSS_LINE_BREAK] = "line-break",
    [CSS_OVERFLOW_WRAP] = "overflow-wrap", [CSS_WORD_WRAP] = "word-wrap", [CSS_COUNTER_RESET] = "counter-reset",
    [CSS_COUNTER_INCREMENT] = "counter-increment", [CSS_COUNTER_SET] = "counter-set", [CSS_CLIP] = "clip",
    [CSS_CLIP_PATH] = "clip-path", [CSS_APPEARANCE] = "appearance", [CSS_WEBKIT_APPEARANCE] = "-webkit-appearance",
    [CSS_FILL] = "fill", [CSS_STROKE] = "stroke", [CSS_STROKE_WIDTH] = "stroke-width", [CSS_STROKE_LINECAP] = "stroke-linecap",
    [CSS_STROKE_LINEJOIN] = "stroke-linejoin", [CSS_FILL_RULE] = "fill-rule", [CSS_FILL_OPACITY] = "fill-opacity",
    [CSS_STROKE_OPACITY] = "stroke-opacity", [CSS_TEXT_OVERFLOW] = "text-overflow", [CSS_CAPTION_SIDE] = "caption-side", [CSS_TABLE_LAYOUT] = "table-layout", [CSS_BORDER_COLLAPSE] = "border-collapse", [CSS_EMPTY_CELLS] = "empty-cells",
    [CSS_POINTER_EVENTS] = "pointer-events", [CSS_GRID_TEMPLATE_COLUMNS] = "grid-template-columns",
    [CSS_GRID_TEMPLATE_ROWS] = "grid-template-rows", [CSS_GRID_TEMPLATE_AREAS] = "grid-template-areas", [CSS_GRID_TEMPLATE] = "grid-template",
    [CSS_GRID_AREA] = "grid-area", [CSS_GRID_ROW] = "grid-row", [CSS_GRID_COLUMN] = "grid-column", [CSS_GRID_ROW_START] = "grid-row-start",
    [CSS_GRID_COLUMN_START] = "grid-column-start", [CSS_GRID_ROW_END] = "grid-row-end", [CSS_GRID_COLUMN_END] = "grid-column-end",
    [CSS_ASPECT_RATIO] = "aspect-ratio",
    [CSS_ANIMATION] = "animation", [CSS_ANIMATION_NAME] = "animation-name",
};

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

// Names below `end`. The sheet parser knows every one; script (CSSStyleDeclaration, CSS.supports)
// stops before CSS_ANIMATION: animation and animation-name are read only to know an element is
// animated (#99), animations do not run, and script sees them as unknown as before.
static CssProperty property_lookup(const char *name, size_t length, int end)
{
    if (length >= 2 && name[0] == '-' && name[1] == '-')
        return CSS_CUSTOM;
    if (length == 0)
        return CSS_UNKNOWN;
    char first = lower(name[0]);
    for (int property = CSS_DISPLAY; property < end; property++) {
        const char *candidate = property_names[property];
        if (candidate[0] != first)
            continue;  // most candidates go here, before strlen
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

CssProperty css_property_lookup(const char *name, size_t length)
{
    return property_lookup(name, length, CSS_ANIMATION);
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

// While a page's sheets are first collected (css_scratch_begin .. css_scratch_commit) the
// arrays live in per-thread malloc scratch and grow by doubling there; the commit copies them
// into the page arena once, at their exact size. Growing them in the arena directly left
// every outgrown half behind (an arena block is never returned early): wikipedia's sheets
// cost 1.46 MB of page arena that way. The scratch buffers are reused page after page and
// live until the thread is done with pages (css_release_thread_scratch).
enum { CSS_ARRAY_COUNT = 6 };

static _Thread_local struct {
    void *buffers[CSS_ARRAY_COUNT];
    uint32_t capacities[CSS_ARRAY_COUNT];
    void *arena_arrays[CSS_ARRAY_COUNT];  // the style's arena arrays from before begin, released at commit
} scratch;

typedef struct CssArrays {
    void **arrays[CSS_ARRAY_COUNT];
    uint32_t *counts[CSS_ARRAY_COUNT];
    uint32_t *capacities[CSS_ARRAY_COUNT];
    size_t sizes[CSS_ARRAY_COUNT];
} CssArrays;

static CssArrays css_arrays(CssStyle *style)
{
    CssArrays arrays = {
        {(void **)&style->rules, (void **)&style->declarations, (void **)&style->parts, (void **)&style->compounds,
         (void **)&style->complexes, (void **)&style->media},
        {&style->rule_count, &style->declaration_count, &style->part_count, &style->compound_count, &style->complex_count,
         &style->media_count},
        {&style->rule_capacity, &style->declaration_capacity, &style->part_capacity, &style->compound_capacity,
         &style->complex_capacity, &style->media_capacity},
        {sizeof(CssRule), sizeof(CssDeclaration), sizeof(SelectorPart), sizeof(SelectorCompound), sizeof(SelectorComplex),
         sizeof(CssMedia)},
    };
    return arrays;
}

int css_scratch_begin(CssStyle *style)
{
    CssArrays arrays = css_arrays(style);
    for (int index = 0; index < CSS_ARRAY_COUNT; index++) {
        uint32_t count = *arrays.counts[index];
        uint32_t wanted = count > 64 ? count : 64;
        if (scratch.capacities[index] < wanted) {
            void *grown = realloc(scratch.buffers[index], (size_t)wanted * arrays.sizes[index]);
            if (!grown)
                return -1;
            scratch.buffers[index] = grown;
            scratch.capacities[index] = wanted;
        }
    }
    for (int index = 0; index < CSS_ARRAY_COUNT; index++) {
        scratch.arena_arrays[index] = *arrays.arrays[index];
        if (*arrays.arrays[index])
            memcpy(scratch.buffers[index], *arrays.arrays[index], (size_t)*arrays.counts[index] * arrays.sizes[index]);
        *arrays.arrays[index] = scratch.buffers[index];
        *arrays.capacities[index] = scratch.capacities[index];
        scratch.buffers[index] = NULL;  // the style holds it until the commit
    }
    style->in_scratch = 1;
    return 0;
}

void css_release_thread_scratch(void)
{
    for (int index = 0; index < CSS_ARRAY_COUNT; index++) {
        free(scratch.buffers[index]);
        scratch.buffers[index] = NULL;
        scratch.capacities[index] = 0;
    }
}

int css_scratch_commit(CssStyle *style)
{
    if (!style->in_scratch)
        return 0;
    CssArrays arrays = css_arrays(style);
    int status = 0;
    for (int index = 0; index < CSS_ARRAY_COUNT; index++) {
        uint32_t count = *arrays.counts[index];
        // Style attributes append declarations one element at a time after this: room for
        // them up front, so the first few do not copy the whole array.
        uint32_t room = index == 1 ? count + count / 8 + 64 : count;
        void *copy = room ? arena_alloc(style->arena, (size_t)room * arrays.sizes[index]) : NULL;
        if (room && !copy) {
            status = -1;
            count = 0;
            room = 0;
            *arrays.counts[index] = index == 5 ? 1 : 0;
        }
        if (copy)
            memcpy(copy, *arrays.arrays[index], (size_t)count * arrays.sizes[index]);
        if (scratch.arena_arrays[index])
            arena_release(style->arena, scratch.arena_arrays[index]);
        scratch.arena_arrays[index] = NULL;
        scratch.buffers[index] = *arrays.arrays[index];
        scratch.capacities[index] = *arrays.capacities[index];
        *arrays.arrays[index] = copy;
        *arrays.capacities[index] = copy ? (uint32_t)(arena_block_size(copy) / arrays.sizes[index]) : 0;
    }
    style->in_scratch = 0;
    return status;
}

// Grows one of the style's arrays; 0 on success.
static int grow(CssStyle *style, void **array, uint32_t *capacity, uint32_t needed, size_t element_size)
{
    if (needed <= *capacity)
        return 0;
    uint32_t grown_capacity = *capacity ? *capacity : 64;
    while (grown_capacity < needed) {
        if (grown_capacity > UINT32_MAX / 2)
            return -1;
        grown_capacity *= 2;
    }
    void *grown = style->in_scratch ? realloc(*array, (size_t)grown_capacity * element_size)
                                    : arena_resize(style->arena, *array, (size_t)grown_capacity * element_size);
    if (!grown)
        return -1;
    *array = grown;
    *capacity = grown_capacity;
    return 0;
}

// Byte classes for the scanners below. Most of a sheet is names, values and spaces that no
// scanner stops at; the table lets the loops skip those with one load and test each.
enum {
    BYTE_QUOTE = 1,
    BYTE_OPEN = 2,       // ( [
    BYTE_CLOSE = 4,      // ) ]
    BYTE_SEMICOLON = 8,
    BYTE_COLON = 16,
    BYTE_COMMA = 32,
    BYTE_BRACE = 64,     // { }
    BYTE_SLASH = 128,
    BYTE_ESCAPE = 256,   // \ : the byte after it is never structure (.font-\[Arial\,sans-serif\] is one selector)
};

static const uint16_t byte_class[256] = {
    ['"'] = BYTE_QUOTE, ['\''] = BYTE_QUOTE, ['('] = BYTE_OPEN, ['['] = BYTE_OPEN, [')'] = BYTE_CLOSE, [']'] = BYTE_CLOSE,
    [';'] = BYTE_SEMICOLON, [':'] = BYTE_COLON, [','] = BYTE_COMMA, ['{'] = BYTE_BRACE, ['}'] = BYTE_BRACE, ['/'] = BYTE_SLASH,
    ['\\'] = BYTE_ESCAPE,
};

// Past the string whose quote is at position: the index after its closing quote (a newline
// or the end also ends it, as in CSS).
static size_t skip_string(const char *text, size_t position, size_t end)
{
    char quote = text[position];
    position++;
    while (position < end && text[position] != quote && text[position] != '\n') {
        if (text[position] == '\\')
            position++;
        position++;
    }
    return position + 1;
}

// The sheet's text with comments turned into spaces, either in a new arena block or in the
// text itself (in_place). Strings are kept as they are: "/*" inside a string is not a comment.
static char *copy_without_comments(Arena *arena, const char *text, size_t length, char *in_place)
{
    char *copy = in_place ? in_place : arena_alloc(arena, length + 1);
    if (!copy)
        return NULL;
    size_t index = 0;
    size_t copied = 0;  // copy[0..copied) is written
    while (index < length) {
        unsigned kind = byte_class[(unsigned char)text[index]] & (BYTE_QUOTE | BYTE_SLASH | BYTE_ESCAPE);
        if (!kind) {
            index++;
            continue;
        }
        if (kind == BYTE_ESCAPE) {
            index += 2;
            continue;
        }
        if (kind == BYTE_QUOTE) {
            index = skip_string(text, index, length);
            if (index > length)
                index = length;
            continue;
        }
        if (index + 1 >= length || text[index + 1] != '*') {
            index++;
            continue;
        }
        if (!in_place)
            memcpy(copy + copied, text + copied, index - copied);
        size_t end = index + 2;
        while (end + 1 < length && !(text[end] == '*' && text[end + 1] == '/'))
            end++;
        end = end + 1 < length ? end + 2 : length;  // an unclosed comment runs to the end
        memset(copy + index, ' ', end - index);
        index = end;
        copied = end;
    }
    if (!in_place) {
        memcpy(copy + copied, text + copied, length - copied);
        copy[length] = 0;
    }
    return copy;
}

// The index of the first byte of class `stops` at depth 0 from position (strings, (), []
// skipped), or end.
static size_t find_at_depth_zero(const char *text, size_t position, size_t end, unsigned stops)
{
    int depth = 0;
    while (position < end) {
        unsigned kind = byte_class[(unsigned char)text[position]];
        if (!kind) {
            position++;
            continue;
        }
        if (kind == BYTE_QUOTE) {
            position = skip_string(text, position, end);
            continue;
        }
        if (kind == BYTE_ESCAPE) {
            position += 2;
            continue;
        }
        if (kind == BYTE_OPEN)
            depth++;
        else if (kind == BYTE_CLOSE && depth > 0)
            depth--;
        else if (depth == 0 && (kind & stops))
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
        unsigned kind = byte_class[(unsigned char)text[position]];
        // Most bytes of a block are none of these: one test for them, as the other scanners do
        // (#100: a fourth compare per byte here cost wikipedia's style +4.5 %).
        if (!kind) {
            position++;
            continue;
        }
        if (kind == BYTE_QUOTE) {
            position = skip_string(text, position, end);
            continue;
        }
        if (kind == BYTE_ESCAPE) {
            position += 2;
            continue;
        }
        if (kind == BYTE_BRACE) {
            if (text[position] == '{')
                depth++;
            else if (--depth == 0)
                return position;
        }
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
// ---- value grammar ------------------------------------------------------------------------
//
// Most properties are stored as text and read at cascade time, where a value the style code
// cannot use is ignored. That is not what the spec does: a declaration whose value does not
// match the property's grammar is dropped at parse time, so an earlier valid declaration
// still wins, and element.style refuses the assignment (getPropertyValue reads ""). Grammars
// are checked here for the properties where that difference was observed (WPT
// css-backgrounds/parsing, #55); everything else is still accepted as written.

typedef struct ValueToken {
    const char *text;
    size_t length;
} ValueToken;

enum { VALUE_TOKENS_MAXIMUM = 16 };

static int equals_ignoring_case(const char *text, size_t length, const char *word)
{
    size_t word_length = strlen(word);
    if (length != word_length)
        return 0;
    for (size_t index = 0; index < length; index++) {
        if (lower(text[index]) != word[index])
            return 0;
    }
    return 1;
}

// The next top-level component at *position: a string, a function with all of its
// arguments, a ',' on its own, or a run of anything else up to a space or ','. 0 at the end.
static int next_value_token(const char *text, size_t end, size_t *position, ValueToken *token)
{
    size_t at = *position;
    while (at < end && is_space(text[at]))
        at++;
    if (at >= end)
        return 0;
    size_t start = at;
    if (text[at] == ',') {
        at++;
    } else {
        int depth = 0;
        while (at < end) {
            char character = text[at];
            if (character == '"' || character == '\'') {
                at = skip_string(text, at, end);
                if (at > end)
                    at = end;
                continue;
            }
            if (depth == 0 && (is_space(character) || character == ','))
                break;
            if (character == '(')
                depth++;
            if (character == ')' && depth > 0)
                depth--;
            at++;
        }
    }
    token->text = text + start;
    token->length = at - start;
    *position = at;
    return 1;
}

// The comma-separated groups of a value, each up to VALUE_TOKENS_MAXIMUM components, handed
// one at a time to check(); 0 as soon as one fails, or a group is empty or too long.
static int each_group(const char *text, size_t length, int (*check)(const ValueToken *tokens, int count, int flags), int flags)
{
    ValueToken tokens[VALUE_TOKENS_MAXIMUM];
    int count = 0;
    size_t position = 0;
    ValueToken token;
    for (;;) {
        int more = next_value_token(text, length, &position, &token);
        if (!more || (token.length == 1 && token.text[0] == ',')) {
            if (count == 0 || !check(tokens, count, flags))
                return 0;
            if (!more)
                return 1;
            count = 0;
            continue;
        }
        if (count == VALUE_TOKENS_MAXIMUM)
            return 0;
        tokens[count++] = token;
    }
}

// A function token's name and the text between its parentheses; 0 when it is not one.
static int function_parts(const ValueToken *token, size_t *name_length, const char **arguments, size_t *arguments_length)
{
    if (token->length < 3 || token->text[token->length - 1] != ')')
        return 0;
    size_t open = 0;
    while (open < token->length && token->text[open] != '(')
        open++;
    if (open == 0 || open >= token->length)
        return 0;
    *name_length = open;
    *arguments = token->text + open + 1;
    *arguments_length = token->length - open - 2;
    return 1;
}

enum { NUMERIC_NONE = 0, NUMERIC_NUMBER, NUMERIC_PERCENTAGE, NUMERIC_DIMENSION };

// What kind of numeric token this is, with its number. A unit is any run of letters: the
// grammar checks here care about number versus percentage versus length, not which length.
static int numeric_kind(const ValueToken *token, double *value)
{
    char buffer[40];
    size_t index = 0;
    size_t length = token->length;
    if (length == 0 || length >= sizeof buffer)
        return NUMERIC_NONE;
    if (token->text[index] == '+' || token->text[index] == '-')
        index++;
    size_t digits = 0;
    while (index < length && token->text[index] >= '0' && token->text[index] <= '9') {
        index++;
        digits++;
    }
    if (index < length && token->text[index] == '.') {
        index++;
        while (index < length && token->text[index] >= '0' && token->text[index] <= '9') {
            index++;
            digits++;
        }
    }
    if (digits == 0)
        return NUMERIC_NONE;
    // An exponent only when a digit follows: "1em" is one em, not 1e-something.
    if (index + 1 < length && lower(token->text[index]) == 'e') {
        size_t after = index + 1;
        if (after < length && (token->text[after] == '+' || token->text[after] == '-'))
            after++;
        if (after < length && token->text[after] >= '0' && token->text[after] <= '9') {
            index = after;
            while (index < length && token->text[index] >= '0' && token->text[index] <= '9')
                index++;
        }
    }
    memcpy(buffer, token->text, index);
    buffer[index] = 0;
    *value = strtod(buffer, NULL);
    if (index == length)
        return NUMERIC_NUMBER;
    if (index + 1 == length && token->text[index] == '%')
        return NUMERIC_PERCENTAGE;
    for (size_t unit = index; unit < length; unit++) {
        if (lower(token->text[unit]) < 'a' || lower(token->text[unit]) > 'z')
            return NUMERIC_NONE;
    }
    return NUMERIC_DIMENSION;
}

static int is_math_function(const ValueToken *token)
{
    size_t name_length;
    const char *arguments;
    size_t arguments_length;
    if (!function_parts(token, &name_length, &arguments, &arguments_length))
        return 0;
    return equals_ignoring_case(token->text, name_length, "calc") || equals_ignoring_case(token->text, name_length, "-webkit-calc") ||
           equals_ignoring_case(token->text, name_length, "min") || equals_ignoring_case(token->text, name_length, "max") ||
           equals_ignoring_case(token->text, name_length, "clamp");
}

static int is_length_percentage(const ValueToken *token)
{
    double value;
    int kind = numeric_kind(token, &value);
    if (kind == NUMERIC_PERCENTAGE || kind == NUMERIC_DIMENSION)
        return 1;
    if (kind == NUMERIC_NUMBER)
        return value == 0;
    return is_math_function(token);
}

// ---- background-position (CSS Backgrounds 3, <bg-position>) ----

enum { POSITION_HORIZONTAL = 1, POSITION_VERTICAL, POSITION_CENTER, POSITION_OFFSET };

static int position_class(const ValueToken *token)
{
    if (equals_ignoring_case(token->text, token->length, "left") || equals_ignoring_case(token->text, token->length, "right"))
        return POSITION_HORIZONTAL;
    if (equals_ignoring_case(token->text, token->length, "top") || equals_ignoring_case(token->text, token->length, "bottom"))
        return POSITION_VERTICAL;
    if (equals_ignoring_case(token->text, token->length, "center"))
        return POSITION_CENTER;
    return is_length_percentage(token) ? POSITION_OFFSET : 0;
}

static int position_group_valid(const ValueToken *tokens, int count, int flags)
{
    (void)flags;
    int classes[4];
    if (count > 4)
        return 0;
    for (int index = 0; index < count; index++) {
        classes[index] = position_class(&tokens[index]);
        if (!classes[index])
            return 0;
    }
    if (count == 1)
        return 1;
    if (count == 2) {
        // x then y: [left | center | right | <length-percentage>] [top | center | bottom | <length-percentage>]
        if (classes[0] != POSITION_VERTICAL && classes[1] != POSITION_HORIZONTAL)
            return 1;
        // Two keywords in either order ("top left"), never two on one axis.
        return classes[0] != POSITION_OFFSET && classes[1] != POSITION_OFFSET && classes[0] != classes[1];
    }
    // Three or four: two edge groups, "center" or an edge keyword with an optional offset,
    // one per axis. A leading offset or one after "center" is what makes "1% center 2px" and
    // "right 7% 50%" invalid.
    int axes[2];
    int groups = 0;
    int index = 0;
    while (index < count) {
        if (groups == 2 || classes[index] == POSITION_OFFSET)
            return 0;
        axes[groups++] = classes[index];
        index++;
        if (axes[groups - 1] != POSITION_CENTER && index < count && classes[index] == POSITION_OFFSET)
            index++;
    }
    return groups == 2 && !(axes[0] == axes[1] && axes[0] != POSITION_CENTER);
}

// ---- background-image (CSS Backgrounds 3 <bg-image>, CSS Images 4 <image>) ----

enum { IMAGE_ALLOW_LIGHT_DARK = 1 };

static int image_valid(const ValueToken *token, int flags);

static int is_color_token(const ValueToken *token)
{
    if (token->length > 1 && token->text[0] == '#')
        return 1;
    size_t name_length;
    const char *arguments;
    size_t arguments_length;
    if (function_parts(token, &name_length, &arguments, &arguments_length)) {
        static const char *const color_functions[] = {"rgb", "rgba", "hsl", "hsla", "hwb", "lab", "lch", "oklab", "oklch", "color", "color-mix", "light-dark"};
        for (size_t index = 0; index < sizeof color_functions / sizeof color_functions[0]; index++) {
            if (equals_ignoring_case(token->text, name_length, color_functions[index]))
                return 1;
        }
        return 0;
    }
    // A named color. The names themselves are the style code's business; here any
    // identifier that is not one of the keywords a cross-fade() argument could confuse.
    if (equals_ignoring_case(token->text, token->length, "auto") || equals_ignoring_case(token->text, token->length, "none"))
        return 0;
    char first = lower(token->text[0]);
    return (first >= 'a' && first <= 'z') || first == '-' || first == '_';
}

// One image-set() option: an image or a string, then optionally a resolution and type().
static int image_set_option_valid(const ValueToken *tokens, int count, int flags)
{
    (void)flags;
    if (count > 3)
        return 0;
    if (!(tokens[0].text[0] == '"' || tokens[0].text[0] == '\'') && !image_valid(&tokens[0], 0))
        return 0;
    for (int index = 1; index < count; index++) {
        double value;
        size_t name_length;
        const char *arguments;
        size_t arguments_length;
        if (numeric_kind(&tokens[index], &value) == NUMERIC_DIMENSION && value >= 0)
            continue;
        if (function_parts(&tokens[index], &name_length, &arguments, &arguments_length) && equals_ignoring_case(tokens[index].text, name_length, "type"))
            continue;
        return 0;
    }
    return 1;
}

// One cross-fade() argument: an image or color, with an optional percentage in [0, 100].
// calc() counts only when it is made of percentages ("calc(1% + 1px)" is not).
static int cross_fade_argument_valid(const ValueToken *tokens, int count, int flags)
{
    (void)flags;
    if (count > 2)
        return 0;
    int images = 0;
    int percentages = 0;
    for (int index = 0; index < count; index++) {
        double value;
        int kind = numeric_kind(&tokens[index], &value);
        if (kind == NUMERIC_PERCENTAGE) {
            if (value < 0 || value > 100)
                return 0;
            percentages++;
            continue;
        }
        if (kind != NUMERIC_NONE)
            return 0;
        if (is_math_function(&tokens[index])) {
            size_t open = 0;
            while (tokens[index].text[open] != '(')
                open++;
            for (size_t at = open; at < tokens[index].length; at++) {
                char character = lower(tokens[index].text[at]);
                if (character >= 'a' && character <= 'z')
                    return 0;
            }
            percentages++;
            continue;
        }
        if (image_valid(&tokens[index], 0) || is_color_token(&tokens[index])) {
            images++;
            continue;
        }
        return 0;
    }
    return images == 1 && percentages <= 1;
}

static int light_dark_argument_valid(const ValueToken *tokens, int count, int flags)
{
    (void)flags;
    return count == 1 && (equals_ignoring_case(tokens[0].text, tokens[0].length, "none") || image_valid(&tokens[0], 0));
}

// A radial gradient's size may not be negative: in its first argument (when that is the
// shape and size, not a color stop), no negative length before "at".
static int radial_size_valid(const char *arguments, size_t length)
{
    size_t position = 0;
    ValueToken token;
    int first = 1;
    while (next_value_token(arguments, length, &position, &token)) {
        if (token.length == 1 && token.text[0] == ',')
            return 1;
        if (equals_ignoring_case(token.text, token.length, "at"))
            return 1;
        double value;
        int kind = numeric_kind(&token, &value);
        if (first && kind == NUMERIC_NONE && !equals_ignoring_case(token.text, token.length, "circle") &&
            !equals_ignoring_case(token.text, token.length, "ellipse") && !equals_ignoring_case(token.text, token.length, "closest-side") &&
            !equals_ignoring_case(token.text, token.length, "closest-corner") && !equals_ignoring_case(token.text, token.length, "farthest-side") &&
            !equals_ignoring_case(token.text, token.length, "farthest-corner") && !is_math_function(&token))
            return 1;  // a color stop: its position may be negative
        first = 0;
        if (kind != NUMERIC_NONE && value < 0)
            return 0;
    }
    return 1;
}

static int image_valid(const ValueToken *token, int flags)
{
    size_t name_length;
    const char *arguments;
    size_t arguments_length;
    if (!function_parts(token, &name_length, &arguments, &arguments_length))
        return 0;
    const char *name = token->text;
    if (equals_ignoring_case(name, name_length, "url") || equals_ignoring_case(name, name_length, "src"))
        return 1;
    if (equals_ignoring_case(name, name_length, "radial-gradient") || equals_ignoring_case(name, name_length, "repeating-radial-gradient"))
        return arguments_length > 0 && radial_size_valid(arguments, arguments_length);
    static const char *const gradients[] = {
        "linear-gradient", "repeating-linear-gradient", "conic-gradient", "repeating-conic-gradient", "-webkit-linear-gradient",
        "-webkit-repeating-linear-gradient", "-webkit-radial-gradient", "-webkit-repeating-radial-gradient", "-webkit-gradient",
        "-webkit-cross-fade", "image", "element", "paint",
    };
    for (size_t index = 0; index < sizeof gradients / sizeof gradients[0]; index++) {
        if (equals_ignoring_case(name, name_length, gradients[index]))
            return arguments_length > 0;
    }
    if (equals_ignoring_case(name, name_length, "image-set") || equals_ignoring_case(name, name_length, "-webkit-image-set"))
        return each_group(arguments, arguments_length, image_set_option_valid, 0);
    if (equals_ignoring_case(name, name_length, "cross-fade"))
        return each_group(arguments, arguments_length, cross_fade_argument_valid, 0);
    if ((flags & IMAGE_ALLOW_LIGHT_DARK) && equals_ignoring_case(name, name_length, "light-dark")) {
        size_t position = 0;
        ValueToken part;
        int commas = 0;
        while (next_value_token(arguments, arguments_length, &position, &part))
            commas += part.length == 1 && part.text[0] == ',';
        return commas == 1 && each_group(arguments, arguments_length, light_dark_argument_valid, 0);
    }
    return 0;
}

static int image_layer_valid(const ValueToken *tokens, int count, int flags)
{
    (void)flags;
    if (count != 1)
        return 0;
    return equals_ignoring_case(tokens[0].text, tokens[0].length, "none") || image_valid(&tokens[0], IMAGE_ALLOW_LIGHT_DARK);
}

// image_valid recurses once per nested image-set() / cross-fade() / light-dark(), and every
// level rescans the rest of the value: a 55 KB value nested 5000 deep overflowed a 1 MB
// stack, and 20000 levels took seconds (bug hunt m17 F20). The value is page input (a sheet,
// a style attribute, element.style from script). Nobody nests these more than twice, so a
// value with more than this many open parentheses is invalid before any recursion starts,
// and the recursion's cost is at most this many scans of the value.
#define VALUE_NESTING_LIMIT 32

static int nesting_exceeds(const char *text, size_t length, int limit)
{
    int depth = 0;
    size_t at = 0;
    while (at < length) {
        char character = text[at];
        if (character == '"' || character == '\'') {
            at = skip_string(text, at, length);
            continue;
        }
        if (character == '(') {
            depth++;
            if (depth > limit)
                return 1;
        }
        if (character == ')' && depth > 0)
            depth--;
        at++;
    }
    return 0;
}

int css_value_valid(CssProperty property, const char *value, size_t length)
{
    if (property != CSS_BACKGROUND_IMAGE && property != CSS_BACKGROUND_POSITION)
        return 1;
    // var() and env() are substituted at computed-value time; only then can they be invalid.
    if (contains_ignoring_case(value, length, "var(") || contains_ignoring_case(value, length, "env("))
        return 1;
    static const char *const wide_keywords[] = {"inherit", "initial", "unset", "revert", "revert-layer"};
    for (size_t index = 0; index < sizeof wide_keywords / sizeof wide_keywords[0]; index++) {
        if (equals_ignoring_case(value, length, wide_keywords[index]))
            return 1;
    }
    if (property == CSS_BACKGROUND_IMAGE) {
        if (nesting_exceeds(value, length, VALUE_NESTING_LIMIT))
            return 0;
        return each_group(value, length, image_layer_valid, 0);
    }
    return each_group(value, length, position_group_valid, 0);
}

static int parse_declarations(CssStyle *style, const char *text, size_t start, size_t end)
{
    size_t position = start;
    while (position < end) {
        size_t stop = find_at_depth_zero(text, position, end, BYTE_SEMICOLON);
        size_t colon = find_at_depth_zero(text, position, stop, BYTE_COLON);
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
        CssProperty property = property_lookup(text + name_start, name_end - name_start, CSS_PROPERTY_COUNT);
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
        if (!css_value_valid(property, text + value_start, value_end - value_start))
            continue;
        if (grow(style, (void **)&style->declarations, &style->declaration_capacity, style->declaration_count + 1,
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
    if (grow(style, (void **)&style->parts, &style->part_capacity, style->part_count + list->part_count, sizeof *style->parts) ||
        grow(style, (void **)&style->compounds, &style->compound_capacity, style->compound_count + list->compound_count,
             sizeof *style->compounds) ||
        grow(style, (void **)&style->complexes, &style->complex_capacity, style->complex_count + 1, sizeof *style->complexes))
        return UINT32_MAX;
    uint32_t part_base = style->part_count;
    uint32_t compound_base = style->compound_count;
    // "*" and "::before" have no parts: parts may still be NULL, and memcpy(NULL, p, 0) is
    // undefined (found by tests/fuzz_css.c under UBSan).
    if (list->part_count)
        memcpy(style->parts + part_base, list->parts, list->part_count * sizeof *list->parts);
    // Escaped names and strings point into the list's own buffer, which dies with this call's
    // caller: their bytes move to the arena (page lifetime, like the sheet text the other names
    // point into).
    if (list->unescaped_length) {
        char *unescaped = arena_alloc(style->arena, list->unescaped_length);
        if (!unescaped)
            return UINT32_MAX;
        memcpy(unescaped, list->unescaped, list->unescaped_length);
        const char *buffer_end = list->unescaped + list->unescaped_length;
        for (uint32_t index = 0; index < list->part_count; index++) {
            SelectorPart *part = &style->parts[part_base + index];
            if (part->name >= list->unescaped && part->name <= buffer_end)
                part->name = unescaped + (part->name - list->unescaped);
            if (part->value >= list->unescaped && part->value <= buffer_end)
                part->value = unescaped + (part->value - list->unescaped);
        }
    }
    // Nested lists (:is, :not(list), :has) name their compound runs by absolute index.
    for (uint32_t index = 0; index < list->part_count; index++) {
        SelectorPart *part = &style->parts[part_base + index];
        if ((part->kind == SELECTOR_IS || part->kind == SELECTOR_NOT_LIST || part->kind == SELECTOR_HAS ||
             (part->kind == SELECTOR_HOST && part->b > 0)) && part->a >= 0)
            part->a += (int32_t)compound_base;
    }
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
// ---- @scope ------------------------------------------------------------------------------------
//
// @scope (root) to (limit) { rules } is applied by rewriting each selector inside it:
// `p` becomes `:where(root) p:not(:where(limit), :where(limit) *)`, and `:scope` becomes
// `:where(root)`. :where keeps the root out of the specificity, as the spec says. The limit
// test is a simplification: a limit element outside the root (an ancestor of it) also
// excludes, and so does one between two roots; the spec only counts limits inside the root.
// Proximity (the nearer root wins at equal specificity) is not modelled. A selector with a
// pseudo-element gets the limit before it. An @scope with no root (scoped to the <style>'s
// parent) applies unscoped. The rewritten text lives in the sheet's arena: selector parts point
// into it, as they point into the sheet text otherwise.
typedef struct CssScope {
    const char *prefix;  // ":where(root)", or NULL when there is no root
    uint32_t prefix_length;
    const char *limit;   // ":not(...)" for every enclosing limit, or NULL
    uint32_t limit_length;
} CssScope;

// The selector start..end as it applies inside scope, in the arena; NULL out of memory.
static const char *scoped_selector(CssStyle *style, const char *text, size_t start, size_t end, const CssScope *scope, size_t *length)
{
    size_t piece_length = end - start;
    size_t scope_uses = 0;
    for (size_t index = start; index + 6 <= end; index++) {
        if (text[index] == ':' && contains_ignoring_case(text + index, 6, ":scope"))
            scope_uses++;
    }
    size_t capacity = piece_length + 1 + (scope_uses + 1) * scope->prefix_length + scope->limit_length + 1;
    char *out = arena_alloc(style->arena, capacity);
    if (!out)
        return NULL;
    size_t written = 0;
    if (scope->prefix && !scope_uses) {
        memcpy(out, scope->prefix, scope->prefix_length);
        out[scope->prefix_length] = ' ';
        written = scope->prefix_length + 1;
    }
    size_t subject_end = SIZE_MAX;  // where the limit goes: before a pseudo-element, else the end
    for (size_t index = start; index < end;) {
        if (scope->prefix && index + 6 <= end && text[index] == ':' && contains_ignoring_case(text + index, 6, ":scope")) {
            memcpy(out + written, scope->prefix, scope->prefix_length);
            written += scope->prefix_length;
            index += 6;
            continue;
        }
        if (subject_end == SIZE_MAX && index + 1 < end && text[index] == ':' && text[index + 1] == ':' &&
            find_at_depth_zero(text, start, index, BYTE_OPEN) == index)
            subject_end = written;
        out[written++] = text[index++];
    }
    if (scope->limit) {
        if (subject_end == SIZE_MAX)
            subject_end = written;
        memmove(out + subject_end + scope->limit_length, out + subject_end, written - subject_end);
        memcpy(out + subject_end, scope->limit, scope->limit_length);
        written += scope->limit_length;
    }
    out[written] = 0;
    *length = written;
    return out;
}

static size_t append_text(char *out, size_t written, const char *text, size_t length)
{
    memcpy(out + written, text, length);
    return written + length;
}

// The scope inside `@scope prelude { }` within outer (NULL: none); 0, or -1 out of memory.
static int nested_scope(CssStyle *style, const char *text, size_t start, size_t end, const CssScope *outer, CssScope *scope)
{
    *scope = outer ? *outer : (CssScope){NULL, 0, NULL, 0};
    trim(text, &start, &end);
    if (start >= end || text[start] != '(')
        return 0;
    size_t root_close = find_at_depth_zero(text, start + 1, end, BYTE_CLOSE);
    size_t root_start = start + 1;
    size_t root_end = root_close;
    trim(text, &root_start, &root_end);
    if (root_end > root_start) {
        size_t outer_length = outer && outer->prefix ? outer->prefix_length + 1 : 0;
        size_t length = 7 + outer_length + 7 + (root_end - root_start) + 2;
        char *prefix = arena_alloc(style->arena, length + 1);
        if (!prefix)
            return -1;
        size_t written = 0;
        written = append_text(prefix, written, ":where(", 7);
        if (outer_length) {
            written = append_text(prefix, written, outer->prefix, outer->prefix_length);
            written = append_text(prefix, written, " :where(", 8);
        }
        written = append_text(prefix, written, text + root_start, root_end - root_start);
        written = append_text(prefix, written, "))", outer_length ? 2 : 1);
        prefix[written] = 0;
        scope->prefix = prefix;
        scope->prefix_length = (uint32_t)written;
    }
    size_t position = root_close + 1;
    while (position < end && is_space(text[position]))
        position++;
    if (position + 2 < end && lower(text[position]) == 't' && lower(text[position + 1]) == 'o') {
        position += 2;
        while (position < end && is_space(text[position]))
            position++;
        if (position < end && text[position] == '(') {
            size_t limit_close = find_at_depth_zero(text, position + 1, end, BYTE_CLOSE);
            size_t limit_start = position + 1;
            size_t limit_end = limit_close;
            trim(text, &limit_start, &limit_end);
            if (limit_end > limit_start) {
                int selector_length = (int)(limit_end - limit_start);
                size_t outer_length = scope->limit ? scope->limit_length : 0;
                size_t length = outer_length + 26 + 2 * (size_t)selector_length;
                char *limit = arena_alloc(style->arena, length + 1);
                if (!limit)
                    return -1;
                size_t written = 0;
                if (outer_length)
                    written = append_text(limit, written, scope->limit, outer_length);
                written = append_text(limit, written, ":not(:where(", 12);
                written = append_text(limit, written, text + limit_start, (size_t)selector_length);
                written = append_text(limit, written, "), :where(", 10);
                written = append_text(limit, written, text + limit_start, (size_t)selector_length);
                written = append_text(limit, written, ") *)", 4);
                limit[written] = 0;
                scope->limit = limit;
                scope->limit_length = (uint32_t)written;
            }
        }
    }
    return 0;
}

static int parse_rule(CssStyle *style, const char *text, size_t prelude_start, size_t prelude_end, size_t block_start,
                      size_t block_end, uint32_t media, uint8_t origin, const CssScope *scope)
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
        size_t comma = find_at_depth_zero(text, position, prelude_end, BYTE_COMMA);
        size_t start = position;
        size_t end = comma;
        trim(text, &start, &end);
        SelectorList list;
        const char *selector = text + start;
        size_t selector_length = end - start;
        if (scope && end > start) {
            selector = scoped_selector(style, text, start, end, scope, &selector_length);
            if (!selector)
                return -1;
        }
        if (end == start || selector_parse(selector, selector_length, &list) != 0) {
            // One bad selector invalidates the whole rule (CSS Selectors 4, "invalid selector list").
            style->rule_count = first_rule;
            style->dropped_rules++;
            return 0;
        }
        uint32_t complex = append_complex(style, &list);
        if (complex == UINT32_MAX ||
            grow(style, (void **)&style->rules, &style->rule_capacity, style->rule_count + 1, sizeof *style->rules))
            return -1;
        CssRule *rule = &style->rules[style->rule_count++];
        rule->complex = complex;
        rule->specificity = style->complexes[complex].specificity;
        rule->first_declaration = first_declaration;
        rule->declaration_count = declaration_count;
        rule->media = media;
        rule->origin = origin;
        rule->pseudo_element = style->complexes[complex].pseudo_element;
        rule->sheet_id = style->parse_sheet_id;
        rule->order = 0;  // set below, once the rule is known to stay
        position = comma + 1;
    }
    for (uint32_t index = first_rule; index < style->rule_count; index++)
        style->rules[index].order = style->next_order++;
    return 0;
}

// ---- @supports (#125) -------------------------------------------------------------------------
//
// A declaration test is true when this engine knows the property, whatever the value (values
// are mostly read at cascade time: see "value grammar"); selector() is true; anything else
// (font-tech(), unknown functions) is false. Before, every condition but a leading "not" was
// taken as true, so Codex's icons (@supports (mask-image: none) { background-color:
// currentColor; mask-image: url(icon.svg) }) drew as solid squares: masks are not drawn here,
// and the fallback branch (@supports not (...mask-image...)) never applied.

static int supports_condition(const char *text, size_t start, size_t end, int depth);

static int supports_in_parens(const char *text, size_t start, size_t end, int depth)
{
    trim(text, &start, &end);
    if (end - start > 9 && contains_ignoring_case(text + start, 9, "selector("))
        return 1;
    if (end - start < 2 || text[start] != '(' || text[end - 1] != ')')
        return 0;
    size_t inner_start = start + 1;
    size_t inner_end = end - 1;
    trim(text, &inner_start, &inner_end);
    if (inner_start >= inner_end)
        return 0;
    size_t colon = find_at_depth_zero(text, inner_start, inner_end, BYTE_COLON);
    if (text[inner_start] == '(' || colon >= inner_end)
        return supports_condition(text, inner_start, inner_end, depth + 1);
    size_t name_end = colon;
    size_t name_start = inner_start;
    trim(text, &name_start, &name_end);
    return property_lookup(text + name_start, name_end - name_start, CSS_PROPERTY_COUNT) != CSS_UNKNOWN;
}

// "not X", or terms joined by "and" / "or" (CSS allows one kind per level without parentheses).
static int supports_condition(const char *text, size_t start, size_t end, int depth)
{
    trim(text, &start, &end);
    if (depth > 16 || start >= end)
        return 0;
    if (end - start > 3 && contains_ignoring_case(text + start, 3, "not") && (is_space(text[start + 3]) || text[start + 3] == '('))
        return !supports_in_parens(text, start + 3, end, depth + 1);
    int result = -1;
    int any = 0;
    size_t position = start;
    while (position < end) {
        while (position < end && is_space(text[position]))
            position++;
        if (position >= end)
            break;
        size_t term_start = position;
        while (position < end && !is_space(text[position]) && text[position] != '(')
            position++;
        if (position < end && text[position] == '(')
            position = find_at_depth_zero(text, position + 1, end, BYTE_CLOSE) + 1;
        if (position > end)
            position = end;
        size_t term_length = position - term_start;
        if (term_length == 3 && contains_ignoring_case(text + term_start, 3, "and"))
            continue;
        if (term_length == 2 && contains_ignoring_case(text + term_start, 2, "or")) {
            any = 1;
            continue;
        }
        int value = supports_in_parens(text, term_start, position, depth + 1);
        result = result < 0 ? value : any ? (result || value) : (result && value);
    }
    return result > 0;
}

static int parse_rules(CssStyle *style, const char *text, size_t start, size_t end, uint32_t media, uint8_t origin, int depth, const CssScope *scope)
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
        size_t stop = find_at_depth_zero(text, position, end, BYTE_BRACE | BYTE_SEMICOLON);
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
            int is_scope = name_length == 5 && contains_ignoring_case(text + name_start, 5, "scope");
            if (is_scope && depth < 16) {
                CssScope inner_scope;
                if (nested_scope(style, text, name_end, stop, scope, &inner_scope) != 0)
                    return -1;
                int scoped = inner_scope.prefix || inner_scope.limit;
                if (parse_rules(style, text, inner_start, close, media, origin, depth + 1, scoped ? &inner_scope : NULL) != 0)
                    return -1;
            }
            if ((is_media || is_supports || is_layer) && depth < 16) {
                uint32_t inner_media = media;
                size_t prelude_start = name_end;
                size_t prelude_end = stop;
                trim(text, &prelude_start, &prelude_end);
                if (is_media && prelude_end > prelude_start) {
                    if (grow(style, (void **)&style->media, &style->media_capacity, style->media_count + 1, sizeof *style->media))
                        return -1;
                    CssMedia *entry = &style->media[style->media_count];
                    entry->text = text + prelude_start;
                    entry->length = (uint32_t)(prelude_end - prelude_start);
                    entry->parent = media;
                    inner_media = style->media_count++;
                }
                // @supports: see supports_condition. @layer: contents apply, layer order is not
                // modelled.
                int skip = is_supports && !supports_condition(text, prelude_start, prelude_end, 0);
                if (!skip && parse_rules(style, text, inner_start, close, inner_media, origin, depth + 1, scope) != 0)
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
        if (parse_rule(style, text, position, stop, stop + 1, close, media, origin, scope) != 0)
            return -1;
        position = close + 1;
    }
    return 0;
}

int css_parse_sheet(CssStyle *style, const char *text, size_t length, uint8_t origin)
{
    char *copy = copy_without_comments(style->arena, text, length, NULL);
    if (!copy)
        return -1;
    return parse_rules(style, copy, 0, length, 0, origin, 0, NULL);
}

int css_parse_sheet_in_place(CssStyle *style, char *text, size_t length, uint8_t origin)
{
    copy_without_comments(style->arena, text, length, text);
    return parse_rules(style, text, 0, length, 0, origin, 0, NULL);
}

int css_parse_inline(CssStyle *style, const char *text, size_t length, uint32_t *first, uint32_t *count)
{
    *first = style->declaration_count;
    *count = 0;
    char *copy = copy_without_comments(style->arena, text, length, NULL);
    if (!copy)
        return -1;
    int status = parse_declarations(style, copy, 0, length);
    *count = style->declaration_count - *first;
    return status;
}
