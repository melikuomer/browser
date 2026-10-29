// Text selection over a display list (#133): what the desktop skins use for mouse selection,
// the highlight and Ctrl+C. It works on what is drawn, not on the DOM: a point is a TEXT item of
// the list (its ordinal among the list's TEXT items) and a byte offset into that item's UTF-8.
// That is what the user sees and what gets copied (collapsed whitespace, list order). The DOM's
// Selection (src/js/selection.js) is a separate thing that page script drives; the two are not
// connected yet (NOTES "#133").
//
// Order is list order. Layout emits text in paint order, which is document order for the normal
// flow; a positioned box's text sits where its stacking layer paints, so a drag across one picks
// it up out of reading order.
//
// Widths come from the skin through TextMeasure: the same advances its glyph source gives raster.c
// (pen + advance per code point, no kerning), so hit tests and highlight boxes land on the drawn
// glyphs. Everything here reads the list and the caller's buffers only: no allocation, no state.
// The list is untrusted page output: a malformed or truncated list ends the walk where it breaks.
#ifndef BROWSER_TEXT_SELECT_H
#define BROWSER_TEXT_SELECT_H

#include <stddef.h>
#include <stdint.h>

typedef struct TextPoint {
    uint32_t run;     // ordinal of the TEXT item among the list's TEXT items
    uint32_t offset;  // byte offset into its text, on a code point boundary
} TextPoint;

// anchor is where the selection started, focus where it is now; either may come first.
// anchor_hash / focus_hash fingerprint the two runs' text (text_run_hash) so a skin can tell
// whether a new list for the same page still has the selected text where it was.
typedef struct TextSelection {
    int active;
    TextPoint anchor;
    TextPoint focus;
    uint32_t anchor_hash;
    uint32_t focus_hash;
} TextSelection;

// CSS px advance of code_point in the face text_flags picks (layout.h TEXT_*), at size CSS px.
typedef float (*TextAdvanceFunction)(void *context, uint32_t code_point, uint32_t text_flags, float size);
typedef struct TextMeasure {
    TextAdvanceFunction advance;
    void *context;
} TextMeasure;

enum {
    TEXT_UNIT_CHARACTER = 1,  // a click: the point itself
    TEXT_UNIT_WORD = 2,       // a double click
    TEXT_UNIT_PARAGRAPH = 3,  // a triple click: the runs of consecutive lines around the point
};

// The point nearest (x, y): page CSS px (scroll_x/y place the viewport, for text in fixed
// layers). The nearest line first, then the nearest run on it, then the offset whose glyph
// edge is nearest x. 0 when the list has no text.
int text_point_at(const char *list, size_t length, const TextMeasure *measure, float x, float y, float scroll_x, float scroll_y,
                  TextPoint *point);

// A selection of unit around point (TEXT_UNIT_*). For a word: the letters and digits around the
// point (non-ASCII bytes count as letters); on anything else, that one character.
void text_select_unit(const char *list, size_t length, TextPoint point, int unit, TextSelection *selection);

// Everything (Ctrl+A). Inactive when the list has no text.
void text_select_all(const char *list, size_t length, TextSelection *selection);

// Sets focus (a drag, a shift-click) and its hash.
void text_select_extend(const char *list, size_t length, TextPoint focus, TextSelection *selection);

// FNV-1a of the run's text; 0 when there is no such run.
uint32_t text_run_hash(const char *list, size_t length, uint32_t run);

// 1 when both ends of selection still name runs with the text they had (see TextSelection).
int text_selection_holds(const char *list, size_t length, const TextSelection *selection);

// The selected text, UTF-8: runs on a new line start with '\n', runs on the same line with a gap
// before them start with ' '. Writes at most capacity bytes (no terminator) and returns the full
// length, so a caller can size its buffer with a first call (out NULL, capacity 0).
size_t text_selection_text(const char *list, size_t length, const TextMeasure *measure, const TextSelection *selection, char *out,
                           size_t capacity);

// The highlight: one box per selected run part, x y width height in page CSS px (text in fixed
// layers placed with scroll_x/y), four floats each. Writes at most capacity boxes; returns how
// many there are.
uint32_t text_selection_boxes(const char *list, size_t length, const TextMeasure *measure, const TextSelection *selection, float scroll_x,
                              float scroll_y, float *boxes, uint32_t capacity);

// Blends argb (not premultiplied) over each box into a premultiplied 0xAARRGGBB framebuffer
// (raster.h RasterTarget's pixels): device px = (CSS px - scroll) * scale, offset by origin_y
// rows (where the page starts in the target).
void text_paint_boxes(uint32_t *pixels, int32_t width, int32_t height, int32_t stride, float scale, float scroll_x, float scroll_y,
                      int32_t origin_y, const float *boxes, uint32_t count, uint32_t argb);

#endif
