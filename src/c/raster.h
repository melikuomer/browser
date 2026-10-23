// Software renderer for the display list (layout.h): list bytes in, pixels of a 32-bit
// premultiplied BGRA framebuffer out. Platform-free: no OS calls and no allocation of its own.
// Text and image pixels come from the platform through callbacks, so the Win32 skin can plug
// GDI or DirectWrite glyphs and its own image store, and the host tests plug a TrueType test
// font (tests/raster_font.h).
//
// Lifetimes:
//   target pixels  the platform's (a DIB section on Windows), any lifetime; raster only writes.
//   frame          every byte raster needs for a frame (clip stack, path edges, one row of
//                  coverage cells, opacity group buffers) is pushed into the frame arena the
//                  caller passes, and lives until the caller resets it. Growable scratch
//                  doubles inside the arena, so a frame pushes at most ~2x its peak need;
//                  RasterStats.scratch_bytes reports it so the skin can size the arena's first
//                  chunk and reset it without a malloc per frame.
//   glyph masks    the platform's: a mask only has to stay valid until the next glyph call.
//
// The list is untrusted (pages shape it): any bytes are safe to pass. A malformed list stops
// drawing where it breaks; NaN, infinities and huge numbers are clamped before any integer
// conversion; one shape is capped at 2^19 points and edges (over that it is dropped and
// counted); curves wholly outside the clip cost one edge.
//
// Painting rules follow the phone's painter (PageView.java), which is the product: rect
// edges, clips, baselines and tile origins on whole device pixels; rounded rects, ovals,
// paths, image placeholders and underlines anti-aliased at their real coordinates; radii
// clamped to half the box; images filtered (bilinear).
#ifndef BROWSER_RASTER_H
#define BROWSER_RASTER_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

// One pixel is a uint32_t 0xAARRGGBB, premultiplied: bytes B, G, R, A in memory on a
// little-endian machine, which is what a Win32 32-bpp top-down DIB holds.
typedef struct RasterTarget {
    uint32_t *pixels;
    int32_t width;
    int32_t height;
    int32_t stride;  // pixels from one row to the next
} RasterTarget;

// One glyph's coverage mask as the platform rasterized it.
typedef struct RasterGlyph {
    const uint8_t *coverage;  // width x height, 0..255, rows `stride` bytes apart
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t left;    // from the pen's whole-pixel x to the mask's first column
    int32_t top;     // from the baseline row to the mask's first row (negative: above it)
    float advance;   // device px to the next pen position
} RasterGlyph;

// The platform's glyph source. code_point in the face text_flags pick (layout.h TEXT_BOLD,
// TEXT_ITALIC, TEXT_MONOSPACE, TEXT_AHEM), size in device px, the pen `subpixel` (0, 0.25,
// 0.5 or 0.75) of a pixel right of its whole-pixel x. Returns 0 when there is nothing to draw
// (glyph->advance still counts if set). The mask may be overwritten by the next call.
typedef int (*RasterGlyphFunction)(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel,
                                   RasterGlyph *glyph);

// An image's pixels as image.c holds them (DecodedImage, PageImage.pixels): RGBA bytes,
// premultiplied, rows `stride` bytes apart.
typedef struct RasterImage {
    const uint8_t *pixels;
    int32_t width;
    int32_t height;
    int32_t stride;
    int bgra;        // 1: bytes B, G, R, A (a video frame, platform.h video_frame); 0: R, G, B, A
} RasterImage;

// The platform's image source for a list's IMAGE / PATTERN index and generation. Returns 0
// when it has no pixels for them: an IMAGE then draws the grey placeholder the phone draws
// before an image arrives, a PATTERN draws nothing.
typedef int (*RasterImageFunction)(void *context, uint32_t index, uint32_t generation, RasterImage *image);

// The newest frame of a video surface (layout.h VIDEO; platform.h video_frame): BGRA pixels.
// Returns 0 when the skin has none: the box stays black.
typedef int (*RasterVideoFunction)(void *context, uint32_t surface, RasterImage *image);
typedef struct RasterPlatform {
    RasterGlyphFunction glyph;  // NULL: text is not drawn
    RasterImageFunction image;  // NULL: placeholders
    void *context;
    RasterVideoFunction video;  // NULL: video boxes are black (last: positional initializers keep working)
} RasterPlatform;

typedef struct RasterView {
    float scale;          // device px per CSS px
    float scroll_x;       // CSS px of the page at the target's top-left (fixed layers ignore it)
    float scroll_y;
    uint32_t background;  // ARGB painted over the whole target first; alpha 0 leaves it alone
} RasterView;

typedef struct RasterStats {
    uint32_t items;          // items read
    uint32_t culled;         // items outside the clip, skipped before any per-pixel work
    uint32_t glyphs;         // glyph masks blended
    uint32_t paths;          // shapes through the scanline rasterizer (paths, rounded rects, borders)
    size_t scratch_bytes;    // pushed into the frame arena by this call
    uint32_t dropped;        // shapes not drawn: they needed more edges than raster.c allows one shape
    int malformed;           // 1: the list broke off (bad magic, truncated item, unknown kind)
    int out_of_memory;       // 1: the frame arena could not grow; something was not drawn
} RasterStats;

// Draws the list into target. Items after a malformed one are not drawn; everything before
// it is. Returns 1 when the whole list was drawn, 0 otherwise (see stats).
int raster_draw(const RasterTarget *target, const RasterView *view, const RasterPlatform *platform, const char *list, size_t length,
                Arena *frame, RasterStats *stats);

#endif
