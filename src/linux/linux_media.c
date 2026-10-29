// Media for the Linux skin (#90): platform.h's pull seam (#89) over the system's libavcodec
// (decode only: our own demuxers stay in the core), swscale for BGRA, swresample for float PCM,
// and an ALSA sink. The seam's calls come one at a time under the core's media lock (#108): from
// the core's media thread (opted in below), or from the core thread at a seek, a pause or a close;
// so a page's script on the core thread no longer starves the ALSA buffer. media_decode_image is
// the core's image decode worker's.
//
// Decoders: whatever this system's libavcodec build has for the codec strings our demuxers
// produce (Debian's: H.264, HEVC, VP8, VP9, AV1 through libdav1d, AAC, MP3, Opus, Vorbis, FLAC);
// media_supports asks it, so canPlayType answers honestly per machine. Frame threading is on
// (thread_count 0: libavcodec picks), which delays the first picture by a frame per thread; the
// core keeps up to 8 samples outstanding, which covers it. A sample libavcodec calls invalid is
// dropped (decoders conceal); 16 in a row mean the stream is broken.
//
// Sink: ALSA "default", float interleaved, ~100 ms of buffer, non-blocking writes. Its position
// (the media clock while audio plays) is frames written minus what ALSA still holds. A device
// that cannot pause is dropped on pause instead: what it held is counted as played, so the
// clock jumps by up to the buffer (~100 ms) on resume. Without a sound card (this VM, a
// headless box) the first failed open switches the process to media_fake's clock sink, which
// plays at the clock's pace: the player, its clock and A/V sync behave as with a card, silently.
//
// Opus pre-skip (codec_delay_us) is not trimmed here: the first 6.5 ms of an Opus track are
// heard as the decoder made them.
#include "media_fake.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <alsa/asoundlib.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "linux_skin.h"

#define BROKEN_IN_A_ROW 16

// sws_scale's destination rows are this many bytes apart (rounded up), with this much spare after
// the last one. libswscale's x86 converters write whole pixel groups: into a block of exactly
// width * height * 4 they wrote past its end (#109: 24 bytes for 426x240, YouTube's 240p, which
// landed on glibc's next chunk header: "malloc(): corrupted top size"; 56 for 2x2), and at 854x480
// they left the right edge unwritten. Measured over 6930 sizes x yuv420p/nv12/yuv420p10 on SSSE3:
// rows rounded to 32 bytes still overran in 498 cases, rounded to 64 in none. Wider SIMD (AVX2,
// AVX-512) was not measured; the tail is the margin for it. ASan cannot see this overrun
// (libswscale is not instrumented): tests/test_linux_media.c puts a guard page after the block.
#define SCALE_ROW_ALIGN 64
#define SCALE_TAIL_BYTES 64

// ---- codecs ------------------------------------------------------------------------------------------

// The libavcodec codec for an RFC 6381 codec string as media.c spells them; AV_CODEC_ID_NONE
// for anything else.
static enum AVCodecID codec_id(const char *codec)
{
    if (strncmp(codec, "avc1", 4) == 0 || strncmp(codec, "avc3", 4) == 0)
        return AV_CODEC_ID_H264;
    if (strncmp(codec, "hvc1", 4) == 0 || strncmp(codec, "hev1", 4) == 0)
        return AV_CODEC_ID_HEVC;
    if (strcmp(codec, "vp8") == 0 || strncmp(codec, "vp08", 4) == 0)
        return AV_CODEC_ID_VP8;
    if (strcmp(codec, "vp9") == 0 || strncmp(codec, "vp09", 4) == 0)
        return AV_CODEC_ID_VP9;
    if (strncmp(codec, "av01", 4) == 0)
        return AV_CODEC_ID_AV1;
    if (strcmp(codec, "mp3") == 0 || strcasecmp(codec, "mp4a.69") == 0 || strcasecmp(codec, "mp4a.6b") == 0 ||
        strcasecmp(codec, "mp4a.40.34") == 0)
        return AV_CODEC_ID_MP3;
    if (strncmp(codec, "mp4a.", 5) == 0)
        return AV_CODEC_ID_AAC;
    if (strcmp(codec, "opus") == 0)
        return AV_CODEC_ID_OPUS;
    if (strcmp(codec, "vorbis") == 0)
        return AV_CODEC_ID_VORBIS;
    if (strcmp(codec, "flac") == 0)
        return AV_CODEC_ID_FLAC;
    return AV_CODEC_ID_NONE;
}

// AV1 goes to libdav1d by name: libavcodec's own "av1" decoder only drives hardware decoders and
// fails without one, and which of the two avcodec_find_decoder returns depends on the build.
static const AVCodec *find_decoder(enum AVCodecID id)
{
    if (id == AV_CODEC_ID_NONE)
        return NULL;
    if (id == AV_CODEC_ID_AV1) {
        const AVCodec *dav1d = avcodec_find_decoder_by_name("libdav1d");
        if (dav1d)
            return dav1d;
    }
    return avcodec_find_decoder(id);
}

static int media_supports(void *context, const char *codec)
{
    (void)context;
    return find_decoder(codec_id(codec)) != NULL;
}

static LinuxDecoder *decoder_of(App *app, uint64_t handle)
{
    if (handle == 0 || handle > LINUX_DECODERS || !app->media.decoders[handle - 1].used)
        return NULL;
    return &app->media.decoders[handle - 1];
}

static void decoder_free(LinuxDecoder *decoder)
{
    avcodec_free_context(&decoder->codec);
    av_packet_free(&decoder->packet);
    av_frame_free(&decoder->frame);
    sws_freeContext(decoder->scaler);
    swr_free(&decoder->resampler);
    free(decoder->pixels);
    free(decoder->pcm);
    memset(decoder, 0, sizeof *decoder);
}

static uint64_t decoder_open(void *context, const PlatformMediaConfig *config)
{
    App *app = context;
    const AVCodec *codec = find_decoder(codec_id(config->codec));
    if (!codec)
        return 0;
    uint32_t slot = 0;
    while (slot < LINUX_DECODERS && app->media.decoders[slot].used)
        slot++;
    if (slot == LINUX_DECODERS)
        return 0;
    LinuxDecoder *decoder = &app->media.decoders[slot];
    memset(decoder, 0, sizeof *decoder);
    decoder->codec = avcodec_alloc_context3(codec);
    decoder->packet = av_packet_alloc();
    decoder->frame = av_frame_alloc();
    if (!decoder->codec || !decoder->packet || !decoder->frame) {
        decoder_free(decoder);
        return 0;
    }
    AVCodecContext *state = decoder->codec;
    // Timestamps travel in microseconds both ways.
    state->pkt_timebase = (AVRational){1, 1000000};
    if (config->extra && config->extra_length > 0 && config->extra_length < (1u << 24)) {
        state->extradata = av_mallocz(config->extra_length + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!state->extradata) {
            decoder_free(decoder);
            return 0;
        }
        memcpy(state->extradata, config->extra, config->extra_length);
        state->extradata_size = (int)config->extra_length;
    }
    decoder->kind = config->kind;
    decoder->colorspace = -1;
    decoder->color_range = -1;
    if (config->kind == 1) {
        state->width = (int)config->width;
        state->height = (int)config->height;
        state->thread_count = 0;
    } else {
        state->sample_rate = (int)config->sample_rate;
        av_channel_layout_default(&state->ch_layout, config->channels > 0 ? (int)config->channels : 2);
    }
    if (avcodec_open2(state, codec, NULL) < 0) {
        decoder_free(decoder);
        return 0;
    }
    decoder->used = 1;
    return slot + 1;
}

static int decoder_feed(void *context, uint64_t handle, const PlatformMediaSample *sample)
{
    App *app = context;
    LinuxDecoder *decoder = decoder_of(app, handle);
    if (!decoder)
        return -1;
    if (!sample) {
        int result = avcodec_send_packet(decoder->codec, NULL);
        return result == 0 || result == AVERROR_EOF ? 0 : result == AVERROR(EAGAIN) ? 1 : -1;
    }
    av_packet_unref(decoder->packet);
    if (sample->length > INT32_MAX || av_new_packet(decoder->packet, (int)sample->length) < 0)
        return -1;
    memcpy(decoder->packet->data, sample->bytes, sample->length);
    decoder->packet->pts = sample->pts_us;
    decoder->packet->dts = sample->dts_us;
    decoder->packet->duration = sample->duration_us;
    if (sample->keyframe)
        decoder->packet->flags |= AV_PKT_FLAG_KEY;
    int result = avcodec_send_packet(decoder->codec, decoder->packet);
    if (result == 0) {
        decoder->invalid_in_a_row = 0;
        return 0;
    }
    if (result == AVERROR(EAGAIN))
        return 1;
    // One bad sample is dropped, as a decoder conceals it; a run of them is a broken stream.
    if (result == AVERROR_INVALIDDATA)
        return ++decoder->invalid_in_a_row >= BROKEN_IN_A_ROW ? -1 : 0;
    return -1;
}

// The picture as opaque BGRA rows, in the frame's own colour matrix and range (BT.709 for HD,
// full range for JPEG-style streams) so colours match other players.
static int convert_picture(LinuxDecoder *decoder, PlatformMediaOutput *output)
{
    AVFrame *frame = decoder->frame;
    int width = frame->width;
    int height = frame->height;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384)
        return -1;
    size_t stride = ((size_t)width * 4 + SCALE_ROW_ALIGN - 1) & ~(size_t)(SCALE_ROW_ALIGN - 1);
    size_t bytes = stride * (size_t)height + SCALE_TAIL_BYTES;
    if (bytes > decoder->pixels_capacity) {
        uint8_t *grown = realloc(decoder->pixels, bytes);
        if (!grown)
            return -1;
        decoder->pixels = grown;
        decoder->pixels_capacity = bytes;
    }
    struct SwsContext *previous = decoder->scaler;
    decoder->scaler = sws_getCachedContext(decoder->scaler, width, height, (enum AVPixelFormat)frame->format, width, height, AV_PIX_FMT_BGRA,
                                           SWS_BILINEAR, NULL, NULL, NULL);
    if (!decoder->scaler)
        return -1;
    if (decoder->scaler != previous || (int)frame->colorspace != decoder->colorspace || (int)frame->color_range != decoder->color_range) {
        decoder->colorspace = (int)frame->colorspace;
        decoder->color_range = (int)frame->color_range;
        int matrix = frame->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : frame->colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 : SWS_CS_DEFAULT;
        sws_setColorspaceDetails(decoder->scaler, sws_getCoefficients(matrix), frame->color_range == AVCOL_RANGE_JPEG,
                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    }
    uint8_t *destination[4] = {decoder->pixels, NULL, NULL, NULL};
    int strides[4] = {(int)stride, 0, 0, 0};
    sws_scale(decoder->scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, height, destination, strides);
    output->bgra = decoder->pixels;
    output->width = (uint32_t)width;
    output->height = (uint32_t)height;
    output->stride = (uint32_t)stride;
    output->surface = 0;
    return 0;
}

static int convert_samples(LinuxDecoder *decoder, PlatformMediaOutput *output)
{
    AVFrame *frame = decoder->frame;
    int channels = frame->ch_layout.nb_channels;
    if (channels <= 0 || frame->sample_rate <= 0 || frame->nb_samples <= 0)
        return -1;
    if (!decoder->resampler || decoder->resampler_format != frame->format || decoder->resampler_rate != frame->sample_rate ||
        decoder->resampler_channels != channels) {
        swr_free(&decoder->resampler);
        if (swr_alloc_set_opts2(&decoder->resampler, &frame->ch_layout, AV_SAMPLE_FMT_FLT, frame->sample_rate, &frame->ch_layout,
                                (enum AVSampleFormat)frame->format, frame->sample_rate, 0, NULL) < 0 ||
            swr_init(decoder->resampler) < 0)
            return -1;
        decoder->resampler_format = frame->format;
        decoder->resampler_rate = frame->sample_rate;
        decoder->resampler_channels = channels;
    }
    size_t floats = (size_t)frame->nb_samples * (size_t)channels;
    if (floats > decoder->pcm_capacity) {
        float *grown = realloc(decoder->pcm, floats * sizeof *grown);
        if (!grown)
            return -1;
        decoder->pcm = grown;
        decoder->pcm_capacity = floats;
    }
    uint8_t *destination[1] = {(uint8_t *)decoder->pcm};
    int converted = swr_convert(decoder->resampler, destination, frame->nb_samples, (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (converted < 0)
        return -1;
    output->pcm = decoder->pcm;
    output->frames = (uint32_t)converted;
    output->channels = (uint32_t)channels;
    output->sample_rate = (uint32_t)frame->sample_rate;
    return 0;
}

static int decoder_output(void *context, uint64_t handle, PlatformMediaOutput *output)
{
    App *app = context;
    LinuxDecoder *decoder = decoder_of(app, handle);
    if (!decoder)
        return -1;
    memset(output, 0, sizeof *output);
    for (int attempt = 0; attempt < BROKEN_IN_A_ROW; attempt++) {
        av_frame_unref(decoder->frame);
        int result = avcodec_receive_frame(decoder->codec, decoder->frame);
        if (result == AVERROR(EAGAIN))
            return 0;
        if (result == AVERROR_EOF)
            return 2;
        if (result == AVERROR_INVALIDDATA)
            continue;  // frame threads report a bad sample here: it is skipped
        if (result < 0)
            return -1;
        AVFrame *frame = decoder->frame;
        output->pts_us = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
        output->duration_us = frame->duration > 0 ? frame->duration : 0;
        int converted = decoder->kind == 1 ? convert_picture(decoder, output) : convert_samples(decoder, output);
        return converted == 0 ? 1 : -1;
    }
    return -1;
}

static void decoder_flush(void *context, uint64_t handle)
{
    LinuxDecoder *decoder = decoder_of(context, handle);
    if (decoder)
        avcodec_flush_buffers(decoder->codec);
}

static void decoder_close(void *context, uint64_t handle)
{
    LinuxDecoder *decoder = decoder_of(context, handle);
    if (decoder)
        decoder_free(decoder);
}

// ---- the audio sink -------------------------------------------------------------------------------------

static LinuxSink *sink_of(App *app, uint64_t handle)
{
    if (handle == 0 || handle > LINUX_SINKS || !app->media.sinks[handle - 1].used)
        return NULL;
    return &app->media.sinks[handle - 1];
}

// ALSA prints to stderr on every failed open ("cannot find card '0'"); the skin says it once.
static void alsa_quiet(const char *file, int line, const char *function, int error, const char *format, ...)
{
    (void)file;
    (void)line;
    (void)function;
    (void)error;
    (void)format;
}

static int alsa_open(LinuxSink *sink, uint32_t sample_rate, uint32_t channels)
{
    snd_pcm_t *pcm = NULL;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0)
        return -1;
    // Soft resampling on: a card without 44.1 kHz still plays a 44.1 kHz track.
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED, channels, sample_rate, 1, 100000) < 0) {
        snd_pcm_close(pcm);
        return -1;
    }
    snd_pcm_hw_params_t *parameters;
    snd_pcm_hw_params_alloca(&parameters);
    sink->can_pause = snd_pcm_hw_params_current(pcm, parameters) == 0 && snd_pcm_hw_params_can_pause(parameters);
    // Start on the first frame written. snd_pcm_set_params' default waits for a full buffer
    // (100 ms), so less than that after a flush -- a seek into the last 100 ms of a track --
    // never starts the device, its position never moves, and the clock it drives stops for
    // good (found with ALSA's null device, which never starts on its own at all).
    snd_pcm_sw_params_t *software;
    snd_pcm_sw_params_alloca(&software);
    if (snd_pcm_sw_params_current(pcm, software) != 0 || snd_pcm_sw_params_set_start_threshold(pcm, software, 1) != 0 ||
        snd_pcm_sw_params(pcm, software) != 0) {
        snd_pcm_close(pcm);
        return -1;
    }
    sink->pcm = (struct _snd_pcm *)pcm;
    return 0;
}

static uint64_t audio_open(void *context, uint32_t sample_rate, uint32_t channels)
{
    App *app = context;
    LinuxMedia *media = &app->media;
    if (sample_rate == 0 || channels == 0 || channels > 8)
        return 0;
    uint32_t slot = 0;
    while (slot < LINUX_SINKS && media->sinks[slot].used)
        slot++;
    if (slot == LINUX_SINKS)
        return 0;
    LinuxSink *sink = &media->sinks[slot];
    memset(sink, 0, sizeof *sink);
    sink->sample_rate = sample_rate;
    sink->channels = channels;
    if (media->no_sound_card || alsa_open(sink, sample_rate, channels) != 0) {
        if (!media->no_sound_card && app->trace)
            fprintf(stderr, "audio: no ALSA device; the clock sink plays silently from now on\n");
        media->no_sound_card = 1;
        sink->fake_sink = media_fake_audio_open(&media->fake, sample_rate, channels);
        if (!sink->fake_sink)
            return 0;
    }
    if (app->trace)
        fprintf(stderr, "audio sink %u: %s %u Hz %u channels%s\n", slot + 1, sink->pcm ? "ALSA default" : "clock", sample_rate, channels,
                sink->pcm ? (sink->can_pause ? ", pauses" : ", drops on pause") : "");
    sink->used = 1;
    return slot + 1;
}

// Frames handed to ALSA and not heard yet.
static int64_t alsa_queued(LinuxSink *sink)
{
    snd_pcm_t *pcm = (snd_pcm_t *)sink->pcm;
    int64_t unplayed = sink->written - sink->dropped;
    snd_pcm_state_t state = snd_pcm_state(pcm);
    if (state == SND_PCM_STATE_PREPARED)
        return unplayed;  // not started: everything written is still waiting
    if (state != SND_PCM_STATE_RUNNING && state != SND_PCM_STATE_DRAINING && state != SND_PCM_STATE_PAUSED)
        return 0;  // an underrun: all of it was played
    snd_pcm_sframes_t delay = 0;
    if (snd_pcm_delay(pcm, &delay) < 0 || delay < 0)
        return 0;
    return delay < unplayed ? delay : unplayed;
}

static uint32_t audio_write(void *context, uint64_t handle, const float *pcm, uint32_t frames)
{
    App *app = context;
    LinuxSink *sink = sink_of(app, handle);
    if (!sink || frames == 0)
        return 0;
    if (!sink->pcm)
        return media_fake_audio_write(&app->media.fake, sink->fake_sink, pcm, frames);
    // A paused sink takes nothing: ALSA starts playing once its buffer fills, paused or not.
    if (sink->paused)
        return 0;
    snd_pcm_t *device = (snd_pcm_t *)sink->pcm;
    snd_pcm_sframes_t written = snd_pcm_writei(device, pcm, frames);
    if (written == -EPIPE || written == -ESTRPIPE) {
        // An underrun (the page was busy): what was written was all played; start again.
        snd_pcm_recover(device, (int)written, 1);
        sink->dropped = sink->written;
        written = snd_pcm_writei(device, pcm, frames);
    }
    if (written < 0)
        return 0;
    sink->written += written;
    return (uint32_t)written;
}

static int64_t audio_position(void *context, uint64_t handle)
{
    App *app = context;
    LinuxSink *sink = sink_of(app, handle);
    if (!sink)
        return -1;
    if (!sink->pcm)
        return media_fake_audio_position(&app->media.fake, sink->fake_sink);
    int64_t position = sink->written - alsa_queued(sink);
    // Never backwards: the clock a page sees must not either.
    if (position < sink->last_position)
        position = sink->last_position;
    sink->last_position = position;
    return position;
}

static void audio_pause(void *context, uint64_t handle, int paused)
{
    App *app = context;
    LinuxSink *sink = sink_of(app, handle);
    if (!sink)
        return;
    if (!sink->pcm) {
        media_fake_audio_pause(&app->media.fake, sink->fake_sink, paused);
        return;
    }
    if (sink->paused == (paused != 0))
        return;
    sink->paused = paused != 0;
    snd_pcm_t *device = (snd_pcm_t *)sink->pcm;
    snd_pcm_state_t state = snd_pcm_state(device);
    if (paused && state == SND_PCM_STATE_RUNNING) {
        if (!sink->can_pause || snd_pcm_pause(device, 1) < 0) {
            sink->last_position = sink->written;
            sink->dropped = sink->written;
            snd_pcm_drop(device);
            snd_pcm_prepare(device);
        }
    } else if (!paused && state == SND_PCM_STATE_PAUSED) {
        snd_pcm_pause(device, 0);
    }
}

static void audio_flush(void *context, uint64_t handle)
{
    App *app = context;
    LinuxSink *sink = sink_of(app, handle);
    if (!sink)
        return;
    if (!sink->pcm) {
        media_fake_audio_flush(&app->media.fake, sink->fake_sink);
        return;
    }
    snd_pcm_t *device = (snd_pcm_t *)sink->pcm;
    snd_pcm_drop(device);
    snd_pcm_prepare(device);
    // What was dropped counts as played, so the position stays monotonic.
    sink->dropped = sink->written;
    sink->last_position = sink->written;
}

static void audio_close(void *context, uint64_t handle)
{
    App *app = context;
    LinuxSink *sink = sink_of(app, handle);
    if (!sink)
        return;
    if (sink->pcm)
        snd_pcm_close((snd_pcm_t *)sink->pcm);
    else
        media_fake_audio_close(&app->media.fake, sink->fake_sink);
    memset(sink, 0, sizeof *sink);
}

// ---- WebP pictures (decode worker thread) ---------------------------------------------------------------

// WebP through libavcodec's decoder (still pictures; animated WebP is refused by this libavcodec
// and stays broken, as AVIF does: neither has a C decoder in the core). Pixels are RGBA
// premultiplied, malloc'd; the handle is their address, which image_ready hands to the shown
// tab (linux_platform.c) or image_discard frees. Each call has its own codec state, so the
// worker thread shares nothing with the core thread here.
static int decode_image(void *context, const uint8_t *bytes, size_t length, uint32_t maximum_width, uint32_t maximum_height, PlatformImage *image)
{
    (void)context;
    if (length < 16 || length > (64u << 20) || memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WEBP", 4) != 0)
        return -1;
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_WEBP);
    if (!codec)
        return -1;
    AVCodecContext *state = avcodec_alloc_context3(codec);
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    struct SwsContext *scaler = NULL;
    uint8_t *pixels = NULL;
    int status = -1;
    if (!state || !packet || !frame || avcodec_open2(state, codec, NULL) < 0 || av_new_packet(packet, (int)length) < 0)
        goto done;
    memcpy(packet->data, bytes, length);
    if (avcodec_send_packet(state, packet) < 0 || avcodec_receive_frame(state, frame) < 0)
        goto done;
    int natural_width = frame->width;
    int natural_height = frame->height;
    if (natural_width <= 0 || natural_height <= 0 || natural_width > 16383 || natural_height > 16383)
        goto done;
    // Scaled down (never up) to fit the core's limit, keeping the aspect ratio.
    double scale = 1.0;
    if (maximum_width > 0 && (uint32_t)natural_width > maximum_width)
        scale = (double)maximum_width / natural_width;
    if (maximum_height > 0 && (uint32_t)natural_height * scale > maximum_height)
        scale = (double)maximum_height / natural_height;
    int width = (int)(natural_width * scale + 0.5);
    int height = (int)(natural_height * scale + 0.5);
    if (width < 1)
        width = 1;
    if (height < 1)
        height = 1;
    size_t stride = ((size_t)width * 4 + SCALE_ROW_ALIGN - 1) & ~(size_t)(SCALE_ROW_ALIGN - 1);
    pixels = malloc(stride * (size_t)height + SCALE_TAIL_BYTES);
    scaler = sws_getContext(natural_width, natural_height, (enum AVPixelFormat)frame->format, width, height, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL,
                            NULL, NULL);
    if (!pixels || !scaler)
        goto done;
    uint8_t *destination[4] = {pixels, NULL, NULL, NULL};
    int strides[4] = {(int)stride, 0, 0, 0};
    sws_scale(scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, natural_height, destination, strides);
    // The core takes tight rows: closed up in place (each row moves down, never over one not yet moved).
    for (int row = 1; row < height; row++)
        memmove(pixels + (size_t)row * width * 4, pixels + (size_t)row * stride, (size_t)width * 4);
    // raster.h wants premultiplied RGBA, as image.c makes it.
    for (size_t at = 0; at < (size_t)width * height * 4; at += 4) {
        uint32_t alpha = pixels[at + 3];
        if (alpha == 255)
            continue;
        pixels[at] = (uint8_t)((pixels[at] * alpha + 127) / 255);
        pixels[at + 1] = (uint8_t)((pixels[at + 1] * alpha + 127) / 255);
        pixels[at + 2] = (uint8_t)((pixels[at + 2] * alpha + 127) / 255);
    }
    image->pixel_width = (uint32_t)width;
    image->pixel_height = (uint32_t)height;
    image->natural_width = (uint32_t)natural_width;
    image->natural_height = (uint32_t)natural_height;
    image->handle = (uint64_t)(uintptr_t)pixels;
    pixels = NULL;
    status = 0;
done:
    free(pixels);
    sws_freeContext(scaler);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&state);
    return status;
}

static void image_discard(void *context, uint64_t handle)
{
    (void)context;
    free((void *)(uintptr_t)handle);
}

// ---- setup ---------------------------------------------------------------------------------------------------

static int64_t fake_clock(void *opaque)
{
    (void)opaque;
    return platform_now_ms();
}

void media_start(App *app)
{
    media_fake_init(&app->media.fake, fake_clock, app);
    snd_lib_error_set_handler(alsa_quiet);
    av_log_set_level(app->trace ? AV_LOG_WARNING : AV_LOG_QUIET);
}

void media_stop(App *app)
{
    for (uint32_t index = 0; index < LINUX_DECODERS; index++) {
        if (app->media.decoders[index].used)
            decoder_free(&app->media.decoders[index]);
    }
    for (uint32_t index = 0; index < LINUX_SINKS; index++) {
        if (app->media.sinks[index].used)
            audio_close(app, index + 1);
    }
    media_fake_free(&app->media.fake);
}

void media_install(App *app, Platform *platform)
{
    (void)app;
    platform->media_threaded = 1;  // #108: the core ticks media on its own thread
    platform->media_supports = media_supports;
    platform->decoder_open = decoder_open;
    platform->decoder_feed = decoder_feed;
    platform->decoder_output = decoder_output;
    platform->decoder_flush = decoder_flush;
    platform->decoder_close = decoder_close;
    platform->audio_open = audio_open;
    platform->audio_write = audio_write;
    platform->audio_position = audio_position;
    platform->audio_pause = audio_pause;
    platform->audio_flush = audio_flush;
    platform->audio_close = audio_close;
    platform->decode_image = decode_image;
    platform->image_discard = image_discard;
}
