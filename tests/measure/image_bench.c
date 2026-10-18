// Decode time and memory for one large JPEG drawn at a phone's width (CSS 412 px, host DPR
// 1), with and without downsampling. Peak and live bytes come from tests/measure/
// alloc_count.so when preloaded (found with dlsym); times are medians of runs without it.
//   image_bench <file.jpg> <runs> <drawn width>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "image.h"

typedef struct AllocCounts {
    uint64_t malloc_calls;
    uint64_t calloc_calls;
    uint64_t realloc_calls;
    uint64_t free_calls;
    uint64_t aligned_calls;
    int64_t live_bytes;
    int64_t peak_bytes;
} AllocCounts;

static double now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1e3 + time.tv_nsec / 1e6;
}

static int compare(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

int main(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file)
        return 2;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *bytes = malloc((size_t)size);
    if (fread(bytes, 1, (size_t)size, file) != (size_t)size)
        return 2;
    fclose(file);
    int runs = atoi(argv[2]);
    uint32_t drawn_width = (uint32_t)atoi(argv[3]);
    void (*read_counts)(AllocCounts *) = (void (*)(AllocCounts *))dlsym(RTLD_DEFAULT, "alloc_count_read");
    void (*reset_peak)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "alloc_count_reset_peak");
    static const char *const modes[] = {"full size (no downsampling)", "downsampled to the drawn width"};
    for (int mode = 0; mode < 2; mode++) {
        uint32_t bound = mode == 0 ? 0 : drawn_width;
        double *times = malloc(sizeof(double) * (size_t)runs);
        AllocCounts before = {0};
        AllocCounts after = {0};
        DecodedImage kept = {0};
        for (int run = 0; run < runs; run++) {
            if (read_counts && run == 0) {
                reset_peak();
                read_counts(&before);
            }
            double start = now_ms();
            DecodedImage image;
            ImageDecodeStatus status = image_decode(bytes, (size_t)size, bound, 0, &image);
            times[run] = now_ms() - start;
            if (status != IMAGE_DECODE_OK) {
                fprintf(stderr, "decode failed: %d\n", status);
                return 1;
            }
            if (run == 0) {
                if (read_counts)
                    read_counts(&after);
                kept = image;  // held like a page would hold it
            } else {
                image_decoded_free(&image);
            }
        }
        qsort(times, (size_t)runs, sizeof *times, compare);
        printf("%s: %ux%u from %ux%u, held %zu bytes, median decode %.1f ms (min %.1f, max %.1f, %d runs)", modes[mode], kept.width,
               kept.height, kept.natural_width, kept.natural_height, (size_t)kept.width * kept.height * 4, times[runs / 2], times[0],
               times[runs - 1], runs);
        if (read_counts)
            printf(", peak during decode +%lld bytes, live after +%lld bytes, %llu malloc calls",
                   (long long)(after.peak_bytes - before.live_bytes), (long long)(after.live_bytes - before.live_bytes),
                   (unsigned long long)(after.malloc_calls - before.malloc_calls + after.calloc_calls - before.calloc_calls +
                                        after.realloc_calls - before.realloc_calls));
        printf("\n");
        image_decoded_free(&kept);
        free(times);
    }
    free(bytes);
    return 0;
}
