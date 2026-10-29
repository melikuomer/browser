// The Linux skin (#90): an X11 window, its event loop, and the platform half of the browser
// core (platform.h) over the system's libraries: our own HTTP/1.1 over sockets with OpenSSL for
// TLS, FreeType and fontconfig for glyphs, libavcodec and ALSA for media, our own raster.c for
// everything drawn (page and chrome alike, into one BGRA buffer). NOTES.md "#90" has the design.
//
// Threads, and who touches what:
//   UI thread    the X connection (Xlib is not made thread-safe: nothing else talks to the
//                server), input, painting, FreeType. Owns every field in "the UI thread's".
//   core thread  browser_create/run/destroy and every Platform callback. It never touches X:
//                what it shows goes into the shared fields under `lock`, then one byte into
//                ui_pipe, which the UI thread polls beside the X socket.
//   fetch        one thread per HTTP exchange (linux_http.c). Posts answers into the core's
//                inbox and wakes the core.
//   decode       the core's image decode worker calls media_decode_image (WebP) on its thread.
//
// Include order in every skin file: the core's headers first, this one last. X11's macros
// (None, Status, Bool, True, Success...) must not see the core's declarations.
#ifndef BROWSER_LINUX_SKIN_H
#define BROWSER_LINUX_SKIN_H

#include "arena.h"
#include "browser.h"
#include "layout.h"
#include "media_fake.h"
#include "raster.h"
#include "text_select.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#define SKIN_TABS 64
#define SKIN_VIDEOS 16
#define SKIN_PANELS 8

// A row the core handed back (Platform.command), queued for the UI thread (which frees it).
typedef struct SkinCommand {
    struct SkinCommand *next;
    char name[32];
    size_t length;
    char argument[];  // length bytes and a NUL
} SkinCommand;

// What the core last showed for one tab: copies made on the core thread under the lock. Tab
// lifetime in the skin: dropped when the tab leaves chrome's list.
typedef struct ShownImage {
    uint8_t *pixels;  // RGBA premultiplied, as image.c makes them (raster.h RasterImage), or as media_decode_image made them
    int32_t width;
    int32_t height;
} ShownImage;

typedef struct ShownTab {
    uint32_t tab;
    char *list;            // the display list (layout.h format)
    size_t length;
    size_t capacity;
    float layout_width;
    int32_t scroll_y;      // PLATFORM_KEEP_SCROLL, or where present() asked the view to go
    int32_t scroll_x;
    int scroll_pending;    // a scroll instruction the UI thread has not applied yet
    ShownImage *images;    // by Document.images index
    uint32_t image_count;
} ShownTab;

typedef struct ShownChrome {
    uint32_t tab_ids[SKIN_TABS];
    char tab_labels[SKIN_TABS][80];
    uint32_t tab_count;
    uint32_t active;       // index into tab_ids
    char url[4096];
    char title[512];
    char status[256];
    float progress;
    int loading;
    int can_go_back;
    int can_go_forward;
} ShownChrome;

// The focused form field, mirrored for typing (platform.h PlatformField).
typedef struct ShownField {
    int active;
    uint32_t tab;
    int hint;
    char *value;           // UTF-8
    size_t value_length;
    int32_t caret;         // UTF-16 units
    int32_t maximum_length;
    // CSS px on the page. Unread for now (an IME candidate window would be placed by it). Never
    // a caret: the core draws the field's caret with its text (layout.c draw_control); the one
    // this skin drew from the box, at a guessed font size, was a second caret beside it (#102).
    float box[4];
    uint32_t serial;       // bumped per field() call, so the UI thread reloads its editor
} ShownField;

typedef struct ShownSelect {
    int active;
    uint32_t select;
    char **labels;
    uint8_t *disabled;
    uint32_t count;
    int32_t selected;
} ShownSelect;

// The newest frame of one <video>'s surface (platform.h video_frame): opaque BGRA, rows packed.
// Surface lifetime: freed when the core says the surface is gone.
// #104: one panel beside the page, as Platform.panels last said (a copy of its display list).
typedef struct ShownPanel {
    uint32_t id;
    float x, y, width, height;  // CSS px in the panel area (below the chrome, above the console)
    char *list;
    size_t length;
} ShownPanel;

typedef struct ShownVideo {
    uint32_t surface;
    uint8_t *pixels;
    size_t capacity;
    uint32_t width;
    uint32_t height;
} ShownVideo;

typedef enum UiFocus {
    FOCUS_PAGE = 0,
    FOCUS_URL = 1,
    FOCUS_FIELD = 2,
    FOCUS_CONSOLE = 3,
} UiFocus;

// A one-line text editor (URL bar, console input, the mirror of a page's field): UTF-8 text
// and a byte caret. select_all: the whole text is selected (the next keystroke replaces it).
typedef struct LineEditor {
    char text[8192];
    size_t length;
    size_t caret;
    int select_all;
} LineEditor;

// ---- glyphs (linux_text.c, UI thread) ---------------------------------------------------------------

// The eight faces text flags can ask for: bit 0 bold, bit 1 monospace, bit 2 italic.
#define TEXT_FACES 8

typedef struct GlyphCacheEntry {
    uint64_t key;           // size in 1/64 px, face, quarter-pixel pen offset
    uint32_t code_point;
    uint32_t offset;        // into GlyphCache.masks
    int32_t width;
    int32_t height;
    int32_t left;
    int32_t top;
    int used;
} GlyphCacheEntry;

#define GLYPH_CACHE_SLOTS 16384

// One font of fontconfig's fallback order, opened the first time a code point needs it.
typedef struct FallbackFont {
    char *path;
    int index;              // face index inside the file
    FcCharSet *charset;
    FT_Face face;
    int failed;
} FallbackFont;

typedef struct GlyphCache {
    // The FreeType library, faces and fallbacks are used from two threads: the UI thread draws
    // (rasterize) and measures for its chrome, the core thread measures page text past the
    // advance table (Platform.measure_advances, #94). This lock is held around every FreeType
    // call; the masks and entries below are the UI thread's alone and need none.
    pthread_mutex_t lock;
    FT_Library library;
    FT_Face faces[TEXT_FACES];
    int synthetic_bold[TEXT_FACES];    // the matched font is not bold: embolden the outline
    int synthetic_italic[TEXT_FACES];  // ... not italic: shear it
    char *face_paths[TEXT_FACES];
    float missing_advance[FONT_FACE_COUNT];  // .notdef's, for code points no installed font has
    FallbackFont *fallbacks;
    uint32_t fallback_count;
    Arena *arena;                      // process lifetime, UI thread: the chrome's advance cache (#94)
    GlyphCacheEntry entries[GLYPH_CACHE_SLOTS];
    uint32_t entry_count;
    uint8_t *masks;
    size_t masks_length;
    size_t masks_capacity;
    uint8_t ahem[512 * 512];           // a filled square: Ahem draws every code point as one
} GlyphCache;

// ---- HTTP (linux_http.c) ------------------------------------------------------------------------------

struct ssl_st;
struct ssl_ctx_st;

// A kept-alive connection waiting for its next request, keyed by "scheme://host:port".
typedef struct HttpConnection {
    int socket;
    struct ssl_st *tls;     // NULL: plain http
    char key[300];
    int64_t idle_since_ms;
} HttpConnection;

#define HTTP_POOL_LIMIT 16

// One HTTP exchange (request lifetime: its thread frees it).
typedef struct HttpJob {
    struct App *app;
    struct HttpJob *next;   // Http.jobs, under Http.lock
    uint32_t id;
    char *method;
    char *url;
    char *headers;          // the core's "Name: value\n" lines
    size_t headers_length;
    uint8_t *body;          // NULL: no body
    size_t body_length;
    uint32_t maximum_body_bytes;
    uint32_t timeout_ms;
    int stream;
    int socket;             // -1 while there is none; under Http.lock, so a cancel never shuts a closed one
    int cancelled;          // under Http.lock
} HttpJob;

typedef struct HttpCounters {
    uint64_t requests;
    uint64_t connections_opened;
    uint64_t connections_reused;
    uint64_t retries;              // a reused connection died before any answer byte: sent again on a new one
    uint64_t tls_handshakes;
    uint64_t decompressed;         // answers inflated (gzip or deflate)
} HttpCounters;

typedef struct Http {
    struct ssl_ctx_st *tls_context;
    pthread_mutex_t lock;
    pthread_cond_t finished;       // signalled as each exchange's thread ends
    HttpJob *jobs;
    uint32_t running;              // exchange threads alive
    HttpConnection pool[HTTP_POOL_LIMIT];
    uint32_t pool_count;
    HttpCounters counters;
} Http;

// ---- media (linux_media.c, core thread) ------------------------------------------------------------

struct AVCodecContext;
struct AVPacket;
struct AVFrame;
struct SwsContext;
struct SwrContext;
struct _snd_pcm;

#define LINUX_DECODERS 32
#define LINUX_SINKS 16

typedef struct LinuxDecoder {
    int used;
    int kind;                      // 1 video, 2 audio
    struct AVCodecContext *codec;
    struct AVPacket *packet;
    struct AVFrame *frame;
    struct SwsContext *scaler;     // decoded picture -> BGRA
    struct SwrContext *resampler;  // decoded samples -> interleaved float
    int resampler_format;          // what resampler was set up for
    int resampler_rate;
    int resampler_channels;
    int colorspace;                // what scaler's colour details were set for (-1: not yet)
    int color_range;
    int invalid_in_a_row;          // samples libavcodec called invalid since the last good one
    uint8_t *pixels;               // the last video output (valid until the next call, as platform.h says)
    size_t pixels_capacity;
    float *pcm;                    // the last audio output
    size_t pcm_capacity;           // in floats
} LinuxDecoder;

typedef struct LinuxSink {
    int used;
    struct _snd_pcm *pcm;          // NULL: the clock sink (media_fake) stands in, under fake_sink
    uint64_t fake_sink;
    uint32_t sample_rate;
    uint32_t channels;
    int can_pause;
    int paused;
    int64_t written;               // frames handed to ALSA since open
    int64_t dropped;               // frames written and then flushed away: counted as played, so the position never goes back
    int64_t last_position;
} LinuxSink;

typedef struct LinuxMedia {
    LinuxDecoder decoders[LINUX_DECODERS];
    LinuxSink sinks[LINUX_SINKS];
    MediaFake fake;                // the clock sink when there is no sound card
    int no_sound_card;             // ALSA failed once: do not ask again this process
} LinuxMedia;

// ---- the application ------------------------------------------------------------------------------------

typedef struct App {
    // ---- process: set on the UI thread before the core starts, read-only after -----------------
    float density;              // device px per CSS px (Xft.dpi / 96)
    FontMetrics metrics;        // measured once, before the core starts (layout reads it from then on)
    int trace;                  // --trace: chrome, presents and paints as lines on stderr (tests read them)
    // Tools (#93): --console-file keeps the active tab's console text in a file (the core is told
    // the panel is open from the start); --control reads lines from a FIFO: "> name argument" runs
    // a command, anything else is a console line (JavaScript in the active tab). A script drives
    // and reads the browser through these two; nothing else uses them.
    const char *console_file;
    const char *control_path;
    int control_fd;
    char files_directory[4096];
    char cache_directory[4096];
    char download_directory[4096];
    char user_agent[256];
    char honest_user_agent[128];
    char accept_language[160];
    char environment[1024];
    int32_t screen_width;       // device px of the X screen, for navigator.screen
    int32_t screen_height;
    char **open_urls;           // URLs from the command line: a tab each
    int open_url_count;

    // ---- the core thread's ---------------------------------------------------------------------
    pthread_t core_thread;
    int core_thread_started;
    pthread_mutex_t core_lock;
    pthread_cond_t core_wake;   // CLOCK_MONOTONIC
    int wake_pending;           // under core_lock: "call browser_run"
    int core_ready;             // under core_lock: browser_create returned
    Browser *browser;           // written once before core_ready; read by every thread after
    atomic_int quitting;
    int frame_requested;
    int64_t last_frame_ms;
    Http http;
    LinuxMedia media;

    // ---- shared: the core thread writes, the UI thread reads, both under lock --------------------
    pthread_rwlock_t lock;
    ShownTab tabs[SKIN_TABS];
    uint32_t tab_count;
    ShownChrome chrome;
    char *console;
    size_t console_length;
    ShownField field;
    ShownSelect select;
    ShownVideo videos[SKIN_VIDEOS];
    // #104: where the core put the page in the panel area (width 0: the whole area, as before
    // any panel) and the panels beside it.
    float shown_page[4];
    uint32_t shown_panel_count;
    ShownPanel shown_panels[SKIN_PANELS];
    uint32_t video_count;
    SkinCommand *commands;      // oldest first
    int ui_pipe[2];             // a byte per "look again" ('s') or "quit" ('q'); non-blocking

    // ---- the UI thread's -------------------------------------------------------------------------
    Display *display;
    int screen;
    Window window;
    Visual *visual;
    int depth;
    GC gc;
    XImage *image;              // the window's pixels, shared with the server when shm_attached
    XShmSegmentInfo shm;
    int shm_attached;
    XIM input_method;
    XIC input_context;
    Cursor arrow_cursor;
    Cursor hand_cursor;
    int hand_shown;
    Atom atom_protocols;
    Atom atom_delete_window;
    Atom atom_clipboard;
    Atom atom_utf8_string;
    Atom atom_targets;
    Atom atom_paste;            // the property a paste's text arrives in
    Atom atom_net_wm_name;
    Atom atom_incr;
    uint32_t *pixels;           // image's, BGRA words, rows `stride` words apart
    int32_t width;              // window, device px
    int32_t height;
    int32_t stride;
    Arena *frame;               // raster scratch, reset per paint
    char *chrome_list;          // the chrome's own display list, rebuilt per paint
    size_t chrome_list_length;
    size_t chrome_list_capacity;
    GlyphCache glyphs;
    UiFocus focus;
    LineEditor url_editor;
    LineEditor console_editor;
    LineEditor field_editor;
    uint32_t field_serial;      // ShownField.serial the editor was loaded from
    int console_open;
    uint32_t palette_selected;  // the highlighted palette entry while the URL field lists some
    float url_x;                // the URL field as last drawn, CSS px: the palette hangs under it
    float url_width;
    // #104, UI thread: the page's rect in the panel area as last read from shown_page (on_show), and
    // the area last posted. Every page coordinate goes through it.
    float page_rect[4];
    float posted_area[2];
    float scroll_x;             // CSS px of the active tab's page at the view's top-left
    float scroll_y;
    uint32_t scrolled_tab;      // the tab scroll_x/y belong to
    int hovering_link;
    int dirty;                  // repaint before the next wait
    int quit;
    char *clipboard;            // the text this window offers as CLIPBOARD (copy), malloc'd
    size_t clipboard_length;
    int paste_pending;          // a ConvertSelection is out; its text goes to paste_focus
    UiFocus paste_focus;
    int paste_tried_string;     // UTF8_STRING was refused: asked again for STRING
    char window_title[600];
    uint64_t paints;
    // Text selection on the page (#133, text_select.h): UI thread only, over the active tab's
    // shown list. Kept across new lists while its runs still hold the same text.
    TextSelection page_selection;
    uint32_t selection_tab;     // the tab page_selection belongs to
    int selecting;              // button 1 is down on the page: motion extends
    int selection_dragged;      // the pointer moved since the press: the release is no click
    int click_count;            // 1, 2 (word), 3 (paragraph) for the press in progress
    Time last_press_time;
    float last_press_x;         // window CSS px
    float last_press_y;
} App;

// ---- linux_platform.c ----------------------------------------------------------------------------------

// Paths, identity and the core thread (browser_create with this skin's platform); returns once
// the core is up. 0 on success.
int platform_start(App *app);
// Stops the core thread (browser_destroy: session and cookies written) and the network.
void platform_stop(App *app);
// Any thread: call browser_run soon.
void platform_wake(App *app);
int64_t platform_now_ms(void);
// Any thread: the UI thread should look at the shared fields again.
void platform_tell_ui(App *app);

// ---- linux_http.c ---------------------------------------------------------------------------------------

int http_start(App *app);
// Cancels every exchange, waits (bounded) for their threads, closes the pool.
void http_stop(App *app);
void http_fetch_start(void *context, const PlatformRequest *request);
void http_fetch_cancel(void *context, uint32_t id);

// ---- linux_text.c ---------------------------------------------------------------------------------------

// Opens the faces and fills metrics, as PageView.measureFontMetrics does on Android. UI thread,
// before the core starts. 0 on success. metrics.measured is then the UI thread's own advance
// cache (the chrome's text and the pen's advance in text_glyph); the core makes its own.
int text_start(App *app);
// Platform.measure_advances and the UI cache's measuring function (context: App): each code
// point's unhinted advance in its face, or in the fontconfig fallback that has it. Any thread.
void text_measure_advances(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances);
// raster.h's glyph function over FreeType (context: App).
int text_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph);
void text_release(App *app);

// ---- linux_media.c --------------------------------------------------------------------------------------

void media_start(App *app);
void media_stop(App *app);
// Fills platform.h's media calls (core thread) and decode_image / image_discard (WebP through
// libavcodec, on the core's decode worker thread).
void media_install(App *app, Platform *platform);

#endif
