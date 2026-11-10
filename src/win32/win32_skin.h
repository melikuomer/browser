// The Win32 skin (#68): a window, its message loop, and the platform half of the browser core
// (platform.h) on plain Win32: WinHTTP for HTTP and TLS, GDI for glyphs and font metrics, our
// own raster.c for everything drawn (page and chrome alike, into one DIB section).
//
// Threads, and who touches what:
//   UI thread    the window, input, painting (raster_draw into the DIB, GDI glyphs). Owns
//                every Ui* field below.
//   core thread  browser_create/run/destroy and every Platform callback. It never touches the
//                window: what it shows goes into Shared under the lock, then InvalidateRect.
//   fetch        one thread per HTTP exchange (WinHTTP, synchronous). Posts answers into the
//                core's inbox and sets the core's wake event.
//   audio        one render thread per open audio sink (win32_media.c): it pulls the sink's
//                PCM ring into WASAPI and touches nothing else.
// Core headers come before <windows.h> in every skin file: windows.h's macros (TRANSPARENT,
// OPAQUE, near, far...) must not see the core's declarations.
#ifndef BROWSER_WIN32_SKIN_H
#define BROWSER_WIN32_SKIN_H

#include "arena.h"
#include "browser.h"
#include "chrome.h"
#include "layout.h"
#include "raster.h"
#include "text_select.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE  // IDC_ARROW and friends as wide resource names, for the W calls used throughout
#include "win32_media.h"  // after the three above: it brings windows.h in (the MF headers stay in win32_media.c)
#include <windows.h>
#include <winhttp.h>

#define SKIN_TABS CHROME_TABS
#define SKIN_VIDEOS 16
#define SKIN_PANELS 8

// Window messages from the other threads to the UI thread.
enum {
    MESSAGE_SHOW = WM_APP + 1,  // Shared changed: repaint (and pick up scroll instructions)
    MESSAGE_COMMAND = WM_APP + 2,  // a command for the skin to carry out; lparam: SkinCommand *, the UI thread frees it
};

// A row the core handed back (Platform.command), on its way from the core thread to the UI
// thread: the message owns it.
typedef struct SkinCommand {
    char name[32];
    size_t length;
    char argument[];  // length bytes and a NUL
} SkinCommand;

// What the core last showed for one tab: copies made on the core thread under the lock. Tab
// lifetime in the skin: dropped when the tab leaves chrome's list.
typedef struct ShownImage {
    uint8_t *pixels;  // RGBA premultiplied, as image.c makes them (raster.h RasterImage)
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
    float kept_scroll_x;   // #106: where it was scrolled when it stopped being live (a second page draws it there)
    float kept_scroll_y;
} ShownTab;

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

// The newest frame of one <video>'s surface (platform.h video_frame): opaque BGRA, rows packed.
// Surface lifetime: freed when the core says the surface is gone, or at platform_stop.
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

// One HTTP exchange (request lifetime: the fetch thread frees it).
typedef struct FetchJob {
    struct App *app;
    uint32_t id;
    wchar_t *method;
    wchar_t *url;           // absolute, request form
    wchar_t *headers;       // "Name: value\r\n" lines
    uint8_t *body;
    size_t body_length;
    uint32_t maximum_body_bytes;
    uint32_t timeout_ms;
    int stream;
    HINTERNET request;      // swapped to NULL by whoever closes it (the fetch thread, or a cancel)
    volatile LONG cancelled;
    struct FetchJob *next;  // App.jobs
} FetchJob;

// One WebSocket (#193; win32_platform.c): WinHTTP does the framing, so unlike the other skins this one
// does not run src/c/websocket.c. Request lifetime: its thread frees it.
typedef struct WebSocketJob {
    struct App *app;
    struct WebSocketJob *next;  // App.sockets, under App.jobs_lock
    uint32_t id;
    wchar_t *url;               // the http(s) form of the ws(s) URL
    wchar_t *headers;           // "Name: value\r\n" lines, the offered subprotocols' included
    char *protocols;            // offered, "a, b"
    uint32_t maximum_message_bytes;
    CRITICAL_SECTION lock;      // guards request, websocket, closing; held across a send so a close cannot free the handle under it
    HINTERNET request;          // until the upgrade completes
    HINTERNET websocket;        // after
    HANDLE timer;               // the close timeout (a timer-queue timer), once a Close is out
    int closing;
    int timed_out;
    volatile LONG cancelled;
} WebSocketJob;

typedef struct GlyphCacheEntry {
    uint32_t code_point;
    uint32_t key;           // face bits and pixel size
    uint32_t offset;        // into GlyphCache.masks
    int32_t width;
    int32_t height;
    int32_t left;
    int32_t top;
    int used;
} GlyphCacheEntry;

#define GLYPH_CACHE_SLOTS 8192
#define GLYPH_FONT_SLOTS 64

typedef struct GlyphFont {
    uint32_t key;           // face bits and pixel size
    HFONT font;
    int fallback;           // index into the fallback family list, -1: the face's own family
} GlyphFont;

// Glyph masks rasterized by GDI, kept until the cache is full (then it starts over). UI
// thread only: raster_draw calls the glyph function from WM_PAINT.
typedef struct GlyphCache {
    HDC dc;
    GlyphCacheEntry entries[GLYPH_CACHE_SLOTS];
    uint32_t entry_count;
    uint8_t *masks;
    size_t masks_length;
    size_t masks_capacity;
    GlyphFont fonts[GLYPH_FONT_SLOTS];
    uint32_t font_count;
    uint8_t *scratch;            // one GetGlyphOutline result before it is converted
    size_t scratch_capacity;
    uint8_t ahem[512 * 512];     // a filled square: Ahem draws every code point as one
} GlyphCache;

// GDI's view of the faces at the measuring em, for advances past the font table (#94). One per
// thread that measures, since a DC and the fonts selected into it are not for two threads at
// once: the core thread's measures page text (Platform.measure_advances), the UI thread's its
// chrome and the pen in text_glyph. Both open the same families, so both get the same numbers.
// fonts[face][0] is the face's own family, fonts[face][1 + n] fallback family n; made on use.
#define MEASURE_FALLBACKS 12
typedef struct TextMeasurer {
    HDC dc;
    HFONT fonts[FONT_FACE_COUNT][1 + MEASURE_FALLBACKS];
} TextMeasurer;

typedef struct App {
    HINSTANCE instance;
    HWND window;
    float density;              // device px per CSS px (the window's DPI / 96)
    FontMetrics metrics;        // measured once, before the core starts (layout reads it from then on)

    // ---- the core thread's -------------------------------------------------------------------
    HANDLE core_thread;
    HANDLE wake;                // auto-reset: "call browser_run"
    HANDLE core_ready;          // set once browser_create returned
    Browser *volatile browser;
    volatile LONG quitting;
    int frame_requested;
    int64_t last_frame_ms;
    HINTERNET session;          // WinHTTP, process lifetime, shared by the fetch threads
    TextMeasurer core_measurer;
    char files_directory[MAX_PATH * 3];
    char cache_directory[MAX_PATH * 3];
    char user_agent[256];
    char honest_user_agent[128];
    char environment[1024];
    // Decoders and sinks (#101): called by the core thread, process lifetime (freed when the
    // core thread ends, after browser_destroy closed what the pages had open).
    WindowsMedia media;

    // ---- shared: the core thread writes, the UI thread reads, both under lock ------------------
    SRWLOCK lock;
    ShownTab tabs[SKIN_TABS];
    uint32_t tab_count;
    ChromeShown chrome;
    char *console;
    size_t console_length;
    ShownField field;
    ChromeSelect select;
    ShownVideo videos[SKIN_VIDEOS];
    // #104/#105: where the core put the page and the chrome's pieces in the window (laid_out 0:
    // no answer yet, chrome_default_layout stands in) and the panels beside them.
    uint8_t shown_laid_out;
    ChromeLayout shown_layout;
    uint32_t shown_panel_count;
    ShownPanel shown_panels[SKIN_PANELS];
    uint32_t video_count;
    CRITICAL_SECTION jobs_lock;
    FetchJob *jobs;
    WebSocketJob *sockets;      // #193, under jobs_lock

    // ---- the UI thread's -------------------------------------------------------------------------
    HBITMAP dib;
    uint32_t *pixels;           // the DIB section's, top-down BGRA
    int32_t width;              // client area, device px
    int32_t height;
    Arena *frame;               // raster scratch, reset per paint
    GlyphCache glyphs;
    TextMeasurer ui_measurer;
    Arena *text_arena;          // process lifetime: the UI thread's advance cache (metrics.measured)
    ChromeView view;            // #105: focus, the line editors, the chrome's list and hits (src/c/chrome.h)
    uint32_t field_serial;      // ShownField.serial the editor was loaded from
    // #104/#105, UI thread: the layout as last read from shown_layout (on_show), and the area last
    // posted. Every page and chrome coordinate goes through it (layout_of).
    uint8_t laid_out;
    ChromeLayout layout;
    float posted_area[3];     // width, height, console shown
    float scroll_x;             // CSS px of the active tab's page at the view's top-left
    float scroll_y;
    uint32_t scrolled_tab;      // the tab scroll_x/y belong to
    int hovering_link;
    int hovering_seam;          // #106: 0 none, 1 a horizontal edge, 2 a vertical one
    // #106: a seam being dragged (the left button went down on one): every move posts the pointer.
    int dragging;
    uint32_t drag_split;
    uint32_t drag_before;
    int caret_visible;
    // Text selection on the page (#133, text_select.h): UI thread only, over the active tab's
    // shown list. Kept across new lists while its runs still hold the same text.
    TextSelection page_selection;
    uint32_t selection_tab;     // the tab page_selection belongs to
    int selecting;              // the left button is down on the page: moves extend
    int selection_dragged;      // the pointer moved since the press: the release is no click
    int click_count;            // 1, 2 (word), 3 (paragraph) for the press in progress
    DWORD last_press_time;      // GetMessageTime of the last press
    float last_press_x;         // client CSS px
    float last_press_y;
} App;

// ---- win32_platform.c ----------------------------------------------------------------------------

// Starts the core thread (browser_create with this skin's platform) and returns once the
// core is up. 0 on success.
int platform_start(App *app);
// Stops the core thread (browser_destroy: session and cookies written) and the network.
void platform_stop(App *app);
// After a browser_post_* call returned 1: the inbox was empty, wake the core.
void platform_wake(App *app);
int64_t platform_now_ms(void);

// ---- win32_text.c -----------------------------------------------------------------------------------

// Fills metrics from the system fonts (Segoe UI, Consolas), as PageView.measureFontMetrics
// does on Android. UI thread, before the core starts. metrics.measured is then the UI thread's
// own advance cache (the chrome's text, the pen in text_glyph); the core makes its own.
void text_measure_metrics(App *app);
// Platform.measure_advances (context: App), core thread: advances past the table through the
// core thread's TextMeasurer, freed by text_release_core_measurer when that thread ends.
void text_measure_advances(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances);
void text_release_core_measurer(App *app);
// raster.h's glyph function over GDI (context: App).
int text_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph);
void text_release(App *app);

// ---- win32_main.c ------------------------------------------------------------------------------------

// UTF-8 <-> UTF-16, malloc'd and NUL-terminated (NULL when out of memory).
wchar_t *utf8_to_wide(const char *text, size_t length);
char *wide_to_utf8(const wchar_t *text, size_t units, size_t *length);

#endif
