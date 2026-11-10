// Internal to js_seam.c and js_dom.c (and the host tests): the page and tab structs and
// the few helpers the two files share. The shell only sees js_seam.h.
//
// Lifetimes, one owner each:
//   JsProcess  process   the class IDs, the clock and the time budgets.
//   JsTab      tab       the console buffer and the current JsPage. Survives navigation.
//   JsPage     page      a JSRuntime and JSContext of its own, the Document, and everything
//                        script attached to them: node wrappers, event listeners, timers.
//                        All of it is allocated in the page arena (the Document's arena,
//                        made when the page was parsed): QuickJS through JSMallocFunctions
//                        backed by that arena, the rest directly. Created by
//                        js_tab_navigate, ended by the next navigation or the tab's end.
//
// Why a runtime per page and not a context in a shared one: a runtime's allocator is the
// only allocator hook QuickJS has, and a page's whole JS heap should be page-arena memory.
// It also means no value from one page can be reached from another, or from the same tab
// after navigation: there is nothing left to reach.
#ifndef BROWSER_JS_PAGE_H
#define BROWSER_JS_PAGE_H

#include <pthread.h>
#include <stdint.h>

#include "cookie.h"
#include "dom.h"
#include "form.h"
#include "js_seam.h"
#include "script_cache.h"
#include "quickjs.h"

// Listener and event-path target that is the window (globalThis), not a node.
#define TARGET_WINDOW (UINT32_MAX - 1u)

typedef struct Listener {
    uint32_t target;   // node index or TARGET_WINDOW
    JSAtom type;
    JSValue callback;  // JS_UNDEFINED once removed
    uint8_t capture;
    uint8_t once;
    uint8_t removed;
} Listener;

typedef struct Timer {
    int32_t id;
    int64_t due_ms;       // on the process clock
    int64_t interval_ms;  // -1 for setTimeout
    JSValue callback;
    JSValue *arguments;   // malloc'd, argument_count values, owned by the timer
    int argument_count;
} Timer;

#define MISSING_API_MEMORY 32

// What structured serialization needs from a realm (js_web.c, #54/#83): the intrinsics it reads and
// builds with, taken before any page or worker script ran, and the prototypes of the interfaces the
// prelude implements in JS (to the engine their instances are ordinary objects, and serialization
// must refuse them as platform objects). Held for the realm's life; the array grows in the realm's
// own arena (the page arena, or a worker's).
#define CLONE_INTRINSIC_COUNT 32

typedef struct CloneRealm {
    JSValue intrinsics[CLONE_INTRINSIC_COUNT];  // JS_UNDEFINED when one could not be had (it then throws DataCloneError)
    JSValue *platform_prototypes;
    uint32_t platform_prototype_count;
    uint32_t platform_prototype_capacity;
    Arena *arena;
} CloneRealm;

// The page's handle on one dedicated worker (js_worker.c, #83): in the owning page's arena.
struct WorkerMailbox;
typedef struct JsWorker {
    uint32_t id;                    // the owner's number for it (hooks.worker's first argument)
    uint32_t realm_id;              // a page's worker: its network answers come back by this (NetRoute.realm)
    struct WorkerMailbox *mailbox;  // NULL once let go: terminated, ended, or the owner is gone
    // What it was started with, for about:workers (#84): copies in the owner's arena, since the
    // thread's own are freed when it ends.
    char *url;
    char *name;
    uint8_t module;
    int64_t started_ms;             // process clock
} JsWorker;

// The worker handles of one owner: a page's realm, or a worker (nested workers), in the owner's arena.
typedef struct WorkerHandles {
    JsWorker *items;
    uint32_t count;
    uint32_t capacity;
    uint32_t next_id;
} WorkerHandles;

// One on<type> property that has been set on one target. The slot's listener stays
// registered for the page's life and calls whatever value the slot holds when it fires.
typedef struct HandlerSlot {
    uint32_t target;  // node index or TARGET_WINDOW
    uint32_t type;    // index into js_dom.c handler_types
    JSValue value;    // a function, or JS_NULL after `onx = null` / a non-function
} HandlerSlot;

// What the top page's JS heap took from its arena: blocks handed out minus blocks taken back
// (QuickJS counts the same live bytes as malloc_size, plus a per-block overhead, but keeps no
// high-water mark), and the most it ever held. The runtime's allocator opaque (js_seam.c).
typedef struct JsHeapCount {
    Arena *arena;
    size_t live_bytes;
    size_t peak_bytes;
} JsHeapCount;

typedef struct JsPage {
    JsTab *tab;
    // Hashes of the global names already reported as "missing web API" on this page: the
    // console and the error log get one line per name per page, not one per throw.
    uint32_t missing_reported[MISSING_API_MEMORY];
    uint32_t missing_reported_count;
    // Promises rejected with no handler yet, with their reasons (pairs, held references),
    // reported at the end of the job run that left them unhandled. Page arena.
    JSValue *rejections;
    uint32_t rejection_count;  // values, two per promise
    uint32_t rejection_capacity;
    JSRuntime *runtime;
    JsHeapCount js_heap;  // the top page's only (frames share its runtime)
    uint8_t heap_logged;  // the top page's only: this load already wrote its js-heap entry
    JSContext *context;
    Document *document;  // its arena is the page arena; JsPage itself lives in it

    // wrappers[node] is the one JS object for that node (JS_UNDEFINED until first asked
    // for), so `document.body === document.body`. The page holds a reference to each
    // until it dies; a page cannot shrink its arena either, so this costs no more.
    JSValue *wrappers;
    uint32_t wrapper_capacity;
    JSValue node_prototype;
    JSValue element_prototype;
    JSValue text_prototype;
    JSValue comment_prototype;  // data/nodeValue like Text, but not instanceof Text
    JSValue processing_instruction_prototype;  // comment's functions + target
    JSValue cdata_prototype;    // Text's prototype under it: a CDATASection is a Text
    JSValue svg_prototype;      // SVG-namespace elements other than <svg> (native.tagPrototype('#svg'))
    JSValue shadow_root_prototype;  // fragment prototype + host, mode, innerHTML
    JSValue document_prototype;
    JSValue fragment_prototype;
    JSValue node_list_prototype;  // Array.prototype + item(): every node collection's
    JSValue token_list_prototype;
    JSValue style_prototype;
    JSValue event_prototype;
    // Per-tag interface prototypes (HTMLDivElement.prototype...), made by the prelude and
    // handed over with native.tagPrototype; JS_UNDEFINED: the plain element prototype.
    // Index TAG_UNKNOWN is HTMLUnknownElement's.
    JSValue tag_prototypes[TAG_COUNT];

    Listener *listeners;
    uint32_t listener_count;
    uint32_t listener_capacity;
    int dispatch_depth;  // > 0 while listeners run: removal marks, compaction waits

    Timer *timers;
    uint32_t timer_count;
    uint32_t timer_capacity;
    int32_t next_timer_id;

    // Set by every mutation that can change what layout draws; the shell takes it once
    // per frame (js_tab_take_dirty), so a loop of 1000 appendChild calls costs one layout.
    // A frame's is taken by the frame image pass instead (js_tab_frame_image_requests).
    int dirty;

    // Forms. A submission waits here for the shell (form.submit(), a submit button,
    // Enter): one at a time, the newest wins, its strings in the page arena.
    int has_submission;
    FormSubmission submission;
    // Bumps whenever the shell's text field must reload from the page: focus moved, or
    // script changed the focused field's value.
    uint32_t focus_generation;
    // A <select> the last tap asked the shell to open a list for, NODE_NONE otherwise.
    uint32_t open_select;
    // Set while 'submit' listeners run: a requestSubmit() from inside one is ignored
    // instead of recursing.
    int firing_submit;
    // Elements whose click() is running (the spec's "click in progress flag"): a listener
    // calling click() on the same element again is ignored, another element's click() is
    // not (TodoMVC's toggle-all label clicks its checkbox from its own click listener).
    uint32_t clicking[8];
    uint32_t clicking_count;
    // on<event> handler properties set on this page (js_dom.c handler_set), page arena.
    struct HandlerSlot *handlers;
    uint32_t handler_count;
    uint32_t handler_capacity;

    // Frames (milestone 8, reports/speedometer/gap-report.md "G2 design"). Every document
    // is a JsPage: the tab's top page owns the runtime; a frame page shares its parent's
    // runtime and has its own context (realm), its own Document in a frame arena, and
    // everything below that. realm_id tells this page's node wrappers from another
    // document's (wrapper opaque = realm_id << 32 | node + 1).
    uint32_t realm_id;
    struct JsPage *parent;      // NULL for the top page
    // Documents made by script (m10: new Document(), createHTMLDocument, createDocument,
    // cloneNode of a document): a JsPage each, sharing the realm page's context and
    // prototypes (realm_page), with their own Document, wrappers and listeners. No prelude,
    // timers or frames of their own. The realm page keeps them in documents[] and they
    // live until it does (their arenas are dropped with it).
    struct JsPage *realm_page;  // NULL for pages with a context of their own
    struct JsPage **documents;
    uint32_t document_count;
    uint32_t document_capacity;
    uint32_t frame_element;     // the <iframe> in parent; NODE_NONE for the top page
    float frame_size[2];        // a frame's viewport, CSS px (the iframe's used width, height)
    struct JsPage **frames;     // this page's live frames, in this page's Document arena
    uint32_t frame_count;
    uint32_t frame_capacity;
    // Frame loads script asked for (src set on a connected iframe) since the shell last
    // took requests; URLs resolved, arena copies.
    JsFrameNavigation *frame_navigations;
    uint32_t frame_navigation_count;
    uint32_t frame_navigation_capacity;

    // What this page may have (#86, from the tab's features when it was made; frames take
    // their parent's). No JavaScript shows as runtime == context == NULL.
    uint8_t workers_allowed;
    uint8_t offscreen_video_pause;  // video.offscreen.pause for this page (frames take their top page's)
    uint8_t script_cache_allowed;
    const char *environment;    // navigator/screen JSON, page arena; NULL: the process's

    // Web globals (js_web.c, milestone 5.1).
    char *url;                  // the page's URL (pushState changes it), page arena
    size_t url_length;
    int64_t start_ms;           // performance.now() zero, on the process clock
    uint32_t current_script;    // document.currentScript, NODE_NONE outside a classic script
    // The parser's scripts by run ordinal, taken on the first js_tab_set_current_script,
    // before any script ran: scripts inserted later (document.write, appendChild) would
    // shift a fresh walk's ordinals onto the wrong element. Page arena.
    uint32_t *script_nodes;
    uint32_t script_node_count;
    int script_nodes_taken;
    // Reasons the DOM bindings call hooks.mutation: connected MutationObservers plus 1 while
    // custom element definitions exist (their connected/disconnected/attributeChanged
    // reactions ride on the same hook). 0 = bindings skip the hook.
    int observer_count;
    int mutation_observer_count;
    int custom_reactions;
    JSValue hooks;              // the prelude's {mutation, frame}, JS_UNDEFINED without a prelude
    int reporting;              // inside the prelude's reportException: an error now is logged, not fired again
    // The top page's only: one object every realm of the tab reaches (native.realmShared), for what
    // one realm's functions must find out about another realm's objects (History's internals, #93).
    // JS_UNDEFINED until asked for and on every other page.
    JSValue realm_shared;
    // The prototype of this realm's TrustedScript objects (Trusted Types, src/js/webapis.js), set by
    // native.setTrustedScriptPrototype: eval(trustedScript) evaluates its text (js_web_eval_object_hook).
    // Only compared, never dereferenced or owned: the module that made it keeps it alive for as long as
    // the realm lives, and a realm whose context is gone is not asked. NULL until a page names Trusted Types.
    const void *trusted_script_prototype;
    // The context's own Error.prototype.stack getter, taken before any page script ran (#167):
    // the console calls it to read an error's stack from the engine's slot when it may not run
    // page code. The page can replace Error.prototype.stack; this one stays the engine's.
    // JS_UNDEFINED on a page that does not own its context (script-made documents).
    JSValue error_stack_getter;
    CloneRealm clone;           // structuredClone and postMessage in this realm
    JsPageRequests requests;    // for the shell, taken with js_tab_take_requests
    // fetch() and XMLHttpRequest (m7.3): requests waiting for the shell, page arena; strings
    // are arena copies released when the shell takes them. Answers come back through
    // js_tab_net_done and the prelude's netDone hook; a page that is gone gets none.
    struct NetRequest *net_requests;
    uint32_t net_request_count;
    uint32_t net_request_capacity;
    uint32_t next_net_id;      // the top page's counter numbers its frames' requests too
    // Geometry answers (native.box) from one layout pass, reused while the document's
    // layout_generation, the width and the fonts are what they were. Page arena.
    float *box_cache;
    uint8_t *box_cache_found;
    uint32_t box_cache_capacity;
    uint32_t box_cache_generation;
    uint32_t box_cache_nodes;  // node_count when filled: nodes made since were in no tree then
    float box_cache_width;
    const FontMetrics *box_cache_metrics;
    int box_cache_valid;
    // Top page only: which realm asked for each request in flight (frames' requests share
    // the tab's request list in the shell), so an answer goes back to that realm.
    struct NetRoute *net_routes;
    uint32_t net_route_count;
    uint32_t net_route_capacity;
    // Dedicated workers this realm started (js_worker.c): handles, page arena.
    WorkerHandles workers;
    // Media elements and MediaSources of this realm (media_player.c, #89), page arena; NULL
    // until one appears, so a page without media pays one pointer.
    struct MediaPage *media;
    // A tap reached this page (#89: unmuted play() and autoplay are allowed from then on).
    uint8_t user_activated;
    // When the last tap reached this page (js_monotonic_ms; 0: none, or consumed). HTML's
    // transient activation: window.open may make a new tab within TRANSIENT_ACTIVATION_MS of it,
    // once (#111). Sticky activation (user_activated) is what media checks.
    int64_t activation_ms;
    // The parser's scripts have run (DOMContentLoaded): parsed media elements start loading
    // only then, as a browser's parser reaches them only after the scripts before them (#89).
    uint8_t parsed_scripts_done;
} JsPage;

typedef struct NetRoute {
    uint32_t id;
    uint32_t realm;  // a frame's or a worker's
    uint32_t local;  // the id the requester knows it by (a worker numbers its own)
} NetRoute;

typedef struct NetRequest {
    uint32_t id;
    uint8_t credentials;  // send cookies (same-origin, or credentials: 'include')
    // EventSource (#54): the answer goes back in pieces as they arrive (js_tab_net_chunk)
    // instead of once; cancel: not a request, the shell stops the stream with this id.
    uint8_t stream;
    uint8_t cancel;
    // #112, for the network log: NET_REQUEST_* (what made it); note: not a request, script refused
    // the answer to request id (CORS). initiator: the calling script's URL (page arena), or NULL.
    uint8_t kind;
    uint8_t note;
    // #193, NET_REQUEST_WEBSOCKET: NET_WS_*. For an OPEN, url is the ws(s) URL and headers the offered
    // protocols; TEXT and BINARY carry the message in body; CLOSE carries the code as decimal text in
    // url ("" none) and the reason in headers. 0 on every other request.
    uint8_t operation;
    char *initiator;
    uint32_t initiator_length;
    uint32_t worker_realm;  // a worker's request (js_worker.c): its realm and its own id; 0 otherwise
    uint32_t worker_id;
    char *method;
    char *url;
    char *headers;        // "Name: value\n" lines
    char *body;
    uint32_t method_length;
    uint32_t url_length;
    uint32_t headers_length;
    uint32_t body_length;
} NetRequest;

#define JS_MODULE_LIMIT 24

// A key/value store per origin: localStorage (process lifetime) and sessionStorage (tab
// lifetime). Each area has its own arena, freed when its owner dies; entries churn, so
// they use the arena's size-class blocks and go back to it on removal.
typedef struct StorageEntry {
    char *origin;
    char *key;
    char *value;
    uint32_t origin_length;
    uint32_t key_length;
    uint32_t value_length;
} StorageEntry;

typedef struct StorageArea {
    Arena *arena;
    StorageEntry *entries;
    uint32_t count;
    uint32_t capacity;
} StorageArea;

struct JsProcess {
    int64_t time_budget_ms;
    int64_t timer_budget_ms;
    // Monotonic deadline for the evaluation in flight, 0 when idle. Read by the interrupt
    // handler, which QuickJS polls every few thousand bytecodes.
    int64_t deadline_ms;
    // Set by the interrupt handler when it fires, so callers can tell a budget overrun
    // from an ordinary exception.
    int interrupted;
    // The clock timers are scheduled on. Monotonic ms by default; tests set a fake one.
    int64_t (*clock)(void *opaque);
    void *clock_opaque;
    // Web globals: the prelude compiled once (bytecode, malloc'd), the environment JSON the
    // shell describes the device with, and localStorage for every origin.
    uint8_t *prelude_bytecode;
    size_t prelude_bytecode_length;
    // Parts of the prelude read into a page only on first use (native.module(name)):
    // url.js, observers.js. Bytecode, malloc'd, process lifetime.
    char module_names[JS_MODULE_LIMIT][16];
    uint8_t *module_bytecode[JS_MODULE_LIMIT];
    size_t module_bytecode_length[JS_MODULE_LIMIT];
    int module_count;
    char *environment;
    uint8_t websocket;          // #193: the platform has a WebSocket client; pages get the interface
    StorageArea local_storage;
    // The one cookie jar: document.cookie here, Cookie / Set-Cookie from the shell's network
    // threads through JNI (it has its own lock).
    CookieJar cookies;
    int cookies_ready;
    // Realm ids for pages and frames, never reused within the process.
    uint32_t next_realm_id;
    // Where module imports come from (js_process_set_module_fetch); NULL: none load.
    JsModuleFetch *module_fetch;
    void *module_fetch_opaque;
    // Synchronous XMLHttpRequest (js_process_set_sync_fetch); NULL: they fail.
    JsSyncFetch *sync_fetch;
    void *sync_fetch_opaque;
    // The bytecode cache on disk (js_process_set_script_cache); NULL: scripts compile.
    ScriptCache *script_cache;
    // Dedicated workers (js_worker.c, #83). wake: any thread, "call js_tab_poll_workers soon"
    // (set once, before any worker starts). The live count is what js_process_destroy waits on:
    // worker threads read the prelude bytecode above.
    void (*wake)(void *opaque);
    void *wake_opaque;
    pthread_mutex_t worker_lock;
    pthread_cond_t worker_ended;
    int workers_live;
    // The skin's platform (js_process_set_platform, #89): media decoders, the audio sink and
    // video surfaces go through it. NULL: no media decodes. Surfaces are numbered per process.
    const struct Platform *platform;
    uint32_t next_media_surface;
    uint8_t media_autoplay;  // tools only: no autoplay policy
    // #108: the media lock, the media thread and the pages it ticks (media_player.c), made with
    // the first page that has media, ended by js_process_destroy (media_process_end).
    struct MediaRuntime *media_runtime;
};

// A console.* call that logged an object (#162), waiting to be formatted. Nothing of the
// arguments is read when the call is made: no getter, toString, valueOf or property walk runs
// inside the page's code. They are read once, when someone looks (the console shown, the
// error log exported, about:log), or never: an entry pushed out of the bound, cleared, or
// left when its page ended is written without reading any object ("[unread object]"); an
// error among them still keeps its text, from data properties and the engine's own stack
// slot (#167).
// A call with no object among its arguments runs no page code to format, so it is formatted
// at once and never waits here.
typedef struct JsConsoleEntry {
    // The realm that logged it: its context formats it. An entry never outlives it: frame_destroy
    // and page_destroy settle their entries before the context goes.
    JsPage *page;
    JSValue *arguments;  // malloc'd, argument_count values held (one reference each)
    uint32_t argument_count;
    uint32_t arguments_not_kept;  // past CONSOLE_ARGUMENT_LIMIT: counted, not held
    // Where its text goes in JsTab.console: entries are in call order and so are their
    // offsets, and the bytes before the oldest entry's offset are the ones ready to show.
    size_t offset;
    // console.error's: the error log entry is written when it is formatted, at the call's time.
    int64_t wall_ms;
    int64_t monotonic_ms;
    uint8_t is_error;
} JsConsoleEntry;

// At most this many calls wait per tab, oldest settled unread first. Each holds its arguments
// alive in the page's heap, so the bound is what keeps a page that logs in a loop from keeping
// everything it ever logged. Chrome's console message storage keeps 1000 (recalled, not checked
// against its source here).
#define CONSOLE_PENDING_LIMIT 1000
#define CONSOLE_ARGUMENT_LIMIT 64

struct JsTab {
    JsProcess *process;
    uint32_t id;  // error log entries name the tab by this (1, 2, ... per process)
    JsPage *page;
    char *console;
    size_t console_length;
    size_t console_capacity;
    int console_overflowed;
    // The waiting calls: a ring of CONSOLE_PENDING_LIMIT, allocated on the first one (tab
    // lifetime). generation moves on every clear, so a format that ran page code can tell that
    // the console it was writing into was emptied meanwhile.
    JsConsoleEntry *console_entries;
    uint32_t console_entry_first;
    uint32_t console_entry_count;
    uint32_t console_generation;
    uint32_t navigation_count;
    // Web globals: sessionStorage for this tab, what the shell says about the viewport
    // (CSS px: inner width, inner height, scroll x, scroll y) and its history length, and
    // the layout context of the frame being run (IntersectionObserver boxes).
    StorageArea session_storage;
    float viewport[4];
    // The next page's request times (wall clock ms: fetch start, first response byte, last
    // byte), set by the shell before js_tab_navigate; 0 when unknown (performance.timing).
    int64_t navigation_timing[3];
    // The next top page's Server-Timing header value (several headers joined with ", "), cut at
    // the buffer's size: servers send a handful of short metrics, and a cut-off tail only loses
    // the last of them. Read by the top page only; a frame has no copy of its own.
    char navigation_server_timing[1024];
    uint32_t navigation_server_timing_length;
    int history_length;
    const FontMetrics *frame_metrics;
    Arena *frame_arena;
    float frame_width;
    // The shell's last layout (fonts and width), so getBoundingClientRect works outside a
    // frame too; box_arena is the tab's scratch for those one-off layout passes.
    const FontMetrics *layout_metrics;
    float layout_width;
    // The viewport height the list on screen was laid out with (js_tab_set_layout). The
    // shell can learn a new height (keyboard hidden, first scroll report) before it lays
    // out again; taps aim at the list on screen, so the hit test uses this height, and
    // js_tab_take_dirty reports the list stale until the next layout.
    float layout_viewport_height;
    Arena *box_arena;
    uint32_t live_workers;  // handles not let go, across the tab's realms (js_worker.c's limit)
    // What the next page may have (js_tab_set_page_features); environment malloc'd, NULL: the
    // process's. Tab lifetime: each page copies what it needs into its own arena.
    uint8_t page_javascript;
    uint8_t page_workers;
    uint8_t page_script_cache;
    uint8_t page_offscreen_video_pause;
    char *page_environment;
};

// js_seam.c
int64_t js_monotonic_ms(void);
int64_t js_process_now(JsProcess *process);
double js_process_now_precise(JsProcess *process);
void js_console_append(JsTab *tab, const char *bytes, size_t length);
// Takes the pending exception from the context and logs it as prefix + display + stack.
void js_report_exception(JsPage *page, const char *prefix);
// Starts and ends a budgeted stretch of script (evaluation, dispatch, timer callback).
void js_budget_begin(JsPage *page, int64_t milliseconds);
void js_budget_end(JsPage *page);
// Promise reactions queued by whatever just ran on this page.
void js_run_pending_jobs(JsPage *page);
JSContext *js_tab_context(JsTab *tab);  // for tests: the current page's context

// js_web.c
// Installs the prelude's globals on a fresh page (no-op without a prelude) and keeps its
// hooks. Failures are reported to the console; the page still works without them.
void js_web_install(JsPage *page);
// JS_SetEvalObjectHook for a page's runtime: the text of a TrustedScript, undefined for any other object.
JSValue js_web_eval_object_hook(JSContext *context, JSValueConst object);
// Structured serialization (HTML 2.7). serialize: malloc'd bytes the caller frees, or NULL with
// the exception pending (DataCloneError for what cannot be cloned); transfer is JS_UNDEFINED or an
// array-like of ArrayBuffers, detached when serialization succeeds. deserialize: the value built in
// context's realm, or JS_EXCEPTION.
uint8_t *js_clone_serialize(JSContext *context, const CloneRealm *realm, JSValueConst value, JSValueConst transfer, size_t *length);
JSValue js_clone_deserialize(JSContext *context, const CloneRealm *realm, const uint8_t *bytes, size_t length);
void js_clone_realm_init(CloneRealm *realm, JSContext *context, Arena *arena);
void js_clone_realm_release(CloneRealm *realm, JSContext *context);
void js_clone_realm_add_prototype(CloneRealm *realm, JSContext *context, JSValueConst prototype);
// The realm of a page or worker context; NULL for a context that is neither (a frame gone).
CloneRealm *js_clone_realm_of(JSContext *context);
// Natives a worker's global scope shares with the page's (js_worker.c installs them).
JSValue js_native_structured_clone(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_platform_prototype(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);

JSValue js_native_module(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_random(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_crypto_digest(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_crypto_hmac(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_crypto_aes_gcm(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_crypto_p256(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_decode_utf8(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_atob(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_eval_script(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);

// js_seam.c, shared with the workers' console and module loader.
// Display form of a value in arena (console.log's): NULL when even toString threw.
char *js_display_string(JSContext *context, Arena *arena, JSValueConst value, size_t *length);
char *js_module_normalize(JSContext *context, const char *base, const char *specifier, void *opaque);
void js_set_import_meta_url(JSContext *context, JSModuleDef *module, const char *url);

// js_worker.c
// A worker context's realm (its runtime's opaque names the worker), NULL for any other context.
CloneRealm *js_worker_clone_realm(JSContext *context);
// A worker context's process, NULL for any other context.
JsProcess *js_worker_process(JSContext *context);
// The page's natives for Worker objects (installed by js_web_install).
JSValue js_native_worker_start(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_worker_post(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
JSValue js_native_worker_terminate(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
// A page or frame ends: every worker it started is told to stop and its handle lets go.
void js_workers_page_gone(JsPage *page);
// A network answer for realm (a worker's) on top's tab: 1 when a worker took it.
int js_worker_deliver_net(JsPage *top, uint32_t realm, uint32_t local, int status, const char *url, size_t url_length, const char *headers,
                          size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length, int last);
// Blocks until no worker thread of process is left (js_process_destroy).
void js_workers_process_wait(JsProcess *process);
// A request the core (not script) makes for a page: media files (#89). Returns the request id
// (answers come back through js_tab_net_done/net_chunk, where media_net_answer takes them), 0
// when it could not be queued. cancel: the platform stops it; its answer is dropped.
uint32_t js_page_queue_request(JsPage *page, const char *method, const char *url, size_t url_length, int credentials, int stream);
void js_page_cancel_request(JsPage *page, uint32_t id);
void js_web_tab_destroy(JsTab *tab);
void js_web_process_destroy(JsProcess *process);
// Mutation records for MutationObserver; callers check page->observer_count first (and
// capture old values before changing anything). Arrays hold node indexes.
void js_web_child_list(JsPage *page, uint32_t parent, const uint32_t *added, uint32_t added_count, const uint32_t *removed,
                       uint32_t removed_count, uint32_t previous, uint32_t next);
void js_web_attribute(JsPage *page, uint32_t target, const char *name, size_t name_length, const char *old_value, size_t old_length,
                      int had_old);
void js_web_character_data(JsPage *page, uint32_t target, const char *old_value, size_t old_length);
// A script-inserted <script> was connected: hooks.scriptInserted runs it (m10).
void js_web_script_inserted(JsPage *page, uint32_t node);
// "missing web API: <name>" when exception is a ReferenceError for an undefined name.
void js_web_note_missing_api(JsPage *page, JSValueConst exception);

// js_dom.c
void js_dom_register_classes(JSRuntime *runtime);
// Installs document, window, timers and the DOM prototypes on a fresh page context.
// Returns 0, or -1 when the context ran out of memory. Nothing is ever uninstalled: the
// values the page holds die with the page arena.
int js_dom_install(JsPage *page);
JSValue js_dom_wrap(JsPage *page, uint32_t node);
// Reflected attributes (a.href, script.async...) onto an interface prototype: tag NULL for the
// element prototype's own, else the ones the HTML standard gives that tag's interface.
void js_dom_install_reflected(JSContext *context, JSValueConst prototype, const char *tag, size_t tag_length);
// The node a wrapper stands for on this page, NODE_NONE for anything else (no exception).
uint32_t js_dom_node_of(JsPage *page, JSValueConst value);
// Dispatches an event of `type` at target along target, its ancestors, document, window.
// Returns 1 when a listener called preventDefault on a cancelable event.
int js_dom_dispatch(JsPage *page, uint32_t target, const char *type, int bubbles, int cancelable);
int js_dom_dispatch_key(JsPage *page, uint32_t target, const char *type, const char *key, int key_code, int char_code);
// js_web.c: node's layout box in page coordinates (x, y, width, height); 0 when it has none.
int js_page_node_box(JsPage *page, uint32_t node, float box[4]);
// Marks a script-made Event trusted (the browser's own: window messages, #87). -1: not an Event.
int js_dom_mark_trusted(JSValueConst value);
// Event handler content attributes: one (value NULL: removed) or every on* attribute in
// root's subtree, compiled into the element's (or for <body>, the window's) handler slot.
void js_dom_attribute_handler(JsPage *page, uint32_t node, const char *name, size_t name_length, const char *value, size_t value_length);
void js_dom_attribute_handlers(JsPage *page, uint32_t root);
// A script-made document in page's realm (js_seam.c); NULL when out of memory (document is
// destroyed then).
JsPage *js_document_page_create(JsPage *page, Document *document);
// The page whose wrappers carry this realm id: a top page, a frame or a script-made
// document of any of them.
JsPage *js_page_by_realm(JsTab *tab, uint32_t realm);
// Moves node (and its subtree) from source's document into target's, keeping every JS
// wrapper, listener and handler: the new node index in target, NODE_NONE on failure.
uint32_t js_dom_adopt(JsPage *target, JsPage *source, uint32_t node);
JsPage *js_dom_page_of_node(JsPage *page, JSValueConst value);
int js_dom_summary_activate(JsPage *page, uint32_t node);
// Runs due timers; returns ms until the next one is due, or -1 when none are pending.
int64_t js_dom_run_timers(JsPage *page);
// ms until this page's soonest timer is due (0: due now), -1 with none. Reads, runs nothing.
int64_t js_dom_next_timer(JsPage *page);
// Moves focus (NODE_NONE: none), firing 'change' at a text field that was edited since
// it got focus, then 'blur' and 'focus'. Bumps focus_generation.
void js_dom_focus(JsPage *page, uint32_t node);
// Submits form: with fire_event, a cancelable 'submit' first (requestSubmit, buttons,
// Enter); without, straight to the entry list (form.submit()). Returns 1 when a
// submission is now pending.
int js_dom_submit(JsPage *page, uint32_t form, uint32_t submitter, int fire_event);
// form.reset(): a cancelable 'reset' event, then the controls back to their defaults.
void js_dom_reset(JsPage *page, uint32_t form);
// js_seam.c: element.click() from script. The tap's click and activation (checkbox flip,
// change, submit, label -> control, <summary>), minus what only a real tap does: no focus
// change, no link navigation, and no microtask checkpoint inside the caller's script.
void js_dom_element_click(JsPage *page, uint32_t node);
// js_seam.c, frames. An <iframe> was inserted into page's document (attach: an about:blank
// frame now, a load request if it has src) or its src changed (a load request).
int js_dom_frame_attach(JsPage *page, uint32_t element);
void js_dom_frame_src_changed(JsPage *page, uint32_t element);
// The live frame of element, NULL for none (or when element left the document; the frame
// itself is torn down later, outside script).
JsPage *js_dom_frame_of(JsPage *page, uint32_t element);
// The page (top or frame) of the tab with that realm id, NULL when it is gone.
JsPage *js_page_by_realm(JsTab *tab, uint32_t realm);

#endif
