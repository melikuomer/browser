// Cost of one error_log_add call: n calls per round, median of rounds, ns per call. Built
// with and without -DBROWSER_ERROR_LOG_OFF by tests/measure/error_log_ab.sh.
//   error_log_bench <calls per round> <rounds>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "error_log.h"

static double now_ns(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1e9 + time.tv_nsec;
}

static int compare(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

int main(int argc, char **argv)
{
    long calls = argc > 1 ? atol(argv[1]) : 1000000;
    int rounds = argc > 2 ? atoi(argv[2]) : 7;
    // A typical entry: page URL, a 100-byte message, a file:line source.
    static const char url[] = "https://www.example.com/some/page?with=a&query=string";
    static const char message[] = "TypeError: cannot read property 'parentElement' of undefined (and some more words to reach 100)";
    static const char source[] = "https://www.example.com/static/app.js:123:45";
    double *per_call = malloc(sizeof(double) * (size_t)rounds);
    for (int round = 0; round < rounds; round++) {
        double start = now_ns();
        for (long call = 0; call < calls; call++)
            error_log_add(ERROR_JS_UNCAUGHT, (uint32_t)call, url, sizeof url - 1, message, sizeof message - 1, source, sizeof source - 1);
        per_call[round] = (now_ns() - start) / (double)calls;
    }
    qsort(per_call, (size_t)rounds, sizeof *per_call, compare);
#ifdef BROWSER_ERROR_LOG_OFF
    const char *mode = "off (no-op build)";
#else
    const char *mode = "on";
#endif
    printf("error_log_add %s: median %.1f ns per call (min %.1f, max %.1f; %d rounds x %ld calls), entries held %u\n", mode,
           per_call[rounds / 2], per_call[0], per_call[rounds - 1], rounds, calls, error_log_count());
    free(per_call);
    return 0;
}
