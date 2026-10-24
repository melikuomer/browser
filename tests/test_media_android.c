// The phone's media platform (#91, src/c/media_android.c) on the fake NDK (tests/fake_ndk):
// the calls in the order the core makes them (media_player.c), and the contracts a real codec
// enforces by stalling or failing: every output buffer handed back once, no more pictures held
// than platform.h allows (the core drops pictures before a seek target without a word), a
// flush voiding old handles, the end of stream reaching the codec even when its inputs were
// full, windows and the skin's surfaces released, the audio clock never going back.
// What it cannot say: whether a real decoder, AAudio and a TextureView behave like the fake.
// That is the phone checklist's (NOTES.md "#91").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "fake_ndk.h"
#include "media_android.h"

static AndroidMedia media;

static void start(int store)
{
    fake_ndk_reset();
    fake_store = store;
    android_media_init(&media, fake_env, fake_vm, fake_skin);
}

static FakeCodec *last_codec(void)
{
    return fake_codec_count > 0 ? fake_codecs[fake_codec_count - 1] : NULL;
}

// avcC: High 3.1, 4-byte lengths, one SPS, one PPS.
static const uint8_t avcc[] = {0x01, 0x64, 0x00, 0x1f, 0xff, 0xe1, 0x00, 0x04, 0x67, 0x64, 0x00, 0x1f, 0x01, 0x00, 0x03, 0x68, 0xee, 0x3c};

static uint64_t open_video(uint32_t surface)
{
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 1;
    config.codec = "avc1.64001f";
    config.extra = avcc;
    config.extra_length = sizeof avcc;
    config.width = 64;
    config.height = 48;
    config.surface = surface;
    return android_media_decoder_open(&media, &config);
}

// One length-prefixed IDR-ish NAL per sample.
static int feed(uint64_t decoder, int64_t pts)
{
    static const uint8_t sample[] = {0, 0, 0, 3, 0x65, 0x88, 0x84};
    PlatformMediaSample input;
    memset(&input, 0, sizeof input);
    input.bytes = sample;
    input.length = sizeof sample;
    input.pts_us = pts;
    input.dts_us = pts;
    input.duration_us = 33333;
    return android_media_decoder_feed(&media, decoder, &input);
}

static void support_cases(void)
{
    char detail[200];
    start(1);
    // c2.fake.avc does Baseline, Main and High up to 4.2; the secure decoder ahead of it in
    // the store (up to 6.2) must be skipped, not counted.
    static const struct {
        const char *codec;
        int expected;
    } cases[] = {
        {"avc1.640028", 1}, {"avc1.42e01e", 1}, {"avc1.640033", 0}, {"avc1.6e0028", 0}, {"vp09.00.10.08", 1},       {"vp09.01.10.08", 0},
        {"opus", 1},        {"mp4a.40.2", 1},   {"hvc1.1.6.L93.B0", 0}, {"vp09.02.10.10.01.09.16.09.01", 0}, {"ac-3", 0},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        int answer = android_media_supports(&media, cases[index].codec);
        snprintf(detail, sizeof detail, "supports(%s) = %d", cases[index].codec, answer);
        char name[96];
        snprintf(name, sizeof name, "store answers %s", cases[index].codec);
        check(answer == cases[index].expected, name, detail);
    }
    android_media_free(&media);
    // Below API 36 with no MediaCodecList to ask (the host has no framework classes): no.
    start(0);
    int answer = android_media_supports(&media, "avc1.640028");
    char status[600];
    android_media_status(&media, status, sizeof status);
    check(answer == 0 && strstr(status, "type only") != NULL, "no store and no codec list: nothing claimed", status);
    android_media_free(&media);
}

static void surface_cases(void)
{
    char detail[400];
    start(1);
    uint64_t decoder = open_video(5);
    FakeCodec *codec = last_codec();
    snprintf(detail, sizeof detail, "decoder %llu, codec %s window %p csd %d, window references %d", (unsigned long long)decoder,
             codec ? codec->name : "-", codec ? codec->window : NULL, codec ? codec->csd_count : -1, fake_window_references);
    check(decoder != 0 && codec && strcmp(codec->name, "c2.fake.avc") == 0 && codec->window && codec->csd_count == 2 && fake_window_references == 1,
          "open: the store's non-secure decoder, on the skin's surface, SPS and PPS as csd", detail);
    if (!decoder || !codec)
        return;
    // Decode order with B-frames: presentation order comes out.
    static const int64_t order[12] = {0, 99999, 33333, 66666, 199998, 133332, 166665, 299997, 233331, 266664, 333330, 366663};
    for (int index = 0; index < 12; index++)
        feed(decoder, order[index]);
    static const uint8_t annexb[7] = {0, 0, 0, 1, 0x65, 0x88, 0x84};
    check(memcmp(codec->first_input, annexb, 7) == 0, "samples reach the codec with start codes", NULL);
    // Take every output without showing any (the core decoding up to a seek target): the
    // platform must let the oldest go, or a codec with few output buffers stalls for good. The
    // fake reorders by two, so ten of the twelve come out before more input or the end.
    uint64_t handles[12];
    int64_t times[12];
    int taken = 0;
    for (int attempt = 0; attempt < 40 && taken < 12; attempt++) {
        PlatformMediaOutput output;
        int result = android_media_decoder_output(&media, decoder, &output);
        if (result == 1) {
            handles[taken] = output.surface;
            times[taken] = output.pts_us;
            taken++;
        }
    }
    AndroidDecoder *slot = &media.decoders[decoder - 1];
    int sorted = 1;
    for (int index = 1; index < taken; index++)
        sorted &= times[index] > times[index - 1];
    snprintf(detail, sizeof detail, "taken %d, sorted %d, held %u, codec stalls %d, unrendered %d, bad releases %d", taken, sorted, slot->held_count,
             codec->stalls, codec->released_unrendered, codec->bad_releases);
    check(taken == 10 && sorted && slot->held_count == PLATFORM_MEDIA_HELD_FRAMES && codec->stalls == 0 && codec->released_unrendered == 6 &&
              codec->bad_releases == 0,
          "unshown pictures: at most four held, the codec never stalls", detail);
    // Showing the newest renders it and lets the three older ones go.
    android_media_video_frame(&media, 5, NULL, 64, 48, 0, handles[9]);
    snprintf(detail, sizeof detail, "rendered %d (last %lld), unrendered %d, held %u, shown calls %d", codec->rendered_count,
             codec->rendered_count ? (long long)codec->rendered[codec->rendered_count - 1] : -1LL, codec->released_unrendered, slot->held_count,
             fake_video_shown_count);
    check(taken == 10 && codec->rendered_count == 1 && codec->rendered[0] == times[9] && codec->released_unrendered == 9 && slot->held_count == 0 &&
              fake_video_shown_count == 1,
          "video_frame renders its picture and lets the older ones go", detail);
    // A handle already let go is nothing now.
    android_media_video_frame(&media, 5, NULL, 64, 48, 0, handles[2]);
    check(codec->bad_releases == 0 && codec->rendered_count == 1, "a handle let go earlier is ignored", NULL);
    // A flush voids the handles out before it.
    feed(decoder, 400000);
    feed(decoder, 433333);
    feed(decoder, 466666);
    PlatformMediaOutput output;
    int result = android_media_decoder_output(&media, decoder, &output);
    uint64_t before_flush = output.surface;
    android_media_decoder_flush(&media, decoder);
    android_media_video_frame(&media, 5, NULL, 64, 48, 0, before_flush);
    snprintf(detail, sizeof detail, "output %d, flushes %d, held %u, bad releases %d, rendered %d", result, codec->flushes, slot->held_count,
             codec->bad_releases, codec->rendered_count);
    check(result == 1 && codec->flushes == 1 && slot->held_count == 0 && codec->bad_releases == 0 && codec->rendered_count == 1,
          "a flush voids the handles before it", detail);
    // The end of stream with every input buffer busy: kept, and queued at the next chance.
    feed(decoder, 500000);
    feed(decoder, 533333);
    codec->inputs_blocked = 1;
    int fed = android_media_decoder_feed(&media, decoder, NULL);
    int drained = 0;
    int outputs = 0;
    for (int attempt = 0; attempt < 10; attempt++) {
        if (attempt == 3)
            codec->inputs_blocked = 0;
        result = android_media_decoder_output(&media, decoder, &output);
        if (result == 1) {
            outputs++;
            android_media_video_frame(&media, 5, NULL, 64, 48, 0, output.surface);
        }
        if (result == 2) {
            drained = 1;
            break;
        }
    }
    snprintf(detail, sizeof detail, "feed %d, end in %d, outputs %d, drained %d, bad releases %d", fed, codec->end_in, outputs, drained,
             codec->bad_releases);
    check(fed == 0 && codec->end_in && outputs == 2 && drained && codec->bad_releases == 0, "the end of stream waits for a free input, then drains",
          detail);
    check(android_media_decoder_output(&media, decoder, &output) == 2, "drained stays drained", NULL);
    // Close: the codec goes; the surface stays until the core says it is gone (it showed pictures).
    android_media_decoder_close(&media, decoder);
    snprintf(detail, sizeof detail, "deleted %d, window references %d, gone calls %d", codec->deleted, fake_window_references, fake_video_gone_count);
    check(codec->deleted && fake_window_references == 1 && fake_video_gone_count == 0, "close keeps a pictured surface for the core's word", detail);
    android_media_video_frame(&media, 5, NULL, 0, 0, 0, 0);
    snprintf(detail, sizeof detail, "window references %d, gone calls %d (first %d)", fake_window_references, fake_video_gone_count,
             fake_video_gone_count ? fake_video_gone[0] : -1);
    check(fake_window_references == 0 && fake_video_gone_count == 1 && fake_video_gone[0] == 5, "surface gone: window released, skin told once",
          detail);
    // A surface nothing was ever rendered into goes with its last decoder (the core never says).
    decoder = open_video(7);
    android_media_decoder_close(&media, decoder);
    snprintf(detail, sizeof detail, "window references %d, gone calls %d", fake_window_references, fake_video_gone_count);
    check(fake_window_references == 0 && fake_video_gone_count == 2 && fake_video_gone[1] == 7, "an unpictured surface goes with its decoder", detail);
    // No view on the texture: one picture waits there, later ones are not rendered.
    decoder = open_video(9);
    codec = last_codec();
    for (int index = 0; index < 8; index++)
        feed(decoder, index * 33333);
    fake_viewed = 0;
    uint64_t shown[3];
    int count = 0;
    for (int attempt = 0; attempt < 20 && count < 3; attempt++)
        if (android_media_decoder_output(&media, decoder, &output) == 1)
            shown[count++] = output.surface;
    android_media_video_frame(&media, 9, NULL, 64, 48, 0, shown[0]);
    android_media_video_frame(&media, 9, NULL, 64, 48, 0, shown[1]);
    int unseen = codec->rendered_count;
    fake_viewed = 1;
    android_media_video_frame(&media, 9, NULL, 64, 48, 0, shown[2]);
    snprintf(detail, sizeof detail, "rendered with no view %d, then %d", unseen, codec->rendered_count);
    check(count == 3 && unseen == 1 && codec->rendered_count == 2, "with no view one picture waits, the rest are not rendered", detail);
    android_media_decoder_close(&media, decoder);
    android_media_video_frame(&media, 9, NULL, 0, 0, 0, 0);
    android_media_free(&media);
}

static void bytes_cases(void)
{
    char detail[300];
    start(1);
    fake_skin_surfaces = 0;
    uint64_t decoder = open_video(11);
    FakeCodec *codec = last_codec();
    AndroidDecoder *slot = decoder ? &media.decoders[decoder - 1] : NULL;
    snprintf(detail, sizeof detail, "decoder %llu, window %p, mode %s", (unsigned long long)decoder, codec ? codec->window : NULL,
             slot ? slot->mode : "-");
    check(decoder && codec && !codec->window && slot && strstr(slot->mode, "the skin gave no surface"), "no surface: output as bytes, and why",
          detail);
    if (!decoder || !codec)
        return;
    for (int index = 0; index < 4; index++)
        feed(decoder, index * 33333);
    PlatformMediaOutput output;
    int result = 0;
    for (int attempt = 0; attempt < 6 && result != 1; attempt++)
        result = android_media_decoder_output(&media, decoder, &output);
    // Grey Y 126, limited range BT.601: (126 - 16) * 255 / 219 = 128.
    snprintf(detail, sizeof detail, "result %d, %ux%u stride %u, first %d %d %d %d, unrendered %d", result, output.width, output.height,
             output.stride, output.bgra ? output.bgra[0] : -1, output.bgra ? output.bgra[1] : -1, output.bgra ? output.bgra[2] : -1,
             output.bgra ? output.bgra[3] : -1, codec->released_unrendered);
    check(result == 1 && output.bgra && output.width == 64 && output.height == 48 && output.stride == 256 && output.bgra[0] == 128 &&
              output.bgra[3] == 255 && output.surface == 0 && codec->released_unrendered == 1,
          "a YUV output becomes BGRA, its buffer handed straight back", detail);
    android_media_video_frame(&media, 11, output.bgra, output.width, output.height, output.stride, 0);
    snprintf(detail, sizeof detail, "pixels calls %d, first %d %d %d %d", fake_pixels_calls, fake_pixels_first[0], fake_pixels_first[1],
             fake_pixels_first[2], fake_pixels_first[3]);
    check(fake_pixels_calls == 1 && fake_pixels_first[0] == 128 && fake_pixels_first[3] == 255, "BGRA pictures reach the skin as RGBA", detail);
    android_media_decoder_close(&media, decoder);
    android_media_video_frame(&media, 11, NULL, 0, 0, 0, 0);
    check(fake_video_gone_count == 1 && fake_video_gone[0] == 11 && fake_window_references == 0, "bytes mode: gone still reaches the skin", NULL);
    android_media_free(&media);
}

static void audio_cases(void)
{
    char detail[300];
    start(1);
    static const uint8_t opus_head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0, 0, 0};
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 2;
    config.codec = "opus";
    config.extra = opus_head;
    config.extra_length = sizeof opus_head;
    config.sample_rate = 48000;
    config.channels = 2;
    config.codec_delay_us = 6500;
    uint64_t decoder = android_media_decoder_open(&media, &config);
    FakeCodec *codec = last_codec();
    check(decoder && codec && strcmp(codec->name, "c2.fake.opus") == 0 && codec->csd_count == 3 && !codec->window,
          "Opus: the store's decoder, OpusHead, delay and pre-roll", codec ? codec->name : "no codec");
    if (!decoder)
        return;
    feed(decoder, 0);
    PlatformMediaOutput output;
    int result = 0;
    for (int attempt = 0; attempt < 4 && result != 1; attempt++)
        result = android_media_decoder_output(&media, decoder, &output);
    snprintf(detail, sizeof detail, "result %d, %u frames %u ch %u Hz", result, output.frames, output.channels, output.sample_rate);
    check(result == 1 && output.frames == 1024 && output.channels == 2 && output.sample_rate == 48000 && output.pcm,
          "16-bit PCM out of the decoder becomes float", detail);
    android_media_decoder_close(&media, decoder);
    android_media_free(&media);
}

static void sink_cases(void)
{
    char detail[300];
    start(1);
    uint64_t sink = android_media_audio_open(&media, 48000, 2);
    check(sink != 0 && fake_audio_streams_open() == 1, "a sink opens an AAudio stream", NULL);
    if (!sink)
        return;
    static float pcm[30000 * 2];
    for (size_t index = 0; index < sizeof pcm / sizeof pcm[0]; index++)
        pcm[index] = 0.25f;
    void *stream = media.sinks[sink - 1].stream;
    fake_audio_set_ahead(stream, 4800);  // the device pulls 100 ms past what it has played
    android_media_audio_pause(&media, sink, 1);  // as the core opens it: paused
    uint32_t taken = android_media_audio_write(&media, sink, pcm, 30000);
    int64_t before = android_media_audio_position(&media, sink);
    snprintf(detail, sizeof detail, "taken %u, position %lld", taken, (long long)before);
    check(taken == 30000 && before == 0, "the ring takes it all before playing; nothing heard yet", detail);
    android_media_audio_pause(&media, sink, 0);
    fake_now_ns += 100000000;
    fake_audio_play(stream, 4800);
    int64_t heard = android_media_audio_position(&media, sink);
    fake_now_ns += 50000000;
    int64_t carried = android_media_audio_position(&media, sink);
    fake_audio_play(stream, 2400);
    int64_t caught_up = android_media_audio_position(&media, sink);
    snprintf(detail, sizeof detail, "heard %lld, 50 ms later %lld, after the device caught up %lld", (long long)heard, (long long)carried,
             (long long)caught_up);
    check(heard == 4800 && carried == 7200 && caught_up == 7200, "position: the timestamp carried to now, never back", detail);
    android_media_audio_pause(&media, sink, 1);
    fake_now_ns += 1000000000;
    int64_t paused = android_media_audio_position(&media, sink);
    check(paused == 7200, "paused: the position stays", NULL);
    // A seek: flush drops what was not heard; the position stays, new frames count from it.
    android_media_audio_flush(&media, sink);
    int64_t flushed = android_media_audio_position(&media, sink);
    taken = android_media_audio_write(&media, sink, pcm, 4800);
    android_media_audio_pause(&media, sink, 0);
    int64_t restarted = android_media_audio_position(&media, sink);  // the old timestamp is stale now
    fake_now_ns += 50000000;
    fake_audio_play(stream, 2400);
    int64_t after = android_media_audio_position(&media, sink);
    snprintf(detail, sizeof detail, "flushed %lld, taken %u, restarted %lld, after 2400 played %lld", (long long)flushed, taken, (long long)restarted,
             (long long)after);
    check(flushed == 7200 && taken == 4800 && restarted == 7200 && after == 9600, "flush: no jump either way, new frames count from there", detail);
    // The headphones go: the next call opens a new stream; the clock goes on from where it was.
    fake_audio_disconnect(stream);
    taken = android_media_audio_write(&media, sink, pcm, 2400);
    int64_t reopened = android_media_audio_position(&media, sink);
    snprintf(detail, sizeof detail, "streams %d, new stream %d, taken %u, position %lld", fake_audio_streams_open(),
             media.sinks[sink - 1].stream != stream, taken, (long long)reopened);
    // The 2400 frames the old stream still held are lost: counted as heard (the core numbered them).
    check(fake_audio_streams_open() == 1 && taken == 2400 && reopened == 12000, "a disconnected stream is replaced, the clock goes on", detail);
    // A flush before the first start (a seek before play): AAudio cannot, a new stream does.
    uint64_t second = android_media_audio_open(&media, 44100, 1);
    android_media_audio_write(&media, second, pcm, 4410);
    android_media_audio_flush(&media, second);
    int64_t fresh = android_media_audio_position(&media, second);
    check(second && fresh == 0 && fake_audio_streams_open() == 2, "a flush before the first start", NULL);
    android_media_audio_close(&media, second);
    android_media_audio_close(&media, sink);
    check(fake_audio_streams_open() == 0, "closed sinks close their streams", NULL);
    char status[800];
    android_media_status(&media, status, sizeof status);
    check(strstr(status, "decoders 0 open") && strstr(status, "AAudio sinks 0 open (2 opened, 2 closed)") && strstr(status, "surfaces 0 held"),
          "status line counts", status);
    android_media_free(&media);
}

// #99: the core thread also runs page script and layout; on YouTube its runs reached 904 ms on
// Linux (about:media, a loaded 2-vCPU VM; the phone is slower, not measured). Audio decoded ahead
// before such a run must carry through it: the device keeps playing ring frames, never silence,
// and the clock keeps moving. Before the ring, the sink held what AAudio's buffer did (half a
// second asked for): the device ran dry halfway and the clock, and the picture with it, stopped.
static void stall_cases(void)
{
    char detail[2000];
    start(1);
    uint64_t sink = android_media_audio_open(&media, 48000, 2);
    if (!sink) {
        check(0, "a 1 s core stall: sink opens", NULL);
        return;
    }
    static float pcm[48000 * 3 * 2];
    for (size_t index = 0; index < sizeof pcm / sizeof pcm[0]; index++)
        pcm[index] = 0.25f;
    android_media_audio_pause(&media, sink, 1);
    // write_pcm offers all it has decoded each tick (here 3 s ahead); the sink takes what fits.
    uint32_t taken = android_media_audio_write(&media, sink, pcm, 48000 * 3);
    android_media_audio_pause(&media, sink, 0);
    void *stream = media.sinks[sink - 1].stream;
    int64_t before = android_media_audio_position(&media, sink);
    // One core run of a second: no call from the core; the device plays on in 20 ms steps.
    for (int step = 0; step < 50; step++) {
        fake_now_ns += 20000000;
        fake_audio_play(stream, 960);
    }
    int64_t heard = android_media_audio_position(&media, sink);
    char status[1600];
    android_media_status(&media, status, sizeof status);
    snprintf(detail, sizeof detail, "taken %u, position %lld -> %lld after 1 s, silent %lld frames, AAudio xruns in status: %s", taken,
             (long long)before, (long long)heard, (long long)fake_audio_silent(stream), strstr(status, "xruns 0") ? "0" : "not 0");
    check(taken >= 48000 * 3 && heard >= 48000 - 960 && heard <= 48000 && fake_audio_silent(stream) == 0 && strstr(status, "xruns 0") &&
              strstr(status, "ran short 0 times"),
          "a 1 s core stall: the device plays on from the ring, the clock moves", detail);
    // The core comes back and tops the ring up: still no gap.
    taken = android_media_audio_write(&media, sink, pcm, 48000);
    for (int step = 0; step < 50; step++) {
        fake_now_ns += 20000000;
        fake_audio_play(stream, 960);
    }
    int64_t later = android_media_audio_position(&media, sink);
    snprintf(detail, sizeof detail, "taken %u, position %lld, silent %lld", taken, (long long)later, (long long)fake_audio_silent(stream));
    check(taken == 48000 && later >= 96000 - 960 && later <= 96000 && fake_audio_silent(stream) == 0, "the core tops the ring up after its run",
          detail);
    // A mute is heard at once (the callback applies it), not after the seconds the ring holds.
    android_media_audio_volume(&media, sink, 0.0f);
    int64_t silent_before = fake_audio_silent(stream);
    fake_now_ns += 20000000;
    fake_audio_play(stream, 960 * 4);
    snprintf(detail, sizeof detail, "silent bursts after mute %lld", (long long)(fake_audio_silent(stream) - silent_before) / 960);
    check(fake_audio_silent(stream) - silent_before >= 960 * 4, "a mute is heard at once, not after the ring", detail);
    // The ring runs out (no more media): one underrun counted, the clock stops at what was written.
    for (int step = 0; step < 200; step++) {
        fake_now_ns += 20000000;
        fake_audio_play(stream, 960);
    }
    int64_t end = android_media_audio_position(&media, sink);
    android_media_status(&media, status, sizeof status);
    snprintf(detail, sizeof detail, "position %lld of %lld written; %s", (long long)end, (long long)(48000 * 4), status);
    check(end == 48000 * 4 && strstr(status, "ran short 1 times"), "the ring runs out: the clock stops at what was written, one underrun",
          detail);
    android_media_audio_close(&media, sink);
    android_media_free(&media);
}

static void leak_cases(void)
{
    char detail[200];
    int stalls = 0;
    int bad = 0;
    for (int index = 0; index < fake_codec_count; index++) {
        stalls += fake_codecs[index]->stalls;
        bad += fake_codecs[index]->bad_releases;
    }
    snprintf(detail, sizeof detail, "windows %d, streams %d, stalls %d, bad releases %d", fake_window_references, fake_audio_streams_open(), stalls, bad);
    check(fake_window_references == 0 && fake_audio_streams_open() == 0 && stalls == 0 && bad == 0, "nothing left open", detail);
}

int main(void)
{
    support_cases();
    surface_cases();
    leak_cases();
    bytes_cases();
    audio_cases();
    sink_cases();
    stall_cases();
    leak_cases();
    fake_ndk_reset();
    return check_summary("media_android");
}
