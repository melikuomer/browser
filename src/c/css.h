// CSS stylesheets: parsing <style>, fetched sheets, the user-agent sheet and style
// attributes into flat arrays of rules and declarations (milestone 7).
//
// Lifetime: a CssStyle is page lifetime, all of it in the page arena; each sheet's text is
// copied once (comments blanked) into its own arena block, and selector names and
// declaration values point into that copy, so nothing is re-allocated per rule or per
// declaration. The user-agent sheet is the same structure with process lifetime (its own
// arena, built once).
//
// Values stay text: a declaration is (property, value text, !important, uses var()). The
// cascade parses the winning value per element (css_cascade.c), which is where var()
// substitution has to happen anyway.
#ifndef BROWSER_CSS_H
#define BROWSER_CSS_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "selector.h"

typedef enum CssProperty {
    CSS_UNKNOWN = 0,
    CSS_CUSTOM,  // --name: value
    CSS_DISPLAY,
    CSS_VISIBILITY,
    CSS_COLOR,
    CSS_BACKGROUND,
    CSS_BACKGROUND_COLOR,
    CSS_FONT,
    CSS_FONT_SIZE,
    CSS_FONT_WEIGHT,
    CSS_FONT_STYLE,
    CSS_FONT_FAMILY,
    CSS_LINE_HEIGHT,
    CSS_TEXT_ALIGN,
    CSS_TEXT_DECORATION,
    CSS_TEXT_DECORATION_LINE,
    CSS_TEXT_TRANSFORM,
    CSS_WHITE_SPACE,
    CSS_LETTER_SPACING,
    CSS_MARGIN,
    CSS_MARGIN_TOP,
    CSS_MARGIN_RIGHT,
    CSS_MARGIN_BOTTOM,
    CSS_MARGIN_LEFT,
    CSS_PADDING,
    CSS_PADDING_TOP,
    CSS_PADDING_RIGHT,
    CSS_PADDING_BOTTOM,
    CSS_PADDING_LEFT,
    CSS_BORDER,
    CSS_BORDER_TOP,
    CSS_BORDER_RIGHT,
    CSS_BORDER_BOTTOM,
    CSS_BORDER_LEFT,
    CSS_BORDER_WIDTH,
    CSS_BORDER_STYLE,
    CSS_BORDER_COLOR,
    CSS_BORDER_TOP_WIDTH,
    CSS_BORDER_RIGHT_WIDTH,
    CSS_BORDER_BOTTOM_WIDTH,
    CSS_BORDER_LEFT_WIDTH,
    CSS_BORDER_TOP_STYLE,
    CSS_BORDER_RIGHT_STYLE,
    CSS_BORDER_BOTTOM_STYLE,
    CSS_BORDER_LEFT_STYLE,
    CSS_BORDER_TOP_COLOR,
    CSS_BORDER_RIGHT_COLOR,
    CSS_BORDER_BOTTOM_COLOR,
    CSS_BORDER_LEFT_COLOR,
    CSS_BORDER_RADIUS,
    CSS_WIDTH,
    CSS_HEIGHT,
    CSS_MIN_WIDTH,
    CSS_MAX_WIDTH,
    CSS_MIN_HEIGHT,
    CSS_MAX_HEIGHT,
    CSS_BOX_SIZING,
    CSS_OVERFLOW,
    CSS_OVERFLOW_X,
    CSS_OVERFLOW_Y,
    CSS_LIST_STYLE,
    CSS_LIST_STYLE_TYPE,
    CSS_OPACITY,
    CSS_POSITION,
    CSS_TOP,
    CSS_RIGHT,
    CSS_BOTTOM,
    CSS_LEFT,
    CSS_INSET,
    CSS_Z_INDEX,
    CSS_FLEX_DIRECTION,
    CSS_FLEX_WRAP,
    CSS_FLEX_FLOW,
    CSS_JUSTIFY_CONTENT,
    CSS_ALIGN_ITEMS,
    CSS_ALIGN_SELF,
    CSS_GAP,
    CSS_ROW_GAP,
    CSS_COLUMN_GAP,
    CSS_FLEX,
    CSS_FLEX_GROW,
    CSS_FLEX_SHRINK,
    CSS_FLEX_BASIS,
    CSS_ORDER,
    CSS_CONTENT,
    CSS_FLOAT,
    CSS_CLEAR,
    CSS_VERTICAL_ALIGN,
    CSS_TRANSFORM,
    CSS_BORDER_SPACING,
    CSS_BACKGROUND_IMAGE,
    CSS_BACKGROUND_REPEAT,
    CSS_BACKGROUND_POSITION,
    CSS_BACKGROUND_ATTACHMENT,
    CSS_WORD_BREAK,
    CSS_LINE_BREAK,
    CSS_OVERFLOW_WRAP,
    CSS_WORD_WRAP,
    CSS_COUNTER_RESET,
    CSS_COUNTER_INCREMENT,
    CSS_COUNTER_SET,
    CSS_CLIP,
    CSS_CLIP_PATH,
    CSS_APPEARANCE,
    CSS_WEBKIT_APPEARANCE,
    CSS_FILL,
    CSS_STROKE,
    CSS_STROKE_WIDTH,
    CSS_STROKE_LINECAP,
    CSS_STROKE_LINEJOIN,
    CSS_FILL_RULE,
    CSS_FILL_OPACITY,
    CSS_STROKE_OPACITY,
    CSS_TEXT_OVERFLOW,
    CSS_CAPTION_SIDE,
    CSS_TABLE_LAYOUT,
    CSS_BORDER_COLLAPSE,
    CSS_EMPTY_CELLS,
    CSS_POINTER_EVENTS,  // #115: none keeps a box (and what inherits it) from taps; every other value is auto for a box
    CSS_GRID_TEMPLATE_COLUMNS,  // #125: the grid subset style.h describes
    CSS_GRID_TEMPLATE_ROWS,
    CSS_GRID_TEMPLATE_AREAS,
    CSS_GRID_TEMPLATE,
    CSS_GRID_AREA,
    CSS_GRID_ROW,
    CSS_GRID_COLUMN,
    CSS_GRID_ROW_START,
    CSS_GRID_COLUMN_START,
    CSS_GRID_ROW_END,
    CSS_GRID_COLUMN_END,
    CSS_ASPECT_RATIO,
    // Parsed from sheets only to know an element is animated (#99): animations are not run, and
    // css_property_lookup (script's view) does not know them.
    CSS_ANIMATION,
    CSS_ANIMATION_NAME,
    CSS_PROPERTY_COUNT,
} CssProperty;

enum {
    CSS_ORIGIN_USER_AGENT = 0,
    CSS_ORIGIN_AUTHOR = 1,
};

typedef struct CssDeclaration {
    uint16_t property;  // CssProperty
    uint8_t important;
    uint8_t has_var;    // the value mentions var(): substituted at cascade time
    const char *name;   // custom properties only: "--name"
    uint32_t name_length;
    const char *value;  // trimmed, !important removed
    uint32_t value_length;
} CssDeclaration;

// One complex selector with the declarations of its rule (a comma list becomes one rule
// per selector, all sharing the declaration run).
typedef struct CssRule {
    uint32_t complex;          // index into CssStyle.complexes
    uint32_t specificity;
    uint32_t first_declaration;
    uint32_t declaration_count;
    uint32_t media;            // index into CssStyle.media, 0 = applies always
    uint32_t order;            // source order across all sheets
    uint8_t origin;            // CSS_ORIGIN_*
    uint8_t pseudo_element;    // 0 or SELECTOR_PSEUDO_BEFORE/AFTER
    // 0: the document's own sheets (<style>, <link>). Otherwise a constructed sheet's id
    // (style_define_sheet), which applies wherever that sheet is adopted;
    // CSS_SHEET_DEAD once the sheet was replaced.
    uint32_t sheet_id;
} CssRule;

#define CSS_SHEET_DEAD UINT32_MAX

// A media query list; parent chains nested @media (all must match). Index 0 is unused.
typedef struct CssMedia {
    const char *text;
    uint32_t length;
    uint32_t parent;
} CssMedia;

typedef struct CssStyle {
    Arena *arena;
    CssRule *rules;
    uint32_t rule_count;
    uint32_t rule_capacity;
    CssDeclaration *declarations;
    uint32_t declaration_count;
    uint32_t declaration_capacity;
    SelectorPart *parts;
    uint32_t part_count;
    uint32_t part_capacity;
    SelectorCompound *compounds;
    uint32_t compound_count;
    uint32_t compound_capacity;
    SelectorComplex *complexes;
    uint32_t complex_count;
    uint32_t complex_capacity;
    CssMedia *media;
    uint32_t media_count;
    uint32_t media_capacity;
    uint32_t next_order;
    uint32_t dropped_rules;  // selectors we could not parse (counted, for the tests and the log)
    uint8_t in_scratch;      // between css_scratch_begin and css_scratch_commit
    uint32_t parse_sheet_id; // sheet_id given to the rules of the sheet being parsed
} CssStyle;

// An empty style set using arena (the page arena, or a process arena for the UA sheet).
void css_style_init(CssStyle *style, Arena *arena);

// Adds a sheet. Returns 0, or -1 when out of memory (what was parsed so far stays).
int css_parse_sheet(CssStyle *style, const char *text, size_t length, uint8_t origin);

// A style attribute's declarations, appended to style->declarations: *first and *count
// say where. The text is copied like a sheet's. Returns 0 or -1.
int css_parse_inline(CssStyle *style, const char *text, size_t length, uint32_t *first, uint32_t *count);

// Like css_parse_sheet, but the text is the page's own (it stays alive as long as the
// style and nobody else reads it): comments are blanked in it instead of in a copy.
int css_parse_sheet_in_place(CssStyle *style, char *text, size_t length, uint8_t origin);

// Batch parsing: between these, the arrays grow in per-thread scratch memory; the commit
// copies them into the arena at their exact size. One batch per thread at a time. Both
// return 0, or -1 out of memory.
int css_scratch_begin(CssStyle *style);
int css_scratch_commit(CssStyle *style);
// Frees this thread's scratch (it grows again on the next begin). Call on a thread that is done
// with pages: the core thread at browser_destroy (#90: a skin's core thread ends before the
// process, and its thread-local buffers were left behind).
void css_release_thread_scratch(void);

CssProperty css_property_lookup(const char *name, size_t length);
const char *css_property_name(CssProperty property);

// 0 when the value does not match the property's grammar, so the declaration is dropped
// (sheets) or the assignment refused (element.style). Only some properties are checked;
// the rest, and any value with var(), are accepted.
int css_value_valid(CssProperty property, const char *value, size_t length);

#endif
