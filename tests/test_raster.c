// src/c/raster.c through its one entry point: lists built here, pixels checked. Clips and
// snapping, rounded rects and radius clamping, path fill rules and anti-aliased area,
// strokes (caps, joins), opacity groups, styled borders, the glyph and image callbacks,
// patterns, fixed layers, and lists that are broken or hostile.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "arena.h"
#include "check.h"
#include "layout.h"
#include "raster.h"
#include "style.h"

// ---- a display list writer ----

typedef struct ListWriter {
    unsigned char bytes[1 << 20];
    size_t length;
    uint32_t count;
} ListWriter;

static void put_u32(ListWriter *writer, uint32_t value)
{
    if (writer->length + 4 > sizeof writer->bytes) {
        fprintf(stderr, "test list over %zu bytes\n", sizeof writer->bytes);
        abort();
    }
    writer->bytes[writer->length++] = (unsigned char)(value & 0xFF);
    writer->bytes[writer->length++] = (unsigned char)((value >> 8) & 0xFF);
    writer->bytes[writer->length++] = (unsigned char)((value >> 16) & 0xFF);
    writer->bytes[writer->length++] = (unsigned char)((value >> 24) & 0xFF);
}

static void put_f32(ListWriter *writer, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    put_u32(writer, bits);
}

static void list_begin(ListWriter *writer)
{
    writer->length = 0;
    writer->count = 0;
    put_u32(writer, DISPLAY_LIST_MAGIC);
    put_u32(writer, 0);
    put_f32(writer, 400);
    put_f32(writer, 400);
}

// The count lives in the header; every item adds one.
static void list_item(ListWriter *writer, uint32_t kind)
{
    writer->count++;
    uint32_t count = writer->count;
    writer->bytes[4] = (unsigned char)(count & 0xFF);
    writer->bytes[5] = (unsigned char)((count >> 8) & 0xFF);
    writer->bytes[6] = (unsigned char)((count >> 16) & 0xFF);
    writer->bytes[7] = (unsigned char)((count >> 24) & 0xFF);
    put_u32(writer, kind);
}

static void list_rect(ListWriter *writer, float x, float y, float width, float height, uint32_t color, uint32_t flags)
{
    list_item(writer, DISPLAY_RECT);
    put_f32(writer, x);
    put_f32(writer, y);
    put_f32(writer, width);
    put_f32(writer, height);
    put_u32(writer, color);
    put_u32(writer, flags);
}

static void list_clip(ListWriter *writer, float x, float y, float width, float height)
{
    list_item(writer, DISPLAY_CLIP_PUSH);
    put_f32(writer, x);
    put_f32(writer, y);
    put_f32(writer, width);
    put_f32(writer, height);
}

static void list_marker(ListWriter *writer, uint32_t kind, uint32_t value)
{
    list_item(writer, kind);
    put_u32(writer, value);
}

static void list_text(ListWriter *writer, float x, float baseline, float size, uint32_t flags, uint32_t color, const char *text)
{
    list_item(writer, DISPLAY_TEXT);
    put_f32(writer, x);
    put_f32(writer, baseline);
    put_f32(writer, size);
    put_u32(writer, flags);
    put_u32(writer, color);
    size_t length = strlen(text);
    put_u32(writer, (uint32_t)length);
    memcpy(writer->bytes + writer->length, text, length);
    writer->length += length;
    while (writer->length % 4)
        writer->bytes[writer->length++] = 0;
}

static void list_image(ListWriter *writer, float x, float y, float width, float height, uint32_t index)
{
    list_item(writer, DISPLAY_IMAGE);
    put_f32(writer, x);
    put_f32(writer, y);
    put_f32(writer, width);
    put_f32(writer, height);
    put_u32(writer, index);
    put_u32(writer, 1);
}

static void list_pattern(ListWriter *writer, const float area[4], const float tile[4], uint32_t index, uint32_t repeat)
{
    list_item(writer, DISPLAY_PATTERN);
    for (int field = 0; field < 4; field++)
        put_f32(writer, area[field]);
    for (int field = 0; field < 4; field++)
        put_f32(writer, tile[field]);
    put_u32(writer, index);
    put_u32(writer, 1);
    put_u32(writer, repeat);
}

// A path item from command floats (layout.h PATH: 0 move, 1 line, 2 cubic, 3 close).
static void list_path(ListWriter *writer, float x, float y, uint32_t fill, uint32_t stroke, float stroke_width, uint32_t flags,
                      const float *floats, uint32_t float_count)
{
    list_item(writer, DISPLAY_PATH);
    put_f32(writer, x);
    put_f32(writer, y);
    put_u32(writer, fill);
    put_u32(writer, stroke);
    put_f32(writer, stroke_width);
    put_u32(writer, flags);
    put_u32(writer, float_count);
    for (uint32_t index = 0; index < float_count; index++)
        put_f32(writer, floats[index]);
}

static void list_border(ListWriter *writer, float x, float y, float width, float height, const float widths[4], const uint32_t colors[4],
                        const uint8_t styles[4], const float radii[8])
{
    list_item(writer, DISPLAY_BORDER);
    put_f32(writer, x);
    put_f32(writer, y);
    put_f32(writer, width);
    put_f32(writer, height);
    for (int side = 0; side < 4; side++)
        put_f32(writer, widths[side]);
    for (int side = 0; side < 4; side++)
        put_u32(writer, colors[side]);
    put_u32(writer, (uint32_t)styles[0] | (uint32_t)styles[1] << 8 | (uint32_t)styles[2] << 16 | (uint32_t)styles[3] << 24);
    for (int index = 0; index < 8; index++)
        put_f32(writer, radii ? radii[index] : 0);
}

// ---- a target and a frame ----

#define TARGET_SIZE 200

static uint32_t pixels[TARGET_SIZE * TARGET_SIZE];
static RasterTarget target = { pixels, TARGET_SIZE, TARGET_SIZE, TARGET_SIZE };
static Arena *frame;
static RasterStats stats;

static int draw(const ListWriter *writer, float scale, float scroll_y, const RasterPlatform *platform)
{
    RasterView view = { scale, 0, scroll_y, 0xFFFFFFFFu };
    arena_reset(frame);
    return raster_draw(&target, &view, platform, (const char *)writer->bytes, writer->length, frame, &stats);
}

static uint32_t pixel(int x, int y)
{
    return pixels[y * TARGET_SIZE + x];
}

static uint32_t channel(uint32_t value, int shift)
{
    return (value >> shift) & 0xFF;
}

// Sum over the target of how far each pixel moved from white toward the shape's colour, in
// pixels: the rasterized area of a black shape on white.
static double ink_area(void)
{
    double sum = 0;
    for (int index = 0; index < TARGET_SIZE * TARGET_SIZE; index++)
        sum += (255.0 - (double)channel(pixels[index], 8)) / 255.0;
    return sum;
}

static char detail[256];

// ---- tests ----

static void test_rects_and_snapping(void)
{
    static ListWriter writer;
    list_begin(&writer);
    list_rect(&writer, 10.2f, 10.2f, 20.6f, 9.6f, 0xFF000000u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 1 && stats.items == 1 && !stats.malformed, "rect_list_draws_whole", NULL);
    // 10.2..30.8 snaps to 10..31; 10.2..19.8 to 10..20: edges on whole px, no blended rows.
    snprintf(detail, sizeof detail, "edges %08x %08x %08x %08x inside %08x", pixel(9, 15), pixel(10, 15), pixel(30, 15), pixel(31, 15),
             pixel(20, 12));
    check(pixel(9, 15) == 0xFFFFFFFFu && pixel(10, 15) == 0xFF000000u && pixel(30, 15) == 0xFF000000u && pixel(31, 15) == 0xFFFFFFFFu &&
              pixel(15, 9) == 0xFFFFFFFFu && pixel(15, 10) == 0xFF000000u && pixel(15, 19) == 0xFF000000u && pixel(15, 20) == 0xFFFFFFFFu,
          "rect_edges_snap_to_device_px", detail);
    // At 2x the same rect lands on 20..62 x 20..40.
    check(draw(&writer, 2, 0, NULL) == 1 && pixel(19, 30) == 0xFFFFFFFFu && pixel(20, 30) == 0xFF000000u && pixel(61, 30) == 0xFF000000u &&
              pixel(62, 30) == 0xFFFFFFFFu,
          "rect_scales_then_snaps", NULL);
    // Half-transparent black over white: 255 * (1 - 128/255) = 127.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0x80000000u, RECT_FILL);
    draw(&writer, 1, 0, NULL);
    snprintf(detail, sizeof detail, "got %08x", pixel(5, 5));
    check(pixel(5, 5) == 0xFF7F7F7Fu, "rect_alpha_blends_over_white", detail);
    // Transparent colours and empty boxes draw nothing.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0x00FF0000u, RECT_FILL);
    list_rect(&writer, 20, 20, 0, 10, 0xFF000000u, RECT_FILL);
    list_rect(&writer, 30, 30, 10, -5, 0xFF000000u, RECT_FILL);
    draw(&writer, 1, 0, NULL);
    check(pixel(5, 5) == 0xFFFFFFFFu && pixel(20, 25) == 0xFFFFFFFFu && pixel(35, 28) == 0xFFFFFFFFu, "rect_transparent_or_empty_draws_nothing",
          NULL);
}

static void test_clips(void)
{
    static ListWriter writer;
    list_begin(&writer);
    list_clip(&writer, 10, 10, 50, 50);
    list_clip(&writer, 30, 0, 100, 40.4f);  // intersects to 30..60 x 10..40
    list_rect(&writer, 0, 0, 200, 200, 0xFF000000u, RECT_FILL);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    list_rect(&writer, 0, 70, 200, 10, 0xFF0000FFu, RECT_FILL);  // still inside the first clip: nothing at y 70
    list_rect(&writer, 0, 50, 200, 5, 0xFFFF0000u, RECT_FILL);   // inside the first clip: x 10..60
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);  // unbalanced: ignored
    list_rect(&writer, 0, 90, 5, 5, 0xFF00FF00u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 1, "clip_list_draws_whole", NULL);
    check(pixel(29, 20) == 0xFFFFFFFFu && pixel(30, 20) == 0xFF000000u && pixel(59, 39) == 0xFF000000u && pixel(60, 20) == 0xFFFFFFFFu &&
              pixel(40, 40) == 0xFFFFFFFFu && pixel(40, 9) == 0xFFFFFFFFu,
          "nested_clips_intersect", NULL);
    check(pixel(9, 52) == 0xFFFFFFFFu && pixel(10, 52) == 0xFFFF0000u && pixel(59, 52) == 0xFFFF0000u && pixel(60, 52) == 0xFFFFFFFFu,
          "clip_pop_restores_outer", NULL);
    check(pixel(40, 75) == 0xFFFFFFFFu, "outer_clip_still_applies", NULL);
    check(pixel(2, 92) == 0xFF00FF00u, "unbalanced_pop_ignored_then_unclipped", NULL);
    // Fully clipped items are culled before any per-pixel work.
    list_begin(&writer);
    list_clip(&writer, 0, 0, 10, 10);
    list_rect(&writer, 50, 50, 10, 10, 0xFF000000u, RECT_FILL);
    list_rect(&writer, 50, 50, 10, 10, 0xFF000000u, RECT_ROUND | 8 << 8);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    draw(&writer, 1, 0, NULL);
    check(stats.culled == 2 && pixel(55, 55) == 0xFFFFFFFFu, "clipped_items_culled", NULL);
}

// An opaque rect over the whole target, outside clips and groups, hides everything before
// it: those items are skipped (counted as culled) and the picture is the same.
static void test_covering_rect(void)
{
    static ListWriter writer;
    list_begin(&writer);
    list_rect(&writer, 5, 5, 10, 10, 0xFFFF0000u, RECT_FILL);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "hidden");
    list_rect(&writer, -10, -10, 500, 500, 0xFF0000FFu, RECT_FILL);
    list_rect(&writer, 50, 50, 10, 10, 0xFF00FF00u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 1 && stats.items == 4 && stats.culled == 2, "covering_rect_skips_what_it_hides", NULL);
    check(pixel(7, 7) == 0xFF0000FFu && pixel(55, 55) == 0xFF00FF00u && pixel(199, 199) == 0xFF0000FFu, "covering_rect_picture", NULL);
    // Inside a clip it covers only the clip: what is outside stays.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 200, 200, 0xFFFF0000u, RECT_FILL);
    list_clip(&writer, 0, 0, 10, 10);
    list_rect(&writer, 0, 0, 200, 200, 0xFF0000FFu, RECT_FILL);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    draw(&writer, 1, 0, NULL);
    check(pixel(5, 5) == 0xFF0000FFu && pixel(50, 50) == 0xFFFF0000u, "clipped_rect_does_not_cover", NULL);
    // Translucent, inside a group, or short of the target's edge: not covering either.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 200, 200, 0xFFFF0000u, RECT_FILL);
    list_rect(&writer, 0, 0, 200, 200, 0x800000FFu, RECT_FILL);
    draw(&writer, 1, 0, NULL);
    check(channel(pixel(50, 50), 16) == 127 && channel(pixel(50, 50), 0) == 128, "translucent_rect_does_not_cover", NULL);
    list_begin(&writer);
    list_rect(&writer, 0, 0, 200, 200, 0xFFFF0000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY, 128);
    list_rect(&writer, 0, 0, 200, 200, 0xFF0000FFu, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    draw(&writer, 1, 0, NULL);
    check(channel(pixel(50, 50), 16) == 127, "grouped_rect_does_not_cover", NULL);
    // A page-sized rect that scrolled partly away covers only part: at scroll 100 a rect at
    // page y 50..250 leaves rows 150..199 of the target to what came before.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 200, 400, 0xFFFF0000u, RECT_FILL);
    list_rect(&writer, 0, 50, 200, 200, 0xFF0000FFu, RECT_FILL);
    draw(&writer, 1, 100, NULL);
    check(pixel(50, 10) == 0xFF0000FFu && pixel(50, 160) == 0xFFFF0000u, "scrolled_rect_does_not_cover", NULL);
    // In a fixed layer the same rect is in viewport coordinates and covers.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 200, 400, 0xFFFF0000u, RECT_FILL);
    list_marker(&writer, DISPLAY_LAYER, LAYER_FIXED);
    list_rect(&writer, 0, 0, 200, 200, 0xFF0000FFu, RECT_FILL);
    list_marker(&writer, DISPLAY_LAYER, LAYER_SCROLLING);
    list_rect(&writer, 0, 110, 10, 10, 0xFF00FF00u, RECT_FILL);
    draw(&writer, 1, 100, NULL);
    check(stats.culled == 1 && pixel(50, 160) == 0xFF0000FFu && pixel(5, 15) == 0xFF00FF00u, "fixed_layer_rect_covers", NULL);
}

static void test_layers_and_scroll(void)
{
    static ListWriter writer;
    list_begin(&writer);
    list_rect(&writer, 0, 100, 10, 10, 0xFF000000u, RECT_FILL);  // page y 100 -> row 0 at scroll 100
    list_marker(&writer, DISPLAY_LAYER, LAYER_FIXED);
    list_rect(&writer, 20, 0, 10, 10, 0xFFFF0000u, RECT_FILL);   // viewport y 0 -> row 0 whatever the scroll
    list_marker(&writer, DISPLAY_LAYER, LAYER_SCROLLING);
    list_rect(&writer, 40, 105, 10, 10, 0xFF0000FFu, RECT_FILL); // page y 105 -> row 5
    draw(&writer, 1, 100, NULL);
    check(pixel(5, 0) == 0xFF000000u && pixel(5, 10) == 0xFFFFFFFFu, "scroll_moves_page_items", NULL);
    check(pixel(25, 0) == 0xFFFF0000u && pixel(25, 9) == 0xFFFF0000u, "fixed_layer_ignores_scroll", NULL);
    check(pixel(45, 4) == 0xFFFFFFFFu && pixel(45, 5) == 0xFF0000FFu, "scrolling_layer_resumes", NULL);
}

static void test_round_rects(void)
{
    static ListWriter writer;
    // 100 x 60 at radius 20: area w h - (4 - pi) r^2.
    list_begin(&writer);
    list_rect(&writer, 50, 50, 100, 60, 0xFF000000u, RECT_ROUND | (20 * 4) << 8);
    draw(&writer, 1, 0, NULL);
    double expected = 100.0 * 60.0 - (4.0 - 3.14159265) * 400.0;
    double area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < expected * 0.002, "round_rect_area", detail);
    check(pixel(50, 50) == 0xFFFFFFFFu && pixel(52, 52) == 0xFFFFFFFFu && pixel(100, 80) == 0xFF000000u && pixel(50, 80) == 0xFF000000u,
          "round_rect_corners_open_sides_full", NULL);
    check(stats.paths == 1, "round_rect_through_rasterizer", NULL);
    // A huge radius is clamped to half the short side: a pill 100 x 20 with r = 10.
    list_begin(&writer);
    list_rect(&writer, 50, 50, 100, 20, 0xFF000000u, RECT_ROUND | (9999u * 4) << 8);
    draw(&writer, 1, 0, NULL);
    expected = 80.0 * 20.0 + 3.14159265 * 100.0;
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < expected * 0.002, "huge_radius_clamped_to_pill", detail);
    // Radius bits 0 mean the 2 px of form controls.
    list_begin(&writer);
    list_rect(&writer, 10, 10, 20, 20, 0xFF000000u, RECT_ROUND);
    draw(&writer, 1, 0, NULL);
    expected = 400.0 - (4.0 - 3.14159265) * 4.0;
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < 0.5, "round_flag_without_radius_is_2px", detail);
    // An oval: pi a b.
    list_begin(&writer);
    list_rect(&writer, 20, 30, 80, 40, 0xFF000000u, RECT_OVAL);
    draw(&writer, 1, 0, NULL);
    expected = 3.14159265 * 40.0 * 20.0;
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < expected * 0.003 && pixel(21, 31) == 0xFFFFFFFFu && pixel(60, 50) == 0xFF000000u, "oval_area", detail);
    // Outline: a 1 px ring around the rect's edge (half outside, half inside); at 2x it is
    // 2 device px, whole pixels on a snapped rect.
    list_begin(&writer);
    list_rect(&writer, 10, 10, 30, 20, 0xFF000000u, RECT_OUTLINE);
    draw(&writer, 2, 0, NULL);
    check(pixel(18, 30) == 0xFFFFFFFFu && pixel(19, 30) == 0xFF000000u && pixel(20, 30) == 0xFF000000u && pixel(21, 30) == 0xFFFFFFFFu &&
              pixel(50, 50) == 0xFFFFFFFFu,
          "outline_straddles_edge", NULL);
    area = ink_area();
    expected = 2.0 * (62.0 * 42.0 - 58.0 * 38.0) / 2.0;
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < 1.0, "outline_area", detail);
    // A rounded outline is a ring too: its middle is untouched.
    list_begin(&writer);
    list_rect(&writer, 10, 10, 60, 40, 0xFF000000u, RECT_OUTLINE | RECT_ROUND | (8 * 4) << 8);
    draw(&writer, 1, 0, NULL);
    expected = (61.0 * 41.0 - (4 - 3.14159265) * 8.5 * 8.5) - (59.0 * 39.0 - (4 - 3.14159265) * 7.5 * 7.5);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(pixel(40, 30) == 0xFFFFFFFFu && fabs(area - expected) < 1.5, "round_outline_ring", detail);
}

static void test_paths(void)
{
    static ListWriter writer;
    // A pentagram drawn as one self-crossing contour: its middle has winding 2.
    float star[5 * 3 + 1];
    uint32_t at = 0;
    for (int point = 0; point < 5; point++) {
        float angle = -1.5707964f + (float)point * 2.0f * 2.0f * 3.14159265f / 5.0f;
        star[at++] = point == 0 ? 0.0f : 1.0f;
        star[at++] = 100.0f + 80.0f * cosf(angle);
        star[at++] = 100.0f + 80.0f * sinf(angle);
    }
    star[at++] = 3;
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, star, at);
    check(draw(&writer, 1, 0, NULL) == 1, "star_draws", NULL);
    check(pixel(100, 100) == 0xFF000000u && pixel(100, 30) == 0xFF000000u, "nonzero_fills_star_middle", NULL);
    double nonzero_area = ink_area();
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 1, star, at);
    draw(&writer, 1, 0, NULL);
    check(pixel(100, 100) == 0xFFFFFFFFu && pixel(100, 30) == 0xFF000000u, "evenodd_empties_star_middle", NULL);
    // Pentagon area (the star's middle) = nonzero - even-odd.
    double inner_radius = 80.0 * cos(2 * 3.14159265 / 5) / cos(3.14159265 / 5);
    double pentagon = 2.5 * inner_radius * inner_radius * sin(2 * 3.14159265 / 5);
    double difference = nonzero_area - ink_area();
    snprintf(detail, sizeof detail, "difference %.2f pentagon %.2f", difference, pentagon);
    check(fabs(difference - pentagon) < pentagon * 0.005, "fill_rules_differ_by_middle_area", detail);
    // A square with a square hole: wound opposite -> a hole under both rules; wound the same ->
    // non-zero fills it, even-odd does not.
    float opposite[] = { 0, 20, 20, 1, 120, 20, 1, 120, 120, 1, 20, 120, 3, 0, 50, 50, 1, 50, 90, 1, 90, 90, 1, 90, 50, 3 };
    float same[] = { 0, 20, 20, 1, 120, 20, 1, 120, 120, 1, 20, 120, 3, 0, 50, 50, 1, 90, 50, 1, 90, 90, 1, 50, 90, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, opposite, sizeof opposite / sizeof *opposite);
    draw(&writer, 1, 0, NULL);
    check(pixel(70, 70) == 0xFFFFFFFFu && pixel(30, 30) == 0xFF000000u, "nonzero_opposite_winding_hole", NULL);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, same, sizeof same / sizeof *same);
    draw(&writer, 1, 0, NULL);
    check(pixel(70, 70) == 0xFF000000u, "nonzero_same_winding_filled", NULL);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 1, same, sizeof same / sizeof *same);
    draw(&writer, 1, 0, NULL);
    check(pixel(70, 70) == 0xFFFFFFFFu && pixel(30, 30) == 0xFF000000u, "evenodd_same_winding_hole", NULL);
    // Anti-aliasing is area: an edge at x = 10.25 leaves 3/4 of column 10 covered, and a
    // slanted triangle's ink equals its area.
    float quarter[] = { 0, 10.25f, 10, 1, 50, 10, 1, 50, 50, 1, 10.25f, 50, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, quarter, sizeof quarter / sizeof *quarter);
    draw(&writer, 1, 0, NULL);
    snprintf(detail, sizeof detail, "column 10 %08x", pixel(10, 30));
    check(channel(pixel(10, 30), 0) >= 63 && channel(pixel(10, 30), 0) <= 65 && pixel(11, 30) == 0xFF000000u, "edge_coverage_is_area",
          detail);
    float triangle[] = { 0, 13.3f, 7.9f, 1, 171.4f, 61.2f, 1, 47.7f, 183.6f, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, triangle, sizeof triangle / sizeof *triangle);
    draw(&writer, 1, 0, NULL);
    double expected = 0.5 * fabs((171.4 - 13.3) * (183.6 - 7.9) - (47.7 - 13.3) * (61.2 - 7.9));
    double area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < 1.0, "slanted_triangle_area", detail);
    // A circle from four cubics (layout.c's arcs come as cubics): area pi r^2.
    const float k = 0.5522848f * 50.0f;
    float circle[] = { 0, 150, 100, 2, 150, 100 + k, 100 + k, 150, 100, 150, 2, 100 - k, 150, 50, 100 + k, 50, 100, 2, 50, 100 - k,
                       100 - k, 50, 100, 50, 2, 100 + k, 50, 150, 100 - k, 150, 100, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, circle, sizeof circle / sizeof *circle);
    draw(&writer, 1, 0, NULL);
    expected = 3.14159265 * 2500.0;
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    check(fabs(area - expected) < expected * 0.003, "cubic_circle_area", detail);
    // The origin offsets every point, and the clip cuts a path without changing what is left.
    list_begin(&writer);
    list_clip(&writer, 0, 0, 100, 200);
    list_path(&writer, 50, 0, 0xFF000000u, 0, 0, 0, quarter, sizeof quarter / sizeof *quarter);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    draw(&writer, 1, 0, NULL);
    check(channel(pixel(60, 30), 0) >= 63 && channel(pixel(60, 30), 0) <= 65 && pixel(99, 30) == 0xFF000000u && pixel(100, 30) == 0xFFFFFFFFu,
          "path_origin_and_clip", NULL);
    // A path partly left of the target keeps its coverage right of the edge.
    float off_left[] = { 0, -30, 10, 1, 20.5f, 10, 1, 20.5f, 20, 1, -30, 20, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, off_left, sizeof off_left / sizeof *off_left);
    draw(&writer, 1, 0, NULL);
    check(pixel(0, 15) == 0xFF000000u && pixel(19, 15) == 0xFF000000u && channel(pixel(20, 15), 0) >= 126 && channel(pixel(20, 15), 0) <= 129,
          "path_past_left_edge", NULL);
}

static void test_strokes(void)
{
    static ListWriter writer;
    float line[] = { 0, 20, 50, 1, 100, 50 };
    // Butt: exactly the segment, 4 px high.
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 4, 0, line, 6);
    draw(&writer, 1, 0, NULL);
    double area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f", area);
    check(fabs(area - 320.0) < 0.5 && pixel(19, 50) == 0xFFFFFFFFu && pixel(20, 48) == 0xFF000000u && pixel(99, 51) == 0xFF000000u &&
              pixel(100, 50) == 0xFFFFFFFFu && pixel(50, 47) == 0xFFFFFFFFu,
          "stroke_butt_cap", detail);
    // Square: half the width more at each end.
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 4, 2 << 1, line, 6);
    draw(&writer, 1, 0, NULL);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f", area);
    check(fabs(area - 336.0) < 0.5 && pixel(18, 50) == 0xFF000000u && pixel(101, 50) == 0xFF000000u && pixel(102, 50) == 0xFFFFFFFFu,
          "stroke_square_cap", detail);
    // Round: a half disc at each end, pi r^2 in total.
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 4, 1 << 1, line, 6);
    draw(&writer, 1, 0, NULL);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, 320.0 + 3.14159265 * 4.0);
    check(fabs(area - (320.0 + 3.14159265 * 4.0)) < 0.5, "stroke_round_cap", detail);
    // A right-angle corner: miter fills the outer square corner, bevel cuts it diagonally,
    // round leaves a quarter disc.
    float corner[] = { 0, 20, 20, 1, 100, 20, 1, 100, 100 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 0, corner, 9);
    draw(&writer, 1, 0, NULL);
    double miter = ink_area();
    check(pixel(104, 16) == 0xFF000000u, "miter_join_fills_corner", NULL);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 2 << 3, corner, 9);
    draw(&writer, 1, 0, NULL);
    double bevel = ink_area();
    check(pixel(104, 16) == 0xFFFFFFFFu, "bevel_join_cuts_corner", NULL);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 1 << 3, corner, 9);
    draw(&writer, 1, 0, NULL);
    double round_join = ink_area();
    snprintf(detail, sizeof detail, "miter %.2f round %.2f bevel %.2f", miter, round_join, bevel);
    // Corner extras over the two quads: miter 25, round 25 pi / 4, bevel 12.5.
    check(fabs(miter - bevel - 12.5) < 0.5 && fabs(round_join - bevel - (25.0 * 3.14159265 / 4 - 12.5)) < 0.6, "join_areas", detail);
    // A sharp turn past the miter limit (4) falls back to a bevel.
    float sharp[] = { 0, 20, 100, 1, 150, 90, 1, 20, 80 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 6, 0, sharp, 9);
    draw(&writer, 1, 0, NULL);
    // Mitered, the tip would reach x ~189; the bevel ends at the corner.
    check(pixel(160, 90) == 0xFFFFFFFFu && pixel(148, 90) == 0xFF000000u, "miter_limit_bevels_sharp_turn", NULL);
    // A closed square stroke: joins all round, no caps, the hole untouched.
    float square[] = { 0, 40, 40, 1, 140, 40, 1, 140, 140, 1, 40, 140, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 4, 0, square, 13);
    draw(&writer, 1, 0, NULL);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f", area);
    check(fabs(area - (104.0 * 104.0 - 96.0 * 96.0)) < 1.0 && pixel(90, 90) == 0xFFFFFFFFu && pixel(38, 38) == 0xFF000000u,
          "closed_stroke_ring", detail);
    // Overlapping pieces of one stroke never darken twice: a translucent stroke that crosses
    // itself has one alpha everywhere.
    float cross[] = { 0, 20, 100, 1, 180, 100, 1, 100, 20, 1, 100, 180 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0x80000000u, 10, 0, cross, 12);
    draw(&writer, 1, 0, NULL);
    snprintf(detail, sizeof detail, "crossing %08x arm %08x", pixel(100, 100), pixel(60, 100));
    check(pixel(100, 100) == pixel(60, 100) && pixel(60, 100) == 0xFF7F7F7Fu, "stroke_overlap_blends_once", detail);
    // Zero-length subpaths: round cap -> a dot, butt -> nothing; a bare move -> nothing.
    float dot[] = { 0, 50, 50, 1, 50, 50 };
    float bare[] = { 0, 150, 150 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 1 << 1, dot, 6);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 1 << 1, bare, 3);
    draw(&writer, 1, 0, NULL);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f", area);
    check(fabs(area - 3.14159265 * 25.0) < 0.6 && pixel(150, 150) == 0xFFFFFFFFu, "zero_length_round_cap_dot", detail);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0, 0xFF000000u, 10, 0, dot, 6);
    draw(&writer, 1, 0, NULL);
    check(ink_area() == 0, "zero_length_butt_nothing", NULL);
    // Fill and stroke on one item: fill first, stroke over it.
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF0000FFu, 0xFFFF0000u, 4, 0, square, 13);
    draw(&writer, 1, 0, NULL);
    check(pixel(90, 90) == 0xFF0000FFu && pixel(40, 90) == 0xFFFF0000u, "fill_then_stroke", NULL);
}

static void test_opacity(void)
{
    static ListWriter writer;
    // Two overlapping opaque red rects in one 50 % group: the overlap is no darker than the
    // rest (the group is composited once).
    list_begin(&writer);
    list_marker(&writer, DISPLAY_OPACITY, 128);
    list_rect(&writer, 10, 10, 50, 50, 0xFFFF0000u, RECT_FILL);
    list_rect(&writer, 30, 30, 50, 50, 0xFFFF0000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    check(draw(&writer, 1, 0, NULL) == 1, "opacity_list_draws_whole", NULL);
    snprintf(detail, sizeof detail, "single %08x overlap %08x", pixel(15, 15), pixel(40, 40));
    check(pixel(15, 15) == pixel(40, 40) && pixel(40, 40) == 0xFFFF7F7Fu && pixel(5, 5) == 0xFFFFFFFFu, "opacity_group_composites_once",
          detail);
    // Nested: 50 % of 50 % = 25 %.
    list_begin(&writer);
    list_marker(&writer, DISPLAY_OPACITY, 128);
    list_marker(&writer, DISPLAY_OPACITY, 128);
    list_rect(&writer, 10, 10, 50, 50, 0xFF000000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    draw(&writer, 1, 0, NULL);
    snprintf(detail, sizeof detail, "got %08x", pixel(20, 20));
    check(channel(pixel(20, 20), 0) >= 190 && channel(pixel(20, 20), 0) <= 192, "nested_groups_multiply", detail);
    // Alpha 0 skips everything inside (nested groups too); 255 is a pass-through.
    list_begin(&writer);
    list_marker(&writer, DISPLAY_OPACITY, 0);
    list_rect(&writer, 10, 10, 50, 50, 0xFF000000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY, 200);
    list_rect(&writer, 10, 10, 50, 50, 0xFF000000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    list_marker(&writer, DISPLAY_OPACITY, 255);
    list_rect(&writer, 100, 100, 10, 10, 0xFF000000u, RECT_FILL);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    draw(&writer, 1, 0, NULL);
    check(pixel(20, 20) == 0xFFFFFFFFu && pixel(105, 105) == 0xFF000000u, "opacity_zero_skips_full_passes", NULL);
    // A group under a clip only covers the clip; one left open at the end still lands.
    list_begin(&writer);
    list_clip(&writer, 0, 0, 100, 100);
    list_marker(&writer, DISPLAY_OPACITY, 128);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    list_rect(&writer, 50, 50, 100, 100, 0xFF000000u, RECT_FILL);
    draw(&writer, 1, 0, NULL);
    check(pixel(60, 60) == 0xFF7F7F7Fu && pixel(120, 120) == 0xFFFFFFFFu, "open_group_composited_within_its_clip", NULL);
    // An unbalanced end is ignored.
    list_begin(&writer);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 1 && pixel(5, 5) == 0xFF000000u, "unbalanced_group_end_ignored", NULL);
}

static void test_borders(void)
{
    static ListWriter writer;
    const float widths[4] = { 4, 4, 4, 4 };
    const uint32_t black[4] = { 0xFF000000u, 0xFF000000u, 0xFF000000u, 0xFF000000u };
    const uint8_t solid[4] = { BORDER_SOLID, BORDER_SOLID, BORDER_SOLID, BORDER_SOLID };
    list_begin(&writer);
    list_border(&writer, 20, 20, 100, 60, widths, black, solid, NULL);
    check(draw(&writer, 1, 0, NULL) == 1, "border_list_draws_whole", NULL);
    double area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f", area);
    check(fabs(area - (100.0 * 60.0 - 92.0 * 52.0)) < 0.5 && pixel(70, 50) == 0xFFFFFFFFu && pixel(20, 20) == 0xFF000000u &&
              pixel(23, 50) == 0xFF000000u && pixel(24, 50) == 0xFFFFFFFFu,
          "solid_border_ring", detail);
    // Side colours meet on the corner diagonal.
    const uint32_t colors[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFF000000u };
    list_begin(&writer);
    list_border(&writer, 20, 20, 100, 60, widths, colors, solid, NULL);
    draw(&writer, 1, 0, NULL);
    check(pixel(70, 21) == 0xFFFF0000u && pixel(118, 50) == 0xFF00FF00u && pixel(70, 78) == 0xFF0000FFu && pixel(21, 50) == 0xFF000000u,
          "border_side_colours", NULL);
    check(pixel(23, 21) == 0xFFFF0000u && pixel(21, 23) == 0xFF000000u, "border_corner_diagonal", NULL);
    // Different widths: the top 10, the rest 2.
    const float uneven[4] = { 10, 2, 2, 2 };
    list_begin(&writer);
    list_border(&writer, 20, 20, 100, 60, uneven, black, solid, NULL);
    draw(&writer, 1, 0, NULL);
    check(pixel(70, 29) == 0xFF000000u && pixel(70, 30) == 0xFFFFFFFFu && pixel(21, 50) == 0xFF000000u && pixel(22, 50) == 0xFFFFFFFFu,
          "border_side_widths", NULL);
    // Rounded: the outer corner opens, the inner corner follows radius - width.
    const float radii[8] = { 20, 20, 20, 20, 20, 20, 20, 20 };
    list_begin(&writer);
    list_border(&writer, 20, 20, 100, 60, widths, black, solid, radii);
    draw(&writer, 1, 0, NULL);
    double expected = (100.0 * 60.0 - (4 - 3.14159265) * 400.0) - (92.0 * 52.0 - (4 - 3.14159265) * 256.0);
    area = ink_area();
    snprintf(detail, sizeof detail, "area %.2f expected %.2f", area, expected);
    // (21, 21) is outside the outer curve; (26, 26) inside the inner box's square corner but
    // outside the inner curve (radius 16 about (40, 40)), so ring; (29, 29) inside both.
    check(pixel(21, 21) == 0xFFFFFFFFu && pixel(26, 26) == 0xFF000000u && pixel(29, 29) == 0xFFFFFFFFu && fabs(area - expected) < 1.0,
          "rounded_border_ring", detail);
    // Dashed: on and off along the top, a dash at both ends.
    const uint8_t dashed[4] = { BORDER_DASHED, BORDER_DASHED, BORDER_DASHED, BORDER_DASHED };
    list_begin(&writer);
    list_border(&writer, 20, 20, 160, 60, widths, black, dashed, NULL);
    draw(&writer, 1, 0, NULL);
    int on = 0;
    int off = 0;
    for (int x = 24; x < 176; x++) {
        if (pixel(x, 21) == 0xFF000000u)
            on++;
        else if (pixel(x, 21) == 0xFFFFFFFFu)
            off++;
    }
    snprintf(detail, sizeof detail, "on %d off %d ends %08x %08x", on, off, pixel(30, 21), pixel(170, 21));
    check(on > 40 && off > 40 && pixel(30, 21) == 0xFF000000u && pixel(170, 21) == 0xFF000000u, "dashed_border", detail);
    // Dotted: round dots, so the top row has gaps and the middle of a dot is full.
    const uint8_t dotted[4] = { BORDER_DOTTED, BORDER_DOTTED, BORDER_DOTTED, BORDER_DOTTED };
    const float thick[4] = { 10, 10, 10, 10 };
    list_begin(&writer);
    list_border(&writer, 20, 20, 160, 60, thick, black, dotted, NULL);
    draw(&writer, 1, 0, NULL);
    area = ink_area();
    double ring = 160.0 * 60.0 - 140.0 * 40.0;
    snprintf(detail, sizeof detail, "area %.2f of ring %.2f, first dot %08x", area, ring, pixel(25, 25));
    check(pixel(25, 25) == 0xFF000000u && area < ring * 0.6 && area > ring * 0.25, "dotted_border", detail);
    // Double: two lines a third of the width, the middle third empty.
    const uint8_t double_style[4] = { BORDER_DOUBLE, BORDER_DOUBLE, BORDER_DOUBLE, BORDER_DOUBLE };
    const float nine[4] = { 9, 9, 9, 9 };
    list_begin(&writer);
    list_border(&writer, 20, 20, 160, 60, nine, black, double_style, NULL);
    draw(&writer, 1, 0, NULL);
    check(pixel(100, 22) == 0xFF000000u && pixel(100, 24) == 0xFFFFFFFFu && pixel(100, 27) == 0xFF000000u && pixel(100, 29) == 0xFFFFFFFFu,
          "double_border", NULL);
    // inset: top and left darker than bottom and right; none: nothing.
    const uint8_t inset[4] = { BORDER_INSET, BORDER_INSET, BORDER_INSET, BORDER_INSET };
    const uint32_t grey[4] = { 0xFF909090u, 0xFF909090u, 0xFF909090u, 0xFF909090u };
    list_begin(&writer);
    list_border(&writer, 20, 20, 160, 60, widths, grey, inset, NULL);
    draw(&writer, 1, 0, NULL);
    check(channel(pixel(100, 21), 0) < channel(pixel(100, 78), 0) && channel(pixel(21, 50), 0) < channel(pixel(178, 50), 0),
          "inset_border_shades", NULL);
    const uint8_t none[4] = { BORDER_NONE, BORDER_HIDDEN, BORDER_NONE, BORDER_NONE };
    list_begin(&writer);
    list_border(&writer, 20, 20, 160, 60, widths, black, none, NULL);
    draw(&writer, 1, 0, NULL);
    check(ink_area() == 0, "border_none_draws_nothing", NULL);
}

// ---- the glyph callback: a solid box per glyph, so placement can be checked exactly ----

static uint8_t box_mask[5 * 3];
static uint32_t glyph_calls;
static uint32_t last_code_point;
static float last_size;
static float subpixels[64];

static int box_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph)
{
    (void)context;
    (void)text_flags;
    if (glyph_calls < 64)
        subpixels[glyph_calls] = subpixel;
    glyph_calls++;
    last_code_point = code_point;
    last_size = size;
    glyph->advance = 4.25f;
    if (code_point == ' ')
        return 0;
    glyph->coverage = box_mask;
    glyph->width = 3;
    glyph->height = 5;
    glyph->stride = 3;
    glyph->left = 0;
    glyph->top = -5;
    return 1;
}

static void test_text(void)
{
    memset(box_mask, 255, sizeof box_mask);
    box_mask[0] = 128;  // the top-left of each glyph half covered
    RasterPlatform platform = { box_glyph, NULL, NULL, NULL };
    static ListWriter writer;
    list_begin(&writer);
    list_text(&writer, 10, 30.3f, 12, 0, 0xFF000000u, "ab c");
    glyph_calls = 0;
    check(draw(&writer, 1, 0, &platform) == 1, "text_list_draws_whole", NULL);
    check(glyph_calls == 4 && stats.glyphs == 3 && last_size == 12, "glyph_per_code_point", NULL);
    // Baseline 30.3 snaps to 30: the box covers rows 25..29; pens at 10, 14.25, 18.5, 22.75.
    snprintf(detail, sizeof detail, "%08x %08x %08x %08x", pixel(10, 25), pixel(11, 29), pixel(11, 30), pixel(11, 24));
    check(pixel(11, 25) == 0xFF000000u && pixel(11, 29) == 0xFF000000u && pixel(11, 30) == 0xFFFFFFFFu && pixel(11, 24) == 0xFFFFFFFFu,
          "glyph_on_snapped_baseline", detail);
    check(channel(pixel(10, 25), 0) == 127, "glyph_mask_coverage_blends", NULL);
    // The mask lands on the pen's whole pixel (shifting by the subpixel is the platform's
    // job, inside the mask): 10..12, 14..16, then 22..24 after the space.
    check(pixel(12, 27) == 0xFF000000u && pixel(13, 27) == 0xFFFFFFFFu && pixel(14, 27) == 0xFF000000u && pixel(17, 27) == 0xFFFFFFFFu &&
              pixel(22, 27) == 0xFF000000u && pixel(21, 27) == 0xFFFFFFFFu,
          "glyphs_advance", NULL);
    check(subpixels[0] == 0 && subpixels[1] == 0.25f && subpixels[2] == 0.5f && subpixels[3] == 0.75f, "subpixel_quarters", NULL);
    // UTF-8: two-byte, three-byte, four-byte, then a stray continuation byte.
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "\xc3\xa9");
    draw(&writer, 1, 0, &platform);
    check(last_code_point == 0xE9, "utf8_two_bytes", NULL);
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "\xe2\x82\xac");
    draw(&writer, 1, 0, &platform);
    check(last_code_point == 0x20AC, "utf8_three_bytes", NULL);
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "\xf0\x9f\x98\x80");
    draw(&writer, 1, 0, &platform);
    check(last_code_point == 0x1F600, "utf8_four_bytes", NULL);
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "\x80");
    draw(&writer, 1, 0, &platform);
    check(last_code_point == 0xFFFD, "utf8_malformed_replaced", NULL);
    // Underline: 1 px at baseline + 2, as wide as the advances (4 x 4.25 = 17).
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, TEXT_UNDERLINE, 0xFF000000u, "abcd");
    draw(&writer, 1, 0, &platform);
    check(pixel(20, 32) == 0xFF000000u && pixel(20, 31) == 0xFFFFFFFFu && pixel(20, 33) == 0xFFFFFFFFu && pixel(26, 32) == 0xFF000000u &&
              channel(pixel(27, 32), 0) > 0 && pixel(28, 32) == 0xFFFFFFFFu,
          "underline", NULL);
    // At 2x the size passed is in device px and the box lands at 2x.
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "a");
    draw(&writer, 2, 0, &platform);
    check(last_size == 24 && pixel(21, 59) == 0xFF000000u, "text_scaled", NULL);
    // Clipped and culled.
    list_begin(&writer);
    list_clip(&writer, 0, 0, 12, 100);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "abcdefgh");
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    list_text(&writer, 10, 300, 12, 0, 0xFF000000u, "below");
    glyph_calls = 0;
    draw(&writer, 1, 0, &platform);
    check(pixel(11, 27) == 0xFF000000u && pixel(12, 27) == 0xFFFFFFFFu && glyph_calls <= 2 && stats.culled == 1, "text_clipped_and_culled",
          NULL);
    // No glyph callback: text is skipped, the rest still draws.
    list_begin(&writer);
    list_text(&writer, 10, 30, 12, 0, 0xFF000000u, "abc");
    list_rect(&writer, 50, 50, 10, 10, 0xFF000000u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 1 && pixel(11, 27) == 0xFFFFFFFFu && pixel(55, 55) == 0xFF000000u, "no_glyph_callback", NULL);
}

// ---- the image callback ----

static uint8_t image_bytes[4 * 4 * 4];

static int test_image_source(void *context, uint32_t index, uint32_t generation, RasterImage *image)
{
    (void)context;
    (void)generation;
    if (index != 7)
        return 0;
    image->pixels = image_bytes;
    image->width = 2;
    image->height = 2;
    image->stride = 8;
    return 1;
}

static void set_image_pixel(int x, int y, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    uint8_t *pixel = image_bytes + y * 8 + x * 4;
    pixel[0] = red;
    pixel[1] = green;
    pixel[2] = blue;
    pixel[3] = alpha;
}

static void test_images(void)
{
    // A 2x2 image: red, green / blue, half-transparent black (premultiplied: 0, 0, 0, 128).
    set_image_pixel(0, 0, 255, 0, 0, 255);
    set_image_pixel(1, 0, 0, 255, 0, 255);
    set_image_pixel(0, 1, 0, 0, 255, 255);
    set_image_pixel(1, 1, 0, 0, 0, 128);
    RasterPlatform platform = { NULL, test_image_source, NULL, NULL };
    static ListWriter writer;
    list_begin(&writer);
    list_image(&writer, 10, 10, 40, 40, 7);
    list_image(&writer, 100, 10, 40, 40, 8);  // no pixels: the placeholder
    check(draw(&writer, 1, 0, &platform) == 1, "image_list_draws_whole", NULL);
    snprintf(detail, sizeof detail, "%08x %08x %08x %08x", pixel(10, 10), pixel(49, 10), pixel(10, 49), pixel(49, 49));
    check(pixel(10, 10) == 0xFFFF0000u && pixel(49, 10) == 0xFF00FF00u && pixel(10, 49) == 0xFF0000FFu && pixel(49, 49) == 0xFF7F7F7Fu,
          "image_corners_keep_source_pixels", detail);
    // Halfway between red and green along the top: a bilinear blend, not a hard edge.
    uint32_t middle = pixel(30, 10);
    snprintf(detail, sizeof detail, "%08x", middle);
    check(channel(middle, 16) > 60 && channel(middle, 8) > 60 && pixel(9, 10) == 0xFFFFFFFFu && pixel(50, 10) == 0xFFFFFFFFu,
          "image_filtered_and_bounded", detail);
    check(pixel(120, 30) == 0xFFF1F3F4u, "missing_image_placeholder", NULL);
    // No image callback at all: the placeholder too.
    list_begin(&writer);
    list_image(&writer, 10, 10, 40, 40, 7);
    draw(&writer, 1, 0, NULL);
    check(pixel(30, 30) == 0xFFF1F3F4u, "no_image_callback_placeholder", NULL);
}

// ---- the video callback (#89) ----

static uint8_t video_bytes[4 * 2 * 1];

static int test_video_source(void *context, uint32_t surface, RasterImage *image)
{
    (void)context;
    if (surface != 3)
        return 0;
    image->pixels = video_bytes;
    image->width = 2;
    image->height = 1;
    image->stride = 8;
    return 1;
}

static void list_video(ListWriter *writer, float x, float y, float width, float height, uint32_t surface, uint32_t natural_width,
                       uint32_t natural_height)
{
    list_item(writer, 13);
    put_f32(writer, x);
    put_f32(writer, y);
    put_f32(writer, width);
    put_f32(writer, height);
    put_u32(writer, surface);
    put_u32(writer, natural_width);
    put_u32(writer, natural_height);
    put_u32(writer, 0);
}

static void test_video(void)
{
    // A 2x1 frame, BGRA in memory: pure red then pure blue.
    static const uint8_t frame_pixels[8] = {0, 0, 255, 255, 255, 0, 0, 255};
    memcpy(video_bytes, frame_pixels, sizeof frame_pixels);
    RasterPlatform platform = { NULL, NULL, NULL, test_video_source };
    static ListWriter writer;
    list_begin(&writer);
    // A 100x100 box for a 2:1 video: letterboxed to 100x50 in the middle, black above and below.
    list_video(&writer, 10, 10, 100, 100, 3, 2, 1);
    list_video(&writer, 120, 10, 40, 40, 9, 0, 0);  // a surface with no frame: black
    check(draw(&writer, 1, 0, &platform) == 1, "video_list_draws_whole", NULL);
    snprintf(detail, sizeof detail, "%08x %08x %08x %08x %08x", pixel(15, 15), pixel(15, 60), pixel(105, 60), pixel(15, 105), pixel(140, 30));
    check(pixel(15, 15) == 0xFF000000u && pixel(15, 105) == 0xFF000000u && pixel(15, 60) == 0xFFFF0000u && pixel(105, 60) == 0xFF0000FFu &&
              pixel(140, 30) == 0xFF000000u,
          "video_letterboxed_bgra_on_black", detail);
    list_begin(&writer);
    list_video(&writer, 10, 10, 50, 50, 3, 2, 1);
    draw(&writer, 1, 0, NULL);
    check(pixel(30, 30) == 0xFF000000u, "no_video_callback_black", NULL);
}

static void test_patterns(void)
{
    // A 2x2 checker: black, white / white, black.
    set_image_pixel(0, 0, 0, 0, 0, 255);
    set_image_pixel(1, 0, 255, 255, 255, 255);
    set_image_pixel(0, 1, 255, 255, 255, 255);
    set_image_pixel(1, 1, 0, 0, 0, 255);
    RasterPlatform platform = { NULL, test_image_source, NULL, NULL };
    static ListWriter writer;
    const float area[4] = { 10, 10, 40, 20 };
    const float tile[4] = { 11, 10, 2, 2 };
    list_begin(&writer);
    list_pattern(&writer, area, tile, 7, 3);
    check(draw(&writer, 1, 0, &platform) == 1, "pattern_list_draws_whole", NULL);
    // Tile grid from x 11: pixel 11 is the tile's column 0, pixel 10 its column 1 (wrapped).
    check(pixel(11, 10) == 0xFF000000u && pixel(12, 10) == 0xFFFFFFFFu && pixel(10, 10) == 0xFFFFFFFFu && pixel(11, 11) == 0xFFFFFFFFu &&
              pixel(48, 29) == 0xFF000000u && pixel(49, 29) == 0xFFFFFFFFu && pixel(50, 28) == 0xFFFFFFFFu && pixel(13, 30) == 0xFFFFFFFFu,
          "pattern_repeats_from_tile_origin", NULL);
    // repeat-x only: just the tile's row band.
    list_begin(&writer);
    list_pattern(&writer, area, tile, 7, 1);
    draw(&writer, 1, 0, &platform);
    check(pixel(11, 10) == 0xFF000000u && pixel(12, 11) == 0xFF000000u && pixel(11, 12) == 0xFFFFFFFFu && pixel(13, 12) == 0xFFFFFFFFu,
          "pattern_repeat_x_only", NULL);
    // No repeat: one tile.
    list_begin(&writer);
    list_pattern(&writer, area, tile, 7, 0);
    draw(&writer, 1, 0, &platform);
    check(pixel(11, 10) == 0xFF000000u && pixel(12, 11) == 0xFF000000u && pixel(13, 10) == 0xFFFFFFFFu && pixel(14, 11) == 0xFFFFFFFFu,
          "pattern_no_repeat_one_tile", NULL);
    // A scaled tile (2x2 image over 8x8 px) goes through the filtered path. Bilinear with
    // repeat blends across the tile's edge into the next tile (as Skia's REPEAT shader does),
    // so quadrants are mostly, not purely, their source colour.
    const float big_tile[4] = { 10, 10, 8, 8 };
    list_begin(&writer);
    list_pattern(&writer, area, big_tile, 7, 3);
    draw(&writer, 1, 0, &platform);
    snprintf(detail, sizeof detail, "%08x %08x %08x", pixel(11, 11), pixel(16, 11), pixel(19, 19));
    check(channel(pixel(11, 11), 0) < 64 && channel(pixel(16, 11), 0) > 190 && channel(pixel(20, 20), 0) < 64, "pattern_scaled_tile", detail);
    // Without pixels a pattern draws nothing (the colour under it shows).
    list_begin(&writer);
    list_pattern(&writer, area, tile, 8, 3);
    draw(&writer, 1, 0, &platform);
    check(ink_area() == 0, "pattern_without_pixels_draws_nothing", NULL);
}

static void test_malformed(void)
{
    static ListWriter writer;
    // Bad magic and short lists draw nothing and say so; the background is still painted.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    writer.bytes[0] ^= 1;
    check(draw(&writer, 1, 0, NULL) == 0 && stats.malformed && pixel(5, 5) == 0xFFFFFFFFu, "bad_magic_rejected", NULL);
    check(raster_draw(&target, &(RasterView){ 1, 0, 0, 0 }, NULL, (const char *)writer.bytes, 8, frame, &stats) == 0 && stats.malformed,
          "short_header_rejected", NULL);
    // A truncated item: what came before it is drawn.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    list_rect(&writer, 20, 0, 10, 10, 0xFF000000u, RECT_FILL);
    writer.length -= 4;
    check(draw(&writer, 1, 0, NULL) == 0 && stats.malformed && stats.items == 1 && pixel(5, 5) == 0xFF000000u && pixel(25, 5) == 0xFFFFFFFFu,
          "truncated_item_stops_after_good_ones", NULL);
    // An unknown kind stops the list; a count past the end too.
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    list_marker(&writer, 99, 0);
    list_rect(&writer, 20, 0, 10, 10, 0xFF000000u, RECT_FILL);
    check(draw(&writer, 1, 0, NULL) == 0 && stats.items == 1 && pixel(25, 5) == 0xFFFFFFFFu, "unknown_kind_stops", NULL);
    list_begin(&writer);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    writer.bytes[4] = 5;
    check(draw(&writer, 1, 0, NULL) == 0 && stats.items == 1 && pixel(5, 5) == 0xFF000000u, "count_past_end_stops", NULL);
    // Path data that lies: a bad command, a float count past the end, a missing point.
    float bad_command[] = { 0, 10, 10, 7, 20, 20 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, bad_command, 6);
    check(draw(&writer, 1, 0, NULL) == 0 && stats.malformed, "path_bad_command_rejected", NULL);
    float missing_point[] = { 0, 10, 10, 2, 20, 20 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, missing_point, 6);
    check(draw(&writer, 1, 0, NULL) == 0 && stats.malformed, "path_missing_point_rejected", NULL);
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, missing_point, 3);
    writer.bytes[writer.length - 16] = 0xFF;  // the float count's low byte
    check(draw(&writer, 1, 0, NULL) == 0 && stats.malformed, "path_count_past_end_rejected", NULL);
    // NaN, infinity and huge coordinates draw what they can and never crash.
    float nan_value = nanf("");
    float infinite = INFINITY;
    float hostile[] = { 0, nan_value, 10, 1, 1e30f, 1e30f, 1, -infinite, 50, 3 };
    list_begin(&writer);
    list_rect(&writer, nan_value, 0, 10, 10, 0xFF000000u, RECT_FILL);
    list_rect(&writer, 0, 0, infinite, infinite, 0xFF000000u, RECT_ROUND | 4 << 8);
    list_rect(&writer, -1e30f, -1e30f, 2e30f, 2e30f, 0xFF00FF00u, RECT_OUTLINE);
    list_path(&writer, 0, 0, 0xFF000000u, 0xFF000000u, 1e30f, 0, hostile, sizeof hostile / sizeof *hostile);
    list_clip(&writer, nan_value, nan_value, 10, 10);
    list_rect(&writer, 0, 0, 10, 10, 0xFF0000FFu, RECT_FILL);
    list_marker(&writer, DISPLAY_CLIP_POP, 0);
    list_text(&writer, nan_value, infinite, 1e30f, 0, 0xFF000000u, "x");
    RasterPlatform platform = { box_glyph, test_image_source, NULL, NULL };
    check(draw(&writer, 1, 0, &platform) == 1 && stats.items == writer.count, "hostile_numbers_survive", NULL);
    // Opacity markers inside a clipped-away region and a group deeper than any page needs.
    list_begin(&writer);
    for (int depth = 0; depth < 300; depth++)
        list_marker(&writer, DISPLAY_OPACITY, 200);
    list_rect(&writer, 0, 0, 10, 10, 0xFF000000u, RECT_FILL);
    for (int depth = 0; depth < 300; depth++)
        list_marker(&writer, DISPLAY_OPACITY_END, 0);
    check(draw(&writer, 1, 0, NULL) == 1 && pixel(5, 5) != 0xFFFFFFFFu, "deep_opacity_nesting", NULL);
}

// Draws writer's list in a child process: a crash or a sanitizer abort there is a failed
// check here, not a dead suite. Returns the child's exit status (0: drew and exited).
static int draw_in_child(const ListWriter *writer)
{
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        draw(writer, 1, 0, NULL);
        _exit(stats.malformed ? 3 : 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

// Non-finite and extreme path coordinates (bug hunt m17 note N1: layout.c's svg_number turns
// 1e39 into inf and scale(1e30) multiplies past it; the list format promises no finiteness).
static void test_extreme_paths(void)
{
    static ListWriter writer;
    float infinite = INFINITY;
    // d='M0 0L1e39 5L5 5Z' as layout writes it: an inf x.
    float with_inf[] = { 0, 0, 0, 1, infinite, 5, 1, 5, 5, 3 };
    list_begin(&writer);
    list_path(&writer, 10, 10, 0xFF000000u, 0xFF000000u, 2, 0, with_inf, sizeof with_inf / sizeof *with_inf);
    int status = draw_in_child(&writer);
    snprintf(detail, sizeof detail, "child status %d", status);
    check(status == 0, "path_with_inf_point", detail);
    // transform='scale(1e30)': every point near the float limit, NaN where inf - inf.
    float scaled[] = { 0, 1e30f, 1e30f, 1, -1e30f, 3e38f, 2, infinite, -infinite, nanf(""), 1e38f, -3e38f, 1e30f, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0xFF000000u, 1e30f, 1 << 1 | 1 << 3, scaled, sizeof scaled / sizeof *scaled);
    status = draw_in_child(&writer);
    snprintf(detail, sizeof detail, "child status %d", status);
    check(status == 0, "path_scaled_past_float_range", detail);
    // An edge whose height underflows to a denormal while its width is large: dx / dy is
    // inf, and x at the row top is 0 * inf = NaN unless the rasterizer guards it.
    float sliver[] = { 0, 0, 0, 1, 1e7f, 1e-40f, 1, 0, 10, 3 };
    list_begin(&writer);
    list_path(&writer, 0, 0, 0xFF000000u, 0, 0, 0, sliver, sizeof sliver / sizeof *sliver);
    status = draw_in_child(&writer);
    snprintf(detail, sizeof detail, "child status %d", status);
    check(status == 0, "path_denormal_height_edge", detail);
    // The same in this process: the triangle's visible part still fills (its other edges are
    // ordinary), and nothing is written outside the target.
    draw(&writer, 1, 0, NULL);
    check(pixel(0, 5) != 0xFFFFFFFFu && pixel(199, 199) == 0xFFFFFFFFu, "path_denormal_height_edge_draws", NULL);
    // Cubics wholly off screen cost no more than their chords: a shape that reaches the
    // target at one corner (so it is not culled whole) with 2000 cubics whose control points
    // are a million px above must not become 2000 x 128 points (and its stroke 7 times that).
    static float far[6 + 2000 * 7 + 1];
    uint32_t at = 0;
    far[at++] = 0;
    far[at++] = 100;
    far[at++] = 100;
    far[at++] = 1;
    far[at++] = -5000;
    far[at++] = -5000;
    for (int index = 0; index < 2000; index++) {
        far[at++] = 2;
        far[at++] = -1e6f;
        far[at++] = -1e6f;
        far[at++] = 1e6f;
        far[at++] = -1e6f - (float)index;
        far[at++] = -5000;
        far[at++] = -5000 - (float)index;
    }
    far[at++] = 3;
    static ListWriter big;
    list_begin(&big);
    list_path(&big, 0, 0, 0xFF000000u, 0xFF000000u, 2, 0, far, at);
    draw(&big, 1, 0, NULL);
    snprintf(detail, sizeof detail, "scratch %zu B, dropped %u", stats.scratch_bytes, stats.dropped);
    check(stats.scratch_bytes < 2 * 1024 * 1024 && stats.dropped == 0, "offscreen_cubics_flatten_to_chords", detail);
    // A visible shape of 9000 cubics, each needing the full 128 segments (control points
    // 5000 px out, second difference ~14900 px): 1.15 million edges, over the budget. It is
    // dropped and counted, and the arena stops near the budget instead of following the list.
    static float many[3 + 9000 * 7 + 1];
    at = 0;
    many[at++] = 0;
    many[at++] = 100;
    many[at++] = 100;
    for (int index = 0; index < 9000; index++) {
        many[at++] = 2;
        many[at++] = 5000;
        many[at++] = 100 + (float)(index % 50);
        many[at++] = -5000;
        many[at++] = 120;
        many[at++] = 100 + (float)(index % 3);
        many[at++] = 100 + (float)(index % 90);
    }
    many[at++] = 3;
    list_begin(&big);
    list_path(&big, 0, 0, 0xFF000000u, 0, 0, 0, many, at);
    list_rect(&big, 0, 0, 10, 10, 0xFF0000FFu, RECT_FILL);
    RasterView view = { 1, 0, 0, 0xFFFFFFFFu };
    Arena *large = arena_create(1 << 20);
    int whole = raster_draw(&target, &view, NULL, (const char *)big.bytes, big.length, large, &stats);
    snprintf(detail, sizeof detail, "whole %d, dropped %u, scratch %zu B", whole, stats.dropped, stats.scratch_bytes);
    check(stats.dropped == 1 && stats.scratch_bytes < (40u << 20) && pixel(5, 5) == 0xFF0000FFu, "shape_over_edge_budget_dropped", detail);
    arena_destroy(large);
}

static void test_scratch(void)
{
    // Scratch comes from the frame arena: reported, and inside the first chunk once sized.
    static ListWriter writer;
    float circle[] = { 0, 150, 100, 2, 150, 130, 130, 150, 100, 150, 2, 70, 150, 50, 130, 50, 100, 3 };
    list_begin(&writer);
    for (int index = 0; index < 50; index++)
        list_path(&writer, (float)index, 0, 0xFF000000u, 0xFF0000FFu, 3, 0, circle, sizeof circle / sizeof *circle);
    list_marker(&writer, DISPLAY_OPACITY, 100);
    list_rect(&writer, 0, 0, 100, 100, 0xFF000000u, RECT_ROUND | 40 << 8);
    list_marker(&writer, DISPLAY_OPACITY_END, 0);
    Arena *big = arena_create(1 << 20);
    RasterView view = { 1, 0, 0, 0xFFFFFFFFu };
    raster_draw(&target, &view, NULL, (const char *)writer.bytes, writer.length, big, &stats);
    size_t first = stats.scratch_bytes;
    arena_reset(big);
    raster_draw(&target, &view, NULL, (const char *)writer.bytes, writer.length, big, &stats);
    snprintf(detail, sizeof detail, "scratch %zu then %zu, chunks %u", first, stats.scratch_bytes, big->chunk_count);
    check(first > 0 && first == stats.scratch_bytes && big->chunk_count == 1 && first < 400 * 1024, "scratch_in_frame_arena", detail);
    arena_destroy(big);
}

int main(void)
{
    frame = arena_create(1 << 20);
    test_rects_and_snapping();
    test_clips();
    test_layers_and_scroll();
    test_covering_rect();
    test_round_rects();
    test_paths();
    test_strokes();
    test_opacity();
    test_borders();
    test_text();
    test_images();
    test_video();
    test_patterns();
    test_malformed();
    test_extreme_paths();
    test_scratch();
    arena_destroy(frame);
    return check_summary("raster");
}
