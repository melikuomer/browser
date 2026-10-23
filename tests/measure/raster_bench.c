// Cost of raster.c (#70): milliseconds per frame on the saved site fixtures, and nanoseconds
// per item on synthetic lists. Host only; build with -O2 (tests/measure/raster.sh).
//
// Frames: each fixture is laid out once per configuration (HTML + saved sheets, no scripts,
// test-font metrics), then raster_draw paints one viewport of it into a target of the
// configuration's device size: the top of the page (median of N, glyph cache warm; also
// with text off, to split text from the rest), and a scroll sweep (every half viewport down
// the page, up to 40 frames, the median frame of the sweep). The glyph cache is the test
// font's (tests/raster_font.h); a platform's cache costs what it costs, so glyph time is
// reported as the difference with text off.
//
// Items: lists of one kind of item, spread over a 1920 x 1080 target so none is culled;
// (time of the list - time of an empty list) / count, median of N.
//   raster_bench <fixture dir> <font dir> <runs> name...
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arena.h"
#include "dom.h"
#include "layout.h"
#include "raster.h"
#include "raster_font.h"
#include "style.h"

static double now_ns(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1e9 + (double)time.tv_nsec;
}

static int compare_doubles(const void *a, const void *b)
{
    double left = *(const double *)a;
    double right = *(const double *)b;
    return (left > right) - (left < right);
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
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    bytes[got] = 0;
    *length = got;
    return bytes;
}

static TestFont font;
static Arena *frame;

// Median, min and max of `runs` draws of list into target at view.
static void time_draws(const RasterTarget *target, const RasterView *view, const RasterPlatform *platform, const char *list, size_t length,
                       int runs, double *median, double *minimum, double *maximum, RasterStats *stats)
{
    double *times = calloc((size_t)runs, sizeof *times);
    for (int run = 0; run < runs; run++) {
        arena_reset(frame);
        double start = now_ns();
        raster_draw(target, view, platform, list, length, frame, stats);
        times[run] = now_ns() - start;
    }
    qsort(times, (size_t)runs, sizeof *times, compare_doubles);
    *median = times[runs / 2];
    *minimum = times[0];
    *maximum = times[runs - 1];
    free(times);
}

// ---- per-kind breakdown of a real frame ----

enum { SHARE_TEXT, SHARE_RECT, SHARE_ROUND, SHARE_OUTLINE, SHARE_IMAGE, SHARE_PATTERN, SHARE_PATH, SHARE_COUNT };
static const char *share_names[SHARE_COUNT] = { "text", "rect", "round/oval", "outline", "image", "pattern", "path" };

// The size of the item at bytes and the share it belongs to (-1: a marker every filtered list
// keeps: clips, layers, links). 0 when the list breaks here.
static size_t item_size(const unsigned char *bytes, size_t remaining, int *share)
{
    uint32_t kind;
    memcpy(&kind, bytes, 4);
    uint32_t value = 0;
    if (remaining >= 28)
        memcpy(&value, bytes + 24, 4);
    *share = -1;
    switch (kind) {
    case DISPLAY_TEXT:
        *share = SHARE_TEXT;
        return 28 + ((value + 3u) & ~3u);
    case DISPLAY_RECT:
        *share = (value & RECT_OUTLINE) ? SHARE_OUTLINE : (value & (RECT_ROUND | RECT_OVAL)) ? SHARE_ROUND : SHARE_RECT;
        return 28;
    case DISPLAY_LINK:
        memcpy(&value, bytes + 20, 4);
        return 24 + ((value + 3u) & ~3u);
    case DISPLAY_IMAGE:
        *share = SHARE_IMAGE;
        return 28;
    case DISPLAY_CLIP_PUSH:
        return 20;
    case DISPLAY_PATTERN:
        *share = SHARE_PATTERN;
        return 48;
    case DISPLAY_PATH:
        *share = SHARE_PATH;
        memcpy(&value, bytes + 28, 4);
        return 32 + (size_t)value * 4;
    default:
        return 8;  // CLIP_POP, LAYER, OPACITY markers
    }
}

// Times the list with only one share's items kept (markers stay, so clips and layers hold),
// minus the markers-only list: what that kind of item costs in this frame.
static void breakdown(const RasterTarget *target, const RasterView *view, const RasterPlatform *platform, const char *list, size_t length,
                      int runs)
{
    char *filtered = malloc(length);
    double base = 0;
    double costs[SHARE_COUNT];
    uint32_t counts[SHARE_COUNT];
    for (int share = -1; share < SHARE_COUNT; share++) {
        memcpy(filtered, list, 16);
        size_t written = 16;
        size_t at = 16;
        uint32_t count;
        memcpy(&count, list + 4, 4);
        uint32_t kept = 0;
        uint32_t of_share = 0;
        for (uint32_t index = 0; index < count && at < length; index++) {
            int item_share;
            size_t size = item_size((const unsigned char *)list + at, length - at, &item_share);
            if (item_share == -1 || item_share == share) {
                memcpy(filtered + written, list + at, size);
                written += size;
                kept++;
                of_share += item_share == share;
            }
            at += size;
        }
        memcpy(filtered + 4, &kept, 4);
        double median;
        double low;
        double high;
        RasterStats stats;
        time_draws(target, view, platform, filtered, written, runs, &median, &low, &high, &stats);
        if (share < 0) {
            base = median;
        } else {
            costs[share] = median - base;
            counts[share] = of_share;
        }
    }
    printf("                  by kind:");
    for (int share = 0; share < SHARE_COUNT; share++) {
        if (counts[share])
            printf(" %s %u %.3f ms;", share_names[share], counts[share], costs[share] / 1e6);
    }
    printf(" markers only %.3f ms\n", base / 1e6);
    free(filtered);
}

// ---- synthetic lists ----

typedef struct Writer {
    unsigned char *bytes;
    size_t length;
    size_t capacity;
    uint32_t count;
} Writer;

static void put_u32(Writer *writer, uint32_t value)
{
    if (writer->length + 4 > writer->capacity) {
        writer->capacity = writer->capacity ? writer->capacity * 2 : 1 << 16;
        writer->bytes = realloc(writer->bytes, writer->capacity);
    }
    memcpy(writer->bytes + writer->length, &value, 4);
    writer->length += 4;
}

static void put_f32(Writer *writer, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4);
    put_u32(writer, bits);
}

static void begin(Writer *writer)
{
    writer->length = 0;
    writer->count = 0;
    put_u32(writer, DISPLAY_LIST_MAGIC);
    put_u32(writer, 0);
    put_f32(writer, 1920);
    put_f32(writer, 1080);
}

static void item(Writer *writer, uint32_t kind)
{
    writer->count++;
    memcpy(writer->bytes + 4, &writer->count, 4);
    put_u32(writer, kind);
}

// Item i's top-left: a grid over 1920 x 1080 with cells of cell_width x cell_height.
static void place(int index, float cell_width, float cell_height, float *x, float *y)
{
    int columns = (int)(1900 / cell_width);
    int rows = (int)(1060 / cell_height);
    int slot = index % (columns * rows);
    *x = 4 + (float)(slot % columns) * cell_width + (float)(index % 7) * 0.37f;
    *y = 4 + (float)(slot / columns) * cell_height + (float)(index % 5) * 0.29f;
}

static uint8_t image_pixels[64 * 64 * 4];
static uint8_t tile_pixels[16 * 16 * 4];

static int bench_image(void *context, uint32_t index, uint32_t generation, RasterImage *image)
{
    (void)context;
    (void)generation;
    image->pixels = index == 1 ? image_pixels : tile_pixels;
    image->width = index == 1 ? 64 : 16;
    image->height = index == 1 ? 64 : 16;
    image->stride = image->width * 4;
    return 1;
}

static void add_items(Writer *writer, int kind, int count)
{
    for (int index = 0; index < count; index++) {
        float x;
        float y;
        if (kind == 0 || kind == 1) {  // rect 100 x 20, opaque / half alpha
            place(index, 110, 24, &x, &y);
            item(writer, DISPLAY_RECT);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 20);
            put_u32(writer, kind == 0 ? 0xFF336699u : 0x80336699u);
            put_u32(writer, RECT_FILL);
        } else if (kind == 2 || kind == 3) {  // rounded rect 100 x 40 r 8: fill / outline
            place(index, 110, 48, &x, &y);
            item(writer, DISPLAY_RECT);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 40);
            put_u32(writer, 0xFF336699u);
            put_u32(writer, (kind == 3 ? RECT_OUTLINE : RECT_FILL) | RECT_ROUND | (8 * 4) << 8);
        } else if (kind == 4) {  // text: 10 glyphs at 16 px
            place(index, 120, 24, &x, &y);
            item(writer, DISPLAY_TEXT);
            put_f32(writer, x);
            put_f32(writer, y + 16);
            put_f32(writer, 16);
            put_u32(writer, 0);
            put_u32(writer, 0xFF202124u);
            put_u32(writer, 12);
            const char *text = "Raster text!";
            uint32_t words[3];
            memcpy(words, text, 12);
            for (int word = 0; word < 3; word++)
                put_u32(writer, words[word]);
        } else if (kind == 5 || kind == 6) {  // a 24 px icon: circle of 4 cubics + a bar; fill / 2 px stroke
            place(index, 30, 30, &x, &y);
            const float k = 0.5522848f * 10.0f;
            float floats[] = { 0, 22, 12, 2, 22, 12 + k, 12 + k, 22, 12, 22, 2, 12 - k, 22, 2, 12 + k, 2, 12, 2, 2, 12 - k, 12 - k, 2, 12, 2,
                               2, 12 + k, 2, 22, 12 - k, 22, 12, 3, 0, 6, 11, 1, 18, 11, 1, 18, 13, 1, 6, 13, 3 };
            uint32_t float_count = sizeof floats / sizeof *floats;
            item(writer, DISPLAY_PATH);
            put_f32(writer, x);
            put_f32(writer, y);
            put_u32(writer, kind == 5 ? 0xFF24292Fu : 0);
            put_u32(writer, kind == 6 ? 0xFF24292Fu : 0);
            put_f32(writer, 2);
            put_u32(writer, kind == 5 ? 1 : 1 << 1 | 1 << 3);
            put_u32(writer, float_count);
            for (uint32_t at = 0; at < float_count; at++)
                put_f32(writer, floats[at]);
        } else if (kind == 7) {  // a 64 px image drawn at 100 x 100 (filtered)
            place(index, 104, 104, &x, &y);
            item(writer, DISPLAY_IMAGE);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 100);
            put_u32(writer, 1);
            put_u32(writer, 1);
        } else if (kind == 8) {  // a 16 px tile over 200 x 100, one to one
            place(index, 204, 104, &x, &y);
            item(writer, DISPLAY_PATTERN);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 200);
            put_f32(writer, 100);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 16);
            put_f32(writer, 16);
            put_u32(writer, 2);
            put_u32(writer, 1);
            put_u32(writer, 3);
        } else if (kind == 9) {  // border 100 x 40, 2 px solid, radius 6
            place(index, 110, 48, &x, &y);
            item(writer, DISPLAY_BORDER);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 40);
            for (int side = 0; side < 4; side++)
                put_f32(writer, 2);
            for (int side = 0; side < 4; side++)
                put_u32(writer, 0xFFD0D7DEu);
            put_u32(writer, 0x01010101u);
            for (int corner = 0; corner < 8; corner++)
                put_f32(writer, 6);
        } else if (kind == 10) {  // opacity group around one 100 x 40 rect
            place(index, 110, 48, &x, &y);
            item(writer, DISPLAY_CLIP_PUSH);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 40);
            item(writer, DISPLAY_OPACITY);
            put_u32(writer, 128);
            item(writer, DISPLAY_RECT);
            put_f32(writer, x);
            put_f32(writer, y);
            put_f32(writer, 100);
            put_f32(writer, 40);
            put_u32(writer, 0xFF336699u);
            put_u32(writer, RECT_FILL);
            item(writer, DISPLAY_OPACITY_END);
            put_u32(writer, 0);
            item(writer, DISPLAY_CLIP_POP);
            put_u32(writer, 0);
        } else if (kind == 11 || kind == 12) {  // the whole 1920 x 1080 target: opaque / half alpha
            item(writer, DISPLAY_RECT);
            put_f32(writer, 0);
            put_f32(writer, 0);
            put_f32(writer, 1920);
            put_f32(writer, 1080);
            put_u32(writer, kind == 11 ? 0xFF336699u : 0x80336699u);
            put_u32(writer, RECT_FILL);
        }
    }
}

static void bench_items(int runs)
{
    static const char *names[] = { "rect 100x20 opaque", "rect 100x20 alpha", "round rect 100x40 r8", "round outline 100x40 r8",
                                   "text 12 glyphs 16px", "svg icon 24px fill", "svg icon 24px stroke 2px", "image 64->100x100",
                                   "pattern 16px over 200x100", "border 100x40 2px r6", "opacity group 100x40", "rect 1920x1080 opaque",
                                   "rect 1920x1080 alpha" };
    static const int counts[] = { 2000, 2000, 1000, 1000, 2000, 2000, 2000, 300, 300, 1000, 1000, 1, 1 };
    for (int pixel = 0; pixel < 64 * 64; pixel++) {
        image_pixels[pixel * 4] = (uint8_t)(pixel * 7);
        image_pixels[pixel * 4 + 1] = (uint8_t)(pixel * 3);
        image_pixels[pixel * 4 + 2] = (uint8_t)pixel;
        image_pixels[pixel * 4 + 3] = 255;
    }
    for (int pixel = 0; pixel < 16 * 16; pixel++) {
        tile_pixels[pixel * 4] = (uint8_t)(pixel * 5);
        tile_pixels[pixel * 4 + 1] = (uint8_t)(pixel * 9);
        tile_pixels[pixel * 4 + 2] = 200;
        tile_pixels[pixel * 4 + 3] = 255;
    }
    RasterTarget target;
    target.width = 1920;
    target.height = 1080;
    target.stride = 1920;
    target.pixels = malloc((size_t)1920 * 1080 * 4);
    RasterView view = { 1, 0, 0, 0 };
    RasterPlatform platform = { test_font_glyph, bench_image, &font, NULL };
    Writer writer = { 0 };
    begin(&writer);
    RasterStats stats;
    double empty;
    double low;
    double high;
    time_draws(&target, &view, &platform, (const char *)writer.bytes, writer.length, runs, &empty, &low, &high, &stats);
    printf("---- per item (1920x1080 target at 1x, %d runs; ns per item = (list - empty list) / count; empty list %.0f ns)\n", runs, empty);
    for (int kind = 0; kind < 13; kind++) {
        begin(&writer);
        add_items(&writer, kind, counts[kind]);
        // Warm: glyph cache and the frame arena's first chunk.
        arena_reset(frame);
        raster_draw(&target, &view, &platform, (const char *)writer.bytes, writer.length, frame, &stats);
        double median;
        time_draws(&target, &view, &platform, (const char *)writer.bytes, writer.length, runs, &median, &low, &high, &stats);
        double per_item = (median - empty) / counts[kind];
        double per_item_low = (low - empty) / counts[kind];
        if (counts[kind] == 1)
            printf("%-28s %5d item   %10.0f ns (min %.0f, max %.0f) = %.3f ms, %.2f ns/px\n", names[kind], counts[kind], per_item, per_item_low,
                   (high - empty), per_item / 1e6, per_item / (1920.0 * 1080.0));
        else
            printf("%-28s %5d items %8.0f ns/item (min %.0f)%s\n", names[kind], counts[kind], per_item, per_item_low,
                   kind == 4 ? "  [/12 per glyph]" : "");
    }
    free(writer.bytes);
    free(target.pixels);
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: raster_bench <fixture dir> <font dir> <runs> name...\n");
        return 2;
    }
    const char *fixtures = argv[1];
    int runs = atoi(argv[3]);
    if (!test_font_load(&font, argv[2])) {
        fprintf(stderr, "fonts missing in %s\n", argv[2]);
        return 2;
    }
    static FontMetrics metrics;
    test_font_metrics(&font, &metrics);
    frame = arena_create(4 << 20);
    Arena *layout_frame = arena_create(1 << 20);
    struct {
        float width;
        float height;
        float scale;
    } configs[] = { { 412, 915, 1 }, { 412, 915, 2.625f }, { 1920, 1080, 1 } };
    printf("---- per frame: ms, median of %d (min-max); glyph cache warm; text off = no glyph callback; sweep = median frame scrolling"
           " down by half viewports\n", runs);
    for (int config = 0; config < 3; config++) {
        float width = configs[config].width;
        float height = configs[config].height;
        float scale = configs[config].scale;
        RasterTarget target;
        target.width = (int32_t)(width * scale + 0.5f);
        target.height = (int32_t)(height * scale + 0.5f);
        target.stride = target.width;
        target.pixels = malloc((size_t)target.width * (size_t)target.height * 4);
        layout_set_viewport(height, scale);
        printf("== viewport %gx%g CSS px at %gx = %dx%d device px\n", width, height, scale, target.width, target.height);
        for (int argument = 4; argument < argc; argument++) {
            const char *name = argv[argument];
            char path[1024];
            snprintf(path, sizeof path, "%s/%s.html", fixtures, name);
            size_t html_length;
            char *html = read_file(path, &html_length);
            if (!html)
                continue;
            Document *document = html_parse(html, html_length);
            for (int ordinal = 0; ordinal < 64; ordinal++) {
                snprintf(path, sizeof path, "%s/%s.%d.css", fixtures, name, ordinal);
                size_t sheet_length;
                char *sheet = read_file(path, &sheet_length);
                if (!sheet)
                    continue;
                style_set_link_sheet(document, (uint32_t)ordinal, sheet, sheet_length);
                free(sheet);
            }
            size_t length = 0;
            const char *list = layout_document(document, &metrics, width, layout_frame, &length);
            float content_height;
            memcpy(&content_height, list + 12, sizeof content_height);
            uint32_t count;
            memcpy(&count, list + 4, sizeof count);
            RasterView view = { scale, 0, 0, 0xFFFFFFFFu };
            RasterPlatform platform = { test_font_glyph, NULL, &font, NULL };
            RasterPlatform no_text = { NULL, NULL, NULL, NULL };
            RasterStats stats;
            arena_reset(frame);
            raster_draw(&target, &view, &platform, list, length, frame, &stats);
            double median;
            double low;
            double high;
            time_draws(&target, &view, &platform, list, length, runs, &median, &low, &high, &stats);
            double text_off;
            double text_low;
            double text_high;
            RasterStats text_stats;
            time_draws(&target, &view, &no_text, list, length, runs, &text_off, &text_low, &text_high, &text_stats);
            // Sweep: frames every half viewport, each drawn 3 times (min kept), median frame.
            double sweep[40];
            int frames = 0;
            for (float scroll = 0; frames < 40 && (frames == 0 || scroll + height <= content_height + height / 2); scroll += height / 2) {
                RasterView scrolled = { scale, 0, scroll, 0xFFFFFFFFu };
                double best = 1e30;
                RasterStats sweep_stats;
                for (int repeat = 0; repeat < 3; repeat++) {
                    arena_reset(frame);
                    double start = now_ns();
                    raster_draw(&target, &scrolled, &platform, list, length, frame, &sweep_stats);
                    double spent = now_ns() - start;
                    if (spent < best)
                        best = spent;
                }
                sweep[frames++] = best;
            }
            qsort(sweep, (size_t)frames, sizeof *sweep, compare_doubles);
            printf("%-17s %6u items, page %6.0f px | top frame %7.3f ms (%.3f-%.3f), text off %7.3f ms, %5u glyphs, %4u culled, %3u paths,"
                   " scratch %6zu B | sweep %2d frames median %7.3f ms, max %7.3f ms\n",
                   name, count, content_height, median / 1e6, low / 1e6, high / 1e6, text_off / 1e6, stats.glyphs, stats.culled, stats.paths,
                   stats.scratch_bytes, frames, sweep[frames / 2] / 1e6, sweep[frames - 1] / 1e6);
            breakdown(&target, &view, &platform, list, length, runs);
            arena_reset(layout_frame);
            document_destroy(document);
            free(html);
        }
        free(target.pixels);
    }
    bench_items(runs);
    printf("(glyph cache: %llu rasterized, %llu hits)\n", (unsigned long long)font.rasterized, (unsigned long long)font.hits);
    arena_destroy(frame);
    arena_destroy(layout_frame);
    test_font_free(&font);
    return 0;
}
