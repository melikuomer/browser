// Dedicated workers (#83) through the JS layer alone (no browser core, no network): blob:
// workers, messages both ways through structured serialization, transfer, terminate and
// close, errors at the worker's global and then at the Worker object, timers and console in
// the worker, what its global scope is and is not, the per-tab limit, and that a page's end
// takes its workers' threads with it. Network-backed cases (http(s) and data: scripts,
// importScripts, fetch and sync XHR in a worker, module imports) are in test_browser.c, which
// has the core and a loopback server.
//
// The JS layer's shell is played here: the process's wake callback signals a condvar, and
// run_until() polls the tab's workers and timers until a condition holds.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static const char *fixtures;
static pthread_mutex_t wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake_signal = PTHREAD_COND_INITIALIZER;
static int wakes;

static void test_wake(void *opaque)
{
    (void)opaque;
    pthread_mutex_lock(&wake_lock);
    wakes++;
    pthread_cond_signal(&wake_signal);
    pthread_mutex_unlock(&wake_lock);
}

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int is_true(JsTab *tab, const char *condition)
{
    JsResult result = js_tab_evaluate(tab, condition, strlen(condition), "<condition>");
    int yes = !result.is_exception && strcmp(result.text, "true") == 0;
    js_result_free(&result);
    return yes;
}

// The shell's loop: what the workers posted, due timers, then the condition; waits for a wake
// (or 20 ms) between turns. 1 when condition held before timeout_ms.
static int run_until(JsTab *tab, const char *condition, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        js_tab_poll_workers(tab);
        js_tab_run_timers(tab);
        if (is_true(tab, condition))
            return 1;
        if (now_ms() >= deadline)
            return 0;
        pthread_mutex_lock(&wake_lock);
        if (wakes == 0) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 20 * 1000000L;
            if (until.tv_nsec >= 1000000000L) {
                until.tv_sec++;
                until.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&wake_signal, &wake_lock, &until);
        }
        wakes = 0;
        pthread_mutex_unlock(&wake_lock);
    }
}

// The live worker threads of the process (js_page.h), read under its lock.
static int live_threads(JsProcess *process)
{
    pthread_mutex_lock(&process->worker_lock);
    int live = process->workers_live;
    pthread_mutex_unlock(&process->worker_lock);
    return live;
}

static int threads_drain(JsProcess *process, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    while (live_threads(process) > 0 && now_ms() < deadline) {
        struct timespec pause = {0, 5 * 1000000L};
        nanosleep(&pause, NULL);
    }
    return live_threads(process) == 0;
}

// Evaluates source for its effects; a throw is printed, the result dropped.
static void run_script(JsTab *tab, const char *source)
{
    int threw;
    char *text = evaluate(tab, source, &threw);
    if (threw)
        printf("  (threw: %s)\n", text ? text : "?");
    free(text);
}

static JsTab *open_page(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<!doctype html><title>w</title><body>", 37), "https://example.com/page.html");
    return tab;
}

// Evaluates setup, then runs until condition; the check passes when condition held.
static void expect_eventually(JsTab *tab, const char *setup, const char *condition, const char *name)
{
    int threw;
    char *text = evaluate(tab, setup, &threw);
    if (threw)
        printf("  (setup of %s threw: %s)\n", name, text ? text : "?");
    free(text);
    int held = !threw && run_until(tab, condition, 5000);
    if (!held) {
        char *console = take_console(tab);
        printf("  (%s: condition %s not met; console: %s)\n", name, condition, console);
        free(console);
    }
    check(held, name, condition);
}

// A worker from source text: a blob: URL of the page's own registry.
#define WORKER(source) "new Worker(URL.createObjectURL(new Blob([" source "])))"

static void test_messages(JsProcess *process)
{
    JsTab *tab = open_page(process);
    check(evaluates_to(tab, "typeof Worker + ',' + ('SharedWorker' in window) + ',' + (typeof SharedArrayBuffer)", "function,false,undefined"),
          "worker_interface_without_shared_ones", NULL);
    expect_eventually(tab,
                      "var got = null; var w = " WORKER("'onmessage = function (e) { postMessage(e.data * 2); };'") ";"
                      " w.onmessage = function (e) { got = e.data; }; w.postMessage(21);",
                      "got === 42", "message_round_trip");
    expect_eventually(tab,
                      "var echoed = null; var e2 = " WORKER("'onmessage = function (e) { postMessage(e.data); };'") ";"
                      " e2.onmessage = function (e) { echoed = e.data; };"
                      " var sent = { n: 1, list: [1, 'two', null], when: new Date(5), map: new Map([['k', { v: 2 }]]), set: new Set([3]),"
                      "   bytes: new Uint8Array([7, 8]), re: /x+/g, big: 12345678901234567890n, error: new TypeError('bad') };"
                      " sent.self = sent; e2.postMessage(sent);",
                      "echoed !== null && echoed !== sent && echoed.self === echoed && echoed.list[1] === 'two' && echoed.when.getTime() === 5"
                      " && echoed.map.get('k').v === 2 && echoed.set.has(3) && echoed.bytes.join() === '7,8' && echoed.re.flags === 'g'"
                      " && echoed.big === 12345678901234567890n && echoed.error instanceof TypeError && echoed.error.message === 'bad'",
                      "structured_values_cross_and_come_back");
    check(throws_with(tab, "e2.postMessage(function () {})", "DataCloneError"), "post_uncloneable_throws_data_clone_error", NULL);
    expect_eventually(tab,
                      "var sizes = null; var t = " WORKER("'onmessage = function (e) { postMessage(e.data.byteLength); };'") ";"
                      " t.onmessage = function (e) { sizes = e.data; }; var buffer = new ArrayBuffer(16); t.postMessage(buffer, [buffer]);"
                      " var detached = buffer.byteLength;",
                      "sizes === 16 && detached === 0", "transfer_detaches_and_delivers");
    check(throws_with(tab, "var b2 = new ArrayBuffer(1); t.postMessage(b2, [b2, b2])", "DataCloneError"), "transfer_twice_is_data_clone_error", NULL);
    expect_eventually(tab,
                      "var order = []; var o = " WORKER("'onmessage = function (e) { postMessage(e.data); };'") ";"
                      " o.onmessage = function (e) { order.push(e.data); }; for (var i = 0; i < 50; i++) o.postMessage(i);",
                      "order.length === 50 && order.every(function (v, i) { return v === i; })", "messages_keep_their_order");
    expect_eventually(tab,
                      "var early = null; var x = " WORKER("'postMessage(\"from start\");'") "; x.addEventListener('message', function (e) { early = e.data; });",
                      "early === 'from start'", "message_posted_while_starting");
    js_tab_destroy(tab);
}

static void test_scope(JsProcess *process)
{
    JsTab *tab = open_page(process);
    expect_eventually(tab,
                      "var scope = null; var s = new Worker(URL.createObjectURL(new Blob(["
                      "'postMessage([String(self), self === globalThis, self instanceof DedicatedWorkerGlobalScope, self instanceof WorkerGlobalScope,"
                      " self instanceof EventTarget, typeof importScripts, \"SharedWorker\" in self, typeof SharedArrayBuffer, typeof document,"
                      " typeof window, location.protocol, typeof navigator.userAgent, navigator.hardwareConcurrency, name,"
                      " typeof fetch, typeof XMLHttpRequest, typeof ReadableStream, typeof TextEncoder, typeof URL, typeof crypto.randomUUID(),"
                      " typeof performance.now(), typeof structuredClone, typeof setTimeout, typeof queueMicrotask, typeof atob,"
                      " typeof MessageChannel, typeof Blob, typeof AbortController, typeof EventSource].join())'"
                      "])), { name: 'scoped' }); s.onmessage = function (e) { scope = e.data; };",
                      "scope === '[object DedicatedWorkerGlobalScope],true,true,true,true,function,false,undefined,undefined,undefined,blob:,"
                      "string,8,scoped,function,function,function,function,function,string,number,function,function,function,function,function,"
                      "function,function,function'",
                      "global_scope_shape");
    expect_eventually(tab,
                      "var workerOrigin = null; var lo = " WORKER("'postMessage([location.origin, self.origin, location.href.slice(0, 25)].join(\" \"))'") ";"
                      " lo.onmessage = function (e) { workerOrigin = e.data; };",
                      "workerOrigin === 'https://example.com https://example.com blob:https://example.com/'", "blob_worker_location_has_page_origin");
    expect_eventually(tab,
                      "var decoded = null; var dc = " WORKER("'var e; try { atob(\\\"a\\\"); } catch (x) { e = x.name; } postMessage([atob(\\\"SGk=\\\"), atob(\\\"/w\\\").charCodeAt(0), e].join())'") ";"
                      " dc.onmessage = function (e) { decoded = e.data; };",
                      "decoded === 'Hi,255,InvalidCharacterError'", "atob_in_worker");
    expect_eventually(tab,
                      "var timed = null; var tm = " WORKER("'var seen = []; setTimeout(function () { seen.push(\"b\"); }, 20);"
                      " setTimeout(function () { seen.push(\"a\"); }, 0); var n = 0; var i = setInterval(function () { if (++n === 3)"
                      " { clearInterval(i); postMessage(seen.join() + \":\" + n); } }, 25);'") ";"
                      " tm.onmessage = function (e) { timed = e.data; };",
                      "timed === 'a,b:3'", "timers_in_worker");
    expect_eventually(tab,
                      "var micro = null; var mq = " WORKER("'var log = []; queueMicrotask(function () { log.push(1); });"
                      " Promise.resolve().then(function () { log.push(2); }); setTimeout(function () { postMessage(log.join()); }, 0);'") ";"
                      " mq.onmessage = function (e) { micro = e.data; };",
                      "micro === '1,2'", "microtasks_in_worker");
    expect_eventually(tab,
                      "var cloned = null; var sc = " WORKER("'var a = { x: [1] }; a.a = a; var b = structuredClone(a); postMessage(b.a === b && b !== a && b.x[0] === 1)'") ";"
                      " sc.onmessage = function (e) { cloned = e.data; };",
                      "cloned === true", "structured_clone_inside_worker");
    js_tab_destroy(tab);
}

static void test_errors(JsProcess *process)
{
    JsTab *tab = open_page(process);
    expect_eventually(tab,
                      "var failure = null; var f = " WORKER("'\\n\\nfunction boom() { throw new RangeError(\"nope\"); }\\nboom();'") ";"
                      " f.onerror = function (e) { failure = [e instanceof ErrorEvent, e.message.indexOf('nope') >= 0, e.filename.slice(0, 5),"
                      " e.lineno, e.colno > 0].join(); e.preventDefault(); };",
                      "failure === 'true,true,blob:,3,true'", "uncaught_error_reaches_worker_object");
    char *console = take_console(tab);
    check(strstr(console, "Uncaught") == NULL, "cancelled_worker_error_not_reported", console);
    free(console);
    expect_eventually(tab,
                      "var handledInside = null; var h = " WORKER("'self.onerror = function (message, file, line) { postMessage(\"inside:\" + line); return true; };"
                      " throw new Error(\"caught by onerror\");'") ";"
                      " h.onerror = function () { handledInside = 'reached page'; }; h.onmessage = function (e) { handledInside = e.data; };",
                      "handledInside === 'inside:1'", "worker_onerror_returning_true_cancels");
    expect_eventually(tab,
                      "var reported = false; var r = " WORKER("'throw new Error(\"nobody catches\")'") "; r.onerror = function () { reported = true; };",
                      "reported === true", "uncancelled_error_event_fired");
    run_until(tab, "false", 100);
    console = take_console(tab);
    check(strstr(console, "Uncaught Error: nobody catches (in worker)\n    at blob:") != NULL, "uncancelled_worker_error_on_page_console", console);
    free(console);
    expect_eventually(tab,
                      "var listenerError = null; var le = " WORKER("'addEventListener(\"error\", function (e) { postMessage(\"saw \" + e.error.message); });"
                      " onmessage = function () { throw new Error(\"in handler\"); };'") ";"
                      " le.onmessage = function (e) { listenerError = e.data; }; le.onerror = function (e) { e.preventDefault(); }; le.postMessage(1);",
                      "listenerError === 'saw in handler'", "error_in_message_handler_fires_error_at_global");
    expect_eventually(tab,
                      "var logged = false; var lg = " WORKER("'console.log(\"worker says\", { a: 1 }); console.error(\"worker error line\"); postMessage(1);'") ";"
                      " lg.onmessage = function () { logged = true; };",
                      "logged === true", "worker_console_runs");
    console = take_console(tab);
    check(strstr(console, "worker says {\"a\":1}\n") != NULL && strstr(console, "worker error line\n") != NULL, "worker_console_reaches_page_console",
          console);
    free(console);
    expect_eventually(tab,
                      "var revoked = null; var u = URL.createObjectURL(new Blob(['postMessage(1)'])); URL.revokeObjectURL(u); var rv = new Worker(u);"
                      " rv.onerror = function (e) { revoked = e.constructor.name; };",
                      "revoked === 'Event'", "revoked_blob_url_fires_error_event");
    expect_eventually(tab,
                      "var crossOrigin = null; var co = new Worker('https://elsewhere.example/w.js'); co.onerror = function (e) { crossOrigin = e.type; };",
                      "crossOrigin === 'error'", "cross_origin_script_fires_error_event");
    check(throws_with(tab, "new Worker('https://test:test')", "SyntaxError"), "unparsable_url_throws_syntax_error", NULL);
    check(throws_with(tab, "new Worker('x.js', { type: 'shared' })", "TypeError"), "bad_type_throws_type_error", NULL);
    // A script that does not parse never started: a plain Event, and the console says why.
    expect_eventually(tab,
                      "var syntax = null; var sy = " WORKER("'this is not javascript'") "; sy.onerror = function (e) { syntax = e.constructor.name; };",
                      "syntax === 'Event'", "parse_error_is_a_plain_error_event");
    console = take_console(tab);
    check(strstr(console, "did not load: SyntaxError") != NULL, "parse_error_said_on_console", console);
    free(console);
    expect_eventually(tab,
                      "var runtime = null; var ru = " WORKER("'JSON.parse(\"{\")'") "; ru.onerror = function (e) { runtime = e.constructor.name; e.preventDefault(); };",
                      "runtime === 'ErrorEvent'", "runtime_syntax_error_is_an_error_event");
    js_tab_destroy(tab);
}

static void test_lifetimes(JsProcess *process)
{
    JsTab *tab = open_page(process);
    // terminate(): no more events, and the thread goes even from an endless loop.
    expect_eventually(tab,
                      "var after = 0; var spin = " WORKER("'postMessage(\"started\"); while (true) {}'") ";"
                      " spin.onmessage = function () { after++; spin.terminate(); spin.postMessage(1); };",
                      "after === 1", "terminate_from_message_handler");
    check(threads_drain(process, 3000), "terminate_stops_a_busy_loop", NULL);
    expect_eventually(tab,
                      "var closed = []; var cl = " WORKER("'onmessage = function (e) { postMessage(\"before \" + e.data); close(); postMessage(\"same task\"); };"
                      " setInterval(function () { postMessage(\"timer\"); }, 5);'") ";"
                      " cl.onmessage = function (e) { if (e.data !== 'timer') closed.push(e.data); }; cl.postMessage(1); cl.postMessage(2);",
                      "closed.join() === 'before 1,same task'", "close_ends_after_current_task");
    run_until(tab, "false", 100);
    check(evaluates_to(tab, "closed.join()", "before 1,same task"), "close_drops_queued_messages", NULL);
    check(threads_drain(process, 3000), "closed_worker_thread_ends", NULL);
    // A navigation takes the page's workers: their threads end without the page waiting.
    run_script(tab, "for (var k = 0; k < 4; k++) " WORKER("'setInterval(function () {}, 10)'") ";");
    run_until(tab, "false", 100);
    check(live_threads(process) == 4, "four_workers_running", NULL);
    js_tab_navigate(tab, html_parse("<p>next", 7), "https://example.com/next");
    check(threads_drain(process, 3000), "navigation_ends_the_pages_workers", NULL);
    // The per-tab limit: the 17th worker never starts, fires error, and the console says why.
    run_script(tab, "var made = []; for (var m = 0; m < 17; m++) made.push(" WORKER("'setInterval(function () {}, 50)'") ");"
                  " var refused = null; made[16].onerror = function (e) { refused = e.type; };");
    check(run_until(tab, "refused === 'error'", 3000), "seventeenth_worker_fires_error", NULL);
    char *console = take_console(tab);
    check(strstr(console, "Worker not started: this tab already runs 16 workers") != NULL, "limit_said_on_console", console);
    free(console);
    check(live_threads(process) == 16, "sixteen_running_at_the_limit", NULL);
    run_script(tab, "made[0].terminate(); var again = null; var after17 = " WORKER("'postMessage(\"room again\")'") ";"
                  " after17.onmessage = function (e) { again = e.data; };");
    check(run_until(tab, "again === 'room again'", 3000), "terminate_frees_a_place", NULL);
    js_tab_destroy(tab);
    check(threads_drain(process, 3000), "tab_close_ends_every_worker", NULL);
    // A message that arrives after its page is gone goes nowhere (no crash, no wake needed).
    JsTab *late = open_page(process);
    run_script(late, "var lateWorker = " WORKER("'setTimeout(function () { postMessage(\"too late\"); }, 30)'") ";");
    js_tab_destroy(late);
    check(threads_drain(process, 3000), "worker_posting_after_page_end_ends", NULL);
}

// Nested workers: a worker's own `new Worker`, its child's messages and errors handled on the
// parent's thread, the child gone with its parent.
static void test_nested(JsProcess *process)
{
    JsTab *tab = open_page(process);
    expect_eventually(tab,
                      "var nested = null; var parent = " WORKER("'var child = new Worker(URL.createObjectURL(new Blob([\"onmessage = function (e) {"
                      " postMessage(\\\\\\\"child got \\\\\\\" + e.data); };\"]))); child.onmessage = function (e) { postMessage(e.data + \" via parent\"); };"
                      " child.postMessage(\"x\");'") "; parent.onmessage = function (e) { nested = e.data; };",
                      "nested === 'child got x via parent'", "nested_worker_round_trip");
    expect_eventually(tab,
                      "var exposed = null; var ex = " WORKER("'postMessage([\"Worker\" in self, typeof Worker].join())'") "; ex.onmessage = function (e) { exposed = e.data; };",
                      "exposed === 'true,function'", "worker_interface_in_workers");
    // An error the child's Worker object leaves alone goes to the parent's global, then up.
    expect_eventually(tab,
                      "var upward = null; var up = " WORKER("'var c = new Worker(URL.createObjectURL(new Blob([\"throw new Error(\\\\\\\"deep\\\\\\\")\"])));"
                      " c.onerror = function (e) { postMessage(\"parent saw \" + e.message); };'") ";"
                      " var parts = []; up.onmessage = function (e) { parts.push(e.data); }; up.onerror = function (e) { parts.push('page saw ' + e.message); e.preventDefault(); };",
                      "parts.length === 2 && parts[0] === 'parent saw Uncaught Error: deep' && parts[1] === 'page saw Uncaught Error: deep'",
                      "nested_error_goes_up_when_not_cancelled");
    expect_eventually(tab,
                      "var kept = null; var k = " WORKER("'var c = new Worker(URL.createObjectURL(new Blob([\"throw new Error(\\\\\\\"kept\\\\\\\")\"])));"
                      " c.onerror = function (e) { e.preventDefault(); postMessage(\"cancelled\"); };'") ";"
                      " k.onmessage = function (e) { kept = e.data; }; k.onerror = function () { kept = 'reached page'; };",
                      "kept === 'cancelled'", "nested_error_cancelled_in_parent");
    run_until(tab, "false", 200);
    check(evaluates_to(tab, "kept", "cancelled"), "cancelled_nested_error_stays_in_parent", NULL);
    // Ending the parent ends its children's threads.
    run_script(tab, "[parent, ex, up, k].forEach(function (w) { w.terminate(); });");
    check(threads_drain(process, 3000), "earlier_workers_gone", NULL);
    run_script(tab, "var chain = " WORKER("'var c = new Worker(URL.createObjectURL(new Blob([\"setInterval(function () {}, 10); postMessage(1);\"])));"
                    " c.onmessage = function () { postMessage(\"child up\"); };'") "; var chainUp = false; chain.onmessage = function () { chainUp = true; };");
    check(run_until(tab, "chainUp === true", 5000), "chain_running", NULL);
    check(live_threads(process) >= 2, "parent_and_child_threads", NULL);
    run_script(tab, "chain.terminate();");
    check(threads_drain(process, 3000), "terminating_parent_ends_child", NULL);
    js_tab_destroy(tab);
}

// The page-side test (test_web_globals.c) has the page swap its timers out; a worker script
// can do the same to its own scope, and the scope's internal tasks (port delivery, timeout
// signals, an XHR that fails, a nested worker that cannot start) must not go through them.
static void test_internal_tasks_ignore_worker_timers(JsProcess *process)
{
    JsTab *tab = open_page(process);
    run_script(tab, "var internal = []; var it = " WORKER("'self.setTimeout = function () { return 0; }; self.clearTimeout = function () {};"
                    " var channel = new MessageChannel(); channel.port1.onmessage = function (e) { postMessage(\"port:\" + e.data); };"
                    " channel.port2.postMessage(\"a\");"
                    " AbortSignal.timeout(0).onabort = function () { postMessage(\"signal-timeout\"); };"
                    " var request = new XMLHttpRequest(); request.open(\"GET\", \"ftp://example.com/x\");"
                    " request.onerror = function () { postMessage(\"xhr-error\"); }; request.send();"
                    " var refused = new Worker(\"https://elsewhere.example/w.js\"); refused.onerror = function () { postMessage(\"worker-error\"); };'") ";"
                    " it.onmessage = function (e) { internal.push(e.data); };"
                    " it.onerror = function (e) { internal.push('threw: ' + e.message); };");
    static const char *const wanted[] = {"port:a", "signal-timeout", "xhr-error", "worker-error"};
    static const char *const names[] = {"worker_message_port_without_worker_timers", "worker_signal_timeout_without_worker_timers",
                                        "worker_xhr_failure_without_worker_timers", "worker_start_failure_without_worker_timers"};
    for (size_t i = 0; i < sizeof wanted / sizeof wanted[0]; i++) {
        char condition[128];
        snprintf(condition, sizeof condition, "internal.indexOf('%s') >= 0", wanted[i]);
        int held = run_until(tab, condition, 3000);
        if (!held) {
            int threw;
            char *seen = evaluate(tab, "internal.join(' | ')", &threw);
            printf("  (%s: seen %s)\n", names[i], seen ? seen : "?");
            free(seen);
        }
        check(held, names[i], condition);
    }
    run_script(tab, "it.terminate();");
    check(threads_drain(process, 3000), "timer_swapping_worker_gone", NULL);
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    JsProcess *process = js_test_process_with_prelude(fixtures);
    js_process_set_wake(process, test_wake, NULL);
    test_messages(process);
    test_scope(process);
    test_errors(process);
    test_lifetimes(process);
    test_nested(process);
    test_internal_tasks_ignore_worker_timers(process);
    js_process_destroy(process);
    return check_summary("js_workers");
}
