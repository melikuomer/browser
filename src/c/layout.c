// Layout: DOM in, display list out. One pass, top to bottom, no layout tree: block
// elements move a vertical cursor, inline content fills line boxes inside the current
// block's left edge and width, and every finished line is written straight into the
// display list. Re-layout (rotation, milestone 3's DOM mutation) is a full pass.
//
// Default styles are the parts of the HTML spec's user-agent stylesheet that matter for
// text: block vs inline, heading sizes, paragraph and list margins (collapsing the way CSS
// vertical margins do), list indent and markers, blockquote and dd indent, monospace for
// pre/code, bold/italic/underline/strike, link colour. No CSS parsing: style attributes and
// <style> sheets are ignored, so text-align, floats and colours made by the page do not
// happen. The one style hook is script's element.style.display = 'none' (NODE_FLAG_DISPLAY_NONE).
//
// Simplifications, each chosen so nothing gets lost off screen rather than to match a
// browser pixel for pixel:
//   - A word wider than the whole line breaks between characters (CSS would overflow).
//   - Two inline pieces with no space between them ("<b>foo</b>bar") may break apart when
//     the line is full; CSS would move "foobar" as one word.
//   - Tables are rows of space-separated cells (tr is a block, td/th are inline).
//   - Line height is 1.2 x font size; the baseline sits 0.95 x size below the line top.
//     Real fonts differ by a pixel or two.
//   - sub/sup are smaller but not shifted; q gets no quote marks; text-align is ignored.
#include "layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_HEIGHT 1.2f
#define ASCENT 0.95f
#define DESCENT (LINE_HEIGHT - ASCENT)
#define BASE_FONT_SIZE 16.0f
#define BODY_MARGIN 8.0f
#define INDENT 40.0f
// Chrome renders generic monospace at 13px when the page asks for 16px.
#define MONOSPACE_SCALE 0.8125f
#define TEXT_COLOR 0xFF000000u
#define LINK_COLOR 0xFF0000EEu
#define BOX_TEXT_COLOR 0xFF555555u
#define BOX_BORDER_COLOR 0xFFAAAAAAu
#define RULE_COLOR 0xFF888888u
#define BOX_PADDING 4.0f
// Below this, an indented block stops getting narrower; at 512 nested lists it would
// otherwise be negative, and a line that cannot hold one character cannot make progress.
#define MINIMUM_LINE_WIDTH 32.0f

typedef struct Style {
    float font_size;
    uint32_t flags;    // TEXT_*
    uint32_t color;
    int preformatted;  // white-space: pre (no collapsing, no wrapping)
    uint32_t link;     // the <a href> this text is inside, or NODE_NONE
    uint32_t element;  // the element whose content this is (hit testing), NODE_NONE at the root
} Style;

typedef struct ListState {
    int ordered;
    int32_t counter;
    int depth;
} ListState;

// One piece of the line being built. Text bytes live in Layout.line_text.
typedef struct LineItem {
    int is_box;
    float x;  // from the line's left edge
    float width;
    float font_size;
    uint32_t flags;
    uint32_t color;
    uint32_t link;
    uint32_t node;  // Style.element of the text, or the box's own element
    size_t text_offset;
    size_t text_length;
} LineItem;

// Frame lifetime: everything it points to is in the caller's frame arena.
typedef struct Layout {
    const Document *document;
    const FontMetrics *metrics;
    Arena *frame;

    char *bytes;
    size_t length;
    size_t capacity;
    uint32_t item_count;
    int full;

    float cursor_y;
    // Vertical margins collapse: the largest margin met since the last content waits
    // here and only becomes space when a line or box actually lands below it.
    float pending_margin;
    float content_width;

    // The containing block of the line being built.
    float line_left;
    float line_width;
    float strut_size;  // the block's own font size: the minimum line height

    LineItem *items;
    uint32_t line_item_count;
    uint32_t line_item_capacity;
    char *line_text;
    size_t line_text_length;
    size_t line_text_capacity;
    float line_x;
    int pending_space;
    float pending_space_width;

    // A list item's marker waits for the item's first line.
    char marker[24];
    int marker_pending;
    float marker_right;
    float marker_size;
    uint32_t marker_flags;

    // Hit test mode (layout_hit_test): the same pass with output switched off, recording
    // what lies under one point. The deepest line item wins over any block box, and the
    // first block box to finish around the point is the deepest one (children finish
    // before their parents).
    int hit_testing;
    float hit_x;
    float hit_y;
    uint32_t hit_item;
    uint32_t hit_block;
} Layout;

// ---- output -------------------------------------------------------------------------

static int reserve(Layout *layout, size_t extra)
{
    if (layout->full || layout->hit_testing)
        return 0;
    if (layout->length + extra > DISPLAY_LIST_MAXIMUM_BYTES) {
        layout->full = 1;
        return 0;
    }
    if (layout->length + extra <= layout->capacity)
        return 1;
    size_t capacity = layout->capacity ? layout->capacity : 4096;
    while (capacity < layout->length + extra)
        capacity *= 2;
    char *grown = arena_resize(layout->frame, layout->bytes, capacity);
    if (!grown) {
        layout->full = 1;
        return 0;
    }
    layout->bytes = grown;
    layout->capacity = capacity;
    return 1;
}

static void put_u32(char *output, uint32_t value)
{
    output[0] = (char)(value & 0xFF);
    output[1] = (char)((value >> 8) & 0xFF);
    output[2] = (char)((value >> 16) & 0xFF);
    output[3] = (char)((value >> 24) & 0xFF);
}

static void put_f32(char *output, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    put_u32(output, bits);
}

static size_t padded(size_t length)
{
    return (length + 3) & ~(size_t)3;
}

static void emit_text(Layout *layout, float x, float baseline, float size, uint32_t flags, uint32_t color, const char *text,
                      size_t text_length)
{
    if (text_length == 0 || text_length > UINT32_MAX)
        return;
    size_t total = 28 + padded(text_length);
    if (!reserve(layout, total))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_TEXT);
    put_f32(output + 4, x);
    put_f32(output + 8, baseline);
    put_f32(output + 12, size);
    put_u32(output + 16, flags);
    put_u32(output + 20, color);
    put_u32(output + 24, (uint32_t)text_length);
    memcpy(output + 28, text, text_length);
    memset(output + 28 + text_length, 0, padded(text_length) - text_length);
    layout->length += total;
    layout->item_count++;
}

static void emit_rect(Layout *layout, float x, float y, float width, float height, uint32_t color, uint32_t flags)
{
    if (!reserve(layout, 28))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_RECT);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_f32(output + 12, width);
    put_f32(output + 16, height);
    put_u32(output + 20, color);
    put_u32(output + 24, flags);
    layout->length += 28;
    layout->item_count++;
}

static void emit_link(Layout *layout, float x, float y, float width, float height, uint32_t link)
{
    size_t href_length;
    const char *href = document_attribute(layout->document, link, "href", &href_length);
    if (!href)
        return;
    size_t total = 24 + padded(href_length);
    if (!reserve(layout, total))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_LINK);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_f32(output + 12, width);
    put_f32(output + 16, height);
    put_u32(output + 20, (uint32_t)href_length);
    memcpy(output + 24, href, href_length);
    memset(output + 24 + href_length, 0, padded(href_length) - href_length);
    layout->length += total;
    layout->item_count++;
}

// ---- measuring ----------------------------------------------------------------------

// One code point from UTF-8; invalid or truncated sequences decode as U+FFFD and consume
// one byte, so a bad byte costs one replacement character and never stalls the caller.
static size_t decode_utf8(const unsigned char *bytes, size_t length, uint32_t *code_point)
{
    unsigned char first = bytes[0];
    if (first < 0x80) {
        *code_point = first;
        return 1;
    }
    size_t needed;
    uint32_t value;
    uint32_t minimum;
    if ((first & 0xE0) == 0xC0) {
        needed = 2;
        value = first & 0x1F;
        minimum = 0x80;
    } else if ((first & 0xF0) == 0xE0) {
        needed = 3;
        value = first & 0x0F;
        minimum = 0x800;
    } else if ((first & 0xF8) == 0xF0) {
        needed = 4;
        value = first & 0x07;
        minimum = 0x10000;
    } else {
        *code_point = 0xFFFD;
        return 1;
    }
    if (needed > length) {
        *code_point = 0xFFFD;
        return 1;
    }
    for (size_t index = 1; index < needed; index++) {
        if ((bytes[index] & 0xC0) != 0x80) {
            *code_point = 0xFFFD;
            return 1;
        }
        value = (value << 6) | (bytes[index] & 0x3F);
    }
    if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        *code_point = 0xFFFD;
        return 1;
    }
    *code_point = value;
    return needed;
}

static int is_wide(uint32_t code_point)
{
    return (code_point >= 0x1100 && code_point <= 0x115F) || (code_point >= 0x2E80 && code_point <= 0xA4CF) ||
           (code_point >= 0xAC00 && code_point <= 0xD7A3) || (code_point >= 0xF900 && code_point <= 0xFAFF) ||
           (code_point >= 0xFE30 && code_point <= 0xFE4F) || (code_point >= 0xFF00 && code_point <= 0xFF60) ||
           (code_point >= 0xFFE0 && code_point <= 0xFFE6) || (code_point >= 0x1F300 && code_point <= 0x1FAFF) ||
           (code_point >= 0x20000 && code_point <= 0x3FFFD);
}

static int font_face(uint32_t flags)
{
    int face = (flags & TEXT_BOLD) ? FONT_FACE_BOLD : FONT_FACE_REGULAR;
    if (flags & TEXT_MONOSPACE)
        face += FONT_FACE_MONOSPACE;
    return face;
}

static float code_point_advance(const FontMetrics *metrics, int face, uint32_t code_point)
{
    if (code_point < FONT_TABLE_SIZE)
        return metrics->advance[face][code_point];
    if (is_wide(code_point))
        return metrics->wide_advance;
    return metrics->fallback_advance[face];
}

static float measure(const Layout *layout, uint32_t flags, float size, const char *text, size_t length)
{
    int face = font_face(flags);
    float total = 0;
    size_t position = 0;
    while (position < length) {
        uint32_t code_point;
        position += decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        total += code_point_advance(layout->metrics, face, code_point);
    }
    return total * size;
}

// ---- lines --------------------------------------------------------------------------

static void apply_pending_margin(Layout *layout)
{
    layout->cursor_y += layout->pending_margin;
    layout->pending_margin = 0;
}

static void collapse_margin(Layout *layout, float margin)
{
    if (margin > layout->pending_margin)
        layout->pending_margin = margin;
}

static void note_width(Layout *layout, float right)
{
    if (right > layout->content_width)
        layout->content_width = right;
}

// Writes the finished line to the display list and moves the cursor below it.
static void finish_line(Layout *layout)
{
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        return;
    apply_pending_margin(layout);
    float ascent = layout->strut_size * ASCENT;
    float descent = layout->strut_size * DESCENT;
    for (uint32_t index = 0; index < layout->line_item_count; index++) {
        const LineItem *item = &layout->items[index];
        if (item->font_size * ASCENT > ascent)
            ascent = item->font_size * ASCENT;
        if (item->font_size * DESCENT > descent)
            descent = item->font_size * DESCENT;
    }
    float top = layout->cursor_y;
    float baseline = top + ascent;
    float height = ascent + descent;
    if (layout->marker_pending) {
        // Outside the item's box, ending a space's width before its content.
        char marker_with_space[32];
        snprintf(marker_with_space, sizeof marker_with_space, "%s ", layout->marker);
        float marker_width = measure(layout, layout->marker_flags, layout->marker_size, marker_with_space, strlen(marker_with_space));
        emit_text(layout, layout->marker_right - marker_width, baseline, layout->marker_size, layout->marker_flags, TEXT_COLOR,
                  layout->marker, strlen(layout->marker));
        layout->marker_pending = 0;
    }
    for (uint32_t index = 0; index < layout->line_item_count; index++) {
        const LineItem *item = &layout->items[index];
        float x = layout->line_left + item->x;
        const char *text = layout->line_text + item->text_offset;
        if (item->is_box) {
            float box_top = baseline - item->font_size * ASCENT;
            float box_height = item->font_size * LINE_HEIGHT;
            emit_rect(layout, x, box_top, item->width, box_height, BOX_BORDER_COLOR, RECT_OUTLINE);
            emit_text(layout, x + BOX_PADDING, baseline, item->font_size, item->flags, item->color, text, item->text_length);
        } else {
            emit_text(layout, x, baseline, item->font_size, item->flags, item->color, text, item->text_length);
        }
        if (item->link != NODE_NONE)
            emit_link(layout, x, top, item->width, height, item->link);
        if (layout->hit_testing && layout->hit_x >= x && layout->hit_x < x + item->width && layout->hit_y >= top &&
            layout->hit_y < top + height)
            layout->hit_item = item->node;
    }
    note_width(layout, layout->line_left + layout->line_x);
    layout->cursor_y = top + height;
    layout->line_item_count = 0;
    layout->line_text_length = 0;
    layout->line_x = 0;
}

static int store_line_text(Layout *layout, const char *text, size_t length)
{
    if (layout->line_text_length + length > layout->line_text_capacity) {
        size_t capacity = layout->line_text_capacity ? layout->line_text_capacity : 1024;
        while (capacity < layout->line_text_length + length)
            capacity *= 2;
        char *grown = arena_resize(layout->frame, layout->line_text, capacity);
        if (!grown)
            return 0;
        layout->line_text = grown;
        layout->line_text_capacity = capacity;
    }
    memcpy(layout->line_text + layout->line_text_length, text, length);
    layout->line_text_length += length;
    return 1;
}

static LineItem *new_line_item(Layout *layout)
{
    if (layout->line_item_count == layout->line_item_capacity) {
        uint32_t capacity = layout->line_item_capacity ? layout->line_item_capacity * 2 : 64;
        LineItem *grown = arena_resize(layout->frame, layout->items, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        layout->items = grown;
        layout->line_item_capacity = capacity;
    }
    LineItem *item = &layout->items[layout->line_item_count];
    layout->line_item_count++;
    return item;
}

// Puts text on the current line at line_x + space_before. Extends the last item when the
// style matches, so a paragraph line is one display item, not one per word.
static void add_text(Layout *layout, const Style *style, const char *text, size_t length, float width, float space_before)
{
    LineItem *last = layout->line_item_count ? &layout->items[layout->line_item_count - 1] : NULL;
    int extend = last && !last->is_box && last->font_size == style->font_size && last->flags == style->flags &&
                 last->color == style->color && last->link == style->link &&
                 last->text_offset + last->text_length == layout->line_text_length &&
                 (!layout->hit_testing || last->node == style->element);
    if (extend) {
        if (space_before > 0) {
            if (!store_line_text(layout, " ", 1))
                return;
            last->text_length++;
        }
        if (!store_line_text(layout, text, length))
            return;
        last->text_length += length;
        last->width += space_before + width;
        layout->line_x += space_before + width;
        return;
    }
    size_t offset = layout->line_text_length;
    if (!store_line_text(layout, text, length))
        return;
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    item->is_box = 0;
    item->x = layout->line_x + space_before;
    item->width = width;
    item->font_size = style->font_size;
    item->flags = style->flags;
    item->color = style->color;
    item->link = style->link;
    item->node = style->element;
    item->text_offset = offset;
    item->text_length = length;
    layout->line_x += space_before + width;
}

static void place_word(Layout *layout, const Style *style, const char *word, size_t length)
{
    float width = measure(layout, style->flags, style->font_size, word, length);
    if (layout->line_item_count > 0) {
        float space = layout->pending_space ? layout->pending_space_width : 0;
        if (layout->line_x + space + width <= layout->line_width) {
            add_text(layout, style, word, length, width, space);
            layout->pending_space = 0;
            return;
        }
        finish_line(layout);
    }
    layout->pending_space = 0;
    if (width <= layout->line_width) {
        add_text(layout, style, word, length, width, 0);
        return;
    }
    // Wider than the whole line: as many characters per line as fit, at least one.
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        float used = 0;
        while (end < length) {
            uint32_t code_point;
            size_t step = decode_utf8((const unsigned char *)word + end, length - end, &code_point);
            float advance = measure(layout, style->flags, style->font_size, word + end, step);
            if (end > start && used + advance > layout->line_width)
                break;
            used += advance;
            end += step;
        }
        add_text(layout, style, word + start, end - start, used, 0);
        start = end;
        if (start < length)
            finish_line(layout);
    }
}

static int is_collapsible_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f' || character == '\r';
}

static void line_break(Layout *layout, const Style *style)
{
    if (layout->line_item_count == 0) {
        // An empty line still takes a line's height ("a<br><br>b").
        apply_pending_margin(layout);
        float size = style->font_size > layout->strut_size ? style->font_size : layout->strut_size;
        layout->cursor_y += size * LINE_HEIGHT;
        layout->pending_space = 0;
        return;
    }
    finish_line(layout);
}

static void feed_preformatted(Layout *layout, const Style *style, const char *text, size_t length)
{
    size_t start = 0;
    while (start <= length) {
        size_t end = start;
        while (end < length && text[end] != '\n' && text[end] != '\t')
            end++;
        if (end > start) {
            float width = measure(layout, style->flags, style->font_size, text + start, end - start);
            add_text(layout, style, text + start, end - start, width, 0);
        }
        if (end >= length)
            break;
        if (text[end] == '\n') {
            line_break(layout, style);
        } else {
            // Tab stops every 8 spaces of the current font.
            float space = measure(layout, style->flags, style->font_size, " ", 1);
            float stop = space * 8;
            float next = stop > 0 ? ((float)(int)(layout->line_x / stop) + 1) * stop : layout->line_x;
            int spaces = space > 0 ? (int)((next - layout->line_x) / space + 0.5f) : 1;
            if (spaces < 1)
                spaces = 1;
            for (int index = 0; index < spaces; index++)
                add_text(layout, style, " ", 1, space, 0);
        }
        start = end + 1;
    }
}

static void feed_text(Layout *layout, const Style *style, const char *text, size_t length)
{
    if (style->preformatted) {
        feed_preformatted(layout, style, text, length);
        return;
    }
    size_t position = 0;
    while (position < length) {
        if (is_collapsible_space(text[position])) {
            if (layout->line_item_count > 0 && !layout->pending_space) {
                layout->pending_space = 1;
                layout->pending_space_width = measure(layout, style->flags, style->font_size, " ", 1);
            }
            position++;
            continue;
        }
        size_t end = position;
        while (end < length && !is_collapsible_space(text[end]))
            end++;
        place_word(layout, style, text + position, end - position);
        position = end;
    }
}

// An inline box with a label: <img> as its alt text, form controls as their value.
static void add_box(Layout *layout, const Style *style, const char *label, size_t length, uint32_t link)
{
    Style box_style = *style;
    box_style.color = BOX_TEXT_COLOR;
    box_style.flags &= ~(uint32_t)TEXT_UNDERLINE;
    float width = measure(layout, box_style.flags, box_style.font_size, label, length) + 2 * BOX_PADDING;
    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + width > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    size_t offset = layout->line_text_length;
    if (!store_line_text(layout, label, length))
        return;
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    item->is_box = 1;
    item->x = layout->line_x + space;
    item->width = width;
    item->font_size = box_style.font_size;
    item->flags = box_style.flags;
    item->color = box_style.color;
    item->link = link;
    item->node = style->element;
    item->text_offset = offset;
    item->text_length = length;
    layout->line_x += space + width;
}

// ---- default styles -----------------------------------------------------------------

typedef enum Display {
    DISPLAY_INLINE,
    DISPLAY_BLOCK,
    DISPLAY_NONE,
} Display;

static Display tag_display(TagId tag)
{
    switch (tag) {
    case TAG_HEAD: case TAG_SCRIPT: case TAG_STYLE: case TAG_TEMPLATE: case TAG_TITLE: case TAG_META: case TAG_LINK:
    case TAG_BASE: case TAG_NOSCRIPT: case TAG_NOEMBED: case TAG_NOFRAMES: case TAG_PARAM: case TAG_SOURCE:
    case TAG_TRACK: case TAG_AREA: case TAG_RP: case TAG_IFRAME: case TAG_OBJECT: case TAG_EMBED: case TAG_VIDEO:
    case TAG_AUDIO: case TAG_CANVAS: case TAG_SVG: case TAG_DIALOG: case TAG_FRAMESET: case TAG_COL:
    case TAG_COLGROUP: case TAG_OPTION: case TAG_OPTGROUP:
        return DISPLAY_NONE;
    case TAG_HTML: case TAG_BODY: case TAG_ADDRESS: case TAG_ARTICLE: case TAG_ASIDE: case TAG_BLOCKQUOTE:
    case TAG_CENTER: case TAG_DD: case TAG_DETAILS: case TAG_DIR: case TAG_DIV: case TAG_DL: case TAG_DT:
    case TAG_FIELDSET: case TAG_FIGCAPTION: case TAG_FIGURE: case TAG_FOOTER: case TAG_FORM: case TAG_H1:
    case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: case TAG_HEADER: case TAG_HGROUP:
    case TAG_HR: case TAG_LEGEND: case TAG_LI: case TAG_LISTING: case TAG_MAIN: case TAG_MENU: case TAG_NAV:
    case TAG_OL: case TAG_P: case TAG_PLAINTEXT: case TAG_PRE: case TAG_SEARCH: case TAG_SECTION:
    case TAG_SUMMARY: case TAG_UL: case TAG_XMP: case TAG_TABLE: case TAG_CAPTION: case TAG_TBODY:
    case TAG_THEAD: case TAG_TFOOT: case TAG_TR:
        return DISPLAY_BLOCK;
    default:
        return DISPLAY_INLINE;
    }
}

// Vertical margin in em of the element's own font size (the UA stylesheet's values).
static float tag_vertical_margin(TagId tag, int nested_list)
{
    switch (tag) {
    case TAG_H1: return 0.67f;
    case TAG_H2: return 0.83f;
    case TAG_H3: return 1.0f;
    case TAG_H4: return 1.33f;
    case TAG_H5: return 1.67f;
    case TAG_H6: return 2.33f;
    case TAG_P: case TAG_DL: case TAG_BLOCKQUOTE: case TAG_FIGURE: case TAG_PRE: case TAG_LISTING:
    case TAG_XMP: case TAG_PLAINTEXT:
        return 1.0f;
    case TAG_UL: case TAG_OL: case TAG_MENU: case TAG_DIR:
        // "ul ul, ol ul, ..." { margin: 0 } in the UA sheet: nested lists sit tight.
        return nested_list ? 0.0f : 1.0f;
    case TAG_HR:
        return 0.5f;
    default:
        return 0.0f;
    }
}

static float heading_scale(TagId tag)
{
    switch (tag) {
    case TAG_H1: return 2.0f;
    case TAG_H2: return 1.5f;
    case TAG_H3: return 1.17f;
    case TAG_H4: return 1.0f;
    case TAG_H5: return 0.83f;
    case TAG_H6: return 0.67f;
    default: return 1.0f;
    }
}

static Style element_style(const Layout *layout, uint32_t node, TagId tag, const Style *parent)
{
    Style style = *parent;
    if (tag >= TAG_H1 && tag <= TAG_H6) {
        style.font_size = parent->font_size * heading_scale(tag);
        style.flags |= TEXT_BOLD;
    }
    switch (tag) {
    case TAG_B: case TAG_STRONG: case TAG_TH: case TAG_DT: case TAG_SUMMARY: case TAG_LEGEND:
        style.flags |= TEXT_BOLD;
        break;
    case TAG_I: case TAG_EM: case TAG_CITE: case TAG_VAR: case TAG_DFN: case TAG_ADDRESS:
        style.flags |= TEXT_ITALIC;
        break;
    case TAG_U: case TAG_INS:
        style.flags |= TEXT_UNDERLINE;
        break;
    case TAG_S: case TAG_STRIKE: case TAG_DEL:
        style.flags |= TEXT_STRIKE;
        break;
    case TAG_SMALL: case TAG_SUB: case TAG_SUP:
        style.font_size = parent->font_size * 0.83f;
        break;
    case TAG_BIG:
        style.font_size = parent->font_size * 1.2f;
        break;
    case TAG_CODE: case TAG_KBD: case TAG_SAMP: case TAG_TT: case TAG_PRE: case TAG_LISTING: case TAG_XMP:
    case TAG_PLAINTEXT:
        // Only the outermost monospace element shrinks; <code> inside <pre> stays put.
        if (!(parent->flags & TEXT_MONOSPACE))
            style.font_size = parent->font_size * MONOSPACE_SCALE;
        style.flags |= TEXT_MONOSPACE;
        if (tag == TAG_PRE || tag == TAG_LISTING || tag == TAG_XMP || tag == TAG_PLAINTEXT)
            style.preformatted = 1;
        break;
    case TAG_A:
        if (document_has_attribute(layout->document, node, "href")) {
            style.link = node;
            style.flags |= TEXT_UNDERLINE;
            style.color = LINK_COLOR;
        }
        break;
    default:
        break;
    }
    return style;
}

// ---- tree walk ----------------------------------------------------------------------

static void layout_node(Layout *layout, uint32_t node, const Style *parent_style, ListState *list);

static void layout_children(Layout *layout, uint32_t node, const Style *style, ListState *list)
{
    for (uint32_t child = layout->document->nodes[node].first_child; child != NODE_NONE; child = layout->document->nodes[child].next_sibling)
        layout_node(layout, child, style, list);
}

static void list_marker(const ListState *list, char *output, size_t size)
{
    if (list && list->ordered) {
        snprintf(output, size, "%d.", (int)list->counter);
        return;
    }
    int depth = list ? list->depth : 1;
    // Disc, circle, square: the UA sheet's bullets by nesting level.
    const char *bullet = depth <= 1 ? "\xE2\x80\xA2" : (depth == 2 ? "\xE2\x97\xA6" : "\xE2\x96\xAA");
    snprintf(output, size, "%s", bullet);
}

// The label a form control or image shows in its box. Returns 0 when it shows nothing.
static int box_label(const Layout *layout, uint32_t node, TagId tag, const char **label, size_t *length)
{
    const Document *document = layout->document;
    if (tag == TAG_IMG) {
        *label = document_attribute(document, node, "alt", length);
        if (*label)
            return *length > 0;  // alt="" means decorative: nothing at all
        *label = "image";
        *length = 5;
        return 1;
    }
    size_t type_length;
    const char *type = document_attribute(document, node, "type", &type_length);
    if (type && type_length == 6 && memcmp(type, "hidden", 6) == 0)
        return 0;
    *label = document_attribute(document, node, "value", length);
    if (!*label || *length == 0)
        *label = document_attribute(document, node, "placeholder", length);
    if (!*label || *length == 0) {
        *label = " ";
        *length = 1;
    }
    return 1;
}

static void layout_block(Layout *layout, uint32_t node, TagId tag, const Style *style, ListState *list)
{
    const Document *document = layout->document;
    finish_line(layout);
    int in_list = list != NULL && list->depth > 0;
    collapse_margin(layout, tag_vertical_margin(tag, in_list) * style->font_size);

    float saved_left = layout->line_left;
    float saved_width = layout->line_width;
    float saved_strut = layout->strut_size;
    float indent_left = 0;
    float indent_right = 0;
    if (tag == TAG_BODY) {
        indent_left = BODY_MARGIN;
        indent_right = BODY_MARGIN;
        collapse_margin(layout, BODY_MARGIN);
    } else if (tag == TAG_BLOCKQUOTE || tag == TAG_FIGURE) {
        indent_left = INDENT;
        indent_right = INDENT;
    } else if (tag == TAG_DD || tag == TAG_UL || tag == TAG_OL || tag == TAG_MENU || tag == TAG_DIR) {
        indent_left = INDENT;
    }
    layout->line_left = saved_left + indent_left;
    layout->line_width = saved_width - indent_left - indent_right;
    if (layout->line_width < MINIMUM_LINE_WIDTH)
        layout->line_width = MINIMUM_LINE_WIDTH;
    layout->strut_size = style->font_size;
    // Where the block's box starts: its top margin is still pending at this point.
    float block_top = layout->cursor_y + layout->pending_margin;

    if (tag == TAG_HR) {
        apply_pending_margin(layout);
        emit_rect(layout, layout->line_left, layout->cursor_y, layout->line_width, 1, RULE_COLOR, RECT_FILL);
        note_width(layout, layout->line_left + layout->line_width);
        layout->cursor_y += 2;
    } else if (tag == TAG_UL || tag == TAG_OL || tag == TAG_MENU || tag == TAG_DIR) {
        ListState inner;
        inner.ordered = tag == TAG_OL;
        inner.counter = 1;
        inner.depth = (list ? list->depth : 0) + 1;
        size_t start_length;
        const char *start = document_attribute(document, node, "start", &start_length);
        if (start && start_length > 0 && start_length < 11) {
            char digits[12];
            memcpy(digits, start, start_length);
            digits[start_length] = 0;
            inner.counter = (int32_t)strtol(digits, NULL, 10);
        }
        layout_children(layout, node, style, &inner);
    } else if (tag == TAG_LI) {
        list_marker(list, layout->marker, sizeof layout->marker);
        layout->marker_pending = 1;
        layout->marker_right = layout->line_left;
        layout->marker_size = style->font_size;
        layout->marker_flags = style->flags & (TEXT_BOLD | TEXT_MONOSPACE);
        if (list && list->counter < INT32_MAX)
            list->counter++;
        // The item's own content is not a nested list level; lists inside it are.
        ListState item_list = list ? *list : (ListState){0, 1, 0};
        layout_children(layout, node, style, &item_list);
        finish_line(layout);
        // An empty item shows no marker rather than leaving one to land on later text.
        layout->marker_pending = 0;
    } else {
        layout_children(layout, node, style, list);
    }

    finish_line(layout);
    if (layout->hit_testing && layout->hit_block == NODE_NONE && layout->hit_y >= block_top && layout->hit_y < layout->cursor_y &&
        layout->hit_x >= saved_left && layout->hit_x < saved_left + saved_width)
        layout->hit_block = node;
    collapse_margin(layout, tag_vertical_margin(tag, in_list) * style->font_size);
    if (tag == TAG_BODY)
        collapse_margin(layout, BODY_MARGIN);
    layout->line_left = saved_left;
    layout->line_width = saved_width;
    layout->strut_size = saved_strut;
}

static void layout_node(Layout *layout, uint32_t node, const Style *parent_style, ListState *list)
{
    const Document *document = layout->document;
    const Node *current = &document->nodes[node];
    if (current->kind == NODE_TEXT) {
        feed_text(layout, parent_style, document->strings + current->data_offset, current->data_length);
        return;
    }
    if (current->kind != NODE_ELEMENT)
        return;
    TagId tag = (TagId)current->tag;
    Display display = tag_display(tag);
    if (display == DISPLAY_NONE || (current->flags & NODE_FLAG_DISPLAY_NONE) || document_has_attribute(document, node, "hidden"))
        return;
    Style style = element_style(layout, node, tag, parent_style);
    style.element = node;
    if (tag == TAG_BR) {
        line_break(layout, &style);
        return;
    }
    if (tag == TAG_IMG || tag == TAG_INPUT) {
        const char *label;
        size_t label_length;
        if (box_label(layout, node, tag, &label, &label_length))
            add_box(layout, &style, label, label_length, style.link);
        return;
    }
    if (tag == TAG_TEXTAREA || tag == TAG_SELECT) {
        // Shown as a box with a fixed label; no form controls until there is input.
        const char *label = tag == TAG_SELECT ? "select" : "text";
        add_box(layout, &style, label, strlen(label), style.link);
        return;
    }
    if (display == DISPLAY_BLOCK) {
        layout_block(layout, node, tag, &style, list);
        return;
    }
    if ((tag == TAG_TD || tag == TAG_TH) && layout->line_item_count > 0) {
        // Cells on one row are kept apart by a space.
        layout->pending_space = 1;
        layout->pending_space_width = measure(layout, style.flags, style.font_size, " ", 1);
    }
    layout_children(layout, node, &style, list);
}

static void layout_begin(Layout *layout, const Document *document, const FontMetrics *metrics, float width, Arena *frame)
{
    memset(layout, 0, sizeof *layout);
    layout->document = document;
    layout->metrics = metrics;
    layout->frame = frame;
    layout->line_width = width > MINIMUM_LINE_WIDTH ? width : MINIMUM_LINE_WIDTH;
    layout->strut_size = BASE_FONT_SIZE;
    layout->hit_item = NODE_NONE;
    layout->hit_block = NODE_NONE;
}

static void layout_run(Layout *layout)
{
    Style root;
    root.font_size = BASE_FONT_SIZE;
    root.flags = 0;
    root.color = TEXT_COLOR;
    root.preformatted = 0;
    root.link = NODE_NONE;
    root.element = NODE_NONE;
    layout_children(layout, DOCUMENT_NODE_INDEX, &root, NULL);
    finish_line(layout);
}

char *layout_document(const Document *document, const FontMetrics *metrics, float width, Arena *frame, size_t *length)
{
    *length = 0;
    Layout layout;
    layout_begin(&layout, document, metrics, width, frame);
    if (!reserve(&layout, 16))
        return NULL;
    layout.length = 16;
    layout_run(&layout);
    float height = layout.cursor_y + layout.pending_margin;
    // reserve() never shrinks below the header, so the first 16 bytes are always ours.
    put_u32(layout.bytes, DISPLAY_LIST_MAGIC);
    put_u32(layout.bytes + 4, layout.item_count);
    put_f32(layout.bytes + 8, layout.content_width);
    put_f32(layout.bytes + 12, height);
    // The scratch goes back to the frame arena's free lists for the next call; the list
    // itself stays until the caller resets the arena.
    arena_release(frame, layout.items);
    arena_release(frame, layout.line_text);
    *length = layout.length;
    return layout.bytes;
}

uint32_t layout_hit_test(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float x, float y)
{
    Layout layout;
    layout_begin(&layout, document, metrics, width, frame);
    layout.hit_testing = 1;
    layout.hit_x = x;
    layout.hit_y = y;
    layout_run(&layout);
    arena_release(frame, layout.items);
    arena_release(frame, layout.line_text);
    return layout.hit_item != NODE_NONE ? layout.hit_item : layout.hit_block;
}
