// Image decoding under ASan+UBSan: the four fixtures mutated (byte flips, truncation,
// splices, random bytes after valid headers, header fields set to extremes), decoded with
// random bounds. Every result must be a status, and an OK result must carry exactly
// width x height x 4 readable bytes. A crash leaves the input in <out>/fuzz-image-crash.bin.
//   fuzz_image <seconds> <seed> <fixtures dir> <out dir>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/common_interface_defs.h>

#include "image.h"

static uint64_t state;
static const uint8_t *current_input;
static size_t current_length;
static char crash_path[1024];

static uint64_t next_random(void)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

static size_t random_below(size_t limit)
{
    return limit ? (size_t)(next_random() % limit) : 0;
}

static void save_input(void)
{
    if (!current_input)
        return;
    FILE *file = fopen(crash_path, "wb");
    if (file) {
        fwrite(current_input, 1, current_length, file);
        fclose(file);
    }
}

static void on_death(void)
{
    save_input();
}

static void on_alarm(int signal_number)
{
    (void)signal_number;
    save_input();
    fprintf(stderr, "fuzz_image: hang, input saved\n");
    _exit(3);
}

static uint8_t *read_all(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *bytes = malloc((size_t)size);
    *length = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    return bytes;
}

int main(int argc, char **argv)
{
    double seconds = argc > 1 ? atof(argv[1]) : 10;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : (uint64_t)time(NULL);
    const char *fixtures = argc > 3 ? argv[3] : "tests/fixtures";
    snprintf(crash_path, sizeof crash_path, "%s/fuzz-image-crash.bin", argc > 4 ? argv[4] : ".");
    state = seed ? seed : 1;
    __sanitizer_set_death_callback(on_death);
    signal(SIGALRM, on_alarm);
    static const char *const names[] = {"quad.png", "quad.jpg", "quad.gif", "quad.bmp"};
    uint8_t *samples[4];
    size_t sample_lengths[4];
    for (int index = 0; index < 4; index++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/images/%s", fixtures, names[index]);
        samples[index] = read_all(path, &sample_lengths[index]);
        if (!samples[index]) {
            fprintf(stderr, "fuzz_image: missing %s\n", path);
            return 2;
        }
    }
    size_t capacity = 1 << 16;
    uint8_t *input = malloc(capacity);
    uint64_t results[5] = {0};
    uint64_t total = 0;
    uint64_t pixels_checked = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((double)(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9 >= seconds)
            break;
        size_t which = random_below(4);
        size_t length = sample_lengths[which];
        memcpy(input, samples[which], length);
        size_t edits = 1 + random_below(12);
        for (size_t edit = 0; edit < edits; edit++) {
            switch (random_below(6)) {
            case 0:  // flip a byte
                input[random_below(length)] ^= (uint8_t)(1u << random_below(8));
                break;
            case 1:  // truncate
                length = 1 + random_below(length);
                break;
            case 2: {  // header field to an extreme (sizes live in the first ~32 bytes of all four)
                size_t at = random_below(length < 32 ? length : 32);
                input[at] = random_below(2) ? 0xFF : 0x00;
                break;
            }
            case 3: {  // append random bytes
                size_t extra = random_below(256);
                for (size_t index = 0; index < extra && length < capacity; index++)
                    input[length++] = (uint8_t)next_random();
                break;
            }
            case 4: {  // splice another fixture's tail in
                size_t other = random_below(4);
                size_t from = random_below(sample_lengths[other]);
                size_t to = random_below(length);
                size_t count = sample_lengths[other] - from;
                if (to + count > capacity)
                    count = capacity - to;
                memcpy(input + to, samples[other] + from, count);
                if (to + count > length)
                    length = to + count;
                break;
            }
            default:  // random byte anywhere
                input[random_below(length)] = (uint8_t)next_random();
                break;
            }
        }
        current_input = input;
        current_length = length;
        alarm(10);
        DecodedImage image;
        uint32_t max_width = (uint32_t)random_below(3) == 0 ? 0 : (uint32_t)random_below(80);
        uint32_t max_height = (uint32_t)random_below(3) == 0 ? 0 : (uint32_t)random_below(80);
        ImageDecodeStatus status = image_decode(input, length, max_width, max_height, &image);
        alarm(0);
        if (status > IMAGE_DECODE_OUT_OF_MEMORY) {
            fprintf(stderr, "fuzz_image: status %d out of range\n", status);
            save_input();
            abort();
        }
        results[status]++;
        if (status == IMAGE_DECODE_OK) {
            if (!image.pixels || image.width == 0 || image.height == 0 || (max_width && image.width > max_width) ||
                (max_height && image.height > max_height)) {
                fprintf(stderr, "fuzz_image: bad OK result %ux%u for bounds %ux%u\n", image.width, image.height, max_width, max_height);
                save_input();
                abort();
            }
            // Touch every byte: ASan reports if the buffer is shorter than claimed.
            uint32_t sum = 0;
            size_t bytes = (size_t)image.width * image.height * 4;
            for (size_t index = 0; index < bytes; index++)
                sum += image.pixels[index];
            pixels_checked += bytes + (sum & 0);
            image_decoded_free(&image);
        }
        total++;
    }
    printf("fuzz_image: seed %llu, %.0f s, inputs %llu (ok %llu, unsupported %llu, broken %llu, too large %llu, out of memory %llu), "
           "decoded bytes checked %llu, crashes 0\n",
           (unsigned long long)seed, seconds, (unsigned long long)total, (unsigned long long)results[0], (unsigned long long)results[1],
           (unsigned long long)results[2], (unsigned long long)results[3], (unsigned long long)results[4], (unsigned long long)pixels_checked);
    current_input = NULL;
    free(input);
    for (int index = 0; index < 4; index++)
        free(samples[index]);
    return 0;
}
