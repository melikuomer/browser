// The about: pages (#84): views of the core's own state, rendered by the engine itself. Each
// page is one function below that walks one structure (the DOM, the box tree, the display
// list, the arenas, the fetch table, the bytecode cache, the error log) into an HTML table.
// The HTML is written into the page load's arena, the same lifetime a network response has,
// and goes through the parser, the cascade and layout like any page: every about: page is an
// engine test too.
//
// Only looking. A page reads the tab it inspects and never writes to it. Geometry comes from a
// layout pass of the inspected document into this load's arena, at the width the tab was last
// laid out at: style_compute then finds nothing stale and changes nothing, and the tab's next
// layout draws exactly what it drew before (tests/test_about.c compares the bytes). The pages
// are snapshots: reload one to look again.
//
// Cost when no about: page is open: nothing runs here. The hooks elsewhere are a 6-byte
// compare per navigation (browser_load.c), a compare per arena_reset (the high-water mark), two
// counter adds per fetch answer and four clock stores per page load (about:timing). PROGRESS.md
// "#84" has the A/B.
//
// No scripts in these pages, and every byte that came from a web page goes through
// write_escaped: a page's text is shown, never parsed as markup.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "browser_internal.h"
#include "error_log.h"
#include "media_player.h"
#include "os.h"
#include "quickjs.h"
#include "script_cache.h"
#include "style.h"
#include "timing.h"
#include "url.h"

// Past this much HTML the writer drops the rest and the page says so. A page of this size
// parses and lays out in tens of ms on the host; the phone is slower (not measured).
#define ABOUT_HTML_LIMIT ((size_t)4 << 20)
// Rows per page: past it, a link continues where the page stopped.
#define ABOUT_ROW_LIMIT 3000
// about:dom nests <details> this deep below its root; a deeper element is a link that roots
// the tree there. Each level indents, and a 412 px phone has room for about this many.
#define ABOUT_DEPTH_LIMIT 24
// <details open> for the first levels, closed below: a closed one lays out its summary only.
#define ABOUT_OPEN_DEPTH 2
// about:layout's wireframe: at most this many boxes, drawn this many px wide.
#define WIREFRAME_BOXES 800
#define WIREFRAME_WIDTH 380.0f
#define WIREFRAME_FIT 900.0f
#define WIREFRAME_HEIGHT_LIMIT 1400.0f
#define SCRIPT_CACHE_ROWS 500

typedef struct AboutWriter {
    Arena *arena;
    char *bytes;
    size_t length;
    size_t capacity;
    size_t limit;   // ABOUT_HTML_LIMIT less room for the page's last lines
    int truncated;  // limit reached: later writes are dropped
} AboutWriter;

static void write_bytes(AboutWriter *writer, const char *text, size_t length)
{
    if (writer->truncated)
        return;
    if (writer->length + length + 1 > writer->limit) {
        writer->truncated = 1;
        return;
    }
    if (writer->length + length + 1 > writer->capacity) {
        size_t capacity = writer->capacity ? writer->capacity : 64 * 1024;
        while (capacity < writer->length + length + 1)
            capacity *= 2;
        char *grown = arena_resize(writer->arena, writer->bytes, capacity);
        if (!grown) {
            writer->truncated = 1;
            return;
        }
        writer->bytes = grown;
        writer->capacity = capacity;
    }
    memcpy(writer->bytes + writer->length, text, length);
    writer->length += length;
    writer->bytes[writer->length] = 0;
}

static void write_text(AboutWriter *writer, const char *text)
{
    write_bytes(writer, text, strlen(text));
}

// For the page's own markup and numbers only: never with a string that came from a web page.
static void write_format(AboutWriter *writer, const char *format, ...)
{
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (count > 0)
        write_bytes(writer, line, (size_t)count < sizeof line ? (size_t)count : sizeof line - 1);
}

// Text from anywhere, as HTML text or an attribute value: markup characters escaped, control
// bytes and whitespace runs as one space, cut at limit bytes (on a UTF-8 boundary) with an
// ellipsis.
static void write_escaped(AboutWriter *writer, const char *text, size_t length, size_t limit)
{
    int cut = 0;
    if (length > limit) {
        length = limit;
        while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80)
            length--;
        cut = 1;
    }
    size_t start = 0;
    int last_space = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        const char *replacement = NULL;
        if (byte == '&')
            replacement = "&amp;";
        else if (byte == '<')
            replacement = "&lt;";
        else if (byte == '>')
            replacement = "&gt;";
        else if (byte == '"')
            replacement = "&quot;";
        else if (byte == '\'')
            replacement = "&#39;";
        else if (byte <= 0x20 || byte == 0x7F)
            replacement = last_space ? "" : " ";
        last_space = byte <= 0x20 || byte == 0x7F;
        if (!replacement)
            continue;
        write_bytes(writer, text + start, index - start);
        write_text(writer, replacement);
        start = index + 1;
    }
    write_bytes(writer, text + start, length - start);
    if (cut)
        write_text(writer, "\xE2\x80\xA6");
}

// Short enough for a narrow number column: "912 B", "17.5 KB", "6.0 MB".
static void write_size(AboutWriter *writer, uint64_t bytes)
{
    if (bytes < 1024)
        write_format(writer, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024)
        write_format(writer, "%.1f KB", (double)bytes / 1024.0);
    else
        write_format(writer, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

// An ARGB colour as a swatch and its CSS text.
static void write_color(AboutWriter *writer, uint32_t argb)
{
    uint32_t alpha = argb >> 24;
    uint32_t red = (argb >> 16) & 0xFF;
    uint32_t green = (argb >> 8) & 0xFF;
    uint32_t blue = argb & 0xFF;
    char css[48];
    if (alpha == 0)
        snprintf(css, sizeof css, "transparent");
    else if (alpha == 255)
        snprintf(css, sizeof css, "#%02x%02x%02x", red, green, blue);
    else
        snprintf(css, sizeof css, "rgba(%u,%u,%u,%.2f)", red, green, blue, alpha / 255.0);
    write_format(writer, "<span class=sw style=\"background:%s\"></span>%s", css, css);
}

static void write_length(AboutWriter *writer, const Length *length)
{
    if (length->kind == LENGTH_AUTO) {
        write_text(writer, "auto");
        return;
    }
    if (length->kind == LENGTH_NONE) {
        write_text(writer, "none");
        return;
    }
    if (length->percent != 0 && length->px != 0)
        write_format(writer, "%gpx+%g%%", length->px, length->percent);
    else if (length->percent != 0)
        write_format(writer, "%g%%", length->percent);
    else
        write_format(writer, "%g", length->px);
}

// margin/padding/inset as "m 8" when all four sides agree, "m 0 8 0 8" otherwise; nothing
// when all are zero.
static void write_sides(AboutWriter *writer, const char *label, const Length sides[4], int *separator)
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
    write_text(writer, *separator ? " \xC2\xB7 " : "");
    *separator = 1;
    write_text(writer, label);
    for (int side = 0; side < (all_same ? 1 : 4); side++) {
        write_text(writer, " ");
        write_length(writer, &sides[side]);
    }
}

// The computed style an element got, as one compact line: what differs from the initial
// values, plus display, font size and colour always.
static void write_style(AboutWriter *writer, const Document *document, uint32_t node)
{
    const ComputedStyle *style = style_of(document, node);
    if (!style) {
        write_text(writer, "no computed style (never laid out)");
        return;
    }
    static const char *const positions[] = {"static", "relative", "absolute", "fixed", "sticky"};
    static const char *const overflows[] = {"visible", "hidden", "auto", "scroll", "clip"};
    static const char *const directions[] = {"row", "row-reverse", "column", "column-reverse"};
    write_text(writer, layout_display_name(document, node));
    int separator = 1;
    if (style->position != POSITION_STATIC && style->position < 5)
        write_format(writer, " \xC2\xB7 %s", positions[style->position]);
    if (style->float_side)
        write_format(writer, " \xC2\xB7 float %s", style->float_side == 1 ? "left" : "right");
    write_format(writer, " \xC2\xB7 %.4gpx", style->font_size);
    if (style->font_weight != 400)
        write_format(writer, " %u", style->font_weight);
    if (style->italic)
        write_text(writer, " italic");
    write_text(writer, " \xC2\xB7 ");
    write_color(writer, style->color);
    if (style->background_color >> 24) {
        write_text(writer, " on ");
        write_color(writer, style->background_color);
    }
    if (style->width.kind != LENGTH_AUTO) {
        write_text(writer, " \xC2\xB7 w ");
        write_length(writer, &style->width);
    }
    if (style->height.kind != LENGTH_AUTO) {
        write_text(writer, " \xC2\xB7 h ");
        write_length(writer, &style->height);
    }
    write_sides(writer, "m", style->margin, &separator);
    write_sides(writer, "p", style->padding, &separator);
    if (style->border_width[0] || style->border_width[1] || style->border_width[2] || style->border_width[3])
        write_format(writer, " \xC2\xB7 border %g %g %g %g", style->border_width[0], style->border_width[1], style->border_width[2],
                     style->border_width[3]);
    if (style->position != POSITION_STATIC)
        write_sides(writer, "inset", style->inset, &separator);
    if ((style->overflow_x || style->overflow_y) && style->overflow_x < 5 && style->overflow_y < 5)
        write_format(writer, " \xC2\xB7 overflow %s %s", overflows[style->overflow_x], overflows[style->overflow_y]);
    if (style->display == STYLE_DISPLAY_FLEX || style->display == STYLE_DISPLAY_INLINE_FLEX)
        write_format(writer, " \xC2\xB7 %s%s", style->flex_direction < 4 ? directions[style->flex_direction] : "?",
                     style->flex_wrap ? " wrap" : "");
    if (style->flex_grow != 0 || style->flex_shrink != 1)
        write_format(writer, " \xC2\xB7 flex %g %g", style->flex_grow, style->flex_shrink);
    if (!style->z_index_auto)
        write_format(writer, " \xC2\xB7 z %d", style->z_index);
    if (style->opacity < 1)
        write_format(writer, " \xC2\xB7 opacity %g", style->opacity);
    if (!style->visible)
        write_text(writer, " \xC2\xB7 hidden");
}

// "<div#main.a.b>", the way a selector would name it, cut to fit a row.
static void write_tag(AboutWriter *writer, const Document *document, uint32_t node)
{
    size_t name_length = 0;
    const char *name = document_element_name(document, node, &name_length);
    write_text(writer, "&lt;");
    write_escaped(writer, name, name_length, 40);
    size_t length = 0;
    const char *id = document_attribute(document, node, "id", &length);
    if (id && length) {
        write_text(writer, "#");
        write_escaped(writer, id, length, 40);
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
            write_text(writer, ".");
            write_escaped(writer, classes + at, end - at, 40);
            written += end - at;
        }
        at = end;
    }
    write_text(writer, "&gt;");
}

// ---- the request -------------------------------------------------------------------------------

typedef struct AboutRequest {
    char name[32];        // lowercased, "" for "about:"
    uint32_t tab;
    int has_tab;
    uint32_t node;        // NODE_NONE: the document
    uint32_t from;        // NODE_NONE / 0: from the start
    int has_from;
    // about:config: lowercase letters, digits, ". - _ :" and spaces only (anything else is
    // dropped), so it goes back into the URL and the page without escaping.
    char filter[64];
    // about:downloads?reveal=<id>: show that download's folder (#134). A one-shot action: the
    // canonical URL leaves it out, so a reload or a restored session never repeats it.
    uint32_t reveal;
} AboutRequest;

// One caller, kept apart because it is the trust boundary: the URL is typed, comes from a link
// or from a restored session, and every field is bounded here (the name to 31 bytes, numbers
// to 32 bits; anything else in the query is ignored).
static void parse_request(const char *url, AboutRequest *request)
{
    memset(request, 0, sizeof *request);
    request->node = NODE_NONE;
    request->from = NODE_NONE;
    const char *at = url + 6;
    size_t name_length = 0;
    while (at[name_length] && at[name_length] != '?' && at[name_length] != '#' && (unsigned char)at[name_length] > 0x20)
        name_length++;
    for (size_t index = 0; index < name_length && index < sizeof request->name - 1; index++) {
        char character = at[index];
        request->name[index] = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
    }
    if (at[name_length] != '?')
        return;
    const char *query = at + name_length + 1;
    while (*query && *query != '#') {
        size_t key_length = 0;
        while (query[key_length] && query[key_length] != '=' && query[key_length] != '&' && query[key_length] != '#')
            key_length++;
        const char *value = query[key_length] == '=' ? query + key_length + 1 : NULL;
        char *end = NULL;
        unsigned long number = value ? strtoul(value, &end, 10) : 0;
        int numeric = value && end && end != value && number <= UINT32_MAX;
        if (numeric && key_length == 3 && memcmp(query, "tab", 3) == 0) {
            request->tab = (uint32_t)number;
            request->has_tab = 1;
        } else if (numeric && key_length == 4 && memcmp(query, "node", 4) == 0) {
            request->node = (uint32_t)number;
        } else if (numeric && key_length == 6 && memcmp(query, "reveal", 6) == 0) {
            request->reveal = (uint32_t)number;
        } else if (numeric && key_length == 4 && memcmp(query, "from", 4) == 0) {
            request->from = (uint32_t)number;
            request->has_from = 1;
        } else if (value && key_length == 6 && memcmp(query, "filter", 6) == 0) {
            size_t used = 0;
            for (const char *at = value; *at && *at != '&' && *at != '#' && used + 1 < sizeof request->filter; at++) {
                char character = *at == '+' ? ' ' : *at;
                if (character == '%' && at[1] && at[2]) {
                    char hex[3] = {at[1], at[2], 0};
                    character = (char)strtoul(hex, NULL, 16);
                    at += 2;
                }
                character = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
                int kept = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' ||
                           character == '-' || character == '_' || character == ':' || character == ' ';
                if (kept)
                    request->filter[used++] = character;
            }
            request->filter[used] = 0;
        }
        while (*query && *query != '&' && *query != '#')
            query++;
        if (*query == '&')
            query++;
    }
}

const AboutPage about_pages[] = {
    {"dom", "What is in the page's document, and which computed style did each element get?"},
    {"layout", "Where did layout put each box, and how big is it?"},
    {"displaylist", "What exactly is drawn, in paint order: kind, rect, clip, colour?"},
    {"memory", "Which arenas hold how much, per lifetime, and the most each ever held?"},
    {"fetch", "Which requests are in flight or cancelled, how many were made, how many bytes came in?"},
    {"scriptcache", "Which scripts skip compiling, how often the cache hits, what waits to be written?"},
    {"workers", "Which Web Workers run, and for which page?"},
    {"media", "Which media elements play what: state, buffered ranges, decoders, frames shown and dropped?"},
    {"timing", "Where did the page's load time go, and what has the engine counted so far?"},
    {"log", "What went wrong: uncaught errors, console.error, missing web APIs, network and HTTP failures?"},
    {"config", "Which settings are in effect for this tab's site, where does each come from? Change them here."},
    {"downloads", "What was saved, where, how big, and did it finish?"},
    {"about", "Which pages there are, and which tab they look at."},
};
const uint32_t about_page_count = sizeof about_pages / sizeof about_pages[0];

// What a tab shows right now: its document's own title and URL. Not the tab's history entry:
// when an about: page is opened in the tab it inspects, the entry is already the about: URL
// while the old page is still the one shown.
// The title is read from the first HTML <title>'s text in place: document_title would take a
// block from the inspected page's arena, and these pages only look.
static void write_tab_identity(AboutWriter *writer, BrowserTab *tab)
{
    const Document *document = tab->js ? js_tab_document(tab->js) : NULL;
    write_format(writer, "tab %u \xC2\xB7 <b>", tab->id);
    size_t before = writer->length;
    for (uint32_t node = DOCUMENT_NODE_INDEX; document && node != NODE_NONE; node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        const Node *item = &document->nodes[node];
        if (item->kind != NODE_ELEMENT || item->tag != TAG_TITLE || (item->flags & NODE_FLAG_SVG))
            continue;
        for (uint32_t child = item->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (document->nodes[child].kind == NODE_TEXT)
                write_escaped(writer, document->strings + document->nodes[child].data_offset, document->nodes[child].data_length, 120);
        }
        break;
    }
    if (writer->length == before)
        write_text(writer, "(no title)");
    write_text(writer, "</b> \xC2\xB7 <span class=m>");
    const char *url = tab->js ? js_tab_url(tab->js) : "";
    write_escaped(writer, url, strlen(url), 300);
    write_text(writer, "</span>");
}

static const char about_style[] =
    "body{margin:8px;font-family:sans-serif;font-size:13px;line-height:1.4;color:#1d1d1f;background:#fff}"
    "h1{font-size:18px;margin:0 0 2px 0}"
    "h2{font-size:15px;margin:12px 0 4px 0}"
    "#inspected{margin:0 0 6px 0;color:#444;font-size:12px}"
    "nav{margin:0 0 8px 0;font-size:12px;line-height:24px}"
    "nav a{display:inline-block;margin:0 4px 0 0;padding:0 6px;border:1px solid #c9cbd6;border-radius:4px;color:#1a4fb4;"
    "text-decoration:none;line-height:20px}"
    "nav a.here{background:#1a4fb4;color:#fff;border-color:#1a4fb4}"
    "table{border-collapse:collapse;width:100%;font-size:12px}"
    "th,td{border-bottom:1px solid #e4e4ea;padding:2px 3px;text-align:left;vertical-align:top}"
    "th{background:#f2f2f6;font-weight:bold}"
    "td.n,th.n{text-align:right;white-space:nowrap}"
    ".m{font-family:monospace;font-size:11px;word-break:break-all}"
    ".sw{display:inline-block;width:9px;height:9px;border:1px solid #999;margin:0 3px 0 0}"
    ".note{color:#555;font-size:12px}"
    "details{margin:0 0 0 6px;padding:0 0 0 4px;border-left:1px solid #d8d8e4}"
    "summary{font-weight:normal}"
    ".leaf,.text{margin:0 0 0 12px}"
    ".tag{color:#7a1fa2;font-family:monospace;font-size:12px;word-break:break-all}"
    ".style{color:#555;font-family:monospace;font-size:11px;word-break:break-all}"
    ".text{color:#2a6b2a;font-family:monospace;font-size:11px;word-break:break-all}"
    "a.k{color:#888;font-size:11px;text-decoration:none}"
    "a.tag{text-decoration:none}"
    "tr.mine td{font-weight:bold}"
    "form.edit{display:inline}"
    "input{font-size:12px;margin:1px 4px 1px 0}"
    "input.chosen{font-weight:bold;background:#1a4fb4;color:#fff}"
    "#outcome{padding:4px 6px;border:1px solid #8bc48b;background:#eef8ee}"
    "#outcome.refused{border-color:#d08a8a;background:#fbeeee}";

static float inspected_width(Browser *browser, BrowserTab *inspected)
{
    return inspected->display_width > 0 ? inspected->display_width : browser_layout_width(browser, inspected);
}

// ---- about:dom ----------------------------------------------------------------------------------

typedef struct DomWalk {
    AboutWriter *writer;
    const Document *document;
    uint32_t tab;
    uint32_t root;
    uint32_t from;       // skip, in tree order, every node before this one but its ancestors
    int skipping;
    uint32_t rows;
    uint32_t stopped_at; // NODE_NONE until the row limit stops the walk
    uint32_t whitespace; // whitespace-only text nodes, not shown
} DomWalk;

static int is_composed_ancestor(const Document *document, uint32_t ancestor, uint32_t node)
{
    for (uint32_t at = node; at != NODE_NONE; at = document_composed_parent(document, at)) {
        if (at == ancestor)
            return 1;
    }
    return 0;
}

static void dom_walk(DomWalk *walk, uint32_t node, uint32_t depth)
{
    if (walk->stopped_at != NODE_NONE)
        return;
    const Document *document = walk->document;
    if (walk->skipping) {
        if (node == walk->from)
            walk->skipping = 0;
        else if (!is_composed_ancestor(document, node, walk->from))
            return;
    }
    AboutWriter *writer = walk->writer;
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
        if (++walk->rows > ABOUT_ROW_LIMIT) {
            walk->stopped_at = node;
            return;
        }
        write_text(writer, "<div class=text>\"");
        write_escaped(writer, text, item->data_length, 100);
        write_text(writer, "\"</div>");
        return;
    }
    if (item->kind == NODE_COMMENT || item->kind == NODE_DOCTYPE || item->kind == NODE_PROCESSING_INSTRUCTION) {
        if (++walk->rows > ABOUT_ROW_LIMIT) {
            walk->stopped_at = node;
            return;
        }
        write_text(writer, item->kind == NODE_DOCTYPE ? "<div class=text>&lt;!DOCTYPE " : "<div class=text>&lt;!-- ");
        write_escaped(writer, document->strings + item->data_offset, item->data_length, 80);
        write_text(writer, item->kind == NODE_DOCTYPE ? "&gt;</div>" : " --&gt;</div>");
        return;
    }
    int element = item->kind == NODE_ELEMENT;
    if (element || node != walk->root) {
        if (++walk->rows > ABOUT_ROW_LIMIT) {
            walk->stopped_at = node;
            return;
        }
    }
    uint32_t shadow = element && (item->flags & NODE_FLAG_SHADOW_HOST) ? document_shadow_root(document, node) : NODE_NONE;
    int has_children = item->first_child != NODE_NONE || shadow != NODE_NONE;
    if (element && has_children && depth >= ABOUT_DEPTH_LIMIT) {
        // These subtrees are disjoint (the walk stops descending here), so counting them all
        // is one more pass over the tree at most.
        uint32_t below = 0;
        for (uint32_t at = document_next_composed_in(document, node, node); at != NODE_NONE; at = document_next_composed_in(document, node, at))
            below++;
        write_format(writer, "<div class=leaf data-node=%u><span class=tag>", node);
        write_tag(writer, document, node);
        write_format(writer, "</span> <a class=k href=\"about:dom?tab=%u&amp;node=%u\">\xE2\x96\xB8 %u nodes below: open here</a></div>", walk->tab,
                     node, below);
        return;
    }
    if (element && !has_children) {
        write_format(writer, "<div class=leaf data-node=%u><span class=tag>", node);
        write_tag(writer, document, node);
        write_text(writer, "</span> <span class=style>");
        write_style(writer, document, node);
        write_text(writer, "</span></div>");
        return;
    }
    if (element) {
        // An ancestor of the resume point stays open, so the rows after it read in place.
        int open = depth < ABOUT_OPEN_DEPTH || walk->skipping;
        write_format(writer, "<details%s><summary data-node=%u><span class=tag>", open ? " open" : "", node);
        write_tag(writer, document, node);
        write_format(writer, "</span> <a class=k href=\"about:dom?tab=%u&amp;node=%u\">#%u</a><br><span class=style>", walk->tab, node, node);
        write_style(writer, document, node);
        write_text(writer, "</span></summary>");
    }
    if (shadow != NODE_NONE) {
        write_format(writer, "<details open><summary><span class=tag>#shadow-root (%s)</span></summary>",
                     document->nodes[shadow].flags & NODE_FLAG_SHADOW_CLOSED ? "closed" : "open");
        for (uint32_t child = document->nodes[shadow].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
            dom_walk(walk, child, depth + 1);
        write_text(writer, "</details>");
    }
    for (uint32_t child = item->first_child; child != NODE_NONE && walk->stopped_at == NODE_NONE; child = document->nodes[child].next_sibling)
        dom_walk(walk, child, element ? depth + 1 : depth);
    if (element)
        write_text(writer, "</details>");
}

static void page_dom(AboutWriter *writer, const AboutRequest *request, BrowserTab *inspected)
{
    const Document *document = js_tab_document(inspected->js);
    uint32_t root = request->node != NODE_NONE && request->node < document->node_count ? request->node : DOCUMENT_NODE_INDEX;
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
    write_format(writer, "<p id=counts class=note data-elements=%u data-texts=%u>%u elements, %u text nodes, %u comments in the tree; "
                         "%u nodes in the arena (removed ones stay there until the page ends).",
                 elements, texts, elements, texts, comments, document->node_count);
    write_text(writer, " Tap a <span class=tag>#number</span> to root the tree at that element.</p>");
    if (root != DOCUMENT_NODE_INDEX) {
        // Where the root sits, outermost first, each a link.
        uint32_t chain[ABOUT_DEPTH_LIMIT * 4];
        uint32_t chain_length = 0;
        for (uint32_t at = document_composed_parent(document, root); at != NODE_NONE && at != DOCUMENT_NODE_INDEX && chain_length < sizeof chain / sizeof chain[0];
             at = document_composed_parent(document, at))
            chain[chain_length++] = at;
        write_format(writer, "<p class=note><a href=\"about:dom?tab=%u\">document</a>", inspected->id);
        for (uint32_t index = chain_length; index > 0; index--) {
            uint32_t at = chain[index - 1];
            write_format(writer, " \xE2\x80\xBA <a href=\"about:dom?tab=%u&amp;node=%u\">", inspected->id, at);
            if (document->nodes[at].kind == NODE_ELEMENT)
                write_tag(writer, document, at);
            else
                write_text(writer, "#shadow-root");
            write_text(writer, "</a>");
        }
        write_text(writer, "</p>");
    }
    DomWalk walk;
    memset(&walk, 0, sizeof walk);
    walk.writer = writer;
    walk.document = document;
    walk.tab = inspected->id;
    walk.root = root;
    walk.from = request->has_from && request->from < document->node_count ? request->from : NODE_NONE;
    walk.skipping = walk.from != NODE_NONE && is_composed_ancestor(document, root, walk.from);
    walk.stopped_at = NODE_NONE;
    dom_walk(&walk, root, 0);
    if (walk.stopped_at != NODE_NONE) {
        write_format(writer, "<p class=note id=more>Stopped after %u rows. <a href=\"about:dom?tab=%u&amp;node=%u&amp;from=%u\">Continue from node %u"
                             "</a></p>",
                     ABOUT_ROW_LIMIT, inspected->id, root, walk.stopped_at, walk.stopped_at);
    }
    write_format(writer, "<p class=note>%u whitespace-only text nodes not shown.</p>", walk.whitespace);
}

// ---- about:layout -----------------------------------------------------------------------------

static void page_layout(AboutWriter *writer, Browser *browser, const AboutRequest *request, BrowserTab *inspected)
{
    const Document *document = js_tab_document(inspected->js);
    float width = inspected_width(browser, inspected);
    uint32_t count = document->node_count;
    float *boxes = arena_push(writer->arena, (size_t)count * 4 * sizeof *boxes);
    uint8_t *found = arena_push(writer->arena, count ? count : 1);
    if (!boxes || !found) {
        write_text(writer, "<p class=note>Out of memory for the box table.</p>");
        return;
    }
    layout_all_boxes(document, &browser->metrics, width, writer->arena, boxes, found);
    uint32_t root = request->node != NODE_NONE && request->node < count ? request->node : DOCUMENT_NODE_INDEX;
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
    write_format(writer, "<p id=counts class=note data-boxes=%u data-width=%g>%u element boxes laid out at %g px "
                         "(a block's border box; an inline element's first line box). Page height %.0f px.</p>",
                 laid_out, width, laid_out, width, page_height);
    // The wireframe: every box drawn to scale as an outline, so the page's structure shows at a
    // glance. A copy, not an overlay: drawing over the live page would change what it inspects.
    // Small enough to see the page whole (WIREFRAME_FIT px tall) unless that makes it narrower
    // than a quarter of the column; long pages are then cut at WIREFRAME_HEIGHT_LIMIT.
    float scale = width > 0 ? WIREFRAME_WIDTH / width : 1;
    if (page_height * scale > WIREFRAME_FIT)
        scale = WIREFRAME_FIT / page_height;
    if (width > 0 && scale * width < WIREFRAME_WIDTH / 4)
        scale = WIREFRAME_WIDTH / 4 / width;
    float frame_width = width * scale;
    float frame_height = page_height * scale;
    if (frame_height > WIREFRAME_HEIGHT_LIMIT)
        frame_height = WIREFRAME_HEIGHT_LIMIT;
    if (frame_height < 20)
        frame_height = 20;
    write_format(writer, "<h2>Wireframe</h2><div id=wireframe style=\"position:relative;width:%.0fpx;height:%.0fpx;border:1px solid #889;"
                         "overflow:hidden;background:#fafafc\">",
                 frame_width, frame_height);
    uint32_t drawn = 0;
    for (uint32_t node = root; node != NODE_NONE && drawn < WIREFRAME_BOXES; node = document_next_composed_in(document, root, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || !found[node])
            continue;
        float x = boxes[node * 4] * scale;
        float y = boxes[node * 4 + 1] * scale;
        float box_width = boxes[node * 4 + 2] * scale;
        float box_height = boxes[node * 4 + 3] * scale;
        if (box_width < 2 || box_height < 2 || y >= frame_height || x >= frame_width || x + box_width <= 0 || y + box_height <= 0)
            continue;
        write_format(writer, "<div style=\"position:absolute;left:%.1fpx;top:%.1fpx;width:%.1fpx;height:%.1fpx;border:1px solid rgba(26,79,180,0.35)\">"
                             "</div>",
                     x, y, box_width - 2, box_height - 2);
        drawn++;
    }
    write_format(writer, "</div><p class=note>%u boxes drawn at %.2fx.</p>", drawn, scale);
    write_text(writer, "<h2>Boxes</h2><table><tr><th>element</th><th class=n>x,y</th><th class=n>w\xC3\x97h</th></tr>");
    uint32_t rows = 0;
    uint32_t skipped = 0;
    uint32_t from = request->has_from ? request->from : 0;
    uint32_t next_from = 0;
    for (uint32_t node = root; node != NODE_NONE; node = document_next_composed_in(document, root, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || !found[node])
            continue;
        if (skipped < from) {
            skipped++;
            continue;
        }
        if (rows == ABOUT_ROW_LIMIT) {
            next_from = from + rows;
            break;
        }
        rows++;
        uint32_t depth = 0;
        for (uint32_t at = document_composed_parent(document, node); at != NODE_NONE && at != root; at = document_composed_parent(document, at))
            depth++;
        write_format(writer, "<tr class=box data-node=%u><td style=\"padding-left:%upx\"><a class=tag href=\"about:dom?tab=%u&amp;node=%u\">", node,
                     3 + (depth < 20 ? depth : 20) * 5, inspected->id, node);
        write_tag(writer, document, node);
        write_format(writer, "</a></td><td class=\"n m\">%.0f,%.0f</td><td class=\"n m\">%.0f\xC3\x97%.0f</td></tr>", boxes[node * 4],
                     boxes[node * 4 + 1], boxes[node * 4 + 2], boxes[node * 4 + 3]);
    }
    write_text(writer, "</table>");
    if (next_from)
        write_format(writer, "<p class=note id=more><a href=\"about:layout?tab=%u&amp;node=%u&amp;from=%u\">Next %u boxes</a></p>", inspected->id, root,
                     next_from, ABOUT_ROW_LIMIT);
}

// ---- about:displaylist --------------------------------------------------------------------------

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

static void page_displaylist(AboutWriter *writer, Browser *browser, const AboutRequest *request, BrowserTab *inspected)
{
    const Document *document = js_tab_document(inspected->js);
    float width = inspected_width(browser, inspected);
    size_t length = 0;
    const char *list = layout_document(document, &browser->metrics, width, writer->arena, &length);
    if (!list || length < 16 || read_u32(list) != DISPLAY_LIST_MAGIC) {
        write_text(writer, "<p class=note>Layout returned no list.</p>");
        return;
    }
    uint32_t count = read_u32(list + 4);
    static const char *const kinds[] = {"?", "TEXT", "RECT", "LINK", "IMAGE", "CLIP_PUSH", "CLIP_POP", "LAYER", "PATTERN", "PATH", "BORDER", "OPACITY", "OPACITY_END",
                                        "VIDEO"};
    uint32_t per_kind[14];
    memset(per_kind, 0, sizeof per_kind);
    write_format(writer, "<p id=counts class=note data-items=%u>%u items, content %.0f\xC3\x97%.0f px, ", count, count, read_f32(list + 8),
                 read_f32(list + 12));
    write_size(writer, length);
    write_format(writer, ", laid out at %g px in this load's arena. Items are in paint order; a clip is the intersection of the open "
                         "CLIP_PUSHes, in page coordinates.</p>",
                 width);
    // The per-kind line goes above the table, but is only known after it: the table is
    // written to a second writer and appended.
    AboutWriter table = {writer->arena, NULL, 0, 0, writer->limit, 0};
    write_text(&table, "<table><tr><th class=n>#</th><th>kind</th><th class=n>rect</th><th class=n>clip</th><th>colour / what</th></tr>");
    float clips[64][4];
    uint32_t clip_depth = 0;
    int fixed = 0;
    size_t at = 16;
    uint32_t from = request->has_from ? request->from : 0;
    uint32_t rows = 0;
    uint32_t next_from = 0;
    const char *problem = NULL;
    for (uint32_t index = 0; index < count; index++) {
        if (at + 8 > length) {
            problem = "the list ends before its item count";
            break;
        }
        uint32_t kind = read_u32(list + at);
        const char *item = list + at + 4;
        size_t size = 0;
        switch (kind) {
        case DISPLAY_TEXT:
            size = 4 + 24 + ((read_u32(item + 20) + 3u) & ~3u);
            break;
        case DISPLAY_RECT:
        case DISPLAY_IMAGE:
            size = 4 + 24;
            break;
        case DISPLAY_LINK:
            size = 4 + 20 + ((read_u32(item + 16) + 3u) & ~3u);
            break;
        case DISPLAY_CLIP_PUSH:
            size = 4 + 16;
            break;
        case DISPLAY_CLIP_POP:
        case DISPLAY_LAYER:
        case DISPLAY_OPACITY:
        case DISPLAY_OPACITY_END:
            size = 8;
            break;
        case DISPLAY_PATTERN:
            size = 48;
            break;
        case DISPLAY_PATH:
            size = 32 + 4 * (size_t)read_u32(item + 24);
            break;
        case DISPLAY_BORDER:
            size = 88;
            break;
        case DISPLAY_VIDEO:
            size = 36;
            break;
        default:
            problem = "an item kind this page does not know";
            break;
        }
        if (problem || at + size > length) {
            problem = problem ? problem : "an item runs past the end of the list";
            break;
        }
        per_kind[kind]++;
        int shown = index >= from && rows < ABOUT_ROW_LIMIT;
        if (index >= from && rows == ABOUT_ROW_LIMIT && !next_from)
            next_from = index;
        if (shown) {
            rows++;
            // Rect and clip as "x,y" over "w×h": two short lines that never break mid-number.
            write_format(&table, "<tr class=item><td class=\"n m\">%u</td><td class=kind>%s</td><td class=\"n m\">", index, kinds[kind]);
            if (kind == DISPLAY_TEXT)
                write_format(&table, "%.0f,%.0f<br>base %.3gpx", read_f32(item), read_f32(item + 4), read_f32(item + 8));
            else if (kind == DISPLAY_PATH)
                write_format(&table, "%.0f,%.0f", read_f32(item), read_f32(item + 4));
            else if (kind != DISPLAY_CLIP_POP && kind != DISPLAY_LAYER && kind != DISPLAY_OPACITY && kind != DISPLAY_OPACITY_END)
                write_format(&table, "%.0f,%.0f<br>%.0f\xC3\x97%.0f", read_f32(item), read_f32(item + 4), read_f32(item + 8), read_f32(item + 12));
            write_text(&table, "</td><td class=\"n m clip\">");
            if (clip_depth > 0) {
                const float *clip = clips[(clip_depth < 64 ? clip_depth : 64) - 1];
                write_format(&table, "%.0f,%.0f<br>%.0f\xC3\x97%.0f", clip[0], clip[1], clip[2], clip[3]);
            } else
                write_text(&table, "\xE2\x80\x93");
            if (fixed)
                write_text(&table, " fixed");
            write_text(&table, "</td><td class=m>");
        }
        if (kind == DISPLAY_CLIP_PUSH) {
            float rect[4] = {read_f32(item), read_f32(item + 4), read_f32(item + 8), read_f32(item + 12)};
            if (clip_depth > 0) {
                // The effective clip is the intersection with the one around it.
                // Past 64 nested clips the 64th stands for the deeper ones (no page nests that far).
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
        if (shown) {
            if (kind == DISPLAY_TEXT) {
                write_color(&table, read_u32(item + 16));
                write_text(&table, " \"");
                write_escaped(&table, item + 24, read_u32(item + 20), 60);
                write_text(&table, "\"");
            } else if (kind == DISPLAY_RECT) {
                write_color(&table, read_u32(item + 16));
                uint32_t flags = read_u32(item + 20);
                if (flags & RECT_OUTLINE)
                    write_text(&table, " outline");
                if (flags & RECT_OVAL)
                    write_text(&table, " oval");
                else if (flags & RECT_ROUND)
                    write_text(&table, " round");
            } else if (kind == DISPLAY_LINK) {
                write_escaped(&table, item + 20, read_u32(item + 16), 120);
            } else if (kind == DISPLAY_IMAGE || kind == DISPLAY_PATTERN) {
                uint32_t image = kind == DISPLAY_IMAGE ? read_u32(item + 16) : read_u32(item + 32);
                uint32_t generation = kind == DISPLAY_IMAGE ? read_u32(item + 20) : read_u32(item + 36);
                write_format(&table, "image %u gen %u", image, generation);
            } else if (kind == DISPLAY_PATH) {
                write_color(&table, read_u32(item + 8));
                write_format(&table, " stroke %08x, %u floats", read_u32(item + 12), read_u32(item + 24));
            } else if (kind == DISPLAY_LAYER) {
                write_text(&table, fixed ? "fixed to the viewport" : "scrolling");
            } else if (kind == DISPLAY_OPACITY) {
                write_format(&table, "alpha %u", read_u32(item));
            } else if (kind == DISPLAY_VIDEO) {
                write_format(&table, "surface %u, video %u\xC3\x97%u", read_u32(item + 16), read_u32(item + 20), read_u32(item + 24));
            }
            write_text(&table, "</td></tr>");
        }
        at += size;
    }
    write_text(&table, "</table>");
    write_text(writer, "<p class=note>");
    for (uint32_t kind = 1; kind < 14; kind++) {
        if (per_kind[kind])
            write_format(writer, "%s %u &nbsp; ", kinds[kind], per_kind[kind]);
    }
    write_text(writer, "</p>");
    if (problem) {
        write_text(writer, "<p class=note><b>Stopped reading: ");
        write_text(writer, problem);
        write_text(writer, ".</b></p>");
    }
    if (table.bytes)
        write_bytes(writer, table.bytes, table.length);
    if (table.truncated)
        writer->truncated = 1;
    if (next_from)
        write_format(writer, "<p class=note id=more><a href=\"about:displaylist?tab=%u&amp;from=%u\">Next %u items</a></p>", inspected->id, next_from,
                     ABOUT_ROW_LIMIT);
}

// ---- about:memory -------------------------------------------------------------------------------

typedef struct MemoryTotals {
    uint64_t reserved[5];
    uint64_t pushed[5];
} MemoryTotals;

static const char *const lifetimes[] = {"process", "tab", "page", "page load", "request"};

static void write_arena_row(AboutWriter *writer, MemoryTotals *totals, const char *lifetime, uint32_t tab, int mine, const char *name,
                            const Arena *arena)
{
    if (!arena)
        return;
    size_t high_water = arena->high_water_bytes > arena->reserved_bytes ? arena->high_water_bytes : arena->reserved_bytes;
    int index = 0;
    while (index < 4 && strcmp(lifetimes[index], lifetime) != 0)
        index++;
    totals->reserved[index] += arena->reserved_bytes;
    totals->pushed[index] += arena->pushed_bytes;
    write_format(writer, "<tr class=\"arena%s\" data-tab=%u data-high-water=%llu><td class=lifetime>%s</td><td>", mine ? " mine" : "", tab,
                 (unsigned long long)high_water, lifetime);
    if (tab)
        write_format(writer, "tab %u: ", tab);
    write_text(writer, name);
    write_format(writer, "</td><td class=n>%u</td><td class=n>", arena->chunk_count);
    write_size(writer, arena->reserved_bytes);
    write_text(writer, "</td><td class=n>");
    write_size(writer, arena->pushed_bytes);
    write_text(writer, "</td><td class=n>");
    write_size(writer, high_water);
    write_text(writer, "</td></tr>");
}

static void page_memory(AboutWriter *writer, Browser *browser, BrowserTab *inspected)
{
    MemoryTotals totals;
    memset(&totals, 0, sizeof totals);
    write_text(writer, "<p class=note>One arena per owner, freed in one step when the owner dies (NOTES.md \"Memory\"). Reserved: the chunks "
                       "it holds. Used: what it handed out, released blocks included (they wait on its free lists). Peak: the most it ever "
                       "reserved; arenas that reset (frame, scratch, request slots) keep it across resets.</p>");
    write_text(writer, "<table><tr><th>lifetime</th><th>owner</th><th class=n>chunks</th><th class=n>reserved</th><th class=n>used</th>"
                       "<th class=n>peak</th></tr>");
    write_arena_row(writer, &totals, "process", 0, 0, "browser: directories, header values", browser->arena);
    write_arena_row(writer, &totals, "process", 0, 0, "frame: layout scratch, display list (reset per layout)", browser->frame);
    write_arena_row(writer, &totals, "process", 0, 0, "event scratch (reset per event)", browser->scratch);
    write_arena_row(writer, &totals, "process", 0, 0, "user-agent style sheet", style_user_agent_arena());
    JsArenaReport reports[64];
    uint32_t report_count = js_process_arenas(browser->js, reports, 64);
    for (uint32_t index = 0; index < report_count && index < 64; index++)
        write_arena_row(writer, &totals, "process", 0, 0, reports[index].name, reports[index].arena);
    uint64_t outside_images = 0;
    for (uint32_t tab_index = 0; tab_index < browser->tab_count; tab_index++) {
        BrowserTab *tab = browser->tabs[tab_index];
        int mine = tab == inspected;
        write_arena_row(writer, &totals, "tab", tab->id, mine, "history, titles, console", tab->arena);
        report_count = tab->js ? js_tab_arenas(tab->js, reports, 64) : 0;
        for (uint32_t index = 0; index < report_count && index < 64; index++) {
            write_arena_row(writer, &totals, reports[index].lifetime, tab->id, mine, reports[index].name, reports[index].arena);
            outside_images += reports[index].outside_bytes;
        }
        if (tab->load)
            write_arena_row(writer, &totals, "page load", tab->id, mine, "navigation in progress: response, decoded text, sheets, scripts",
                            tab->load->arena);
        for (PageLoad *load = tab->frame_loads; load; load = load->next)
            write_arena_row(writer, &totals, "page load", tab->id, mine, "frame load", load->arena);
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
    write_format(writer, "<tr class=arena data-tab=0 data-high-water=%llu><td class=lifetime>request</td><td>%u fetch slots: URLs, headers, "
                         "bodies to send (peak: the largest one)</td><td class=n>%u</td><td class=n>",
                 (unsigned long long)slot_peak, browser->fetch_count, slot_chunks);
    write_size(writer, slot_reserved);
    write_text(writer, "</td><td class=n>");
    write_size(writer, slot_pushed);
    write_text(writer, "</td><td class=n>");
    write_size(writer, slot_peak);
    write_text(writer, "</td></tr></table>");
    // The inspected tab's JS heap: what the page's limit is checked against (#93: YouTube's results
    // page ran out at the limit while its arena showed twice that, released blocks included).
    JsHeapReport heap;
    if (inspected && inspected->js && js_tab_heap(inspected->js, &heap)) {
        write_text(writer, "<h2>JS heap (this tab)</h2><table><tr><th>what</th><th class=n>count</th><th class=n>bytes</th></tr>"
                           "<tr><td>live, against the limit</td><td class=n></td><td class=n>");
        write_size(writer, (uint64_t)heap.live_bytes);
        write_text(writer, " of ");
        write_size(writer, (uint64_t)heap.limit_bytes);
        write_text(writer, "</td></tr>");
        write_text(writer, "<tr><td>peak live since the page began (the allocator's count)</td><td class=n></td><td class=n>");
        write_size(writer, (uint64_t)heap.peak_bytes);
        write_text(writer, "</td></tr>");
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
            write_format(writer, "<tr><td>%s</td><td class=n>", kinds[index].name);
            if (kinds[index].count)
                write_format(writer, "%lld", (long long)kinds[index].count);
            write_text(writer, "</td><td class=n>");
            write_size(writer, (uint64_t)kinds[index].bytes);
            write_text(writer, "</td></tr>");
        }
        write_text(writer, "</table>");
    }
    write_text(writer, "<h2>Per lifetime</h2><table><tr><th>lifetime</th><th class=n>reserved</th><th class=n>used</th></tr>");
    uint64_t total = 0;
    for (int index = 0; index < 5; index++) {
        write_format(writer, "<tr><td>%s</td><td class=n>", lifetimes[index]);
        write_size(writer, totals.reserved[index]);
        write_text(writer, "</td><td class=n>");
        write_size(writer, totals.pushed[index]);
        write_text(writer, "</td></tr>");
        total += totals.reserved[index];
    }
    write_text(writer, "<tr><th>all arenas</th><th class=n>");
    write_size(writer, total);
    write_text(writer, "</th><th></th></tr></table><h2>Outside the arenas</h2><table>");
    write_text(writer, "<tr><td>decoded image pixels (malloc, page lifetime: freed with the page)</td><td class=n>");
    write_size(writer, outside_images);
    write_format(writer, "</td></tr><tr><td>fetch slot records (%u \xC3\x97 %u B, malloc, process lifetime)</td><td class=n>", browser->fetch_count,
                 (unsigned)sizeof(FetchSlot));
    write_size(writer, (uint64_t)browser->fetch_count * sizeof(FetchSlot));
    write_text(writer, "</td></tr>");
#if defined(__linux__)
    // The process as the kernel sees it: arenas plus QuickJS's process state, libc, the code,
    // and on the phone the whole app (Java heap, views).
    FILE *statm = fopen("/proc/self/statm", "r");
    unsigned long long pages_total = 0;
    unsigned long long pages_resident = 0;
    if (statm) {
        if (fscanf(statm, "%llu %llu", &pages_total, &pages_resident) == 2) {
            write_text(writer, "<tr><td>resident set of the whole process (/proc/self/statm, 4 KB pages assumed)</td><td class=n>");
            write_size(writer, pages_resident * 4096ull);
            write_text(writer, "</td></tr>");
        }
        fclose(statm);
    }
#endif
    write_text(writer, "</table>");
}

// ---- about:fetch --------------------------------------------------------------------------------

static void write_key_row(AboutWriter *writer, const char *key, const char *label, unsigned long long value)
{
    write_format(writer, "<tr data-key=%s><th>%s</th><td class=n>%llu</td></tr>", key, label, value);
}

static void page_fetch(AboutWriter *writer, Browser *browser, BrowserTab *inspected)
{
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
    write_text(writer, "<table id=summary>");
    write_key_row(writer, "started", "requests started (redirect hops included)", counters.fetches);
    write_key_row(writer, "in_use", "in flight now (slots in use)", in_use);
    write_key_row(writer, "cancelled", "of which cancelled, waiting for the platform's one answer", cancelled);
    write_key_row(writer, "cancelled_total", "cancelled since start (owner gone before the answer)", counters.fetch_cancelled);
    write_format(writer, "<tr data-key=bytes><th>body bytes received</th><td class=n>%llu</td></tr>", (unsigned long long)counters.fetch_bytes);
    write_key_row(writer, "made", "slots made (the high-water mark; reused, never freed)", browser->fetch_count);
    write_key_row(writer, "limit", "slot limit", browser->fetch_slot_limit);
    write_text(writer, "</table><p class=note>In flight by owner: ");
    for (uint32_t owner = 0; owner < 11; owner++) {
        if (per_owner[owner])
            write_format(writer, "%s %u &nbsp; ", owners[owner], per_owner[owner]);
    }
    if (!in_use)
        write_text(writer, "none");
    write_text(writer, "</p><h2>In flight</h2>");
    if (!in_use) {
        write_text(writer, "<p class=note>Nothing in flight.</p>");
        return;
    }
    int64_t now = browser_wall(browser);
    write_text(writer, "<table><tr><th class=n>slot</th><th>owner</th><th class=n>tab</th><th class=n>age</th></tr>");
    uint32_t rows = 0;
    for (uint32_t index = 0; index < browser->fetch_count && rows < ABOUT_ROW_LIMIT; index++) {
        const FetchSlot *slot = browser->fetches[index];
        if (!slot->in_use)
            continue;
        rows++;
        write_format(writer, "<tr class=\"request%s\"><td class=\"n m\">%u</td><td>%s%s%s</td><td class=n>%u</td><td class=n>%lld ms</td></tr>",
                     slot->tab == inspected->id ? " mine" : "", index + 1, slot->owner < 11 ? owners[slot->owner] : "?",
                     slot->stream ? ", stream" : "", slot->hops ? ", redirected" : "", slot->tab,
                     slot->started_ms ? (long long)(now - slot->started_ms) : 0ll);
        write_text(writer, "<tr><td></td><td colspan=3 class=m>");
        write_escaped(writer, slot->method ? slot->method : "GET", slot->method ? strlen(slot->method) : 3, 16);
        write_text(writer, " ");
        if (slot->url)
            write_escaped(writer, slot->url, strlen(slot->url), 400);
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");
}

// ---- about:scriptcache ----------------------------------------------------------------------------

static int newest_first(const void *left, const void *right)
{
    const ScriptCacheEntry *a = left;
    const ScriptCacheEntry *b = right;
    return a->modified_ms < b->modified_ms ? 1 : a->modified_ms > b->modified_ms ? -1 : 0;
}

static void page_scriptcache(AboutWriter *writer, Browser *browser)
{
    ScriptCache *cache = js_process_script_cache(browser->js);
    if (!cache) {
        write_text(writer, "<p class=note id=summary>There is no bytecode cache in this process (no cache directory was given: the host tests "
                           "and tools run without one), so every external script compiles.</p>");
        return;
    }
    ScriptCacheStats stats;
    js_process_script_cache_stats(browser->js, &stats);
    write_text(writer, "<table id=summary>");
    write_key_row(writer, "hits", "hits (read back instead of compiled)", stats.hits);
    write_key_row(writer, "misses", "misses (compiled, queued to be written)", stats.misses);
    write_key_row(writer, "writes", "files written", stats.writes);
    write_key_row(writer, "evictions", "files evicted (over the size cap)", stats.evictions);
    write_key_row(writer, "rejected_corrupt", "rejected: bad checksum or unreadable", stats.rejected_corrupt);
    write_key_row(writer, "rejected_engine", "rejected: written by another engine build", stats.rejected_engine);
    write_key_row(writer, "dropped", "writes dropped (the writer's queue was full)", stats.dropped);
    write_key_row(writer, "queued", "waiting for the writer thread now", stats.queued);
    write_format(writer, "<tr data-key=bytes><th>bytes on disk</th><td class=n>%llu</td></tr></table>", (unsigned long long)stats.bytes);
    write_text(writer, "<p class=note>Directory <span class=m>");
    const char *directory = script_cache_directory(cache);
    write_escaped(writer, directory, strlen(directory), 300);
    write_text(writer, "</span>. Inline scripts and sources under 2 KB are never cached.</p>");
    ScriptCacheEntry jobs[SCRIPT_CACHE_QUEUE_JOBS];
    uint32_t job_count = script_cache_queue(cache, jobs, SCRIPT_CACHE_QUEUE_JOBS);
    write_text(writer, "<h2>Writer queue</h2>");
    if (!job_count)
        write_text(writer, "<p class=note>Empty.</p>");
    else
        write_text(writer, "<table><tr><th class=n>source</th><th>URL</th></tr>");
    for (uint32_t index = 0; index < job_count && index < SCRIPT_CACHE_QUEUE_JOBS; index++) {
        write_text(writer, "<tr class=job><td class=n>");
        write_size(writer, jobs[index].source_bytes);
        write_text(writer, "</td><td class=m>");
        write_escaped(writer, jobs[index].url, strlen(jobs[index].url), 400);
        write_text(writer, "</td></tr>");
    }
    if (job_count)
        write_text(writer, "</table>");
    ScriptCacheEntry *entries = arena_push(writer->arena, SCRIPT_CACHE_ROWS * sizeof *entries);
    if (!entries)
        return;
    uint32_t entry_count = script_cache_entries(cache, entries, SCRIPT_CACHE_ROWS);
    uint32_t shown = entry_count < SCRIPT_CACHE_ROWS ? entry_count : SCRIPT_CACHE_ROWS;
    qsort(entries, shown, sizeof *entries, newest_first);
    write_format(writer, "<h2>Entries</h2><p class=note>%u files, most recently used first (a hit refreshes a file's time: eviction takes the "
                         "oldest).%s</p>",
                 entry_count, entry_count > shown ? " Only the first 500 read." : "");
    write_text(writer, "<table><tr><th class=n>file</th><th class=n>source</th><th>URL</th></tr>");
    for (uint32_t index = 0; index < shown; index++) {
        write_text(writer, "<tr class=entry><td class=n>");
        write_size(writer, entries[index].file_bytes);
        write_text(writer, "</td><td class=n>");
        write_size(writer, entries[index].source_bytes);
        write_format(writer, "</td><td class=m>%s", entries[index].module ? "[module] " : "");
        write_escaped(writer, entries[index].url, strlen(entries[index].url), 400);
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");
}

// ---- about:workers --------------------------------------------------------------------------------

static void page_workers(AboutWriter *writer, Browser *browser, BrowserTab *inspected)
{
    static const char *const states[] = {"running", "terminating", "let-go"};
    static const char *const explained[] = {"running", "told to stop, thread winding down", "let go (terminated, closed or ended)"};
    uint32_t handles = 0;
    for (uint32_t index = 0; index < browser->tab_count; index++)
        handles += browser->tabs[index]->js ? js_tab_live_workers(browser->tabs[index]->js) : 0;
    write_text(writer, "<table id=summary>");
    write_key_row(writer, "threads", "worker threads alive in the process", (unsigned long long)js_process_worker_threads(browser->js));
    write_key_row(writer, "handles", "workers pages hold (all tabs; 16 per tab at most)", handles);
    write_text(writer, "</table><p class=note>From the page side's handles: the page and a worker share nothing but a mailbox of "
                       "records, so a worker's own heap is not read from here (it belongs to its thread). A handle stays listed after "
                       "it let go, until its page ends. Workers started by workers count in the threads above but are not listed: "
                       "their handles are their parent worker's.</p>");
    int64_t now = js_process_now(browser->js);
    JsWorkerReport reports[64];
    uint32_t shown = 0;
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        uint32_t count = tab->js ? js_tab_workers(tab->js, reports, 64) : 0;
        if (count == 0)
            continue;
        if (!shown)
            write_text(writer, "<table><tr><th class=n>tab</th><th>worker</th><th>state</th><th class=n>queued</th></tr>");
        for (uint32_t worker = 0; worker < count && worker < 64; worker++) {
            const JsWorkerReport *report = &reports[worker];
            int state = report->state >= 0 && report->state < 3 ? report->state : 0;
            write_format(writer, "<tr class=\"worker%s\" data-state=%s><td class=n>%u</td><td>#%u <b>", tab == inspected ? " mine" : "",
                         states[state], tab->id, report->id);
            write_escaped(writer, report->name, strlen(report->name), 60);
            write_format(writer, "</b>%s, %llds<br><span class=m>", report->module ? " (module)" : "", (long long)((now - report->started_ms) / 1000));
            write_escaped(writer, report->url, strlen(report->url), 300);
            write_format(writer, "</span></td><td>%s</td><td class=n>", explained[state]);
            write_size(writer, report->to_worker_bytes);
            write_text(writer, " / ");
            write_size(writer, report->to_page_bytes);
            write_text(writer, "</td></tr>");
            shown++;
        }
    }
    if (shown)
        write_text(writer, "</table><p class=note>queued: records waiting to the worker / to the page, not taken yet.</p>");
    else
        write_text(writer, "<p class=note id=workers>No page has started a worker.</p>");
}

// ---- about:media (#89) ------------------------------------------------------------------------------

static void write_seconds(AboutWriter *writer, double seconds)
{
    if (seconds != seconds)
        write_text(writer, "NaN");
    else if (seconds > 1e300)
        write_text(writer, "\xE2\x88\x9E");
    else
        write_format(writer, "%.3f s", seconds);
}

static void page_media(AboutWriter *writer, Browser *browser, BrowserTab *inspected)
{
    static const char *const network[] = {"EMPTY", "IDLE", "LOADING", "NO_SOURCE"};
    static const char *const ready[] = {"HAVE_NOTHING", "HAVE_METADATA", "HAVE_CURRENT_DATA", "HAVE_FUTURE_DATA", "HAVE_ENOUGH_DATA"};
    static const char *const sources[] = {"none", "progressive file", "MediaSource"};
    const Platform *platform = &browser->platform;
    write_format(writer, "<table id=summary><tr><th>decoders</th><td>%s</td></tr>",
                 platform->media_supports ? "this platform's (canPlayType and isTypeSupported ask it)"
                                          : "none on this platform: nothing plays, canPlayType answers \"\"");
    // The platform's own counts (#91): open decoders, sinks and surfaces across every tab, so a
    // leak is an open count that stays up after its page is gone.
    char status[1600];
    status[0] = 0;
    js_process_media_status(browser->js, status, sizeof status);
    if (status[0]) {
        write_text(writer, "<tr><th>platform</th><td id=media-platform>");
        write_escaped(writer, status, strlen(status), sizeof status);
        write_text(writer, "</td></tr>");
    }
    // Page script, layout and media share the core thread: while one run lasts, no video tick
    // and no audio refill happens (#99).
    write_format(writer, "<tr><th>core thread</th><td id=media-core>longest run %lld ms; %llu runs over 100 ms</td></tr>",
                 (long long)browser->counters.run_longest_ms, (unsigned long long)browser->counters.runs_over_100_ms);
    // #108: who ticks the players, and how long the core thread kept the media thread waiting
    // (the media lock, per kind of work): the one way left for the core to stop the pictures.
    MediaRuntimeReport runtime;
    if (inspected->js)
        js_tab_media_runtime(inspected->js, &runtime);
    else
        memset(&runtime, 0, sizeof runtime);
    if (runtime.exists) {
        write_format(writer, "<tr><th>media thread</th><td id=media-thread>%s; %llu passes, longest pass %.1f ms<br>core holds of the media lock:",
                     runtime.threaded ? "on (players tick off the core thread)" : "off (players tick on the core thread)",
                     (unsigned long long)runtime.passes, (double)runtime.pass_longest_us / 1000.0);
        for (int kind = 0; kind < 5; kind++)
            if (runtime.holds[kind].count > 0)
                write_format(writer, "<br>%s: %llu, longest %.1f ms, p99 %.1f ms", runtime.holds[kind].kind, (unsigned long long)runtime.holds[kind].count,
                             (double)runtime.holds[kind].longest_us / 1000.0, (double)runtime.holds[kind].p99_us / 1000.0);
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");
    MediaReport reports[32];
    uint32_t count = inspected->js ? js_tab_media_reports(inspected->js, reports, 32) : 0;
    if (count == 0) {
        write_text(writer, "<p class=note id=media>The page has no media element.</p>");
        return;
    }
    write_text(writer, "<table><tr><th>element</th><th>state</th><th>time</th><th>buffered</th><th>decoding</th><th class=n>frames</th></tr>");
    for (uint32_t index = 0; index < count && index < 32; index++) {
        const MediaReport *report = &reports[index];
        int network_state = report->network_state >= 0 && report->network_state < 4 ? report->network_state : 0;
        int ready_state = report->ready_state >= 0 && report->ready_state < 5 ? report->ready_state : 0;
        write_format(writer, "<tr class=media data-node=%u><td><b>&lt;%s&gt;</b> #%u<br><span class=m>", report->node, report->video ? "video" : "audio",
                     report->node);
        write_escaped(writer, report->current_src, strlen(report->current_src), 200);
        write_format(writer, "</span><br>%s", sources[report->source_kind >= 0 && report->source_kind < 3 ? report->source_kind : 0]);
        for (uint32_t buffer = 0; buffer < report->source_buffers && buffer < 2; buffer++) {
            write_text(writer, "<br>SourceBuffer ");
            write_escaped(writer, report->source_buffer_types[buffer], strlen(report->source_buffer_types[buffer]), 96);
            write_format(writer, " (%s, ", report->source_buffer_mode[buffer] ? "sequence" : "segments");
            write_size(writer, report->source_buffer_bytes[buffer]);
            write_text(writer, ")");
        }
        write_format(writer, "</td><td>%s<br>%s<br>%s%s%s", network[network_state], ready[ready_state], report->paused ? "paused" : "playing",
                     report->ended ? ", ended" : "", report->seeking ? ", seeking" : "");
        if (report->error_code) {
            write_format(writer, "<br><b>error %d</b> ", report->error_code);
            write_escaped(writer, report->error_message, strlen(report->error_message), 160);
        }
        write_text(writer, "</td><td class=n>");
        write_seconds(writer, report->current_time);
        write_text(writer, "<br>of ");
        write_seconds(writer, report->duration);
        write_text(writer, "</td><td class=m>");
        for (uint32_t range = 0; range < report->buffered_count && range < 8; range++)
            write_format(writer, "%s%.3f\xE2\x80\x93%.3f", range ? "<br>" : "", (double)report->buffered[range].start_us / 1e6,
                         (double)report->buffered[range].end_us / 1e6);
        if (report->buffered_count == 0)
            write_text(writer, "\xE2\x80\x93");
        write_text(writer, "<br>");
        write_size(writer, report->bytes_held);
        write_text(writer, " of ");
        write_size(writer, report->bytes_cap);
        write_text(writer, "</td><td class=m>");
        for (uint32_t track = 0; track < report->track_count && track < 4; track++) {
            write_escaped(writer, report->codecs[track], strlen(report->codecs[track]), 64);
            write_text(writer, "<br>");
        }
        write_format(writer, "video decoder %s, audio decoder %s<br>audio sink %s, clock %s",
                     report->decoder_failed[0] ? "failed" : report->decoder_open[0] ? "open" : "closed",
                     report->decoder_failed[1] ? "failed" : report->decoder_open[1] ? "open" : "closed", report->sink_open ? "open" : "closed",
                     report->clock_audio ? "audio" : "wall");
        if (report->clock_moved_ago_ms >= 0)
            write_format(writer, "<br>clock %s, moved %lld ms ago", report->clock_running ? "running" : "stopped", (long long)report->clock_moved_ago_ms);
        write_format(writer, "<br>longest gap between ticks %lld ms<br>longest gap between pictures %lld ms<br>audio ran dry %u times</td>",
                     (long long)report->tick_gap_max_ms, (long long)report->picture_gap_max_ms, report->sink_dry);
        write_format(writer, "<td class=n>%llu decoded<br>%llu shown<br>%llu dropped<br>(%llu superseded, %llu late)</td></tr>",
                     (unsigned long long)report->frames_decoded, (unsigned long long)report->frames_shown, (unsigned long long)report->frames_dropped,
                     (unsigned long long)report->frames_superseded, (unsigned long long)report->frames_late);
    }
    write_text(writer, "</table><p class=note>buffered: the element's (a MediaSource's is the intersection of its SourceBuffers'); "
                       "bytes: a file's downloaded bytes against the 64 MB a progressive file may have, or the SourceBuffers' against "
                       "their caps (48 MB with video, 8 MB audio only). Dropped: decoded frames the clock passed before they could be "
                       "shown; superseded: those of them passed over because a newer frame was already due when a tick came (ticks "
                       "late: the thread that ticks was busy); late: those that came out of the decoder with the queue of decoded "
                       "frames full. Ticks: the player's turns while the clock runs (about every 20 ms with audio), on the media "
                       "thread when it is on; a gap is time no frame could be shown and no audio written. Audio ran dry: the sink had played "
                       "everything written while more was due, an underrun (sound and, with an audio clock, picture stop).</p>");
}

// ---- about:timing ---------------------------------------------------------------------------------

static void write_duration_row(AboutWriter *writer, const char *key, const char *label, int64_t start, int64_t end)
{
    write_format(writer, "<tr data-key=%s><th>%s</th><td class=n>", key, label);
    if (start > 0 && end >= start)
        write_format(writer, "%lld ms", (long long)(end - start));
    else
        write_text(writer, "\xE2\x80\x93");
    write_text(writer, "</td></tr>");
}

static void page_timing(AboutWriter *writer, Browser *browser, BrowserTab *inspected)
{
    write_format(writer, "<h2>The page in tab %u</h2><table id=summary>", inspected->id);
    write_duration_row(writer, "first_paint", "navigation to first paint", inspected->shown_started_ms, inspected->shown_paint_ms);
    write_duration_row(writer, "done", "navigation to scripts and load events done", inspected->shown_started_ms, inspected->shown_done_ms);
    int64_t request[3];
    js_tab_navigation_timing(inspected->js, request);
    write_duration_row(writer, "waiting", "request to first response byte", request[0], request[1]);
    write_duration_row(writer, "receiving", "first to last response byte", request[1], request[2]);
    const Document *document = js_tab_document(inspected->js);
    write_key_row(writer, "restyled", "elements the last style pass restyled", style_last_restyled(document));
    write_key_row(writer, "unique_styles", "distinct computed styles (style sharing)", style_unique_count(document));
    write_text(writer, "</table><h2>Counted since the process started</h2><table>");
    write_key_row(writer, "layout_passes", "layout passes (lists, hit tests, geometry)", layout_pass_count());
    write_key_row(writer, "layout_node_visits", "nodes layout visited", layout_node_visits());
    BrowserCounters counters = browser->counters;
    write_key_row(writer, "posts", "posts into the core (skin to core)", counters.posts);
    write_key_row(writer, "runs", "browser_run calls", counters.runs);
    write_key_row(writer, "platform_calls", "calls through the platform (core to skin)", counters.platform_calls);
    write_key_row(writer, "presents", "display lists presented", counters.presents);
    write_key_row(writer, "chromes", "chrome updates", counters.chromes);
    write_key_row(writer, "fetches", "requests started", counters.fetches);
    write_key_row(writer, "errors", "error log entries", error_log_total());
    ScriptCacheStats stats;
    js_process_script_cache_stats(browser->js, &stats);
    write_key_row(writer, "script_cache_hits", "bytecode cache hits", stats.hits);
    write_key_row(writer, "script_cache_misses", "bytecode cache misses", stats.misses);
    write_text(writer, "</table>");
#ifdef BROWSER_TIMING
    // Exclusive time per phase (tests/measure/profile builds only).
    char *report = arena_push(writer->arena, 16 * 1024);
    if (report) {
        size_t length = timing_report(report, 16 * 1024);
        write_text(writer, "<h2>Phase split (BROWSER_TIMING build)</h2><pre class=m>");
        write_escaped(writer, report, length < 16 * 1024 ? length : 16 * 1024 - 1, 16 * 1024);
        write_text(writer, "</pre>");
    }
#else
    write_text(writer, "<p class=note>The style / layout / JS / binding time split needs a BROWSER_TIMING build "
                       "(tests/measure/profile); this one counts only what is above.</p>");
#endif
}

// ---- about:log ------------------------------------------------------------------------------------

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

static void page_log(AboutWriter *writer, BrowserTab *inspected)
{
    size_t capacity = (size_t)ERROR_LOG_SLOTS * ERROR_LOG_SLOT_BYTES + 1;
    char *text = arena_push(writer->arena, capacity);
    if (!text)
        return;
    size_t length = error_log_format(text, capacity);
    if (length >= capacity)
        length = capacity - 1;
    write_format(writer, "<p class=note>%u entries held of %llu since the process started (the ring keeps the last %u), newest first; tab %u's "
                         "in bold. Times are UTC.</p>",
                 error_log_count(), (unsigned long long)error_log_total(), ERROR_LOG_SLOTS, inspected->id);
    if (length == 0) {
        write_text(writer, "<p class=note>Nothing logged.</p>");
        return;
    }
    write_text(writer, "<table><tr><th>time</th><th class=n>tab</th><th>kind</th><th>message</th></tr>");
    size_t end = length;
    const char *line = NULL;
    size_t line_length = 0;
    while (previous_log_line(text, &end, &line, &line_length)) {
        LogLine parsed;
        split_log_line(line, line_length, &parsed);
        const char *const *fields = parsed.fields;
        const size_t *lengths = parsed.lengths;
        const char *source = parsed.source;
        size_t source_length = parsed.source_length;
        const char *message = parsed.message;
        size_t message_length = parsed.message_length;
        uint32_t tab = (uint32_t)strtoul(fields[3], NULL, 10);
        write_format(writer, "<tr class=\"entry%s\"><td class=m>", tab == inspected->id ? " mine" : "");
        // The time of day of "YYYY-MM-DDTHH:MM:SS.mmmZ" (UTC).
        if (lengths[0] >= 19)
            write_escaped(writer, fields[0] + 11, 8, 8);
        write_format(writer, "</td><td class=n>%u</td><td>", tab);
        write_escaped(writer, fields[4], lengths[4], 40);
        write_text(writer, "</td><td class=m>");
        write_escaped(writer, message, message_length, 700);
        if (lengths[5] > 1 || source_length > 1) {
            write_text(writer, "<br><span class=note>");
            if (lengths[5] > 1)
                write_escaped(writer, fields[5], lengths[5], 200);
            if (source_length > 1) {
                write_text(writer, " ");
                write_escaped(writer, source, source_length, 100);
            }
            write_text(writer, "</span>");
        }
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");
}

// ---- about:config (#103) --------------------------------------------------------------------------
//
// The settings (config.c's tree) for the inspected tab and its site, and the one place in the
// browser where a page may change them. Why only this page can, and only by the user's hand:
// NOTES.md "#103". In short: no URL can carry an edit (the request takes tab= and filter=
// only), tab_poll_forms takes a POST as an edit only from this page's own instance (its page
// serial), and the page gets no JavaScript engine (browser_decide_page), so nothing but the
// user's taps and keys can submit its forms.

int about_is_config(const char *url)
{
    return url && strncasecmp(url, "about:config", 12) == 0 && (url[12] == 0 || url[12] == '?' || url[12] == '#');
}

static const char *scope_name(uint8_t scope)
{
    return scope == CONFIG_SCOPE_SITE ? "site" : scope == CONFIG_SCOPE_TAB ? "tab" : "global";
}

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

// filter is lowercase; "" matches everything.
static int matches_filter(const char *filter, const char *text)
{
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

// An edit form: method POST, no action (the page's own URL; tab_poll_forms never sends it
// there), and the hidden fields naming the slot. data-* are for tests and about:dom readers.
static void write_edit_form(AboutWriter *writer, const char *op, uint8_t scope, const char *target, int key)
{
    write_format(writer, "<form method=post class=edit data-op=%s data-scope=%s data-key=\"%s\"><input type=hidden name=op value=%s>"
                         "<input type=hidden name=scope value=%s>",
                 op, scope_name(scope), config_keys[key].name, op, scope_name(scope));
    if (target && target[0]) {
        write_text(writer, "<input type=hidden name=target value=\"");
        write_escaped(writer, target, strlen(target), 260);
        write_text(writer, "\">");
    }
    write_format(writer, "<input type=hidden name=key value=\"%s\">", config_keys[key].name);
}

// One submit button per value an enumerated key takes (the button's own name=value is the
// value posted); the current one drawn as chosen. A text key gets a field that is never
// filled in: search.template's text is a secret.
static void write_value_controls(AboutWriter *writer, int key, const char *current, const char *set_label)
{
    const ConfigKey *row = &config_keys[key];
    if (row->type == CONFIG_TEXT) {
        write_format(writer, "<input name=value value=\"\" placeholder=\"https://...?q=%%s\"><input type=submit value=\"%s\">", set_label);
        return;
    }
    const char *choices = row->type == CONFIG_SWITCH ? "on off" : row->choices;
    for (const char *at = choices; *at;) {
        size_t span = strcspn(at, " ");
        int chosen = current && strlen(current) == span && memcmp(current, at, span) == 0;
        write_format(writer, "<input type=submit name=value value=\"%.*s\"%s>", (int)span, at, chosen ? " class=chosen" : "");
        at += span;
        while (*at == ' ')
            at++;
    }
}

static int is_secret(int key)
{
    return key == CONFIG_SEARCH_TEMPLATE;
}

// A value as the page may show it: the secret only as set or empty.
static void write_value(AboutWriter *writer, int key, const char *value)
{
    if (is_secret(key))
        write_text(writer, value[0] ? "set (hidden: it may hold a token)" : "empty");
    else
        write_escaped(writer, value, strlen(value), 200);
}

static void write_entry_row(AboutWriter *writer, const ConfigEntry *entry, const char *target)
{
    write_format(writer, "<tr class=entry data-scope=%s data-target=\"", scope_name(entry->scope));
    write_escaped(writer, target, strlen(target), 260);
    write_format(writer, "\" data-key=\"%s\" data-value=\"", config_keys[entry->key].name);
    write_value(writer, entry->key, entry->value);
    write_format(writer, "\" data-shipped=%d><td class=m>%s</td><td>", entry->shipped, config_keys[entry->key].name);
    write_edit_form(writer, "set", entry->scope, target, entry->key);
    write_value_controls(writer, entry->key, entry->value, "Set");
    write_text(writer, "</form></td><td>");
    if (entry->shipped) {
        write_text(writer, "<span class=note>shipped: a value set here overrides it</span>");
    } else {
        write_edit_form(writer, "remove", entry->scope, target, entry->key);
        write_text(writer, "<input type=submit value=Remove></form>");
    }
    write_text(writer, "</td></tr>");
}

static void page_config(AboutWriter *writer, Browser *browser, BrowserTab *tab, BrowserTab *inspected, uint32_t inspected_id,
                        const AboutRequest *request)
{
    const ConfigTree *tree = browser->config;
    if (!tree) {
        write_text(writer, "<p>There are no settings in this process (the config tree could not be made).</p>");
        return;
    }
    // What the last edit made from this tab's about:config did: said once, then dropped.
    if (tab->about_config_outcome) {
        write_format(writer, "<p id=outcome class=%s data-outcome=%s>", tab->about_config_refused ? "refused" : "saved",
                     tab->about_config_refused ? "refused" : "saved");
        write_escaped(writer, tab->about_config_outcome, strlen(tab->about_config_outcome), 700);
        write_text(writer, "</p>");
        arena_release(tab->arena, tab->about_config_outcome);
        tab->about_config_outcome = NULL;
    }
    char host[256];
    const char *inspected_url = inspected && inspected->js ? js_tab_url(inspected->js) : "";
    browser_url_host(inspected_url, host, sizeof host);
    const char *site = host[0] ? host : NULL;
    uint32_t tab_id = inspected ? inspected->id : 0;
    write_format(writer, "<p class=note id=scope>Values in effect for tab %u", inspected_id);
    if (site) {
        write_text(writer, " on <b>");
        write_escaped(writer, site, strlen(site), 255);
        write_text(writer, "</b>");
    } else {
        write_text(writer, " (its page has no site: global and tab entries only)");
    }
    write_text(writer, ". The order: the tab's entry, the site's for the exact host, then for its registrable domain, the global one, the "
                       "default; yours before the shipped ones. Pages already open keep the settings they were loaded with until they "
                       "load again.</p>");
    if (inspected && inspected->config && inspected->config != tree)
        write_format(writer, "<p class=note id=stale>Tab %u's page was loaded under earlier settings: reload it to apply these.</p>", inspected_id);
    write_format(writer, "<form id=filter method=get><input type=hidden name=tab value=%u><input name=filter value=\"", inspected_id);
    write_escaped(writer, request->filter, strlen(request->filter), 63);
    write_text(writer, "\" placeholder=\"filter: a key, a word or a host\"><input type=submit value=Filter></form>");

    // Every key, with the value in effect and where it came from.
    write_text(writer, "<h2>Settings</h2><table id=keys>");
    for (int key = 0; key < CONFIG_KEY_COUNT; key++) {
        const ConfigKey *row = &config_keys[key];
        if (!matches_filter(request->filter, row->name) && !matches_filter(request->filter, row->description))
            continue;
        const ConfigEntry *entry = config_resolve(tree, (ConfigKeyId)key, tab_id, site);
        const char *value = entry ? entry->value : row->default_value;
        const char *from = "default";
        if (entry && entry->scope == CONFIG_SCOPE_TAB)
            from = "tab";
        else if (entry && entry->scope == CONFIG_SCOPE_SITE)
            from = site && strcmp(entry->target, site) == 0 ? "site-host" : "site-domain";
        else if (entry)
            from = entry->shipped ? "shipped" : "global";
        write_format(writer, "<tr class=key data-key=\"%s\" data-value=\"", row->name);
        write_value(writer, key, value);
        write_format(writer, "\" data-from=%s><td><b class=m>%s</b><br>%s<br><span class=note>", from, row->name, row->description);
        if (row->type == CONFIG_SWITCH)
            write_text(writer, "on or off");
        else if (row->type == CONFIG_CHOICE)
            write_format(writer, "one of: %s", row->choices);
        else
            write_text(writer, "text");
        write_format(writer, " \xC2\xB7 set per:%s%s%s \xC2\xB7 default ", (row->scopes & CONFIG_SCOPE_GLOBAL) ? " global" : "",
                     (row->scopes & CONFIG_SCOPE_SITE) ? " site" : "", (row->scopes & CONFIG_SCOPE_TAB) ? " tab" : "");
        write_value(writer, key, row->default_value);
        write_text(writer, "</span></td><td class=effect><b>");
        write_value(writer, key, value);
        write_text(writer, "</b><br><span class=note>");
        if (!entry) {
            write_text(writer, "the default");
        } else if (entry->scope == CONFIG_SCOPE_TAB) {
            write_format(writer, "tab %u's entry", entry->tab);
        } else if (entry->scope == CONFIG_SCOPE_SITE) {
            write_text(writer, entry->shipped ? "shipped entry for " : "site entry for ");
            write_escaped(writer, entry->target, strlen(entry->target), 255);
            write_text(writer, strcmp(from, "site-host") == 0 ? " (this exact host)" : " (the registrable domain)");
        } else {
            write_text(writer, entry->shipped ? "shipped with the browser" : "your global setting");
        }
        write_text(writer, "</span></td></tr>");
        if (!(row->scopes & CONFIG_SCOPE_GLOBAL))
            continue;
        // The global value: what every page gets without a site or tab entry.
        const ConfigEntry *global = config_resolve(tree, (ConfigKeyId)key, 0, NULL);
        int user_global = 0;
        for (uint32_t index = 0; index < tree->count; index++) {
            const ConfigEntry *candidate = &tree->entries[index];
            user_global |= candidate->key == key && candidate->scope == CONFIG_SCOPE_GLOBAL && !candidate->shipped;
        }
        write_format(writer, "<tr class=edit data-key=\"%s\"><td colspan=2><span class=note>global:</span> ", row->name);
        write_edit_form(writer, "set", CONFIG_SCOPE_GLOBAL, NULL, key);
        write_value_controls(writer, key, global ? global->value : row->default_value, "Set");
        write_text(writer, "</form>");
        if (user_global) {
            write_edit_form(writer, "remove", CONFIG_SCOPE_GLOBAL, NULL, key);
            write_text(writer, "<input type=submit value=\"Reset to default\"></form>");
        }
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");

    // Every site and tab entry, grouped by site, then by tab.
    write_text(writer, "<h2>Site and tab entries</h2><table id=entries>");
    // Site entries (user and shipped) by host, then the key table's order, the user's before the
    // shipped: an insertion sort over indices (a profile holds dozens of entries, not thousands,
    // and qsort would need the tree in a global to compare).
    uint32_t *order = arena_push(writer->arena, (tree->count ? tree->count : 1) * sizeof *order);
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
    uint32_t rows = 0;
    const char *group = NULL;
    for (uint32_t index = 0; index < site_count; index++) {
        const ConfigEntry *entry = &tree->entries[order[index]];
        if (!matches_filter(request->filter, entry->target) && !matches_filter(request->filter, config_keys[entry->key].name))
            continue;
        if (!group || strcmp(group, entry->target) != 0) {
            group = entry->target;
            write_text(writer, "<tr class=group data-site=\"");
            write_escaped(writer, group, strlen(group), 260);
            write_text(writer, "\"><th colspan=3>");
            write_escaped(writer, group, strlen(group), 260);
            write_text(writer, "</th></tr>");
        }
        write_entry_row(writer, entry, entry->target);
        rows++;
    }
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        uint32_t id = browser->tabs[index]->id;
        char target[16];
        snprintf(target, sizeof target, "%u", id);
        int grouped = 0;
        for (uint32_t at = 0; at < tree->count; at++) {
            const ConfigEntry *entry = &tree->entries[at];
            if (entry->key == CONFIG_COMMENT || entry->scope != CONFIG_SCOPE_TAB || entry->tab != id ||
                !matches_filter(request->filter, config_keys[entry->key].name))
                continue;
            if (!grouped)
                write_format(writer, "<tr class=group data-tab=%u><th colspan=3>tab %u (until it closes; never written)</th></tr>", id, id);
            grouped = 1;
            write_entry_row(writer, entry, target);
            rows++;
        }
    }
    write_text(writer, "</table>");
    if (!rows)
        write_text(writer, request->filter[0] ? "<p class=note>No entry matches the filter.</p>" : "<p class=note>No site or tab entries.</p>");

    // A new site entry: everything typed, checked by the file's own grammar.
    write_text(writer, "<h2>Add a site entry</h2><form id=add method=post class=edit data-op=set data-scope=site>"
                       "<input type=hidden name=op value=set><input type=hidden name=scope value=site><input name=target value=\"");
    if (site)
        write_escaped(writer, site, strlen(site), 255);
    write_text(writer, "\" placeholder=\"host, e.g. example.com\"><select name=key>");
    for (int key = 0; key < CONFIG_KEY_COUNT; key++) {
        if (config_keys[key].scopes & CONFIG_SCOPE_SITE)
            write_format(writer, "<option value=\"%s\">%s</option>", config_keys[key].name, config_keys[key].name);
    }
    write_text(writer, "</select><input name=value placeholder=\"value, e.g. off\"><input type=submit value=Add></form>"
                       "<p class=note>An entry for a registrable domain (example.com) covers its subdomains; one for an exact host "
                       "(m.example.com) wins over it.</p>");

    // The file, and what went wrong reading it.
    write_text(writer, "<h2>The file</h2><div id=file>");
    char path[1100];
    if (!browser->files_directory || file_path(path, sizeof path, browser->files_directory, CONFIG_FILE_NAME) != 0) {
        write_text(writer, "<p class=note>This run has no files directory (tests and tools): the settings live in memory and are not "
                           "written.</p>");
    } else {
        write_text(writer, "<p><span class=m>");
        write_escaped(writer, path, strlen(path), 1100);
        write_text(writer, "</span><br><span class=note>Your entries and comments, one per line, rewritten after every change made here or "
                           "by a command; shipped and tab entries are not in it.</span></p>");
        struct stat status;
        if (file_path(path, sizeof path, browser->files_directory, CONFIG_BAD_FILE_NAME) == 0 && stat(path, &status) == 0) {
            write_text(writer, "<p>A config.bad is kept beside it: <span class=m>");
            write_escaped(writer, path, strlen(path), 1100);
            write_text(writer, "</span><br><span class=note>a config.txt that did not parse, as it was (never overwritten); the browser "
                               "started from the defaults.</span></p>");
        }
    }
    size_t capacity = (size_t)ERROR_LOG_SLOTS * ERROR_LOG_SLOT_BYTES + 1;
    char *text = arena_push(writer->arena, capacity);
    size_t length = text ? error_log_format(text, capacity) : 0;
    if (length >= capacity)
        length = capacity - 1;
    size_t end = length;
    const char *line = NULL;
    size_t line_length = 0;
    uint32_t errors = 0;
    while (text && previous_log_line(text, &end, &line, &line_length)) {
        LogLine parsed;
        split_log_line(line, line_length, &parsed);
        if (parsed.lengths[4] != 6 || memcmp(parsed.fields[4], "config", 6) != 0)
            continue;
        if (!errors)
            write_text(writer, "<table id=errors><tr><th>time (UTC)</th><th>reading it failed</th></tr>");
        errors++;
        write_text(writer, "<tr class=config-error><td class=m>");
        if (parsed.lengths[0] >= 19)
            write_escaped(writer, parsed.fields[0] + 11, 8, 8);
        write_text(writer, "</td><td class=m>");
        write_escaped(writer, parsed.message, parsed.message_length, 700);
        write_text(writer, "</td></tr>");
    }
    write_text(writer, errors ? "</table>" : "<p class=note>No errors reading it in this run (about:log keeps the last of them).</p>");
    write_text(writer, "</div>");
}

static int hex_digit(char character)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    character = lower(character);
    return character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

// Field name of the posted body, decoded into output ('+' a space, %XX a byte); "" when the
// body has none. -1 when it does not fit or holds a control byte: no field of these forms has
// one (each is one line), and a newline in a value would end its line in config.txt, so the
// next start would refuse the whole file.
static int form_field(const char *body, size_t length, const char *name, char *output, size_t capacity)
{
    size_t name_length = strlen(name);
    output[0] = 0;
    for (size_t at = 0; at < length;) {
        size_t end = at;
        while (end < length && body[end] != '&')
            end++;
        int named = end - at > name_length && memcmp(body + at, name, name_length) == 0 && body[at + name_length] == '=';
        if (!named) {
            at = end + 1;
            continue;
        }
        size_t used = 0;
        for (size_t index = at + name_length + 1; index < end; index++) {
            int byte = (unsigned char)body[index];
            if (byte == '+') {
                byte = ' ';
            } else if (byte == '%') {
                int high = index + 2 < end ? hex_digit(body[index + 1]) : -1;
                int low = index + 2 < end ? hex_digit(body[index + 2]) : -1;
                if (high < 0 || low < 0)
                    return -1;
                byte = high * 16 + low;
                index += 2;
            }
            if (byte < 0x20 || byte == 0x7F || used + 1 >= capacity)
                return -1;
            output[used++] = (char)byte;
        }
        output[used] = 0;
        return 0;
    }
    return 0;
}

// The trust boundary for edits: body is whatever the form posted (the user typed some of it),
// so every field is bounded and the line it becomes is judged by config_parse_line alone.
void about_config_submit(Browser *browser, BrowserTab *tab, const char *body, size_t length)
{
    char op[16];
    char scope[16];
    char target[256];
    char key[64];
    char value[2048];
    char outcome[800];
    int refused = 1;
    if (form_field(body, length, "op", op, sizeof op) != 0 || form_field(body, length, "scope", scope, sizeof scope) != 0 ||
        form_field(body, length, "target", target, sizeof target) != 0 || form_field(body, length, "key", key, sizeof key) != 0 ||
        form_field(body, length, "value", value, sizeof value) != 0) {
        snprintf(outcome, sizeof outcome, "Not saved: a field is too long or holds a control character.");
    } else if (strcmp(op, "set") != 0 && strcmp(op, "remove") != 0) {
        snprintf(outcome, sizeof outcome, "Not saved: '%s' is not an edit (set or remove).", op);
    } else if (strcmp(scope, "global") != 0 && (target[0] == 0 || strchr(target, ' '))) {
        snprintf(outcome, sizeof outcome, "Not saved: '%s' is not a %s.", target, strcmp(scope, "tab") == 0 ? "tab id" : "host");
    } else {
        int remove = strcmp(op, "remove") == 0;
        // Hosts are compared lowercase and the grammar wants them so; a phone keyboard
        // capitalises the first letter typed.
        for (char *at = target; *at; at++)
            *at = lower(*at);
        int found = config_key_find(key, strlen(key));
        // A removal names a slot, not a value: the key's own default stands in, so the line
        // always parses (config.set's "default" does the same).
        const char *line_value = remove && found >= 0 ? config_keys[found].default_value : value;
        char line[2600];
        int written = strcmp(scope, "global") == 0 ? snprintf(line, sizeof line, "global %s %s", key, line_value)
                                                   : snprintf(line, sizeof line, "%s %s %s %s", scope, target, key, line_value);
        ConfigEntry entry;
        char why[300];
        if (written <= 0 || (size_t)written >= sizeof line) {
            snprintf(outcome, sizeof outcome, "Not saved: the line is too long.");
        } else if (config_parse_line(browser->scratch, line, (size_t)written, &entry, why, sizeof why) != 0) {
            snprintf(outcome, sizeof outcome, "Not saved: %s.", why);
        } else if (entry.scope == CONFIG_SCOPE_TAB && !browser_find_tab(browser, entry.tab)) {
            snprintf(outcome, sizeof outcome, "Not saved: there is no tab %u.", entry.tab);
        } else if (browser_config_edit(browser, &entry, remove) != 0) {
            snprintf(outcome, sizeof outcome, "Not saved: out of memory.");
        } else {
            refused = 0;
            const char *shown = is_secret(entry.key) ? "(hidden)" : entry.value;
            if (remove && entry.scope == CONFIG_SCOPE_GLOBAL)
                snprintf(outcome, sizeof outcome, "Reset: global %s is back to %s.", key,
                         is_secret(entry.key) ? "its default" : config_value(browser->config, entry.key, 0, NULL));
            else if (remove)
                snprintf(outcome, sizeof outcome, "Removed: %s %s %s.", scope, target, key);
            else if (entry.scope == CONFIG_SCOPE_GLOBAL)
                snprintf(outcome, sizeof outcome, "Saved: global %s %s.", key, shown);
            else
                snprintf(outcome, sizeof outcome, "Saved: %s %s %s %s.", scope, target, key, shown);
        }
    }
    tab_set_text(tab, &tab->about_config_outcome, outcome, strlen(outcome));
    tab->about_config_refused = (uint8_t)refused;
}

// ---- about:about ----------------------------------------------------------------------------------

// ---- about:downloads (#134) ------------------------------------------------------------------------

static void page_downloads(AboutWriter *writer, Browser *browser, uint32_t inspected_id, const AboutRequest *request)
{
    if (request->reveal) {
        BrowserDownload *entry = download_find(browser, request->reveal);
        if (entry && entry->state == DOWNLOAD_DONE && entry->path[0] && browser->platform.download_reveal) {
            browser->counters.platform_calls++;
            browser->platform.download_reveal(browser->platform.context, entry->path);
            write_text(writer, "<p id=outcome>Showed the folder of ");
            write_escaped(writer, entry->name, strlen(entry->name), 256);
            write_text(writer, ".</p>");
        } else {
            write_text(writer, "<p id=outcome class=refused>That download has no folder to show (gone from the list, not finished, or this "
                               "platform cannot show folders).</p>");
        }
    }
    write_text(writer, "<p class=note>Answers saved instead of shown: an attachment, a type this browser cannot show (zip, pdf, apk, epub...), "
                       "or a link with a download attribute. Files go to the platform's download folder and are never written over: a "
                       "taken name gets \"(1)\", \"(2)\"... Newest last; reload to look again.</p>");
    if (browser->download_count == 0) {
        write_text(writer, "<p>Nothing downloaded since the browser started.</p>");
        return;
    }
    write_text(writer, "<table><tr><th>file</th><th class=n>size</th><th>state</th><th>where</th><th>from</th></tr>");
    for (uint32_t index = 0; index < browser->download_count; index++) {
        const BrowserDownload *entry = &browser->downloads[index];
        write_text(writer, "<tr><td>");
        write_escaped(writer, entry->name, strlen(entry->name), 256);
        write_text(writer, "</td><td class=n>");
        write_size(writer, entry->received);
        if (entry->expected) {
            write_text(writer, " of ");
            write_size(writer, entry->expected);
        }
        write_text(writer, "</td><td>");
        if (entry->state == DOWNLOAD_ACTIVE) {
            if (entry->expected)
                write_format(writer, "downloading, %u %%", (unsigned)(entry->received * 100 / entry->expected));
            else
                write_text(writer, "downloading");
        } else if (entry->state == DOWNLOAD_DONE) {
            write_format(writer, "done in %lld ms", (long long)(entry->ended_ms - entry->started_ms));
        } else {
            write_text(writer, "failed: ");
            write_escaped(writer, entry->error, strlen(entry->error), 160);
        }
        write_text(writer, "</td><td class=m>");
        if (entry->path[0]) {
            write_escaped(writer, entry->path, strlen(entry->path), 1024);
            if (entry->state == DOWNLOAD_DONE && browser->platform.download_reveal)
                write_format(writer, " <a href=\"about:downloads?tab=%u&reveal=%u\">show in folder</a>", inspected_id, entry->id);
        } else if (entry->buffered) {
            write_text(writer, "handed to the system (share sheet)");
        }
        write_text(writer, "</td><td class=m>");
        write_escaped(writer, entry->url, strlen(entry->url), 300);
        write_text(writer, "</td></tr>");
    }
    write_text(writer, "</table>");
}

static void page_about(AboutWriter *writer, Browser *browser, uint32_t inspected_id)
{
    // The build first (#134): what to quote in a bug report.
    write_text(writer, "<h2>This browser</h2><table><tr><td>build</td><td class=m>");
    write_escaped(writer, browser->build_label, strlen(browser->build_label), 63);
    write_text(writer, "</td><td class=note>the git commit it was built from (releases are named by it: browser-");
    write_escaped(writer, browser->build_label, strlen(browser->build_label), 63);
    write_text(writer, ".apk / .exe / -linux)</td></tr>");
    if (browser->build_platform[0]) {
        write_text(writer, "<tr><td>platform</td><td class=m>");
        write_escaped(writer, browser->build_platform, strlen(browser->build_platform), 63);
        write_text(writer, "</td><td></td></tr>");
    }
    write_text(writer, "<tr><td>user agent</td><td class=m>");
    const char *agent = browser->honest_user_agent ? browser->honest_user_agent : "";
    write_escaped(writer, agent, strlen(agent), 300);
    write_text(writer, "</td><td class=note>ours; a site set to ua = chrome is told Chrome's</td></tr>");
    write_format(writer, "<tr><td>JavaScript</td><td class=m>QuickJS-ng %d.%d.%d</td><td></td></tr>", QJS_VERSION_MAJOR, QJS_VERSION_MINOR,
                 QJS_VERSION_PATCH);
    write_text(writer, "<tr><td>engine</td><td colspan=2>its own HTML parser (html5lib tests), CSS cascade with flex and grid layout, a software "
                       "renderer on the desktop, Web Workers, media through the platform's decoders, a compiled-script cache, saved pages "
                       "for offline, downloads to files</td></tr></table>");
    write_text(writer, "<h2>Pages</h2><p class=note>Views of the browser core's own state, made by the core and drawn by its own engine. They "
                       "only look: the tab they inspect is not changed by opening them. Each is a snapshot; reload to look again. "
                       "about:config also changes settings, through its own forms only.</p><table>");
    for (size_t index = 0; index < about_page_count; index++) {
        write_format(writer, "<tr><td><a href=\"about:%s?tab=%u\">about:%s</a></td><td>%s</td></tr>", about_pages[index].name, inspected_id,
                     about_pages[index].name, about_pages[index].question);
    }
    write_text(writer, "</table><h2>Tabs</h2><table>");
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        write_format(writer, "<tr%s><td>", tab->id == inspected_id ? " class=mine" : "");
        write_tab_identity(writer, tab);
        write_format(writer, "</td><td><a href=\"about:about?tab=%u\">inspect</a></td></tr>", tab->id);
    }
    write_text(writer, "</table>");
}

// ---- the entry point ------------------------------------------------------------------------------

char *about_page(Browser *browser, BrowserTab *tab, Arena *arena, const char *url, size_t *length, char **resolved)
{
    int64_t started = browser_now(browser);
    AboutRequest request;
    parse_request(url, &request);
    if (request.name[0] == 0)
        memcpy(request.name, "about", 6);  // "about:" alone is the index
    AboutWriter writer = {arena, NULL, 0, 0, ABOUT_HTML_LIMIT - 1024, 0};
    *length = 0;
    *resolved = NULL;
    if (strcmp(request.name, "blank") == 0) {
        static char blank_url[] = "about:blank";
        *resolved = blank_url;
        char *empty = arena_push(arena, 1);
        if (empty)
            empty[0] = 0;
        return empty;
    }
    int known = 0;
    for (size_t index = 0; index < about_page_count; index++)
        known |= strcmp(about_pages[index].name, request.name) == 0;
    BrowserTab *previous = browser_find_tab(browser, browser->previous_tab);
    uint32_t inspected_id = request.has_tab ? request.tab : previous && previous != tab ? previous->id : tab->id;
    BrowserTab *inspected = browser_find_tab(browser, inspected_id);
    if (known) {
        char canonical[160];
        int written = snprintf(canonical, sizeof canonical, "about:%s?tab=%u", request.name, inspected_id);
        if (request.node != NODE_NONE)
            written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&node=%u", request.node);
        if (request.has_from)
            written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&from=%u", request.from);
        // The filter's characters need no escaping (parse_request keeps only safe ones).
        for (size_t at = 0; request.filter[at] && (size_t)written + 8 < sizeof canonical; at++) {
            if (at == 0)
                written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&filter=");
            canonical[written++] = request.filter[at] == ' ' ? '+' : request.filter[at];
            canonical[written] = 0;
        }
        *resolved = arena_push(arena, strlen(canonical) + 1);
        if (*resolved)
            memcpy(*resolved, canonical, strlen(canonical) + 1);
    }
    write_text(&writer, "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content=\"width=device-width\"><title>about:");
    write_escaped(&writer, request.name, strlen(request.name), 31);
    write_format(&writer, " \xC2\xB7 tab %u</title><style>", inspected_id);
    write_text(&writer, about_style);
    write_text(&writer, "</style></head><body><h1>about:");
    write_escaped(&writer, request.name, strlen(request.name), 31);
    write_text(&writer, "</h1><p id=inspected>");
    if (inspected)
        write_tab_identity(&writer, inspected);
    else
        write_format(&writer, "no tab %u", inspected_id);
    write_text(&writer, "</p><nav>");
    for (size_t index = 0; index < about_page_count; index++) {
        int here = strcmp(about_pages[index].name, request.name) == 0;
        write_format(&writer, "<a%s href=\"about:%s?tab=%u\">%s</a>", here ? " class=here" : "", about_pages[index].name, inspected_id,
                     about_pages[index].name);
    }
    write_text(&writer, "</nav>");
    if (!known) {
        write_text(&writer, "<p>There is no about: page named <b>");
        write_escaped(&writer, request.name, strlen(request.name), 31);
        write_format(&writer, "</b>. <a href=\"about:about?tab=%u\">about:about</a> lists them.</p>", inspected_id);
    } else if (strcmp(request.name, "config") == 0) {
        // The settings are the process's: shown even when the tab named has no page.
        page_config(&writer, browser, tab, inspected, inspected_id, &request);
    } else if (strcmp(request.name, "downloads") == 0) {
        page_downloads(&writer, browser, inspected_id, &request);
    } else if (strcmp(request.name, "about") == 0) {
        page_about(&writer, browser, inspected_id);
    } else if (!inspected || !inspected->js || !js_tab_document(inspected->js)) {
        write_format(&writer, "<p>There is no tab %u (or it shows no page). <a href=\"about:about?tab=%u\">about:about</a> lists the tabs.</p>",
                     inspected_id, tab->id);
    } else if (strcmp(request.name, "dom") == 0) {
        page_dom(&writer, &request, inspected);
    } else if (strcmp(request.name, "layout") == 0) {
        page_layout(&writer, browser, &request, inspected);
    } else if (strcmp(request.name, "displaylist") == 0) {
        page_displaylist(&writer, browser, &request, inspected);
    } else if (strcmp(request.name, "memory") == 0) {
        page_memory(&writer, browser, inspected);
    } else if (strcmp(request.name, "fetch") == 0) {
        page_fetch(&writer, browser, inspected);
    } else if (strcmp(request.name, "scriptcache") == 0) {
        page_scriptcache(&writer, browser);
    } else if (strcmp(request.name, "workers") == 0) {
        page_workers(&writer, browser, inspected);
    } else if (strcmp(request.name, "media") == 0) {
        page_media(&writer, browser, inspected);
    } else if (strcmp(request.name, "timing") == 0) {
        page_timing(&writer, browser, inspected);
    } else if (strcmp(request.name, "log") == 0) {
        page_log(&writer, inspected);
    } else {
        page_about(&writer, browser, inspected_id);
    }
    // The last lines fit in the room the limit held back.
    int truncated = writer.truncated;
    writer.truncated = 0;
    writer.limit = ABOUT_HTML_LIMIT;
    if (truncated)
        write_text(&writer, "<p class=note><b>This page stopped at its size limit (4 MB of HTML).</b></p>");
    write_format(&writer, "<p class=note>Made in %lld ms, ", (long long)(browser_now(browser) - started));
    write_size(&writer, writer.length);
    write_text(&writer, " of HTML.</p></body></html>");
    *length = writer.length;
    return writer.bytes;
}
