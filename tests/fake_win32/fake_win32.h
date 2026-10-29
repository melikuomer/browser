// Fakes of the Media Foundation and WASAPI objects win32_media.c drives (#101), so its state
// machine runs on the host: decoder MFTs that answer at once (a video one with a format change
// before its first picture, a reorder and a full input queue; an AAC-like one; audio ones that
// decode only when MF_MT_USER_DATA has the length a test chose), and a render endpoint whose
// clock the test moves. Not a model of any real decoder or device: it checks the contracts
// win32_media.c relies on (objects released, one Reset only on a stopped client, the frames a
// listener hears, in order). What Windows' own decoders accept is the owner's checklist's.
#ifndef FAKE_WIN32_H
#define FAKE_WIN32_H

#include <stdint.h>

#include "fake_win32_api.h"
#include "win32_media.h"

#define FAKE_INPUTS_KEPT 24

typedef struct FakeTransform {
    IMFTransform iface;
    int references;
    int kind;                      // 1 video, 2 audio
    GUID subtype;                  // what it decodes
    char name[64];
    int accepts_user_data;         // audio probe codecs: decodes only with this many bytes of user data (-1: any)
    // The input type it was given.
    int input_set;
    UINT64 frame_size;
    UINT32 interlace;
    UINT32 rate;
    UINT32 channels;
    UINT32 payload;
    UINT32 profile_level;
    uint8_t user_data[128];
    UINT32 user_data_length;
    int decodes;                   // the input type is one it decodes
    // Output.
    int output_set;
    GUID output_subtype;
    UINT32 output_channels;
    int stream_changed;            // video: the format change before the first picture was given
    int provides_samples;
    // Work.
    int64_t pending[64];           // decoded, not yet out (video: presentation order sorted on output)
    int pending_count;
    int draining;
    int drains;
    int flushes;
    int began;                     // NOTIFY_BEGIN_STREAMING and START_OF_STREAM seen
    int inputs;
    uint8_t inputs_head[FAKE_INPUTS_KEPT][48];  // each input's leading bytes, as given
    uint32_t inputs_length[FAKE_INPUTS_KEPT];
    int inputs_keyframe[FAKE_INPUTS_KEPT];
    int64_t inputs_time[FAKE_INPUTS_KEPT];
    int outputs;
    int not_accepting;             // ProcessInput answered MF_E_NOTACCEPTING this many times
    IMFAttributes attributes;      // GetAttributes' object (lives with the transform)
    int low_latency;               // CODECAPI_AVLowLatencyMode set through SetUINT32 (VT_UI4, as the H.264 MFT wants)
} FakeTransform;

typedef struct FakeClient {
    IAudioClient iface;
    int references;
    int initialized;
    WAVEFORMATEX format;
    DWORD flags;
    REFERENCE_TIME duration;
    UINT32 buffer_frames;
    HANDLE event;
    int started;
    int starts;
    int resets;
    int bad_calls;                 // a Reset while started, a GetBuffer larger than the room
    int invalid;                   // the device went away: every call fails
    int64_t written;               // frames given since the position was last 0
    int64_t played;
    float *staging;                // GetBuffer's memory
    float queue[96000];            // first channel of each frame written and not yet played
} FakeClient;

extern FakeTransform *fake_transforms[64];
extern int fake_transform_count;
extern int fake_transforms_alive;
extern int fake_activates_alive;
extern int fake_shutdowns;
extern int fake_types_alive;
extern int fake_samples_alive;
extern int fake_buffers_alive;
extern int fake_startups;
extern int fake_mfplat_missing;    // load fails, as on Windows N
extern int fake_offer_i420_only;   // the video MFT offers I420 (and YUY2) but no NV12
extern int fake_provide_samples;   // the video MFT gives its own samples, as 2D buffers with a wide pitch
extern uint8_t fake_picture_yuv[3];  // the colour of every decoded picture
extern int fake_queue_limit;       // ProcessInput says NOTACCEPTING with this many pictures pending
extern int fake_video_hold;        // pictures a video MFT keeps before the first leaves (a DPB that is not
                                   // bumped early, plus decode threads); low-latency mode: the stream's 2

extern FakeClient *fake_clients[16];
extern int fake_client_count;
extern int fake_clients_alive;
extern int fake_no_audio_device;
extern float fake_heard[1 << 20];  // first channel of every frame a listener heard, in order
extern int64_t fake_heard_count;
extern int64_t fake_now;           // 100 ns: QPC
extern int fake_events_set;
extern int fake_threads_started;   // start_thread calls (a render thread per sink that played)

void fake_win32_reset(void);
// An MFT MFTEnumEx lists for this subtype. accepts_user_data: -1 decodes any configuration.
void fake_register(int kind, const GUID *subtype, const char *name, int accepts_user_data);
// The newest client plays frames (no more than it holds) and signals its event.
void fake_device_play(int64_t frames);
void fake_device_invalidate(void);
// QPC moves on (under the fakes' lock: the render thread reads it in threaded mode).
void fake_advance(int64_t delta_100ns);
// threaded: real pthreads behind start_thread, events and waits (else nothing runs by itself:
// the test calls win32_media_sink_render).
WindowsMediaApi fake_api(int threaded);
// CoInitializeEx calls not matched by CoUninitialize, over all threads.
int fake_com_balance(void);
extern int fake_calls_without_com;  // MF objects made on a thread without COM (#108)

#endif
