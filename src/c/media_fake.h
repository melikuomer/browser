// A decoder and audio sink that need no codec (#89): what the host platform, the C test suites
// and the Java skin in tools mode plug into platform.h's media calls, so everything above the
// seam (demuxers, MSE, the element, the clock, A/V sync, drawing) is tested without a codec.
//
// The decoder takes every codec family we demux and answers each sample at once: a video
// sample with a solid BGRA frame of the track's size whose shade follows the timestamp (a
// screenshot shows motion), an audio sample with silence of the sample's duration. Decode
// order in, presentation order out, as a real decoder with B-frames: outputs wait in a small
// reorder queue (8 frames) and come out by pts.
//
// The sink plays at the clock's pace: its position is the frames written, capped by the time
// since play at the sink's rate, and it stops when it runs dry (an underrun stops a real
// sink's clock too). The clock is the caller's (a test's virtual clock fast-forwards it).
//
// Lifetime: MediaFake is the platform's (process); decoder and sink slots are fixed arrays,
// their frame buffers malloc'd per slot and freed on close or media_fake_free.
#ifndef BROWSER_MEDIA_FAKE_H
#define BROWSER_MEDIA_FAKE_H

#include <stddef.h>
#include <stdint.h>

#include "platform.h"

#define MEDIA_FAKE_DECODERS 32
#define MEDIA_FAKE_SINKS 16
#define MEDIA_FAKE_REORDER 8

typedef struct MediaFakeOutput {
    int64_t pts_us;
    int64_t duration_us;
} MediaFakeOutput;

typedef struct MediaFakeDecoder {
    int used;
    int kind;
    uint32_t width;
    uint32_t height;
    uint32_t sample_rate;
    uint32_t channels;
    MediaFakeOutput pending[MEDIA_FAKE_REORDER];  // decoded, not handed out yet (pts order on the way out)
    uint32_t pending_count;
    int draining;                                  // fed end of stream: everything pending may go
    uint8_t *pixels;                               // the last video output
    float *pcm;                                    // the last audio output
    uint32_t pcm_capacity;
} MediaFakeDecoder;

typedef struct MediaFakeSink {
    int used;
    uint32_t sample_rate;
    uint32_t channels;
    int64_t written;        // frames ever written
    int64_t played_base;    // frames played when the clock was last anchored
    int64_t anchor_ms;      // clock time of that anchor
    int paused;
} MediaFakeSink;

typedef struct MediaFake {
    int64_t (*clock)(void *opaque);
    void *clock_opaque;
    MediaFakeDecoder decoders[MEDIA_FAKE_DECODERS];
    MediaFakeSink sinks[MEDIA_FAKE_SINKS];
    // Counters for tests and about:media.
    uint64_t decoders_opened;
    uint64_t decoders_closed;
    uint64_t samples_fed;
    uint64_t outputs;
    uint64_t sinks_opened;
    uint64_t sinks_closed;
    uint64_t frames_written;
} MediaFake;

void media_fake_init(MediaFake *fake, int64_t (*clock)(void *opaque), void *opaque);
void media_fake_free(MediaFake *fake);
// platform.h's media calls with the fake as their first argument; a skin wraps each.
int media_fake_supports(MediaFake *fake, const char *codec);
uint64_t media_fake_decoder_open(MediaFake *fake, const PlatformMediaConfig *config);
int media_fake_decoder_feed(MediaFake *fake, uint64_t decoder, const PlatformMediaSample *sample);
int media_fake_decoder_output(MediaFake *fake, uint64_t decoder, PlatformMediaOutput *output);
// ms played by the one open sink (frames played / rate), -1 when none or several are open: the
// audio clock a test compares shown pictures with (#108).
int64_t media_fake_single_sink_ms(MediaFake *fake);
void media_fake_decoder_flush(MediaFake *fake, uint64_t decoder);
void media_fake_decoder_close(MediaFake *fake, uint64_t decoder);
uint64_t media_fake_audio_open(MediaFake *fake, uint32_t sample_rate, uint32_t channels);
uint32_t media_fake_audio_write(MediaFake *fake, uint64_t sink, const float *pcm, uint32_t frames);
int64_t media_fake_audio_position(MediaFake *fake, uint64_t sink);
void media_fake_audio_pause(MediaFake *fake, uint64_t sink, int paused);
void media_fake_audio_flush(MediaFake *fake, uint64_t sink);
void media_fake_audio_close(MediaFake *fake, uint64_t sink);
// Platform.media_status's line for this decoder: open, opened and closed counts.
void media_fake_status(MediaFake *fake, char *text, size_t capacity);

#endif
