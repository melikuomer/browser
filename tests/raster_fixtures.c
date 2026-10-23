// Display lists of the saved site fixtures, and raster.c's pictures of them, for the pixel
// diff against the Java2D reference painter (tests/RasterReference.java, run by
// tests/raster-diff.sh). Each fixture is parsed with its saved link sheets (no scripts: the
// painters are what is compared, not the page) and laid out at the given width with font
// metrics from the test font, so drawn advances match the measured ones.
//
// Writes, per fixture, <output>/<name>-<width>.bdl (the list bytes, as the shell gets them)
// and <output>/<name>-<width>.bgra: u32 magic "BGRA", u32 width, u32 height, f32 scale, then
// width x height premultiplied 0xAARRGGBB pixels. The page is drawn from its top, at most
// <max css height> CSS px of it.
//   raster_fixtures <fixture dir> <font dir> <output dir> <width> <viewport height> <scale> <max css height> name...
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

static int write_file(const char *path, const void *bytes, size_t length)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    size_t written = fwrite(bytes, 1, length, file);
    return fclose(file) == 0 && written == length;
}

static double now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1e3 + (double)time.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    if (argc < 9) {
        fprintf(stderr, "usage: raster_fixtures <fixture dir> <font dir> <output dir> <width> <viewport height> <scale> <max css height> name...\n");
        return 2;
    }
    const char *fixtures = argv[1];
    const char *output = argv[3];
    float width = (float)atof(argv[4]);
    float viewport_height = (float)atof(argv[5]);
    float scale = (float)atof(argv[6]);
    float maximum_height = (float)atof(argv[7]);
    static TestFont font;
    if (!test_font_load(&font, argv[2])) {
        fprintf(stderr, "fonts missing in %s\n", argv[2]);
        return 2;
    }
    static FontMetrics metrics;
    test_font_metrics(&font, &metrics);
    layout_set_viewport(viewport_height, scale);
    Arena *layout_frame = arena_create(1 << 20);
    Arena *raster_frame = arena_create(1 << 20);
    int failures = 0;
    for (int argument = 8; argument < argc; argument++) {
        const char *name = argv[argument];
        char path[1024];
        snprintf(path, sizeof path, "%s/%s.html", fixtures, name);
        size_t html_length;
        char *html = read_file(path, &html_length);
        if (!html) {
            fprintf(stderr, "missing %s\n", path);
            failures++;
            continue;
        }
        Document *document = html_parse(html, html_length);
        int sheets = 0;
        for (int ordinal = 0; ordinal < 64; ordinal++) {
            snprintf(path, sizeof path, "%s/%s.%d.css", fixtures, name, ordinal);
            size_t sheet_length;
            char *sheet = read_file(path, &sheet_length);
            if (!sheet)
                continue;
            style_set_link_sheet(document, (uint32_t)ordinal, sheet, sheet_length);
            free(sheet);
            sheets++;
        }
        size_t length = 0;
        double layout_start = now_ms();
        char *list = layout_document(document, &metrics, width, layout_frame, &length);
        double layout_ms = now_ms() - layout_start;
        if (!list) {
            fprintf(stderr, "%s: no display list\n", name);
            failures++;
            document_destroy(document);
            free(html);
            continue;
        }
        snprintf(path, sizeof path, "%s/%s-%d.bdl", output, name, (int)width);
        if (!write_file(path, list, length)) {
            fprintf(stderr, "cannot write %s\n", path);
            return 2;
        }
        float content_height;
        memcpy(&content_height, list + 12, sizeof content_height);
        float shown = content_height > viewport_height ? content_height : viewport_height;
        if (shown > maximum_height)
            shown = maximum_height;
        RasterTarget target;
        target.width = (int32_t)(width * scale + 0.5f);
        target.height = (int32_t)(shown * scale + 0.5f);
        target.stride = target.width;
        size_t pixel_count = (size_t)target.width * (size_t)target.height;
        uint32_t *pixels = malloc(16 + pixel_count * 4);
        target.pixels = (uint32_t *)((char *)pixels + 16);
        RasterView view = { scale, 0, 0, 0xFFFFFFFFu };
        RasterPlatform platform = { test_font_glyph, NULL, &font, NULL };
        RasterStats stats;
        arena_reset(raster_frame);
        double raster_start = now_ms();
        int whole = raster_draw(&target, &view, &platform, list, length, raster_frame, &stats);
        double raster_ms = now_ms() - raster_start;
        uint32_t header[4] = { 0x41524742u, (uint32_t)target.width, (uint32_t)target.height, 0 };
        memcpy(&header[3], &scale, sizeof scale);
        memcpy(pixels, header, sizeof header);
        snprintf(path, sizeof path, "%s/%s-%d.bgra", output, name, (int)width);
        if (!write_file(path, pixels, 16 + pixel_count * 4)) {
            fprintf(stderr, "cannot write %s\n", path);
            return 2;
        }
        uint32_t count;
        memcpy(&count, list + 4, sizeof count);
        printf("%-17s width %4d sheets %2d | list %8zu B, %6u items, content %5.0f px | drawn %dx%d @%gx: %s, %u culled, %u glyphs, %u paths,"
               " scratch %zu B | layout %.1f ms, raster %.1f ms (cold glyph cache)\n",
               name, (int)width, sheets, length, count, content_height, target.width, target.height, scale, whole ? "whole" : "BROKEN",
               stats.culled, stats.glyphs, stats.paths, stats.scratch_bytes, layout_ms, raster_ms);
        if (!whole)
            failures++;
        free(pixels);
        arena_reset(layout_frame);
        document_destroy(document);
        free(html);
    }
    arena_destroy(layout_frame);
    arena_destroy(raster_frame);
    test_font_free(&font);
    return failures ? 1 : 0;
}
