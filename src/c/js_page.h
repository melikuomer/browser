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

#include "dom.h"
#include "form.h"
#include "js_seam.h"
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

typedef struct JsPage {
    JsTab *tab;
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
    JSValue document_prototype;
    JSValue token_list_prototype;
    JSValue style_prototype;
    JSValue event_prototype;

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
} JsPage;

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
};

struct JsTab {
    JsProcess *process;
    JsPage *page;
    char *console;
    size_t console_length;
    size_t console_capacity;
    int console_overflowed;
    uint32_t navigation_count;
};

// js_seam.c
int64_t js_monotonic_ms(void);
int64_t js_process_now(JsProcess *process);
void js_console_append(JsTab *tab, const char *bytes, size_t length);
// Takes the pending exception from the context and logs it as prefix + display + stack.
void js_report_exception(JsPage *page, const char *prefix);
// Starts and ends a budgeted stretch of script (evaluation, dispatch, timer callback).
void js_budget_begin(JsPage *page, int64_t milliseconds);
void js_budget_end(JsPage *page);
// Promise reactions queued by whatever just ran on this page.
void js_run_pending_jobs(JsPage *page);
JSContext *js_tab_context(JsTab *tab);  // for tests: the current page's context

// js_dom.c
void js_dom_register_classes(JSRuntime *runtime);
// Installs document, window, timers and the DOM prototypes on a fresh page context.
// Returns 0, or -1 when the context ran out of memory. Nothing is ever uninstalled: the
// values the page holds die with the page arena.
int js_dom_install(JsPage *page);
JSValue js_dom_wrap(JsPage *page, uint32_t node);
// Dispatches an event of `type` at target along target, its ancestors, document, window.
// Returns 1 when a listener called preventDefault on a cancelable event.
int js_dom_dispatch(JsPage *page, uint32_t target, const char *type, int bubbles, int cancelable);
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

#endif
