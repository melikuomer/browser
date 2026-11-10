// What a skin (Android, Win32, the host test harness) gives the browser core, and what the
// core shows through it (#67; the design and its reasons are in NOTES.md "#67").
//
// Every function pointer is called on the core thread (the thread that calls browser_run),
// except wake (any thread) and decode_image (the core's decode worker thread). Pointers the
// skin does not provide may be NULL: the core then does without (no frames presented, no
// field mirror, images the core cannot decode stay broken...). fetch_start may not be NULL.
//
// Strings passed out are valid during the call only; the skin copies what it keeps.
#ifndef BROWSER_PLATFORM_H
#define BROWSER_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

// One HTTP exchange. The platform sends exactly these header lines plus transport headers
// (Host, Content-Length, Connection, and Accept-Encoding if it decompresses transparently),
// follows no redirect, and answers with browser_post_fetch_complete (or, when stream is set,
// browser_post_fetch_head / _body / _end) carrying the same id. A stream request answered
// whole with browser_post_fetch_complete is fine too (a fixture network does that): its owner
// still hears head, body and end. Streams are what fetch() and EventSource use (#75): post
// body pieces as they arrive, with the framing (chunked, Content-Length) already taken off.
//
// Every request ends with exactly one browser_post_fetch_complete or browser_post_fetch_end,
// cancelled ones included (with an error; nobody reads its text). The core keeps a request's
// slot (FetchSlot + a 4 KB arena) until that answer arrives, so a request the platform never
// answers holds its slot for the process lifetime (#81: Browser.java did this on every cancel,
// and fetch aborts and Kagi's searches cancel all the time). fetch_cancel asks the exchange to
// stop early; it is not an answer. It may come after the answer was posted (do nothing then),
// or before the exchange began. A platform that cannot stop a blocked read at once may post the
// cancelled request's answer from fetch_cancel itself (Browser.java does: OpenJDK cannot
// interrupt one); whatever it posts for that id afterwards is dropped by number.
typedef struct PlatformRequest {
    uint32_t id;
    const char *method;
    const char *url;               // request form: already percent-encoded for the wire
    const char *headers;           // "Name: value\n" lines
    size_t headers_length;
    const uint8_t *body;           // NULL: no body
    size_t body_length;
    uint32_t maximum_body_bytes;   // read no more than this; a longer answer is cut (and its connection not reused)
    uint32_t timeout_ms;           // connect and read timeout (a stream's: between pieces)
    int stream;
} PlatformRequest;

#define PLATFORM_KEEP_SCROLL INT32_MIN

// A tab's page laid out for the screen (display list format in layout.h).
// #104: one panel beside the page: a rect in the panel area (CSS px) and its display list.
typedef struct PlatformPanel {
    uint32_t id;               // the panel's id in config (browser_post_panel_input names it)
    float x, y, width, height;
    const char *display_list;
    size_t length;
    uint32_t first_row;        // the scroll, in rows
    uint32_t total_rows;
} PlatformPanel;

typedef struct PlatformRect {
    float x, y, width, height;
} PlatformRect;

// #106: a page that is not the live one (a layout with two pages side by side): where it and its
// toolbar are, and the tab it shows. The skin draws that tab's last frame there and a toolbar
// with that tab's address; a click on either posts PANEL_INPUT_FOCUS with page_id, which makes
// its tab the active one (the live page).
typedef struct PlatformPage {
    PlatformRect page;
    PlatformRect toolbar;       // empty: the page has no toolbar of its own
    uint32_t page_id;
    uint32_t toolbar_id;
    uint32_t tab;               // 0: no tab yet (focusing it opens one)
} PlatformPage;

// #106: an edge between two panels the user can drag (browser_post_panel_input kind 5 with
// split as the panel and before as the delta; kind 6 when the drag ends).
typedef struct PlatformSeam {
    uint32_t split;
    uint32_t before;
    int vertical;               // 1: a vertical edge (dragged sideways); 0: horizontal
    float x, y, width, height;  // the band to grab, CSS px of the window
} PlatformSeam;

// #105: the area is the whole window and the chrome's pieces are panels too. laid_out 0 (no
// layout at all: no config) means "draw chrome_default_layout", which is what the shipped
// layout lines place anyway. A piece the layout leaves out has an empty rect: not drawn.
typedef struct PlatformPanels {
    uint8_t laid_out;
    float page_x, page_y, page_width, page_height;  // the live page's rect in the area
    PlatformRect tabs;
    PlatformRect toolbar;       // the live page's toolbar
    PlatformRect console;
    uint32_t count;
    const PlatformPanel *panels;
    // #106: ids of the pieces above (0: none), for PANEL_INPUT_FOCUS.
    uint32_t page_id;
    uint32_t tabs_id;
    uint32_t toolbar_id;
    uint32_t console_id;
    // The panel the keyboard is in (the core's, moved by panel.focus-* and by clicks the skin
    // reports): one of the ids above, a view's, or another page's.
    uint32_t focus;
    uint32_t other_count;
    const PlatformPage *others;
    uint32_t seam_count;
    const PlatformSeam *seams;
} PlatformPanels;

typedef struct PlatformFrame {
    uint32_t tab;
    const char *display_list;
    size_t length;
    float layout_width;            // CSS px the list was laid out at
    float page_width;              // <meta name=viewport> width, 0 for the device's: zoom to fit it
    int32_t scroll_y;              // PLATFORM_KEEP_SCROLL, or CSS px to show from (a new page, back/forward)
    int32_t scroll_x;              // PLATFORM_KEEP_SCROLL unless script scrolled sideways (scrollTo)
} PlatformFrame;

typedef struct PlatformTabLabel {
    uint32_t id;
    const char *label;             // title, else the URL without scheme, else "New tab"; at most 18 characters
    const char *url;               // #106: its current address ("" before its first navigation)
} PlatformTabLabel;

// The browser chrome the skin draws around the page: sent after anything in it changed, at
// most once per browser_run.
typedef struct PlatformChrome {
    const PlatformTabLabel *tabs;
    uint32_t tab_count;
    uint32_t active;               // index into tabs
    const char *url;               // the active tab's URL ("" before its first navigation)
    const char *title;
    const char *status;            // "Saved copy from 17:05 · updating…", or ""
    float progress;                // load bar: 0 hidden, rising to 1 (hidden again)
    int loading;
    int can_go_back;
    int can_go_forward;
    int search_engine;             // SEARCH_* (url.h)
    const char *search_template;   // the custom engine's URL with %s, or ""
    // #107: android.chrome is core: the phone draws the chrome from Platform.panels (chrome.c)
    // instead of its own views. Desktop skins always do and ignore it.
    int chrome_panels;
} PlatformChrome;

// The focused text field, for the platform's text input (IME, composition, autocorrect stay
// the platform's; every change comes back as browser_post_edit).
typedef struct PlatformField {
    uint32_t tab;
    int hint;                      // FIELD_HINT_* (browser.h)
    const char *value;             // UTF-8
    size_t value_length;
    int32_t caret;                 // UTF-16 units
    int32_t maximum_length;        // -1: none
    float box[4];                  // CSS px x, y, width, height on the page; height 0: unknown
} PlatformField;

typedef struct PlatformSelect {
    uint32_t tab;
    uint32_t select;               // the <select>, for browser_post_choose_option
    const char *const *labels;
    const uint8_t *disabled;
    uint32_t count;
    int32_t selected;
} PlatformSelect;

// A picture the platform decoded (WebP, AVIF): the skin keeps it under handle and shows it
// when image_ready names that handle; image_discard drops one that will never be shown.
typedef struct PlatformImage {
    uint32_t pixel_width;
    uint32_t pixel_height;
    uint32_t natural_width;
    uint32_t natural_height;
    uint64_t handle;
} PlatformImage;

// ---- media (#89; NOTES.md "#89") -----------------------------------------------------------
//
// Decoders and the audio sink are pulled, not pushed: the core feeds compressed samples and
// asks for output when it wants it (MediaCodec and Media Foundation are queues a caller
// drains). So a flush is exact: nothing decoded before it is ever handed out after it. A
// platform decoding on its own threads calls wake when output becomes ready.
//
// Threads (#108, NOTES.md "#108"). With media_threaded set, the core runs the media pipeline on
// a media thread of its own, so page script holding the core thread does not stop the pictures
// or the sound. Every media call below except media_supports and media_status is then made with
// the core's media lock held: calls on one decoder or sink never overlap, but they may come from
// two threads, one at a time. Most come from the media thread (open, feed, output, audio_open,
// audio_write, video_frame); flushes at a seek, pauses, closes at a new load or the page's end and
// audio_position for currentTime may come from the core thread; media_status runs on the core
// thread with the lock held. media_thread_begin and
// media_thread_end (optional) run on the media thread at its start and its end, for what a
// platform keeps per thread (Android attaches it to the JVM; Windows can initialise COM).
// media_threaded 0: everything runs on the core thread, as before (the virtual-clock tests).
//
// Video output on a platform surface (#91, MediaCodec rendering straight into the skin's
// view): the output's surface handle names a decoded picture the platform still holds. The
// core keeps at most PLATFORM_MEDIA_HELD_FRAMES of them, and asks for more output only while
// it holds fewer; it shows one by passing its handle to video_frame and never names a handle
// again once a newer one was shown. So a platform lets go of a held picture (unshown) when a
// newer one is shown, when it would hold more than PLATFORM_MEDIA_HELD_FRAMES, at a flush, and
// at close: the pictures the core dropped (passed by the clock, before a seek target) are
// exactly the oldest ones.
#define PLATFORM_MEDIA_HELD_FRAMES 4

typedef struct PlatformMediaConfig {
    int kind;                      // 1 video, 2 audio (media.h MEDIA_TRACK_*)
    const char *codec;             // RFC 6381: "avc1.64001f", "vp09.00.10.08", "av01.0.04M.08", "mp4a.40.2", "opus"
    const uint8_t *extra;          // the codec configuration record: avcC, hvcC, av1C, vpcC payloads,
    size_t extra_length;           // the AudioSpecificConfig, the OpusHead (NULL when the container had none)
    uint32_t width;                // video: coded size from the container
    uint32_t height;
    uint32_t sample_rate;          // audio
    uint32_t channels;
    int64_t codec_delay_us;        // decoded but never heard (Opus pre-skip)
    uint32_t surface;              // video: the element's surface (video_frame's), for a platform that
                                   // decodes straight into the skin's view of it (#91); 0 for audio
} PlatformMediaConfig;

typedef struct PlatformMediaSample {
    const uint8_t *bytes;          // valid during the call only
    size_t length;
    int64_t pts_us;
    int64_t dts_us;
    int64_t duration_us;
    int keyframe;
} PlatformMediaSample;

typedef struct PlatformMediaOutput {
    int64_t pts_us;
    int64_t duration_us;
    // Video: BGRA pixels (opaque, rows `stride` bytes apart), or a platform surface handle.
    const uint8_t *bgra;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint64_t surface;
    // Audio: interleaved float PCM in [-1, 1].
    const float *pcm;
    uint32_t frames;
    uint32_t channels;
    uint32_t sample_rate;
} PlatformMediaOutput;

// A WebSocket the page asked for (#193, NOTES.md "#193"). The core has applied the policy (scheme,
// mixed content, ports, cookies, Origin); the platform connects, does the opening handshake and
// moves whole messages. Answers (any thread): browser_post_ws_open once, browser_post_ws_message
// per message, then exactly one browser_post_ws_closed, preceded by browser_post_ws_error when
// the close was not clean. Whatever the page does (ws_close, navigating away) the platform still
// posts its one closed, so the core can free the socket's entry then and not before.
typedef struct PlatformWebSocket {
    uint32_t id;                   // the core's, unique per process; every later call and answer carries it
    const char *url;               // ws:// or wss://, absolute, in request form (no fragment)
    const char *protocols;         // offered subprotocols, "a, b", "" for none
    const char *headers;           // "Name: value\n" lines for the upgrade request: Origin, User-Agent,
    size_t headers_length;         // Accept-Language, Cookie. The platform adds the rest (Host, Upgrade, key...)
    uint32_t maximum_message_bytes;  // a message past this fails the connection (close code 1009)
} PlatformWebSocket;

typedef struct Platform {
    void *context;
    void (*fetch_start)(void *context, const PlatformRequest *request);
    // Stop early; the request still gets its one answer (see PlatformRequest).
    void (*fetch_cancel)(void *context, uint32_t id);
    // Any thread: call browser_run on the core thread soon. Used by the core's own threads;
    // the skin's posts get "wake me" from their return value instead.
    void (*wake)(void *context);
    // At the next display refresh, post browser_post_frame once.
    void (*request_frame)(void *context);
    int64_t (*monotonic_ms)(void *context);
    int64_t (*wall_ms)(void *context);
    void (*present)(void *context, const PlatformFrame *frame);
    void (*chrome)(void *context, const PlatformChrome *chrome);
    // The active tab's whole console text, while the skin has said its panel is open.
    void (*console)(void *context, uint32_t tab, const char *text, size_t length);
    // field NULL: no text field has focus any more (hide the keyboard).
    void (*field)(void *context, const PlatformField *field);
    void (*select)(void *context, const PlatformSelect *select);
    void (*download)(void *context, uint32_t tab, const char *name, const char *type, const uint8_t *bytes, size_t length);
    // A command only the skin can carry out (browser.h BrowserCommand: url.focus, palette.open,
    // console.toggle, log.export), with its argument (palette.open: the text to put in the
    // URL field, "" for none). Hop to the UI thread as for chrome.
    void (*command)(void *context, const char *name, const char *argument, size_t length);
    // rgba premultiplied (pixels from C), or handle (pixels the platform decoded); generation
    // as in the display list's IMAGE items.
    void (*image_ready)(void *context, uint32_t tab, uint32_t index, const uint8_t *rgba, uint32_t width, uint32_t height, uint64_t handle);
    // indices NULL: every image of the tab's page goes (navigation).
    void (*images_dropped)(void *context, uint32_t tab, const uint32_t *indices, uint32_t count);
    // Decode worker thread. 0 and *image on success.
    int (*decode_image)(void *context, const uint8_t *bytes, size_t length, uint32_t maximum_width, uint32_t maximum_height, PlatformImage *image);
    void (*image_discard)(void *context, uint64_t handle);
    // Core thread. Legacy multi-byte charsets (text_decode.h): utf8 malloc'd, 0 on success.
    int (*decode_text)(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length);
    // Core thread (#94). Advances in em of code points past the FontMetrics table in a face
    // (FONT_FACE_*), each measured alone with the font the skin draws that face with (its
    // fallback included), so drawn text lands where layout put it. A negative advance: could not
    // measure. Layout asks for each (face, code point) once per process, a text run's new ones in
    // one call, and never for marks or other zero-width code points (it gives those 0 itself).
    // NULL: code points past the table take FontMetrics' estimates.
    void (*measure_advances)(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances);

    // Media (#89): the core thread, or the media thread under the media lock (#108, "Threads"
    // above). NULL media_supports: this platform decodes nothing (canPlayType answers "",
    // isTypeSupported false: honest, not a guess).
    // 1 when the platform decodes this RFC 6381 codec string.
    int (*media_supports)(void *context, const char *codec);
    // A decoder for one track configuration; 0 when it cannot make one.
    uint64_t (*decoder_open)(void *context, const PlatformMediaConfig *config);
    // One compressed sample (copied before returning). NULL sample: no more input, drain what
    // is held. 0 taken, 1 full (feed it again after taking output), -1 broken (a decode error).
    int (*decoder_feed)(void *context, uint64_t decoder, const PlatformMediaSample *sample);
    // 1 one output in *output (valid until the next call on this decoder), 0 none yet, 2 drained
    // (end of stream was fed and everything came out: nothing more will), -1 broken.
    int (*decoder_output)(void *context, uint64_t decoder, PlatformMediaOutput *output);
    // Drops every sample and output held (a seek).
    void (*decoder_flush)(void *context, uint64_t decoder);
    void (*decoder_close)(void *context, uint64_t decoder);
    // The audio sink: interleaved float PCM in, played out at sample_rate. 0: no sink.
    uint64_t (*audio_open)(void *context, uint32_t sample_rate, uint32_t channels);
    // Frames taken (fewer when its buffer is full).
    uint32_t (*audio_write)(void *context, uint64_t sink, const float *pcm, uint32_t frames);
    // Frames played out since the sink opened: the media clock while audio plays. Stops when the
    // sink runs dry or is paused, as a real one does.
    int64_t (*audio_position)(void *context, uint64_t sink);
    void (*audio_pause)(void *context, uint64_t sink, int paused);
    // Drops what was written and not played yet (a seek).
    void (*audio_flush)(void *context, uint64_t sink);
    // Optional: the sink applies the volume itself as it plays (a sink that holds seconds of PCM,
    // Android's, #99: scaled before writing, a mute would be heard seconds late). When set, the
    // core writes unscaled PCM and calls this whenever the volume or muted state changes;
    // when NULL, the core scales what it writes.
    void (*audio_volume)(void *context, uint64_t sink, float gain);
    void (*audio_close)(void *context, uint64_t sink);
    // The newest frame of a <video>'s surface (process-unique ids, named by the display list's
    // VIDEO items): BGRA pixels (opaque) or the decoder's surface handle. The skin keeps one frame
    // per surface and repaints. bgra NULL and handle 0: the surface is gone, forget it.
    void (*video_frame)(void *context, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                        uint64_t handle);
    // about:media's platform line (#91): what decodes here and how many decoders, sinks and
    // surfaces are open now and were ever opened, so a leak shows as an open count that stays
    // up after the page is gone. Writes text (UTF-8, no markup), at most capacity bytes with its 0.
    void (*media_status)(void *context, char *text, size_t capacity);
    // #108: 1 runs the media pipeline on the core's media thread (see "Threads" above).
    int media_threaded;
    void (*media_thread_begin)(void *context);
    void (*media_thread_end)(void *context);

    // Downloads written as they arrive (#134; NOTES.md "#134"), core thread. download_open makes the
    // file: name is the core's choice (download.h download_file_name); the platform picks the
    // folder and the first free name (download_numbered_name: "name (1).ext"), never overwriting,
    // writes the full path it chose into path (capacity bytes, terminated) and returns a handle, 0
    // when it cannot. download_write appends (0, or -1 on a write error); download_close ends it,
    // and with failed set removes the partial file. NULL download_open: the core keeps the body
    // (up to FETCH_MAXIMUM_BODY_BYTES) and hands it to download() whole at the end.
    uint64_t (*download_open)(void *context, uint32_t tab, const char *name, const char *type, char *path, size_t capacity);
    int (*download_write)(void *context, uint64_t handle, const uint8_t *bytes, size_t length);
    void (*download_close)(void *context, uint64_t handle, int failed);
    // Shows the folder a finished download is in, the file selected where the platform can
    // (about:downloads' "show in folder"); path as download_open wrote it. NULL: not offered.
    void (*download_reveal)(void *context, const char *path);
    // #104: where the page goes in the area the skin posted (browser_post_panel_area) and the
    // panels beside it, each a display list in layout.h's format. Sent only when something
    // changed; a call with count 0 and the page filling the area is the default view back.
    // Core thread; copy what you keep (the lists live until the core's next refresh) and hop to
    // the UI thread as for chrome. NULL: the core keeps no panels for this skin.
    void (*panels)(void *context, const PlatformPanels *panels);

    // WebSocket (#193), core thread. NULL ws_open: this platform has no WebSocket client, and the
    // core does not expose the interface to pages (a feature check then fails cleanly; nothing
    // pretends). ws_send: one message, copied before returning; ignored for an id whose closed
    // was posted. ws_close: starts the closing handshake (code 0: none; reason <= 123 bytes);
    // while the socket is still connecting it abandons the connection.
    void (*ws_open)(void *context, const PlatformWebSocket *socket);
    void (*ws_send)(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length);
    void (*ws_close)(void *context, uint32_t id, int code, const char *reason, size_t reason_length);
} Platform;

#endif
