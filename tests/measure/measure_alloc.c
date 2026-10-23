// Loads fixture pages through the real C path, phase by phase, and reports allocator
// calls and peak bytes per phase (under tests/measure/alloc_count.so) and wall time per
// phase (median of the runs). Phases follow the lifetimes:
//   parse     page load: tokenizer + tree builder into a new Document
//   page      js_tab_navigate (new page: context, bindings) + inline scripts + load events
//   interact  demo only: 20 clicks through js_tab_dispatch_click + one timer run
//   layout    one frame: layout_document of the result
//   teardown  js_tab_navigate to the next page, which ends this page (the blank page it
//             makes is part of this phase's cost)
// External scripts are not fetched (example.com's /s.js is skipped); inline ones run.
//   measure_alloc <fixtures dir> <runs>
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "js_page.h"
#include "js_seam.h"

typedef struct AllocCounts {
    uint64_t malloc_calls;
    uint64_t calloc_calls;
    uint64_t realloc_calls;
    uint64_t free_calls;
    uint64_t aligned_calls;
    int64_t live_bytes;
    int64_t peak_bytes;
} AllocCounts;

enum { PHASE_PARSE, PHASE_PAGE, PHASE_INTERACT, PHASE_LAYOUT, PHASE_TEARDOWN, PHASE_COUNT };
static const char *const phase_names[PHASE_COUNT] = { "parse", "page", "interact", "layout", "teardown" };

static void (*read_counts)(AllocCounts *);
// The loaded page's arena footprint: reserved = chunks malloc'd, pushed = handed out.
static size_t page_reserved_after_load;
static size_t page_pushed_after_load;
static uint32_t page_chunks_after_load;
static size_t page_reserved_after_interact;
static size_t page_pushed_after_interact;
static void (*reset_peak)(void);

typedef struct PhaseResult {
    AllocCounts delta;
    int64_t peak_above_start;
    double microseconds;
} PhaseResult;

static AllocCounts phase_start;
static struct timespec phase_clock;

static void begin_phase(void)
{
    if (read_counts) {
        reset_peak();
        read_counts(&phase_start);
    }
    clock_gettime(CLOCK_MONOTONIC, &phase_clock);
}

static void end_phase(PhaseResult *result)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    result->microseconds = (double)(now.tv_sec - phase_clock.tv_sec) * 1e6 + (double)(now.tv_nsec - phase_clock.tv_nsec) / 1e3;
    if (!read_counts)
        return;
    AllocCounts end;
    read_counts(&end);
    result->delta.malloc_calls = end.malloc_calls - phase_start.malloc_calls;
    result->delta.calloc_calls = end.calloc_calls - phase_start.calloc_calls;
    result->delta.realloc_calls = end.realloc_calls - phase_start.realloc_calls;
    result->delta.free_calls = end.free_calls - phase_start.free_calls;
    result->delta.aligned_calls = end.aligned_calls - phase_start.aligned_calls;
    result->delta.live_bytes = end.live_bytes - phase_start.live_bytes;
    result->peak_above_start = end.peak_bytes - phase_start.live_bytes;
}

static char *read_file(const char *directory, const char *name, size_t *length)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", directory, name);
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

static uint32_t element_by_id(const Document *document, const char *id)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

static uint32_t get_u32(const char *bytes)
{
    const unsigned char *unsigned_bytes = (const unsigned char *)bytes;
    return (uint32_t)unsigned_bytes[0] | (uint32_t)unsigned_bytes[1] << 8 | (uint32_t)unsigned_bytes[2] << 16 | (uint32_t)unsigned_bytes[3] << 24;
}

static void load_once(JsTab *tab, const FontMetrics *metrics, Arena *frame, const char *html, size_t html_length, int interact, PhaseResult *results)
{
    begin_phase();
    Document *document = html_parse(html, html_length);
    size_t scripts_length;
    char *scripts = document_scripts(document, &scripts_length);
    end_phase(&results[PHASE_PARSE]);

    begin_phase();
    js_tab_navigate(tab, document, "https://measure.example/");
    if (scripts) {
        uint32_t count = get_u32(scripts);
        size_t position = 4;
        for (uint32_t index = 0; index < count; index++) {
            int external = scripts[position];
            uint32_t size = get_u32(scripts + position + 2);
            if (!external)
                js_tab_run_script(tab, scripts + position + 6, size, "inline");
            position += 6 + size;
        }
    }
    js_tab_dispatch_loaded(tab);
    end_phase(&results[PHASE_PAGE]);
    page_reserved_after_load = js_tab_document(tab)->arena->reserved_bytes;
    page_pushed_after_load = js_tab_document(tab)->arena->pushed_bytes;
    page_chunks_after_load = js_tab_document(tab)->arena->chunk_count;

    begin_phase();
    if (interact) {
        static const char *const taps[] = { "add", "add", "add", "add", "add", "increment", "increment", "increment", "decrement", "toggle",
                                            "toggle", "add", "add", "reset", "increment", "toggle", "add", "add", "add", "clear-done" };
        for (size_t index = 0; index < sizeof taps / sizeof taps[0]; index++)
            js_tab_dispatch_click(tab, element_by_id(js_tab_document(tab), taps[index]));
        js_tab_run_timers(tab);
    }
    end_phase(&results[PHASE_INTERACT]);
    page_reserved_after_interact = js_tab_document(tab)->arena->reserved_bytes;
    page_pushed_after_interact = js_tab_document(tab)->arena->pushed_bytes;

    begin_phase();
    size_t list_length;
    layout_document(js_tab_document(tab), metrics, 400, frame, &list_length);
    arena_reset(frame);
    end_phase(&results[PHASE_LAYOUT]);

    begin_phase();
    if (scripts)
        document_release(js_tab_document(tab), scripts);
    js_tab_navigate(tab, NULL, "about:blank");
    end_phase(&results[PHASE_TEARDOWN]);
    js_tab_clear_console(tab);
}

static int compare_doubles(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    int runs = argc > 2 ? atoi(argv[2]) : 21;
    read_counts = (void (*)(AllocCounts *))dlsym(RTLD_DEFAULT, "alloc_count_read");
    reset_peak = (void (*)(void))dlsym(RTLD_DEFAULT, "alloc_count_reset_peak");
    FontMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.5f;
        metrics.fallback_advance[face] = 0.5f;
    }
    metrics.wide_advance = 1.0f;
    printf("(counts: %s; runs: %d; time = median per phase)\n", read_counts ? "alloc_count.so loaded" : "no shim, times only", runs);

    PhaseResult setup;
    begin_phase();
    JsProcess *process = js_process_create();
    JsTab *tab = js_tab_create(process);
    end_phase(&setup);
    // The shell's frame arena: process-held, reset after every layout.
    Arena *frame = arena_create(256 * 1024);
    if (read_counts)
        printf("setup (process + tab + blank page): malloc %llu calloc %llu realloc %llu free %llu, live %lld B, %.0f us\n",
               (unsigned long long)setup.delta.malloc_calls, (unsigned long long)setup.delta.calloc_calls,
               (unsigned long long)setup.delta.realloc_calls, (unsigned long long)setup.delta.free_calls, (long long)setup.delta.live_bytes,
               setup.microseconds);

    static const char *const pages[] = { "example.com.html", "demo.html", "google-home-tr.html" };
    for (int page = 0; page < 3; page++) {
        size_t html_length;
        char *html = read_file(fixtures, pages[page], &html_length);
        if (!html) {
            fprintf(stderr, "missing %s\n", pages[page]);
            return 2;
        }
        PhaseResult first[PHASE_COUNT];
        memset(first, 0, sizeof first);
        double *times = calloc((size_t)runs * PHASE_COUNT, sizeof *times);
        // Run 0 warms caches and is the one whose counts are reported; every run is timed.
        for (int run = 0; run < runs; run++) {
            PhaseResult results[PHASE_COUNT];
            memset(results, 0, sizeof results);
            load_once(tab, &metrics, frame, html, html_length, page == 1, results);
            if (run == 1)
                memcpy(first, results, sizeof first);
            for (int phase = 0; phase < PHASE_COUNT; phase++)
                times[phase * runs + run] = results[phase].microseconds;
        }
        printf("== %s (%zu bytes)\n", pages[page], html_length);
        uint64_t total_calls = 0;
        for (int phase = 0; phase < PHASE_COUNT; phase++) {
            if (page == 0 && phase == PHASE_INTERACT)
                continue;
            qsort(times + phase * runs, (size_t)runs, sizeof *times, compare_doubles);
            double median = times[phase * runs + runs / 2];
            const AllocCounts *delta = &first[phase].delta;
            uint64_t calls = delta->malloc_calls + delta->calloc_calls + delta->realloc_calls + delta->aligned_calls;
            total_calls += calls;
            if (read_counts)
                printf("  %-9s malloc %6llu calloc %5llu realloc %5llu free %6llu | alloc calls %6llu | peak +%9lld B | live after %+9lld B | %8.1f us\n",
                       phase_names[phase], (unsigned long long)delta->malloc_calls, (unsigned long long)delta->calloc_calls,
                       (unsigned long long)delta->realloc_calls, (unsigned long long)delta->free_calls, (unsigned long long)calls,
                       (long long)first[phase].peak_above_start, (long long)delta->live_bytes, median);
            else
                printf("  %-9s %8.1f us\n", phase_names[phase], median);
        }
        if (read_counts)
            printf("  total allocation calls (malloc+calloc+realloc+aligned) for one load: %llu\n", (unsigned long long)total_calls);
        printf("  page arena after load: reserved %zu B in %u chunks, pushed %zu B; after interact: reserved %zu B, pushed %zu B\n",
               page_reserved_after_load, page_chunks_after_load, page_pushed_after_load, page_reserved_after_interact,
               page_pushed_after_interact);
        free(times);
        free(html);
    }
    js_tab_destroy(tab);
    js_process_destroy(process);
    arena_destroy(frame);
    return 0;
}
