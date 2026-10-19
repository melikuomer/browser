// <iframe> documents as realms in the page's runtime (milestone 8, G2 in
// reports/speedometer/gap-report.md): what the Speedometer runner does to its test frame,
// step by step, with the shell's part (fetch, parse, run scripts) done by the test.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "js_seam.h"
#include "js_test_util.h"
#include "style.h"

#define EXPECT(tab, source, expected, name) check(evaluates_to(tab, source, expected), name, NULL)

static JsTab *open(JsProcess *process, const char *html, const char *url)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, strlen(html)), url);
    return tab;
}

// The one frame load the page asked for since the last take; 0 when there is none.
static uint64_t take_frame_load(JsTab *tab, char *url, size_t url_capacity)
{
    JsPageRequests requests;
    js_tab_take_requests(tab, &requests);
    uint64_t frame = 0;
    url[0] = 0;
    if (requests.frame_navigation_count == 1) {
        frame = requests.frame_navigations[0].frame;
        snprintf(url, url_capacity, "%s", requests.frame_navigations[0].url);
    }
    js_page_requests_free(&requests);
    return frame;
}

static void load_frame(JsTab *tab, uint64_t frame, const char *html, const char *url, const char *script)
{
    js_tab_frame_navigate(tab, frame, html_parse(html, strlen(html)), url);
    if (script)
        js_tab_frame_run_script(tab, frame, script, strlen(script), "frame-script.js");
    js_tab_frame_dispatch_loaded(tab, frame);
}

static void test_runner_frame(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=host></div>", "https://example.com/Speedometer/index.html");
    // benchmark-runner.mjs _appendFrame: created, sized, inserted with no src.
    EXPECT(tab, "var f = document.createElement('iframe'); f.style.width = '800px'; f.style.height = '600px';"
                "document.body.insertBefore(f, document.body.firstChild);"
                "[f.contentDocument !== null, f.contentDocument.body !== null, f.contentWindow.document === f.contentDocument,"
                " f.contentWindow !== window, f.contentDocument !== document, f.contentWindow.location.href].join()",
           "true,true,true,true,true,about:blank", "iframe_about_blank_on_insert");
    char url[512];
    check(take_frame_load(tab, url, sizeof url) == 0, "no_load_without_src", NULL);
    // _prepareSuite: onload, then src (relative to the runner page).
    EXPECT(tab, "window.loads = 0; f.onload = function () { window.loads++; }; f.src = 'resources/todomvc/index.html'; f.src",
           "https://example.com/Speedometer/resources/todomvc/index.html", "src_resolved");
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    check(frame != 0 && strcmp(url, "https://example.com/Speedometer/resources/todomvc/index.html") == 0, "frame_load_requested", url);
    load_frame(tab, frame, "<title>todo</title><input class=new-todo><ul class=todo-list></ul>", url,
               "window.app = { added: 0 }; document.querySelector('.new-todo').addEventListener('keypress', function (e) {"
               " if (e.keyCode === 13) { var li = document.createElement('li'); li.textContent = this.value; document.querySelector('.todo-list').appendChild(li); app.added++; } });"
               "function ping() { return 'pong:' + document.title; }");
    EXPECT(tab, "[loads, f.contentWindow.app.added, f.contentDocument.title, f.contentWindow.ping(), f.contentDocument.defaultView === f.contentWindow,"
                " f.contentWindow.location.href, f.contentWindow.Event !== Event, f.contentWindow.innerWidth, f.contentWindow.innerHeight].join()",
           "1,0,todo,pong:todo,true,https://example.com/Speedometer/resources/todomvc/index.html,true,800,600", "frame_loaded_realm");
    // PageElement.setValue + enter("keypress") with the runner's own KeyboardEvent, and
    // dispatchMouseEvent's `new contentWindow.MouseEvent`.
    EXPECT(tab, "var input = f.contentDocument.querySelector('.new-todo'); var seen = [];"
                "input.addEventListener('mousedown', function (e) { seen.push(e.type + ':' + (e.target === input) + ':' + e.clientX); });"
                "for (var i = 0; i < 3; i++) { input.value = 'item ' + i; input.dispatchEvent(new KeyboardEvent('keypress', { bubbles: true, cancelable: true, keyCode: 13, key: 'Enter' })); }"
                "input.dispatchEvent(new f.contentWindow.MouseEvent('mousedown', { bubbles: true, clientX: 7 }));"
                "[f.contentWindow.app.added, f.contentDocument.querySelectorAll('li').length, f.contentDocument.querySelector('li').textContent, seen.join()].join()",
           "3,3,item 0,mousedown:true:7", "events_across_realms");
    // A node of one document is not a node of the other.
    check(throws_with(tab, "document.body.appendChild(f.contentDocument.createElement('p'))", "another document"), "cross_document_node_refused", NULL);
    // Timers and frame callbacks of the frame run through the tab.
    EXPECT(tab, "window.fromFrame = []; f.contentWindow.setTimeout(function () { fromFrame.push('timer'); }, 0);"
                "f.contentWindow.requestAnimationFrame(function () { fromFrame.push('raf'); }); 'queued'", "queued", "frame_timer_queued");
    js_tab_run_timers(tab);
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *scratch = arena_create(64 * 1024);
    JsPageRequests requests;
    js_tab_take_requests(tab, &requests);
    check(requests.wants_frame == 1, "frame_raf_asks_for_frame", NULL);
    js_page_requests_free(&requests);
    js_tab_run_frame(tab, &metrics, scratch, 412, 16.0);
    EXPECT(tab, "fromFrame.join()", "timer,raf", "frame_timers_and_raf_run");
    // measureAsync: the frame's body laid out at the iframe's width.
    js_tab_set_layout(tab, &metrics, 412);
    EXPECT(tab, "var r = f.contentDocument.body.getBoundingClientRect(); [r.width > 412, r.height > 0].join()", "true,true", "frame_layout_at_iframe_width");
    // The next suite: a new load replaces the document; the old one's objects are dead.
    EXPECT(tab, "window.oldDocument = f.contentDocument; window.oldWindow = f.contentWindow; f.src = 'resources/next.html'; 'set'", "set", "second_src");
    frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<p id=next>next</p>", url, NULL);
    EXPECT(tab, "[loads, f.contentDocument.getElementById('next').textContent, f.contentDocument !== oldDocument].join()", "2,next,true", "frame_replaced");
    check(throws_with(tab, "oldDocument.querySelector('p')", "gone"), "old_frame_document_gone", NULL);
    // Removed: no document, and the frame ends at the next tab-level call.
    EXPECT(tab, "f.remove(); [f.contentDocument, f.contentWindow].join()", ",", "removed_frame_has_no_document");
    js_tab_run_timers(tab);
    check(take_frame_load(tab, url, sizeof url) == 0, "removed_frame_no_requests", NULL);
    arena_destroy(scratch);
    js_tab_destroy(tab);
}

// 210 frame loads (21 suites x 10 iterations) must not grow the page without bound: the
// old frames' JS heaps go back to the page arena's free lists.
static void test_frame_churn(JsProcess *process)
{
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); 'ok'", "ok");
    char url[256];
    size_t reserved_after_10 = 0;
    for (int load = 0; load < 60; load++) {
        evaluates_to(tab, "f.src = 'w' + Math.random() + '.html'; 'ok'", "ok");
        uint64_t frame = take_frame_load(tab, url, sizeof url);
        load_frame(tab, frame, "<ul></ul>", url,
                   "var big = []; for (var i = 0; i < 2000; i++) big.push({ index: i, text: 'item ' + i });"
                   "for (var j = 0; j < 200; j++) document.querySelector('ul').appendChild(document.createElement('li'));");
        if (load == 9)
            reserved_after_10 = js_tab_document(tab)->arena->reserved_bytes;
    }
    size_t reserved_after_60 = js_tab_document(tab)->arena->reserved_bytes;
    char detail[128];
    snprintf(detail, sizeof detail, "page arena %zu after 10 loads, %zu after 60", reserved_after_10, reserved_after_60);
    check(reserved_after_60 <= reserved_after_10 + reserved_after_10 / 4, "frame_churn_bounded", detail);
    printf("frame churn: %s\n", detail);
    js_tab_destroy(tab);
}

// Workloads like TodoMVC-WebComponents are module scripts inside the runner's frame: the
// module graph belongs to the frame's realm and resolves against the frame's URL.
static char *frame_module_fetch(void *opaque, const char *url, size_t *length)
{
    (void)opaque;
    if (strcmp(url, "https://example.com/w/dep.mjs") != 0)
        return NULL;
    static const char source[] = "export const dep = 'dep in frame';";
    char *copy = malloc(sizeof source);
    memcpy(copy, source, sizeof source);
    *length = sizeof source - 1;
    return copy;
}

static void test_frame_module(JsProcess *process)
{
    js_process_set_module_fetch(process, frame_module_fetch, NULL);
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'w/index.html'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    static const char html[] = "<p>frame</p>";
    js_tab_frame_navigate(tab, frame, html_parse(html, sizeof html - 1), url);
    static const char module[] = "import { dep } from './dep.mjs'; window.result = [dep, import.meta.url, window.parent !== window, top === parent, frameElement.tagName].join();";
    int threw = js_tab_frame_run_module(tab, frame, module, sizeof module - 1, "https://example.com/w/index.html#inline-module-1");
    js_tab_frame_dispatch_loaded(tab, frame);
    check(!threw, "frame_module_ran", NULL);
    EXPECT(tab, "f.contentWindow.result + ' ' + typeof window.result",
           "dep in frame,https://example.com/w/index.html#inline-module-1,true,true,IFRAME undefined", "frame_module_imports_in_frame_realm");
    js_tab_destroy(tab);
    js_process_set_module_fetch(process, NULL, NULL);
}

static uint32_t get_u32(const char *bytes)
{
    const unsigned char *unsigned_bytes = (const unsigned char *)bytes;
    return (uint32_t)unsigned_bytes[0] | (uint32_t)unsigned_bytes[1] << 8 | (uint32_t)unsigned_bytes[2] << 16 | (uint32_t)unsigned_bytes[3] << 24;
}

// fetch() inside a frame (Perf-Dashboard loads its JSON from its frame): the request reaches
// the shell with the frame's URL as base, and the answer goes back to the frame's realm.
// A frame is styled before its load event, as a browser renders a document before telling
// the parent it loaded: the Speedometer runner starts timing right after that event, and
// the first step used to pay for styling the whole workload page.
static void test_frame_styled_before_load(JsProcess *process)
{
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'w.html'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    static const char html[] = "<style>li { color: red }</style><ul><li>a</li><li>b</li></ul>";
    js_tab_frame_navigate(tab, frame, html_parse(html, sizeof html - 1), url);
    Document *document = js_tab_frame_document(tab, frame);
    uint32_t before = document ? style_last_restyled(document) : 99;
    js_tab_frame_dispatch_loaded(tab, frame);
    uint32_t after = document ? style_last_restyled(document) : 0;
    char detail[64];
    snprintf(detail, sizeof detail, "%u elements styled before load, %u after", before, after);
    check(document && before == 0 && after >= 5, "frame_styled_before_load_event", detail);
    js_tab_destroy(tab);
}

static void test_frame_fetch(JsProcess *process)
{
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'dash/v3/index.html'; window.parentFetch = 'none'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<p>dash</p>", url,
               "window.got = 'pending'; fetch('../data/manifest.json').then(function (r) { return r.text(); }).then(function (t) { window.got = t; });");
    size_t length = 0;
    char *packed = js_tab_take_net_requests(tab, &length);
    int one = packed && get_u32(packed) == 1;
    uint32_t id = one ? get_u32(packed + 4) : 0;
    char seen_url[256] = "";
    if (one) {
        size_t at = 12;
        uint32_t method_length = get_u32(packed + at);
        at += 4 + method_length;
        uint32_t url_length = get_u32(packed + at);
        snprintf(seen_url, sizeof seen_url, "%.*s", (int)url_length, packed + at + 4);
    }
    free(packed);
    check(one && strcmp(seen_url, "https://example.com/dash/data/manifest.json") == 0, "frame_fetch_reaches_shell", seen_url);
    static const char body[] = "{\"manifest\":1}";
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 200, seen_url, strlen(seen_url), "content-type: application/json\n", 31, body,
                    sizeof body - 1, NULL, 0);
    EXPECT(tab, "f.contentWindow.got + ' ' + window.parentFetch", "{\"manifest\":1} none", "frame_fetch_answered_in_frame");
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    JsProcess *process = js_test_process_with_prelude(fixtures);
    test_runner_frame(process);
    test_frame_churn(process);
    test_frame_module(process);
    test_frame_fetch(process);
    test_frame_styled_before_load(process);
    js_process_destroy(process);
    return check_summary("js_frames");
}
