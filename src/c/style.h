// Computed style: the cascade over the user-agent sheet, the page's sheets and style
// attributes, inheritance, custom properties with var(), calc() on lengths, media queries
// (milestone 7).
//
// Lifetime: page. A StyleSet holds the page's CssStyle (sheets, page arena), the rule
// buckets and one ComputedStyle per node, all in the page arena; style_compute fills them
// for the whole tree in one pass (a page's DOM or class changes mark it stale; the next
// layout recomputes). The user-agent sheet is process lifetime (style_user_agent()).
#ifndef BROWSER_STYLE_H
#define BROWSER_STYLE_H

#include <stdint.h>

#include "css.h"
#include "dom.h"

// A computed length: px plus a percentage of the containing block (calc() keeps both).
typedef enum LengthKind {
    LENGTH_AUTO = 0,
    LENGTH_FIXED,  // px + percent (percent may be 0)
    LENGTH_NONE,   // max-width/max-height: none
} LengthKind;

typedef struct Length {
    float px;
    float percent;
    uint8_t kind;  // LengthKind
} Length;

typedef enum DisplayKind {
    STYLE_DISPLAY_INLINE = 0,
    STYLE_DISPLAY_BLOCK,
    STYLE_DISPLAY_INLINE_BLOCK,
    STYLE_DISPLAY_LIST_ITEM,
    STYLE_DISPLAY_FLEX,
    STYLE_DISPLAY_INLINE_FLEX,
    STYLE_DISPLAY_NONE,
    // The table parts (layout.c's table layout). Outside a table, a run of them gets an
    // anonymous table around it (CSS 2.1 17.2.1), as do their missing rows and cells inside.
    STYLE_DISPLAY_TABLE_ROW,
    STYLE_DISPLAY_TABLE_CELL,
    STYLE_DISPLAY_TABLE,
    STYLE_DISPLAY_TABLE_ROW_GROUP,     // tbody
    STYLE_DISPLAY_INLINE_TABLE,        // a table that sits on the line like an inline-block
    STYLE_DISPLAY_TABLE_HEADER_GROUP,  // thead: the first one goes above the other rows
    STYLE_DISPLAY_TABLE_FOOTER_GROUP,  // tfoot: the first one goes below them
    STYLE_DISPLAY_TABLE_CAPTION,
    STYLE_DISPLAY_TABLE_COLUMN,        // col, colgroup: no boxes of their own
    STYLE_DISPLAY_TABLE_COLUMN_GROUP,
} DisplayKind;

enum { POSITION_STATIC = 0, POSITION_RELATIVE, POSITION_ABSOLUTE, POSITION_FIXED, POSITION_STICKY };
enum { TEXT_ALIGN_START = 0, TEXT_ALIGN_LEFT, TEXT_ALIGN_RIGHT, TEXT_ALIGN_CENTER, TEXT_ALIGN_JUSTIFY };
enum { WHITE_SPACE_NORMAL = 0, WHITE_SPACE_NOWRAP, WHITE_SPACE_PRE, WHITE_SPACE_PRE_WRAP, WHITE_SPACE_PRE_LINE };
enum { TRANSFORM_NONE = 0, TRANSFORM_UPPERCASE, TRANSFORM_LOWERCASE, TRANSFORM_CAPITALIZE };
enum { DECORATION_UNDERLINE = 1, DECORATION_LINE_THROUGH = 2, DECORATION_OVERLINE = 4 };
// FAMILY_AHEM: the CSS test font (every glyph a 1em box; ascent 0.8em, descent 0.2em),
// which web-platform-tests' reftests are written in. The app ships it (assets) for them.
enum { FAMILY_SANS_SERIF = 0, FAMILY_SERIF, FAMILY_MONOSPACE, FAMILY_AHEM };
// Border styles. Every visible one paints solid for now; they are told apart for the
// collapsing border model's conflict rules (CSS 2.1 17.6.2.1), where hidden beats everything.
enum { BORDER_NONE = 0, BORDER_SOLID, BORDER_DASHED, BORDER_DOTTED, BORDER_DOUBLE, BORDER_HIDDEN, BORDER_GROOVE, BORDER_RIDGE, BORDER_INSET, BORDER_OUTSET };
enum { OVERFLOW_VISIBLE = 0, OVERFLOW_HIDDEN, OVERFLOW_AUTO, OVERFLOW_SCROLL, OVERFLOW_CLIP };
enum { LIST_DISC = 0, LIST_CIRCLE, LIST_SQUARE, LIST_DECIMAL, LIST_LOWER_ALPHA, LIST_UPPER_ALPHA, LIST_LOWER_ROMAN, LIST_UPPER_ROMAN, LIST_NONE };
enum { FLEX_ROW = 0, FLEX_ROW_REVERSE, FLEX_COLUMN, FLEX_COLUMN_REVERSE };
enum { ALIGN_AUTO = 0, ALIGN_STRETCH, ALIGN_FLEX_START, ALIGN_FLEX_END, ALIGN_CENTER, ALIGN_BASELINE,
       ALIGN_SPACE_BETWEEN, ALIGN_SPACE_AROUND, ALIGN_SPACE_EVENLY };
enum { VALIGN_BASELINE = 0, VALIGN_TOP, VALIGN_MIDDLE, VALIGN_BOTTOM };  // table cells only (baseline = top there)
enum { SIDE_TOP = 0, SIDE_RIGHT, SIDE_BOTTOM, SIDE_LEFT };
// SVG paint (fill, stroke): none, a color, currentColor (resolved where it is used, against
// that element's color, as CSS Color 4 has it), or a url(#id) paint server.
enum { PAINT_NONE = 0, PAINT_COLOR, PAINT_CURRENT_COLOR, PAINT_URL };
enum { LINECAP_BUTT = 0, LINECAP_ROUND, LINECAP_SQUARE };
enum { LINEJOIN_MITER = 0, LINEJOIN_ROUND, LINEJOIN_BEVEL };

// A border color of currentColor while the cascade runs: `color` may still change after
// the border declaration, so the cascade resolves this once at the end. A transparent
// ARGB nobody writes on purpose (rgba(254,237,192,0) would read as currentColor).
#define STYLE_CURRENT_COLOR 0x00FEEDC0u

// CSS Grid (#125), the subset page shells use (Wikipedia's Vector 2022 skin: its header and
// its page are grids with named areas): explicit tracks (lengths, percentages, fr, auto,
// min-content, max-content, minmax(), repeat(N | auto-fill, ...)), grid-template-areas, and items placed
// by area name, by line numbers (negative counts from the end, span N), or row by row.
// Parsed at the cascade, where em and rem are known, into the page arena. Not done: named
// lines, auto-fit's collapsing, dense packing, grid-auto-rows/-columns (implicit tracks are
// auto), subgrid, baseline alignment.
#define GRID_TRACK_LIMIT 32
enum { GRID_SIZE_FIXED = 0, GRID_SIZE_FR, GRID_SIZE_AUTO, GRID_SIZE_MIN_CONTENT, GRID_SIZE_MAX_CONTENT };

typedef struct GridSize {
    uint8_t kind;   // GRID_SIZE_*
    float px;       // FIXED: px (+ percent of the grid's width); FR: the factor
    float percent;
} GridSize;

typedef struct GridTrack {
    GridSize minimum;  // minmax()'s two sides; a plain size is both (1fr is minmax(auto, 1fr))
    GridSize maximum;
} GridTrack;

typedef struct GridTracks {
    uint32_t count;
    // repeat(auto-fill | auto-fit, ...): tracks[repeat_start .. repeat_start + repeat_count)
    // are repeated as often as they fit, decided at layout (repeat_count 0: no such repeat).
    // auto-fit's collapsing of empty repetitions is not done: it acts as auto-fill.
    uint8_t repeat_start;
    uint8_t repeat_count;
    GridTrack tracks[GRID_TRACK_LIMIT];
} GridTracks;

typedef struct GridArea {
    const char *name;     // interned, NUL-terminated
    uint8_t row_start;    // 0-based track indexes, end exclusive
    uint8_t row_end;
    uint8_t column_start;
    uint8_t column_end;
} GridArea;

typedef struct GridAreas {
    uint32_t count;
    uint32_t rows;
    uint32_t columns;
    GridArea areas[GRID_TRACK_LIMIT];
} GridAreas;

enum { GRID_ROW_START = 0, GRID_COLUMN_START, GRID_ROW_END, GRID_COLUMN_END };

// Every grid property of an element in one shared value: the cascade replaces it with an
// interned copy (style.c intern_grid), so elements that match the same rules point at the
// same one and a style without grid properties pays one NULL pointer.
typedef struct GridStyle {
    const GridTracks *columns;
    const GridTracks *rows;
    const GridAreas *areas;
    const char *area_name;   // grid-area: <name>, interned; NULL otherwise
    int16_t lines[4];        // GRID_ROW_START...: 0 auto, else a line number (negative from the end)
    uint8_t spans[4];        // "span N" on that side: N, and lines[] is unused there
} GridStyle;

typedef struct ComputedStyle {
    uint8_t display;           // DisplayKind
    uint8_t visible;           // visibility: visible (1) / hidden or collapse (0)
    uint8_t pointer_events_none;  // pointer-events: none (inherited): never the target of a tap (#115)
    uint8_t position;
    uint8_t border_box;        // box-sizing: border-box
    uint8_t overflow_x;
    uint8_t overflow_y;
    uint8_t text_align;
    uint8_t white_space;
    uint8_t text_transform;
    uint8_t italic;
    uint8_t decoration;        // DECORATION_* bits
    uint8_t family;            // FAMILY_*
    uint8_t list_style;
    uint8_t flex_direction;
    uint8_t flex_wrap;         // 0 nowrap, 1 wrap, 2 wrap-reverse
    uint8_t justify_content;   // ALIGN_*
    uint8_t align_items;
    uint8_t align_self;
    uint8_t border_style[4];
    uint8_t z_index_auto;
    uint8_t float_side;        // 0 none, 1 left, 2 right
    uint8_t clear_side;        // 0 none, 1 left, 2 right, 3 both
    uint8_t display_root;      // display: flow-root or grid: a new block formatting context
    uint8_t grid;              // display: grid or inline-grid (#125): layout.c's layout_grid lays the children out
    uint8_t word_break;        // WORD_BREAK_*, inherited
    // counter-reset / -increment / -set as written ("name [int] ..."), interned in the page
    // arena like background URLs; NULL for none. layout.c's counter pass reads them.
    const char *counter_reset;
    const char *counter_increment;
    const char *counter_set;
    const GridStyle *grid_style;  // grid-template-*, grid-area, grid-row, grid-column; NULL for none of them
    uint8_t line_break;        // LINE_BREAK_*, inherited
    uint8_t vertical_align;    // VALIGN_*: only table cells use it
    uint8_t caption_side;      // 0 top, 1 bottom; inherited
    uint8_t table_layout_fixed; // table-layout: fixed (not inherited)
    uint8_t border_collapse;   // border-collapse: collapse; inherited
    uint8_t empty_cells_hide;  // empty-cells: hide; inherited
    uint16_t font_weight;      // 100..900
    uint32_t color;            // ARGB
    uint32_t background_color; // ARGB, 0 = transparent
    uint32_t border_color[4];  // STYLE_CURRENT_COLOR only during the cascade
    float font_size;           // px
    float line_height;         // px; <0: normal (1.2 x font size)
    // A unitless line-height is inherited as the number, not the px it came to: a child
    // with another font size gets number x its own size. <0: the line height is not one.
    float line_height_number;
    float letter_spacing;      // px
    float opacity;
    // animation or animation-name other than none: a CSS animation, which this engine does not
    // run. An opacity-0 box with one is painted (#99): "opacity:0; animation: fade-in forwards"
    // is how pages fade content in, and its end state is what a reader should see.
    uint8_t animated;
    float border_width[4];     // px (0 when the style is none)
    float border_radius;       // px
    float border_spacing;      // px, inherited: the gap around and between table cells
    float flex_grow;
    float flex_shrink;
    float aspect_ratio;        // width / height from aspect-ratio; 0 is auto (not inherited)
    int32_t order;
    int32_t z_index;
    Length margin[4];
    Length padding[4];
    Length inset[4];           // top right bottom left
    Length width;
    Length height;
    Length min_width;
    Length max_width;
    Length min_height;
    Length max_height;
    Length flex_basis;
    Length row_gap;
    Length column_gap;
    // transform: only translate()/translateX()/translateY() (percent of the box itself),
    // applied by layout as a shift of what the box drew. Other transforms are ignored.
    Length translate_x;
    Length translate_y;
    // Any transform but none, translateX(0) included: the box is the containing block of every
    // positioned descendant, fixed ones too (CSS Transforms 1, 2).
    uint8_t transformed;
    // background-image: the url() text as written (quotes and spaces trimmed; the page
    // resolves it), in the sheet's text in the page arena; NULL for none (gradients too).
    const char *background_image;
    uint32_t background_image_length;
    uint8_t background_repeat;  // BACKGROUND_REPEAT_X | BACKGROUND_REPEAT_Y bits
    uint8_t background_fixed;   // background-attachment: fixed (positioned against the viewport)
    Length background_position[2];  // x, y: px + percent of (positioning area - image)
    // clip: rect(top, right, bottom, left), which applies to absolute and fixed boxes only:
    // offsets from the border box's top-left, an auto side being that border edge. The
    // visually-hidden idiom (1 x 1 px, clip: rect(0,0,0,0)) is its main use on the web.
    // clip-path: only inset() (other shapes are not drawn, and leave the box unclipped).
    // Layout turns both into one clip rect around the box.
    uint8_t clip_rect;              // clip: rect() is set
    uint8_t clip_rect_auto;         // a bit per SIDE_* that is auto
    uint8_t clip_path_inset;        // clip-path: inset() is set
    uint8_t appearance_none;        // appearance: none: a form control without its native look
    uint8_t text_overflow_ellipsis; // text-overflow: ellipsis (drawn only where overflow clips)
    uint8_t author_box;             // the page set a background, border or appearance (no native look then)
    float clip_rect_edges[4];       // px, SIDE_* order
    Length clip_path[4];            // inset() per SIDE_*, percent of the border box
    // SVG painting, all inherited as SVG has them: from CSS or from the shapes' presentation
    // attributes (style.c turns those into zero-specificity declarations). A url() paint
    // keeps its text (interned like background URLs) and its fallback color.
    uint8_t fill_kind;              // PAINT_*
    uint8_t stroke_kind;
    uint8_t stroke_linecap;         // LINECAP_*
    uint8_t stroke_linejoin;        // LINEJOIN_*
    uint8_t fill_evenodd;           // fill-rule: evenodd
    uint32_t fill_color;            // ARGB (PAINT_COLOR, or PAINT_URL's fallback)
    uint32_t stroke_color;
    const char *fill_url;           // PAINT_URL: the url() argument, NUL-terminated
    const char *stroke_url;
    float stroke_width;             // user units
    float fill_opacity;
    float stroke_opacity;
} ComputedStyle;

enum { WORD_BREAK_NORMAL = 0, WORD_BREAK_BREAK_ALL, WORD_BREAK_KEEP_ALL };
enum { LINE_BREAK_AUTO = 0, LINE_BREAK_LOOSE, LINE_BREAK_STRICT, LINE_BREAK_ANYWHERE };

#define BACKGROUND_REPEAT_X 1u
#define BACKGROUND_REPEAT_Y 2u

// What a media query is evaluated against (CSS px).
typedef struct MediaEnvironment {
    float width;
    float height;
    float resolution;  // dppx (device pixel ratio)
} MediaEnvironment;

typedef struct StyleSet StyleSet;

// The page's style set, made on first use in the document's arena.
StyleSet *style_set(Document *document);
CssStyle *style_sheets(StyleSet *set);
// Adds a sheet (a <style> element's text or a fetched stylesheet). Marks styles stale.
int style_add_sheet(Document *document, const char *text, size_t length);
// Constructed stylesheets (new CSSStyleSheet): define parses the sheet's text under id (a
// second define replaces the first's rules); adopt sets which ids apply to a tree scope,
// the document (DOCUMENT_NODE_INDEX) or a shadow root, in cascade order. 0, or -1.
int style_define_sheet(Document *document, uint32_t id, const char *text, size_t length);
int style_adopt_sheets(Document *document, uint32_t scope, const uint32_t *ids, uint32_t count);
// Parses every <style> element and every fetched <link rel=stylesheet> sheet of the
// document, in document order, into its style set, once (the first style_compute).
void style_collect_inline_sheets(Document *document);
// The hrefs of <link rel=stylesheet> elements, packed: u32 count, then u32 length + bytes
// per link (raw). A page-arena buffer to document_release, NULL when there are none.
char *style_link_hrefs(Document *document, size_t *length);
// The shell fetched link number `ordinal`: its text joins the cascade in that link's place
// (or at the end, when styles were already computed). Returns 0 or -1.
int style_set_link_sheet(Document *document, uint32_t ordinal, const char *text, size_t length);
// The sheet id a document <style> element's rules carry (high bit + node index), so script
// changes to it can replace exactly its rules. Adopted sheets use small ids, CSS_SHEET_DEAD
// marks killed rules.
#define STYLE_ELEMENT_SHEET(node) (0x80000000u | (uint32_t)(node))
#define STYLE_IS_ELEMENT_SHEET(id) (((id) & 0x80000000u) != 0 && (id) != UINT32_MAX)
// Script changed the tree: <style> elements in root's subtree, or root's parent when it is
// one (a text child changed), get their rules redone. style_note_element: node alone.
void style_note_subtree(Document *document, uint32_t root);
void style_note_element(Document *document, uint32_t node);
// A script-inserted <link rel=stylesheet>'s fetched text, as that element's sheet (the
// same id scheme: a new text replaces the old rules). Cascades after every other sheet.
int style_set_element_sheet(Document *document, uint32_t node, const char *text, size_t length);

// Computes every element's style for this environment (rebuilding rule buckets when sheets
// changed). Cheap when nothing is stale and the environment is the same.
void style_compute(Document *document, const MediaEnvironment *environment);
// Marks every computed style stale: the next style_compute does the whole tree.
void style_invalidate(Document *document);
// Marks node's styles stale after a change to it (an attribute) or to its children (an
// insertion, a removal): the next style_compute redoes node's composed subtree (and its
// later siblings' when some rule has a + or ~ combinator) instead of the whole tree, unless
// too many nodes were marked or a :has() rule could make any change reach anywhere. Nodes
// in no tree are not recorded (their insertion marks the parent).
void style_invalidate_node(Document *document, uint32_t node);

// The computed style of a node (text nodes: their parent's), or NULL before style_compute.
const ComputedStyle *style_of(const Document *document, uint32_t node);
// How many elements the last style_compute styled (all of them, or a partial restyle's).
uint32_t style_last_restyled(const Document *document);
// How many distinct computed styles the last style_compute stored (style sharing).
uint32_t style_unique_count(const Document *document);
// Bytes the custom-property chains hold (their own arena, see style.c StyleSet.custom_arena).
size_t style_custom_bytes(const Document *document);
// about:memory (#84): that arena (NULL when the page has none yet), and the process-lifetime
// arena of the user-agent sheet (NULL until the first page asked for it).
const Arena *style_custom_arena(const Document *document);
const Arena *style_user_agent_arena(void);
// Frees what the style code holds outside the page arena; document_destroy calls it.
void style_destroy(Document *document);
// Frees this thread's style scratch (computed styles of a walk, the matcher's per-element cache,
// pseudo styles, restyle marks). It grows again on the next style_compute. Call on a thread
// that is done with pages and holds no document: the core thread at browser_destroy.
void style_release_thread_scratch(void);
// ::before (after = 0) / ::after (1) of an element: their style and content text, or NULL when
// there is none. after = 2: its ::first-letter style (content NULL).
const ComputedStyle *style_pseudo(const Document *document, uint32_t element, int after, const char **content, size_t *content_length);
// Whether any element has a ::first-letter style (layout asks before every block lookup).
int style_has_first_letter(const Document *document);
// Whether some ::before/::after content depends on place (counter(), counters(), attr(),
// quotes): layout's counter pass is needed.
int style_uses_counters(const Document *document);
// style_pseudo for a walk in document order: *cursor (start at 0) remembers where the last
// one was found, so a walk costs about one step per pseudo instead of a search per element.
const ComputedStyle *style_pseudo_walk(const Document *document, uint32_t element, int after, uint32_t *cursor, const char **content,
                                       size_t *content_length);

// Evaluates a media query list (a CssMedia text) against an environment. Exposed for tests.
int style_media_matches(const char *text, size_t length, const MediaEnvironment *environment);
// Parses a CSS color into ARGB; returns 0 when it is not a color. Exposed for tests.
int style_parse_color(const char *text, size_t length, uint32_t *argb);

// The process-lifetime user-agent stylesheet (built once, on first use).
const CssStyle *style_user_agent(void);

// For getComputedStyle: the computed value of a supported property as text, written into
// output (NUL-terminated, at most capacity). Returns 0 when the property is not supported.
int style_value_text(const ComputedStyle *style, CssProperty property, char *output, size_t capacity);

#endif
