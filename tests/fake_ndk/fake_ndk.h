// A fake of the NDK media APIs media_android.c calls (#91), so its state machine runs on the
// host: decoders that answer at once with a small reorder, an AAudio stream whose position the
// test moves, ANativeWindows with reference counts, a JNI env whose skin methods are recorded.
// Not a model of any real device: it checks the contracts media_android.c relies on (output
// buffers handed back exactly once, never more held than a codec has, windows released, the
// clock never going back), which a real codec enforces by stalling or failing.
#ifndef FAKE_NDK_H
#define FAKE_NDK_H

#include <jni.h>
#include <stdint.h>

#define FAKE_INPUTS 8
#define FAKE_OUTPUTS 6
#define FAKE_PENDING 64
#define FAKE_AUDIO_BURST 960               // frames per callback in callback mode (20 ms at 48 kHz)

typedef struct FakeCodec {
    char name[64];
    char mime[32];
    int configured;
    int started;
    int deleted;
    void *window;                      // the ANativeWindow it renders into
    int32_t width;
    int32_t height;
    int reorder;                       // outputs wait until this many later inputs came (B-frames)
    int input_used[FAKE_INPUTS];
    int64_t pending[FAKE_PENDING];     // decoded, not yet out, any order
    int pending_count;
    int end_in;                        // end of stream queued
    int end_out;                       // its empty buffer went out
    int format_told;
    int output_held[FAKE_OUTPUTS];     // 1: the client holds this output buffer
    int64_t output_pts[FAKE_OUTPUTS];
    int64_t rendered[256];
    int rendered_count;
    int released_unrendered;
    int bad_releases;                  // a release of a buffer the client did not hold
    int stalls;                        // output was ready but every output buffer was held
    int inputs;
    uint8_t first_input[16];           // the first sample's leading bytes, as queued
    int csd_count;
    int flushes;
    int inputs_blocked;                // the test's: every input buffer is busy
} FakeCodec;

extern FakeCodec *fake_codecs[64];
extern int fake_codec_count;
extern int64_t fake_now_ns;
extern int fake_store;                 // 1: dlsym finds the API 36 codec store
extern int fake_skin_surfaces;         // 1: videoSurface gives a Surface
extern int fake_viewed;                // videoShown's answer
extern int fake_window_references;     // ANativeWindow references alive
extern int fake_video_gone[32];
extern int fake_video_gone_count;
extern int fake_video_shown_count;
extern int fake_pixels_calls;
extern uint8_t fake_pixels_first[4];   // the first RGBA pixel of the last videoPixels
extern int fake_timestamps;            // 1: getTimestamp answers

extern JavaVM *fake_vm;
extern JNIEnv *fake_env;
extern jobject fake_skin;

void fake_ndk_reset(void);
// The stream plays `frames` of what it holds (a timestamp at fake_now_ns follows).
void fake_audio_play(void *stream, int64_t frames);
// The device went away: AAudio's error callback fires.
void fake_audio_disconnect(void *stream);
int fake_audio_streams_open(void);
// Callback mode: frames the device pulled that were silence (whole bursts), and how far ahead of
// what it presents it keeps pulling.
int64_t fake_audio_silent(void *stream);
void fake_audio_set_ahead(void *stream, int32_t frames);

#endif
