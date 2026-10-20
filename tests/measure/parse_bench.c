// HTML parse time (tokenizer + tree builder, html_parse) on saved site fixtures, for the
// milestone 9 conformance work: "do not slow the parser down". Each file is read once, then
// parsed `runs` times after two warm-up parses; prints the median, min and max in us and the
// node count (a tree-shape change shows up there too).
//   parse_bench <fixture dir> <runs> name...      (name.html in the directory)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dom.h"

static double now_us(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1e6 + (double)time.tv_nsec / 1e3;
}

static int by_value(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return (a > b) - (a < b);
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 4)
        return 2;
    int runs = atoi(arguments[2]);
    if (runs < 1 || runs > 1000)
        return 2;
    double *times = calloc((size_t)runs, sizeof *times);
    for (int site = 3; site < argument_count; site++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%s.html", arguments[1], arguments[site]);
        FILE *file = fopen(path, "rb");
        if (!file) {
            printf("%-16s missing\n", arguments[site]);
            continue;
        }
        fseek(file, 0, SEEK_END);
        long size = ftell(file);
        fseek(file, 0, SEEK_SET);
        char *html = malloc((size_t)size + 1);
        if (!html || fread(html, 1, (size_t)size, file) != (size_t)size)
            return 2;
        fclose(file);
        uint32_t nodes = 0;
        for (int run = -2; run < runs; run++) {
            double started = now_us();
            Document *document = html_parse(html, (size_t)size);
            double elapsed = now_us() - started;
            nodes = document ? document->node_count : 0;
            document_destroy(document);
            if (run >= 0)
                times[run] = elapsed;
        }
        qsort(times, (size_t)runs, sizeof *times, by_value);
        printf("%-16s %8ld B %6u nodes | parse median %8.1f us (min %8.1f max %8.1f)\n", arguments[site], size, nodes, times[runs / 2], times[0],
               times[runs - 1]);
        free(html);
    }
    free(times);
    return 0;
}
