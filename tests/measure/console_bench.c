// What console.log of objects costs the page while the console is closed (#162). Cloudflare's
// Turnstile widget logs objects inside its synchronous run, which overruns its own 10 s budget
// (#154); a console that formats at the call does that work inside the run. Three workloads, one
// script each of <count> calls, timed <runs> times (the first dropped: it compiles and warms):
//   objects  console.log({a: i, b: 'text', c: [1, 2, 3]})
//   widget   console.log('%c%o', 'font-size:0;color:transparent', error), the widget's own line
//   errorlog console.error of the same (#167): past the bound each is written to the error log
//            with the error's data-only text, the cost #167 added
// The console is emptied between runs, outside the timing: what is timed is the page's run.
//   console_bench <fixtures> <count> <runs>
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
    int count = argc > 2 ? atoi(argv[2]) : 10000;
    int runs = argc > 3 ? atoi(argv[3]) : 11;
    JsProcess *process = js_test_process_with_prelude(fixtures);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "example.com.html"), "https://example.com/");
    static const char *const names[] = {"objects", "widget", "errorlog"};
    char sources[3][256];
    snprintf(sources[0], sizeof sources[0], "for (var i = 0; i < %d; i++) console.log({a: i, b: 'text', c: [1, 2, 3]}); 0", count);
    snprintf(sources[1], sizeof sources[1],
             "var error = new Error('widget'); for (var i = 0; i < %d; i++) console.log('%%c%%o', 'font-size:0;color:transparent', error); 0", count);
    snprintf(sources[2], sizeof sources[2],
             "var error = new Error('widget'); for (var i = 0; i < %d; i++) console.error('%%c%%o', 'font-size:0;color:transparent', error); 0", count);
    double *times = malloc(sizeof(double) * (size_t)runs);
    for (int workload = 0; workload < 3; workload++) {
        for (int run = 0; run < runs; run++) {
            int threw = 0;
            double start = now_us();
            char *result = evaluate(tab, sources[workload], &threw);
            times[run] = now_us() - start;
            if (threw || !result || strcmp(result, "0") != 0) {
                fprintf(stderr, "%s threw: %s\n", names[workload], result ? result : "(null)");
                return 2;
            }
            free(result);
            js_tab_clear_console(tab);
        }
        qsort(times + 1, (size_t)runs - 1, sizeof *times, compare);
        printf("console %s %d: median %.1f us (min %.1f, max %.1f, %d timed runs)\n", names[workload], count, times[1 + (runs - 1) / 2], times[1],
               times[runs - 1], runs - 1);
    }
    free(times);
    js_tab_destroy(tab);
    js_process_destroy(process);
    return 0;
}
