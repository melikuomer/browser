// What the phone's MediaCodec is handed (#91, src/c/mediacodec_config.h), checked on the host:
// codec strings to MIME type, profile and level (Android's CodecProfileLevel constants), the
// configuration records of the fixtures to csd-N against ffmpeg's own Annex B output, samples
// from length prefixes to start codes, YUV layouts to BGRA, PCM to float.
//
// The ffmpeg oracle for the fixtures (lengths and Adler-32 over the bytes, standard start 1):
//   ffmpeg -i h264-aac.mp4 -map 0:v -c copy -bsf:v h264_mp4toannexb -frames:v 1 -f h264 x.h264
//   ffmpeg -i hevc.mp4 -map 0:v -c copy -bsf:v hevc_mp4toannexb -frames:v 1 -f hevc x.hevc
// split at start codes, every NAL unit behind a 4-byte start code: H.264 SPS (type 7) is csd-0,
// PPS (type 8) csd-1, the rest is the first sample; HEVC's leading VPS, SPS, PPS and SEI (the
// hvcC arrays) are csd-0, the rest the first sample.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "media.h"
#include "mediacodec_config.h"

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

static uint32_t adler32(const uint8_t *data, size_t length)
{
    uint32_t a = 1;
    uint32_t b = 0;
    for (size_t index = 0; index < length; index++) {
        a = (a + data[index]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

static void hex(const uint8_t *bytes, size_t length, char *text, size_t capacity)
{
    size_t at = 0;
    text[0] = 0;
    for (size_t index = 0; index < length && at + 3 < capacity; index++)
        at += (size_t)snprintf(text + at, capacity - at, "%02x", bytes[index]);
}

// ---- codec strings ----------------------------------------------------------------------------------

static void type_case(const char *codec, const char *mime, int32_t profile, int32_t level)
{
    char name[128];
    snprintf(name, sizeof name, "type %s", codec);
    MediacodecType type;
    memset(&type, 0, sizeof type);
    int result = mediacodec_type(codec, &type);
    char detail[200];
    snprintf(detail, sizeof detail, "result %d, %s profile 0x%x level 0x%x", result, result == 0 ? type.mime : "-", (unsigned)type.profile,
             (unsigned)type.level);
    if (!mime)
        check(result == -1, name, detail);
    else
        check(result == 0 && strcmp(type.mime, mime) == 0 && type.profile == profile && type.level == level, name, detail);
}

static void type_cases(void)
{
    // H.264: profile_idc, constraint flags, level_idc in hex. Constrained Baseline asks for
    // Baseline (a Baseline decoder decodes it; not every decoder lists the constrained one).
    type_case("avc1.42E01E", "video/avc", 0x1, 0x100);
    type_case("avc1.42c01e", "video/avc", 0x1, 0x100);
    type_case("avc1.4d401f", "video/avc", 0x2, 0x200);
    type_case("avc1.640028", "video/avc", 0x8, 0x800);
    type_case("avc3.640033", "video/avc", 0x8, 0x8000);
    type_case("avc1.6e0028", "video/avc", 0x10, 0x800);
    type_case("avc1.42000b", "video/avc", 0x1, 0x4);
    type_case("avc1.42100b", "video/avc", 0x1, 0x2);  // level 11 with constraint_set3: 1b
    type_case("avc1.420009", "video/avc", 0x1, 0x2);
    type_case("avc1.640034", "video/avc", 0x8, 0x10000);
    type_case("avc1.53001f", NULL, 0, 0);  // SVC: no Android constant
    type_case("avc1.6400", NULL, 0, 0);
    type_case("avc1.64001g", NULL, 0, 0);
    // HEVC: profile, compatibility, tier+level (level_idc = 30 x level).
    type_case("hvc1.1.6.L93.B0", "video/hevc", 0x1, 0x100);
    type_case("hev1.2.4.L120.B0", "video/hevc", 0x2, 0x400);
    type_case("hvc1.1.6.H150.90", "video/hevc", 0x1, 0x8000);
    type_case("hvc1.1.6.L186.B0", "video/hevc", 0x1, 0x1000000);
    type_case("hvc1.4.10.L120.9D.08", NULL, 0, 0);  // range extensions
    type_case("hvc1.1.6.L94.B0", NULL, 0, 0);       // no such level
    // VP9 and VP8.
    type_case("vp09.00.10.08", "video/x-vnd.on2.vp9", 0x1, 0x1);
    type_case("vp09.00.51.08.01.01.01.01.00", "video/x-vnd.on2.vp9", 0x1, 0x200);
    type_case("vp09.02.10.10.01.01.01.01.00", "video/x-vnd.on2.vp9", 0x4, 0x1);
    type_case("vp09.02.10.10.01.09.16.09.01", NULL, 0, 0);  // PQ
    type_case("vp09.02.10.10.01.09.18.09.01", NULL, 0, 0);  // HLG
    type_case("vp09.00.15.08", NULL, 0, 0);
    type_case("vp9", "video/x-vnd.on2.vp9", -1, -1);
    type_case("vp9.0", "video/x-vnd.on2.vp9", -1, -1);
    type_case("vp8", "video/x-vnd.on2.vp8", -1, -1);
    type_case("vp08.00.10.08", "video/x-vnd.on2.vp8", -1, -1);
    // AV1: level is 1 << seq_level_idx; Main 8 or 10 bit.
    type_case("av01.0.04M.08", "video/av01", 0x1, 0x10);
    type_case("av01.0.08M.10", "video/av01", 0x2, 0x100);
    type_case("av01.0.13H.08", "video/av01", 0x1, 0x2000);
    type_case("av01.0.12M.10.0.110.09.16.09.0", NULL, 0, 0);  // PQ
    type_case("av01.0.12M.10.0.110.01.01.01.0", "video/av01", 0x2, 0x1000);
    type_case("av01.1.04M.08", NULL, 0, 0);  // High
    type_case("av01.0.04M.12", NULL, 0, 0);
    // Audio.
    type_case("mp4a.40.2", "audio/mp4a-latm", 2, -1);
    type_case("mp4a.40.5", "audio/mp4a-latm", 5, -1);
    type_case("mp4a.40.29", "audio/mp4a-latm", 29, -1);
    type_case("mp4a.67", "audio/mp4a-latm", 2, -1);
    type_case("mp4a.40.34", "audio/mpeg", -1, -1);
    type_case("mp4a.69", "audio/mpeg", -1, -1);
    type_case("mp4a.6B", "audio/mpeg", -1, -1);
    type_case("mp3", "audio/mpeg", -1, -1);
    type_case("opus", "audio/opus", -1, -1);
    type_case("vorbis", "audio/vorbis", -1, -1);
    type_case("flac", "audio/flac", -1, -1);
    type_case("ac-3", NULL, 0, 0);
    type_case("", NULL, 0, 0);
}

// ---- codec-specific data -------------------------------------------------------------------------

typedef struct Expected {
    size_t length;
    const uint8_t *bytes;  // NULL: compare length and adler
    uint32_t adler;
} Expected;

static void setup_case(const char *name, const char *codec, const uint8_t *extra, size_t length, int64_t delay_us, int result_expected,
                       uint32_t nal_length_size, uint32_t csd_count, const Expected *csd)
{
    uint8_t storage[8192];
    MediacodecSetup setup;
    memset(&setup, 0, sizeof setup);
    int result = mediacodec_setup(codec, extra, length, delay_us, storage, MEDIACODEC_SETUP_STORAGE(length), &setup);
    char detail[600];
    int at = snprintf(detail, sizeof detail, "result %d, nal %u, %u csd", result, setup.nal_length_size, setup.csd_count);
    int ok = result == result_expected;
    if (result_expected == 0) {
        ok = ok && setup.nal_length_size == nal_length_size && setup.csd_count == csd_count;
        for (uint32_t index = 0; ok && index < csd_count; index++) {
            const Expected *want = &csd[index];
            int same = setup.csd_length[index] == want->length;
            if (same && want->bytes)
                same = memcmp(setup.csd[index], want->bytes, want->length) == 0;
            else if (same)
                same = adler32(setup.csd[index], setup.csd_length[index]) == want->adler;
            if (!same) {
                char text[200];
                hex(setup.csd[index], setup.csd_length[index] < 40 ? setup.csd_length[index] : 40, text, sizeof text);
                at += snprintf(detail + at, sizeof detail - (size_t)at, "; csd-%u: %zu bytes adler %08x %s", index, setup.csd_length[index],
                               adler32(setup.csd[index], setup.csd_length[index]), text);
                ok = 0;
            }
        }
    }
    check(ok, name, detail);
}

// The first track of `kind` in a fixture, demuxed whole, and its first sample's bytes.
typedef struct FixtureTrack {
    uint8_t *file;
    MediaDemuxer demuxer;
    int track;
    uint8_t *sample;
    uint32_t sample_length;
} FixtureTrack;

static int first_sample(void *context, const MediaFrame *frame)
{
    FixtureTrack *fixture = context;
    if ((int)frame->track != fixture->track || fixture->sample)
        return 0;
    const uint8_t *data = frame->data ? frame->data : fixture->file + frame->offset;
    fixture->sample = malloc(frame->length);
    memcpy(fixture->sample, data, frame->length);
    fixture->sample_length = frame->length;
    return 0;
}

static int fixture_track(FixtureTrack *fixture, const char *name, int format, int kind)
{
    memset(fixture, 0, sizeof *fixture);
    size_t length = 0;
    fixture->file = read_all(name, &length);
    media_demux_init(&fixture->demuxer, format, 0);
    fixture->track = -1;
    if (!fixture->file)
        return -1;
    // Tracks first (a header-only pass), then the frames with the track known.
    MediaDemuxer probe;
    media_demux_init(&probe, format, 0);
    MediaDemuxSink none = {NULL, NULL, NULL};
    media_demux_feed(&probe, fixture->file, length, 0, 1, &none);
    for (uint32_t index = 0; index < probe.track_count; index++)
        if (probe.tracks[index].kind == kind && fixture->track < 0)
            fixture->track = (int)index;
    media_demux_free(&probe);
    MediaDemuxSink sink = {fixture, NULL, first_sample};
    long consumed = media_demux_feed(&fixture->demuxer, fixture->file, length, 0, 1, &sink);
    return consumed < 0 || fixture->track < 0 ? -1 : 0;
}

static void fixture_free(FixtureTrack *fixture)
{
    media_demux_free(&fixture->demuxer);
    free(fixture->file);
    free(fixture->sample);
}

static void fixture_cases(void)
{
    char detail[300];
    // H.264 in mp4.
    FixtureTrack fixture;
    int found = fixture_track(&fixture, "h264-aac.mp4", MEDIA_FORMAT_MP4, MEDIA_TRACK_VIDEO);
    check(found == 0 && fixture.sample, "fixture h264-aac.mp4 video track", fixture.demuxer.error);
    if (found == 0 && fixture.sample) {
        const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
        Expected csd[2] = {{29, NULL, 0x5ae40647}, {9, NULL, 0x0a17031f}};
        setup_case("setup h264-aac.mp4 avcC: SPS and PPS as ffmpeg writes them", track->codec, track->extra, track->extra_length, 0, 0, 4, 2,
                   csd);
        long size = mediacodec_annexb(fixture.sample, fixture.sample_length, 4, NULL, 0);
        uint8_t *annexb = malloc(size > 0 ? (size_t)size : 1);
        long written = size > 0 ? mediacodec_annexb(fixture.sample, fixture.sample_length, 4, annexb, (size_t)size) : -1;
        snprintf(detail, sizeof detail, "size %ld, written %ld, adler %08x", size, written, written > 0 ? adler32(annexb, (size_t)written) : 0);
        check(size == 1900 && written == 1900 && adler32(annexb, 1900) == 0xa80a43a5, "annexb h264-aac.mp4 first sample (SEI, IDR) as ffmpeg's",
              detail);
        free(annexb);
    }
    fixture_free(&fixture);
    // HEVC in mp4.
    found = fixture_track(&fixture, "hevc.mp4", MEDIA_FORMAT_MP4, MEDIA_TRACK_VIDEO);
    check(found == 0 && fixture.sample, "fixture hevc.mp4 video track", fixture.demuxer.error);
    if (found == 0 && fixture.sample) {
        const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
        Expected csd[1] = {{2380, NULL, 0xa92d3326}};
        setup_case("setup hevc.mp4 hvcC: VPS, SPS, PPS and SEI as ffmpeg writes them", track->codec, track->extra, track->extra_length, 0, 0, 4,
                   1, csd);
        long size = mediacodec_annexb(fixture.sample, fixture.sample_length, 4, NULL, 0);
        uint8_t *annexb = malloc(size > 0 ? (size_t)size : 1);
        long written = size > 0 ? mediacodec_annexb(fixture.sample, fixture.sample_length, 4, annexb, (size_t)size) : -1;
        snprintf(detail, sizeof detail, "size %ld, written %ld, adler %08x", size, written, written > 0 ? adler32(annexb, (size_t)written) : 0);
        check(size == 1529 && written == 1529 && adler32(annexb, 1529) == 0xa7b0eb6f, "annexb hevc.mp4 first sample as ffmpeg's", detail);
        free(annexb);
    }
    fixture_free(&fixture);
    // AV1 (mp4 and WebM): the av1C record itself.
    const char *av1_files[2] = {"av1.mp4", "av1.webm"};
    for (int file = 0; file < 2; file++) {
        found = fixture_track(&fixture, av1_files[file], file == 0 ? MEDIA_FORMAT_MP4 : MEDIA_FORMAT_WEBM, MEDIA_TRACK_VIDEO);
        if (found == 0) {
            const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
            Expected csd[1] = {{track->extra_length, track->extra, 0}};
            char name[96];
            snprintf(name, sizeof name, "setup %s av1C as csd-0", av1_files[file]);
            setup_case(name, track->codec, track->extra, track->extra_length, 0, 0, 0, 1, csd);
        } else {
            check(0, "fixture av1 video track", fixture.demuxer.error);
        }
        fixture_free(&fixture);
    }
    // AAC in mp4: the AudioSpecificConfig.
    found = fixture_track(&fixture, "aac-frag.mp4", MEDIA_FORMAT_MP4, MEDIA_TRACK_AUDIO);
    if (found == 0) {
        const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
        Expected csd[1] = {{track->extra_length, track->extra, 0}};
        setup_case("setup aac-frag.mp4 AudioSpecificConfig as csd-0", track->codec, track->extra, track->extra_length, 0, 0, 0, 1, csd);
    } else {
        check(0, "fixture aac-frag.mp4 audio track", fixture.demuxer.error);
    }
    fixture_free(&fixture);
    // Opus in WebM: the OpusHead, then the codec delay and the 80 ms seek pre-roll in ns.
    found = fixture_track(&fixture, "vp9-opus.webm", MEDIA_FORMAT_WEBM, MEDIA_TRACK_AUDIO);
    if (found == 0) {
        const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
        uint64_t delay_ns = (uint64_t)track->codec_delay_us * 1000;
        uint8_t delay[8];
        for (int byte = 0; byte < 8; byte++)
            delay[byte] = (uint8_t)(delay_ns >> (8 * byte));
        static const uint8_t preroll[8] = {0x00, 0xb4, 0xc4, 0x04, 0, 0, 0, 0};
        Expected csd[3] = {{track->extra_length, track->extra, 0}, {8, delay, 0}, {8, preroll, 0}};
        snprintf(detail, sizeof detail, "setup vp9-opus.webm OpusHead, delay %lld us", (long long)track->codec_delay_us);
        setup_case(detail, track->codec, track->extra, track->extra_length, track->codec_delay_us, 0, 0, 3, csd);
        check(track->codec_delay_us > 0 && track->extra_length >= 19 && memcmp(track->extra, "OpusHead", 8) == 0,
              "fixture vp9-opus.webm has an OpusHead and a codec delay", NULL);
    } else {
        check(0, "fixture vp9-opus.webm audio track", fixture.demuxer.error);
    }
    fixture_free(&fixture);
    // VP9 in WebM without CodecPrivate: nothing to hand over.
    found = fixture_track(&fixture, "vp9-opus.webm", MEDIA_FORMAT_WEBM, MEDIA_TRACK_VIDEO);
    if (found == 0) {
        const MediaTrackConfig *track = &fixture.demuxer.tracks[fixture.track];
        setup_case("setup vp9-opus.webm VP9 without CodecPrivate: no csd", track->codec, track->extra, track->extra_length, 0, 0, 0, 0, NULL);
    } else {
        check(0, "fixture vp9-opus.webm video track", fixture.demuxer.error);
    }
    fixture_free(&fixture);
}

static void built_setup_cases(void)
{
    // avcC: version 1, High 3.1, 4-byte lengths (0xFF), one SPS, one PPS.
    static const uint8_t avcc[] = {0x01, 0x64, 0x00, 0x1f, 0xff, 0xe1, 0x00, 0x04, 0x67, 0x64, 0x00, 0x1f, 0x01, 0x00, 0x03, 0x68, 0xee, 0x3c};
    static const uint8_t avcc_sps[] = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x1f};
    static const uint8_t avcc_pps[] = {0, 0, 0, 1, 0x68, 0xee, 0x3c};
    Expected avc[2] = {{sizeof avcc_sps, avcc_sps, 0}, {sizeof avcc_pps, avcc_pps, 0}};
    setup_case("setup avcC one SPS one PPS", "avc1.64001f", avcc, sizeof avcc, 0, 0, 4, 2, avc);
    // Two SPS, 2-byte lengths (lengthSizeMinusOne 1), two PPS.
    static const uint8_t avcc_two[] = {0x01, 0x42, 0xc0, 0x1e, 0xfd, 0xe2, 0x00, 0x02, 0x67, 0x42, 0x00, 0x01, 0x67,
                                       0x02, 0x00, 0x02, 0x68, 0xce, 0x00, 0x01, 0x68};
    static const uint8_t two_sps[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x67};
    static const uint8_t two_pps[] = {0, 0, 0, 1, 0x68, 0xce, 0, 0, 0, 1, 0x68};
    Expected two[2] = {{sizeof two_sps, two_sps, 0}, {sizeof two_pps, two_pps, 0}};
    setup_case("setup avcC two SPS two PPS 2-byte lengths", "avc1.42c01e", avcc_two, sizeof avcc_two, 0, 0, 2, 2, two);
    // avc3 with the parameter sets in band: no SPS, no PPS.
    static const uint8_t avcc_empty[] = {0x01, 0x64, 0x00, 0x1f, 0xff, 0xe0, 0x00};
    setup_case("setup avcC no parameter sets (avc3)", "avc3.64001f", avcc_empty, sizeof avcc_empty, 0, 0, 4, 0, NULL);
    static const uint8_t avcc_short[] = {0x01, 0x64, 0x00, 0x1f, 0xff, 0xe1, 0x00, 0x09, 0x67, 0x64};
    setup_case("setup avcC SPS length past the record", "avc1.64001f", avcc_short, sizeof avcc_short, 0, -1, 0, 0, NULL);
    static const uint8_t avcc_three[] = {0x01, 0x64, 0x00, 0x1f, 0xfe, 0xe0, 0x00};
    setup_case("setup avcC 3-byte lengths refused", "avc1.64001f", avcc_three, sizeof avcc_three, 0, -1, 0, 0, NULL);
    static const uint8_t avcc_version[] = {0x02, 0x64, 0x00, 0x1f, 0xff, 0xe0, 0x00};
    setup_case("setup avcC version 2 refused", "avc1.64001f", avcc_version, sizeof avcc_version, 0, -1, 0, 0, NULL);
    setup_case("setup avc1 without avcC refused", "avc1.64001f", NULL, 0, 0, -1, 0, 0, NULL);
    // hvcC: 22 header bytes (lengthSizeMinusOne 3 in byte 21), 3 arrays of one NAL each.
    uint8_t hvcc[64];
    memset(hvcc, 0, sizeof hvcc);
    hvcc[0] = 1;
    hvcc[21] = 0x0f;
    size_t at = 22;
    hvcc[at++] = 3;
    static const uint8_t nal_types[3] = {32, 33, 34};
    for (int array = 0; array < 3; array++) {
        hvcc[at++] = (uint8_t)(0x80 | nal_types[array]);
        hvcc[at++] = 0;
        hvcc[at++] = 1;
        hvcc[at++] = 0;
        hvcc[at++] = 3;
        hvcc[at++] = (uint8_t)(nal_types[array] << 1);
        hvcc[at++] = 0x01;
        hvcc[at++] = (uint8_t)(0xa0 + array);
    }
    static const uint8_t hevc_csd[] = {0, 0, 0, 1, 0x40, 0x01, 0xa0, 0, 0, 0, 1, 0x42, 0x01, 0xa1, 0, 0, 0, 1, 0x44, 0x01, 0xa2};
    Expected hevc[1] = {{sizeof hevc_csd, hevc_csd, 0}};
    setup_case("setup hvcC VPS SPS PPS", "hvc1.1.6.L93.B0", hvcc, at, 0, 0, 4, 1, hevc);
    setup_case("setup hvcC array past the record", "hvc1.1.6.L93.B0", hvcc, at - 1, 0, -1, 0, 0, NULL);
    // av1C must start with its marker and version (0x81).
    static const uint8_t av1c_bad[] = {0x01, 0x04, 0x0c, 0x00};
    setup_case("setup av1C without its marker refused", "av01.0.04M.08", av1c_bad, sizeof av1c_bad, 0, -1, 0, 0, NULL);
    // vpcC (version 1): profile 0, level 31, 8-bit, 4:2:0 colocated -> WebM CodecPrivate.
    static const uint8_t vpcc[] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x82, 0x01, 0x01, 0x01, 0x00, 0x00};
    static const uint8_t vp9_private[] = {0x01, 0x01, 0x00, 0x02, 0x01, 0x1f, 0x03, 0x01, 0x08, 0x04, 0x01, 0x01};
    Expected vp9[1] = {{sizeof vp9_private, vp9_private, 0}};
    setup_case("setup vpcC to CodecPrivate", "vp09.00.31.08", vpcc, sizeof vpcc, 0, 0, 0, 1, vp9);
    static const uint8_t vpcc_ten[] = {0x01, 0x00, 0x00, 0x00, 0x02, 0x28, 0xa2, 0x09, 0x10, 0x09, 0x00, 0x00};
    static const uint8_t vp9_ten[] = {0x01, 0x01, 0x02, 0x02, 0x01, 0x28, 0x03, 0x01, 0x0a, 0x04, 0x01, 0x01};
    Expected vp9_ten_expected[1] = {{sizeof vp9_ten, vp9_ten, 0}};
    setup_case("setup vpcC profile 2 10-bit", "vp09.02.40.10", vpcc_ten, sizeof vpcc_ten, 0, 0, 0, 1, vp9_ten_expected);
    // WebM's VP9 CodecPrivate goes as it is.
    Expected webm_vp9[1] = {{sizeof vp9_private, vp9_private, 0}};
    setup_case("setup WebM VP9 CodecPrivate as it is", "vp9", vp9_private, sizeof vp9_private, 0, 0, 0, 1, webm_vp9);
    setup_case("setup vp8: no csd", "vp8", NULL, 0, 0, 0, 0, 0, NULL);
    setup_case("setup mp3: no csd", "mp3", NULL, 0, 0, 0, 0, 0, NULL);
    static const uint8_t asc[] = {0x12, 0x10};
    Expected aac[1] = {{2, asc, 0}};
    setup_case("setup AudioSpecificConfig", "mp4a.40.2", asc, sizeof asc, 0, 0, 0, 1, aac);
    setup_case("setup AAC without its config refused", "mp4a.40.2", NULL, 0, 0, -1, 0, 0, NULL);
    // Opus: 6.5 ms of codec delay = 6 500 000 ns.
    static const uint8_t opus_head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0, 0, 0};
    static const uint8_t delay[8] = {0xa0, 0x2e, 0x63, 0x00, 0, 0, 0, 0};
    static const uint8_t preroll[8] = {0x00, 0xb4, 0xc4, 0x04, 0, 0, 0, 0};
    Expected opus[3] = {{19, opus_head, 0}, {8, delay, 0}, {8, preroll, 0}};
    setup_case("setup OpusHead, delay, 80 ms pre-roll", "opus", opus_head, sizeof opus_head, 6500, 0, 0, 3, opus);
    setup_case("setup Opus without OpusHead refused", "opus", asc, sizeof asc, 0, -1, 0, 0, NULL);
    // Vorbis: Xiph lacing, count - 1 = 2, then the first two sizes (31 and 7); the setup header
    // is the rest.
    uint8_t vorbis[64];
    size_t vorbis_length = 0;
    vorbis[vorbis_length++] = 2;
    vorbis[vorbis_length++] = 30;
    vorbis[vorbis_length++] = 7;
    uint8_t identification[30];
    memset(identification, 0x11, sizeof identification);
    identification[0] = 1;
    memcpy(identification + 1, "vorbis", 6);
    memcpy(vorbis + vorbis_length, identification, 30);
    vorbis_length += 30;
    static const uint8_t comment[7] = {3, 'v', 'o', 'r', 'b', 'i', 's'};
    memcpy(vorbis + vorbis_length, comment, 7);
    vorbis_length += 7;
    static const uint8_t setup_header[9] = {5, 'v', 'o', 'r', 'b', 'i', 's', 0x42, 0x43};
    memcpy(vorbis + vorbis_length, setup_header, 9);
    vorbis_length += 9;
    Expected vorbis_csd[2] = {{30, identification, 0}, {9, setup_header, 0}};
    setup_case("setup Vorbis headers from Xiph lacing", "vorbis", vorbis, vorbis_length, 0, 0, 0, 2, vorbis_csd);
    setup_case("setup Vorbis lacing past the record", "vorbis", vorbis, 20, 0, -1, 0, 0, NULL);
    static const uint8_t flac[] = {'f', 'L', 'a', 'C', 0x80, 0x00, 0x00, 0x02, 0x12, 0x00};
    Expected flac_csd[1] = {{sizeof flac, flac, 0}};
    setup_case("setup FLAC fLaC and metadata", "flac", flac, sizeof flac, 0, 0, 0, 1, flac_csd);
    setup_case("setup unknown codec refused", "ac-3", asc, sizeof asc, 0, -1, 0, 0, NULL);
}

// ---- samples ------------------------------------------------------------------------------------------

static void annexb_case(const char *name, const uint8_t *sample, size_t length, uint32_t nal_length_size, long expected_size,
                        const uint8_t *expected)
{
    long size = mediacodec_annexb(sample, length, nal_length_size, NULL, 0);
    uint8_t output[64];
    long written = size > 0 && size <= (long)sizeof output ? mediacodec_annexb(sample, length, nal_length_size, output, sizeof output) : size;
    char detail[200];
    char text[140];
    hex(output, written > 0 && written <= 64 ? (size_t)written : 0, text, sizeof text);
    snprintf(detail, sizeof detail, "size %ld written %ld: %s", size, written, text);
    int ok = size == expected_size && written == expected_size;
    if (ok && expected && expected_size > 0)
        ok = memcmp(output, expected, (size_t)expected_size) == 0;
    check(ok, name, detail);
}

static void annexb_cases(void)
{
    static const uint8_t four[] = {0, 0, 0, 2, 0x65, 0x88, 0, 0, 0, 1, 0x06};
    static const uint8_t four_out[] = {0, 0, 0, 1, 0x65, 0x88, 0, 0, 0, 1, 0x06};
    annexb_case("annexb 4-byte lengths", four, sizeof four, 4, sizeof four_out, four_out);
    static const uint8_t two[] = {0, 2, 0x65, 0x88, 0, 1, 0x06};
    annexb_case("annexb 2-byte lengths grow", two, sizeof two, 2, sizeof four_out, four_out);
    static const uint8_t one[] = {2, 0x65, 0x88, 1, 0x06};
    annexb_case("annexb 1-byte lengths grow", one, sizeof one, 1, sizeof four_out, four_out);
    static const uint8_t past[] = {0, 0, 0, 9, 0x65, 0x88};
    annexb_case("annexb length past the sample refused", past, sizeof past, 4, -1, NULL);
    static const uint8_t torn[] = {0, 0, 0, 1, 0x65, 0, 0};
    annexb_case("annexb a torn length refused", torn, sizeof torn, 4, -1, NULL);
    static const uint8_t empty_nal[] = {0, 0, 0, 0, 0, 0, 0, 1, 0x06};
    static const uint8_t empty_out[] = {0, 0, 0, 1, 0x06};
    annexb_case("annexb an empty NAL unit is dropped", empty_nal, sizeof empty_nal, 4, sizeof empty_out, empty_out);
    annexb_case("annexb 3-byte lengths refused", four, sizeof four, 3, -1, NULL);
    uint8_t small[4];
    long result = mediacodec_annexb(four, sizeof four, 4, small, sizeof small);
    char detail[64];
    snprintf(detail, sizeof detail, "result %ld", result);
    check(result == -1, "annexb output too small refused", detail);
}

// ---- pictures -------------------------------------------------------------------------------------

static int near(int value, int expected, int slack)
{
    return value >= expected - slack && value <= expected + slack;
}

static void picture_cases(void)
{
    char detail[200];
    // A 4x2 I420 picture with 6-byte rows (stride padding), limited range BT.601: left half
    // white (Y 235), right half red (Y 81, Cb 90, Cr 240).
    uint8_t i420[6 * 2 + 3 * 1 * 2];
    memset(i420, 0, sizeof i420);
    for (int row = 0; row < 2; row++) {
        i420[row * 6 + 0] = 235;
        i420[row * 6 + 1] = 235;
        i420[row * 6 + 2] = 81;
        i420[row * 6 + 3] = 81;
    }
    uint8_t *u = i420 + 12;
    uint8_t *v = i420 + 15;
    u[0] = 128;
    u[1] = 90;
    v[0] = 128;
    v[1] = 240;
    MediacodecPicture picture;
    int result = mediacodec_picture_from_color_format(19, 4, 2, 6, 2, &picture);
    snprintf(detail, sizeof detail, "result %d, U at %u step %d row %d, V at %u", result, picture.planes[1].offset, picture.planes[1].column_step,
             picture.planes[1].row_step, picture.planes[2].offset);
    check(result == 0 && picture.planes[0].offset == 0 && picture.planes[0].row_step == 6 && picture.planes[1].offset == 12 &&
              picture.planes[1].column_step == 1 && picture.planes[1].row_step == 3 && picture.planes[2].offset == 15,
          "picture I420 layout from color format 19", detail);
    uint8_t bgra[4 * 2 * 4];
    memset(bgra, 0, sizeof bgra);
    result = mediacodec_picture_to_bgra(i420, sizeof i420, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, bgra, 16);
    snprintf(detail, sizeof detail, "result %d, white %d %d %d %d, red %d %d %d %d", result, bgra[0], bgra[1], bgra[2], bgra[3], bgra[8], bgra[9],
             bgra[10], bgra[11]);
    check(result == 0 && near(bgra[0], 255, 1) && near(bgra[1], 255, 1) && near(bgra[2], 255, 1) && bgra[3] == 255 && near(bgra[8], 0, 3) &&
              near(bgra[9], 0, 3) && near(bgra[10], 255, 3) && bgra[11] == 255 && near(bgra[16 + 10], 255, 3),
          "picture I420 BT.601 limited: white and red", detail);
    // Crop: the right half only, into a 2-pixel-wide output.
    uint8_t cropped[2 * 2 * 4];
    result = mediacodec_picture_to_bgra(i420, sizeof i420, &picture, 2, 0, 2, 2, MEDIACODEC_MATRIX_BT601, 0, cropped, 8);
    snprintf(detail, sizeof detail, "result %d, %d %d %d", result, cropped[0], cropped[1], cropped[2]);
    check(result == 0 && near(cropped[0], 0, 3) && near(cropped[2], 255, 3) && near(cropped[8 + 2], 255, 3), "picture crop to the red half",
          detail);
    // The same picture as NV12: interleaved Cb Cr after the luma.
    uint8_t nv12[6 * 2 + 6];
    memcpy(nv12, i420, 12);
    memset(nv12 + 12, 0, 6);
    nv12[12] = 128;
    nv12[13] = 128;
    nv12[14] = 90;
    nv12[15] = 240;
    result = mediacodec_picture_from_color_format(21, 4, 2, 6, 2, &picture);
    uint8_t from_nv12[4 * 2 * 4];
    int converted = result == 0 ? mediacodec_picture_to_bgra(nv12, sizeof nv12, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, from_nv12, 16) : -1;
    snprintf(detail, sizeof detail, "layout %d convert %d", result, converted);
    check(result == 0 && converted == 0 && memcmp(from_nv12, bgra, sizeof bgra) == 0, "picture NV12 gives the I420 result", detail);
    // Full range: Y 255 is white, Y 0 black; BT.709 limited red is Y 63, Cb 102, Cr 240.
    uint8_t gray[6 * 2 + 6];
    memset(gray, 128, sizeof gray);
    gray[0] = 0;
    gray[1] = 255;
    result = mediacodec_picture_from_color_format(19, 4, 2, 6, 2, &picture);
    uint8_t full[4 * 2 * 4];
    converted = mediacodec_picture_to_bgra(gray, sizeof gray, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT709, 1, full, 16);
    snprintf(detail, sizeof detail, "convert %d: %d %d", converted, full[0], full[4]);
    check(converted == 0 && full[0] == 0 && full[4] == 255, "picture full range black and white", detail);
    uint8_t red709[6 * 2 + 6];
    memset(red709, 63, 12);
    for (int index = 0; index < 3; index++) {
        red709[12 + index] = 102;
        red709[15 + index] = 240;
    }
    converted = mediacodec_picture_to_bgra(red709, sizeof red709, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT709, 0, full, 16);
    snprintf(detail, sizeof detail, "convert %d: %d %d %d", converted, full[0], full[1], full[2]);
    check(converted == 0 && near(full[0], 0, 3) && near(full[1], 0, 3) && near(full[2], 255, 3), "picture BT.709 limited red", detail);
    // A buffer too short for its layout is refused, never read past (the last byte read is V's
    // second sample at 16; byte 17 is row padding).
    converted = mediacodec_picture_to_bgra(i420, 16, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, bgra, 16);
    check(converted == -1, "picture buffer shorter than its layout refused", NULL);
    converted = mediacodec_picture_to_bgra(i420, sizeof i420, &picture, 2, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, bgra, 16);
    check(converted == -1, "picture crop outside the picture refused", NULL);
    check(mediacodec_picture_from_color_format(0x7f000789, 4, 2, 6, 2, &picture) == -1, "picture unknown color format refused", NULL);
    // Qualcomm's linear NV12 (0x7FA30C04): stride and slice height as the format says.
    result = mediacodec_picture_from_color_format(0x7FA30C04, 4, 2, 128, 32, &picture);
    snprintf(detail, sizeof detail, "result %d, chroma at %u step %d row %d", result, picture.planes[1].offset, picture.planes[1].column_step,
             picture.planes[1].row_step);
    check(result == 0 && picture.planes[1].offset == 128 * 32 && picture.planes[1].column_step == 2 && picture.planes[2].offset == 128 * 32 + 1,
          "picture Qualcomm NV12 with padded rows", detail);
    // MediaImage2 bytes (native endian): type 1 (YUV), 3 planes, 4x2, 8 bits, I420 as above.
    uint32_t image[26];
    memset(image, 0, sizeof image);
    image[0] = 1;
    image[1] = 3;
    image[2] = 4;
    image[3] = 2;
    image[4] = 8;
    image[5] = 8;
    uint32_t planes[3][5] = {{0, 1, 6, 1, 1}, {12, 1, 3, 2, 2}, {15, 1, 3, 2, 2}};
    for (int plane = 0; plane < 3; plane++)
        memcpy(&image[6 + plane * 5], planes[plane], sizeof planes[plane]);
    result = mediacodec_picture_from_image((const uint8_t *)image, sizeof image, &picture);
    converted = result == 0 ? mediacodec_picture_to_bgra(i420, sizeof i420, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, full, 16) : -1;
    snprintf(detail, sizeof detail, "layout %d convert %d", result, converted);
    check(result == 0 && converted == 0 && memcmp(full, bgra, sizeof bgra) == 0, "picture from MediaImage2 (I420) gives the same pixels", detail);
    image[1] = 1;
    check(mediacodec_picture_from_image((const uint8_t *)image, sizeof image, &picture) == -1, "picture MediaImage2 with one plane refused", NULL);
    image[1] = 3;
    image[6 + 5 + 3] = 1;
    check(mediacodec_picture_from_image((const uint8_t *)image, sizeof image, &picture) == -1, "picture MediaImage2 with chroma not halved both ways refused", NULL);
    check(mediacodec_picture_from_image((const uint8_t *)image, 20, &picture) == -1, "picture short MediaImage2 refused", NULL);
    // 16-bit containers (P010-style): little-endian, the high byte carries the value.
    uint16_t wide[6 * 2 + 6];
    for (int index = 0; index < 6 * 2 + 6; index++)
        wide[index] = (uint16_t)(128 << 8);
    wide[0] = (uint16_t)(235 << 8);
    memset(image, 0, sizeof image);
    image[0] = 1;
    image[1] = 3;
    image[2] = 4;
    image[3] = 2;
    image[4] = 10;
    image[5] = 16;
    uint32_t wide_planes[3][5] = {{0, 2, 12, 1, 1}, {24, 4, 12, 2, 2}, {26, 4, 12, 2, 2}};
    for (int plane = 0; plane < 3; plane++)
        memcpy(&image[6 + plane * 5], wide_planes[plane], sizeof wide_planes[plane]);
    result = mediacodec_picture_from_image((const uint8_t *)image, sizeof image, &picture);
    converted = result == 0 ? mediacodec_picture_to_bgra((const uint8_t *)wide, sizeof wide, &picture, 0, 0, 4, 2, MEDIACODEC_MATRIX_BT601, 0, full, 16)
                            : -1;
    snprintf(detail, sizeof detail, "layout %d (%u bytes per sample) convert %d: %d %d", result, picture.bytes_per_sample, converted, full[0],
             full[4]);
    check(result == 0 && picture.bytes_per_sample == 2 && converted == 0 && near(full[0], 255, 1) && near(full[4], 130, 2),
          "picture 16-bit samples use the high byte", detail);
}

// ---- PCM ------------------------------------------------------------------------------------------

static void pcm_cases(void)
{
    char detail[200];
    int16_t s16[4] = {32767, -32768, 0, 16384};
    float output[16];
    uint32_t channels = 0;
    long frames = mediacodec_pcm_to_float((const uint8_t *)s16, sizeof s16, MEDIACODEC_PCM_16BIT, 2, output, 8, &channels);
    snprintf(detail, sizeof detail, "frames %ld channels %u: %f %f %f %f", frames, channels, output[0], output[1], output[2], output[3]);
    check(frames == 2 && channels == 2 && fabsf(output[0] - 1.0f) < 0.001f && output[1] == -1.0f && output[2] == 0.0f &&
              fabsf(output[3] - 0.5f) < 0.001f,
          "pcm 16-bit stereo to float", detail);
    float floats[2] = {0.25f, -0.75f};
    frames = mediacodec_pcm_to_float((const uint8_t *)floats, sizeof floats, MEDIACODEC_PCM_FLOAT, 1, output, 8, &channels);
    check(frames == 2 && channels == 1 && output[0] == 0.25f && output[1] == -0.75f, "pcm float mono as it is", NULL);
    // 5.1 (FL FR FC LFE BL BR) to stereo: centre and backs at -3 dB, LFE dropped, scaled so a
    // full-scale frame cannot clip.
    float six[6] = {0.5f, 0.0f, 0.2f, 0.9f, 0.0f, 0.4f};
    frames = mediacodec_pcm_to_float((const uint8_t *)six, sizeof six, MEDIACODEC_PCM_FLOAT, 6, output, 8, &channels);
    float scale = 1.0f / (1.0f + 0.70710678f + 0.70710678f);
    float left = (0.5f + 0.70710678f * 0.2f) * scale;
    float right = (0.70710678f * 0.2f + 0.70710678f * 0.4f) * scale;
    snprintf(detail, sizeof detail, "frames %ld channels %u: %f %f (want %f %f)", frames, channels, output[0], output[1], left, right);
    check(frames == 1 && channels == 2 && fabsf(output[0] - left) < 0.001f && fabsf(output[1] - right) < 0.001f, "pcm 5.1 mixed down to stereo",
          detail);
    uint8_t eight[2] = {255, 0};
    frames = mediacodec_pcm_to_float(eight, 2, MEDIACODEC_PCM_8BIT, 1, output, 8, &channels);
    check(frames == 2 && output[0] > 0.98f && output[1] == -1.0f, "pcm 8-bit unsigned", NULL);
    uint8_t packed[3] = {0x00, 0x00, 0x40};
    frames = mediacodec_pcm_to_float(packed, 3, MEDIACODEC_PCM_24BIT_PACKED, 1, output, 8, &channels);
    check(frames == 1 && fabsf(output[0] - 0.5f) < 0.001f, "pcm 24-bit packed", NULL);
    frames = mediacodec_pcm_to_float((const uint8_t *)s16, sizeof s16, MEDIACODEC_PCM_16BIT, 2, output, 1, &channels);
    check(frames == 1, "pcm stops at the output's capacity", NULL);
    check(mediacodec_pcm_to_float((const uint8_t *)s16, sizeof s16, 99, 2, output, 8, &channels) == -1, "pcm unknown encoding refused", NULL);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    type_cases();
    built_setup_cases();
    fixture_cases();
    annexb_cases();
    picture_cases();
    pcm_cases();
    return check_summary("mediacodec");
}
