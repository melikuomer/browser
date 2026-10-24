// Windows' half of platform.h's media calls (#101, NOTES.md "#101"): Media Foundation decoder
// MFTs (synchronous, software: MFTEnumEx finds them, so canPlayType answers what this machine
// decodes), a WASAPI shared-mode stream as the audio sink and the media clock, and pictures
// converted to BGRA here (mediacodec_config.c's converter) for the skin's frame store.
//
// Threads: the functions below are called by one thread at a time, under the core's media lock
// (#108): the core's media thread (decoder_open/feed/output, audio_open/write, video frames; COM
// initialised on it by win32_media_thread_begin, Platform.media_thread_begin) or the core thread
// (canPlayType, flushes at a seek, pauses, closes; COM on its first media question). Each sink has
// its own render thread, which pulls PCM from the sink's ring and is the only other thread
// that touches a sink; it never touches a decoder.
//
// Lifetimes (one owner each; WindowsMedia is the skin's, process lifetime, in fixed arrays):
//   WindowsDecoder  one per decoder_open, until decoder_close (the core: one per track per
//                   element, closed at the resource's end: a new load, navigation, tab close).
//   WindowsSink     one per audio_open, until audio_close. Its ring is malloc'd at open and
//                   freed at close after its render thread was joined. The render thread and
//                   the device stream only exist once the sink was asked to play: a preloaded
//                   element that never plays holds a ring and nothing of the OS's. Its WASAPI
//                   objects are the render thread's (it opens them, replaces them when the
//                   device goes away), and the closing thread's after the join.
// about:media's platform line (win32_media_status) counts decoders and sinks, opened and closed.
//
// Every OS call goes through WindowsMediaApi (mfplat's exports, COM's, events, threads, the
// clock), so tests/test_media_windows.c runs this file on the host against fakes of the MFTs
// and the endpoint (tests/fake_win32), as test_media_android.c does for media_android.c.
#ifndef BROWSER_WIN32_MEDIA_H
#define BROWSER_WIN32_MEDIA_H

#include <stdatomic.h>
#include <stdint.h>

#include "mediacodec_config.h"
#include "platform.h"

// Only windows.h here: the skin includes this header, and the MF headers bring msxml.h, whose
// NODE_ELEMENT and friends collide with the core's dom.h. The COM types stay opaque (their
// struct tags are mingw's); win32_media.c includes the real headers.
#include <windows.h>

struct IMFActivate;
struct IMFTransform;
struct IMFSample;
struct IMFMediaType;
struct IMFMediaBuffer;
struct IMMDeviceEnumerator;
struct IMMDevice;
struct IAudioClient;
struct IAudioRenderClient;
struct IAudioClock;

#define WINDOWS_MEDIA_DECODERS 16
#define WINDOWS_MEDIA_SINKS 8
#define WINDOWS_SINK_RING_SECONDS 4
#define WINDOWS_SINK_RUNS 64           // the render thread's list of what the device holds
#define WINDOWS_MEDIA_CODECS 9         // win32_media.c's codec table

typedef DWORD(WINAPI *WindowsThreadEntry)(void *argument);

typedef struct WindowsMediaApi {
    // mfplat.dll's, filled by load (NULL until the first media question, and for good when
    // Media Foundation is not installed: Windows N without the Media Feature Pack).
    HRESULT(WINAPI *startup)(ULONG version, DWORD flags);
    HRESULT(WINAPI *shutdown)(void);
    // MFTEnumEx; input and output are MFT_REGISTER_TYPE_INFO.
    HRESULT(WINAPI *enumerate)(GUID category, UINT32 flags, const void *input, const void *output, struct IMFActivate ***activates,
                               UINT32 *count);
    HRESULT(WINAPI *create_media_type)(struct IMFMediaType **type);
    HRESULT(WINAPI *create_sample)(struct IMFSample **sample);
    HRESULT(WINAPI *create_memory_buffer)(DWORD length, struct IMFMediaBuffer **buffer);
    // 0 when mfplat's functions are filled in; writes why not into why.
    int (*load)(struct WindowsMediaApi *api, char *why, size_t capacity);
    void (*unload)(struct WindowsMediaApi *api);
    // CoInitializeEx(NULL, COINIT_MULTITHREADED) on the calling thread, and its CoUninitialize
    // (the render threads, which end with their sink; the core thread keeps COM to its end).
    HRESULT (*com_initialize)(void);
    void (*com_uninitialize)(void);
    HRESULT (*create_device_enumerator)(struct IMMDeviceEnumerator **enumerator);
    void (*task_memory_free)(void *memory);  // CoTaskMemFree
    // An auto-reset event; set; wait for either of two (second may be NULL): 0 first, 1
    // second, -1 timeout.
    HANDLE (*create_event)(void);
    void (*set_event)(HANDLE event);
    int (*wait)(HANDLE first, HANDLE second, DWORD timeout_ms);
    HANDLE (*start_thread)(WindowsThreadEntry entry, void *argument);
    void (*join_thread)(HANDLE thread);
    void (*close_handle)(HANDLE handle);
    // MMCSS for the render thread (AvSetMmThreadCharacteristicsW "Playback"); NULL: none.
    HANDLE (*priority_begin)(void);
    void (*priority_end)(HANDLE task);
    // QueryPerformanceCounter in 100 ns units: IAudioClock::GetPosition's QPC unit.
    int64_t (*now_100ns)(void);
} WindowsMediaApi;

typedef struct WindowsDecoder {
    struct IMFTransform *transform;  // NULL: the slot is free
    struct IMFActivate *activate;    // its activation object (ShutdownObject at close)
    int kind;                      // 1 video, 2 audio
    int codec;                     // index into win32_media.c's codec table
    char name[96];                 // the MFT's friendly name, UTF-8
    char output_name[48];          // "NV12 1920x1080", "float 48000 Hz 2 ch"
    // Input shaping (MF's rules, NOTES.md "#101").
    uint32_t nal_length_size;      // H.264/HEVC: length prefixes become start codes
    uint8_t *prefix;               // parameter sets (Annex B) or the AV1 sequence header, put
    size_t prefix_length;          // in front of keyframes
    int av1;                       // the prefix goes only where a keyframe lacks a sequence header
    // Output.
    struct IMFSample *output_sample;  // ours, reused (NULL when the MFT provides its own)
    DWORD output_size;
    int provides_samples;
    GUID output_subtype;
    uint32_t frame_width;          // the buffer's picture (padded)
    uint32_t frame_height;
    uint32_t crop_left;
    uint32_t crop_top;
    uint32_t width;                // the picture shown
    uint32_t height;
    int32_t default_stride;        // 0: none given
    int matrix;                    // MEDIACODEC_MATRIX_*
    int full_range;
    int pcm_float;                 // audio: 1 float, 0 16-bit
    uint32_t sample_rate;
    uint32_t channels;
    int draining;                  // the drain message went in
    int drained;                   // and everything came out: the next output call answers 2
    uint8_t *bgra;                 // the last picture handed out (valid until the next call)
    size_t bgra_capacity;
    float *pcm;                    // the last PCM handed out
    size_t pcm_capacity;           // floats
    uint64_t samples;
    uint64_t outputs;
} WindowsDecoder;

// What the device holds, in the order it plays: runs of ring frames and of silence, by device
// frame (the device's position counts from 0 at its start, a Reset or a reopen). Render thread.
typedef struct WindowsSinkRun {
    int64_t device_start;
    int64_t length;
    int64_t ring_start;            // -1: silence
} WindowsSinkRun;

typedef struct WindowsSink {
    void *owner;                   // the WindowsMedia, for the render thread
    float *ring;                   // NULL: the slot is free. ring_frames x channels floats
    uint32_t ring_frames;
    uint32_t sample_rate;
    uint32_t channels;
    // The caller's side (one thread at a time, as every function here).
    int64_t written;               // ring frames written since open (the ring's own numbering)
    int64_t dropped;               // ring frames a flush dropped: the core's numbering is written - dropped
    int64_t reported;              // the last position handed out, core numbering: never goes back
    int paused;                    // what the caller asked
    uint32_t flush_generation;     // the caller's count of flushes asked for
    HANDLE thread;
    HANDLE command;                // set: the render thread looks at the requests below now
    HANDLE device_event;           // WASAPI's: room in the device buffer
    // Requests, caller -> render thread.
    _Atomic int64_t ring_written;  // release: frames up to here are in the ring
    _Atomic int64_t flush_to;      // the ring frame a flush skips to
    _Atomic uint32_t flush_asked;  // flush_generation, published after flush_to
    _Atomic int want_paused;
    _Atomic int played;            // play was asked once: until then no device and no render thread (a preload)
    _Atomic int closing;
    _Atomic uint32_t gain_bits;    // the volume as a float's bits, applied as frames go to the device
    // The render thread's own.
    struct IMMDevice *device;
    struct IAudioClient *client;
    struct IAudioRenderClient *render;
    struct IAudioClock *clock;
    UINT32 device_frames;          // the device buffer, frames
    UINT32 period_frames;          // its default period
    UINT64 clock_frequency;        // IAudioClock's units per second
    int running;                   // the client is started
    int lost;                      // no device: not opened yet, or it went away and no new one opened since
    int64_t retry_at;              // QPC (100 ns): the next device open attempt while lost
    int64_t silent_time;           // QPC up to which the ring was drained silently (no device); 0: not draining
    int was_short;                 // the last wake padded with silence
    int64_t given;                 // device frames handed over since its position was 0
    int64_t ring_read;             // the next ring frame for the device
    int64_t heard;                 // ring frames heard (the ring's numbering)
    uint32_t flush_done;           // the flush generation acted on
    WindowsSinkRun runs[WINDOWS_SINK_RUNS];
    uint32_t run_count;
    // Published by the render thread under a sequence count (odd while it writes).
    _Atomic uint32_t sequence;
    _Atomic int64_t published_heard;    // ring frames heard at published_time
    _Atomic int64_t published_time;     // QPC, 100 ns
    _Atomic int64_t published_ahead;    // ring frames queued right behind them in the device
    _Atomic uint32_t published_flush;   // the flush generation those numbers are after
    _Atomic int published_running;
    _Atomic int64_t read_position;      // ring_read, for the writer's free space
    _Atomic uint32_t ran_short;         // wakes that found the ring short while playing
    _Atomic uint32_t reopened;          // device losses survived
    _Atomic uint32_t render_error;      // the render thread's last failed WASAPI call (an HRESULT), for about:media
    _Atomic int device_state;           // about:media: 0 not played yet (no device), 1 on a device, 2 no device: silent
} WindowsSink;

// A codec's answer, kept for the process: 0 not asked yet, 1 yes, -1 no. For the codecs whose
// MF_MT_USER_DATA is not documented (Opus, FLAC, MP3) the layout the probe found.
typedef struct WindowsCodecAnswer {
    int supported;
    int layout;
} WindowsCodecAnswer;

typedef struct WindowsMedia {
    WindowsMediaApi api;
    int loaded;                    // 1 mfplat loaded and started, -1 cannot be (why in load_error)
    char load_error[120];
    WindowsCodecAnswer answers[WINDOWS_MEDIA_CODECS];
    WindowsDecoder decoders[WINDOWS_MEDIA_DECODERS];
    WindowsSink sinks[WINDOWS_MEDIA_SINKS];
    uint64_t decoders_opened;
    uint64_t decoders_closed;
    uint64_t sinks_opened;
    uint64_t sinks_closed;
    uint64_t frames_converted;     // pictures turned into BGRA
    uint64_t probes;               // probe decodes run (Opus, FLAC, MP3 layouts)
    char last_error[160];
} WindowsMedia;

// api: the OS's (win32_media_windows_api on Windows) or a test's fakes. Loads nothing yet.
void win32_media_init(WindowsMedia *media, const WindowsMediaApi *api);
// Closes whatever is still open, shuts Media Foundation down (process end).
void win32_media_free(WindowsMedia *media);

int win32_media_supports(WindowsMedia *media, const char *codec);
uint64_t win32_media_decoder_open(WindowsMedia *media, const PlatformMediaConfig *config);
int win32_media_decoder_feed(WindowsMedia *media, uint64_t decoder, const PlatformMediaSample *sample);
int win32_media_decoder_output(WindowsMedia *media, uint64_t decoder, PlatformMediaOutput *output);
void win32_media_decoder_flush(WindowsMedia *media, uint64_t decoder);
void win32_media_decoder_close(WindowsMedia *media, uint64_t decoder);
uint64_t win32_media_audio_open(WindowsMedia *media, uint32_t sample_rate, uint32_t channels);
uint32_t win32_media_audio_write(WindowsMedia *media, uint64_t sink, const float *pcm, uint32_t frames);
int64_t win32_media_audio_position(WindowsMedia *media, uint64_t sink);
void win32_media_audio_pause(WindowsMedia *media, uint64_t sink, int paused);
void win32_media_audio_flush(WindowsMedia *media, uint64_t sink);
// The sink applies the volume as it plays (platform.h audio_volume, #99): frames already in
// the ring are scaled on their way to the device, so a change is heard within a period.
void win32_media_audio_volume(WindowsMedia *media, uint64_t sink, float gain);
void win32_media_audio_close(WindowsMedia *media, uint64_t sink);
void win32_media_status(WindowsMedia *media, char *text, size_t capacity);
// Platform.media_thread_begin (#108): the core's media thread, before its first media call.
void win32_media_thread_begin(WindowsMedia *media);

// One wake of a sink's render thread: requests, the clock, the device buffer filled. The
// thread loops on it; the host test calls it directly to step the device deterministically.
void win32_media_sink_render(WindowsMedia *media, WindowsSink *sink);

#ifdef _WIN32
// The real calls: mfplat.dll looked up at first use, ole32, kernel32, avrt.
WindowsMediaApi win32_media_windows_api(void);
#endif

#endif
