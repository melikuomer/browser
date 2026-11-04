// The sources (#104): every view of the core's own state, as rows. Each function below walks
// one structure into rows through a RowSink; the one table (table.c) draws them, as an about:X
// tab or as a panel. They were the about: pages of #84 and #103, each its own HTML; the rows
// say what those pages said.
//
// Only looking, the #84 rules: a source reads what it shows and never writes to it. Geometry
// comes from a layout pass of the inspected document into context->scratch at the width the
// tab was last laid out at, so style_compute finds nothing stale and the tab's next layout draws
// exactly what it drew before (tests/test_about.c compares the bytes). That pass is the costly
// part of tab.layout and tab.displaylist: as panels they lay the page out again at every
// refresh (into scratch, never the tab's own list).
//
// A row's text is shown, never parsed: the HTML writer escapes every byte, and a panel draws
// it as text.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "browser_internal.h"
#include "error_log.h"
#include "file_io.h"
#include "media_player.h"
#include "os.h"
#include "panels.h"
#include "quickjs.h"
#include "script_cache.h"
#include "style.h"
#include "timing.h"

#define SCRIPT_CACHE_ROWS 500
// tab.dom and tab.layout open this many levels by default; deeper rows wait for a click (a
// panel) or a tap on their <details> (a page).
#define DOM_OPEN_DEPTH 2

// A line built from pieces before it becomes a row's name or value.
typedef struct Text {
    char bytes[1024];
    size_t length;
} Text;

static void text_add(Text *text, const char *piece, size_t length)
{
    size_t room = sizeof text->bytes - 1 - text->length;
    if (length > room)
        length = room;
    memcpy(text->bytes + text->length, piece, length);
    text->length += length;
    text->bytes[text->length] = 0;
}

static void text_put(Text *text, const char *piece)
{
    text_add(text, piece, strlen(piece));
}

static void text_format(Text *text, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void text_format(Text *text, const char *format, ...)
{
    char buffer[512];
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(buffer, sizeof buffer, format, arguments);
    va_end(arguments);
    if (written > 0)
        text_add(text, buffer, (size_t)written < sizeof buffer ? (size_t)written : sizeof buffer - 1);
}

static void text_size(Text *text, uint64_t bytes)
{
    if (bytes < 1024)
        text_format(text, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024)
        text_format(text, "%.1f KB", (double)bytes / 1024.0);
    else
        text_format(text, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

static const char *size_text(Text *text, uint64_t bytes)
{
    text->length = 0;
    text->bytes[0] = 0;
    text_size(text, bytes);
    return text->bytes;
}

static void text_color(Text *text, uint32_t argb)
{
    uint32_t alpha = argb >> 24;
    uint32_t red = (argb >> 16) & 0xFF;
    uint32_t green = (argb >> 8) & 0xFF;
    uint32_t blue = argb & 0xFF;
    if (alpha == 0)
        text_put(text, "transparent");
    else if (alpha == 255)
        text_format(text, "#%02x%02x%02x", red, green, blue);
    else
        text_format(text, "rgba(%u,%u,%u,%.2f)", red, green, blue, alpha / 255.0);
}

static void text_length(Text *text, const Length *length)
{
    if (length->kind == LENGTH_AUTO)
        text_put(text, "auto");
    else if (length->kind == LENGTH_NONE)
        text_put(text, "none");
    else if (length->percent != 0 && length->px != 0)
        text_format(text, "%gpx+%g%%", length->px, length->percent);
    else if (length->percent != 0)
        text_format(text, "%g%%", length->percent);
    else
        text_format(text, "%g", length->px);
}

// margin/padding/inset as "m 8" when all four sides agree, "m 0 8 0 8" otherwise; nothing
// when all are zero.
static void text_sides(Text *text, const char *label, const Length sides[4])
{
    int all_zero = 1;
    int all_same = 1;
    for (int side = 0; side < 4; side++) {
        if (sides[side].kind != LENGTH_FIXED || sides[side].px != 0 || sides[side].percent != 0)
            all_zero = 0;
        if (sides[side].kind != sides[0].kind || sides[side].px != sides[0].px || sides[side].percent != sides[0].percent)
            all_same = 0;
    }
    if (all_zero)
        return;
    text_put(text, " \xC2\xB7 ");
    text_put(text, label);
    for (int side = 0; side < (all_same ? 1 : 4); side++) {
        text_put(text, " ");
        text_length(text, &sides[side]);
    }
}

// The computed style an element got, as one compact line: what differs from the initial
// values, plus display, font size and colour always.
static void text_style(Text *text, const Document *document, uint32_t node)
{
    const ComputedStyle *style = style_of(document, node);
    if (!style) {
        text_put(text, "no computed style (never laid out)");
        return;
    }
    static const char *const positions[] = {"static", "relative", "absolute", "fixed", "sticky"};
    static const char *const overflows[] = {"visible", "hidden", "auto", "scroll", "clip"};
    static const char *const directions[] = {"row", "row-reverse", "column", "column-reverse"};
    text_put(text, layout_display_name(document, node));
    if (style->position != POSITION_STATIC && style->position < 5)
        text_format(text, " \xC2\xB7 %s", positions[style->position]);
    if (style->float_side)
        text_format(text, " \xC2\xB7 float %s", style->float_side == 1 ? "left" : "right");
    text_format(text, " \xC2\xB7 %.4gpx", style->font_size);
    if (style->font_weight != 400)
        text_format(text, " %u", style->font_weight);
    if (style->italic)
        text_put(text, " italic");
    text_put(text, " \xC2\xB7 ");
    text_color(text, style->color);
    if (style->background_color >> 24) {
        text_put(text, " on ");
        text_color(text, style->background_color);
    }
    if (style->width.kind != LENGTH_AUTO) {
        text_put(text, " \xC2\xB7 w ");
        text_length(text, &style->width);
    }
    if (style->height.kind != LENGTH_AUTO) {
        text_put(text, " \xC2\xB7 h ");
        text_length(text, &style->height);
    }
    text_sides(text, "m", style->margin);
    text_sides(text, "p", style->padding);
    if (style->border_width[0] || style->border_width[1] || style->border_width[2] || style->border_width[3])
        text_format(text, " \xC2\xB7 border %g %g %g %g", style->border_width[0], style->border_width[1], style->border_width[2],
                    style->border_width[3]);
    if (style->position != POSITION_STATIC)
        text_sides(text, "inset", style->inset);
    if ((style->overflow_x || style->overflow_y) && style->overflow_x < 5 && style->overflow_y < 5)
        text_format(text, " \xC2\xB7 overflow %s %s", overflows[style->overflow_x], overflows[style->overflow_y]);
    if (style->display == STYLE_DISPLAY_FLEX || style->display == STYLE_DISPLAY_INLINE_FLEX)
        text_format(text, " \xC2\xB7 %s%s", style->flex_direction < 4 ? directions[style->flex_direction] : "?", style->flex_wrap ? " wrap" : "");
    if (style->flex_grow != 0 || style->flex_shrink != 1)
        text_format(text, " \xC2\xB7 flex %g %g", style->flex_grow, style->flex_shrink);
    if (!style->z_index_auto)
        text_format(text, " \xC2\xB7 z %d", style->z_index);
    if (style->opacity < 1)
        text_format(text, " \xC2\xB7 opacity %g", style->opacity);
    if (!style->visible)
        text_put(text, " \xC2\xB7 hidden");
}

// "<div#main.a.b>", the way a selector would name it, cut to fit a row.
static void text_tag(Text *text, const Document *document, uint32_t node)
{
    size_t name_length = 0;
    const char *name = document_element_name(document, node, &name_length);
    text_put(text, "<");
    text_add(text, name, name_length < 40 ? name_length : 40);
    size_t length = 0;
    const char *id = document_attribute(document, node, "id", &length);
    if (id && length) {
        text_put(text, "#");
        text_add(text, id, length < 40 ? length : 40);
    }
    const char *classes = document_attribute(document, node, "class", &length);
    size_t written = 0;
    for (size_t at = 0; classes && at < length && written < 60;) {
        while (at < length && (unsigned char)classes[at] <= 0x20)
            at++;
        size_t end = at;
        while (end < length && (unsigned char)classes[end] > 0x20)
            end++;
        if (end > at) {
            text_put(text, ".");
            text_add(text, classes + at, end - at < 40 ? end - at : 40);
            written += end - at;
        }
        at = end;
    }
    text_put(text, ">");
}

static float inspected_width(Browser *browser, BrowserTab *inspected)
{
    return inspected->display_width > 0 ? inspected->display_width : browser_layout_width(browser, inspected);
}

static void link_last(RowSink *sink, const char *format, uint32_t first, uint32_t second)
{
    Row *row = row_last(sink);
    if (row)
        row->link = row_format(sink, format, first, second);
}

// ---- tab.dom ---------------------------------------------------------------------------------------

typedef struct DomWalk {
    RowSink *sink;
    const Document *document;
    uint32_t tab;
    uint32_t root;
    uint32_t whitespace;  // whitespace-only text nodes, not shown
} DomWalk;

static void dom_walk(DomWalk *walk, uint32_t node, uint32_t depth)
{
    const Document *document = walk->document;
    RowSink *sink = walk->sink;
    const Node *item = &document->nodes[node];
    if (item->kind == NODE_TEXT || item->kind == NODE_CDATA_SECTION) {
        const char *text = document->strings + item->data_offset;
        int blank = 1;
        for (size_t index = 0; index < item->data_length && blank; index++)
            blank = (unsigned char)text[index] <= 0x20;
        if (blank) {
            walk->whitespace++;
            return;
        }
        row_leaf_named(sink, ROW_CODE, 0, "", "\"%.*s\"", (int)(item->data_length < 100 ? item->data_length : 100), text);
        return;
    }
    if (item->kind == NODE_COMMENT || item->kind == NODE_DOCTYPE || item->kind == NODE_PROCESSING_INSTRUCTION) {
        int doctype = item->kind == NODE_DOCTYPE;
        row_leaf_named(sink, ROW_CODE, 0, "", doctype ? "<!DOCTYPE %.*s>" : "<!-- %.*s -->",
                       (int)(item->data_length < 80 ? item->data_length : 80), document->strings + item->data_offset);
        return;
    }
    int element = item->kind == NODE_ELEMENT;
    uint32_t shadow = element && (item->flags & NODE_FLAG_SHADOW_HOST) ? document_shadow_root(document, node) : NODE_NONE;
    int has_children = item->first_child != NODE_NONE || shadow != NODE_NONE;
    if (!element) {
        // The document (or a fragment) at the root: its children are the top rows.
        for (uint32_t child = item->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
            dom_walk(walk, child, depth);
        return;
    }
    // The name (tag and node number) and the computed style are formatted only for rows inside
    // the window: an element below it costs the walk a key hash.
    Text name = {{0}, 0};
    Text style = {{0}, 0};
    int wanted = row_wanted(sink);
    if (wanted) {
        text_tag(&name, document, node);
        text_format(&name, " #%u", node);
        text_style(&style, document, node);
    }
    if (!has_children) {
        if (wanted)
            row_leaf(sink, ROW_LINK, 0, name.bytes, "%s", style.bytes);
        else
            row_leaf(sink, ROW_LINK, 0, "", NULL);
        link_last(sink, "about:dom?tab=%u&node=%u", walk->tab, node);
        return;
    }
    int open = row_open_id(sink, ROW_LINK, depth < DOM_OPEN_DEPTH ? ROW_OPEN_BY_DEFAULT : 0, node, name.bytes, wanted ? "%s" : NULL, style.bytes);
    link_last(sink, "about:dom?tab=%u&node=%u", walk->tab, node);
    if (open) {
        if (shadow != NODE_NONE) {
            if (row_open(sink, ROW_CODE, ROW_OPEN_BY_DEFAULT, document->nodes[shadow].flags & NODE_FLAG_SHADOW_CLOSED ? "#shadow-root (closed)" : "#shadow-root (open)",
                         NULL)) {
                for (uint32_t child = document->nodes[shadow].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
                    dom_walk(walk, child, depth + 1);
            }
            row_close(sink);
        }
        for (uint32_t child = item->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
            dom_walk(walk, child, depth + 1);
    }
    row_close(sink);
}

static void source_dom(RowSink *sink, const SourceContext *context)
{
    BrowserTab *inspected = context->tab;
    const Document *document = js_tab_document(inspected->js);
    uint32_t root = context->node != NODE_NONE && context->node < document->node_count ? context->node : DOCUMENT_NODE_INDEX;
    // The counts the page's own script would get (querySelectorAll walks skip <template>
    // contents), so a reader can check them against the console.
    uint32_t elements = 0;
    uint32_t texts = 0;
    uint32_t comments = 0;
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = document_next_queryable(document, DOCUMENT_NODE_INDEX, node)) {
        uint8_t kind = document->nodes[node].kind;
        elements += kind == NODE_ELEMENT;
        texts += kind == NODE_TEXT;
        comments += kind == NODE_COMMENT;
    }
    if (row_open(sink, ROW_NUMBER, 0, "counts", "%u elements, %u text nodes", elements, texts)) {
        row_leaf(sink, ROW_NUMBER, 0, "elements", "%u", elements);
        row_leaf(sink, ROW_NUMBER, 0, "text nodes", "%u", texts);
        row_leaf(sink, ROW_NUMBER, 0, "comments", "%u", comments);
        row_leaf(sink, ROW_NUMBER, 0, "nodes in the arena", "%u", document->node_count);
        row_leaf(sink, ROW_NOTE, 0, "Removed nodes stay in the arena until the page ends. A #number roots the tree at that element.", NULL);
    }
    row_close(sink);
    if (root != DOCUMENT_NODE_INDEX) {
        // Where the root sits, outermost first, each a link.
        uint32_t chain[256];
        uint32_t chain_length = 0;
        for (uint32_t at = document_composed_parent(document, root); at != NODE_NONE && at != DOCUMENT_NODE_INDEX && chain_length < 256;
             at = document_composed_parent(document, at))
            chain[chain_length++] = at;
        if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "rooted at", "#%u", root)) {
            row_leaf(sink, ROW_LINK, 0, "document", NULL);
            link_last(sink, "about:dom?tab=%u%.0u", context->tab_id, 0);
            for (uint32_t index = chain_length; index > 0; index--) {
                uint32_t at = chain[index - 1];
                Text name = {{0}, 0};
                if (document->nodes[at].kind == NODE_ELEMENT)
                    text_tag(&name, document, at);
                else
                    text_put(&name, "#shadow-root");
                text_format(&name, " #%u", at);
                row_leaf(sink, ROW_LINK, 0, name.bytes, NULL);
                link_last(sink, "about:dom?tab=%u&node=%u", context->tab_id, at);
            }
        }
        row_close(sink);
    }
    DomWalk walk;
    memset(&walk, 0, sizeof walk);
    walk.sink = sink;
    walk.document = document;
    walk.tab = context->tab_id;
    walk.root = root;
    dom_walk(&walk, root, 0);
    row_leaf(sink, ROW_NUMBER, 0, "whitespace-only text nodes (not shown)", "%u", walk.whitespace);
}

// ---- tab.layout ------------------------------------------------------------------------------------

static void source_layout(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    const Document *document = js_tab_document(inspected->js);
    float width = inspected_width(browser, inspected);
    uint32_t count = document->node_count;
    float *boxes = arena_push(context->scratch, (size_t)count * 4 * sizeof *boxes);
    uint8_t *found = arena_push(context->scratch, count ? count : 1);
    if (!boxes || !found) {
        row_leaf(sink, ROW_GONE, 0, "Out of memory for the box table.", NULL);
        return;
    }
    layout_all_boxes(document, &browser->metrics, width, context->scratch, boxes, found);
    uint32_t root = context->node != NODE_NONE && context->node < count ? context->node : DOCUMENT_NODE_INDEX;
    uint32_t laid_out = 0;
    float page_height = 0;
    for (uint32_t node = root; node != NODE_NONE; node = document_next_composed_in(document, root, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || !found[node])
            continue;
        laid_out++;
        float bottom = boxes[node * 4 + 1] + boxes[node * 4 + 3];
        if (bottom > page_height)
            page_height = bottom;
    }
    row_leaf(sink, ROW_NUMBER, 0, "boxes", "%u", laid_out);
    row_leaf(sink, ROW_NUMBER, 0, "width", "%g", width);
    row_leaf(sink, ROW_NUMBER, 0, "page height", "%.0f", page_height);
    row_leaf(sink, ROW_NOTE, 0, "A block's border box; an inline element's first line box. x,y then w\xC3\x97h, CSS px.", NULL);
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "box list", "%u", laid_out)) {
        for (uint32_t node = root; node != NODE_NONE; node = document_next_composed_in(document, root, node)) {
            if (document->nodes[node].kind != NODE_ELEMENT || !found[node])
                continue;
            if (!row_wanted(sink)) {
                row_leaf(sink, ROW_LINK, 0, "", NULL);
                continue;
            }
            Text name = {{0}, 0};
            uint32_t depth = 0;
            for (uint32_t at = document_composed_parent(document, node); at != NODE_NONE && at != root && depth < 40; at = document_composed_parent(document, at))
                depth++;
            for (uint32_t step = 0; step < depth && step < 20; step++)
                text_put(&name, " ");
            text_tag(&name, document, node);
            text_format(&name, " #%u", node);
            row_leaf(sink, ROW_LINK, 0, name.bytes, "%.0f,%.0f  %.0f\xC3\x97%.0f", boxes[node * 4], boxes[node * 4 + 1], boxes[node * 4 + 2],
                     boxes[node * 4 + 3]);
            link_last(sink, "about:dom?tab=%u&node=%u", context->tab_id, node);
        }
    }
    row_close(sink);
}

// ---- tab.displaylist -------------------------------------------------------------------------------

static uint32_t read_u32(const char *at)
{
    uint32_t value;
    memcpy(&value, at, 4);
    return value;
}

static float read_f32(const char *at)
{
    float value;
    memcpy(&value, at, 4);
    return value;
}

// Bytes of the item at list + at, or 0 for a kind this reader does not know.
static size_t item_size(uint32_t kind, const char *item)
{
    switch (kind) {
    case DISPLAY_TEXT:
        return 4 + 24 + ((read_u32(item + 20) + 3u) & ~3u);
    case DISPLAY_RECT:
    case DISPLAY_IMAGE:
        return 4 + 24;
    case DISPLAY_LINK:
        return 4 + 20 + ((read_u32(item + 16) + 3u) & ~3u);
    case DISPLAY_CLIP_PUSH:
        return 4 + 16;
    case DISPLAY_CLIP_POP:
    case DISPLAY_LAYER:
    case DISPLAY_OPACITY:
    case DISPLAY_OPACITY_END:
        return 8;
    case DISPLAY_PATTERN:
        return 48;
    case DISPLAY_PATH:
        return 32 + 4 * (size_t)read_u32(item + 24);
    case DISPLAY_BORDER:
        return 88;
    case DISPLAY_VIDEO:
        return 36;
    default:
        return 0;
    }
}

static void source_displaylist(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    const Document *document = js_tab_document(inspected->js);
    float width = inspected_width(browser, inspected);
    size_t length = 0;
    const char *list = layout_document(document, &browser->metrics, width, context->scratch, &length);
    if (!list || length < 16 || read_u32(list) != DISPLAY_LIST_MAGIC) {
        row_leaf(sink, ROW_GONE, 0, "Layout returned no list.", NULL);
        return;
    }
    static const char *const kinds[] = {"?", "TEXT", "RECT", "LINK", "IMAGE", "CLIP_PUSH", "CLIP_POP", "LAYER", "PATTERN", "PATH", "BORDER", "OPACITY", "OPACITY_END",
                                        "VIDEO"};
    uint32_t count = read_u32(list + 4);
    // Counts per kind first, in one pass: they go above the items.
    uint32_t per_kind[14];
    memset(per_kind, 0, sizeof per_kind);
    const char *problem = NULL;
    size_t at = 16;
    for (uint32_t index = 0; index < count; index++) {
        if (at + 8 > length) {
            problem = "the list ends before its item count";
            break;
        }
        uint32_t kind = read_u32(list + at);
        size_t size = item_size(kind, list + at + 4);
        if (size == 0) {
            problem = "an item kind this source does not know";
            break;
        }
        if (at + size > length) {
            problem = "an item runs past the end of the list";
            break;
        }
        per_kind[kind]++;
        at += size;
    }
    row_leaf(sink, ROW_NUMBER, 0, "items", "%u", count);
    row_leaf(sink, ROW_NUMBER, 0, "content", "%.0f\xC3\x97%.0f px", read_f32(list + 8), read_f32(list + 12));
    Text size = {{0}, 0};
    row_leaf(sink, ROW_NUMBER, 0, "bytes", "%s", size_text(&size, length));
    row_leaf(sink, ROW_NUMBER, 0, "laid out at", "%g px", width);
    if (row_open(sink, ROW_TEXT, 0, "per kind", NULL)) {
        for (uint32_t kind = 1; kind < 14; kind++) {
            if (per_kind[kind])
                row_leaf(sink, ROW_NUMBER, 0, kinds[kind], "%u", per_kind[kind]);
        }
    }
    row_close(sink);
    if (problem)
        row_leaf(sink, ROW_GONE, 0, problem, NULL);
    row_leaf(sink, ROW_NOTE, 0, "Items in paint order: rect, then the clip (the intersection of the open CLIP_PUSHes, page coordinates), then what.", NULL);
    if (!row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "item list", "%u", count)) {
        row_close(sink);
        return;
    }
    float clips[64][4];
    uint32_t clip_depth = 0;
    int fixed = 0;
    at = 16;
    for (uint32_t index = 0; index < count; index++) {
        if (at + 8 > length)
            break;
        uint32_t kind = read_u32(list + at);
        const char *item = list + at + 4;
        size_t item_bytes = item_size(kind, item);
        if (item_bytes == 0 || at + item_bytes > length)
            break;
        if (row_wanted(sink)) {
            Text value = {{0}, 0};
            if (kind == DISPLAY_TEXT)
                text_format(&value, "%.0f,%.0f base %.3gpx", read_f32(item), read_f32(item + 4), read_f32(item + 8));
            else if (kind == DISPLAY_PATH)
                text_format(&value, "%.0f,%.0f", read_f32(item), read_f32(item + 4));
            else if (kind != DISPLAY_CLIP_POP && kind != DISPLAY_LAYER && kind != DISPLAY_OPACITY && kind != DISPLAY_OPACITY_END)
                text_format(&value, "%.0f,%.0f %.0f\xC3\x97%.0f", read_f32(item), read_f32(item + 4), read_f32(item + 8), read_f32(item + 12));
            text_put(&value, " \xC2\xB7 clip ");
            if (clip_depth > 0) {
                const float *clip = clips[(clip_depth < 64 ? clip_depth : 64) - 1];
                text_format(&value, "%.0f,%.0f %.0f\xC3\x97%.0f", clip[0], clip[1], clip[2], clip[3]);
            } else {
                text_put(&value, "\xE2\x80\x93");
            }
            if (fixed)
                text_put(&value, " fixed");
            text_put(&value, " \xC2\xB7 ");
            if (kind == DISPLAY_TEXT) {
                text_color(&value, read_u32(item + 16));
                uint32_t bytes = read_u32(item + 20);
                text_put(&value, " \"");
                text_add(&value, item + 24, bytes < 60 ? bytes : 60);
                text_put(&value, "\"");
            } else if (kind == DISPLAY_RECT) {
                text_color(&value, read_u32(item + 16));
                uint32_t flags = read_u32(item + 20);
                if (flags & RECT_OUTLINE)
                    text_put(&value, " outline");
                if (flags & RECT_OVAL)
                    text_put(&value, " oval");
                else if (flags & RECT_ROUND)
                    text_put(&value, " round");
            } else if (kind == DISPLAY_LINK) {
                uint32_t bytes = read_u32(item + 16);
                text_add(&value, item + 20, bytes < 120 ? bytes : 120);
            } else if (kind == DISPLAY_IMAGE || kind == DISPLAY_PATTERN) {
                uint32_t image = kind == DISPLAY_IMAGE ? read_u32(item + 16) : read_u32(item + 32);
                uint32_t generation = kind == DISPLAY_IMAGE ? read_u32(item + 20) : read_u32(item + 36);
                text_format(&value, "image %u gen %u", image, generation);
            } else if (kind == DISPLAY_PATH) {
                text_color(&value, read_u32(item + 8));
                text_format(&value, " stroke %08x, %u floats", read_u32(item + 12), read_u32(item + 24));
            } else if (kind == DISPLAY_LAYER) {
                text_put(&value, read_u32(item) == LAYER_FIXED ? "fixed to the viewport" : "scrolling");
            } else if (kind == DISPLAY_OPACITY) {
                text_format(&value, "alpha %u", read_u32(item));
            } else if (kind == DISPLAY_VIDEO) {
                text_format(&value, "surface %u, video %u\xC3\x97%u", read_u32(item + 16), read_u32(item + 20), read_u32(item + 24));
            }
            Text name = {{0}, 0};
            text_format(&name, "%u %s", index, kinds[kind < 14 ? kind : 0]);
            row_leaf(sink, ROW_CODE, 0, name.bytes, "%s", value.bytes);
        } else {
            row_leaf(sink, ROW_CODE, 0, "", NULL);
        }
        if (kind == DISPLAY_CLIP_PUSH) {
            float rect[4] = {read_f32(item), read_f32(item + 4), read_f32(item + 8), read_f32(item + 12)};
            if (clip_depth > 0) {
                // The effective clip is the intersection with the one around it. Past 64 nested
                // clips the 64th stands for the deeper ones (no page nests that far).
                const float *outer = clips[(clip_depth < 64 ? clip_depth : 64) - 1];
                float left = rect[0] > outer[0] ? rect[0] : outer[0];
                float top = rect[1] > outer[1] ? rect[1] : outer[1];
                float right = rect[0] + rect[2] < outer[0] + outer[2] ? rect[0] + rect[2] : outer[0] + outer[2];
                float bottom = rect[1] + rect[3] < outer[1] + outer[3] ? rect[1] + rect[3] : outer[1] + outer[3];
                rect[0] = left;
                rect[1] = top;
                rect[2] = right > left ? right - left : 0;
                rect[3] = bottom > top ? bottom - top : 0;
            }
            if (clip_depth < 64)
                memcpy(clips[clip_depth], rect, sizeof rect);
            clip_depth++;
        } else if (kind == DISPLAY_CLIP_POP && clip_depth > 0) {
            clip_depth--;
        } else if (kind == DISPLAY_LAYER) {
            fixed = read_u32(item) == LAYER_FIXED;
        }
        at += item_bytes;
    }
    row_close(sink);
}

// ---- browser.memory --------------------------------------------------------------------------------

typedef struct MemoryTotals {
    uint64_t reserved[5];
    uint64_t pushed[5];
} MemoryTotals;

static const char *const lifetimes[] = {"process", "tab", "page", "page load", "request"};

// emit 0: counted in the totals only (its group is collapsed in a panel).
static void arena_row(RowSink *sink, MemoryTotals *totals, int emit, const char *lifetime, int mine, const char *name, const Arena *arena)
{
    if (!arena)
        return;
    size_t high_water = arena->high_water_bytes > arena->reserved_bytes ? arena->high_water_bytes : arena->reserved_bytes;
    int index = 0;
    while (index < 4 && strcmp(lifetimes[index], lifetime) != 0)
        index++;
    totals->reserved[index] += arena->reserved_bytes;
    totals->pushed[index] += arena->pushed_bytes;
    if (!emit)
        return;
    if (!row_wanted(sink)) {
        row_leaf(sink, ROW_NUMBER, 0, "", NULL);
        return;
    }
    Text reserved = {{0}, 0};
    Text pushed = {{0}, 0};
    Text peak = {{0}, 0};
    row_leaf_named(sink, ROW_NUMBER, mine ? ROW_MINE : 0, NULL, "%s: %s", lifetime, name);
    Row *row = row_last(sink);
    if (row)
        row->value = row_format(sink, "%s reserved \xC2\xB7 %s used \xC2\xB7 %s peak \xC2\xB7 %u chunks", size_text(&reserved, arena->reserved_bytes),
                                size_text(&pushed, arena->pushed_bytes), size_text(&peak, high_water), arena->chunk_count);
}

static void source_memory(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    MemoryTotals totals;
    memset(&totals, 0, sizeof totals);
    row_leaf(sink, ROW_NOTE, 0,
             "One arena per owner, freed in one step when the owner dies. Reserved: the chunks it holds. Used: what it handed out, released "
             "blocks included. Peak: the most it ever reserved; arenas that reset keep it across resets.",
             NULL);
    int emit = row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "process", NULL);
    arena_row(sink, &totals, emit, "process", 0, "browser: directories, header values", browser->arena);
    arena_row(sink, &totals, emit, "process", 0, "frame: layout scratch, display list (reset per layout)", browser->frame);
    arena_row(sink, &totals, emit, "process", 0, "event scratch (reset per event)", browser->scratch);
    arena_row(sink, &totals, emit, "process", 0, "panels: rows and lists (reset per refresh)", browser->panel_frame);
    arena_row(sink, &totals, emit, "process", 0, "user-agent style sheet", style_user_agent_arena());
    JsArenaReport process_reports[64];
    uint32_t process_count = js_process_arenas(browser->js, process_reports, 64);
    for (uint32_t index = 0; index < process_count && index < 64; index++)
        arena_row(sink, &totals, emit, "process", 0, process_reports[index].name, process_reports[index].arena);
    row_close(sink);
    uint64_t outside_images = 0;
    for (uint32_t tab_index = 0; tab_index < browser->tab_count; tab_index++) {
        BrowserTab *tab = browser->tabs[tab_index];
        int mine = tab == inspected;
        char name[32];
        snprintf(name, sizeof name, "tab %u", tab->id);
        // The images held outside the arenas are summed whether or not the tab's rows show.
        JsArenaReport reports[64];
        uint32_t report_count = tab->js ? js_tab_arenas(tab->js, reports, 64) : 0;
        for (uint32_t index = 0; index < report_count && index < 64; index++)
            outside_images += reports[index].outside_bytes;
        int open = row_open(sink, ROW_TEXT, (uint8_t)(ROW_OPEN_BY_DEFAULT | (mine ? ROW_MINE : 0)), name, NULL);
        arena_row(sink, &totals, open, "tab", mine, "history, titles, console", tab->arena);
        for (uint32_t index = 0; index < report_count && index < 64; index++)
            arena_row(sink, &totals, open, reports[index].lifetime, mine, reports[index].name, reports[index].arena);
        if (tab->load)
            arena_row(sink, &totals, open, "page load", mine, "navigation in progress: response, decoded text, sheets, scripts", tab->load->arena);
        for (PageLoad *load = tab->frame_loads; load; load = load->next)
            arena_row(sink, &totals, open, "page load", mine, "frame load", load->arena);
        row_close(sink);
    }
    // Request slots are made once and reused, never freed: one row for all of them.
    uint64_t slot_reserved = 0;
    uint64_t slot_pushed = 0;
    uint64_t slot_peak = 0;
    uint32_t slot_chunks = 0;
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        const Arena *arena = browser->fetches[index]->arena;
        slot_reserved += arena->reserved_bytes;
        slot_pushed += arena->pushed_bytes;
        slot_chunks += arena->chunk_count;
        size_t peak = arena->high_water_bytes > arena->reserved_bytes ? arena->high_water_bytes : arena->reserved_bytes;
        slot_peak = peak > slot_peak ? peak : slot_peak;
    }
    totals.reserved[4] += slot_reserved;
    totals.pushed[4] += slot_pushed;
    Text first = {{0}, 0};
    Text second = {{0}, 0};
    Text third = {{0}, 0};
    row_leaf_named(sink, ROW_NUMBER, 0, NULL, "request: %u fetch slots (URLs, headers, bodies to send)", browser->fetch_count);
    Row *row = row_last(sink);
    if (row)
        row->value = row_format(sink, "%s reserved \xC2\xB7 %s used \xC2\xB7 %s peak (the largest) \xC2\xB7 %u chunks", size_text(&first, slot_reserved),
                                size_text(&second, slot_pushed), size_text(&third, slot_peak), slot_chunks);
    // The inspected tab's JS heap: what the page's limit is checked against (#93: YouTube's results
    // page ran out at the limit while its arena showed twice that, released blocks included).
    JsHeapReport heap;
    if (inspected && inspected->js && js_tab_heap(inspected->js, &heap)) {
        char name[48];
        snprintf(name, sizeof name, "JS heap (tab %u)", inspected->id);
        if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, name, NULL)) {
            row_leaf(sink, ROW_NUMBER, 0, "live, against the limit", "%s of %s", size_text(&first, (uint64_t)heap.live_bytes),
                     size_text(&second, (uint64_t)heap.limit_bytes));
            row_leaf(sink, ROW_NUMBER, 0, "peak live since the page began", "%s", size_text(&first, (uint64_t)heap.peak_bytes));
            const struct {
                const char *name;
                int64_t count;
                int64_t bytes;
            } kinds[] = {
                {"objects", heap.object_count, heap.object_bytes},
                {"object properties", 0, heap.property_bytes},
                {"shapes", 0, heap.shape_bytes},
                {"strings", heap.string_count, heap.string_bytes},
                {"atoms", heap.atom_count, heap.atom_bytes},
                {"functions", heap.function_count, heap.function_bytes},
                {"bytecode", 0, heap.bytecode_bytes},
                {"line tables", 0, heap.line_table_bytes},
                {"array buffers and typed arrays", 0, heap.binary_bytes},
            };
            for (size_t index = 0; index < sizeof kinds / sizeof kinds[0]; index++) {
                if (kinds[index].count)
                    row_leaf(sink, ROW_NUMBER, 0, kinds[index].name, "%lld \xC2\xB7 %s", (long long)kinds[index].count,
                             size_text(&first, (uint64_t)kinds[index].bytes));
                else
                    row_leaf(sink, ROW_NUMBER, 0, kinds[index].name, "%s", size_text(&first, (uint64_t)kinds[index].bytes));
            }
        }
        row_close(sink);
    }
    uint64_t total = 0;
    for (int index = 0; index < 5; index++)
        total += totals.reserved[index];
    if (row_open(sink, ROW_NUMBER, ROW_OPEN_BY_DEFAULT, "per lifetime", "%s in all arenas", size_text(&first, total))) {
        for (int index = 0; index < 5; index++)
            row_leaf(sink, ROW_NUMBER, 0, lifetimes[index], "%s reserved \xC2\xB7 %s used", size_text(&first, totals.reserved[index]),
                     size_text(&second, totals.pushed[index]));
    }
    row_close(sink);
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "outside the arenas", NULL)) {
        row_leaf(sink, ROW_NUMBER, 0, "decoded image pixels (malloc, page lifetime)", "%s", size_text(&first, outside_images));
        row_leaf_named(sink, ROW_NUMBER, 0, size_text(&first, (uint64_t)browser->fetch_count * sizeof(FetchSlot)),
                       "fetch slot records (%u \xC3\x97 %u B, malloc, process lifetime)", browser->fetch_count, (unsigned)sizeof(FetchSlot));
#if defined(__linux__)
        // The process as the kernel sees it: arenas plus QuickJS's process state, libc, the code,
        // and on the phone the whole app (Java heap, views).
        FILE *statm = fopen("/proc/self/statm", "r");
        unsigned long long pages_total = 0;
        unsigned long long pages_resident = 0;
        if (statm) {
            if (fscanf(statm, "%llu %llu", &pages_total, &pages_resident) == 2)
                row_leaf(sink, ROW_NUMBER, 0, "resident set of the whole process (/proc/self/statm, 4 KB pages)", "%s",
                         size_text(&first, pages_resident * 4096ull));
            fclose(statm);
        }
#endif
    }
    row_close(sink);
}

// ---- browser.fetch ---------------------------------------------------------------------------------

static void source_fetch(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    static const char *const owners[] = {"cancelled", "document", "sheet", "script", "frame document", "frame sheet", "frame script", "image",
                                         "fetch/XHR", "stream", "blocking (module, sync XHR)"};
    uint32_t in_use = 0;
    uint32_t cancelled = 0;
    uint32_t per_owner[11];
    memset(per_owner, 0, sizeof per_owner);
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        const FetchSlot *slot = browser->fetches[index];
        if (!slot->in_use)
            continue;
        in_use++;
        cancelled += slot->owner == OWNER_NONE;
        if (slot->owner < 11)
            per_owner[slot->owner]++;
    }
    BrowserCounters counters = browser->counters;
    row_leaf(sink, ROW_NUMBER, 0, "started", "%llu", (unsigned long long)counters.fetches);
    row_leaf(sink, ROW_NUMBER, 0, "in flight", "%u", in_use);
    row_leaf(sink, ROW_NUMBER, 0, "cancelled", "%u", cancelled);
    row_leaf(sink, ROW_NUMBER, 0, "cancelled since start", "%llu", (unsigned long long)counters.fetch_cancelled);
    row_leaf(sink, ROW_NUMBER, 0, "body bytes received", "%llu", (unsigned long long)counters.fetch_bytes);
    row_leaf(sink, ROW_NUMBER, 0, "slots made", "%u", browser->fetch_count);
    row_leaf(sink, ROW_NUMBER, 0, "slot limit", "%u", browser->fetch_slot_limit);
    row_leaf(sink, ROW_NOTE, 0,
             "started counts redirect hops; cancelled requests wait for the platform's one answer; slots are reused, never freed.", NULL);
    if (row_open(sink, ROW_NUMBER, ROW_OPEN_BY_DEFAULT, "in flight by owner", "%u", in_use)) {
        for (uint32_t owner = 0; owner < 11; owner++) {
            if (per_owner[owner])
                row_leaf(sink, ROW_NUMBER, 0, owners[owner], "%u", per_owner[owner]);
        }
    }
    row_close(sink);
    if (!row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "requests", "%u", in_use)) {
        row_close(sink);
        return;
    }
    if (!in_use)
        row_leaf(sink, ROW_NOTE, 0, "Nothing in flight.", NULL);
    int64_t now = browser_wall(browser);
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        const FetchSlot *slot = browser->fetches[index];
        if (!slot->in_use)
            continue;
        int mine = context->tab && slot->tab == context->tab->id;
        row_leaf_named(sink, ROW_CODE, mine ? ROW_MINE : 0, NULL, "slot %u \xC2\xB7 %s%s%s \xC2\xB7 tab %u \xC2\xB7 %lld ms", index + 1,
                       slot->owner < 11 ? owners[slot->owner] : "?", slot->stream ? ", stream" : "", slot->hops ? ", redirected" : "", slot->tab,
                       slot->started_ms ? (long long)(now - slot->started_ms) : 0ll);
        Row *row = row_last(sink);
        if (row)
            row->value = row_format(sink, "%s %s", slot->method ? slot->method : "GET", slot->url ? slot->url : "");
    }
    row_close(sink);
}

// ---- browser.scriptcache ---------------------------------------------------------------------------

static int newest_first(const void *left, const void *right)
{
    const ScriptCacheEntry *a = left;
    const ScriptCacheEntry *b = right;
    return a->modified_ms < b->modified_ms ? 1 : a->modified_ms > b->modified_ms ? -1 : 0;
}

static void source_scriptcache(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    ScriptCache *cache = js_process_script_cache(browser->js);
    if (!cache) {
        row_leaf(sink, ROW_NOTE, 0,
                 "There is no bytecode cache in this process (no cache directory was given: the host tests and tools run without one), so "
                 "every external script compiles.",
                 NULL);
        return;
    }
    ScriptCacheStats stats;
    js_process_script_cache_stats(browser->js, &stats);
    row_leaf(sink, ROW_NUMBER, 0, "hits", "%llu", (unsigned long long)stats.hits);
    row_leaf(sink, ROW_NUMBER, 0, "misses", "%llu", (unsigned long long)stats.misses);
    row_leaf(sink, ROW_NUMBER, 0, "files written", "%llu", (unsigned long long)stats.writes);
    row_leaf(sink, ROW_NUMBER, 0, "files evicted (over the size cap)", "%llu", (unsigned long long)stats.evictions);
    row_leaf(sink, ROW_NUMBER, 0, "rejected: bad checksum or unreadable", "%llu", (unsigned long long)stats.rejected_corrupt);
    row_leaf(sink, ROW_NUMBER, 0, "rejected: another engine build", "%llu", (unsigned long long)stats.rejected_engine);
    row_leaf(sink, ROW_NUMBER, 0, "writes dropped (queue full)", "%llu", (unsigned long long)stats.dropped);
    row_leaf(sink, ROW_NUMBER, 0, "queued", "%llu", (unsigned long long)stats.queued);
    row_leaf(sink, ROW_NUMBER, 0, "bytes on disk", "%llu", (unsigned long long)stats.bytes);
    row_leaf(sink, ROW_CODE, 0, "directory", "%s", script_cache_directory(cache));
    row_leaf(sink, ROW_NOTE, 0, "Inline scripts and sources under 2 KB are never cached.", NULL);
    ScriptCacheEntry jobs[SCRIPT_CACHE_QUEUE_JOBS];
    uint32_t job_count = script_cache_queue(cache, jobs, SCRIPT_CACHE_QUEUE_JOBS);
    Text size = {{0}, 0};
    if (row_open(sink, ROW_NUMBER, ROW_OPEN_BY_DEFAULT, "writer queue", "%u", job_count)) {
        for (uint32_t index = 0; index < job_count && index < SCRIPT_CACHE_QUEUE_JOBS; index++)
            row_leaf(sink, ROW_CODE, 0, jobs[index].url, "%s source", size_text(&size, jobs[index].source_bytes));
    }
    row_close(sink);
    ScriptCacheEntry *entries = arena_push(context->scratch, SCRIPT_CACHE_ROWS * sizeof *entries);
    if (!entries)
        return;
    uint32_t entry_count = script_cache_entries(cache, entries, SCRIPT_CACHE_ROWS);
    uint32_t shown = entry_count < SCRIPT_CACHE_ROWS ? entry_count : SCRIPT_CACHE_ROWS;
    qsort(entries, shown, sizeof *entries, newest_first);
    if (row_open(sink, ROW_NUMBER, ROW_OPEN_BY_DEFAULT, "entries, most recently used first", "%u files%s", entry_count,
                 entry_count > shown ? " (the first 500 read)" : "")) {
        for (uint32_t index = 0; index < shown; index++) {
            Text file = {{0}, 0};
            Text source = {{0}, 0};
            row_leaf(sink, ROW_CODE, 0, entries[index].url, "%s%s file, %s source", entries[index].module ? "[module] " : "",
                           size_text(&file, entries[index].file_bytes), size_text(&source, entries[index].source_bytes));
        }
    }
    row_close(sink);
}

// ---- browser.workers -------------------------------------------------------------------------------

static void source_workers(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    static const char *const explained[] = {"running", "told to stop, thread winding down", "let go (terminated, closed or ended)"};
    uint32_t handles = 0;
    for (uint32_t index = 0; index < browser->tab_count; index++)
        handles += browser->tabs[index]->js ? js_tab_live_workers(browser->tabs[index]->js) : 0;
    row_leaf(sink, ROW_NUMBER, 0, "worker threads alive in the process", "%llu", (unsigned long long)js_process_worker_threads(browser->js));
    row_leaf(sink, ROW_NUMBER, 0, "workers pages hold (all tabs; 16 per tab at most)", "%u", handles);
    row_leaf(sink, ROW_NOTE, 0,
             "From the page side's handles: a worker's own heap belongs to its thread and is not read here. A handle stays listed after it let "
             "go, until its page ends. Workers started by workers count in the threads but are not listed.",
             NULL);
    int64_t now = js_process_now(browser->js);
    JsWorkerReport reports[64];
    uint32_t shown = 0;
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        uint32_t count = tab->js ? js_tab_workers(tab->js, reports, 64) : 0;
        for (uint32_t worker = 0; worker < count && worker < 64; worker++) {
            const JsWorkerReport *report = &reports[worker];
            int state = report->state >= 0 && report->state < 3 ? report->state : 0;
            Text name = {{0}, 0};
            text_format(&name, "tab %u worker #%u %s%s", tab->id, report->id, report->name, report->module ? " (module)" : "");
            if (row_open(sink, ROW_TEXT, (uint8_t)(tab == context->tab ? ROW_MINE : 0), name.bytes, "%s", explained[state])) {
                Text first = {{0}, 0};
                Text second = {{0}, 0};
                row_leaf(sink, ROW_CODE, 0, "url", "%s", report->url);
                row_leaf(sink, ROW_NUMBER, 0, "age", "%lld s", (long long)((now - report->started_ms) / 1000));
                row_leaf(sink, ROW_NUMBER, 0, "queued to the worker / to the page", "%s / %s", size_text(&first, report->to_worker_bytes),
                         size_text(&second, report->to_page_bytes));
            }
            row_close(sink);
            shown++;
        }
    }
    if (!shown)
        row_leaf(sink, ROW_NOTE, 0, "No page has started a worker.", NULL);
}

// ---- tab.media (#89) ---------------------------------------------------------------------------------

static void text_seconds(Text *text, double seconds)
{
    if (seconds != seconds)
        text_put(text, "NaN");
    else if (seconds > 1e300)
        text_put(text, "\xE2\x88\x9E");
    else
        text_format(text, "%.3f s", seconds);
}

static void source_media(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    static const char *const network[] = {"EMPTY", "IDLE", "LOADING", "NO_SOURCE"};
    static const char *const ready[] = {"HAVE_NOTHING", "HAVE_METADATA", "HAVE_CURRENT_DATA", "HAVE_FUTURE_DATA", "HAVE_ENOUGH_DATA"};
    static const char *const kinds[] = {"none", "progressive file", "MediaSource"};
    const Platform *platform = &browser->platform;
    row_leaf(sink, ROW_TEXT, 0, "decoders",
             platform->media_supports ? "this platform's (canPlayType and isTypeSupported ask it)" : "none on this platform: nothing plays");
    // The platform's own counts (#91): open decoders, sinks and surfaces across every tab, so a
    // leak is an open count that stays up after its page is gone.
    char status[1600];
    status[0] = 0;
    js_process_media_status(browser->js, status, sizeof status);
    if (status[0])
        row_leaf(sink, ROW_CODE, 0, "platform", "%s", status);
    // Page script, layout and media share the core thread: while one run lasts, no video tick
    // and no audio refill happens (#99).
    row_leaf(sink, ROW_NUMBER, 0, "core thread", "longest run %lld ms; %llu runs over 100 ms", (long long)browser->counters.run_longest_ms,
             (unsigned long long)browser->counters.runs_over_100_ms);
    // #108: who ticks the players, and how long the core thread kept the media thread waiting.
    // Without percentiles first: their sort is most of a media panel's refresh once the samples
    // fill, and the rows that show them are collapsed in a panel until opened.
    MediaRuntimeReport runtime;
    if (inspected->js)
        js_tab_media_runtime(inspected->js, &runtime, 0);
    else
        memset(&runtime, 0, sizeof runtime);
    if (runtime.exists) {
        if (row_open(sink, ROW_TEXT, 0, "media thread", "%s; %llu passes, longest pass %.1f ms",
                     runtime.threaded ? "on (players tick off the core thread)" : "off (players tick on the core thread)", (unsigned long long)runtime.passes,
                     (double)runtime.pass_longest_us / 1000.0)) {
            js_tab_media_runtime(inspected->js, &runtime, 1);
            for (int kind = 0; kind < 5; kind++) {
                if (runtime.holds[kind].count > 0)
                    row_leaf(sink, ROW_NUMBER, 0, "core holds of the media lock", "%s: %llu, longest %.1f ms, p99 %.1f ms", runtime.holds[kind].kind,
                             (unsigned long long)runtime.holds[kind].count, (double)runtime.holds[kind].longest_us / 1000.0,
                             (double)runtime.holds[kind].p99_us / 1000.0);
            }
        }
        row_close(sink);
    }
    MediaReport reports[32];
    uint32_t count = inspected->js ? js_tab_media_reports(inspected->js, reports, 32) : 0;
    if (count == 0) {
        row_leaf(sink, ROW_NOTE, 0, "The page has no media element.", NULL);
        return;
    }
    for (uint32_t index = 0; index < count && index < 32; index++) {
        const MediaReport *report = &reports[index];
        int network_state = report->network_state >= 0 && report->network_state < 4 ? report->network_state : 0;
        int ready_state = report->ready_state >= 0 && report->ready_state < 5 ? report->ready_state : 0;
        Text name = {{0}, 0};
        text_format(&name, "<%s> #%u", report->video ? "video" : "audio", report->node);
        Text time = {{0}, 0};
        text_seconds(&time, report->current_time);
        text_put(&time, " of ");
        text_seconds(&time, report->duration);
        if (row_open_id(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, report->node, name.bytes, "%s%s%s \xC2\xB7 %s", report->paused ? "paused" : "playing",
                        report->ended ? ", ended" : "", report->seeking ? ", seeking" : "", time.bytes)) {
            row_leaf(sink, ROW_CODE, 0, "src", "%s", report->current_src);
            row_leaf(sink, ROW_TEXT, 0, "source", "%s", kinds[report->source_kind >= 0 && report->source_kind < 3 ? report->source_kind : 0]);
            for (uint32_t buffer = 0; buffer < report->source_buffers && buffer < 2; buffer++) {
                Text size = {{0}, 0};
                row_leaf(sink, ROW_CODE, 0, "SourceBuffer", "%s (%s, %s)", report->source_buffer_types[buffer],
                         report->source_buffer_mode[buffer] ? "sequence" : "segments", size_text(&size, report->source_buffer_bytes[buffer]));
            }
            row_leaf(sink, ROW_TEXT, 0, "state", "%s, %s", network[network_state], ready[ready_state]);
            if (report->error_code)
                row_leaf(sink, ROW_GONE, 0, "error", "%d %s", report->error_code, report->error_message);
            row_leaf(sink, ROW_NUMBER, 0, "time", "%s", time.bytes);
            if (row_wanted(sink)) {
                Text buffered = {{0}, 0};
                for (uint32_t range = 0; range < report->buffered_count && range < 8; range++)
                    text_format(&buffered, "%s%.3f\xE2\x80\x93%.3f", range ? ", " : "", (double)report->buffered[range].start_us / 1e6,
                                (double)report->buffered[range].end_us / 1e6);
                if (report->buffered_count == 0)
                    text_put(&buffered, "\xE2\x80\x93");
                row_leaf(sink, ROW_NUMBER, 0, "buffered", "%s", buffered.bytes);
            } else {
                row_leaf(sink, ROW_NUMBER, 0, "buffered", NULL);
            }
            Text held = {{0}, 0};
            Text cap = {{0}, 0};
            row_leaf(sink, ROW_NUMBER, 0, "bytes held", "%s of %s", size_text(&held, report->bytes_held), size_text(&cap, report->bytes_cap));
            for (uint32_t track = 0; track < report->track_count && track < 4; track++)
                row_leaf(sink, ROW_CODE, 0, "codec", "%s", report->codecs[track]);
            row_leaf(sink, ROW_TEXT, 0, "decoders", "video %s, audio %s",
                     report->decoder_failed[0] ? "failed" : report->decoder_open[0] ? "open" : "closed",
                     report->decoder_failed[1] ? "failed" : report->decoder_open[1] ? "open" : "closed");
            row_leaf(sink, ROW_TEXT, 0, "audio sink, clock", "%s, %s", report->sink_open ? "open" : "closed", report->clock_audio ? "audio" : "wall");
            if (report->clock_moved_ago_ms >= 0)
                row_leaf(sink, ROW_NUMBER, 0, "clock", "%s, moved %lld ms ago", report->clock_running ? "running" : "stopped",
                         (long long)report->clock_moved_ago_ms);
            row_leaf(sink, ROW_NUMBER, 0, "longest gap between ticks", "%lld ms", (long long)report->tick_gap_max_ms);
            row_leaf(sink, ROW_NUMBER, 0, "longest gap between pictures", "%lld ms", (long long)report->picture_gap_max_ms);
            row_leaf(sink, ROW_NUMBER, 0, "audio ran dry", "%u times", report->sink_dry);
            row_leaf(sink, ROW_NUMBER, 0, "frames", "%llu decoded, %llu shown, %llu dropped (%llu superseded, %llu late)",
                     (unsigned long long)report->frames_decoded, (unsigned long long)report->frames_shown, (unsigned long long)report->frames_dropped,
                     (unsigned long long)report->frames_superseded, (unsigned long long)report->frames_late);
        }
        row_close(sink);
    }
    if (row_open(sink, ROW_TEXT, 0, "what the numbers mean", NULL)) {
        row_leaf(sink, ROW_NOTE, 0, "buffered: the element's (a MediaSource's is the intersection of its SourceBuffers').", NULL);
        row_leaf(sink, ROW_NOTE, 0,
                 "bytes held: a file's downloaded bytes against the 64 MB a progressive file may have, or the SourceBuffers' against their caps "
                 "(48 MB with video, 8 MB audio only).",
                 NULL);
        row_leaf(sink, ROW_NOTE, 0,
                 "dropped: decoded frames the clock passed before they could be shown; superseded: passed over because a newer frame was "
                 "due; late: came out of the decoder with the queue full.",
                 NULL);
        row_leaf(sink, ROW_NOTE, 0, "ticks: the player's turns while the clock runs; a gap is time no frame could be shown and no audio written.", NULL);
        row_leaf(sink, ROW_NOTE, 0, "audio ran dry: the sink played everything written while more was due (an underrun).", NULL);
    }
    row_close(sink);
}

// ---- tab.timing ------------------------------------------------------------------------------------

static void duration_row(RowSink *sink, const char *name, int64_t start, int64_t end)
{
    if (start > 0 && end >= start)
        row_leaf(sink, ROW_NUMBER, 0, name, "%lld ms", (long long)(end - start));
    else
        row_leaf(sink, ROW_NUMBER, 0, name, "\xE2\x80\x93");
}

static void source_timing(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    duration_row(sink, "navigation to first paint", inspected->shown_started_ms, inspected->shown_paint_ms);
    duration_row(sink, "navigation to scripts and load events done", inspected->shown_started_ms, inspected->shown_done_ms);
    int64_t request[3];
    js_tab_navigation_timing(inspected->js, request);
    duration_row(sink, "request to first response byte", request[0], request[1]);
    duration_row(sink, "first to last response byte", request[1], request[2]);
    const Document *document = js_tab_document(inspected->js);
    row_leaf(sink, ROW_NUMBER, 0, "elements the last style pass restyled", "%llu", (unsigned long long)style_last_restyled(document));
    row_leaf(sink, ROW_NUMBER, 0, "distinct computed styles (style sharing)", "%llu", (unsigned long long)style_unique_count(document));
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "counted since the process started", NULL)) {
        BrowserCounters counters = browser->counters;
        row_leaf(sink, ROW_NUMBER, 0, "layout passes", "%llu", (unsigned long long)layout_pass_count());
        row_leaf(sink, ROW_NUMBER, 0, "nodes layout visited", "%llu", (unsigned long long)layout_node_visits());
        row_leaf(sink, ROW_NUMBER, 0, "posts into the core", "%llu", (unsigned long long)counters.posts);
        row_leaf(sink, ROW_NUMBER, 0, "browser_run calls", "%llu", (unsigned long long)counters.runs);
        row_leaf(sink, ROW_NUMBER, 0, "calls through the platform", "%llu", (unsigned long long)counters.platform_calls);
        row_leaf(sink, ROW_NUMBER, 0, "display lists presented", "%llu", (unsigned long long)counters.presents);
        row_leaf(sink, ROW_NUMBER, 0, "chrome updates", "%llu", (unsigned long long)counters.chromes);
        row_leaf(sink, ROW_NUMBER, 0, "requests started", "%llu", (unsigned long long)counters.fetches);
        row_leaf(sink, ROW_NUMBER, 0, "error log entries", "%llu", (unsigned long long)error_log_total());
        ScriptCacheStats stats;
        js_process_script_cache_stats(browser->js, &stats);
        row_leaf(sink, ROW_NUMBER, 0, "bytecode cache hits", "%llu", (unsigned long long)stats.hits);
        row_leaf(sink, ROW_NUMBER, 0, "bytecode cache misses", "%llu", (unsigned long long)stats.misses);
    }
    row_close(sink);
#ifdef BROWSER_TIMING
    // Exclusive time per phase (tests/measure/profile builds only), one row per report line.
    char *report = arena_push(context->scratch, 16 * 1024);
    if (report && row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "phase split (BROWSER_TIMING build)", NULL)) {
        size_t length = timing_report(report, 16 * 1024);
        size_t at = 0;
        while (at < length) {
            size_t end = at;
            while (end < length && report[end] != '\n')
                end++;
            row_leaf_named(sink, ROW_CODE, 0, "", "%.*s", (int)(end - at), report + at);
            at = end + 1;
        }
    }
    if (report)
        row_close(sink);
#else
    row_leaf(sink, ROW_NOTE, 0, "The style / layout / JS / binding time split needs a BROWSER_TIMING build (tests/measure/profile).", NULL);
#endif
}

// ---- tab.log -------------------------------------------------------------------------------------

// One line of error_log_format's text: "<wall> +<ms> tab <n> <kind> <url> <source> | <message>".
typedef struct LogLine {
    const char *fields[6];  // wall time, +ms, "tab", the tab id, kind, URL
    size_t lengths[6];
    const char *source;
    size_t source_length;
    const char *message;
    size_t message_length;
} LogLine;

static void split_log_line(const char *line, size_t line_length, LogLine *parsed)
{
    size_t at = 0;
    for (int field = 0; field < 6; field++) {
        parsed->fields[field] = line + at;
        size_t field_end = at;
        while (field_end < line_length && line[field_end] != ' ')
            field_end++;
        parsed->lengths[field] = field_end - at;
        at = field_end < line_length ? field_end + 1 : field_end;
    }
    const char *bar = os_find_bytes(line + at, line_length - at, " | ", 3);
    parsed->source = line + at;
    parsed->source_length = bar ? (size_t)(bar - parsed->source) : 0;
    parsed->message = bar ? bar + 3 : line + at;
    parsed->message_length = (size_t)(line + line_length - parsed->message);
}

// The line before end in text (newest first: error_log_format writes oldest first), without its
// newline. 0 when there is none left.
static int previous_log_line(const char *text, size_t *end, const char **line, size_t *line_length)
{
    while (*end > 0) {
        size_t start = *end - 1;
        while (start > 0 && text[start - 1] != '\n')
            start--;
        size_t line_end = *end;
        if (line_end > start && text[line_end - 1] == '\n')
            line_end--;
        *end = start;
        if (line_end > start) {
            *line = text + start;
            *line_length = line_end - start;
            return 1;
        }
    }
    return 0;
}

// The error ring as text, in scratch. 0 when it could not be had.
static size_t log_text(Arena *scratch, char **text)
{
    size_t capacity = (size_t)ERROR_LOG_SLOTS * ERROR_LOG_SLOT_BYTES + 1;
    *text = arena_push(scratch, capacity);
    if (!*text)
        return 0;
    size_t length = error_log_format(*text, capacity);
    return length >= capacity ? capacity - 1 : length;
}

static void source_log(RowSink *sink, const SourceContext *context)
{
    // Someone is reading the log: console.error calls still waiting (#162) are formatted first.
    if (context->browser)
        browser_console_format_all(context->browser);
    char *text = NULL;
    size_t length = log_text(context->scratch, &text);
    row_leaf(sink, ROW_NUMBER, 0, "held", "%u of %llu since the process started (the ring keeps the last %u)", error_log_count(),
             (unsigned long long)error_log_total(), ERROR_LOG_SLOTS);
    row_leaf(sink, ROW_NOTE, 0, "Newest first; the inspected tab's in bold. Times are UTC.", NULL);
    if (length == 0) {
        row_leaf(sink, ROW_NOTE, 0, "Nothing logged.", NULL);
        return;
    }
    if (!row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "entries", NULL)) {
        row_close(sink);
        return;
    }
    size_t end = length;
    const char *line = NULL;
    size_t line_length = 0;
    while (previous_log_line(text, &end, &line, &line_length)) {
        if (!row_wanted(sink)) {
            row_leaf(sink, ROW_CODE, 0, "", NULL);
            continue;
        }
        LogLine parsed;
        split_log_line(line, line_length, &parsed);
        uint32_t tab = (uint32_t)strtoul(parsed.fields[3], NULL, 10);
        // The time of day of "YYYY-MM-DDTHH:MM:SS.mmmZ" (UTC).
        Text name = {{0}, 0};
        if (parsed.lengths[0] >= 19)
            text_add(&name, parsed.fields[0] + 11, 8);
        text_format(&name, " tab %u ", tab);
        text_add(&name, parsed.fields[4], parsed.lengths[4] < 40 ? parsed.lengths[4] : 40);
        Text value = {{0}, 0};
        text_add(&value, parsed.message, parsed.message_length < 700 ? parsed.message_length : 700);
        if (parsed.lengths[5] > 1 || parsed.source_length > 1) {
            text_put(&value, " \xC2\xB7 ");
            if (parsed.lengths[5] > 1)
                text_add(&value, parsed.fields[5], parsed.lengths[5] < 200 ? parsed.lengths[5] : 200);
            if (parsed.source_length > 1) {
                text_put(&value, " ");
                text_add(&value, parsed.source, parsed.source_length < 100 ? parsed.source_length : 100);
            }
        }
        row_leaf(sink, ROW_CODE, (uint8_t)(context->tab && tab == context->tab->id ? ROW_MINE : 0), name.bytes, "%s", value.bytes);
    }
    row_close(sink);
}

// ---- config (#103) -----------------------------------------------------------------------------------
//
// The settings for the inspected tab and its site. The rows that change them are edit slots:
// about:config's HTML turns them into forms, and the one edit path (tab_poll_forms ->
// about_config_submit -> config_parse_line -> browser_config_edit) is the only way in. Why only
// the about:config page itself can submit them: NOTES.md "#103".

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

// filter is lowercase; "" matches everything.
static int matches_filter(const char *filter, const char *text)
{
    if (!filter)
        return 1;
    size_t filter_length = strlen(filter);
    size_t length = strlen(text);
    for (size_t at = 0; at + filter_length <= length; at++) {
        size_t index = 0;
        while (index < filter_length && lower(text[at + index]) == filter[index])
            index++;
        if (index == filter_length)
            return 1;
    }
    return 0;
}

static int is_secret(int key)
{
    return key == CONFIG_SEARCH_TEMPLATE;
}

// A value as a row may show it: the secret only as set or empty.
static const char *shown_value(int key, const char *value)
{
    if (is_secret(key))
        return value[0] ? "set (hidden: it may hold a token)" : "empty";
    return value;
}

static void edit_row(RowSink *sink, const char *name, uint8_t op, uint8_t scope, const char *target, int key, const char *current, const char *label)
{
    row_leaf(sink, ROW_EDIT, 0, name, "%s", current ? shown_value(key, current) : "");
    Row *row = row_last(sink);
    if (!row)
        return;
    RowEdit *edit = arena_push(sink->arena, sizeof *edit);
    if (!edit)
        return;
    memset(edit, 0, sizeof *edit);
    edit->op = op;
    edit->scope = scope;
    edit->key = (uint8_t)key;
    edit->secret = (uint8_t)is_secret(key);
    edit->target = target ? row_format(sink, "%s", target) : NULL;
    // The secret's text never leaves the tree: not in the row, not in a form.
    edit->current = current && !is_secret(key) ? row_format(sink, "%s", current) : NULL;
    edit->label = label;
    row->edit = edit;
}

static void entry_rows(RowSink *sink, const ConfigEntry *entry, const char *target)
{
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, config_keys[entry->key].name, "%s%s", shown_value(entry->key, entry->value),
                 entry->shipped ? " (shipped)" : "")) {
        edit_row(sink, "set", ROW_EDIT_SET, entry->scope, target, entry->key, entry->value, "Set");
        if (entry->shipped)
            row_leaf(sink, ROW_NOTE, 0, "shipped: a value set here overrides it", NULL);
        else
            edit_row(sink, "remove", ROW_EDIT_REMOVE, entry->scope, target, entry->key, NULL, "Remove");
    }
    row_close(sink);
}

static void source_config(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *inspected = context->tab;
    const ConfigTree *tree = browser->config;
    if (!tree) {
        row_leaf(sink, ROW_GONE, 0, "There are no settings in this process (the config tree could not be made).", NULL);
        return;
    }
    char host[256];
    const char *inspected_url = inspected && inspected->js ? js_tab_url(inspected->js) : "";
    browser_url_host(inspected_url, host, sizeof host);
    const char *site = host[0] ? host : NULL;
    uint32_t tab_id = inspected ? inspected->id : 0;
    row_leaf(sink, ROW_TEXT, 0, "values in effect for", "tab %u%s%s", context->tab_id, site ? " on " : " (no site: global and tab entries only)",
             site ? site : "");
    row_leaf(sink, ROW_NOTE, 0,
             "The order: the tab's entry, the site's for the exact host, then for its registrable domain, the global one, the default; yours "
             "before the shipped ones. Pages already open keep the settings they were loaded with until they load again.",
             NULL);
    // Stale only when a value this page would get differs: a newer tree that changed nothing for it
    // (a layout line, another site's entry) is not news.
    int stale = 0;
    for (int key = 0; inspected && inspected->config && inspected->config != tree && key < CONFIG_KEY_COUNT && !stale; key++) {
        if (config_keys[key].scopes & (CONFIG_SCOPE_GLOBAL | CONFIG_SCOPE_SITE | CONFIG_SCOPE_TAB))
            stale = strcmp(config_value(inspected->config, (ConfigKeyId)key, tab_id, site), config_value(tree, (ConfigKeyId)key, tab_id, site)) != 0;
    }
    if (stale)
        row_leaf_named(sink, ROW_NOTE, 0, NULL, "Tab %u's page was loaded under earlier settings: reload it to apply these.", context->tab_id);
    const char *filter = context->filter ? context->filter : "";

    // Every key, with the value in effect and where it came from.
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "settings", NULL)) {
        for (int key = 0; key < CONFIG_KEY_COUNT; key++) {
            const ConfigKey *row = &config_keys[key];
            if (!(row->scopes & (CONFIG_SCOPE_GLOBAL | CONFIG_SCOPE_SITE | CONFIG_SCOPE_TAB)))
                continue;  // layout lines: the "layout" group below
            if (!matches_filter(filter, row->name) && !matches_filter(filter, row->description))
                continue;
            const ConfigEntry *entry = config_resolve(tree, (ConfigKeyId)key, tab_id, site);
            const char *value = entry ? entry->value : row->default_value;
            if (!row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, row->name, "%s", shown_value(key, value))) {
                row_close(sink);
                continue;
            }
            row_leaf(sink, ROW_NOTE, 0, row->description, NULL);
            if (row->type == CONFIG_SWITCH)
                row_leaf(sink, ROW_TEXT, 0, "takes", "on or off");
            else if (row->type == CONFIG_CHOICE)
                row_leaf(sink, ROW_TEXT, 0, "takes", "one of: %s", row->choices);
            else
                row_leaf(sink, ROW_TEXT, 0, "takes", "text");
            row_leaf(sink, ROW_TEXT, 0, "set per", "%s%s%s", (row->scopes & CONFIG_SCOPE_GLOBAL) ? "global " : "",
                     (row->scopes & CONFIG_SCOPE_SITE) ? "site " : "", (row->scopes & CONFIG_SCOPE_TAB) ? "tab" : "");
            row_leaf(sink, ROW_TEXT, 0, "default", "%s", shown_value(key, row->default_value));
            if (!entry) {
                row_leaf(sink, ROW_TEXT, 0, "from", "the default");
            } else if (entry->scope == CONFIG_SCOPE_TAB) {
                row_leaf(sink, ROW_TEXT, 0, "from", "tab %u's entry", entry->tab);
            } else if (entry->scope == CONFIG_SCOPE_SITE) {
                row_leaf(sink, ROW_TEXT, 0, "from", "%s %s%s", entry->shipped ? "shipped entry for" : "site entry for", entry->target,
                         site && strcmp(entry->target, site) == 0 ? " (this exact host)" : " (the registrable domain)");
            } else {
                row_leaf(sink, ROW_TEXT, 0, "from", "%s", entry->shipped ? "shipped with the browser" : "your global setting");
            }
            if (row->scopes & CONFIG_SCOPE_GLOBAL) {
                // The global value: what every page gets without a site or tab entry.
                const ConfigEntry *global = config_resolve(tree, (ConfigKeyId)key, 0, NULL);
                int user_global = 0;
                for (uint32_t index = 0; index < tree->count; index++) {
                    const ConfigEntry *candidate = &tree->entries[index];
                    user_global |= candidate->key == key && candidate->scope == CONFIG_SCOPE_GLOBAL && !candidate->shipped;
                }
                edit_row(sink, "global", ROW_EDIT_SET, CONFIG_SCOPE_GLOBAL, NULL, key, global ? global->value : row->default_value, "Set");
                if (user_global)
                    edit_row(sink, "reset", ROW_EDIT_REMOVE, CONFIG_SCOPE_GLOBAL, NULL, key, NULL, "Reset to default");
            }
            row_close(sink);
        }
    }
    row_close(sink);

    // #106: the panel layout in effect, a line per panel as config.txt writes it, and where each
    // came from. Read only here: the panel.* commands edit it (and panel.reset puts it back).
    if (matches_filter(filter, "layout") || matches_filter(filter, "panel")) {
        PanelTree layout;
        panel_tree_from_config(tree, context->scratch, 1000, 1000, 1, &layout);
        const char *mode = layout.root < 0 ? "none (no layout lines)" : layout.user_only ? "yours (config.txt), whole"
                           : layout.fallback                         ? "the default: config.txt's lines could not be used"
                                                                     : "the default, with your lines in their places";
        if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "layout", "%s", mode)) {
            for (uint32_t index = 0; index < tree->count; index++) {
                const ConfigEntry *entry = &tree->entries[index];
                if (entry->key != CONFIG_LAYOUT || entry->scope != CONFIG_SCOPE_PANEL)
                    continue;
                int shadowed = 0;
                if (entry->shipped) {
                    // A shipped line is in effect unless the user's lines are, whole, or one of them has its id.
                    shadowed = layout.user_only && !layout.fallback;
                    for (uint32_t other = 0; other < tree->count && !shadowed && !layout.fallback; other++) {
                        const ConfigEntry *candidate = &tree->entries[other];
                        shadowed = !candidate->shipped && candidate->key == CONFIG_LAYOUT && candidate->scope == CONFIG_SCOPE_PANEL &&
                                   candidate->tab == entry->tab;
                    }
                } else {
                    shadowed = layout.fallback;
                }
                row_leaf_named(sink, shadowed ? ROW_NOTE : ROW_CODE, 0, entry->value, "panel %u%s", entry->tab,
                               entry->shipped ? (shadowed ? " (shipped, not in effect)" : " (shipped)") : shadowed ? " (yours, not used)" : " (yours)");
            }
            // What the lines say that the tree could not use (about:log has it too).
            size_t at = 0;
            while (at < layout.problems_length) {
                const char *line = layout.problems + at;
                const char *end = memchr(line, '\n', layout.problems_length - at);
                size_t length = end ? (size_t)(end - line) : layout.problems_length - at;
                row_leaf_named(sink, ROW_GONE, 0, NULL, "%.*s", (int)length, line);
                at += length + 1;
            }
        }
        row_close(sink);
    }

    // Every site and tab entry, grouped by site, then by tab. Site entries (user and shipped)
    // by host, then the key table's order, the user's before the shipped: an insertion sort over
    // indices (a profile holds dozens of entries, not thousands).
    uint32_t *order = arena_push(context->scratch, (tree->count ? tree->count : 1) * sizeof *order);
    uint32_t site_count = 0;
    for (uint32_t index = 0; order && index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (entry->key == CONFIG_COMMENT || entry->scope != CONFIG_SCOPE_SITE)
            continue;
        uint32_t place = site_count++;
        while (place > 0) {
            const ConfigEntry *before = &tree->entries[order[place - 1]];
            int compared = strcmp(before->target, entry->target);
            if (compared == 0)
                compared = before->key != entry->key ? (int)before->key - (int)entry->key : (int)before->shipped - (int)entry->shipped;
            if (compared <= 0)
                break;
            order[place] = order[place - 1];
            place--;
        }
        order[place] = index;
    }
    uint32_t entries_shown = 0;
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "site and tab entries", NULL)) {
        uint32_t index = 0;
        while (index < site_count) {
            const char *group = tree->entries[order[index]].target;
            uint32_t group_end = index;
            uint32_t matching = 0;
            while (group_end < site_count && strcmp(tree->entries[order[group_end]].target, group) == 0) {
                const ConfigEntry *entry = &tree->entries[order[group_end]];
                matching += matches_filter(filter, entry->target) || matches_filter(filter, config_keys[entry->key].name);
                group_end++;
            }
            if (matching) {
                char name[300];
                snprintf(name, sizeof name, "site %s", group);
                if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, name, NULL)) {
                    for (uint32_t at = index; at < group_end; at++) {
                        const ConfigEntry *entry = &tree->entries[order[at]];
                        if (matches_filter(filter, entry->target) || matches_filter(filter, config_keys[entry->key].name))
                            entry_rows(sink, entry, entry->target);
                    }
                }
                row_close(sink);
                entries_shown += matching;
            }
            index = group_end;
        }
        for (uint32_t tab_index = 0; tab_index < browser->tab_count; tab_index++) {
            uint32_t id = browser->tabs[tab_index]->id;
            char target[16];
            snprintf(target, sizeof target, "%u", id);
            uint32_t matching = 0;
            for (uint32_t at = 0; at < tree->count; at++) {
                const ConfigEntry *entry = &tree->entries[at];
                matching += entry->key != CONFIG_COMMENT && entry->scope == CONFIG_SCOPE_TAB && entry->tab == id &&
                            matches_filter(filter, config_keys[entry->key].name);
            }
            if (!matching)
                continue;
            char name[64];
            snprintf(name, sizeof name, "tab %u (until it closes; never written)", id);
            if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, name, NULL)) {
                for (uint32_t at = 0; at < tree->count; at++) {
                    const ConfigEntry *entry = &tree->entries[at];
                    if (entry->key != CONFIG_COMMENT && entry->scope == CONFIG_SCOPE_TAB && entry->tab == id &&
                        matches_filter(filter, config_keys[entry->key].name))
                        entry_rows(sink, entry, target);
                }
            }
            row_close(sink);
            entries_shown += matching;
        }
        if (!entries_shown)
            row_leaf(sink, ROW_NOTE, 0, filter[0] ? "No entry matches the filter." : "No site or tab entries.", NULL);
    }
    row_close(sink);

    // A new site entry: everything typed, checked by the file's own grammar.
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "add a site entry", NULL)) {
        edit_row(sink, "add", ROW_EDIT_ADD, CONFIG_SCOPE_SITE, site ? site : "", CONFIG_JAVASCRIPT, NULL, "Add");
        row_leaf(sink, ROW_NOTE, 0,
                 "An entry for a registrable domain (example.com) covers its subdomains; one for an exact host (m.example.com) wins over it.",
                 NULL);
    }
    row_close(sink);

    // The file, and what went wrong reading it.
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "the file", NULL)) {
        char path[1100];
        if (!browser->files_directory || file_path(path, sizeof path, browser->files_directory, CONFIG_FILE_NAME) != 0) {
            row_leaf(sink, ROW_NOTE, 0, "This run has no files directory (tests and tools): the settings live in memory and are not written.", NULL);
        } else {
            row_leaf(sink, ROW_CODE, 0, "path", "%s", path);
            row_leaf(sink, ROW_NOTE, 0,
                     "Your entries and comments, one per line, rewritten after every change made here or by a command; shipped and tab entries "
                     "are not in it.",
                     NULL);
            struct stat status;
            if (file_path(path, sizeof path, browser->files_directory, CONFIG_BAD_FILE_NAME) == 0 && stat(path, &status) == 0)
                row_leaf(sink, ROW_CODE, 0, "config.bad (a config.txt that did not parse, kept as it was)", "%s", path);
        }
        char *text = NULL;
        size_t length = log_text(context->scratch, &text);
        size_t end = length;
        const char *line = NULL;
        size_t line_length = 0;
        uint32_t errors = 0;
        while (text && previous_log_line(text, &end, &line, &line_length)) {
            LogLine parsed;
            split_log_line(line, line_length, &parsed);
            if (parsed.lengths[4] != 6 || memcmp(parsed.fields[4], "config", 6) != 0)
                continue;
            errors++;
            Text name = {{0}, 0};
            text_put(&name, "reading it failed at ");
            if (parsed.lengths[0] >= 19)
                text_add(&name, parsed.fields[0] + 11, 8);
            row_leaf(sink, ROW_GONE, 0, name.bytes, "%.*s", (int)(parsed.message_length < 700 ? parsed.message_length : 700), parsed.message);
        }
        if (!errors)
            row_leaf(sink, ROW_NOTE, 0, "No errors reading it in this run (about:log keeps the last of them).", NULL);
    }
    row_close(sink);
}

// ---- browser.downloads (#134) ------------------------------------------------------------------------

static void source_downloads(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    row_leaf(sink, ROW_NOTE, 0,
             "Answers saved instead of shown: an attachment, a type this browser cannot show, or a link with a download attribute. Files go to "
             "the platform's download folder and are never written over: a taken name gets \"(1)\", \"(2)\"... Newest last.",
             NULL);
    if (browser->download_count == 0) {
        row_leaf(sink, ROW_NOTE, 0, "Nothing downloaded since the browser started.", NULL);
        return;
    }
    for (uint32_t index = 0; index < browser->download_count; index++) {
        const BrowserDownload *entry = &browser->downloads[index];
        Text state = {{0}, 0};
        if (entry->state == DOWNLOAD_ACTIVE) {
            if (entry->expected)
                text_format(&state, "downloading, %u %%", (unsigned)(entry->received * 100 / entry->expected));
            else
                text_put(&state, "downloading");
        } else if (entry->state == DOWNLOAD_DONE) {
            text_format(&state, "done in %lld ms", (long long)(entry->ended_ms - entry->started_ms));
        } else {
            text_format(&state, "failed: %s", entry->error);
        }
        if (row_open_id(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, entry->id, entry->name, "%s", state.bytes)) {
            Text received = {{0}, 0};
            Text expected = {{0}, 0};
            if (entry->expected)
                row_leaf(sink, ROW_NUMBER, 0, "size", "%s of %s", size_text(&received, entry->received), size_text(&expected, entry->expected));
            else
                row_leaf(sink, ROW_NUMBER, 0, "size", "%s", size_text(&received, entry->received));
            if (entry->path[0])
                row_leaf(sink, ROW_CODE, 0, "where", "%s", entry->path);
            else if (entry->buffered)
                row_leaf(sink, ROW_TEXT, 0, "where", "handed to the system (share sheet)");
            row_leaf(sink, ROW_CODE, 0, "from", "%s", entry->url);
            if (entry->path[0] && entry->state == DOWNLOAD_DONE && browser->platform.download_reveal) {
                row_leaf(sink, ROW_LINK, 0, "show in folder", NULL);
                link_last(sink, "about:downloads?tab=%u&reveal=%u", context->tab_id, entry->id);
            }
        }
        row_close(sink);
    }
}

// ---- browser.tabs ----------------------------------------------------------------------------------

static void tab_title(Text *text, BrowserTab *tab);

static void source_tabs(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    BrowserTab *active = browser_active(browser);
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        char name[48];
        snprintf(name, sizeof name, "tab %u%s", tab->id, tab == active ? " (active)" : "");
        Text title = {{0}, 0};
        tab_title(&title, tab);
        if (row_open_id(sink, ROW_TEXT, (uint8_t)(tab == context->tab ? ROW_MINE : 0), tab->id, name, "%s", title.bytes)) {
            row_leaf(sink, ROW_CODE, 0, "url", "%s", tab->js ? js_tab_url(tab->js) : "");
            row_leaf(sink, ROW_TEXT, 0, "loading", "%s", tab->load ? "yes" : "no");
            row_leaf(sink, ROW_LINK, 0, "inspect", NULL);
            link_last(sink, "about:about?tab=%u%.0u", tab->id, 0);
        }
        row_close(sink);
    }
}

// ---- sources (about:about) -------------------------------------------------------------------------

// What a tab shows right now: its document's own title. Not the tab's history entry: when an
// about: page is opened in the tab it inspects, the entry is already the about: URL while the
// old page is still the one shown. Read from the first HTML <title>'s text in place:
// document_title would take a block from the inspected page's arena, and sources only look.
static void tab_title(Text *text, BrowserTab *tab)
{
    const Document *document = tab->js ? js_tab_document(tab->js) : NULL;
    size_t before = text->length;
    for (uint32_t node = DOCUMENT_NODE_INDEX; document && node != NODE_NONE; node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        const Node *item = &document->nodes[node];
        if (item->kind != NODE_ELEMENT || item->tag != TAG_TITLE || (item->flags & NODE_FLAG_SVG))
            continue;
        for (uint32_t child = item->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (document->nodes[child].kind == NODE_TEXT)
                text_add(text, document->strings + document->nodes[child].data_offset,
                         document->nodes[child].data_length < 120 ? document->nodes[child].data_length : 120);
        }
        break;
    }
    if (text->length == before)
        text_put(text, "(no title)");
}

void source_tab_identity(BrowserTab *tab, char *output, size_t capacity)
{
    Text text = {{0}, 0};
    tab_title(&text, tab);
    snprintf(output, capacity, "%s", text.bytes);
}

static void source_sources(RowSink *sink, const SourceContext *context)
{
    Browser *browser = context->browser;
    // The build first (#134): what to quote in a bug report.
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "This browser", NULL)) {
        row_leaf(sink, ROW_CODE, 0, "build", "%s", browser->build_label);
        row_leaf(sink, ROW_NOTE, 0, "the git commit it was built from (releases are named by it: browser-<build>.apk / .exe / -linux)", NULL);
        if (browser->build_platform[0])
            row_leaf(sink, ROW_CODE, 0, "platform", "%s", browser->build_platform);
        row_leaf(sink, ROW_CODE, 0, "user agent", "%s", browser->honest_user_agent ? browser->honest_user_agent : "");
        row_leaf(sink, ROW_TEXT, 0, "JavaScript", "QuickJS-ng %d.%d.%d", QJS_VERSION_MAJOR, QJS_VERSION_MINOR, QJS_VERSION_PATCH);
        row_leaf(sink, ROW_NOTE, 0,
                 "Engine: its own HTML parser, CSS cascade with flex and grid layout, a software renderer on the desktop, Web Workers, media "
                 "through the platform's decoders, a compiled-script cache, saved pages for offline, downloads to files.",
                 NULL);
    }
    row_close(sink);
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "pages", NULL)) {
        row_leaf(sink, ROW_NOTE, 0,
                 "Views of the browser core's own state, as rows of one table: a page here, or a panel beside the page (panel.add <source>). "
                 "They only look; about:config also changes settings, through its own forms only.",
                 NULL);
        for (uint32_t index = 0; index < about_page_count; index++) {
            char name[48];
            snprintf(name, sizeof name, "about:%s", about_pages[index].name);
            row_leaf(sink, ROW_LINK, 0, name, "%s \xC2\xB7 %s", about_pages[index].source, about_pages[index].question);
            Row *row = row_last(sink);
            if (row)
                row->link = row_format(sink, "about:%s?tab=%u", about_pages[index].name, context->tab_id);
        }
    }
    row_close(sink);
    if (row_open(sink, ROW_TEXT, 0, "sources a panel can show", NULL)) {
        for (uint32_t index = 0; index < source_count; index++)
            row_leaf(sink, ROW_CODE, 0, source_table[index].name, "%s", source_table[index].question);
    }
    row_close(sink);
    if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "tabs", NULL)) {
        for (uint32_t index = 0; index < browser->tab_count; index++) {
            BrowserTab *tab = browser->tabs[index];
            Text name = {{0}, 0};
            text_format(&name, "tab %u \xC2\xB7 ", tab->id);
            tab_title(&name, tab);
            row_leaf(sink, ROW_LINK, (uint8_t)(tab == context->tab ? ROW_MINE : 0), name.bytes, "%s", tab->js ? js_tab_url(tab->js) : "");
            link_last(sink, "about:about?tab=%u%.0u", tab->id, 0);
        }
    }
    row_close(sink);
}

// ---- the table of sources ---------------------------------------------------------------------------

const Source source_table[] = {
    {"tab.dom", SOURCE_TAB_PAGE, "What is in the page's document, and which computed style did each element get?", source_dom},
    {"tab.layout", SOURCE_TAB_PAGE, "Where did layout put each box, and how big is it?", source_layout},
    {"tab.displaylist", SOURCE_TAB_PAGE, "What exactly is drawn, in paint order: kind, rect, clip, colour?", source_displaylist},
    {"tab.media", SOURCE_TAB_PAGE, "Which media elements play what: state, buffered ranges, decoders, frames shown and dropped?", source_media},
    {"tab.timing", SOURCE_TAB_PAGE, "Where did the page's load time go, and what has the engine counted so far?", source_timing},
    {"tab.network", SOURCE_TAB, "Which requests did this page make: what, from whom, how big, how long, and what went wrong?", net_rows},
    {"tab.log", SOURCE_BROWSER, "What went wrong: uncaught errors, console.error, missing web APIs, network and HTTP failures?", source_log},
    {"config", SOURCE_BROWSER, "Which settings are in effect for this tab's site, where does each come from?", source_config},
    {"browser.tabs", SOURCE_BROWSER, "Which tabs are open, what each shows, which is active?", source_tabs},
    {"browser.memory", SOURCE_BROWSER, "Which arenas hold how much, per lifetime, and the most each ever held?", source_memory},
    {"browser.fetch", SOURCE_BROWSER, "Which requests are in flight or cancelled, how many were made, how many bytes came in?", source_fetch},
    {"browser.scriptcache", SOURCE_BROWSER, "Which scripts skip compiling, how often the cache hits, what waits to be written?", source_scriptcache},
    {"browser.workers", SOURCE_BROWSER, "Which Web Workers run, and for which page?", source_workers},
    {"browser.downloads", SOURCE_BROWSER, "What was saved, where, how big, and did it finish?", source_downloads},
    {"sources", SOURCE_BROWSER, "Which pages and sources there are, which build this is, and every tab.", source_sources},
};
const uint32_t source_count = sizeof source_table / sizeof source_table[0];

int32_t source_find(const char *name, size_t length)
{
    for (uint32_t index = 0; index < source_count; index++) {
        if (strlen(source_table[index].name) == length && memcmp(source_table[index].name, name, length) == 0)
            return (int32_t)index;
    }
    return -1;
}

void source_rows(int32_t index, RowSink *sink, const SourceContext *context)
{
    if (index < 0 || (uint32_t)index >= source_count) {
        row_leaf(sink, ROW_GONE, 0, "no such source (panel.add lists them; about:about too)", NULL);
        return;
    }
    const Source *source = &source_table[index];
    // A tab-bound source whose tab is gone says so instead of reading anything: the panel and
    // the page hold the tab's id, never a pointer, so a closed tab is a lookup that finds nothing.
    if (source->target != SOURCE_BROWSER && !context->tab) {
        row_leaf_named(sink, ROW_GONE, 0, NULL, "no tab %u (closed, or it never existed)", context->tab_id);
        return;
    }
    if (source->target == SOURCE_TAB_PAGE && (!context->tab->js || !js_tab_document(context->tab->js))) {
        row_leaf_named(sink, ROW_GONE, 0, NULL, "tab %u shows no page", context->tab_id);
        return;
    }
    source->rows(sink, context);
}
