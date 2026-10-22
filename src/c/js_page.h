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

// One on<type> property that has been set on one target. The slot's listener stays
// registered for the page's life and calls whatever value the slot holds when it fires.
typedef struct HandlerSlot {
    uint32_t target;  // node index or TARGET_WINDOW
    uint32_t type;    // index into js_dom.c handler_types
    JSValue value;    // a function, or JS_NULL after `onx = null` / a non-function
} HandlerSlot;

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
    // structuredClone's intrinsics (js_web.c CLONE_*), taken before any page script runs;
    // JS_UNDEFINED when one could not be had (the clone then throws DataCloneError for it).
    JSValue clone_intrinsics[24];
    // Prototypes of the interfaces the prelude implements in JS (URL, Headers, Blob, Event...):
    // to the engine their instances are ordinary objects, and structuredClone must refuse
    // them as platform objects. Held for the realm's life; page arena array.
    JSValue *platform_prototypes;
    uint32_t platform_prototype_count;
    uint32_t platform_prototype_capacity;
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
} JsPage;

typedef struct NetRoute {
    uint32_t id;
    uint32_t realm;
} NetRoute;

typedef struct NetRequest {
    uint32_t id;
    uint8_t credentials;  // send cookies (same-origin, or credentials: 'include')
    // EventSource (#54): the answer goes back in pieces as they arrive (js_tab_net_chunk)
    // instead of once; cancel: not a request, the shell stops the stream with this id.
    uint8_t stream;
    uint8_t cancel;
    char *method;
    char *url;
    char *headers;        // "Name: value\n" lines
    char *body;
    uint32_t method_length;
    uint32_t url_length;
    uint32_t headers_length;
    uint32_t body_length;
} NetRequest;

#define JS_MODULE_LIMIT 16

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
};

struct JsTab {
    JsProcess *process;
    uint32_t id;  // error log entries name the tab by this (1, 2, ... per process)
    JsPage *page;
    char *console;
    size_t console_length;
    size_t console_capacity;
    int console_overflowed;
    uint32_t navigation_count;
    // Web globals: sessionStorage for this tab, what the shell says about the viewport
    // (CSS px: inner width, inner height, scroll x, scroll y) and its history length, and
    // the layout context of the frame being run (IntersectionObserver boxes).
    StorageArea session_storage;
    float viewport[4];
    // The next page's request times (wall clock ms: fetch start, first response byte, last
    // byte), set by the shell before js_tab_navigate; 0 when unknown (performance.timing).
    int64_t navigation_timing[3];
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
// The node a wrapper stands for on this page, NODE_NONE for anything else (no exception).
uint32_t js_dom_node_of(JsPage *page, JSValueConst value);
// Dispatches an event of `type` at target along target, its ancestors, document, window.
// Returns 1 when a listener called preventDefault on a cancelable event.
int js_dom_dispatch(JsPage *page, uint32_t target, const char *type, int bubbles, int cancelable);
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
void js_dom_frame_attach(JsPage *page, uint32_t element);
void js_dom_frame_src_changed(JsPage *page, uint32_t element);
// The live frame of element, NULL for none (or when element left the document; the frame
// itself is torn down later, outside script).
JsPage *js_dom_frame_of(JsPage *page, uint32_t element);
// The page (top or frame) of the tab with that realm id, NULL when it is gone.
JsPage *js_page_by_realm(JsTab *tab, uint32_t realm);

#endif
