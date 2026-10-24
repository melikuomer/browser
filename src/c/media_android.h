// The phone's half of platform.h's media calls (#91, NOTES.md "#91"): MediaCodec decoders
// through the NDK (AMediaCodec, synchronous dequeue: exactly the seam's pull model), an AAudio
// stream as the audio sink and the media clock, and video rendered by the decoder straight into
// a SurfaceTexture the skin shows in a TextureView under the page (no copy through the CPU).
// When the skin cannot give a surface, video comes out of the decoder as YUV, is converted to
// BGRA here (mediacodec_config.c) and handed over as pixels instead: the fallback, slower.
//
// Threads: the functions are called one at a time under the core's media lock (#108): from the
// core's media thread, attached to the JVM at its start (jni_browser.c media_thread_begin), or
// from the core thread, a Java thread (Browser.java owns it); either way JNI is at hand with
// GetEnv. audio_write comes only from the media thread's ticks, so the ring keeps one writer.
// The other threads are AAudio's: its error callback, which sets one atomic flag, and its data
// callback, which reads the sink's PCM ring (#99: playback no longer stops while the thread that
// writes is busy for up to SINK_RING_SECONDS).
//
// Lifetimes (one owner each; AndroidMedia is the skin's, process lifetime, in fixed arrays):
//   AndroidDecoder  one per decoder_open, until decoder_close (the core: one per track per
//                   element, closed at the resource's end: a new load, navigation, tab close).
//   AndroidSink     one per audio_open, until audio_close; its ring (4 s of PCM) is malloc'd
//                   at open and freed at close, after the stream (and so its callback) stopped.
//   AndroidSurface  one per <video> surface a decoder renders into: the ANativeWindow over the
//                   skin's Surface. Made at the first decoder_open naming that surface, given
//                   back (and the skin told, videoGone) once no decoder renders into it and the
//                   core said the surface is gone or never showed a picture on it.
// about:media's platform line (android_media_status) counts all three, opened and closed.
#ifndef BROWSER_MEDIA_ANDROID_H
#define BROWSER_MEDIA_ANDROID_H

#include <jni.h>
#include <stdatomic.h>
#include <stdint.h>

#include "mediacodec_config.h"
#include "platform.h"

#define ANDROID_MEDIA_DECODERS 16
#define ANDROID_MEDIA_SINKS 8
#define ANDROID_MEDIA_SURFACES 16

struct AMediaCodec;
struct AAudioStreamStruct;
struct ANativeWindow;

typedef struct AndroidSurface {
    uint32_t id;                   // the core's surface id; 0: the slot is free
    struct ANativeWindow *window;  // one reference, from the skin's Surface
    uint32_t decoders;             // decoders rendering into it now
    int gone;                      // the core said the surface is gone (video_frame NULL, 0)
    int pictures;                  // pictures rendered into it since it was made
    int waiting;                   // rendered while no view showed it (kept to one)
} AndroidSurface;

typedef struct AndroidDecoder {
    struct AMediaCodec *codec;     // NULL: the slot is free
    int kind;                      // 1 video, 2 audio
    uint32_t surface;              // the core's surface id it renders into; 0: output as bytes
    char name[96];                 // the codec's name ("c2.exynos.h264.decoder")
    char mode[96];                 // "surface", or why the output is bytes
    uint32_t nal_length_size;      // H.264/HEVC samples: rewritten to start codes (mediacodec_annexb)
    uint32_t serial;               // per output: a handle names its buffer and this, so a stale one never matches
    int end_queued;                // end of stream went in
    int end_pending;               // end of stream was asked for while no input buffer was free
    int end_out;                   // the end came out with the last output: the next call answers 2
    // From the output format.
    uint32_t width;                // the picture shown (the crop rectangle)
    uint32_t height;
    uint32_t crop_left;
    uint32_t crop_top;
    MediacodecPicture picture;
    int have_picture;
    int32_t color_format;
    int matrix;
    int full_range;
    uint32_t sample_rate;
    uint32_t channels;
    int32_t pcm_encoding;
    // Surface output: buffers handed to the core and not yet rendered or dropped, oldest first
    // (platform.h's held-picture contract), with the serial their handle carries.
    int32_t held[PLATFORM_MEDIA_HELD_FRAMES];
    uint32_t held_serial[PLATFORM_MEDIA_HELD_FRAMES];
    uint32_t held_count;
    // Byte output: the last picture or PCM handed out (valid until the next call, as the seam says).
    uint8_t *bgra;
    size_t bgra_capacity;
    float *pcm;
    size_t pcm_capacity;           // floats
    uint64_t samples;
    uint64_t outputs;
} AndroidDecoder;

typedef struct AndroidSink {
    float *ring;                   // NULL: the slot is free. ring_frames x channels floats
    struct AAudioStreamStruct *stream;  // NULL after a failed reopen: the sink is mute until the next
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t ring_frames;
    int started;
    int paused;
    int64_t written;               // frames taken since open, less any a flush dropped (the core's numbering)
    int64_t reported;              // the last position handed out: never goes back
    int64_t resumed_ns;            // CLOCK_MONOTONIC at the last start: older timestamps are stale
    // The ring (media_android.c "the audio sink"): the media thread writes (#108), AAudio's callback
    // thread reads. Counters run forever (frames), positions in the ring are them mod ring_frames.
    int64_t ring_written_own;      // core: its own copy of ring_written
    int64_t flush_to;              // core: its own copy of ring_flush_to
    _Atomic int64_t ring_written;  // core stores, callback loads
    _Atomic int64_t ring_read;     // callback stores, core loads
    _Atomic int64_t ring_flush_to; // core stores at a flush: the callback skips to it
    _Atomic int64_t given;         // callback: frames handed to AAudio, silence included
    _Atomic int64_t ours_end;      // callback: `given` just past the last ring frame handed over (silence follows it)
    _Atomic uint32_t underruns;    // callback: runs of callbacks that found the ring short
    _Atomic uint32_t gain_bits;    // the volume (a float's bits), applied by the callback
    int ran_short;                 // callback's own: the last callback was short
    int64_t given_base;            // core: `given` when the current stream opened (its frames count from there)
    int64_t given_floor;           // core: `given` at the last flush or reopen: all of it presented or gone
    atomic_int disconnected;       // set by AAudio's error callback (the device went away)
} AndroidSink;

typedef struct AndroidMedia {
    JavaVM *vm;
    jobject skin;                  // the Browser object (a global reference held by jni_browser.c)
    jmethodID video_surface;
    jmethodID video_shown;
    jmethodID video_gone;
    jmethodID video_pixels;
    // Android 16 (API 36) asks the codec store from C; below that MediaCodecList over JNI.
    void *store_find_decoder;      // AMediaCodecStore_findNextDecoderForFormat
    void *info_name;               // AMediaCodecInfo_getCanonicalName
    void *info_feature_required;   // AMediaCodecInfo_isFeatureRequired
    jobject codec_list;            // android.media.MediaCodecList(REGULAR_CODECS), global
    jclass format_class;
    jmethodID format_new;
    jmethodID format_set_string;
    jmethodID format_set_integer;
    jmethodID list_find_decoder;
    int api_level;
    AndroidDecoder decoders[ANDROID_MEDIA_DECODERS];
    AndroidSink sinks[ANDROID_MEDIA_SINKS];
    AndroidSurface surfaces[ANDROID_MEDIA_SURFACES];
    uint64_t decoders_opened;
    uint64_t decoders_closed;
    uint64_t sinks_opened;
    uint64_t sinks_closed;
    uint64_t surfaces_made;
    uint64_t surfaces_released;
    uint64_t pictures_dropped;     // surface pictures let go unrendered, the sum of the four below
    // Why (#99: the owner's m46 showed 744 let go against 788 decoded): no view on the texture
    // (only one picture waits there), passed over (a newer picture was shown first), over the
    // hold limit (the core held PLATFORM_MEDIA_HELD_FRAMES already), a flush or a close.
    uint64_t pictures_no_view;
    uint64_t pictures_passed_over;
    uint64_t pictures_over_limit;
    uint64_t pictures_flushed;
    uint64_t pictures_rendered;
    char last_error[160];
    uint8_t *rgba;                 // video_frame's BGRA turned RGBA for the skin (the fallback)
    size_t rgba_capacity;
} AndroidMedia;

// skin: the Browser object (jni_browser.c keeps the global reference alive longer than this).
void android_media_init(AndroidMedia *media, JNIEnv *env, JavaVM *vm, jobject skin);
// Closes whatever is still open (process end).
void android_media_free(AndroidMedia *media);

int android_media_supports(AndroidMedia *media, const char *codec);
uint64_t android_media_decoder_open(AndroidMedia *media, const PlatformMediaConfig *config);
int android_media_decoder_feed(AndroidMedia *media, uint64_t decoder, const PlatformMediaSample *sample);
int android_media_decoder_output(AndroidMedia *media, uint64_t decoder, PlatformMediaOutput *output);
void android_media_decoder_flush(AndroidMedia *media, uint64_t decoder);
void android_media_decoder_close(AndroidMedia *media, uint64_t decoder);
uint64_t android_media_audio_open(AndroidMedia *media, uint32_t sample_rate, uint32_t channels);
uint32_t android_media_audio_write(AndroidMedia *media, uint64_t sink, const float *pcm, uint32_t frames);
int64_t android_media_audio_position(AndroidMedia *media, uint64_t sink);
void android_media_audio_pause(AndroidMedia *media, uint64_t sink, int paused);
void android_media_audio_flush(AndroidMedia *media, uint64_t sink);
void android_media_audio_volume(AndroidMedia *media, uint64_t sink, float gain);
void android_media_audio_close(AndroidMedia *media, uint64_t sink);
void android_media_video_frame(AndroidMedia *media, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                               uint64_t handle);
void android_media_status(AndroidMedia *media, char *text, size_t capacity);

#endif
