// Display list -> premultiplied BGRA pixels. See raster.h for the contract and lifetimes.
//
// Everything that is not an axis-aligned rect on whole pixels (rounded rects, ovals, outlines,
// SVG paths, strokes, borders) goes through one scanline rasterizer: the shape becomes a list
// of line edges in device px, and each row accumulates, per pixel, the signed area the edges
// sweep there (the accumulation scheme font-rs popularised). A running sum along the row is
// then the exact coverage for a single contour, and the non-zero / even-odd rule is applied
// to that sum. Where contours overlap inside one pixel the rule sees an area, not a winding
// number, so those pixels are an approximation; pixels fully inside or outside are exact.
// Strokes are emitted as one polygon per segment, join and cap, all wound the same way, and
// filled non-zero in one pass: overlaps sum and clamp, and there are no seams between pieces
// because no piece is blended on its own.
#include "raster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"
#include "style.h"

typedef struct RasterRect {
    int32_t left;
    int32_t top;
    int32_t right;   // exclusive
    int32_t bottom;  // exclusive
} RasterRect;

typedef struct RasterEdge {
    float x0;
    float y0;         // y0 < y1 always
    float x1;
    float y1;
    float slope;      // dx / dy, finite (add_edge drops an edge where it is not)
    float direction;  // +1 when the original segment went down, -1 when it went up
} RasterEdge;

typedef struct RasterSubpath {
    uint32_t first;     // index of its first point (pairs of floats in Raster.points)
    uint32_t count;
    uint8_t closed;
    uint8_t has_segment;  // a line, curve or close was drawn, even one of zero length (caps then show)
} RasterSubpath;

enum { GROUP_PASS = 0, GROUP_LAYER = 1, GROUP_SKIPPED = 2 };

// One opacity group: what was drawn to before it, and its own buffer. The slots of
// Raster.groups keep their buffers between groups at the same depth, so a page with a
// thousand translucent boxes pushes one buffer per depth, not one per box.
typedef struct RasterGroup {
    uint32_t kind;
    uint32_t alpha;
    uint32_t *pixels;
    size_t pixel_capacity;
    RasterRect region;
    uint32_t *saved_pixels;
    int32_t saved_stride;
    int32_t saved_origin_x;
    int32_t saved_origin_y;
    RasterRect saved_bounds;
    RasterRect saved_clip;
} RasterGroup;

enum { SIDE_TOP_EDGE = 0, SIDE_RIGHT_EDGE = 1, SIDE_BOTTOM_EDGE = 2, SIDE_LEFT_EDGE = 3 };

// A BORDER item in device px: the box, snapped widths and premultiplied colours per side.
typedef struct RasterBorder {
    float left;
    float top;
    float right;
    float bottom;
    float widths[4];
    uint32_t colors[4];
    uint8_t styles[4];
} RasterBorder;

// Cells one edge touched in the current row (inclusive). Between ranges the running sum is
// constant, so the rasterizer fills those stretches as spans instead of cell by cell.
typedef struct RasterRange {
    int32_t low;
    int32_t high;
} RasterRange;

// Where one destination column samples an image: two source columns and the weight of the
// second, out of 256. Made once per image draw, not per pixel.
typedef struct RasterSample {
    int32_t first;
    int32_t second;
    uint32_t weight;
} RasterSample;

enum { PAINT_SOLID = 0, PAINT_BORDER = 1 };

typedef struct RasterPaint {
    int kind;
    uint32_t color;               // premultiplied (PAINT_SOLID)
    const RasterBorder *border;   // PAINT_BORDER
} RasterPaint;

// One frame's state. Lives on raster_draw's stack; its arrays live in the frame arena.
typedef struct Raster {
    // Where pixels go: the target, or the innermost opacity group's buffer.
    uint32_t *pixels;
    int32_t stride;
    int32_t origin_x;   // device px of pixels[0]
    int32_t origin_y;
    RasterRect bounds;  // what that surface covers
    RasterRect clip;    // current clip, always inside bounds

    float scale;
    float page_offset_x;  // the scroll, in whole device px
    float page_offset_y;
    float offset_x;       // the current layer's: the scroll, or 0 inside a fixed layer
    float offset_y;

    Arena *frame;
    const RasterPlatform *platform;
    RasterStats *stats;

    RasterRect *clips;
    uint32_t clip_depth;
    uint32_t clip_capacity;
    RasterGroup *groups;
    uint32_t group_depth;
    uint32_t group_capacity;
    uint32_t skip_depth;  // > 0: inside an alpha-0 group, nothing is drawn

    RasterEdge *edges;
    uint32_t edge_count;
    uint32_t edge_capacity;
    int edges_over_budget;  // the current shape asked for more than RASTER_MAXIMUM_EDGES points or edges
    float flatten_margin;   // device px around the clip where curves still matter (the stroke's half width)
    float edge_left;
    float edge_top;
    float edge_right;
    float edge_bottom;

    float *points;         // x, y pairs of the flattened path
    uint32_t point_count;
    uint32_t point_capacity;
    RasterSubpath *subpaths;
    uint32_t subpath_count;
    uint32_t subpath_capacity;

    float *cells;          // one row of area differences, width + 2
    uint32_t cell_capacity;
    uint32_t *active;      // edges crossing the current row
    uint32_t active_capacity;
    RasterRange *ranges;   // cells touched in the current row, one range per active edge
    uint32_t range_capacity;
    RasterSample *samples; // per destination column of an image or pattern draw
    uint32_t sample_capacity;
} Raster;

// Coordinates past this many device px are clamped: a broken or hostile list must not turn
// into an int overflow, and nothing there can be on screen anyway.
#define RASTER_COORDINATE_LIMIT 16777216.0f
// Curves are flattened until the chord is within this many device px of the curve. The
// chords lie inside the curve, so the value is how much lighter an edge pixel can come out
// (0.05 px: at most 13/255). At 0.1 the GitHub logo had edge pixels 9-25/255 off Java2D's.
#define RASTER_FLATNESS 0.05f
#define RASTER_ARC_FLATNESS 0.05f
// SVG's and Android's default stroke-miterlimit (Java2D's BasicStroke would use 10).
#define RASTER_MITER_LIMIT 4.0f
#define RASTER_PLACEHOLDER_COLOR 0xFFF1F3F4u
// One shape may flatten to at most this many points and become at most this many edges
// (12 MB of edges, twice that with the arena's doubling). Flattening is bounded per curve,
// but a list can hold a million curves; a shape over the budget is not drawn
// (RasterStats.dropped) rather than taking the frame arena with it.
#define RASTER_MAXIMUM_EDGES (1u << 19)
// Glyphs bigger than this many device px are not asked for: no platform rasterizes them
// sensibly, and a font size of 1e30 from a page must not reach the platform as one.
#define RASTER_MAXIMUM_GLYPH_SIZE 16384.0f

// ---- small helpers ----

static uint32_t read_u32(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static float read_f32(const unsigned char *bytes)
{
    uint32_t bits = read_u32(bytes);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

// NaN becomes the negative limit, so a box with a NaN edge comes out empty.
static float clamp_coordinate(float value)
{
    if (!(value > -RASTER_COORDINATE_LIMIT))
        return -RASTER_COORDINATE_LIMIT;
    if (value > RASTER_COORDINATE_LIMIT)
        return RASTER_COORDINATE_LIMIT;
    return value;
}

// floorf and ceilf are library calls on baseline x86-64 (SSE2 has no rounding instruction),
// and the rasterizer calls them per edge per row. These are exact for |value| < 2^31, which
// every coordinate is after clamp_coordinate.
static int32_t fast_floor(float value)
{
    int32_t truncated = (int32_t)value;
    return truncated - (value < (float)truncated);
}

static int32_t fast_ceil(float value)
{
    int32_t truncated = (int32_t)value;
    return truncated + (value > (float)truncated);
}

static int32_t floor_to_int(float value)
{
    return fast_floor(clamp_coordinate(value));
}

static int32_t ceil_to_int(float value)
{
    return fast_ceil(clamp_coordinate(value));
}

static RasterRect intersect(RasterRect a, RasterRect b)
{
    RasterRect result;
    result.left = a.left > b.left ? a.left : b.left;
    result.top = a.top > b.top ? a.top : b.top;
    result.right = a.right < b.right ? a.right : b.right;
    result.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
    return result;
}

static int is_empty(RasterRect rect)
{
    return rect.left >= rect.right || rect.top >= rect.bottom;
}

// ARGB as the list has it -> premultiplied, same channel order.
static uint32_t premultiply(uint32_t argb)
{
    uint32_t alpha = argb >> 24;
    if (alpha == 255)
        return argb;
    if (alpha == 0)
        return 0;
    uint32_t red = ((argb >> 16) & 0xFF) * alpha;
    uint32_t green = ((argb >> 8) & 0xFF) * alpha;
    uint32_t blue = (argb & 0xFF) * alpha;
    red = (red + 128 + ((red + 128) >> 8)) >> 8;
    green = (green + 128 + ((green + 128) >> 8)) >> 8;
    blue = (blue + 128 + ((blue + 128) >> 8)) >> 8;
    return alpha << 24 | red << 16 | green << 8 | blue;
}

// Every channel of a premultiplied pixel times factor/255, rounded; two channels per
// multiply (each product fits its 16-bit lane).
static uint32_t scale_pixel(uint32_t pixel, uint32_t factor)
{
    uint32_t red_blue = (pixel & 0x00FF00FFu) * factor + 0x00800080u;
    uint32_t alpha_green = ((pixel >> 8) & 0x00FF00FFu) * factor + 0x00800080u;
    red_blue = ((red_blue + ((red_blue >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    alpha_green = ((alpha_green + ((alpha_green >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    return red_blue | alpha_green << 8;
}

// Source over, premultiplied: source + destination * (1 - source alpha). No channel can
// pass 255: a premultiplied channel is at most its alpha.
static uint32_t over(uint32_t destination, uint32_t source)
{
    uint32_t inverse = 255 - (source >> 24);
    if (inverse == 0)
        return source;
    return source + scale_pixel(destination, inverse);
}

static uint32_t *pixel_address(const Raster *raster, int32_t x, int32_t y)
{
    return raster->pixels + (ptrdiff_t)(y - raster->origin_y) * raster->stride + (x - raster->origin_x);
}

// Grows a frame-arena array to at least `needed` elements and returns it (NULL when the
// arena cannot grow). The old block stays behind in the arena until the frame ends;
// doubling keeps what is left behind smaller than the array itself. New slots are zeroed.
static void *grow(Raster *raster, void *array, uint32_t *capacity, uint32_t needed, size_t element_size)
{
    if (needed <= *capacity)
        return array;
    uint32_t wanted = *capacity ? *capacity : 64;
    while (wanted < needed) {
        if (wanted > UINT32_MAX / 2) {
            raster->stats->out_of_memory = 1;
            return NULL;
        }
        wanted *= 2;
    }
    char *block = arena_push(raster->frame, (size_t)wanted * element_size);
    if (!block) {
        raster->stats->out_of_memory = 1;
        return NULL;
    }
    size_t kept = (size_t)*capacity * element_size;
    if (kept)
        memcpy(block, array, kept);
    memset(block + kept, 0, (size_t)wanted * element_size - kept);
    *capacity = wanted;
    return block;
}

// ---- solid fills ----

// One premultiplied colour over count pixels. The loop body has no branch, so compilers
// vectorize it.
static void blend_span(uint32_t *pixels, int32_t count, uint32_t source)
{
    uint32_t inverse = 255 - (source >> 24);
    if (inverse == 0) {
        for (int32_t index = 0; index < count; index++)
            pixels[index] = source;
        return;
    }
    if (source == 0)
        return;
    for (int32_t index = 0; index < count; index++)
        pixels[index] = source + scale_pixel(pixels[index], inverse);
}

static void fill_pixels(Raster *raster, RasterRect rect, uint32_t color)
{
    rect = intersect(rect, raster->clip);
    if (is_empty(rect) || color == 0)
        return;
    for (int32_t y = rect.top; y < rect.bottom; y++)
        blend_span(pixel_address(raster, rect.left, y), rect.right - rect.left, color);
}

// An axis-aligned rect at fractional device px, edges anti-aliased. Coverage of such a rect
// is separable: a pixel's overlap with [left, right) times its overlap with [top, bottom).
static void fill_rect_coverage(Raster *raster, float left, float top, float right, float bottom, uint32_t color)
{
    if (color == 0 || !(right > left) || !(bottom > top))
        return;
    left = clamp_coordinate(left);
    top = clamp_coordinate(top);
    right = clamp_coordinate(right);
    bottom = clamp_coordinate(bottom);
    RasterRect rect = { floor_to_int(left), floor_to_int(top), ceil_to_int(right), ceil_to_int(bottom) };
    rect = intersect(rect, raster->clip);
    if (is_empty(rect))
        return;
    for (int32_t y = rect.top; y < rect.bottom; y++) {
        float row_top = (float)y > top ? (float)y : top;
        float row_bottom = (float)(y + 1) < bottom ? (float)(y + 1) : bottom;
        float cover_y = row_bottom - row_top;
        if (cover_y <= 0)
            continue;
        uint32_t *row = pixel_address(raster, rect.left, y);
        for (int32_t x = rect.left; x < rect.right; x++) {
            float column_left = (float)x > left ? (float)x : left;
            float column_right = (float)(x + 1) < right ? (float)(x + 1) : right;
            float cover = (column_right - column_left) * cover_y;
            if (cover <= 0)
                continue;
            uint32_t coverage = (uint32_t)(cover * 255.0f + 0.5f);
            if (coverage == 0)
                continue;
            uint32_t source = coverage >= 255 ? color : scale_pixel(color, coverage);
            row[x - rect.left] = over(row[x - rect.left], source);
        }
    }
}

// ---- path building (device px) ----

static void edges_begin(Raster *raster)
{
    raster->edge_count = 0;
    raster->edges_over_budget = 0;
    raster->edge_left = RASTER_COORDINATE_LIMIT;
    raster->edge_top = RASTER_COORDINATE_LIMIT;
    raster->edge_right = -RASTER_COORDINATE_LIMIT;
    raster->edge_bottom = -RASTER_COORDINATE_LIMIT;
}

// sign: +1 keeps the segment's own winding, -1 flips it.
static int add_edge(Raster *raster, float x0, float y0, float x1, float y1, float sign)
{
    x0 = clamp_coordinate(x0);
    y0 = clamp_coordinate(y0);
    x1 = clamp_coordinate(x1);
    y1 = clamp_coordinate(y1);
    if (y0 == y1)
        return 1;  // horizontal: changes no winding anywhere
    // dx / dy overflows only when |dy| < |dx| / FLT_MAX, under 1e-31 px here: such an edge
    // adds no visible winding, and keeping it would put 0 * inf = NaN into the cells.
    float slope = (x1 - x0) / (y1 - y0);
    if (!isfinite(slope))
        return 1;
    if (raster->edge_count >= RASTER_MAXIMUM_EDGES) {
        raster->edges_over_budget = 1;
        return 0;
    }
    float direction = sign;
    if (y0 > y1) {
        float swap = x0;
        x0 = x1;
        x1 = swap;
        swap = y0;
        y0 = y1;
        y1 = swap;
        direction = -direction;
    }
    RasterEdge *edges = grow(raster, raster->edges, &raster->edge_capacity, raster->edge_count + 1, sizeof *edges);
    if (!edges)
        return 0;
    raster->edges = edges;
    RasterEdge *edge = &edges[raster->edge_count++];
    edge->x0 = x0;
    edge->y0 = y0;
    edge->x1 = x1;
    edge->y1 = y1;
    edge->slope = slope;
    edge->direction = direction;
    float low_x = x0 < x1 ? x0 : x1;
    float high_x = x0 < x1 ? x1 : x0;
    if (low_x < raster->edge_left)
        raster->edge_left = low_x;
    if (high_x > raster->edge_right)
        raster->edge_right = high_x;
    if (y0 < raster->edge_top)
        raster->edge_top = y0;
    if (y1 > raster->edge_bottom)
        raster->edge_bottom = y1;
    return 1;
}

// A closed polygon as edges. orient != 0 forces its winding to that sign whatever order the
// points came in (stroke pieces must add up, never cancel); 0 keeps the points' own.
static int add_polygon(Raster *raster, const float *points, uint32_t count, int orient)
{
    if (count < 3)
        return 1;
    float sign = 1;
    if (orient) {
        float area = 0;
        for (uint32_t index = 0; index < count; index++) {
            uint32_t next = index + 1 == count ? 0 : index + 1;
            area += points[index * 2] * points[next * 2 + 1] - points[next * 2] * points[index * 2 + 1];
        }
        if ((area > 0) != (orient > 0))
            sign = -1;
    }
    for (uint32_t index = 0; index < count; index++) {
        uint32_t next = index + 1 == count ? 0 : index + 1;
        if (!add_edge(raster, points[index * 2], points[index * 2 + 1], points[next * 2], points[next * 2 + 1], sign))
            return 0;
    }
    return 1;
}

// Segments for quarter_turns quarters of a circle of this radius so the chord stays within
// the flatness: the sagitta of an arc step a on radius r is r (1 - cos(a / 2)).
static uint32_t arc_steps(float radius, float quarter_turns, uint32_t maximum)
{
    if (!(radius > RASTER_ARC_FLATNESS))
        return 1;
    float step = 2.0f * acosf(1.0f - RASTER_ARC_FLATNESS / radius);
    float steps = ceilf(quarter_turns * 1.5707964f / step);
    if (!(steps >= 1))
        steps = 1;
    if (steps > (float)maximum)
        steps = (float)maximum;
    return (uint32_t)steps;
}

#define ROUND_RECT_MAXIMUM_POINTS (4 * 65)

// A rect with elliptical corners as one contour of points (written to points, up to
// ROUND_RECT_MAXIMUM_POINTS pairs). radii: x, y for top-left, top-right, bottom-right,
// bottom-left, already scaled to fit. Returns the point count.
static uint32_t round_rect_points(float left, float top, float right, float bottom, const float radii[8], float *points)
{
    // Corner centres and the angle each quarter starts at (y grows down, so angles run clockwise on screen).
    float centres[8] = {
        left + radii[0], top + radii[1],
        right - radii[2], top + radii[3],
        right - radii[4], bottom - radii[5],
        left + radii[6], bottom - radii[7],
    };
    float starts[4] = { 3.14159265f, 4.71238898f, 0.0f, 1.57079633f };
    uint32_t count = 0;
    for (int corner = 0; corner < 4; corner++) {
        float radius_x = radii[corner * 2];
        float radius_y = radii[corner * 2 + 1];
        if (radius_x <= 0 || radius_y <= 0) {
            // A square corner: the box's own corner point.
            float corner_x = corner == 0 || corner == 3 ? left : right;
            float corner_y = corner < 2 ? top : bottom;
            points[count * 2] = corner_x;
            points[count * 2 + 1] = corner_y;
            count++;
            continue;
        }
        uint32_t steps = arc_steps(radius_x > radius_y ? radius_x : radius_y, 1, 64);
        for (uint32_t step = 0; step <= steps; step++) {
            float angle = starts[corner] + 1.5707964f * (float)step / (float)steps;
            points[count * 2] = centres[corner * 2] + radius_x * cosf(angle);
            points[count * 2 + 1] = centres[corner * 2 + 1] + radius_y * sinf(angle);
            count++;
        }
    }
    return count;
}

// CSS's rule for radii that do not fit (css-backgrounds 5.5): every radius shrinks by the
// one factor that makes the tightest side fit. Negative radii become 0.
static void fit_radii(float radii[8], float width, float height)
{
    for (int index = 0; index < 8; index++) {
        if (!(radii[index] > 0))
            radii[index] = 0;
    }
    float factor = 1;
    float sums[4] = { radii[0] + radii[2], radii[4] + radii[6], radii[1] + radii[7], radii[3] + radii[5] };
    float sides[4] = { width, width, height, height };
    for (int index = 0; index < 4; index++) {
        if (sums[index] > sides[index] && sums[index] > 0) {
            float fit = sides[index] / sums[index];
            if (fit < factor)
                factor = fit;
        }
    }
    if (factor < 1) {
        for (int index = 0; index < 8; index++)
            radii[index] *= factor;
    }
}

static int add_round_rect(Raster *raster, float left, float top, float right, float bottom, const float radii[8])
{
    if (!(right > left) || !(bottom > top))
        return 1;
    float points[ROUND_RECT_MAXIMUM_POINTS * 2];
    uint32_t count = round_rect_points(left, top, right, bottom, radii, points);
    return add_polygon(raster, points, count, 0);
}

static int add_circle(Raster *raster, float centre_x, float centre_y, float radius)
{
    if (!(radius > 0))
        return 1;
    float points[256 * 2];
    uint32_t steps = arc_steps(radius, 4, 256);
    if (steps < 8)
        steps = 8;
    // A regular polygon through points on the circle is smaller than it; on this radius its
    // area is the circle's (n/2 r'^2 sin(2 pi / n) = pi r^2), so caps and joins keep their ink.
    float angle_step = 6.2831853f / (float)steps;
    float corrected = radius * sqrtf(angle_step / sinf(angle_step));
    for (uint32_t step = 0; step < steps; step++) {
        float angle = angle_step * (float)step;
        points[step * 2] = centre_x + corrected * cosf(angle);
        points[step * 2 + 1] = centre_y + corrected * sinf(angle);
    }
    return add_polygon(raster, points, steps, -1);
}

// ---- the scanline rasterizer ----

static int compare_edges(const void *a, const void *b)
{
    float left = ((const RasterEdge *)a)->y0;
    float right = ((const RasterEdge *)b)->y0;
    return (left > right) - (left < right);
}

// One line piece inside a row, x already within [0, width]: adds the area it sweeps to each
// cell as differences (cells[i] gains what pixel i gains minus what pixel i-1 gained), so a
// running sum along the row is each pixel's covered area. height is the piece's height in
// the row times its direction.
static void accumulate_piece(float *cells, float x_start, float x_end, float height)
{
    float x0 = x_start < x_end ? x_start : x_end;
    float x1 = x_start < x_end ? x_end : x_start;
    int32_t x0_index = fast_floor(x0);
    float x0_floor = (float)x0_index;
    int32_t x1_index = fast_ceil(x1);
    float x1_ceil = (float)x1_index;
    if (x1_index <= x0_index + 1) {
        // Within one pixel: the area right of the piece's midpoint goes to it, the rest
        // carries to the next pixel.
        float middle = 0.5f * (x_start + x_end) - x0_floor;
        cells[x0_index] += height - height * middle;
        cells[x0_index + 1] += height * middle;
        return;
    }
    float slope = 1.0f / (x1 - x0);
    float x0_fraction = x0 - x0_floor;
    float first = 0.5f * slope * (1.0f - x0_fraction) * (1.0f - x0_fraction);
    float x1_fraction = x1 - x1_ceil + 1.0f;
    float last = 0.5f * slope * x1_fraction * x1_fraction;
    cells[x0_index] += height * first;
    if (x1_index == x0_index + 2) {
        cells[x0_index + 1] += height * (1.0f - first - last);
    } else {
        float second = slope * (1.5f - x0_fraction);
        cells[x0_index + 1] += height * (second - first);
        for (int32_t index = x0_index + 2; index < x1_index - 1; index++)
            cells[index] += height * slope;
        float before_last = second + (float)(x1_index - x0_index - 3) * slope;
        cells[x1_index - 1] += height * (1.0f - before_last - last);
    }
    cells[x1_index] += height * last;
}

// A piece of an edge in one row, x relative to the region's left edge. The part left of the
// region acts as a vertical edge at 0 (it covers every pixel to its right, which is all that
// matters here); the part right of the region as one at width. Splitting at those crossings
// keeps the pieces inside exact.
static void accumulate_clipped(float *cells, float width, float x_start, float x_end, float y_start, float y_end, float direction)
{
    if (x_start <= 0 && x_end <= 0) {
        accumulate_piece(cells, 0, 0, (y_end - y_start) * direction);
        return;
    }
    if (x_start >= width && x_end >= width) {
        accumulate_piece(cells, width, width, (y_end - y_start) * direction);
        return;
    }
    if ((x_start < 0) != (x_end < 0)) {
        float y_cross = y_start + (y_end - y_start) * (0 - x_start) / (x_end - x_start);
        accumulate_clipped(cells, width, x_start, 0, y_start, y_cross, direction);
        accumulate_clipped(cells, width, 0, x_end, y_cross, y_end, direction);
        return;
    }
    if ((x_start > width) != (x_end > width)) {
        float y_cross = y_start + (y_end - y_start) * (width - x_start) / (x_end - x_start);
        accumulate_clipped(cells, width, x_start, width, y_start, y_cross, direction);
        accumulate_clipped(cells, width, width, x_end, y_cross, y_end, direction);
        return;
    }
    accumulate_piece(cells, x_start, x_end, (y_end - y_start) * direction);
}

static uint32_t border_paint(const RasterBorder *border, float x, float y, uint32_t *coverage);

// The fill rule applied to a running sum of covered area, as 0..255.
static uint32_t coverage_of(float sum, int even_odd)
{
    float area = fabsf(sum);
    if (even_odd) {
        int32_t pairs = (int32_t)(area * 0.5f);
        area -= 2.0f * (float)pairs;
        if (area > 1.0f)
            area = 2.0f - area;
    } else if (area > 1.0f) {
        area = 1.0f;
    }
    return (uint32_t)(area * 255.0f + 0.5f);
}

// Pixels [from, to) of a row at one coverage.
static void paint_span(const RasterPaint *paint, uint32_t *row, int32_t from, int32_t to, uint32_t coverage, float left, float centre_y)
{
    if (coverage == 0 || from >= to)
        return;
    if (paint->kind == PAINT_SOLID) {
        blend_span(row + from, to - from, coverage >= 255 ? paint->color : scale_pixel(paint->color, coverage));
        return;
    }
    for (int32_t x = from; x < to; x++) {
        uint32_t pixel_coverage = coverage;
        uint32_t color = border_paint(paint->border, left + (float)x + 0.5f, centre_y, &pixel_coverage);
        if (pixel_coverage)
            row[x] = over(row[x], pixel_coverage >= 255 ? color : scale_pixel(color, pixel_coverage));
    }
}

// Fills the edges collected since edges_begin with paint, through the clip.
static int rasterize(Raster *raster, int even_odd, const RasterPaint *paint)
{
    if (raster->edges_over_budget) {
        raster->stats->dropped++;
        return 0;
    }
    if (raster->edge_count == 0)
        return 1;
    RasterRect region = { floor_to_int(raster->edge_left), floor_to_int(raster->edge_top), ceil_to_int(raster->edge_right),
                          ceil_to_int(raster->edge_bottom) };
    region = intersect(region, raster->clip);
    if (is_empty(region))
        return 1;
    raster->stats->paths++;
    qsort(raster->edges, raster->edge_count, sizeof *raster->edges, compare_edges);
    int32_t width = region.right - region.left;
    float *cells = grow(raster, raster->cells, &raster->cell_capacity, (uint32_t)width + 2, sizeof *cells);
    if (!cells)
        return 0;
    raster->cells = cells;
    memset(cells, 0, ((size_t)width + 2) * sizeof *cells);
    uint32_t *active = grow(raster, raster->active, &raster->active_capacity, raster->edge_count, sizeof *active);
    if (!active)
        return 0;
    raster->active = active;
    RasterRange *ranges = grow(raster, raster->ranges, &raster->range_capacity, raster->edge_count, sizeof *ranges);
    if (!ranges)
        return 0;
    raster->ranges = ranges;
    uint32_t active_count = 0;
    uint32_t next = 0;
    float left = (float)region.left;
    for (int32_t y = region.top; y < region.bottom; y++) {
        float row_top = (float)y;
        float row_bottom = row_top + 1.0f;
        while (next < raster->edge_count && raster->edges[next].y0 < row_bottom) {
            if (raster->edges[next].y1 > row_top)
                active[active_count++] = next;
            next++;
        }
        uint32_t range_count = 0;
        for (uint32_t index = 0; index < active_count;) {
            const RasterEdge *edge = &raster->edges[active[index]];
            if (edge->y1 <= row_top) {
                active[index] = active[--active_count];
                continue;
            }
            index++;
            float piece_top = edge->y0 > row_top ? edge->y0 : row_top;
            float piece_bottom = edge->y1 < row_bottom ? edge->y1 : row_bottom;
            if (piece_bottom <= piece_top)
                continue;
            // Clamped to the edge's own x range: rounding on a steep edge must not step past it.
            float edge_low = edge->x0 < edge->x1 ? edge->x0 : edge->x1;
            float edge_high = edge->x0 < edge->x1 ? edge->x1 : edge->x0;
            float x_start = edge->x0 + (piece_top - edge->y0) * edge->slope;
            float x_end = edge->x0 + (piece_bottom - edge->y0) * edge->slope;
            x_start = (x_start < edge_low ? edge_low : x_start > edge_high ? edge_high : x_start) - left;
            x_end = (x_end < edge_low ? edge_low : x_end > edge_high ? edge_high : x_end) - left;
            accumulate_clipped(cells, (float)width, x_start, x_end, piece_top, piece_bottom, edge->direction);
            float low = x_start < x_end ? x_start : x_end;
            float high = x_start < x_end ? x_end : x_start;
            RasterRange *range = &ranges[range_count++];
            range->low = low <= 0 ? 0 : low >= (float)width ? width : (int32_t)low;
            range->high = high <= 0 ? 1 : high >= (float)width ? width + 1 : (int32_t)high + 1;
        }
        if (range_count == 0)
            continue;
        // Insertion sort: a row crosses few edges.
        for (uint32_t index = 1; index < range_count; index++) {
            RasterRange key = ranges[index];
            uint32_t at = index;
            while (at > 0 && ranges[at - 1].low > key.low) {
                ranges[at] = ranges[at - 1];
                at--;
            }
            ranges[at] = key;
        }
        uint32_t *row = pixel_address(raster, region.left, y);
        float centre_y = row_top + 0.5f;
        float sum = 0;
        int32_t x = ranges[0].low;
        uint32_t walked = 0;
        while (walked < range_count) {
            int32_t low = ranges[walked].low;
            int32_t high = ranges[walked].high;
            walked++;
            while (walked < range_count && ranges[walked].low <= high + 1) {
                if (ranges[walked].high > high)
                    high = ranges[walked].high;
                walked++;
            }
            // No edge touched the cells since x: the sum, and so the coverage, is constant.
            if (low > x)
                paint_span(paint, row, x, low < width ? low : width, coverage_of(sum, even_odd), left, centre_y);
            int32_t stop = high < width ? high : width - 1;
            for (x = low; x <= stop; x++) {
                sum += cells[x];
                cells[x] = 0;
                uint32_t coverage = coverage_of(sum, even_odd);
                if (coverage == 0)
                    continue;
                if (paint->kind == PAINT_SOLID) {
                    if (coverage == 255 && (paint->color >> 24) == 255)
                        row[x] = paint->color;
                    else
                        row[x] = over(row[x], coverage == 255 ? paint->color : scale_pixel(paint->color, coverage));
                } else {
                    uint32_t color = border_paint(paint->border, left + (float)x + 0.5f, centre_y, &coverage);
                    if (coverage)
                        row[x] = over(row[x], coverage >= 255 ? color : scale_pixel(color, coverage));
                }
            }
            // Cells at and past width only carry winding beyond the region: clear them.
            for (int32_t index = stop + 1; index <= high; index++)
                cells[index] = 0;
            x = high + 1;
        }
        if (x < width)
            paint_span(paint, row, x, width, coverage_of(sum, even_odd), left, centre_y);
    }
    return 1;
}

// ---- flattening and stroking ----

static void path_begin(Raster *raster)
{
    raster->point_count = 0;
    raster->subpath_count = 0;
    raster->edges_over_budget = 0;
}

static int points_within_budget(Raster *raster)
{
    if (raster->point_count < RASTER_MAXIMUM_EDGES)
        return 1;
    raster->edges_over_budget = 1;
    return 0;
}

static int path_move(Raster *raster, float x, float y)
{
    if (!points_within_budget(raster))
        return 0;
    RasterSubpath *subpaths = grow(raster, raster->subpaths, &raster->subpath_capacity, raster->subpath_count + 1, sizeof *subpaths);
    if (!subpaths)
        return 0;
    raster->subpaths = subpaths;
    float *points = grow(raster, raster->points, &raster->point_capacity, (raster->point_count + 1) * 2, sizeof *points);
    if (!points)
        return 0;
    raster->points = points;
    RasterSubpath *subpath = &subpaths[raster->subpath_count++];
    subpath->first = raster->point_count;
    subpath->count = 1;
    subpath->closed = 0;
    subpath->has_segment = 0;
    points[raster->point_count * 2] = clamp_coordinate(x);
    points[raster->point_count * 2 + 1] = clamp_coordinate(y);
    raster->point_count++;
    return 1;
}

static int path_line(Raster *raster, float x, float y)
{
    if (raster->subpath_count == 0)
        return path_move(raster, x, y);
    x = clamp_coordinate(x);
    y = clamp_coordinate(y);
    RasterSubpath *subpath = &raster->subpaths[raster->subpath_count - 1];
    subpath->has_segment = 1;
    float *last = &raster->points[(raster->point_count - 1) * 2];
    if (last[0] == x && last[1] == y)
        return 1;
    if (!points_within_budget(raster))
        return 0;
    float *points = grow(raster, raster->points, &raster->point_capacity, (raster->point_count + 1) * 2, sizeof *points);
    if (!points)
        return 0;
    raster->points = points;
    points[raster->point_count * 2] = x;
    points[raster->point_count * 2 + 1] = y;
    raster->point_count++;
    subpath->count++;
    return 1;
}

static int path_cubic(Raster *raster, float x1, float y1, float x2, float y2, float x3, float y3)
{
    if (raster->subpath_count == 0 && !path_move(raster, x1, y1))
        return 0;
    const float *last = &raster->points[(raster->point_count - 1) * 2];
    float x0 = last[0];
    float y0 = last[1];
    // A curve whose control points all lie on one side outside the clip (grown by the
    // stroke) changes nothing visible as its chord: the curve and the chord bound a region
    // that holds no visible pixel, so every visible pixel's winding is the same with either.
    // Off-screen curves then cost one edge, not up to 128.
    float margin = raster->flatten_margin;
    float clip_left = (float)raster->clip.left - margin;
    float clip_top = (float)raster->clip.top - margin;
    float clip_right = (float)raster->clip.right + margin;
    float clip_bottom = (float)raster->clip.bottom + margin;
    if ((x0 < clip_left && x1 < clip_left && x2 < clip_left && x3 < clip_left) ||
        (x0 > clip_right && x1 > clip_right && x2 > clip_right && x3 > clip_right) ||
        (y0 < clip_top && y1 < clip_top && y2 < clip_top && y3 < clip_top) ||
        (y0 > clip_bottom && y1 > clip_bottom && y2 > clip_bottom && y3 > clip_bottom))
        return path_line(raster, x3, y3);
    // The second differences bound how far the curve leaves its chords: n segments keep the
    // error within (3/4) * dd / n^2.
    float ddx0 = x0 - 2 * x1 + x2;
    float ddy0 = y0 - 2 * y1 + y2;
    float ddx1 = x1 - 2 * x2 + x3;
    float ddy1 = y1 - 2 * y2 + y3;
    float dd0 = sqrtf(ddx0 * ddx0 + ddy0 * ddy0);
    float dd1 = sqrtf(ddx1 * ddx1 + ddy1 * ddy1);
    float dd = dd0 > dd1 ? dd0 : dd1;
    float steps = ceilf(sqrtf(0.75f * dd / RASTER_FLATNESS));
    if (!(steps >= 1))
        steps = 1;
    if (steps > 128)
        steps = 128;
    uint32_t count = (uint32_t)steps;
    for (uint32_t step = 1; step <= count; step++) {
        float t = (float)step / (float)count;
        float u = 1 - t;
        float x = u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3;
        float y = u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3;
        if (!path_line(raster, x, y))
            return 0;
    }
    return 1;
}

// After a close the current point is the subpath's start (SVG); the next segment, if any,
// starts a new subpath there.
static int path_close(Raster *raster)
{
    if (raster->subpath_count == 0)
        return 1;
    RasterSubpath *subpath = &raster->subpaths[raster->subpath_count - 1];
    subpath->closed = 1;
    subpath->has_segment = 1;
    float x = raster->points[subpath->first * 2];
    float y = raster->points[subpath->first * 2 + 1];
    return path_move(raster, x, y);
}

static int fill_path_edges(Raster *raster)
{
    for (uint32_t index = 0; index < raster->subpath_count; index++) {
        const RasterSubpath *subpath = &raster->subpaths[index];
        if (subpath->count < 3)
            continue;
        if (!add_polygon(raster, &raster->points[subpath->first * 2], subpath->count, 0))
            return 0;
    }
    return 1;
}

enum { CAP_BUTT = 0, CAP_ROUND = 1, CAP_SQUARE = 2 };
enum { JOIN_MITER = 0, JOIN_ROUND = 1, JOIN_BEVEL = 2 };

static int add_quad(Raster *raster, float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy)
{
    float points[8] = { ax, ay, bx, by, cx, cy, dx, dy };
    return add_polygon(raster, points, 4, -1);
}

// The outer side of a corner between unit directions (in_x, in_y) and (out_x, out_y) at
// (x, y), for a stroke half `half` wide. The inner side is already covered by the two
// segments' overlapping quads.
static int add_join(Raster *raster, float x, float y, float in_x, float in_y, float out_x, float out_y, float half, int join)
{
    float cross = in_x * out_y - in_y * out_x;
    float dot = in_x * out_x + in_y * out_y;
    if (dot > 0) {
        // Nearly straight on, as along a flattened curve. The outer notch between the two
        // quads is about half * angle wide: under a hundredth of a px it is left open.
        if (fabsf(cross) * half < 0.01f)
            return 1;
        // A miter reaches half / cos(angle / 2) out, a round join half; the bevel triangle
        // half * cos(angle / 2). Under a fiftieth of a px of difference the bevel's 3 edges
        // stand in for the circle's 10 or more.
        float half_angle_cosine = sqrtf(0.5f * (1.0f + dot));
        if (half * (1.0f / half_angle_cosine - half_angle_cosine) < 0.02f)
            join = JOIN_BEVEL;
    }
    if (join == JOIN_ROUND)
        return add_circle(raster, x, y, half);
    float side = cross > 0 ? -1.0f : 1.0f;
    float normal_in_x = -in_y * side;
    float normal_in_y = in_x * side;
    float normal_out_x = -out_y * side;
    float normal_out_y = out_x * side;
    float sum_x = normal_in_x + normal_out_x;
    float sum_y = normal_in_y + normal_out_y;
    float sum_squared = sum_x * sum_x + sum_y * sum_y;
    // The miter's length over the stroke width is 1 / sin(angle / 2) = 2 / |n_in + n_out|.
    if (join == JOIN_MITER && sum_squared > 1e-12f && 2.0f / sqrtf(sum_squared) <= RASTER_MITER_LIMIT) {
        float tip_x = x + sum_x * 2.0f * half / sum_squared;
        float tip_y = y + sum_y * 2.0f * half / sum_squared;
        float points[8] = { x, y, x + normal_in_x * half, y + normal_in_y * half, tip_x, tip_y, x + normal_out_x * half,
                            y + normal_out_y * half };
        return add_polygon(raster, points, 4, -1);
    }
    float points[6] = { x, y, x + normal_in_x * half, y + normal_in_y * half, x + normal_out_x * half, y + normal_out_y * half };
    return add_polygon(raster, points, 3, -1);
}

static int add_cap(Raster *raster, float x, float y, float direction_x, float direction_y, float half, int cap)
{
    if (cap == CAP_ROUND)
        return add_circle(raster, x, y, half);
    if (cap != CAP_SQUARE)
        return 1;
    float normal_x = -direction_y * half;
    float normal_y = direction_x * half;
    float end_x = x + direction_x * half;
    float end_y = y + direction_y * half;
    return add_quad(raster, x + normal_x, y + normal_y, end_x + normal_x, end_y + normal_y, end_x - normal_x, end_y - normal_y, x - normal_x,
                    y - normal_y);
}

static int stroke_path_edges(Raster *raster, float half, int cap, int join)
{
    for (uint32_t index = 0; index < raster->subpath_count; index++) {
        const RasterSubpath *subpath = &raster->subpaths[index];
        const float *points = &raster->points[subpath->first * 2];
        uint32_t count = subpath->count;
        int closed = subpath->closed && count > 2;
        if (count == 1) {
            // A zero-length subpath that drew something ("M x y L x y", "M x y Z") shows its
            // caps (SVG): a dot or a square, nothing for butt. A bare move draws nothing.
            if (!subpath->has_segment)
                continue;
            if (cap == CAP_ROUND && !add_circle(raster, points[0], points[1], half))
                return 0;
            if (cap == CAP_SQUARE &&
                !add_quad(raster, points[0] - half, points[1] - half, points[0] + half, points[1] - half, points[0] + half, points[1] + half,
                          points[0] - half, points[1] + half))
                return 0;
            continue;
        }
        uint32_t segments = closed ? count : count - 1;
        float first_x = 0;
        float first_y = 0;
        float previous_x = 0;
        float previous_y = 0;
        for (uint32_t segment = 0; segment < segments; segment++) {
            uint32_t next = segment + 1 == count ? 0 : segment + 1;
            float ax = points[segment * 2];
            float ay = points[segment * 2 + 1];
            float bx = points[next * 2];
            float by = points[next * 2 + 1];
            float dx = bx - ax;
            float dy = by - ay;
            float length = sqrtf(dx * dx + dy * dy);
            if (!(length > 0))
                continue;
            dx /= length;
            dy /= length;
            float normal_x = -dy * half;
            float normal_y = dx * half;
            if (!add_quad(raster, ax + normal_x, ay + normal_y, bx + normal_x, by + normal_y, bx - normal_x, by - normal_y, ax - normal_x,
                          ay - normal_y))
                return 0;
            if (segment == 0) {
                first_x = dx;
                first_y = dy;
                if (!closed && !add_cap(raster, ax, ay, -dx, -dy, half, cap))
                    return 0;
            } else if (!add_join(raster, ax, ay, previous_x, previous_y, dx, dy, half, join)) {
                return 0;
            }
            previous_x = dx;
            previous_y = dy;
        }
        if (closed) {
            if (!add_join(raster, points[0], points[1], previous_x, previous_y, first_x, first_y, half, join))
                return 0;
        } else if (!add_cap(raster, points[(count - 1) * 2], points[(count - 1) * 2 + 1], previous_x, previous_y, half, cap)) {
            return 0;
        }
    }
    return 1;
}

// ---- borders ----

static uint32_t darken(uint32_t color)
{
    uint32_t alpha = color & 0xFF000000u;
    uint32_t channels = scale_pixel(color, 170) & 0x00FFFFFFu;
    return alpha | channels;
}

// 1 when position t along a side `length` long falls on a dash. Dashes are `dash` long and
// the gaps start at the same length, then stretch or shrink so the side begins and ends on
// a whole dash; a side too short for two dashes is solid.
static int on_dash(float t, float length, float dash)
{
    if (!(dash > 0) || length < 3 * dash)
        return 1;
    float count = floorf((length + dash) / (2 * dash));
    float gap = (length - count * dash) / (count - 1);
    float period = dash + gap;
    float local = t - period * floorf(t / period);
    return local < dash;
}

// Round dots `diameter` wide along a side, centred on its middle line, the first and last
// dot touching the corners, spaced at least a diameter apart. Coverage 0..1 at (t, depth).
static float dot_cover(float t, float depth, float length, float diameter)
{
    float radius = diameter * 0.5f;
    float count = floorf((length - diameter) / (2 * diameter)) + 1;
    if (count < 1)
        count = 1;
    float spacing = count > 1 ? (length - diameter) / (count - 1) : 0;
    float centre = count > 1 ? radius + spacing * floorf((t - radius) / spacing + 0.5f) : length * 0.5f;
    if (centre < radius)
        centre = radius;
    if (centre > length - radius)
        centre = length - radius;
    float along = t - centre;
    float across = depth - radius;
    float cover = radius - sqrtf(along * along + across * across) + 0.5f;
    return cover < 0 ? 0 : cover > 1 ? 1 : cover;
}

// The colour of a border pixel at (x, y) (its centre, device px) and its coverage after the
// side's style. Sides meet on the line from the outer corner to the inner corner.
static uint32_t border_paint(const RasterBorder *border, float x, float y, uint32_t *coverage)
{
    float top_width = border->widths[SIDE_TOP_EDGE];
    float right_width = border->widths[SIDE_RIGHT_EDGE];
    float bottom_width = border->widths[SIDE_BOTTOM_EDGE];
    float left_width = border->widths[SIDE_LEFT_EDGE];
    int side;
    if (x < border->left + left_width && y < border->top + top_width)
        side = (y - border->top) * left_width < (x - border->left) * top_width ? SIDE_TOP_EDGE : SIDE_LEFT_EDGE;
    else if (x >= border->right - right_width && y < border->top + top_width)
        side = (y - border->top) * right_width < (border->right - x) * top_width ? SIDE_TOP_EDGE : SIDE_RIGHT_EDGE;
    else if (x >= border->right - right_width && y >= border->bottom - bottom_width)
        side = (border->bottom - y) * right_width < (border->right - x) * bottom_width ? SIDE_BOTTOM_EDGE : SIDE_RIGHT_EDGE;
    else if (x < border->left + left_width && y >= border->bottom - bottom_width)
        side = (border->bottom - y) * left_width < (x - border->left) * bottom_width ? SIDE_BOTTOM_EDGE : SIDE_LEFT_EDGE;
    else if (y < border->top + top_width)
        side = SIDE_TOP_EDGE;
    else if (y >= border->bottom - bottom_width)
        side = SIDE_BOTTOM_EDGE;
    else if (x < border->left + left_width)
        side = SIDE_LEFT_EDGE;
    else
        side = SIDE_RIGHT_EDGE;
    float width = border->widths[side];
    uint32_t color = border->colors[side];
    int horizontal = side == SIDE_TOP_EDGE || side == SIDE_BOTTOM_EDGE;
    float along = horizontal ? x - border->left : y - border->top;
    float length = horizontal ? border->right - border->left : border->bottom - border->top;
    float depth = side == SIDE_TOP_EDGE ? y - border->top
                : side == SIDE_RIGHT_EDGE ? border->right - x
                : side == SIDE_BOTTOM_EDGE ? border->bottom - y
                : x - border->left;
    int outer_half = depth < width * 0.5f;
    int top_or_left = side == SIDE_TOP_EDGE || side == SIDE_LEFT_EDGE;
    switch (border->styles[side]) {
    case BORDER_SOLID:
        break;
    case BORDER_DASHED:
        if (!on_dash(along, length, width * 3))
            *coverage = 0;
        break;
    case BORDER_DOTTED:
        *coverage = (uint32_t)((float)*coverage * dot_cover(along, depth, length, width) + 0.5f);
        break;
    case BORDER_DOUBLE: {
        // Two lines a third of the width each, the middle third empty.
        float third = floorf(width / 3 + 0.5f);
        if (third >= 1 && depth >= third && depth < width - third)
            *coverage = 0;
        break;
    }
    case BORDER_INSET:
        if (top_or_left)
            color = darken(color);
        break;
    case BORDER_OUTSET:
        if (!top_or_left)
            color = darken(color);
        break;
    case BORDER_GROOVE:
        if (outer_half == top_or_left)
            color = darken(color);
        break;
    case BORDER_RIDGE:
        if (outer_half != top_or_left)
            color = darken(color);
        break;
    default:
        *coverage = 0;
        break;
    }
    return color;
}

// ---- items ----

static float device_x(const Raster *raster, float x)
{
    return x * raster->scale - raster->offset_x;
}

static float device_y(const Raster *raster, float y)
{
    return y * raster->scale - raster->offset_y;
}

// Whole device px, as the phone snaps box edges (PageView.snap).
static float snap_x(const Raster *raster, float x)
{
    return roundf(clamp_coordinate(x * raster->scale)) - raster->offset_x;
}

static float snap_y(const Raster *raster, float y)
{
    return roundf(clamp_coordinate(y * raster->scale)) - raster->offset_y;
}

static RasterRect snapped_rect(const Raster *raster, float x, float y, float width, float height)
{
    RasterRect rect = { floor_to_int(snap_x(raster, x)), floor_to_int(snap_y(raster, y)), floor_to_int(snap_x(raster, x + width)),
                        floor_to_int(snap_y(raster, y + height)) };
    return rect;
}

// True when the device-px box [left, right) x [top, bottom) misses the clip entirely.
static int outside_clip(const Raster *raster, float left, float top, float right, float bottom)
{
    return !(right > (float)raster->clip.left && left < (float)raster->clip.right && bottom > (float)raster->clip.top &&
             top < (float)raster->clip.bottom);
}

static void draw_rect(Raster *raster, float x, float y, float width, float height, uint32_t argb, uint32_t flags)
{
    uint32_t color = premultiply(argb);
    if (color == 0 || !(width > 0) || !(height > 0))
        return;
    int outline = (flags & RECT_OUTLINE) != 0;
    float half = outline ? 0.5f * raster->scale : 0;
    if (!(flags & (RECT_ROUND | RECT_OVAL))) {
        RasterRect rect = snapped_rect(raster, x, y, width, height);
        if (outside_clip(raster, (float)rect.left - half, (float)rect.top - half, (float)rect.right + half, (float)rect.bottom + half)) {
            raster->stats->culled++;
            return;
        }
        if (!outline) {
            fill_pixels(raster, rect, color);
            return;
        }
        // A 1 CSS px stroke centred on the snapped edges: the ring between the rect grown and
        // shrunk by half of it.
        RasterPaint paint = { PAINT_SOLID, color, NULL };
        float no_radii[8] = { 0 };
        edges_begin(raster);
        add_round_rect(raster, (float)rect.left - half, (float)rect.top - half, (float)rect.right + half, (float)rect.bottom + half,
                       no_radii);
        add_round_rect(raster, (float)rect.left + half, (float)rect.top + half, (float)rect.right - half, (float)rect.bottom - half,
                       no_radii);
        rasterize(raster, 1, &paint);
        return;
    }
    float left = device_x(raster, x);
    float top = device_y(raster, y);
    float right = device_x(raster, x + width);
    float bottom = device_y(raster, y + height);
    if (outside_clip(raster, left - half, top - half, right + half, bottom + half)) {
        raster->stats->culled++;
        return;
    }
    float radii[8];
    if (flags & RECT_OVAL) {
        for (int corner = 0; corner < 4; corner++) {
            radii[corner * 2] = (right - left) * 0.5f;
            radii[corner * 2 + 1] = (bottom - top) * 0.5f;
        }
    } else {
        // border-radius in quarter px in bits 8..31; 0 there means the 2 px of form controls.
        float radius = (float)(flags >> 8) / 4.0f;
        if (radius == 0)
            radius = 2;
        radius *= raster->scale;
        for (int index = 0; index < 8; index++)
            radii[index] = radius;
    }
    fit_radii(radii, right - left, bottom - top);
    RasterPaint paint = { PAINT_SOLID, color, NULL };
    edges_begin(raster);
    if (!outline) {
        add_round_rect(raster, left, top, right, bottom, radii);
        rasterize(raster, 0, &paint);
        return;
    }
    float outer[8];
    float inner[8];
    for (int index = 0; index < 8; index++) {
        outer[index] = radii[index] + half;
        inner[index] = radii[index] > half ? radii[index] - half : 0;
    }
    add_round_rect(raster, left - half, top - half, right + half, bottom + half, outer);
    add_round_rect(raster, left + half, top + half, right - half, bottom - half, inner);
    rasterize(raster, 1, &paint);
}

static void draw_border(Raster *raster, const unsigned char *item)
{
    float x = read_f32(item + 4);
    float y = read_f32(item + 8);
    float width = read_f32(item + 12);
    float height = read_f32(item + 16);
    RasterBorder border;
    border.left = snap_x(raster, x);
    border.top = snap_y(raster, y);
    border.right = snap_x(raster, x + width);
    border.bottom = snap_y(raster, y + height);
    if (!(border.right > border.left) || !(border.bottom > border.top))
        return;
    if (outside_clip(raster, border.left, border.top, border.right, border.bottom)) {
        raster->stats->culled++;
        return;
    }
    uint32_t styles = read_u32(item + 52);
    int any = 0;
    for (int side = 0; side < 4; side++) {
        float side_width = read_f32(item + 20 + side * 4) * raster->scale;
        border.colors[side] = premultiply(read_u32(item + 36 + side * 4));
        border.styles[side] = (uint8_t)(styles >> (side * 8));
        // Widths land on whole device px, at least one when there is any border at all.
        if (!(side_width > 0) || border.styles[side] == BORDER_NONE || border.styles[side] == BORDER_HIDDEN) {
            side_width = 0;
        } else {
            side_width = roundf(side_width > RASTER_COORDINATE_LIMIT ? RASTER_COORDINATE_LIMIT : side_width);
            if (side_width < 1)
                side_width = 1;
        }
        border.widths[side] = side_width;
        if (side_width > 0 && border.colors[side] != 0)
            any = 1;
    }
    if (!any)
        return;
    float radii[8];
    for (int index = 0; index < 8; index++)
        radii[index] = read_f32(item + 56 + index * 4) * raster->scale;
    fit_radii(radii, border.right - border.left, border.bottom - border.top);
    // Inner radii: the outer ones minus the adjacent widths (css-backgrounds 5.2).
    float inner[8] = {
        radii[0] - border.widths[SIDE_LEFT_EDGE], radii[1] - border.widths[SIDE_TOP_EDGE],
        radii[2] - border.widths[SIDE_RIGHT_EDGE], radii[3] - border.widths[SIDE_TOP_EDGE],
        radii[4] - border.widths[SIDE_RIGHT_EDGE], radii[5] - border.widths[SIDE_BOTTOM_EDGE],
        radii[6] - border.widths[SIDE_LEFT_EDGE], radii[7] - border.widths[SIDE_BOTTOM_EDGE],
    };
    for (int index = 0; index < 8; index++) {
        if (inner[index] < 0)
            inner[index] = 0;
    }
    float inner_left = border.left + border.widths[SIDE_LEFT_EDGE];
    float inner_top = border.top + border.widths[SIDE_TOP_EDGE];
    float inner_right = border.right - border.widths[SIDE_RIGHT_EDGE];
    float inner_bottom = border.bottom - border.widths[SIDE_BOTTOM_EDGE];
    edges_begin(raster);
    if (!add_round_rect(raster, border.left, border.top, border.right, border.bottom, radii))
        return;
    if (inner_right > inner_left && inner_bottom > inner_top) {
        fit_radii(inner, inner_right - inner_left, inner_bottom - inner_top);
        if (!add_round_rect(raster, inner_left, inner_top, inner_right, inner_bottom, inner))
            return;
    }
    RasterPaint paint = { PAINT_BORDER, 0, &border };
    rasterize(raster, 1, &paint);
}

static void draw_path(Raster *raster, const unsigned char *item, uint32_t float_count)
{
    float origin_x = read_f32(item + 4);
    float origin_y = read_f32(item + 8);
    uint32_t fill = premultiply(read_u32(item + 12));
    uint32_t stroke = premultiply(read_u32(item + 16));
    float stroke_width = read_f32(item + 20);
    uint32_t flags = read_u32(item + 24);
    const unsigned char *data = item + 32;
    if (!(stroke_width > 0))
        stroke = 0;
    if (fill == 0 && stroke == 0)
        return;
    float half = stroke ? 0.5f * stroke_width * raster->scale : 0;
    if (half > RASTER_COORDINATE_LIMIT)
        half = RASTER_COORDINATE_LIMIT;
    // A curve's replacement chord moves its joins; a miter tip reaches RASTER_MITER_LIMIT
    // half widths from its vertex, so curves farther than that from the clip are safe.
    raster->flatten_margin = RASTER_MITER_LIMIT * half + 2;
    // Cull on the points' box (control points included: a box a little too big only costs
    // a flattening).
    float low_x = RASTER_COORDINATE_LIMIT;
    float low_y = RASTER_COORDINATE_LIMIT;
    float high_x = -RASTER_COORDINATE_LIMIT;
    float high_y = -RASTER_COORDINATE_LIMIT;
    uint32_t at = 0;
    while (at < float_count) {
        uint32_t command = (uint32_t)read_f32(data + at * 4);
        uint32_t points = command == 2 ? 3 : command == 3 ? 0 : 1;
        at++;
        for (uint32_t point = 0; point < points; point++) {
            float x = read_f32(data + at * 4);
            float y = read_f32(data + at * 4 + 4);
            low_x = x < low_x ? x : low_x;
            high_x = x > high_x ? x : high_x;
            low_y = y < low_y ? y : low_y;
            high_y = y > high_y ? y : high_y;
            at += 2;
        }
    }
    if (outside_clip(raster, device_x(raster, origin_x + low_x) - half - 1, device_y(raster, origin_y + low_y) - half - 1,
                     device_x(raster, origin_x + high_x) + half + 1, device_y(raster, origin_y + high_y) + half + 1)) {
        raster->stats->culled++;
        return;
    }
    path_begin(raster);
    at = 0;
    while (at < float_count) {
        uint32_t command = (uint32_t)read_f32(data + at * 4);
        at++;
        int ok = 1;
        if (command == 0) {
            ok = path_move(raster, device_x(raster, origin_x + read_f32(data + at * 4)), device_y(raster, origin_y + read_f32(data + at * 4 + 4)));
            at += 2;
        } else if (command == 1) {
            ok = path_line(raster, device_x(raster, origin_x + read_f32(data + at * 4)), device_y(raster, origin_y + read_f32(data + at * 4 + 4)));
            at += 2;
        } else if (command == 2) {
            ok = path_cubic(raster, device_x(raster, origin_x + read_f32(data + at * 4)), device_y(raster, origin_y + read_f32(data + at * 4 + 4)),
                            device_x(raster, origin_x + read_f32(data + at * 4 + 8)), device_y(raster, origin_y + read_f32(data + at * 4 + 12)),
                            device_x(raster, origin_x + read_f32(data + at * 4 + 16)),
                            device_y(raster, origin_y + read_f32(data + at * 4 + 20)));
            at += 6;
        } else {
            ok = path_close(raster);
        }
        if (!ok) {
            if (raster->edges_over_budget)
                raster->stats->dropped++;
            return;
        }
    }
    if (fill) {
        RasterPaint paint = { PAINT_SOLID, fill, NULL };
        edges_begin(raster);
        // Over the edge budget, rasterize counts the shape as dropped and draws nothing.
        if (fill_path_edges(raster) || raster->edges_over_budget)
            rasterize(raster, (flags & 1) != 0, &paint);
    }
    if (stroke) {
        RasterPaint paint = { PAINT_SOLID, stroke, NULL };
        edges_begin(raster);
        if (stroke_path_edges(raster, half, (int)((flags >> 1) & 3), (int)((flags >> 3) & 3)) || raster->edges_over_budget)
            rasterize(raster, 0, &paint);
    }
}

// Path data is checked before anything is drawn: every command known and its points present.
static int path_data_valid(const unsigned char *data, uint32_t float_count)
{
    uint32_t at = 0;
    while (at < float_count) {
        float value = read_f32(data + at * 4);
        if (!(value >= 0 && value <= 3) || value != floorf(value))
            return 0;
        uint32_t command = (uint32_t)value;
        uint32_t points = command == 2 ? 3 : command == 3 ? 0 : 1;
        at++;
        if (points * 2 > float_count - at)
            return 0;
        at += points * 2;
    }
    return 1;
}

static void blend_mask(Raster *raster, const RasterGlyph *glyph, int32_t x, int32_t y, uint32_t color)
{
    RasterRect rect = { x, y, x + glyph->width, y + glyph->height };
    rect = intersect(rect, raster->clip);
    if (is_empty(rect))
        return;
    for (int32_t row_y = rect.top; row_y < rect.bottom; row_y++) {
        const uint8_t *mask = glyph->coverage + (ptrdiff_t)(row_y - y) * glyph->stride + (rect.left - x);
        uint32_t *row = pixel_address(raster, rect.left, row_y);
        int32_t count = rect.right - rect.left;
        for (int32_t column = 0; column < count; column++) {
            uint32_t coverage = mask[column];
            if (coverage == 0)
                continue;
            row[column] = over(row[column], coverage == 255 ? color : scale_pixel(color, coverage));
        }
    }
}

// One code point from UTF-8 at text[*at], advancing *at; malformed bytes read as U+FFFD.
static uint32_t next_code_point(const unsigned char *text, uint32_t length, uint32_t *at)
{
    uint32_t first = text[*at];
    *at += 1;
    if (first < 0x80)
        return first;
    uint32_t extra = first >= 0xF0 && first < 0xF8 ? 3 : first >= 0xE0 ? 2 : first >= 0xC2 && first < 0xE0 ? 1 : 0;
    if (extra == 0 || *at + extra > length)
        return 0xFFFD;
    uint32_t code_point = first & (0x3F >> extra);
    for (uint32_t index = 0; index < extra; index++) {
        uint32_t byte = text[*at + index];
        if ((byte & 0xC0) != 0x80)
            return 0xFFFD;
        code_point = code_point << 6 | (byte & 0x3F);
    }
    *at += extra;
    return code_point;
}

static void draw_text(Raster *raster, float x, float baseline, float size, uint32_t flags, uint32_t argb, const unsigned char *text,
                      uint32_t length)
{
    uint32_t color = premultiply(argb);
    const RasterPlatform *platform = raster->platform;
    if (color == 0 || !platform || !platform->glyph || !(size > 0))
        return;
    float device_size = size * raster->scale;
    float start = device_x(raster, x);
    if (!(device_size <= RASTER_MAXIMUM_GLYPH_SIZE) || !isfinite(start) || !isfinite(baseline)) {
        raster->stats->culled++;
        return;
    }
    float base = snap_y(raster, baseline);
    if (outside_clip(raster, (float)raster->clip.left, base - device_size * 1.2f, (float)raster->clip.right, base + device_size * 0.5f)) {
        raster->stats->culled++;
        return;
    }
    float pen = start;
    int32_t base_row = floor_to_int(base);
    uint32_t at = 0;
    while (at < length) {
        uint32_t code_point = next_code_point(text, length, &at);
        float whole = (float)fast_floor(clamp_coordinate(pen));
        float subpixel = (float)fast_floor((pen - whole) * 4.0f + 0.5f) * 0.25f;
        if (subpixel >= 1.0f) {
            whole += 1.0f;
            subpixel = 0;
        }
        if (whole > (float)raster->clip.right)
            break;  // left to right only: nothing further along can show
        RasterGlyph glyph;
        memset(&glyph, 0, sizeof glyph);
        if (platform->glyph(platform->context, code_point, flags, device_size, subpixel, &glyph) && glyph.coverage && glyph.width > 0 &&
            glyph.height > 0) {
            blend_mask(raster, &glyph, (int32_t)whole + glyph.left, base_row + glyph.top, color);
            raster->stats->glyphs++;
        }
        if (glyph.advance > 0 && glyph.advance < RASTER_COORDINATE_LIMIT)
            pen += glyph.advance;
    }
    // Decorations as the reference painter draws them (tests/Screenshot.java): 1 CSS px
    // high, 2 px under the baseline or 0.3 em above it, as wide as the advances.
    if (flags & TEXT_UNDERLINE)
        fill_rect_coverage(raster, start, device_y(raster, baseline + 2), pen, device_y(raster, baseline + 3), color);
    if (flags & TEXT_STRIKE)
        fill_rect_coverage(raster, start, device_y(raster, baseline - size * 0.3f), pen, device_y(raster, baseline - size * 0.3f + 1), color);
}

static int image_valid(const RasterImage *image)
{
    return image->pixels && image->width > 0 && image->height > 0 && image->stride >= image->width * 4 && image->width < (1 << 24) &&
           image->height < (1 << 24);
}

// One source pixel as stored (RGBA bytes: 0xAABBGGRR as a little-endian load). Filtering
// works on that order, lane by lane; swap_red_blue makes it 0xAARRGGBB at the end.
static uint32_t load_pixel(const uint8_t *row, int32_t x)
{
    uint32_t value;
    memcpy(&value, row + (size_t)x * 4, sizeof value);
    return value;
}

static uint32_t swap_red_blue(uint32_t value)
{
    return (value & 0xFF00FF00u) | (value & 0xFFu) << 16 | ((value >> 16) & 0xFFu);
}

// a + (b - a) * weight / 256 per channel, two channels per multiply.
static uint32_t lerp_pixel(uint32_t a, uint32_t b, uint32_t weight)
{
    uint32_t keep = 256 - weight;
    uint32_t red_blue = (((a & 0x00FF00FFu) * keep + (b & 0x00FF00FFu) * weight) >> 8) & 0x00FF00FFu;
    uint32_t alpha_green = (((a >> 8) & 0x00FF00FFu) * keep + ((b >> 8) & 0x00FF00FFu) * weight) & 0xFF00FF00u;
    return red_blue | alpha_green;
}

static int32_t wrap_index(int64_t value, int32_t size)
{
    int64_t wrapped = value % size;
    return (int32_t)(wrapped < 0 ? wrapped + size : wrapped);
}

static int32_t clamp_index(int64_t value, int32_t size)
{
    return value < 0 ? 0 : value >= size ? size - 1 : (int32_t)value;
}

// Where position (in source px, pixel centres at +0.5 taken out) samples along an axis of
// `size` px: the two neighbours and the weight of the second. wrap repeats across the
// edges (a tiled background), otherwise the edge pixels extend.
static RasterSample sample_at(double position, int32_t size, int wrap)
{
    double floor_value = floor(position);
    RasterSample sample;
    int64_t first = (int64_t)floor_value;
    sample.weight = (uint32_t)((position - floor_value) * 256.0 + 0.5);
    sample.first = wrap ? wrap_index(first, size) : clamp_index(first, size);
    sample.second = wrap ? wrap_index(first + 1, size) : clamp_index(first + 1, size);
    return sample;
}

// Rows [rect.top, rect.bottom) of a bilinear draw: column samples made once, then per row
// four loads and three lerps per pixel. origin and step map a device px centre to source
// px: source = (device + 0.5 - origin) * step - 0.5.
static void draw_filtered(Raster *raster, const RasterImage *image, RasterRect rect, double origin_x, double origin_y, double step_x,
                          double step_y, int wrap)
{
    int32_t columns = rect.right - rect.left;
    RasterSample *samples = grow(raster, raster->samples, &raster->sample_capacity, (uint32_t)columns, sizeof *samples);
    if (!samples)
        return;
    raster->samples = samples;
    for (int32_t column = 0; column < columns; column++)
        samples[column] = sample_at(((double)(rect.left + column) + 0.5 - origin_x) * step_x - 0.5, image->width, wrap);
    for (int32_t y = rect.top; y < rect.bottom; y++) {
        RasterSample vertical = sample_at(((double)y + 0.5 - origin_y) * step_y - 0.5, image->height, wrap);
        const uint8_t *upper = image->pixels + (size_t)vertical.first * (size_t)image->stride;
        const uint8_t *lower = image->pixels + (size_t)vertical.second * (size_t)image->stride;
        uint32_t *row = pixel_address(raster, rect.left, y);
        for (int32_t column = 0; column < columns; column++) {
            const RasterSample *horizontal = &samples[column];
            uint32_t top = lerp_pixel(load_pixel(upper, horizontal->first), load_pixel(upper, horizontal->second), horizontal->weight);
            uint32_t bottom = lerp_pixel(load_pixel(lower, horizontal->first), load_pixel(lower, horizontal->second), horizontal->weight);
            uint32_t pixel = lerp_pixel(top, bottom, vertical.weight);
            if (!image->bgra)
                pixel = swap_red_blue(pixel);
            if ((pixel >> 24) == 255)
                row[column] = pixel;
            else if (pixel)
                row[column] = over(row[column], pixel);
        }
    }
}

static void draw_image(Raster *raster, float x, float y, float width, float height, uint32_t index, uint32_t generation)
{
    float left = device_x(raster, x);
    float top = device_y(raster, y);
    float right = device_x(raster, x + width);
    float bottom = device_y(raster, y + height);
    if (!(right > left) || !(bottom > top))
        return;
    if (outside_clip(raster, left, top, right, bottom)) {
        raster->stats->culled++;
        return;
    }
    RasterImage image;
    memset(&image, 0, sizeof image);
    const RasterPlatform *platform = raster->platform;
    if (!platform || !platform->image || !platform->image(platform->context, index, generation, &image) || !image_valid(&image)) {
        fill_rect_coverage(raster, left, top, right, bottom, RASTER_PLACEHOLDER_COLOR);
        return;
    }
    // Pixels whose centre is inside the box, as an unanti-aliased bitmap draw.
    RasterRect rect = { ceil_to_int(left - 0.5f), ceil_to_int(top - 0.5f), ceil_to_int(right - 0.5f), ceil_to_int(bottom - 0.5f) };
    rect = intersect(rect, raster->clip);
    if (is_empty(rect))
        return;
    draw_filtered(raster, &image, rect, (double)left, (double)top, (double)image.width / (double)(right - left),
                  (double)image.height / (double)(bottom - top), 0);
}

// A video box: black, then the surface's frame letterboxed inside (object-fit: contain), by the
// natural size when the list knows it, else the frame's own.
static void draw_video(Raster *raster, const unsigned char *item)
{
    float x = read_f32(item + 4);
    float y = read_f32(item + 8);
    float width = read_f32(item + 12);
    float height = read_f32(item + 16);
    uint32_t surface = read_u32(item + 20);
    uint32_t natural_width = read_u32(item + 24);
    uint32_t natural_height = read_u32(item + 28);
    float left = device_x(raster, x);
    float top = device_y(raster, y);
    float right = device_x(raster, x + width);
    float bottom = device_y(raster, y + height);
    if (!(right > left) || !(bottom > top))
        return;
    if (outside_clip(raster, left, top, right, bottom)) {
        raster->stats->culled++;
        return;
    }
    fill_rect_coverage(raster, left, top, right, bottom, 0xFF000000u);
    RasterImage image;
    memset(&image, 0, sizeof image);
    const RasterPlatform *platform = raster->platform;
    if (!platform || !platform->video || !platform->video(platform->context, surface, &image) || !image_valid(&image))
        return;
    image.bgra = 1;
    float aspect_width = natural_width > 0 && natural_height > 0 ? (float)natural_width : (float)image.width;
    float aspect_height = natural_width > 0 && natural_height > 0 ? (float)natural_height : (float)image.height;
    float box_width = right - left;
    float box_height = bottom - top;
    float scale = box_width / aspect_width;
    if (aspect_height * scale > box_height)
        scale = box_height / aspect_height;
    float shown_width = aspect_width * scale;
    float shown_height = aspect_height * scale;
    float shown_left = left + (box_width - shown_width) / 2;
    float shown_top = top + (box_height - shown_height) / 2;
    RasterRect rect = { ceil_to_int(shown_left - 0.5f), ceil_to_int(shown_top - 0.5f), ceil_to_int(shown_left + shown_width - 0.5f),
                        ceil_to_int(shown_top + shown_height - 0.5f) };
    rect = intersect(rect, raster->clip);
    if (is_empty(rect))
        return;
    draw_filtered(raster, &image, rect, (double)shown_left, (double)shown_top, (double)image.width / (double)shown_width,
                  (double)image.height / (double)shown_height, 0);
}

static void draw_pattern(Raster *raster, const unsigned char *item)
{
    float x = read_f32(item + 4);
    float y = read_f32(item + 8);
    float width = read_f32(item + 12);
    float height = read_f32(item + 16);
    float tile_x = read_f32(item + 20);
    float tile_y = read_f32(item + 24);
    float tile_width = read_f32(item + 28);
    float tile_height = read_f32(item + 32);
    uint32_t index = read_u32(item + 36);
    uint32_t generation = read_u32(item + 40);
    uint32_t repeat = read_u32(item + 44);
    RasterRect area = snapped_rect(raster, x, y, width, height);
    if (is_empty(area))
        return;
    if (is_empty(intersect(area, raster->clip))) {
        raster->stats->culled++;
        return;
    }
    RasterImage image;
    memset(&image, 0, sizeof image);
    const RasterPlatform *platform = raster->platform;
    if (!platform || !platform->image || !platform->image(platform->context, index, generation, &image) || !image_valid(&image))
        return;
    float device_tile_width = tile_width * raster->scale;
    float device_tile_height = tile_height * raster->scale;
    if (!(device_tile_width >= 0.01f) || !(device_tile_height >= 0.01f))
        return;
    // The tile grid starts on a whole device pixel, like box edges; a direction that does not
    // repeat shows only the one tile's band of the area.
    float tile_left = snap_x(raster, tile_x);
    float tile_top = snap_y(raster, tile_y);
    if (!(repeat & 1)) {
        RasterRect band = { floor_to_int(tile_left), area.top, floor_to_int(snap_x(raster, tile_x + tile_width)), area.bottom };
        area = intersect(area, band);
    }
    if (!(repeat & 2)) {
        RasterRect band = { area.left, floor_to_int(tile_top), area.right, floor_to_int(snap_y(raster, tile_y + tile_height)) };
        area = intersect(area, band);
    }
    area = intersect(area, raster->clip);
    if (is_empty(area))
        return;
    int one_to_one = (float)image.width == device_tile_width && (float)image.height == device_tile_height;
    if (!one_to_one) {
        draw_filtered(raster, &image, area, (double)tile_left, (double)tile_top, (double)image.width / (double)device_tile_width,
                      (double)image.height / (double)device_tile_height, 1);
        return;
    }
    // The image's own size: a copy with wrap-around, no filtering.
    for (int32_t row_y = area.top; row_y < area.bottom; row_y++) {
        uint32_t *row = pixel_address(raster, area.left, row_y);
        int32_t count = area.right - area.left;
        const uint8_t *source = image.pixels + (size_t)wrap_index((int64_t)row_y - (int64_t)tile_top, image.height) * (size_t)image.stride;
        int32_t source_x = wrap_index((int64_t)area.left - (int64_t)tile_left, image.width);
        for (int32_t column = 0; column < count; column++) {
            uint32_t pixel = swap_red_blue(load_pixel(source, source_x));
            if ((pixel >> 24) == 255)
                row[column] = pixel;
            else if (pixel)
                row[column] = over(row[column], pixel);
            source_x++;
            if (source_x == image.width)
                source_x = 0;
        }
    }
}

// ---- clips, layers, groups ----

static void push_clip(Raster *raster, float x, float y, float width, float height)
{
    RasterRect *clips = grow(raster, raster->clips, &raster->clip_capacity, raster->clip_depth + 1, sizeof *clips);
    if (!clips) {
        raster->clip.right = raster->clip.left;  // cannot remember the old clip: draw nothing until it pops
        return;
    }
    raster->clips = clips;
    clips[raster->clip_depth++] = raster->clip;
    RasterRect rect = snapped_rect(raster, x, y, width, height);
    raster->clip = intersect(raster->clip, rect);
}

static void pop_clip(Raster *raster)
{
    if (raster->clip_depth == 0)
        return;  // unbalanced pop: ignored, as an over-popped canvas would
    raster->clip = intersect(raster->clips[--raster->clip_depth], raster->bounds);
}

static void begin_group(Raster *raster, uint32_t alpha)
{
    RasterGroup *groups = grow(raster, raster->groups, &raster->group_capacity, raster->group_depth + 1, sizeof *groups);
    if (!groups) {
        // Without a slot the group cannot be composited: its content is skipped instead.
        raster->skip_depth++;
        return;
    }
    raster->groups = groups;
    RasterGroup *group = &groups[raster->group_depth++];
    group->alpha = alpha > 255 ? 255 : alpha;
    if (raster->skip_depth > 0 || group->alpha == 0) {
        group->kind = GROUP_SKIPPED;
        raster->skip_depth++;
        return;
    }
    RasterRect region = raster->clip;
    if (group->alpha == 255 || is_empty(region)) {
        group->kind = GROUP_PASS;
        return;
    }
    size_t needed = (size_t)(region.right - region.left) * (size_t)(region.bottom - region.top);
    if (needed > group->pixel_capacity) {
        uint32_t *pixels = arena_push(raster->frame, needed * sizeof *pixels);
        if (!pixels) {
            raster->stats->out_of_memory = 1;
            group->kind = GROUP_PASS;  // drawn at full opacity rather than not at all
            return;
        }
        group->pixels = pixels;
        group->pixel_capacity = needed;
    }
    memset(group->pixels, 0, needed * sizeof *group->pixels);
    group->kind = GROUP_LAYER;
    group->region = region;
    group->saved_pixels = raster->pixels;
    group->saved_stride = raster->stride;
    group->saved_origin_x = raster->origin_x;
    group->saved_origin_y = raster->origin_y;
    group->saved_bounds = raster->bounds;
    group->saved_clip = raster->clip;
    raster->pixels = group->pixels;
    raster->stride = region.right - region.left;
    raster->origin_x = region.left;
    raster->origin_y = region.top;
    raster->bounds = region;
}

static void end_group(Raster *raster)
{
    if (raster->group_depth == 0) {
        if (raster->skip_depth > 0)
            raster->skip_depth--;  // the slot-less group begin_group could not record
        return;
    }
    RasterGroup *group = &raster->groups[--raster->group_depth];
    if (group->kind == GROUP_SKIPPED) {
        raster->skip_depth--;
        return;
    }
    if (group->kind != GROUP_LAYER)
        return;
    RasterRect region = group->region;
    int32_t width = region.right - region.left;
    raster->pixels = group->saved_pixels;
    raster->stride = group->saved_stride;
    raster->origin_x = group->saved_origin_x;
    raster->origin_y = group->saved_origin_y;
    raster->bounds = group->saved_bounds;
    for (int32_t y = region.top; y < region.bottom; y++) {
        const uint32_t *source = group->pixels + (ptrdiff_t)(y - region.top) * width;
        uint32_t *row = pixel_address(raster, region.left, y);
        for (int32_t x = 0; x < width; x++) {
            if (source[x])
                row[x] = over(row[x], scale_pixel(source[x], group->alpha));
        }
    }
    raster->clip = intersect(group->saved_clip, raster->bounds);
}

// ---- the list ----

// The byte size of the item at `item` (remaining bytes after it), or 0 when it is cut off,
// of a kind this file does not know, or a PATH whose data lies about its commands.
static size_t item_length(const unsigned char *item, size_t remaining)
{
    if (remaining < 8)
        return 0;
    uint32_t kind = read_u32(item);
    size_t size;
    switch (kind) {
    case DISPLAY_TEXT:
        if (remaining < 28)
            return 0;
        size = 28 + (((size_t)read_u32(item + 24) + 3) & ~(size_t)3);
        break;
    case DISPLAY_RECT:
    case DISPLAY_IMAGE:
        size = 28;
        break;
    case DISPLAY_VIDEO:
        size = 36;
        break;
    case DISPLAY_LINK:
        if (remaining < 24)
            return 0;
        size = 24 + (((size_t)read_u32(item + 20) + 3) & ~(size_t)3);
        break;
    case DISPLAY_CLIP_PUSH:
        size = 20;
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
    case DISPLAY_PATH: {
        if (remaining < 32)
            return 0;
        uint32_t float_count = read_u32(item + 28);
        if ((size_t)float_count > (remaining - 32) / 4 || !path_data_valid(item + 32, float_count))
            return 0;
        size = 32 + (size_t)float_count * 4;
        break;
    }
    case DISPLAY_BORDER:
        size = 88;
        break;
    default:
        return 0;
    }
    return size <= remaining ? size : 0;
}

// The index of the last opaque, unclipped, ungrouped RECT that covers the whole target, or
// count when there is none. Everything drawn before it would be painted over: pages paint
// html and body backgrounds the size of the page, often several deep (GitHub's first five
// items are page-sized fills), so skipping them saves whole-target passes per frame.
static uint32_t last_covering_rect(const Raster *raster, const unsigned char *bytes, size_t length, uint32_t count)
{
    uint32_t found = count;
    uint32_t clip_depth = 0;
    uint32_t group_depth = 0;
    int fixed = 0;
    size_t at = 16;
    for (uint32_t index = 0; index < count; index++) {
        const unsigned char *item = bytes + at;
        size_t size = item_length(item, length - at);
        if (size == 0)
            break;
        uint32_t kind = read_u32(item);
        if (kind == DISPLAY_CLIP_PUSH) {
            clip_depth++;
        } else if (kind == DISPLAY_CLIP_POP) {
            clip_depth -= clip_depth > 0;
        } else if (kind == DISPLAY_OPACITY) {
            group_depth++;
        } else if (kind == DISPLAY_OPACITY_END) {
            group_depth -= group_depth > 0;
        } else if (kind == DISPLAY_LAYER) {
            fixed = read_u32(item + 4) == LAYER_FIXED;
        } else if (kind == DISPLAY_RECT && clip_depth == 0 && group_depth == 0 && read_u32(item + 24) == RECT_FILL &&
                   (read_u32(item + 20) >> 24) == 255) {
            // As snapped_rect places it in this item's layer.
            float offset_x = fixed ? 0 : raster->page_offset_x;
            float offset_y = fixed ? 0 : raster->page_offset_y;
            float x = read_f32(item + 4);
            float y = read_f32(item + 8);
            float left = roundf(clamp_coordinate(x * raster->scale)) - offset_x;
            float top = roundf(clamp_coordinate(y * raster->scale)) - offset_y;
            float right = roundf(clamp_coordinate((x + read_f32(item + 12)) * raster->scale)) - offset_x;
            float bottom = roundf(clamp_coordinate((y + read_f32(item + 16)) * raster->scale)) - offset_y;
            if (left <= (float)raster->bounds.left && top <= (float)raster->bounds.top && right >= (float)raster->bounds.right &&
                bottom >= (float)raster->bounds.bottom)
                found = index;
        }
        at += size;
    }
    return found;
}

int raster_draw(const RasterTarget *target, const RasterView *view, const RasterPlatform *platform, const char *list, size_t length,
                Arena *frame, RasterStats *stats)
{
    RasterStats ignored;
    if (!stats)
        stats = &ignored;
    memset(stats, 0, sizeof *stats);
    if (!target || !target->pixels || target->width <= 0 || target->height <= 0 || target->stride < target->width || !view || !frame) {
        stats->malformed = 1;
        return 0;
    }
    size_t pushed_before = frame->pushed_bytes;
    Raster raster;
    memset(&raster, 0, sizeof raster);
    raster.pixels = target->pixels;
    raster.stride = target->stride;
    raster.bounds.right = target->width;
    raster.bounds.bottom = target->height;
    raster.clip = raster.bounds;
    raster.scale = view->scale > 0 ? view->scale : 1;
    raster.page_offset_x = roundf(clamp_coordinate(view->scroll_x * raster.scale));
    raster.page_offset_y = roundf(clamp_coordinate(view->scroll_y * raster.scale));
    raster.offset_x = raster.page_offset_x;
    raster.offset_y = raster.page_offset_y;
    raster.frame = frame;
    raster.platform = platform;
    raster.stats = stats;
    const unsigned char *bytes = (const unsigned char *)list;
    int list_ok = bytes && length >= 16 && read_u32(bytes) == DISPLAY_LIST_MAGIC;
    uint32_t count = list_ok ? read_u32(bytes + 4) : 0;
    uint32_t covering = list_ok ? last_covering_rect(&raster, bytes, length, count) : count;
    // A covering rect hides the background and every item before it.
    int covered = covering < count;
    uint32_t first_drawn = covered ? covering : 0;
    if ((view->background >> 24) && !covered) {
        uint32_t background = premultiply(view->background);
        for (int32_t y = 0; y < target->height; y++)
            blend_span(target->pixels + (ptrdiff_t)y * target->stride, target->width, background);
    }
    if (!list_ok) {
        stats->malformed = 1;
        return 0;
    }
    size_t at = 16;
    int whole = 1;
    for (uint32_t index = 0; index < count; index++) {
        const unsigned char *item = bytes + at;
        size_t size = item_length(item, length - at);
        if (size == 0) {
            whole = 0;
            break;
        }
        uint32_t kind = read_u32(item);
        stats->items++;
        at += size;
        if (index < first_drawn) {
            // Under the covering rect: only the layer mode matters (clips and groups are back
            // to depth 0 by then, or the rect would not count as covering).
            if (kind == DISPLAY_LAYER) {
                int fixed = read_u32(item + 4) == LAYER_FIXED;
                raster.offset_x = fixed ? 0 : raster.page_offset_x;
                raster.offset_y = fixed ? 0 : raster.page_offset_y;
            } else if (kind != DISPLAY_CLIP_PUSH && kind != DISPLAY_CLIP_POP && kind != DISPLAY_OPACITY && kind != DISPLAY_OPACITY_END &&
                       kind != DISPLAY_LINK) {
                stats->culled++;
            }
            continue;
        }
        switch (kind) {
        case DISPLAY_TEXT:
            if (!raster.skip_depth)
                draw_text(&raster, read_f32(item + 4), read_f32(item + 8), read_f32(item + 12), read_u32(item + 16), read_u32(item + 20), item + 28,
                          read_u32(item + 24));
            break;
        case DISPLAY_RECT:
            if (!raster.skip_depth)
                draw_rect(&raster, read_f32(item + 4), read_f32(item + 8), read_f32(item + 12), read_f32(item + 16), read_u32(item + 20),
                          read_u32(item + 24));
            break;
        case DISPLAY_IMAGE:
            if (!raster.skip_depth)
                draw_image(&raster, read_f32(item + 4), read_f32(item + 8), read_f32(item + 12), read_f32(item + 16), read_u32(item + 20),
                           read_u32(item + 24));
            break;
        case DISPLAY_VIDEO:
            if (!raster.skip_depth)
                draw_video(&raster, (const unsigned char *)item);
            break;
        case DISPLAY_CLIP_PUSH:
            push_clip(&raster, read_f32(item + 4), read_f32(item + 8), read_f32(item + 12), read_f32(item + 16));
            break;
        case DISPLAY_CLIP_POP:
            pop_clip(&raster);
            break;
        case DISPLAY_LAYER: {
            int fixed = read_u32(item + 4) == LAYER_FIXED;
            raster.offset_x = fixed ? 0 : raster.page_offset_x;
            raster.offset_y = fixed ? 0 : raster.page_offset_y;
            break;
        }
        case DISPLAY_PATTERN:
            if (!raster.skip_depth)
                draw_pattern(&raster, item);
            break;
        case DISPLAY_PATH:
            if (!raster.skip_depth)
                draw_path(&raster, item, read_u32(item + 28));
            break;
        case DISPLAY_BORDER:
            if (!raster.skip_depth)
                draw_border(&raster, item);
            break;
        case DISPLAY_OPACITY:
            begin_group(&raster, read_u32(item + 4));
            break;
        case DISPLAY_OPACITY_END:
            end_group(&raster);
            break;
        default:  // DISPLAY_LINK: hit testing only
            break;
        }
    }
    // Groups left open by a broken or truncated list still land on the target.
    while (raster.group_depth > 0)
        end_group(&raster);
    if (!whole)
        stats->malformed = 1;
    stats->scratch_bytes = frame->pushed_bytes - pushed_before;
    return whole && !stats->out_of_memory;
}
