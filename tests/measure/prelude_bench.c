// What the web-globals prelude costs per page: navigate to a fixture (page create, prelude
// bytecode load + run) with and without a prelude, median of n, plus the page arena's size.
//   prelude_bench <fixtures> <runs>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "js_page.h"
#include "js_test_util.h"

static double now_us(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1e6 + time.tv_nsec / 1e3;
}

static int compare(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

int main(int argc, char **argv)
{
    const char *fixtures = argv[1];
    int runs = argc > 2 ? atoi(argv[2]) : 21;
    static const char *const pages[] = {"example.com.html", "google-home-tr.html"};
    for (int with_prelude = 0; with_prelude < 2; with_prelude++) {
        JsProcess *process = with_prelude ? js_test_process_with_prelude(fixtures) : js_process_create();
        double compile_us = 0;
        if (with_prelude) {
            // Compile cost once per process, measured separately.
            char directory[1024];
            snprintf(directory, sizeof directory, "%s/../../src/js", fixtures);
            size_t length = 0;
            char *source = read_file(directory, "prelude.js", &length);
            double start = now_us();
            js_process_set_prelude(process, source, length);
            compile_us = now_us() - start;
            free(source);
        }
        for (size_t page = 0; page < 2; page++) {
            size_t html_length = 0;
            char *html = read_file(fixtures, pages[page], &html_length);
            JsTab *tab = js_tab_create(process);
            double *times = malloc(sizeof(double) * (size_t)runs);
            size_t arena_bytes = 0;
            for (int run = 0; run < runs; run++) {
                Document *document = html_parse(html, html_length);
                double start = now_us();
                js_tab_navigate(tab, document, "https://example.com/");
                times[run] = now_us() - start;
                arena_bytes = js_tab_document(tab)->arena->reserved_bytes;
            }
            qsort(times, (size_t)runs, sizeof *times, compare);
            // The same with a page script that reads location (pulls url.js in, as most real
            // pages will) and one that makes a MutationObserver (observers.js).
            double *touched = malloc(sizeof(double) * (size_t)runs);
            for (int run = 0; with_prelude && run < runs; run++) {
                Document *document = html_parse(html, html_length);
                double start = now_us();
                js_tab_navigate(tab, document, "https://example.com/");
                js_tab_run_script(tab, "location.href; new MutationObserver(function(){})", 49, "touch");
                touched[run] = now_us() - start;
            }
            if (with_prelude) {
                qsort(touched, (size_t)runs, sizeof *touched, compare);
                printf("with prelude    %s + script using location and MutationObserver: median %.1f us (min %.1f, max %.1f), page arena %zu bytes\n",
                       pages[page], touched[runs / 2], touched[0], touched[runs - 1], js_tab_document(tab)->arena->reserved_bytes);
            }
            free(touched);
            printf("%s %s: navigate median %.1f us (min %.1f, max %.1f, %d runs), page arena %zu bytes reserved\n",
                   with_prelude ? "with prelude   " : "without prelude", pages[page], times[runs / 2], times[0], times[runs - 1], runs,
                   arena_bytes);
            free(times);
            free(html);
            js_tab_destroy(tab);
        }
        if (with_prelude)
            printf("prelude compile (once per process): %.1f us, bytecode %zu bytes\n", compile_us, process->prelude_bytecode_length);
        js_process_destroy(process);
    }
    return 0;
}
