// Style + layout cost of the first frame of a page (milestone 7), on the saved site
// fixtures. Each run parses the page fresh (untimed), hands it its saved link sheets, then
// times one layout_document at 412 px: with CSS that call computes every element's style
// first, so the number is style + layout. Median of N runs.
//
// The same file builds against the pre-CSS tree (no style.h there): it then times the old
// layout alone on the same HTML, which is the "before". Allocator calls come from
// tests/measure/alloc_count.so when preloaded; page-arena growth is read off the arena.
//
// Font metrics are a flat 0.5 em per glyph, as in measure_alloc.c: line breaking differs
// from the device, the amount of work does not much. Built against a tree with the advance
// cache (#94, src/c/zero_width.h is its marker), code points past the table go through a cache
// with a measuring function, as the core's do through the platform: one cache for the process,
// so the first run of a site fills it and the median is the hit path the core runs on.
//   style_bench <fixture dir> <runs> name...
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arena.h"
#include "dom.h"
#include "layout.h"
#if __has_include("style.h")
#include "style.h"
#define HAVE_STYLE 1
#endif
#if __has_include("zero_width.h")
#define HAVE_ADVANCE_CACHE 1
#endif

typedef struct AllocCounts {
    uint64_t malloc_calls;
    uint64_t calloc_calls;
    uint64_t realloc_calls;
    uint64_t free_calls;
    uint64_t aligned_calls;
    int64_t live_bytes;
    int64_t peak_bytes;
} AllocCounts;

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

#ifdef HAVE_ADVANCE_CACHE
// A platform's measure_advances: an 'n' and a little, varying per code point.
static void bench_measure(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances)
{
    (void)context;
    (void)face;
    for (uint32_t index = 0; index < count; index++)
        advances[index] = 0.5f + (float)(code_points[index] % 7) / 100.0f;
}
#endif

static int compare_doubles(const void *a, const void *b)
{
    double left = *(const double *)a;
    double right = *(const double *)b;
    return (left > right) - (left < right);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: style_bench <fixture dir> <runs> name...\n");
        return 2;
    }
    const char *directory = argv[1];
    int runs = atoi(argv[2]);
    void (*read_counts)(AllocCounts *) = (void (*)(AllocCounts *))dlsym(RTLD_DEFAULT, "alloc_count_read");
    FontMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.5f;
        metrics.fallback_advance[face] = 0.5f;
    }
    metrics.wide_advance = 1.0f;
#ifdef HAVE_ADVANCE_CACHE
    Arena *process = arena_create(16 * 1024);
    metrics.measured = font_advance_cache_create(process, bench_measure, NULL);
#endif
#ifdef HAVE_STYLE
    layout_set_viewport(800, 2.625f);
    printf("(tree: with CSS; runs %d; %s)\n", runs, read_counts ? "alloc_count.so loaded" : "times only");
#else
    printf("(tree: before CSS; runs %d; %s)\n", runs, read_counts ? "alloc_count.so loaded" : "times only");
#endif
    Arena *frame = arena_create(256 * 1024);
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
        char *sheets[8];
        size_t sheet_lengths[8];
        int sheet_count = 0;
        size_t sheet_bytes = 0;
        while (sheet_count < 8) {
            snprintf(path, sizeof path, "%s/%s.%d.css", directory, name, sheet_count);
            sheets[sheet_count] = read_file(path, &sheet_lengths[sheet_count]);
            if (!sheets[sheet_count])
                break;
            sheet_bytes += sheet_lengths[sheet_count];
            sheet_count++;
        }
        double *times = calloc((size_t)runs, sizeof *times);
        double *style_times = calloc((size_t)runs, sizeof *style_times);
        // Per run, the layout part alone (total minus that run's style): its median is not
        // the difference of the two medians.
        double *layout_times = calloc((size_t)runs, sizeof *layout_times);
        AllocCounts counted = { 0 };
        size_t arena_growth = 0;
        size_t list_bytes = 0;
        uint32_t nodes = 0;
        for (int run = 0; run < runs; run++) {
            Document *document = html_parse(html, html_length);
#ifdef HAVE_STYLE
            for (int sheet = 0; sheet < sheet_count; sheet++)
                style_set_link_sheet(document, (uint32_t)sheet, sheets[sheet], sheet_lengths[sheet]);
#endif
            size_t pushed_before = document->arena->pushed_bytes;
            AllocCounts start = { 0 };
            if (read_counts)
                read_counts(&start);
            struct timespec begin;
            clock_gettime(CLOCK_MONOTONIC, &begin);
#ifdef HAVE_STYLE
            // Style alone first (layout_document would compute it on the way in).
            layout_compute_styles(document, 412);
            struct timespec styled;
            clock_gettime(CLOCK_MONOTONIC, &styled);
            style_times[run] = (double)(styled.tv_sec - begin.tv_sec) * 1e6 + (double)(styled.tv_nsec - begin.tv_nsec) / 1e3;
#endif
            size_t length = 0;
            layout_document(document, &metrics, 412, frame, &length);
            struct timespec end;
            clock_gettime(CLOCK_MONOTONIC, &end);
            times[run] = (double)(end.tv_sec - begin.tv_sec) * 1e6 + (double)(end.tv_nsec - begin.tv_nsec) / 1e3;
            layout_times[run] = times[run] - style_times[run];
            if (run == 1) {
                if (read_counts) {
                    AllocCounts after;
                    read_counts(&after);
                    counted.malloc_calls = after.malloc_calls - start.malloc_calls;
                    counted.calloc_calls = after.calloc_calls - start.calloc_calls;
                    counted.realloc_calls = after.realloc_calls - start.realloc_calls;
                    counted.aligned_calls = after.aligned_calls - start.aligned_calls;
                }
                arena_growth = document->arena->pushed_bytes - pushed_before;
                list_bytes = length;
                nodes = document->node_count;
            }
            arena_reset(frame);
            document_destroy(document);
        }
        qsort(times, (size_t)runs, sizeof *times, compare_doubles);
        qsort(style_times, (size_t)runs, sizeof *style_times, compare_doubles);
        qsort(layout_times, (size_t)runs, sizeof *layout_times, compare_doubles);
        uint64_t calls = counted.malloc_calls + counted.calloc_calls + counted.realloc_calls + counted.aligned_calls;
        printf("%-14s html %7zu B, %d sheets %7zu B, %5u nodes | style+layout median %9.1f us (min %9.1f max %9.1f) | page arena +%8zu B | frame list %7zu B",
               name, html_length, sheet_count, sheet_bytes, nodes, times[runs / 2], times[0], times[runs - 1], arena_growth, list_bytes);
        if (read_counts)
            printf(" | alloc calls %llu", (unsigned long long)calls);
#ifdef HAVE_STYLE
        printf(" | of which style median %9.1f us | layout median %9.1f us", style_times[runs / 2], layout_times[runs / 2]);
#endif
        printf("\n");
        free(times);
        free(style_times);
        free(layout_times);
        for (int sheet = 0; sheet < sheet_count; sheet++)
            free(sheets[sheet]);
        free(html);
    }
    arena_destroy(frame);
    return 0;
}
