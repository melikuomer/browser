// The demuxers (#89) under ASan+UBSan: the media fixtures mutated (byte flips, truncation,
// splices, random bytes, and box/element size fields set to extremes, which is where a
// container reader goes wrong), fed in random pieces in both MSE and progressive modes,
// every format through every reader. Each frame's bytes are read in full (ASan checks they
// are where the demuxer says), every track's codec config is read, and every result must be
// a byte count or an error. A crash leaves the input in <out>/fuzz-media-crash.bin.
//   fuzz_media <seconds> <seed> <fixtures dir> <out dir> <mp4|webm|mp3>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/common_interface_defs.h>

#include "media.h"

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
    fprintf(stderr, "fuzz_media: hang, input saved\n");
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

static uint64_t frames_seen;
static uint64_t bytes_touched;

static int on_tracks(void *context, const MediaDemuxer *demuxer)
{
    (void)context;
    if (demuxer->track_count > MEDIA_MAXIMUM_TRACKS) {
        fprintf(stderr, "fuzz_media: %u tracks\n", demuxer->track_count);
        save_input();
        abort();
    }
    for (uint32_t index = 0; index < demuxer->track_count; index++) {
        const MediaTrackConfig *track = &demuxer->tracks[index];
        uint32_t sum = 0;
        for (uint32_t at = 0; track->extra && at < track->extra_length; at++)
            sum += track->extra[at];
        bytes_touched += track->extra_length + (sum & 0);
        if (strnlen(track->codec, sizeof track->codec) == sizeof track->codec) {
            fprintf(stderr, "fuzz_media: codec string not terminated\n");
            save_input();
            abort();
        }
    }
    return 0;
}

typedef struct FrameCheck {
    const MediaDemuxer *demuxer;
} FrameCheck;

static int on_frame(void *context, const MediaFrame *frame)
{
    FrameCheck *check = context;
    if (frame->track >= check->demuxer->track_count || frame->length > MEDIA_MAXIMUM_FRAME_BYTES) {
        fprintf(stderr, "fuzz_media: frame for track %u of %u, %u bytes\n", frame->track, check->demuxer->track_count, frame->length);
        save_input();
        abort();
    }
    frames_seen++;
    if (frame->data) {
        uint32_t sum = 0;
        for (uint32_t at = 0; at < frame->length; at++)
            sum += frame->data[at];
        bytes_touched += frame->length + (sum & 0);
    }
    return 0;
}

// Positions of 4CCs and EBML ids we know, so size fields next to them can be aimed at.
static size_t find_fields(const uint8_t *bytes, size_t length, size_t *positions, size_t capacity)
{
    static const char *const types[] = {"moov", "trak", "mdia", "minf", "stbl", "stsd", "stts", "ctts", "stsc", "stsz", "stco", "co64",
                                        "stss", "moof", "traf", "trun", "tfhd", "tfdt", "mdat", "avcC", "esds", "elst", "mvex", "trex"};
    size_t count = 0;
    for (size_t at = 4; at + 4 <= length && count < capacity; at++) {
        for (size_t index = 0; index < sizeof types / sizeof types[0]; index++) {
            if (memcmp(bytes + at, types[index], 4) == 0) {
                positions[count++] = at - 4;  // the size field before the type
                break;
            }
        }
        // EBML: Segment, Cluster, Tracks, TrackEntry, SimpleBlock, BlockGroup, Cues
        if (count < capacity && ((at + 4 <= length && bytes[at] == 0x1F && bytes[at + 1] == 0x43 && bytes[at + 2] == 0xB6 && bytes[at + 3] == 0x75) ||
                                 (bytes[at] == 0x18 && bytes[at + 1] == 0x53 && bytes[at + 2] == 0x80 && bytes[at + 3] == 0x67) ||
                                 (bytes[at] == 0x16 && bytes[at + 1] == 0x54 && bytes[at + 2] == 0xAE && bytes[at + 3] == 0x6B)))
            positions[count++] = at + 4;  // the size vint after the id
        if (count < capacity && (bytes[at] == 0xA3 || bytes[at] == 0xA0 || bytes[at] == 0xAE) && at + 1 < length)
            positions[count++] = at + 1;
    }
    return count;
}

static void run_demuxer(int format, int segments, const uint8_t *input, size_t length)
{
    MediaDemuxer demuxer;
    media_demux_init(&demuxer, format, segments);
    FrameCheck check = {&demuxer};
    MediaDemuxSink sink = {&check, on_tracks, on_frame};
    size_t parsed = 0;
    size_t available = 0;
    // Pieces as a network delivers them; MSE mode drops consumed bytes like a SourceBuffer.
    uint8_t *copy = segments ? malloc(length + 1) : NULL;
    size_t copy_length = 0;
    uint64_t base = 0;
    while (available < length) {
        size_t piece = random_below(4) == 0 ? length : 1 + random_below(512);
        size_t next = available + piece > length ? length : available + piece;
        int end = next == length;
        long consumed;
        if (segments) {
            memcpy(copy + copy_length, input + available, next - available);
            copy_length += next - available;
            consumed = media_demux_feed(&demuxer, copy, copy_length, base, end, &sink);
            if (consumed >= 0) {
                if ((size_t)consumed > copy_length) {
                    fprintf(stderr, "fuzz_media: consumed %ld of %zu\n", consumed, copy_length);
                    save_input();
                    abort();
                }
                memmove(copy, copy + consumed, copy_length - (size_t)consumed);
                copy_length -= (size_t)consumed;
                base += (uint64_t)consumed;
            }
        } else {
            consumed = media_demux_feed(&demuxer, input + parsed, next - parsed, parsed, end, &sink);
            if (consumed >= 0) {
                if ((size_t)consumed > next - parsed) {
                    fprintf(stderr, "fuzz_media: consumed %ld of %zu\n", consumed, next - parsed);
                    save_input();
                    abort();
                }
                parsed += (size_t)consumed;
            }
        }
        available = next;
        if (consumed < 0)
            break;
        if (random_below(16) == 0)
            media_demux_reset(&demuxer);
    }
    free(copy);
    media_demux_free(&demuxer);
}

int main(int argc, char **argv)
{
    double seconds = argc > 1 ? atof(argv[1]) : 10;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : (uint64_t)time(NULL);
    const char *fixtures = argc > 3 ? argv[3] : "tests/fixtures";
    const char *mode = argc > 5 ? argv[5] : "mp4";
    int format = strcmp(mode, "webm") == 0 ? MEDIA_FORMAT_WEBM : strcmp(mode, "mp3") == 0 ? MEDIA_FORMAT_MP3 : MEDIA_FORMAT_MP4;
    snprintf(crash_path, sizeof crash_path, "%s/fuzz-media-%s-crash.bin", argc > 4 ? argv[4] : ".", mode);
    state = seed ? seed : 1;
    __sanitizer_set_death_callback(on_death);
    signal(SIGALRM, on_alarm);
    static const char *const mp4_names[] = {"h264-aac.mp4", "h264-aac-faststart.mp4", "h264-frag.mp4", "aac-frag.mp4", "hevc.mp4", "av1.mp4"};
    static const char *const webm_names[] = {"vp9-opus.webm", "vp8.webm", "av1.webm"};
    static const char *const mp3_names[] = {"sine.mp3", "vbr.mp3"};
    const char *const *names = format == MEDIA_FORMAT_MP4 ? mp4_names : format == MEDIA_FORMAT_MP3 ? mp3_names : webm_names;
    size_t name_count = format == MEDIA_FORMAT_MP4 ? 6 : format == MEDIA_FORMAT_MP3 ? 2 : 3;
    uint8_t *samples[6];
    size_t sample_lengths[6];
    for (size_t index = 0; index < name_count; index++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/media/%s", fixtures, names[index]);
        samples[index] = read_all(path, &sample_lengths[index]);
        if (!samples[index]) {
            fprintf(stderr, "fuzz_media: missing %s\n", path);
            return 2;
        }
    }
    size_t capacity = 1 << 17;
    uint8_t *input = malloc(capacity);
    size_t positions[4096];
    uint64_t total = 0;
    uint64_t errors = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((double)(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9 >= seconds)
            break;
        size_t which = random_below(name_count);
        size_t length = sample_lengths[which];
        memcpy(input, samples[which], length);
        size_t field_count = find_fields(input, length, positions, 4096);
        size_t edits = 1 + random_below(8);
        for (size_t edit = 0; edit < edits; edit++) {
            switch (random_below(8)) {
            case 0:
                input[random_below(length)] ^= (uint8_t)(1u << random_below(8));
                break;
            case 1:
                length = 1 + random_below(length);
                break;
            case 2:
            case 3: {  // a size field to an extreme
                if (field_count == 0)
                    break;
                size_t at = positions[random_below(field_count)];
                static const uint32_t extremes[] = {0, 1, 7, 8, 9, 16, 0x7FFFFFFF, 0xFFFFFFFF, 0x80000000, 255, 256};
                uint32_t value = random_below(3) == 0 ? (uint32_t)next_random() : extremes[random_below(sizeof extremes / sizeof extremes[0])];
                for (int byte = 0; byte < 4 && at + (size_t)byte < length; byte++)
                    input[at + (size_t)byte] = (uint8_t)(value >> (8 * (3 - byte)));
                break;
            }
            case 4: {
                size_t extra = random_below(256);
                for (size_t index = 0; index < extra && length < capacity; index++)
                    input[length++] = (uint8_t)next_random();
                break;
            }
            case 5: {
                size_t other = random_below(name_count);
                size_t from = random_below(sample_lengths[other]);
                size_t to = random_below(length);
                size_t count = sample_lengths[other] - from;
                if (count > 4096)
                    count = random_below(4096);
                if (to + count > capacity)
                    count = capacity - to;
                memcpy(input + to, samples[other] + from, count);
                if (to + count > length)
                    length = to + count;
                break;
            }
            case 6: {  // a run of 0xFF (unknown EBML sizes, huge counts)
                size_t at = random_below(length);
                size_t run = 1 + random_below(8);
                for (size_t index = 0; index < run && at + index < length; index++)
                    input[at + index] = 0xFF;
                break;
            }
            default:
                input[random_below(length)] = (uint8_t)next_random();
                break;
            }
        }
        current_input = input;
        current_length = length;
        alarm(10);
        int segments = (int)random_below(2);
        // Mostly the reader this run is for; sometimes the other on the same bytes.
        int reader = random_below(8) == 0 ? (int)(1 + random_below(3)) : format;
        run_demuxer(reader, segments, input, length);
        alarm(0);
        total++;
        errors += 0;
    }
    printf("fuzz_media %s: seed %llu, %.0f s, inputs %llu, frames %llu, bytes read %llu, crashes 0\n", mode, (unsigned long long)seed, seconds,
           (unsigned long long)total, (unsigned long long)frames_seen, (unsigned long long)bytes_touched);
    current_input = NULL;
    free(input);
    for (size_t index = 0; index < name_count; index++)
        free(samples[index]);
    return 0;
}
