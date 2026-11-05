// Host tests for src/c/layout.c with a fixed-advance test font: every code point is 0.5 em
// (8 px at the 16 px base size), wide ones 1 em. Positions are asserted exactly (to 0.01
// px), so a change to margins, line height or wrapping shows up here first.
//
// Numbers worth knowing when reading the expectations: body is inset 8 px; a line is
// 1.2 x size tall with the baseline 0.95 x size below its top (16 px text: 19.2 tall,
// baseline +15.2); <p> margins are 16 px and collapse with body's 8.
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "dom.h"
#include "raster.h"
#include "selector.h"
#include "form.h"
#include "layout.h"
#include "text_select.h"
#include "style.h"

typedef struct Item {
    uint32_t kind;
    float x;
    float y;
    float size;    // TEXT: font size; RECT/LINK: width
    float height;  // RECT/LINK
    uint32_t flags;
    uint32_t color;
    uint32_t stroke;   // PATH: stroke ARGB (color is the fill)
    float path[64];    // PATH: the first 64 floats of its commands (height holds the count)
    char text[256];
} Item;

typedef struct Parsed {
    int valid;
    uint32_t count;
    float width;
    float height;
    Item *items;
} Parsed;

static FontMetrics test_metrics;
// Frame lifetime: every layout here is followed by a reset, as in the shell.
static Arena *test_frame;

static uint32_t read_u32(const char *bytes)
{
    const unsigned char *unsigned_bytes = (const unsigned char *)bytes;
    return (uint32_t)unsigned_bytes[0] | ((uint32_t)unsigned_bytes[1] << 8) | ((uint32_t)unsigned_bytes[2] << 16) |
           ((uint32_t)unsigned_bytes[3] << 24);
}

static float read_f32(const char *bytes)
{
    uint32_t bits = read_u32(bytes);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

// Parses the packed list the same way DisplayList.java does, and insists the item count
// and byte length agree exactly.
static Parsed parse_list(const char *bytes, size_t length)
{
    Parsed parsed;
    memset(&parsed, 0, sizeof parsed);
    if (!bytes || length < 16 || read_u32(bytes) != DISPLAY_LIST_MAGIC)
        return parsed;
    parsed.count = read_u32(bytes + 4);
    parsed.width = read_f32(bytes + 8);
    parsed.height = read_f32(bytes + 12);
    parsed.items = calloc(parsed.count ? parsed.count : 1, sizeof *parsed.items);
    size_t position = 16;
    for (uint32_t index = 0; index < parsed.count; index++) {
        if (position + 4 > length)
            return parsed;
        Item *item = &parsed.items[index];
        item->kind = read_u32(bytes + position);
        size_t text_length = 0;
        const char *text = NULL;
        if (item->kind == DISPLAY_TEXT) {
            if (position + 28 > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->size = read_f32(bytes + position + 12);
            item->flags = read_u32(bytes + position + 16);
            item->color = read_u32(bytes + position + 20);
            text_length = read_u32(bytes + position + 24);
            text = bytes + position + 28;
            position += 28 + ((text_length + 3) & ~(size_t)3);
        } else if (item->kind == DISPLAY_RECT) {
            if (position + 28 > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->size = read_f32(bytes + position + 12);
            item->height = read_f32(bytes + position + 16);
            item->color = read_u32(bytes + position + 20);
            item->flags = read_u32(bytes + position + 24);
            position += 28;
        } else if (item->kind == DISPLAY_LINK) {
            if (position + 24 > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->size = read_f32(bytes + position + 12);
            item->height = read_f32(bytes + position + 16);
            text_length = read_u32(bytes + position + 20);
            text = bytes + position + 24;
            position += 24 + ((text_length + 3) & ~(size_t)3);
        } else if (item->kind == DISPLAY_IMAGE || item->kind == DISPLAY_CLIP_PUSH || item->kind == DISPLAY_PATTERN) {
            size_t size = item->kind == DISPLAY_IMAGE ? 28 : item->kind == DISPLAY_PATTERN ? 48 : 20;
            if (position + size > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->size = read_f32(bytes + position + 12);
            item->height = read_f32(bytes + position + 16);
            position += size;
        } else if (item->kind == DISPLAY_PATH) {
            if (position + 32 > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->color = read_u32(bytes + position + 12);
            item->stroke = read_u32(bytes + position + 16);
            item->size = read_f32(bytes + position + 20);
            item->flags = read_u32(bytes + position + 24);
            uint32_t float_count = read_u32(bytes + position + 28);
            item->height = (float)float_count;
            if (position + 32 + (size_t)float_count * 4 > length)
                return parsed;
            for (uint32_t index = 0; index < float_count && index < 64; index++)
                item->path[index] = read_f32(bytes + position + 32 + index * 4);
            position += 32 + (size_t)float_count * 4;
        } else if (item->kind == DISPLAY_CLIP_POP || item->kind == DISPLAY_LAYER || item->kind == DISPLAY_OPACITY || item->kind == DISPLAY_OPACITY_END) {
            if (position + 8 > length)
                return parsed;
            item->flags = read_u32(bytes + position + 4);
            position += 8;
        } else if (item->kind == 13) {  // DISPLAY_VIDEO: box, surface (flags), natural size (stroke, color)
            if (position + 36 > length)
                return parsed;
            item->x = read_f32(bytes + position + 4);
            item->y = read_f32(bytes + position + 8);
            item->size = read_f32(bytes + position + 12);
            item->height = read_f32(bytes + position + 16);
            item->flags = read_u32(bytes + position + 20);
            item->stroke = read_u32(bytes + position + 24);
            item->color = read_u32(bytes + position + 28);
            position += 36;
        } else {
            return parsed;
        }
        if (position > length)
            return parsed;
        if (text) {
            size_t copy = text_length < sizeof item->text - 1 ? text_length : sizeof item->text - 1;
            memcpy(item->text, text, copy);
            item->text[copy] = 0;
        }
    }
    parsed.valid = position == length;
    return parsed;
}

static Parsed layout_html(const char *html, float width)
{
    Document *document = html_parse(html, strlen(html));
    size_t length;
    char *bytes = layout_document(document, &test_metrics, width, test_frame, &length);
    Parsed parsed = parse_list(bytes, length);
    arena_reset(test_frame);
    document_destroy(document);
    return parsed;
}

static int near(float actual, float expected)
{
    return fabsf(actual - expected) < 0.01f;
}

// The index-th item of a kind, or NULL.
static const Item *nth(const Parsed *parsed, uint32_t kind, uint32_t index)
{
    for (uint32_t position = 0; position < parsed->count; position++) {
        if (parsed->items[position].kind != kind)
            continue;
        if (index == 0)
            return &parsed->items[position];
        index--;
    }
    return NULL;
}

static uint32_t count_kind(const Parsed *parsed, uint32_t kind)
{
    uint32_t total = 0;
    for (uint32_t position = 0; position < parsed->count; position++)
        total += parsed->items[position].kind == kind;
    return total;
}

static char detail[1024];

static int text_is(const Item *item, const char *text, float x, float baseline, float size, uint32_t flags)
{
    if (!item) {
        snprintf(detail, sizeof detail, "missing text item, wanted '%s'", text);
        return 0;
    }
    int matches = item->kind == DISPLAY_TEXT && strcmp(item->text, text) == 0 && near(item->x, x) && near(item->y, baseline) &&
                  near(item->size, size) && item->flags == flags;
    snprintf(detail, sizeof detail, "got '%s' x=%.2f y=%.2f size=%.2f flags=%u; wanted '%s' x=%.2f y=%.2f size=%.2f flags=%u", item->text,
             item->x, item->y, item->size, item->flags, text, x, baseline, size, flags);
    return matches;
}

static int rect_is(const Item *item, uint32_t kind, float x, float y, float width, float height)
{
    if (!item) {
        snprintf(detail, sizeof detail, "missing item of kind %u", kind);
        return 0;
    }
    snprintf(detail, sizeof detail, "got x=%.2f y=%.2f w=%.2f h=%.2f; wanted x=%.2f y=%.2f w=%.2f h=%.2f", item->x, item->y, item->size,
             item->height, x, y, width, height);
    return item->kind == kind && near(item->x, x) && near(item->y, y) && near(item->size, width) && near(item->height, height);
}

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *length = (size_t)size;
    return bytes;
}

static void test_basics(void)
{
    Parsed parsed = layout_html("<p>Hello world</p>", 400);
    check(parsed.valid && parsed.count == 1, "paragraph_one_item", NULL);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "Hello world", 8, 31.2f, 16, 0), "paragraph_position", detail);
    // 16 margin + 19.2 line + 16 margin (body's 8 collapses into both).
    check(near(parsed.height, 51.2f) && near(parsed.width, 96), "paragraph_content_size", NULL);
    free(parsed.items);

    parsed = layout_html("aaaa bbbb cccc", 100);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "aaaa bbbb", 8, 23.2f, 16, 0), "wrap_first_line", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "cccc", 8, 42.4f, 16, 0), "wrap_second_line", detail);
    free(parsed.items);

    // A 96 px viewport leaves an 80 px line: 10 characters fit exactly, 11 do not.
    parsed = layout_html("aaaaaaaaa b", 96);
    check(count_kind(&parsed, DISPLAY_TEXT) == 2, "wrap_one_pixel_over", NULL);
    free(parsed.items);
    parsed = layout_html("aaaaaaaa b", 96);
    check(count_kind(&parsed, DISPLAY_TEXT) == 1, "fits_at_exact_width", NULL);
    free(parsed.items);

    parsed = layout_html("abcdefghijkl", 60);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "abcde", 8, 23.2f, 16, 0) && text_is(nth(&parsed, DISPLAY_TEXT, 2), "kl", 8, 61.6f, 16, 0),
          "long_word_breaks_between_characters", detail);
    free(parsed.items);

    parsed = layout_html("  a \n\t <b> b </b>  c  ", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "a", 8, 23.2f, 16, 0), "collapse_leading_space_dropped", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "b", 24, 23.2f, 16, TEXT_BOLD), "collapse_one_space_between_elements", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 2), "c", 40, 23.2f, 16, 0), "collapse_space_after_element", detail);
    free(parsed.items);

    parsed = layout_html("<h1>Title</h1><p>x</p>", 400);
    // h1: 32 px, margin 0.67 em = 21.44; line 38.4 tall, baseline +30.4.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "Title", 8, 51.84f, 32, TEXT_BOLD), "h1_size_bold_margin", detail);
    // h1 bottom margin 21.44 vs p top 16: the larger wins. 21.44 + 38.4 + 21.44 + 15.2.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "x", 8, 96.48f, 16, 0), "margins_collapse_between_blocks", detail);
    free(parsed.items);

    parsed = layout_html("<h2>a</h2><h3>b</h3><h4>c</h4><h5>d</h5><h6>e</h6>", 400);
    float sizes[5] = {24, 18.72f, 16, 13.28f, 10.72f};
    int all = 1;
    for (int index = 0; index < 5; index++) {
        const Item *item = nth(&parsed, DISPLAY_TEXT, (uint32_t)index);
        all = all && item && near(item->size, sizes[index]) && item->flags == TEXT_BOLD;
    }
    check(all, "h2_to_h6_sizes", NULL);
    free(parsed.items);

    parsed = layout_html("<b>B</b><i>I</i><strong>S</strong><em>E</em><u>U</u><s>X</s>", 400);
    uint32_t flags[6] = {TEXT_BOLD, TEXT_ITALIC, TEXT_BOLD, TEXT_ITALIC, TEXT_UNDERLINE, TEXT_STRIKE};
    all = parsed.valid;
    for (int index = 0; index < 6; index++) {
        const Item *item = nth(&parsed, DISPLAY_TEXT, (uint32_t)index);
        all = all && item && item->flags == flags[index] && near(item->x, 8 + 8 * (float)index);
    }
    check(all, "inline_style_flags", NULL);
    free(parsed.items);
}

static void test_links_and_boxes(void)
{
    Parsed parsed = layout_html("<p><a href='/x'>go</a> there</p>", 400);
    const Item *link_text = nth(&parsed, DISPLAY_TEXT, 0);
    check(text_is(link_text, "go", 8, 31.2f, 16, TEXT_UNDERLINE) && link_text->color == 0xFF0000EEu, "link_text_underlined_blue", detail);
    const Item *link = nth(&parsed, DISPLAY_LINK, 0);
    check(rect_is(link, DISPLAY_LINK, 8, 16, 16, 19.2f) && strcmp(link->text, "/x") == 0, "link_hit_box", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "there", 32, 31.2f, 16, 0), "text_after_link", detail);
    free(parsed.items);

    parsed = layout_html("<a name=x>anchor</a>", 400);
    check(count_kind(&parsed, DISPLAY_LINK) == 0 && nth(&parsed, DISPLAY_TEXT, 0)->flags == 0, "anchor_without_href_is_plain", NULL);
    free(parsed.items);

    // A link wrapping onto a second line gets a hit box per line.
    parsed = layout_html("<a href=y>aaaa bbbb cccc</a>", 100);
    check(count_kind(&parsed, DISPLAY_LINK) == 2 && rect_is(nth(&parsed, DISPLAY_LINK, 1), DISPLAY_LINK, 8, 27.2f, 32, 19.2f),
          "wrapped_link_box_per_line", detail);
    free(parsed.items);

    parsed = layout_html("<p>x <img alt='pic' src=a.png> y</p>", 400);
    // Box: 3 chars + 2 x 4 padding = 32 wide, from x 24, the line's full height.
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 24, 16, 32, 19.2f), "img_alt_box", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "pic", 28, 31.2f, 16, 0), "img_alt_text_inside_box", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 2), "y", 64, 31.2f, 16, 0), "text_after_img", detail);
    free(parsed.items);

    parsed = layout_html("<img alt=''><img src=x>", 400);
    check(count_kind(&parsed, DISPLAY_RECT) == 1 && strcmp(nth(&parsed, DISPLAY_TEXT, 0)->text, "image") == 0, "img_empty_alt_hidden_missing_alt_placeholder",
          NULL);
    free(parsed.items);

    parsed = layout_html("<a href=z><img alt=logo></a>", 400);
    check(count_kind(&parsed, DISPLAY_LINK) == 1, "linked_image_has_hit_box", NULL);
    free(parsed.items);

    parsed = layout_html("<input type=hidden value=secret><input value=go>", 400);
    // A text field draws a fill and an outline; the hidden input draws nothing at all.
    check(count_kind(&parsed, DISPLAY_RECT) == 2 && count_kind(&parsed, DISPLAY_TEXT) == 1 &&
              strcmp(nth(&parsed, DISPLAY_TEXT, 0)->text, "go") == 0,
          "input_box_hidden_skipped", NULL);
    free(parsed.items);
}

static void test_blocks(void)
{
    Parsed parsed = layout_html("<ul><li>one<li>two</ul>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "\xE2\x80\xA2", 32, 31.2f, 16, 0), "ul_bullet_outside", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "one", 48, 31.2f, 16, 0), "ul_item_indented", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 3), "two", 48, 50.4f, 16, 0), "ul_second_item", detail);
    free(parsed.items);

    parsed = layout_html("<ol start=3><li>a<li>b</ol>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "3.", 24, 31.2f, 16, 0) && text_is(nth(&parsed, DISPLAY_TEXT, 2), "4.", 24, 50.4f, 16, 0),
          "ol_numbers_from_start", detail);
    free(parsed.items);

    parsed = layout_html("<ul><li>a<ul><li>b<ul><li>c</ul></ul></ul>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 2), "\xE2\x97\xA6", 72, 50.4f, 16, 0), "nested_list_circle_no_margin", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 4), "\xE2\x96\xAA", 112, 69.6f, 16, 0), "third_level_square", detail);
    free(parsed.items);

    parsed = layout_html("<ul><li><p>para</ul>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "\xE2\x80\xA2", 32, 31.2f, 16, 0) && text_is(nth(&parsed, DISPLAY_TEXT, 1), "para", 48, 31.2f, 16, 0),
          "marker_on_first_line_of_nested_block", detail);
    free(parsed.items);

    parsed = layout_html("<ul><li></li><li>x</ul>", 400);
    check(count_kind(&parsed, DISPLAY_TEXT) == 2, "empty_item_marker_not_carried", NULL);
    free(parsed.items);

    parsed = layout_html("<blockquote>q q q q q</blockquote>", 200);
    // 200 - 16 body - 80 quote = 104 px: "q q q q q" is 72, fits; starts at 48.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "q q q q q", 48, 31.2f, 16, 0), "blockquote_indent", detail);
    free(parsed.items);

    parsed = layout_html("<blockquote>q q q q q q q</blockquote>", 180);
    // 84 px wide: "q q q q q" is 72, the next " q" would make 88.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "q q", 48, 50.4f, 16, 0), "blockquote_narrower_wrap", detail);
    free(parsed.items);

    parsed = layout_html("<dl><dt>term<dd>definition</dl>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "term", 8, 31.2f, 16, TEXT_BOLD) &&
              text_is(nth(&parsed, DISPLAY_TEXT, 1), "definition", 48, 50.4f, 16, 0),
          "dl_dt_dd", detail);
    free(parsed.items);

    parsed = layout_html("<pre>a  b\n  c\tx</pre>", 400);
    // 13 px monospace, margin 13 (beats body 8), line 15.6, baseline +12.35.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "a  b", 8, 25.35f, 13, TEXT_MONOSPACE), "pre_keeps_spaces", detail);
    // "  c" then a tab to column 8 (6.5 px per character).
    const Item *second = nth(&parsed, DISPLAY_TEXT, 1);
    check(text_is(second, "  c     x", 8, 40.95f, 13, TEXT_MONOSPACE), "pre_newline_and_tab", detail);
    free(parsed.items);

    parsed = layout_html("<pre>a very long preformatted line that does not wrap</pre>", 100);
    check(count_kind(&parsed, DISPLAY_TEXT) == 1 && parsed.width > 100, "pre_does_not_wrap", NULL);
    free(parsed.items);

    parsed = layout_html("<p>see <code>x()</code></p>", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "x()", 40, 31.2f, 13, TEXT_MONOSPACE), "code_inline_monospace", detail);
    free(parsed.items);

    parsed = layout_html("a<br>b<br><br>c", 400);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "b", 8, 42.4f, 16, 0) && text_is(nth(&parsed, DISPLAY_TEXT, 2), "c", 8, 80.8f, 16, 0),
          "br_and_empty_line", detail);
    free(parsed.items);

    parsed = layout_html("<p>a</p><hr><p>b</p>", 400);
    // a's line ends at 35.2; hr margin 8 vs p's 16 -> 16; rule at 51.2; then 2 px and 16 margin.
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 8, 51.2f, 384, 1), "hr_rule", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 1), "b", 8, 84.4f, 16, 0), "hr_spacing", detail);
    free(parsed.items);

    parsed = layout_html("<table><tr><td>a<td>b</tr><tr><th>c</table>", 400);
    // Table layout: 2 px border-spacing around and between cells, 1 px UA cell padding.
    // "a" at 8 + 2 + 1, baseline 8 + 2 + 1 + 15.2; column 0 is 10 wide, so "b" at
    // 10 + 10 + 2 + 1; row 1 is 21.2 tall, row 2 starts at 10 + 21.2 + 2.
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "a", 11, 26.2f, 16, 0) && text_is(nth(&parsed, DISPLAY_TEXT, 1), "b", 23, 26.2f, 16, 0) &&
              text_is(nth(&parsed, DISPLAY_TEXT, 2), "c", 11, 49.4f, 16, TEXT_BOLD),
          "table_rows_cells_spaced", detail);
    free(parsed.items);

    parsed = layout_html("<head><title>T</title><style>p{}</style></head><body><script>x</script><template>t</template>"
                         "<p hidden>h</p><noscript>n</noscript><svg><text>s</text></svg>v",
                         400);
    check(count_kind(&parsed, DISPLAY_TEXT) == 1 && strcmp(nth(&parsed, DISPLAY_TEXT, 0)->text, "v") == 0, "display_none_elements", NULL);
    free(parsed.items);

    parsed = layout_html("\xE4\xBD\xA0\xE5\xA5\xBD \xFF", 400);
    // Two wide characters (16 px each), a space, and an invalid byte measured as U+FFFD.
    check(parsed.valid && near(parsed.width, 8 + 32 + 8 + 8), "wide_and_invalid_utf8_measured", NULL);
    free(parsed.items);

    parsed = layout_html("", 400);
    check(parsed.valid && parsed.count == 0 && near(parsed.height, 8), "empty_document", NULL);
    free(parsed.items);
}

// m11: floats, clearance, borders under content, small widths, ::first-letter.
static void test_floats(void)
{
    // A 100 px left float: the text beside it starts at its right edge; a cleared block
    // starts below it.
    Parsed parsed = layout_html("<body style='margin:0'><div style='float:left;width:100px;height:50px;background:#00f'></div>"
                                "text<div style='clear:left;height:10px;background:#0f0'></div></body>", 400);
    const Item *float_box = nth(&parsed, DISPLAY_RECT, 1);
    const Item *text = nth(&parsed, DISPLAY_TEXT, 0);
    const Item *cleared = nth(&parsed, DISPLAY_RECT, 0);
    check(text && near(text->x, 100), "float_left_shortens_line", NULL);
    check(cleared && near(cleared->y, 50), "clear_left_below_float", NULL);
    check(float_box && near(float_box->x, 0) && near(float_box->y, 0) && near(float_box->size, 100), "float_left_box", NULL);
    free(parsed.items);
    // A right float sits at the right edge.
    parsed = layout_html("<body style='margin:0'><div style='float:right;width:30px;height:30px;background:#00f'></div></body>", 400);
    float_box = nth(&parsed, DISPLAY_RECT, 0);
    check(float_box && near(float_box->x, 370), "float_right_edge", NULL);
    free(parsed.items);
    // An overflow:hidden block (a new formatting context) contains its floats.
    parsed = layout_html("<body style='margin:0'><div style='overflow:hidden;background:#f00'><div style='float:left;width:10px;height:40px'></div></div></body>", 400);
    const Item *container = nth(&parsed, DISPLAY_RECT, 0);
    check(container && near(container->height, 40), "context_contains_floats", NULL);
    free(parsed.items);
    // #113 (8): the clearfix idiom (w3.css .w3-row:after{content:"";display:table;clear:both}).
    // The empty block-level ::after clears the float, so the row holds it and the dark footer
    // after the row starts below it; before, the footer started at the top and its background
    // covered w3schools' whole page, video included.
    parsed = layout_html("<body style='margin:0'><style>.row:after,.row:before{content:'';display:table;clear:both}</style>"
                         "<div class=row style='background:#f00'><div style='float:left;width:100%;height:100px'>video</div></div>"
                         "<div style='height:10px;background:#00f'></div></body>", 400);
    const Item *row = nth(&parsed, DISPLAY_RECT, 0);
    const Item *footer = nth(&parsed, DISPLAY_RECT, 1);
    char detail[128];
    snprintf(detail, sizeof detail, "row %.1f+%.1f, footer at %.1f", row ? row->y : -1, row ? row->height : -1, footer ? footer->y : -1);
    check(row && footer && row->color == 0xFFFF0000u && near(row->height, 100) && near(footer->y, 100), "clearfix_after_contains_floats", detail);
    free(parsed.items);
}

static void test_painting_m11(void)
{
    // A child pulled over its parent's border paints over it.
    Parsed parsed = layout_html("<body style='margin:0'><div style='border-left:10px solid red'><div style='margin-left:-10px;border-left:10px solid black'>x</div></div></body>", 400);
    const Item *parent_border = nth(&parsed, DISPLAY_RECT, 0);
    const Item *child_border = nth(&parsed, DISPLAY_RECT, 1);
    check(parent_border && child_border && parent_border->color == 0xFFFF0000u && child_border->color == 0xFF000000u, "border_under_child", NULL);
    free(parsed.items);
    // An author width under 32 px is the width.
    parsed = layout_html("<body style='margin:0'><div style='width:5px;height:5px;background:#00f'></div></body>", 400);
    const Item *small = nth(&parsed, DISPLAY_RECT, 0);
    check(small && near(small->size, 5), "small_author_width", NULL);
    free(parsed.items);
    // ::first-letter takes the first letter (and its punctuation) in its own style.
    parsed = layout_html("<style>p::first-letter{font-size:32px}</style><p>\"Hello</p>", 400);
    const Item *letter = nth(&parsed, DISPLAY_TEXT, 0);
    const Item *rest = nth(&parsed, DISPLAY_TEXT, 1);
    check(letter && rest && strcmp(letter->text, "\"H") == 0 && near(letter->size, 32) && strcmp(rest->text, "ello") == 0, "first_letter", NULL);
    free(parsed.items);
}

// m11: break opportunities (UAX #14 subset).
static void test_line_breaking(void)
{
    // Ideographs break anywhere, but a fullwidth comma never starts a line: with room for
    // three, the third ideograph goes down with it.
    Parsed parsed = layout_html("<body style='margin:0'>\xe4\xb8\xad\xe4\xb8\xad\xe4\xb8\xad\xef\xbc\x8c\xe6\x96\x87</body>", 48);
    const Item *first = nth(&parsed, DISPLAY_TEXT, 0);
    const Item *second = nth(&parsed, DISPLAY_TEXT, 1);
    check(first && second && strcmp(first->text, "\xe4\xb8\xad\xe4\xb8\xad") == 0 &&
              strcmp(second->text, "\xe4\xb8\xad\xef\xbc\x8c\xe6\x96\x87") == 0,
          "cjk_no_break_before_closing_punctuation", NULL);
    free(parsed.items);
    // After a hyphen a line may break.
    parsed = layout_html("<body style='margin:0'>foo-bar</body>", 40);
    first = nth(&parsed, DISPLAY_TEXT, 0);
    second = nth(&parsed, DISPLAY_TEXT, 1);
    check(first && second && strcmp(first->text, "foo-") == 0 && strcmp(second->text, "bar") == 0, "break_after_hyphen", NULL);
    free(parsed.items);
    // word-break: break-all breaks between letters; keep-all keeps ideographs together.
    parsed = layout_html("<body style='margin:0;word-break:break-all'>ab cdefgh</body>", 40);
    first = nth(&parsed, DISPLAY_TEXT, 0);
    check(first && strcmp(first->text, "ab cd") == 0, "word_break_break_all", NULL);
    free(parsed.items);
}

// m11: counters, counters(), attr() and quotes in generated content.
static void test_generated_content(void)
{
    Parsed parsed = layout_html("<style>body{counter-reset:c 4} p{counter-increment:c} p::before{content:counter(c) '.' counter(c, upper-roman) ' '}"
                                "</style><p>a</p><p>b</p>", 400);
    const Item *first = nth(&parsed, DISPLAY_TEXT, 0);
    const Item *second = nth(&parsed, DISPLAY_TEXT, 1);
    check(first && second && strncmp(first->text, "5.V", 3) == 0 && strncmp(second->text, "6.VI", 4) == 0, "counter_increment_and_style", NULL);
    free(parsed.items);
    parsed = layout_html("<style>ol{counter-reset:item} li{display:block;counter-increment:item} li::before{content:counters(item, '.') ' '}</style>"
                         "<ol><li>a<ol><li>b</li></ol></li></ol>", 400);
    second = nth(&parsed, DISPLAY_TEXT, 1);
    check(second && strncmp(second->text, "1.1 ", 4) == 0, "counters_nested", NULL);
    free(parsed.items);
    parsed = layout_html("<style>a::after{content:' (' attr(href) ')'} q::before{content:open-quote} q::after{content:close-quote}</style>"
                         "<a href=x>l</a> <q>q</q>", 400);
    int found_attr = 0;
    for (uint32_t index = 0; index < parsed.count; index++)
        found_attr |= parsed.items[index].kind == DISPLAY_TEXT && strstr(parsed.items[index].text, "(x)") != NULL;
    check(found_attr, "attr_in_content", NULL);
    free(parsed.items);
}

static void test_fixtures(const char *fixtures)
{
    char path[1024];
    size_t length;
    snprintf(path, sizeof path, "%s/example.com.html", fixtures);
    char *html = read_file(path, &length);
    if (!html) {
        check(0, "fixture_example_com_readable", path);
        return;
    }
    Document *document = html_parse(html, length);
    size_t list_length;
    char *bytes = layout_document(document, &test_metrics, 360, test_frame, &list_length);
    Parsed parsed = parse_list(bytes, list_length);
    // The fixture's own <style> applies now (milestone 7): body max-width 26em, margin auto,
    // padding 25vh 2em 2em, text-align center, line-height 1.6. At 360 px the content box is
    // 360 - 2 x 32 = 296 px from x 32; the host viewport is 800 px tall, so 25vh = 200.
    int all = parsed.valid && parsed.count >= 4;
    float first_baseline = 200 + 16 + (25.6f - 19.2f) / 2 + 16 * 0.95f;
    for (uint32_t index = 0; all && index < parsed.count; index++) {
        const Item *line = nth(&parsed, DISPLAY_TEXT, index);
        float width = 8.0f * (float)strlen(line->text);  // 0.5 em test font, ASCII text
        all = near(line->y, first_baseline + 25.6f * (float)index) && near(line->x * 2 + width, 2 * 32 + 296) && width <= 296;
        if (!all)
            snprintf(detail, sizeof detail, "line %u '%s' at %.2f,%.2f", index, line->text, line->x, line->y);
    }
    check(all, "example_com_styled_lines_centered_at_360", detail);
    check(near(parsed.height, 200 + 16 + (float)parsed.count * 25.6f + 16 + 32), "example_com_styled_height", NULL);
    free(parsed.items);
    arena_reset(test_frame);
    document_destroy(document);
    free(html);

    snprintf(path, sizeof path, "%s/hostile.html", fixtures);
    html = read_file(path, &length);
    if (!html) {
        check(0, "fixture_hostile_readable", path);
        return;
    }
    document = html_parse(html, length);
    bytes = layout_document(document, &test_metrics, 360, test_frame, &list_length);
    parsed = parse_list(bytes, list_length);
    int found_deep = 0;
    for (uint32_t index = 0; index < parsed.count; index++)
        found_deep |= parsed.items[index].kind == DISPLAY_TEXT && strstr(parsed.items[index].text, "deepest") != NULL;
    check(parsed.valid && parsed.count > 10 && isfinite(parsed.height) && parsed.height > 0, "hostile_layout_valid", NULL);
    check(found_deep, "hostile_deep_text_laid_out", NULL);
    // The 300 KB href is one link box whose href is carried whole.
    check(list_length > 300000, "hostile_huge_href_carried", NULL);
    free(parsed.items);
    arena_reset(test_frame);
    document_destroy(document);
    free(html);
}

// Form controls at the test metrics: every character 0.5 em, control text 16 x 0.8333 =
// 13.333 px, so '0' (the width unit for size/cols) is 6.667 px.
static Parsed layout_document_now(Document *document, float width)
{
    size_t length;
    char *bytes = layout_document(document, &test_metrics, width, test_frame, &length);
    Parsed parsed = parse_list(bytes, length);
    arena_reset(test_frame);
    return parsed;
}

static uint32_t find_id(Document *document, const char *id)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

static uint32_t count_text(const Parsed *parsed, const char *text)
{
    uint32_t total = 0;
    for (uint32_t position = 0; position < parsed->count; position++)
        total += parsed->items[position].kind == DISPLAY_TEXT && strcmp(parsed->items[position].text, text) == 0;
    return total;
}

static void test_controls(void)
{
    Parsed parsed = layout_html("<input value=go>", 400);
    const Item *fill = nth(&parsed, DISPLAY_RECT, 0);
    const Item *outline = nth(&parsed, DISPLAY_RECT, 1);
    check(fill && outline && fill->flags == (RECT_FILL | RECT_ROUND) && outline->flags == (RECT_OUTLINE | RECT_ROUND) &&
              near(outline->size, 20 * 6.6667f + 10) && outline->color == 0xFF767676u,
          "control_text_box_size_20", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "go", 13, nth(&parsed, DISPLAY_TEXT, 0)->y, 16 * 0.8333f, 0), "control_text_value", detail);
    free(parsed.items);

    parsed = layout_html("<input type=password value='\xC5\x9Fifre'>", 400);
    check(count_text(&parsed, "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") == 1 && count_text(&parsed, "\xC5\x9Fifre") == 0,
          "control_password_masked_per_code_point", NULL);
    free(parsed.items);

    parsed = layout_html("<input placeholder='Ara'>", 400);
    check(nth(&parsed, DISPLAY_TEXT, 0) && strcmp(nth(&parsed, DISPLAY_TEXT, 0)->text, "Ara") == 0 &&
              nth(&parsed, DISPLAY_TEXT, 0)->color == 0xFF757575u,
          "control_placeholder_grey", NULL);
    free(parsed.items);

    parsed = layout_html("<input type=checkbox checked><input type=checkbox><input type=radio><input type=radio checked>", 400);
    const Item *ticked = nth(&parsed, DISPLAY_RECT, 0);
    const Item *empty = nth(&parsed, DISPLAY_RECT, 1);
    const Item *radio = nth(&parsed, DISPLAY_RECT, 2);
    const Item *radio_on = nth(&parsed, DISPLAY_RECT, 3);
    const Item *radio_dot = nth(&parsed, DISPLAY_RECT, 4);
    check(ticked && ticked->flags == (RECT_FILL | RECT_ROUND) && near(ticked->size, 13) && count_text(&parsed, "\xE2\x9C\x93") == 1 &&
              empty && empty->flags == (RECT_OUTLINE | RECT_ROUND),
          "control_checkbox_checked_and_not", NULL);
    check(radio && radio->flags == (RECT_OUTLINE | RECT_OVAL) && radio_on && radio_on->flags == (RECT_OUTLINE | RECT_OVAL) && radio_dot &&
              radio_dot->flags == (RECT_FILL | RECT_OVAL) && near(radio_dot->size, 7),
          "control_radio_oval_and_dot", NULL);
    free(parsed.items);

    parsed = layout_html("<input type=submit><button>Ara <b>simdi</b></button><input type=reset value=Temizle>", 400);
    check(count_text(&parsed, "Submit") == 1 && count_text(&parsed, "Ara simdi") == 1 && count_text(&parsed, "simdi") == 0 &&
              count_text(&parsed, "Temizle") == 1,
          "control_button_labels", NULL);
    check(nth(&parsed, DISPLAY_RECT, 0)->color == 0xFFEFEFEFu, "control_button_grey_fill", NULL);
    free(parsed.items);

    parsed = layout_html("<select><option>Bir<option selected>\xC4\xB0ki<option>\xC3\x9C\xC3\xA7 uzun</select>", 400);
    check(count_text(&parsed, "\xC4\xB0ki") == 1 && count_text(&parsed, "\xE2\x96\xBE") == 1 && count_text(&parsed, "Bir") == 0,
          "control_select_shows_selected", NULL);
    // Width: the widest option ("\xC3\x9C\xC3\xA7 uzun", 7 x 6.667) + arrow 6.667 + 3 x 5 padding.
    check(near(nth(&parsed, DISPLAY_RECT, 1)->size, 8 * 6.6667f + 15), "control_select_width_widest_option", detail);
    free(parsed.items);

    parsed = layout_html("<textarea rows=3>a\nb</textarea>", 400);
    const Item *first = NULL;
    const Item *second = NULL;
    for (uint32_t position = 0; position < parsed.count; position++) {
        if (parsed.items[position].kind == DISPLAY_TEXT && strcmp(parsed.items[position].text, "a") == 0)
            first = &parsed.items[position];
        if (parsed.items[position].kind == DISPLAY_TEXT && strcmp(parsed.items[position].text, "b") == 0)
            second = &parsed.items[position];
    }
    check(first && second && near(second->y - first->y, 16 * 0.8333f * 1.2f), "control_textarea_lines", NULL);
    // Height: 3 rows of 16 px plus 2 x 5 padding.
    check(near(nth(&parsed, DISPLAY_RECT, 1)->height, 3 * 16 * 0.8333f * 1.2f + 10), "control_textarea_rows_height", detail);
    free(parsed.items);

    Document *document = html_parse("<p>x</p><input id=i value=abc size=10>", strlen("<p>x</p><input id=i value=abc size=10>"));
    uint32_t input = find_id(document, "i");
    form_focus(document, input);
    parsed = layout_document_now(document, 400);
    const Item *caret = NULL;
    for (uint32_t position = 0; position < parsed.count; position++) {
        if (parsed.items[position].kind == DISPLAY_RECT && near(parsed.items[position].size, 1.5f))
            caret = &parsed.items[position];
    }
    check(caret && near(caret->x, 13 + 3 * 6.6667f) && caret->color == 0xFF000000u, "control_caret_after_value", detail);
    check(nth(&parsed, DISPLAY_RECT, 1)->color == 0xFF1A73E8u, "control_focus_ring_blue", NULL);
    free(parsed.items);
    uint16_t composing[] = {'a', 'b', 'c', 0x00FC};
    form_edit_sync(document, input, composing, 4, 4, 3, 4);
    parsed = layout_document_now(document, 400);
    const Item *underline = NULL;
    for (uint32_t position = 0; position < parsed.count; position++) {
        if (parsed.items[position].kind == DISPLAY_RECT && near(parsed.items[position].height, 1))
            underline = &parsed.items[position];
    }
    check(underline && near(underline->x, 13 + 3 * 6.6667f) && near(underline->size, 6.6667f), "control_composition_underline", detail);
    free(parsed.items);
    char long_value[101];
    memset(long_value, 'x', 100);
    long_value[99] = 'z';
    long_value[100] = 0;
    form_set_value(document, input, long_value, 100);
    parsed = layout_document_now(document, 400);
    const Item *shown = NULL;
    for (uint32_t position = 0; position < parsed.count; position++) {
        if (parsed.items[position].kind == DISPLAY_TEXT && parsed.items[position].text[0] == 'x')
            shown = &parsed.items[position];
    }
    // size=10: 66.7 px inside, 10 characters; the caret is at the end, so the tail shows.
    check(shown && strlen(shown->text) == 10 && shown->text[9] == 'z', "control_long_value_keeps_caret_in_view", shown ? shown->text : "none");
    free(parsed.items);
    float box[4];
    int found = layout_find_box(document, &test_metrics, 400, test_frame, input, box);
    arena_reset(test_frame);
    uint32_t hit = layout_hit_test(document, &test_metrics, 400, test_frame, box[0] + 5, box[1] + 5);
    arena_reset(test_frame);
    check(found && near(box[2], 10 * 6.6667f + 10) && box[1] > 16 && hit == input, "control_find_box_and_hit", NULL);
    check(!layout_find_box(document, &test_metrics, 400, test_frame, DOCUMENT_NODE_INDEX, box), "find_box_nothing_for_document", NULL);
    arena_reset(test_frame);
    document_destroy(document);

    // #102: a field taller than its text line (a search box at height: 44px) centers the line
    // in the box; the caret belongs on that line, beside the text, not at the box's top.
    const char *tall_html = "<style>body{margin:0}</style><input id=t value=abc style='height:44px;font-size:16px'>";
    Document *tall = html_parse(tall_html, strlen(tall_html));
    form_focus(tall, find_id(tall, "t"));
    parsed = layout_document_now(tall, 400);
    const Item *tall_caret = NULL;
    const Item *tall_text = NULL;
    for (uint32_t position = 0; position < parsed.count; position++) {
        if (parsed.items[position].kind == DISPLAY_RECT && near(parsed.items[position].size, 1.5f))
            tall_caret = &parsed.items[position];
        if (parsed.items[position].kind == DISPLAY_TEXT && strcmp(parsed.items[position].text, "abc") == 0)
            tall_text = &parsed.items[position];
    }
    // The text's line: its baseline less the control font's ascent (16 x 0.8333 x 0.95), one
    // line (x 1.2) tall.
    float line_top = tall_text ? tall_text->y - 16 * 0.8333f * 0.95f : 0;
    if (tall_caret && tall_text)
        snprintf(detail, sizeof detail, "caret y %.2f height %.2f, text line top %.2f", tall_caret->y, tall_caret->height, line_top);
    check(tall_caret && tall_text && near(tall_caret->y, line_top) && near(tall_caret->height, 16 * 0.8333f * 1.2f),
          "control_caret_on_text_line_in_tall_box", detail);
    free(parsed.items);
    document_destroy(tall);
}

// Milestone 7: layout driven by computed style.
static void test_styled(void)
{
    Parsed parsed = layout_html("<style>.gone{display:none} p{margin:0} .c{text-align:center} .r{text-align:right}</style>"
                                "<p class=gone>hidden</p><p class=c>ab</p><p class=r>cd</p>", 400);
    // Content box 8..392 (384 wide); "ab" is 16 px: centered at 8 + (384 - 16) / 2 = 192.
    check(count_kind(&parsed, DISPLAY_TEXT) == 2 && near(nth(&parsed, DISPLAY_TEXT, 0)->x, 192) && near(nth(&parsed, DISPLAY_TEXT, 1)->x, 376),
          "css_display_none_and_text_align", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} div{width:100px;margin:0 auto;background:#ff0000;border:2px solid blue;padding:3px}</style>"
                         "<div>x</div>", 400);
    // Border box 100 + 2 x 3 + 2 x 2 = 110 wide, centered: left at 145; text at 145 + 2 + 3 = 150.
    const Item *background = nth(&parsed, DISPLAY_RECT, 0);
    check(background && background->color == 0xFFFF0000 && near(background->x, 145) && near(background->size, 110) &&
              near(background->height, 19.2f + 10),
          "margin_auto_centers_and_background_patched", NULL);
    check(count_kind(&parsed, DISPLAY_RECT) == 5 && nth(&parsed, DISPLAY_RECT, 1)->color == 0xFF0000FF && near(nth(&parsed, DISPLAY_RECT, 1)->height, 2),
          "borders_as_rects", NULL);
    check(near(nth(&parsed, DISPLAY_TEXT, 0)->x, 150), "padding_and_border_offset_text", NULL);
    free(parsed.items);
    parsed = layout_html("<p style='visibility:hidden'>a</p><p>b</p>", 400);
    check(count_kind(&parsed, DISPLAY_TEXT) == 1 && strcmp(nth(&parsed, DISPLAY_TEXT, 0)->text, "b") == 0 && near(nth(&parsed, DISPLAY_TEXT, 0)->y, 31.2f + 19.2f + 16),
          "visibility_hidden_keeps_space", NULL);
    free(parsed.items);
    parsed = layout_html("<style>ol{list-style-type:upper-roman} .q::before{content:'[';} .q::after{content:']'}</style>"
                         "<ol><li>a</li><li>b</li><li>c</li><li>d</li></ol><p class=q>x</p>", 400);
    check(strcmp(nth(&parsed, DISPLAY_TEXT, 6)->text, "IV.") == 0 && strcmp(nth(&parsed, DISPLAY_TEXT, 8)->text, "[x]") == 0,
          "roman_markers_and_pseudo_content", nth(&parsed, DISPLAY_TEXT, 8) ? nth(&parsed, DISPLAY_TEXT, 8)->text : "none");
    free(parsed.items);
    parsed = layout_html("<p style='line-height:40px;margin:0'>a</p>", 400);
    // 40 px line: half-leading (40 - 19.2) / 2 = 10.4 above the glyphs; baseline 8 + 10.4 + 15.2.
    check(near(nth(&parsed, DISPLAY_TEXT, 0)->y, 8 + 10.4f + 15.2f) && near(parsed.height, 8 + 40 + 8), "line_height", NULL);
    free(parsed.items);
}

// Milestone 7: boxes laid out by nested layouts (flex, inline-block, positioning, clip).
static const Item *text_item(const Parsed *parsed, const char *text)
{
    for (uint32_t index = 0; index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_TEXT && strcmp(parsed->items[index].text, text) == 0)
            return &parsed->items[index];
    }
    return NULL;
}

// #93: a row flex item with align-self stretch (the default) and height auto takes its line's
// cross size: the container's height when it is single-line and definite, else the tallest item.
// YouTube's watch page puts its player in such an item, filled only by an absolutely positioned
// box: unstretched it was 0 high and the player drew the video above the page.
static void test_flex_stretch(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} b{display:block}</style><div style='display:flex;height:300px'>"
                                "<i style='flex:1;position:relative;background:#00ff00'><b style='position:absolute;top:0;left:0;width:10px;height:10px;background:#0000ff'></b></i></div>",
                                400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 0, 400, 300), "flex_item_stretches_to_definite_height", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} i{font-style:normal;width:50px}</style><div style='display:flex'>"
                         "<i style='background:#00ff00'>a</i><i>b<br>c<br>d</i></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 0, 50, 3 * 19.2f), "flex_item_stretches_to_tallest_item", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} i{font-style:normal;width:50px}</style><div style='display:flex;align-items:flex-start'>"
                         "<i style='background:#00ff00'>a</i><i>b<br>c<br>d</i></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 0, 50, 19.2f), "flex_start_item_keeps_its_height", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;height:200px'>"
                         "<i style='flex:1;margin-top:20px;padding-bottom:10px'><b style='display:block;height:100%;background:#00ff00'></b></i></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 20, 400, 170), "stretched_item_height_is_definite_for_children", detail);
    free(parsed.items);
}

// #93: an absolutely positioned box with height auto and both top and bottom set takes the
// containing block's height less those (CSS 2.1 10.6.4). YouTube's #player-container is exactly
// that (top:0; bottom:0) over the player: it was 0 high, and so was everything at 100% in it.
static void test_absolute_height_from_insets(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;height:300px'>"
                                "<div style='position:absolute;top:10px;bottom:20px;left:0;right:0;background:#00ff00'></div></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 10, 400, 270), "absolute_height_from_top_and_bottom", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;height:200px'>"
                         "<div style='position:absolute;top:0;bottom:0;left:0;width:50px'><b style='display:block;height:100%;background:#00ff00'></b></div></div>",
                         400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 0, 50, 200), "absolute_inset_height_is_definite_for_children", detail);
    free(parsed.items);
    // A percentage height on an absolute box is of its containing block's height (CSS 2.1 10.5),
    // not of whatever height the layout last had (YouTube's progress bar: height:100% of a 6 px
    // bar came out as the viewport's height, red over the whole player).
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;height:100px'>"
                         "<div style='position:absolute;bottom:0;left:0;width:100%;height:10px'>"
                         "<div style='position:absolute;bottom:0;left:0;width:50px;height:100%;background:#00ff00'></div></div></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 90, 50, 10), "absolute_percent_height_of_containing_block", detail);
    free(parsed.items);
}

static void test_boxes(void)
{
    // body margin 0 everywhere: x positions are the boxes' own.
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;width:300px;justify-content:space-between'>"
                                "<span>aa</span><span>bbbb</span></div>", 400);
    const Item *first = text_item(&parsed, "aa");
    const Item *second = text_item(&parsed, "bbbb");
    check(first && second && near(first->x, 0) && near(second->x, 268) && near(first->y, second->y), "flex_space_between", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} i{flex:1;background:#00ff00;font-style:normal}</style><div style='display:flex;width:300px;gap:20px'>"
                         "<i>a</i><i>b</i></div>", 400);
    // Two flex:1 items share 300 - 20: 140 each; the second starts at 160.
    const Item *grow_one = nth(&parsed, DISPLAY_RECT, 0);
    const Item *grow_two = nth(&parsed, DISPLAY_RECT, 1);
    check(grow_one && grow_two && near(grow_one->size, 140) && near(grow_two->size, 140) && near(grow_two->x, 160), "flex_grow_and_gap", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} b{width:120px}</style><div style='display:flex;flex-wrap:wrap;width:300px'>"
                         "<b>1</b><b>2</b><b>3</b></div>", 400);
    const Item *one = text_item(&parsed, "1");
    const Item *three = text_item(&parsed, "3");
    check(one && three && near(three->x, 0) && near(three->y, one->y + 19.2f), "flex_wrap_to_second_line", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;align-items:center'><b style='padding:10px 0'>t</b><i>s</i></div>",
                         400);
    // Line cross size 39.2 (the padded item); the small one is centered: its top at 10.
    check(near(text_item(&parsed, "s")->y, 10 + 15.2f) && near(text_item(&parsed, "t")->y, 10 + 15.2f), "flex_align_items_center", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;flex-direction:column;gap:10px'><b>top</b><b>low</b></div>", 400);
    check(near(text_item(&parsed, "low")->y, text_item(&parsed, "top")->y + 19.2f + 10), "flex_column_gap", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><p style='margin:0'>a <span style='display:inline-block;padding:5px;background:#ff0000'>bb</span> c</p>",
                         400);
    // "a " is 16 px; the box is 16 + 10 wide and sits on the baseline: 29.2 tall (19.2 + 10).
    const Item *atom = nth(&parsed, DISPLAY_RECT, 0);
    const Item *inside = text_item(&parsed, "bb");
    if (atom && inside)
        snprintf(detail, sizeof detail, "box %.2f,%.2f %.2fx%.2f text x %.2f", atom->x, atom->y, atom->size, atom->height, inside->x);
    check(atom && inside && near(atom->x, 16) && near(atom->size, 26) && near(atom->height, 29.2f) && near(inside->x, 21), "inline_block_atom", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;height:100px'>x<span style='position:absolute;right:0;top:10px'>yy</span></div><p>after</p>",
                         400);
    const Item *corner = text_item(&parsed, "yy");
    check(corner && near(corner->x, 400 - 16) && near(corner->y, 10 + 15.2f), "absolute_against_relative_parent", NULL);
    check(near(text_item(&parsed, "after")->y, 100 + 16 + 15.2f), "absolute_out_of_flow", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:fixed;top:0;left:0;background:#fff'>header</div><p>body</p>", 400);
    uint32_t layer_on = UINT32_MAX;
    uint32_t layer_off = UINT32_MAX;
    uint32_t header = UINT32_MAX;
    for (uint32_t index = 0; index < parsed.count; index++) {
        if (parsed.items[index].kind == DISPLAY_LAYER && parsed.items[index].flags == LAYER_FIXED)
            layer_on = index;
        if (parsed.items[index].kind == DISPLAY_LAYER && parsed.items[index].flags == LAYER_SCROLLING)
            layer_off = index;
        if (parsed.items[index].kind == DISPLAY_TEXT && strcmp(parsed.items[index].text, "header") == 0)
            header = index;
    }
    check(layer_on < header && header < layer_off && layer_off != UINT32_MAX, "fixed_inside_layer", NULL);
    check(near(parsed.height, 16 + 19.2f + 16), "fixed_out_of_flow", NULL);
    free(parsed.items);
    parsed = layout_html("<p style='position:relative;left:10px;top:5px'>r</p>", 400);
    check(near(text_item(&parsed, "r")->x, 18) && near(text_item(&parsed, "r")->y, 31.2f + 5), "relative_offset", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='overflow:hidden;height:30px'>a<br>b<br>c</div>", 400);
    const Item *clip = nth(&parsed, DISPLAY_CLIP_PUSH, 0);
    check(clip && near(clip->height, 30) && count_kind(&parsed, DISPLAY_CLIP_POP) == 1, "overflow_hidden_clips", NULL);
    free(parsed.items);
    const char *menu = "<style>@media (max-width:600px){.menu{display:none}}</style><p class=menu>menu</p><p>x</p>";
    parsed = layout_html(menu, 412);
    int hidden_on_phone = text_item(&parsed, "menu") == NULL;
    free(parsed.items);
    parsed = layout_html(menu, 800);
    check(hidden_on_phone && text_item(&parsed, "menu") != NULL, "media_query_switch_at_412", NULL);
    free(parsed.items);
}

// Auto table layout: columns shared across rows, sized from the cells' min-/max-content,
// width attributes, colspan, border-spacing, row heights and vertical-align. Test metrics:
// every glyph 0.5 em (8 px at 16 px), lines 19.2 px, baseline 15.2 px below the line top.
static void test_tables(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><table cellspacing=0 cellpadding=0>"
                                "<tr><td>1.</td><td>aaaaaaaa</td></tr><tr><td>10.</td><td>c</td></tr></table>", 400);
    const Item *one = text_item(&parsed, "1.");
    const Item *ten = text_item(&parsed, "10.");
    const Item *wide = text_item(&parsed, "aaaaaaaa");
    const Item *c = text_item(&parsed, "c");
    if (one && ten && wide && c)
        snprintf(detail, sizeof detail, "1. %.1f,%.1f  10. %.1f,%.1f  aaaaaaaa %.1f  c %.1f,%.1f", one->x, one->y, ten->x, ten->y, wide->x, c->x, c->y);
    check(one && ten && wide && c && near(wide->x, 24) && near(c->x, 24) && near(c->y, ten->y) && near(one->y, 15.2f) &&
          near(ten->y, 19.2f + 15.2f), "table_columns_shared_across_rows", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table width=60 cellspacing=0 cellpadding=0>"
                         "<tr><td>1.</td><td>aaaa bbbb cccc</td></tr></table>", 400);
    one = text_item(&parsed, "1.");
    wide = text_item(&parsed, "aaaa");
    if (one && wide)
        snprintf(detail, sizeof detail, "1. %.1f,%.1f  aaaa %.1f,%.1f", one->x, one->y, wide->x, wide->y);
    // Column 0 min = max = 16; column 1 min 32, max 112: 60 leaves column 0 at 16, and
    // column 1 (44) wraps to three lines; "1." is vertically centered on the middle one.
    check(one && wide && near(one->x, 0) && near(wide->x, 16) && near(one->y, wide->y + 19.2f), "table_narrow_column_keeps_min_content", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table cellspacing=0 cellpadding=0>"
                         "<tr><td colspan=2>wwwwwwwwww</td></tr><tr><td>a</td><td>b</td></tr></table>", 400);
    const Item *b = text_item(&parsed, "b");
    // The spanning cell's 80 px spread over two 8 px columns: 40 each.
    check(b && near(b->x, 40), "table_colspan_widens_columns", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table cellspacing=2 cellpadding=1>"
                         "<tr><td width=50>a</td><td>b</td></tr></table>", 400);
    const Item *a = text_item(&parsed, "a");
    b = text_item(&parsed, "b");
    if (a && b)
        snprintf(detail, sizeof detail, "a %.1f b %.1f", a->x, b->x);
    check(a && b && near(a->x, 3) && near(b->x, 2 + 52 + 2 + 1), "table_width_attribute_and_spacing", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table cellspacing=0 cellpadding=0>"
                         "<tr><td valign=top>a</td><td>e</td><td>b<br>c</td></tr><tr><td>d</td></tr></table>", 400);
    a = text_item(&parsed, "a");
    const Item *e = text_item(&parsed, "e");
    const Item *d = text_item(&parsed, "d");
    if (a && e && d)
        snprintf(detail, sizeof detail, "a %.1f e %.1f d %.1f", a->y, e->y, d->y);
    check(a && e && d && near(a->y, 15.2f) && near(e->y, 9.6f + 15.2f) && near(d->y, 2 * 19.2f + 15.2f), "table_row_height_and_valign", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table cellspacing=0 cellpadding=0><tr><td style='height:10px' bgcolor=red>a<br>b</td></tr></table>"
                         "<p style='margin:0'>after</p>", 400);
    const Item *after = text_item(&parsed, "after");
    const Item *cell_background = nth(&parsed, DISPLAY_RECT, 0);
    // A cell's height is a minimum: two lines in a 10 px cell make it 38.4 tall.
    check(after && cell_background && near(after->y, 38.4f + 15.2f) && near(cell_background->height, 38.4f), "table_cell_height_is_minimum", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><center><table width=200 bgcolor=#ff6600 cellspacing=0><tr><td>x</td></tr></table></center>", 400);
    const Item *bar = nth(&parsed, DISPLAY_RECT, 0);
    if (bar)
        snprintf(detail, sizeof detail, "rect %.1f,%.1f %.1fx%.1f color %08x", bar->x, bar->y, bar->size, bar->height, bar->color);
    check(bar && near(bar->x, 100) && near(bar->size, 200) && bar->color == 0xFFFF6600, "table_bgcolor_centered", detail);
    free(parsed.items);
}

// #64, CSS 2.1 17.2.1 and 17.5-17.6: table parts outside a table get an anonymous table
// (cells side by side), content where a cell was due gets an anonymous cell, the first header
// group goes above the body and the first footer group below, table-layout: fixed divides the
// set width from the first row, and collapsed borders share each grid line between the cells.
static void test_table_model(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} span{display:table-cell}</style><div><span>ab</span><span>cd</span></div>", 400);
    const Item *ab = text_item(&parsed, "ab");
    const Item *cd = text_item(&parsed, "cd");
    if (ab && cd)
        snprintf(detail, sizeof detail, "ab %.1f,%.1f cd %.1f,%.1f", ab->x, ab->y, cd->x, cd->y);
    check(ab && cd && near(ab->x, 0) && near(cd->x, 16) && near(cd->y, ab->y), "anonymous_table_around_cells", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='display:table;border-spacing:0'><span style='display:table-cell'>xx</span>"
                         "text</div>", 400);
    const Item *xx = text_item(&parsed, "xx");
    const Item *text = text_item(&parsed, "text");
    if (xx && text)
        snprintf(detail, sizeof detail, "xx %.1f,%.1f text %.1f,%.1f", xx->x, xx->y, text->x, text->y);
    check(xx && text && near(text->x, 16) && near(text->y, xx->y), "anonymous_cell_for_loose_text", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><table cellspacing=0 cellpadding=0><tfoot><tr><td>foot</td></tr></tfoot>"
                         "<tbody><tr><td>body</td></tr></tbody><thead><tr><td>head</td></tr></thead></table>", 400);
    const Item *head = text_item(&parsed, "head");
    const Item *body = text_item(&parsed, "body");
    const Item *foot = text_item(&parsed, "foot");
    check(head && body && foot && head->y < body->y && body->y < foot->y, "header_group_first_footer_group_last", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} table{table-layout:fixed;width:300px;border-spacing:0} td{padding:0}</style>"
                         "<table><tr><td style='width:50px'>a</td><td>b</td><td>c</td></tr><tr><td>wwwwwwwwwwwwwwwwwwwwwwwwwwwwww</td><td>d</td></tr></table>", 400);
    const Item *b = text_item(&parsed, "b");
    const Item *c = text_item(&parsed, "c");
    if (b && c)
        snprintf(detail, sizeof detail, "b %.1f c %.1f", b->x, c->x);
    check(b && c && near(b->x, 50) && near(c->x, 175), "fixed_layout_first_row_then_equal_shares", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} table{border-collapse:collapse} td{border:4px solid #00ff00;padding:0}</style>"
                         "<table><tr><td>a</td><td>b</td></tr></table>", 400);
    const Item *a = text_item(&parsed, "a");
    b = text_item(&parsed, "b");
    if (a && b)
        snprintf(detail, sizeof detail, "a %.1f,%.1f b %.1f", a->x, a->y, b->x);
    // One 4 px line between the cells, half in each: a's content 2 + 2 px in, b's past a's 8 px.
    check(a && b && near(a->x, 4) && near(b->x, 4 + 8 + 4), "collapsed_borders_share_the_line", detail);
    free(parsed.items);
}

// Milestone 7.2, from the github.com fixture (tests/fixtures/sites/github.html): a page laid
// out 500000 px wide at a 412 px viewport, and hidden menus drawn as black boxes.
static void test_overflow(void)
{
    // A flex item's percent width is of the container. Measured against the unbounded
    // max-content width it came out 500000 px (GitHub's sign-up button and login link).
    Parsed parsed = layout_html("<style>body{margin:0} b{width:100%;background:#00ff00;box-sizing:border-box}</style>"
                                "<div style='display:flex;flex-wrap:wrap;width:300px'><i>email</i><b>Sign up</b></div>", 400);
    const Item *button = nth(&parsed, DISPLAY_RECT, 0);
    if (button)
        snprintf(detail, sizeof detail, "button %.1f wide, content %.1f", button->size, parsed.width);
    check(button && near(button->size, 300) && parsed.width <= 400, "flex_item_percent_width_of_container", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} a{width:50%;display:inline-flex;background:#00ff00}</style>"
                         "<div style='display:flex;width:300px'><a href=/login>Sign in</a></div>", 400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    if (button)
        snprintf(detail, sizeof detail, "link %.1f wide, content %.1f", button->size, parsed.width);
    check(button && near(button->size, 150) && parsed.width <= 400, "flex_item_half_width", detail);
    free(parsed.items);
    // Inside a max-content measure a percent width cannot resolve: it acts as auto (CSS
    // Sizing 3, cyclic percentages), not as a share of the measuring width.
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex'><span><b style='display:block;width:100%;background:#00ff00'>ab</b></span></div>",
                         400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    if (button)
        snprintf(detail, sizeof detail, "inner %.1f wide, content %.1f", button->size, parsed.width);
    check(button && button->size <= 400 && parsed.width <= 400, "percent_inside_measure_is_auto", detail);
    free(parsed.items);
    // Text directly in a flex container is an anonymous item; it was dropped.
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex'>hello <b>x</b> world</div>", 400);
    const Item *hello = text_item(&parsed, "hello");
    const Item *world = text_item(&parsed, "world");
    const Item *bold = text_item(&parsed, "x");
    if (hello && world && bold)
        snprintf(detail, sizeof detail, "hello %.1f x %.1f world %.1f", hello->x, bold->x, world->x);
    check(hello && world && bold && near(hello->x, 0) && near(bold->x, 40) && near(world->x, 48) && near(world->y, hello->y),
          "flex_text_is_anonymous_item", detail);
    free(parsed.items);
    // Centering inside a max-content measure: the measure lays out a million px wide, so
    // justify-content: center, a column's align-items: center or margin: auto put the content
    // half a million px out and the measured width with it (GitHub's "Sign in" link).
    parsed = layout_html("<style>body{margin:0} a{display:inline-flex;justify-content:center;white-space:nowrap;flex-shrink:0;background:#00ff00}"
                         " a span{display:flex}</style><div style='display:flex'><a href=/login><span>Sign in</span></a></div>", 400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    if (button)
        snprintf(detail, sizeof detail, "link %.1f wide at %.1f, content %.1f", button->size, button->x, parsed.width);
    check(button && near(button->size, 56) && near(text_item(&parsed, "Sign in")->x, 0), "justify_center_inside_measure", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex'><div style='display:flex;flex-direction:column;align-items:center;background:#00ff00'>"
                         "<b>ab</b></div><div style='display:flex'><p style='margin:0 auto;width:16px'>cd</p></div></div>", 400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    if (button)
        snprintf(detail, sizeof detail, "column %.1f wide, cd at %.1f, content %.1f", button->size, text_item(&parsed, "cd")->x, parsed.width);
    check(button && near(button->size, 16) && text_item(&parsed, "cd")->x < 400 && parsed.width <= 400, "center_and_auto_margin_inside_measure", detail);
    free(parsed.items);
    // Controls as flex items stay controls (they were laid out as empty blocks: no field, a
    // bare label), take the item's width, and honor the page's width, height and colors.
    parsed = layout_html("<style>body{margin:0} input,button{width:100%}</style><div style='display:flex;flex-wrap:wrap;width:300px'>"
                         "<input placeholder=email><button>Sign up</button></div>", 400);
    const Item *field = nth(&parsed, DISPLAY_RECT, 0);
    const Item *submit = nth(&parsed, DISPLAY_RECT, 2);
    const Item *label = text_item(&parsed, "Sign up");
    if (field && submit && label)
        snprintf(detail, sizeof detail, "field %.1f wide, button %.1f wide at y %.1f, label at %.1f", field->size, submit->size, submit->y, label->x);
    check(field && submit && label && near(field->size, 300) && near(submit->size, 300) && submit->y > field->y && label->x > 100,
          "controls_as_flex_items", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><input style='width:200px;height:48px;box-sizing:border-box'>", 400);
    field = nth(&parsed, DISPLAY_RECT, 0);
    if (field)
        snprintf(detail, sizeof detail, "field %.1fx%.1f", field->size, field->height);
    check(field && near(field->size, 200) && near(field->height, 48), "input_css_width_and_height", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><button style='background:#08872b;color:#fff;border-radius:6px'>Go</button>", 400);
    field = nth(&parsed, DISPLAY_RECT, 0);
    label = text_item(&parsed, "Go");
    check(field && field->color == 0xFF08872B && label && label->color == 0xFFFFFFFF, "button_author_colors", NULL);
    free(parsed.items);
    // The page's padding is the button's inset (Google's "Next" pill: 0 24px).
    parsed = layout_html("<style>body{margin:0}</style><button style='background:#0b57d0;padding:0 24px;border-radius:20px'>Next</button>", 400);
    field = nth(&parsed, DISPLAY_RECT, 0);
    label = text_item(&parsed, "Next");
    if (field && label)
        snprintf(detail, sizeof detail, "button %.1f wide, label at %.1f", field->size, label->x);
    check(field && label && near(field->size, 48 + 4 * 0.5f * 16 * 0.8333f) && near(label->x, 24), "button_css_padding", detail);
    free(parsed.items);
    // An image with no size yet shows its alt text in a box; a long alt text is cut to the
    // line instead of making the page wider (GitHub's screenshots: 2000 px of alt text).
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex'><img alt='a very long description of a screenshot that goes on and on and on'></div>", 200);
    field = nth(&parsed, DISPLAY_RECT, 0);
    if (field)
        snprintf(detail, sizeof detail, "alt box %.1f wide, content %.1f", field->size, parsed.width);
    check(field && field->size <= 200 && parsed.width <= 200, "long_alt_text_cut_to_line", detail);
    free(parsed.items);
    // visibility: hidden paints nothing of the box: no background, border or link (GitHub's
    // closed nav menus are fixed, hidden and black: they stacked into a black staircase).
    parsed = layout_html("<style>body{margin:0}</style><div style='visibility:hidden;background:#000;border:2px solid red'>"
                         "<a href=/x>menu</a></div><p>after</p>", 400);
    check(count_kind(&parsed, DISPLAY_RECT) == 0 && count_kind(&parsed, DISPLAY_LINK) == 0 && text_item(&parsed, "after") != NULL,
          "visibility_hidden_paints_nothing", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='visibility:hidden'><p style='visibility:visible;background:#ff0000'>shown</p></div>", 400);
    check(count_kind(&parsed, DISPLAY_RECT) == 1 && text_item(&parsed, "shown") != NULL, "visibility_visible_child_of_hidden_paints", NULL);
    free(parsed.items);
    // What an overflow clip cuts off cannot be scrolled to, and fixed boxes do not scroll:
    // neither widens the page.
    parsed = layout_html("<style>body{margin:0}</style><div style='overflow:hidden;width:200px'><div style='width:2000px;background:#ff0000'>wide</div></div>",
                         400);
    snprintf(detail, sizeof detail, "content %.1f", parsed.width);
    check(parsed.width <= 400, "clipped_box_does_not_widen_page", detail);
    free(parsed.items);
    // A clip only limits the page's width, not what a measure finds: HN's rank cells are
    // overflow:hidden, and their min-content came out 1 px ("1." broke into "1" and ".").
    parsed = layout_html("<style>body{margin:0} td{overflow:hidden}</style><table cellspacing=0 cellpadding=0 width=100%><tr><td>1.</td>"
                         "<td>a long title that wants all the room there is in the row</td></tr></table>", 400);
    const Item *rank = text_item(&parsed, "1.");
    check(rank != NULL, "clipped_cell_keeps_min_content", NULL);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='overflow-x:clip;position:relative'><div style='position:absolute;left:300px;width:300px;"
                         "background:#ff0000'>abs</div>x</div>", 400);
    snprintf(detail, sizeof detail, "content %.1f", parsed.width);
    check(parsed.width <= 400, "absolute_box_inside_clip_does_not_widen_page", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:fixed;left:100px;top:0;width:412px;background:#000'>menu</div><p>x</p>", 400);
    snprintf(detail, sizeof detail, "content %.1f", parsed.width);
    check(parsed.width <= 400, "fixed_box_does_not_widen_page", detail);
    free(parsed.items);
}

// m7.1 leftover (INBOX 23:00-3): "Privacy Policy and Terms of Service ." on Google's consent
// page, the plain words lower than the links. Inline content of different sizes shares the
// line's baseline, and an inline-block sits on its last line's baseline, not its bottom.
static void test_inline_baseline(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} a{display:inline-block;padding:4px 0}</style><p style='margin:0'>plain <a href=/p>Privacy</a> and "
                                "<a href=/t>Terms</a> .</p>", 400);
    const Item *plain = text_item(&parsed, "plain");
    const Item *privacy = text_item(&parsed, "Privacy");
    const Item *period = text_item(&parsed, ".");
    if (plain && privacy && period)
        snprintf(detail, sizeof detail, "plain %.1f, Privacy %.1f, period %.1f", plain->y, privacy->y, period->y);
    check(plain && privacy && period && near(plain->y, privacy->y) && near(period->y, plain->y), "inline_block_on_text_baseline", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><p style='margin:0'>small <span style='font-size:32px'>BIG</span> small</p>", 400);
    plain = text_item(&parsed, "small");
    const Item *big = text_item(&parsed, "BIG");
    if (plain && big)
        snprintf(detail, sizeof detail, "small %.1f, BIG %.1f", plain->y, big->y);
    check(plain && big && near(plain->y, big->y), "mixed_sizes_share_baseline", detail);
    free(parsed.items);
}

// m8.3, the Speedometer landing page on the phone: sections are centred with top:50% and a
// negative margin-top, and the dark body background must fill the screen even though every
// child of body is absolutely positioned (body itself is 0 px tall).
static void test_negative_margins_and_canvas(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} div{height:10px;background:#ff0000}</style><div></div>"
                                "<div style='margin-top:-4px;background:#00ff00'></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 1), DISPLAY_RECT, 0, 6, 400, 10), "negative_margin_top_in_flow", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0} div{height:10px;background:#ff0000}</style><div style='margin-bottom:20px'></div>"
                         "<div style='margin-top:-5px;background:#00ff00'></div>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 1), DISPLAY_RECT, 0, 25, 400, 10), "positive_and_negative_margins_collapse_to_sum", detail);
    free(parsed.items);
    layout_set_viewport(800, 1);
    parsed = layout_html("<style>body{margin:0} section{position:absolute;top:50%;left:50%;width:200px;height:100px;"
                         "margin-top:calc(100px / -2);margin-left:-100px;background:#0000ff}</style><section></section>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 100, 350, 200, 100), "absolute_box_negative_margin_top", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0;background-color:#2e3337} section{position:absolute;top:10px;color:#ebebeb}</style>"
                         "<section>light text</section>", 400);
    const Item *canvas = nth(&parsed, DISPLAY_RECT, 0);
    snprintf(detail, sizeof detail, "first rect %s x=%.1f y=%.1f w=%.1f h=%.1f color %08x", canvas ? "" : "missing", canvas ? canvas->x : 0,
             canvas ? canvas->y : 0, canvas ? canvas->size : 0, canvas ? canvas->height : 0, canvas ? canvas->color : 0);
    check(canvas && canvas->color == 0xFF2E3337u && near(canvas->x, 0) && near(canvas->y, 0) && canvas->size >= 400 && canvas->height >= 800,
          "body_background_paints_the_canvas", detail);
    check(parsed.height < 1, "canvas_does_not_lengthen_the_page", NULL);
    free(parsed.items);
    parsed = layout_html("<html style='background:#102030'><body style='background:#ff0000;height:20px;margin:0'>x</body></html>", 400);
    canvas = nth(&parsed, DISPLAY_RECT, 0);
    check(canvas && canvas->color == 0xFF102030u && canvas->height >= 800, "root_background_wins_over_body", NULL);
    const Item *body = nth(&parsed, DISPLAY_RECT, 1);
    check(body && body->color == 0xFFFF0000u && near(body->height, 20), "body_keeps_its_own_background_when_root_has_one", NULL);
    free(parsed.items);
}

// m8.3: <meta name=viewport content=width=850> (Speedometer) asks for an 850 px layout.
static void test_meta_viewport(void)
{
    const char *cases[][2] = {
        {"<meta name=viewport content='width=850'>", "850"},
        {"<meta name='Viewport' content='initial-scale=1, width = 1024 ,user-scalable=no'>", "1024"},
        {"<meta name=viewport content='width=device-width, initial-scale=1'>", "0"},
        {"<meta name=description content='width=850'>", "0"},
        {"<p>no meta</p>", "0"},
        {"<meta name=viewport content='width=50'>", "0"},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        Document *document = html_parse(cases[index][0], strlen(cases[index][0]));
        float width = document_viewport_width(document);
        snprintf(detail, sizeof detail, "%s -> %.1f, wanted %s", cases[index][0], width, cases[index][1]);
        check(near(width, (float)atof(cases[index][1])), "meta_viewport_width", detail);
        document_destroy(document);
    }
}

// m8.3: a determinate <progress> paints its value part (in the element's color: there are
// no ::-webkit-progress-value styles here) over its own background.
static void test_progress_paint(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} progress{display:block;width:200px;height:6px;background-color:#808080;color:#ebebeb}</style>"
                                "<progress value=3 max=4></progress>", 400);
    check(rect_is(nth(&parsed, DISPLAY_RECT, 0), DISPLAY_RECT, 0, 0, 200, 6), "progress_track", detail);
    const Item *bar = nth(&parsed, DISPLAY_RECT, 1);
    check(rect_is(bar, DISPLAY_RECT, 0, 0, 150, 6) && bar->color == 0xFFEBEBEBu, "progress_value_part", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><progress></progress>", 400);
    check(parsed.height > 0 && count_kind(&parsed, DISPLAY_RECT) == 1, "progress_default_box_indeterminate", NULL);
    free(parsed.items);
}

// m8.3: Speedometer's score gauge: an overflow:hidden absolute window clips its absolute
// needle (400 px tall, rotated in browsers; unrotated here, it must at least stay inside).
// The window's height would come from top + bottom; this layout sizes absolute boxes by
// content, so it is 0 tall here and the needle is hidden: the check is that the clip wraps
// the needle, not its height.
// Items of a kind drawn where they can be seen: not inside a clip of zero area (nested
// clips intersect, so one empty clip hides everything until it is popped).
static uint32_t count_visible(const Parsed *parsed, uint32_t kind)
{
    uint32_t total = 0;
    int empty_depth = 0;
    int depth = 0;
    for (uint32_t index = 0; index < parsed->count; index++) {
        const Item *item = &parsed->items[index];
        if (item->kind == DISPLAY_CLIP_PUSH) {
            depth++;
            if (empty_depth == 0 && (item->size <= 0 || item->height <= 0))
                empty_depth = depth;
        } else if (item->kind == DISPLAY_CLIP_POP) {
            if (depth == empty_depth)
                empty_depth = 0;
            depth--;
        } else if (item->kind == kind && empty_depth == 0) {
            total++;
        }
    }
    return total;
}

// #55, Kagi's search filters: each "Shopping"/"Time" dropdown has a checkbox hidden the
// visually-hidden way (absolute, 1 x 1 px, clip: rect(0,0,0,0)); m12 drew a 13 px box over
// the label. Also appearance: none, CSS sizes on checkboxes, and clip-path: inset().
static void test_hidden_controls(void)
{
    Parsed parsed = layout_html("<style>.dropdown{position:relative} .dd-toggle{position:absolute;width:1px;height:1px;padding:0;margin:-1px;"
                                "overflow:hidden;clip:rect(0,0,0,0);border:0}</style>"
                                "<div class=dropdown><input type=checkbox class=dd-toggle id=t><label for=t>Shopping</label></div>", 400);
    check(count_visible(&parsed, DISPLAY_RECT) == 0 && count_visible(&parsed, DISPLAY_TEXT) == 1, "clip_rect_zero_hides_checkbox", NULL);
    free(parsed.items);

    parsed = layout_html("<p>a<span style='position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0,0,0,0);white-space:nowrap'>Skip to"
                         " results</span></p>", 400);
    check(count_visible(&parsed, DISPLAY_TEXT) == 1 && count_text(&parsed, "a") == 1, "clip_rect_zero_hides_sr_only_text", NULL);
    free(parsed.items);

    parsed = layout_html("<div style='position:relative'><input type=radio style='position:absolute;clip-path:inset(50%)'>Images</div>", 400);
    check(count_visible(&parsed, DISPLAY_RECT) == 0, "clip_path_inset_half_hides_radio", NULL);
    free(parsed.items);

    // clip: rect() with auto sides keeps the box; a partial rect clips to it.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:absolute;left:10px;top:20px;width:100px;height:50px;"
                         "background-color:#00f;clip:rect(5px,auto,auto,30px)'></div>", 400);
    const Item *clip = nth(&parsed, DISPLAY_CLIP_PUSH, 0);
    check(rect_is(clip, DISPLAY_CLIP_PUSH, 40, 25, 70, 45) && count_visible(&parsed, DISPLAY_RECT) == 1, "clip_rect_partial", detail);
    free(parsed.items);

    // appearance: none: no native box; the page's size holds the place.
    parsed = layout_html("<input type=checkbox style='appearance:none;width:20px;height:20px'>x", 400);
    const Item *after = text_item(&parsed, "x");
    check(count_kind(&parsed, DISPLAY_RECT) == 0 && after && after->x >= 20, "appearance_none_checkbox_draws_nothing", NULL);
    free(parsed.items);

    // A sized checkbox draws its box at that size (Chrome scales the native box).
    parsed = layout_html("<input type=checkbox style='width:30px;height:30px'>", 400);
    const Item *box = nth(&parsed, DISPLAY_RECT, 0);
    check(box && near(box->size, 30) && near(box->height, 30), "checkbox_css_size", box ? "" : "no rect");
    free(parsed.items);
}

// #55, Kagi's icon buttons: every icon is an inline <svg> (24 x 24 viewBox, stroke or fill
// currentColor) inside a <button> whose CSS resets the native look (border: 0,
// background-color: unset). m12 hid every svg and drew buttons as empty native boxes.
static void test_inline_svg(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><p style='color:#ff0000;margin:0'><svg width=24 height=24 viewBox='0 0 24 24' fill=none"
                                " stroke=currentColor stroke-width=1.5 stroke-linecap=round><path d='M4 12H11.5'/></svg></p>", 400);
    const Item *path = nth(&parsed, DISPLAY_PATH, 0);
    check(path && (path->color >> 24) == 0 && path->stroke == 0xFFFF0000u && near(path->size, 1.5f) && near(path->height, 6) &&
              near(path->path[0], 0) && near(path->path[3], 1) && near(path->path[4] - path->path[1], 7.5f) &&
              ((path->flags >> 1) & 3) == 1,
          "svg_stroke_current_color", path ? "" : "no path item");
    snprintf(detail, sizeof detail, "path at %.2f,%.2f first %.2f %.2f %.2f", path ? path->x : -1, path ? path->y : -1, path ? path->path[1] : -1,
             path ? path->path[2] : -1, path ? path->path[3] : -1);
    check(path && near(path->x + path->path[1], 4) && near(path->y + path->path[2], 12), "svg_path_position", detail);
    free(parsed.items);

    // viewBox scales into the CSS box; stroke width scales with it.
    parsed = layout_html("<style>body{margin:0} svg{width:48px;height:48px}</style><svg viewBox='0 0 24 24'><circle cx=12 cy=12 r=10"
                         " stroke=#00f stroke-width=2 fill=#0f0 /></svg>", 400);
    path = nth(&parsed, DISPLAY_PATH, 0);
    check(path && path->color == 0xFF00FF00u && path->stroke == 0xFF0000FFu && near(path->size, 4), "svg_viewbox_scale",
          path ? "" : "no path item");
    free(parsed.items);

    // CSS reaches svg shapes; fill defaults to black; display:none hides.
    parsed = layout_html("<style>svg .a{fill:#00ff00}</style><svg width=10 height=10><rect class=a width=5 height=5 /><rect x=5 width=5"
                         " height=5 /><rect style='display:none' width=1 height=1 /></svg><svg style='display:none'><rect width=5 height=5 /></svg>",
                         400);
    check(count_kind(&parsed, DISPLAY_PATH) == 2 && nth(&parsed, DISPLAY_PATH, 0)->color == 0xFF00FF00u &&
              nth(&parsed, DISPLAY_PATH, 1)->color == 0xFF000000u,
          "svg_css_fill_and_default_black", NULL);
    free(parsed.items);

    // Compact arc syntax: flags without separators ("01-2.5 2.5"), as Kagi's icons write it.
    parsed = layout_html("<style>body{margin:0}</style><svg width=24 height=24 style='display:block'><path d='M16.75 14.75l5.5 5.25a1 1 0 01-2.5 2.5z'/></svg>",
                         400);
    path = nth(&parsed, DISPLAY_PATH, 0);
    int ends_right = 0;
    if (path && path->height >= 15) {
        // move(3) line(3) cubic(7)...: the last cubic before close ends at (19.75, 22.5).
        uint32_t count = (uint32_t)path->height;
        ends_right = count <= 64 && near(path->path[count - 3], 19.75f) && near(path->path[count - 2], 22.5f) && near(path->path[count - 1], 3);
    }
    check(ends_right, "svg_compact_arc_flags", NULL);
    free(parsed.items);

    // A button holding an icon: the icon is drawn, and the page's reset leaves no native box.
    parsed = layout_html("<button style='border:0;background-color:unset' id=go><svg width=24 height=24 viewBox='0 0 24 24' fill=none"
                         " stroke=currentColor><path d='M4 12H11.5'/></svg></button>", 400);
    check(count_kind(&parsed, DISPLAY_PATH) == 1 && count_kind(&parsed, DISPLAY_RECT) == 0, "button_with_svg_icon", NULL);
    free(parsed.items);
    // An unstyled one keeps a button look around the icon.
    parsed = layout_html("<button><svg width=24 height=24><rect width=24 height=24 /></svg></button>", 400);
    check(count_kind(&parsed, DISPLAY_PATH) == 1 && count_kind(&parsed, DISPLAY_RECT) >= 1, "button_with_svg_keeps_native_look", NULL);
    free(parsed.items);
}

// #57, Kagi results on m13: the result URL ("my.clevelandclinic.org > health > ... 17871-...")
// ran past the viewport and widened the page. Kagi's CSS (kagi-serp.3.css,
// kagi-serp.4.css): .__sri-url-box{display:flex}, .__sri-url{max-width:calc(100% - 60px);display:flex},
// .__sri_url_path_box{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}. Flex items
// must honour max-width in their hypothetical size, and an overflow:hidden item's automatic
// minimum is 0 (CSS Flexbox 4.5), so the path box shrinks and clips.
static void test_flex_item_confinement(void)
{
    const char *html = "<style>body{margin:0} .r{display:flex;flex-direction:column;padding:15px}"
                       " .box{align-items:center;display:flex}"
                       " .url{max-width:calc(100% - 60px);font-size:.9rem;display:flex;align-items:center}"
                       " .fav{width:14px;height:14px;margin-right:5px}"
                       " .path{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;display:block}"
                       " .more{display:flex;margin-left:auto}</style>"
                       "<div class=r><div class=box><a class=url href=x><img class=fav width=14 height=14><div class=path><b>my.clevelandclinic.org</b>"
                       " &#8250; health &#8250; diseases &#8250; 17871-subarachnoid-hemorrhage-sah</div></a><div class=more><button>+</button></div></div></div>";
    Parsed parsed = layout_html(html, 412);
    snprintf(detail, sizeof detail, "content width %.1f", parsed.width);
    check(parsed.width <= 412.01f, "flex_max_width_and_overflow_min_keep_page_in_viewport", detail);
    const Item *plus = text_item(&parsed, "+");
    // The url box is at most 382 - 60 = 322 px wide from x = 15; the button sits after it.
    snprintf(detail, sizeof detail, "+ at %.1f", plus ? plus->x : -1);
    check(plus && plus->x >= 15 + 322 - 1 && plus->x < 412, "flex_button_after_confined_url", detail);
    // .more{margin-left:auto}: pushed to the end of the 382 px line (ends at x = 397).
    const Item *button = NULL;
    for (uint32_t index = 0; index < parsed.count; index++) {
        if (parsed.items[index].kind == DISPLAY_RECT && (parsed.items[index].flags & RECT_OUTLINE))
            button = &parsed.items[index];
    }
    snprintf(detail, sizeof detail, "button right edge %.1f", button ? button->x + button->size : -1);
    check(button && near(button->x + button->size, 397), "flex_auto_margin_pushes_to_end", detail);
    // text-overflow: ellipsis on the clipped path: the cut ends in "\xE2\x80\xA6" inside the box.
    int ellipsis = 0;
    for (uint32_t index = 0; index < parsed.count; index++) {
        const Item *item = &parsed.items[index];
        size_t length = strlen(item->text);
        if (item->kind == DISPLAY_TEXT && length >= 3 && strcmp(item->text + length - 3, "\xE2\x80\xA6") == 0)
            ellipsis = item->x < 15 + 322;
    }
    check(ellipsis && text_item(&parsed, "\xE2\x80\xBA health \xE2\x80\xBA diseases \xE2\x80\xBA 17871-subarachnoid-hemorrhage-sah") == NULL,
          "text_overflow_ellipsis", NULL);
    free(parsed.items);
}

// #57, Kagi results on m13: the second row of filters ("Order By", "Time", "Options") drew
// over the result count. Kagi's mobile sheet (kagi-serp.5.css) makes the filter bar one
// scrolling row: `.sidebar-filter-nav-form{overflow-x:auto;overflow-y:hidden;width:100vw;
// white-space:nowrap;flex-wrap:unset}` over the desktop sheet's `flex-wrap:wrap`, inside
// `._0_filters-panel{height:40px;display:flex}`. unset on flex-wrap (not inherited) is nowrap.
static void test_flex_wrap_unset(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} .f{display:flex;flex-wrap:wrap;gap:4px} .f{overflow-x:auto;overflow-y:hidden;"
                                "white-space:nowrap;flex-wrap:unset} .i{padding:4px 8px}</style>"
                                "<div class=f><div class=i>Quick Answer</div><div class=i>Shopping</div><div class=i>International</div>"
                                "<div class=i>Order By</div><div class=i>Time</div><div class=i>Options</div></div><p>19 relevant results</p>", 412);
    const Item *first = text_item(&parsed, "Quick Answer");
    const Item *last = text_item(&parsed, "Options");
    snprintf(detail, sizeof detail, "Quick Answer y %.1f, Options y %.1f", first ? first->y : -1, last ? last->y : -1);
    check(first && last && near(first->y, last->y), "flex_wrap_unset_is_nowrap", detail);
    snprintf(detail, sizeof detail, "content width %.1f", parsed.width);
    check(parsed.width <= 412.01f, "scrolling_flex_row_does_not_widen_page", detail);
    free(parsed.items);
}

static void test_positioned_clip(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} .gauge{position:relative;width:300px;height:78px;margin-top:500px}"
                                " .window{position:absolute;left:0;right:0;top:33px;bottom:0;overflow:hidden}"
                                " .needle{position:absolute;left:150px;bottom:-88px;width:4px;height:400px;background-color:#f7941d}</style>"
                                "<div class=gauge><div class=window><div class=needle></div></div></div>", 400);
    int clipped = 0;
    for (uint32_t index = 0; index < parsed.count; index++) {
        const Item *item = &parsed.items[index];
        if (item->kind == DISPLAY_CLIP_PUSH)
            clipped = near(item->x, 0) && near(item->y, 533) && near(item->size, 300);
        if (item->kind == DISPLAY_CLIP_POP)
            clipped = 0;
        if (item->kind == DISPLAY_RECT && item->color == 0xFFF7941Du)
            break;
    }
    check(clipped, "absolute_child_clipped_by_positioned_overflow_box", NULL);
    free(parsed.items);
}

// m10 (WPT): reftests are written in Ahem, the CSS test font: every glyph a 1em square,
// ascent 0.8em, normal line height 1em.
static void test_ahem(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} p{margin:0;font-family:Ahem;font-size:20px} span{display:inline-block;background:#00ff00}</style>"
                                "<p><span>XXX</span></p><p>X</p>", 400);
    const Item *span = nth(&parsed, DISPLAY_RECT, 0);
    check(rect_is(span, DISPLAY_RECT, 0, 0, 60, 20), "ahem_text_is_one_em_per_glyph", detail);
    const Item *second = text_item(&parsed, "X");
    snprintf(detail, sizeof detail, "second line baseline %.2f flags %u", second ? second->y : -1.0f, second ? second->flags : 0);
    check(second && near(second->y, 36) && (second->flags & 32), "ahem_line_height_one_em_ascent_point_eight", detail);
    free(parsed.items);
}

// Out-of-memory paths: this suite is linked with -Wl,--wrap=malloc (tests/run.sh, suite.sh), so
// every malloc in the binary comes here first; while fail_mallocs_above is set, any larger
// request fails as it would on a phone that ran out.
void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size);
static size_t fail_mallocs_above;

void *__wrap_malloc(size_t size)
{
    if (fail_mallocs_above && size > fail_mallocs_above)
        return NULL;
    return __real_malloc(size);
}

// F17 (bug hunt m17): table_collapse_edges set grid->collapse before its two edge arrays were
// allocated and left it set when either allocation failed. Three callers drop the grid on
// that failure; layout_block kept the table, and cell_borders read the NULL edge array: a
// segfault from page content whenever the frame ran out of memory. 70 rows spanning 1000
// columns need two edge arrays of about 850 KB, each its own malloc'd chunk; mallocs over
// 512 KB fail in the child. The fallback is separate borders: no collapsed line is painted.
// In a child, so a crash fails this check rather than the suite.
// <video> is a replaced box (#89): 300 x 150 by default, its width/height attributes, the
// video's own size once the media core knows it, aspect kept from one side; black until a frame
// was decoded, then the VIDEO item naming the skin's surface. <audio controls> is a 300 x 54 bar,
// <audio> without controls draws nothing.
static void test_media_boxes(void)
{
    Parsed parsed = layout_html("<video></video>", 412);
    const Item *black = nth(&parsed, DISPLAY_RECT, 0);
    check(parsed.valid && black && near(black->size, 300) && near(black->height, 150) && black->color == 0xFF000000u,
          "video_default_box_is_black_300x150", NULL);
    free(parsed.items);
    parsed = layout_html("<video width=320 height=180></video>", 412);
    black = nth(&parsed, DISPLAY_RECT, 0);
    check(parsed.valid && black && near(black->size, 320) && near(black->height, 180), "video_width_height_attributes", NULL);
    free(parsed.items);
    parsed = layout_html("<video width=200></video>", 412);
    black = nth(&parsed, DISPLAY_RECT, 0);
    check(parsed.valid && black && near(black->size, 200) && near(black->height, 100), "video_one_side_keeps_two_to_one", NULL);
    free(parsed.items);
    parsed = layout_html("<audio src=a.mp3></audio><p>after</p>", 412);
    check(parsed.valid && count_kind(&parsed, DISPLAY_RECT) == 0 && count_kind(&parsed, DISPLAY_PATH) == 0, "audio_without_controls_draws_nothing",
          NULL);
    free(parsed.items);
    parsed = layout_html("<audio controls></audio>", 412);
    const Item *bar = nth(&parsed, DISPLAY_RECT, 0);
    check(parsed.valid && bar && near(bar->size, 300) && near(bar->height, 54) && count_kind(&parsed, DISPLAY_PATH) == 1,
          "audio_controls_bar_with_play_glyph", NULL);
    free(parsed.items);
    // A frame decoded: the media core wrote the element's drawing state into the document.
    const char *html = "<p>top</p><video id=v controls></video>";
    Document *document = html_parse(html, strlen(html));
    uint32_t video = find_id(document, "v");
    document->media = arena_alloc(document->arena, sizeof *document->media);
    memset(document->media, 0, sizeof *document->media);
    document->media[0].node = video;
    document->media[0].surface = 7;
    document->media[0].natural_width = 160;
    document->media[0].natural_height = 120;
    document->media[0].has_frame = 1;
    document->media[0].paused = 0;
    document->media_count = 1;
    document->media_capacity = 1;
    parsed = layout_document_now(document, 412);
    const Item *frame = nth(&parsed, 13, 0);
    check(parsed.valid && frame && frame->flags == 7 && near(frame->size, 160) && near(frame->height, 120) && frame->stroke == 160 &&
              frame->color == 120,
          "video_with_a_frame_emits_the_video_item", NULL);
    // Playing with controls: the pause glyph (two bars) over a translucent bar, no triangle.
    check(parsed.valid && count_kind(&parsed, DISPLAY_PATH) == 0 && count_kind(&parsed, DISPLAY_RECT) == 3, "video_controls_show_pause_while_playing",
          NULL);
    free(parsed.items);
    document_destroy(document);
}

static void test_collapsed_table_failed_edges(void)
{
    char *html = malloc(70 * 40 + 256);
    size_t used = (size_t)sprintf(html, "<style>td{border:2px solid red}</style><table style='border-collapse:collapse'>");
    for (int row = 0; row < 70; row++)
        used += (size_t)sprintf(html + used, "<tr><td colspan=1000>x</td></tr>");
    sprintf(html + used, "</table>");
    Document *document = html_parse(html, strlen(html));
    free(html);
    size_t length;
    char *bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
    Parsed whole = parse_list(bytes, length);
    uint32_t collapsed_rects = count_kind(&whole, DISPLAY_RECT);
    free(whole.items);
    arena_reset(test_frame);
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        fail_mallocs_above = 512u << 10;
        bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
        fail_mallocs_above = 0;
        Parsed parsed = parse_list(bytes, length);
        uint32_t cells = 0;
        for (uint32_t index = 0; index < parsed.count; index++)
            cells += parsed.items[index].kind == DISPLAY_TEXT && strcmp(parsed.items[index].text, "x") == 0;
        if (!parsed.valid || cells != 70)
            _exit(1);
        _exit(count_kind(&parsed, DISPLAY_RECT) < 1000 ? 0 : 2);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status))
        snprintf(detail, sizeof detail, "child killed by signal %d", WTERMSIG(status));
    else
        snprintf(detail, sizeof detail, "child exit %d (1 list or cells wrong, 2 collapsed lines painted: no allocation failed); %u rects without the failure",
                 WEXITSTATUS(status), collapsed_rects);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && collapsed_rects >= 1000, "collapsed_table_survives_failed_edge_allocation", detail);
    document_destroy(document);
}

// F9 (bug hunt m17): collapsed borders keep one edge per grid line segment, (rows + 1) x
// columns plus rows x (columns + 1), and colspan sets the column count: 2000 one-cell rows
// spanning 1000 columns (64 KB of HTML) took 51 MB of frame arena and 120 ms per layout.
// Past what a dense table at the cell limit needs, the table keeps separate borders.
static void test_collapsed_table_edges_bounded(void)
{
    char *html = malloc(2000 * 40 + 256);
    size_t used = (size_t)sprintf(html, "<style>td{border:2px solid red}</style><table style='border-collapse:collapse'>");
    for (int row = 0; row < 2000; row++)
        used += (size_t)sprintf(html + used, "<tr><td colspan=1000>x</td></tr>");
    sprintf(html + used, "</table>");
    Document *document = html_parse(html, strlen(html));
    free(html);
    size_t length;
    char *bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
    Parsed parsed = parse_list(bytes, length);
    size_t reserved = test_frame->reserved_bytes;
    arena_reset(test_frame);
    document_destroy(document);
    uint32_t cells = 0;
    for (uint32_t index = 0; index < parsed.count; index++)
        cells += parsed.items[index].kind == DISPLAY_TEXT && strcmp(parsed.items[index].text, "x") == 0;
    free(parsed.items);
    snprintf(detail, sizeof detail, "frame arena reserved %zu bytes, %u cells drawn", reserved, cells);
    check(reserved < (8u << 20) && cells == 2000, "collapsed_table_edges_bounded_by_cells", detail);
    printf("  (%s)\n", detail);
    // A dense table still collapses: one 2 px line between two cells, not two borders.
    parsed = layout_html("<style>body{margin:0} td{border:2px solid red;padding:0}</style>"
                         "<table style='border-collapse:collapse'><tr><td>a</td><td>b</td></tr></table>", 400);
    const Item *a = text_item(&parsed, "a");
    const Item *b = text_item(&parsed, "b");
    snprintf(detail, sizeof detail, "a at %.2f, b at %.2f", a ? a->x : -1, b ? b->x : -1);
    check(a && b && near(b->x - a->x, 8 + 2), "dense_collapsed_table_still_collapses", detail);
    free(parsed.items);
}

static double now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1e3 + (double)now.tv_nsec / 1e6;
}

// F10 (bug hunt m17): <use> nesting was bounded in depth (4) but not in fan-out, so N uses
// per level drew N^4 shapes: 3.7 KB of HTML with N = 60 took 6.7 s per layout and filled the
// display list to its 32 MB cap. A layout pass now visits at most 100 000 svg elements (the
// count is the check; the time bound is loose for ASan on a loaded machine: 1.1 s seen).
static void test_svg_use_fan_out_bounded(void)
{
    char *html = malloc(64 * 1024);
    size_t used = (size_t)sprintf(html, "<svg width=100 height=100><defs><path id=p d='M0 0L10 10' stroke=black></path>");
    const char *levels[] = {"a", "b", "c"};
    const char *targets[] = {"#p", "#a", "#b"};
    for (int level = 0; level < 3; level++) {
        used += (size_t)sprintf(html + used, "<g id=%s>", levels[level]);
        for (int use = 0; use < 60; use++)
            used += (size_t)sprintf(html + used, "<use href=%s></use>", targets[level]);
        used += (size_t)sprintf(html + used, "</g>");
    }
    used += (size_t)sprintf(html + used, "</defs>");
    for (int use = 0; use < 60; use++)
        used += (size_t)sprintf(html + used, "<use href=#c></use>");
    sprintf(html + used, "</svg>");
    double started = now_ms();
    Parsed parsed = layout_html(html, 400);
    double elapsed = now_ms() - started;
    free(html);
    uint32_t paths = count_kind(&parsed, DISPLAY_PATH);
    free(parsed.items);
    snprintf(detail, sizeof detail, "%u paths, %.1f ms", paths, elapsed);
    check(paths > 0 && paths <= 100000 && elapsed < 5000, "svg_use_fan_out_bounded", detail);
    printf("  (%s)\n", detail);
}

// divs rows of text, an <svg> per icon row (with or without its <use>), and the sprite symbol
// last, where pages that inject their sprite at the end of body have it: a lookup that scans
// the nodes in order passes every row first.
static double layout_icon_page(int divs, int icons, int with_use)
{
    char *html = malloc((size_t)divs * 16 + (size_t)icons * 80 + 512);
    size_t used = 0;
    for (int div = 0; div < divs; div++)
        used += (size_t)sprintf(html + used, "<div>x</div>");
    for (int icon = 0; icon < icons; icon++)
        used += (size_t)sprintf(html + used, with_use ? "<svg width=10 height=10><use href=#i></use></svg>" : "<svg width=10 height=10></svg>");
    used += (size_t)sprintf(html + used, "<svg width=0 height=0><symbol id=i viewBox='0 0 10 10'><path d='M0 0L10 10' stroke=black></path></symbol></svg>");
    Document *document = html_parse(html, used);
    free(html);
    size_t length;
    layout_document(document, &test_metrics, 400, test_frame, &length);  // styles computed here, not timed below
    arena_reset(test_frame);
    double best = 1e9;
    for (int round = 0; round < 3; round++) {
        double started = now_ms();
        layout_document(document, &test_metrics, 400, test_frame, &length);
        double elapsed = now_ms() - started;
        arena_reset(test_frame);
        best = elapsed < best ? elapsed : best;
    }
    document_destroy(document);
    return best;
}

// F16 (bug hunt m17): every <use> and url(#...) paint found its "#id" by scanning the whole
// node array, every layout pass: 1000 icons on a 42 000-node page cost 343 ms a layout. The
// lookups now go through a table built once per pass, so the icons cost what the icons cost.
static void test_svg_reference_lookup_not_linear(void)
{
    double without = layout_icon_page(20000, 1000, 0);
    double with = layout_icon_page(20000, 1000, 1);
    snprintf(detail, sizeof detail, "with uses %.1f ms, without %.1f ms (best of 3)", with, without);
    check(with < 3 * without + 20, "svg_use_lookup_not_linear_in_nodes", detail);
    printf("  (%s)\n", detail);
}

// F11 (bug hunt m17): text-overflow: ellipsis trimmed an overflowing word one code point at a
// time, measuring the whole prefix again each time: 40 000 bytes took 1.1 s per layout. The
// cut is found in one pass; it must land where it did (24 code points of 8 px in a 200 px
// box, leaving room for the 8 px mark).
static double layout_long_word(const char *unit, size_t count, const char *overflow, Parsed *parsed)
{
    size_t unit_length = strlen(unit);
    char *html = malloc(count * unit_length + 256);
    size_t used = (size_t)sprintf(html, "<style>body{margin:0}</style><div style='width:200px;white-space:nowrap;overflow:hidden;text-overflow:%s'>",
                                  overflow);
    for (size_t index = 0; index < count; index++) {
        memcpy(html + used, unit, unit_length);
        used += unit_length;
    }
    used += (size_t)sprintf(html + used, "</div>");
    Document *document = html_parse(html, used);
    free(html);
    size_t length;
    layout_document(document, &test_metrics, 400, test_frame, &length);  // styles computed here, not timed below
    arena_reset(test_frame);
    double started = now_ms();
    char *bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
    double elapsed = now_ms() - started;
    *parsed = parse_list(bytes, length);
    arena_reset(test_frame);
    document_destroy(document);
    return elapsed;
}

static void test_ellipsis_long_word(void)
{
    Parsed clip;
    double clip_ms = layout_long_word("a", 40000, "clip", &clip);
    free(clip.items);
    Parsed parsed;
    double ellipsis_ms = layout_long_word("a", 40000, "ellipsis", &parsed);
    snprintf(detail, sizeof detail, "ellipsis %.1f ms, clip %.1f ms", ellipsis_ms, clip_ms);
    check(ellipsis_ms < 10 * clip_ms + 20, "ellipsis_long_word_linear", detail);
    printf("  (%s)\n", detail);
    check(text_is(nth(&parsed, DISPLAY_TEXT, 0), "aaaaaaaaaaaaaaaaaaaaaaaa", 0, 15.2f, 16, 0) &&
              text_is(nth(&parsed, DISPLAY_TEXT, 1), "\xE2\x80\xA6", 192, 15.2f, 16, 0),
          "ellipsis_long_word_cut", detail);
    free(parsed.items);
    // Two-byte code points: the cut counts code points, not bytes.
    layout_long_word("\xC3\xA9", 20000, "ellipsis", &parsed);
    const Item *first = nth(&parsed, DISPLAY_TEXT, 0);
    snprintf(detail, sizeof detail, "first item %zu bytes", first ? strlen(first->text) : (size_t)0);
    check(first && strlen(first->text) == 48, "ellipsis_cut_on_code_points", detail);
    free(parsed.items);
}

// #78: a row flex item was laid out four times by its container (max-content, min-content,
// cross size, final), and each of those laid out its own items four times: 4^depth. Facebook's
// login (WebBloks: ~20 nested row flex boxes) took seconds per layout; depth 12 of its box
// shape took 9.5 s. Measured in a child with an alarm, so the exponential case fails this
// check instead of hanging the suite. The count is the gate; the time is a sanity bound.
typedef struct NestedFlexCost {
    uint64_t visits;
    double milliseconds;
} NestedFlexCost;

static int nested_flex_cost(const char *outer_style, const char *inner_style, int depth, NestedFlexCost *cost)
{
    size_t size = strlen(outer_style) + strlen(inner_style) + (size_t)depth * 32 + 256;
    char *html = malloc(size);
    size_t used = (size_t)sprintf(html, "<style>body{margin:0} .a{%s} .b{%s}</style>", outer_style, inner_style);
    for (int level = 0; level < depth; level++)
        used += (size_t)sprintf(html + used, "<div class=%s>", level % 2 ? "b" : "a");
    used += (size_t)sprintf(html + used, "x");
    for (int level = 0; level < depth; level++)
        used += (size_t)sprintf(html + used, "</div>");
    int pipe_ends[2];
    if (pipe(pipe_ends) != 0) {
        free(html);
        return 0;
    }
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        close(pipe_ends[0]);
        alarm(10);
        Document *document = html_parse(html, used);
        size_t length;
        layout_document(document, &test_metrics, 400, test_frame, &length);  // styles computed here, not counted below
        arena_reset(test_frame);
        NestedFlexCost result;
        uint64_t before = layout_node_visits();
        double started = now_ms();
        layout_document(document, &test_metrics, 400, test_frame, &length);
        result.milliseconds = now_ms() - started;
        result.visits = layout_node_visits() - before;
        _exit(write(pipe_ends[1], &result, sizeof result) == (ssize_t)sizeof result ? 0 : 1);
    }
    close(pipe_ends[1]);
    free(html);
    ssize_t got = read(pipe_ends[0], cost, sizeof *cost);
    close(pipe_ends[0]);
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status)) {
        snprintf(detail, sizeof detail, "depth %d: child killed by signal %d (%s)", depth, WTERMSIG(status),
                 WTERMSIG(status) == SIGALRM ? "over 10 s" : "crash");
        return 0;
    }
    return got == (ssize_t)sizeof *cost && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void test_nested_flex_linear(void)
{
    static const struct {
        const char *name;
        const char *outer;
        const char *inner;
    } shapes[] = {
        {"plain", "display:flex", "display:flex"},
        // WebBloks' .wbloks_1, as facebook's login sheet has it.
        {"webbloks", "box-sizing:border-box;display:flex;flex:0 1 auto;flex-direction:row;position:relative;min-height:0;min-width:0",
         "box-sizing:border-box;display:flex;flex:0 1 auto;flex-direction:row;position:relative;min-height:0;min-width:0"},
        {"alternating", "display:flex", "display:flex;flex-direction:column;align-items:center"},
    };
    for (size_t shape = 0; shape < sizeof shapes / sizeof shapes[0]; shape++) {
        char name[96];
        NestedFlexCost shallow = {0, 0};
        NestedFlexCost deep = {0, 0};
        int ran = nested_flex_cost(shapes[shape].outer, shapes[shape].inner, 10, &shallow) &&
                  nested_flex_cost(shapes[shape].outer, shapes[shape].inner, 20, &deep);
        if (ran)
            snprintf(detail, sizeof detail, "depth 10: %llu visits %.2f ms; depth 20: %llu visits %.2f ms", (unsigned long long)shallow.visits,
                     shallow.milliseconds, (unsigned long long)deep.visits, deep.milliseconds);
        // Linear: twice the depth, about twice the visits, and a small constant per level.
        snprintf(name, sizeof name, "nested_flex_%s_visits_linear", shapes[shape].name);
        check(ran && deep.visits <= 20 * 20 && deep.visits <= 3 * shallow.visits, name, detail);
        snprintf(name, sizeof name, "nested_flex_%s_time_bounded", shapes[shape].name);
        check(ran && deep.milliseconds < 200, name, detail);
        printf("  (%s: %s)\n", shapes[shape].name, detail);
    }
}

// #78 paint order: the position of the first RECT of each colour (UINT32_MAX: none).
static uint32_t rect_position(const Parsed *parsed, uint32_t color)
{
    for (uint32_t index = 0; index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_RECT && parsed->items[index].color == color)
            return index;
    }
    return UINT32_MAX;
}

static uint32_t text_position(const Parsed *parsed, const char *text)
{
    for (uint32_t index = 0; index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_TEXT && strcmp(parsed->items[index].text, text) == 0)
            return index;
    }
    return UINT32_MAX;
}

// The rects of these colours are all there, in this order.
static int rects_in_order(const Parsed *parsed, const uint32_t *colors, int count)
{
    char *end = detail;
    end += snprintf(end, sizeof detail, "positions:");
    int ordered = 1;
    uint32_t previous = 0;
    for (int index = 0; index < count; index++) {
        uint32_t position = rect_position(parsed, colors[index]);
        if (end < detail + sizeof detail - 32)
            end += snprintf(end, (size_t)(detail + sizeof detail - end), " %08x@%d", colors[index], position == UINT32_MAX ? -1 : (int)position);
        if (position == UINT32_MAX || (index > 0 && position < previous))
            ordered = 0;
        previous = position;
    }
    return ordered && parsed->valid;
}

// Clip pushes open at item `position`, and the innermost one's width (-1: none).
static int clip_depth_at(const Parsed *parsed, uint32_t position, float *innermost_width)
{
    float widths[64];
    int depth = 0;
    for (uint32_t index = 0; index < position && index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_CLIP_PUSH && depth < 64)
            widths[depth++] = parsed->items[index].size;
        else if (parsed->items[index].kind == DISPLAY_CLIP_POP && depth > 0)
            depth--;
    }
    *innermost_width = depth > 0 ? widths[depth - 1] : -1;
    return depth;
}

// The part of rect item `position` left visible by every clip open around it (nested clips
// intersect): its area in px^2, 0 when clipped away whole.
static float visible_area_at(const Parsed *parsed, uint32_t position)
{
    float clips[64][4];
    int depth = 0;
    for (uint32_t index = 0; index < position && index < parsed->count; index++) {
        const Item *item = &parsed->items[index];
        if (item->kind == DISPLAY_CLIP_PUSH && depth < 64) {
            clips[depth][0] = item->x;
            clips[depth][1] = item->y;
            clips[depth][2] = item->x + item->size;
            clips[depth][3] = item->y + item->height;
            depth++;
        } else if (item->kind == DISPLAY_CLIP_POP && depth > 0) {
            depth--;
        }
    }
    if (position >= parsed->count)
        return 0;
    const Item *rect = &parsed->items[position];
    float left = rect->x;
    float top = rect->y;
    float right = rect->x + rect->size;
    float bottom = rect->y + rect->height;
    for (int level = 0; level < depth; level++) {
        left = clips[level][0] > left ? clips[level][0] : left;
        top = clips[level][1] > top ? clips[level][1] : top;
        right = clips[level][2] < right ? clips[level][2] : right;
        bottom = clips[level][3] < bottom ? clips[level][3] : bottom;
    }
    return right > left && bottom > top ? (right - left) * (bottom - top) : 0;
}

// Whether item `position` is drawn in a fixed layer.
static int in_fixed_layer(const Parsed *parsed, uint32_t position)
{
    int fixed = 0;
    for (uint32_t index = 0; index < position && index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_LAYER)
            fixed = parsed->items[index].flags == LAYER_FIXED;
    }
    return position < parsed->count && fixed;
}

// Whether every clip push has its pop and every fixed layer ends, in order.
static int list_balanced(const Parsed *parsed)
{
    int clips = 0;
    int fixed = 0;
    for (uint32_t index = 0; index < parsed->count; index++) {
        const Item *item = &parsed->items[index];
        clips += item->kind == DISPLAY_CLIP_PUSH;
        clips -= item->kind == DISPLAY_CLIP_POP;
        if (item->kind == DISPLAY_LAYER)
            fixed += item->flags == LAYER_FIXED ? 1 : -1;
        if (clips < 0 || fixed < 0 || fixed > 1)
            return 0;
    }
    return clips == 0 && fixed == 0;
}

// #78: CSS 2.1 Appendix E. Facebook's login drew an absolutely positioned white sheet over
// the form because positioned boxes painted in two groups: relative ones in the flow, absolute
// and fixed ones after it. Browsers paint all positioned boxes with z-index auto/0 in tree
// order after the flow, negative z-index ones under it, and positive ones over everything.
static void test_paint_order(void)
{
    // The login page's shape: an absolute white box first in tree order, then the form inside
    // nested position: relative boxes. The form paints over the white box.
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='position:relative'>"
                                "<div style='position:absolute;left:0;top:0;width:300px;height:200px;background:#fefefe'></div>"
                                "<div style='position:relative'><div style='position:relative'><div style='position:relative;background:#0000ff'>"
                                "form</div></div></div></div>",
                                400);
    uint32_t sheet = rect_position(&parsed, 0xFFFEFEFEu);
    uint32_t form = text_position(&parsed, "form");
    check(rects_in_order(&parsed, (const uint32_t[]){0xFFFEFEFEu, 0xFF0000FFu}, 2) && form != UINT32_MAX && form > sheet,
          "paint_order_absolute_before_later_relative", detail);
    free(parsed.items);

    // Negative z-index paints under the flow's block backgrounds (step 2 before step 3).
    parsed = layout_html("<style>body{margin:0}</style><div style='background:#ff0000;height:50px'>flow</div>"
                         "<div style='position:absolute;top:0;left:0;width:100px;height:100px;z-index:-1;background:#00ff00'></div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFF00FF00u, 0xFFFF0000u}, 2), "paint_order_negative_z_under_flow", detail);
    free(parsed.items);

    // A positive z-index paints over a later z-index: auto box.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;z-index:1;background:#00ff00'>a</div>"
                         "<div style='position:absolute;top:0;left:0;width:50px;height:50px;background:#0000ff'></div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFF0000FFu, 0xFF00FF00u}, 2), "paint_order_positive_z_over_auto", detail);
    free(parsed.items);

    // z-index makes a stacking context: its z-index:-5 child paints over the context's own
    // background, and the whole context (z 2) over a z 1 sibling that comes later.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;z-index:2;background:#111111'>p"
                         "<div style='position:absolute;z-index:-5;top:0;left:0;width:10px;height:10px;background:#222222'></div></div>"
                         "<div style='position:relative;z-index:1;background:#333333'>q</div>",
                         400);
    int contained = rects_in_order(&parsed, (const uint32_t[]){0xFF333333u, 0xFF111111u, 0xFF222222u}, 3);
    uint32_t inner_text = text_position(&parsed, "p");
    check(contained && inner_text != UINT32_MAX && inner_text > rect_position(&parsed, 0xFF222222u), "paint_order_context_contains_negative_child",
          detail);
    free(parsed.items);

    // A z-index: auto box is no context: what it holds with z-index 3 paints over a later
    // sibling's z-index 2.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;background:#111111'>r"
                         "<div style='position:absolute;z-index:3;top:0;left:0;width:10px;height:10px;background:#222222'></div></div>"
                         "<div style='position:relative;z-index:2;background:#333333'>s</div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFF111111u, 0xFF333333u, 0xFF222222u}, 3), "paint_order_auto_is_not_a_context", detail);
    free(parsed.items);

    // opacity < 1 makes a context too: its z-index 5 child stays under a later z-index 1.
    parsed = layout_html("<style>body{margin:0}</style><div style='opacity:0.5;background:#111111'>o"
                         "<div style='position:absolute;z-index:5;top:0;left:0;width:10px;height:10px;background:#222222'></div></div>"
                         "<div style='position:relative;z-index:1;background:#333333'>s</div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFF111111u, 0xFF222222u, 0xFF333333u}, 3), "paint_order_opacity_context", detail);
    free(parsed.items);

    // A relative box painted after the flow keeps the clip of the overflow: hidden box around it.
    parsed = layout_html("<style>body{margin:0}</style><div style='overflow:hidden;width:100px;height:40px;background:#111111'>"
                         "<div style='position:relative;background:#0000ff;width:300px'>x</div><div>after</div></div>",
                         400);
    float clip_width = -1;
    uint32_t blue = rect_position(&parsed, 0xFF0000FFu);
    int depth = blue != UINT32_MAX ? clip_depth_at(&parsed, blue, &clip_width) : 0;
    uint32_t after = text_position(&parsed, "after");
    snprintf(detail, sizeof detail, "blue at %d, 'after' at %d, clip depth %d, innermost clip width %.1f, balanced %d", (int)blue, (int)after, depth,
             clip_width, list_balanced(&parsed));
    check(parsed.valid && blue != UINT32_MAX && after < blue && depth == 1 && near(clip_width, 100) && list_balanced(&parsed),
          "paint_order_moved_box_keeps_clip", detail);
    free(parsed.items);

    // An absolute box inside a fixed one paints in the fixed layer (it does not scroll away),
    // and a fixed box in a fixed box leaves one layer, not two.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:fixed;top:0;left:0;width:100px;height:30px;background:#111111'>"
                         "<div style='position:absolute;top:5px;left:5px;width:10px;height:10px;background:#222222'></div>"
                         "<div style='position:fixed;top:40px;left:0;width:10px;height:10px;background:#333333'></div></div><p>page</p>",
                         400);
    uint32_t inner = rect_position(&parsed, 0xFF222222u);
    uint32_t nested = rect_position(&parsed, 0xFF333333u);
    snprintf(detail, sizeof detail, "absolute child at %d (fixed %d), nested fixed at %d (fixed %d), layers %u, balanced %d", (int)inner,
             in_fixed_layer(&parsed, inner), (int)nested, in_fixed_layer(&parsed, nested), count_kind(&parsed, DISPLAY_LAYER), list_balanced(&parsed));
    check(parsed.valid && in_fixed_layer(&parsed, inner) && in_fixed_layer(&parsed, nested) && count_kind(&parsed, DISPLAY_LAYER) == 2 &&
              list_balanced(&parsed),
          "paint_order_fixed_layer_holds_its_descendants", detail);
    free(parsed.items);

    // A float in a positioned box paints with the box, over its background (WPT
    // inline-level-absolute-in-block-level-context-004: the float was left in the flow and the
    // box's background, now painted after the flow, covered it).
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;background:#ff0000;width:100px;height:100px'>"
                         "<div style='float:right;width:50px;height:50px;background:#00ff00'></div></div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFFFF0000u, 0xFF00FF00u}, 2), "paint_order_float_paints_with_its_positioned_box", detail);
    free(parsed.items);

    // A fixed box is not clipped by the overflow of a fixed box around it: its containing block
    // is the viewport (WPT position-fixed-scroll-nested-fixed).
    parsed = layout_html("<style>body{margin:0}</style><div style='position:fixed;top:0;left:0;width:100px;height:100px;overflow:hidden;"
                         "background:#ff0000'><div style='position:fixed;top:0;left:0;width:200px;height:50px;background:#00ff00'></div></div>",
                         400);
    uint32_t green = rect_position(&parsed, 0xFF00FF00u);
    depth = green != UINT32_MAX ? clip_depth_at(&parsed, green, &clip_width) : -1;
    int ordered = rects_in_order(&parsed, (const uint32_t[]){0xFFFF0000u, 0xFF00FF00u}, 2);
    snprintf(detail, sizeof detail, "green at %d, clip depth %d (innermost width %.1f), red before green %d, balanced %d", (int)green, depth, clip_width,
             ordered, list_balanced(&parsed));
    check(ordered && depth == 0 && list_balanced(&parsed), "paint_order_fixed_escapes_fixed_parent_clip", detail);
    free(parsed.items);

    // An overflow:hidden box clips an absolute descendant whose containing block is inside it,
    // however many boxes lie between (CSS 2.1 11.1.1). myanimelist's carousel (#155): each
    // card's caption is absolute in a relative link inside li, ul and two divs that all clip;
    // only the link's own (absent) clip was applied, so the later cards' captions painted over
    // the sidebar and past the page's edge.
    parsed = layout_html("<style>body{margin:0}</style><div style='overflow:hidden;width:100px;height:40px'>"
                         "<div style='position:relative;height:40px'><div style='position:absolute;left:150px;top:0;width:50px;height:20px;"
                         "background:#00ff00'></div></div></div>",
                         400);
    green = rect_position(&parsed, 0xFF00FF00u);
    float green_area = green != UINT32_MAX ? visible_area_at(&parsed, green) : -1;
    snprintf(detail, sizeof detail, "green at %d, visible area %.1f, balanced %d", (int)green, green_area, list_balanced(&parsed));
    check(green != UINT32_MAX && green_area == 0 && list_balanced(&parsed), "paint_order_absolute_clipped_by_clipping_ancestor", detail);
    free(parsed.items);

    // The carousel's shape: clipping ancestors two and three levels up, the card floated.
    parsed = layout_html("<style>body{margin:0} .outer{overflow:hidden;position:relative;width:300px;height:60px}"
                         " ul{overflow:hidden;width:3000px;margin:0;padding:0} li{float:left;width:160px;height:60px;overflow:hidden;position:relative;margin-right:6px}"
                         " a{display:block;position:relative;height:60px} span{position:absolute;bottom:0;left:0;width:150px;height:10px;background:#00ff00}"
                         "</style><div class=outer><ul><li><a><span></span></a></li><li><a><span></span></a></li><li><a><span></span></a></li></ul></div>",
                         800);
    uint32_t captions_seen = 0;
    float third_area = -1;
    for (uint32_t index = 0; index < parsed.count; index++) {
        if (parsed.items[index].kind != DISPLAY_RECT || parsed.items[index].color != 0xFF00FF00u)
            continue;
        captions_seen++;
        if (captions_seen == 3)
            third_area = visible_area_at(&parsed, index);
    }
    snprintf(detail, sizeof detail, "%u captions, the third's visible area %.1f (past the 300 px box), balanced %d", captions_seen, third_area,
             list_balanced(&parsed));
    check(captions_seen == 3 && third_area == 0 && list_balanced(&parsed), "paint_order_absolute_clipped_through_nested_clips", detail);
    free(parsed.items);

    // Not clipped when its containing block is outside the clipping box: it escapes.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative'><div style='overflow:hidden;width:100px;height:40px'>"
                         "<div style='position:absolute;left:150px;top:0;width:50px;height:20px;background:#00ff00'></div></div></div>",
                         400);
    green = rect_position(&parsed, 0xFF00FF00u);
    green_area = green != UINT32_MAX ? visible_area_at(&parsed, green) : -1;
    snprintf(detail, sizeof detail, "green at %d, visible area %.1f, balanced %d", (int)green, green_area, list_balanced(&parsed));
    check(green != UINT32_MAX && near(green_area, 1000) && list_balanced(&parsed), "paint_order_absolute_escapes_clip_inside_its_containing_block",
          detail);
    free(parsed.items);

    // z-index applies to a flex item that is not positioned (WPT flexbox-items-as-stacking-contexts-001,
    // flexbox-paint-ordering-002): the z-index 1 item paints over its later sibling.
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex'><div style='z-index:1;background:#111111;width:50px;height:50px'></div>"
                         "<div style='background:#222222;width:50px;height:50px;margin-left:-25px'></div></div>",
                         400);
    check(rects_in_order(&parsed, (const uint32_t[]){0xFF222222u, 0xFF111111u}, 2), "paint_order_flex_item_z_index", detail);
    free(parsed.items);
}

// Bug hunt m17 F13: a flex item clamped by max-width kept its share of the free space, which
// then went to justify-content: #a {flex:1; max-width:50px} next to #b {flex:1} in 400 px gave
// b 200 px. CSS Flexbox 9.7 freezes the clamped item and shares the rest again: b gets 350.
static void test_flex_clamp_redistributes(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;width:400px'>"
                                "<div style='flex:1;max-width:50px;background:red;height:10px'></div>"
                                "<div style='flex:1;background:blue;height:10px'></div></div>", 400);
    const Item *a = nth(&parsed, DISPLAY_RECT, 0);
    const Item *b = nth(&parsed, DISPLAY_RECT, 1);
    snprintf(detail, sizeof detail, "a %.1f wide at %.1f, b %.1f wide at %.1f", a ? a->size : -1, a ? a->x : -1, b ? b->size : -1, b ? b->x : -1);
    check(a && b && near(a->size, 50) && near(b->x, 50) && near(b->size, 350), "flex_max_width_redistributes_free_space", detail);
    free(parsed.items);
    // The same for a min-width floor while shrinking: a can't go under 300, so b takes the cut.
    parsed = layout_html("<style>body{margin:0}</style><div style='display:flex;width:400px'>"
                         "<div style='flex:0 1 300px;min-width:300px;background:red;height:10px'></div>"
                         "<div style='flex:0 1 300px;min-width:0;background:blue;height:10px'></div></div>", 400);
    a = nth(&parsed, DISPLAY_RECT, 0);
    b = nth(&parsed, DISPLAY_RECT, 1);
    snprintf(detail, sizeof detail, "a %.1f wide, b %.1f wide at %.1f", a ? a->size : -1, b ? b->size : -1, b ? b->x : -1);
    check(a && b && near(a->size, 300) && near(b->size, 100) && near(b->x, 300), "flex_min_width_redistributes_shrink", detail);
    free(parsed.items);
}

// The PATH items of a document laid out at 400 px; *floats gets the first one's float count.
static uint32_t path_count(Document *document, uint32_t *floats)
{
    size_t length;
    char *bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
    Parsed parsed = parse_list(bytes, length);
    arena_reset(test_frame);
    uint32_t count = count_kind(&parsed, DISPLAY_PATH);
    const Item *first = nth(&parsed, DISPLAY_PATH, 0);
    *floats = first ? (uint32_t)first->height : 0;
    free(parsed.items);
    return count;
}

// Bug hunt m17 F15: "#id" for <use> and url(#...) found the first element with the id in node
// order, connected or not: a sprite re-rendered with innerHTML left its old symbol detached at
// a lower index, every <use> resolved to it and the icon vanished; a <template> holding the
// same id drew the template's copy. References resolve in the document's tree, as
// getElementById does.
static void test_svg_reference_in_tree(void)
{
    const char *page = "<div id=sprite><svg width=0 height=0><symbol id=icon viewBox='0 0 10 10'><path d='M0 0L10 10' stroke=black></path></symbol></svg></div>"
                       "<svg width=10 height=10><use href=#icon></use></svg>";
    Document *document = html_parse(page, strlen(page));
    uint32_t floats = 0;
    uint32_t before = path_count(document, &floats);
    uint32_t sprite = NODE_NONE;
    for (uint32_t node = 0; node < document->node_count && sprite == NODE_NONE; node++) {
        size_t length;
        const char *id = document_attribute(document, node, "id", &length);
        if (id && length == 6 && memcmp(id, "sprite", 6) == 0)
            sprite = node;
    }
    const char *markup = "<svg width=0 height=0><symbol id=icon viewBox='0 0 10 10'><path d='M0 0L10 10' stroke=black></path></symbol></svg>";
    document_set_inner_html(document, sprite, markup, strlen(markup));
    uint32_t after_partial = path_count(document, &floats);
    // A partial restyle leaves the detached old symbol its stale style, so it still draws;
    // after any full restyle (a media change, a new sheet) it has none and the icon vanished.
    style_invalidate(document);
    uint32_t after = path_count(document, &floats);
    snprintf(detail, sizeof detail, "%u path(s) before the sprite was re-rendered, %u after, %u after a full restyle", before, after_partial, after);
    check(before == 1 && after_partial == 1 && after == 1, "svg_use_resolves_connected_element_after_inner_html", detail);
    document_destroy(document);
    // A template earlier in the page with the same id: the live symbol (a 2-point path, 6
    // floats) is drawn, not the template's (a 3-point path, 9 floats).
    const char *templated = "<template><svg><symbol id=t viewBox='0 0 10 10'><path d='M0 0L10 10L0 10' stroke=black></path></symbol></svg></template>"
                            "<svg width=0 height=0><symbol id=t viewBox='0 0 10 10'><path d='M0 0L10 10' stroke=black></path></symbol></svg>"
                            "<svg width=10 height=10><use href=#t></use></svg>";
    document = html_parse(templated, strlen(templated));
    uint32_t count = path_count(document, &floats);
    snprintf(detail, sizeof detail, "%u path(s), the first %u floats", count, floats);
    check(count == 1 && floats == 6, "svg_use_skips_template_content", detail);
    document_destroy(document);
    // A component's own sprite inside its shadow tree still resolves (the node-array scan
    // found it; the tree walk must enter shadow roots too).
    document = html_parse("<div id=host></div>", 19);
    uint32_t host = NODE_NONE;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_DIV)
            host = node;
    }
    uint32_t shadow = document_attach_shadow(document, host, 0);
    const char *component = "<svg width=0 height=0><symbol id=c viewBox='0 0 10 10'><path d='M0 0L10 10' stroke=black></path></symbol></svg>"
                            "<svg width=10 height=10><use href=#c></use></svg>";
    document_set_inner_html(document, shadow, component, strlen(component));
    count = path_count(document, &floats);
    snprintf(detail, sizeof detail, "%u path(s)", count);
    check(count == 1, "svg_use_resolves_inside_shadow_tree", detail);
    document_destroy(document);
}

// Bug hunt m17 F18: when the box that overflows an ellipsis line is an inline-block, the line is
// cut before it and the mark copied that box's line item, which carries no text style (an
// inline-block's is zeroed): the mark was drawn at size 0 in colour 0, so none showed. It takes
// the block's own face, size and colour (CSS Overflow 3: the block container's style). An image
// would take the same path, but here it wraps to a line of its own even under nowrap (add_atom,
// the report's out-of-range note), so it never overflows one.
static void test_ellipsis_after_box(void)
{
    const char *cases[] = {"<span style='display:inline-block;width:300px'>x</span>"};
    const char *names[] = {"ellipsis_after_inline_block_visible"};
    for (int which = 0; which < 1; which++) {
        char html[512];
        snprintf(html, sizeof html, "<style>body{margin:0}</style><div style='width:100px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;"
                                    "color:#123456;font-size:20px'>ab %s</div>", cases[which]);
        Parsed parsed = layout_html(html, 400);
        const Item *mark = NULL;
        for (uint32_t index = 0; index < parsed.count; index++) {
            const Item *item = &parsed.items[index];
            size_t length = strlen(item->text);
            if (item->kind == DISPLAY_TEXT && length >= 3 && strcmp(item->text + length - 3, "\xE2\x80\xA6") == 0)
                mark = item;
        }
        snprintf(detail, sizeof detail, "mark %s: colour %08x size %.1f", mark ? "found" : "missing", mark ? mark->color : 0, mark ? mark->size : 0);
        check(mark && mark->color == 0xFF123456u && near(mark->size, 20), names[which], detail);
        free(parsed.items);
    }
}

// #94: marks (Mn, Me) and default-ignorable code points take no room, with or without a platform
// that measures: a shaper puts a mark on its base letter, and ZWSP, ZWJ, variation selectors and
// the BOM draw nothing. Every other code point here is 0.5 em in the test font (8 px).
static void test_zero_width_code_points(void)
{
    static const struct {
        const char *name;
        const char *text;
        float width;
    } cases[] = {
        {"zero_width_combining_acute", "\xD0\xBE\xCC\x81", 8},                      // о U+0301
        {"zero_width_thai_tone_mark", "\xE0\xB8\x81\xE0\xB9\x88", 8},               // ก U+0E48
        {"zero_width_hebrew_points", "\xD7\xA9\xD7\x81\xD6\xB8", 8},                // ש U+05C1 U+05B8
        {"zero_width_devanagari_virama", "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7", 16},  // क U+094D ष
        {"zero_width_joiners_and_spaces", "\xE2\x80\x8B\xE2\x80\x8C\xE2\x80\x8D", 0},  // U+200B U+200C U+200D
        {"zero_width_variation_selector", "\xE2\x9D\xA4\xEF\xB8\x8F", 8},           // U+2764 U+FE0F
        {"zero_width_byte_order_mark", "\xEF\xBB\xBF", 0},                          // U+FEFF
        {"zero_width_bidi_controls", "\xE2\x80\xAE\xE2\x81\xA6", 0},                // U+202E U+2066
    };
    for (uint32_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        float width = layout_measure_text(&test_metrics, FONT_FACE_REGULAR, 16, cases[index].text, strlen(cases[index].text));
        char detail[96];
        snprintf(detail, sizeof detail, "measured %.2f px, want %.2f", width, cases[index].width);
        check(near(width, cases[index].width), cases[index].name, detail);
    }
}

// #94: the advance cache. A measuring function that answers 0.25 em plus a thousandth per code
// point's low byte, and counts what it was asked.
typedef struct MeasureLog {
    uint32_t calls;
    uint32_t code_points;
    uint32_t largest_batch;
    int refuse;  // answer -1 (could not measure) instead
} MeasureLog;

static float test_advance(uint32_t code_point)
{
    return 0.25f + (float)(code_point & 0xFF) / 1000.0f;
}

static void test_measure(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances)
{
    MeasureLog *log = context;
    log->calls++;
    log->code_points += count;
    if (count > log->largest_batch)
        log->largest_batch = count;
    for (uint32_t index = 0; index < count; index++)
        advances[index] = log->refuse ? -1.0f : test_advance(code_points[index]) + (face == FONT_FACE_BOLD ? 0.125f : 0);
}

static void append_utf8(char *output, size_t *length, uint32_t code_point)
{
    if (code_point < 0x800) {
        output[(*length)++] = (char)(0xC0 | (code_point >> 6));
        output[(*length)++] = (char)(0x80 | (code_point & 0x3F));
    } else {
        output[(*length)++] = (char)(0xE0 | (code_point >> 12));
        output[(*length)++] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        output[(*length)++] = (char)(0x80 | (code_point & 0x3F));
    }
}

static uint32_t count_rects_of_color(const Parsed *parsed, uint32_t color)
{
    uint32_t total = 0;
    for (uint32_t position = 0; position < parsed->count; position++)
        total += parsed->items[position].kind == DISPLAY_RECT && parsed->items[position].color == color;
    return total;
}

// #99, m.youtube.com at 412 px on the phone: the left 40 % of every page was blank. YouTube's side
// drawer, `.ytmDrawerLayoutContainerDrawerLayout{position:fixed;top:0;height:100%;width:70%;
// left:-100%;background-color:<white>;z-index:2}`, is meant to sit entirely off screen (288 px wide
// at x -412). A percentage width of an absolute or fixed box is of its containing block's width
// (CSS 2.1 10.2), not of the room left after a negative left: ours came out 70 % of 824, 577 px,
// and reached 165 px into the page, white over everything.
// #115, the owner's phone (m49): on Kagi a tap meant for a result landed on the lens menu,
// which is invisible there. A box that says pointer-events: none, or that is not visible
// (visibility hidden or collapse), is never the target of a tap; its descendants that say
// pointer-events: auto or visibility: visible still are (both properties inherit). opacity 0
// does not count: browsers hit-test it (#99 kept it so).
static uint32_t first_match(Document *document, const char *selector)
{
    static SelectorList list;
    if (selector_parse(selector, strlen(selector), &list) != 0)
        return NODE_NONE;
    return selector_query_first(document, &list, DOCUMENT_NODE_INDEX);
}

static uint32_t hit_in(const char *html, float x, float y, const char *expected, uint32_t *wanted)
{
    Document *document = html_parse(html, strlen(html));
    uint32_t hit = layout_hit_test(document, &test_metrics, 400, test_frame, x, y);
    arena_reset(test_frame);
    *wanted = first_match(document, expected);
    document_destroy(document);
    return hit;
}

static void test_hit_pointer_events(void)
{
    static const struct {
        const char *name;
        const char *html;
        float x;
        float y;
        const char *expected;
    } cases[] = {
        {"hit_skips_pointer_events_none_menu_over_results",
         "<style>body{margin:0} p{margin:0}</style><p id=r>result text result text</p>"
         "<div id=m style='position:absolute;top:0;left:0;width:400px;height:100px;opacity:0;pointer-events:none'><a href=/lens>Usenet</a> archive lens</div>",
         10, 5, "#r"},
        {"hit_skips_visibility_hidden_dropdown",
         "<style>body{margin:0} p{margin:0}</style><p id=r>result text result text</p>"
         "<div id=m style='position:absolute;top:0;left:0;width:400px;height:100px;visibility:hidden'><a href=/lens>Usenet</a> archive lens</div>",
         10, 5, "#r"},
        {"hit_visible_child_of_hidden_parent_takes_taps",
         "<style>body{margin:0} p{margin:0}</style><p id=r>under under under</p>"
         "<div style='position:absolute;top:0;left:0;width:400px;height:100px;visibility:hidden'><span id=v style='visibility:visible'>shown</span></div>",
         5, 5, "#v"},
        {"hit_pointer_events_auto_child_of_none_parent",
         "<style>body{margin:0} p{margin:0}</style><p id=r>under under under</p>"
         "<div style='position:absolute;top:0;left:0;width:400px;height:100px;pointer-events:none'><a id=a href=/x style='pointer-events:auto'>link</a></div>",
         5, 5, "#a"},
        {"hit_svg_pointer_events_value_is_auto_for_a_box",
         "<style>body{margin:0} p{margin:0}</style><p id=r>under under under</p>"
         "<div id=m style='position:absolute;top:0;left:0;width:400px;height:100px;pointer-events:visiblePainted'>menu</div>",
         5, 5, "#m"},
        {"hit_opacity_zero_still_takes_taps",
         "<style>body{margin:0} p{margin:0}</style><p id=r>under under under</p>"
         "<div id=o style='position:absolute;top:0;left:0;width:400px;height:100px;opacity:0'>invisible but there</div>",
         5, 5, "#o"},
        {"hit_positioned_box_where_it_is_placed_not_above",
         "<style>body{margin:0} p{margin:0}</style><p id=r>result text result text</p>"
         "<div id=m style='position:absolute;top:200px;left:0;width:400px;height:100px'>menu menu menu</div>",
         5, 5, "#r"},
        {"hit_positioned_box_at_its_place",
         "<style>body{margin:0} p{margin:0}</style><p id=r>result text result text</p>"
         "<div id=m style='position:absolute;top:200px;left:0;width:400px;height:100px'>menu menu menu</div>",
         5, 205, "#m"},
        {"hit_higher_z_index_wins",
         "<style>body{margin:0}</style><div id=a style='position:absolute;top:0;left:0;width:400px;height:50px;z-index:2'>above above</div>"
         "<div id=b style='position:absolute;top:0;left:0;width:400px;height:50px;z-index:1'>below below</div>",
         5, 5, "#a"},
        {"hit_positioned_empty_overlay_over_flow_text",
         "<style>body{margin:0} p{margin:0}</style><p id=r>result text result text</p>"
         "<div id=m style='position:absolute;top:0;left:0;width:400px;height:100px'></div>",
         5, 5, "#m"},
        {"hit_pointer_events_none_block_passes_to_the_block_under",
         "<style>body{margin:0}</style><div id=under style='height:100px'></div>"
         "<div style='position:absolute;top:0;left:0;width:400px;height:100px;pointer-events:none'></div>",
         5, 50, "#under"},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        uint32_t wanted = NODE_NONE;
        uint32_t hit = hit_in(cases[index].html, cases[index].x, cases[index].y, cases[index].expected, &wanted);
        snprintf(detail, sizeof detail, "hit node %u, wanted %u (%s)", hit, wanted, cases[index].expected);
        check(wanted != NODE_NONE && hit == wanted, cases[index].name, detail);
    }
}

static void test_positioned_percent_width(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} .host{position:fixed;z-index:5} .drawer{top:0;height:100%;width:70%;position:fixed;"
                                "background-color:#00ff00;z-index:2;left:-100%}</style><div class=host><div class=drawer>menu</div></div><p>page</p>",
                                400);
    const Item *drawer = nth(&parsed, DISPLAY_RECT, 0);
    if (drawer)
        snprintf(detail, sizeof detail, "drawer x %.2f width %.2f (right edge %.2f)", drawer->x, drawer->size, drawer->x + drawer->size);
    check(drawer && drawer->color == 0xFF00FF00u && near(drawer->x, -400) && near(drawer->size, 280), "fixed_percent_width_of_viewport_with_negative_left",
          detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;width:200px;height:50px'>"
                         "<div style='position:absolute;left:-50px;top:0;width:50%;height:10px;background:#00ff00'></div></div>",
                         400);
    drawer = nth(&parsed, DISPLAY_RECT, 0);
    if (drawer)
        snprintf(detail, sizeof detail, "x %.2f width %.2f", drawer->x, drawer->size);
    check(drawer && near(drawer->x, -50) && near(drawer->size, 100), "absolute_percent_width_of_containing_block_with_negative_left", detail);
    free(parsed.items);
    // Shrink-to-fit still gets the room right of a negative left (CSS 2.1 10.3.7: available
    // width with right set to 0), so a long line does not wrap early.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;width:200px;height:50px'>"
                         "<div style='position:absolute;left:-50px;top:0'>aaaa bbbb cccc dddd eeee ffff</div></div>",
                         400);
    const Item *line = text_item(&parsed, "aaaa bbbb cccc dddd eeee ffff");
    check(line != NULL, "absolute_shrink_to_fit_room_right_of_negative_left", NULL);
    free(parsed.items);
    // A child block with a set width is that wide in the box's shrink-to-fit measure, whatever
    // it holds (its max-content contribution is its outer width). myanimelist's left ad rail
    // (#155): an absolute box with right:1065px around a width:300px wrapper measured as wide
    // as the 160 px image inside, so the right-aligned image sat 140 px right of its place,
    // under the page, and showed as a 20 px black box beside it.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;width:1000px;height:50px'>"
                         "<div style='position:absolute;right:10px;top:0;background:#00ff00'><div style='width:300px;height:5px'></div></div></div>",
                         1200);
    drawer = nth(&parsed, DISPLAY_RECT, 0);
    if (drawer)
        snprintf(detail, sizeof detail, "x %.2f width %.2f", drawer->x, drawer->size);
    check(drawer && near(drawer->x, 690) && near(drawer->size, 300), "absolute_shrink_to_fit_counts_fixed_width_child", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;margin-left:400px;width:1000px;height:50px'>"
                         "<div style='position:absolute;right:1005px;top:0;background:#00ff00'><div style='width:300px;height:5px;padding:0 5px'></div>"
                         "</div></div>",
                         1600);
    drawer = nth(&parsed, DISPLAY_RECT, 0);
    if (drawer)
        snprintf(detail, sizeof detail, "x %.2f width %.2f", drawer->x, drawer->size);
    check(drawer && near(drawer->x, 85) && near(drawer->size, 310), "absolute_shrink_to_fit_fixed_width_child_past_containing_block", detail);
    free(parsed.items);
    // A relative box's top/bottom percentages are of its containing block's height, and act as
    // auto when that height is not definite (WPT css-position/position-relative-010; they were
    // resolved against the width). Found when #155's measure change gave this table its width.
    parsed = layout_html("<style>body{margin:0}</style><table style='border-spacing:0;background:#ff0000'><tbody><tr>"
                         "<td style='position:relative;top:100%;padding:0'><div style='width:100px;height:100px;background:#00ff00'></div>"
                         "</td></tr></tbody></table>",
                         800);
    drawer = rect_position(&parsed, 0xFF00FF00u) != UINT32_MAX ? &parsed.items[rect_position(&parsed, 0xFF00FF00u)] : NULL;
    if (drawer)
        snprintf(detail, sizeof detail, "green at y %.2f", drawer->y);
    check(drawer && near(drawer->y, 0), "relative_top_percent_of_indefinite_height_is_auto", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='height:200px;width:400px'>"
                         "<div style='position:relative;top:50%;height:10px;background:#00ff00'></div></div>",
                         800);
    drawer = rect_position(&parsed, 0xFF00FF00u) != UINT32_MAX ? &parsed.items[rect_position(&parsed, 0xFF00FF00u)] : NULL;
    if (drawer)
        snprintf(detail, sizeof detail, "green at y %.2f", drawer->y);
    check(drawer && near(drawer->y, 100), "relative_top_percent_of_containing_height", detail);
    free(parsed.items);
}

// #99, the same pages: black and white discs over YouTube's icon buttons. Its touch feedback
// layers (`.ytSpecTouchFeedbackShapeFill{opacity:0;position:absolute;inset 0;background:#000}`
// and a stroke with a 1 px border) only show while a finger is down; layout never emitted
// opacity, so they painted solid. A box with opacity 0 composites to nothing: it and
// everything in it, positioned descendants and children that say visibility: visible included.
// It still takes taps (browsers hit-test it), so its links stay in the list.
// #110: 0 < opacity < 1 paints the box as one group (CSS Color 4 "opacity": the element and its
// descendants are rendered offscreen and composited at the alpha). Before, layout never wrote
// OPACITY and such boxes painted solid.
static uint32_t opacity_index(const Parsed *parsed, uint32_t kind, uint32_t nth_one)
{
    for (uint32_t index = 0; index < parsed->count; index++) {
        if (parsed->items[index].kind == kind && nth_one-- == 0)
            return index;
    }
    return UINT32_MAX;
}

static uint32_t first_rect_of_color(const Parsed *parsed, uint32_t color)
{
    for (uint32_t index = 0; index < parsed->count; index++) {
        if (parsed->items[index].kind == DISPLAY_RECT && parsed->items[index].color == color)
            return index;
    }
    return UINT32_MAX;
}

static void test_opacity_groups(void)
{
    char detail[256];
    // The group wraps the box's own background, its children's rects, its text and a video. It
    // is a stacking context, so it paints after the flow's text ("after"), as CSS orders it.
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='opacity:0.5;background:#00ff00'>"
                                "<div style='height:20px;background:#ff0000'></div>"
                                "<div style='height:20px;margin-top:-10px;background:#0000ff'></div>"
                                "half <video width=40 height=20></video></div><p>after</p>",
                                400);
    uint32_t open = opacity_index(&parsed, DISPLAY_OPACITY, 0);
    uint32_t close = opacity_index(&parsed, DISPLAY_OPACITY_END, 0);
    uint32_t green = first_rect_of_color(&parsed, 0xFF00FF00u);
    uint32_t red = first_rect_of_color(&parsed, 0xFFFF0000u);
    uint32_t blue = first_rect_of_color(&parsed, 0xFF0000FFu);
    const Item *half = text_item(&parsed, "half");
    const Item *after = text_item(&parsed, "after");
    uint32_t half_index = half ? (uint32_t)(half - parsed.items) : UINT32_MAX;
    uint32_t after_index = after ? (uint32_t)(after - parsed.items) : UINT32_MAX;
    // A video with no decoded frame yet is its black box (test_media_boxes); a frame would be a
    // VIDEO item in the same place.
    uint32_t video = first_rect_of_color(&parsed, 0xFF000000u);
    snprintf(detail, sizeof detail, "valid %d; opacity at %u (alpha %u) end at %u; green %u red %u blue %u half %u video %u after %u", parsed.valid, open,
             open != UINT32_MAX ? parsed.items[open].flags : 0, close, green, red, blue, half_index, video, after_index);
    check(parsed.valid && count_kind(&parsed, DISPLAY_OPACITY) == 1 && count_kind(&parsed, DISPLAY_OPACITY_END) == 1 && open != UINT32_MAX &&
              parsed.items[open].flags == 128,
          "opacity_half_writes_one_group", detail);
    check(open < green && green < red && red < blue && blue < close && half_index < close && video < close && open < half_index && open < video &&
              after_index < open,
          "opacity_group_holds_the_box_and_its_children", detail);

    free(parsed.items);

    // Nested: two groups, the inner inside the outer.
    parsed = layout_html("<style>body{margin:0}</style><div style='opacity:0.5'><div style='opacity:0.25;background:#ff0000;height:10px'></div></div>",
                         400);
    uint32_t outer = opacity_index(&parsed, DISPLAY_OPACITY, 0);
    uint32_t inner = opacity_index(&parsed, DISPLAY_OPACITY, 1);
    uint32_t inner_end = opacity_index(&parsed, DISPLAY_OPACITY_END, 0);
    uint32_t outer_end = opacity_index(&parsed, DISPLAY_OPACITY_END, 1);
    snprintf(detail, sizeof detail, "%u (%u) %u (%u) %u %u", outer, outer != UINT32_MAX ? parsed.items[outer].flags : 0, inner,
             inner != UINT32_MAX ? parsed.items[inner].flags : 0, inner_end, outer_end);
    check(parsed.valid && outer < inner && inner < inner_end && inner_end < outer_end && outer_end != UINT32_MAX && parsed.items[outer].flags == 128 &&
              parsed.items[inner].flags == 64,
          "opacity_groups_nest", detail);

    free(parsed.items);

    // No group: opacity 1, and a box with a CSS animation (it fades in; animations do not run).
    parsed = layout_html("<style>body{margin:0} .in{opacity:0.2;animation:appear 1s forwards} @keyframes appear{to{opacity:1}}</style>"
                         "<div style='opacity:1;background:#ff0000'>one</div><div class=in>fading</div>",
                         400);
    check(parsed.valid && count_kind(&parsed, DISPLAY_OPACITY) == 0, "opacity_one_and_animated_write_no_group", NULL);

    free(parsed.items);

    // A positioned translucent box keeps its place in paint order and its group.
    parsed = layout_html("<style>body{margin:0}</style><div style='position:relative'><div style='position:absolute;top:0;left:0;width:50px;"
                         "height:50px;opacity:0.5;background:#0000ff;z-index:2'></div><div style='background:#ff0000;height:50px'></div></div>",
                         400);
    open = opacity_index(&parsed, DISPLAY_OPACITY, 0);
    close = opacity_index(&parsed, DISPLAY_OPACITY_END, 0);
    red = first_rect_of_color(&parsed, 0xFFFF0000u);
    blue = first_rect_of_color(&parsed, 0xFF0000FFu);
    snprintf(detail, sizeof detail, "red %u, opacity %u blue %u end %u", red, open, blue, close);
    check(parsed.valid && red < open && open < blue && blue < close && close != UINT32_MAX, "opacity_group_moves_with_its_box", detail);

    free(parsed.items);

    // Painted: the overlap of two children inside a 0.5 group is no darker than either alone,
    // and the group is half transparent over the white page (raster.c draws the list).
    const char *html = "<style>body{margin:0}</style><div style='opacity:0.5'>"
                       "<div style='height:20px;width:40px;background:#0000ff'></div>"
                       "<div style='height:20px;width:40px;margin-top:-10px;background:#0000ff'></div></div>";
    Document *document = html_parse(html, strlen(html));
    size_t length = 0;
    char *bytes = layout_document(document, &test_metrics, 100, test_frame, &length);
    static uint32_t pixels[100 * 40];
    RasterTarget target = {pixels, 100, 40, 100};
    RasterView view = {1, 0, 0, 0xFFFFFFFFu};
    RasterPlatform platform = {NULL, NULL, NULL, NULL};
    RasterStats stats;
    memset(&stats, 0, sizeof stats);
    Arena *raster_frame = arena_create(1 << 20);
    int whole = bytes && raster_draw(&target, &view, &platform, bytes, length, raster_frame, &stats);
    uint32_t single = pixels[5 * 100 + 20];    // y 5: the first child only
    uint32_t overlap = pixels[15 * 100 + 20];  // y 15: both
    uint32_t outside = pixels[5 * 100 + 70];
    snprintf(detail, sizeof detail, "whole %d; single %08x overlap %08x outside %08x", whole, single, overlap, outside);
    check(whole && single == overlap && outside == 0xFFFFFFFFu && (single & 0xFF) == 0xFF && ((single >> 16) & 0xFF) >= 126 && ((single >> 16) & 0xFF) <= 129,
          "opacity_overlap_not_darker_and_half_transparent", detail);
    arena_destroy(raster_frame);
    arena_reset(test_frame);
    document_destroy(document);
}

static void test_opacity_zero(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='position:relative;width:48px;height:48px'>"
                                "<div style='position:absolute;top:0;left:0;right:0;bottom:0;opacity:0;background:#000000'></div>"
                                "<div style='position:absolute;top:0;left:0;right:0;bottom:0;opacity:0;border:1px solid #000000'></div></div><p>after</p>",
                                400);
    snprintf(detail, sizeof detail, "black rects %u", count_rects_of_color(&parsed, 0xFF000000u));
    check(count_rects_of_color(&parsed, 0xFF000000u) == 0 && text_item(&parsed, "after") != NULL, "opacity_zero_absolute_paints_nothing", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='opacity:0;background:#ff0000'>gone <b style='visibility:visible'>bold</b>"
                         " <span style='position:absolute;top:0;left:0'>abs</span> <a href=/tap>link</a></div><p>shown</p>",
                         400);
    snprintf(detail, sizeof detail, "red %u, gone %d, bold %d, abs %d, link text %d, links %u, shown %d", count_rects_of_color(&parsed, 0xFFFF0000u),
             text_item(&parsed, "gone") != NULL, text_item(&parsed, "bold") != NULL, text_item(&parsed, "abs") != NULL,
             text_item(&parsed, "link") != NULL, count_kind(&parsed, DISPLAY_LINK), text_item(&parsed, "shown") != NULL);
    check(parsed.valid && count_rects_of_color(&parsed, 0xFFFF0000u) == 0 && !text_item(&parsed, "gone") && !text_item(&parsed, "bold") &&
              !text_item(&parsed, "abs") && !text_item(&parsed, "link") && text_item(&parsed, "shown") != NULL,
          "opacity_zero_subtree_paints_nothing", detail);
    check(count_kind(&parsed, DISPLAY_LINK) == 1, "opacity_zero_link_still_tappable", detail);
    free(parsed.items);
    // opacity:0 with a CSS animation is how pages fade content in; animations do not run here, so
    // the box is painted as it would end up, not hidden for good.
    parsed = layout_html("<style>body{margin:0} .in{opacity:0;animation:appear 1s ease forwards;background:#ff0000}"
                         " @keyframes appear{to{opacity:1}}</style><div class=in>faded in</div>",
                         400);
    check(count_rects_of_color(&parsed, 0xFFFF0000u) == 1 && text_item(&parsed, "faded in") != NULL, "opacity_zero_with_animation_still_paints",
          NULL);
    free(parsed.items);
    // Opacity between 0 and 1 still paints (drawn opaque until the painters learn OPACITY).
    parsed = layout_html("<style>body{margin:0}</style><div style='opacity:0.5;background:#ff0000'>half</div>", 400);
    check(count_rects_of_color(&parsed, 0xFFFF0000u) == 1 && text_item(&parsed, "half") != NULL, "opacity_half_still_paints", NULL);
    free(parsed.items);
}

static int class_has(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    const char *value = document_attribute(document, node, "class", &length);
    size_t name_length = strlen(name);
    for (size_t at = 0; value && at + name_length <= length; at++) {
        int starts = at == 0 || value[at - 1] == ' ';
        int ends = at + name_length == length || value[at + name_length] == ' ';
        if (starts && ends && memcmp(value + at, name, name_length) == 0)
            return 1;
    }
    return 0;
}

// #99 on the page itself: m.youtube.com's watch page as our engine held it after its scripts
// ran (tests/fixtures/sites/youtube-watch-412.html: the DOM serialized, scripts removed, its two
// stylesheets inlined), laid out at the phone's 412 px. The drawer must end left of the page,
// and no touch feedback layer (opacity 0) may paint its box.
static void test_youtube_watch_fixture(const char *fixtures)
{
    char path[1024];
    size_t length;
    snprintf(path, sizeof path, "%s/sites/youtube-watch-412.html", fixtures);
    char *html = read_file(path, &length);
    if (!html) {
        check(0, "fixture_youtube_watch_readable", path);
        return;
    }
    Document *document = html_parse(html, length);
    uint32_t drawer = NODE_NONE;
    uint32_t feedback_count = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (drawer == NODE_NONE && class_has(document, node, "ytmDrawerLayoutContainerDrawerLayout"))
            drawer = node;
        feedback_count += class_has(document, node, "ytSpecTouchFeedbackShapeFill") || class_has(document, node, "ytSpecTouchFeedbackShapeStroke");
    }
    float box[4] = {0, 0, 0, 0};
    int drawn = drawer != NODE_NONE && layout_find_box(document, &test_metrics, 412, test_frame, drawer, box);
    arena_reset(test_frame);
    snprintf(detail, sizeof detail, "drawer node %u drawn %d at x %.1f width %.1f (right edge %.1f)", drawer, drawn, box[0], box[2], box[0] + box[2]);
    check(drawer != NODE_NONE && drawn && box[0] + box[2] <= 0.5f, "youtube_watch_drawer_off_screen", detail);
    size_t list_length;
    char *bytes = layout_document(document, &test_metrics, 412, test_frame, &list_length);
    Parsed parsed = parse_list(bytes, list_length);
    arena_reset(test_frame);
    uint32_t painted = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (!class_has(document, node, "ytSpecTouchFeedbackShapeFill") && !class_has(document, node, "ytSpecTouchFeedbackShapeStroke"))
            continue;
        float feedback[4];
        int found = layout_find_box(document, &test_metrics, 412, test_frame, node, feedback);
        arena_reset(test_frame);
        for (uint32_t index = 0; found && index < parsed.count; index++) {
            const Item *item = &parsed.items[index];
            painted += item->kind == DISPLAY_RECT && near(item->x, feedback[0]) && near(item->y, feedback[1]) && near(item->size, feedback[2]) &&
                       near(item->height, feedback[3]);
        }
    }
    snprintf(detail, sizeof detail, "%u touch feedback layers, %u rects painted over their boxes", feedback_count, painted);
    check(parsed.valid && feedback_count >= 4 && painted == 0, "youtube_watch_touch_feedback_not_painted", detail);
    free(parsed.items);
    document_destroy(document);
    free(html);
}

// #99, a small grey square at the top left of every m.youtube.com page once the drawer was off
// screen: the drawer (transform: translateX(0px), set by its script) holds a 12 px button at
// `position:fixed; top:0; left:0`. A transform makes its box the containing block of every
// positioned descendant, fixed ones too (CSS Transforms 1, 2): the button sits in the drawer, off
// screen, and scrolls with it rather than staying on the viewport.
static void test_transform_containing_block(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><div style='position:fixed;left:-400px;top:0;width:280px;height:100px;"
                                "transform:translateX(0px)'><i style='position:fixed;top:5px;left:0;width:12px;height:12px;background:#00ff00'></i></div>"
                                "<p>page</p>",
                                400);
    const Item *button = nth(&parsed, DISPLAY_RECT, 0);
    snprintf(detail, sizeof detail, "button at %.1f,%.1f", button ? button->x : -1, button ? button->y : -1);
    check(button && near(button->x, -400) && near(button->y, 5), "fixed_child_of_transformed_box_sits_in_it", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='margin:30px 0 0 50px;transform:translate(0,0)'>"
                         "<i style='position:absolute;top:0;left:0;width:10px;height:10px;background:#00ff00'></i>text</div>",
                         400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    snprintf(detail, sizeof detail, "box at %.1f,%.1f", button ? button->x : -1, button ? button->y : -1);
    check(button && near(button->x, 50) && near(button->y, 30), "absolute_child_of_transformed_box_sits_in_it", detail);
    free(parsed.items);
    // transform: none is no containing block.
    parsed = layout_html("<style>body{margin:0}</style><div style='margin-left:50px;transform:none'>"
                         "<i style='position:fixed;top:0;left:0;width:10px;height:10px;background:#00ff00'></i>text</div>",
                         400);
    button = nth(&parsed, DISPLAY_RECT, 0);
    check(button && near(button->x, 0), "transform_none_is_no_containing_block", NULL);
    free(parsed.items);
}

static uint32_t count_paths_of_color(const Parsed *parsed, uint32_t color)
{
    uint32_t total = 0;
    for (uint32_t position = 0; position < parsed->count; position++)
        total += parsed->items[position].kind == DISPLAY_PATH && parsed->items[position].color == color;
    return total;
}

// #99, the solid pink bar over YouTube's Subscribe button: its Lottie animation keeps a pink
// layer behind mask="url(#m)" where the mask's content is a group with display:none until the
// animation runs. A mask that draws nothing hides what it masks (fully transparent). Masks are
// not composited here otherwise: an element under a mask with content is drawn unmasked.
static void test_svg_empty_mask(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style><svg width=100 height=100><defs><g id=m><g style='display:none'><rect width=100"
                                " height=100 fill='#ffffff'/></g></g><mask id=k mask-type=alpha><use href='#m'/></mask></defs>"
                                "<g mask='url(#k)'><path fill='rgb(255,39,145)' d='M0 0H100V100H0Z'/></g><rect width=10 height=10 fill='#00ff00'/></svg>",
                                400);
    snprintf(detail, sizeof detail, "pink paths %u, green %u", count_paths_of_color(&parsed, 0xFFFF2791u), count_paths_of_color(&parsed, 0xFF00FF00u));
    check(count_paths_of_color(&parsed, 0xFFFF2791u) == 0 && count_paths_of_color(&parsed, 0xFF00FF00u) == 1, "svg_empty_mask_hides", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><svg width=100 height=100><defs><mask id=k><rect width=50 height=50 fill='#ffffff'/></mask>"
                         "</defs><g mask='url(#k)'><path fill='rgb(255,39,145)' d='M0 0H100V100H0Z'/></g></svg>",
                         400);
    snprintf(detail, sizeof detail, "pink paths %u", count_paths_of_color(&parsed, 0xFFFF2791u));
    check(count_paths_of_color(&parsed, 0xFFFF2791u) == 1, "svg_mask_with_content_still_draws", detail);
    free(parsed.items);
}

// #99: walkers of the written list (shift_items for position: relative and shifted flex lines,
// paint_reorder's op-by-op copies) sized a VIDEO op as an 8-byte marker, 28 bytes short, so the
// picture stayed where it was first put and every op after it in the walk was read 4 bytes off.
static void test_video_op_walked(void)
{
    const char *html = "<div style='position:relative;top:10px'><video id=v width=160 height=120></video><p>after</p></div>";
    Document *document = html_parse(html, strlen(html));
    uint32_t video = find_id(document, "v");
    document->media = arena_alloc(document->arena, sizeof *document->media);
    memset(document->media, 0, sizeof *document->media);
    document->media[0].node = video;
    document->media[0].surface = 7;
    document->media[0].natural_width = 160;
    document->media[0].natural_height = 120;
    document->media[0].has_frame = 1;
    document->media_count = 1;
    document->media_capacity = 1;
    Parsed parsed = layout_document_now(document, 412);
    Parsed unshifted_parsed = {0};
    document_destroy(document);
    html = "<div><video id=v width=160 height=120></video><p>after</p></div>";
    document = html_parse(html, strlen(html));
    video = find_id(document, "v");
    document->media = arena_alloc(document->arena, sizeof *document->media);
    memset(document->media, 0, sizeof *document->media);
    document->media[0].node = video;
    document->media[0].surface = 7;
    document->media[0].natural_width = 160;
    document->media[0].natural_height = 120;
    document->media[0].has_frame = 1;
    document->media_count = 1;
    document->media_capacity = 1;
    unshifted_parsed = layout_document_now(document, 412);
    document_destroy(document);
    const Item *frame = nth(&parsed, 13, 0);
    const Item *unshifted_frame = nth(&unshifted_parsed, 13, 0);
    const Item *after = text_item(&parsed, "after");
    const Item *unshifted_after = text_item(&unshifted_parsed, "after");
    if (frame && unshifted_frame && after && unshifted_after)
        snprintf(detail, sizeof detail, "video y %.2f (unshifted %.2f), after y %.2f (unshifted %.2f)", frame->y, unshifted_frame->y, after->y,
                 unshifted_after->y);
    check(parsed.valid && frame && unshifted_frame && after && unshifted_after && near(frame->y, unshifted_frame->y + 10) &&
              near(after->y, unshifted_after->y + 10),
          "video_moves_with_relative_offset", detail);
    free(parsed.items);
    free(unshifted_parsed.items);
}

static void test_advance_cache(void)
{
    Arena *arena = arena_create(4096);
    MeasureLog log;
    memset(&log, 0, sizeof log);
    FontMetrics metrics = test_metrics;
    metrics.measured = font_advance_cache_create(arena, test_measure, &log);
    char detail[160];

    // One run, three distinct letters past the table, one call; again: no call.
    const char *word = "\xD0\xB0\xD0\xB1\xD0\xB2\xD0\xB0\xD0\xB1";  // абваб
    float expected = (2 * test_advance(0x430) + 2 * test_advance(0x431) + test_advance(0x432)) * 16;
    float width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 16, word, strlen(word));
    snprintf(detail, sizeof detail, "%.3f px (want %.3f), %u calls for %u code points", width, expected, log.calls, log.code_points);
    check(near(width, expected) && log.calls == 1 && log.code_points == 3, "advance_cache_one_call_per_run", detail);
    width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 16, word, strlen(word));
    check(near(width, expected) && log.calls == 1, "advance_cache_second_measure_asks_nothing", NULL);
    // The face is part of the key: bold asks again, with its own widths.
    width = layout_measure_text(&metrics, FONT_FACE_BOLD, 16, word, strlen(word));
    check(near(width, expected + 5 * 0.125f * 16) && log.calls == 2 && log.code_points == 6, "advance_cache_per_face", NULL);
    // Latin never reaches the cache; marks are never asked about.
    width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 16, "plain latin", 11);
    const char *marked = "\xD0\xB3\xCC\x81\xE2\x80\x8D";  // г U+0301 U+200D
    float marked_width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 16, marked, strlen(marked));
    snprintf(detail, sizeof detail, "%u calls for %u code points, %.3f px", log.calls, log.code_points, marked_width);
    check(near(width, 11 * 8) && log.calls == 3 && log.code_points == 7 && near(marked_width, test_advance(0x433) * 16),
          "advance_cache_latin_and_marks_not_asked", detail);
    // A single code point (the skins' glyph callback) agrees with the run, and a miss is asked once.
    check(near(layout_code_point_advance(&metrics, FONT_FACE_REGULAR, 0x431), test_advance(0x431)) && log.calls == 3,
          "advance_cache_code_point_hit", NULL);
    check(near(layout_code_point_advance(&metrics, FONT_FACE_REGULAR, 0x10D0), test_advance(0x10D0)) && log.calls == 4 &&
              near(layout_code_point_advance(&metrics, FONT_FACE_REGULAR, 0x10D0), test_advance(0x10D0)) && log.calls == 4,
          "advance_cache_code_point_miss_once", NULL);
    // Latin first, then letters past the table, then Latin again: the Latin loop hands the rest
    // of the run over at the first Greek letter (#98), which asks once for the two new ones and
    // goes on summing from where the Latin loop stopped.
    const char *mixed = "ab\xCE\xB1\xCE\xB2" "cd";  // a b U+03B1 U+03B2 c d
    float mixed_width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 16, mixed, strlen(mixed));
    float mixed_expected = (4 * 0.5f + test_advance(0x3B1) + test_advance(0x3B2)) * 16;
    snprintf(detail, sizeof detail, "%.3f px (want %.3f), %u calls for %u code points", mixed_width, mixed_expected, log.calls,
             log.code_points);
    check(near(mixed_width, mixed_expected) && log.calls == 5 && log.code_points == 10, "advance_cache_latin_then_past_table",
          detail);

    // 600 distinct code points in one run: batches of at most 256 (3 calls), the table regrown
    // past its first 256 slots, every width right.
    static char text[600 * 3];
    size_t length = 0;
    expected = 0;
    for (uint32_t index = 0; index < 600; index++) {
        uint32_t code_point = 0x4E00 + index;
        append_utf8(text, &length, code_point);
        expected += test_advance(code_point);
    }
    uint32_t calls = log.calls;
    width = layout_measure_text(&metrics, FONT_FACE_REGULAR, 10, text, length);
    FontAdvanceCounts counts;
    font_advance_cache_counts(metrics.measured, &counts);
    snprintf(detail, sizeof detail, "%.2f px (want %.2f), %u calls, largest batch %u, %u entries in %u slots", width, expected * 10, log.calls - calls,
             log.largest_batch, counts.entries, counts.slots);
    check(fabsf(width - expected * 10) < 0.05f && log.calls - calls == 3 && log.largest_batch == 256 && counts.slots >= 1024,
          "advance_cache_batches_and_grows", detail);

    // Past the cap (128 K slots at 3/4 load): 120 000 distinct CJK code points in one run are
    // measured as far as the cache holds and estimated after, in linear time (a miss past the
    // cap must not walk the rest of its run again), and a second pass asks nothing new.
    size_t big_length = 0;
    char *big = malloc(120000 * 4);
    for (uint32_t index = 0; big && index < 120000; index++) {
        uint32_t code_point = 0x20000 + index;
        big[big_length++] = (char)(0xF0 | (code_point >> 18));
        big[big_length++] = (char)(0x80 | ((code_point >> 12) & 0x3F));
        big[big_length++] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        big[big_length++] = (char)(0x80 | (code_point & 0x3F));
    }
    MeasureLog capped_log;
    memset(&capped_log, 0, sizeof capped_log);
    FontMetrics capped = test_metrics;
    capped.measured = font_advance_cache_create(arena, test_measure, &capped_log);
    struct timespec begin;
    clock_gettime(CLOCK_MONOTONIC, &begin);
    float first = big ? layout_measure_text(&capped, FONT_FACE_REGULAR, 1, big, big_length) : 0;
    uint32_t first_calls = capped_log.calls;
    float second = big ? layout_measure_text(&capped, FONT_FACE_REGULAR, 1, big, big_length) : 0;
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &end);
    double seconds = (double)(end.tv_sec - begin.tv_sec) + (double)(end.tv_nsec - begin.tv_nsec) / 1e9;
    font_advance_cache_counts(capped.measured, &counts);
    snprintf(detail, sizeof detail, "%u entries in %u slots, %u calls (%u after the second pass), %.3f s, widths %.1f / %.1f", counts.entries,
             counts.slots, first_calls, capped_log.calls, seconds, first, second);
    check(big && counts.slots == 128 * 1024 && counts.entries == 96 * 1024 && capped_log.code_points == 96 * 1024 && capped_log.calls == first_calls &&
              first == second && seconds < 2.0,
          "advance_cache_cap_linear", detail);
    free(big);

    // A platform that cannot measure: the estimate, kept (not asked again on the next layout).
    MeasureLog refusing;
    memset(&refusing, 0, sizeof refusing);
    refusing.refuse = 1;
    FontMetrics refused = test_metrics;
    refused.measured = font_advance_cache_create(arena, test_measure, &refusing);
    width = layout_measure_text(&refused, FONT_FACE_REGULAR, 16, word, strlen(word));
    float again = layout_measure_text(&refused, FONT_FACE_REGULAR, 16, word, strlen(word));
    check(near(width, 5 * 8) && near(again, 5 * 8) && refusing.calls == 1, "advance_cache_refused_keeps_estimate", NULL);
    arena_destroy(arena);
}

// #125: display: grid. Wikipedia's Vector 2022 skin lays its header and its page out with
// grid-template-areas (logo | search and links; table of contents | article); laid out as
// blocks, the areas stacked and the article started below the whole contents list.
// Wikipedia's Vector 2022 sets html, body { height: 100% }: the boxes end at the viewport and the
// article overflows them. The page still scrolls to the article's end, because the scroll range
// is the content's overflow, not the root box (owner 2026-10-28: "wikipedia scroll doesnt work").
// Content clipped by an overflow:hidden box does not lengthen the page.
static void test_root_height_overflow(void)
{
    layout_set_viewport(800, 1);
    Parsed parsed = layout_html("<style>html,body{height:100%;margin:0}</style><div style='height:3000px'>x</div>", 400);
    snprintf(detail, sizeof detail, "page height %.1f, wanted 3000", parsed.height);
    check(near(parsed.height, 3000), "root_height_100_percent_page_scrolls_to_content_end", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='height:100px'><div style='height:3000px'>x</div></div>", 400);
    snprintf(detail, sizeof detail, "page height %.1f, wanted 3000", parsed.height);
    check(near(parsed.height, 3000), "fixed_height_box_overflow_lengthens_page", detail);
    free(parsed.items);
    parsed = layout_html("<style>body{margin:0}</style><div style='height:100px;overflow:hidden'><div style='height:3000px'>x</div></div>", 400);
    snprintf(detail, sizeof detail, "page height %.1f, wanted 100", parsed.height);
    check(near(parsed.height, 100), "clipped_overflow_does_not_lengthen_page", detail);
    free(parsed.items);
    parsed = layout_html("<style>html,body{height:100%;margin:0}</style><div style='display:grid;grid-template-columns:50px 1fr'>"
                         "<b style='display:block'>s</b><div style='height:2000px'>m</div></div>", 400);
    snprintf(detail, sizeof detail, "page height %.1f, wanted 2000", parsed.height);
    check(near(parsed.height, 2000), "root_height_100_percent_grid_page_scrolls", detail);
    free(parsed.items);
}

// Text selection (#133) over what layout really emits: runs split at style changes and line
// breaks, spaces where layout put them. The measure is the same table layout placed the text with.
static float metrics_advance(void *context, uint32_t code_point, uint32_t flags, float size)
{
    const FontMetrics *metrics = context;
    int face = (flags & TEXT_MONOSPACE ? FONT_FACE_MONOSPACE : FONT_FACE_REGULAR) + (flags & TEXT_BOLD ? 1 : 0);
    float em = code_point < FONT_TABLE_SIZE ? metrics->advance[face][code_point] : metrics->fallback_advance[face];
    return em * size;
}

static void test_text_selection_over_layout(void)
{
    const char *html = "<style>body{margin:0}</style><p>Hello <b>bold</b> world</p><p>Next <i>one</i></p>";
    Document *document = html_parse(html, strlen(html));
    size_t length;
    char *bytes = layout_document(document, &test_metrics, 400, test_frame, &length);
    TextMeasure measure = {metrics_advance, &test_metrics};
    TextSelection selection;
    text_select_all(bytes, length, &selection);
    char out[256];
    size_t written = text_selection_text(bytes, length, &measure, &selection, out, sizeof out - 1);
    out[written < sizeof out - 1 ? written : sizeof out - 1] = 0;
    snprintf(detail, sizeof detail, "'%s'", out);
    check(strcmp(out, "Hello bold world\nNext one") == 0, "select_all_over_layout_runs", detail);
    // A double click on "bold" takes the bold run's word.
    TextPoint point;
    Parsed parsed = parse_list(bytes, length);
    const Item *bold = text_item(&parsed, "bold");
    int found = bold && text_point_at(bytes, length, &measure, bold->x + 2, bold->y - 4, 0, 0, &point);
    free(parsed.items);
    if (found)
        text_select_unit(bytes, length, point, TEXT_UNIT_WORD, &selection);
    written = found ? text_selection_text(bytes, length, &measure, &selection, out, sizeof out - 1) : 0;
    out[written] = 0;
    snprintf(detail, sizeof detail, "found %d '%s'", found, out);
    check(found && strcmp(out, "bold") == 0, "double_click_over_layout_word", detail);
    arena_reset(test_frame);
    document_destroy(document);
}

static void test_grid(void)
{
    const char *base = "<style>body{margin:0} b,i{display:block;font-style:normal;font-weight:normal}</style>";
    char html[2048];
    // Vector's header: a fixed column and minmax(0, 1fr) with a 24 px gap, the items in the
    // other order in the source.
    snprintf(html, sizeof html, "%s<div style=\"display:grid;column-gap:24px;grid-template:auto / 100px minmax(0,1fr);"
                                "grid-template-areas:'start end'\"><i style='grid-area:end'>end</i><b style='grid-area:start'>start</b></div>"
                                "<b>after</b>", base);
    Parsed parsed = layout_html(html, 400);
    const Item *start = text_item(&parsed, "start");
    const Item *end = text_item(&parsed, "end");
    const Item *after = text_item(&parsed, "after");
    snprintf(detail, sizeof detail, "start %.1f,%.1f end %.1f,%.1f after %.1f", start ? start->x : -1, start ? start->y : -1, end ? end->x : -1,
             end ? end->y : -1, after ? after->y : -1);
    check(start && end && near(start->x, 0) && near(end->x, 124) && near(start->y, end->y), "grid_named_areas_side_by_side", detail);
    check(start && after && near(after->y, start->y + 19.2f), "grid_container_is_one_row_tall", detail);
    free(parsed.items);
    // Vector's page: a notice across, contents beside the article, a footer across.
    snprintf(html, sizeof html, "%s<div style=\"display:grid;grid-template-columns:50px 1fr;"
                                "grid-template-areas:'notice notice' 'side main' 'foot foot'\"><b style='grid-area:notice'>n</b>"
                                "<b style='grid-area:foot'>f</b><b style='grid-area:main'>m</b><b style='grid-area:side'>s</b></div>", base);
    parsed = layout_html(html, 400);
    const Item *notice = text_item(&parsed, "n");
    const Item *side = text_item(&parsed, "s");
    const Item *main_area = text_item(&parsed, "m");
    const Item *foot = text_item(&parsed, "f");
    snprintf(detail, sizeof detail, "n %.1f,%.1f s %.1f,%.1f m %.1f,%.1f f %.1f,%.1f", notice ? notice->x : -1, notice ? notice->y : -1,
             side ? side->x : -1, side ? side->y : -1, main_area ? main_area->x : -1, main_area ? main_area->y : -1, foot ? foot->x : -1,
             foot ? foot->y : -1);
    check(notice && side && main_area && foot && near(side->x, 0) && near(main_area->x, 50) && near(side->y, main_area->y) &&
              near(side->y, notice->y + 19.2f) && near(foot->y, side->y + 19.2f) && near(foot->x, 0),
          "grid_areas_across_rows", detail);
    free(parsed.items);
    // #192: Learn's minified sheet writes "menu.main.aside" with no spaces. A name stops at a dot
    // and a run of dots is an empty cell, whitespace or not; read as one name, every area of
    // the page fell outside the grid and the header sat in a 320 px column.
    snprintf(html, sizeof html, "%s<div style=\"display:grid;grid-template-columns:40px 10px 1fr;"
                                "grid-template-areas:'head head head' 'left.right'\"><b style='grid-area:head'>h</b>"
                                "<b style='grid-area:right'>r</b><b style='grid-area:left'>l</b></div>", base);
    parsed = layout_html(html, 400);
    const Item *head_cell = text_item(&parsed, "h");
    const Item *left_cell = text_item(&parsed, "l");
    const Item *right_cell = text_item(&parsed, "r");
    snprintf(detail, sizeof detail, "h %.1f,%.1f l %.1f,%.1f r %.1f,%.1f", head_cell ? head_cell->x : -1, head_cell ? head_cell->y : -1,
             left_cell ? left_cell->x : -1, left_cell ? left_cell->y : -1, right_cell ? right_cell->x : -1, right_cell ? right_cell->y : -1);
    check(head_cell && left_cell && right_cell && near(left_cell->x, 0) && near(right_cell->x, 50) && near(left_cell->y, head_cell->y + 19.2f) &&
              near(left_cell->y, right_cell->y),
          "grid_areas_names_split_at_dots_without_spaces", detail);
    free(parsed.items);
    // Items without a place fill the grid row by row; repeat() and fr share the width.
    snprintf(html, sizeof html, "%s<div style='display:grid;grid-template-columns:repeat(3, 1fr);width:300px'><b>a</b><b>b</b><b>c</b><b>d</b></div>",
             base);
    parsed = layout_html(html, 400);
    const Item *a = text_item(&parsed, "a");
    const Item *b = text_item(&parsed, "b");
    const Item *c = text_item(&parsed, "c");
    const Item *d = text_item(&parsed, "d");
    snprintf(detail, sizeof detail, "a %.1f,%.1f b %.1f c %.1f d %.1f,%.1f", a ? a->x : -1, a ? a->y : -1, b ? b->x : -1, c ? c->x : -1,
             d ? d->x : -1, d ? d->y : -1);
    check(a && b && c && d && near(b->x, 100) && near(c->x, 200) && near(d->x, 0) && near(d->y, a->y + 19.2f) && near(b->y, a->y),
          "grid_auto_placement_row_by_row", detail);
    free(parsed.items);
    // Line numbers: 1 / -1 spans every column; a numbered row and column place an item there.
    snprintf(html, sizeof html, "%s<div style='display:grid;grid-template-columns:100px 100px;grid-template-rows:50px auto'>"
                                "<b style='grid-column:1 / -1'>wide</b><b style='grid-row:2;grid-column:2'>x</b><b>y</b></div>", base);
    parsed = layout_html(html, 400);
    const Item *wide = text_item(&parsed, "wide");
    const Item *x = text_item(&parsed, "x");
    const Item *y = text_item(&parsed, "y");
    snprintf(detail, sizeof detail, "wide %.1f,%.1f x %.1f,%.1f y %.1f,%.1f", wide ? wide->x : -1, wide ? wide->y : -1, x ? x->x : -1, x ? x->y : -1,
             y ? y->x : -1, y ? y->y : -1);
    check(wide && x && y && near(x->x, 100) && near(x->y, wide->y + 50) && near(y->x, 0) && near(y->y, x->y), "grid_line_numbers_and_fixed_rows",
          detail);
    free(parsed.items);
    // An auto column is as wide as its content's max-content; 1fr takes the rest.
    snprintf(html, sizeof html, "%s<div style='display:grid;grid-template-columns:auto 1fr'><b>abcd</b><b>rest</b></div>", base);
    parsed = layout_html(html, 400);
    const Item *rest = text_item(&parsed, "rest");
    snprintf(detail, sizeof detail, "rest x %.1f", rest ? rest->x : -1);
    check(rest && near(rest->x, 32), "grid_auto_column_fits_content", detail);
    free(parsed.items);
    // One column: items stack with the row gap between them (the single-column path).
    snprintf(html, sizeof html, "%s<div style='display:grid;grid-template-columns:minmax(0,1fr);row-gap:10px'><b>p</b><b>q</b></div><b>r</b>", base);
    parsed = layout_html(html, 400);
    const Item *p = text_item(&parsed, "p");
    const Item *q = text_item(&parsed, "q");
    const Item *r = text_item(&parsed, "r");
    snprintf(detail, sizeof detail, "p %.1f q %.1f r %.1f", p ? p->y : -1, q ? q->y : -1, r ? r->y : -1);
    check(p && q && r && near(q->y, p->y + 29.2f) && near(r->y, q->y + 19.2f), "grid_single_column_row_gap", detail);
    free(parsed.items);
}

// #125: a list that is a flex (or grid) container lays its items out as one. Wikipedia's
// menus are <ul style=display:flex> (Article | Talk, Read | Edit | View history, the user
// links); the list branch came first, so their items stacked one per line.
static void test_list_as_flex(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} ul{list-style:none;margin:0;padding:0}</style>"
                                "<ul style='display:flex'><li>Donate</li><li>Log in</li></ul>"
                                "<ol style='display:grid;grid-template-columns:100px 100px'><li>one</li><li>two</li></ol>", 400);
    const Item *donate = text_item(&parsed, "Donate");
    const Item *log_in = text_item(&parsed, "Log in");
    snprintf(detail, sizeof detail, "Donate %.1f,%.1f Log in %.1f,%.1f", donate ? donate->x : -1, donate ? donate->y : -1, log_in ? log_in->x : -1,
             log_in ? log_in->y : -1);
    check(donate && log_in && near(log_in->x, 48) && near(log_in->y, donate->y), "flex_list_items_side_by_side", detail);
    const Item *one = text_item(&parsed, "one");
    const Item *two = text_item(&parsed, "two");
    snprintf(detail, sizeof detail, "one %.1f,%.1f two %.1f,%.1f", one ? one->x : -1, one ? one->y : -1, two ? two->x : -1, two ? two->y : -1);
    check(one && two && near(two->x - one->x, 100) && near(two->y, one->y), "grid_list_items_side_by_side", detail);
    free(parsed.items);
}

// #126: libgen's navbar (<li> flex items holding <a style="display:block;padding:0 8px">) drew "NEW/S", "FORU/M":
// the item's max-content took a nested block's left padding but not its right padding, border or margin, so
// the item came out 8 px narrow and its last letter wrapped. Text is 8 px a character here.
static void test_flex_item_nested_block_right_frame(void)
{
    Parsed parsed = layout_html("<style>body{margin:0}</style>"
                                "<div style='display:flex'><div><a style='display:block;padding:0 8px'>NEWS</a></div><div>NEXT</div></div>"
                                "<div style='display:flex'><div><p style='margin:0 6px 0 0;border-right:2px solid'>ABOUT</p></div><div>AFTER</div></div>", 400);
    const Item *news = text_item(&parsed, "NEWS");
    const Item *next = text_item(&parsed, "NEXT");
    snprintf(detail, sizeof detail, "NEWS %s at %.1f,%.1f NEXT %.1f,%.1f", news ? "whole" : "split", news ? news->x : -1, news ? news->y : -1,
             next ? next->x : -1, next ? next->y : -1);
    check(news && next && near(news->x, 8) && near(next->x, 48) && near(next->y, news->y), "flex_item_counts_nested_right_padding", detail);
    const Item *about = text_item(&parsed, "ABOUT");
    const Item *after = text_item(&parsed, "AFTER");
    snprintf(detail, sizeof detail, "ABOUT %s at %.1f AFTER %.1f", about ? "whole" : "split", about ? about->x : -1, after ? after->x : -1);
    check(about && after && near(after->x, 48), "flex_item_counts_nested_right_margin_and_border", detail);
    free(parsed.items);
}

// #126: library.memoryoftheworld.org sizes each book cover with aspect-ratio: 3/4 (the cover image is absolute
// inside it); with the property unknown every cover was 0 px tall and the grid collapsed onto one row.
static void test_aspect_ratio(void)
{
    Parsed parsed = layout_html("<style>body{margin:0} p{margin:0}</style>"
                                "<div style='width:120px;aspect-ratio:3/4'></div><p>one</p>"
                                "<div style='width:100px;aspect-ratio:2'></div><p>two</p>"
                                "<div style='width:40px;aspect-ratio:4 / 1'>tall content here wraps onto lines</div><p>three</p>"
                                "<div style='width:100px;height:10px;aspect-ratio:1'></div><p>four</p>", 400);
    const Item *one = text_item(&parsed, "one");
    const Item *two = text_item(&parsed, "two");
    const Item *three = text_item(&parsed, "three");
    const Item *four = text_item(&parsed, "four");
    snprintf(detail, sizeof detail, "one %.1f two %.1f three %.1f four %.1f", one ? one->y : -1, two ? two->y : -1, three ? three->y : -1,
             four ? four->y : -1);
    // Lines are 19.2 px with the baseline 15.2 px down. one: 160 px box (120 * 4/3); two: 50 px box (100 / 2);
    // three: a 10 px ratio box whose 7 lines of content (134.4 px) win; four: height: 10px beats the ratio.
    check(one && near(one->y, 175.2f), "aspect_ratio_sets_auto_height", detail);
    check(two && near(two->y, 175.2f + 19.2f + 50), "aspect_ratio_single_number", detail);
    check(three && near(three->y, 244.4f + 19.2f + 134.4f), "aspect_ratio_grows_to_content", detail);
    check(four && near(four->y, 398.0f + 19.2f + 10), "aspect_ratio_ignored_with_height", detail);
    free(parsed.items);
}

int main(int argument_count, char **arguments)
{
    const char *fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    test_frame = arena_create(64 * 1024);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            test_metrics.advance[face][code_point] = 0.5f;
        test_metrics.fallback_advance[face] = 0.5f;
    }
    test_metrics.wide_advance = 1.0f;
    test_basics();
    test_links_and_boxes();
    test_blocks();
    test_floats();
    test_painting_m11();
    test_line_breaking();
    test_generated_content();
    test_fixtures(fixtures);
    test_controls();
    test_styled();
    test_boxes();
    test_flex_stretch();
    test_flex_item_nested_block_right_frame();
    test_aspect_ratio();
    test_absolute_height_from_insets();
    test_tables();
    test_table_model();
    test_overflow();
    test_inline_baseline();
    test_negative_margins_and_canvas();
    test_meta_viewport();
    test_progress_paint();
    test_positioned_clip();
    test_hidden_controls();
    test_inline_svg();
    test_flex_item_confinement();
    test_flex_wrap_unset();
    test_ahem();
    test_media_boxes();
    test_collapsed_table_failed_edges();
    test_collapsed_table_edges_bounded();
    test_svg_use_fan_out_bounded();
    test_svg_reference_lookup_not_linear();
    test_ellipsis_long_word();
    test_nested_flex_linear();
    test_paint_order();
    test_flex_clamp_redistributes();
    test_svg_reference_in_tree();
    test_ellipsis_after_box();
    test_zero_width_code_points();
    test_advance_cache();
    test_positioned_percent_width();
    test_hit_pointer_events();
    test_opacity_zero();
    test_opacity_groups();
    test_video_op_walked();
    test_youtube_watch_fixture(fixtures);
    test_svg_empty_mask();
    test_transform_containing_block();
    test_grid();
    test_list_as_flex();
    test_root_height_overflow();
    test_text_selection_over_layout();
    return check_summary("layout");
}
