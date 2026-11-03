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

#include <math.h>
#include "linebreak.h"
#include "punctuation.h"
#include "zero_width.h"
#include "timing.h"

#include "form.h"
#include "image.h"
#include "style.h"

// The viewport the shell lays out for (process lifetime, JS thread only): media queries
// and vh units need its height, resolution queries its pixel ratio.
static float viewport_height = 800;
static float device_pixel_ratio = 1;

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_HEIGHT 1.2f
#define ASCENT 0.95f
#define DESCENT (LINE_HEIGHT - ASCENT)
// Ahem's own metrics: normal line height 1em, ascent 0.8em.
#define AHEM_LINE_HEIGHT 1.0f
#define AHEM_ASCENT 0.8f

static float normal_line_ratio(uint32_t flags)
{
    return (flags & TEXT_AHEM) ? AHEM_LINE_HEIGHT : LINE_HEIGHT;
}

static float ascent_ratio(uint32_t flags)
{
    return (flags & TEXT_AHEM) ? AHEM_ASCENT : ASCENT;
}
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
// Form controls, after Chrome's defaults: 13.33px text in a 16px page, a 1px #767676
// border, 1px 2px padding (we use more: a finger, not a mouse pointer, aims at these),
// 13px check boxes, grey buttons, the focus ring in Google blue.
#define CONTROL_FONT_SCALE 0.8333f
#define CONTROL_PADDING 5.0f
#define BUTTON_PADDING 10.0f
#define CHECK_SIZE 13.0f
#define CONTROL_BORDER_COLOR 0xFF767676u
#define CONTROL_FOCUS_COLOR 0xFF1A73E8u
#define BUTTON_FILL_COLOR 0xFFEFEFEFu
#define CONTROL_FILL_COLOR 0xFFFFFFFFu
#define PLACEHOLDER_COLOR 0xFF757575u
#define DISABLED_TEXT_COLOR 0xFF9E9E9Eu
#define CHECK_MARK_COLOR 0xFFFFFFFFu
// An image with a known size that has not arrived yet: a faint box holding its place.
#define IMAGE_PLACEHOLDER_COLOR 0xFFF1F3F4u
// Below this, an indented block stops getting narrower; at 512 nested lists it would
// otherwise be negative, and a line that cannot hold one character cannot make progress.
#define MINIMUM_LINE_WIDTH 32.0f
// Max-content width is measured by laying out at this width (no line ever wraps).
#define UNBOUNDED_WIDTH 1000000.0f

typedef struct Style {
    float font_size;
    uint32_t flags;    // TEXT_*
    uint32_t color;
    int preformatted;  // white-space: pre (no collapsing, no wrapping)
    uint32_t link;     // the <a href> this text is inside, or NODE_NONE
    uint32_t element;  // the element whose content this is (hit testing), NODE_NONE at the root
    float line_height; // px; <0 means normal (LINE_HEIGHT x font size)
    uint8_t nowrap;    // white-space: nowrap / pre: lines never break on their own
    uint8_t transform; // TRANSFORM_* (text-transform)
    uint8_t word_break;  // WORD_BREAK_*
    uint8_t line_break;  // LINE_BREAK_*
} Style;

typedef struct ListState {
    int ordered;
    int32_t counter;
    int depth;
} ListState;

// One piece of the line being built. Text bytes live in Layout.line_text.
typedef struct LineItem {
    int is_box;  // 0 text, 1 labelled box (img alt text), 2 form control (draw_control), 3 image, 4 inline-block, 5 iframe, 6 svg,
                 // 7 anonymous inline-table, 8 video or audio with controls
    float x;  // from the line's left edge
    float width;
    float font_size;
    uint32_t flags;
    uint32_t color;
    uint32_t link;
    uint32_t node;  // Style.element of the text, or the box's own element
    size_t text_offset;
    size_t text_length;
    // Form controls only: the box reaches ascent above and descent below the baseline;
    // caret_x < 0 means no caret; the composition underline runs composition_x0..x1
    // (equal: none). x values are from the start of the control's text. Textareas draw
    // text lines split at '\n', and caret_line says which line the caret is on.
    float ascent;
    float descent;
    float text_inset;
    float line_height;  // text items: the style's line height (<0 normal)
    Style atom_style;   // is_box 4 (inline-block), 7: the parent style it is laid out with
    // is_box 7 (an anonymous inline-table): the children [range_first, range_end) of node it wraps.
    uint32_t range_first;
    uint32_t range_end;
    float caret_x;
    uint32_t caret_line;
    float composition_x0;
    float composition_x1;
} LineItem;

// Frame lifetime: everything it points to is in the caller's frame arena.
// A float (CSS 2.1 9.5) of the block formatting context being laid out: its margin box,
// placed when the flow reached it, and painted when that context ends (over the blocks'
// backgrounds, as CSS paints floats after them).
typedef struct FloatBox {
    uint32_t node;
    uint8_t right;     // float: right
    uint8_t deferred;  // met mid-line without room: placed when the line ends
    uint8_t painted;   // painted early, with the positioned box it is in (#78): not again
    float x;           // margin box
    float y;
    float width;
    float height;
    float content;     // the content width it is laid out at
    Style parent_style;
} FloatBox;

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
    // here and only becomes space when a line or box actually lands below it. Negative
    // margins collapse separately (the most negative wins) and the two add up, which is
    // what CSS says; pending_margin is that sum, pending_negative its negative part, so
    // a top:50%; margin-top:-half centring trick moves the box up.
    float pending_margin;
    float pending_negative;
    // The element whose background paints the whole canvas (the root's, else body's, as
    // CSS propagates it); its own box then paints none. NODE_NONE when neither has one.
    uint32_t canvas_source;
    float content_width;
    // The lowest bottom of content that ran past a box with a set height and is inside no
    // overflow clip. html, body { height: 100% } (Wikipedia's Vector) ends both boxes at the
    // viewport while the article goes on below; the page must still scroll to its end, so
    // layout_run takes the larger of this and the flow's height as the page's.
    float overflow_bottom;
    uint32_t clip_nesting;  // overflow clips (not the root's) around what is being laid out

    // The containing block of the line being built.
    float line_left;
    float line_width;
    float strut_size;  // the block's own font size: the minimum line height
    uint32_t strut_flags;  // the block's text flags (TEXT_AHEM changes the strut's metrics)
    float strut_line_height;  // the block's own line-height (<0 normal)
    uint8_t text_align;       // TEXT_ALIGN_* of the block the line is in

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

    // Generated content resolved by the counter pass (generated_pass): ::before/::after
    // texts whose content uses counters, attr() or quotes, sorted by node * 2 + after.
    // NULL when the page has none; read-only, shared with nested Layouts.
    const struct GeneratedText *generated;
    uint32_t generated_count;

    // ::first-letter waits for the first text of its block's first line: the block that
    // asked (NODE_NONE: nothing waiting) and the style the letter gets.
    uint32_t first_letter_block;
    Style first_letter_style;
    // The layout width the pass started with: background-attachment: fixed positions
    // against the viewport (width x viewport_height).
    float viewport_width;
    // The content height percentages resolve against: the containing block's when definite,
    // else -1. The root's containing block is the viewport.
    float containing_height;
    // The root element's padding box once laid out (width < 0 until then): the canvas
    // background image is positioned against it.
    float root_box[4];

    // Floats (frame arena). Those from float_base on belong to the formatting context
    // being laid out; a context's root drops them when it ends. A nested Layout (an
    // inline-block, a flex item, a positioned box) is a context of its own with its own
    // array. While a line is shortened by floats, line_left/line_width are the free span
    // and the block's own values wait in line_block_left/line_block_width.
    FloatBox *floats;
    uint32_t float_count;
    uint32_t float_capacity;
    uint32_t float_base;
    int line_shortened;
    float line_block_left;
    float line_block_width;

    // Hit test mode (layout_hit_test): the same pass with output switched off, recording
    // what lies under one point. The deepest line item wins over any block box, and the
    // first block box to finish around the point is the deepest one (children finish
    // before their parents).
    int hit_testing;
    float svg_viewport[2];  // paint_svg: the outer svg's user-space size, for percentages
    // paint_svg: the "#id" -> element table (svg_reference), built on the first lookup of a
    // pass; frame arena, shared with nested layouts. NULL until a pass needs it.
    struct SvgIds *svg_ids;
    uint32_t svg_instances;  // svg elements visited this pass, up to SVG_INSTANCE_LIMIT
    int ellipsis;           // the current block clips overflow and has text-overflow: ellipsis
    uint32_t ellipsis_color;  // that block's text colour (its face and size are the strut's)
    float hit_x;
    float hit_y;
    uint32_t hit_item;
    uint32_t hit_block;
    // Paint order for hits (#115): positioned boxes are laid out after the flow, lowest z-index
    // first (layout_deferred), each in a layer numbered in that order; the flow is layer 0. A
    // hit in a higher layer wins whatever its kind: an empty overlay over text takes the tap.
    uint32_t hit_layer;        // the layer being laid out
    uint32_t hit_layers;       // layers handed out so far
    uint32_t hit_item_layer;
    uint32_t hit_block_layer;
    // layout_find_box: the first line item of find_node, in the same hit-test pass.
    uint32_t find_node;
    int found;
    float found_box[4];
    // layout_all_boxes: every node's box at once (node-indexed, 4 floats each), with the
    // same rules as find_node; NULL otherwise.
    float *all_boxes;
    uint8_t *all_found;
    // layout_image_boxes: where each image's box landed, indexed like Document.images.
    float *image_tops;
    float *image_bottoms;

    // Milestone 7. A block whose width the caller already decided (an inline-block or a flex
    // item laid out at its measured size): layout_block uses it instead of its own width.
    uint32_t forced_node;
    float forced_width;
    // A box whose height its container decides: a row flex item stretched to its line (align-self
    // stretch, height auto; CSS Flexbox 9.4 step 11), or an absolute box with top and bottom set
    // (CSS 2.1 10.6.4). layout_block takes this outer height, less the box's margins, border and
    // padding, as its height, and clears the node.
    uint32_t stretch_node;
    float stretch_height;
    int stretch_definite;  // the line's size was definite: so is the item's height, for its children's percentages
    // The flex container being laid out: its min-height and max-height as content heights (-1:
    // none), which clamp a single-line container's line (CSS Flexbox 9.4 step 15).
    float flex_min_height;
    float flex_max_height;
    // The collapsing border model (#64): the cell (or table) about to be laid out uses these
    // border widths (half of each collapsed grid line) and paints no border of its own; the
    // table paints the lines. layout_block takes them and clears the node.
    uint32_t collapsed_node;
    float collapsed_border[4];
    // Positioned ancestors' padding boxes (x, y, width, height; height filled at their end)
    // for absolute descendants, and the absolute/fixed boxes waiting for the normal flow to
    // end. Frame arena, shared by nested layouts.
    struct PositionedBox *positioned;
    uint32_t positioned_count;
    uint32_t positioned_capacity;
    uint32_t containing;  // index into positioned for the current subtree, UINT32_MAX = viewport
    uint32_t fixed_containing;  // the same for fixed boxes: the nearest transformed ancestor, else the viewport
    struct DeferredBox *deferred;
    uint32_t deferred_count;
    uint32_t deferred_capacity;
    int depth;  // nested layouts, bounded
    int measuring;  // inside a measure pass: blocks do not widen the content width
    uint32_t subtree_root;  // the node subtree_layout started this Layout at; its caller adds its frame
    int min_content;  // measuring min-content: a word wider than the line is not split
    // The right edge of the innermost overflow clip around what is being laid out: content
    // past it cannot be scrolled to, so it does not widen the page (note_width).
    float clip_right;
    // The baseline (absolute y) of the last line this layout finished, <0 before any; and
    // what subtree_layout last found for its box, relative to the box's top (<0: no line).
    // An inline-block sits on its last line's baseline.
    float last_baseline;
    float subtree_baseline;
    // Measures already taken this pass (subtree_layout, #78). Frame arena, shared by nested
    // layouts; NULL until the pass takes its first measure.
    struct MeasureCache *measures;
    // Paint order (#78): boxes that CSS paints out of flow order (positioned, opacity < 1,
    // translated) are segments of the display list, written in flow order like the rest and
    // put in stacking order by paint_reorder when the pass ends. Frame arena, shared by nested
    // layouts. open_segment is the innermost one being written (UINT32_MAX: none, the root's
    // stacking context); a box it contains that is deferred (absolute, fixed) belongs to it.
    struct PaintSegment *segments;
    uint32_t segment_count;
    uint32_t segment_capacity;
    uint32_t open_segment;
    // Every CLIP_PUSH written (offset, and the clip open around it), and the innermost one
    // open now (UINT32_MAX: none): a segment moved by paint_reorder is wrapped in the clips
    // open at its start. Frame arena, shared by nested layouts.
    struct ClipRecord *clip_records;
    uint32_t clip_record_count;
    uint32_t clip_record_capacity;
    uint32_t clip_top;
    int clip_records_lost;
    // The element flex_item_layout is laying out as a flex item (NODE_NONE: none): z-index
    // applies to flex items whether they are positioned or not (CSS Flexbox 5.4).
    uint32_t flex_item;
} Layout;

typedef struct ClipRecord {
    size_t offset;
    uint32_t parent;
} ClipRecord;

// One box's ops in the display list, [start, end), and where its children go when it is
// painted as a stacking context: negative z-index ones at content (after its own background
// and borders and inside its own clip), the rest at tail (before its clip pop and, for a
// fixed box, before the fixed layer ends). A segment's paint parent is the segment that was
// open when it was met in the tree: for absolute and fixed boxes that is where they were
// deferred, not where they were laid out (after the flow). Offsets are SIZE_MAX until known.
typedef struct PaintSegment {
    size_t start;
    size_t content;
    size_t tail;
    size_t end;
    uint32_t parent;
    uint32_t node;
    int32_t z;        // z-index of a positioned box; 0 for auto and for the others
    uint32_t clip;    // the innermost ClipRecord open at start, UINT32_MAX: none
    uint8_t context;  // a stacking context: what it contains paints inside it
    // An absolute or fixed box: laid out against its containing block, with that block's clip
    // in its own ops (layout_deferred). It paints outside every other clip, as it did when
    // all of them came after the flow.
    uint8_t deferred;
    // opacity: 0. The context composites to nothing: paint_reorder drops its drawing ops and
    // keeps its links, clips and layers (#99: YouTube's touch feedback layers, always present,
    // opacity 0 until a finger is down).
    uint8_t transparent;
    // 0 < opacity < 1 (#110): the context is painted as one group, OPACITY alpha ... OPACITY_END
    // around it, so overlapping children inside it do not darken each other (CSS Color 4,
    // "opacity"). 255: no group.
    uint8_t alpha;
} PaintSegment;

typedef struct PositionedBox {
    float x;
    float y;
    float width;
    float height;
    // overflow other than visible: the padding box its absolute descendants are clipped to
    // (they are laid out after the flow, outside the clip push/pop of the box itself).
    int clips;
    float clip[4];
    // The innermost ClipRecord open where this box was laid out (UINT32_MAX: none). Overflow
    // clips of the box's ancestors clip its absolute descendants too (CSS 2.1 11.1.1: the
    // descendant's containing block is inside them); the chain from here is those clips.
    uint32_t outer_clip;
} PositionedBox;

typedef struct DeferredBox {
    uint32_t node;
    uint32_t containing;  // positioned index or UINT32_MAX (the viewport: a fixed box with no transformed ancestor)
    float static_x;
    float static_y;
    Style style;          // the parent's text style, for inheritance in the sublayout
    float clip_right;     // Layout.clip_right where it was met: an ancestor's clip still applies
    uint32_t segment;     // its PaintSegment, made where it was met (tree order); UINT32_MAX: none
} DeferredBox;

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

// Bytes of the op at `at` in a list of `end` bytes (layout.h), or 0 when it would run past
// the end. Lists are only ever read back from what this file wrote: a kind it does not know is
// an 8-byte marker.
static size_t op_size(const char *bytes, size_t at, size_t end)
{
    if (at + 8 > end)
        return 0;
    uint32_t kind;
    memcpy(&kind, bytes + at, 4);
    size_t size = 8;
    if (kind == DISPLAY_TEXT) {
        if (at + 28 > end)
            return 0;
        uint32_t text_length;
        memcpy(&text_length, bytes + at + 24, 4);
        size = 28 + padded(text_length);
    } else if (kind == DISPLAY_LINK) {
        if (at + 24 > end)
            return 0;
        uint32_t href_length;
        memcpy(&href_length, bytes + at + 20, 4);
        size = 24 + padded(href_length);
    } else if (kind == DISPLAY_RECT || kind == DISPLAY_IMAGE) {
        size = 28;
    } else if (kind == DISPLAY_CLIP_PUSH) {
        size = 20;
    } else if (kind == DISPLAY_PATTERN) {
        size = 48;
    } else if (kind == DISPLAY_BORDER) {
        size = 88;
    } else if (kind == DISPLAY_VIDEO) {
        size = 36;
    } else if (kind == DISPLAY_PATH) {
        if (at + 32 > end)
            return 0;
        uint32_t float_count;
        memcpy(&float_count, bytes + at + 28, 4);
        size = 32 + (size_t)float_count * 4;
    }
    return at + size <= end ? size : 0;
}

static void emit_text(Layout *layout, float x, float baseline, float size, uint32_t flags, uint32_t color, const char *text,
                      size_t text_length)
{
    if (text_length == 0 || text_length > UINT32_MAX || (color >> 24) == 0)
        return;  // nothing to draw (transparent: visibility hidden or color: transparent)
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

// PATTERN: emitted with the background (so it paints under the content) and patched by
// patch_pattern once the box's height is known.
static void emit_pattern(Layout *layout, uint32_t index, uint32_t generation, uint32_t repeat)
{
    if (!reserve(layout, 48))
        return;
    char *output = layout->bytes + layout->length;
    memset(output, 0, 48);
    put_u32(output, DISPLAY_PATTERN);
    put_u32(output + 36, index);
    put_u32(output + 40, generation);
    put_u32(output + 44, repeat);
    layout->length += 48;
    layout->item_count++;
}

static void patch_pattern(Layout *layout, size_t offset, const float area[4], const float tile[4])
{
    if (offset == SIZE_MAX || offset + 48 > layout->length)
        return;
    for (int field = 0; field < 4; field++) {
        put_f32(layout->bytes + offset + 4 + field * 4, area[field]);
        put_f32(layout->bytes + offset + 20 + field * 4, tile[field]);
    }
}

// IMAGE: the page's image `index` (its pixels are in the shell's bitmap for that index and
// generation) scaled into the box.
static void emit_image(Layout *layout, float x, float y, float width, float height, uint32_t index, uint32_t generation)
{
    if (!reserve(layout, 28))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_IMAGE);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_f32(output + 12, width);
    put_f32(output + 16, height);
    put_u32(output + 20, index);
    put_u32(output + 24, generation);
    layout->length += 28;
    layout->item_count++;
}

static void emit_video(Layout *layout, float x, float y, float width, float height, uint32_t surface, uint32_t natural_width,
                       uint32_t natural_height)
{
    if (!reserve(layout, 36))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_VIDEO);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_f32(output + 12, width);
    put_f32(output + 16, height);
    put_u32(output + 20, surface);
    put_u32(output + 24, natural_width);
    put_u32(output + 28, natural_height);
    put_u32(output + 32, 0);
    layout->length += 36;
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

int layout_zero_width(uint32_t code_point)
{
    uint32_t low = 0;
    uint32_t high = (uint32_t)(sizeof ZERO_WIDTH_RANGES / sizeof ZERO_WIDTH_RANGES[0]);
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (code_point < ZERO_WIDTH_RANGES[middle][0])
            high = middle;
        else if (code_point > ZERO_WIDTH_RANGES[middle][1])
            low = middle + 1;
        else
            return 1;
    }
    return 0;
}

// What a code point past the table gets when nobody measured it: 0 for marks and ignorables,
// else the shell's guesses (an 'n', or a full em for CJK).
static float estimated_advance(const FontMetrics *metrics, int face, uint32_t code_point)
{
    if (layout_zero_width(code_point))
        return 0;
    if (is_wide(code_point))
        return metrics->wide_advance;
    return metrics->fallback_advance[face];
}

// ---- the advance cache (#94) --------------------------------------------------------------------------
//
// Open addressing, linear probing, one table for the four faces: key = (face << 21 | code point)
// + 1, so 0 marks an empty slot. A slot is 8 bytes; probing a Cyrillic page's 70-odd letters in
// four faces stays inside a few cache lines. Growth doubles at 3/4 load and gives the old table
// back to the arena's free list; past FONT_CACHE_MAXIMUM_SLOTS new code points are not kept and
// take the estimate (a page cycling through all of CJK in every face would get there: 98 K
// pairs, 1 MB of table).

#define FONT_CACHE_FIRST_SLOTS 256u
#define FONT_CACHE_MAXIMUM_SLOTS (128u * 1024u)
#define FONT_MEASURE_BATCH 256u
// An advance asked for in the current batch and not answered yet. Never seen outside fill_run.
#define FONT_ADVANCE_PENDING (-1.0f)

typedef struct FontAdvanceSlot {
    uint32_t key;
    float advance;
} FontAdvanceSlot;

struct FontAdvanceCache {
    Arena *arena;
    FontMeasureFunction measure;
    void *context;
    FontAdvanceSlot *slots;  // NULL until the first code point past the table
    uint32_t capacity;       // a power of two
    uint32_t shift;          // 32 - log2(capacity): the hash's top bits pick the slot
    uint32_t count;
    uint32_t calls;
    uint32_t code_points;
    // At the cap (or out of memory): nothing new goes in, and a miss takes the estimate without
    // walking its run again (that walk per miss would make a run of uncached letters quadratic).
    int full;
};

FontAdvanceCache *font_advance_cache_create(Arena *arena, FontMeasureFunction measure, void *context)
{
    FontAdvanceCache *cache = arena_push(arena, sizeof *cache);
    if (!cache)
        return NULL;
    memset(cache, 0, sizeof *cache);
    cache->arena = arena;
    cache->measure = measure;
    cache->context = context;
    return cache;
}

void font_advance_cache_counts(const FontAdvanceCache *cache, FontAdvanceCounts *counts)
{
    memset(counts, 0, sizeof *counts);
    if (!cache)
        return;
    counts->entries = cache->count;
    counts->slots = cache->capacity;
    counts->calls = cache->calls;
    counts->code_points = cache->code_points;
}

static uint32_t advance_key(int face, uint32_t code_point)
{
    return (((uint32_t)face << 21) | code_point) + 1;
}

// The slot holding key, or the empty slot where it would go. The table is never full (3/4).
static FontAdvanceSlot *advance_slot(const FontAdvanceCache *cache, uint32_t key)
{
    uint32_t mask = cache->capacity - 1;
    uint32_t index = (key * 0x9E3779B1u) >> cache->shift;
    for (;;) {
        FontAdvanceSlot *slot = &cache->slots[index];
        if (slot->key == key || slot->key == 0)
            return slot;
        index = (index + 1) & mask;
    }
}

static int grow_advances(FontAdvanceCache *cache)
{
    uint32_t capacity = cache->capacity ? cache->capacity * 2 : FONT_CACHE_FIRST_SLOTS;
    if (capacity > FONT_CACHE_MAXIMUM_SLOTS)
        return -1;
    FontAdvanceSlot *slots = arena_alloc(cache->arena, (size_t)capacity * sizeof *slots);
    if (!slots)
        return -1;
    memset(slots, 0, (size_t)capacity * sizeof *slots);
    FontAdvanceSlot *old = cache->slots;
    uint32_t old_capacity = cache->capacity;
    cache->slots = slots;
    cache->capacity = capacity;
    cache->shift = 32;
    for (uint32_t size = capacity; size > 1; size >>= 1)
        cache->shift--;
    for (uint32_t index = 0; index < old_capacity; index++) {
        if (old[index].key)
            *advance_slot(cache, old[index].key) = old[index];
    }
    if (old)
        arena_release(cache->arena, old);
    return 0;
}

// The known slot for key, or NULL.
static const FontAdvanceSlot *find_advance(const FontAdvanceCache *cache, uint32_t key)
{
    if (!cache->slots)
        return NULL;
    const FontAdvanceSlot *slot = advance_slot(cache, key);
    return slot->key == key ? slot : NULL;
}

// key's slot, made empty-handed (advance pending) when new; NULL when the cache is full.
static FontAdvanceSlot *insert_advance(FontAdvanceCache *cache, uint32_t key, int *created)
{
    *created = 0;
    if ((cache->count + 1) * 4 > cache->capacity * 3 && grow_advances(cache) != 0) {
        // Full for good: only lookups from here on.
        cache->full = 1;
        if (!cache->slots)
            return NULL;
        FontAdvanceSlot *slot = advance_slot(cache, key);
        return slot->key == key ? slot : NULL;
    }
    FontAdvanceSlot *slot = advance_slot(cache, key);
    if (slot->key == 0) {
        slot->key = key;
        slot->advance = FONT_ADVANCE_PENDING;
        cache->count++;
        *created = 1;
    }
    return slot;
}

static void flush_batch(const FontMetrics *metrics, int face, const uint32_t *batch, uint32_t count)
{
    FontAdvanceCache *cache = metrics->measured;
    float advances[FONT_MEASURE_BATCH];
    for (uint32_t index = 0; index < count; index++)
        advances[index] = FONT_ADVANCE_PENDING;
    cache->calls++;
    cache->code_points += count;
    cache->measure(cache->context, face, batch, count, advances);
    for (uint32_t index = 0; index < count; index++) {
        FontAdvanceSlot *slot = advance_slot(cache, advance_key(face, batch[index]));
        // A platform that could not measure (or answered nonsense) leaves the estimate in place
        // for good: asking again on every layout would cost a platform call per frame.
        float advance = advances[index];
        slot->advance = advance >= 0 && advance < 64 ? advance : estimated_advance(metrics, face, batch[index]);
    }
}

// Every code point of the run past the table that the cache has not seen goes in: zero-width
// ones at once, the rest asked of the platform, each once, FONT_MEASURE_BATCH at a time.
static void fill_run(const FontMetrics *metrics, int face, const char *text, size_t length)
{
    FontAdvanceCache *cache = metrics->measured;
    uint32_t batch[FONT_MEASURE_BATCH];
    uint32_t count = 0;
    size_t position = 0;
    while (position < length) {
        uint32_t code_point;
        position += decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        if (code_point < FONT_TABLE_SIZE)
            continue;
        int created;
        FontAdvanceSlot *slot = insert_advance(cache, advance_key(face, code_point), &created);
        if (!slot || !created)
            continue;
        if (layout_zero_width(code_point)) {
            slot->advance = 0;
            continue;
        }
        batch[count] = code_point;
        count++;
        if (count == FONT_MEASURE_BATCH) {
            flush_batch(metrics, face, batch, count);
            count = 0;
        }
    }
    if (count > 0)
        flush_batch(metrics, face, batch, count);
}

// A code point past the table: the cache, then (on a miss) the platform for the rest of the
// run starting at it, then the estimate if the cache could not keep it.
static float past_table_advance(const FontMetrics *metrics, int face, uint32_t code_point, const char *rest, size_t rest_length)
{
    FontAdvanceCache *cache = metrics->measured;
    if (!cache || !cache->measure)
        return estimated_advance(metrics, face, code_point);
    uint32_t key = advance_key(face, code_point);
    const FontAdvanceSlot *slot = find_advance(cache, key);
    if (!slot && !cache->full) {
        fill_run(metrics, face, rest, rest_length);
        slot = find_advance(cache, key);
    }
    return slot ? slot->advance : estimated_advance(metrics, face, code_point);
}

float layout_code_point_advance(const FontMetrics *metrics, int face, uint32_t code_point)
{
    if (code_point < FONT_TABLE_SIZE)
        return metrics->advance[face][code_point];
    char bytes[4];
    size_t length = 0;
    if (code_point < 0x800) {
        bytes[0] = (char)(0xC0 | (code_point >> 6));
        bytes[1] = (char)(0x80 | (code_point & 0x3F));
        length = 2;
    } else if (code_point < 0x10000) {
        bytes[0] = (char)(0xE0 | (code_point >> 12));
        bytes[1] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        bytes[2] = (char)(0x80 | (code_point & 0x3F));
        length = 3;
    } else {
        bytes[0] = (char)(0xF0 | (code_point >> 18));
        bytes[1] = (char)(0x80 | ((code_point >> 12) & 0x3F));
        bytes[2] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        bytes[3] = (char)(0x80 | (code_point & 0x3F));
        length = 4;
    }
    return past_table_advance(metrics, face, code_point, bytes, length);
}

// The rest of a run, from its first code point past the table on. The running total comes in
// so the sum is added in the same order as one loop over the whole run would add it.
// Out of line on purpose: past_table_advance can call the platform through a function pointer,
// and every xmm register is caller-saved, so with that call inside the Latin loop gcc 14 -O2
// kept the running total in memory for every letter (a load, add and store per code point):
// +2.4 % layout on Latin pages (NOTES.md "#98"). The Latin loop below calls nothing unknown.
__attribute__((noinline)) static float measure_past_table(const FontMetrics *metrics, int face, const char *text, size_t position, size_t length,
                                                          float total)
{
    while (position < length) {
        uint32_t code_point;
        size_t start = position;
        position += decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        if (code_point < FONT_TABLE_SIZE)
            total += metrics->advance[face][code_point];
        else
            total += past_table_advance(metrics, face, code_point, text + start, length - start);
    }
    return total;
}

float layout_measure_text(const FontMetrics *metrics, int face, float size, const char *text, size_t length)
{
    float total = 0;
    size_t position = 0;
    while (position < length) {
        uint32_t code_point;
        size_t step = decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        if (code_point >= FONT_TABLE_SIZE)
            return measure_past_table(metrics, face, text, position, length, total) * size;
        total += metrics->advance[face][code_point];
        position += step;
    }
    return total * size;
}

static float measure(const Layout *layout, uint32_t flags, float size, const char *text, size_t length)
{
    if (flags & TEXT_AHEM) {
        // Ahem: every code point is exactly 1em wide (no table needed).
        size_t count = 0;
        for (size_t position = 0; position < length;) {
            uint32_t code_point;
            position += decode_utf8((const unsigned char *)text + position, length - position, &code_point);
            count++;
        }
        return (float)count * size;
    }
    return layout_measure_text(layout->metrics, font_face(flags), size, text, length);
}

// ---- lines --------------------------------------------------------------------------

static void apply_pending_margin(Layout *layout)
{
    layout->cursor_y += layout->pending_margin;
    layout->pending_margin = 0;
    layout->pending_negative = 0;
}

static void collapse_margin(Layout *layout, float margin)
{
    float positive = layout->pending_margin - layout->pending_negative;
    if (margin >= 0) {
        if (margin > positive)
            positive = margin;
    } else if (margin < layout->pending_negative) {
        layout->pending_negative = margin;
    }
    layout->pending_margin = positive + layout->pending_negative;
}

static void note_width(Layout *layout, float right)
{
    if (right > layout->clip_right)
        right = layout->clip_right;
    if (right > layout->content_width)
        layout->content_width = right;
}

static void draw_control(Layout *layout, const LineItem *item, float x, float baseline, const char *text);
static void place_anonymous_table(Layout *layout, const LineItem *item, float x, float top);
static void paint_frame(Layout *layout, uint32_t node, float x, float y, float width, float height);
static void paint_media(Layout *layout, uint32_t node, float x, float y, float width, float height);
static void paint_svg(Layout *layout, uint32_t svg, float x, float y, float width, float height);
static void svg_box_size(Layout *layout, uint32_t svg, float *width, float *height);
static void shift_items(Layout *layout, size_t offset, size_t end, float dx, float dy);
static void subtree_layout(Layout *layout, uint32_t node, const Style *parent_style, float x, float y, float width, float forced_content,
                           int measure, float *height, float *right);

// ---- floats -------------------------------------------------------------------------

// The span [*left, *right) of the block's content box free of this context's floats over
// y .. y + height. Returns 1 when a float narrowed it.
static int float_span(const Layout *layout, float block_left, float block_width, float y, float height, float *left, float *right)
{
    *left = block_left;
    *right = block_left + block_width;
    int narrowed = 0;
    for (uint32_t index = layout->float_base; index < layout->float_count; index++) {
        const FloatBox *box = &layout->floats[index];
        if (box->deferred || box->y >= y + (height > 0 ? height : 0.01f) || box->y + box->height <= y)
            continue;
        if (box->right) {
            if (box->x < *right) {
                *right = box->x;
                narrowed = 1;
            }
        } else if (box->x + box->width > *left) {
            *left = box->x + box->width;
            narrowed = 1;
        }
    }
    return narrowed;
}

// The lowest bottom of this context's floats on the given sides (bit 1 left, 2 right) that
// reach below y, or y when none does.
static float float_bottom_after(const Layout *layout, float y, int sides)
{
    float bottom = y;
    for (uint32_t index = layout->float_base; index < layout->float_count; index++) {
        const FloatBox *box = &layout->floats[index];
        if (box->deferred || !(sides & (box->right ? 2 : 1)))
            continue;
        if (box->y + box->height > bottom)
            bottom = box->y + box->height;
    }
    return bottom;
}

// The next float bottom below y that frees some room (for moving a line or a float down).
static float next_float_bottom(const Layout *layout, float y)
{
    float next = -1;
    for (uint32_t index = layout->float_base; index < layout->float_count; index++) {
        const FloatBox *box = &layout->floats[index];
        float bottom = box->y + box->height;
        if (!box->deferred && box->y <= y && bottom > y && (next < 0 || bottom < next))
            next = bottom;
    }
    return next;
}

// Before the first item of a line: shorten it to the span floats leave, moving it down
// past floats until `needed` px fit (or no float is in the way). Called for every line, so
// the no-floats test is inline and the work is not.
static void begin_line_with_floats(Layout *layout, float needed);

static inline void begin_line(Layout *layout, float needed)
{
    if (layout->float_count > layout->float_base && !layout->line_shortened)
        begin_line_with_floats(layout, needed);
}

static void begin_line_with_floats(Layout *layout, float needed)
{
    apply_pending_margin(layout);
    float height = layout->strut_size * normal_line_ratio(layout->strut_flags);
    if (layout->strut_line_height >= 0)
        height = layout->strut_line_height;
    for (;;) {
        float left;
        float right;
        if (!float_span(layout, layout->line_left, layout->line_width, layout->cursor_y, height, &left, &right))
            return;
        if (right - left >= needed || right - left >= layout->line_width) {
            layout->line_shortened = 1;
            layout->line_block_left = layout->line_left;
            layout->line_block_width = layout->line_width;
            layout->line_left = left;
            layout->line_width = right - left > 0 ? right - left : 0;
            return;
        }
        float next = next_float_bottom(layout, layout->cursor_y + height);
        float here = next_float_bottom(layout, layout->cursor_y);
        if (here > layout->cursor_y)
            next = next < 0 || here < next ? here : next;
        if (next <= layout->cursor_y)
            return;
        layout->cursor_y = next;
    }
}

static void end_line_shortening(Layout *layout)
{
    if (!layout->line_shortened)
        return;
    layout->line_left = layout->line_block_left;
    layout->line_width = layout->line_block_width;
    layout->line_shortened = 0;
}

static FloatBox *new_float(Layout *layout)
{
    if (layout->float_count == layout->float_capacity) {
        uint32_t capacity = layout->float_capacity ? layout->float_capacity * 2 : 8;
        FloatBox *grown = arena_resize(layout->frame, layout->floats, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        layout->floats = grown;
        layout->float_capacity = capacity;
    }
    FloatBox *box = &layout->floats[layout->float_count++];
    memset(box, 0, sizeof *box);
    return box;
}

// Rules 1-8 of CSS 2.1 9.5.1, simplified: as high as the current line (and no higher than
// an earlier float), as far left (right) as the floats already there allow, moved down past
// floats until it fits or nothing is in the way.
static void position_float(Layout *layout, FloatBox *box, float block_left, float block_width, float top)
{
    box->deferred = 1;  // not an obstacle to itself
    for (uint32_t index = layout->float_base; index < layout->float_count; index++) {
        const FloatBox *other = &layout->floats[index];
        if (other != box && !other->deferred && other->y > top && other < box)
            top = other->y;
    }
    for (;;) {
        float left;
        float right;
        float_span(layout, block_left, block_width, top, box->height, &left, &right);
        if (right - left >= box->width || (left <= block_left && right >= block_left + block_width)) {
            box->x = box->right ? right - box->width : left;
            box->y = top;
            box->deferred = 0;
            return;
        }
        float next = next_float_bottom(layout, top);
        if (next <= top) {
            // Overlapping floats that never end above: give up and sit at the edge.
            box->x = box->right ? right - box->width : left;
            box->y = top;
            box->deferred = 0;
            return;
        }
        top = next;
    }
}

static void place_deferred_floats(Layout *layout)
{
    for (uint32_t index = layout->float_base; index < layout->float_count; index++) {
        FloatBox *box = &layout->floats[index];
        if (!box->deferred)
            continue;
        box->deferred = 0;
        position_float(layout, box, layout->line_left, layout->line_width, layout->cursor_y + layout->pending_margin);
    }
}

// Writes the finished line to the display list and moves the cursor below it.
static int store_line_text(Layout *layout, const char *text, size_t length);
static LineItem *new_line_item(Layout *layout);

// text-overflow: ellipsis on a line wider than its clipping block: the line ends at the last
// code point that leaves room for an ellipsis in the face and size of the text it cuts, and
// what came after is dropped. Single-line use (Kagi's nowrap result URL) is what this is for;
// a wrapped paragraph never gets here, since its lines fit.
static void apply_ellipsis(Layout *layout)
{
    static const char mark[] = "\xE2\x80\xA6";
    for (uint32_t index = 0; index < layout->line_item_count; index++) {
        LineItem item = layout->items[index];
        // Past a box (an inline-block, an image) the mark takes the block's face, size and
        // colour: a box's line item carries no text style (an inline-block's is zeroed), and the
        // mark copied from it was drawn at size 0 in colour 0 (bug hunt m17 F18).
        float mark_size = item.is_box == 0 ? item.font_size : layout->strut_size;
        uint32_t mark_flags = item.is_box == 0 ? item.flags : layout->strut_flags;
        float mark_width = measure(layout, mark_flags, mark_size, mark, 3);
        float limit = layout->line_width - mark_width;
        if (item.x + item.width <= limit)
            continue;
        float x = item.x;
        if (item.is_box == 0) {
            // The longest prefix of whole code points that fits, in one pass forward: the
            // running sum is the sum measure() takes over the same prefix, in the same order,
            // so the cut is where re-measuring every prefix from the end put it, which was
            // quadratic (bug hunt m17 F11: 7 s per layout for a 100 KB unbreakable word).
            const char *text = layout->line_text + item.text_offset;
            int ahem = (item.flags & TEXT_AHEM) != 0;
            int face = font_face(item.flags);
            float advances = 0;
            size_t keep = 0;
            while (keep < item.text_length) {
                uint32_t code_point;
                size_t step = decode_utf8((const unsigned char *)text + keep, item.text_length - keep, &code_point);
                float next = advances + (ahem ? 1.0f : layout_code_point_advance(layout->metrics, face, code_point));
                if (item.x + next * item.font_size > limit)
                    break;
                advances = next;
                keep += step;
            }
            layout->items[index].text_length = keep;
            layout->items[index].width = measure(layout, item.flags, item.font_size, text, keep);
            x = item.x + layout->items[index].width;
            layout->line_item_count = index + 1;
        } else {
            layout->line_item_count = index;
        }
        size_t offset = layout->line_text_length;
        if (!store_line_text(layout, mark, 3))
            return;
        LineItem *ellipsis = new_line_item(layout);
        if (!ellipsis)
            return;
        if (item.is_box == 0) {
            *ellipsis = item;
        } else {
            memset(ellipsis, 0, sizeof *ellipsis);
            ellipsis->font_size = mark_size;
            ellipsis->flags = mark_flags;
            ellipsis->color = layout->ellipsis_color;
            ellipsis->line_height = layout->strut_line_height;
            ellipsis->link = NODE_NONE;
            ellipsis->node = NODE_NONE;
            ellipsis->caret_x = -1;
        }
        ellipsis->is_box = 0;
        ellipsis->x = x;
        ellipsis->width = mark_width;
        ellipsis->text_offset = offset;
        ellipsis->text_length = 3;
        layout->line_x = x + mark_width;
        return;
    }
}


// A tap goes to a box only if it is visible and does not say pointer-events: none (#115). Both
// inherit, so a descendant that says visibility: visible or pointer-events: auto takes taps
// again (CSS 2.1 11.2, CSS UI 4). opacity is not looked at: an opacity-0 box is hit-tested, as
// in browsers.
static int takes_taps(const Document *document, uint32_t node)
{
    const ComputedStyle *computed = style_of(document, node);
    return !computed || (computed->visible && !computed->pointer_events_none);
}

static void finish_line(Layout *layout)
{
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        return;
    if (layout->ellipsis && layout->line_x > layout->line_width + 0.5f)
        apply_ellipsis(layout);
    apply_pending_margin(layout);
    // line-height: the extra (or missing) space is split above and below the glyphs (half-leading).
    float strut_normal = layout->strut_size * normal_line_ratio(layout->strut_flags);
    float strut_line = layout->strut_line_height >= 0 ? layout->strut_line_height : strut_normal;
    float ascent = layout->strut_size * ascent_ratio(layout->strut_flags) + (strut_line - strut_normal) / 2;
    float descent = strut_line - ascent;
    for (uint32_t index = 0; index < layout->line_item_count; index++) {
        const LineItem *item = &layout->items[index];
        float item_normal = item->font_size * normal_line_ratio(item->flags);
        float item_line = item->is_box == 0 && item->line_height >= 0 ? item->line_height : item_normal;
        float item_ascent = item->is_box >= 2 ? item->ascent : item->font_size * ascent_ratio(item->flags) + (item_line - item_normal) / 2;
        float item_descent = item->is_box >= 2 ? item->descent : item_line - item_ascent;
        if (item_ascent > ascent)
            ascent = item_ascent;
        if (item_descent > descent)
            descent = item_descent;
    }
    float top = layout->cursor_y;
    float baseline = top + ascent;
    float height = ascent + descent;
    layout->last_baseline = baseline;
    if (layout->marker_pending) {
        // Outside the item's box, ending a space's width before its content.
        char marker_with_space[32];
        snprintf(marker_with_space, sizeof marker_with_space, "%s ", layout->marker);
        float marker_width = measure(layout, layout->marker_flags, layout->marker_size, marker_with_space, strlen(marker_with_space));
        emit_text(layout, layout->marker_right - marker_width, baseline, layout->marker_size, layout->marker_flags, TEXT_COLOR,
                  layout->marker, strlen(layout->marker));
        layout->marker_pending = 0;
    }
    // text-align moves the whole line inside the block's content box.
    float shift = 0;
    float leftover = layout->line_width - layout->line_x;
    if (leftover > 0 && layout->text_align == TEXT_ALIGN_CENTER)
        shift = leftover / 2;
    else if (leftover > 0 && layout->text_align == TEXT_ALIGN_RIGHT)
        shift = leftover;
    for (uint32_t index = 0; index < layout->line_item_count; index++) {
        const LineItem *item = &layout->items[index];
        float x = layout->line_left + item->x + shift;
        const char *text = layout->line_text + item->text_offset;
        const ComputedStyle *item_style = item->is_box == 1 || item->is_box == 2 || item->is_box == 3 || item->is_box == 5 || item->is_box == 6 ||
                                                  item->is_box == 8
                                              ? style_of(layout->document, item->node) : NULL;
        if (item_style && !item_style->visible) {
            // A hidden image or control keeps its place on the line and draws nothing.
        } else if (item->is_box == 7) {
            place_anonymous_table(layout, item, x, baseline - item->ascent);
        } else if (item->is_box == 4) {
            // An inline-block: laid out for real now that its place on the line is known.
            float atom_height;
            float atom_right;
            subtree_layout(layout, item->node, &item->atom_style, x, baseline - item->ascent, item->width, item->text_inset, 0, &atom_height,
                           &atom_right);
        } else if (item->is_box == 3) {
            const PageImage *image = image_for_node(layout->document, item->node);
            float image_top = baseline - item->ascent;
            if (image && (image->state == IMAGE_DECODED || image->state == IMAGE_UPLOADED))
                emit_image(layout, x, image_top, item->width, item->ascent, image_index(layout->document, image), image->generation);
            else
                emit_rect(layout, x, image_top, item->width, item->ascent, IMAGE_PLACEHOLDER_COLOR, RECT_FILL);
        } else if (item->is_box == 5) {
            paint_frame(layout, item->node, x, baseline - item->ascent, item->width, item->ascent);
        } else if (item->is_box == 6) {
            paint_svg(layout, item->node, x, baseline - item->ascent, item->width, item->ascent);
        } else if (item->is_box == 8) {
            paint_media(layout, item->node, x, baseline - item->ascent, item->width, item->ascent);
        } else if (item->is_box == 2) {
            draw_control(layout, item, x, baseline, text);
        } else if (item->is_box) {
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
            layout->hit_y < top + height && takes_taps(layout->document, item->node)) {
            layout->hit_item = item->node;
            layout->hit_item_layer = layout->hit_layer;
        }
        if (layout->image_tops && (item->is_box == 1 || item->is_box == 3)) {
            const PageImage *image = image_for_node(layout->document, item->node);
            if (image) {
                uint32_t index = image_index(layout->document, image);
                layout->image_tops[index] = item->is_box == 3 ? baseline - item->ascent : top;
                layout->image_bottoms[index] = item->is_box == 3 ? baseline : top + height;
            }
        }
        if (layout->hit_testing && !layout->found && item->node == layout->find_node) {
            layout->found = 1;
            layout->found_box[0] = x;
            layout->found_box[1] = item->is_box == 2 || item->is_box >= 5 ? baseline - item->ascent : top;
            layout->found_box[2] = item->width;
            layout->found_box[3] = item->is_box == 2 || item->is_box >= 5 ? item->ascent + item->descent : height;
        }
        if (layout->all_boxes && item->node < layout->document->node_count && !layout->all_found[item->node]) {
            float *box = layout->all_boxes + (size_t)item->node * 4;
            layout->all_found[item->node] = 1;
            box[0] = x;
            box[1] = item->is_box == 2 || item->is_box >= 5 ? baseline - item->ascent : top;
            box[2] = item->width;
            box[3] = item->is_box == 2 || item->is_box >= 5 ? item->ascent + item->descent : height;
        }
    }
    note_width(layout, layout->line_left + layout->line_x + shift);
    layout->cursor_y = top + height;
    layout->line_item_count = 0;
    layout->line_text_length = 0;
    layout->line_x = 0;
    end_line_shortening(layout);
    if (layout->float_count > layout->float_base)
        place_deferred_floats(layout);
}

static int store_line_text(Layout *layout, const char *text, size_t length)
{
    // An empty control stores nothing, possibly before line_text exists at all.
    if (length == 0)
        return 1;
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
                 last->color == style->color && last->link == style->link && last->line_height == style->line_height &&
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
    item->line_height = style->line_height;
    layout->line_x += space_before + width;
}

static void place_word(Layout *layout, const Style *style, const char *word, size_t length)
{
    // text-transform: ASCII letters only (Turkish i/I casing and other scripts are left as
    // they are). The copy is per word and on the stack; longer words go untransformed.
    char transformed[256];
    if (style->transform != TRANSFORM_NONE && length < sizeof transformed) {
        for (size_t index = 0; index < length; index++) {
            char character = word[index];
            int upper = style->transform == TRANSFORM_UPPERCASE || (style->transform == TRANSFORM_CAPITALIZE && index == 0);
            if (upper && character >= 'a' && character <= 'z')
                character = (char)(character - 32);
            else if (style->transform == TRANSFORM_LOWERCASE && character >= 'A' && character <= 'Z')
                character = (char)(character + 32);
            transformed[index] = character;
        }
        word = transformed;
    }
    float width = measure(layout, style->flags, style->font_size, word, length);
    if (layout->line_item_count > 0) {
        float space = layout->pending_space ? layout->pending_space_width : 0;
        if (layout->line_x + space + width <= layout->line_width || style->nowrap) {
            add_text(layout, style, word, length, width, space);
            layout->pending_space = 0;
            return;
        }
        finish_line(layout);
    }
    layout->pending_space = 0;
    begin_line(layout, width);
    if (width <= layout->line_width || style->nowrap || layout->min_content) {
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
        layout->cursor_y += size * normal_line_ratio(style->flags);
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
            if (layout->line_item_count == 0)
                begin_line(layout, width);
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

static int is_punctuation(uint32_t code_point)
{
    uint32_t low = 0;
    uint32_t high = sizeof PUNCTUATION_RANGES / sizeof PUNCTUATION_RANGES[0];
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (code_point < PUNCTUATION_RANGES[middle][0])
            high = middle;
        else if (code_point > PUNCTUATION_RANGES[middle][1])
            low = middle + 1;
        else
            return 1;
    }
    return 0;
}

// The first text of a block whose ::first-letter is waiting: punctuation, one letter and
// the punctuation right after it go out in the pseudo's style, the rest of that word in the
// text's own. Leading white space stays ordinary (it collapses anyway). Anything else on the
// line first (an image, an inline-block) means there is no first letter. Returns how many
// bytes it placed (0: none); feed_text goes on from there. Out of line: feed_text is hot.
__attribute__((noinline)) static size_t feed_first_letter(Layout *layout, const Style *style, const char *text, size_t length)
{
    if (layout->line_item_count > 0) {
        layout->first_letter_block = NODE_NONE;
        return 0;
    }
    size_t start = 0;
    while (start < length && is_collapsible_space(text[start]))
        start++;
    if (start == length)
        return 0;  // white space only: the letter is still to come
    size_t end = start;
    int letter = 0;
    while (end < length) {
        uint32_t code_point;
        size_t step = decode_utf8((const unsigned char *)text + end, length - end, &code_point);
        if (step == 0)
            break;
        if (is_punctuation(code_point)) {
            end += step;
            continue;
        }
        if (letter || is_collapsible_space(text[end]))
            break;
        letter = 1;
        end += step;
    }
    layout->first_letter_block = NODE_NONE;
    if (!letter)
        return 0;  // punctuation alone is not a first letter
    Style letter_style = layout->first_letter_style;
    letter_style.link = style->link;
    letter_style.element = style->element;
    // The letter and the rest of its word are one word: no break between them.
    float width = measure(layout, letter_style.flags, letter_style.font_size, text + start, end - start);
    begin_line(layout, width);
    add_text(layout, &letter_style, text + start, end - start, width, 0);
    if (end < length && !is_collapsible_space(text[end])) {
        size_t word_end = end;
        while (word_end < length && !is_collapsible_space(text[word_end]))
            word_end++;
        float rest = measure(layout, style->flags, style->font_size, text + end, word_end - end);
        add_text(layout, style, text + end, word_end - end, rest, 0);
        end = word_end;
    }
    return end;
}

static uint8_t line_break_class(uint32_t code_point)
{
    if (code_point < 0x800)
        return LINE_BREAK_LOW[code_point];
    if (code_point >= 0x2000 && code_point < 0x2100)
        return LINE_BREAK_PUNCTUATION[code_point - 0x2000];
    if (code_point >= 0x4E00 && code_point <= 0x9FFF)
        return LB_ID;  // CJK Unified Ideographs, the bulk of Chinese and Japanese text
    uint32_t low = 0;
    uint32_t high = sizeof LINE_BREAK_RANGES / sizeof LINE_BREAK_RANGES[0];
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (code_point < LINE_BREAK_RANGES[middle].first)
            high = middle;
        else if (code_point > LINE_BREAK_RANGES[middle].last)
            low = middle + 1;
        else
            return (uint8_t)LINE_BREAK_RANGES[middle].kind;
    }
    return LB_OTHER;
}

static int is_ideographic_class(uint8_t kind, uint8_t line_break)
{
    return kind == LB_ID || kind == LB_EB || kind == LB_EM || kind == LB_H2 || kind == LB_H3 || kind == LB_JL || kind == LB_JV ||
           kind == LB_JT || (kind == LB_CJ && line_break != LINE_BREAK_STRICT);
}

// May a line break between a character of class before and one of class after (no space
// between them)? A subset of UAX #14 (rules 9-31) with CSS's word-break and line-break:
// break around ideographs, never before closing punctuation, small kana under strict, or
// a hyphen, never after opening punctuation, and after a hyphen unless a number follows.
static int break_between(uint8_t before, uint8_t after, uint8_t word_break, uint8_t line_break)
{
    if (after == LB_CM || after == LB_ZWJ)
        return 0;
    if (line_break == LINE_BREAK_ANYWHERE)
        return 1;
    if (before == LB_ZW)
        return 1;
    if (after == LB_WJ || after == LB_GL || before == LB_WJ || before == LB_GL || before == LB_ZWJ)
        return 0;
    if (after == LB_CL || after == LB_CP || after == LB_EX || after == LB_IS || after == LB_SY || after == LB_NS || after == LB_IN)
        return 0;
    if (after == LB_CJ && line_break == LINE_BREAK_STRICT)
        return 0;
    if (before == LB_OP || before == LB_BB || after == LB_BA || after == LB_HY || before == LB_QU || after == LB_QU)
        return 0;
    if (before == LB_HY || before == LB_BA)
        return after != LB_NU;
    int ideographic_before = is_ideographic_class(before, line_break);
    int ideographic_after = is_ideographic_class(after, line_break);
    if (before == LB_PR && ideographic_after)
        return 0;
    if (ideographic_before && after == LB_PO)
        return 0;
    if (word_break == WORD_BREAK_KEEP_ALL)
        return 0;
    if (ideographic_before || ideographic_after)
        return 1;
    return word_break == WORD_BREAK_BREAK_ALL;
}

// A run of non-space text as the pieces a line may break between: each piece goes on the
// current line if it fits, else starts the next. feed_text sends plain ASCII words without
// a hyphen straight to place_word: they are one piece. Out of line: feed_text is hot.
__attribute__((noinline)) static void place_run(Layout *layout, const Style *style, const char *text, size_t length)
{
    size_t start = 0;
    size_t position = 0;
    uint8_t before = LB_OTHER;
    int have_before = 0;
    while (position < length) {
        uint32_t code_point;
        size_t step = decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        if (step == 0)
            step = 1;
        uint8_t kind = line_break_class(code_point);
        if (have_before && break_between(before, kind, style->word_break, style->line_break)) {
            place_word(layout, style, text + start, position - start);
            start = position;
        }
        // A combining mark takes its base's class (UAX 14 rule 9).
        if (!(kind == LB_CM || kind == LB_ZWJ) || !have_before) {
            before = kind;
            have_before = 1;
        }
        position += step;
    }
    if (position > start)
        place_word(layout, style, text + start, position - start);
}

static void feed_text(Layout *layout, const Style *style, const char *text, size_t length)
{
    if (layout->first_letter_block != NODE_NONE && !style->preformatted) {
        size_t placed = feed_first_letter(layout, style, text, length);
        text += placed;
        length -= placed;
    }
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
        // Found while looking for the word's end: whether it may hold a break (non-ASCII or
        // a hyphen). Most words cannot, and go straight to place_word.
        size_t end = position;
        unsigned int breakable = 0;
        while (end < length && !is_collapsible_space(text[end])) {
            unsigned char character = (unsigned char)text[end];
            breakable |= (character >= 0x80) | (character == '-');
            end++;
        }
        if (breakable || style->word_break != WORD_BREAK_NORMAL || style->line_break == LINE_BREAK_ANYWHERE)
            place_run(layout, style, text + position, end - position);
        else
            place_word(layout, style, text + position, end - position);
        position = end;
    }
}

// An inline box with a label: <img> as its alt text, form controls as their value.
static size_t fit_forward(const Layout *layout, float size, const char *text, size_t start, size_t length, float width);

static void add_box(Layout *layout, const Style *style, const char *label, size_t length, uint32_t link)
{
    Style box_style = *style;
    box_style.color = BOX_TEXT_COLOR;
    box_style.flags &= ~(uint32_t)TEXT_UNDERLINE;
    float width = measure(layout, box_style.flags, box_style.font_size, label, length) + 2 * BOX_PADDING;
    if (width > layout->line_width) {
        // A long alt text is cut to the line: one box never makes the page wider.
        length = fit_forward(layout, box_style.font_size, label, 0, length, layout->line_width - 2 * BOX_PADDING);
        width = measure(layout, box_style.flags, box_style.font_size, label, length) + 2 * BOX_PADDING;
    }
    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + width > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        begin_line(layout, width);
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

// ---- form controls ------------------------------------------------------------------------

// Bytes of text from start that fit in width (at least one code point when start < length,
// so a narrow box still shows something and the loop always advances).
static size_t fit_forward(const Layout *layout, float size, const char *text, size_t start, size_t length, float width)
{
    size_t end = start;
    float used = 0;
    while (end < length) {
        uint32_t code_point;
        size_t step = decode_utf8((const unsigned char *)text + end, length - end, &code_point);
        float advance = measure(layout, 0, size, text + end, step);
        if (end > start && used + advance > width)
            break;
        used += advance;
        end += step;
    }
    return end;
}

// Start of the longest run ending at end that fits in width (the view of a focused field
// whose caret sits past the box's right edge: the caret stays visible).
static size_t fit_backward(const Layout *layout, float size, const char *text, size_t end, float width)
{
    size_t start = end;
    float used = 0;
    while (start > 0) {
        size_t previous = start - 1;
        while (previous > 0 && ((unsigned char)text[previous] & 0xC0) == 0x80)
            previous--;
        float advance = measure(layout, 0, size, text + previous, start - previous);
        if (used + advance > width)
            break;
        used += advance;
        start = previous;
    }
    return start;
}

static size_t code_point_count(const char *text, size_t length)
{
    size_t count = 0;
    size_t position = 0;
    while (position < length) {
        uint32_t code_point;
        position += decode_utf8((const unsigned char *)text + position, length - position, &code_point);
        count++;
    }
    return count;
}

// A positive integer attribute (size, cols, rows), or fallback.
static uint32_t positive_attribute(const Document *document, uint32_t node, const char *name, uint32_t fallback, uint32_t maximum)
{
    size_t length;
    const char *value = document_attribute(document, node, name, &length);
    if (!value || length == 0 || length > 6)
        return fallback;
    uint32_t number = 0;
    for (size_t index = 0; index < length; index++) {
        if (value[index] < '0' || value[index] > '9')
            return fallback;
        number = number * 10 + (uint32_t)(value[index] - '0');
    }
    if (number == 0)
        return fallback;
    return number > maximum ? maximum : number;
}

static float resolve_length(const Length *length, float containing);
static int definite_length(const Length *length, float containing);

static void draw_control(Layout *layout, const LineItem *item, float x, float baseline, const char *text)
{
    const Document *document = layout->document;
    FormKind kind = form_kind(document, item->node);
    float top = baseline - item->ascent;
    float height = item->ascent + item->descent;
    int focused = document->focused == item->node;
    uint32_t border = focused ? CONTROL_FOCUS_COLOR : CONTROL_BORDER_COLOR;
    float line_height = item->font_size * LINE_HEIGHT;
    if (kind == FORM_KIND_CHECKBOX || kind == FORM_KIND_RADIO) {
        const ComputedStyle *check_style = style_of(document, item->node);
        if (check_style && check_style->appearance_none) {
            // No native look: what the page drew for it (here only a background) is all.
            if ((check_style->background_color >> 24) != 0)
                emit_rect(layout, x, top, item->width, height, check_style->background_color, RECT_FILL);
            return;
        }
        float box_x = x + 3;
        float box_y = baseline - CHECK_SIZE;
        float side = CHECK_SIZE;
        if (item->descent == 0) {
            // A CSS-sized box (add_control): the native look scaled into it, as Chrome does.
            side = item->width < height ? item->width : height;
            box_x = x;
            box_y = top;
        }
        // checked travels in the item's flags field (TEXT_* bits are unused for these).
        int checked = item->flags != 0;
        uint32_t shape = kind == FORM_KIND_RADIO ? RECT_OVAL : RECT_ROUND;
        if (kind == FORM_KIND_CHECKBOX && checked) {
            emit_rect(layout, box_x, box_y, side, side, CONTROL_FOCUS_COLOR, RECT_FILL | shape);
            float mark_size = 12 * side / CHECK_SIZE;
            emit_text(layout, box_x + 1.5f * side / CHECK_SIZE, box_y + side - 2 * side / CHECK_SIZE, mark_size, TEXT_BOLD, CHECK_MARK_COLOR,
                      "\xE2\x9C\x93", 3);
        } else {
            emit_rect(layout, box_x, box_y, side, side, checked || focused ? CONTROL_FOCUS_COLOR : CONTROL_BORDER_COLOR, RECT_OUTLINE | shape);
            if (checked && side > 6)
                emit_rect(layout, box_x + 3 * side / CHECK_SIZE, box_y + 3 * side / CHECK_SIZE, side - 6 * side / CHECK_SIZE,
                          side - 6 * side / CHECK_SIZE, CONTROL_FOCUS_COLOR, RECT_FILL | shape);
        }
        return;
    }
    int is_button = kind == FORM_KIND_SUBMIT || kind == FORM_KIND_RESET || kind == FORM_KIND_BUTTON || kind == FORM_KIND_UNSUPPORTED;
    // A control the page gave a background is drawn the page's way: its fill, radius, border
    // (if it has one) and text color. The UA sheet sets none of these on controls, so a
    // background here is always the author's. Without one, the platform-ish default look.
    const ComputedStyle *computed = style_of(document, item->node);
    int authored = computed && (computed->background_color >> 24) != 0;
    uint32_t text_color = item->color;
    if (authored) {
        uint32_t radius = computed->border_radius > 0 ? (uint32_t)(computed->border_radius * 4 + 0.5f) : 0;
        if (radius > 0xFFFFFF)
            radius = 0xFFFFFF;
        emit_rect(layout, x, top, item->width, height, computed->background_color, RECT_FILL | (radius ? RECT_ROUND | radius << 8 : 0));
        if (computed->border_width[SIDE_TOP] > 0 || computed->border_width[SIDE_LEFT] > 0 || focused)
            emit_rect(layout, x, top, item->width, height, focused ? CONTROL_FOCUS_COLOR : computed->border_color[SIDE_TOP],
                      RECT_OUTLINE | (radius ? RECT_ROUND | radius << 8 : 0));
        if (item->color == TEXT_COLOR)
            text_color = computed->color;
    } else {
        emit_rect(layout, x, top, item->width, height, is_button ? BUTTON_FILL_COLOR : CONTROL_FILL_COLOR, RECT_FILL | RECT_ROUND);
        emit_rect(layout, x, top, item->width, height, border, RECT_OUTLINE | RECT_ROUND);
    }
    float text_x = x + item->text_inset;
    float text_width = item->width - 2 * item->text_inset;
    if (is_button) {
        // A button's label is centered in whatever width the box got.
        float label_width = measure(layout, 0, item->font_size, text, item->text_length);
        if (label_width < text_width)
            text_x = x + (item->width - label_width) / 2;
    }
    if (kind == FORM_KIND_TEXTAREA) {
        // One display line per '\n' line, each cut to the box; rows bound how many show.
        uint32_t rows = (uint32_t)((height - 2 * CONTROL_PADDING) / line_height + 0.5f);
        size_t start = 0;
        uint32_t line = 0;
        while (start <= item->text_length && line < rows) {
            size_t end = start;
            while (end < item->text_length && text[end] != '\n')
                end++;
            size_t shown = fit_forward(layout, item->font_size, text, start, end, text_width);
            emit_text(layout, text_x, baseline + line * line_height, item->font_size, 0, item->color, text + start, shown - start);
            if (end >= item->text_length)
                break;
            start = end + 1;
            line++;
        }
    } else {
        emit_text(layout, text_x, baseline, item->font_size, 0, text_color, text, item->text_length);
    }
    if (kind == FORM_KIND_SELECT) {
        float arrow_size = item->font_size;
        emit_text(layout, x + item->width - CONTROL_PADDING - measure(layout, 0, arrow_size, "\xE2\x96\xBE", 3), baseline, arrow_size, 0,
                  TEXT_COLOR, "\xE2\x96\xBE", 3);
    }
    if (focused && item->caret_x >= 0) {
        // On the text's line, measured from the baseline the text is drawn on: add_control centers
        // that line in a box the page made taller (a 44 px search box), so top + padding is not it.
        float caret_top = baseline - item->font_size * ASCENT + item->caret_line * line_height;
        emit_rect(layout, text_x + item->caret_x, caret_top, 1.5f, line_height, TEXT_COLOR, RECT_FILL);
    }
    if (focused && item->composition_x1 > item->composition_x0) {
        float underline_y = baseline + item->caret_line * line_height + 2;
        emit_rect(layout, text_x + item->composition_x0, underline_y, item->composition_x1 - item->composition_x0, 1, TEXT_COLOR,
                  RECT_FILL);
    }
}

// A form control as one inline box: its value (masked for passwords), placeholder, label or
// selected option, sized from size/cols/rows the way a browser sizes them.
static void add_control(Layout *layout, uint32_t node, const Style *style)
{
    // form_value only writes the page's own form scratch buffer; layout changes nothing
    // a page can observe.
    Document *document = (Document *)layout->document;
    FormKind kind = form_kind(document, node);
    if (kind == FORM_KIND_HIDDEN || kind == FORM_KIND_NONE || kind == FORM_KIND_OPTION)
        return;
    float size = style->font_size * CONTROL_FONT_SCALE;
    float average = measure(layout, 0, size, "0", 1);
    uint32_t color = form_disabled(document, node) ? DISABLED_TEXT_COLOR : TEXT_COLOR;
    int focused = document->focused == node;
    // What the box shows lives in a frame buffer until store_line_text copies it.
    char *shown = NULL;
    size_t shown_length = 0;
    float width;
    float inset = CONTROL_PADDING;
    float ascent = size * ASCENT + CONTROL_PADDING;
    float descent = size * DESCENT + CONTROL_PADDING;
    float caret_x = -1;
    uint32_t caret_line = 0;
    float composition_x0 = 0;
    float composition_x1 = 0;
    uint32_t item_flags = 0;
    const FormControl *control = NULL;
    if (node < document->node_controls_capacity && document->node_controls[node])
        control = &document->controls[document->node_controls[node] - 1];

    if (kind == FORM_KIND_CHECKBOX || kind == FORM_KIND_RADIO) {
        width = CHECK_SIZE + 7;
        ascent = CHECK_SIZE + 2;
        descent = 3;
        item_flags = (uint32_t)form_checked(document, node);
        // The page's width/height replace the native box's (margins included in the 13 px
        // box's 7 px of room; a sized one sits on the baseline with none).
        const ComputedStyle *check_style = style_of(document, node);
        if (check_style && check_style->width.kind == LENGTH_FIXED && check_style->width.percent == 0 && check_style->height.kind == LENGTH_FIXED &&
            check_style->height.percent == 0) {
            width = check_style->width.px;
            ascent = check_style->height.px;
            descent = 0;
        }
    } else if (kind == FORM_KIND_SUBMIT || kind == FORM_KIND_RESET || kind == FORM_KIND_BUTTON || kind == FORM_KIND_UNSUPPORTED) {
        size_t label_length = 0;
        const char *label = NULL;
        char *owned = NULL;
        if (document->nodes[node].tag == TAG_BUTTON) {
            owned = form_option_label(document, node, &label_length);  // collapsed text content
            label = owned;
        } else if (kind == FORM_KIND_UNSUPPORTED) {
            label = document_attribute(document, node, "type", &label_length);
        } else {
            label = document_attribute(document, node, "value", &label_length);
            if (!label) {
                label = kind == FORM_KIND_SUBMIT ? "Submit" : kind == FORM_KIND_RESET ? "Reset" : "";
                label_length = strlen(label);
            }
        }
        shown = arena_alloc(layout->frame, label_length + 1);
        if (shown && label_length)
            memcpy(shown, label, label_length);
        shown_length = shown ? label_length : 0;
        if (owned)
            document_release(document, owned);
        inset = BUTTON_PADDING;
        width = measure(layout, 0, size, shown, shown_length) + 2 * inset;
        // The UA sheet gives buttons no padding, so any is the page's: it is the inset.
        const ComputedStyle *button_style = style_of(document, node);
        if (button_style) {
            float padding_left = resolve_length(&button_style->padding[SIDE_LEFT], layout->line_width);
            float padding_right = resolve_length(&button_style->padding[SIDE_RIGHT], layout->line_width);
            if (padding_left > 0 || padding_right > 0) {
                inset = padding_left;
                width = measure(layout, 0, size, shown, shown_length) + padding_left + padding_right;
            }
        }
    } else if (kind == FORM_KIND_SELECT) {
        float widest = 0;
        uint32_t count = form_select_option_count(document, node);
        int32_t selected = form_select_index(document, node);
        for (uint32_t index = 0; index < count; index++) {
            size_t label_length;
            char *label = form_option_label(document, form_select_option(document, node, (int32_t)index), &label_length);
            if (!label)
                continue;
            float label_width = measure(layout, 0, size, label, label_length);
            if (label_width > widest)
                widest = label_width;
            if ((int32_t)index == selected && !shown) {
                shown = arena_alloc(layout->frame, label_length + 1);
                if (shown && label_length)
                    memcpy(shown, label, label_length);
                shown_length = shown ? label_length : 0;
            }
            document_release(document, label);
        }
        width = widest + measure(layout, 0, size, "\xE2\x96\xBE", 3) + 3 * CONTROL_PADDING;
    } else {
        // Text-like: text/search/email/url/number, password, textarea.
        int textarea = kind == FORM_KIND_TEXTAREA;
        uint32_t columns = positive_attribute(document, node, textarea ? "cols" : "size", 20, 1000);
        width = (float)columns * average + 2 * inset;
        if (textarea) {
            uint32_t rows = positive_attribute(document, node, "rows", 2, 200);
            descent += (float)(rows - 1) * size * LINE_HEIGHT;
        }
        size_t value_length;
        const char *value = form_value(document, node, &value_length);
        uint32_t caret = control && focused ? control->caret : (uint32_t)value_length;
        uint32_t composition_start = control && focused ? control->composition_start : 0;
        uint32_t composition_end = control && focused ? control->composition_end : 0;
        if (caret > value_length)
            caret = (uint32_t)value_length;
        if (composition_end > value_length)
            composition_end = (uint32_t)value_length;
        if (composition_start > composition_end)
            composition_start = composition_end;
        if (value_length == 0) {
            size_t placeholder_length;
            const char *placeholder = document_attribute(document, node, "placeholder", &placeholder_length);
            if (placeholder && placeholder_length) {
                shown = arena_alloc(layout->frame, placeholder_length);
                if (shown) {
                    memcpy(shown, placeholder, placeholder_length);
                    shown_length = placeholder_length;
                }
                color = PLACEHOLDER_COLOR;
            }
            caret_x = 0;
        } else if (kind == FORM_KIND_PASSWORD) {
            // One bullet per code point; the caret and composition map by code point.
            size_t count = code_point_count(value, value_length);
            shown = arena_alloc(layout->frame, count * 3 + 1);
            if (shown) {
                for (size_t index = 0; index < count; index++)
                    memcpy(shown + index * 3, "\xE2\x80\xA2", 3);
                shown_length = count * 3;
            }
            float bullet = measure(layout, 0, size, "\xE2\x80\xA2", 3);
            caret_x = bullet * (float)code_point_count(value, caret);
            composition_x0 = bullet * (float)code_point_count(value, composition_start);
            composition_x1 = bullet * (float)code_point_count(value, composition_end);
        } else if (textarea) {
            shown = arena_alloc(layout->frame, value_length);
            if (shown) {
                memcpy(shown, value, value_length);
                shown_length = value_length;
            }
            size_t line_start = 0;
            for (size_t index = 0; index < caret; index++) {
                if (value[index] == '\n') {
                    caret_line++;
                    line_start = index + 1;
                }
            }
            caret_x = measure(layout, 0, size, value + line_start, caret - line_start);
            if (composition_start >= line_start) {
                composition_x0 = measure(layout, 0, size, value + line_start, composition_start - line_start);
                composition_x1 = measure(layout, 0, size, value + line_start, composition_end - line_start);
            }
        } else {
            // Single line: the part that fits, keeping the caret in view when focused.
            if (width > layout->line_width)
                width = layout->line_width;
            float inner = width - 2 * inset;
            size_t start = 0;
            if (focused && measure(layout, 0, size, value, caret) > inner)
                start = fit_backward(layout, size, value, caret, inner);
            size_t end = fit_forward(layout, size, value, start, value_length, inner);
            shown = arena_alloc(layout->frame, end - start + 1);
            if (shown) {
                memcpy(shown, value + start, end - start);
                shown_length = end - start;
            }
            caret_x = caret >= start ? measure(layout, 0, size, value + start, caret - start) : 0;
            if (composition_end > composition_start && composition_start >= start) {
                composition_x0 = measure(layout, 0, size, value + start, composition_start - start);
                composition_x1 = measure(layout, 0, size, value + start, (composition_end < end ? composition_end : end) - start);
            }
        }
    }
    // The page's own sizes win over the intrinsic ones (an input at width: 100%, a button a
    // flex container stretched). The box drawn is the border box.
    const ComputedStyle *computed = style_of(document, node);
    if (computed && kind != FORM_KIND_CHECKBOX && kind != FORM_KIND_RADIO) {
        float containing = layout->line_width;
        float padding_border = computed->border_width[SIDE_LEFT] + computed->border_width[SIDE_RIGHT] +
                               resolve_length(&computed->padding[SIDE_LEFT], containing) + resolve_length(&computed->padding[SIDE_RIGHT], containing);
        if (layout->forced_node == node) {
            width = layout->forced_width + padding_border;
            layout->forced_node = NODE_NONE;
        } else if (definite_length(&computed->width, containing)) {
            float set = resolve_length(&computed->width, containing);
            width = computed->border_box ? set : set + padding_border;
        }
        if (computed->height.kind == LENGTH_FIXED && computed->height.percent == 0 && kind != FORM_KIND_TEXTAREA) {
            float padding_border_height = computed->border_width[SIDE_TOP] + computed->border_width[SIDE_BOTTOM] +
                                          resolve_length(&computed->padding[SIDE_TOP], containing) +
                                          resolve_length(&computed->padding[SIDE_BOTTOM], containing);
            float total = computed->border_box ? computed->height.px : computed->height.px + padding_border_height;
            float line = size * LINE_HEIGHT;
            if (total > line) {
                // The text line stays centered in the box, as a browser draws a tall field.
                ascent = (total - line) / 2 + size * ASCENT;
                descent = total - ascent;
            }
        }
        if (width < 2 * inset)
            width = 2 * inset;
    }
    if (width > layout->line_width)
        width = layout->line_width;

    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + width > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        begin_line(layout, width);
    size_t offset = layout->line_text_length;
    int stored = store_line_text(layout, shown ? shown : "", shown_length);
    if (shown)
        arena_release(layout->frame, shown);
    if (!stored)
        return;
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    item->is_box = 2;
    item->x = layout->line_x + space;
    item->width = width;
    item->font_size = size;
    item->flags = item_flags;
    item->color = color;
    item->link = style->link;
    item->node = node;
    item->text_offset = offset;
    item->text_length = shown_length;
    item->ascent = ascent;
    item->descent = descent;
    item->text_inset = inset;
    item->caret_x = caret_x;
    item->caret_line = caret_line;
    item->composition_x0 = composition_x0;
    item->composition_x1 = composition_x1;
    layout->line_x += space + width;
}

// An image as one inline box sitting on the baseline (the CSS default for img).
static void add_image(Layout *layout, const Style *style, uint32_t node, float width, float height)
{
    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + width > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        begin_line(layout, width);
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    item->is_box = 3;
    item->x = layout->line_x + space;
    item->width = width;
    item->font_size = style->font_size;
    item->flags = 0;
    item->color = 0;
    item->link = style->link;
    item->node = node;
    item->text_offset = layout->line_text_length;
    item->text_length = 0;
    item->ascent = height;
    item->descent = 0;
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
    case TAG_TRACK: case TAG_AREA: case TAG_RP: case TAG_OBJECT: case TAG_EMBED:
    case TAG_CANVAS: case TAG_DIALOG: case TAG_FRAMESET: case TAG_COL:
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

// Text style for an element's content from its computed style. The link (for tap boxes)
// is still the nearest <a href>; its color and underline now come from the stylesheet.
static Style style_from_computed(const Layout *layout, uint32_t node, TagId tag, const Style *parent, const ComputedStyle *computed)
{
    Style style = *parent;
    style.font_size = computed->font_size;
    style.flags = 0;
    if (computed->font_weight >= 600)
        style.flags |= TEXT_BOLD;
    if (computed->italic)
        style.flags |= TEXT_ITALIC;
    if (computed->family == FAMILY_MONOSPACE)
        style.flags |= TEXT_MONOSPACE;
    if (computed->family == FAMILY_AHEM)
        style.flags |= TEXT_AHEM;
    if (computed->decoration & DECORATION_UNDERLINE)
        style.flags |= TEXT_UNDERLINE;
    if (computed->decoration & DECORATION_LINE_THROUGH)
        style.flags |= TEXT_STRIKE;
    // visibility: hidden keeps the space, draws nothing: a transparent color is skipped
    // by emit_text.
    style.color = computed->visible ? computed->color : 0;
    style.preformatted = computed->white_space == WHITE_SPACE_PRE || computed->white_space == WHITE_SPACE_PRE_WRAP;
    style.nowrap = computed->white_space == WHITE_SPACE_NOWRAP || computed->white_space == WHITE_SPACE_PRE;
    style.line_height = computed->line_height;
    style.transform = computed->text_transform;
    style.word_break = computed->word_break;
    style.line_break = computed->line_break;
    if (tag == TAG_A && node != NODE_NONE && document_has_attribute(layout->document, node, "href"))
        style.link = node;
    // Nothing hidden is tappable (a visible child of a hidden link loses its link too).
    if (!computed->visible)
        style.link = NODE_NONE;
    return style;
}

static void layout_node(Layout *layout, uint32_t node, const Style *parent_style, ListState *list);
static void layout_element(Layout *layout, uint32_t node, const ComputedStyle *computed, const Style *parent_style, ListState *list);
static int is_atomic(const Document *document, uint32_t node, TagId tag);

static int is_table_part(uint8_t display);
static int is_blank_text(const Document *document, uint32_t node);
static int is_table_box(uint8_t display);
static void layout_anonymous_table(Layout *layout, uint32_t parent, uint32_t first, uint32_t end, const Style *style);
static void add_anonymous_table_atom(Layout *layout, uint32_t parent, uint32_t first, uint32_t end, const Style *style);

// A table part met outside a table, with the parts next to it: the run [child, end) an
// anonymous table wraps (CSS 2.1 17.2.1 rule 3). Whitespace between parts belongs to the
// run; whitespace after the last part does not.
static uint32_t table_part_run_end(const Document *document, uint32_t child)
{
    uint32_t end = document->nodes[child].next_sibling;
    uint32_t scan = end;
    while (scan != NODE_NONE) {
        const Node *current = &document->nodes[scan];
        if (current->kind == NODE_ELEMENT) {
            const ComputedStyle *computed = style_of(document, scan);
            if (computed && computed->display == STYLE_DISPLAY_NONE) {
                scan = current->next_sibling;
                continue;
            }
            if (!computed || !is_table_part(computed->display) || computed->float_side || computed->position == POSITION_ABSOLUTE ||
                computed->position == POSITION_FIXED || is_atomic(document, scan, (TagId)current->tag))
                break;
            end = current->next_sibling;
        } else if (current->kind == NODE_TEXT && !is_blank_text(document, scan)) {
            break;
        }
        scan = current->next_sibling;
    }
    return end;
}

static void layout_children(Layout *layout, uint32_t node, const Style *style, ListState *list)
{
    const Document *document = layout->document;
    uint32_t child = document_composed_first_child(document, node);
    while (child != NODE_NONE) {
        if (document->nodes[child].kind != NODE_ELEMENT) {
            layout_node(layout, child, style, list);
            child = document->nodes[child].next_sibling;
            continue;
        }
        const ComputedStyle *computed = style_of(document, child);
        // The parent's style only when a table part turns up (rare): this loop runs for every
        // element of the page. Inside a table, row or group laid out as a block, parts come as
        // they are.
        const ComputedStyle *parent = NULL;
        if (computed && is_table_part(computed->display) && !computed->float_side && computed->position != POSITION_ABSOLUTE &&
            computed->position != POSITION_FIXED && !is_atomic(document, child, (TagId)document->nodes[child].tag) &&
            !((parent = node < document->node_count && document->nodes[node].kind == NODE_ELEMENT ? style_of(document, node) : NULL) &&
              (is_table_box(parent->display) || is_table_part(parent->display)))) {
            uint32_t end = table_part_run_end(document, child);
            if (parent && (parent->display == STYLE_DISPLAY_INLINE))
                add_anonymous_table_atom(layout, node, child, end, style);
            else
                layout_anonymous_table(layout, node, child, end, style);
            child = end;
            continue;
        }
        layout_element(layout, child, computed, style, list);
        child = document->nodes[child].next_sibling;
    }
}

// ---- counters and generated content (CSS 2.1 12.4, 12.2) ------------------------------

static void roman(int32_t value, int upper, char *output, size_t size);
static void list_marker(uint8_t type, int32_t counter, char *output, size_t size);

typedef struct GeneratedText {
    uint32_t key;  // node * 2 + after
    const char *text;
    uint32_t length;
} GeneratedText;

typedef struct CounterInstance {
    const char *name;
    uint32_t name_length;
    int32_t value;
    uint32_t owner;  // dies when the walk leaves this element (the parent of the one that made it)
} CounterInstance;

typedef struct CounterWalk {
    Arena *frame;
    const Document *document;
    CounterInstance *counters;
    uint32_t count;
    uint32_t capacity;
    GeneratedText *texts;
    uint32_t text_count;
    uint32_t text_capacity;
    int quote_depth;
    uint32_t pseudo_cursor;  // style_pseudo_walk's
    char *buffer;  // the text being built
    size_t buffer_length;
    size_t buffer_capacity;
} CounterWalk;

static int walk_append(CounterWalk *walk, const char *bytes, size_t length)
{
    if (walk->buffer_length + length > walk->buffer_capacity) {
        size_t capacity = walk->buffer_capacity ? walk->buffer_capacity * 2 : 256;
        while (capacity < walk->buffer_length + length)
            capacity *= 2;
        char *grown = arena_resize(walk->frame, walk->buffer, capacity);
        if (!grown)
            return 0;
        walk->buffer = grown;
        walk->buffer_capacity = capacity;
    }
    memcpy(walk->buffer + walk->buffer_length, bytes, length);
    walk->buffer_length += length;
    return 1;
}

static CounterInstance *innermost_counter(CounterWalk *walk, const char *name, size_t length)
{
    for (uint32_t index = walk->count; index > 0; index--) {
        CounterInstance *instance = &walk->counters[index - 1];
        if (instance->name_length == length && memcmp(instance->name, name, length) == 0)
            return instance;
    }
    return NULL;
}

static CounterInstance *new_counter(CounterWalk *walk, const char *name, size_t length, int32_t value, uint32_t owner)
{
    if (walk->count == walk->capacity) {
        uint32_t capacity = walk->capacity ? walk->capacity * 2 : 16;
        CounterInstance *grown = arena_resize(walk->frame, walk->counters, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        walk->counters = grown;
        walk->capacity = capacity;
    }
    CounterInstance *instance = &walk->counters[walk->count++];
    instance->name = name;
    instance->name_length = (uint32_t)length;
    instance->value = value;
    instance->owner = owner;
    return instance;
}

// "name [int] name [int] ..." with each name's default number: kind 0 reset, 1 increment, 2 set.
static void apply_counter_list(CounterWalk *walk, const char *text, int kind, uint32_t owner)
{
    if (!text)
        return;
    size_t length = strlen(text);
    size_t position = 0;
    while (position < length) {
        while (position < length && is_collapsible_space(text[position]))
            position++;
        size_t start = position;
        while (position < length && !is_collapsible_space(text[position]))
            position++;
        if (position == start)
            break;
        const char *name = text + start;
        size_t name_length = position - start;
        int32_t number = kind == 1 ? 1 : 0;
        size_t look = position;
        while (look < length && is_collapsible_space(text[look]))
            look++;
        if (look < length && (text[look] == '-' || text[look] == '+' || (text[look] >= '0' && text[look] <= '9'))) {
            char *end;
            long parsed = strtol(text + look, &end, 10);
            if (end > text + look) {
                number = (int32_t)parsed;
                position = (size_t)(end - text);
            }
        }
        if ((name[0] >= '0' && name[0] <= '9') || name[0] == '-')
            continue;  // a stray number
        CounterInstance *instance = kind == 0 ? NULL : innermost_counter(walk, name, name_length);
        if (kind == 0 || !instance)
            instance = new_counter(walk, name, name_length, 0, owner);
        if (!instance)
            return;
        if (kind == 1)
            instance->value += number;
        else
            instance->value = number;
    }
}

static void format_counter(int32_t value, const char *style, size_t style_length, char *output, size_t size)
{
    uint8_t type = LIST_DECIMAL;
    static const struct {
        const char *name;
        uint8_t type;
    } names[] = {{"lower-roman", LIST_LOWER_ROMAN}, {"upper-roman", LIST_UPPER_ROMAN}, {"lower-alpha", LIST_LOWER_ALPHA},
                 {"lower-latin", LIST_LOWER_ALPHA}, {"upper-alpha", LIST_UPPER_ALPHA}, {"upper-latin", LIST_UPPER_ALPHA},
                 {"disc", LIST_DISC}, {"circle", LIST_CIRCLE}, {"square", LIST_SQUARE}, {"none", LIST_NONE}};
    while (style_length && is_collapsible_space(style[0])) {
        style++;
        style_length--;
    }
    while (style_length && is_collapsible_space(style[style_length - 1]))
        style_length--;
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if (strlen(names[index].name) == style_length && memcmp(names[index].name, style, style_length) == 0)
            type = names[index].type;
    }
    if (style_length == 20 && memcmp(style, "decimal-leading-zero", 20) == 0) {
        snprintf(output, size, value >= 0 && value < 10 ? "0%d" : "%d", (int)value);
        return;
    }
    if (style_length == 11 && memcmp(style, "lower-greek", 11) == 0 && value >= 1 && value <= 24) {
        // α..ω without the final sigma (U+03C2).
        uint32_t code_point = 0x3B1 + (uint32_t)(value - 1) + (value >= 18 ? 1 : 0);
        snprintf(output, size, "%c%c", (char)(0xC0 | (code_point >> 6)), (char)(0x80 | (code_point & 63)));
        return;
    }
    if ((type == LIST_LOWER_ALPHA || type == LIST_UPPER_ALPHA) && value >= 1) {
        // Bijective base 26: z, aa, ab ...
        char digits[16];
        int count = 0;
        int32_t rest = value;
        while (rest > 0 && count < 15) {
            rest--;
            digits[count++] = (char)((type == LIST_LOWER_ALPHA ? 'a' : 'A') + rest % 26);
            rest /= 26;
        }
        size_t at = 0;
        while (count > 0 && at + 1 < size)
            output[at++] = digits[--count];
        output[at] = 0;
        return;
    }
    if ((type == LIST_LOWER_ROMAN || type == LIST_UPPER_ROMAN) && value >= 1 && value <= 3999) {
        roman(value, type == LIST_UPPER_ROMAN, output, size);
        return;
    }
    if (type == LIST_DISC || type == LIST_CIRCLE || type == LIST_SQUARE || type == LIST_NONE) {
        list_marker(type, value, output, size);
        return;
    }
    snprintf(output, size, "%d", (int)value);
}

// Splits "a, b, c" (counter arguments) at top-level commas; strings keep their quotes.
static int split_arguments(const char *text, size_t length, const char **starts, size_t *lengths, int capacity)
{
    int count = 0;
    size_t start = 0;
    char quote = 0;
    for (size_t position = 0; position <= length && count < capacity; position++) {
        char character = position < length ? text[position] : ',';
        if (quote) {
            if (character == quote)
                quote = 0;
            continue;
        }
        if (character == '"' || character == '\'') {
            quote = character;
            continue;
        }
        if (character != ',')
            continue;
        size_t from = start;
        size_t to = position;
        while (from < to && is_collapsible_space(text[from]))
            from++;
        while (to > from && is_collapsible_space(text[to - 1]))
            to--;
        starts[count] = text + from;
        lengths[count] = to - from;
        count++;
        start = position + 1;
    }
    return count;
}

// A content template (style.c content_of) with its markers filled in at this place.
static void expand_content(CounterWalk *walk, uint32_t element, uint32_t owner, const char *content, size_t length)
{
    static const char *const quotes[] = {"\xE2\x80\x9C", "\xE2\x80\x9D", "\xE2\x80\x98", "\xE2\x80\x99"};
    walk->buffer_length = 0;
    size_t position = 0;
    while (position < length) {
        if (content[position] != 0x01 || position + 1 >= length) {
            walk_append(walk, content + position, 1);
            position++;
            continue;
        }
        char kind = content[position + 1];
        size_t start = position + 2;
        size_t end = start;
        while (end < length && content[end] != 0x02)
            end++;
        position = end < length ? end + 1 : end;
        const char *arguments[3];
        size_t argument_lengths[3];
        int count = split_arguments(content + start, end - start, arguments, argument_lengths, 3);
        char number[64];
        if (kind == 'C' && count >= 1) {
            CounterInstance *instance = innermost_counter(walk, arguments[0], argument_lengths[0]);
            if (!instance)
                instance = new_counter(walk, arguments[0], argument_lengths[0], 0, owner);
            format_counter(instance ? instance->value : 0, count >= 2 ? arguments[1] : "", count >= 2 ? argument_lengths[1] : 0, number,
                           sizeof number);
            walk_append(walk, number, strlen(number));
        } else if (kind == 'S' && count >= 2) {
            // Every instance of the name in scope, outermost first, joined by the string.
            const char *separator = arguments[1];
            size_t separator_length = argument_lengths[1];
            if (separator_length >= 2 && (separator[0] == '"' || separator[0] == '\'')) {
                separator++;
                separator_length -= 2;
            }
            int any = 0;
            for (uint32_t index = 0; index < walk->count; index++) {
                const CounterInstance *instance = &walk->counters[index];
                if (instance->name_length != argument_lengths[0] || memcmp(instance->name, arguments[0], argument_lengths[0]) != 0)
                    continue;
                if (any)
                    walk_append(walk, separator, separator_length);
                format_counter(instance->value, count >= 3 ? arguments[2] : "", count >= 3 ? argument_lengths[2] : 0, number, sizeof number);
                walk_append(walk, number, strlen(number));
                any = 1;
            }
            if (!any) {
                new_counter(walk, arguments[0], argument_lengths[0], 0, owner);
                format_counter(0, count >= 3 ? arguments[2] : "", count >= 3 ? argument_lengths[2] : 0, number, sizeof number);
                walk_append(walk, number, strlen(number));
            }
        } else if (kind == 'A' && count >= 1) {
            char name[64];
            size_t name_length = argument_lengths[0] < sizeof name - 1 ? argument_lengths[0] : sizeof name - 1;
            memcpy(name, arguments[0], name_length);
            name[name_length] = 0;
            size_t value_length = 0;
            const char *value = document_attribute(walk->document, element, name, &value_length);
            if (value)
                walk_append(walk, value, value_length);
        } else if (kind == 'O') {
            const char *mark = quotes[walk->quote_depth > 0 ? 2 : 0];
            walk_append(walk, mark, strlen(mark));
            walk->quote_depth++;
        } else if (kind == 'Q') {
            if (walk->quote_depth > 0)
                walk->quote_depth--;
            const char *mark = quotes[walk->quote_depth > 0 ? 3 : 1];
            walk_append(walk, mark, strlen(mark));
        } else if (kind == 'o') {
            walk->quote_depth++;
        } else if (kind == 'q') {
            if (walk->quote_depth > 0)
                walk->quote_depth--;
        }
    }
}

static void walk_pseudo(CounterWalk *walk, uint32_t element, int after)
{
    const char *content;
    size_t length;
    const ComputedStyle *pseudo = style_pseudo_walk(walk->document, element, after, &walk->pseudo_cursor, &content, &length);
    if (!pseudo || pseudo->display == STYLE_DISPLAY_NONE)
        return;
    apply_counter_list(walk, pseudo->counter_reset, 0, element);
    apply_counter_list(walk, pseudo->counter_set, 2, element);
    apply_counter_list(walk, pseudo->counter_increment, 1, element);
    if (!memchr(content, 0x01, length))
        return;
    expand_content(walk, element, element, content, length);
    if (walk->text_count == walk->text_capacity) {
        uint32_t capacity = walk->text_capacity ? walk->text_capacity * 2 : 16;
        GeneratedText *grown = arena_resize(walk->frame, walk->texts, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        walk->texts = grown;
        walk->text_capacity = capacity;
    }
    char *copy = arena_alloc(walk->frame, walk->buffer_length + 1);
    if (!copy)
        return;
    memcpy(copy, walk->buffer, walk->buffer_length);
    GeneratedText *text = &walk->texts[walk->text_count++];
    text->key = element * 2 + (uint32_t)after;
    text->text = copy;
    text->length = (uint32_t)walk->buffer_length;
}

static void walk_element(CounterWalk *walk, uint32_t element, uint32_t parent, uint32_t depth)
{
    const ComputedStyle *computed = style_of(walk->document, element);
    if (!computed || computed->display == STYLE_DISPLAY_NONE || depth > DOM_MAXIMUM_DEPTH)
        return;
    apply_counter_list(walk, computed->counter_reset, 0, parent);
    apply_counter_list(walk, computed->counter_set, 2, parent);
    apply_counter_list(walk, computed->counter_increment, 1, parent);
    walk_pseudo(walk, element, 0);
    for (uint32_t child = document_composed_first_child(walk->document, element); child != NODE_NONE; child = walk->document->nodes[child].next_sibling) {
        if (walk->document->nodes[child].kind == NODE_ELEMENT)
            walk_element(walk, child, element, depth + 1);
    }
    walk_pseudo(walk, element, 1);
    // Instances made by this element's children and pseudos end with it.
    while (walk->count > 0 && walk->counters[walk->count - 1].owner == element)
        walk->count--;
}

// Before layout, in document order: counters and quotes for every ::before/::after whose
// content needs them. Layout runs elements several times (measures) and out of order
// (floats, positioned boxes), so the values cannot be taken during layout itself.
static void generated_pass(Layout *layout)
{
    CounterWalk walk;
    memset(&walk, 0, sizeof walk);
    walk.frame = layout->frame;
    walk.document = layout->document;
    for (uint32_t child = layout->document->nodes[DOCUMENT_NODE_INDEX].first_child; child != NODE_NONE;
         child = layout->document->nodes[child].next_sibling) {
        if (layout->document->nodes[child].kind == NODE_ELEMENT)
            walk_element(&walk, child, DOCUMENT_NODE_INDEX, 0);
    }
    arena_release(layout->frame, walk.counters);
    arena_release(layout->frame, walk.buffer);
    // Document order is node order for a parsed page, not for one scripts built: sort.
    for (uint32_t index = 1; index < walk.text_count; index++) {
        GeneratedText item = walk.texts[index];
        uint32_t position = index;
        while (position > 0 && walk.texts[position - 1].key > item.key) {
            walk.texts[position] = walk.texts[position - 1];
            position--;
        }
        walk.texts[position] = item;
    }
    layout->generated = walk.texts;
    layout->generated_count = walk.text_count;
}

static const GeneratedText *generated_text(const Layout *layout, uint32_t node, int after)
{
    uint32_t key = node * 2 + (uint32_t)after;
    uint32_t low = 0;
    uint32_t high = layout->generated_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (layout->generated[middle].key == key)
            return &layout->generated[middle];
        if (layout->generated[middle].key < key)
            low = middle + 1;
        else
            high = middle;
    }
    return NULL;
}

// ::before / ::after content as text in the element's flow.
static void layout_pseudo(Layout *layout, uint32_t node, TagId tag, const Style *style, int after)
{
    const char *content;
    size_t length;
    const ComputedStyle *computed = style_pseudo(layout->document, node, after, &content, &length);
    if (!computed || computed->display == STYLE_DISPLAY_NONE)
        return;
    // A block-level pseudo with clear is the clearfix idiom (content: ""; display: table;
    // clear: both): its box goes below the floats, so the element grows to hold them (#113 (8):
    // w3schools' rows, without it the footer after them painted over the page). The pseudo
    // is not given a box of its own beyond that; its content, if any, still flows as text.
    uint8_t display = computed->display;
    int inline_level = display == STYLE_DISPLAY_INLINE || display == STYLE_DISPLAY_INLINE_BLOCK || display == STYLE_DISPLAY_INLINE_FLEX ||
                       display == STYLE_DISPLAY_INLINE_TABLE;
    if (!inline_level && computed->clear_side && layout->float_count > layout->float_base) {
        finish_line(layout);
        float hypothetical = layout->cursor_y + layout->pending_margin;
        float bottom = float_bottom_after(layout, hypothetical, computed->clear_side);
        if (bottom > hypothetical) {
            layout->cursor_y = bottom;
            layout->pending_margin = 0;
            layout->pending_negative = 0;
        }
    }
    if (length == 0)
        return;
    if (memchr(content, 0x01, length)) {
        const GeneratedText *generated = generated_text(layout, node, after);
        if (!generated)
            return;
        content = generated->text;
        length = generated->length;
    }
    Style pseudo = style_from_computed(layout, node, tag, style, computed);
    pseudo.element = node;
    feed_text(layout, &pseudo, content, length);
}

static void layout_children_with_pseudo(Layout *layout, uint32_t node, TagId tag, const Style *style, ListState *list)
{
    layout_pseudo(layout, node, tag, style, 0);
    layout_children(layout, node, style, list);
    layout_pseudo(layout, node, tag, style, 1);
}

static void roman(int32_t value, int upper, char *output, size_t size)
{
    static const struct {
        int32_t value;
        const char *lower;
        const char *upper;
    } numerals[] = {{1000, "m", "M"}, {900, "cm", "CM"}, {500, "d", "D"}, {400, "cd", "CD"}, {100, "c", "C"}, {90, "xc", "XC"},
                    {50, "l", "L"},   {40, "xl", "XL"},  {10, "x", "X"},  {9, "ix", "IX"},   {5, "v", "V"},   {4, "iv", "IV"}, {1, "i", "I"}};
    size_t written = 0;
    output[0] = 0;
    if (value <= 0 || value > 3999) {
        snprintf(output, size, "%d", (int)value);
        return;
    }
    for (size_t index = 0; index < sizeof numerals / sizeof numerals[0]; index++) {
        while (value >= numerals[index].value && written + 3 < size) {
            const char *text = upper ? numerals[index].upper : numerals[index].lower;
            size_t length = strlen(text);
            memcpy(output + written, text, length);
            written += length;
            value -= numerals[index].value;
        }
    }
    output[written] = 0;
}

static void list_marker(uint8_t type, int32_t counter, char *output, size_t size)
{
    switch (type) {
    case LIST_DECIMAL:
        snprintf(output, size, "%d.", (int)counter);
        return;
    case LIST_LOWER_ALPHA:
    case LIST_UPPER_ALPHA:
        if (counter >= 1 && counter <= 26)
            snprintf(output, size, "%c.", (char)((type == LIST_LOWER_ALPHA ? 'a' : 'A') + counter - 1));
        else
            snprintf(output, size, "%d.", (int)counter);
        return;
    case LIST_LOWER_ROMAN:
    case LIST_UPPER_ROMAN: {
        char numeral[20];
        roman(counter, type == LIST_UPPER_ROMAN, numeral, sizeof numeral);
        snprintf(output, size, "%s.", numeral);
        return;
    }
    case LIST_CIRCLE:
        snprintf(output, size, "\xE2\x97\xA6");
        return;
    case LIST_SQUARE:
        snprintf(output, size, "\xE2\x96\xAA");
        return;
    case LIST_NONE:
        output[0] = 0;
        return;
    default:
        snprintf(output, size, "\xE2\x80\xA2");
        return;
    }
}

// The label an image shows in its box: its alt text, or "image". Returns 0 when it shows
// nothing (alt="" marks it decorative).
static int box_label(const Layout *layout, uint32_t node, const char **label, size_t *length)
{
    *label = document_attribute(layout->document, node, "alt", length);
    if (*label)
        return *length > 0;
    *label = "image";
    *length = 5;
    return 1;
}

static float resolve_length(const Length *length, float containing)
{
    if (length->kind != LENGTH_FIXED)
        return 0;
    return length->px + length->percent * containing / 100;
}

// A width that is set, and resolvable: a percentage of the unbounded width a max-content
// measure lays out at has no meaning (CSS Sizing 3 calls it cyclic and treats it as auto).
// Resolved anyway, width: 100% inside a measure came out a million px, and flex items
// measured that way made GitHub's home page half a million px wide.
static int definite_length(const Length *length, float containing)
{
    return length->kind == LENGTH_FIXED && (length->percent == 0 || containing < UNBOUNDED_WIDTH / 2);
}

// Patches a RECT written earlier (by byte offset) once the block's height is known.
static void patch_rect(Layout *layout, size_t offset, float x, float y, float width, float height)
{
    if (offset == SIZE_MAX || offset + 28 > layout->length)
        return;
    put_f32(layout->bytes + offset + 4, x);
    put_f32(layout->bytes + offset + 8, y);
    put_f32(layout->bytes + offset + 12, width);
    put_f32(layout->bytes + offset + 16, height);
}

// ---- nested layouts (milestone 7) -------------------------------------------------------
//
// An inline-block, a flex item or a positioned box is laid out by a child Layout that shares
// the parent's output (display list, hit-test results, positioned/deferred arrays) but has
// its own line state, so the parent's half-built line is untouched. In measure mode the
// child writes nothing and its findings are dropped; only its size comes back.

#define LAYOUT_DEPTH_LIMIT 48

// layout_node_visits(): process lifetime, layout runs on one thread (the core's).
static uint64_t node_visits;

// What a measure of a node found (#78), remembered for the rest of the pass. A row flex item
// is laid out four times by its container (max-content, min-content, cross size, final) and
// each of those lays its own items out four times again: without this, nested row flex boxes
// cost 4^depth (facebook's login: ~20 levels, seconds per layout). With output off, a nested
// layout's whole result is its height, right edge and baseline, and the key holds everything
// it reads that two calls for one node can differ in: sublayout_begin resets the rest, or it is
// constant for the pass (document, styles, viewport, clip_right: unbounded in every measure).
// Atomic boxes (images, controls) are not cached: they read the parent's strut and are cheap.
// Every field is 4 bytes, so a key has no padding and compares with memcmp.
typedef struct MeasureKey {
    uint32_t node;
    int32_t depth;        // nested layouts deep: the depth limit can cut a subtree short
    int32_t min_content;  // inside a min-content measure, words are not split
    float x;              // right edges come back absolute, so the position is part of it
    float y;
    float width;
    float forced_content;
    float containing_height;
    float collapsed_border[4];  // a collapsed-borders cell's half grid lines; -1s otherwise
    Style parent_style;
} MeasureKey;

typedef struct MeasureEntry {
    MeasureKey key;
    uint32_t next;  // the node's next entry; UINT32_MAX ends the list
    float height;
    float right;
    float baseline;
} MeasureEntry;

// A node measured under more keys than this is measured again past them: the list is walked
// on every lookup, and a node with that many distinct inputs is not the nested-flex case.
#define MEASURES_PER_NODE 16

typedef struct MeasureCache {
    uint32_t *first;  // per node: its newest entry, UINT32_MAX: none
    uint32_t node_count;
    MeasureEntry *entries;
    uint32_t count;
    uint32_t capacity;
} MeasureCache;

static void layout_block(Layout *layout, uint32_t node, TagId tag, const Style *style, const ComputedStyle *computed, ListState *list);
static int is_atomic(const Document *document, uint32_t node, TagId tag);
static void layout_atomic(Layout *layout, uint32_t node, TagId tag, const Style *style);

static void sublayout_begin(Layout *child, const Layout *parent, float x, float y, float width, int measure)
{
    *child = *parent;
    child->items = NULL;
    child->line_item_count = 0;
    child->line_item_capacity = 0;
    child->line_text = NULL;
    child->line_text_length = 0;
    child->line_text_capacity = 0;
    child->line_x = 0;
    child->pending_space = 0;
    child->marker_pending = 0;
    child->first_letter_block = NODE_NONE;  // an inline-block or flex item is not its parent's first line
    child->floats = NULL;  // a formatting context of its own
    child->float_count = 0;
    child->float_capacity = 0;
    child->float_base = 0;
    child->line_shortened = 0;
    child->cursor_y = y;
    child->pending_margin = 0;
    child->pending_negative = 0;
    child->line_left = x;
    child->line_width = width;
    child->text_align = TEXT_ALIGN_START;
    child->content_width = 0;
    child->last_baseline = -1;
    child->depth = parent->depth + 1;
    child->measuring = parent->measuring || measure;
    if (measure) {
        child->clip_right = UNBOUNDED_WIDTH * 4;  // a measure sees its content whole
        child->hit_testing = 1;  // output off
        child->hit_x = -1e30f;
        child->hit_y = -1e30f;
        child->find_node = NODE_NONE;
        child->all_boxes = NULL;
        child->all_found = NULL;
        child->image_tops = NULL;
        child->image_bottoms = NULL;
    }
}

static void sublayout_end(Layout *parent, Layout *child, int measure)
{
    arena_release(parent->frame, child->items);
    arena_release(parent->frame, child->line_text);
    arena_release(parent->frame, child->floats);
    // The shared arrays may have moved; what a measuring child added is dropped.
    parent->svg_ids = child->svg_ids;
    parent->measures = child->measures;
    parent->segments = child->segments;
    parent->segment_capacity = child->segment_capacity;
    parent->clip_records = child->clip_records;
    parent->clip_record_capacity = child->clip_record_capacity;
    parent->positioned = child->positioned;
    parent->positioned_capacity = child->positioned_capacity;
    parent->deferred = child->deferred;
    parent->deferred_capacity = child->deferred_capacity;
    if (measure)
        return;
    parent->positioned_count = child->positioned_count;
    parent->deferred_count = child->deferred_count;
    parent->segment_count = child->segment_count;
    parent->clip_record_count = child->clip_record_count;
    parent->clip_top = child->clip_top;
    parent->clip_records_lost = child->clip_records_lost;
    parent->bytes = child->bytes;
    parent->length = child->length;
    parent->capacity = child->capacity;
    parent->item_count = child->item_count;
    parent->full = child->full;
    parent->svg_instances = child->svg_instances;
    if (child->content_width > parent->content_width)
        parent->content_width = child->content_width;
    if (child->overflow_bottom > parent->overflow_bottom)
        parent->overflow_bottom = child->overflow_bottom;
    parent->hit_item = child->hit_item;
    parent->hit_block = child->hit_block;
    parent->hit_item_layer = child->hit_item_layer;
    parent->hit_block_layer = child->hit_block_layer;
    parent->hit_layers = child->hit_layers;
    parent->found = child->found;
    memcpy(parent->found_box, child->found_box, sizeof parent->found_box);
}

// Lays node out as a block at (x, y) in a box `width` wide; forced_content >= 0 fixes its
// content width. *height gets the margin-box height, *right the furthest content edge.
static void subtree_layout(Layout *layout, uint32_t node, const Style *parent_style, float x, float y, float width, float forced_content,
                           int measure, float *height, float *right)
{
    *height = 0;
    *right = x;
    const ComputedStyle *computed = style_of(layout->document, node);
    if (!computed || layout->depth >= LAYOUT_DEPTH_LIMIT)
        return;
    TagId tag = (TagId)layout->document->nodes[node].tag;
    int atomic = is_atomic(layout->document, node, tag);
    // With output off (a measure, or anything inside one) the result is all there is: look
    // for the same measure taken earlier in this pass.
    MeasureCache *cache = NULL;
    MeasureKey key;
    uint32_t walked = 0;
    if ((measure || layout->measuring) && !atomic) {
        cache = layout->measures;
        if (!cache) {
            cache = arena_alloc(layout->frame, sizeof *cache);
            uint32_t *first = cache ? arena_alloc(layout->frame, (size_t)layout->document->node_count * sizeof *first) : NULL;
            if (first) {
                memset(first, 0xFF, (size_t)layout->document->node_count * sizeof *first);
                cache->first = first;
                cache->node_count = layout->document->node_count;
                cache->entries = NULL;
                cache->count = 0;
                cache->capacity = 0;
                layout->measures = cache;
            } else {
                arena_release(layout->frame, cache);
                cache = NULL;
            }
        }
        if (cache && node < cache->node_count) {
            memset(&key, 0, sizeof key);
            key.node = node;
            key.depth = layout->depth;
            key.min_content = layout->min_content;
            key.x = x;
            key.y = y;
            key.width = width;
            key.forced_content = forced_content;
            key.containing_height = layout->containing_height;
            for (int side = 0; side < 4; side++)
                key.collapsed_border[side] = layout->collapsed_node == node ? layout->collapsed_border[side] : -1;
            key.parent_style = *parent_style;
            for (uint32_t index = cache->first[node]; index != UINT32_MAX; index = cache->entries[index].next) {
                const MeasureEntry *entry = &cache->entries[index];
                walked++;
                if (memcmp(&entry->key, &key, sizeof key) != 0)
                    continue;
                *height = entry->height;
                *right = entry->right;
                layout->subtree_baseline = entry->baseline;
                // What sublayout_end would have done for a placed (not measured) subtree
                // inside a measure: its extent is the measuring ancestor's result.
                if (!measure && entry->right > layout->content_width)
                    layout->content_width = entry->right;
                return;
            }
        } else {
            cache = NULL;
        }
    }
    node_visits++;
    Layout child;
    sublayout_begin(&child, layout, x, y, width, measure);
    child.subtree_root = node;
    child.forced_node = forced_content >= 0 ? node : NODE_NONE;
    child.forced_width = forced_content;
    Style style = style_from_computed(&child, node, tag, parent_style, computed);
    style.element = node;
    if (atomic) {
        // A control or image placed as a box of its own (a flex item, an absolute box): one
        // line holding it, past its left margin. add_control takes the forced width.
        float margin_left = resolve_length(&computed->margin[SIDE_LEFT], width);
        child.line_left = x + margin_left;
        child.line_width = width - margin_left - resolve_length(&computed->margin[SIDE_RIGHT], width);
        child.cursor_y += resolve_length(&computed->margin[SIDE_TOP], width);
        size_t first_offset = child.length;
        float atom_top = child.cursor_y;
        float width_before = child.content_width;
        layout_atomic(&child, node, tag, &style);
        finish_line(&child);
        // transform: translate() of the atom itself (the Speedometer runner centres its
        // test iframe with translate(-50%, -50%)); percentages are of the atom's box.
        if (!child.hit_testing && !measure) {
            float dx = resolve_length(&computed->translate_x, child.line_width);
            // The atom's own height when CSS sets it; else its line (an image's line adds
            // the strut's descent below the baseline, a few px).
            float atom_height = computed->height.kind == LENGTH_FIXED && computed->height.percent == 0 && computed->height.px > 0
                                    ? computed->height.px
                                    : child.cursor_y - atom_top;
            float dy = resolve_length(&computed->translate_y, atom_height);
            if (dx != 0 || dy != 0) {
                shift_items(&child, first_offset, child.length, dx, dy);
                // The page extent follows the moved box, not where it was before the move
                // (the runner's frame sits at left:50% first: 425 + 800 px on an 850 px page).
                float moved = child.content_width + dx;
                child.content_width = moved > width_before ? moved : width_before;
            }
        }
        child.cursor_y += resolve_length(&computed->margin[SIDE_BOTTOM], width);
    } else {
        layout_block(&child, node, tag, &style, computed, NULL);
    }
    finish_line(&child);
    *height = child.cursor_y + child.pending_margin - y;
    *right = child.content_width;
    float baseline = child.last_baseline >= 0 ? child.last_baseline - y : -1;
    sublayout_end(layout, &child, measure);
    layout->subtree_baseline = baseline;
    // The child may have grown the entries array (it is shared): the cache pointer is stable,
    // its fields are re-read here.
    if (cache && walked < MEASURES_PER_NODE) {
        if (cache->count == cache->capacity) {
            uint32_t capacity = cache->capacity ? cache->capacity * 2 : 64;
            MeasureEntry *grown = arena_resize(layout->frame, cache->entries, (size_t)capacity * sizeof *grown);
            if (!grown)
                return;
            cache->entries = grown;
            cache->capacity = capacity;
        }
        MeasureEntry *entry = &cache->entries[cache->count];
        memcpy(&entry->key, &key, sizeof key);
        entry->height = *height;
        entry->right = *right;
        entry->baseline = baseline;
        entry->next = cache->first[node];
        cache->first[node] = cache->count;
        cache->count++;
    }
}

// The horizontal frame of a box: margins + borders + paddings (left and right summed).
static float horizontal_frame(const ComputedStyle *computed, float containing, float *left_part)
{
    float margin_left = resolve_length(&computed->margin[SIDE_LEFT], containing);
    float margin_right = resolve_length(&computed->margin[SIDE_RIGHT], containing);
    float padding_left = resolve_length(&computed->padding[SIDE_LEFT], containing);
    float padding_right = resolve_length(&computed->padding[SIDE_RIGHT], containing);
    *left_part = margin_left + computed->border_width[SIDE_LEFT] + padding_left;
    return margin_left + margin_right + computed->border_width[SIDE_LEFT] + computed->border_width[SIDE_RIGHT] + padding_left + padding_right;
}

// Content width a box takes: its width when set, else shrink-to-fit (max-content, at most
// what is available). Percentages (width, max-width, margins, paddings) are of `containing`, the
// containing block's width; `available` is the room shrink-to-fit may fill. They differ only for
// an absolute or fixed box with a left inset: its room is what lies right of it (CSS 2.1 10.3.7),
// its percentages are still of the whole block (YouTube's drawer, left:-100%; width:70%: #99).
static float content_width_for(Layout *layout, uint32_t node, const Style *style, const ComputedStyle *computed, float containing, float available)
{
    float left_part;
    float frame = horizontal_frame(computed, containing, &left_part);
    float padding_border = frame - resolve_length(&computed->margin[SIDE_LEFT], containing) - resolve_length(&computed->margin[SIDE_RIGHT], containing);
    if (definite_length(&computed->width, containing)) {
        float width = resolve_length(&computed->width, containing);
        return computed->border_box ? width - padding_border : width;
    }
    float height;
    float right;
    subtree_layout(layout, node, style, 0, 0, UNBOUNDED_WIDTH, -1, 1, &height, &right);
    float preferred = right - left_part;
    float limit = available - frame;
    if (definite_length(&computed->max_width, containing)) {
        float maximum = resolve_length(&computed->max_width, containing) - (computed->border_box ? padding_border : 0);
        if (limit > maximum)
            limit = maximum;
    }
    if (preferred > limit)
        preferred = limit;
    return preferred > 0 ? preferred : 0;
}

// An inline-block (or inline-flex) as one atom on the line.
static void add_atom(Layout *layout, uint32_t node, const Style *parent_style, const ComputedStyle *computed)
{
    float available = layout->line_width;
    float content = content_width_for(layout, node, parent_style, computed, available, available);
    float left_part;
    float frame = horizontal_frame(computed, available, &left_part);
    float outer = content + frame;
    float height;
    float right;
    subtree_layout(layout, node, parent_style, 0, 0, outer, content, 1, &height, &right);
    // CSS: an inline-block's baseline is its last line box's, unless it has none or clips
    // its overflow; then it is the bottom margin edge.
    float baseline = layout->subtree_baseline;
    int clips = computed->overflow_x != OVERFLOW_VISIBLE || computed->overflow_y != OVERFLOW_VISIBLE;
    if (baseline < 0 || baseline > height || clips)
        baseline = height;
    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + outer > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        begin_line(layout, outer);
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    memset(item, 0, sizeof *item);
    item->is_box = 4;
    item->x = layout->line_x + space;
    item->width = outer;
    item->font_size = parent_style->font_size;
    item->link = NODE_NONE;
    item->node = node;
    item->text_offset = layout->line_text_length;
    item->ascent = baseline;
    item->descent = height - baseline;
    item->text_inset = content;
    item->atom_style = *parent_style;
    layout->line_x += space + outer;
}

// A float met in the flow: sized like an inline-block (shrink-to-fit unless it has a
// width), placed now, painted when its formatting context ends (paint_floats).
static void layout_float(Layout *layout, uint32_t node, const Style *parent_style, const ComputedStyle *computed)
{
    float block_left = layout->line_shortened ? layout->line_block_left : layout->line_left;
    float block_width = layout->line_shortened ? layout->line_block_width : layout->line_width;
    float content = content_width_for(layout, node, parent_style, computed, block_width, block_width);
    float left_part;
    float frame = horizontal_frame(computed, block_width, &left_part);
    float outer = content + frame;
    float height;
    float right;
    subtree_layout(layout, node, parent_style, 0, 0, outer, content, 1, &height, &right);
    FloatBox *box = new_float(layout);
    if (!box)
        return;
    box->node = node;
    box->right = computed->float_side == 2;
    box->width = outer;
    box->height = height;
    box->content = content;
    box->parent_style = *parent_style;
    float line_top = layout->cursor_y + layout->pending_margin;
    if (layout->line_item_count == 0) {
        position_float(layout, box, block_left, block_width, line_top);
        return;
    }
    // Mid-line: on this line when what is on it still fits beside the float, else below it.
    if (layout->line_x + outer > layout->line_width) {
        box->deferred = 1;
        return;
    }
    position_float(layout, box, block_left, block_width, line_top);
    if (box->y > line_top)
        return;
    float line_height = layout->strut_line_height >= 0 ? layout->strut_line_height : layout->strut_size * normal_line_ratio(layout->strut_flags);
    float left;
    float span_right;
    float_span(layout, block_left, block_width, line_top, line_height, &left, &span_right);
    if (!layout->line_shortened) {
        layout->line_shortened = 1;
        layout->line_block_left = block_left;
        layout->line_block_width = block_width;
    }
    layout->line_left = left;
    layout->line_width = span_right - left > 0 ? span_right - left : 0;
}

// The floats of a formatting context that is ending, laid out for real at their places.
static void paint_floats(Layout *layout, uint32_t first)
{
    for (uint32_t index = first; index < layout->float_count; index++) {
        FloatBox *box = &layout->floats[index];
        if (box->painted)
            continue;
        box->painted = 1;
        if (box->deferred) {
            box->deferred = 0;
            position_float(layout, box, layout->line_left, layout->line_width, layout->cursor_y + layout->pending_margin);
        }
        FloatBox placed = *box;  // subtree_layout may not touch this array, but keep a copy anyway
#ifdef LAYOUT_TRACE
        fprintf(stderr, "FLOAT node %u x=%.1f y=%.1f w=%.1f h=%.1f content=%.1f measuring=%d\n", placed.node, placed.x, placed.y, placed.width, placed.height, placed.content, layout->measuring);
#endif
        float height;
        float right;
        subtree_layout(layout, placed.node, &placed.parent_style, placed.x, placed.y, placed.width, placed.content, 0, &height, &right);
        note_width(layout, placed.x + placed.width);
    }
}

// A new formatting context in the flow next to floats (CSS 2.1 9.4.1, 9.5): a box with its
// own width that does not fit beside them goes below them (as far as needed), and so does an
// auto width that would be squeezed below its padding and borders; otherwise an auto width
// narrows to the room left and the box starts past the left floats. Out of line: rare.
__attribute__((noinline)) static void avoid_floats(Layout *layout, const ComputedStyle *computed, float block_left, float block_width,
                                                   float containing, float frame, int is_table, int left_auto, int right_auto,
                                                   float margin_left, float margin_right, float *box_left, float *box_width,
                                                   float *content_width)
{
    float free_left;
    float free_right;
    int auto_width = !definite_length(&computed->width, containing) && !is_table;
    while (float_span(layout, block_left, block_width, layout->cursor_y + layout->pending_margin, 1, &free_left, &free_right) &&
           free_right - free_left - (left_auto ? 0 : margin_left) - (right_auto ? 0 : margin_right) < (auto_width ? frame : *box_width)) {
        float next = next_float_bottom(layout, layout->cursor_y + layout->pending_margin);
        if (next <= layout->cursor_y + layout->pending_margin)
            break;
        apply_pending_margin(layout);
        layout->cursor_y = next;
    }
    if (float_span(layout, block_left, block_width, layout->cursor_y + layout->pending_margin, 1, &free_left, &free_right)) {
        if (*box_left < free_left + (left_auto ? 0 : margin_left))
            *box_left = free_left + (left_auto ? 0 : margin_left);
        float room = free_right - *box_left - (right_auto ? 0 : margin_right);
        if (auto_width && room < *box_width) {
            *content_width = room - frame > 0 ? room - frame : 0;
            *box_width = *content_width + frame;
        }
    }
}

// A height-like length as a content height: px (box-sizing frame taken off), a percentage
// of a definite containing block height, or -1 (auto, none, or a percentage of an
// indefinite height).
static float definite_height(const Layout *layout, const Length *length, float vertical_frame)
{
    if (length->kind != LENGTH_FIXED)
        return -1;
    float height = length->px;
    if (length->percent != 0) {
        if (layout->containing_height < 0)
            return -1;
        height += length->percent / 100 * layout->containing_height;
    }
    height -= vertical_frame;
    return height > 0 ? height : 0;
}

// A formatting context ends with floats in it: they count in its height and are painted
// now (over the backgrounds of the blocks they float over). Out of line: layout_block is
// hot and most contexts have no floats.
__attribute__((noinline)) static void close_context_floats(Layout *layout)
{
    float bottom = float_bottom_after(layout, layout->cursor_y + layout->pending_margin, 3);
    if (bottom > layout->cursor_y + layout->pending_margin) {
        apply_pending_margin(layout);
        layout->cursor_y = bottom;
    }
    paint_floats(layout, layout->float_base);
}

typedef struct FlexItem {
    uint32_t node;
    const ComputedStyle *computed;
    int32_t order;
    uint32_t position;  // document order, for a stable sort
    float hypothetical;  // outer main size before growing/shrinking
    float outer;         // final outer main size
    float frame;         // margins + borders + paddings (row: horizontal)
    float cross;         // outer cross size at the final main size
    float minimum;       // outer min-content size: the floor min-width: auto puts under shrinking
    float maximum;       // outer size max-width allows (row only), or a huge number
    // An anonymous item (text directly inside the container): the run of sibling nodes from
    // node up to end (exclusive; NODE_NONE: to the last child), laid out as lines in the
    // container's text style.
    int anonymous;
    uint32_t end;
    int frozen;  // resolving flexible lengths: this item's size is final
} FlexItem;

static int flex_before(const FlexItem *left, const FlexItem *right)
{
    return left->order < right->order || (left->order == right->order && left->position < right->position);
}

static int is_blank_text(const Document *document, uint32_t node);

// Lays out one flex item at (x, y) in a box width wide: an element as a block (subtree_layout),
// an anonymous item as its text run's lines. *height and *right as subtree_layout gives them.
static void flex_item_layout(Layout *layout, const FlexItem *item, const Style *style, float x, float y, float width, float forced_content,
                             int measure, float *height, float *right)
{
    if (!item->anonymous) {
        uint32_t saved_flex_item = layout->flex_item;
        layout->flex_item = item->node;
        subtree_layout(layout, item->node, style, x, y, width, forced_content, measure, height, right);
        layout->flex_item = saved_flex_item;
        return;
    }
    *height = 0;
    *right = x;
    if (layout->depth >= LAYOUT_DEPTH_LIMIT)
        return;
    Layout child;
    sublayout_begin(&child, layout, x, y, width, measure);
    child.strut_size = style->font_size;
    child.strut_flags = style->flags;
    child.strut_line_height = style->line_height;
    for (uint32_t node = item->node; node != item->end && node != NODE_NONE; node = layout->document->nodes[node].next_sibling)
        layout_node(&child, node, style, NULL);
    finish_line(&child);
    *height = child.cursor_y - y;
    *right = child.content_width;
    sublayout_end(layout, &child, measure);
}

// An item's max-content content width, at most available (no width of its own to use).
static float flex_item_max_content(Layout *layout, const FlexItem *item, const Style *style, float available)
{
    if (!item->anonymous)
        return content_width_for(layout, item->node, style, item->computed, available, available);
    float height;
    float right;
    flex_item_layout(layout, item, style, 0, 0, UNBOUNDED_WIDTH, -1, 1, &height, &right);
    return right < available ? right : available;
}

// Children of a flex container laid out as flex items in its content box. A run of text
// directly in the container (not just white space) is one anonymous item, as CSS wraps it
// ("<span style=display:flex>Sign in</span>", every Primer button's label).
static void layout_flex(Layout *layout, uint32_t node, const Style *style, const ComputedStyle *computed)
{
    const Document *document = layout->document;
    // Read now: the items' own layouts may be flex containers too.
    float flex_min_height = layout->flex_min_height;
    float flex_max_height = layout->flex_max_height;
    layout->flex_min_height = -1;
    layout->flex_max_height = -1;
    uint32_t count = 0;
    for (uint32_t child = document_composed_first_child(document, node); child != NODE_NONE; child = document->nodes[child].next_sibling)
        count += document->nodes[child].kind == NODE_ELEMENT || document->nodes[child].kind == NODE_TEXT;
    if (count == 0)
        return;
    FlexItem *items = arena_alloc(layout->frame, count * sizeof *items);
    if (!items)
        return;
    // What an anonymous item has of its own: nothing. No margins, sizes or alignment; it
    // shrinks like any item.
    ComputedStyle anonymous = *computed;
    for (int side = 0; side < 4; side++) {
        anonymous.margin[side] = (Length){0, 0, LENGTH_FIXED};
        anonymous.padding[side] = (Length){0, 0, LENGTH_FIXED};
        anonymous.border_width[side] = 0;
    }
    anonymous.width = (Length){0, 0, LENGTH_AUTO};
    anonymous.min_width = (Length){0, 0, LENGTH_AUTO};
    anonymous.max_width = (Length){0, 0, LENGTH_NONE};
    anonymous.flex_basis = (Length){0, 0, LENGTH_AUTO};
    anonymous.flex_grow = 0;
    anonymous.flex_shrink = 1;
    anonymous.order = 0;
    anonymous.align_self = ALIGN_AUTO;
    anonymous.border_box = 0;
    uint32_t used = 0;
    for (uint32_t child = document_composed_first_child(document, node); child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_TEXT) {
            uint32_t end = child;
            int blank = 1;
            while (end != NODE_NONE && document->nodes[end].kind != NODE_ELEMENT) {
                if (document->nodes[end].kind == NODE_TEXT && !is_blank_text(document, end))
                    blank = 0;
                end = document->nodes[end].next_sibling;
            }
            if (!blank) {
                FlexItem *item = &items[used];
                item->node = child;
                item->anonymous = 1;
                item->end = end;
                item->computed = &anonymous;
                item->order = 0;
                item->position = used;
                used++;
            }
            // Skip to the last node of the run (the loop steps past it).
            while (document->nodes[child].next_sibling != end)
                child = document->nodes[child].next_sibling;
            continue;
        }
        if (document->nodes[child].kind != NODE_ELEMENT)
            continue;
        const ComputedStyle *item_style = style_of(document, child);
        if (!item_style || item_style->display == STYLE_DISPLAY_NONE)
            continue;
        if (item_style->position == POSITION_ABSOLUTE || item_style->position == POSITION_FIXED) {
            layout_node(layout, child, style, NULL);  // deferred by layout_node
            continue;
        }
        FlexItem *item = &items[used];
        item->node = child;
        item->anonymous = 0;
        item->end = NODE_NONE;
        item->computed = item_style;
        item->order = item_style->order;
        item->position = used;
        used++;
    }
    // Insertion sort by order (stable).
    for (uint32_t index = 1; index < used; index++) {
        FlexItem item = items[index];
        uint32_t position = index;
        while (position > 0 && flex_before(&item, &items[position - 1])) {
            items[position] = items[position - 1];
            position--;
        }
        items[position] = item;
    }
    float left = layout->line_left;
    float available = layout->line_width;
    float top = layout->cursor_y + layout->pending_margin;
    layout->pending_margin = 0;
    layout->pending_negative = 0;
    int row = computed->flex_direction == FLEX_ROW || computed->flex_direction == FLEX_ROW_REVERSE;
    float main_gap = resolve_length(row ? &computed->column_gap : &computed->row_gap, available);
    float cross_gap = resolve_length(row ? &computed->row_gap : &computed->column_gap, available);
    if (!row) {
        // Column: items stacked like blocks, with gap and cross-axis alignment.
        float y = top;
        for (uint32_t index = 0; index < used; index++) {
            FlexItem *item = &items[index];
            uint8_t align = item->computed->align_self != ALIGN_AUTO ? item->computed->align_self : computed->align_items;
            float content = -1;
            float x = left;
            float width = available;
            if (align != ALIGN_AUTO && align != ALIGN_STRETCH && item->computed->width.kind != LENGTH_FIXED) {
                float left_part;
                float frame = horizontal_frame(item->computed, available, &left_part);
                content = flex_item_max_content(layout, item, style, available);
                width = content + frame;
                // Inside a measure the line is unbounded: centering there would put the item
                // half a million px out.
                if (align == ALIGN_CENTER && !layout->measuring)
                    x += (available - width) / 2;
                else if (align == ALIGN_FLEX_END && !layout->measuring)
                    x += available - width;
            }
            float height;
            float right;
            flex_item_layout(layout, item, style, x, y, width, content, 0, &height, &right);
            y += height + (index + 1 < used ? main_gap : 0);
        }
        layout->cursor_y = y;
        arena_release(layout->frame, items);
        return;
    }
    // Row: hypothetical sizes from flex-basis, width, or max-content.
    for (uint32_t index = 0; index < used; index++) {
        FlexItem *item = &items[index];
        float left_part;
        item->frame = horizontal_frame(item->computed, available, &left_part);
        float content;
        if (definite_length(&item->computed->flex_basis, available)) {
            content = resolve_length(&item->computed->flex_basis, available);
            if (item->computed->border_box)
                content -= item->frame - resolve_length(&item->computed->margin[SIDE_LEFT], available) -
                           resolve_length(&item->computed->margin[SIDE_RIGHT], available);
        } else if (definite_length(&item->computed->width, available)) {
            // flex-basis auto with a width: the width, a percentage of this container.
            content = content_width_for(layout, item->node, style, item->computed, available, available);
        } else {
            // Max-content; an overflowing nowrap line is shrunk below.
            content = flex_item_max_content(layout, item, style, UNBOUNDED_WIDTH);
        }
        if (content < 0)
            content = 0;
        // max-width clamps the hypothetical size (CSS Flexbox 9.2 step 3E), and through it
        // the content-based minimum below (4.5: "clamped by the max main size"). Kagi's
        // result URL is max-width: calc(100% - 60px) around a nowrap path.
        item->maximum = UNBOUNDED_WIDTH * 4;
        if (definite_length(&item->computed->max_width, available)) {
            float padding_border = item->frame - resolve_length(&item->computed->margin[SIDE_LEFT], available) -
                                   resolve_length(&item->computed->margin[SIDE_RIGHT], available);
            float maximum = resolve_length(&item->computed->max_width, available) - (item->computed->border_box ? padding_border : 0);
            if (maximum < 0)
                maximum = 0;
            item->maximum = maximum + item->frame;
            if (content > maximum)
                content = maximum;
        }
        item->hypothetical = content + item->frame;
        // min-width: auto: never shrink below the longest word (measured at 1 px wide, where
        // every word is its own line). An explicit width or min-width replaces it. A
        // scroll container (overflow other than visible) has no content-based minimum: 0.
        if (item->computed->overflow_x != OVERFLOW_VISIBLE && item->computed->min_width.px <= 0 &&
            item->computed->min_width.percent <= 0 && !item->anonymous) {
            item->minimum = item->frame;
        } else if (item->computed->width.kind == LENGTH_FIXED || item->computed->min_width.px > 0) {
            item->minimum = item->computed->min_width.kind == LENGTH_FIXED ? resolve_length(&item->computed->min_width, available) + item->frame : item->frame;
        } else {
            float height;
            float right;
            int saved_min_content = layout->min_content;
            layout->min_content = 1;
            flex_item_layout(layout, item, style, 0, 0, 1 + item->frame, 1, 1, &height, &right);
            layout->min_content = saved_min_content;
            float left_part;
            horizontal_frame(item->computed, available, &left_part);
            item->minimum = (right > left_part ? right - left_part : 0) + item->frame;
        }
        if (item->minimum > item->hypothetical)
            item->minimum = item->hypothetical;
    }
    float y = top;
    uint32_t line_start = 0;
    while (line_start < used) {
        // Collect a line.
        uint32_t line_end = line_start;
        float total = 0;
        while (line_end < used) {
            float add = items[line_end].hypothetical + (line_end > line_start ? main_gap : 0);
            if (computed->flex_wrap && line_end > line_start && total + add > available)
                break;
            total += add;
            line_end++;
        }
        // Resolving flexible lengths (CSS Flexbox 9.7): the free space is shared by grow (or
        // shrink x hypothetical) factor; an item its max or min clamps is frozen there and the
        // rest is shared again among the others, until a round clamps nothing. One round gave
        // a clamped item's leftover to justify-content (bug hunt m17 F13: max-width: 50px next
        // to a flex: 1 sibling left that sibling 200 of 350 px). Factors that sum below 1 still
        // take all of the free space, as before (the standard gives them that fraction).
        int growing = available - total > 0;
        for (uint32_t index = line_start; index < line_end; index++) {
            items[index].outer = items[index].hypothetical;
            items[index].frozen = 0;
        }
        for (uint32_t round = 0; round <= line_end - line_start; round++) {
            float free_space = available - total;
            float factor_sum = 0;
            for (uint32_t index = line_start; index < line_end; index++) {
                const FlexItem *item = &items[index];
                if (item->frozen) {
                    free_space -= item->outer - item->hypothetical;
                    continue;
                }
                factor_sum += growing ? item->computed->flex_grow : item->computed->flex_shrink * item->hypothetical;
            }
            float violation = 0;
            for (uint32_t index = line_start; index < line_end; index++) {
                FlexItem *item = &items[index];
                if (item->frozen)
                    continue;
                float target = item->hypothetical;
                if (growing && free_space > 0 && factor_sum > 0)
                    target += free_space * item->computed->flex_grow / factor_sum;
                else if (!growing && free_space < 0 && factor_sum > 0)
                    target += free_space * item->computed->flex_shrink * item->hypothetical / factor_sum;
                float clamped = target;
                if (clamped > item->maximum)
                    clamped = item->maximum;
                if (clamped < item->minimum)
                    clamped = item->minimum;
                if (clamped < item->frame)
                    clamped = item->frame;
                violation += clamped - target;
                item->outer = clamped;
                // Kept for this round's freezing decision: which way it was clamped.
                item->frozen = clamped > target ? -1 : clamped < target ? -2 : 0;
            }
            // A positive total violation freezes the items clamped up (min), a negative one
            // those clamped down (max), none freezes everything: the sizes are final.
            int done = 1;
            for (uint32_t index = line_start; index < line_end; index++) {
                FlexItem *item = &items[index];
                if (item->frozen > 0)
                    continue;
                int clamped_up = item->frozen == -1;
                int clamped_down = item->frozen == -2;
                if (violation == 0 || (violation > 0 && clamped_up) || (violation < 0 && clamped_down)) {
                    item->frozen = 1;
                } else {
                    item->frozen = 0;
                    done = 0;
                }
            }
            if (done)
                break;
        }
        // Cross sizes at the final widths.
        float line_cross = 0;
        float used_main = 0;
        for (uint32_t index = line_start; index < line_end; index++) {
            FlexItem *item = &items[index];
            float right;
            flex_item_layout(layout, item, style, 0, 0, item->outer, item->outer - item->frame, 1, &item->cross, &right);
            if (item->cross > line_cross)
                line_cross = item->cross;
            used_main += item->outer;
        }
        // A single-line container: a definite height is its line's cross size, else the line is
        // clamped to its min-height and max-height (CSS Flexbox 9.4 step 15; containing_height
        // is the container's here).
        if (!computed->flex_wrap && layout->containing_height >= 0)
            line_cross = layout->containing_height;
        else if (!computed->flex_wrap && line_cross < flex_min_height)
            line_cross = flex_min_height;
        if (!computed->flex_wrap && flex_max_height >= 0 && line_cross > flex_max_height)
            line_cross = flex_max_height;
        uint32_t n = line_end - line_start;
        float leftover = available - used_main - main_gap * (float)(n - 1);
        float offset = 0;
        float between = main_gap;
        // Auto margins take the free space before justify-content does (CSS Flexbox 8.1):
        // margin-left: auto pushes an item, and those after it, to the end of the line.
        uint32_t auto_margins = 0;
        for (uint32_t index = line_start; index < line_end; index++) {
            auto_margins += items[index].computed->margin[SIDE_LEFT].kind == LENGTH_AUTO;
            auto_margins += items[index].computed->margin[SIDE_RIGHT].kind == LENGTH_AUTO;
        }
        float auto_share = 0;
        if (leftover > 0 && auto_margins > 0 && !layout->measuring) {
            auto_share = leftover / (float)auto_margins;
            leftover = 0;
        }
        // A measure wants the items' extent, not where they would sit in a million px.
        if (leftover > 0 && !layout->measuring) {
            switch (computed->justify_content) {
            case ALIGN_FLEX_END:
                offset = leftover;
                break;
            case ALIGN_CENTER:
                offset = leftover / 2;
                break;
            case ALIGN_SPACE_BETWEEN:
                between += n > 1 ? leftover / (float)(n - 1) : 0;
                break;
            case ALIGN_SPACE_AROUND:
                offset = leftover / (float)n / 2;
                between += leftover / (float)n;
                break;
            case ALIGN_SPACE_EVENLY:
                offset = leftover / (float)(n + 1);
                between += leftover / (float)(n + 1);
                break;
            default:
                break;
            }
        }
        int reverse = computed->flex_direction == FLEX_ROW_REVERSE && !layout->measuring;
        float x = reverse ? left + available - offset : left + offset;
        for (uint32_t index = line_start; index < line_end; index++) {
            FlexItem *item = &items[index];
            uint8_t align = item->computed->align_self != ALIGN_AUTO ? item->computed->align_self : computed->align_items;
            float item_y = y;
            if (align == ALIGN_CENTER)
                item_y += (line_cross - item->cross) / 2;
            else if (align == ALIGN_FLEX_END)
                item_y += line_cross - item->cross;
            float leading = item->computed->margin[reverse ? SIDE_RIGHT : SIDE_LEFT].kind == LENGTH_AUTO ? auto_share : 0;
            float trailing = item->computed->margin[reverse ? SIDE_LEFT : SIDE_RIGHT].kind == LENGTH_AUTO ? auto_share : 0;
            x = reverse ? x - leading : x + leading;
            float item_x = reverse ? x - item->outer : x;
            float height;
            float right;
            // Not inside a measure: the measure cache keys a node's result without the stretch.
            int stretch = (align == ALIGN_AUTO || align == ALIGN_STRETCH) && !layout->measuring && !item->anonymous && item->computed->height.kind == LENGTH_AUTO &&
                          item->computed->margin[SIDE_TOP].kind != LENGTH_AUTO && item->computed->margin[SIDE_BOTTOM].kind != LENGTH_AUTO;
            if (stretch) {
                layout->stretch_node = item->node;
                layout->stretch_height = line_cross;
                layout->stretch_definite = !computed->flex_wrap && layout->containing_height >= 0;
            }
            flex_item_layout(layout, item, style, item_x, item_y, item->outer, item->outer - item->frame, 0, &height, &right);
            layout->stretch_node = NODE_NONE;
            x = reverse ? item_x - between - trailing : x + item->outer + between + trailing;
        }
        y += line_cross;
        line_start = line_end;
        if (line_start < used)
            y += cross_gap;
    }
    layout->cursor_y = y;
    arena_release(layout->frame, items);
}

// ---- grid (#125) ------------------------------------------------------------------------------
//
// The subset style.h's GridStyle describes, in one pass: place the items (named areas, line
// numbers, then the rest row by row), size the columns, lay each item out at its columns'
// width to size the rows, then lay the items out in their areas. Columns: a fixed track takes
// its size; auto and content tracks take their single-column items' max-content (between the
// min-content and max-content of all of them when that does not fit); fr tracks share what is
// left. Rows: fixed rows take their size, the rest their tallest single-row item; an item
// spanning rows grows the last one it covers; fr rows share a definite height's leftover.
// Items stretch to their area's height unless aligned otherwise; justify-self is not done
// (an item with a width sits at its area's start). Implicit tracks are auto.

#define GRID_ROW_LIMIT 1000u

typedef struct GridItem {
    FlexItem item;  // what flex_item_layout lays out (an element, or a run of text)
    uint32_t row_start;
    uint32_t row_end;
    uint32_t column_start;
    uint32_t column_end;
    float height;   // outer height at its columns' width
} GridItem;

// A side's track range from its lines (style.h GridStyle.lines/spans) over count explicit
// tracks: 1 if definite (*start set, *end exclusive), 0 if it has to be auto-placed (*span set).
static int grid_axis(const GridStyle *grid, int start_side, uint32_t count, uint32_t *start, uint32_t *end, uint32_t *span)
{
    int16_t start_line = grid ? grid->lines[start_side] : 0;
    int16_t end_line = grid ? grid->lines[start_side + 2] : 0;
    uint32_t start_span = grid ? grid->spans[start_side] : 0;
    uint32_t end_span = grid ? grid->spans[start_side + 2] : 0;
    // A line as a track edge index: 1 is the first edge, -1 the last explicit one.
    int64_t first = start_line > 0 ? start_line - 1 : start_line < 0 ? (int64_t)count + 1 + start_line : -1;
    int64_t last = end_line > 0 ? end_line - 1 : end_line < 0 ? (int64_t)count + 1 + end_line : -1;
    if (start_line != 0 && first < 0)
        first = 0;
    if (end_line != 0 && last < 0)
        last = 0;
    *span = start_span ? start_span : end_span ? end_span : 1;
    if (first >= 0 && last >= 0) {
        if (last < first) {
            int64_t swap = first;
            first = last;
            last = swap;
        }
        if (last == first)
            last = first + 1;
    } else if (first >= 0) {
        last = first + (end_span ? end_span : 1);
    } else if (last >= 0) {
        first = last - (start_span ? start_span : 1);
        if (first < 0)
            first = 0;
        if (last <= first)
            last = first + 1;
    } else {
        return 0;
    }
    *start = (uint32_t)first;
    *end = (uint32_t)last;
    return 1;
}

static int grid_free(const uint8_t *taken, uint32_t rows, uint32_t columns, uint32_t row, uint32_t column, uint32_t row_span, uint32_t column_span)
{
    if (column + column_span > columns || row + row_span > rows)
        return 0;
    for (uint32_t at_row = row; at_row < row + row_span; at_row++) {
        for (uint32_t at_column = column; at_column < column + column_span; at_column++) {
            if (taken[at_row * columns + at_column])
                return 0;
        }
    }
    return 1;
}

static void grid_take(uint8_t *taken, uint32_t rows, uint32_t columns, const GridItem *item)
{
    for (uint32_t row = item->row_start; row < item->row_end && row < rows; row++) {
        for (uint32_t column = item->column_start; column < item->column_end && column < columns; column++)
            taken[row * columns + column] = 1;
    }
}

// An item's outer min-content (minimum 1) or max-content width, as layout_flex measures them.
static float grid_contribution(Layout *layout, const FlexItem *item, const Style *style, float available, int minimum)
{
    float left_part;
    float frame = horizontal_frame(item->computed, available, &left_part);
    if (!minimum)
        return flex_item_max_content(layout, item, style, UNBOUNDED_WIDTH) + frame;
    if (!item->anonymous && definite_length(&item->computed->width, available))
        return content_width_for(layout, item->node, style, item->computed, available, available) + frame;
    float height;
    float right;
    int saved_min_content = layout->min_content;
    layout->min_content = 1;
    flex_item_layout(layout, item, style, 0, 0, 1 + frame, 1, 1, &height, &right);
    layout->min_content = saved_min_content;
    return (right > left_part ? right - left_part : 0) + frame;
}

// The explicit tracks of one axis into tracks[], auto-fill repeats expanded for `available`.
static uint32_t grid_tracks(const GridTracks *list, float available, float gap, int unbounded, GridTrack *tracks)
{
    if (!list)
        return 0;
    uint32_t repetitions = 1;
    if (list->repeat_count) {
        float repeated = 0;
        float others = 0;
        for (uint32_t index = 0; index < list->count; index++) {
            const GridTrack *track = &list->tracks[index];
            const GridSize *size = track->maximum.kind == GRID_SIZE_FIXED ? &track->maximum : &track->minimum;
            float px = size->kind == GRID_SIZE_FIXED ? size->px + size->percent / 100 * (unbounded ? 0 : available) : 0;
            if (index >= list->repeat_start && index < (uint32_t)list->repeat_start + list->repeat_count)
                repeated += px + gap;
            else
                others += px + gap;
        }
        if (!unbounded && repeated > 0) {
            float room = available + gap - others;
            repetitions = room > repeated ? (uint32_t)(room / repeated) : 1;
        }
        uint32_t limit = (GRID_TRACK_LIMIT - (list->count - list->repeat_count)) / list->repeat_count;
        if (repetitions > limit)
            repetitions = limit;
        if (repetitions < 1)
            repetitions = 1;
    }
    uint32_t count = 0;
    for (uint32_t index = 0; index < list->count; index++) {
        int repeated = list->repeat_count && index >= list->repeat_start && index < (uint32_t)list->repeat_start + list->repeat_count;
        if (repeated && index == list->repeat_start) {
            for (uint32_t repetition = 0; repetition < repetitions; repetition++) {
                for (uint32_t inner = 0; inner < list->repeat_count && count < GRID_TRACK_LIMIT; inner++)
                    tracks[count++] = list->tracks[list->repeat_start + inner];
            }
        }
        if (!repeated && count < GRID_TRACK_LIMIT)
            tracks[count++] = list->tracks[index];
    }
    return count;
}

static void layout_grid(Layout *layout, uint32_t node, const Style *style, const ComputedStyle *computed)
{
    const Document *document = layout->document;
    const GridStyle *grid = computed->grid_style;
    float left = layout->line_left;
    float available = layout->line_width;
    int unbounded = available >= UNBOUNDED_WIDTH / 2;
    float top = layout->cursor_y + layout->pending_margin;
    layout->pending_margin = 0;
    layout->pending_negative = 0;
    float column_gap = resolve_length(&computed->column_gap, unbounded ? 0 : available);
    float row_gap = resolve_length(&computed->row_gap, unbounded ? 0 : available);
    if (column_gap < 0)
        column_gap = 0;
    if (row_gap < 0)
        row_gap = 0;
    // Explicit tracks; the area map can add columns and rows (auto ones).
    GridTrack columns[GRID_TRACK_LIMIT];
    GridTrack explicit_rows[GRID_TRACK_LIMIT];
    uint32_t column_count = grid_tracks(grid ? grid->columns : NULL, available, column_gap, unbounded, columns);
    uint32_t explicit_row_count = grid_tracks(grid ? grid->rows : NULL, available, row_gap, 1, explicit_rows);
    const GridAreas *areas = grid ? grid->areas : NULL;
    static const GridTrack auto_track = {{GRID_SIZE_AUTO, 0, 0}, {GRID_SIZE_AUTO, 0, 0}};
    while (areas && column_count < areas->columns && column_count < GRID_TRACK_LIMIT)
        columns[column_count++] = auto_track;
    while (areas && explicit_row_count < areas->rows && explicit_row_count < GRID_TRACK_LIMIT)
        explicit_rows[explicit_row_count++] = auto_track;
    uint32_t explicit_columns = column_count;
    // The items, as layout_flex collects them (text runs are anonymous items).
    uint32_t count = 0;
    for (uint32_t child = document_composed_first_child(document, node); child != NODE_NONE; child = document->nodes[child].next_sibling)
        count += document->nodes[child].kind == NODE_ELEMENT || document->nodes[child].kind == NODE_TEXT;
    GridItem *items = count ? arena_alloc(layout->frame, count * sizeof *items) : NULL;
    if (count && !items)
        return;
    ComputedStyle anonymous = *computed;
    for (int side = 0; side < 4; side++) {
        anonymous.margin[side] = (Length){0, 0, LENGTH_FIXED};
        anonymous.padding[side] = (Length){0, 0, LENGTH_FIXED};
        anonymous.border_width[side] = 0;
    }
    anonymous.width = (Length){0, 0, LENGTH_AUTO};
    anonymous.height = (Length){0, 0, LENGTH_AUTO};
    anonymous.grid_style = NULL;
    anonymous.align_self = ALIGN_AUTO;
    uint32_t used = 0;
    for (uint32_t child = document_composed_first_child(document, node); child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_TEXT) {
            uint32_t end = child;
            int blank = 1;
            while (end != NODE_NONE && document->nodes[end].kind != NODE_ELEMENT) {
                if (document->nodes[end].kind == NODE_TEXT && !is_blank_text(document, end))
                    blank = 0;
                end = document->nodes[end].next_sibling;
            }
            if (!blank) {
                GridItem *item = &items[used++];
                memset(item, 0, sizeof *item);
                item->item.node = child;
                item->item.anonymous = 1;
                item->item.end = end;
                item->item.computed = &anonymous;
            }
            while (document->nodes[child].next_sibling != end)
                child = document->nodes[child].next_sibling;
            continue;
        }
        if (document->nodes[child].kind != NODE_ELEMENT)
            continue;
        const ComputedStyle *item_style = style_of(document, child);
        if (!item_style || item_style->display == STYLE_DISPLAY_NONE)
            continue;
        if (item_style->position == POSITION_ABSOLUTE || item_style->position == POSITION_FIXED) {
            layout_node(layout, child, style, NULL);  // deferred by layout_node
            continue;
        }
        GridItem *item = &items[used++];
        memset(item, 0, sizeof *item);
        item->item.node = child;
        item->item.end = NODE_NONE;
        item->item.computed = item_style;
        item->item.order = item_style->order;
    }
    // One column, auto rows, every item auto-placed (kagi's grids, most card stacks): item k is
    // row k, each laid out once where it goes, as blocks would be but with the row gap. The
    // column is the container's width (a fixed track: its size); content wider than that
    // overflows instead of widening the column, as the block layout before grid did.
    int single = column_count <= 1 && (!areas || areas->count == 0);
    for (uint32_t row = 0; single && row < explicit_row_count; row++)
        single = explicit_rows[row].minimum.kind == GRID_SIZE_AUTO && explicit_rows[row].maximum.kind == GRID_SIZE_AUTO;
    for (uint32_t index = 0; single && index < used; index++) {
        const GridStyle *placement = items[index].item.anonymous ? NULL : items[index].item.computed->grid_style;
        single = !placement || (!placement->area_name && placement->lines[0] == 0 && placement->lines[1] == 0 && placement->lines[2] == 0 &&
                                placement->lines[3] == 0 && placement->spans[0] <= 1 && placement->spans[1] <= 1 && placement->spans[2] <= 1 &&
                                placement->spans[3] <= 1);
    }
    if (single && column_count == 1) {
        const GridTrack *track = &columns[0];
        single = track->maximum.kind == GRID_SIZE_FR || (track->maximum.kind == GRID_SIZE_AUTO && track->minimum.kind == GRID_SIZE_AUTO) ||
                 (track->maximum.kind == GRID_SIZE_FIXED && track->minimum.kind == GRID_SIZE_FIXED);
    }
    if (single) {
        float width = available;
        if (column_count == 1 && columns[0].maximum.kind == GRID_SIZE_FIXED)
            width = columns[0].maximum.px + columns[0].maximum.percent / 100 * (unbounded ? 0 : available);
        float y = top;
        for (uint32_t index = 0; index < used; index++) {
            float height;
            float right;
            uint32_t saved_flex_item = layout->flex_item;
            flex_item_layout(layout, &items[index].item, style, left, y, width, -1, 0, &height, &right);
            layout->flex_item = saved_flex_item;
            y += height + (index + 1 < used ? row_gap : 0);
        }
        layout->cursor_y = y;
        arena_release(layout->frame, items);
        return;
    }
    // Placement. Areas and definite lines first, then the rest row by row (order: document
    // order; the order property is not applied to placement).
    uint32_t row_count = explicit_row_count;
    uint8_t *taken = NULL;
    uint32_t taken_rows = 0;
    uint8_t *placed = used ? arena_alloc(layout->frame, used) : NULL;
    if (used && !placed) {
        arena_release(layout->frame, items);
        return;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t index = 0; index < used; index++) {
            GridItem *item = &items[index];
            const GridStyle *placement = item->item.anonymous ? NULL : item->item.computed->grid_style;
            if (pass == 0) {
                placed[index] = 0;
                const GridArea *area = NULL;
                for (uint32_t at = 0; placement && placement->area_name && areas && at < areas->count && !area; at++) {
                    if (areas->areas[at].name == placement->area_name || strcmp(areas->areas[at].name, placement->area_name) == 0)
                        area = &areas->areas[at];
                }
                uint32_t row_span;
                uint32_t column_span;
                if (area) {
                    item->row_start = area->row_start;
                    item->row_end = area->row_end;
                    item->column_start = area->column_start;
                    item->column_end = area->column_end;
                    placed[index] = 1;
                } else if (grid_axis(placement, GRID_ROW_START, explicit_row_count, &item->row_start, &item->row_end, &row_span) &&
                           grid_axis(placement, GRID_COLUMN_START, explicit_columns, &item->column_start, &item->column_end, &column_span)) {
                    placed[index] = 1;
                }
                if (placed[index]) {
                    if (item->column_end > GRID_TRACK_LIMIT) {
                        item->column_end = GRID_TRACK_LIMIT;
                        if (item->column_start >= item->column_end)
                            item->column_start = item->column_end - 1;
                    }
                    if (item->row_end > GRID_ROW_LIMIT) {
                        item->row_end = GRID_ROW_LIMIT;
                        if (item->row_start >= item->row_end)
                            item->row_start = item->row_end - 1;
                    }
                    while (column_count < item->column_end)
                        columns[column_count++] = auto_track;
                    if (row_count < item->row_end)
                        row_count = item->row_end;
                }
                continue;
            }
            if (!taken) {
                // The definite items are known: make the occupancy map.
                if (column_count == 0)
                    columns[column_count++] = auto_track;
                for (uint32_t at = 0; at < used; at++) {
                    if (!placed[at])
                        continue;
                    if (items[at].column_end > column_count)
                        items[at].column_end = column_count;
                }
                // Rows the auto-placed items can reach: past every definite one, one row
                // (or span) per item at most.
                uint64_t reach = row_count;
                for (uint32_t at = 0; at < used; at++) {
                    if (placed[at])
                        continue;
                    uint32_t unused_start;
                    uint32_t unused_end;
                    uint32_t span;
                    const GridStyle *other = items[at].item.anonymous ? NULL : items[at].item.computed->grid_style;
                    reach += grid_axis(other, GRID_ROW_START, explicit_row_count, &unused_start, &unused_end, &span) ? unused_end : span;
                }
                taken_rows = reach < GRID_ROW_LIMIT ? (uint32_t)reach : GRID_ROW_LIMIT;
                taken = arena_alloc(layout->frame, (size_t)taken_rows * column_count);
                if (!taken) {
                    // Out of memory: one row each, stacked below the rest, as blocks would.
                    for (uint32_t at = 0; at < used; at++) {
                        if (placed[at])
                            continue;
                        items[at].row_start = row_count < GRID_ROW_LIMIT ? row_count++ : GRID_ROW_LIMIT - 1;
                        items[at].row_end = items[at].row_start + 1;
                        items[at].column_start = 0;
                        items[at].column_end = column_count;
                        placed[at] = 1;
                    }
                    break;
                }
                memset(taken, 0, (size_t)taken_rows * column_count);
                for (uint32_t at = 0; at < used; at++) {
                    if (placed[at])
                        grid_take(taken, taken_rows, column_count, &items[at]);
                }
            }
            if (placed[index])
                continue;
            uint32_t row_start;
            uint32_t row_end;
            uint32_t row_span;
            uint32_t column_start;
            uint32_t column_end;
            uint32_t column_span;
            int row_definite = grid_axis(placement, GRID_ROW_START, explicit_row_count, &row_start, &row_end, &row_span);
            int column_definite = grid_axis(placement, GRID_COLUMN_START, explicit_columns, &column_start, &column_end, &column_span);
            if (row_definite)
                row_span = row_end - row_start;
            if (column_definite)
                column_span = column_end - column_start;
            if (column_span > column_count)
                column_span = column_count;
            if (row_span > taken_rows)
                row_span = taken_rows;
            int found = 0;
            for (uint32_t row = row_definite ? row_start : 0; !found && row + row_span <= taken_rows; row++) {
                for (uint32_t column = column_definite ? column_start : 0; !found && column + column_span <= column_count; column++) {
                    if (grid_free(taken, taken_rows, column_count, row, column, row_span, column_span)) {
                        item->row_start = row;
                        item->column_start = column;
                        found = 1;
                    }
                    if (column_definite)
                        break;
                }
                if (row_definite)
                    break;
            }
            if (!found) {
                // No room inside the limit: over the last row (drawn on top of what is there).
                item->row_start = row_definite ? row_start : taken_rows - row_span;
                item->column_start = column_definite && column_start + column_span <= column_count ? column_start : 0;
            }
            item->row_end = item->row_start + row_span;
            item->column_end = item->column_start + column_span;
            placed[index] = 1;
            grid_take(taken, taken_rows, column_count, item);
            if (row_count < item->row_end)
                row_count = item->row_end;
        }
    }
    if (column_count == 0)
        columns[column_count++] = auto_track;
    for (uint32_t index = 0; index < used; index++) {
        if (items[index].column_end > column_count)
            items[index].column_end = column_count;
        if (items[index].column_start >= items[index].column_end)
            items[index].column_start = items[index].column_end - 1;
    }
    // Column sizes.
    float column_size[GRID_TRACK_LIMIT];
    float column_base[GRID_TRACK_LIMIT];
    float column_limit[GRID_TRACK_LIMIT];
    float fr_total = 0;
    float base_total = 0;
    float limit_total = 0;
    for (uint32_t column = 0; column < column_count; column++) {
        const GridTrack *track = &columns[column];
        float minimum_content = 0;
        float maximum_content = 0;
        int needs_content = track->minimum.kind != GRID_SIZE_FIXED || (track->maximum.kind != GRID_SIZE_FIXED && track->maximum.kind != GRID_SIZE_FR) ||
                            (track->maximum.kind == GRID_SIZE_FR && unbounded);
        for (uint32_t index = 0; needs_content && index < used; index++) {
            GridItem *item = &items[index];
            if (item->column_start != column || item->column_end != column + 1)
                continue;
            float minimum = grid_contribution(layout, &item->item, style, unbounded ? 0 : available, 1);
            // An fr track's max-content is never read (fr shares the space instead).
            int flexible = track->maximum.kind == GRID_SIZE_FR && !unbounded && track->minimum.kind != GRID_SIZE_MAX_CONTENT;
            float maximum = flexible ? minimum : grid_contribution(layout, &item->item, style, unbounded ? 0 : available, 0);
            if (minimum > minimum_content)
                minimum_content = minimum;
            if (maximum > maximum_content)
                maximum_content = maximum;
        }
        if (maximum_content < minimum_content)
            maximum_content = minimum_content;
        const GridSize *low = &track->minimum;
        const GridSize *high = &track->maximum;
        float base = low->kind == GRID_SIZE_FIXED ? low->px + low->percent / 100 * (unbounded ? 0 : available)
                     : low->kind == GRID_SIZE_MAX_CONTENT ? maximum_content : minimum_content;
        float limit = high->kind == GRID_SIZE_FIXED ? high->px + high->percent / 100 * (unbounded ? 0 : available)
                      : high->kind == GRID_SIZE_MIN_CONTENT ? minimum_content : maximum_content;
        if (base < 0)
            base = 0;
        if (limit < base)
            limit = base;
        column_base[column] = base;
        column_limit[column] = limit;
        if (high->kind == GRID_SIZE_FR && !unbounded) {
            fr_total += high->px;
            base_total += base;
        } else {
            base_total += base;
            limit_total += limit - base;
        }
    }
    float gaps = column_gap * (float)(column_count - 1);
    float room = available - gaps - base_total;
    float grow = limit_total > 0 ? (room >= limit_total ? 1 : room > 0 ? room / limit_total : 0) : 0;
    if (unbounded)
        grow = 1;
    for (uint32_t column = 0; column < column_count; column++) {
        int flexible = columns[column].maximum.kind == GRID_SIZE_FR && !unbounded;
        column_size[column] = flexible ? column_base[column] : column_base[column] + (column_limit[column] - column_base[column]) * grow;
    }
    if (fr_total > 0) {
        // fr shares what the other tracks left (their own minimums count as taken).
        float free_space = available - gaps;
        float fixed = 0;
        for (uint32_t column = 0; column < column_count; column++) {
            if (columns[column].maximum.kind != GRID_SIZE_FR)
                fixed += column_size[column];
        }
        free_space -= fixed;
        float unit = fr_total >= 1 ? free_space / fr_total : free_space;
        for (uint32_t column = 0; column < column_count; column++) {
            if (columns[column].maximum.kind != GRID_SIZE_FR)
                continue;
            float share = unit * columns[column].maximum.px;
            column_size[column] = share > column_base[column] ? share : column_base[column];
        }
    }
    // No fr track: auto tracks stretch over what is left (justify-content: normal), equally.
    if (fr_total == 0 && !unbounded) {
        float used_width = gaps;
        uint32_t auto_count = 0;
        for (uint32_t column = 0; column < column_count; column++) {
            used_width += column_size[column];
            auto_count += columns[column].maximum.kind == GRID_SIZE_AUTO;
        }
        float leftover = available - used_width;
        for (uint32_t column = 0; leftover > 0 && auto_count > 0 && column < column_count; column++) {
            if (columns[column].maximum.kind == GRID_SIZE_AUTO)
                column_size[column] += leftover / (float)auto_count;
        }
    }
    float column_offset[GRID_TRACK_LIMIT + 1];
    column_offset[0] = 0;
    for (uint32_t column = 0; column < column_count; column++)
        column_offset[column + 1] = column_offset[column] + column_size[column] + (column + 1 < column_count ? column_gap : 0);
    // Row sizes: each item's height at its columns' width.
    if (row_count == 0)
        row_count = 1;
    float *row_size = arena_alloc(layout->frame, (size_t)row_count * 2 * sizeof *row_size);
    if (!row_size) {
        arena_release(layout->frame, items);
        return;
    }
    float *row_offset = row_size + row_count;
    float definite_height = layout->containing_height;
    float row_fr_total = 0;
    for (uint32_t row = 0; row < row_count; row++) {
        const GridTrack *track = row < explicit_row_count ? &explicit_rows[row] : &auto_track;
        row_size[row] = 0;
        if (track->maximum.kind == GRID_SIZE_FIXED && track->minimum.kind == GRID_SIZE_FIXED)
            row_size[row] = track->maximum.px + (definite_height >= 0 ? track->maximum.percent / 100 * definite_height : 0);
        if (track->maximum.kind == GRID_SIZE_FR)
            row_fr_total += track->maximum.px;
    }
    for (uint32_t index = 0; index < used; index++) {
        GridItem *item = &items[index];
        float width = column_offset[item->column_end] - column_offset[item->column_start] -
                      (item->column_end < column_count ? column_gap : 0);
        float right;
        flex_item_layout(layout, &item->item, style, 0, 0, width, -1, 1, &item->height, &right);
    }
    for (int spanning = 0; spanning < 2; spanning++) {
        for (uint32_t index = 0; index < used; index++) {
            GridItem *item = &items[index];
            uint32_t span = item->row_end - item->row_start;
            if ((span == 1) == (spanning == 1) || item->row_start >= row_count)
                continue;
            float have = 0;
            uint32_t grow_row = item->row_end - 1;
            for (uint32_t row = item->row_start; row < item->row_end && row < row_count; row++) {
                have += row_size[row] + (row + 1 < item->row_end ? row_gap : 0);
                const GridTrack *track = row < explicit_row_count ? &explicit_rows[row] : &auto_track;
                if (track->maximum.kind != GRID_SIZE_FIXED)
                    grow_row = row;
            }
            const GridTrack *grown = grow_row < explicit_row_count ? &explicit_rows[grow_row] : &auto_track;
            if (item->height > have && grow_row < row_count && grown->maximum.kind != GRID_SIZE_FIXED)
                row_size[grow_row] += item->height - have;
        }
    }
    if (row_fr_total > 0 && definite_height >= 0) {
        float total = row_gap * (float)(row_count - 1);
        for (uint32_t row = 0; row < row_count; row++)
            total += row_size[row];
        float leftover = definite_height - total;
        for (uint32_t row = 0; leftover > 0 && row < row_count && row < explicit_row_count; row++) {
            if (explicit_rows[row].maximum.kind == GRID_SIZE_FR)
                row_size[row] += leftover * explicit_rows[row].maximum.px / (row_fr_total >= 1 ? row_fr_total : 1);
        }
    }
    float y = top;
    for (uint32_t row = 0; row < row_count; row++) {
        row_offset[row] = y - top;
        y += row_size[row] + (row + 1 < row_count ? row_gap : 0);
    }
    // The items in their areas.
    for (uint32_t index = 0; index < used; index++) {
        GridItem *item = &items[index];
        if (item->row_start >= row_count)
            continue;
        uint32_t last_row = item->row_end <= row_count ? item->row_end - 1 : row_count - 1;
        float area_top = top + row_offset[item->row_start];
        float area_height = row_offset[last_row] + row_size[last_row] - row_offset[item->row_start];
        float area_x = left + column_offset[item->column_start];
        float area_width = column_offset[item->column_end] - column_offset[item->column_start] - (item->column_end < column_count ? column_gap : 0);
        const ComputedStyle *item_style = item->item.computed;
        uint8_t align = item_style->align_self != ALIGN_AUTO ? item_style->align_self : computed->align_items;
        float item_y = area_top;
        if (align == ALIGN_CENTER)
            item_y += (area_height - item->height) / 2;
        else if (align == ALIGN_FLEX_END)
            item_y += area_height - item->height;
        int stretch = (align == ALIGN_AUTO || align == ALIGN_STRETCH) && !layout->measuring && !item->item.anonymous &&
                      item_style->height.kind == LENGTH_AUTO && item_style->margin[SIDE_TOP].kind != LENGTH_AUTO &&
                      item_style->margin[SIDE_BOTTOM].kind != LENGTH_AUTO;
        if (stretch) {
            layout->stretch_node = item->item.node;
            layout->stretch_height = area_height;
            layout->stretch_definite = 0;
        }
        float height;
        float right;
        uint32_t saved_flex_item = layout->flex_item;
        flex_item_layout(layout, &item->item, style, area_x, item_y, area_width, -1, 0, &height, &right);
        layout->flex_item = saved_flex_item;
        layout->stretch_node = NODE_NONE;
    }
    layout->cursor_y = y;
    arena_release(layout->frame, row_size);
    arena_release(layout->frame, taken);
    arena_release(layout->frame, placed);
    arena_release(layout->frame, items);
}

// ---- positioned boxes -----------------------------------------------------------------------

static uint32_t push_positioned(Layout *layout, float x, float y, float width)
{
    if (layout->positioned_count == layout->positioned_capacity) {
        uint32_t capacity = layout->positioned_capacity ? layout->positioned_capacity * 2 : 16;
        PositionedBox *grown = arena_resize(layout->frame, layout->positioned, capacity * sizeof *grown);
        if (!grown)
            return UINT32_MAX;
        layout->positioned = grown;
        layout->positioned_capacity = capacity;
    }
    PositionedBox *box = &layout->positioned[layout->positioned_count];
    box->x = x;
    box->y = y;
    box->width = width;
    box->height = 0;
    box->clips = 0;
    box->outer_clip = layout->clip_top;
    return layout->positioned_count++;
}

// More boxes than this paint in flow order past it: 56 bytes of frame arena each.
#define PAINT_SEGMENT_LIMIT 65536u

// A PaintSegment for node, a child of the open one, when CSS paints the box out of flow order
// (or always: a deferred box is laid out after the flow and needs one to get back to its place).
// UINT32_MAX when output is off (a measure or a hit test: nothing to order), when the box paints
// in flow order, or past the limit (it then paints where layout wrote it).
static uint32_t paint_segment_open(Layout *layout, uint32_t node, const ComputedStyle *computed, int always)
{
    if (layout->hit_testing)
        return UINT32_MAX;
    int positioned = computed->position != POSITION_STATIC;
    int translated = computed->translate_x.px != 0 || computed->translate_x.percent != 0 || computed->translate_y.px != 0 ||
                     computed->translate_y.percent != 0;
    // z-index applies to positioned boxes and to flex items.
    int stacked = (positioned || layout->flex_item == node) && !computed->z_index_auto;
    if (!always && !positioned && !stacked && computed->opacity >= 1 && !translated)
        return UINT32_MAX;
    if (layout->segment_count >= PAINT_SEGMENT_LIMIT)
        return UINT32_MAX;
    if (layout->segment_count == layout->segment_capacity) {
        uint32_t capacity = layout->segment_capacity ? layout->segment_capacity * 2 : 64;
        PaintSegment *grown = arena_resize(layout->frame, layout->segments, (size_t)capacity * sizeof *grown);
        if (!grown)
            return UINT32_MAX;
        layout->segments = grown;
        layout->segment_capacity = capacity;
    }
    PaintSegment *segment = &layout->segments[layout->segment_count];
    segment->start = SIZE_MAX;
    segment->clip = UINT32_MAX;
    segment->content = SIZE_MAX;
    segment->tail = SIZE_MAX;
    segment->end = SIZE_MAX;
    segment->parent = layout->open_segment;
    segment->node = node;
    segment->z = stacked ? computed->z_index : 0;
    // Fixed and sticky boxes form stacking contexts whatever their z-index, as browsers do.
    segment->context = stacked || computed->position == POSITION_FIXED || computed->position == POSITION_STICKY || computed->opacity < 1 ||
                       translated;
    segment->deferred = (uint8_t)always;
    segment->transparent = computed->opacity <= 0 && !computed->animated;
    // A box with a CSS animation keeps painting opaque, as the opacity-0 rule above lets it: the
    // animation does not run here, and pages fade content in from a low opacity to 1.
    float opacity = computed->opacity;
    segment->alpha = computed->animated || opacity >= 1 ? 255 : opacity <= 0 ? 0 : (uint8_t)(opacity * 255.0f + 0.5f);
    return layout->segment_count++;
}

static void defer_box(Layout *layout, uint32_t node, const Style *parent_style, const ComputedStyle *computed)
{
    if (layout->deferred_count == layout->deferred_capacity) {
        uint32_t capacity = layout->deferred_capacity ? layout->deferred_capacity * 2 : 16;
        DeferredBox *grown = arena_resize(layout->frame, layout->deferred, capacity * sizeof *grown);
        if (!grown)
            return;
        layout->deferred = grown;
        layout->deferred_capacity = capacity;
    }
    DeferredBox *box = &layout->deferred[layout->deferred_count++];
    box->node = node;
    box->containing = computed->position == POSITION_FIXED ? layout->fixed_containing : layout->containing;
    box->static_x = layout->line_left + (layout->line_item_count ? layout->line_x : 0);
    box->static_y = layout->cursor_y + layout->pending_margin;
    box->style = *parent_style;
    box->clip_right = layout->clip_right;
    // Made here, where the box sits in the tree, so tree order among segments is index order.
    box->segment = paint_segment_open(layout, node, computed, 1);
}

// Moves every display item written from offset on by (dx, dy): position: relative.
// Moves every op written in [offset, end) by (dx, dy).
static void shift_items(Layout *layout, size_t offset, size_t end, float dx, float dy)
{
    size_t at = offset;
    if (end > layout->length)
        end = layout->length;
    while (at + 8 <= end) {
        uint32_t kind;
        memcpy(&kind, layout->bytes + at, 4);
        size_t size = op_size(layout->bytes, at, end);
        if (size == 0)
            break;
        // A PATH's points are relative to its x, y: they move with them.
        if (kind == DISPLAY_PATTERN) {
            float tile_x;
            float tile_y;
            memcpy(&tile_x, layout->bytes + at + 20, 4);
            memcpy(&tile_y, layout->bytes + at + 24, 4);
            put_f32(layout->bytes + at + 20, tile_x + dx);
            put_f32(layout->bytes + at + 24, tile_y + dy);
        } else if (kind != DISPLAY_TEXT && kind != DISPLAY_LINK && kind != DISPLAY_RECT && kind != DISPLAY_IMAGE && kind != DISPLAY_CLIP_PUSH &&
                   kind != DISPLAY_PATH && kind != DISPLAY_VIDEO) {
            at += size;  // CLIP_POP, LAYER: nothing to move
            continue;
        }
        float x;
        float y;
        memcpy(&x, layout->bytes + at + 4, 4);
        memcpy(&y, layout->bytes + at + 8, 4);
        put_f32(layout->bytes + at + 4, x + dx);
        put_f32(layout->bytes + at + 8, y + dy);
        at += size;
    }
}

static void emit_clip_push(Layout *layout, float x, float y, float width, float height)
{
    if (!reserve(layout, 20))
        return;
    if (layout->clip_record_count == layout->clip_record_capacity) {
        uint32_t capacity = layout->clip_record_capacity ? layout->clip_record_capacity * 2 : 64;
        ClipRecord *grown = arena_resize(layout->frame, layout->clip_records, (size_t)capacity * sizeof *grown);
        if (grown) {
            layout->clip_records = grown;
            layout->clip_record_capacity = capacity;
        }
    }
    if (layout->clip_record_count < layout->clip_record_capacity) {
        ClipRecord *record = &layout->clip_records[layout->clip_record_count];
        record->offset = layout->length;
        record->parent = layout->clip_top;
        layout->clip_top = layout->clip_record_count++;
    } else {
        layout->clip_records_lost = 1;  // out of memory: paint_reorder leaves the list in flow order
    }
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_CLIP_PUSH);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_f32(output + 12, width);
    put_f32(output + 16, height);
    layout->length += 20;
    layout->item_count++;
}

static void emit_marker_op(Layout *layout, uint32_t kind, uint32_t value)
{
    if (!reserve(layout, 8))
        return;
    if (kind == DISPLAY_CLIP_POP && layout->clip_top != UINT32_MAX)
        layout->clip_top = layout->clip_records[layout->clip_top].parent;
    put_u32(layout->bytes + layout->length, kind);
    put_u32(layout->bytes + layout->length + 4, value);
    layout->length += 8;
    layout->item_count++;
}

// ---- frames (m8.3) -------------------------------------------------------------------
//
// ---- inline SVG (#55) ---------------------------------------------------------------------
//
// An <svg> in the page is a replaced box, laid out like an image (is_box 6); its shapes become
// PATH items, one per shape, in paint order. Path data is flattened here, once: every command
// becomes move/line/cubic/close in CSS px relative to the svg box (arcs and quadratics turned
// into cubics, transforms applied), so the shell only replays the floats and the parser lives
// in C where the host tests reach it.
//
// Drawn: path (every command), rect (rx/ry), circle, ellipse, line, polyline, polygon; g, a,
// switch and nested svg as groups; use (#id, a symbol's viewBox fitted to the use's size);
// transform attributes; viewBox with preserveAspectRatio; fill, stroke, stroke-width,
// linecap/linejoin, fill-rule, opacities, from CSS or presentation attributes; currentColor.
// A url(#gradient) paint is drawn as the gradient's first stop color: not a gradient, but an
// icon in its main color beats a missing one. Not drawn: text, images, real gradients,
// patterns, masks, clip paths, markers, filters, dashes.

#define SVG_DEPTH_LIMIT 32
#define SVG_USE_DEPTH_LIMIT 4
// The depth limit does not bound the work: each level may hold any number of uses of the
// level below, and 60 per level drew 60^4 shapes, 6.7 s per layout pass for 3.7 KB of HTML
// (bug hunt m17 F10). A pass visits at most this many svg elements, every svg of the page
// together; past it nothing more is drawn. Big inline charts have tens of thousands.
#define SVG_INSTANCE_LIMIT 100000
#define SVG_PATH_FLOAT_LIMIT (1u << 20)  // per shape; past it the shape is dropped
#define SVG_KAPPA 0.5522847498f          // cubic control distance for a quarter circle
#define SVG_PI 3.14159265358979f

enum { SVG_MOVE = 0, SVG_LINE = 1, SVG_CUBIC = 2, SVG_CLOSE = 3 };
// PATH flags: bit 0 even-odd fill, bits 1-2 LINECAP_*, bits 3-4 LINEJOIN_*.
enum { PATH_EVENODD = 1 };

// x' = a x + c y + e, y' = b x + d y + f.
typedef struct SvgMatrix {
    float a, b, c, d, e, f;
} SvgMatrix;

// One shape's floats while it is built: frame scratch, released after the item is emitted.
typedef struct SvgPath {
    Arena *arena;
    float *data;
    uint32_t count;
    uint32_t capacity;
    int failed;
    SvgMatrix matrix;
} SvgPath;

typedef struct SvgWalk {
    Layout *layout;
    const Document *document;
    float origin_x;
    float origin_y;
    int use_depth;
} SvgWalk;

static const SvgMatrix svg_identity = {1, 0, 0, 1, 0, 0};

// m applied after n: points go through n first.
static SvgMatrix svg_multiply(SvgMatrix m, SvgMatrix n)
{
    SvgMatrix result;
    result.a = m.a * n.a + m.c * n.b;
    result.b = m.b * n.a + m.d * n.b;
    result.c = m.a * n.c + m.c * n.d;
    result.d = m.b * n.c + m.d * n.d;
    result.e = m.a * n.e + m.c * n.f + m.e;
    result.f = m.b * n.e + m.d * n.f + m.f;
    return result;
}

static int svg_is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

// Skips spaces and at most one comma between them (the path grammar's comma-wsp).
static void svg_skip_separator(const char *text, size_t length, size_t *position)
{
    while (*position < length && svg_is_space(text[*position]))
        (*position)++;
    if (*position < length && text[*position] == ',') {
        (*position)++;
        while (*position < length && svg_is_space(text[*position]))
            (*position)++;
    }
}

// One number at *position (after a comma-wsp): "-1.5e3", ".5", and "0.5.5" as two numbers.
// Decoded by hand, not strtof: path data is mostly numbers, and strtof's locale-aware general
// path was most of the svg painting time on github's home page (measured, NOTES.md #55).
// Up to 18 significant digits are kept, which is past float precision.
static int svg_number(const char *text, size_t length, size_t *position, float *value)
{
    static const double powers[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18};
    svg_skip_separator(text, length, position);
    size_t at = *position;
    int negative = 0;
    if (at < length && (text[at] == '+' || text[at] == '-')) {
        negative = text[at] == '-';
        at++;
    }
    uint64_t mantissa = 0;
    int significant = 0;
    int scale = 0;  // decimal exponent the mantissa is off by
    size_t digits = 0;
    while (at < length && text[at] >= '0' && text[at] <= '9') {
        if (significant < 18) {
            mantissa = mantissa * 10 + (uint64_t)(text[at] - '0');
            significant += mantissa != 0;
        } else {
            scale++;
        }
        at++;
        digits++;
    }
    if (at < length && text[at] == '.') {
        at++;
        while (at < length && text[at] >= '0' && text[at] <= '9') {
            if (significant < 18) {
                mantissa = mantissa * 10 + (uint64_t)(text[at] - '0');
                significant += mantissa != 0;
                scale--;
            }
            at++;
            digits++;
        }
    }
    if (digits == 0)
        return 0;
    if (at < length && (text[at] == 'e' || text[at] == 'E')) {
        size_t exponent_at = at + 1;
        int exponent_negative = 0;
        if (exponent_at < length && (text[exponent_at] == '+' || text[exponent_at] == '-')) {
            exponent_negative = text[exponent_at] == '-';
            exponent_at++;
        }
        if (exponent_at < length && text[exponent_at] >= '0' && text[exponent_at] <= '9') {
            int exponent = 0;
            while (exponent_at < length && text[exponent_at] >= '0' && text[exponent_at] <= '9') {
                if (exponent < 1000)
                    exponent = exponent * 10 + (text[exponent_at] - '0');
                exponent_at++;
            }
            scale += exponent_negative ? -exponent : exponent;
            at = exponent_at;
        }
    }
    double number = (double)mantissa;
    while (scale > 18) {
        number *= 1e18;
        scale -= 18;
    }
    while (scale < -18) {
        number /= 1e18;
        scale += 18;
    }
    number = scale >= 0 ? number * powers[scale] : number / powers[-scale];
    *value = (float)(negative ? -number : number);
    *position = at;
    return 1;
}

// An arc flag: one '0' or '1', which may run straight into what follows ("01-2.5").
static int svg_flag(const char *text, size_t length, size_t *position, int *flag)
{
    svg_skip_separator(text, length, position);
    if (*position >= length || (text[*position] != '0' && text[*position] != '1'))
        return 0;
    *flag = text[*position] == '1';
    (*position)++;
    return 1;
}

static void svg_push(SvgPath *path, float value)
{
    if (path->failed)
        return;
    if (path->count == path->capacity) {
        uint32_t capacity = path->capacity ? path->capacity * 2 : 64;
        if (capacity > SVG_PATH_FLOAT_LIMIT) {
            path->failed = 1;
            return;
        }
        float *grown = arena_resize(path->arena, path->data, (size_t)capacity * sizeof *grown);
        if (!grown) {
            path->failed = 1;
            return;
        }
        path->data = grown;
        path->capacity = capacity;
    }
    path->data[path->count++] = value;
}

static void svg_point(SvgPath *path, float x, float y)
{
    const SvgMatrix *m = &path->matrix;
    svg_push(path, m->a * x + m->c * y + m->e);
    svg_push(path, m->b * x + m->d * y + m->f);
}

static void svg_move_to(SvgPath *path, float x, float y)
{
    svg_push(path, SVG_MOVE);
    svg_point(path, x, y);
}

static void svg_line_to(SvgPath *path, float x, float y)
{
    svg_push(path, SVG_LINE);
    svg_point(path, x, y);
}

static void svg_cubic_to(SvgPath *path, float x1, float y1, float x2, float y2, float x, float y)
{
    svg_push(path, SVG_CUBIC);
    svg_point(path, x1, y1);
    svg_point(path, x2, y2);
    svg_point(path, x, y);
}

static void svg_close(SvgPath *path)
{
    svg_push(path, SVG_CLOSE);
}

static float svg_vector_angle(float ux, float uy, float vx, float vy)
{
    return atan2f(ux * vy - uy * vx, ux * vx + uy * vy);
}

// An elliptical arc from (x1, y1) to (x2, y2) as cubics, at most a quarter turn each
// (SVG 2 appendix B.2.4: endpoint to center parameterization, radii scaled up if too small).
static void svg_arc_to(SvgPath *path, float x1, float y1, float rx, float ry, float rotation_degrees, int large, int sweep, float x2, float y2)
{
    if (x1 == x2 && y1 == y2)
        return;
    rx = fabsf(rx);
    ry = fabsf(ry);
    if (rx == 0 || ry == 0) {
        svg_line_to(path, x2, y2);
        return;
    }
    float phi = rotation_degrees * SVG_PI / 180;
    float cos_phi = cosf(phi);
    float sin_phi = sinf(phi);
    float half_dx = (x1 - x2) / 2;
    float half_dy = (y1 - y2) / 2;
    float x1p = cos_phi * half_dx + sin_phi * half_dy;
    float y1p = -sin_phi * half_dx + cos_phi * half_dy;
    float lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1) {
        float scale = sqrtf(lambda);
        rx *= scale;
        ry *= scale;
    }
    float numerator = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    float denominator = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    float coefficient = denominator > 0 && numerator > 0 ? sqrtf(numerator / denominator) : 0;
    if (large == sweep)
        coefficient = -coefficient;
    float cxp = coefficient * rx * y1p / ry;
    float cyp = -coefficient * ry * x1p / rx;
    float cx = cos_phi * cxp - sin_phi * cyp + (x1 + x2) / 2;
    float cy = sin_phi * cxp + cos_phi * cyp + (y1 + y2) / 2;
    float ux = (x1p - cxp) / rx;
    float uy = (y1p - cyp) / ry;
    float vx = (-x1p - cxp) / rx;
    float vy = (-y1p - cyp) / ry;
    float start = svg_vector_angle(1, 0, ux, uy);
    float delta = svg_vector_angle(ux, uy, vx, vy);
    if (!sweep && delta > 0)
        delta -= 2 * SVG_PI;
    else if (sweep && delta < 0)
        delta += 2 * SVG_PI;
    int segments = (int)ceilf(fabsf(delta) / (SVG_PI / 2) - 0.001f);
    if (segments < 1)
        segments = 1;
    float step = delta / (float)segments;
    float handle = 4.0f / 3.0f * tanf(step / 4);
    float angle = start;
    for (int segment = 0; segment < segments; segment++) {
        float cos1 = cosf(angle);
        float sin1 = sinf(angle);
        float cos2 = cosf(angle + step);
        float sin2 = sinf(angle + step);
        // Unit-circle control points, then scaled by the radii, rotated and moved to the center.
        float unit[6] = {cos1 - handle * sin1, sin1 + handle * cos1, cos2 + handle * sin2, sin2 - handle * cos2, cos2, sin2};
        float point[6];
        for (int index = 0; index < 6; index += 2) {
            float ex = rx * unit[index];
            float ey = ry * unit[index + 1];
            point[index] = cx + cos_phi * ex - sin_phi * ey;
            point[index + 1] = cy + sin_phi * ex + cos_phi * ey;
        }
        if (segment == segments - 1) {
            point[4] = x2;  // land exactly on the endpoint the data named
            point[5] = y2;
        }
        svg_cubic_to(path, point[0], point[1], point[2], point[3], point[4], point[5]);
        angle += step;
    }
}

// The d attribute. An error stops the path where it is, keeping what came before (SVG 2,
// "error handling in path data").
static void svg_path_data(SvgPath *path, const char *text, size_t length)
{
    float x = 0;
    float y = 0;
    float start_x = 0;
    float start_y = 0;
    float control_x = 0;  // the last cubic's second control point, or the last quadratic's
    float control_y = 0;
    char command = 0;
    char previous = 0;
    size_t position = 0;
    for (;;) {
        svg_skip_separator(text, length, &position);
        if (position >= length)
            return;
        char character = text[position];
        if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')) {
            command = character;
            position++;
        } else if (command == 0 || command == 'z' || command == 'Z') {
            return;  // numbers with no command to repeat
        }
        int relative = command >= 'a';
        char upper = relative ? (char)(command - 32) : command;
        float base_x = relative ? x : 0;
        float base_y = relative ? y : 0;
        float values[7];
        switch (upper) {
        case 'M':
            if (!svg_number(text, length, &position, &values[0]) || !svg_number(text, length, &position, &values[1]))
                return;
            x = base_x + values[0];
            y = base_y + values[1];
            start_x = x;
            start_y = y;
            svg_move_to(path, x, y);
            command = relative ? 'l' : 'L';  // further pairs are line-tos
            break;
        case 'L':
            if (!svg_number(text, length, &position, &values[0]) || !svg_number(text, length, &position, &values[1]))
                return;
            x = base_x + values[0];
            y = base_y + values[1];
            svg_line_to(path, x, y);
            break;
        case 'H':
            if (!svg_number(text, length, &position, &values[0]))
                return;
            x = base_x + values[0];
            svg_line_to(path, x, y);
            break;
        case 'V':
            if (!svg_number(text, length, &position, &values[0]))
                return;
            y = base_y + values[0];
            svg_line_to(path, x, y);
            break;
        case 'C':
        case 'S': {
            int count = upper == 'C' ? 6 : 4;
            for (int index = 0; index < count; index++) {
                if (!svg_number(text, length, &position, &values[index]))
                    return;
            }
            float x1;
            float y1;
            int offset = 0;
            if (upper == 'C') {
                x1 = base_x + values[0];
                y1 = base_y + values[1];
                offset = 2;
            } else if (previous == 'C' || previous == 'S') {
                x1 = 2 * x - control_x;  // the reflection of the last control point
                y1 = 2 * y - control_y;
            } else {
                x1 = x;
                y1 = y;
            }
            float x2 = base_x + values[offset];
            float y2 = base_y + values[offset + 1];
            float end_x = base_x + values[offset + 2];
            float end_y = base_y + values[offset + 3];
            svg_cubic_to(path, x1, y1, x2, y2, end_x, end_y);
            control_x = x2;
            control_y = y2;
            x = end_x;
            y = end_y;
            break;
        }
        case 'Q':
        case 'T': {
            int count = upper == 'Q' ? 4 : 2;
            for (int index = 0; index < count; index++) {
                if (!svg_number(text, length, &position, &values[index]))
                    return;
            }
            float qx;
            float qy;
            int offset = 0;
            if (upper == 'Q') {
                qx = base_x + values[0];
                qy = base_y + values[1];
                offset = 2;
            } else if (previous == 'Q' || previous == 'T') {
                qx = 2 * x - control_x;
                qy = 2 * y - control_y;
            } else {
                qx = x;
                qy = y;
            }
            float end_x = base_x + values[offset];
            float end_y = base_y + values[offset + 1];
            // A quadratic is the cubic with controls two thirds of the way to its one control.
            svg_cubic_to(path, x + 2.0f / 3.0f * (qx - x), y + 2.0f / 3.0f * (qy - y), end_x + 2.0f / 3.0f * (qx - end_x),
                         end_y + 2.0f / 3.0f * (qy - end_y), end_x, end_y);
            control_x = qx;
            control_y = qy;
            x = end_x;
            y = end_y;
            break;
        }
        case 'A': {
            int large;
            int sweep;
            if (!svg_number(text, length, &position, &values[0]) || !svg_number(text, length, &position, &values[1]) ||
                !svg_number(text, length, &position, &values[2]) || !svg_flag(text, length, &position, &large) ||
                !svg_flag(text, length, &position, &sweep) || !svg_number(text, length, &position, &values[3]) ||
                !svg_number(text, length, &position, &values[4]))
                return;
            float end_x = base_x + values[3];
            float end_y = base_y + values[4];
            svg_arc_to(path, x, y, values[0], values[1], values[2], large, sweep, end_x, end_y);
            x = end_x;
            y = end_y;
            break;
        }
        case 'Z':
            svg_close(path);
            x = start_x;
            y = start_y;
            break;
        default:
            return;  // an unknown command ends the path
        }
        previous = upper;
        if (path->failed)
            return;
    }
}

// A length attribute in user units: a number, px, or a percentage of reference. fallback
// when absent or unreadable.
static float svg_length(const Document *document, uint32_t node, const char *name, float reference, float fallback)
{
    size_t length;
    const char *value = document_attribute(document, node, name, &length);
    if (!value)
        return fallback;
    size_t position = 0;
    float number;
    if (!svg_number(value, length, &position, &number))
        return fallback;
    while (position < length && svg_is_space(value[position]))
        position++;
    if (position < length && value[position] == '%')
        return number * reference / 100;
    return number;
}

// The transform attribute: matrix, translate, scale, rotate, skewX, skewY, applied in order.
static SvgMatrix svg_transform(const Document *document, uint32_t node, SvgMatrix matrix)
{
    size_t length;
    const char *text = document_attribute(document, node, "transform", &length);
    if (!text)
        return matrix;
    size_t position = 0;
    while (position < length) {
        while (position < length && (svg_is_space(text[position]) || text[position] == ','))
            position++;
        size_t name_start = position;
        while (position < length && text[position] != '(')
            position++;
        if (position >= length)
            break;
        size_t name_end = position;
        while (name_end > name_start && svg_is_space(text[name_end - 1]))
            name_end--;
        position++;  // past '('
        float values[6];
        int count = 0;
        while (count < 6 && svg_number(text, length, &position, &values[count]))
            count++;
        while (position < length && text[position] != ')')
            position++;
        if (position >= length)
            break;
        position++;  // past ')'
        size_t name_length = name_end - name_start;
        const char *name = text + name_start;
        SvgMatrix step = svg_identity;
        if (name_length == 6 && memcmp(name, "matrix", 6) == 0 && count == 6) {
            step = (SvgMatrix){values[0], values[1], values[2], values[3], values[4], values[5]};
        } else if (name_length == 9 && memcmp(name, "translate", 9) == 0 && count >= 1) {
            step.e = values[0];
            step.f = count > 1 ? values[1] : 0;
        } else if (name_length == 5 && memcmp(name, "scale", 5) == 0 && count >= 1) {
            step.a = values[0];
            step.d = count > 1 ? values[1] : values[0];
        } else if (name_length == 6 && memcmp(name, "rotate", 6) == 0 && count >= 1) {
            float radians = values[0] * SVG_PI / 180;
            SvgMatrix rotation = {cosf(radians), sinf(radians), -sinf(radians), cosf(radians), 0, 0};
            if (count >= 3) {
                SvgMatrix to = {1, 0, 0, 1, values[1], values[2]};
                SvgMatrix back = {1, 0, 0, 1, -values[1], -values[2]};
                step = svg_multiply(svg_multiply(to, rotation), back);
            } else {
                step = rotation;
            }
        } else if (name_length == 5 && memcmp(name, "skewX", 5) == 0 && count >= 1) {
            step.c = tanf(values[0] * SVG_PI / 180);
        } else if (name_length == 5 && memcmp(name, "skewY", 5) == 0 && count >= 1) {
            step.b = tanf(values[0] * SVG_PI / 180);
        } else {
            return matrix;  // an invalid list: no transform at all, as SVG says
        }
        matrix = svg_multiply(matrix, step);
    }
    return matrix;
}

// viewBox and preserveAspectRatio: user space onto a width x height viewport. 0 when the
// element has no usable viewBox (user space is then the viewport's px, unscaled).
static int svg_viewbox(const Document *document, uint32_t node, float width, float height, SvgMatrix *matrix)
{
    size_t length;
    const char *text = document_attribute(document, node, "viewBox", &length);
    if (!text)
        return 0;
    float box[4];
    size_t position = 0;
    for (int index = 0; index < 4; index++) {
        if (!svg_number(text, length, &position, &box[index]))
            return 0;
    }
    if (box[2] <= 0 || box[3] <= 0)
        return 0;
    float scale_x = width / box[2];
    float scale_y = height / box[3];
    float align_x = 0.5f;
    float align_y = 0.5f;
    const char *aspect = document_attribute(document, node, "preserveAspectRatio", &length);
    int none = 0;
    int slice = 0;
    if (aspect) {
        none = length >= 4 && memcmp(aspect, "none", 4) == 0;
        for (size_t index = 0; index + 5 <= length; index++) {
            if (memcmp(aspect + index, "slice", 5) == 0)
                slice = 1;
        }
        if (length >= 8 && aspect[0] == 'x') {
            align_x = memcmp(aspect + 1, "Min", 3) == 0 ? 0 : memcmp(aspect + 1, "Max", 3) == 0 ? 1 : 0.5f;
            align_y = memcmp(aspect + 5, "Min", 3) == 0 ? 0 : memcmp(aspect + 5, "Max", 3) == 0 ? 1 : 0.5f;
        }
    }
    if (!none) {
        float scale = slice ? (scale_x > scale_y ? scale_x : scale_y) : (scale_x < scale_y ? scale_x : scale_y);
        scale_x = scale;
        scale_y = scale;
    }
    matrix->a = scale_x;
    matrix->b = 0;
    matrix->c = 0;
    matrix->d = scale_y;
    matrix->e = -box[0] * scale_x + align_x * (width - box[2] * scale_x);
    matrix->f = -box[1] * scale_y + align_y * (height - box[3] * scale_y);
    return 1;
}

static int svg_name_is(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    const char *found = document_element_name(document, node, &length);
    return found && length == strlen(name) && memcmp(found, name, length) == 0;
}

// Every element with an id in the document's trees (svg_next_in_scopes), by id, for
// svg_reference: open addressing on an FNV-1a hash, the first in tree order kept for each id.
// The trees, not the node array, which also holds removed elements and the templates' content:
// a re-rendered sprite's old, detached <symbol> came first in it, so every <use> drew nothing
// after a full restyle (bug hunt m17 F15).
typedef struct SvgIds {
    uint32_t *nodes;   // NODE_NONE: empty slot
    uint32_t *hashes;
    uint32_t mask;
} SvgIds;

// The elements "#id" may name, in order: the document's tree, then each shadow root's (a
// component's own sprite), template content skipped. Start with node NODE_NONE and *scope 0;
// *scope is 0 for the document, s + 1 for shadow root s.
static uint32_t svg_next_in_scopes(const Document *document, uint32_t *scope, uint32_t node)
{
    uint32_t root = *scope == 0 ? DOCUMENT_NODE_INDEX : document->shadow_roots[*scope - 1];
    node = node == NODE_NONE ? document->nodes[root].first_child : document_next_queryable(document, root, node);
    while (node == NODE_NONE && *scope < document->shadow_count) {
        (*scope)++;
        node = document->nodes[document->shadow_roots[*scope - 1]].first_child;
    }
    return node;
}

static uint32_t svg_id_hash(const char *id, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)id[index];
        hash *= 16777619u;
    }
    return hash;
}

static SvgIds *svg_ids_build(Layout *layout)
{
    const Document *document = layout->document;
    uint32_t count = 0;
    uint32_t scope = 0;
    for (uint32_t node = svg_next_in_scopes(document, &scope, NODE_NONE); node != NODE_NONE; node = svg_next_in_scopes(document, &scope, node)) {
        size_t length;
        count += document->nodes[node].kind == NODE_ELEMENT && document_attribute(document, node, "id", &length) && length > 0;
    }
    uint32_t capacity = 16;
    while (capacity < count * 2)
        capacity *= 2;
    SvgIds *ids = arena_push(layout->frame, sizeof *ids);
    uint32_t *nodes = arena_push(layout->frame, (size_t)capacity * sizeof *nodes);
    uint32_t *hashes = arena_push(layout->frame, (size_t)capacity * sizeof *hashes);
    if (!ids || !nodes || !hashes)
        return NULL;
    memset(nodes, 0xFF, (size_t)capacity * sizeof *nodes);
    ids->nodes = nodes;
    ids->hashes = hashes;
    ids->mask = capacity - 1;
    scope = 0;
    for (uint32_t node = svg_next_in_scopes(document, &scope, NODE_NONE); node != NODE_NONE; node = svg_next_in_scopes(document, &scope, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t length;
        const char *id = document_attribute(document, node, "id", &length);
        if (!id || length == 0)
            continue;
        uint32_t hash = svg_id_hash(id, length);
        for (uint32_t slot = hash & ids->mask;; slot = (slot + 1) & ids->mask) {
            if (nodes[slot] == NODE_NONE) {
                nodes[slot] = node;
                hashes[slot] = hash;
                break;
            }
            if (hashes[slot] != hash)
                continue;
            size_t other_length;
            const char *other = document_attribute(document, nodes[slot], "id", &other_length);
            if (other_length == length && memcmp(other, id, length) == 0)
                break;  // an earlier element has this id
        }
    }
    return ids;
}

// The element whose id is the fragment of a "#id" reference, or NODE_NONE. Through the
// pass's id table: a scan of every node per reference cost 343 ms a layout for 1000 icons on
// a 42 000-node page (bug hunt m17 F16). The tree walk stays for when the table cannot be had.
static uint32_t svg_reference(Layout *layout, const char *reference, size_t length)
{
    const Document *document = layout->document;
    while (length > 0 && svg_is_space(*reference)) {
        reference++;
        length--;
    }
    if (length < 2 || reference[0] != '#')
        return NODE_NONE;
    reference++;
    length--;
    while (length > 0 && svg_is_space(reference[length - 1]))
        length--;
    if (!layout->svg_ids)
        layout->svg_ids = svg_ids_build(layout);
    const SvgIds *ids = layout->svg_ids;
    if (ids) {
        uint32_t hash = svg_id_hash(reference, length);
        for (uint32_t slot = hash & ids->mask; ids->nodes[slot] != NODE_NONE; slot = (slot + 1) & ids->mask) {
            if (ids->hashes[slot] != hash)
                continue;
            size_t id_length;
            const char *id = document_attribute(document, ids->nodes[slot], "id", &id_length);
            if (id_length == length && memcmp(id, reference, length) == 0)
                return ids->nodes[slot];
        }
        return NODE_NONE;
    }
    uint32_t scope = 0;
    for (uint32_t node = svg_next_in_scopes(document, &scope, NODE_NONE); node != NODE_NONE; node = svg_next_in_scopes(document, &scope, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t id_length;
        const char *id = document_attribute(document, node, "id", &id_length);
        if (id && id_length == length && memcmp(id, reference, length) == 0)
            return node;
    }
    return NODE_NONE;
}

static uint32_t svg_href(Layout *layout, uint32_t node)
{
    size_t length;
    const char *href = document_attribute(layout->document, node, "href", &length);
    if (!href)
        href = document_attribute(layout->document, node, "xlink:href", &length);
    return href ? svg_reference(layout, href, length) : NODE_NONE;
}

// A url(#id) paint: the referenced gradient's first stop color (following one href to
// another gradient's stops), or 0 when there is none.
static uint32_t svg_server_color(Layout *layout, const char *url)
{
    const Document *document = layout->document;
    uint32_t gradient = svg_reference(layout, url, strlen(url));
    for (int hop = 0; hop < 2 && gradient != NODE_NONE; hop++) {
        if (!svg_name_is(document, gradient, "linearGradient") && !svg_name_is(document, gradient, "radialGradient"))
            return 0;
        for (uint32_t child = document->nodes[gradient].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (document->nodes[child].kind != NODE_ELEMENT || !svg_name_is(document, child, "stop"))
                continue;
            size_t length;
            const char *value = document_attribute(document, child, "stop-color", &length);
            uint32_t color = 0xFF000000u;  // stop-color's initial value
            if (value && !style_parse_color(value, length, &color))
                color = 0xFF000000u;
            float opacity = svg_length(document, child, "stop-opacity", 1, 1);
            if (opacity < 1)
                color = ((uint32_t)((float)(color >> 24) * (opacity < 0 ? 0 : opacity) + 0.5f) << 24) | (color & 0xFFFFFFu);
            return color;
        }
        gradient = svg_href(layout, gradient);
    }
    return 0;
}

static uint32_t svg_paint_color(Layout *layout, const ComputedStyle *style, uint8_t kind, uint32_t color, const char *url, float opacity)
{
    uint32_t argb;
    if (kind == PAINT_NONE)
        return 0;
    if (kind == PAINT_CURRENT_COLOR)
        argb = style->color;
    else if (kind == PAINT_URL)
        argb = url ? svg_server_color(layout, url) : 0;
    else
        argb = color;
    if (kind == PAINT_URL && (argb >> 24) == 0)
        argb = color;  // the fallback after the url, transparent when none was given
    if (opacity < 1) {
        float alpha = (float)(argb >> 24) * (opacity < 0 ? 0 : opacity);
        argb = ((uint32_t)(alpha + 0.5f) << 24) | (argb & 0xFFFFFFu);
    }
    return argb;
}

static void emit_path(Layout *layout, float x, float y, uint32_t fill, uint32_t stroke, float stroke_width, uint32_t flags, const float *data,
                      uint32_t count)
{
    size_t total = 32 + (size_t)count * 4;
    if (!reserve(layout, total))
        return;
    char *output = layout->bytes + layout->length;
    put_u32(output, DISPLAY_PATH);
    put_f32(output + 4, x);
    put_f32(output + 8, y);
    put_u32(output + 12, fill);
    put_u32(output + 16, stroke);
    put_f32(output + 20, stroke_width);
    put_u32(output + 24, flags);
    put_u32(output + 28, count);
    for (uint32_t index = 0; index < count; index++)
        put_f32(output + 32 + index * 4, data[index]);
    layout->length += total;
    layout->item_count++;
}

static void svg_children(SvgWalk *walk, uint32_t parent, SvgMatrix matrix, float opacity, int depth);

// One element of an svg subtree: a group recursed into, a shape emitted, anything else
// skipped. viewport_width/height resolve percentages.
// Whether node would draw anything at all (a shape, text or image not under display:none),
// through groups and <use>. Bounded like the walk: each node looked at counts as an instance.
static int svg_draws_something(SvgWalk *walk, uint32_t node, int depth)
{
    const Document *document = walk->document;
    if (walk->layout->svg_instances >= SVG_INSTANCE_LIMIT || depth > SVG_DEPTH_LIMIT)
        return 0;
    walk->layout->svg_instances++;
    const ComputedStyle *style = style_of(document, node);
    if (!style || style->display == STYLE_DISPLAY_NONE)
        return 0;
    if (svg_name_is(document, node, "use")) {
        uint32_t target = svg_href(walk->layout, node);
        return target != NODE_NONE && !document_is_inclusive_ancestor(document, target, node) && svg_draws_something(walk, target, depth + 1);
    }
    if (svg_name_is(document, node, "g") || svg_name_is(document, node, "a") || svg_name_is(document, node, "switch") ||
        svg_name_is(document, node, "svg") || svg_name_is(document, node, "symbol")) {
        for (uint32_t child = document->nodes[node].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
            if (document->nodes[child].kind == NODE_ELEMENT && svg_draws_something(walk, child, depth + 1))
                return 1;
        return 0;
    }
    return 1;
}

// mask="url(#id)" naming a <mask> whose content draws nothing: the element is fully transparent
// (#99: Lottie animations park layers behind such masks, YouTube's pink Subscribe bar). Masks are
// not composited otherwise: under a mask with content, the element is drawn unmasked.
static int svg_mask_hides(SvgWalk *walk, uint32_t node, int depth)
{
    const Document *document = walk->document;
    size_t length;
    const char *value = document_attribute(document, node, "mask", &length);
    if (!value || length < 6)
        return 0;
    size_t at = 0;
    while (at + 4 <= length && memcmp(value + at, "url(", 4) != 0)
        at++;
    if (at + 4 > length)
        return 0;
    at += 4;
    size_t end = at;
    while (end < length && value[end] != ')')
        end++;
    const char *reference = value + at;
    size_t reference_length = end - at;
    if (reference_length >= 2 && (reference[0] == '"' || reference[0] == '\'') && reference[reference_length - 1] == reference[0]) {
        reference++;
        reference_length -= 2;
    }
    uint32_t mask = svg_reference(walk->layout, reference, reference_length);
    if (mask == NODE_NONE || !svg_name_is(document, mask, "mask"))
        return 0;
    // The mask's own display does not matter (masks are never drawn themselves); its content's does.
    for (uint32_t child = document->nodes[mask].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
        if (document->nodes[child].kind == NODE_ELEMENT && svg_draws_something(walk, child, depth + 1))
            return 0;
    return 1;
}

static void svg_element(SvgWalk *walk, uint32_t node, SvgMatrix matrix, float opacity, int depth, float viewport_width, float viewport_height)
{
    const Document *document = walk->document;
    if (walk->layout->svg_instances >= SVG_INSTANCE_LIMIT)
        return;
    walk->layout->svg_instances++;
    const ComputedStyle *style = style_of(document, node);
    if (!style || style->display == STYLE_DISPLAY_NONE || depth > SVG_DEPTH_LIMIT)
        return;
    if (svg_mask_hides(walk, node, depth))
        return;
    matrix = svg_multiply(matrix, svg_transform(document, node, svg_identity));
    opacity *= style->opacity;
    if (svg_name_is(document, node, "g") || svg_name_is(document, node, "a") || svg_name_is(document, node, "switch")) {
        svg_children(walk, node, matrix, opacity, depth + 1);
        return;
    }
    if (svg_name_is(document, node, "svg")) {
        // A nested viewport: placed at x/y, its viewBox fitted to its width/height.
        float x = svg_length(document, node, "x", viewport_width, 0);
        float y = svg_length(document, node, "y", viewport_height, 0);
        float width = svg_length(document, node, "width", viewport_width, viewport_width);
        float height = svg_length(document, node, "height", viewport_height, viewport_height);
        SvgMatrix placed = svg_multiply(matrix, (SvgMatrix){1, 0, 0, 1, x, y});
        SvgMatrix view;
        if (svg_viewbox(document, node, width, height, &view))
            placed = svg_multiply(placed, view);
        svg_children(walk, node, placed, opacity, depth + 1);
        return;
    }
    if (svg_name_is(document, node, "use")) {
        uint32_t target = svg_href(walk->layout, node);
        if (target == NODE_NONE || walk->use_depth >= SVG_USE_DEPTH_LIMIT || document_is_inclusive_ancestor(document, target, node))
            return;
        float x = svg_length(document, node, "x", viewport_width, 0);
        float y = svg_length(document, node, "y", viewport_height, 0);
        SvgMatrix placed = svg_multiply(matrix, (SvgMatrix){1, 0, 0, 1, x, y});
        walk->use_depth++;
        if (svg_name_is(document, target, "symbol")) {
            float width = svg_length(document, node, "width", viewport_width, viewport_width);
            float height = svg_length(document, node, "height", viewport_height, viewport_height);
            SvgMatrix view;
            if (svg_viewbox(document, target, width, height, &view))
                placed = svg_multiply(placed, view);
            svg_children(walk, target, placed, opacity, depth + 1);
        } else {
            svg_element(walk, target, placed, opacity, depth + 1, viewport_width, viewport_height);
        }
        walk->use_depth--;
        return;
    }
    // A shape, or nothing drawable.
    SvgPath path;
    memset(&path, 0, sizeof path);
    path.arena = walk->layout->frame;
    path.matrix = matrix;
    int closed_shape = 1;  // a line or polyline has no inside to fill
    float diagonal = sqrtf((viewport_width * viewport_width + viewport_height * viewport_height) / 2);
    if (svg_name_is(document, node, "path")) {
        size_t length;
        const char *data = document_attribute(document, node, "d", &length);
        if (data)
            svg_path_data(&path, data, length);
    } else if (svg_name_is(document, node, "rect")) {
        float x = svg_length(document, node, "x", viewport_width, 0);
        float y = svg_length(document, node, "y", viewport_height, 0);
        float width = svg_length(document, node, "width", viewport_width, 0);
        float height = svg_length(document, node, "height", viewport_height, 0);
        float rx = svg_length(document, node, "rx", viewport_width, -1);
        float ry = svg_length(document, node, "ry", viewport_height, -1);
        if (rx < 0)
            rx = ry;  // one radius given: both are it
        if (ry < 0)
            ry = rx;
        if (rx < 0)
            rx = ry = 0;
        if (rx > width / 2)
            rx = width / 2;
        if (ry > height / 2)
            ry = height / 2;
        if (width > 0 && height > 0) {
            if (rx > 0 && ry > 0) {
                float kx = rx * SVG_KAPPA;
                float ky = ry * SVG_KAPPA;
                svg_move_to(&path, x + rx, y);
                svg_line_to(&path, x + width - rx, y);
                svg_cubic_to(&path, x + width - rx + kx, y, x + width, y + ry - ky, x + width, y + ry);
                svg_line_to(&path, x + width, y + height - ry);
                svg_cubic_to(&path, x + width, y + height - ry + ky, x + width - rx + kx, y + height, x + width - rx, y + height);
                svg_line_to(&path, x + rx, y + height);
                svg_cubic_to(&path, x + rx - kx, y + height, x, y + height - ry + ky, x, y + height - ry);
                svg_line_to(&path, x, y + ry);
                svg_cubic_to(&path, x, y + ry - ky, x + rx - kx, y, x + rx, y);
            } else {
                svg_move_to(&path, x, y);
                svg_line_to(&path, x + width, y);
                svg_line_to(&path, x + width, y + height);
                svg_line_to(&path, x, y + height);
            }
            svg_close(&path);
        }
    } else if (svg_name_is(document, node, "circle") || svg_name_is(document, node, "ellipse")) {
        int circle = svg_name_is(document, node, "circle");
        float cx = svg_length(document, node, "cx", viewport_width, 0);
        float cy = svg_length(document, node, "cy", viewport_height, 0);
        float rx = circle ? svg_length(document, node, "r", diagonal, 0) : svg_length(document, node, "rx", viewport_width, -1);
        float ry = circle ? rx : svg_length(document, node, "ry", viewport_height, -1);
        if (!circle && rx < 0)
            rx = ry;
        if (!circle && ry < 0)
            ry = rx;
        if (rx > 0 && ry > 0) {
            float kx = rx * SVG_KAPPA;
            float ky = ry * SVG_KAPPA;
            svg_move_to(&path, cx + rx, cy);
            svg_cubic_to(&path, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
            svg_cubic_to(&path, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
            svg_cubic_to(&path, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
            svg_cubic_to(&path, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
            svg_close(&path);
        }
    } else if (svg_name_is(document, node, "line")) {
        closed_shape = 0;
        svg_move_to(&path, svg_length(document, node, "x1", viewport_width, 0), svg_length(document, node, "y1", viewport_height, 0));
        svg_line_to(&path, svg_length(document, node, "x2", viewport_width, 0), svg_length(document, node, "y2", viewport_height, 0));
    } else if (svg_name_is(document, node, "polyline") || svg_name_is(document, node, "polygon")) {
        int polygon = svg_name_is(document, node, "polygon");
        closed_shape = polygon;
        size_t length;
        const char *points = document_attribute(document, node, "points", &length);
        size_t position = 0;
        float px;
        float py;
        int first = 1;
        while (points && svg_number(points, length, &position, &px) && svg_number(points, length, &position, &py)) {
            if (first)
                svg_move_to(&path, px, py);
            else
                svg_line_to(&path, px, py);
            first = 0;
        }
        if (polygon && !first)
            svg_close(&path);
    } else {
        return;  // defs, symbol, gradients, mask, clipPath, text, title...: nothing drawn here
    }
    if (!path.failed && path.count > 0 && style->visible) {
        uint32_t fill = closed_shape || svg_name_is(document, node, "polyline")
                            ? svg_paint_color(walk->layout, style, style->fill_kind, style->fill_color, style->fill_url, opacity * style->fill_opacity)
                            : 0;
        uint32_t stroke = svg_paint_color(walk->layout, style, style->stroke_kind, style->stroke_color, style->stroke_url, opacity * style->stroke_opacity);
        float scale = sqrtf(fabsf(matrix.a * matrix.d - matrix.b * matrix.c));
        float stroke_width = style->stroke_width * scale;
        if (stroke_width <= 0)
            stroke = 0;
        if ((fill >> 24) != 0 || (stroke >> 24) != 0) {
            uint32_t flags = (style->fill_evenodd ? PATH_EVENODD : 0) | (uint32_t)style->stroke_linecap << 1 | (uint32_t)style->stroke_linejoin << 3;
            emit_path(walk->layout, walk->origin_x, walk->origin_y, fill, stroke, stroke_width, flags, path.data, path.count);
        }
    }
    arena_release(walk->layout->frame, path.data);
}

static void svg_children(SvgWalk *walk, uint32_t parent, SvgMatrix matrix, float opacity, int depth)
{
    const Document *document = walk->document;
    // Percentages in shapes resolve against the nearest viewport: the outer box here (the
    // nested-svg case passes through the same numbers; close enough for icons).
    float viewport_width = walk->layout->svg_viewport[0];
    float viewport_height = walk->layout->svg_viewport[1];
    for (uint32_t child = document->nodes[parent].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_ELEMENT)
            svg_element(walk, child, matrix, opacity, depth, viewport_width, viewport_height);
    }
}

// The <svg> box at (x, y), width x height CSS px: its shapes, clipped to the box (an inline
// svg's overflow is hidden by default).
static void paint_svg(Layout *layout, uint32_t svg, float x, float y, float width, float height)
{
    // Measure passes throw their output away: the shapes are built once, in the real pass.
    if (layout->hit_testing || layout->measuring || layout->full || width <= 0 || height <= 0)
        return;
    const Document *document = layout->document;
    const ComputedStyle *style = style_of(document, svg);
    if (!style || !style->visible)
        return;
    SvgMatrix matrix = svg_identity;
    float viewport_width = width;
    float viewport_height = height;
    size_t length;
    const char *view_box = document_attribute(document, svg, "viewBox", &length);
    if (svg_viewbox(document, svg, width, height, &matrix) && view_box) {
        float box[4];
        size_t position = 0;
        for (int index = 0; index < 4; index++)
            svg_number(view_box, length, &position, &box[index]);
        viewport_width = box[2];
        viewport_height = box[3];
    }
    layout->svg_viewport[0] = viewport_width;
    layout->svg_viewport[1] = viewport_height;
    SvgWalk walk = {layout, document, x, y, 0};
    emit_clip_push(layout, x, y, width, height);
    svg_children(&walk, svg, matrix, style->opacity, 0);
    emit_marker_op(layout, DISPLAY_CLIP_POP, 0);
}

// The box an <svg> takes: CSS width/height (which the width/height attributes feed as
// presentational hints), the missing one from the viewBox's ratio, else HTML's 300 x 150
// for replaced elements. A viewBox and no sizes at all fills the line, as browsers do.
static void svg_box_size(Layout *layout, uint32_t svg, float *width, float *height)
{
    const Document *document = layout->document;
    const ComputedStyle *computed = style_of(document, svg);
    int width_set = computed && definite_length(&computed->width, layout->line_width);
    int height_set = computed && computed->height.kind == LENGTH_FIXED && computed->height.percent == 0;
    *width = width_set ? resolve_length(&computed->width, layout->line_width) : 300;
    *height = height_set ? computed->height.px : 150;
    size_t length;
    const char *view_box = document_attribute(document, svg, "viewBox", &length);
    float box[4];
    size_t position = 0;
    int ratio = 0;
    if (view_box) {
        ratio = 1;
        for (int index = 0; index < 4; index++)
            ratio = ratio && svg_number(view_box, length, &position, &box[index]);
        ratio = ratio && box[2] > 0 && box[3] > 0;
    }
    if (ratio && width_set && !height_set)
        *height = *width * box[3] / box[2];
    else if (ratio && height_set && !width_set)
        *width = *height * box[2] / box[3];
    else if (ratio && !width_set && !height_set) {
        *width = layout->line_width;
        *height = *width * box[3] / box[2];
    }
    if (*width < 0)
        *width = 0;
    if (*height < 0)
        *height = 0;
}

// The iframe's background, then its document's own display list, laid out at the iframe's
// width, moved to the box and clipped to it. What is left out on purpose: LINK items (a
// tap would navigate the top tab: taps into frames are not routed yet), IMAGE items (their
// index is the frame document's image table, the shell's bitmaps are the top page's), and
// LAYER markers (a fixed box in a frame is fixed to the frame, which scrolls with the
// page). The frame's list costs a layout of its document per paint of the parent; it is
// not done for hit tests, measures or geometry questions.

static LayoutFrameResolver frame_resolver;
static int frame_paint_depth;

void layout_set_frame_resolver(LayoutFrameResolver resolver)
{
    frame_resolver = resolver;
}

// A <video>: the newest frame once one was decoded (the skin's surface), else its poster, else
// black. With controls (and every <audio controls>): a bar along the bottom with a play or
// pause glyph; a tap on the element toggles playback (js_seam.c).
static void paint_media(Layout *layout, uint32_t node, float x, float y, float width, float height)
{
    const Document *document = layout->document;
    const DocumentMedia *media = document_media_for(document, node);
    int video = document->nodes[node].tag == TAG_VIDEO;
    if (video) {
        const PageImage *poster = image_for_node(document, node);
        if (media && media->has_frame && media->surface) {
            emit_video(layout, x, y, width, height, media->surface, media->natural_width, media->natural_height);
        } else if (poster && (poster->state == IMAGE_DECODED || poster->state == IMAGE_UPLOADED) && poster->natural_width > 0 &&
                   poster->natural_height > 0) {
            // The poster letterboxed like a frame (object-fit: contain).
            emit_rect(layout, x, y, width, height, 0xFF000000u, RECT_FILL);
            float scale = width / (float)poster->natural_width;
            if ((float)poster->natural_height * scale > height)
                scale = height / (float)poster->natural_height;
            float shown_width = (float)poster->natural_width * scale;
            float shown_height = (float)poster->natural_height * scale;
            emit_image(layout, x + (width - shown_width) / 2, y + (height - shown_height) / 2, shown_width, shown_height,
                       image_index(document, poster), poster->generation);
        } else {
            emit_rect(layout, x, y, width, height, 0xFF000000u, RECT_FILL);
        }
    }
    size_t length;
    if (!video || document_attribute(document, node, "controls", &length)) {
        float bar = video ? (height < 40 ? height : 40) : height;
        float top = y + height - bar;
        emit_rect(layout, x, top, width, bar, video ? 0xB0000000u : 0xFFF1F3F4u, RECT_FILL);
        uint32_t ink = video ? 0xFFFFFFFFu : 0xFF202124u;
        float glyph = bar * 0.4f;
        float glyph_x = x + bar * 0.35f;
        float glyph_y = top + (bar - glyph) / 2;
        if (!media || media->paused) {
            float triangle[] = {0, 0, 0, 1, glyph, glyph / 2, 1, 0, glyph, 3};
            emit_path(layout, glyph_x, glyph_y, ink, 0, 0, 0, triangle, sizeof triangle / sizeof triangle[0]);
        } else {
            emit_rect(layout, glyph_x, glyph_y, glyph / 3, glyph, ink, RECT_FILL);
            emit_rect(layout, glyph_x + glyph * 2 / 3, glyph_y, glyph / 3, glyph, ink, RECT_FILL);
        }
    }
}

static void paint_frame(Layout *layout, uint32_t node, float x, float y, float width, float height)
{
    if (layout->hit_testing || layout->measuring || layout->full)
        return;
    const ComputedStyle *computed = style_of(layout->document, node);
    if (computed && (computed->background_color >> 24) != 0)
        emit_rect(layout, x, y, width, height, computed->background_color, RECT_FILL);
    const Document *child = frame_resolver && frame_paint_depth < 4 ? frame_resolver(layout->document, node) : NULL;
    if (!child || width <= 0 || height <= 0)
        return;
    frame_paint_depth++;
    size_t child_length;
    char *list = layout_document(child, layout->metrics, width, layout->frame, &child_length);
    frame_paint_depth--;
    if (!list || child_length < 16)
        return;
    emit_clip_push(layout, x, y, width, height);
    size_t at = 16;
    while (at + 8 <= child_length) {
        uint32_t kind;
        memcpy(&kind, list + at, 4);
        size_t size = op_size(list, at, child_length);
        if (size == 0)
            break;
        int keep = kind == DISPLAY_TEXT || kind == DISPLAY_RECT || kind == DISPLAY_CLIP_PUSH || kind == DISPLAY_CLIP_POP || kind == DISPLAY_PATH;
        // A clip the frame's list opened and the copy would drop has no pop either: only
        // whole kinds are dropped, so pushes and pops stay balanced.
        if (keep && reserve(layout, size)) {
            memcpy(layout->bytes + layout->length, list + at, size);
            if (kind != DISPLAY_CLIP_POP) {
                float item_x;
                float item_y;
                memcpy(&item_x, list + at + 4, 4);
                memcpy(&item_y, list + at + 8, 4);
                put_f32(layout->bytes + layout->length + 4, item_x + x);
                put_f32(layout->bytes + layout->length + 8, item_y + y);
            }
            layout->length += size;
            layout->item_count++;
        }
        at += size;
    }
    arena_release(layout->frame, list);
    emit_marker_op(layout, DISPLAY_CLIP_POP, 0);
}

// After the normal flow: absolute and fixed boxes, in z-index order (stable), each against
// its containing block. Boxes they contain that are positioned themselves join the queue.
static void layout_deferred(Layout *layout, float viewport_width)
{
    for (uint32_t done = 0; done < layout->deferred_count && done < 4096; done++) {
        // Pick the lowest z-index not yet done (stable: earliest of equals).
        uint32_t best = done;
        for (uint32_t index = done + 1; index < layout->deferred_count; index++) {
            const ComputedStyle *candidate = style_of(layout->document, layout->deferred[index].node);
            const ComputedStyle *current = style_of(layout->document, layout->deferred[best].node);
            int32_t candidate_z = candidate && !candidate->z_index_auto ? candidate->z_index : 0;
            int32_t current_z = current && !current->z_index_auto ? current->z_index : 0;
            if (candidate_z < current_z)
                best = index;
        }
        if (best != done) {
            DeferredBox swap = layout->deferred[done];
            layout->deferred[done] = layout->deferred[best];
            layout->deferred[best] = swap;
        }
        DeferredBox box = layout->deferred[done];
        const ComputedStyle *computed = style_of(layout->document, box.node);
        if (!computed)
            continue;
        PositionedBox containing = {0, 0, viewport_width, viewport_height, 0, {0, 0, 0, 0}, UINT32_MAX};
        if (box.containing != UINT32_MAX && box.containing < layout->positioned_count)
            containing = layout->positioned[box.containing];
        float left_part;
        float frame = horizontal_frame(computed, containing.width, &left_part);
        int left_set = computed->inset[SIDE_LEFT].kind == LENGTH_FIXED;
        int right_set = computed->inset[SIDE_RIGHT].kind == LENGTH_FIXED;
        int top_set = computed->inset[SIDE_TOP].kind == LENGTH_FIXED;
        int bottom_set = computed->inset[SIDE_BOTTOM].kind == LENGTH_FIXED;
        float inset_left = resolve_length(&computed->inset[SIDE_LEFT], containing.width);
        float inset_right = resolve_length(&computed->inset[SIDE_RIGHT], containing.width);
        float inset_top = resolve_length(&computed->inset[SIDE_TOP], containing.height);
        float inset_bottom = resolve_length(&computed->inset[SIDE_BOTTOM], containing.height);
        float content;
        if (computed->width.kind != LENGTH_FIXED && left_set && right_set)
            content = containing.width - inset_left - inset_right - frame;
        else
            content = content_width_for(layout, box.node, &box.style, computed, containing.width, containing.width - (left_set ? inset_left : 0));
        if (content < 0)
            content = 0;
        float outer = content + frame;
        float x = left_set ? containing.x + inset_left : right_set ? containing.x + containing.width - inset_right - outer : box.static_x;
        float height;
        float right;
        // Its percentage heights are of the containing block's height, which is definite (CSS 2.1
        // 10.5), not of whatever box the layout was in when the box was deferred.
        float saved_containing_height = layout->containing_height;
        layout->containing_height = containing.height;
        subtree_layout(layout, box.node, &box.style, 0, 0, outer, content, 1, &height, &right);
        float y = top_set ? containing.y + inset_top : bottom_set ? containing.y + containing.height - inset_bottom - height : box.static_y;
        // Fixed to the viewport, unless a transformed ancestor holds it (then it scrolls like an
        // absolute box in that ancestor).
        int fixed = computed->position == POSITION_FIXED && box.containing == UINT32_MAX;
        // The box's segment (made where it was deferred) covers its layer and clip wrappers;
        // positioned boxes inside it belong to it.
        uint32_t saved_segment = layout->open_segment;
        if (box.segment != UINT32_MAX && box.segment < layout->segment_count) {
            layout->segments[box.segment].start = layout->length;
            layout->segments[box.segment].clip = layout->clip_top;
            layout->open_segment = box.segment;
        }
        if (fixed)
            emit_marker_op(layout, DISPLAY_LAYER, LAYER_FIXED);
        // A fixed box stays on screen whatever the scroll: it never widens the page.
        float page_width = layout->content_width;
        float saved_clip_right = layout->clip_right;
        layout->clip_right = box.clip_right;
        // What clips the box: its containing block's own overflow clip and every clip open around
        // that block (an overflow:hidden ancestor between the block and the root clips the box,
        // however deep), pushed as one rect, their intersection. Those clips' pushes were
        // written in the flow, which has ended, so their heights are final. myanimelist's
        // carousel captions (absolute in a relative link, inside four clipping boxes) painted
        // past all four while only the link's own clip counted (#155).
        int clipped = 0;
        float bounds_left = 0;
        float bounds_top = 0;
        float bounds_right = 0;
        float bounds_bottom = 0;
        if (!fixed && containing.clips) {
            bounds_left = containing.clip[0];
            bounds_top = containing.clip[1];
            bounds_right = containing.clip[0] + containing.clip[2];
            bounds_bottom = containing.clip[1] + containing.clip[3];
            clipped = 1;
        }
        for (uint32_t record = fixed || layout->clip_records_lost ? UINT32_MAX : containing.outer_clip;
             record != UINT32_MAX && record < layout->clip_record_count; record = layout->clip_records[record].parent) {
            size_t offset = layout->clip_records[record].offset;
            if (offset + 20 > layout->length)
                break;
            float rect[4];
            memcpy(rect, layout->bytes + offset + 4, sizeof rect);
            if (!clipped) {
                bounds_left = rect[0];
                bounds_top = rect[1];
                bounds_right = rect[0] + rect[2];
                bounds_bottom = rect[1] + rect[3];
                clipped = 1;
                continue;
            }
            bounds_left = rect[0] > bounds_left ? rect[0] : bounds_left;
            bounds_top = rect[1] > bounds_top ? rect[1] : bounds_top;
            bounds_right = rect[0] + rect[2] < bounds_right ? rect[0] + rect[2] : bounds_right;
            bounds_bottom = rect[1] + rect[3] < bounds_bottom ? rect[1] + rect[3] : bounds_bottom;
        }
        if (clipped)
            emit_clip_push(layout, bounds_left, bounds_top, bounds_right > bounds_left ? bounds_right - bounds_left : 0,
                           bounds_bottom > bounds_top ? bounds_bottom - bounds_top : 0);
        // The box's own clip (clip: rect(), clip-path: inset()), against its border box. The
        // margin-box height is the one measured above; a box that changes height between the
        // measure and the real pass is clipped by the measured one.
        int self_clipped = (computed->clip_rect || computed->clip_path_inset) && !layout->hit_testing;
        if (self_clipped) {
            float margin_left = resolve_length(&computed->margin[SIDE_LEFT], containing.width);
            float margin_right = resolve_length(&computed->margin[SIDE_RIGHT], containing.width);
            float margin_top = resolve_length(&computed->margin[SIDE_TOP], containing.width);
            float margin_bottom = resolve_length(&computed->margin[SIDE_BOTTOM], containing.width);
            float border_width = outer - margin_left - margin_right;
            float border_height = height - margin_top - margin_bottom;
            float clip_left = x + margin_left;
            float clip_top = y + margin_top;
            float clip_right = clip_left + border_width;
            float clip_bottom = clip_top + border_height;
            if (computed->clip_rect) {
                const float *edges = computed->clip_rect_edges;
                uint8_t automatic = computed->clip_rect_auto;
                float rect_left = automatic & (1u << SIDE_LEFT) ? clip_left : x + margin_left + edges[SIDE_LEFT];
                float rect_top = automatic & (1u << SIDE_TOP) ? clip_top : y + margin_top + edges[SIDE_TOP];
                float rect_right = automatic & (1u << SIDE_RIGHT) ? clip_right : x + margin_left + edges[SIDE_RIGHT];
                float rect_bottom = automatic & (1u << SIDE_BOTTOM) ? clip_bottom : y + margin_top + edges[SIDE_BOTTOM];
                // rect() may reach outside the border box: that part is visible too.
                clip_left = rect_left;
                clip_top = rect_top;
                clip_right = rect_right;
                clip_bottom = rect_bottom;
            }
            if (computed->clip_path_inset) {
                float inset_box_left = x + margin_left;
                float inset_box_top = y + margin_top;
                float path_left = inset_box_left + resolve_length(&computed->clip_path[SIDE_LEFT], border_width);
                float path_top = inset_box_top + resolve_length(&computed->clip_path[SIDE_TOP], border_height);
                float path_right = inset_box_left + border_width - resolve_length(&computed->clip_path[SIDE_RIGHT], border_width);
                float path_bottom = inset_box_top + border_height - resolve_length(&computed->clip_path[SIDE_BOTTOM], border_height);
                if (path_left > clip_left)
                    clip_left = path_left;
                if (path_top > clip_top)
                    clip_top = path_top;
                if (path_right < clip_right)
                    clip_right = path_right;
                if (path_bottom < clip_bottom)
                    clip_bottom = path_bottom;
            }
            float clip_width = clip_right - clip_left;
            float clip_height = clip_bottom - clip_top;
            emit_clip_push(layout, clip_left, clip_top, clip_width > 0 ? clip_width : 0, clip_height > 0 ? clip_height : 0);
        }
        size_t inner_start = layout->length;
        // height auto with top and bottom set: the containing block's height less those (CSS 2.1
        // 10.6.4), as if set, so percentages inside resolve. Not inside a measure (its cache keys
        // results without this).
        if (computed->height.kind != LENGTH_FIXED && top_set && bottom_set && !layout->measuring) {
            layout->stretch_node = box.node;
            layout->stretch_height = containing.height - inset_top - inset_bottom;
            layout->stretch_definite = 1;
        }
        uint32_t saved_layer = layout->hit_layer;
        layout->hit_layer = ++layout->hit_layers;
        subtree_layout(layout, box.node, &box.style, x, y, outer, content, 0, &height, &right);
        layout->hit_layer = saved_layer;
        layout->stretch_node = NODE_NONE;
        layout->containing_height = saved_containing_height;
        size_t inner_end = layout->length;
        if (self_clipped)
            emit_marker_op(layout, DISPLAY_CLIP_POP, 0);
        if (clipped && !layout->hit_testing)
            emit_marker_op(layout, DISPLAY_CLIP_POP, 0);
        layout->clip_right = saved_clip_right;
        if (fixed) {
            layout->content_width = page_width;
            emit_marker_op(layout, DISPLAY_LAYER, LAYER_SCROLLING);
        }
        if (box.segment != UINT32_MAX && box.segment < layout->segment_count) {
            // An image or control (no block of its own) leaves content and tail to us.
            PaintSegment *segment = &layout->segments[box.segment];
            if (segment->content == SIZE_MAX)
                segment->content = inner_start;
            if (segment->tail == SIZE_MAX)
                segment->tail = inner_end;
            segment->end = layout->length;
        }
        layout->open_segment = saved_segment;
    }
}


// ---- tables (milestone 7) ---------------------------------------------------------------
//
// Auto table layout, the basic version: every cell is measured twice (min-content: laid out
// 1 px wide, so every word is its own line; max-content: laid out unbounded), the per-column
// min/max are the largest over the column's single-span cells, spanning cells then widen
// the columns they cover equally, and the table's width is shared out: below the sum of the
// minimums columns overflow, between min and max each column gets its min plus a share of
// its slack, above max the extra goes to the columns without a fixed width. Rows are then
// laid out with those shared column widths, each cell as a nested block at its column's x.
//
// Not handled (the cells still show, just not as a browser would place them): rowspan (a
// cell spans one row), percentage widths on cells, <col> widths, table-layout: fixed,
// border-collapse, captions below the table, and baseline alignment (baseline = top).
// The cost: each cell is laid out three times (two measures and the real one), and a nested
// table is measured again inside every measure of its cell. Measured in style_bench.

#define TABLE_ROW_LIMIT 20000
#define TABLE_CELL_LIMIT 65536
#define TABLE_COLUMN_LIMIT 1000
// The collapsing border model keeps an edge per grid line segment, (rows + 1) x columns plus
// rows x (columns + 1), and colspan decides the columns: 8000 one-cell rows spanning 1000
// columns (256 KB of HTML) asked for 203 MB of frame arena per layout pass (bug hunt m17 F9).
// The limits above bound each factor, not the product. A dense table at the cell limit needs
// at most 2 x cells + rows + columns edges; a grid past that is mostly spans or holes, and
// gets separate borders instead (table_collapse_edges fails as it does out of memory).
#define TABLE_EDGE_LIMIT (2u * TABLE_CELL_LIMIT + TABLE_ROW_LIMIT + TABLE_COLUMN_LIMIT)

typedef struct TableCell {
    // The cell element; or NODE_NONE for an anonymous cell (CSS 2.1 17.2.1), which holds the
    // children [first, end) of parent: content met where a cell was due.
    uint32_t node;
    uint32_t parent;
    uint32_t first;
    uint32_t end;
    uint32_t row;
    uint32_t column;
    uint32_t span;
    float minimum;  // outer min-content width
    float maximum;  // outer max-content width
    int fixed;      // width: <px> on the cell
} TableCell;

typedef struct TableGrid {
    uint32_t *rows;  // row element per row index; NODE_NONE: an anonymous row
    uint32_t row_count;
    uint32_t row_capacity;
    TableCell *cells;  // in row order, columns ascending within a row
    uint32_t cell_count;
    uint32_t cell_capacity;
    uint32_t column_count;
    float *column_minimum;
    float *column_maximum;
    float *column_width;
    uint8_t *column_fixed;
    float spacing;
    float minimum_total;  // sum of minimums + spacing: the table's min-content content width
    float maximum_total;
    float first_baseline;  // table_rows: the first row's baseline from the table's top (-1: none)
    int has_captions;      // table_collect met a caption: only then are captions measured and laid out
    Length *column_specs;  // each column's width from <col> / <colgroup> (LENGTH_AUTO: none)
    uint32_t *column_nodes;   // per spec: the col (or the colgroup standing for its columns)
    uint32_t *column_groups;  // per spec: the colgroup around it, or NODE_NONE
    uint32_t spec_count;
    uint32_t spec_capacity;
    uint32_t *row_groups;  // per row: the row group element it is in, or NODE_NONE
    // border-collapse: collapse (CSS 2.1 17.6.2): the winning border of every grid line
    // segment, horizontal (rows + 1) x columns and vertical rows x (columns + 1).
    int collapse;
    struct TableEdge *horizontal;
    struct TableEdge *vertical;
    float *row_tops;  // table_rows: each row's top, and the bottom of the last (rows + 1)
    // Absolutely positioned and fixed children of the table, its groups and rows: no part of
    // the grid, laid out after the flow like any other (table_out_of_flow).
    uint32_t *out_of_flow;
    uint32_t out_of_flow_count;
    uint32_t out_of_flow_capacity;
} TableGrid;

typedef struct TableEdge {
    float width;
    uint32_t color;
    uint8_t style;   // BORDER_*; BORDER_NONE: no border on this segment
    uint8_t origin;  // who set it: 6 cell, 5 row, 4 row group, 3 column, 2 column group, 1 table
    uint8_t inside;  // inside a cell that spans columns: no line here
} TableEdge;

// What an anonymous cell's box looks like: no margins, borders, padding or background,
// width auto. Its content inherits from the element whose children it holds.
static const ComputedStyle anonymous_cell_style = {.display = STYLE_DISPLAY_TABLE_CELL, .visible = 1, .max_width = {0, 0, LENGTH_NONE},
                                                   .max_height = {0, 0, LENGTH_NONE}};

static const ComputedStyle *cell_style(const Document *document, const TableCell *cell)
{
    return cell->node == NODE_NONE ? &anonymous_cell_style : style_of(document, cell->node);
}

static int is_table_box(uint8_t display)
{
    return display == STYLE_DISPLAY_TABLE || display == STYLE_DISPLAY_INLINE_TABLE;
}

// A box that only makes sense inside a table: outside one it gets an anonymous table. A bit
// test: layout_children asks for every element of the page.
#define TABLE_PART_DISPLAYS                                                                                                                      \
    (1u << STYLE_DISPLAY_TABLE_ROW_GROUP | 1u << STYLE_DISPLAY_TABLE_HEADER_GROUP | 1u << STYLE_DISPLAY_TABLE_FOOTER_GROUP |                   \
     1u << STYLE_DISPLAY_TABLE_ROW | 1u << STYLE_DISPLAY_TABLE_CELL | 1u << STYLE_DISPLAY_TABLE_CAPTION | 1u << STYLE_DISPLAY_TABLE_COLUMN |   \
     1u << STYLE_DISPLAY_TABLE_COLUMN_GROUP)

static int is_table_part(uint8_t display)
{
    return display < 32 && ((TABLE_PART_DISPLAYS >> display) & 1u);
}

static int is_blank_text(const Document *document, uint32_t node)
{
    const Node *text = &document->nodes[node];
    for (uint32_t index = 0; index < text->data_length; index++) {
        char character = document->strings[text->data_offset + index];
        if (character != ' ' && character != '\t' && character != '\n' && character != '\r' && character != '\f')
            return 0;
    }
    return 1;
}

// What a child is to the table building around it (CSS 2.1 17.2.1).
typedef enum TablePart {
    PART_SKIP,     // nothing to lay out here: comments, display: none, out-of-flow boxes
    PART_SPACE,    // whitespace-only text: dropped between table parts, kept inside a cell's content
    PART_CAPTION,
    PART_COLUMN,   // col and colgroup: no boxes
    PART_GROUP,    // a row group of any kind
    PART_ROW,
    PART_CELL,
    PART_OTHER,    // anything else: content that needs an anonymous cell (and row) around it
} TablePart;

static TablePart table_part(const Document *document, uint32_t node)
{
    const Node *current = &document->nodes[node];
    if (current->kind == NODE_TEXT)
        return is_blank_text(document, node) ? PART_SPACE : PART_OTHER;
    if (current->kind != NODE_ELEMENT)
        return PART_SKIP;
    const ComputedStyle *computed = style_of(document, node);
    if (!computed || computed->display == STYLE_DISPLAY_NONE)
        return PART_SKIP;
    // Positioned and floated table parts are blockified (CSS 2.1 9.7): content, not parts.
    // Absolute and fixed boxes are laid out after the flow, wherever they sit.
    if (computed->position == POSITION_ABSOLUTE || computed->position == POSITION_FIXED)
        return PART_SKIP;
    // So are floats, and replaced elements (an <img> with display: table-column is an inline
    // image, CSS Display 3 2.6).
    if (computed->float_side || is_atomic(document, node, (TagId)current->tag))
        return PART_OTHER;
    switch (computed->display) {
    case STYLE_DISPLAY_TABLE_CAPTION:
        return PART_CAPTION;
    case STYLE_DISPLAY_TABLE_COLUMN:
    case STYLE_DISPLAY_TABLE_COLUMN_GROUP:
        return PART_COLUMN;
    case STYLE_DISPLAY_TABLE_ROW_GROUP:
    case STYLE_DISPLAY_TABLE_HEADER_GROUP:
    case STYLE_DISPLAY_TABLE_FOOTER_GROUP:
        return PART_GROUP;
    case STYLE_DISPLAY_TABLE_ROW:
        return PART_ROW;
    case STYLE_DISPLAY_TABLE_CELL:
        return PART_CELL;
    default:
        return PART_OTHER;
    }
}

static uint32_t span_attribute(const Document *document, uint32_t node)
{
    size_t length;
    const char *value = document_attribute(document, node, "colspan", &length);
    if (!value || length == 0 || length > 4)
        return 1;
    long span = strtol(value, NULL, 10);
    return span < 1 ? 1 : span > 1000 ? 1000 : (uint32_t)span;
}

static void table_grid_release(Layout *layout, TableGrid *grid)
{
    arena_release(layout->frame, grid->out_of_flow);
    arena_release(layout->frame, grid->column_specs);
    arena_release(layout->frame, grid->column_nodes);
    arena_release(layout->frame, grid->column_groups);
    arena_release(layout->frame, grid->row_groups);
    arena_release(layout->frame, grid->horizontal);
    arena_release(layout->frame, grid->vertical);
    arena_release(layout->frame, grid->row_tops);
    arena_release(layout->frame, grid->rows);
    arena_release(layout->frame, grid->cells);
    arena_release(layout->frame, grid->column_minimum);
    arena_release(layout->frame, grid->column_maximum);
    arena_release(layout->frame, grid->column_width);
    arena_release(layout->frame, grid->column_fixed);
    memset(grid, 0, sizeof *grid);
}

static int table_add_row(Layout *layout, TableGrid *grid, uint32_t row, uint32_t group)
{
    if (grid->row_count >= TABLE_ROW_LIMIT)
        return 0;
    if (grid->row_count == grid->row_capacity) {
        uint32_t capacity = grid->row_capacity ? grid->row_capacity * 2 : 16;
        uint32_t *grown = arena_resize(layout->frame, grid->rows, (size_t)capacity * sizeof *grown);
        uint32_t *groups = arena_resize(layout->frame, grid->row_groups, (size_t)capacity * sizeof *groups);
        if (grown)
            grid->rows = grown;
        if (groups)
            grid->row_groups = groups;
        if (!grown || !groups)
            return 0;
        grid->row_capacity = capacity;
    }
    grid->row_groups[grid->row_count] = group;
    grid->rows[grid->row_count++] = row;
    return 1;
}

// Notes a skipped child that is out of flow (absolute or fixed) for table_out_of_flow.
static void table_note_skipped(Layout *layout, TableGrid *grid, uint32_t node)
{
    const Document *document = layout->document;
    if (document->nodes[node].kind != NODE_ELEMENT)
        return;
    const ComputedStyle *computed = style_of(document, node);
    if (!computed || computed->display == STYLE_DISPLAY_NONE || (computed->position != POSITION_ABSOLUTE && computed->position != POSITION_FIXED))
        return;
    if (grid->out_of_flow_count == grid->out_of_flow_capacity) {
        uint32_t capacity = grid->out_of_flow_capacity ? grid->out_of_flow_capacity * 2 : 8;
        uint32_t *grown = arena_resize(layout->frame, grid->out_of_flow, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        grid->out_of_flow = grown;
        grid->out_of_flow_capacity = capacity;
    }
    grid->out_of_flow[grid->out_of_flow_count++] = node;
}

// The table's out-of-flow children, handed to the flow's deferred boxes where the table is.
static void table_out_of_flow(Layout *layout, const TableGrid *grid, const Style *style)
{
    for (uint32_t index = 0; index < grid->out_of_flow_count; index++)
        layout_node(layout, grid->out_of_flow[index], style, NULL);
}

static TableCell *table_add_cell(Layout *layout, TableGrid *grid, uint32_t *column, uint32_t span)
{
    if (grid->cell_count >= TABLE_CELL_LIMIT || *column + span > TABLE_COLUMN_LIMIT)
        return NULL;
    if (grid->cell_count == grid->cell_capacity) {
        uint32_t capacity = grid->cell_capacity ? grid->cell_capacity * 2 : 32;
        TableCell *grown = arena_resize(layout->frame, grid->cells, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        grid->cells = grown;
        grid->cell_capacity = capacity;
    }
    TableCell *cell = &grid->cells[grid->cell_count++];
    memset(cell, 0, sizeof *cell);
    cell->node = NODE_NONE;
    cell->parent = NODE_NONE;
    cell->first = NODE_NONE;
    cell->end = NODE_NONE;
    cell->row = grid->row_count - 1;
    cell->column = *column;
    cell->span = span;
    *column += span;
    if (*column > grid->column_count)
        grid->column_count = *column;
    return cell;
}

// The cells of the last row added: the children [first, end) of parent. Cell elements are
// cells; a run of anything else (text, inline or block elements) gets one anonymous cell.
// Row-level parts met here (a row or group out of place) end the run and are skipped: the
// caller's range never holds them.
static void table_collect_cells(Layout *layout, TableGrid *grid, uint32_t parent, uint32_t first, uint32_t end)
{
    const Document *document = layout->document;
    uint32_t column = 0;
    uint32_t child = first;
    while (child != end) {
        TablePart part = table_part(document, child);
        if (part == PART_CELL) {
            TableCell *cell = table_add_cell(layout, grid, &column, span_attribute(document, child));
            if (!cell)
                return;
            cell->node = child;
            child = document->nodes[child].next_sibling;
            continue;
        }
        if (part != PART_OTHER) {
            if (part == PART_SKIP)
                table_note_skipped(layout, grid, child);
            child = document->nodes[child].next_sibling;
            continue;
        }
        uint32_t run_end = document->nodes[child].next_sibling;
        while (run_end != end) {
            TablePart next = table_part(document, run_end);
            if (next != PART_OTHER && next != PART_SPACE && next != PART_SKIP)
                break;
            run_end = document->nodes[run_end].next_sibling;
        }
        TableCell *cell = table_add_cell(layout, grid, &column, 1);
        if (!cell)
            return;
        cell->parent = parent;
        cell->first = child;
        cell->end = run_end;
        child = run_end;
    }
}

// Rows from the children [first, end) of parent (a table, a row group, or the run of an
// anonymous table). A row element is a row; a run of cells and other content between rows
// gets an anonymous row. Groups are walked into (except header and footer, which the
// caller places): each group's rows follow in document order.
static void table_collect_rows(Layout *layout, TableGrid *grid, uint32_t parent, uint32_t first, uint32_t end, uint32_t header, uint32_t footer,
                               uint32_t group)
{
    const Document *document = layout->document;
    uint32_t child = first;
    while (child != end) {
        TablePart part = table_part(document, child);
        if (part == PART_ROW) {
            if (!table_add_row(layout, grid, child, group))
                return;
            table_collect_cells(layout, grid, child, document_composed_first_child(document, child), NODE_NONE);
            child = document->nodes[child].next_sibling;
            continue;
        }
        if (part == PART_GROUP) {
            if (child != header && child != footer)
                table_collect_rows(layout, grid, child, document_composed_first_child(document, child), NODE_NONE, NODE_NONE, NODE_NONE, child);
            child = document->nodes[child].next_sibling;
            continue;
        }
        if (part != PART_CELL && part != PART_OTHER) {
            if (part == PART_SKIP)
                table_note_skipped(layout, grid, child);
            child = document->nodes[child].next_sibling;
            continue;
        }
        // An anonymous row: up to the next row, group, caption or column.
        uint32_t run_end = document->nodes[child].next_sibling;
        while (run_end != end) {
            TablePart next = table_part(document, run_end);
            if (next == PART_ROW || next == PART_GROUP || next == PART_CAPTION || next == PART_COLUMN)
                break;
            run_end = document->nodes[run_end].next_sibling;
        }
        if (!table_add_row(layout, grid, NODE_NONE, group))
            return;
        table_collect_cells(layout, grid, parent, child, run_end);
        child = run_end;
    }
}

static uint32_t span_of_column(const Document *document, uint32_t node)
{
    size_t length;
    const char *value = document_attribute(document, node, "span", &length);
    if (!value || length == 0 || length > 4)
        return 1;
    long span = strtol(value, NULL, 10);
    return span < 1 ? 1 : span > 1000 ? 1000 : (uint32_t)span;
}

static void table_add_columns(Layout *layout, TableGrid *grid, uint32_t span, const Length *width, uint32_t node, uint32_t group)
{
    for (uint32_t index = 0; index < span && grid->spec_count < TABLE_COLUMN_LIMIT; index++) {
        if (grid->spec_count == grid->spec_capacity) {
            uint32_t capacity = grid->spec_capacity ? grid->spec_capacity * 2 : 16;
            Length *grown = arena_resize(layout->frame, grid->column_specs, (size_t)capacity * sizeof *grown);
            uint32_t *nodes = arena_resize(layout->frame, grid->column_nodes, (size_t)capacity * sizeof *nodes);
            uint32_t *groups = arena_resize(layout->frame, grid->column_groups, (size_t)capacity * sizeof *groups);
            if (grown)
                grid->column_specs = grown;
            if (nodes)
                grid->column_nodes = nodes;
            if (groups)
                grid->column_groups = groups;
            if (!grown || !nodes || !groups)
                return;
            grid->spec_capacity = capacity;
        }
        grid->column_nodes[grid->spec_count] = node;
        grid->column_groups[grid->spec_count] = group;
        grid->column_specs[grid->spec_count++] = *width;
    }
}

// Column widths from <col> and <colgroup> (CSS 2.1 17.3): a group's cols each take their
// own width, or the group's when theirs is auto; a group without cols stands for `span`
// columns of its width.
static void table_collect_columns(Layout *layout, TableGrid *grid, uint32_t first, uint32_t end)
{
    const Document *document = layout->document;
    for (uint32_t child = first; child != end; child = document->nodes[child].next_sibling) {
        if (table_part(document, child) != PART_COLUMN)
            continue;
        const ComputedStyle *computed = style_of(document, child);
        if (computed->display == STYLE_DISPLAY_TABLE_COLUMN) {
            table_add_columns(layout, grid, span_of_column(document, child), &computed->width, child, NODE_NONE);
            continue;
        }
        int has_columns = 0;
        for (uint32_t column = document_composed_first_child(document, child); column != NODE_NONE; column = document->nodes[column].next_sibling) {
            if (document->nodes[column].kind != NODE_ELEMENT)
                continue;
            const ComputedStyle *column_style = style_of(document, column);
            if (!column_style || column_style->display != STYLE_DISPLAY_TABLE_COLUMN)
                continue;
            has_columns = 1;
            table_add_columns(layout, grid, span_of_column(document, column), column_style->width.kind == LENGTH_AUTO ? &computed->width : &column_style->width,
                              column, child);
        }
        if (!has_columns)
            table_add_columns(layout, grid, span_of_column(document, child), &computed->width, NODE_NONE, child);
    }
}

// The table's rows and cells from the children [first, end) of parent: the table element's
// own children, or the run an anonymous table wraps. The first header group's rows go first
// and the first footer group's last (CSS 2.1 17.2).
static int table_collect(Layout *layout, uint32_t parent, uint32_t first, uint32_t end, TableGrid *grid)
{
    const Document *document = layout->document;
    memset(grid, 0, sizeof *grid);
    grid->first_baseline = -1;
    uint32_t header = NODE_NONE;
    uint32_t footer = NODE_NONE;
    for (uint32_t child = first; child != end; child = document->nodes[child].next_sibling) {
        TablePart part = table_part(document, child);
        if (part == PART_CAPTION)
            grid->has_captions = 1;
        if (part != PART_GROUP)
            continue;
        uint8_t display = style_of(document, child)->display;
        if (display == STYLE_DISPLAY_TABLE_HEADER_GROUP && header == NODE_NONE)
            header = child;
        else if (display == STYLE_DISPLAY_TABLE_FOOTER_GROUP && footer == NODE_NONE)
            footer = child;
    }
    if (header != NODE_NONE)
        table_collect_rows(layout, grid, header, document_composed_first_child(document, header), NODE_NONE, NODE_NONE, NODE_NONE, header);
    table_collect_rows(layout, grid, parent, first, end, header, footer, NODE_NONE);
    if (footer != NODE_NONE)
        table_collect_rows(layout, grid, footer, document_composed_first_child(document, footer), NODE_NONE, NODE_NONE, NODE_NONE, footer);
    table_collect_columns(layout, grid, first, end);
    if (grid->spec_count > grid->column_count)
        grid->column_count = grid->spec_count;
    // A table with no cell is still a table (captions only, or empty: no width of its own).
    return 1;
}

// ---- the collapsing border model (CSS 2.1 17.6.2) -----------------------------------------

// Style precedence when widths tie (17.6.2.1 rule 4): double wins, inset loses.
static int border_style_rank(uint8_t style)
{
    switch (style) {
    case BORDER_DOUBLE: return 8;
    case BORDER_SOLID: return 7;
    case BORDER_DASHED: return 6;
    case BORDER_DOTTED: return 5;
    case BORDER_RIDGE: return 4;
    case BORDER_OUTSET: return 3;
    case BORDER_GROOVE: return 2;
    case BORDER_INSET: return 1;
    default: return 0;
    }
}

// One more border for a grid line segment: hidden beats everything, none loses to everything,
// then the wider, then the style, then the origin (cell over row over row group over column
// over column group over table). Callers go left to right and top to bottom, so on a full tie
// the earlier (left, top) one stays, as the rules ask.
static void edge_consider(TableEdge *edge, const ComputedStyle *computed, int side, uint8_t origin)
{
    if (!computed || edge->style == BORDER_HIDDEN)
        return;
    uint8_t style = computed->border_style[side];
    if (style == BORDER_HIDDEN) {
        edge->style = BORDER_HIDDEN;
        edge->width = 0;
        return;
    }
    if (style == BORDER_NONE)
        return;
    float width = computed->border_width[side];
    int better = edge->style == BORDER_NONE || width > edge->width ||
                 (width == edge->width && (border_style_rank(style) > border_style_rank(edge->style) ||
                                           (style == edge->style && origin > edge->origin)));
    if (!better)
        return;
    edge->width = width;
    edge->color = computed->border_color[side];
    edge->style = style;
    edge->origin = origin;
}

static const ComputedStyle *element_style(const Document *document, uint32_t node)
{
    return node != NODE_NONE ? style_of(document, node) : NULL;
}

// The winning border of every grid line segment. Cells span one row here (no rowspan).
static int table_collapse_edges(Layout *layout, TableGrid *grid, const ComputedStyle *table)
{
    const Document *document = layout->document;
    uint32_t rows = grid->row_count;
    uint32_t columns = grid->column_count;
    if (rows == 0 || columns == 0) {
        grid->collapse = 1;
        return 1;
    }
    size_t horizontal_count = (size_t)(rows + 1) * columns;
    size_t vertical_count = (size_t)rows * (columns + 1);
    if (horizontal_count + vertical_count > TABLE_EDGE_LIMIT)
        return 0;
    // collapse says the edge arrays exist (cell_borders and the painting index them), so it
    // is set only once both do. On a failed allocation the table keeps separate borders, or
    // the caller drops the grid: either way nothing reads a NULL edge array (bug hunt m17
    // F17, a segfault in cell_borders from page content when the frame ran out of memory).
    TableEdge *horizontal = arena_alloc(layout->frame, horizontal_count * sizeof(TableEdge));
    TableEdge *vertical = arena_alloc(layout->frame, vertical_count * sizeof(TableEdge));
    if (!horizontal || !vertical) {
        arena_release(layout->frame, horizontal);
        arena_release(layout->frame, vertical);
        return 0;
    }
    grid->horizontal = horizontal;
    grid->vertical = vertical;
    grid->collapse = 1;
    memset(horizontal, 0, horizontal_count * sizeof(TableEdge));
    memset(vertical, 0, vertical_count * sizeof(TableEdge));
#define HORIZONTAL(row, column) horizontal[(size_t)(row) * columns + (column)]
#define VERTICAL(row, column) vertical[(size_t)(row) * (columns + 1) + (column)]
    // Cells, row by row, left to right.
    for (uint32_t index = 0; index < grid->cell_count; index++) {
        const TableCell *cell = &grid->cells[index];
        uint32_t end = cell->column + cell->span < columns ? cell->column + cell->span : columns;
        for (uint32_t column = cell->column + 1; column < end; column++)
            VERTICAL(cell->row, column).inside = 1;
        const ComputedStyle *computed = element_style(document, cell->node);
        if (!computed)
            continue;
        for (uint32_t column = cell->column; column < end; column++) {
            edge_consider(&HORIZONTAL(cell->row, column), computed, SIDE_TOP, 6);
            edge_consider(&HORIZONTAL(cell->row + 1, column), computed, SIDE_BOTTOM, 6);
        }
        edge_consider(&VERTICAL(cell->row, cell->column), computed, SIDE_LEFT, 6);
        edge_consider(&VERTICAL(cell->row, end), computed, SIDE_RIGHT, 6);
    }
    // Rows, then row groups (their first row's top, last row's bottom, outer sides).
    for (uint32_t row = 0; row < rows; row++) {
        const ComputedStyle *computed = element_style(document, grid->rows[row]);
        if (computed) {
            for (uint32_t column = 0; column < columns; column++) {
                edge_consider(&HORIZONTAL(row, column), computed, SIDE_TOP, 5);
                edge_consider(&HORIZONTAL(row + 1, column), computed, SIDE_BOTTOM, 5);
            }
            edge_consider(&VERTICAL(row, 0), computed, SIDE_LEFT, 5);
            edge_consider(&VERTICAL(row, columns), computed, SIDE_RIGHT, 5);
        }
        uint32_t group = grid->row_groups[row];
        const ComputedStyle *group_style = element_style(document, group);
        if (!group_style)
            continue;
        if (row == 0 || grid->row_groups[row - 1] != group) {
            for (uint32_t column = 0; column < columns; column++)
                edge_consider(&HORIZONTAL(row, column), group_style, SIDE_TOP, 4);
        }
        if (row + 1 == rows || grid->row_groups[row + 1] != group) {
            for (uint32_t column = 0; column < columns; column++)
                edge_consider(&HORIZONTAL(row + 1, column), group_style, SIDE_BOTTOM, 4);
        }
        edge_consider(&VERTICAL(row, 0), group_style, SIDE_LEFT, 4);
        edge_consider(&VERTICAL(row, columns), group_style, SIDE_RIGHT, 4);
    }
    // Columns and column groups.
    for (uint32_t column = 0; column < grid->spec_count && column < columns; column++) {
        for (int level = 0; level < 2; level++) {
            uint32_t node = level == 0 ? grid->column_nodes[column] : grid->column_groups[column];
            const ComputedStyle *computed = element_style(document, node);
            if (!computed)
                continue;
            uint8_t origin = level == 0 ? 3 : 2;
            int first = level == 0 || column == 0 || grid->column_groups[column - 1] != node;
            int last = level == 0 || column + 1 >= grid->spec_count || grid->column_groups[column + 1] != node;
            edge_consider(&HORIZONTAL(0, column), computed, SIDE_TOP, origin);
            edge_consider(&HORIZONTAL(rows, column), computed, SIDE_BOTTOM, origin);
            for (uint32_t row = 0; row < rows; row++) {
                if (first)
                    edge_consider(&VERTICAL(row, column), computed, SIDE_LEFT, origin);
                if (last)
                    edge_consider(&VERTICAL(row, column + 1), computed, SIDE_RIGHT, origin);
            }
        }
    }
    // The table's own border on the outer lines.
    for (uint32_t column = 0; column < columns; column++) {
        edge_consider(&HORIZONTAL(0, column), table, SIDE_TOP, 1);
        edge_consider(&HORIZONTAL(rows, column), table, SIDE_BOTTOM, 1);
    }
    for (uint32_t row = 0; row < rows; row++) {
        edge_consider(&VERTICAL(row, 0), table, SIDE_LEFT, 1);
        edge_consider(&VERTICAL(row, columns), table, SIDE_RIGHT, 1);
    }
    for (size_t index = 0; index < vertical_count; index++) {
        if (vertical[index].inside) {
            vertical[index].width = 0;
            vertical[index].style = BORDER_NONE;
        }
    }
#undef HORIZONTAL
#undef VERTICAL
    return 1;
}

static float edge_width(const TableEdge *edge)
{
    return edge->style == BORDER_NONE || edge->style == BORDER_HIDDEN ? 0 : edge->width;
}

// A cell's border widths in the collapsing model: half of each grid line around it (the widest
// segment where it spans columns). Separate model: its own.
static void cell_borders(const TableGrid *grid, const TableCell *cell, const ComputedStyle *computed, float border[4])
{
    if (!grid->collapse || grid->column_count == 0) {
        for (int side = 0; side < 4; side++)
            border[side] = computed->border_width[side];
        return;
    }
    uint32_t columns = grid->column_count;
    uint32_t end = cell->column + cell->span < columns ? cell->column + cell->span : columns;
    float top = 0;
    float bottom = 0;
    for (uint32_t column = cell->column; column < end; column++) {
        float above = edge_width(&grid->horizontal[(size_t)cell->row * columns + column]);
        float below = edge_width(&grid->horizontal[(size_t)(cell->row + 1) * columns + column]);
        top = above > top ? above : top;
        bottom = below > bottom ? below : bottom;
    }
    border[SIDE_TOP] = top / 2;
    border[SIDE_BOTTOM] = bottom / 2;
    border[SIDE_LEFT] = edge_width(&grid->vertical[(size_t)cell->row * (columns + 1) + cell->column]) / 2;
    border[SIDE_RIGHT] = edge_width(&grid->vertical[(size_t)cell->row * (columns + 1) + end]) / 2;
}

// The table's own border widths in the collapsing model (17.6.2): half of the outer lines,
// the left and right taken from the first row.
static void table_collapsed_borders(const TableGrid *grid, float border[4])
{
    uint32_t rows = grid->row_count;
    uint32_t columns = grid->column_count;
    for (int side = 0; side < 4; side++)
        border[side] = 0;
    if (rows == 0 || columns == 0)
        return;
    for (uint32_t column = 0; column < columns; column++) {
        float top = edge_width(&grid->horizontal[column]) / 2;
        float bottom = edge_width(&grid->horizontal[(size_t)rows * columns + column]) / 2;
        border[SIDE_TOP] = top > border[SIDE_TOP] ? top : border[SIDE_TOP];
        border[SIDE_BOTTOM] = bottom > border[SIDE_BOTTOM] ? bottom : border[SIDE_BOTTOM];
    }
    border[SIDE_LEFT] = edge_width(&grid->vertical[0]) / 2;
    border[SIDE_RIGHT] = edge_width(&grid->vertical[columns]) / 2;
}

// Paints the collapsed grid lines once the rows are placed: each segment centred on its cell
// boundary, horizontal ones first, then vertical ones over the corners.
static void table_paint_edges(Layout *layout, const TableGrid *grid, float left)
{
    if (!grid->collapse || !grid->row_tops || layout->hit_testing || layout->measuring || grid->column_count == 0)
        return;
    uint32_t rows = grid->row_count;
    uint32_t columns = grid->column_count;
    float x = left;
    for (uint32_t column = 0; column < columns; column++) {
        float next = x + grid->column_width[column];
        for (uint32_t row = 0; row <= rows; row++) {
            const TableEdge *edge = &grid->horizontal[(size_t)row * columns + column];
            float width = edge_width(edge);
            if (width <= 0)
                continue;
            // Reach under the vertical lines at both ends, so corners close.
            float reach_left = 0;
            float reach_right = 0;
            for (uint32_t near = row > 0 ? row - 1 : 0; near <= row && near < rows; near++) {
                float at_left = edge_width(&grid->vertical[(size_t)near * (columns + 1) + column]) / 2;
                float at_right = edge_width(&grid->vertical[(size_t)near * (columns + 1) + column + 1]) / 2;
                reach_left = at_left > reach_left ? at_left : reach_left;
                reach_right = at_right > reach_right ? at_right : reach_right;
            }
            emit_rect(layout, x - reach_left, grid->row_tops[row] - width / 2, next - x + reach_left + reach_right, width, edge->color, RECT_FILL);
        }
        x = next;
    }
    for (uint32_t row = 0; row < rows; row++) {
        float column_x = left;
        for (uint32_t column = 0; column <= columns; column++) {
            const TableEdge *edge = &grid->vertical[(size_t)row * (columns + 1) + column];
            float width = edge_width(edge);
            if (width > 0)
                emit_rect(layout, column_x - width / 2, grid->row_tops[row], width, grid->row_tops[row + 1] - grid->row_tops[row], edge->color, RECT_FILL);
            if (column < columns)
                column_x += grid->column_width[column];
        }
    }
}

// An anonymous cell's content (the children [first, end) of parent) laid out as a block at
// (x, y), `width` wide; like subtree_layout, which does this for an element.
static void range_layout(Layout *layout, uint32_t first, uint32_t end, const Style *parent_style, float x, float y, float width, int measure,
                         float *height, float *right)
{
    *height = 0;
    *right = x;
    if (layout->depth >= LAYOUT_DEPTH_LIMIT)
        return;
    Layout child;
    sublayout_begin(&child, layout, x, y, width, measure);
    child.strut_size = parent_style->font_size;
    child.strut_flags = parent_style->flags;
    child.strut_line_height = parent_style->line_height;
    for (uint32_t node = first; node != end; node = layout->document->nodes[node].next_sibling)
        layout_node(&child, node, parent_style, NULL);
    finish_line(&child);
    // A cell is a formatting context of its own: its floats stay in it and it grows to hold them.
    if (child.float_count > child.float_base)
        close_context_floats(&child);
    *height = child.cursor_y + child.pending_margin - y;
    *right = child.content_width;
    float baseline = child.last_baseline >= 0 ? child.last_baseline - y : -1;
    sublayout_end(layout, &child, measure);
    layout->subtree_baseline = baseline;
}

// The style an anonymous cell's content inherits: its parent element's (a row, a group,
// the table, or the block around an anonymous table).
static Style anonymous_parent_style(Layout *layout, uint32_t parent, const Style *fallback)
{
    const ComputedStyle *computed = parent != NODE_NONE ? style_of(layout->document, parent) : NULL;
    if (!computed)
        return *fallback;
    Style style = style_from_computed(layout, parent, (TagId)layout->document->nodes[parent].tag, fallback, computed);
    style.element = parent;
    return style;
}

// One cell laid out (measure or for real) at (x, y) with the outer width given; the cell
// element through subtree_layout, an anonymous one through range_layout.
static void cell_borders(const TableGrid *grid, const TableCell *cell, const ComputedStyle *computed, float border[4]);

// In the collapsing model a cell element lays out with half of each grid line as its border
// (Layout.collapsed_node), and an anonymous one is inset by the same halves.
static void cell_layout(Layout *layout, const TableGrid *grid, const TableCell *cell, const Style *parent_style, float x, float y, float width,
                        float forced_content, int measure, float *height, float *right)
{
    float border[4] = {0, 0, 0, 0};
    if (grid->collapse)
        cell_borders(grid, cell, cell_style(layout->document, cell), border);
    if (cell->node != NODE_NONE) {
        if (grid->collapse) {
            layout->collapsed_node = cell->node;
            memcpy(layout->collapsed_border, border, sizeof border);
        }
        subtree_layout(layout, cell->node, parent_style, x, y, width, forced_content, measure, height, right);
        layout->collapsed_node = NODE_NONE;
        return;
    }
    Style style = anonymous_parent_style(layout, cell->parent, parent_style);
    float inner = width - border[SIDE_LEFT] - border[SIDE_RIGHT];
    range_layout(layout, cell->first, cell->end, &style, x + border[SIDE_LEFT], y + border[SIDE_TOP], inner > 0 ? inner : 0, measure, height, right);
    *height += border[SIDE_TOP] + border[SIDE_BOTTOM];
    *right += border[SIDE_RIGHT];
}

// A cell's margins (none: cells have none), paddings and borders, left and right: what its
// outer width adds to its content. *left_part gets the left side's share.
static float cell_frame(const TableGrid *grid, const TableCell *cell, const ComputedStyle *computed, float containing, float *left_part)
{
    float border[4];
    cell_borders(grid, cell, computed, border);
    float padding_left = resolve_length(&computed->padding[SIDE_LEFT], containing);
    float padding_right = resolve_length(&computed->padding[SIDE_RIGHT], containing);
    *left_part = border[SIDE_LEFT] + padding_left;
    return border[SIDE_LEFT] + border[SIDE_RIGHT] + padding_left + padding_right;
}

// Per-column min/max widths from the cells. available is what percentages (paddings) resolve
// against.
// The per-column arrays, zeroed. A table without columns gets no spacing either: captions
// alone give it its width.
static int table_alloc_columns(Layout *layout, TableGrid *grid, float spacing)
{
    if (grid->column_count == 0) {
        grid->spacing = 0;
        grid->minimum_total = 0;
        grid->maximum_total = 0;
        return 1;
    }
    size_t bytes = (size_t)grid->column_count * sizeof(float);
    grid->column_minimum = arena_alloc(layout->frame, bytes);
    grid->column_maximum = arena_alloc(layout->frame, bytes);
    grid->column_width = arena_alloc(layout->frame, bytes);
    grid->column_fixed = arena_alloc(layout->frame, grid->column_count);
    if (!grid->column_minimum || !grid->column_maximum || !grid->column_width || !grid->column_fixed)
        return 0;
    memset(grid->column_minimum, 0, bytes);
    memset(grid->column_maximum, 0, bytes);
    memset(grid->column_width, 0, bytes);
    memset(grid->column_fixed, 0, grid->column_count);
    grid->spacing = spacing;
    return 1;
}

// table-layout: fixed (CSS 2.1 17.5.2.1), for a table with a width: column widths from the
// <col> elements, else from the first row's cells, the rest sharing what is left; no cell
// content is measured. Fills column_width for content_width and returns the content width
// the columns need (more than content_width when the set widths do not fit in it).
static float table_fixed_columns(Layout *layout, TableGrid *grid, float spacing, float content_width)
{
    const Document *document = layout->document;
    if (!table_alloc_columns(layout, grid, spacing) || grid->column_count == 0)
        return content_width;
    uint32_t count = grid->column_count;
    float *width = grid->column_width;
    uint8_t *set = grid->column_fixed;
    for (uint32_t column = 0; column < grid->spec_count && column < count; column++) {
        if (definite_length(&grid->column_specs[column], content_width)) {
            width[column] = resolve_length(&grid->column_specs[column], content_width);
            set[column] = 1;
        }
    }
    for (uint32_t index = 0; index < grid->cell_count && grid->cells[index].row == 0; index++) {
        const TableCell *cell = &grid->cells[index];
        const ComputedStyle *computed = cell_style(document, cell);
        uint32_t end = cell->column + cell->span < count ? cell->column + cell->span : count;
        int free = 1;
        for (uint32_t column = cell->column; column < end; column++)
            free = free && !set[column];
        if (!free || !definite_length(&computed->width, content_width))
            continue;
        float left_part;
        float frame = cell_frame(grid, cell, computed, content_width, &left_part);
        float outer = resolve_length(&computed->width, content_width) + (computed->border_box ? 0 : frame);
        float share = (outer - spacing * (float)(end - cell->column - 1)) / (float)(end - cell->column);
        for (uint32_t column = cell->column; column < end; column++) {
            width[column] = share > 0 ? share : 0;
            set[column] = 1;
        }
    }
    float used = 0;
    uint32_t unset = 0;
    for (uint32_t column = 0; column < count; column++) {
        if (set[column])
            used += width[column];
        else
            unset++;
    }
    float available = content_width - spacing * (float)(count + 1);
    if (unset > 0) {
        float share = (available - used) / (float)unset;
        for (uint32_t column = 0; column < count; column++) {
            if (!set[column])
                width[column] = share > 0 ? share : 0;
        }
    } else if (available > used && used > 0) {
        // Wider than its columns: they grow in proportion to their widths.
        for (uint32_t column = 0; column < count; column++)
            width[column] += (available - used) * width[column] / used;
    }
    float total = spacing * (float)(count + 1);
    for (uint32_t column = 0; column < count; column++)
        total += width[column];
    grid->minimum_total = total;
    grid->maximum_total = total;
    return total > content_width ? total : content_width;
}

static int table_measure(Layout *layout, TableGrid *grid, const Style *table_style, float spacing, float available)
{
    const Document *document = layout->document;
    if (!table_alloc_columns(layout, grid, spacing))
        return 0;
    if (grid->column_count == 0)
        return 1;
    for (uint32_t index = 0; index < grid->cell_count; index++) {
        TableCell *cell = &grid->cells[index];
        const ComputedStyle *computed = cell_style(document, cell);
        float left_part;
        float frame = cell_frame(grid, cell, computed, available, &left_part);
        float height;
        float right;
        int saved_min_content = layout->min_content;
        layout->min_content = 1;
        cell_layout(layout, grid, cell, table_style, 0, 0, 1 + frame, 1, 1, &height, &right);
        layout->min_content = saved_min_content;
        cell->minimum = (right > left_part ? right - left_part : 0) + frame;
        if (cell->node == NODE_NONE) {
            cell_layout(layout, grid, cell, table_style, 0, 0, UNBOUNDED_WIDTH, -1, 1, &height, &right);
            cell->maximum = right > cell->minimum ? right : cell->minimum;
        } else if (computed->width.kind == LENGTH_FIXED && computed->width.percent == 0) {
            float width = computed->width.px + (computed->border_box ? 0 : frame);
            cell->fixed = 1;
            if (cell->minimum < width)
                cell->minimum = width;
            cell->maximum = cell->minimum;
        } else {
            ComputedStyle unsized = *computed;
            unsized.width.kind = LENGTH_AUTO;  // a percentage width: measured as auto
            cell->maximum = content_width_for(layout, cell->node, table_style, &unsized, UNBOUNDED_WIDTH, UNBOUNDED_WIDTH) + frame;
            if (cell->maximum < cell->minimum)
                cell->maximum = cell->minimum;
        }
        if (cell->span == 1) {
            if (grid->column_minimum[cell->column] < cell->minimum)
                grid->column_minimum[cell->column] = cell->minimum;
            if (grid->column_maximum[cell->column] < cell->maximum)
                grid->column_maximum[cell->column] = cell->maximum;
            if (cell->fixed)
                grid->column_fixed[cell->column] = 1;
        }
    }
    // A <col> width counts as a cell width in its column.
    for (uint32_t column = 0; column < grid->spec_count && column < grid->column_count; column++) {
        const Length *width = &grid->column_specs[column];
        if (width->kind != LENGTH_FIXED || width->percent != 0)
            continue;
        if (grid->column_minimum[column] < width->px)
            grid->column_minimum[column] = width->px;
        grid->column_maximum[column] = grid->column_minimum[column];
        grid->column_fixed[column] = 1;
    }
    // Spanning cells widen the columns they cover, equally, when they do not fit already.
    for (uint32_t index = 0; index < grid->cell_count; index++) {
        TableCell *cell = &grid->cells[index];
        if (cell->span == 1)
            continue;
        uint32_t end = cell->column + cell->span;
        if (end > grid->column_count)
            end = grid->column_count;
        uint32_t covered = end - cell->column;
        float minimum = spacing * (float)(covered - 1);
        float maximum = minimum;
        for (uint32_t column = cell->column; column < end; column++) {
            minimum += grid->column_minimum[column];
            maximum += grid->column_maximum[column];
        }
        for (uint32_t column = cell->column; column < end; column++) {
            if (cell->minimum > minimum)
                grid->column_minimum[column] += (cell->minimum - minimum) / (float)covered;
            if (cell->maximum > maximum)
                grid->column_maximum[column] += (cell->maximum - maximum) / (float)covered;
            if (grid->column_maximum[column] < grid->column_minimum[column])
                grid->column_maximum[column] = grid->column_minimum[column];
        }
    }
    grid->minimum_total = spacing * (float)(grid->column_count + 1);
    grid->maximum_total = grid->minimum_total;
    for (uint32_t column = 0; column < grid->column_count; column++) {
        grid->minimum_total += grid->column_minimum[column];
        grid->maximum_total += grid->column_maximum[column];
    }
    return 1;
}

// Shares the table's content width out to the columns.
static void table_distribute(TableGrid *grid, float content_width)
{
    float available = content_width - grid->spacing * (float)(grid->column_count + 1);
    float minimum_sum = grid->minimum_total - grid->spacing * (float)(grid->column_count + 1);
    float maximum_sum = grid->maximum_total - grid->spacing * (float)(grid->column_count + 1);
    for (uint32_t column = 0; column < grid->column_count; column++) {
        float minimum = grid->column_minimum[column];
        float maximum = grid->column_maximum[column];
        if (available <= minimum_sum)
            grid->column_width[column] = minimum;
        else if (available <= maximum_sum)
            grid->column_width[column] = minimum + (maximum - minimum) * (available - minimum_sum) / (maximum_sum - minimum_sum);
        else
            grid->column_width[column] = maximum;
    }
    if (available <= maximum_sum)
        return;
    // Extra width: to the auto columns by their max-content, else to every column.
    float extra = available - maximum_sum;
    float auto_weight = 0;
    uint32_t auto_count = 0;
    for (uint32_t column = 0; column < grid->column_count; column++) {
        if (!grid->column_fixed[column]) {
            auto_weight += grid->column_maximum[column];
            auto_count++;
        }
    }
    for (uint32_t column = 0; column < grid->column_count; column++) {
        if (auto_count == 0)
            grid->column_width[column] += maximum_sum > 0 ? extra * grid->column_maximum[column] / maximum_sum : extra / (float)grid->column_count;
        else if (!grid->column_fixed[column])
            grid->column_width[column] += auto_weight > 0 ? extra * grid->column_maximum[column] / auto_weight : extra / (float)auto_count;
    }
}

// The rows, top to bottom inside the table's content box (layout->line_left, line_width,
// cursor_y). Each cell is a nested block forced to its columns' width; the row is as tall
// as its tallest cell (or its own height), and shorter cells move down for vertical-align
// middle / bottom, their backgrounds stretched to the row.
// An empty cell (CSS 2.1 17.6.1.1): nothing in it but collapsible white space and comments.
static int cell_is_empty(const Document *document, uint32_t cell)
{
    const ComputedStyle *computed = style_of(document, cell);
    int collapsible = !computed || computed->white_space == WHITE_SPACE_NORMAL || computed->white_space == WHITE_SPACE_NOWRAP;
    for (uint32_t child = document_composed_first_child(document, cell); child != NODE_NONE; child = document->nodes[child].next_sibling) {
        const Node *current = &document->nodes[child];
        if (current->kind == NODE_TEXT) {
            if (current->data_length > 0 && (!collapsible || !is_blank_text(document, child)))
                return 0;
        } else if (current->kind == NODE_ELEMENT) {
            const ComputedStyle *child_style = style_of(document, child);
            if (child_style && child_style->display != STYLE_DISPLAY_NONE)
                return 0;
        }
    }
    return 1;
}

static void table_paint_edges(Layout *layout, const TableGrid *grid, float left);

static void table_rows(Layout *layout, TableGrid *grid, const Style *table_style)
{
    const Document *document = layout->document;
    apply_pending_margin(layout);
    float left = layout->line_left;
    float spacing = grid->spacing;
    float table_top = layout->cursor_y;
    if (grid->row_count == 0)
        return;
    float y = layout->cursor_y + spacing;
    uint32_t cell_index = 0;
    grid->first_baseline = -1;
    if (grid->collapse && !grid->row_tops)
        grid->row_tops = arena_alloc(layout->frame, (size_t)(grid->row_count + 1) * sizeof(float));
    for (uint32_t row_index = 0; row_index < grid->row_count; row_index++) {
        if (grid->row_tops)
            grid->row_tops[row_index] = y;
        uint32_t row = grid->rows[row_index];
        // An anonymous row has no box of its own: its cells inherit the table's style.
        const ComputedStyle *row_computed = row != NODE_NONE ? style_of(document, row) : NULL;
        Style row_style = *table_style;
        if (row_computed) {
            row_style = style_from_computed(layout, row, (TagId)document->nodes[row].tag, table_style, row_computed);
            row_style.element = row;
        }
        float row_top = y;
        float row_height = 0;
        if (row_computed && row_computed->height.kind == LENGTH_FIXED && row_computed->height.percent == 0)
            row_height = row_computed->height.px;
        size_t row_background = SIZE_MAX;
        if (row_computed && (row_computed->background_color >> 24) != 0 && !layout->hit_testing && !layout->full) {
            row_background = layout->length;
            emit_rect(layout, left + spacing, row_top, 0, 0, row_computed->background_color, RECT_FILL);
            if (layout->length == row_background)
                row_background = SIZE_MAX;
        }
        uint32_t first_cell = cell_index;
        float row_right = left + spacing;
        float row_baseline = -1;
        // Offsets and heights of this row's cells, kept in the cells' min/max slots (the
        // measures are not needed any more).
        while (cell_index < grid->cell_count && grid->cells[cell_index].row == row_index) {
            TableCell *cell = &grid->cells[cell_index];
            float x = left + spacing;
            for (uint32_t column = 0; column < cell->column; column++)
                x += grid->column_width[column] + spacing;
            float width = spacing * (float)(cell->span - 1);
            for (uint32_t column = cell->column; column < cell->column + cell->span && column < grid->column_count; column++)
                width += grid->column_width[column];
            const ComputedStyle *computed = cell_style(document, cell);
            float left_part;
            float frame = cell_frame(grid, cell, computed, width, &left_part);
            size_t start = layout->length;
            float height;
            float right;
            // empty-cells: hide (separate borders only): an empty cell keeps its place and
            // paints nothing, background and borders included.
            int hidden = !grid->collapse && cell->node != NODE_NONE && computed->empty_cells_hide && cell_is_empty(document, cell->node);
            cell_layout(layout, grid, cell, &row_style, x, row_top, width, width - frame > 0 ? width - frame : 0, hidden, &height, &right);
            if (row_baseline < 0 && layout->subtree_baseline >= 0)
                row_baseline = layout->subtree_baseline;
            cell->minimum = (float)start;  // reused: where this cell's ops begin
            cell->maximum = height;
            if (height > row_height)
                row_height = height;
            if (x + width > row_right)
                row_right = x + width;
            cell_index++;
        }
        // A first row whose cells hold no line has its baseline at their content bottom, which
        // the table's own height may still move (rows are not stretched to it here): left
        // unset, so the table's bottom serves, as for an inline-block without lines.
        if (row_index == 0 && cell_index > first_cell && row_baseline >= 0)
            grid->first_baseline = row_top - table_top + row_baseline;
        for (uint32_t index = first_cell; index < cell_index; index++) {
            TableCell *cell = &grid->cells[index];
            size_t start = (size_t)cell->minimum;
            size_t end = index + 1 < cell_index ? (size_t)grid->cells[index + 1].minimum : layout->length;
            const ComputedStyle *computed = cell_style(document, cell);
            float slack = row_height - cell->maximum;
            float dy = computed->vertical_align == VALIGN_MIDDLE ? slack / 2 : computed->vertical_align == VALIGN_BOTTOM ? slack : 0;
            if (dy > 0 && !layout->hit_testing)
                shift_items(layout, start, end, 0, dy);
            // The cell's background (its first op) fills the row's height.
            if ((computed->background_color >> 24) != 0 && !layout->hit_testing && start + 28 <= end) {
                uint32_t kind;
                memcpy(&kind, layout->bytes + start, 4);
                if (kind == DISPLAY_RECT) {
                    float x;
                    float width;
                    memcpy(&x, layout->bytes + start + 4, 4);
                    memcpy(&width, layout->bytes + start + 12, 4);
                    patch_rect(layout, start, x, row_top, width, row_height);
                }
            }
        }
        patch_rect(layout, row_background, left + spacing, row_top, row_right - left - spacing, row_height);
        y = row_top + row_height + spacing;
    }
    if (grid->row_tops)
        grid->row_tops[grid->row_count] = y;
    table_paint_edges(layout, grid, left);
    layout->cursor_y = y;
    // A table's baseline is its first row's (CSS 2.1 17.5.1 for inline-table; a block
    // table passes it on the same way): what add_atom reads back through subtree_baseline.
    if (grid->first_baseline >= 0)
        layout->last_baseline = table_top + grid->first_baseline;
}

// The table width CSS 2.1 17.5.2 gives an auto width: the available width, but no more
// than the columns' max-content and no less than their min-content.
static float table_auto_width(const TableGrid *grid, float available)
{
    float width = available < grid->maximum_total ? available : grid->maximum_total;
    return width > grid->minimum_total ? width : grid->minimum_total;
}

// Captions of a table on one side (caption-side: 0 top, 1 bottom), block-level boxes laid
// out in the table's width.
static void table_captions(Layout *layout, uint32_t first, uint32_t end, const Style *style, int side)
{
    for (uint32_t child = first; child != end; child = layout->document->nodes[child].next_sibling) {
        if (table_part(layout->document, child) == PART_CAPTION && style_of(layout->document, child)->caption_side == side)
            layout_node(layout, child, style, NULL);
    }
    finish_line(layout);
}

// The widest min-content of the table's captions: the table is never narrower (as in
// browsers; CSS 2.1 leaves it open), so a caption does not break inside its words.
static float table_caption_minimum(Layout *layout, uint32_t first, uint32_t end, const Style *style)
{
    float widest = 0;
    for (uint32_t child = first; child != end; child = layout->document->nodes[child].next_sibling) {
        if (table_part(layout->document, child) != PART_CAPTION)
            continue;
        const ComputedStyle *computed = style_of(layout->document, child);
        float left_part;
        float frame = horizontal_frame(computed, 0, &left_part);
        float height;
        float right;
        int saved_min_content = layout->min_content;
        layout->min_content = 1;
        subtree_layout(layout, child, style, 0, 0, 1 + frame, 1, 1, &height, &right);
        layout->min_content = saved_min_content;
        float minimum = (right > left_part ? right - left_part : 0) + frame;
        if (minimum > widest)
            widest = minimum;
    }
    return widest;
}

// An anonymous table (CSS 2.1 17.2.1 rule 3) around the table parts [first, end) of a block
// that is not a table: placed at the line's left, shrink-to-fit. A run that holds no cell
// is laid out as plain content instead.
__attribute__((noinline)) static void layout_anonymous_table(Layout *layout, uint32_t parent, uint32_t first, uint32_t end, const Style *style)
{
    TableGrid grid;
    const ComputedStyle *parent_computed = parent != NODE_NONE ? style_of(layout->document, parent) : NULL;
    float spacing = parent_computed ? parent_computed->border_spacing : 0;  // inherited by the anonymous table
    int collapse = parent_computed && parent_computed->border_collapse;
    if (collapse)
        spacing = 0;
    if (!table_collect(layout, parent, first, end, &grid) || (collapse && !table_collapse_edges(layout, &grid, NULL)) ||
        !table_measure(layout, &grid, style, spacing, layout->line_width)) {
        table_grid_release(layout, &grid);
        for (uint32_t node = first; node != end; node = layout->document->nodes[node].next_sibling)
            layout_node(layout, node, style, NULL);
        return;
    }
    finish_line(layout);
    float saved_left = layout->line_left;
    float saved_width = layout->line_width;
    float width = table_auto_width(&grid, layout->line_width);
    float caption_minimum = grid.has_captions ? table_caption_minimum(layout, first, end, style) : 0;
    if (width < caption_minimum)
        width = caption_minimum;
    layout->line_width = width;
    if (grid.has_captions)
        table_captions(layout, first, end, style, 0);
    table_distribute(&grid, width);
    table_rows(layout, &grid, style);
    table_out_of_flow(layout, &grid, style);
    if (grid.has_captions)
        table_captions(layout, first, end, style, 1);
    note_width(layout, layout->line_left + width);
    table_grid_release(layout, &grid);
    layout->line_left = saved_left;
    layout->line_width = saved_width;
}

// The same inside an inline box: an anonymous inline-table, one atom on the line (is_box 7,
// laid out for real when the line is placed). Its baseline is its first row's.
__attribute__((noinline)) static void add_anonymous_table_atom(Layout *layout, uint32_t parent, uint32_t first, uint32_t end, const Style *style)
{
    TableGrid grid;
    const ComputedStyle *parent_computed = parent != NODE_NONE ? style_of(layout->document, parent) : NULL;
    float spacing = parent_computed ? parent_computed->border_spacing : 0;
    int collapse = parent_computed && parent_computed->border_collapse;
    if (collapse)
        spacing = 0;
    if (!table_collect(layout, parent, first, end, &grid) || (collapse && !table_collapse_edges(layout, &grid, NULL)) ||
        !table_measure(layout, &grid, style, spacing, layout->line_width)) {
        table_grid_release(layout, &grid);
        for (uint32_t node = first; node != end; node = layout->document->nodes[node].next_sibling)
            layout_node(layout, node, style, NULL);
        return;
    }
    float width = table_auto_width(&grid, layout->line_width);
    table_distribute(&grid, width);
    Layout child;
    sublayout_begin(&child, layout, 0, 0, width, 1);
    table_rows(&child, &grid, style);
    float height = child.cursor_y;
    float baseline = grid.first_baseline >= 0 ? grid.first_baseline : height;
    sublayout_end(layout, &child, 1);
    table_grid_release(layout, &grid);
    float space = layout->pending_space && layout->line_item_count ? layout->pending_space_width : 0;
    if (layout->line_item_count > 0 && layout->line_x + space + width > layout->line_width) {
        finish_line(layout);
        space = 0;
    }
    layout->pending_space = 0;
    if (layout->line_item_count == 0)
        begin_line(layout, width);
    LineItem *item = new_line_item(layout);
    if (!item)
        return;
    memset(item, 0, sizeof *item);
    item->is_box = 7;
    item->x = layout->line_x + space;
    item->width = width;
    item->font_size = style->font_size;
    item->link = NODE_NONE;
    item->node = parent;
    item->range_first = first;
    item->range_end = end;
    item->text_offset = layout->line_text_length;
    item->ascent = baseline;
    item->descent = height - baseline;
    item->atom_style = *style;
    layout->line_x += space + width;
}

// Places an anonymous inline-table atom: the same table again, at its place on the line.
__attribute__((noinline)) static void place_anonymous_table(Layout *layout, const LineItem *item, float x, float top)
{
    TableGrid grid;
    const ComputedStyle *parent_computed = item->node != NODE_NONE ? style_of(layout->document, item->node) : NULL;
    float spacing = parent_computed ? parent_computed->border_spacing : 0;
    int collapse = parent_computed && parent_computed->border_collapse;
    if (collapse)
        spacing = 0;
    if (!table_collect(layout, item->node, item->range_first, item->range_end, &grid) ||
        (collapse && !table_collapse_edges(layout, &grid, NULL)) || !table_measure(layout, &grid, &item->atom_style, spacing, item->width)) {
        table_grid_release(layout, &grid);
        return;
    }
    table_distribute(&grid, item->width);
    Layout child;
    sublayout_begin(&child, layout, x, top, item->width, 0);
    table_rows(&child, &grid, &item->atom_style);
    sublayout_end(layout, &child, 0);
    table_grid_release(layout, &grid);
}

static void layout_block(Layout *layout, uint32_t node, TagId tag, const Style *style, const ComputedStyle *computed, ListState *list)
{
    finish_line(layout);
    float containing = layout->line_width;
    float margin_top = resolve_length(&computed->margin[SIDE_TOP], containing);
    float margin_bottom = resolve_length(&computed->margin[SIDE_BOTTOM], containing);
    float padding[4];
    float border[4];
    for (int side = 0; side < 4; side++) {
        padding[side] = resolve_length(&computed->padding[side], containing);
        border[side] = computed->border_width[side];
    }
    // A cell of a collapsed-borders table: half of each grid line is its border, and the
    // table paints the lines (table_paint_edges).
    int collapsed_cell = layout->collapsed_node == node;
    if (collapsed_cell) {
        layout->collapsed_node = NODE_NONE;
        memcpy(border, layout->collapsed_border, sizeof border);
    }
    // A table collects its rows and cells first: in the collapsing model its own border is
    // half of the outer grid lines, and it has no padding (CSS 2.1 17.6.2).
    // Not zeroed here: table_collect does that, and every use below is behind is_table (or
    // is_table_box, after table_collect ran). Zeroing it for every block cost HN ~30 us a
    // frame (#66: the grid grew to 184 bytes in #64, and HN lays out ~2300 blocks a frame).
    TableGrid grid;
    int is_table = is_table_box(computed->display) && table_collect(layout, node, document_composed_first_child(layout->document, node), NODE_NONE, &grid);
    int table_collapsed = 0;
    if (is_table && computed->border_collapse) {
        table_collapsed = table_collapse_edges(layout, &grid, computed);
        if (table_collapsed) {
            table_collapsed_borders(&grid, border);
            for (int side = 0; side < 4; side++)
                padding[side] = 0;
        }
    }
    // visibility: hidden keeps the box's space and paints none of it (a visible child still
    // paints itself).
    // An icon button (one not drawn as a native control, see is_atomic) gets the native
    // fill and outline unless the page styled its box: Kagi's border: 0 and
    // background-color: unset leave just the icon. The outline sits inside the box and takes
    // no room, like the native controls' (draw_control).
    int native_button = tag == TAG_BUTTON && !computed->author_box && computed->visible;
    uint32_t background_color = native_button ? BUTTON_FILL_COLOR : computed->background_color;
    int has_background = computed->visible && (background_color >> 24) != 0;
    int has_border = !collapsed_cell && !table_collapsed && computed->visible && (border[0] > 0 || border[1] > 0 || border[2] > 0 || border[3] > 0);
    collapse_margin(layout, margin_top);
    // A block's own top padding, border or background stops margins collapsing through it
    // (for a background this is stricter than CSS, which lets a child's margin escape).
    // A set height or min-height measures from the content top, so the pending margin must
    // be spent first, or it would be counted inside the height and again above it.
    // height, min-height, max-height as content heights (-1: none or not definite). A
    // percentage is of the containing block's height when that is definite (the root's
    // is the viewport's), else the property acts as auto (CSS 2.1 10.5).
    float vertical_frame = computed->border_box ? border[SIDE_TOP] + border[SIDE_BOTTOM] + padding[SIDE_TOP] + padding[SIDE_BOTTOM] : 0;
    float own_height = definite_height(layout, &computed->height, vertical_frame);
    float own_min_height = definite_height(layout, &computed->min_height, vertical_frame);
    float own_max_height = definite_height(layout, &computed->max_height, vertical_frame);
    // A stretched flex item: its height is as if set when its line's size was definite (its
    // children's percentages resolve against it), else only its used height (CSS Flexbox 9.8).
    float stretched_height = -1;
    if (layout->stretch_node == node) {
        layout->stretch_node = NODE_NONE;
        float stretched = layout->stretch_height - margin_top - margin_bottom - border[SIDE_TOP] - border[SIDE_BOTTOM] - padding[SIDE_TOP] -
                          padding[SIDE_BOTTOM];
        if (stretched < 0)
            stretched = 0;
        if (layout->stretch_definite)
            own_height = stretched;
        else
            stretched_height = stretched;
    }
    int sized = own_height >= 0 || own_min_height > 0;
    if (padding[SIDE_TOP] > 0 || border[SIDE_TOP] > 0 || has_background || sized)
        apply_pending_margin(layout);
    // clear: the border edge goes below the floats on those sides (the clearance takes the
    // collapsed margin's place).
    if (computed->clear_side && layout->float_count > layout->float_base) {
        float hypothetical = layout->cursor_y + layout->pending_margin;
        float bottom = float_bottom_after(layout, hypothetical, computed->clear_side);
        if (bottom > hypothetical) {
            layout->cursor_y = bottom;
            layout->pending_margin = 0;
            layout->pending_negative = 0;
        }
    }

    float saved_left = layout->line_left;
    float saved_width = layout->line_width;
    float saved_strut = layout->strut_size;
    uint32_t saved_strut_flags = layout->strut_flags;
    float saved_strut_line = layout->strut_line_height;
    uint8_t saved_align = layout->text_align;
    int saved_ellipsis = layout->ellipsis;
    uint32_t saved_ellipsis_color = layout->ellipsis_color;

    // Horizontal box: margins, borders, padding, and width (auto fills the line).
    int left_auto = computed->margin[SIDE_LEFT].kind == LENGTH_AUTO;
    int right_auto = computed->margin[SIDE_RIGHT].kind == LENGTH_AUTO;
    float margin_left = resolve_length(&computed->margin[SIDE_LEFT], containing);
    float margin_right = resolve_length(&computed->margin[SIDE_RIGHT], containing);
    float frame = border[SIDE_LEFT] + border[SIDE_RIGHT] + padding[SIDE_LEFT] + padding[SIDE_RIGHT];
    float content_width;
    int forced = layout->forced_node == node;
    // A table measures its columns first: its auto width is their max-content (shrink to
    // fit), and it is never narrower than their min-content. table-layout: fixed needs a
    // width to divide; with width: auto it is the auto layout.
    int fixed_table = is_table && computed->table_layout_fixed && definite_length(&computed->width, containing);
    float spacing = table_collapsed ? 0 : computed->border_spacing;
    if (is_table && !fixed_table && !table_measure(layout, &grid, style, spacing, containing))
        is_table = 0;
    if (is_table_box(computed->display) && !is_table)
        table_grid_release(layout, &grid);
    int table_auto = is_table && (computed->width.kind != LENGTH_FIXED || (computed->width.percent != 0 && containing >= UNBOUNDED_WIDTH / 2));
    if (forced) {
        content_width = layout->forced_width;  // decided by the caller (inline-block, flex item)
        layout->forced_node = NODE_NONE;
    } else if (table_auto) {
        content_width = containing - margin_left - margin_right - frame;
        if (content_width > grid.maximum_total)
            content_width = grid.maximum_total;
    } else if (definite_length(&computed->width, containing)) {
        content_width = resolve_length(&computed->width, containing);
        if (computed->border_box)
            content_width -= frame;
    } else {
        content_width = containing - margin_left - margin_right - frame;
    }
    if (is_table && !forced) {
        float caption_minimum = grid.has_captions ? table_caption_minimum(layout, document_composed_first_child(layout->document, node), NODE_NONE, style) : 0;
        float minimum = grid.minimum_total > caption_minimum ? grid.minimum_total : caption_minimum;
        if (content_width < minimum)
            content_width = minimum;
    }
    if (definite_length(&computed->max_width, containing) && !forced) {
        float maximum = resolve_length(&computed->max_width, containing) - (computed->border_box ? frame : 0);
        if (content_width > maximum)
            content_width = maximum;
    }
    if (definite_length(&computed->min_width, containing) && !forced) {
        float minimum = resolve_length(&computed->min_width, containing) - (computed->border_box ? frame : 0);
        if (content_width < minimum)
            content_width = minimum;
    }
    // A fixed-layout table divides the width it ended up with (max-width and min-width
    // included); columns that do not fit widen it.
    if (fixed_table && is_table) {
        float needed = table_fixed_columns(layout, &grid, spacing, content_width);
        if (!forced)
            content_width = needed;
    }
    // The floor is for auto widths squeezed by deep indentation; a width the author set,
    // however small, is the width.
    int author_width = definite_length(&computed->width, containing) || definite_length(&computed->max_width, containing);
    if (content_width < MINIMUM_LINE_WIDTH && !forced && !is_table && !author_width)
        content_width = MINIMUM_LINE_WIDTH;
    if (content_width < 0)
        content_width = 0;
    // aspect-ratio with an auto height (#126: memoryoftheworld's 3/4 book covers): the ratio
    // gives the height, as a floor, so content taller than it still grows the box (CSS Sizing
    // 4's automatic minimum with overflow visible). The ratio is of the box box-sizing names.
    // Not inside a measure, whose unbounded width would make a million-px height.
    if (computed->aspect_ratio > 0 && own_height < 0 && stretched_height < 0 && content_width < UNBOUNDED_WIDTH / 2) {
        float horizontal_frame_box = border[SIDE_LEFT] + border[SIDE_RIGHT] + padding[SIDE_LEFT] + padding[SIDE_RIGHT];
        float ratio_width = computed->border_box ? content_width + horizontal_frame_box : content_width;
        float ratio_height = ratio_width / computed->aspect_ratio - vertical_frame;
        if (own_max_height >= 0 && ratio_height > own_max_height)
            ratio_height = own_max_height;
        if (ratio_height > own_min_height)
            own_min_height = ratio_height;
    }
    // Auto margins share what is left: both auto centers the box (margin: 0 auto).
    float leftover = containing - content_width - frame - (left_auto ? 0 : margin_left) - (right_auto ? 0 : margin_right);
    if (layout->measuring)
        leftover = 0;  // auto margins inside a measure would center in a million px
    if (left_auto && right_auto)
        margin_left = leftover > 0 ? leftover / 2 : 0;
    else if (left_auto)
        margin_left = leftover > 0 ? leftover : 0;
    float box_left = saved_left + margin_left;
    float box_width = content_width + frame;
    // A new formatting context (CSS 2.1 9.4.1): overflow other than visible, a float, an
    // inline-block, flex item or positioned box (all forced or nested layouts), a table, the
    // root. Its floats stay inside it and it grows to hold them; in the flow its border box
    // does not overlap the floats outside it (here: it narrows, it is not moved down).
    int clips_overflow = computed->overflow_x != OVERFLOW_VISIBLE || computed->overflow_y != OVERFLOW_VISIBLE;
    int new_context = tag == TAG_HTML || clips_overflow || computed->float_side || forced || is_table || computed->display_root ||
                      computed->position == POSITION_ABSOLUTE || computed->position == POSITION_FIXED ||
                      computed->display == STYLE_DISPLAY_INLINE_BLOCK || computed->display == STYLE_DISPLAY_FLEX ||
                      computed->display == STYLE_DISPLAY_INLINE_FLEX || computed->display == STYLE_DISPLAY_INLINE_TABLE ||
                      computed->display == STYLE_DISPLAY_TABLE_CAPTION;
    if (new_context && !forced && tag != TAG_HTML && layout->float_count > layout->float_base)
        avoid_floats(layout, computed, saved_left, saved_width, containing, frame, is_table, left_auto, right_auto, margin_left, margin_right,
                     &box_left, &box_width, &content_width);
    uint32_t saved_float_base = layout->float_base;
    if (new_context)
        layout->float_base = layout->float_count;

    // A table's captions sit outside its box (CSS 2.1 17.4, the table wrapper): the box's
    // background and borders cover the rows only. Top captions go first, as wide as the box.
    int table_has_captions = is_table && grid.has_captions;
    uint32_t table_first_child = is_table ? document_composed_first_child(layout->document, node) : NODE_NONE;
    if (table_has_captions) {
        layout->line_left = box_left;
        layout->line_width = box_width;
        table_captions(layout, table_first_child, NODE_NONE, style, 0);
        layout->line_left = saved_left;
        layout->line_width = saved_width;
    }
    float block_top = layout->cursor_y + layout->pending_margin;
    // A box painted out of flow order is a segment from its background on. A deferred box
    // laid out here already has one (layout_deferred opened it around its wrappers): this
    // block fills in its content and tail only.
    uint32_t saved_segment = layout->open_segment;
    uint32_t segment_index = UINT32_MAX;
    int owns_segment = 0;
    uint32_t float_mark = 0;
    if (!layout->hit_testing) {
        if (saved_segment != UINT32_MAX && layout->segments[saved_segment].node == node && layout->segments[saved_segment].content == SIZE_MAX) {
            segment_index = saved_segment;
        } else {
            segment_index = paint_segment_open(layout, node, computed, 0);
            owns_segment = segment_index != UINT32_MAX;
            if (owns_segment) {
                layout->segments[segment_index].start = layout->length;
                layout->segments[segment_index].clip = layout->clip_top;
            }
            float_mark = layout->float_count;
        }
        if (segment_index != UINT32_MAX)
            layout->open_segment = segment_index;
    }
    size_t background_offset = SIZE_MAX;
    if (has_background && node != layout->canvas_source && !layout->hit_testing && !layout->full) {
        background_offset = layout->length;
        // border-radius rides in the flags' high bits, in quarter px (layout.h RECT_ROUND).
        uint32_t radius = computed->border_radius > 0 ? (uint32_t)(computed->border_radius * 4 + 0.5f) : 0;
        if (radius > 0xFFFFFF)
            radius = 0xFFFFFF;
        uint32_t shape = native_button ? RECT_ROUND : radius ? RECT_ROUND | radius << 8 : 0;
        emit_rect(layout, box_left, block_top, box_width, 0, background_color, RECT_FILL | shape);
        if (layout->length == background_offset)
            background_offset = SIZE_MAX;
    }
    size_t native_outline_offset = SIZE_MAX;
    if (native_button && background_offset != SIZE_MAX) {
        native_outline_offset = layout->length;
        emit_rect(layout, box_left, block_top, box_width, 0, CONTROL_BORDER_COLOR, RECT_OUTLINE | RECT_ROUND);
        if (layout->length == native_outline_offset)
            native_outline_offset = SIZE_MAX;
    }
    size_t first_offset = background_offset != SIZE_MAX ? background_offset : layout->length;
    // background-image: one PATTERN op right after the color, sized at the end like it.
    const PageImage *background_image = computed->background_image && computed->visible && node != layout->canvas_source
                                            ? image_for_background(layout->document, node) : NULL;
    size_t pattern_offset = SIZE_MAX;
    if (background_image && (background_image->state == IMAGE_DECODED || background_image->state == IMAGE_UPLOADED) &&
        background_image->natural_width > 0 && background_image->natural_height > 0 && !layout->hit_testing && !layout->full) {
        pattern_offset = layout->length;
        emit_pattern(layout, image_index(layout->document, background_image), background_image->generation,
                     computed->background_repeat);
        if (layout->length == pattern_offset)
            pattern_offset = SIZE_MAX;
    }
    // Borders paint right after the background and under the content (CSS 2.1 appendix E):
    // a child pulled over its parent's border by a negative margin covers it. Emitted now
    // with no height, sized once the block's bottom is known.
    size_t border_offset = layout->length;
    if (has_border && !layout->hit_testing) {
        for (int side = 0; side < 4; side++) {
            if (border[side] > 0)
                emit_rect(layout, box_left, block_top, 0, 0, computed->border_color[side], RECT_FILL);
        }
    }
    uint32_t saved_containing = layout->containing;
    uint32_t saved_fixed_containing = layout->fixed_containing;
    uint32_t positioned_index = UINT32_MAX;
    if (computed->position != POSITION_STATIC || computed->transformed) {
        positioned_index = push_positioned(layout, box_left, block_top, box_width);
        if (positioned_index != UINT32_MAX) {
            layout->containing = positioned_index;
            if (computed->transformed)
                layout->fixed_containing = positioned_index;
        }
    }
    // overflow other than visible clips to the padding box (not on the root: it scrolls).
    uint32_t parent = layout->document->nodes[node].parent;
    int is_root = parent == DOCUMENT_NODE_INDEX || tag == TAG_BODY;
    int clips = !is_root && (computed->overflow_x != OVERFLOW_VISIBLE || computed->overflow_y != OVERFLOW_VISIBLE);
    size_t clip_offset = SIZE_MAX;
    float saved_clip_right = layout->clip_right;
    // Not while measuring: a measure wants the content's extent, clipped or not.
    if (clips && !layout->measuring && box_left + box_width - border[SIDE_RIGHT] < layout->clip_right)
        layout->clip_right = box_left + box_width - border[SIDE_RIGHT];
    if (clips)
        layout->clip_nesting++;
    if (clips && positioned_index != UINT32_MAX) {
        PositionedBox *positioned = &layout->positioned[positioned_index];
        positioned->clips = 1;
        positioned->clip[0] = box_left + border[SIDE_LEFT];
        positioned->clip[1] = block_top + border[SIDE_TOP];
        positioned->clip[2] = box_width - border[SIDE_LEFT] - border[SIDE_RIGHT];
        positioned->clip[3] = 0;
    }
    if (clips && !layout->hit_testing && !layout->full) {
        clip_offset = layout->length;
        emit_clip_push(layout, box_left + border[SIDE_LEFT], block_top + border[SIDE_TOP], box_width - border[SIDE_LEFT] - border[SIDE_RIGHT], 0);
        if (layout->length == clip_offset)
            clip_offset = SIZE_MAX;
    }
    layout->cursor_y += border[SIDE_TOP] + padding[SIDE_TOP];
    float content_top = layout->cursor_y + layout->pending_margin;
    if (segment_index != UINT32_MAX)
        layout->segments[segment_index].content = layout->length;

    // Children's percentage heights resolve against this box's height only when it is
    // definite (a set height; min/max do not make it so here).
    float saved_containing_height = layout->containing_height;
    layout->containing_height = own_height;
    if (own_height >= 0 && own_max_height >= 0 && layout->containing_height > own_max_height)
        layout->containing_height = own_max_height;
    if (own_height >= 0 && own_min_height > layout->containing_height)
        layout->containing_height = own_min_height;
    // Inside a measure the extent is where content ends; a block nested in the measured box
    // ends at its right padding, border and margin past that (libgen's navbar links, display:
    // block with padding, wrapped their last letter when only the text counted, #126). The
    // measured box's own frame is its caller's to add, so its root is left alone.
    int measures_frame = layout->measuring && node != layout->subtree_root;
    float extent_before = layout->content_width;
    if (measures_frame)
        layout->content_width = 0;
    layout->line_left = box_left + border[SIDE_LEFT] + padding[SIDE_LEFT];
    layout->line_width = content_width;
    layout->strut_size = style->font_size;
    layout->strut_flags = style->flags;
    layout->strut_line_height = style->line_height;
    // A measure wants the content's extent: alignment inside an unbounded line would put it
    // half a million px out.
    layout->text_align = layout->measuring ? TEXT_ALIGN_START : computed->text_align;
    layout->ellipsis = !layout->measuring && computed->text_overflow_ellipsis && computed->overflow_x != OVERFLOW_VISIBLE;
    layout->ellipsis_color = style->color;

    // ::first-letter of a block container: the first text of its first line takes it. A
    // nested block that has its own replaces it (the inner one is the more specific; CSS
    // would apply both).
    {
        const char *unused_content;
        size_t unused_length;
        const ComputedStyle *letter = style_has_first_letter(layout->document) ? style_pseudo(layout->document, node, 2, &unused_content, &unused_length) : NULL;
        if (letter && letter->display != STYLE_DISPLAY_NONE && computed->display != STYLE_DISPLAY_FLEX &&
            computed->display != STYLE_DISPLAY_INLINE_FLEX && !is_table) {
            layout->first_letter_block = node;
            layout->first_letter_style = style_from_computed(layout, node, tag, style, letter);
        }
    }
    if (computed->display == STYLE_DISPLAY_LIST_ITEM && computed->list_style != LIST_NONE) {
        int32_t counter = list ? list->counter : 1;
        list_marker(computed->list_style, counter, layout->marker, sizeof layout->marker);
        layout->marker_pending = layout->marker[0] != 0;
        layout->marker_right = layout->line_left;
        layout->marker_size = style->font_size;
        layout->marker_flags = style->flags & (TEXT_BOLD | TEXT_MONOSPACE);
    }
    if (computed->display == STYLE_DISPLAY_LIST_ITEM && list && list->counter < INT32_MAX)
        list->counter++;
    // A flex or grid container lays its children out as items whatever its tag: a list with
    // display: flex is a menu (#125, Wikipedia's tabs and user links), not a list.
    int item_container = computed->display == STYLE_DISPLAY_FLEX || computed->display == STYLE_DISPLAY_INLINE_FLEX ||
                         (computed->grid && (computed->display == STYLE_DISPLAY_BLOCK || computed->display == STYLE_DISPLAY_INLINE_BLOCK));
    if (!item_container && (tag == TAG_UL || tag == TAG_OL || tag == TAG_MENU || tag == TAG_DIR)) {
        ListState inner;
        inner.ordered = tag == TAG_OL;
        inner.counter = 1;
        inner.depth = (list ? list->depth : 0) + 1;
        size_t start_length;
        const char *start = document_attribute(layout->document, node, "start", &start_length);
        if (start && start_length > 0 && start_length < 11) {
            char digits[12];
            memcpy(digits, start, start_length);
            digits[start_length] = 0;
            inner.counter = (int32_t)strtol(digits, NULL, 10);
        }
        layout_children_with_pseudo(layout, node, tag, style, &inner);
    } else if (computed->display == STYLE_DISPLAY_LIST_ITEM) {
        // The item's own content is not a nested list level; lists inside it are.
        ListState item_list = list ? *list : (ListState){0, 1, 0};
        layout_children_with_pseudo(layout, node, tag, style, &item_list);
    } else if (computed->display == STYLE_DISPLAY_FLEX || computed->display == STYLE_DISPLAY_INLINE_FLEX) {
        layout->flex_min_height = own_min_height;
        layout->flex_max_height = own_max_height;
        layout_flex(layout, node, style, computed);
    } else if (computed->grid && (computed->display == STYLE_DISPLAY_BLOCK || computed->display == STYLE_DISPLAY_INLINE_BLOCK)) {
        layout_grid(layout, node, style, computed);
    } else if (is_table) {
        if (!fixed_table)
            table_distribute(&grid, content_width);
        table_rows(layout, &grid, style);
        table_out_of_flow(layout, &grid, style);
        table_grid_release(layout, &grid);
    } else if (computed->display == STYLE_DISPLAY_TABLE_ROW) {
        // A table row outside a table: its cells side by side, each as wide as its content (a nowrap flex
        // row). Columns do not line up across rows: there is no table layout yet.
        ComputedStyle row = *computed;
        row.flex_direction = FLEX_ROW;
        row.flex_wrap = 0;
        row.justify_content = ALIGN_FLEX_START;
        row.align_items = ALIGN_FLEX_START;
        row.column_gap.kind = LENGTH_FIXED;
        row.column_gap.px = 2;  // border-spacing
        row.column_gap.percent = 0;
        layout_flex(layout, node, style, &row);
    } else {
        layout_children_with_pseudo(layout, node, tag, style, list);
    }
    finish_line(layout);
    // An empty item shows no marker rather than leaving one to land on later text.
    layout->marker_pending = 0;
    if (new_context) {
        if (layout->float_count > layout->float_base)
            close_context_floats(layout);
        layout->float_count = layout->float_base;
        layout->float_base = saved_float_base;
    }
    // A letter this block asked for and never found (no text at all) dies with the block.
    // An ancestor's still-waiting letter carries on to the next text: a block with no line
    // box is not the ancestor's first line.
    if (layout->first_letter_block == node)
        layout->first_letter_block = NODE_NONE;

    // height / min-height (overflow stays visible: content past a fixed height just shows).
    float content_bottom = layout->cursor_y + (padding[SIDE_BOTTOM] > 0 || border[SIDE_BOTTOM] > 0 || has_background ? layout->pending_margin : 0);
    if (padding[SIDE_BOTTOM] > 0 || border[SIDE_BOTTOM] > 0 || has_background)
        apply_pending_margin(layout);
    layout->containing_height = saved_containing_height;
    // Before a set height cuts the box short: what runs past it still shows (overflow visible)
    // and can be scrolled to, unless a clip (this box's own included) hides it.
    if (layout->clip_nesting == 0 && !layout->measuring && content_bottom > layout->overflow_bottom)
        layout->overflow_bottom = content_bottom;
    if (own_height >= 0) {
        float height = own_height;
        // A table cell's (or row's) height is a minimum: content taller than it grows it.
        int minimum_only = computed->display == STYLE_DISPLAY_TABLE_CELL || computed->display == STYLE_DISPLAY_TABLE_ROW;
        if (!minimum_only || content_bottom < content_top + height) {
            content_bottom = content_top + height;
            layout->cursor_y = content_bottom;
        }
    } else if (stretched_height >= 0) {
        content_bottom = content_top + stretched_height;
        layout->cursor_y = content_bottom;
    }
    // max-height caps (what does not fit overflows, visibly), then min-height wins over it.
    if (own_max_height >= 0 && content_bottom > content_top + own_max_height) {
        content_bottom = content_top + own_max_height;
        layout->cursor_y = content_bottom;
    }
    if (own_min_height > 0 && content_bottom < content_top + own_min_height) {
        content_bottom = content_top + own_min_height;
        layout->cursor_y = content_bottom;
    }
    layout->cursor_y += padding[SIDE_BOTTOM] + border[SIDE_BOTTOM];
    float block_bottom = layout->cursor_y;
    patch_rect(layout, background_offset, box_left, block_top, box_width, block_bottom - block_top);
    patch_rect(layout, native_outline_offset, box_left, block_top, box_width, block_bottom - block_top);
    if (background_image && layout->image_tops) {
        uint32_t index = image_index(layout->document, background_image);
        layout->image_tops[index] = block_top;
        layout->image_bottoms[index] = block_bottom;
    }
    if (is_root && tag == TAG_HTML && !layout->measuring) {
        layout->root_box[0] = box_left + border[SIDE_LEFT];
        layout->root_box[1] = block_top + border[SIDE_TOP];
        layout->root_box[2] = box_width - border[SIDE_LEFT] - border[SIDE_RIGHT];
        layout->root_box[3] = block_bottom - block_top - border[SIDE_TOP] - border[SIDE_BOTTOM];
    }
    if (pattern_offset != SIZE_MAX) {
        // Painted over the border box, positioned in the padding box (CSS initial
        // background-clip and -origin), or in the viewport when fixed.
        float area[4] = {box_left, block_top, box_width, block_bottom - block_top};
        float origin[4] = {box_left + border[SIDE_LEFT], block_top + border[SIDE_TOP], box_width - border[SIDE_LEFT] - border[SIDE_RIGHT],
                           block_bottom - block_top - border[SIDE_TOP] - border[SIDE_BOTTOM]};
        if (computed->background_fixed) {
            origin[0] = 0;
            origin[1] = 0;
            origin[2] = layout->viewport_width;
            origin[3] = viewport_height;
        }
        float tile[4];
        tile[2] = (float)background_image->natural_width;
        tile[3] = (float)background_image->natural_height;
        tile[0] = origin[0] + computed->background_position[0].px + computed->background_position[0].percent / 100 * (origin[2] - tile[2]);
        tile[1] = origin[1] + computed->background_position[1].px + computed->background_position[1].percent / 100 * (origin[3] - tile[3]);
        patch_pattern(layout, pattern_offset, area, tile);
    }
    // Floats inside a positioned box that is no formatting context of its own would be painted
    // when the outer context ends, outside the box's segment: in the flow, under the box once
    // it is painted in stacking order. They paint with the box instead (CSS paints them in its
    // pseudo stacking context). Placement is unchanged: they still shape the outer lines.
    if (owns_segment && !new_context && layout->float_count > float_mark && float_mark >= layout->float_base)
        paint_floats(layout, float_mark);
    if (segment_index != UINT32_MAX)
        layout->segments[segment_index].tail = layout->length;
    if (clip_offset != SIZE_MAX) {
        put_f32(layout->bytes + clip_offset + 16, block_bottom - block_top - border[SIDE_TOP] - border[SIDE_BOTTOM]);
        emit_marker_op(layout, DISPLAY_CLIP_POP, 0);
    }
    if (positioned_index != UINT32_MAX) {
        layout->positioned[positioned_index].height = block_bottom - block_top;
        layout->positioned[positioned_index].clip[3] = block_bottom - block_top - border[SIDE_TOP] - border[SIDE_BOTTOM];
    }
    layout->containing = saved_containing;
    layout->fixed_containing = saved_fixed_containing;
    layout->clip_right = saved_clip_right;
    if (clips)
        layout->clip_nesting--;
    if (has_border && !layout->hit_testing) {
        // Each side as a filled strip, in the order they were emitted above (SIDE_* order):
        // solid, dashed and dotted all draw solid for now.
        float strips[4][4] = {
            {box_left, block_top, box_width, border[SIDE_TOP]},
            {box_left + box_width - border[SIDE_RIGHT], block_top, border[SIDE_RIGHT], block_bottom - block_top},
            {box_left, block_bottom - border[SIDE_BOTTOM], box_width, border[SIDE_BOTTOM]},
            {box_left, block_top, border[SIDE_LEFT], block_bottom - block_top},
        };
        size_t offset = border_offset;
        for (int side = 0; side < 4; side++) {
            if (border[side] <= 0)
                continue;
            patch_rect(layout, offset, strips[side][0], strips[side][1], strips[side][2], strips[side][3]);
            offset += 28;
        }
    }
    // Content width is what is drawn: a block only counts when it paints its box (and never
    // while measuring: a box's own width is what the measure is trying to find).
    if ((has_background || has_border) && !layout->measuring)
        note_width(layout, box_left + box_width);
    if (measures_frame) {
        float content_left = box_left + border[SIDE_LEFT] + padding[SIDE_LEFT];
        float inner = layout->content_width > content_left ? layout->content_width : content_left;
        // A set width is the box's contribution whatever it holds (its max-content is its outer
        // width): myanimelist's ad rail measured as its 160 px image, not its 300 px wrapper (#155).
        if (definite_length(&computed->width, containing) && content_left + content_width > inner)
            inner = content_left + content_width;
        float extent = inner + padding[SIDE_RIGHT] + border[SIDE_RIGHT] + (right_auto ? 0 : margin_right);
        layout->content_width = extent_before;
        note_width(layout, extent);
    }
#ifdef LAYOUT_TRACE
    // Debugging aid for pages wider than the viewport (tests/probe.sh builds with it): every
    // box drawn past LAYOUT_TRACE px, with its tag, id and class.
    if (!layout->measuring && (box_left + box_width > LAYOUT_TRACE || computed->background_color == 0xFF000000u)) {
        size_t id_length = 0;
        size_t class_length = 0;
        const char *id = document_attribute(layout->document, node, "id", &id_length);
        const char *class_name = document_attribute(layout->document, node, "class", &class_length);
        fprintf(stderr, "TRACE node %u <%s id=%.*s class=%.*s> x=%.1f w=%.1f y=%.1f display=%d bg=%08x visible=%d pos=%d ov=%d/%d w=%d:%.1f+%.1f%% pl=%.1f bb=%d flexgrow=%.1f\n", node, tag_name(tag),
                (int)(id ? id_length : 0), id ? id : "", (int)(class_name ? class_length > 120 ? 120 : class_length : 0), class_name ? class_name : "",
                box_left, box_width, block_top, computed->display, computed->background_color, computed->visible, computed->position, computed->overflow_x, computed->overflow_y, computed->width.kind, computed->width.px, computed->width.percent, computed->padding[SIDE_LEFT].px, computed->border_box, computed->flex_grow);
    }
#endif
    // <progress value max>: the value part over the track (the element's own background),
    // in the element's color. Browsers style that part with ::-webkit-progress-value /
    // ::-moz-progress-bar, which this cascade does not have; Speedometer sets both to its
    // foreground color, the same as `color` in its sheet. No value attribute: indeterminate,
    // the track alone.
    if (tag == TAG_PROGRESS && computed->visible && !layout->hit_testing && !layout->measuring) {
        size_t value_length;
        const char *value_text = document_attribute(layout->document, node, "value", &value_length);
        if (value_text && value_length < 32) {
            char digits[32];
            memcpy(digits, value_text, value_length);
            digits[value_length] = 0;
            float value = strtof(digits, NULL);
            float maximum = 1;
            size_t maximum_length;
            const char *maximum_text = document_attribute(layout->document, node, "max", &maximum_length);
            if (maximum_text && maximum_length < 32) {
                memcpy(digits, maximum_text, maximum_length);
                digits[maximum_length] = 0;
                float parsed = strtof(digits, NULL);
                if (parsed > 0)
                    maximum = parsed;
            }
            float fraction = value > 0 ? value / maximum : 0;
            if (fraction > 1)
                fraction = 1;
            float inner_width = box_width - border[SIDE_LEFT] - border[SIDE_RIGHT];
            float inner_height = block_bottom - block_top - border[SIDE_TOP] - border[SIDE_BOTTOM];
            if (fraction > 0 && inner_width > 0 && inner_height > 0)
                emit_rect(layout, box_left + border[SIDE_LEFT], block_top + border[SIDE_TOP], inner_width * fraction, inner_height, computed->color, RECT_FILL);
        }
    }
    if (!layout->hit_testing) {
        float dx = 0;
        float dy = 0;
        if (computed->position == POSITION_RELATIVE) {
            dx = computed->inset[SIDE_LEFT].kind == LENGTH_FIXED ? resolve_length(&computed->inset[SIDE_LEFT], containing)
                 : computed->inset[SIDE_RIGHT].kind == LENGTH_FIXED ? -resolve_length(&computed->inset[SIDE_RIGHT], containing) : 0;
            // top/bottom percentages are of the containing block's height, and act as auto when
            // it is not definite (layout->containing_height < 0 here: the parent's, restored).
            float vertical = layout->containing_height;
            const Length *top = &computed->inset[SIDE_TOP];
            const Length *bottom = &computed->inset[SIDE_BOTTOM];
            int top_set = top->kind == LENGTH_FIXED && (top->percent == 0 || vertical >= 0);
            int bottom_set = bottom->kind == LENGTH_FIXED && (bottom->percent == 0 || vertical >= 0);
            dy = top_set ? resolve_length(top, vertical) : bottom_set ? -resolve_length(bottom, vertical) : 0;
        }
        // transform: translate(): percentages are of the box itself (off-canvas menus use
        // translateX(-100%) to hide).
        dx += resolve_length(&computed->translate_x, box_width);
        dy += resolve_length(&computed->translate_y, block_bottom - block_top);
        if (dx != 0 || dy != 0)
            shift_items(layout, first_offset, layout->length, dx, dy);
    }
    if (owns_segment)
        layout->segments[segment_index].end = layout->length;
    layout->open_segment = saved_segment;
    // Children finish before their parents: within a layer the first block around the point is
    // the deepest; a higher layer's first one is above it.
    if (layout->hit_testing && (layout->hit_block == NODE_NONE || layout->hit_layer > layout->hit_block_layer) && layout->hit_y >= block_top &&
        layout->hit_y < block_bottom && layout->hit_x >= box_left && layout->hit_x < box_left + box_width && takes_taps(layout->document, node)) {
        layout->hit_block = node;
        layout->hit_block_layer = layout->hit_layer;
    }
    if (layout->all_boxes && node < layout->document->node_count) {
        float *box = layout->all_boxes + (size_t)node * 4;
        layout->all_found[node] = 1;
        box[0] = box_left;
        box[1] = block_top;
        box[2] = box_width;
        box[3] = block_bottom - block_top;
    }
    // A block's own box wins over the first line item found inside it (its text run, which
    // the line pass recorded first): getBoundingClientRect of a div is the div, not its text.
    if (layout->hit_testing && node == layout->find_node) {
        layout->found = 1;
        layout->found_box[0] = box_left;
        layout->found_box[1] = block_top;
        layout->found_box[2] = box_width;
        layout->found_box[3] = block_bottom - block_top;
    }
    if (table_has_captions) {
        layout->line_left = box_left;
        layout->line_width = box_width;
        table_captions(layout, table_first_child, NODE_NONE, style, 1);
    }
    collapse_margin(layout, margin_bottom);
    layout->line_left = saved_left;
    layout->line_width = saved_width;
    layout->strut_size = saved_strut;
    layout->strut_flags = saved_strut_flags;
    layout->strut_line_height = saved_strut_line;
    layout->text_align = saved_align;
    layout->ellipsis = saved_ellipsis;
    layout->ellipsis_color = saved_ellipsis_color;
}

// Images, svg and form controls are one box each. A <button> is one unless it holds an
// icon (svg or img anywhere inside): then it is laid out from its content, and the UA
// sheet's button:has(svg) / button:has(img) rule gives it the button look, which page CSS
// can reset. A text button, <b> and <span> included, stays one native box with its text
// as the label.
static int is_atomic(const Document *document, uint32_t node, TagId tag)
{
    if (tag == TAG_BUTTON) {
        uint32_t seen = 0;
        for (uint32_t inner = document_next_in_subtree(document, node, node); inner != NODE_NONE && seen < 256;
             inner = document_next_in_subtree(document, node, inner)) {
            seen++;
            if (document->nodes[inner].kind == NODE_ELEMENT && (document->nodes[inner].tag == TAG_SVG || document->nodes[inner].tag == TAG_IMG))
                return 0;
        }
        return 1;
    }
    return tag == TAG_IMG || tag == TAG_IFRAME || tag == TAG_INPUT || tag == TAG_TEXTAREA || tag == TAG_SELECT || tag == TAG_SVG ||
           tag == TAG_VIDEO || tag == TAG_AUDIO;
}

// A dimension attribute's leading digits ("640", "640px"); 0 when absent or not a number.
static float media_attribute_length(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    const char *value = document_attribute(document, node, name, &length);
    float result = 0;
    for (size_t index = 0; value && index < length && value[index] >= '0' && value[index] <= '9'; index++)
        result = result * 10 + (float)(value[index] - '0');
    return result;
}

// A <video>'s box: CSS width/height, else its width/height attributes, else the video's own
// size once known, else HTML's 300 x 150; one side given keeps the video's aspect ratio (2:1
// before it is known). <audio controls>: its controls, 300 x 54 unless CSS says otherwise.
static void media_box_size(Layout *layout, uint32_t node, TagId tag, float *width, float *height)
{
    const Document *document = layout->document;
    const ComputedStyle *computed = style_of(document, node);
    const DocumentMedia *media = document_media_for(document, node);
    float natural_width = media && media->natural_width ? (float)media->natural_width : 0;
    float natural_height = media && media->natural_height ? (float)media->natural_height : 0;
    float default_width = tag == TAG_AUDIO ? 300 : natural_width > 0 ? natural_width : 300;
    float default_height = tag == TAG_AUDIO ? 54 : natural_height > 0 ? natural_height : 150;
    float ratio = tag == TAG_AUDIO ? 0 : natural_width > 0 && natural_height > 0 ? natural_height / natural_width : 0.5f;
    float w = 0;
    float h = 0;
    if (computed && definite_length(&computed->width, layout->line_width))
        w = resolve_length(&computed->width, layout->line_width);
    else if (tag == TAG_VIDEO)
        w = media_attribute_length(document, node, "width");
    if (computed && computed->height.kind == LENGTH_FIXED && computed->height.percent == 0 && computed->height.px > 0)
        h = computed->height.px;
    else if (tag == TAG_VIDEO)
        h = media_attribute_length(document, node, "height");
    if (w <= 0 && h <= 0) {
        w = default_width;
        h = default_height;
    } else if (h <= 0) {
        h = ratio > 0 ? w * ratio : default_height;
    } else if (w <= 0) {
        w = ratio > 0 ? h / ratio : default_width;
    }
    // max-width: 100% (every responsive player has it) holds the box inside its container.
    if (computed && definite_length(&computed->max_width, layout->line_width)) {
        float maximum = resolve_length(&computed->max_width, layout->line_width);
        if (maximum > 0 && w > maximum) {
            if (ratio > 0 && !(computed->height.kind == LENGTH_FIXED && computed->height.px > 0))
                h = maximum * ratio;
            w = maximum;
        }
    }
    *width = w;
    *height = h;
}

// Images and form controls: one box on the current line, never a block with children.
static void layout_atomic(Layout *layout, uint32_t node, TagId tag, const Style *style)
{
    const Document *document = layout->document;
    if (tag == TAG_IFRAME) {
        // CSS px width/height, else HTML's 300 x 150 (js_seam.c frame_size_of gives the
        // frame's own viewport the same numbers). Sits on the baseline like an image.
        const ComputedStyle *computed = style_of(document, node);
        float width = 300;
        float height = 150;
        if (computed && definite_length(&computed->width, layout->line_width))
            width = resolve_length(&computed->width, layout->line_width);
        if (computed && computed->height.kind == LENGTH_FIXED && computed->height.percent == 0 && computed->height.px > 0)
            height = computed->height.px;
        add_image(layout, style, node, width, height);
        if (layout->line_item_count > 0)
            layout->items[layout->line_item_count - 1].is_box = 5;
        return;
    }
    if (tag == TAG_IMG) {
        // A known size (attributes, or the decoded image) gets the image box, so the page
        // does not jump when the pixels arrive; otherwise the alt-text box as before.
        const PageImage *image = image_for_node(document, node);
        float width;
        float height;
        if (image && image->state != IMAGE_BROKEN && image_css_size(document, node, layout->line_width, &width, &height) && width > 0 &&
            height > 0) {
            add_image(layout, style, node, width, height);
            return;
        }
        const char *label;
        size_t label_length;
        if (box_label(layout, node, &label, &label_length))
            add_box(layout, style, label, label_length, style->link);
        return;
    }
    if (tag == TAG_VIDEO || tag == TAG_AUDIO) {
        float width;
        float height;
        media_box_size(layout, node, tag, &width, &height);
        add_image(layout, style, node, width, height);
        if (layout->line_item_count > 0)
            layout->items[layout->line_item_count - 1].is_box = 8;
        return;
    }
    if (tag == TAG_SVG) {
        float width;
        float height;
        svg_box_size(layout, node, &width, &height);
        add_image(layout, style, node, width, height);
        if (layout->line_item_count > 0)
            layout->items[layout->line_item_count - 1].is_box = 6;
        return;
    }
    // Controls are atomic boxes: a <button>'s children are its label, not page text.
    add_control(layout, node, style);
}

static void layout_node(Layout *layout, uint32_t node, const Style *parent_style, ListState *list)
{
    node_visits++;
    const Document *document = layout->document;
    const Node *current = &document->nodes[node];
    if (current->kind == NODE_TEXT) {
        feed_text(layout, parent_style, document->strings + current->data_offset, current->data_length);
        return;
    }
    if (current->kind != NODE_ELEMENT)
        return;
    layout_element(layout, node, style_of(document, node), parent_style, list);
}

// layout_node for an element whose computed style the caller already has (layout_children
// looks at it first for table parts; one lookup instead of two on every element of a page).
__attribute__((noinline)) static void layout_element(Layout *layout, uint32_t node, const ComputedStyle *computed, const Style *parent_style, ListState *list)
{
    const Document *document = layout->document;
    const Node *current = &document->nodes[node];
    TagId tag = (TagId)current->tag;
    if (!computed || computed->display == STYLE_DISPLAY_NONE)
        return;
    if (computed->position == POSITION_ABSOLUTE || computed->position == POSITION_FIXED) {
        defer_box(layout, node, parent_style, computed);  // laid out after the normal flow
        return;
    }
    if (computed->float_side && tag != TAG_HTML && tag != TAG_BODY) {
        layout_float(layout, node, parent_style, computed);
        return;
    }
    Style style = style_from_computed(layout, node, tag, parent_style, computed);
    style.element = node;
    if (tag == TAG_BR) {
        line_break(layout, &style);
        return;
    }
    if (is_atomic(document, node, tag)) {
        layout_atomic(layout, node, tag, &style);
        return;
    }
    switch (computed->display) {
    case STYLE_DISPLAY_BLOCK:
    case STYLE_DISPLAY_LIST_ITEM:
    case STYLE_DISPLAY_FLEX:
    case STYLE_DISPLAY_TABLE_ROW:
    case STYLE_DISPLAY_TABLE:
    case STYLE_DISPLAY_TABLE_ROW_GROUP:
    case STYLE_DISPLAY_TABLE_HEADER_GROUP:
    case STYLE_DISPLAY_TABLE_FOOTER_GROUP:
    case STYLE_DISPLAY_TABLE_CAPTION:
        layout_block(layout, node, tag, &style, computed, list);
        return;
    case STYLE_DISPLAY_INLINE_BLOCK:
    case STYLE_DISPLAY_INLINE_FLEX:
    case STYLE_DISPLAY_INLINE_TABLE:
        add_atom(layout, node, parent_style, computed);
        return;
    case STYLE_DISPLAY_TABLE_COLUMN:
    case STYLE_DISPLAY_TABLE_COLUMN_GROUP:
        return;  // columns have no boxes of their own
    case STYLE_DISPLAY_TABLE_CELL:
        if (layout->line_item_count > 0) {
            // Cells on one row are kept apart by a space.
            layout->pending_space = 1;
            layout->pending_space_width = measure(layout, style.flags, style.font_size, " ", 1);
        }
        layout_children_with_pseudo(layout, node, tag, &style, list);
        return;
    default:
        layout_children_with_pseudo(layout, node, tag, &style, list);
        return;
    }
}

void layout_set_viewport(float height, float pixel_ratio)
{
    if (height > 0)
        viewport_height = height;
    if (pixel_ratio > 0)
        device_pixel_ratio = pixel_ratio;
}

float layout_viewport_height(void)
{
    return viewport_height;
}

static void layout_begin(Layout *layout, const Document *document, const FontMetrics *metrics, float width, Arena *frame)
{
    memset(layout, 0, sizeof *layout);
    layout->document = document;
    layout->metrics = metrics;
    layout->frame = frame;
    layout->line_width = width > MINIMUM_LINE_WIDTH ? width : MINIMUM_LINE_WIDTH;
    layout->viewport_width = width;
    layout->containing_height = viewport_height;
    layout->strut_size = BASE_FONT_SIZE;
    layout->hit_item = NODE_NONE;
    layout->find_node = NODE_NONE;
    layout->hit_block = NODE_NONE;
    layout->strut_line_height = -1;
    layout->forced_node = NODE_NONE;
    layout->stretch_node = NODE_NONE;
    layout->flex_min_height = -1;
    layout->flex_max_height = -1;
    layout->collapsed_node = NODE_NONE;
    layout->first_letter_block = NODE_NONE;
    layout->containing = UINT32_MAX;
    layout->fixed_containing = UINT32_MAX;
    layout->open_segment = UINT32_MAX;
    layout->clip_top = UINT32_MAX;
    layout->flex_item = NODE_NONE;
    layout->clip_right = UNBOUNDED_WIDTH * 4;
    // Styles first (a cache: cheap when nothing changed). Computing them fills the page's
    // style set, which is why the const goes here: it is the document's own derived data.
    MediaEnvironment environment = {width, viewport_height, device_pixel_ratio};
    style_compute((Document *)document, &environment);
}

// ---- paint order (#78) -------------------------------------------------------------------
//
// CSS 2.1 Appendix E, as far as layout models it. A stacking context paints its own box
// (background, borders), its children with negative z-index (by z, then tree order), its flow
// content, then in tree order its positioned descendants with z-index auto or 0 and the boxes
// that form stacking contexts of their own (opacity < 1, translate), then its children with
// positive z-index (by z). A positioned box with z-index auto is not a context: what it
// contains that is positioned paints in its parent's context, after it.
//
// Layout writes the flow in tree order and deferred boxes after it, recording a PaintSegment
// per such box and a ClipRecord per clip it opens. This pass copies the list once into that
// order. A segment moved out of a box that clips keeps the clip: the CLIP_PUSH ops open at its
// start, pushed inside the context it paints in, are written again around it. Floats in a
// positioned box paint with it (layout_block); other floats stay where layout put them.
//
// z-index applies to flex items too (Layout.flex_item), positioned or not.
//
// Not modelled: inside one context, block backgrounds paint in tree order with the inline
// content rather than all before it (CSS steps 3 and 5): a later block pulled up over earlier
// text by a negative margin covers it. Abs children of a flex container are deferred before
// its items (they sort before items that precede them). Hit testing is a pass of its own and
// does not read paint order.
//
// Cost: no walk over the list. Clip chains come from the records, and every region copied
// whole is balanced (a box's content between its own clip push and pop), so only the few ops
// at a context's edges (its layer and clip ops) are looked at one by one.

// One run of the new order: `size` bytes of the old list from `source`, or an op the pass writes
// itself: (source SIZE_MAX) a CLIP_POP written again, PAINT_OPACITY_END, or PAINT_OPACITY_BASE +
// alpha for an OPACITY that opens a group (#110). Every source at or above PAINT_WRITTEN is one
// of those; no list comes near that size. The pass plans the order as pieces first and moves bytes once at
// the end, and only from the first byte that moves: a list whose boxes all stay put is not
// copied at all, and one whose fixed boxes go to the end copies just its tail.
typedef struct PaintPiece {
    size_t source;
    size_t size;
} PaintPiece;

#define PAINT_OPACITY_END (SIZE_MAX - 1)
#define PAINT_OPACITY_BASE (SIZE_MAX - 512)
#define PAINT_WRITTEN PAINT_OPACITY_BASE

typedef struct PaintWriter {
    Arena *frame;
    const char *source;  // the old list (op kinds are read from it)
    PaintPiece *pieces;
    uint32_t piece_count;
    uint32_t piece_capacity;
    size_t length;         // of the new list so far
    uint32_t inserted;     // clip ops written again
    uint32_t folded;       // LAYER ops dropped (a fixed layer inside a fixed layer)
    uint32_t fixed_depth;  // fixed layers nested in this one: only the outermost writes its LAYER ops
    // Inside a transparent context (PaintSegment.transparent): ops are copied one by one and the
    // drawing ones dropped, counted for the list's item count.
    uint32_t transparent;
    uint32_t dropped;
    // The CLIP_PUSH ops still open, as offsets in the old list (every push written is one of
    // its ops), outermost first. Kept from the edges of contexts and the ops written again;
    // the regions copied whole are balanced.
    size_t *clips;
    uint32_t clip_depth;
    uint32_t clip_capacity;
    int failed;
} PaintWriter;

typedef struct PaintOrder {
    const char *bytes;  // the list as layout wrote it
    size_t length;
    const PaintSegment *segments;
    uint32_t count;       // segments; index count stands for the root context
    size_t root_content;  // after the canvas background: where the root's negative z-index children go
    const ClipRecord *clip_records;
    // The range tree: each segment's directly enclosed segments by start, the root's at count.
    uint32_t *range_first;
    uint32_t *range_next;
    // The paint tree in tree order: children of a segment (or of the root, at count).
    uint32_t *paint_first;
    uint32_t *paint_last;
    uint32_t *paint_next;
    uint32_t *contexts;  // per segment: 1 when it paints as a stacking context (depth-limited)
    uint32_t *chain;     // scratch: one segment's clip chain at a time, innermost first
    uint32_t *open;      // the clips written again and still open, outermost first; each context
    uint32_t open_top;   // uses the part above where it started
    uint32_t *list;      // per context, its paint list; nested contexts stack theirs above
    uint32_t list_top;
    uint32_t *stack;     // scratch for building one paint list
} PaintOrder;

// Bytes [source, source + size) of the old list next, or a CLIP_POP (source SIZE_MAX, 8 bytes).
static void paint_piece(PaintWriter *writer, size_t source, size_t size)
{
    if (writer->failed || size == 0)
        return;
    writer->length += size;
    if (source < PAINT_WRITTEN && writer->piece_count > 0) {
        PaintPiece *last = &writer->pieces[writer->piece_count - 1];
        if (last->source < PAINT_WRITTEN && last->source + last->size == source) {
            last->size += size;
            return;
        }
    }
    if (writer->piece_count == writer->piece_capacity) {
        uint32_t capacity = writer->piece_capacity ? writer->piece_capacity * 2 : 64;
        PaintPiece *grown = arena_resize(writer->frame, writer->pieces, (size_t)capacity * sizeof *grown);
        if (!grown) {
            writer->failed = 1;
            return;
        }
        writer->pieces = grown;
        writer->piece_capacity = capacity;
    }
    writer->pieces[writer->piece_count].source = source;
    writer->pieces[writer->piece_count].size = size;
    writer->piece_count++;
}

// One op of the old list, with the clip stack and layer folding kept.
static void paint_op(PaintWriter *writer, size_t source, size_t size)
{
    uint32_t kind;
    memcpy(&kind, writer->source + source, 4);
    if (writer->transparent && kind != DISPLAY_LINK && kind != DISPLAY_CLIP_PUSH && kind != DISPLAY_CLIP_POP && kind != DISPLAY_LAYER) {
        writer->dropped++;
        return;
    }
    if (kind == DISPLAY_LAYER) {
        uint32_t mode;
        memcpy(&mode, writer->source + source + 4, 4);
        int keep = mode == LAYER_FIXED ? writer->fixed_depth++ == 0 : writer->fixed_depth > 0 && --writer->fixed_depth == 0;
        if (!keep) {
            writer->folded++;
            return;
        }
    }
    if (kind == DISPLAY_CLIP_PUSH) {
        if (writer->clip_depth == writer->clip_capacity) {
            writer->failed = 1;
            return;
        }
        writer->clips[writer->clip_depth++] = source;
    } else if (kind == DISPLAY_CLIP_POP && writer->clip_depth > 0) {
        writer->clip_depth--;
    }
    paint_piece(writer, source, size);
}

static void paint_pop(PaintWriter *writer)
{
    if (writer->clip_depth > 0)
        writer->clip_depth--;
    paint_piece(writer, SIZE_MAX, 8);
    writer->inserted++;
}

// [start, end) of the old list, op by op (a context's edges: its layer and clip ops).
static void paint_ops(PaintWriter *writer, const PaintOrder *order, size_t start, size_t end)
{
    size_t at = start;
    while (at < end) {
        size_t size = op_size(order->bytes, at, end);
        if (size == 0)
            return;
        paint_op(writer, at, size);
        at += size;
    }
}

// The bytes of [from, to) that belong to `owner` itself (a segment, or the root at count):
// everything but the ranges of the segments it encloses, which are written where they paint.
// `edge`: the region holds unbalanced clip or layer ops and is copied op by op.
static void paint_own(PaintWriter *writer, const PaintOrder *order, uint32_t owner, size_t from, size_t to, int edge)
{
    if (writer->transparent)
        edge = 1;
    size_t cursor = from;
    for (uint32_t child = order->range_first[owner]; child != UINT32_MAX && cursor < to; child = order->range_next[child]) {
        const PaintSegment *inner = &order->segments[child];
        if (inner->end <= cursor || inner->start >= to)
            continue;
        if (inner->start > cursor) {
            if (edge)
                paint_ops(writer, order, cursor, inner->start);
            else
                paint_piece(writer, cursor, inner->start - cursor);
        }
        cursor = inner->end;
    }
    if (cursor < to) {
        if (edge)
            paint_ops(writer, order, cursor, to);
        else
            paint_piece(writer, cursor, to - cursor);
    }
}

typedef struct PaintRank {
    uint32_t segment;
    uint32_t position;  // in tree order
    int32_t bucket;     // 0 negative z-index, 1 auto or 0, 2 positive
    int32_t z;
} PaintRank;

static int paint_rank_before(const void *left_pointer, const void *right_pointer)
{
    const PaintRank *left = left_pointer;
    const PaintRank *right = right_pointer;
    if (left->bucket != right->bucket)
        return left->bucket < right->bucket ? -1 : 1;
    if (left->z != right->z)
        return left->z < right->z ? -1 : 1;
    return left->position < right->position ? -1 : left->position > right->position;
}

// Closes the clips this context wrote again, down to `base` of the shared stack.
static void paint_unwind(PaintWriter *writer, PaintOrder *order, uint32_t base)
{
    while (order->open_top > base) {
        paint_pop(writer);
        order->open_top--;
    }
}

static void paint_context(PaintWriter *writer, PaintOrder *order, uint32_t context);

// One segment of a context's list, inside the clips it had where layout wrote it: those
// pushed inside the context (before it, the context's own are open). Consecutive segments
// share what their chains share (a WebBloks form is twenty nested boxes under the same
// clips): only the part that differs is closed and opened again.
static void paint_segment(PaintWriter *writer, PaintOrder *order, uint32_t index, size_t context_content, uint32_t base)
{
    const PaintSegment *segment = &order->segments[index];
    uint32_t length = 0;
    for (uint32_t clip = segment->clip; clip != UINT32_MAX && order->clip_records[clip].offset >= context_content; clip = order->clip_records[clip].parent)
        order->chain[length++] = clip;
    // chain is innermost first; the open stack outermost first.
    uint32_t common = 0;
    while (common < length && base + common < order->open_top && order->open[base + common] == order->chain[length - 1 - common])
        common++;
    paint_unwind(writer, order, base + common);
    for (uint32_t position = common; position < length; position++) {
        uint32_t clip = order->chain[length - 1 - position];
        paint_op(writer, order->clip_records[clip].offset, 20);
        writer->inserted++;
        order->open[order->open_top++] = clip;
    }
    writer->transparent += segment->transparent;
    // The group sits inside the clips the segment paints in and around everything the context
    // paints, its own clip push and pop included, so groups and clips nest.
    int group = order->contexts[index] && segment->alpha < 255 && !writer->transparent;
    if (!segment->deferred) {
        if (order->contexts[index]) {
            if (group) {
                paint_piece(writer, PAINT_OPACITY_BASE + segment->alpha, 8);
                writer->inserted++;
            }
            paint_context(writer, order, index);
            if (group) {
                paint_piece(writer, PAINT_OPACITY_END, 8);
                writer->inserted++;
            }
        } else
            paint_own(writer, order, index, segment->start, segment->end, 0);
        writer->transparent -= segment->transparent;
        return;
    }
    // An absolute or fixed box: out of every clip still open (the context's own and its
    // ancestors'), and back in after. Its own ops hold its containing block's clip.
    uint32_t depth = writer->clip_depth;
    size_t *reopen = depth ? arena_alloc(writer->frame, (size_t)depth * sizeof *reopen) : NULL;
    if (depth && !reopen) {
        writer->failed = 1;
        writer->transparent -= segment->transparent;
        return;
    }
    if (depth)
        memcpy(reopen, writer->clips, (size_t)depth * sizeof *reopen);
    for (uint32_t level = 0; level < depth; level++)
        paint_pop(writer);
    if (order->contexts[index]) {
        if (group) {
            paint_piece(writer, PAINT_OPACITY_BASE + segment->alpha, 8);
            writer->inserted++;
        }
        paint_context(writer, order, index);
        if (group) {
            paint_piece(writer, PAINT_OPACITY_END, 8);
            writer->inserted++;
        }
    } else
        paint_own(writer, order, index, segment->start, segment->end, 0);
    writer->transparent -= segment->transparent;
    for (uint32_t level = 0; level < depth && !writer->failed; level++) {
        paint_op(writer, reopen[level], 20);
        writer->inserted++;
    }
    arena_release(writer->frame, reopen);
}

// A stacking context (a segment, or the root at count): its own box, negative z-index, its
// flow, auto/0 in tree order, positive z-index.
static void paint_context(PaintWriter *writer, PaintOrder *order, uint32_t context)
{
    size_t start = 16;
    size_t content = order->root_content;
    size_t tail = order->length;
    size_t end = order->length;
    if (context != order->count) {
        start = order->segments[context].start;
        content = order->segments[context].content;
        tail = order->segments[context].tail;
        end = order->segments[context].end;
    }
    // Its list: the paint tree below it in tree order, not entering nested contexts.
    uint32_t list_base = order->list_top;
    uint32_t depth = 0;
    if (order->paint_first[context] != UINT32_MAX)
        order->stack[depth++] = order->paint_first[context];
    while (depth > 0) {
        uint32_t index = order->stack[--depth];
        order->list[order->list_top++] = index;
        if (order->paint_next[index] != UINT32_MAX)
            order->stack[depth++] = order->paint_next[index];
        if (!order->contexts[index] && order->paint_first[index] != UINT32_MAX)
            order->stack[depth++] = order->paint_first[index];
    }
    uint32_t count = order->list_top - list_base;
    PaintRank *ranks = count ? arena_alloc(writer->frame, (size_t)count * sizeof *ranks) : NULL;
    if (count && !ranks) {
        writer->failed = 1;
        return;
    }
    for (uint32_t position = 0; position < count; position++) {
        const PaintSegment *segment = &order->segments[order->list[list_base + position]];
        ranks[position].segment = order->list[list_base + position];
        ranks[position].position = position;
        ranks[position].bucket = segment->z < 0 ? 0 : segment->z > 0 ? 2 : 1;
        ranks[position].z = segment->z;
    }
    order->list_top = list_base;
    if (count > 1)
        qsort(ranks, count, sizeof *ranks, paint_rank_before);
    uint32_t next = 0;
    uint32_t clip_base = order->open_top;
    paint_own(writer, order, context, start, content, context != order->count);
    for (; next < count && ranks[next].bucket == 0; next++)
        paint_segment(writer, order, ranks[next].segment, content, clip_base);
    paint_unwind(writer, order, clip_base);
    paint_own(writer, order, context, content, tail, 0);
    for (; next < count; next++)
        paint_segment(writer, order, ranks[next].segment, content, clip_base);
    paint_unwind(writer, order, clip_base);
    paint_own(writer, order, context, tail, end, context != order->count);
    arena_release(writer->frame, ranks);
}

typedef struct PaintRange {
    size_t start;
    size_t end;
    uint32_t segment;
} PaintRange;

// By start, the longer of two that start together first (it encloses the other).
static int paint_range_before(const void *left_pointer, const void *right_pointer)
{
    const PaintRange *left = left_pointer;
    const PaintRange *right = right_pointer;
    if (left->start != right->start)
        return left->start < right->start ? -1 : 1;
    if (left->end != right->end)
        return left->end > right->end ? -1 : 1;
    return left->segment < right->segment ? -1 : left->segment > right->segment;
}

// Puts the display list in stacking order (see above). Out of memory: the list stays in flow
// order, which is what it was before #78.
static void paint_reorder(Layout *layout, size_t root_content)
{
    uint32_t count = layout->segment_count;
    if (count == 0 || layout->hit_testing || layout->length <= 16 || layout->clip_records_lost)
        return;
    // Segments never laid out (a deferred box past the limit) or cut short: empty, at the start.
    for (uint32_t index = 0; index < count; index++) {
        PaintSegment *segment = &layout->segments[index];
        if (segment->start == SIZE_MAX || segment->end == SIZE_MAX || segment->start > segment->end || segment->end > layout->length) {
            segment->start = 16;
            segment->end = 16;
            segment->clip = UINT32_MAX;
        }
        if (segment->content == SIZE_MAX || segment->content < segment->start || segment->content > segment->end)
            segment->content = segment->start;
        if (segment->tail == SIZE_MAX || segment->tail < segment->content || segment->tail > segment->end)
            segment->tail = segment->end;
        if (segment->clip != UINT32_MAX && segment->clip >= layout->clip_record_count)
            segment->clip = UINT32_MAX;
    }
    PaintOrder order;
    memset(&order, 0, sizeof order);
    order.bytes = layout->bytes;
    order.length = layout->length;
    order.segments = layout->segments;
    order.count = count;
    order.root_content = root_content;
    order.clip_records = layout->clip_records;
    uint32_t clips = layout->clip_record_count;
    size_t words = (size_t)(count + 1) * 5 + (size_t)count * 4 + (size_t)clips * 2 + 2;
    uint32_t *scratch = arena_alloc(layout->frame, words * sizeof(uint32_t));
    PaintRange *sorted = arena_alloc(layout->frame, (size_t)count * sizeof *sorted);
    PaintWriter writer;
    memset(&writer, 0, sizeof writer);
    writer.frame = layout->frame;
    writer.source = layout->bytes;
    writer.length = 16;
    writer.clip_capacity = clips + 1;
    writer.clips = arena_alloc(layout->frame, (size_t)writer.clip_capacity * sizeof *writer.clips);
    if (!scratch || !sorted || !writer.clips) {
        arena_release(layout->frame, scratch);
        arena_release(layout->frame, sorted);
        arena_release(layout->frame, writer.clips);
        return;
    }
    order.range_first = scratch;
    order.range_next = order.range_first + count + 1;
    order.paint_first = order.range_next + count + 1;
    order.paint_last = order.paint_first + count + 1;
    order.paint_next = order.paint_last + count + 1;
    order.contexts = order.paint_next + count + 1;
    order.list = order.contexts + count;
    order.stack = order.list + count;
    uint32_t *open_ranges = order.stack + count;
    order.chain = open_ranges + count;
    order.open = order.chain + clips + 1;
    for (uint32_t index = 0; index <= count; index++) {
        order.range_first[index] = UINT32_MAX;
        order.range_next[index] = UINT32_MAX;
        order.paint_first[index] = UINT32_MAX;
        order.paint_last[index] = UINT32_MAX;
        order.paint_next[index] = UINT32_MAX;
    }
    // The paint tree: index order is tree order (segments are made where their box sits).
    // Contexts nest at most 64 deep; deeper ones paint as part of their parent's (the
    // recursion is bounded, like nested layouts are).
    for (uint32_t index = 0; index < count; index++) {
        uint32_t parent = layout->segments[index].parent < index ? layout->segments[index].parent : count;
        if (order.paint_last[parent] == UINT32_MAX)
            order.paint_first[parent] = index;
        else
            order.paint_next[order.paint_last[parent]] = index;
        order.paint_last[parent] = index;
        uint32_t depth = parent < count ? order.list[parent] : 0;  // list doubles as context depth here
        order.contexts[index] = layout->segments[index].context && depth < 64;
        order.list[index] = depth + order.contexts[index];
    }
    // The range tree: by start, longer first; a stack of open ranges gives each its enclosing
    // one. An empty segment where a longer one starts is inside it; at its end, after it.
    for (uint32_t index = 0; index < count; index++) {
        sorted[index].start = layout->segments[index].start;
        sorted[index].end = layout->segments[index].end;
        sorted[index].segment = index;
    }
    qsort(sorted, count, sizeof *sorted, paint_range_before);
    uint32_t open_count = 0;
    uint32_t *last_child = order.stack;  // free until the paint lists are built
    for (uint32_t index = 0; index < count; index++)
        last_child[index] = UINT32_MAX;
    uint32_t root_last = UINT32_MAX;
    for (uint32_t position = 0; position < count; position++) {
        uint32_t index = sorted[position].segment;
        while (open_count > 0 && layout->segments[open_ranges[open_count - 1]].end <= sorted[position].start)
            open_count--;
        uint32_t owner = open_count > 0 ? open_ranges[open_count - 1] : count;
        uint32_t *owner_last = owner == count ? &root_last : &last_child[owner];
        if (*owner_last == UINT32_MAX)
            order.range_first[owner] = index;
        else
            order.range_next[*owner_last] = index;
        *owner_last = index;
        open_ranges[open_count++] = index;
    }
    arena_release(layout->frame, sorted);
    paint_context(&writer, &order, count);
    arena_release(layout->frame, scratch);
    arena_release(layout->frame, writer.clips);
    // Bytes move from the first piece that is not where it already is; before it, nothing does.
    size_t unmoved = 16;
    uint32_t first_moved = 0;
    while (first_moved < writer.piece_count && writer.pieces[first_moved].source == unmoved) {
        unmoved += writer.pieces[first_moved].size;
        first_moved++;
    }
    size_t total = writer.length;
    if (writer.failed || (first_moved == writer.piece_count && total == layout->length)) {
        arena_release(layout->frame, writer.pieces);
        return;
    }
    // Clip ops written again can make the list longer than its block.
    if (total > layout->capacity) {
        char *grown = arena_resize(layout->frame, layout->bytes, total);
        if (!grown) {
            arena_release(layout->frame, writer.pieces);
            return;
        }
        layout->bytes = grown;
        layout->capacity = total;
    }
    // In place, with a scratch copy of everything that moves except its largest run: on a
    // long page that run is most of the flow and only shifts, and a fresh buffer the size of the
    // list costs page faults that were measured at ~10x the copy (github: 203 us a layout).
    // 1. note where each piece lands and pick the largest from the old list; 2. copy the others
    // aside (every source is still intact); 3. memmove the largest into place; 4. the others.
    uint32_t largest = UINT32_MAX;
    size_t aside = 0;
    for (uint32_t index = first_moved; index < writer.piece_count; index++) {
        const PaintPiece *piece = &writer.pieces[index];
        aside += piece->size;
        if (piece->source < PAINT_WRITTEN && (largest == UINT32_MAX || piece->size > writer.pieces[largest].size))
            largest = index;
    }
    if (largest != UINT32_MAX)
        aside -= writer.pieces[largest].size;
    char *scratch_bytes = aside ? arena_alloc(layout->frame, aside) : NULL;
    if (aside && !scratch_bytes) {
        arena_release(layout->frame, writer.pieces);
        return;
    }
    size_t at = 0;
    for (uint32_t index = first_moved; index < writer.piece_count; index++) {
        const PaintPiece *piece = &writer.pieces[index];
        if (index == largest)
            continue;
        if (piece->source == SIZE_MAX) {
            put_u32(scratch_bytes + at, DISPLAY_CLIP_POP);
            put_u32(scratch_bytes + at + 4, 0);
        } else if (piece->source == PAINT_OPACITY_END) {
            put_u32(scratch_bytes + at, DISPLAY_OPACITY_END);
            put_u32(scratch_bytes + at + 4, 0);
        } else if (piece->source >= PAINT_OPACITY_BASE) {
            put_u32(scratch_bytes + at, DISPLAY_OPACITY);
            put_u32(scratch_bytes + at + 4, (uint32_t)(piece->source - PAINT_OPACITY_BASE));
        } else {
            memcpy(scratch_bytes + at, layout->bytes + piece->source, piece->size);
        }
        at += piece->size;
    }
    size_t output = unmoved;
    for (uint32_t index = first_moved; index < writer.piece_count && largest != UINT32_MAX; index++) {
        if (index == largest) {
            memmove(layout->bytes + output, layout->bytes + writer.pieces[index].source, writer.pieces[index].size);
            break;
        }
        output += writer.pieces[index].size;
    }
    output = unmoved;
    at = 0;
    for (uint32_t index = first_moved; index < writer.piece_count; index++) {
        size_t size = writer.pieces[index].size;
        if (index != largest) {
            memcpy(layout->bytes + output, scratch_bytes + at, size);
            at += size;
        }
        output += size;
    }
    arena_release(layout->frame, scratch_bytes);
    arena_release(layout->frame, writer.pieces);
    layout->length = total;
    layout->item_count = layout->item_count + writer.inserted - writer.folded - writer.dropped;
}

static void layout_pass(Layout *layout);

static uint32_t layout_passes;

uint32_t layout_pass_count(void)
{
    return layout_passes;
}

uint64_t layout_node_visits(void)
{
    return node_visits;
}

// Every layout pass (display list, hit test, geometry question) goes through here.
static void layout_run(Layout *layout)
{
    layout_passes++;
    TIMING_START(started);
    TIMING_PHASE_ENTER(TIMING_PHASE_LAYOUT);
    layout_pass(layout);
    if (layout->measures) {
        arena_release(layout->frame, layout->measures->entries);
        arena_release(layout->frame, layout->measures->first);
        arena_release(layout->frame, layout->measures);
        layout->measures = NULL;
    }
    arena_release(layout->frame, layout->segments);
    layout->segments = NULL;
    layout->segment_count = 0;
    layout->segment_capacity = 0;
    arena_release(layout->frame, layout->clip_records);
    layout->clip_records = NULL;
    layout->clip_record_count = 0;
    layout->clip_record_capacity = 0;
    TIMING_ADD(started, layout_ms, layout_runs);
    TIMING_PHASE_LEAVE();
}

// The canvas background: the root element's, or body's when the root has none. Pages
// like Speedometer's put only absolutely positioned boxes in body, so body is 0 px tall
// and its dark background would paint nothing while its light text lands on white.
static uint32_t canvas_background(const Document *document, uint32_t *color)
{
    *color = 0;
    uint32_t root = document->nodes[DOCUMENT_NODE_INDEX].first_child;
    while (root != NODE_NONE && document->nodes[root].kind != NODE_ELEMENT)
        root = document->nodes[root].next_sibling;
    if (root == NODE_NONE || document->nodes[root].tag != TAG_HTML)
        return NODE_NONE;
    const ComputedStyle *computed = style_of(document, root);
    if (computed && computed->display != STYLE_DISPLAY_NONE && ((computed->background_color >> 24) != 0 || computed->background_image)) {
        *color = computed->background_color;
        return root;
    }
    for (uint32_t child = document->nodes[root].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind != NODE_ELEMENT || document->nodes[child].tag != TAG_BODY)
            continue;
        computed = style_of(document, child);
        if (computed && computed->display != STYLE_DISPLAY_NONE && ((computed->background_color >> 24) != 0 || computed->background_image)) {
            *color = computed->background_color;
            return child;
        }
        break;
    }
    return NODE_NONE;
}

static void layout_pass(Layout *layout)
{
    if (style_uses_counters(layout->document))
        generated_pass(layout);
    uint32_t canvas_color;
    layout->canvas_source = canvas_background(layout->document, &canvas_color);
    size_t canvas_offset = SIZE_MAX;
    size_t canvas_pattern = SIZE_MAX;
    const ComputedStyle *canvas_style = layout->canvas_source != NODE_NONE ? style_of(layout->document, layout->canvas_source) : NULL;
    const PageImage *canvas_image = canvas_style && canvas_style->background_image && canvas_style->visible
                                        ? image_for_background(layout->document, layout->canvas_source) : NULL;
    if (layout->canvas_source != NODE_NONE && !layout->hit_testing && !layout->full) {
        canvas_offset = layout->length;
        emit_rect(layout, 0, 0, 0, 0, canvas_color, RECT_FILL);
        if (canvas_image && (canvas_image->state == IMAGE_DECODED || canvas_image->state == IMAGE_UPLOADED) && canvas_image->natural_width > 0 &&
            canvas_image->natural_height > 0) {
            canvas_pattern = layout->length;
            emit_pattern(layout, image_index(layout->document, canvas_image), canvas_image->generation, canvas_style->background_repeat);
            if (layout->length == canvas_pattern)
                canvas_pattern = SIZE_MAX;
        }
    }
    layout->root_box[2] = -1;
    // The root context's own box is the canvas: its negative z-index children paint after it.
    size_t root_content = layout->length;
    Style root;
    root.font_size = BASE_FONT_SIZE;
    root.flags = 0;
    root.color = TEXT_COLOR;
    root.preformatted = 0;
    root.link = NODE_NONE;
    root.element = NODE_NONE;
    root.line_height = -1;
    root.nowrap = 0;
    root.transform = TRANSFORM_NONE;
    root.word_break = WORD_BREAK_NORMAL;
    root.line_break = LINE_BREAK_AUTO;
    layout_children(layout, DOCUMENT_NODE_INDEX, &root, NULL);
    finish_line(layout);
    float flow_height = layout->cursor_y;
    float flow_margin = layout->pending_margin;
    float flow_negative = layout->pending_negative;
    // Taken before the positioned boxes are laid out: they do not lengthen the page.
    float overflow_bottom = layout->overflow_bottom;
    layout_deferred(layout, layout->line_width);
    layout->cursor_y = flow_height;
    layout->pending_margin = flow_margin;
    layout->pending_negative = flow_negative;
    if (overflow_bottom > flow_height + flow_margin) {
        flow_height = overflow_bottom;
        flow_margin = 0;
        layout->cursor_y = overflow_bottom;
        layout->pending_margin = 0;
        layout->pending_negative = 0;
    }
    // At least the viewport, and all of the page past it; sized after layout and never
    // counted in the page's extent.
    float canvas_width = layout->content_width > layout->line_width ? layout->content_width : layout->line_width;
    float canvas_height = flow_height + flow_margin > viewport_height ? flow_height + flow_margin : viewport_height;
    patch_rect(layout, canvas_offset, 0, 0, canvas_width, canvas_height);
    if (canvas_image && layout->image_tops) {
        uint32_t index = image_index(layout->document, canvas_image);
        layout->image_tops[index] = 0;
        layout->image_bottoms[index] = canvas_height;
    }
    if (canvas_pattern != SIZE_MAX) {
        // The root's (or body's) image over the whole canvas, positioned against the root
        // element's padding box (CSS 2.1 14.2), or the viewport when fixed.
        float area[4] = {0, 0, canvas_width, canvas_height};
        float origin[4] = {0, 0, layout->viewport_width, viewport_height};
        if (!canvas_style->background_fixed && layout->root_box[2] >= 0) {
            for (int field = 0; field < 4; field++)
                origin[field] = layout->root_box[field];
        }
        float tile[4];
        tile[2] = (float)canvas_image->natural_width;
        tile[3] = (float)canvas_image->natural_height;
        tile[0] = origin[0] + canvas_style->background_position[0].px + canvas_style->background_position[0].percent / 100 * (origin[2] - tile[2]);
        tile[1] = origin[1] + canvas_style->background_position[1].px + canvas_style->background_position[1].percent / 100 * (origin[3] - tile[3]);
        patch_pattern(layout, canvas_pattern, area, tile);
    }
    // Last: every offset patched above is into the list as layout wrote it.
    paint_reorder(layout, root_content);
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
    if (layout.hit_item != NODE_NONE && (layout.hit_block == NODE_NONE || layout.hit_item_layer >= layout.hit_block_layer))
        return layout.hit_item;
    return layout.hit_block != NODE_NONE ? layout.hit_block : layout.hit_item;
}

int layout_all_boxes(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float *boxes, uint8_t *found)
{
    memset(found, 0, document->node_count);
    Layout layout;
    layout_begin(&layout, document, metrics, width, frame);
    layout.hit_testing = 1;
    layout.hit_x = -1;
    layout.hit_y = -1;
    layout.all_boxes = boxes;
    layout.all_found = found;
    layout_run(&layout);
    arena_release(frame, layout.items);
    arena_release(frame, layout.line_text);
    return 0;
}

int layout_find_box(const Document *document, const FontMetrics *metrics, float width, Arena *frame, uint32_t node, float box[4])
{
    Layout layout;
    layout_begin(&layout, document, metrics, width, frame);
    layout.hit_testing = 1;
    layout.hit_x = -1;
    layout.hit_y = -1;
    layout.find_node = node;
    layout_run(&layout);
    arena_release(frame, layout.items);
    arena_release(frame, layout.line_text);
    if (!layout.found)
        return 0;
    memcpy(box, layout.found_box, sizeof layout.found_box);
    return 1;
}

int layout_image_boxes(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float *tops, float *bottoms)
{
    for (uint32_t index = 0; index < document->image_count; index++) {
        tops[index] = 1;
        bottoms[index] = 0;
    }
    Layout layout;
    layout_begin(&layout, document, metrics, width, frame);
    layout.hit_testing = 1;
    layout.hit_x = -1;
    layout.hit_y = -1;
    layout.image_tops = tops;
    layout.image_bottoms = bottoms;
    layout_run(&layout);
    arena_release(frame, layout.items);
    arena_release(frame, layout.line_text);
    return 0;
}

const char *layout_display_name(const Document *document, uint32_t node)
{
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return "";
    const ComputedStyle *computed = style_of(document, node);
    if (computed) {
        static const char *const names[] = {"inline", "block", "inline-block", "list-item", "flex", "inline-flex", "none", "table-row", "table-cell", "table",
                                            "table-row-group", "inline-table", "table-header-group", "table-footer-group", "table-caption",
                                            "table-column", "table-column-group"};
        if ((document->nodes[node].flags & NODE_FLAG_DISPLAY_NONE) || document_has_attribute(document, node, "hidden"))
            return "none";
        return names[computed->display];
    }
    if ((document->nodes[node].flags & NODE_FLAG_DISPLAY_NONE) || document_has_attribute(document, node, "hidden"))
        return "none";
    switch (tag_display((TagId)document->nodes[node].tag)) {
    case DISPLAY_NONE:
        return "none";
    case DISPLAY_BLOCK:
        return document->nodes[node].tag == TAG_LI ? "list-item" : "block";
    default:
        return document->nodes[node].tag == TAG_IMG || document->nodes[node].tag == TAG_INPUT ? "inline-block" : "inline";
    }
}

void layout_compute_styles(Document *document, float width)
{
    MediaEnvironment environment = {width > 0 ? width : 412, viewport_height, device_pixel_ratio};
    style_compute(document, &environment);
}
