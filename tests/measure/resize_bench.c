// What a drag-resize costs the core (#128): one page, parsed once and kept (as the core keeps
// a tab's document), then a sweep of widths 800 -> 1600 -> 800 px in 60 steps. Each step does
// what browser_present does for a new width, timed apart: the styles at that width
// (layout_compute_styles), the display list (layout_document) and a software paint of the
// first screen (raster_draw into a width x 800 target, as the Windows skin does). The frame is
// their sum. Per site, per sweep: the median step of each part, and the mean step (a sweep's
// total / 60), since a drag feels the slow steps too.
//
// Font metrics are flat 0.5 em per glyph like style_bench.c; the glyph source paints one solid
// box per character, so text costs a paint something without a font rasterizer in the loop.
// Not the device's numbers: a lead for where the time goes, and the A/B workload.
//   resize_bench <fixture dir> <sweeps> name...
// One "RUN"-style line per site and sweep: tests/measure/resize_ab.{sh,py} read them.
// RESIZE_BENCH_HASH=1 also prints an FNV-1a hash of every step's display list, so two trees can
// be shown to draw byte-identical lists across the whole sweep.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arena.h"
#include "dom.h"
#include "layout.h"
#include "raster.h"
#include "style.h"

#define STEPS 60
#define PAINT_HEIGHT 800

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

static double now_us(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1e6 + (double)time.tv_nsec / 1e3;
}

static int compare_doubles(const void *a, const void *b)
{
    double left = *(const double *)a;
    double right = *(const double *)b;
    return (left > right) - (left < right);
}

static double median_of(double *values, int count)
{
    qsort(values, (size_t)count, sizeof *values, compare_doubles);
    return values[count / 2];
}

static double mean_of(const double *values, int count)
{
    double sum = 0;
    for (int index = 0; index < count; index++)
        sum += values[index];
    return sum / count;
}

static uint64_t list_hash(const char *bytes, size_t length)
{
    uint64_t hash = 14695981039346656037ull;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)bytes[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

static uint8_t glyph_box[16 * 16];

static int box_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph)
{
    (void)context;
    (void)text_flags;
    (void)subpixel;
    int side = size < 4 ? 4 : size > 16 ? 16 : (int)size;
    glyph->coverage = glyph_box;
    glyph->width = side / 2;
    glyph->height = side * 3 / 4;
    glyph->stride = 16;
    glyph->left = 0;
    glyph->top = -glyph->height;
    glyph->advance = size * 0.5f;
    return code_point > ' ';
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: resize_bench <fixture dir> <sweeps> name...\n");
        return 2;
    }
    const char *directory = argv[1];
    int sweeps = atoi(argv[2]);
    int print_hashes = getenv("RESIZE_BENCH_HASH") != NULL;
    memset(glyph_box, 0xFF, sizeof glyph_box);
    FontMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.5f;
        metrics.fallback_advance[face] = 0.5f;
    }
    metrics.wide_advance = 1.0f;
    layout_set_viewport(PAINT_HEIGHT, 1.0f);
    Arena *frame = arena_create(256 * 1024);
    Arena *paint_frame = arena_create(256 * 1024);
    uint32_t *pixels = malloc((size_t)1600 * PAINT_HEIGHT * 4);
    RasterPlatform platform = {box_glyph, NULL, NULL, NULL};
    RasterView view = {1.0f, 0, 0, 0xFFFFFFFFu};
    printf("(resize_bench: %d sweeps of %d steps, 800 -> 1600 -> 800 px, paint %d px tall)\n", sweeps, STEPS, PAINT_HEIGHT);
    for (int argument = 3; argument < argc; argument++) {
        const char *name = argv[argument];
        char path[1024];
        snprintf(path, sizeof path, "%s/%s.html", directory, name);
        size_t html_length;
        char *html = read_file(path, &html_length);
        if (!html) {
            fprintf(stderr, "missing %s\n", path);
            return 2;
        }
        Document *document = html_parse(html, html_length);
        for (int sheet = 0; sheet < 8; sheet++) {
            snprintf(path, sizeof path, "%s/%s.%d.css", directory, name, sheet);
            size_t length;
            char *text = read_file(path, &length);
            if (!text)
                break;
            style_set_link_sheet(document, (uint32_t)sheet, text, length);
            free(text);
        }
        // The page as first shown: styles, layout and paint at 800 px, untimed.
        size_t length = 0;
        layout_compute_styles(document, 800);
        layout_document(document, &metrics, 800, frame, &length);
        arena_reset(frame);
        for (int sweep = 0; sweep < sweeps; sweep++) {
            double style[STEPS];
            double layout[STEPS];
            double paint[STEPS];
            double total[STEPS];
            size_t list_bytes = 0;
            for (int step = 0; step < STEPS; step++) {
                // A triangle: up to 1600 at step 29, back to 800 at the last one.
                int rise = step < STEPS / 2 ? step + 1 : STEPS - step - 1;
                float width = 800.0f + 800.0f * (float)rise / (float)(STEPS / 2);
                double started = now_us();
                layout_compute_styles(document, width);
                double styled = now_us();
                const char *list = layout_document(document, &metrics, width, frame, &length);
                double laid_out = now_us();
                RasterTarget target = {pixels, (int32_t)width, PAINT_HEIGHT, (int32_t)width};
                RasterStats stats;
                if (list)
                    raster_draw(&target, &view, &platform, list, length, paint_frame, &stats);
                double painted = now_us();
                if (print_hashes && sweep == 0)
                    printf("HASH %s %d %.0f %016llx %zu\n", name, step, width, list ? (unsigned long long)list_hash(list, length) : 0ull, length);
                style[step] = styled - started;
                layout[step] = laid_out - styled;
                paint[step] = painted - laid_out;
                total[step] = painted - started;
                list_bytes = length;
                arena_reset(frame);
                arena_reset(paint_frame);
            }
            // Means first: median_of sorts its array in place.
            double style_mean = mean_of(style, STEPS);
            double layout_mean = mean_of(layout, STEPS);
            double paint_mean = mean_of(paint, STEPS);
            double total_mean = mean_of(total, STEPS);
            double style_median = median_of(style, STEPS);
            double layout_median = median_of(layout, STEPS);
            double paint_median = median_of(paint, STEPS);
            double total_median = median_of(total, STEPS);
            double total_max = total[STEPS - 1];
            printf("SWEEP %-18s %5u nodes, list %7zu B | frame median %9.1f us mean %9.1f us max %9.1f us | style median %9.1f mean %9.1f |"
                   " layout median %9.1f mean %9.1f | paint median %9.1f mean %9.1f\n",
                   name, document->node_count, list_bytes, total_median, total_mean, total_max, style_median, style_mean, layout_median, layout_mean,
                   paint_median, paint_mean);
            fflush(stdout);
        }
        document_destroy(document);
        free(html);
    }
    free(pixels);
    arena_destroy(paint_frame);
    arena_destroy(frame);
    return 0;
}
