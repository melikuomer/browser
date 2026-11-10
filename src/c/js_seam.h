// The JavaScript seam: everything the shell needs from QuickJS and the DOM bindings, as
// plain structs and functions with no JNI in them, so the host tests drive exactly the
// code the APK runs.
//
// Lifetimes (one owner each; js_page.h has the details):
//   JsProcess  - process. Budgets and the clock. QuickJS runtimes (one per page) are
//                single-threaded, so every call below for a given process (and all its
//                tabs) must come from one thread. The Android shell has one JS thread.
//   JsTab      - tab. Owns the tab's console buffer and its current page. Survives
//                navigation; dies when the tab is closed.
//   page       - one document shown in a tab: a JSRuntime and JSContext of its own, the
//                DOM, and every listener, timer and node wrapper script made, all in the
//                page arena. js_tab_navigate ends the old page and starts the next one.
//   JsResult   - one evaluation. Caller frees it with js_result_free.
#ifndef BROWSER_JS_SEAM_H
#define BROWSER_JS_SEAM_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"
#include "form.h"
#include "image.h"
#include "layout.h"
#include "script_cache_stats.h"

typedef struct JsProcess JsProcess;
typedef struct JsTab JsTab;

typedef struct JsResult {
    char *text;          // UTF-8, NUL-terminated, never NULL for a returned result
    size_t length;       // bytes, excluding the NUL
    int is_exception;    // 1 when the evaluation threw (text is the error and stack)
} JsResult;

JsProcess *js_process_create(void);
// The process cookie jar (cookie.h), for the shell's network code; NULL if it failed to start.
struct CookieJar *js_process_cookies(JsProcess *process);
// Wall-clock ms since the epoch (cookie expiry is wall-clock time).
int64_t js_wall_clock_ms(void);
void js_process_destroy(JsProcess *process);
// The skin's platform (platform.h), for media decoders, the audio sink and video surfaces
// (#89); the pointer must outlive the process. Without one no media decodes (canPlayType
// answers "", MediaSource.isTypeSupported false).
struct Platform;
void js_process_set_platform(JsProcess *process, const struct Platform *platform);
// #108: the media thread queued events or drawing changes since the last call: the core runs the
// media of every tab now (their timers may not be due). Clears the flag.
int js_process_media_due(JsProcess *process);
// Tools only: media plays unmuted without a user gesture (the autoplay policy off).
void js_process_set_autoplay(JsProcess *process, int allowed);
// Dedicated workers (#83) post from their own threads; wake is how they say so (any thread, any
// time): the shell then calls js_tab_poll_workers for its tabs on the JS thread. Set once,
// before any page runs. Without it a shell must poll on its own.
void js_process_set_wake(JsProcess *process, void (*wake)(void *opaque), void *opaque);

// Wall-clock budget for one evaluation, script, or event dispatch, including the promise
// jobs it queued (default 5 s). A page's `while(1){}` must not wedge the JS thread for
// every tab forever.
void js_process_set_time_budget_ms(JsProcess *process, int64_t milliseconds);
// Budget for one timer callback (default 5 s, as for any task). Overruns are reported to
// the console.
void js_process_set_timer_budget_ms(JsProcess *process, int64_t milliseconds);
// Replaces the clock timers are scheduled on (milliseconds, any epoch). Tests only.
void js_process_set_clock(JsProcess *process, int64_t (*clock)(void *opaque), void *opaque);

// A new tab shows a blank page, so the console works before the first navigation.
JsTab *js_tab_create(JsProcess *process);
void js_tab_destroy(JsTab *tab);

// What the pages js_tab_navigate makes from here on may have (#86, the config tree's per-site
// answers; the browser sets them before each navigation). Not flags a page could flip back:
// without javascript the page gets no QuickJS runtime or context at all (its document is laid
// out, tapped and submitted by C alone), without workers `Worker` is not defined and the
// native start refuses, without the script cache its scripts compile without reading or
// writing it. environment: the page's navigator/screen JSON (its User-Agent with it); NULL:
// the process's. Defaults: everything on, the process's environment.
typedef struct JsPageFeatures {
    int javascript;
    int workers;
    int script_cache;
    const char *environment;  // copied
    int offscreen_video_pause;  // muted autoplay videos pause off screen (media_player.c)
} JsPageFeatures;
void js_tab_set_page_features(JsTab *tab, const JsPageFeatures *features);

// Ends the tab's current page (its context, listeners, timers, wrappers and DOM all go)
// and starts a fresh one over document, which the tab owns from here on. NULL means a
// blank document. url is only for the console's separator line. Returns 0, or -1 when
// the new context could not be made (the tab then shows a blank page, and document has
// been destroyed).
int js_tab_navigate(JsTab *tab, Document *document, const char *url);

// The current page's document, owned by the tab; valid until the next navigation.
Document *js_tab_document(JsTab *tab);

// A console line: source need not be NUL-terminated. name shows up in stack traces. The
// result is the value's display form, or the exception's.
JsResult js_tab_evaluate(JsTab *tab, const char *source, size_t source_length, const char *name);
void js_result_free(JsResult *result);

// A page script (inline or fetched). name is its URL, so errors read "at <url>:line".
// An uncaught exception goes to the console as "Uncaught ..." with its stack. Returns 1
// when the script threw.
int js_tab_run_script(JsTab *tab, const char *source, size_t source_length, const char *name);

// ---- ES modules (milestone 8, G1) -----------------------------------------------------
//
// The module loader fetches imports synchronously on the JS thread through this callback:
// the absolute URL in, the source out (malloc'd UTF-8 with a NUL at [*length], which
// QuickJS's parser needs; the loader frees it), or NULL when it could not be loaded. The
// time a fetch takes is added to the running evaluation's budget, so a slow network is
// not a runaway script. NULL fetch: every import fails. Process lifetime, like the budgets.
typedef char *JsModuleFetch(void *opaque, const char *url, size_t *length);
void js_process_set_module_fetch(JsProcess *process, JsModuleFetch *fetch, void *opaque);

// ---- bytecode cache (#63, script_cache.h) -----------------------------------------------
// External scripts and modules compile through a per-URL bytecode cache in directory (the
// app's cache dir), for this process's lifetime. engine_id names the engine build: files from
// another are never read. capacity_bytes caps the directory. Returns 0, or -1 when the
// directory cannot be used (scripts then compile as before). Call before the first page.
int js_process_set_script_cache(JsProcess *process, const char *directory, const char *engine_id, uint64_t capacity_bytes);
void js_process_script_cache_stats(const JsProcess *process, ScriptCacheStats *stats);

// ---- about: pages (#84): read-only views of what the seam owns ----------------------------

// One arena and who holds it. lifetime is "process", "tab" or "page"; name says what is in
// it; realm tells a tab's pages apart (0 for the tab's own arenas). outside_bytes: malloc'd
// bytes the same owner holds beside the arena (decoded image pixels, for a page).
typedef struct JsArenaReport {
    const char *lifetime;
    const char *name;
    const Arena *arena;
    uint32_t realm;
    size_t outside_bytes;
} JsArenaReport;
// Writes at most capacity reports; returns how many there are.
uint32_t js_process_arenas(JsProcess *process, JsArenaReport *reports, uint32_t capacity);
uint32_t js_tab_arenas(JsTab *tab, JsArenaReport *reports, uint32_t capacity);
// The tab's JS heap as QuickJS counts it: live bytes against the page's limit (the arena rows
// above count released blocks too), and by kind (QuickJS's own estimates per kind). Returns 0
// when the tab has no runtime (JavaScript off, no page).
typedef struct JsHeapReport {
    int64_t live_bytes;
    int64_t peak_bytes;  // the most the allocator ever handed out at once (blocks, not counting QuickJS's overhead)
    int64_t limit_bytes;
    int64_t object_count;
    int64_t object_bytes;
    int64_t property_bytes;
    int64_t shape_bytes;
    int64_t string_count;
    int64_t string_bytes;
    int64_t atom_count;
    int64_t atom_bytes;
    int64_t function_count;
    int64_t function_bytes;
    int64_t bytecode_bytes;
    int64_t line_table_bytes;
    int64_t array_elements;
    int64_t binary_bytes;
} JsHeapReport;
int js_tab_heap(JsTab *tab, JsHeapReport *report);
// The shown page's URL (pushState changes it), page arena; "" when there is no page.
const char *js_tab_url(JsTab *tab);
// The shown page's request times (wall clock ms: fetch start, first response byte, last byte;
// 0 unknown), as js_tab_set_navigation_timing set them.
void js_tab_navigation_timing(JsTab *tab, int64_t times[3]);
// The bytecode cache, NULL when there is none (script_cache.h reads it).
struct ScriptCache *js_process_script_cache(JsProcess *process);

// Dedicated workers the tab's pages started (js_worker.c), from the page side's handles: a
// handle stays listed after it let go. url and name are page-arena strings, valid until the
// next call into the tab.
// (A thread that ends on its own posts its last record; the page lets go when it takes it. Its
// mailbox's reference count cannot tell "ended" apart: a worker's own children hold references
// on it too.) Workers started by workers are not listed: their handles are their parent
// thread's.
enum {
    JS_WORKER_RUNNING = 0,
    JS_WORKER_TERMINATING,  // told to stop; the thread may not have ended yet
    JS_WORKER_LET_GO,       // terminated, closed or ended, and the handle let go of it
};
typedef struct JsWorkerReport {
    uint32_t id;           // the page's number for it
    uint32_t realm;        // the worker's realm (its requests are routed by it)
    uint32_t page_realm;   // the page or frame that started it
    const char *url;
    const char *name;
    int module;
    int state;             // JS_WORKER_*
    size_t to_worker_bytes;// records queued each way, not taken yet
    size_t to_page_bytes;
    int64_t started_ms;    // process clock
} JsWorkerReport;
// Writes at most capacity reports; returns how many there are.
uint32_t js_tab_workers(JsTab *tab, JsWorkerReport *reports, uint32_t capacity);
// Handles not let go (the per-tab limit counts these), and worker threads alive in the process
// (a thread outlives its handle while it winds down).
uint32_t js_tab_live_workers(JsTab *tab);
int js_process_worker_threads(JsProcess *process);
// The process clock workers' started_ms is on (ms).
int64_t js_process_now(JsProcess *process);

// Synchronous XMLHttpRequest (m10) blocks the JS thread on the shell's network, the way
// the module loader does. request: little-endian u32-length-prefixed method, url, header
// lines, body (length 0xFFFFFFFF: none), then one credentials byte. The answer (malloc'd,
// freed by the caller): u32 status (0: network error), then u32-length-prefixed final url,
// header lines and body. NULL: the request could not be made.
typedef char *JsSyncFetch(void *opaque, const char *request, size_t request_length, size_t *answer_length);
void js_process_set_sync_fetch(JsProcess *process, JsSyncFetch *fetch, void *opaque);

// A <script type=module> (inline or fetched): compiled as a module, its imports resolved
// against name and loaded through the fetch callback (each URL once per realm), then
// evaluated with the promise jobs it queued. For an inline module, name is the base URL
// plus a fragment ("<base>#inline-module-N"): unique per script, and dropped when imports
// resolve. An error in the graph or the evaluation goes to the console as "Uncaught ...".
// Returns 1 when it failed.
int js_tab_run_module(JsTab *tab, const char *source, size_t source_length, const char *name);

// After the page's scripts: DOMContentLoaded at the document (bubbling to window), then
// load at the window.
void js_tab_dispatch_loaded(JsTab *tab);

// A click on node (bubbling to window). Returns 1 when a listener prevented the default.
int js_tab_dispatch_click(JsTab *tab, uint32_t node);

// A tap at (x, y) CSS px on the page as laid out at width: hit test, click dispatch, and
// the default action: a control's (focus a field, toggle a checkbox, choose a radio,
// submit or reset a form, open a select; a label acts on its control) or a link's. Returns the raw href of the nearest <a href> around the clicked
// node when the default was not prevented (malloc'd, caller frees, *href_length set), or
// NULL. *hit gets the clicked node, NODE_NONE when the tap hit nothing.
// frame is scratch for the hit test's layout pass (reset by the caller). The href is in
// the page arena: give it back with document_release(js_tab_document(tab), href).
char *js_tab_click(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, float x, float y, uint32_t *hit,
                   size_t *href_length);

// ---- forms (milestone 5) -------------------------------------------------------------
//
// The shell polls js_tab_form_state after every call into the tab (tap, edit, script,
// timers), the same way it takes the dirty flag: what has focus, whether its text field
// must reload, a <select> to open a list for, a submission to navigate to.

typedef struct JsFormState {
    uint32_t focused;           // element with focus, NODE_NONE when none
    int focused_kind;           // its FormKind
    uint32_t focus_generation;  // changed since the last poll: reload the text field
    uint32_t open_select;       // taken: a <select> the last tap opened, then NODE_NONE
    int has_submission;         // js_tab_take_submission has one
} JsFormState;
void js_tab_form_state(JsTab *tab, JsFormState *state);

// The pending submission, now the caller's: action and encoded are page-arena buffers,
// copied out before the next navigation (which frees the arena) and then given back with
// document_release. Returns 0 when there is none.
int js_tab_take_submission(JsTab *tab, FormSubmission *submission);

// The focused text field changed in the shell's mirror (form_edit_sync's arguments).
// Fires 'input' when the value changed. Returns 1 when it did.
int js_tab_edit(JsTab *tab, const uint16_t *text, size_t text_units, uint32_t caret_units, uint32_t composition_start_units,
                uint32_t composition_end_units);
// Enter in the focused single-line field: 'change' if edited, then implicit submission
// (a synthetic click on the default button, or a submit event when the form allows it).
void js_tab_enter(JsTab *tab);
// The user picked option index of select in the shell's list: 'input' and 'change' when
// it differs.
void js_tab_choose_option(JsTab *tab, uint32_t select, int32_t index);
// The keyboard went away or the user tapped outside: focus leaves the field.
void js_tab_blur(JsTab *tab);

// ---- images (milestone 6) ---------------------------------------------------------------
//
// The page's image table lives in its Document (image.h). These wrap it for the shell and
// mark the page dirty, so an arriving image costs one layout at the next frame.

// Changes on every navigation: a decode the shell started for an earlier page carries the
// serial it was asked under, and is freed instead of installed when it no longer matches.
uint32_t js_tab_page_serial(JsTab *tab);

// Request times of the page about to be navigated to (wall clock ms; 0 unknown), for
// performance.timing and the navigation entry. Call before js_tab_navigate.
void js_tab_set_navigation_timing(JsTab *tab, int64_t fetch_start, int64_t response_start, int64_t response_end);

// The Server-Timing response header of the page about to be navigated to (several header lines
// joined with ", "; length 0 for none), for the navigation entry's serverTiming. Call before
// js_tab_navigate, with the same lifetime as js_tab_set_navigation_timing's times.
void js_tab_set_server_timing(JsTab *tab, const char *value, size_t length);

// Network requests from fetch()/XMLHttpRequest, packed for the shell and removed from the
// page: u32 count, then per request u32 id, u32 credentials, and four length-prefixed byte
// strings (u32 length + bytes): method, url, headers ("Name: value\n"), body. Little-endian.
// NULL when there are none; the caller frees the buffer.
char *js_tab_take_net_requests(JsTab *tab, size_t *length);
// The answer to request id of the page with serial: status (0 with error set: a network
// failure), the final URL, response headers ("name: value\n", names lowercase), the body.
// Runs the page's callbacks and promise jobs. Ignored when the page has changed since.
// What the tab's workers posted since the last call (messages, errors, console lines, their
// network requests), delivered in their pages. Returns how many records were handled; when > 0
// the caller runs what follows script (timers, js_tab_take_net_requests...).
int js_tab_poll_workers(JsTab *tab);

// A WebSocket event for the socket the page asked for as id (browser_ws.c), in the realm that asked.
// kind: WS_EVENT_*; number: closed: the close code; message: 1 when binary; flag: closed: wasClean;
// bytes: message: the data; closed: the reason (UTF-8); open: the chosen subprotocol. Dropped when
// the page has gone (serial).
// What made a request (NetRequest.kind; the high bits of poll_net's flags, #112).
enum {
    NET_REQUEST_FETCH = 0,
    NET_REQUEST_XHR = 1,
    NET_REQUEST_EVENTSOURCE = 2,
    NET_REQUEST_MEDIA = 3,
    NET_REQUEST_WORKER = 4,
    NET_REQUEST_WEBSOCKET = 5,  // #193: an operation on a WebSocket, NetRequest.operation says which
};

// What a page asked of a socket (native.ws): NetRequest.operation, browser_ws.c ws_operation.
enum {
    NET_WS_OPEN = 1,
    NET_WS_TEXT = 2,
    NET_WS_BINARY = 3,
    NET_WS_CLOSE = 4,
};
enum {
    WS_EVENT_OPEN = 1,
    WS_EVENT_MESSAGE,
    WS_EVENT_CLOSED,
    WS_EVENT_ERROR,
};
void js_tab_ws_event(JsTab *tab, uint32_t serial, uint32_t id, int kind, int number, int flag, const char *bytes, size_t length);
// A piece of a streamed answer (EventSource); js_tab_net_done ends it.
void js_tab_net_chunk(JsTab *tab, uint32_t serial, uint32_t id, int status, const char *url, size_t url_length, const char *headers,
                      size_t headers_length, const char *body, size_t body_length);
void js_tab_net_done(JsTab *tab, uint32_t serial, uint32_t id, int status, const char *url, size_t url_length, const char *headers,
                     size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length);
// Collects new <img>s, lays the page out once in image-box mode at width to learn where
// each image sits, records the viewport, and returns the images to fetch now (moved to
// LOADING). metrics/frame as for layout. Returns the count written.
uint32_t js_tab_image_requests(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, float viewport_top,
                               float viewport_bottom, ImageRequest *output, uint32_t capacity);
// Takes ownership of decoded in every case. Returns 1 when installed into the current page.
int js_tab_image_install(JsTab *tab, uint32_t serial, uint32_t index, DecodedImage *decoded);
int js_tab_image_install_platform(JsTab *tab, uint32_t serial, uint32_t index, uint32_t pixel_width, uint32_t pixel_height,
                                  uint32_t natural_width, uint32_t natural_height);
void js_tab_image_broken(JsTab *tab, uint32_t serial, uint32_t index);
// Images in frames (#151). A frame's images are fetched so their load and error events fire
// and their natural size is known, as in any document (HTML "update the image data"). They are
// not painted (layout.c leaves IMAGE items out of a frame's list: the skin's bitmaps are keyed
// by the top document's image table), so every one is asked for whatever its box, and the
// pixels are dropped once installed.
typedef struct JsFrameImageRequest {
    uint32_t realm;          // the frame page's realm_id: a frame navigated since has another
    uint32_t version;        // the PageImage generation when asked: a src changed since is stale
    const char *base;        // the frame's URL, to resolve the source against (frame arena: use now)
    const char *source;      // the raw source, request.source_length bytes (frame arena: use now)
    ImageRequest request;
} JsFrameImageRequest;
// Images every frame (at any depth) wants now, moved to LOADING. Writes up to capacity.
uint32_t js_tab_frame_image_requests(JsTab *tab, JsFrameImageRequest *output, uint32_t capacity);
// The document of the frame page with this realm, or NULL when it is gone.
Document *js_tab_frame_image_document(JsTab *tab, uint32_t realm);
// A frame image settled: decoded (pixels; taken and freed), decoded by the platform
// (platform_size: pixel width, height, natural width, height), or neither (broken). Fires
// load or error in the frame's document. A stale answer (frame gone, src changed) is dropped.
void js_tab_frame_image_settled(JsTab *tab, uint32_t realm, uint32_t index, uint32_t version, DecodedImage *decoded,
                                const uint32_t *platform_size);

// ---- web globals (milestone 5.1) -------------------------------------------------------

// The prelude (src/js/prelude.js) for every page from now on, compiled to bytecode once
// here. Returns 0, or -1 when it does not compile (the error goes to stderr; pages then
// run without web globals).
int js_process_set_prelude(JsProcess *process, const char *source, size_t length);
// The device as navigator/screen see it, JSON: userAgent, languages[], platform, vendor,
// hardwareConcurrency, deviceMemory, maxTouchPoints, screenWidth, screenHeight,
// devicePixelRatio. userAgent must be the HTTP User-Agent header.
void js_process_set_environment(JsProcess *process, const char *json, size_t length);
// 1: pages get WebSocket (native.webSocket). Set when the platform can connect; never faked.
void js_process_set_websocket(JsProcess *process, int available);
// What pages see when nobody set an environment (tests and tools).
extern const char js_default_environment[];
// A part of the prelude a page reads only when it first needs it (native.module(name) in
// prelude.js): "url", "observers". Same compile-once rule. Returns 0, or -1.
int js_process_add_module(JsProcess *process, const char *name, const char *source, size_t length);

// A frame load script asked for: frame names the <iframe> (opaque to the shell, handed back
// to js_tab_frame_navigate), url is absolute.
typedef struct JsFrameNavigation {
    uint64_t frame;
    char *url;
    size_t url_length;
} JsFrameNavigation;

// What script asked of the shell since the last take. Strings are malloc'd copies; free
// them with js_page_requests_free.
typedef struct JsPageRequests {
    char *navigate_url;      // location.href = ..., assign, replace: a load
    size_t navigate_url_length;
    int navigate_replace;
    int reload;
    char *history_url;       // pushState/replaceState/fragment change: new URL, no load
    size_t history_url_length;
    int history_replace;
    int has_history_delta;   // history.back/forward/go
    int history_delta;
    int has_scroll;          // scrollTo/scrollBy, CSS px
    float scroll_x;
    float scroll_y;
    int wants_frame;         // requestAnimationFrame or a new IntersectionObserver target
    char *open_url;          // window.open that was allowed a new tab (#111): an absolute URL
    size_t open_url_length;
    // A file the page offered for download (<a download href=blob:...>): the shell saves it
    // and opens the share sheet. The newest one wins if several come before the shell looks.
    int has_download;
    char *download_name;
    size_t download_name_length;
    char *download_type;
    size_t download_type_length;
    char *download_bytes;
    size_t download_length;
    // Text for the system clipboard (#133: execCommand('copy'), navigator.clipboard.writeText); the
    // newest wins if several come before the shell looks.
    int has_clipboard;
    char *clipboard_text;
    size_t clipboard_text_length;
    // <iframe> loads, from the page and its frames; malloc'd array and URLs.
    JsFrameNavigation *frame_navigations;
    uint32_t frame_navigation_count;
} JsPageRequests;
// Returns 1 when anything was asked.
int js_tab_take_requests(JsTab *tab, JsPageRequests *requests);
void js_page_requests_free(JsPageRequests *requests);

// ---- frames (milestone 8) ---------------------------------------------------------------
// A frame load the shell fetched and parsed for a JsFrameNavigation: ends the frame's old
// document (its JS objects become unreachable from C; calls into them throw "page gone")
// and starts document in a new realm of the same page, prelude included. The frame owns
// document from here on. Returns 0, or -1 when the iframe is gone or not connected (the
// document is destroyed then).
int js_tab_frame_navigate(JsTab *tab, uint64_t frame, Document *document, const char *url);
// js_tab_run_script and js_tab_dispatch_loaded for a frame; the second also fires 'load'
// at the iframe element in its parent. A frame that is gone is ignored (returns 1).
int js_tab_frame_run_script(JsTab *tab, uint64_t frame, const char *source, size_t source_length, const char *name);
void js_tab_frame_dispatch_loaded(JsTab *tab, uint64_t frame);
int js_tab_frame_run_module(JsTab *tab, uint64_t frame, const char *source, size_t source_length, const char *name);
// A frame's current document (owned by the frame), NULL when the frame is gone.
Document *js_tab_frame_document(JsTab *tab, uint64_t frame);

// The viewport in CSS px (inner size and scroll position) and the tab's history length.
void js_tab_set_viewport(JsTab *tab, float width, float height, float scroll_x, float scroll_y);
void js_tab_set_history_length(JsTab *tab, int length);
// The fonts and width the shell lays this tab out with (getBoundingClientRect, offset*).
void js_tab_set_layout(JsTab *tab, const FontMetrics *metrics, float width);
// One frame: requestAnimationFrame callbacks, then IntersectionObserver checks (boxes from
// a layout at width). Returns 1 when script wants another frame.
int js_tab_run_frame(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, double timestamp);
// document.currentScript for the next js_tab_run_script: the script at ordinal in
// document_scripts' order; -1 for none.
void js_tab_set_current_script(JsTab *tab, int32_t ordinal);
// A parsed <script src>'s load (failed = 0: it ran) or error (failed: it could not be
// fetched) event, at the element of that ordinal (m10).
void js_tab_script_event(JsTab *tab, int32_t ordinal, int failed);

// Runs every timer that is due. Returns ms until the next timer is due, or -1 when the
// page has none. Callbacks over the timer budget are stopped and reported.
int64_t js_tab_run_timers(JsTab *tab);

// 1 when script changed the DOM since the last call (the shell lays out again then, once
// per frame at most); clears the flag.
int js_tab_take_dirty(JsTab *tab);

// A line from the shell itself ("[script not loaded: ...]"), appended in sequence with
// what scripts log. A newline is added.
void js_tab_note(JsTab *tab, const char *text, size_t length);

// Console output ready to show, one line per call, '\n' terminated: everything before the
// oldest call still waiting to be formatted (#162: a call that logged an object waits until
// js_tab_console_format, and so does what was logged after it). Read in place (no copy, no
// malloc): valid until the next call into the tab. NULL with *length = 0 when nothing is ready.
const char *js_tab_console(JsTab *tab, size_t *length);
// Drops the first length bytes of the ready text (what the caller took).
void js_tab_console_consume(JsTab *tab, size_t length);
// Formats every waiting call now: the console is shown, the error log exported or about:log
// opened. Runs the page's code (getters, toString) under the script budget, once per call.
// Returns how many were waiting.
uint32_t js_tab_console_format(JsTab *tab);
uint32_t js_tab_console_waiting(JsTab *tab);
// Empties the console, waiting calls included (let go unread).
void js_tab_clear_console(JsTab *tab);

#endif
