// The codec-free decoder and sink (#89); media_fake.h has the contract.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media_fake.h"

// Decode order in, presentation order out: a frame leaves once this many later ones are in
// (B-frame streams reorder by two or three), or when the input has ended.
#define REORDER_DEPTH 3

void media_fake_init(MediaFake *fake, int64_t (*clock)(void *opaque), void *opaque)
{
    memset(fake, 0, sizeof *fake);
    fake->clock = clock;
    fake->clock_opaque = opaque;
}

void media_fake_free(MediaFake *fake)
{
    for (uint32_t index = 0; index < MEDIA_FAKE_DECODERS; index++) {
        free(fake->decoders[index].pixels);
        free(fake->decoders[index].pcm);
    }
    memset(fake->decoders, 0, sizeof fake->decoders);
    memset(fake->sinks, 0, sizeof fake->sinks);
}

int media_fake_supports(MediaFake *fake, const char *codec)
{
    (void)fake;
    static const char *const families[] = {"avc1", "avc3", "hvc1", "hev1", "av01", "vp8", "vp9", "vp09", "vp08", "mp4a", "opus", "vorbis", "flac", "mp3"};
    for (size_t index = 0; index < sizeof families / sizeof families[0]; index++) {
        size_t length = strlen(families[index]);
        if (strncmp(codec, families[index], length) == 0 && (codec[length] == 0 || codec[length] == '.'))
            return 1;
    }
    return 0;
}

static MediaFakeDecoder *decoder_of(MediaFake *fake, uint64_t handle)
{
    if (handle == 0 || handle > MEDIA_FAKE_DECODERS || !fake->decoders[handle - 1].used)
        return NULL;
    return &fake->decoders[handle - 1];
}

uint64_t media_fake_decoder_open(MediaFake *fake, const PlatformMediaConfig *config)
{
    if (!media_fake_supports(fake, config->codec))
        return 0;
    for (uint32_t index = 0; index < MEDIA_FAKE_DECODERS; index++) {
        MediaFakeDecoder *decoder = &fake->decoders[index];
        if (decoder->used)
            continue;
        uint8_t *pixels = decoder->pixels;
        float *pcm = decoder->pcm;
        uint32_t pcm_capacity = decoder->pcm_capacity;
        memset(decoder, 0, sizeof *decoder);
        decoder->pixels = pixels;
        decoder->pcm = pcm;
        decoder->pcm_capacity = pcm_capacity;
        decoder->used = 1;
        decoder->kind = config->kind;
        // A frame of the coded size, kept small: what the skin draws is scaled anyway.
        decoder->width = config->width > 0 && config->width <= 4096 ? config->width : 16;
        decoder->height = config->height > 0 && config->height <= 4096 ? config->height : 16;
        decoder->sample_rate = config->sample_rate > 0 && config->sample_rate <= 384000 ? config->sample_rate : 48000;
        decoder->channels = config->channels > 0 && config->channels <= 8 ? config->channels : 2;
        if (decoder->kind == 1) {
            free(decoder->pixels);
            decoder->pixels = malloc((size_t)decoder->width * decoder->height * 4);
            if (!decoder->pixels) {
                decoder->used = 0;
                return 0;
            }
        }
        fake->decoders_opened++;
        return index + 1;
    }
    return 0;
}

int media_fake_decoder_feed(MediaFake *fake, uint64_t handle, const PlatformMediaSample *sample)
{
    MediaFakeDecoder *decoder = decoder_of(fake, handle);
    if (!decoder)
        return -1;
    if (!sample) {
        decoder->draining = 1;
        return 0;
    }
    if (decoder->pending_count == MEDIA_FAKE_REORDER)
        return 1;  // full: the caller takes output first
    decoder->draining = 0;
    decoder->pending[decoder->pending_count].pts_us = sample->pts_us;
    decoder->pending[decoder->pending_count].duration_us = sample->duration_us;
    decoder->pending_count++;
    fake->samples_fed++;
    return 0;
}

int media_fake_decoder_output(MediaFake *fake, uint64_t handle, PlatformMediaOutput *output)
{
    MediaFakeDecoder *decoder = decoder_of(fake, handle);
    if (!decoder)
        return -1;
    uint32_t depth = decoder->kind == 1 ? REORDER_DEPTH : 0;
    if (decoder->pending_count == 0)
        return decoder->draining ? 2 : 0;
    if (decoder->pending_count <= depth && !decoder->draining)
        return 0;
    uint32_t earliest = 0;
    for (uint32_t index = 1; index < decoder->pending_count; index++)
        if (decoder->pending[index].pts_us < decoder->pending[earliest].pts_us)
            earliest = index;
    MediaFakeOutput taken = decoder->pending[earliest];
    decoder->pending[earliest] = decoder->pending[decoder->pending_count - 1];
    decoder->pending_count--;
    memset(output, 0, sizeof *output);
    output->pts_us = taken.pts_us;
    output->duration_us = taken.duration_us;
    if (decoder->kind == 1) {
        // A shade that steps every 40 ms of media time: frames differ, a screenshot shows it.
        uint8_t shade = (uint8_t)(40 + (taken.pts_us / 40000) % 180);
        uint32_t pixel = 0xFF000000u | (uint32_t)shade << 16 | (uint32_t)(shade / 2) << 8 | (uint32_t)(255 - shade);
        size_t count = (size_t)decoder->width * decoder->height;
        uint32_t *pixels = (uint32_t *)decoder->pixels;
        for (size_t index = 0; index < count; index++)
            pixels[index] = pixel;
        // The last pixel carries the timestamp in ms (24 bits, alpha opaque): a test reads which
        // picture reached the skin when (#108's A/V and stall tests).
        if (count > 0) {
            uint32_t milliseconds = (uint32_t)(taken.pts_us / 1000) & 0xFFFFFFu;
            pixels[count - 1] = 0xFF000000u | milliseconds;
        }
        output->bgra = decoder->pixels;
        output->width = decoder->width;
        output->height = decoder->height;
        output->stride = decoder->width * 4;
    } else {
        int64_t frames = taken.duration_us > 0 ? taken.duration_us * decoder->sample_rate / 1000000 : 0;
        if (frames > 192000)
            frames = 192000;
        uint32_t needed = (uint32_t)frames * decoder->channels;
        if (needed > decoder->pcm_capacity) {
            float *grown = realloc(decoder->pcm, (size_t)needed * sizeof *grown);
            if (!grown)
                return -1;
            decoder->pcm = grown;
            decoder->pcm_capacity = needed;
        }
        if (needed)
            memset(decoder->pcm, 0, (size_t)needed * sizeof *decoder->pcm);
        output->pcm = decoder->pcm;
        output->frames = (uint32_t)frames;
        output->channels = decoder->channels;
        output->sample_rate = decoder->sample_rate;
    }
    fake->outputs++;
    return 1;
}

void media_fake_decoder_flush(MediaFake *fake, uint64_t handle)
{
    MediaFakeDecoder *decoder = decoder_of(fake, handle);
    if (!decoder)
        return;
    decoder->pending_count = 0;
    decoder->draining = 0;
}

void media_fake_decoder_close(MediaFake *fake, uint64_t handle)
{
    MediaFakeDecoder *decoder = decoder_of(fake, handle);
    if (!decoder)
        return;
    decoder->used = 0;
    decoder->pending_count = 0;
    fake->decoders_closed++;
}

static MediaFakeSink *sink_of(MediaFake *fake, uint64_t handle)
{
    if (handle == 0 || handle > MEDIA_FAKE_SINKS || !fake->sinks[handle - 1].used)
        return NULL;
    return &fake->sinks[handle - 1];
}

static int64_t now_ms(MediaFake *fake)
{
    return fake->clock ? fake->clock(fake->clock_opaque) : 0;
}

// Frames played by now: from the anchor at the sink's rate, never past what was written.
static int64_t played(MediaFake *fake, MediaFakeSink *sink)
{
    if (sink->paused)
        return sink->played_base;
    int64_t elapsed = now_ms(fake) - sink->anchor_ms;
    if (elapsed < 0)
        elapsed = 0;
    int64_t frames = sink->played_base + elapsed * (int64_t)sink->sample_rate / 1000;
    return frames < sink->written ? frames : sink->written;
}

// Re-anchors at now, so an underrun's idle time is not counted as played once data comes back.
static void anchor(MediaFake *fake, MediaFakeSink *sink)
{
    sink->played_base = played(fake, sink);
    sink->anchor_ms = now_ms(fake);
}

uint64_t media_fake_audio_open(MediaFake *fake, uint32_t sample_rate, uint32_t channels)
{
    if (sample_rate == 0 || sample_rate > 384000 || channels == 0 || channels > 8)
        return 0;
    for (uint32_t index = 0; index < MEDIA_FAKE_SINKS; index++) {
        MediaFakeSink *sink = &fake->sinks[index];
        if (sink->used)
            continue;
        memset(sink, 0, sizeof *sink);
        sink->used = 1;
        sink->sample_rate = sample_rate;
        sink->channels = channels;
        sink->paused = 1;
        sink->anchor_ms = now_ms(fake);
        fake->sinks_opened++;
        return index + 1;
    }
    return 0;
}

uint32_t media_fake_audio_write(MediaFake *fake, uint64_t handle, const float *pcm, uint32_t frames)
{
    (void)pcm;
    MediaFakeSink *sink = sink_of(fake, handle);
    if (!sink)
        return 0;
    // A buffer of half a second, as a platform sink has a few hundred ms.
    int64_t buffered = sink->written - played(fake, sink);
    int64_t room = (int64_t)sink->sample_rate / 2 - buffered;
    if (room <= 0)
        return 0;
    if ((int64_t)frames > room)
        frames = (uint32_t)room;
    if (buffered == 0)
        anchor(fake, sink);  // it was dry: playing resumes from now
    sink->written += frames;
    fake->frames_written += frames;
    return frames;
}

int64_t media_fake_single_sink_ms(MediaFake *fake)
{
    MediaFakeSink *only = NULL;
    for (uint32_t index = 0; index < MEDIA_FAKE_SINKS; index++) {
        if (!fake->sinks[index].used)
            continue;
        if (only)
            return -1;
        only = &fake->sinks[index];
    }
    if (!only || only->sample_rate == 0)
        return -1;
    return played(fake, only) * 1000 / only->sample_rate;
}

int64_t media_fake_audio_position(MediaFake *fake, uint64_t handle)
{
    MediaFakeSink *sink = sink_of(fake, handle);
    return sink ? played(fake, sink) : -1;
}

void media_fake_audio_pause(MediaFake *fake, uint64_t handle, int paused)
{
    MediaFakeSink *sink = sink_of(fake, handle);
    if (!sink || sink->paused == paused)
        return;
    anchor(fake, sink);
    sink->paused = paused;
}

void media_fake_audio_flush(MediaFake *fake, uint64_t handle)
{
    MediaFakeSink *sink = sink_of(fake, handle);
    if (!sink)
        return;
    anchor(fake, sink);
    sink->written = sink->played_base;
}

void media_fake_audio_close(MediaFake *fake, uint64_t handle)
{
    MediaFakeSink *sink = sink_of(fake, handle);
    if (!sink)
        return;
    sink->used = 0;
    fake->sinks_closed++;
}

void media_fake_status(MediaFake *fake, char *text, size_t capacity)
{
    uint32_t decoders = 0;
    for (uint32_t index = 0; index < MEDIA_FAKE_DECODERS; index++)
        decoders += fake->decoders[index].used ? 1 : 0;
    uint32_t sinks = 0;
    for (uint32_t index = 0; index < MEDIA_FAKE_SINKS; index++)
        sinks += fake->sinks[index].used ? 1 : 0;
    snprintf(text, capacity,
             "the fake decoder (no codec: solid frames and silence); decoders %u open (%llu opened, %llu closed); "
             "audio sinks %u open (%llu opened, %llu closed)",
             decoders, (unsigned long long)fake->decoders_opened, (unsigned long long)fake->decoders_closed, sinks,
             (unsigned long long)fake->sinks_opened, (unsigned long long)fake->sinks_closed);
}
