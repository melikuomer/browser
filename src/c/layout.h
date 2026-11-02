// Block/inline layout with built-in default styles (no CSS yet), producing a flat display
// list per frame.
//
// Lifetimes: FontMetrics is process lifetime (measured once by the shell, see
// PageView.java), and so is the advance cache it points to (in the owner's process arena).
// Everything else layout allocates is frame lifetime and comes from the frame
// arena the caller passes: scratch goes back to it before returning, and the display list
// stays in it until the caller resets the arena (after copying the list across JNI).
//
// Units are CSS pixels; the shell scales by display density when drawing.
//
// Items are in paint order: a skin draws them first to last. Positioned boxes, z-index, opacity < 1
// and translate are already sorted into CSS 2.1 Appendix E stacking order by layout (#78), so
// a fixed layer can open anywhere in the list, not only at its end.
//
// Display list format (little-endian, every field 4 bytes, strings UTF-8 padded to 4):
//   header  u32 magic DISPLAY_LIST_MAGIC, u32 item count, f32 content width, f32 content height
//   TEXT    u32 1, f32 x, f32 baseline y, f32 font size, u32 flags (TEXT_*), u32 ARGB colour,
//           u32 byte length, bytes
//   RECT    u32 2, f32 x, f32 y, f32 width, f32 height, u32 ARGB colour, u32 flags (RECT_*)
//   LINK    u32 3, f32 x, f32 y, f32 width, f32 height, u32 byte length, href bytes (raw,
//           as written in the page; the shell resolves it against the page and base URL)
//   IMAGE   u32 4, f32 x, f32 y, f32 width, f32 height, u32 image index (Document.images),
//           u32 generation (the shell draws its bitmap for that index only if it was made
//           for this generation)
//   CLIP_PUSH u32 5, f32 x, f32 y, f32 width, f32 height;  CLIP_POP u32 6, u32 0
//   LAYER   u32 7, u32 mode (LAYER_FIXED: following items are in viewport coordinates and
//           do not scroll; LAYER_SCROLLING ends that)
//   PATTERN u32 8, f32 x, y, width, height (the area painted), f32 tile x, tile y, tile
//           width, tile height (one tile; the others repeat from it), u32 image index, u32
//           generation (as IMAGE), u32 repeat (bit 0 across, bit 1 down; a direction that
//           does not repeat draws the one tile): a CSS background-image
//   PATH    u32 9, f32 x, f32 y, u32 fill ARGB, u32 stroke ARGB (alpha 0: none), f32 stroke
//           width (CSS px), u32 flags (bit 0 even-odd fill, bits 1-2 cap butt/round/square,
//           bits 3-4 join miter/round/bevel), u32 float count, then the floats: commands
//           0 move x y, 1 line x y, 2 cubic x1 y1 x2 y2 x y, 3 close, every point relative
//           to (x, y): one shape of an inline <svg> (layout.c paint_svg)
//   BORDER  u32 10, f32 x, y, width, height (the border box), f32 widths top, right, bottom, left,
//           u32 ARGB colours in that order, u32 styles (a byte per side in that order, low byte
//           first, style.h BORDER_*), f32 radii: horizontal then vertical for the top-left,
//           top-right, bottom-right and bottom-left corners. 88 bytes.
//   OPACITY u32 11, u32 alpha 0..255: what follows, up to the matching OPACITY_END (u32 12, u32 0),
//           is drawn as one group and composited with that alpha (CSS opacity).
//   VIDEO   u32 13, f32 x, y, width, height (the <video>'s content box), u32 surface (platform.h
//           video_frame's key), u32 natural width, u32 natural height (0: unknown), u32 flags (0:
//           object-fit contain). 36 bytes. The skin draws the surface's newest frame letterboxed
//           on black, or puts a native video view over the rect (#89).
// BORDER is drawn by raster.c (the desktop skins' painter) but layout.c does not emit it yet:
// DisplayList.java throws on a kind it does not know, so emitting it waits until the phone's
// painter learns it too. Today borders arrive as four filled RECTs. OPACITY is emitted since
// #110 (paint_reorder writes the group around a box with 0 < opacity < 1) and both painters
// draw it: raster.c as a layer, PageView.java with saveLayerAlpha.
#ifndef BROWSER_LAYOUT_H
#define BROWSER_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

#define DISPLAY_LIST_MAGIC 0x314C4442u  // "BDL1"

enum {
    FONT_FACE_REGULAR = 0,
    FONT_FACE_BOLD = 1,
    FONT_FACE_MONOSPACE = 2,
    FONT_FACE_MONOSPACE_BOLD = 3,
    FONT_FACE_COUNT = 4,
};

// Advances for code points below this come from the table; Latin, Latin-1 and Latin
// Extended cover most of the web's non-CJK text.
#define FONT_TABLE_SIZE 768

// Advances past the table, measured by whoever draws the text (#94; NOTES.md "#94"): advances[i]
// is code_points[i]'s advance in em in that face, measured alone. Negative: could not measure
// (the estimate in FontMetrics is kept for it instead). Called on the thread that owns the cache.
typedef void (*FontMeasureFunction)(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances);

// Code point -> advance for the faces, filled on first use through a FontMeasureFunction. Its
// memory comes from the arena it was made in and lives as long as that arena. One thread uses
// it: the one that lays out with the FontMetrics it hangs off (the core thread's belongs to the
// Browser; a skin laying out its chrome on its UI thread makes its own).
typedef struct FontAdvanceCache FontAdvanceCache;

// Advance widths in em (the advance at font size 1). Italic uses the upright widths; the
// difference in Roboto is under 2%.
typedef struct FontMetrics {
    float advance[FONT_FACE_COUNT][FONT_TABLE_SIZE];
    float fallback_advance[FONT_FACE_COUNT];  // estimate past the table for code points that are not wide
    float wide_advance;                       // estimate for CJK, Hangul, full-width forms, emoji
    // Past the table, measured. NULL: the two estimates above. Marks and other zero-width code
    // points take 0 either way. Zero-initialise a FontMetrics before filling the table.
    FontAdvanceCache *measured;
} FontMetrics;

// NULL when the arena is out of memory.
FontAdvanceCache *font_advance_cache_create(Arena *arena, FontMeasureFunction measure, void *context);

typedef struct FontAdvanceCounts {
    uint32_t entries;      // (face, code point) pairs known, zero-width ones included
    uint32_t slots;        // table size
    uint32_t calls;        // FontMeasureFunction calls so far
    uint32_t code_points;  // code points those calls asked about
} FontAdvanceCounts;
void font_advance_cache_counts(const FontAdvanceCache *cache, FontAdvanceCounts *counts);

// Width in CSS px of UTF-8 text in one face (FONT_FACE_*) at size px, as layout measures
// it: per-code-point advances, no kerning or shaping. Canvas measureText uses it too. Code
// points past the table that metrics->measured has not seen are measured in one call per run.
float layout_measure_text(const FontMetrics *metrics, int face, float size, const char *text, size_t length);
// The advance in em layout gives one code point. Skins that draw glyph by glyph (raster.c's
// callback) move the pen by this, so drawn text sits where layout measured it.
float layout_code_point_advance(const FontMetrics *metrics, int face, uint32_t code_point);
// 1 for the code points that take no room: marks (Mn, Me) and Default_Ignorable_Code_Point.
int layout_zero_width(uint32_t code_point);

enum {
    TEXT_BOLD = 1,
    TEXT_ITALIC = 2,
    TEXT_MONOSPACE = 4,
    TEXT_UNDERLINE = 8,
    TEXT_STRIKE = 16,
    TEXT_AHEM = 32,  // drawn in Ahem: every code point a 1em square (style.h FAMILY_AHEM)
};

enum {
    DISPLAY_TEXT = 1,
    DISPLAY_RECT = 2,
    DISPLAY_LINK = 3,
    DISPLAY_IMAGE = 4,
    DISPLAY_CLIP_PUSH = 5,  // f32 x, y, width, height: clip what follows to this rect (nests)
    DISPLAY_CLIP_POP = 6,   // u32 0: ends the innermost clip
    DISPLAY_LAYER = 7,      // u32 LAYER_*: what follows is drawn fixed to the viewport, or scrolling again
    DISPLAY_PATTERN = 8,    // a tiled image (see above), 48 bytes
    DISPLAY_PATH = 9,       // an SVG shape (see above), 32 bytes + 4 per float
    DISPLAY_BORDER = 10,    // styled, rounded border (see above), 88 bytes; not emitted yet
    DISPLAY_OPACITY = 11,   // u32 alpha: a group starts (#110: written by paint_reorder)
    DISPLAY_OPACITY_END = 12,  // u32 0: the innermost group ends
    DISPLAY_VIDEO = 13,     // a video surface (see above), 36 bytes
};

enum {
    LAYER_SCROLLING = 0,
    LAYER_FIXED = 1,
};

// RECT flags: bit 0 picks outline over fill; ROUND gives rounded corners (radius in quarter
// px in bits 8..31; 0 there means 2 px, the form controls' corners), OVAL draws the ellipse
// inside the rect (radio buttons).
enum {
    RECT_FILL = 0,
    RECT_OUTLINE = 1,
    RECT_ROUND = 2,
    RECT_OVAL = 4,
};

// A display list larger than this stops gaining items (the page still gets its full
// height). It is copied into a Java byte[] and parsed there; past this size that copy is
// a bigger risk to the app than a truncated page.
#define DISPLAY_LIST_MAXIMUM_BYTES (32u * 1024u * 1024u)

// Lays the document out for a viewport `width` CSS px wide. Returns the packed display
// list (in frame, valid until it is reset) and its size in *length, or NULL if even the
// header could not be allocated.
char *layout_document(const Document *document, const FontMetrics *metrics, float width, Arena *frame, size_t *length);

// The element under the point (x, y), in the CSS px of the list layout_document returns for
// the same document and width: the element whose text or box (img, input) is there, else
// the innermost block whose box contains the point, else NODE_NONE. It is a second full
// layout pass with output switched off: a tap is rare enough that keeping no per-frame
// geometry around beats a cache that every mutation would have to invalidate.
uint32_t layout_hit_test(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float x, float y);

// node's box in CSS px as layout_document places it at width: x, y, width, height. A block
// gets its border box; an inline node the box of its first line item (a form control's
// box, or the first run of its text). Returns 1 when the node draws anything. The shell uses it to keep a focused field above the keyboard.
int layout_find_box(const Document *document, const FontMetrics *metrics, float width, Arena *frame, uint32_t node, float box[4]);
// Every node's box in one pass, as layout_find_box would answer for each: boxes holds 4
// floats per node and found one byte per node (1: the node drew something), both sized to
// document->node_count by the caller. Returns 0.
int layout_all_boxes(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float *boxes, uint8_t *found);
// Layout passes run so far in this process (every display list, hit test and geometry
// question is one). For tests and measurements.
uint32_t layout_pass_count(void);
// Nodes layout has visited so far in this process: each node met in the flow, and each nested
// layout of an element (a flex item measured three times and placed once counts four). For
// tests and measurements: work that grows faster than the page shows here before it shows as
// time.
uint64_t layout_node_visits(void);

// Where every image's box lands at width (CSS px), written to tops/bottoms indexed like
// Document.images (bottom < top: not laid out, e.g. hidden). One pass with output off.
int layout_image_boxes(const Document *document, const FontMetrics *metrics, float width, Arena *frame, float *tops, float *bottoms);

// The display value layout gives an element (the UA defaults plus style.display = 'none'
// and hidden): what getComputedStyle(element).display reports.
const char *layout_display_name(const Document *document, uint32_t node);

// The viewport height (CSS px) and device pixel ratio the shell shows pages at: media
// queries and vh units read them. Process lifetime, JS thread.
void layout_set_viewport(float height, float pixel_ratio);
// The height layout_set_viewport last set (CSS px).
float layout_viewport_height(void);

// Frames (m8.3): an <iframe> is an atomic box, and its document is painted inside it. Layout
// does not know about script pages, so the JS seam tells it how to find the document shown
// in a given iframe of a given document (NULL: nothing loaded, drawn as its background).
typedef const Document *(*LayoutFrameResolver)(const Document *parent, uint32_t iframe);
void layout_set_frame_resolver(LayoutFrameResolver resolver);

// Computed styles for document at a layout width with the shell's viewport (what layout
// itself uses), for getComputedStyle before or between layouts.
void layout_compute_styles(Document *document, float width);

#endif
