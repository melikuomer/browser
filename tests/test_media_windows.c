// Windows' media platform (#101, src/win32/win32_media.c) on the fakes in tests/fake_win32:
// the calls in the order the core makes them (media_player.c), and the contracts a real MFT
// or WASAPI endpoint enforces by failing or by playing the wrong thing: Annex B with the
// parameter sets in front of keyframes, a format change before the first picture, the crop and
// the stride, AAC's user data, the probe's layouts, every object released; a sink whose clock
// counts only ring frames (never silence), plays on while nobody writes, drops what a flush
// dropped, never Resets a running client and survives the device going away.
// What it cannot say: whether Windows' decoders and audio engine behave like the fakes. That
// is the owner's checklist's (NOTES.md "#101").
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "fake_win32.h"
#include "win32_media.h"

static WindowsMedia media;
static int com_before;

static void start(int threaded)
{
    fake_win32_reset();
    WindowsMediaApi api = fake_api(threaded);
    com_before = fake_com_balance();
    win32_media_init(&media, &api);
}

static void status(char *text, size_t capacity)
{
    win32_media_status(&media, text, capacity);
}

static FakeTransform *last_transform(void)
{
    return fake_transform_count > 0 ? fake_transforms[fake_transform_count - 1] : NULL;
}

// ---- support ------------------------------------------------------------------------------------------

static void support_cases(void)
{
    char detail[600];
    start(0);
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    fake_register(2, &MFAudioFormat_AAC, "Microsoft AAC Audio Decoder MFT", -1);
    fake_register(2, &MFAudioFormat_Opus, "Microsoft Opus Audio Decoder MFT", 11);  // decodes only the OpusHead without its magic
    fake_register(2, &MFAudioFormat_FLAC, "Microsoft FLAC Audio Decoder MFT", 7);   // decodes none of the layouts
    static const struct {
        const char *codec;
        int expected;
    } cases[] = {
        {"avc1.64001f", 1},  {"avc1.640033", 1},       {"avc1.640034", 0},   {"avc1.6e0028", 0}, {"avc1.58001e", 0},
        {"avc1.42e01e", 1},  {"mp4a.40.2", 1},         {"mp4a.40.5", 1},     {"mp4a.40.1", 0},   {"opus", 1},
        {"flac", 0},         {"mp3", 0},               {"vp09.00.10.08", 0}, {"vorbis", 0},      {"hvc1.1.6.L93.B0", 0},
        {"avc1.64001F", 1},  {"vp09.02.10.10.01.09.16.09.01", 0},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        int answer = win32_media_supports(&media, cases[index].codec);
        snprintf(detail, sizeof detail, "supports(%s) = %d", cases[index].codec, answer);
        char name[96];
        snprintf(name, sizeof name, "MFTEnumEx and the documented limits answer %s", cases[index].codec);
        check(answer == cases[index].expected, name, detail);
    }
    status(detail, sizeof detail);
    check(strstr(detail, "Opus yes (layout 1)") && strstr(detail, "FLAC no") && strstr(detail, "H.264 yes") && strstr(detail, "probes 5"),
          "the probe kept Opus's second layout, refused FLAC after three, and said so", detail);
    snprintf(detail, sizeof detail, "transforms alive %d, activates alive %d, types %d, samples %d, buffers %d, decoders opened %llu",
             fake_transforms_alive, fake_activates_alive, fake_types_alive, fake_samples_alive, fake_buffers_alive,
             (unsigned long long)media.decoders_opened);
    check(fake_transforms_alive == 0 && fake_activates_alive == 0 && fake_types_alive == 0 && fake_samples_alive == 0 && fake_buffers_alive == 0 &&
              media.decoders_opened == 0,
          "probes release every MF object and are not counted as decoders", detail);
    FakeTransform *probe = NULL;
    for (int index = 0; index < fake_transform_count; index++)
        if (IsEqualGUID(&fake_transforms[index]->subtype, &MFAudioFormat_Opus) && fake_transforms[index]->user_data_length == 11)
            probe = fake_transforms[index];
    snprintf(detail, sizeof detail, "user data %u bytes, first %c%c, rate %u, channels %u", probe ? probe->user_data_length : 0,
             probe ? probe->user_data[0] : '-', probe ? probe->user_data[1] : '-', probe ? probe->rate : 0, probe ? probe->channels : 0);
    check(probe && probe->user_data[0] == 1 && probe->user_data[1] == 2 && probe->rate == 48000 && probe->channels == 2 && probe->outputs > 0,
          "the Opus probe's second layout is the OpusHead after \"OpusHead\" (version 1, 2 channels) and decoded", detail);
    win32_media_free(&media);
    check(fake_startups == 0, "MFShutdown at the end", NULL);

    // Windows N without the Media Feature Pack: no mfplat.dll, so no codec and a reason.
    start(0);
    fake_mfplat_missing = 1;
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    int answer = win32_media_supports(&media, "avc1.64001f");
    status(detail, sizeof detail);
    check(answer == 0 && strstr(detail, "Media Foundation unavailable: mfplat.dll not found") != NULL, "no Media Foundation: nothing claimed, about:media says why",
          detail);
    win32_media_free(&media);
}

// ---- H.264 --------------------------------------------------------------------------------------------

// avcC: High 3.1, 4-byte lengths, one SPS, one PPS (test_media_android.c's).
static const uint8_t avcc[] = {0x01, 0x64, 0x00, 0x1f, 0xff, 0xe1, 0x00, 0x04, 0x67, 0x64, 0x00, 0x1f, 0x01, 0x00, 0x03, 0x68, 0xee, 0x3c};

static uint64_t open_h264(void)
{
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 1;
    config.codec = "avc1.64001f";
    config.extra = avcc;
    config.extra_length = sizeof avcc;
    config.width = 64;
    config.height = 48;
    config.surface = 7;
    return win32_media_decoder_open(&media, &config);
}

static int feed_h264(uint64_t decoder, int64_t pts, int keyframe)
{
    static const uint8_t sample[] = {0, 0, 0, 3, 0x65, 0x88, 0x84};
    PlatformMediaSample input;
    memset(&input, 0, sizeof input);
    input.bytes = sample;
    input.length = sizeof sample;
    input.pts_us = pts;
    input.dts_us = pts;
    input.duration_us = 33333;
    input.keyframe = keyframe;
    return win32_media_decoder_feed(&media, decoder, &input);
}

// Every pixel of a picture within 3 of (b, g, r).
static int picture_is(const PlatformMediaOutput *output, int b, int g, int r, char *detail, size_t capacity)
{
    for (uint32_t row = 0; row < output->height; row++) {
        for (uint32_t column = 0; column < output->width; column++) {
            const uint8_t *pixel = output->bgra + (size_t)row * output->stride + column * 4;
            if (abs(pixel[0] - b) > 3 || abs(pixel[1] - g) > 3 || abs(pixel[2] - r) > 3 || pixel[3] != 255) {
                snprintf(detail, capacity, "pixel %u,%u is %d,%d,%d,%d, expected %d,%d,%d", column, row, pixel[0], pixel[1], pixel[2], pixel[3], b, g, r);
                return 0;
            }
        }
    }
    return 1;
}

static void h264_cases(void)
{
    char detail[700];
    start(0);
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    uint64_t decoder = open_h264();
    FakeTransform *transform = last_transform();
    snprintf(detail, sizeof detail, "decoder %llu, frame size %llx, interlace %u, began %d", (unsigned long long)decoder,
             transform ? (unsigned long long)transform->frame_size : 0ull, transform ? transform->interlace : 0, transform ? transform->began : -1);
    check(decoder != 0 && transform && transform->frame_size == ((UINT64)64 << 32 | 48) && transform->interlace == 7 && transform->began == 2,
          "open: the input type has the container's size, mixed interlacing, and streaming began", detail);
    if (!decoder || !transform)
        return;
    // Decode order with B-frames; only the first is a keyframe.
    static const int64_t order[12] = {0, 99999, 33333, 66666, 199998, 133332, 166665, 299997, 233331, 266664, 333330, 366663};
    int64_t shown[16];
    int shown_count = 0;
    int full = 0;
    int pictures_right = 1;
    char picture_detail[200] = "";
    for (int index = 0; index < 12; index++) {
        for (int attempt = 0; attempt < 8; attempt++) {
            int result = feed_h264(decoder, order[index], index == 0);
            if (result != 1)
                break;
            full++;
            PlatformMediaOutput output;
            if (win32_media_decoder_output(&media, decoder, &output) == 1 && shown_count < 16) {
                shown[shown_count++] = output.pts_us;
                pictures_right &= picture_is(&output, 128, 128, 128, picture_detail, sizeof picture_detail) && output.width == 64 && output.height == 48;
            }
        }
    }
    static const uint8_t keyframe_input[22] = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x1f, 0, 0, 0, 1, 0x68, 0xee, 0x3c, 0, 0, 0, 1, 0x65, 0x88, 0x84};
    static const uint8_t delta_input[7] = {0, 0, 0, 1, 0x65, 0x88, 0x84};
    snprintf(detail, sizeof detail, "inputs %d, first %u bytes, second %u bytes, keyframe flags %d %d", transform->inputs, transform->inputs_length[0],
             transform->inputs_length[1], transform->inputs_keyframe[0], transform->inputs_keyframe[1]);
    check(transform->inputs_length[0] == 22 && memcmp(transform->inputs_head[0], keyframe_input, 22) == 0 && transform->inputs_length[1] == 7 &&
              memcmp(transform->inputs_head[1], delta_input, 7) == 0 && transform->inputs_keyframe[0] == 1 && transform->inputs_keyframe[1] == 0,
          "Annex B: SPS and PPS with start codes in front of the keyframe only, NAL lengths become start codes", detail);
    snprintf(detail, sizeof detail, "full %d times, MFT said not accepting %d", full, transform->not_accepting);
    check(full > 0 && full == transform->not_accepting, "MF_E_NOTACCEPTING is the seam's 1 (full: take output, feed again)", detail);
    // The end: drain, every picture out, then 2 from then on.
    win32_media_decoder_feed(&media, decoder, NULL);
    int result = 0;
    for (int attempt = 0; attempt < 40; attempt++) {
        PlatformMediaOutput output;
        result = win32_media_decoder_output(&media, decoder, &output);
        if (result != 1)
            break;
        if (shown_count < 16)
            shown[shown_count++] = output.pts_us;
        pictures_right &= picture_is(&output, 128, 128, 128, picture_detail, sizeof picture_detail);
    }
    PlatformMediaOutput output;
    int again = win32_media_decoder_output(&media, decoder, &output);
    int sorted = 1;
    for (int index = 1; index < shown_count; index++)
        sorted &= shown[index] > shown[index - 1];
    snprintf(detail, sizeof detail, "pictures %d, sorted %d, drains %d, last result %d then %d, first pts %lld", shown_count, sorted, transform->drains, result,
             again, shown_count ? (long long)shown[0] : -1ll);
    check(shown_count == 12 && sorted && transform->drains == 1 && result == 2 && again == 2 && shown[0] == 0,
          "drain: all twelve pictures in presentation order with their times in us, then 2 (drained) for good", detail);
    check(pictures_right, "pictures: the 64x48 crop of the padded 64x64 NV12 frame (no padding rows), grey 128 from Y 126 (BT.601 limited)",
          picture_detail);
    // A seek: flush, and the decoder takes input again (not drained any more).
    win32_media_decoder_flush(&media, decoder);
    int after_flush = win32_media_decoder_output(&media, decoder, &output);
    snprintf(detail, sizeof detail, "flushes %d, output after flush %d", transform->flushes, after_flush);
    check(transform->flushes == 1 && after_flush == 0, "flush: the MFT is flushed and 'drained' is forgotten", detail);
    status(detail, sizeof detail);
    check(strstr(detail, "decoders 1 open in all tabs (1 opened, 0 closed)") && strstr(detail, "Microsoft H264 Video Decoder MFT (NV12 64x48;"),
          "about:media names the MFT, its output and the open count", detail);
    win32_media_decoder_close(&media, decoder);
    status(detail, sizeof detail);
    char counts[1200];
    snprintf(counts, sizeof counts, "transforms %d, activates %d, shutdowns %d, types %d, samples %d, buffers %d", fake_transforms_alive,
             fake_activates_alive, fake_shutdowns, fake_types_alive, fake_samples_alive, fake_buffers_alive);
    check(fake_transforms_alive == 0 && fake_activates_alive == 0 && fake_shutdowns >= 1 && fake_types_alive == 0 && fake_samples_alive == 0 &&
              fake_buffers_alive == 0 && strstr(detail, "decoders 0 open in all tabs (1 opened, 1 closed)"),
          "close: the transform, its activation object (shut down), every type, sample and buffer released", counts);
    win32_media_free(&media);

    // An MFT that hands out its own samples as 2D buffers with a wide pitch, and only I420: the
    // pitch and the planar layout are read, and a red picture comes out red.
    start(0);
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    fake_provide_samples = 1;
    fake_offer_i420_only = 1;
    fake_picture_yuv[0] = 81;
    fake_picture_yuv[1] = 90;
    fake_picture_yuv[2] = 240;
    decoder = open_h264();
    int got = 0;
    for (int index = 0; index < 3; index++)
        feed_h264(decoder, order[index], index == 0);
    win32_media_decoder_feed(&media, decoder, NULL);
    picture_detail[0] = 0;
    pictures_right = 1;
    for (int attempt = 0; attempt < 10; attempt++) {
        if (win32_media_decoder_output(&media, decoder, &output) != 1)
            break;
        got++;
        pictures_right &= picture_is(&output, 0, 0, 255, picture_detail, sizeof picture_detail);
    }
    status(detail, sizeof detail);
    snprintf(counts, sizeof counts, "pictures %d; %s; %s", got, picture_detail, detail);
    check(decoder != 0 && got == 3 && pictures_right && strstr(detail, "(I420 64x48;"), "I420 in the MFT's own 2D buffers (pitch 128): red stays red", counts);
    win32_media_decoder_close(&media, decoder);
    snprintf(counts, sizeof counts, "samples %d, buffers %d", fake_samples_alive, fake_buffers_alive);
    check(fake_samples_alive == 0 && fake_buffers_alive == 0, "the MFT's own samples are released after each picture", counts);
    win32_media_free(&media);
}

// The owner's m51 about:media: "Microsoft H264 Video Decoder MFT (NV12 320x176; 25 in, 1 out)". The
// core keeps at most 24 video samples in a decoder without output (media_player.c
// VIDEO_OUTSTANDING); an MFT that holds more pictures than that before it lets the next one go
// never gets the input it waits for, and the picture stays on the first frame. The H.264 MFT
// holds up to a full DPB (16 at small sizes) plus its decode threads unless low-latency mode is
// set (CODECAPI_AVLowLatencyMode, Windows 8+, VT_UI4 for that MFT).
static void h264_hold_cases(void)
{
    char detail[300];
    start(0);
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    fake_video_hold = 30;
    fake_queue_limit = 64;
    uint64_t decoder = open_h264();
    FakeTransform *transform = last_transform();
    check(decoder && transform && transform->low_latency, "H.264: the MFT is put in low-latency mode before streaming", NULL);
    // Feed the way the core does: up to 24 samples in flight, output taken whenever there is some.
    int outstanding = 0;
    int pictures = 0;
    int next = 0;
    for (int round = 0; round < 200 && next < 80; round++) {
        while (outstanding < 24 && next < 80) {
            int result = feed_h264(decoder, (int64_t)next * 40000, next == 0);
            if (result != 0)
                break;
            outstanding++;
            next++;
        }
        PlatformMediaOutput output;
        while (win32_media_decoder_output(&media, decoder, &output) == 1) {
            outstanding--;
            pictures++;
        }
        if (outstanding >= 24 && pictures == 0)
            break;  // the core would wait here for good
    }
    snprintf(detail, sizeof detail, "fed %d, pictures %d, in flight %d", next, pictures, outstanding);
    check(pictures >= 70, "an MFT that would hold 30 pictures still gives them back with 24 in flight", detail);
    win32_media_decoder_close(&media, decoder);
    win32_media_free(&media);
}

// ---- AAC and AV1 ------------------------------------------------------------------------------------

static void aac_cases(void)
{
    char detail[1000];
    start(0);
    fake_register(2, &MFAudioFormat_AAC, "Microsoft AAC Audio Decoder MFT", -1);
    // LC, 44.1 kHz, stereo; the container says 48 kHz, 6 channels: MF wants the ASC's (pre-SBR) numbers.
    static const uint8_t asc[2] = {0x12, 0x10};
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 2;
    config.codec = "mp4a.40.2";
    config.extra = asc;
    config.extra_length = sizeof asc;
    config.sample_rate = 48000;
    config.channels = 6;
    uint64_t decoder = win32_media_decoder_open(&media, &config);
    FakeTransform *transform = last_transform();
    static const uint8_t user_data[14] = {0, 0, 0xFE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x12, 0x10};
    snprintf(detail, sizeof detail, "decoder %llu, user data %u bytes, payload %u, profile 0x%x, rate %u, channels %u", (unsigned long long)decoder,
             transform ? transform->user_data_length : 0, transform ? transform->payload : 0, transform ? transform->profile_level : 0,
             transform ? transform->rate : 0, transform ? transform->channels : 0);
    check(decoder && transform && transform->user_data_length == 14 && memcmp(transform->user_data, user_data, 14) == 0 && transform->payload == 0 &&
              transform->profile_level == 0xFE && transform->rate == 44100 && transform->channels == 2,
          "AAC: HEAACWAVEINFO's 12 bytes (raw, profile 0xFE) + the AudioSpecificConfig; rate and channels from the ASC", detail);
    if (!decoder)
        return;
    PlatformMediaSample sample;
    memset(&sample, 0, sizeof sample);
    static const uint8_t frame[8] = {0x21, 0x10, 0x04, 0x60, 0x8c, 0x1c, 0, 0};
    sample.bytes = frame;
    sample.length = sizeof frame;
    sample.pts_us = 23219;
    sample.duration_us = 23219;
    sample.keyframe = 1;
    win32_media_decoder_feed(&media, decoder, &sample);
    PlatformMediaOutput output;
    int result = win32_media_decoder_output(&media, decoder, &output);
    snprintf(detail, sizeof detail, "result %d, frames %u, channels %u, rate %u, pts %lld, first %f", result, output.frames, output.channels, output.sample_rate,
             (long long)output.pts_us, result == 1 ? (double)output.pcm[0] : -1.0);
    check(result == 1 && output.frames == 1024 && output.channels == 2 && output.sample_rate == 44100 && output.pts_us == 23219 && output.pcm[0] == 0.25f,
          "AAC: float PCM out, 1024 frames, the sample's time", detail);
    win32_media_decoder_close(&media, decoder);

    // 5.1 (the AAC decoder page's example ASC): the decoder's stereo fold-down is picked over
    // float 5.1 and 16-bit.
    static const uint8_t surround[2] = {0x11, 0xB0};
    config.extra = surround;
    config.extra_length = sizeof surround;
    decoder = win32_media_decoder_open(&media, &config);
    transform = last_transform();
    char text[600];
    status(text, sizeof text);
    win32_media_decoder_feed(&media, decoder, &sample);
    result = win32_media_decoder_output(&media, decoder, &output);
    snprintf(detail, sizeof detail, "input %u ch %u Hz, output channels %u, result %d, frames %u; %s", transform ? transform->channels : 0,
             transform ? transform->rate : 0, transform ? transform->output_channels : 0, result, output.frames, text);
    check(decoder && transform && transform->channels == 6 && transform->rate == 48000 && transform->output_channels == 2 && result == 1 &&
              output.channels == 2 && strstr(text, "float 48000 Hz 2 ch"),
          "AAC 5.1: the decoder folds down to stereo float", detail);
    win32_media_decoder_close(&media, decoder);
    win32_media_free(&media);
}

static void av1_cases(void)
{
    char detail[600];
    start(0);
    fake_register(1, &MFVideoFormat_AV1, "AV1 Video Extension", -1);
    // av1C: marker/version, profile/level, flags, delay; then one sequence header OBU (configOBUs).
    static const uint8_t av1c[11] = {0x81, 0x00, 0x0C, 0x00, 0x0A, 0x05, 0x00, 0x00, 0x00, 0x24, 0xC4};
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 1;
    config.codec = "av01.0.04M.08";
    config.extra = av1c;
    config.extra_length = sizeof av1c;
    config.width = 64;
    config.height = 48;
    uint64_t decoder = win32_media_decoder_open(&media, &config);
    FakeTransform *transform = last_transform();
    check(decoder != 0 && transform != NULL, "AV1: opens on an AV1 MFT", NULL);
    if (!decoder || !transform)
        return;
    static const uint8_t frame_obu[4] = {0x32, 0x02, 0xAB, 0xCD};             // a frame OBU first
    static const uint8_t with_header[9] = {0x0A, 0x05, 0x00, 0x00, 0x00, 0x24, 0xC4, 0x32, 0x00};  // its own sequence header first
    static const uint8_t with_delimiter[6] = {0x12, 0x00, 0x32, 0x02, 0xAB, 0xCD};  // a temporal delimiter first
    const uint8_t *samples[4] = {frame_obu, with_header, with_delimiter, frame_obu};
    size_t lengths[4] = {sizeof frame_obu, sizeof with_header, sizeof with_delimiter, sizeof frame_obu};
    int keyframes[4] = {1, 1, 1, 0};
    for (int index = 0; index < 4; index++) {
        PlatformMediaSample sample;
        memset(&sample, 0, sizeof sample);
        sample.bytes = samples[index];
        sample.length = lengths[index];
        sample.pts_us = index * 33333;
        sample.keyframe = keyframes[index];
        win32_media_decoder_feed(&media, decoder, &sample);
    }
    static const uint8_t expected0[11] = {0x0A, 0x05, 0x00, 0x00, 0x00, 0x24, 0xC4, 0x32, 0x02, 0xAB, 0xCD};
    static const uint8_t expected2[13] = {0x12, 0x00, 0x0A, 0x05, 0x00, 0x00, 0x00, 0x24, 0xC4, 0x32, 0x02, 0xAB, 0xCD};
    snprintf(detail, sizeof detail, "lengths %u %u %u %u", transform->inputs_length[0], transform->inputs_length[1], transform->inputs_length[2],
             transform->inputs_length[3]);
    check(transform->inputs_length[0] == 11 && memcmp(transform->inputs_head[0], expected0, 11) == 0 && transform->inputs_length[1] == 9 &&
              memcmp(transform->inputs_head[1], with_header, 9) == 0 && transform->inputs_length[2] == 13 &&
              memcmp(transform->inputs_head[2], expected2, 13) == 0 && transform->inputs_length[3] == 4 &&
              memcmp(transform->inputs_head[3], frame_obu, 4) == 0,
          "AV1: the sequence header goes in front of keyframes that lack one, after a temporal delimiter, never twice", detail);
    // A temporal delimiter that claims more bytes than the sample has is refused, not read past.
    static const uint8_t lying[3] = {0x12, 0x09, 0x00};
    PlatformMediaSample sample;
    memset(&sample, 0, sizeof sample);
    sample.bytes = lying;
    sample.length = sizeof lying;
    sample.keyframe = 1;
    int result = win32_media_decoder_feed(&media, decoder, &sample);
    check(result == -1, "AV1: a temporal delimiter longer than its sample is a decode error", NULL);
    win32_media_decoder_close(&media, decoder);
    win32_media_free(&media);
}

// ---- the sink ------------------------------------------------------------------------------------------

static int64_t highest_position;
static int position_went_back;

static int64_t position(uint64_t sink)
{
    int64_t value = win32_media_audio_position(&media, sink);
    if (value < highest_position)
        position_went_back = 1;
    if (value > highest_position)
        highest_position = value;
    return value;
}

// frames of stereo PCM whose left channel counts up from first (the right is its negative).
static uint32_t write_ramp(uint64_t sink, float first, uint32_t frames)
{
    float *pcm = malloc((size_t)frames * 2 * sizeof *pcm);
    for (uint32_t frame = 0; frame < frames; frame++) {
        pcm[frame * 2] = first + (float)frame;
        pcm[frame * 2 + 1] = -(first + (float)frame);
    }
    uint32_t taken = win32_media_audio_write(&media, sink, pcm, frames);
    free(pcm);
    return taken;
}

static WindowsSink *sink_of(uint64_t handle)
{
    return &media.sinks[handle - 1];
}

// The device plays 10 ms, QPC moves 10 ms, the render thread wakes.
static void play_step(uint64_t sink, int64_t frames)
{
    fake_device_play(frames);
    fake_advance(frames * 10000000 / 48000);
    win32_media_sink_render(&media, sink_of(sink));
}

static void sink_cases(void)
{
    char detail[600];
    start(0);
    highest_position = 0;
    position_went_back = 0;
    uint64_t sink = win32_media_audio_open(&media, 48000, 2);
    // Half a second written before play (the core fills ahead while an element preloads): only
    // the ring is used; no device stream and no render thread until it plays (owner's m51: four
    // preloaded, never played <audio> each held a WASAPI stream and a thread).
    uint32_t taken = write_ramp(sink, 1, 24000);
    snprintf(detail, sizeof detail, "sink %llu, taken %u, clients %d, threads %d, position %lld", (unsigned long long)sink, taken, fake_client_count,
             fake_threads_started, (long long)position(sink));
    check(sink && taken == 24000 && fake_client_count == 0 && fake_threads_started == 0, "preload: the ring takes PCM, no device and no render thread yet",
          detail);
    win32_media_audio_pause(&media, sink, 0);
    win32_media_sink_render(&media, sink_of(sink));
    FakeClient *client = fake_client_count > 0 ? fake_clients[0] : NULL;
    snprintf(detail, sizeof detail, "threads %d, format tag %u, %u ch, %u Hz, %u bits, flags 0x%x, duration %lld, buffer %u, holds %lld, started %d",
             fake_threads_started, client ? client->format.wFormatTag : 0, client ? client->format.nChannels : 0,
             client ? client->format.nSamplesPerSec : 0, client ? client->format.wBitsPerSample : 0, client ? (unsigned)client->flags : 0,
             client ? (long long)client->duration : 0, client ? client->buffer_frames : 0, client ? (long long)client->written : -1ll,
             client ? client->started : -1);
    check(fake_threads_started == 1 && client && client->format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT && client->format.nChannels == 2 &&
              client->format.nSamplesPerSec == 48000 && client->format.wBitsPerSample == 32 &&
              (client->flags & (AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)) ==
                  (AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY) &&
              client->duration == 1000000 && client->event != NULL && client->written == 4800 && client->started == 1 && client->starts == 1,
          "play: the render thread opens the device (shared-mode float at the stream's rate, event driven, 100 ms), fills it and starts it",
          detail);
    if (!sink || !client)
        return;
    play_step(sink, 2400);
    int64_t at = position(sink);
    fake_advance(100000);
    int64_t later = position(sink);
    snprintf(detail, sizeof detail, "position %lld, 10 ms later %lld", (long long)at, (long long)later);
    check(at == 2400 && later == 2880, "the clock: IAudioClock's position in ring frames, carried forward by QPC between wakes", detail);
    // Carried forward no further than the ring frames the device holds (4800 after the refill),
    // however long the render thread sleeps.
    fake_advance(1900000);
    int64_t carried = position(sink);
    snprintf(detail, sizeof detail, "200 ms after the reading %lld", (long long)carried);
    check(carried == 7200, "the clock is carried at most as far as the ring frames queued in the device", detail);
    // The core thread stalls (page script): nobody writes for 400 ms, the device plays on from the ring.
    for (int step = 0; step < 40; step++)
        play_step(sink, 480);
    at = position(sink);
    int in_order = 1;
    for (int64_t index = 0; index < 21600 && index < fake_heard_count; index++)
        in_order &= fake_heard[index] == (float)(index + 1);
    snprintf(detail, sizeof detail, "position %lld, heard %lld, in order %d", (long long)at, (long long)fake_heard_count, in_order);
    check(at == 21600 && fake_heard_count == 21600 && in_order, "a 400 ms stall of the writer: the device plays on from the ring and the clock moves", detail);
    // The ring runs dry: silence keeps the device fed, the clock stops at the last real frame.
    // Half periods, so the render thread sees the device part way into a run of silence.
    int64_t dry_highest = 0;
    for (int step = 0; step < 40; step++) {
        play_step(sink, 240);
        int64_t now_at = position(sink);
        if (now_at > dry_highest)
            dry_highest = now_at;
    }
    at = position(sink);
    uint32_t short_count = atomic_load(&sink_of(sink)->ran_short);
    int64_t padded = 0;
    for (int64_t index = 24000; index < fake_heard_count; index++)
        padded += fake_heard[index] == 0.0f;
    snprintf(detail, sizeof detail, "position %lld, ran short %u, silent frames heard %lld of %lld", (long long)at, short_count, (long long)padded,
             (long long)(fake_heard_count - 24000));
    check(at == 24000 && dry_highest == 24000 && short_count == 1 && padded == fake_heard_count - 24000 && padded > 0,
          "dry: silence is padded (one period at a time) and never counted as heard", detail);
    // More audio arrives: it plays after the silence already queued, and the clock goes on from 24000.
    int64_t heard_before = fake_heard_count;
    write_ramp(sink, 24001, 4800);
    play_step(sink, 0);
    int64_t queued_behind_silence = position(sink);
    snprintf(detail, sizeof detail, "position %lld", (long long)queued_behind_silence);
    check(queued_behind_silence == 24000, "refilled while the device plays silence: the clock still says 24000", detail);
    for (int step = 0; step < 6; step++)
        play_step(sink, 480);
    at = position(sink);
    int64_t first_real = -1;
    for (int64_t index = heard_before; index < fake_heard_count && first_real < 0; index++)
        if (fake_heard[index] != 0.0f)
            first_real = index;
    int64_t silent_after = first_real - heard_before;
    snprintf(detail, sizeof detail, "position %lld, first real frame %f after %lld more silent frames", (long long)at,
             first_real >= 0 ? (double)fake_heard[first_real] : -1.0, (long long)silent_after);
    check(first_real >= 0 && fake_heard[first_real] == 24001.0f && silent_after <= 480 && at == 24000 + (6 * 480 - silent_after),
          "refilled: the next real frame follows at most one period of silence; the clock counts it from 24000", detail);
    // A seek: written-but-unheard frames are dropped, the position stays, new audio follows.
    write_ramp(sink, 1000000, 48000);
    for (int step = 0; step < 5; step++)
        play_step(sink, 480);
    int64_t before_flush = position(sink);
    win32_media_audio_flush(&media, sink);
    int64_t pending = position(sink);
    win32_media_sink_render(&media, sink_of(sink));
    int64_t flushed = position(sink);
    int64_t heard_at_flush = fake_heard_count;
    write_ramp(sink, 2000000, 9600);
    win32_media_sink_render(&media, sink_of(sink));
    for (int step = 0; step < 4; step++)
        play_step(sink, 480);
    int64_t after = position(sink);
    int old_after_flush = 0;
    for (int64_t index = heard_at_flush; index < fake_heard_count; index++)
        old_after_flush += fake_heard[index] >= 1000000.0f && fake_heard[index] < 2000000.0f;
    snprintf(detail, sizeof detail, "before %lld, pending %lld, after the render %lld, after 1920 frames %lld; old frames heard after %d; resets %d, bad calls %d, first after %f",
             (long long)before_flush, (long long)pending, (long long)flushed, (long long)after, old_after_flush, client->resets, client->bad_calls,
             heard_at_flush < fake_heard_count ? (double)fake_heard[heard_at_flush] : -1.0);
    check(pending == before_flush && flushed == before_flush && after == before_flush + 1920 && old_after_flush == 0 && client->resets == 1 &&
              client->bad_calls == 0 && fake_heard[heard_at_flush] == 2000000.0f,
          "flush: the client is stopped then Reset, nothing from before is heard after, the clock goes on from where it was heard", detail);
    // Pause: the clock stops where it was heard, the client is stopped, and restarts on play.
    win32_media_audio_pause(&media, sink, 1);
    int64_t paused_at = position(sink);
    win32_media_sink_render(&media, sink_of(sink));
    fake_advance(1000000);
    play_step(sink, 480);
    int64_t still = position(sink);
    int stopped = client->started == 0;
    win32_media_audio_pause(&media, sink, 0);
    win32_media_sink_render(&media, sink_of(sink));
    snprintf(detail, sizeof detail, "paused at %lld, 100 ms later %lld, stopped %d, started again %d", (long long)paused_at, (long long)still, stopped,
             client->started);
    check(paused_at == still && stopped && client->started == 1, "pause: the clock holds, the client stops, play starts it again", detail);
    // Volume (#99's seam call): applied as frames go to the device, not into the ring.
    win32_media_audio_volume(&media, sink, 0.5f);
    for (int step = 0; step < 30; step++)
        play_step(sink, 480);  // play out what was queued at full volume
    heard_before = fake_heard_count;
    write_ramp(sink, 4000, 960);
    for (int step = 0; step < 4; step++)
        play_step(sink, 480);
    float first_loud = 0;
    for (int64_t index = heard_before; index < fake_heard_count && first_loud == 0; index++)
        first_loud = fake_heard[index];
    snprintf(detail, sizeof detail, "first frame heard after the change %f", (double)first_loud);
    check(first_loud == 2000.0f, "volume 0.5: the device hears half", detail);
    win32_media_audio_volume(&media, sink, 1.0f);
    // The device goes away (headphones out): a new client on the default endpoint, what the old
    // one held counts as heard, playback goes on.
    write_ramp(sink, 5000000, 24000);
    play_step(sink, 480);
    fake_device_invalidate();
    win32_media_sink_render(&media, sink_of(sink));
    int64_t lost_at = position(sink);
    play_step(sink, 0);
    play_step(sink, 480);
    play_step(sink, 480);
    int64_t moving = position(sink);
    FakeClient *second = fake_client_count > 1 ? fake_clients[1] : NULL;
    snprintf(detail, sizeof detail, "clients made %d, alive %d, reopened %u, second started %d, position %lld then %lld", fake_client_count,
             fake_clients_alive, (unsigned)atomic_load(&sink_of(sink)->reopened), second ? second->started : -1, (long long)lost_at, (long long)moving);
    check(fake_client_count == 2 && fake_clients_alive == 1 && atomic_load(&sink_of(sink)->reopened) == 1 && second && second->started == 1 &&
              moving > lost_at,
          "device lost: the old client is released, a new one opened and started, the clock moves on", detail);
    check(!position_went_back, "the position never went back", NULL);
    status(detail, sizeof detail);
    check(strstr(detail, "WASAPI sinks 1 open in all tabs (1 on a device; 1 opened, 0 closed)") && strstr(detail, "48000 Hz 2 ch (on a device): ring") && strstr(detail, "devices lost 1"),
          "about:media shows the sink, its ring and the device loss", detail);
    win32_media_audio_close(&media, sink);
    status(detail, sizeof detail);
    char counts[700];
    snprintf(counts, sizeof counts, "clients alive %d; %s", fake_clients_alive, detail);
    check(fake_clients_alive == 0 && strstr(detail, "WASAPI sinks 0 open in all tabs (0 on a device; 1 opened, 1 closed)"), "close: the client released, the slot free", counts);
    // No speakers when it plays: the sink plays silently on the clock (the ring is drained at the
    // stream's rate), so the video goes on; a device that appears later is picked up.
    fake_no_audio_device = 1;
    highest_position = 0;
    position_went_back = 0;
    uint64_t quiet = win32_media_audio_open(&media, 48000, 2);
    write_ramp(quiet, 1, 48000);
    win32_media_audio_pause(&media, quiet, 0);
    for (int step = 0; step < 50; step++) {
        fake_advance(100000);
        win32_media_sink_render(&media, sink_of(quiet));
    }
    int64_t silent_at = position(quiet);
    status(detail, sizeof detail);
    char line[900];
    snprintf(line, sizeof line, "position %lld after 500 ms; %s", (long long)silent_at, detail);
    check(quiet && silent_at >= 23000 && silent_at <= 24000 && strstr(detail, "no device: playing silently") != NULL,
          "no audio device at play: the clock runs through the ring silently, and about:media says so", line);
    int clients_before = fake_client_count;
    fake_no_audio_device = 0;
    for (int step = 0; step < 60; step++) {
        fake_advance(100000);
        fake_device_play(480);
        win32_media_sink_render(&media, sink_of(quiet));
    }
    int64_t later_at = position(quiet);
    FakeClient *found = fake_client_count > clients_before ? fake_clients[fake_client_count - 1] : NULL;
    snprintf(line, sizeof line, "clients %d -> %d, started %d, position %lld -> %lld, went back %d", clients_before, fake_client_count,
             found ? found->started : -1, (long long)silent_at, (long long)later_at, position_went_back);
    check(found && found->started == 1 && later_at > silent_at && !position_went_back,
          "a device that appears is opened within half a second and the clock goes on from where the silence left it", line);
    win32_media_audio_close(&media, quiet);
    win32_media_free(&media);

    // Four preloaded <audio> that never play (YouTube's search sounds): four rings, no device, no thread.
    start(0);
    uint64_t sounds[4];
    for (int index = 0; index < 4; index++) {
        sounds[index] = win32_media_audio_open(&media, 44100, 1);
        float pcm[441];
        memset(pcm, 0, sizeof pcm);
        win32_media_audio_write(&media, sounds[index], pcm, 441);
        win32_media_audio_pause(&media, sounds[index], 1);
    }
    status(detail, sizeof detail);
    snprintf(line, sizeof line, "clients %d, threads %d; %s", fake_client_count, fake_threads_started, detail);
    check(sounds[3] && fake_client_count == 0 && fake_threads_started == 0 && strstr(detail, "WASAPI sinks 4 open in all tabs (0 on a device"),
          "preloaded sinks that never played hold no device stream and no thread", line);
    for (int index = 0; index < 4; index++)
        win32_media_audio_close(&media, sounds[index]);
    status(detail, sizeof detail);
    check(strstr(detail, "WASAPI sinks 0 open in all tabs") != NULL, "closing never-played sinks", detail);
    win32_media_free(&media);
}

// ---- the sink with a real render thread (TSan: the ring, the published clock) ----------------------

// #108: the core's media thread opens decoders. Platform.media_thread_begin runs on it first
// (win32_media_thread_begin: COM there); canPlayType's answer came from the core thread and is cached,
// so nothing else on the media thread's way to MFTs would initialise COM.
static void *media_thread_open(void *argument)
{
    (void)argument;
    win32_media_thread_begin(&media);
    uint64_t decoder = open_h264();
    if (decoder)
        win32_media_decoder_close(&media, decoder);
    return (void *)(uintptr_t)(decoder != 0);
}

static void media_thread_case(void)
{
    char detail[200];
    start(0);
    fake_register(1, &MFVideoFormat_H264, "Microsoft H264 Video Decoder MFT", -1);
    check(win32_media_supports(&media, "avc1.64001f") == 1, "media_thread: the core thread's canPlayType", NULL);
    pthread_t thread;
    void *opened = NULL;
    pthread_create(&thread, NULL, media_thread_open, NULL);
    pthread_join(thread, &opened);
    snprintf(detail, sizeof detail, "opened %d, MF objects made without COM on that thread: %d", opened != NULL, fake_calls_without_com);
    check(opened != NULL && fake_calls_without_com == 0, "media_thread: a decoder opens with COM on the media thread", detail);
}

static void threaded_case(void)
{
    char detail[300];
    start(1);
    highest_position = 0;
    position_went_back = 0;
    uint64_t sink = win32_media_audio_open(&media, 48000, 2);
    check(sink != 0, "threaded: open starts a render thread", NULL);
    if (!sink)
        return;
    win32_media_audio_pause(&media, sink, 0);
    float next = 1;
    int64_t written = 0;
    struct timespec pause = {0, 200000};
    // 20 s of audio through a 4 s ring (it wraps five times), written in uneven pieces while the
    // device plays 10 ms at a time on its own clock.
    for (int step = 0; step < 2000; step++) {
        uint32_t pieces = (uint32_t)(240 + (step * 37) % 720);
        if (written < 960000) {
            uint32_t taken = write_ramp(sink, next, pieces);
            next += (float)taken;
            written += taken;
        }
        fake_device_play(480);
        fake_advance(100000);
        position(sink);
        nanosleep(&pause, NULL);
    }
    for (int step = 0; step < 400; step++) {
        fake_device_play(480);
        fake_advance(100000);
        position(sink);
        nanosleep(&pause, NULL);
    }
    // Every real frame heard, in order, with silence only between them.
    float expected = 1;
    int broken = 0;
    for (int64_t index = 0; index < fake_heard_count && !broken; index++) {
        if (fake_heard[index] == 0.0f)
            continue;
        if (fake_heard[index] != expected)
            broken = 1;
        expected = fake_heard[index] + 1;
    }
    int64_t at = position(sink);
    snprintf(detail, sizeof detail, "written %lld, heard up to %.0f, broken %d, position %lld, went back %d", (long long)written, (double)(expected - 1), broken,
             (long long)at, position_went_back);
    check(!broken && expected - 1 > 0 && !position_went_back && at <= written && at >= (int64_t)(expected - 1) - 4800,
          "threaded: every frame heard once and in order across ring wraps; the clock monotonic", detail);
    win32_media_audio_close(&media, sink);
    snprintf(detail, sizeof detail, "clients alive %d, COM initialisations left by the render thread %d", fake_clients_alive, fake_com_balance() - com_before);
    check(fake_clients_alive == 0 && fake_com_balance() - com_before == 0, "threaded: close joins the render thread (which undid its COM) and releases the client",
          detail);
    win32_media_free(&media);
}

int main(void)
{
    support_cases();
    h264_cases();
    h264_hold_cases();
    aac_cases();
    av1_cases();
    sink_cases();
    media_thread_case();
    threaded_case();
    return check_summary("media_windows");
}
