// The platform-free media core (#89): both demuxers against ffmpeg's own packet tables for the
// fixtures (tests/fixtures/media/*.framecrc: stream, dts, pts, duration, size, adler32 per
// packet), fed whole and in small pieces; hand-built WebM for the cases ffmpeg does not write
// (lacing, unknown sizes, BlockGroups); the MIME type rules; the track buffers and the MSE
// algorithms.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "media.h"

static const char *fixtures;

static uint8_t *read_all(const char *name, size_t *length)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/media/%s", fixtures, name);
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *bytes = malloc((size_t)size + 1);
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    *length = got;
    return bytes;
}

// ffmpeg's framecrc starts its Adler-32 at 0, not at the standard 1.
static uint32_t adler32(const uint8_t *data, size_t length)
{
    uint32_t a = 0;
    uint32_t b = 0;
    for (size_t index = 0; index < length; index++) {
        a = (a + data[index]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

// ---- collecting what a demuxer emits ----------------------------------------------------------

typedef struct Packet {
    uint32_t track;
    int64_t pts_us;
    int64_t dts_us;
    int64_t duration_us;
    uint32_t length;
    uint32_t crc;
    int keyframe;
    uint64_t offset;
} Packet;

typedef struct Collected {
    Packet *packets;
    uint32_t count;
    uint32_t capacity;
    int tracks_calls;
    const uint8_t *file;  // progressive: frames without data are read from here
} Collected;

static int collect_tracks(void *context, const MediaDemuxer *demuxer)
{
    (void)demuxer;
    Collected *collected = context;
    collected->tracks_calls++;
    return 0;
}

static int collect_frame(void *context, const MediaFrame *frame)
{
    Collected *collected = context;
    if (collected->count == collected->capacity) {
        collected->capacity = collected->capacity ? collected->capacity * 2 : 256;
        collected->packets = realloc(collected->packets, collected->capacity * sizeof *collected->packets);
    }
    Packet *packet = &collected->packets[collected->count++];
    packet->track = frame->track;
    packet->pts_us = frame->pts_us;
    packet->dts_us = frame->dts_us;
    packet->duration_us = frame->duration_us;
    packet->length = frame->length;
    packet->keyframe = frame->keyframe;
    packet->offset = frame->offset;
    const uint8_t *data = frame->data ? frame->data : (collected->file ? collected->file + frame->offset : NULL);
    packet->crc = data ? adler32(data, frame->length) : 0;
    return 0;
}

// Feeds bytes in pieces of `piece` (0: whole), keeping unconsumed bytes as a caller must.
static int demux_file(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, size_t piece, Collected *collected)
{
    MediaDemuxSink sink = {collected, collect_tracks, collect_frame};
    uint8_t *pending = malloc(length + 1);
    size_t pending_length = 0;
    uint64_t consumed_total = 0;
    size_t fed = 0;
    while (fed < length || pending_length > 0) {
        size_t take = piece == 0 ? length - fed : (length - fed < piece ? length - fed : piece);
        memcpy(pending + pending_length, bytes + fed, take);
        pending_length += take;
        fed += take;
        int end = fed == length;
        long consumed = media_demux_feed(demuxer, pending, pending_length, consumed_total, end, &sink);
        if (consumed < 0) {
            free(pending);
            return -1;
        }
        memmove(pending, pending + consumed, pending_length - (size_t)consumed);
        pending_length -= (size_t)consumed;
        consumed_total += (uint64_t)consumed;
        if (end)
            break;
    }
    free(pending);
    return 0;
}

// Progressive: the whole file stays, fed from where the last call stopped.
static int demux_progressive(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, size_t piece, Collected *collected)
{
    MediaDemuxSink sink = {collected, collect_tracks, collect_frame};
    collected->file = bytes;
    size_t parsed = 0;
    size_t available = 0;
    while (available < length) {
        available = piece == 0 ? length : (length - available < piece ? length : available + piece);
        long consumed = media_demux_feed(demuxer, bytes + parsed, available - parsed, parsed, available == length, &sink);
        if (consumed < 0)
            return -1;
        parsed += (size_t)consumed;
    }
    return 0;
}

// ---- the oracle ----------------------------------------------------------------------------------

typedef struct Oracle {
    Packet packets[1024];
    uint32_t count;
    double timebase[8];
} Oracle;

static int read_oracle(const char *name, Oracle *oracle)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/media/%s.framecrc", fixtures, name);
    FILE *file = fopen(path, "r");
    if (!file)
        return -1;
    char line[512];
    oracle->count = 0;
    while (fgets(line, sizeof line, file)) {
        unsigned stream;
        unsigned numerator;
        unsigned denominator;
        if (sscanf(line, "#tb %u: %u/%u", &stream, &numerator, &denominator) == 3 && stream < 8) {
            oracle->timebase[stream] = (double)numerator / denominator;
            continue;
        }
        if (line[0] == '#')
            continue;
        long long dts;
        long long pts;
        long long duration;
        unsigned size;
        unsigned crc;
        if (sscanf(line, "%u, %lld, %lld, %lld, %u, 0x%x", &stream, &dts, &pts, &duration, &size, &crc) != 6)
            continue;
        if (oracle->count == 1024)
            break;
        Packet *packet = &oracle->packets[oracle->count++];
        double timebase = oracle->timebase[stream];
        packet->track = stream;
        packet->dts_us = llround((double)dts * timebase * 1e6);
        packet->pts_us = llround((double)pts * timebase * 1e6);
        packet->duration_us = llround((double)duration * timebase * 1e6);
        packet->length = size;
        packet->crc = crc;
        // ffmpeg marks non-key packets F=0x0; keyframes carry no F (or F with bit 0 set).
        const char *flags = strstr(line, "F=0x");
        packet->keyframe = flags ? (int)(strtoul(flags + 4, NULL, 16) & 1) : 1;
    }
    fclose(file);
    return 0;
}

// Our packets of each track, in emission order, against the oracle's for that stream.
// tolerance_us covers the oracle's rounding to its timebase (WebM's is 1 ms). shift: a constant
// per-stream offset is allowed, since ffmpeg moves timestamps where we report the file's own:
// its framecrc output shifts every stream so none starts negative after it subtracted Opus's
// codec delay, and its mp4 reader starts a fragmented B-frame stream's pts at 0 without an edit
// list (we keep the file's numbers, as MSE requires; the codec delay is reported per track).
static int matches_oracle(const char *name, const Collected *collected, const Oracle *oracle, int64_t tolerance_us, int shift, char *detail,
                          size_t detail_capacity)
{
    for (uint32_t stream = 0; stream < 4; stream++) {
        uint32_t ours = 0;
        uint32_t theirs = 0;
        int64_t offset = 0;
        int first = 1;
        for (;;) {
            while (ours < collected->count && collected->packets[ours].track != stream)
                ours++;
            while (theirs < oracle->count && oracle->packets[theirs].track != stream)
                theirs++;
            if (ours == collected->count || theirs == oracle->count)
                break;
            const Packet *a = &collected->packets[ours];
            const Packet *b = &oracle->packets[theirs];
            if (first && shift)
                offset = b->dts_us - a->dts_us;
            first = 0;
            // A stream's last packet: ffmpeg reports the codec's frame length (its AAC parser says
            // 1024 samples) where the file's trun says what is left (768 in aac-frag.mp4).
            int last = 1;
            for (uint32_t later = theirs + 1; later < oracle->count; later++)
                last &= oracle->packets[later].track != stream;
            if (a->length != b->length || a->crc != b->crc || a->keyframe != b->keyframe || llabs(a->pts_us + offset - b->pts_us) > tolerance_us ||
                llabs(a->dts_us + offset - b->dts_us) > tolerance_us || (!last && llabs(a->duration_us - b->duration_us) > tolerance_us)) {
                snprintf(detail, detail_capacity,
                         "%s stream %u packet: ours pts %lld dts %lld dur %lld size %u crc %08x key %d, ffmpeg pts %lld dts %lld dur %lld size %u crc %08x key %d",
                         name, stream, (long long)a->pts_us, (long long)a->dts_us, (long long)a->duration_us, a->length, a->crc, a->keyframe,
                         (long long)b->pts_us, (long long)b->dts_us, (long long)b->duration_us, b->length, b->crc, b->keyframe);
                return 0;
            }
            ours++;
            theirs++;
        }
        int ours_left = 0;
        int theirs_left = 0;
        for (; ours < collected->count; ours++)
            ours_left += collected->packets[ours].track == stream;
        for (; theirs < oracle->count; theirs++)
            theirs_left += oracle->packets[theirs].track == stream;
        if (ours_left || theirs_left) {
            snprintf(detail, detail_capacity, "%s stream %u: %d of ours and %d of ffmpeg's left over", name, stream, ours_left, theirs_left);
            return 0;
        }
    }
    return 1;
}

static void oracle_case(const char *name, int format, int segments, size_t piece, int64_t tolerance_us, int shift)
{
    char test_name[128];
    snprintf(test_name, sizeof test_name, "demux %s %s piece %zu", name, segments ? "segments" : "progressive", piece);
    size_t length;
    uint8_t *bytes = read_all(name, &length);
    static Oracle oracle;
    if (!bytes || read_oracle(name, &oracle) < 0) {
        check(0, test_name, "fixture or oracle missing");
        free(bytes);
        return;
    }
    MediaDemuxer demuxer;
    media_demux_init(&demuxer, format, segments);
    Collected collected = {0};
    int result = segments ? demux_file(&demuxer, bytes, length, piece, &collected) : demux_progressive(&demuxer, bytes, length, piece, &collected);
    char detail[512];
    if (result < 0) {
        snprintf(detail, sizeof detail, "error: %s", demuxer.error);
        check(0, test_name, detail);
    } else {
        int matched = matches_oracle(name, &collected, &oracle, tolerance_us, shift, detail, sizeof detail);
        check(matched && collected.tracks_calls == 1, test_name, matched ? "tracks reported more than once" : detail);
    }
    free(collected.packets);
    media_demux_free(&demuxer);
    free(bytes);
}

static void track_case(const char *name, int format, uint32_t track, const char *codec, uint32_t width, uint32_t height, uint32_t rate,
                       uint32_t channels)
{
    char test_name[128];
    snprintf(test_name, sizeof test_name, "tracks %s %u %s", name, track, codec);
    size_t length;
    uint8_t *bytes = read_all(name, &length);
    MediaDemuxer demuxer;
    media_demux_init(&demuxer, format, 0);
    Collected collected = {0};
    int result = bytes ? demux_progressive(&demuxer, bytes, length, 0, &collected) : -1;
    char detail[256];
    snprintf(detail, sizeof detail, "result %d (%s), %u tracks; track: %s %ux%u %u Hz %u ch", result, demuxer.error, demuxer.track_count,
             track < demuxer.track_count ? demuxer.tracks[track].codec : "-", track < demuxer.track_count ? demuxer.tracks[track].width : 0,
             track < demuxer.track_count ? demuxer.tracks[track].height : 0, track < demuxer.track_count ? demuxer.tracks[track].sample_rate : 0,
             track < demuxer.track_count ? demuxer.tracks[track].channels : 0);
    int ok = result == 0 && track < demuxer.track_count && strcmp(demuxer.tracks[track].codec, codec) == 0 && demuxer.tracks[track].width == width &&
             demuxer.tracks[track].height == height && demuxer.tracks[track].sample_rate == rate && demuxer.tracks[track].channels == channels &&
             (demuxer.tracks[track].extra_length > 0 || strcmp(codec, "vp9") == 0 || strcmp(codec, "mp3") == 0);
    check(ok, test_name, detail);
    free(collected.packets);
    media_demux_free(&demuxer);
    free(bytes);
}

static void demux_cases(void)
{
    oracle_case("h264-aac.mp4", MEDIA_FORMAT_MP4, 0, 0, 1, 0);
    oracle_case("h264-aac.mp4", MEDIA_FORMAT_MP4, 0, 1000, 1, 0);
    oracle_case("h264-aac-faststart.mp4", MEDIA_FORMAT_MP4, 0, 0, 1, 0);
    oracle_case("h264-aac-faststart.mp4", MEDIA_FORMAT_MP4, 0, 777, 1, 0);
    oracle_case("hevc.mp4", MEDIA_FORMAT_MP4, 0, 0, 1, 0);
    oracle_case("av1.mp4", MEDIA_FORMAT_MP4, 0, 0, 1, 0);
    oracle_case("h264-frag.mp4", MEDIA_FORMAT_MP4, 1, 0, 1, 1);
    oracle_case("h264-frag.mp4", MEDIA_FORMAT_MP4, 1, 333, 1, 1);
    oracle_case("h264-frag.mp4", MEDIA_FORMAT_MP4, 0, 0, 1, 1);
    oracle_case("aac-frag.mp4", MEDIA_FORMAT_MP4, 1, 0, 1, 0);
    oracle_case("aac-frag.mp4", MEDIA_FORMAT_MP4, 1, 100, 1, 0);
    oracle_case("vp9-opus.webm", MEDIA_FORMAT_WEBM, 0, 0, 1000, 1);
    oracle_case("vp9-opus.webm", MEDIA_FORMAT_WEBM, 1, 0, 1000, 1);
    oracle_case("vp9-opus.webm", MEDIA_FORMAT_WEBM, 1, 97, 1000, 1);
    oracle_case("vp8.webm", MEDIA_FORMAT_WEBM, 0, 0, 1000, 0);
    oracle_case("av1.webm", MEDIA_FORMAT_WEBM, 0, 0, 1000, 0);
    oracle_case("av1.webm", MEDIA_FORMAT_WEBM, 1, 50, 1000, 0);
    // MP3: ffmpeg starts at the LAME encoder delay (a constant offset); its Xing frame is no packet.
    oracle_case("sine.mp3", MEDIA_FORMAT_MP3, 0, 0, 1, 1);
    oracle_case("sine.mp3", MEDIA_FORMAT_MP3, 0, 37, 1, 1);
    oracle_case("vbr.mp3", MEDIA_FORMAT_MP3, 1, 0, 1, 1);
    oracle_case("vbr.mp3", MEDIA_FORMAT_MP3, 1, 64, 1, 1);
    track_case("h264-aac.mp4", MEDIA_FORMAT_MP4, 0, "avc1.64000b", 160, 120, 0, 0);
    track_case("h264-aac.mp4", MEDIA_FORMAT_MP4, 1, "mp4a.40.2", 0, 0, 48000, 1);
    track_case("hevc.mp4", MEDIA_FORMAT_MP4, 0, "hvc1.1.6.L30.90", 160, 120, 0, 0);
    track_case("av1.mp4", MEDIA_FORMAT_MP4, 0, "av01.0.00M.08", 160, 120, 0, 0);
    track_case("vp9-opus.webm", MEDIA_FORMAT_WEBM, 0, "vp9", 160, 120, 0, 0);
    track_case("vp9-opus.webm", MEDIA_FORMAT_WEBM, 1, "opus", 0, 0, 48000, 2);
    track_case("av1.webm", MEDIA_FORMAT_WEBM, 0, "av01.0.00M.08", 160, 120, 0, 0);
    track_case("vbr.mp3", MEDIA_FORMAT_MP3, 0, "mp3", 0, 0, 22050, 2);
}

// ---- hand-built WebM ------------------------------------------------------------------------------

typedef struct Builder {
    uint8_t bytes[16384];
    size_t length;
} Builder;

static void put(Builder *builder, const void *bytes, size_t length)
{
    if (length == 0)
        return;
    memcpy(builder->bytes + builder->length, bytes, length);
    builder->length += length;
}

static void put_id(Builder *builder, uint32_t id)
{
    uint8_t bytes[4];
    int count = id > 0xFFFFFF ? 4 : id > 0xFFFF ? 3 : id > 0xFF ? 2 : 1;
    for (int index = 0; index < count; index++)
        bytes[index] = (uint8_t)(id >> (8 * (count - 1 - index)));
    put(builder, bytes, (size_t)count);
}

// Opens a master element with an 8-byte size patched by close_element.
static size_t open_element(Builder *builder, uint32_t id)
{
    put_id(builder, id);
    size_t at = builder->length;
    uint8_t placeholder[8] = {0x01, 0, 0, 0, 0, 0, 0, 0};
    put(builder, placeholder, 8);
    return at;
}

static void close_element(Builder *builder, size_t at)
{
    uint64_t size = builder->length - at - 8;
    for (int index = 0; index < 7; index++)
        builder->bytes[at + 1 + index] = (uint8_t)(size >> (8 * (6 - index)));
}

static void open_unknown(Builder *builder, uint32_t id)
{
    put_id(builder, id);
    uint8_t unknown[8] = {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    put(builder, unknown, 8);
}

static void put_bytes(Builder *builder, uint32_t id, const void *bytes, size_t length)
{
    put_id(builder, id);
    uint8_t size = (uint8_t)(0x80 | length);
    put(builder, &size, 1);
    put(builder, bytes, length);
}

static void put_uint(Builder *builder, uint32_t id, uint64_t value)
{
    uint8_t bytes[8];
    int count = 1;
    while (count < 8 && (value >> (8 * count)) != 0)
        count++;
    for (int index = 0; index < count; index++)
        bytes[index] = (uint8_t)(value >> (8 * (count - 1 - index)));
    put_bytes(builder, id, bytes, (size_t)count);
}

static void put_float(Builder *builder, uint32_t id, double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    uint8_t bytes[8];
    for (int index = 0; index < 8; index++)
        bytes[index] = (uint8_t)(bits >> (8 * (7 - index)));
    put_bytes(builder, id, bytes, 8);
}

// A SimpleBlock or Block body: track, relative timecode, flags, then the lace header and frames.
static void put_block(Builder *builder, uint32_t id, uint8_t track, int16_t relative, uint8_t flags, const uint8_t *lace,
                      size_t lace_length, const uint8_t *data, size_t length)
{
    put_id(builder, id);
    size_t total = 4 + lace_length + length;
    uint8_t size[2] = {(uint8_t)(0x40 | (total >> 8)), (uint8_t)total};
    put(builder, size, 2);
    uint8_t head[4] = {(uint8_t)(0x80 | track), (uint8_t)((uint16_t)relative >> 8), (uint8_t)relative, flags};
    put(builder, head, 4);
    put(builder, lace, lace_length);
    put(builder, data, length);
}

static void build_webm(Builder *builder)
{
    builder->length = 0;
    size_t ebml = open_element(builder, 0x1A45DFA3);
    put_bytes(builder, 0x4282, "webm", 4);
    close_element(builder, ebml);
    open_unknown(builder, 0x18538067);
    size_t info = open_element(builder, 0x1549A966);
    put_uint(builder, 0x2AD7B1, 1000000);
    put_float(builder, 0x4489, 3000.0);
    close_element(builder, info);
    size_t tracks = open_element(builder, 0x1654AE6B);
    size_t audio = open_element(builder, 0xAE);
    put_uint(builder, 0xD7, 1);
    put_uint(builder, 0x83, 2);
    put_bytes(builder, 0x86, "A_OPUS", 6);
    static const uint8_t head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xBB, 0, 0, 0, 0, 0};
    put_bytes(builder, 0x63A2, head, sizeof head);
    close_element(builder, audio);
    size_t video = open_element(builder, 0xAE);
    put_uint(builder, 0xD7, 2);
    put_uint(builder, 0x83, 1);
    put_bytes(builder, 0x86, "V_VP9", 5);
    size_t picture = open_element(builder, 0xE0);
    put_uint(builder, 0xB0, 64);
    put_uint(builder, 0xBA, 48);
    close_element(builder, picture);
    close_element(builder, video);
    close_element(builder, tracks);
    // Cluster 1, unknown size: ended by cluster 2's id.
    open_unknown(builder, 0x1F43B675);
    put_uint(builder, 0xE7, 1000);
    uint8_t opus[16];
    for (int index = 0; index < 16; index++)
        opus[index] = (uint8_t)(index == 0 || index == 3 || index == 7 || index == 9 || index == 11 ? 0xF8 : 0x11 * index);  // TOC: CELT 20 ms, one frame
    static const uint8_t xiph[3] = {2, 3, 4};  // three frames: 3, 4 and the rest (5)
    put_block(builder, 0xA3, 1, 0, 0x80 | 0x02, xiph, sizeof xiph, opus, 12);
    static const uint8_t key[6] = {0x82, 0x49, 0x83, 0x42, 0, 1};
    put_block(builder, 0xA3, 2, 0, 0x80, NULL, 0, key, sizeof key);
    size_t group = open_element(builder, 0xA0);
    static const uint8_t delta[5] = {0x86, 0, 1, 2, 3};
    put_block(builder, 0xA1, 2, 33, 0, NULL, 0, delta, sizeof delta);
    put_uint(builder, 0x9B, 33);
    put_uint(builder, 0xFB, 0xDF);  // ReferenceBlock -33 (sign does not matter: presence does)
    close_element(builder, group);
    // EBML lacing: two frames, the first 6 bytes: lace count 1, size vint 0x86, rest 2.
    static const uint8_t ebml_lace[2] = {1, 0x86};
    put_block(builder, 0xA3, 1, 60, 0x80 | 0x06, ebml_lace, sizeof ebml_lace, opus + 3, 8);
    static const uint8_t fixed_lace[1] = {1};
    put_block(builder, 0xA3, 1, 100, 0x80 | 0x04, fixed_lace, sizeof fixed_lace, opus + 7, 8);
    open_unknown(builder, 0x1F43B675);
    put_uint(builder, 0xE7, 2000);
    put_block(builder, 0xA3, 2, 0, 0x80, NULL, 0, key, sizeof key);
    // Cues end the unknown-size cluster 2.
    size_t cues = open_element(builder, 0x1C53BB6B);
    size_t point = open_element(builder, 0xBB);
    put_uint(builder, 0xB3, 1000);
    size_t positions = open_element(builder, 0xB7);
    put_uint(builder, 0xF7, 2);
    put_uint(builder, 0xF1, 123);
    close_element(builder, positions);
    close_element(builder, point);
    close_element(builder, cues);
}

typedef struct Expected {
    uint32_t track;
    int64_t pts_ms;
    int64_t duration_ms;
    uint32_t length;
    int keyframe;
} Expected;

static void webm_built_cases(void)
{
    static Builder builder;
    build_webm(&builder);
    static const Expected expected[] = {
        {0, 1000, 20, 3, 1}, {0, 1020, 20, 4, 1}, {0, 1040, 20, 5, 1},
        {1, 1000, 33, 6, 1}, {1, 1033, 33, 5, 0},
        {0, 1060, 20, 6, 1}, {0, 1080, 20, 2, 1},
        {0, 1100, 20, 4, 1}, {0, 1120, 20, 4, 1},
        {1, 2000, 33, 6, 1},
    };
    size_t pieces[] = {0, 1, 7, 64};
    for (size_t round = 0; round < sizeof pieces / sizeof pieces[0]; round++) {
        for (int segments = 0; segments <= 1; segments++) {
            char name[96];
            snprintf(name, sizeof name, "webm built: lacing, unknown sizes, groups (%s, piece %zu)", segments ? "segments" : "progressive",
                     pieces[round]);
            MediaDemuxer demuxer;
            media_demux_init(&demuxer, MEDIA_FORMAT_WEBM, segments);
            Collected collected = {0};
            int result = segments ? demux_file(&demuxer, builder.bytes, builder.length, pieces[round], &collected)
                                  : demux_progressive(&demuxer, builder.bytes, builder.length, pieces[round], &collected);
            char detail[256] = "";
            int ok = result == 0 && collected.count == sizeof expected / sizeof expected[0];
            if (!ok)
                snprintf(detail, sizeof detail, "result %d (%s), %u frames", result, demuxer.error, collected.count);
            for (uint32_t index = 0; ok && index < collected.count; index++) {
                const Packet *packet = &collected.packets[index];
                const Expected *want = &expected[index];
                if (packet->track != want->track || packet->pts_us != want->pts_ms * 1000 || packet->duration_us != want->duration_ms * 1000 ||
                    packet->length != want->length || packet->keyframe != want->keyframe) {
                    ok = 0;
                    snprintf(detail, sizeof detail, "frame %u: track %u pts %lld dur %lld len %u key %d", index, packet->track,
                             (long long)packet->pts_us, (long long)packet->duration_us, packet->length, packet->keyframe);
                }
            }
            if (ok && segments == 0 && round == 0) {
                ok = demuxer.cue_count == 1 && demuxer.cues[0].time_us == 1000000 && demuxer.cues[0].cluster_position == 123 &&
                     demuxer.cues[0].track == 2 && demuxer.duration_us == 3000000 && demuxer.tracks[0].codec_delay_us == 6500 &&
                     demuxer.tracks[1].width == 64;
                if (!ok)
                    snprintf(detail, sizeof detail, "cues %u, duration %lld, delay %lld", demuxer.cue_count, (long long)demuxer.duration_us,
                             (long long)demuxer.tracks[0].codec_delay_us);
            }
            check(ok, name, detail);
            free(collected.packets);
            media_demux_free(&demuxer);
        }
    }
}

// ---- small things ----------------------------------------------------------------------------------

static int query_common(void *context, const char *codec)
{
    (void)context;
    return strncmp(codec, "avc1", 4) == 0 || strncmp(codec, "mp4a.40", 7) == 0 || strncmp(codec, "vp9", 3) == 0 || strncmp(codec, "vp09", 4) == 0 ||
           strcmp(codec, "opus") == 0 || strcmp(codec, "vp8") == 0 || strcmp(codec, "vorbis") == 0;
}

static int query_mp3(void *context, const char *codec)
{
    (void)context;
    return strcmp(codec, "mp3") == 0;
}

static int query_none(void *context, const char *codec)
{
    (void)context;
    (void)codec;
    return 0;
}

static void type_case(const char *type, MediaCodecQuery query, int expected)
{
    char name[160];
    snprintf(name, sizeof name, "type %s -> %d%s", type, expected, query == query_none ? " (no decoders)" : "");
    int answer = media_type_support(type, strlen(type), query, NULL, NULL);
    char detail[64];
    snprintf(detail, sizeof detail, "answered %d", answer);
    check(answer == expected, name, detail);
}

static void small_cases(void)
{
    static const uint8_t celt20[1] = {0xF8};
    static const uint8_t silk10[1] = {0x00};
    static const uint8_t three[2] = {0xFB, 0x03};
    static const uint8_t hybrid[1] = {0x60};  // config 12: hybrid, 10 ms
    check(media_opus_packet_samples(celt20, 1) == 960 && media_opus_packet_samples(silk10, 1) == 480 &&
              media_opus_packet_samples(three, 2) == 2880 && media_opus_packet_samples(hybrid, 1) == 480 && media_opus_packet_samples(three, 1) == 0,
          "opus packet durations from the TOC byte", NULL);
    static const uint8_t ebml[4] = {0x1A, 0x45, 0xDF, 0xA3};
    static const uint8_t ftyp[8] = {0, 0, 0, 24, 'f', 't', 'y', 'p'};
    static const uint8_t html[8] = {'<', 'h', 't', 'm', 'l', '>', 0, 0};
    check(media_sniff(ebml, 4) == MEDIA_FORMAT_WEBM && media_sniff(ftyp, 8) == MEDIA_FORMAT_MP4 && media_sniff(html, 8) == MEDIA_FORMAT_NONE &&
              media_sniff(ftyp, 4) == MEDIA_FORMAT_NONE,
          "sniffing mp4 and webm", NULL);
    type_case("video/mp4; codecs=\"avc1.42E01E, mp4a.40.2\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("video/mp4;codecs=avc1.4d401e", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("video/mp4", query_common, MEDIA_SUPPORT_MAYBE);
    type_case("VIDEO/MP4", query_common, MEDIA_SUPPORT_MAYBE);
    type_case("audio/mp4; codecs=\"mp4a.40.2\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("audio/mp4; codecs=\"avc1.42E01E\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/mp4; codecs=\"avc1.42E01\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/mp4; codecs=\"vorbis\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/mp4; codecs=\"hvc1.1.6.L93.B0\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"vp9\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("video/webm; codecs=\"vp09.00.10.08\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("video/webm; codecs=\"vp09.00.10.09\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"vp8, vorbis\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("audio/webm; codecs=\"opus\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("audio/webm; codecs=\"vp9\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"avc1.42E01E\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"\"", query_common, MEDIA_SUPPORT_MAYBE);  // HTML canPlayType: an empty codecs list names none
    type_case("video/webm;codecs=", query_common, MEDIA_SUPPORT_MAYBE);
    type_case("video/webm;codecs", query_common, MEDIA_SUPPORT_MAYBE);
    type_case("video/webm;codecs=\",\"", query_common, MEDIA_SUPPORT_NO);
    type_case("audio/mp4;codecs=\"Opus\"", query_common, MEDIA_SUPPORT_PROBABLY);  // mp4's sample entry spells it so
    type_case("AUDIO/WEBM;CODECS=\"vorbis\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("audio/webm;codecs=vorbis;test=\"6\"", query_common, MEDIA_SUPPORT_PROBABLY);
    type_case("audio/mp4;codecs=\"mp4a.40.\"", query_common, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"vp9", query_common, MEDIA_SUPPORT_NO);
    type_case("video/ogg; codecs=\"theora\"", query_common, MEDIA_SUPPORT_NO);
    type_case("audio/mpeg", query_common, MEDIA_SUPPORT_NO);
    type_case("audio/mpeg", query_mp3, MEDIA_SUPPORT_MAYBE);
    type_case("audio/mp3; codecs=mp3", query_mp3, MEDIA_SUPPORT_PROBABLY);
    type_case("video/mpeg", query_mp3, MEDIA_SUPPORT_NO);
    type_case("", query_common, MEDIA_SUPPORT_NO);
    type_case("video/mp4", query_none, MEDIA_SUPPORT_NO);
    type_case("video/webm; codecs=\"vp9\"", query_none, MEDIA_SUPPORT_NO);
    check(media_codec_valid("av01.0.04M.08", 13) && !media_codec_valid("av01.0.04X.08", 13) && media_codec_valid("hvc1.1.6.L93.B0", 15) &&
              media_codec_valid("hev1.A1.6.H120.90.00", 20) && !media_codec_valid("hvc1.1.6", 8) && media_codec_valid("mp4a.40.5", 9) &&
              !media_codec_valid("mp4a.40", 7) && media_codec_valid("mp4a.6B", 7),
          "codec string grammar per family", NULL);
}

// ---- Media Source Extensions: SourceBuffer algorithms ---------------------------------------------

// A fragmented file as MSE sees it: the init segment (everything up to the first moof) and
// each moof + mdat pair as one media segment.
typedef struct Segments {
    uint8_t *bytes;
    size_t length;
    size_t init_length;
    size_t starts[64];
    size_t lengths[64];
    uint32_t count;
} Segments;

static uint32_t be32(const uint8_t *at)
{
    return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
}

static int split_segments(const char *name, Segments *segments)
{
    memset(segments, 0, sizeof *segments);
    segments->bytes = read_all(name, &segments->length);
    if (!segments->bytes)
        return -1;
    size_t at = 0;
    while (at + 8 <= segments->length) {
        uint32_t size = be32(segments->bytes + at);
        if (size < 8 || at + size > segments->length)
            break;
        if (memcmp(segments->bytes + at + 4, "moof", 4) == 0) {
            if (segments->count == 0)
                segments->init_length = at;
            if (segments->count < 64) {
                segments->starts[segments->count] = at;
                segments->lengths[segments->count] = size;
                segments->count++;
            }
        } else if (memcmp(segments->bytes + at + 4, "mdat", 4) == 0 && segments->count > 0) {
            segments->lengths[segments->count - 1] += size;
        }
        at += size;
    }
    return segments->count > 0 ? 0 : -1;
}

static int query_all(void *context, const char *codec)
{
    (void)context;
    (void)codec;
    return 1;
}

static int append(MediaSourceBuffer *buffer, const uint8_t *bytes, size_t length)
{
    MediaAppendResult result;
    return media_source_buffer_append(buffer, bytes, length, &result);
}

static int append_segment(MediaSourceBuffer *buffer, const Segments *segments, uint32_t index)
{
    return append(buffer, segments->bytes + segments->starts[index], segments->lengths[index]);
}

static void describe_ranges(MediaSourceBuffer *buffer, char *text, size_t capacity)
{
    MediaRange ranges[16];
    uint32_t count = media_source_buffer_ranges(buffer, 0, ranges, 16);
    size_t used = (size_t)snprintf(text, capacity, "%u:", count);
    for (uint32_t index = 0; index < count && index < 16 && used < capacity; index++)
        used += (size_t)snprintf(text + used, capacity - used, " [%lld, %lld)", (long long)ranges[index].start_us, (long long)ranges[index].end_us);
}

static uint32_t total_frames(const MediaSourceBuffer *buffer)
{
    uint32_t total = 0;
    for (uint32_t index = 0; index < buffer->track_count; index++)
        total += buffer->tracks[index].count;
    return total;
}

static void mse_cases(void)
{
    Segments video;
    Segments audio;
    if (split_segments("h264-frag.mp4", &video) < 0 || split_segments("aac-frag.mp4", &audio) < 0) {
        check(0, "mse fixtures", "h264-frag.mp4 / aac-frag.mp4 do not split");
        return;
    }
    char ranges[512];
    // The video fixture: 48 frames at 24 fps in 4 GOPs of 12, B-frames, no edit list: pts
    // starts at 2 frames (83 333 us) and the last frame ends at 2 083 333 us.
    {
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        MediaAppendResult result;
        int status = media_source_buffer_append(&buffer, video.bytes, video.init_length, &result);
        int init_ok = status == 0 && result.init_received && result.first_init && buffer.track_count == 1 && buffer.tracks[0].count == 0;
        for (uint32_t index = 0; index < video.count; index++)
            status |= append_segment(&buffer, &video, index);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(init_ok && status == 0 && strcmp(ranges, "1: [83333, 2083333)") == 0 && total_frames(&buffer) == 48, "mse: init then every segment",
              ranges);
        // The same segments again: overlaps replace, nothing doubles.
        for (uint32_t index = 0; index < video.count; index++)
            status |= append_segment(&buffer, &video, index);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && strcmp(ranges, "1: [83333, 2083333)") == 0 && total_frames(&buffer) == 48, "mse: re-appending replaces frames",
              ranges);
        // remove(0.6 s, 1.2 s): frames shown in it go, and every frame depending on them up to
        // the next keyframe; what is left of the GOPs either side stays.
        media_source_buffer_remove(&buffer, 600000, 1200000);
        describe_ranges(&buffer, ranges, sizeof ranges);
        // GOP 1's keyframe (pts 583 333, shown until 625 000) is before 0.6 s and stays; GOP 2's
        // keyframe is inside, so all of GOP 2 goes with it.
        check(strcmp(ranges, "2: [83333, 625000) [1583333, 2083333)") == 0, "mse: remove takes dependents to the next keyframe", ranges);
        media_source_buffer_free(&buffer);
    }
    {
        // Out of order in segments mode: two ranges, then the gap filled.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, video.bytes, video.init_length);
        status |= append_segment(&buffer, &video, 3);
        status |= append_segment(&buffer, &video, 0);
        describe_ranges(&buffer, ranges, sizeof ranges);
        int split = strcmp(ranges, "2: [83333, 583333) [1583333, 2083333)") == 0;
        char first[512];
        snprintf(first, sizeof first, "%s", ranges);
        status |= append_segment(&buffer, &video, 2);
        status |= append_segment(&buffer, &video, 1);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && split && strcmp(ranges, "1: [83333, 2083333)") == 0, "mse: out of order segments merge into one range",
              split ? ranges : first);
        // Decode order survives the out-of-order appends.
        int ordered = 1;
        for (uint32_t index = 1; index < buffer.tracks[0].count; index++)
            ordered &= buffer.tracks[0].samples[index].dts_us >= buffer.tracks[0].samples[index - 1].dts_us;
        check(ordered && buffer.tracks[0].count == 48, "mse: track buffer stays in decode order", NULL);
        media_source_buffer_free(&buffer);
    }
    {
        // timestampOffset moves everything; sequence mode lays segments end to end from 0.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, video.bytes, video.init_length);
        buffer.timestamp_offset_us = 10000000;
        status |= append_segment(&buffer, &video, 0);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && strcmp(ranges, "1: [10083333, 10583333)") == 0, "mse: timestampOffset", ranges);
        media_source_buffer_free(&buffer);
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        media_source_buffer_set_mode(&buffer, MEDIA_APPEND_SEQUENCE);
        status = append(&buffer, video.bytes, video.init_length);
        status |= append_segment(&buffer, &video, 2);
        status |= append_segment(&buffer, &video, 0);
        describe_ranges(&buffer, ranges, sizeof ranges);
        // Segment 2 starts at 0 (its earliest pts is moved there), segment 0 follows at its end.
        check(status == 0 && strcmp(ranges, "1: [0, 1000000)") == 0 && buffer.timestamp_offset_us != 0, "mse: sequence mode", ranges);
        media_source_buffer_free(&buffer);
    }
    {
        // appendWindow: frames outside are dropped, and the track waits for a keyframe again.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, video.bytes, video.init_length);
        buffer.append_window_start_us = 500000;
        buffer.append_window_end_us = 1600000;
        for (uint32_t index = 0; index < video.count; index++)
            status |= append_segment(&buffer, &video, index);
        describe_ranges(&buffer, ranges, sizeof ranges);
        int inside = 1;
        for (uint32_t index = 0; index < buffer.tracks[0].count; index++) {
            const MediaSample *sample = &buffer.tracks[0].samples[index];
            inside &= sample->pts_us >= 500000 && sample->pts_us + sample->duration_us <= 1600000;
        }
        check(status == 0 && inside && buffer.tracks[0].count > 0 && buffer.tracks[0].samples[0].keyframe && buffer.frames_dropped > 0,
              "mse: appendWindow drops frames outside it", ranges);
        media_source_buffer_free(&buffer);
    }
    {
        // Audio and video in two SourceBuffers; buffered of a muxed one is the intersection.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, audio.bytes, audio.length);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && buffer.track_count == 1 && buffer.tracks[0].configs[0].kind == MEDIA_TRACK_AUDIO && strncmp(ranges, "1: [0, 20", 9) == 0 &&
                  buffer.cap_bytes == MEDIA_SOURCE_AUDIO_CAP,
              "mse: an audio-only SourceBuffer, 8 MB cap", ranges);
        media_source_buffer_free(&buffer);
        size_t length;
        uint8_t *webm = read_all("vp9-opus.webm", &length);
        media_source_buffer_init(&buffer, MEDIA_FORMAT_WEBM, query_all, NULL);
        status = append(&buffer, webm, length / 2);
        status |= append(&buffer, webm + length / 2, length - length / 2);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && buffer.track_count == 2 && buffer.cap_bytes == MEDIA_SOURCE_VIDEO_CAP && strncmp(ranges, "1: [0, 19", 9) == 0,
              "mse: webm with two tracks, buffered is their intersection", ranges);
        media_source_buffer_free(&buffer);
        free(webm);
    }
    {
        // Errors: a media segment first; a codec the platform does not decode; garbage.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append_segment(&buffer, &video, 0);
        check(status < 0 && buffer.error[0], "mse: a media segment before any init segment is an append error", buffer.error);
        media_source_buffer_free(&buffer);
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_none, NULL);
        status = append(&buffer, video.bytes, video.init_length);
        check(status < 0 && strstr(buffer.error, "avc1") != NULL, "mse: an init segment with a codec nobody decodes", buffer.error);
        media_source_buffer_free(&buffer);
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        static const uint8_t garbage[16] = {0, 0, 0, 4, 'j', 'u', 'n', 'k', 1, 2, 3, 4, 5, 6, 7, 8};
        status = append(&buffer, garbage, sizeof garbage);
        check(status < 0, "mse: a box smaller than its header is an append error", buffer.error);
        media_source_buffer_free(&buffer);
    }
    {
        // abort(): half a segment is forgotten, the next whole one parses.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, video.bytes, video.init_length);
        status |= append(&buffer, video.bytes + video.starts[1], video.lengths[1] / 2);
        media_source_buffer_reset(&buffer);
        status |= append_segment(&buffer, &video, 0);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && strcmp(ranges, "1: [83333, 583333)") == 0 && buffer.input_length == 0, "mse: abort forgets a partial segment",
              ranges);
        media_source_buffer_free(&buffer);
    }
    {
        // Eviction: with a cap of two segments, a third append evicts what is behind the
        // current time; with the current time at the start nothing can go: QuotaExceededError.
        MediaSourceBuffer buffer;
        media_source_buffer_init(&buffer, MEDIA_FORMAT_MP4, query_all, NULL);
        int status = append(&buffer, video.bytes, video.init_length);
        status |= append_segment(&buffer, &video, 0);
        status |= append_segment(&buffer, &video, 1);
        buffer.cap_bytes = media_source_buffer_bytes(&buffer) + 100;
        int refused = media_source_buffer_prepare(&buffer, video.lengths[2], 0) < 0;
        // Current time 12 s past the first frames: everything before 2 s may go.
        buffer.timestamp_offset_us = 0;
        int accepted = media_source_buffer_prepare(&buffer, video.lengths[2], 12000000) == 0;
        status |= append_segment(&buffer, &video, 2);
        describe_ranges(&buffer, ranges, sizeof ranges);
        check(status == 0 && refused && accepted && media_source_buffer_bytes(&buffer) <= buffer.cap_bytes + video.lengths[2] && buffer.evicted_bytes > 0,
              "mse: eviction behind the current time, else QuotaExceededError", ranges);
        media_source_buffer_free(&buffer);
    }
    free(video.bytes);
    free(audio.bytes);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    demux_cases();
    webm_built_cases();
    small_cases();
    mse_cases();
    return check_summary("media");
}
