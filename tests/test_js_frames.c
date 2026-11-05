// <iframe> documents as realms in the page's runtime (milestone 8, G2 in
// reports/speedometer/gap-report.md): what the Speedometer runner does to its test frame,
// step by step, with the shell's part (fetch, parse, run scripts) done by the test.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "js_page.h"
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
    // A node of the frame's document inserted here is adopted (m10; it used to be refused).
    EXPECT(tab, "var fp = f.contentDocument.createElement('p'); fp.expando = 1; document.body.appendChild(fp);"
                "[fp.ownerDocument === document, fp.expando, document.body.lastChild === fp].join()", "true,1,true", "cross_document_node_adopted");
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

// Bug #53 in a frame's realm: a cycle (c -> d -> e -> c) where d also imports a module that
// cannot be fetched, entered twice (a first, then e). The second entry used to walk into the
// module the first failure had freed.
static char *cycle_module_fetch(void *opaque, const char *url, size_t *length)
{
    (void)opaque;
    static const struct {
        const char *name;
        const char *source;
    } modules[] = {
        {"/w/a.mjs", "import { c } from './c.mjs';"},
        {"/w/c.mjs", "import { d } from './d.mjs'; export const c = 'c';"},
        {"/w/d.mjs", "import { e } from './e.mjs'; import './missing.mjs'; export const d = 'd';"},
        {"/w/e.mjs", "import { c } from './c.mjs'; export const e = 'e';"},
    };
    for (size_t index = 0; index < sizeof modules / sizeof modules[0]; index++) {
        size_t url_length = strlen(url);
        size_t name_length = strlen(modules[index].name);
        if (url_length >= name_length && strcmp(url + url_length - name_length, modules[index].name) == 0) {
            *length = strlen(modules[index].source);
            char *copy = malloc(*length + 1);
            memcpy(copy, modules[index].source, *length + 1);
            return copy;
        }
    }
    return NULL;
}

static void test_frame_module_cycle_failed_import(JsProcess *process)
{
    js_process_set_module_fetch(process, cycle_module_fetch, NULL);
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'w/index.html'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    static const char html[] = "<p>frame</p>";
    js_tab_frame_navigate(tab, frame, html_parse(html, sizeof html - 1), url);
    static const char first[] = "import './a.mjs';";
    static const char second[] = "import './e.mjs';";
    int first_threw = js_tab_frame_run_module(tab, frame, first, sizeof first - 1, "https://example.com/w/index.html#inline-module-1");
    int second_threw = js_tab_frame_run_module(tab, frame, second, sizeof second - 1, "https://example.com/w/index.html#inline-module-2");
    js_tab_frame_dispatch_loaded(tab, frame);
    check(first_threw && second_threw, "frame_module_cycle_failed_import_both_fail_no_crash", NULL);
    EXPECT(tab, "'alive'", "alive", "frame_module_cycle_failed_import_tab_alive");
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

// m8.3 (owner: "after Start Test the screen stays blank except a grey bar"): the runner's
// test frame is painted inside the parent page, where the iframe's box is (absolute, centred
// with translate(-50%, -50%)), clipped to it, over the iframe's own background. Links and
// images inside the frame are not carried over (taps and bitmaps are the top page's).
typedef struct PaintedItem {
    uint32_t kind;
    float x, y, width, height;
    uint32_t color;
    char text[64];
} PaintedItem;

static uint32_t painted_items(const char *list, size_t length, PaintedItem *items, uint32_t capacity)
{
    uint32_t count = get_u32(list + 4);
    size_t at = 16;
    uint32_t written = 0;
    for (uint32_t index = 0; index < count && at + 8 <= length && written < capacity; index++) {
        PaintedItem *item = &items[written++];
        memset(item, 0, sizeof *item);
        item->kind = get_u32(list + at);
        float values[4] = {0, 0, 0, 0};
        if (item->kind == 1 || item->kind == 2 || item->kind == 3 || item->kind == 4 || item->kind == 5)
            memcpy(values, list + at + 4, sizeof values);
        item->x = values[0];
        item->y = values[1];
        item->width = values[2];
        item->height = values[3];
        if (item->kind == 1) {
            uint32_t text_length = get_u32(list + at + 24);
            item->color = get_u32(list + at + 20);
            snprintf(item->text, sizeof item->text, "%.*s", (int)(text_length < 63 ? text_length : 63), list + at + 28);
            at += 28 + ((text_length + 3u) & ~3u);
        } else if (item->kind == 3) {
            uint32_t href_length = get_u32(list + at + 20);
            at += 24 + ((href_length + 3u) & ~3u);
        } else if (item->kind == 2 || item->kind == 4) {
            item->color = get_u32(list + at + 20);
            at += 28;
        } else if (item->kind == 5) {
            at += 20;
        } else {
            at += 8;
        }
    }
    return written;
}

static void test_frame_painted(JsProcess *process)
{
    JsTab *tab = open(process, "<style>body{margin:0}</style><p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); f.style.width = '300px'; f.style.height = '200px'; f.style.border = '0px none';"
                      " f.style.position = 'absolute'; f.style.left = '50%'; f.style.top = '50%'; f.style.transform = 'translate(-50%, -50%)';"
                      " f.style.background = '#f5f5f5'; document.body.insertBefore(f, document.body.firstChild); f.src = 'w.html'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<style>body{margin:0} p{margin:0;color:#102030}</style><p>inside frame</p><p><a href=x>frame link</a></p>", url, NULL);
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *scratch = arena_create(64 * 1024);
    layout_set_viewport(800, 1);
    js_tab_set_layout(tab, &metrics, 412);
    size_t length;
    char *list = layout_document(js_tab_document(tab), &metrics, 412, scratch, &length);
    static PaintedItem items[256];
    uint32_t count = list ? painted_items(list, length, items, 256) : 0;
    int clip = 0;
    int background = 0;
    int inside = 0;
    int frame_link = 0;
    char detail[256] = "no 'inside frame' text";
    for (uint32_t index = 0; index < count; index++) {
        const PaintedItem *item = &items[index];
        if (item->kind == 5 && item->x > 55.5f && item->x < 56.5f && item->y > 299.5f && item->y < 300.5f && item->width > 299 && item->height > 199)
            clip = 1;
        if (item->kind == 2 && item->color == 0xFFF5F5F5u && item->x > 55.5f && item->x < 56.5f)
            background = 1;
        if (item->kind == 1 && strncmp(item->text, "inside", 6) == 0) {
            snprintf(detail, sizeof detail, "'inside' at %.1f,%.1f color %08x", item->x, item->y, item->color);
            inside = item->x >= 56 && item->x < 60 && item->y > 300 && item->y < 330 && item->color == 0xFF102030u;
        }
        if (item->kind == 3)
            frame_link = 1;
    }
    check(clip, "frame_clipped_to_iframe_box", NULL);
    check(background, "iframe_background_painted", NULL);
    check(inside, "frame_text_painted_in_iframe_box", detail);
    check(!frame_link, "frame_links_not_carried_over", NULL);
    snprintf(detail, sizeof detail, "page width %.1f", list ? *(const float *)(const void *)(list + 8) : -1.0f);
    check(list && *(const float *)(const void *)(list + 8) <= 412.5f, "translated_frame_does_not_widen_page", detail);
    arena_destroy(scratch);
    js_tab_destroy(tab);
}

// m10 (WPT): an <iframe> in the parsed markup gets about:blank at once and a load request.
static void test_parsed_iframe_loads(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p><iframe id=f src='inner.html'></iframe><iframe id=g></iframe>", "https://example.com/dir/");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    check(frame != 0 && strcmp(url, "https://example.com/dir/inner.html") == 0, "parsed_iframe_requests_its_src", url);
    EXPECT(tab, "[document.getElementById('g').contentDocument !== null, document.getElementById('g').contentWindow.location.href].join()",
           "true,about:blank", "parsed_iframe_without_src_is_about_blank");
    js_tab_destroy(tab);
}

// Bug hunt m17 F22: every request a frame packs adds a route in the top page, which only an
// answer removes, and EventSource.close() packs a cancel record with the same id: one open +
// close left two routes, one final answer removed one, and the rest stayed for the page's life.
static void test_frame_event_source_routes(JsProcess *process)
{
    JsTab *tab = open(process, "<p>runner</p>", "https://example.com/");
    evaluates_to(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'w/index.html'; 'ok'", "ok");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<p>w</p>", url, "window.es = new EventSource('/s');");
    size_t length;
    char *packed = js_tab_take_net_requests(tab, &length);
    uint32_t id = packed && get_u32(packed) == 1 ? get_u32(packed + 4) : 0;
    free(packed);
    uint32_t routes_open = tab->page->net_route_count;
    evaluates_to(tab, "f.contentWindow.es.close(); String(f.contentWindow.es.readyState)", "2");
    free(js_tab_take_net_requests(tab, &length));
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 0, NULL, 0, NULL, 0, NULL, 0, "cancelled", 9);
    for (int cycle = 0; cycle < 100; cycle++) {
        evaluates_to(tab, "f.contentWindow.es = new f.contentWindow.EventSource('/s'); f.contentWindow.es.close(); 'ok'", "ok");
        free(js_tab_take_net_requests(tab, &length));
    }
    char detail[128];
    snprintf(detail, sizeof detail, "id %u, routes %u after open, %u after close + done + 100 open/close", id, routes_open, tab->page->net_route_count);
    check(id != 0 && routes_open == 1 && tab->page->net_route_count == 0, "frame_event_source_close_leaves_no_routes", detail);
    js_tab_destroy(tab);
}

// #93: History's methods act on the History object they are called on (its relevant global
// object), not on the realm the function came from. YouTube takes pushState and replaceState from
// a hidden about:blank iframe and binds them to the top window's history; ours acted on the
// iframe's about:blank document, so a relative URL did not parse and the search never showed.
static void test_history_methods_follow_this(JsProcess *process)
{
    JsTab *tab = open(process, "<p>top</p>", "https://example.com/start");
    EXPECT(tab, "var f = document.createElement('iframe'); document.body.appendChild(f);"
                " var push = f.contentWindow.history.pushState.bind(window.history);"
                " var replace = f.contentWindow.history.replaceState.bind(window.history); var failure = 'none';"
                " try { push({step: 1}, '', '/results?search_query=zoo'); } catch (e) { failure = e.name + ': ' + e.message; }"
                " [failure, location.pathname + location.search, JSON.stringify(history.state), f.contentWindow.location.href].join(' | ')",
           "none | /results?search_query=zoo | {\"step\":1} | about:blank", "iframe_push_state_bound_to_top_history");
    EXPECT(tab, "var failure = 'none'; try { replace({step: 2}, '', 'https://other.example/'); } catch (e) { failure = e.name; }"
                " var illegal = 'none'; try { history.pushState.call({}, null, '', '/x'); } catch (e) { illegal = e.name; }"
                " [failure, illegal, location.pathname].join(' | ')",
           "SecurityError | TypeError | /results", "history_methods_check_this");
    js_tab_destroy(tab);
}

// #87: an iframe gets its frame whenever it becomes connected, shadow-including (HTML's insertion
// steps run for every shadow-including inclusive descendant): one inserted inside a subtree, one
// in a shadow root (Cloudflare Turnstile puts its iframe in a closed one), one in a shadow tree
// whose host is connected later. Removing the host takes the frame.
static void test_frames_in_subtrees_and_shadow_trees(JsProcess *process)
{
    JsTab *tab = open(process, "<p>host page</p>", "https://example.com/");
    char url[256];
    EXPECT(tab, "var box = document.createElement('div'); var inner = document.createElement('iframe'); box.appendChild(inner);"
                " document.body.appendChild(box); [inner.contentWindow !== null, inner.contentDocument && inner.contentDocument.URL].join()",
           "true,about:blank", "iframe_in_inserted_subtree_gets_frame");
    EXPECT(tab, "var host = document.createElement('div'); document.body.appendChild(host); var root = host.attachShadow({mode: 'closed'});"
                " var shadowed = document.createElement('iframe'); shadowed.src = 'https://frames.example/widget.html'; root.appendChild(shadowed);"
                " [shadowed.isConnected, shadowed.contentWindow !== null].join()",
           "true,true", "iframe_in_shadow_root_gets_frame");
    check(take_frame_load(tab, url, sizeof url) != 0 && strcmp(url, "https://frames.example/widget.html") == 0, "iframe_in_shadow_root_loads_src", url);
    EXPECT(tab, "var later = document.createElement('div'); var laterRoot = later.attachShadow({mode: 'open'}); var waiting = document.createElement('iframe');"
                " laterRoot.appendChild(waiting); var before = waiting.contentWindow === null; document.body.appendChild(later);"
                " [before, waiting.contentWindow !== null].join()",
           "true,true", "shadow_iframe_attached_when_host_connects");
    EXPECT(tab, "shadowed.src = 'https://frames.example/next.html'; 'set'", "set", "shadow_iframe_src_change");
    check(take_frame_load(tab, url, sizeof url) != 0 && strcmp(url, "https://frames.example/next.html") == 0, "shadow_iframe_src_change_loads", url);
    EXPECT(tab, "host.remove(); [shadowed.isConnected, shadowed.contentWindow].join()", "false,", "removed_host_takes_the_frame");
    js_tab_destroy(tab);
}

// #87: window.postMessage between realms, as HTML has it: the message is cloned, the event is
// trusted, origin is the caller's and source the caller's window, and targetOrigin is checked
// against the receiver. Cloudflare Turnstile's api.js drops any message that fails those.
static void test_cross_realm_post_message(JsProcess *process)
{
    JsTab *tab = open(process, "<p>parent</p>", "https://parent.example/");
    EXPECT(tab, "var f = document.createElement('iframe'); document.body.appendChild(f); f.src = 'https://frames.example/w.html'; window.got = [];"
                " addEventListener('message', function (e) { got.push([e.data.n, e.origin, e.source === f.contentWindow, e.isTrusted,"
                " e.data !== f.contentWindow.sent].join()); }); 'ok'",
           "ok", "post_message_parent_ready");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    static const char html[] = "<p>frame</p>";
    js_tab_frame_navigate(tab, frame, html_parse(html, sizeof html - 1), url);
    static const char up[] = "window.sent = { n: 1 }; window.down = []; addEventListener('message', function (e) {"
                             " down.push([e.data.m, e.origin, e.source === parent, e.isTrusted].join()); });"
                             " parent.postMessage(sent, '*'); parent.postMessage({ n: 2 }, 'https://elsewhere.example');"
                             " parent.postMessage({ n: 3 }, 'https://parent.example'); parent.postMessage({ n: 4 }, '/');";
    js_tab_frame_run_script(tab, frame, up, sizeof up - 1, "https://frames.example/w.js");
    js_tab_run_timers(tab);
    EXPECT(tab, "got.join(';')", "1,https://frames.example,true,true,true;3,https://frames.example,true,true,true", "frame_to_parent_message");
    EXPECT(tab, "f.contentWindow.postMessage({ m: 'down' }, 'https://frames.example'); f.contentWindow.postMessage({ m: 'wrong' }, 'https://parent.example');"
                " f.contentWindow.postMessage({ m: 'any' }, { targetOrigin: '*' }); 'sent'",
           "sent", "parent_posts_down");
    js_tab_run_timers(tab);
    EXPECT(tab, "f.contentWindow.down.join(';')", "down,https://parent.example,true,true;any,https://parent.example,true,true", "parent_to_frame_message");
    EXPECT(tab, "window.own = []; addEventListener('message', function (e) { if (e.data === 'me') own.push([e.origin, e.source === window, e.isTrusted].join()); });"
                " postMessage('me'); postMessage('me', '/'); 'posted'",
           "posted", "same_window_post");
    js_tab_run_timers(tab);
    EXPECT(tab, "own.join(';')", "https://parent.example,true,true;https://parent.example,true,true", "same_window_message");
    check(throws_with(tab, "postMessage('x', 'not a url')", "SyntaxError"), "bad_target_origin_is_syntax_error", NULL);
    check(throws_with(tab, "postMessage(function () {}, '*')", "DataCloneError"), "uncloneable_window_message", NULL);
    js_tab_destroy(tab);
}

// #162: a frame removed with console entries waiting: they are written unread (its context is
// about to go), and the top page's own entries around them keep their places.
static void test_frame_console_settled_unread(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=host></div>", "https://example.com/top.html");
    EXPECT(tab, "window.reads = 0; var f = document.createElement('iframe'); document.body.appendChild(f);"
                "console.log({get top1() { reads++; return 1; }});"
                "f.contentWindow.console.log({get inFrame() { window.reads++; return 1; }});"
                "console.log({get top2() { reads++; return 2; }}); f.remove(); reads",
           "0", "frame_console_logged_unread");
    js_tab_run_timers(tab);
    char *text = take_console(tab);
    check(strcmp(text, "{\"top1\":1}\n[unread object]\n{\"top2\":2}\n") == 0, "frame_console_settled_in_place", text);
    free(text);
    EXPECT(tab, "reads", "2", "frame_console_frame_getter_never_ran");
    js_tab_destroy(tab);
}

// #177: frameElement is the iframe only for a same-origin parent and null across origins (HTML
// "frameElement": null unless the container document is same origin-domain); null in a top-level
// page. Turnstile's widget frame (challenges.cloudflare.com inside the site) runs cross-origin.
// document.visibilityState/hidden: api.js reports visibilityState in its widget diagnostics, and
// it was undefined here.
static void test_frame_element_and_visibility(JsProcess *process)
{
    JsTab *tab = open(process, "<p>parent</p>", "https://site.example/page");
    EXPECT(tab, "[String(frameElement), document.visibilityState, document.hidden].join()", "null,visible,false", "top_frame_element_null_and_visible");
    EXPECT(tab, "var cross = document.createElement('iframe'); cross.id = 'cross'; document.body.appendChild(cross);"
                " cross.src = 'https://widget.example/w.html'; 'ok'", "ok", "cross_frame_inserted");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<p>widget</p>", url, "window.seen = [String(frameElement), document.visibilityState, document.hidden].join()");
    EXPECT(tab, "cross.contentWindow.seen", "null,visible,false", "cross_origin_frame_element_null");
    EXPECT(tab, "var same = document.createElement('iframe'); same.id = 'same'; document.body.appendChild(same);"
                " same.src = '/inner.html'; 'ok'", "ok", "same_frame_inserted");
    frame = take_frame_load(tab, url, sizeof url);
    load_frame(tab, frame, "<p>inner</p>", url, "window.seen = frameElement && frameElement.id");
    EXPECT(tab, "same.contentWindow.seen", "same", "same_origin_frame_element_is_iframe");
    EXPECT(tab, "var blank = document.createElement('iframe'); blank.id = 'blank'; document.body.appendChild(blank);"
                " blank.contentWindow.frameElement === blank", "true", "about_blank_frame_element_is_iframe");
    js_tab_destroy(tab);
}

// #190: Turnstile's widget makes a scratch iframe (sandbox="allow-same-origin") under
// documentElement and requires contentWindow.frameElement === that iframe, in the widget's
// own cross-origin frame as well as at top level; #189 saw frameElement read as undefined.
static void test_scratch_frame_element(JsProcess *process)
{
    JsTab *tab = open(process, "<p>parent</p>", "https://site.example/page");
    const char *probe = "var s = document.createElement('iframe'); s.setAttribute('sandbox', 'allow-same-origin');"
                        "document.documentElement.appendChild(s); var w = s.contentWindow, d = s.contentDocument;"
                        "[w !== null, d !== null, d.defaultView === w, w.frameElement === s, w.document === d,"
                        " Reflect.getOwnPropertyDescriptor(s, 'contentWindow') === undefined, typeof w.frameElement].join()";
    EXPECT(tab, probe, "true,true,true,true,true,true,object", "top_scratch_frame_element");
    EXPECT(tab, "var cross = document.createElement('iframe'); cross.id = 'cross'; document.body.appendChild(cross);"
                " cross.src = 'https://widget.example/w.html'; 'ok'", "ok", "scratch_cross_frame_inserted");
    char url[256];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    char script[1024];
    snprintf(script, sizeof script, "window.seen = (function () { %s; return [w !== null, d !== null, d.defaultView === w, w.frameElement === s,"
             " w.document === d, typeof w.frameElement].join(); })()", probe);
    load_frame(tab, frame, "<p>widget</p>", url, script);
    EXPECT(tab, "cross.contentWindow.seen", "true,true,true,true,true,object", "cross_origin_frame_scratch_frame_element");
    js_tab_destroy(tab);
}

// #190: every window the engine makes has frameElement as an own property, whichever way the
// frame came to be; only Window.prototype lacks it, as in Chrome (Window is a [Global]
// interface, so its attributes live on the instance). The widget's property sweep read
// "Object/Window.frameElement" as undefined in #189: that was this prototype read, not a window.
static void test_frame_element_in_every_context(JsProcess *process)
{
    JsTab *tab = open(process, "<p>parent</p>", "https://site.example/page");
    EXPECT(tab, "var out = [];"
                "var f1 = document.createElement('iframe'); f1.srcdoc = '<p>x</p>'; document.body.appendChild(f1);"
                "out.push('srcdoc:' + (f1.contentWindow.frameElement === f1));"
                "var f2 = document.createElement('iframe'); document.body.appendChild(f2);"
                "var inner = f2.contentDocument.createElement('iframe'); f2.contentDocument.body.appendChild(inner);"
                "out.push('nested:' + (inner.contentWindow.frameElement === inner));"
                "var f3 = document.createElement('iframe'); f3.setAttribute('sandbox', 'allow-same-origin');"
                "document.documentElement.appendChild(f3); f3.contentDocument.open(); f3.contentDocument.write('<p>y</p>'); f3.contentDocument.close();"
                "out.push('afterwrite:' + (f3.contentWindow.frameElement === f3));"
                "out.push('own:' + Object.prototype.hasOwnProperty.call(window, 'frameElement') + ':' + Object.prototype.hasOwnProperty.call(f3.contentWindow, 'frameElement'));"
                "out.push('proto:' + typeof Window.prototype.frameElement + ':' + ('frameElement' in Window.prototype));"
                "out.join(' ')",
           "srcdoc:true nested:true afterwrite:true own:true:true proto:undefined:false", "frame_element_in_every_context");
    js_tab_destroy(tab);
}

// BroadcastChannel (#185): same-origin channels of one name in one tab, across its frames.
// Cross-tab delivery would need the core to relay between tab runtimes and is not done.
static void test_broadcast_channel(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=host></div>", "https://example.com/page");
    EXPECT(tab, "var seen = []; var a = new BroadcastChannel('chat'); var b = new BroadcastChannel('chat'); var other = new BroadcastChannel('other');"
                "b.onmessage = function (e) { seen.push('b:' + e.data.n + ':' + e.origin + ':' + (e instanceof MessageEvent) + ':' + e.source + ':' + (e.target === b) + ':' + e.lastEventId); };"
                "a.addEventListener('message', function (e) { seen.push('a-heard-itself'); });"
                "other.onmessage = function () { seen.push('other-heard'); };"
                "var original = { n: 1 }; a.postMessage(original); original.n = 2;"
                "[typeof BroadcastChannel, a.name, a instanceof EventTarget, Object.prototype.toString.call(a), seen.length,"
                " (function () { try { BroadcastChannel('x'); } catch (e) { return e.name; } })(),"
                " (function () { try { new BroadcastChannel(); } catch (e) { return e.name; } })(), String(new BroadcastChannel(7).name)].join()",
           "function,chat,true,[object BroadcastChannel],0,TypeError,TypeError,7", "broadcast_channel_interface_and_async");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join(' ')", "b:1:https://example.com:true:null:true:", "broadcast_channel_delivers_a_copy_to_others_not_to_itself");
    EXPECT(tab, "seen.length = 0; b.close(); a.postMessage({ n: 3 }); var late = new BroadcastChannel('chat'); late.onmessage = function (e) { seen.push('late:' + e.data.n); };"
                "a.postMessage({ n: 4 }); a.close(); [(function () { try { a.postMessage(1); } catch (e) { return e.name; } })()].join()",
           "InvalidStateError", "broadcast_channel_post_after_close_throws");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join(' ')", "late:4", "broadcast_channel_closed_ones_hear_nothing_and_close_after_post_still_posts");
    // Frames: a same-origin one hears the top page's channel and answers into the top page; a
    // cross-origin one is not in the same storage key and hears nothing.
    EXPECT(tab, "var same = document.createElement('iframe'); document.body.appendChild(same); same.src = 'frame.html'; same.src", "https://example.com/frame.html", "broadcast_frame_requested");
    char url[512];
    uint64_t frame = take_frame_load(tab, url, sizeof url);
    check(frame != 0, "broadcast_same_origin_frame_load", url);
    load_frame(tab, frame, "<p>f</p>", url,
               "var heard = []; var channel = new BroadcastChannel('chat');"
               "channel.onmessage = function (e) { heard.push(e.data.n + ':' + (e.data instanceof Object) + ':' + (e instanceof MessageEvent) + ':' + e.origin); };");
    EXPECT(tab, "var foreign = document.createElement('iframe'); document.body.appendChild(foreign); foreign.src = 'https://other.example/f.html'; foreign.src", "https://other.example/f.html",
           "broadcast_cross_origin_frame_requested");
    frame = take_frame_load(tab, url, sizeof url);
    check(frame != 0, "broadcast_cross_origin_frame_load", url);
    load_frame(tab, frame, "<p>g</p>", url, "var heard = []; var channel = new BroadcastChannel('chat'); channel.onmessage = function (e) { heard.push(e.data.n); };");
    EXPECT(tab, "seen.length = 0; var topChannel = new BroadcastChannel('chat'); topChannel.onmessage = function (e) { seen.push('top:' + e.data.n + ':' + (e.data instanceof Object)); };"
                "topChannel.postMessage({ n: 5 }); same.contentWindow.channel.postMessage({ n: 6 }); seen.length", "0", "broadcast_across_frames_is_async");
    js_tab_run_timers(tab);
    js_tab_run_timers(tab);
    EXPECT(tab, "[seen.join(' '), same.contentWindow.heard.join(' '), foreign.contentWindow.heard.join(' ')].join('|')",
           "late:5 late:6 top:6:true|5:true:true:https://example.com|", "broadcast_across_frames_same_origin_only");
    // A removed frame's channel is dead weight in the registry: posting must not throw, and the others still hear.
    EXPECT(tab, "seen.length = 0; same.parentNode.removeChild(same); same = null; topChannel.postMessage({ n: 7 }); late.postMessage({ n: 8 }); topChannel.postMessage({ n: 9 }); 'posted'",
           "posted", "broadcast_after_frame_removed_does_not_throw");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join(' ')", "late:7 top:8:true late:9", "broadcast_after_frame_removed_others_still_hear");
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    JsProcess *process = js_test_process_with_prelude(fixtures);
    test_runner_frame(process);
    test_frame_churn(process);
    test_frame_module(process);
    test_frame_module_cycle_failed_import(process);
    test_frame_fetch(process);
    test_frame_styled_before_load(process);
    test_frame_painted(process);
    test_parsed_iframe_loads(process);
    test_frame_event_source_routes(process);
    test_frames_in_subtrees_and_shadow_trees(process);
    test_cross_realm_post_message(process);
    test_history_methods_follow_this(process);
    test_frame_console_settled_unread(process);
    test_frame_element_and_visibility(process);
    test_scratch_frame_element(process);
    test_frame_element_in_every_context(process);
    test_broadcast_channel(process);
    js_process_destroy(process);
    return check_summary("js_frames");
}
