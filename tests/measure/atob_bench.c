// atob's cost on one string (#154): Cloudflare's Turnstile widget decodes its challenge
// program with one atob call, and the script atob was 17 % of its synchronous run. A page
// with the prelude, a base64 string of <kilobytes> KB decoded, then atob timed <runs> times
// (the first dropped: it compiles and warms). Prints the median and min in microseconds.
//   atob_bench <fixtures> <kilobytes> <runs>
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
    int kilobytes = argc > 2 ? atoi(argv[2]) : 256;
    int runs = argc > 3 ? atoi(argv[3]) : 11;
    JsProcess *process = js_test_process_with_prelude(fixtures);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "example.com.html"), "https://example.com/");
    char setup[256];
    snprintf(setup, sizeof setup,
             "var raw = ''; for (var i = 0; i < %d * 1024; i++) raw += String.fromCharCode((i * 7919) & 255); var encoded = btoa(raw); encoded.length",
             kilobytes);
    int threw = 0;
    free(evaluate(tab, setup, &threw));
    if (threw) {
        fprintf(stderr, "setup threw\n");
        return 2;
    }
    static const char decode[] = "atob(encoded) === raw";
    double *times = malloc(sizeof(double) * (size_t)runs);
    for (int run = 0; run < runs; run++) {
        double start = now_us();
        char *result = evaluate(tab, decode, &threw);
        times[run] = now_us() - start;
        if (threw || !result || strcmp(result, "true") != 0) {
            fprintf(stderr, "atob gave a wrong answer: %s\n", result ? result : "(null)");
            return 2;
        }
        free(result);
    }
    qsort(times + 1, (size_t)runs - 1, sizeof *times, compare);
    printf("atob %d KB: median %.1f us (min %.1f, max %.1f, %d timed runs)\n", kilobytes, times[1 + (runs - 1) / 2], times[1], times[runs - 1], runs - 1);
    free(times);
    js_tab_destroy(tab);
    js_process_destroy(process);
    return 0;
}
