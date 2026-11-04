// Events: capture, target and bubble order up to the window, stopPropagation,
// preventDefault, once, removal, listeners added during dispatch, load events, and taps
// hit-tested through the real layout to the deepest element and the link default action.
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static JsProcess *process;

static void run(JsTab *tab, const char *source)
{
    int threw;
    char *text = evaluate(tab, source, &threw);
    if (threw)
        printf("  (setup threw: %s)\n", text);
    free(text);
}

static uint32_t element_by_id(JsTab *tab, const char *id)
{
    const Document *document = js_tab_document(tab);
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

static const char page_html[] =
    "<div id=outer><ul id=list><li id=item><b id=bold>tap</b> me</li></ul></div>"
    "<p><a id=link href=\"/next\">link <i id=inner>text</i></a></p><button id=button>Press</button>";

static JsTab *page_tab(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(page_html, sizeof page_html - 1), "https://events.example/");
    return tab;
}

static void test_propagation_order(void)
{
    JsTab *tab = page_tab();
    run(tab, "var log = [];"
             "function note(name) { return function (e) { log.push(name + ':' + e.eventPhase + ':' + (this === e.currentTarget)); }; }"
             "window.addEventListener('click', note('window-capture'), true);"
             "document.addEventListener('click', note('document-capture'), {capture: true});"
             "document.getElementById('list').addEventListener('click', note('list-capture'), true);"
             "document.getElementById('bold').addEventListener('click', note('bold'));"
             "document.getElementById('item').addEventListener('click', note('item'));"
             "document.getElementById('list').addEventListener('click', note('list'));"
             "document.getElementById('outer').addEventListener('click', note('outer'));"
             "document.body.addEventListener('click', note('body'));"
             "document.addEventListener('click', note('document'));"
             "window.addEventListener('click', note('window'));"
             "document.addEventListener('click', function (e) { log.push('target=' + e.target.id + ' type=' + e.type + ' bubbles=' + e.bubbles); });");
    int prevented = js_tab_dispatch_click(tab, element_by_id(tab, "bold"));
    check(!prevented, "not_prevented", NULL);
    check(evaluates_to(tab, "log.join(' ')",
                       "window-capture:1:true document-capture:1:true list-capture:1:true bold:2:true item:3:true list:3:true "
                       "outer:3:true body:3:true document:3:true target=bold type=click bubbles=true window:3:true"),
          "capture_target_bubble_order", NULL);
    js_tab_destroy(tab);
}

static void test_stopping_and_preventing(void)
{
    JsTab *tab = page_tab();
    run(tab, "var log = [];"
             "document.getElementById('item').addEventListener('click', function (e) { log.push('item1'); e.stopPropagation(); });"
             "document.getElementById('item').addEventListener('click', function (e) { log.push('item2'); });"
             "document.getElementById('list').addEventListener('click', function (e) { log.push('list'); });");
    js_tab_dispatch_click(tab, element_by_id(tab, "bold"));
    check(evaluates_to(tab, "log.join()", "item1,item2"), "stop_propagation_finishes_current_node", NULL);
    run(tab, "log = []; var outer = document.getElementById('outer');"
             "outer.addEventListener('click', function (e) { log.push('o1'); e.stopImmediatePropagation(); });"
             "outer.addEventListener('click', function (e) { log.push('o2'); });");
    js_tab_dispatch_click(tab, element_by_id(tab, "outer"));
    check(evaluates_to(tab, "log.join()", "o1"), "stop_immediate_propagation", NULL);

    run(tab, "var seen; document.body.addEventListener('click', function (e) { e.preventDefault(); seen = e; });");
    int prevented = js_tab_dispatch_click(tab, element_by_id(tab, "button"));
    check(prevented == 1, "prevent_default_reported", NULL);
    check(evaluates_to(tab, "seen.defaultPrevented + ' ' + seen.cancelable + ' ' + seen.currentTarget + ' ' + seen.eventPhase", "true true null 0"),
          "kept_event_after_dispatch", NULL);
    js_tab_destroy(tab);
}

static void test_listener_bookkeeping(void)
{
    JsTab *tab = page_tab();
    run(tab, "var count = 0; function inc() { count++; } var b = document.getElementById('button');"
             "b.addEventListener('click', inc); b.addEventListener('click', inc);"
             "b.addEventListener('click', inc, true);"
             "b.addEventListener('click', function () { count += 100; }, {once: true});"
             "b.addEventListener('click', {handleEvent: function () { count += 1000; }});"
             "b.addEventListener('click', null);");
    uint32_t button = element_by_id(tab, "button");
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "count", "1102"), "duplicates_ignored_capture_distinct_once_and_handle_event", NULL);
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "count", "2104"), "once_removed", NULL);
    run(tab, "b.removeEventListener('click', inc); count = 0;");
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "count", "1001"), "remove_only_matching_capture_flag", NULL);
    run(tab, "b.removeEventListener('click', inc, true); count = 0;"
             "b.addEventListener('click', function add() { count++; b.addEventListener('click', function () { count += 10; }); });");
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "count", "1001"), "added_during_dispatch_waits", NULL);
    run(tab, "count = 0;");
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "count", "1011"), "added_during_dispatch_runs_next_time", NULL);

    run(tab, "var after = false;"
             "document.body.addEventListener('click', function () { throw new Error('listener boom'); });"
             "document.body.addEventListener('click', function () { after = true; });");
    free(take_console(tab));
    js_tab_dispatch_click(tab, button);
    char *console = take_console(tab);
    check(strstr(console, "Uncaught Error: listener boom") != NULL, "listener_error_reported", console);
    free(console);
    check(evaluates_to(tab, "after", "true"), "listener_error_does_not_stop_others", NULL);

    run(tab, "var removedSelf = 0; function selfRemoving() { removedSelf++; b.removeEventListener('click', selfRemoving); }"
             "b.addEventListener('click', selfRemoving);");
    js_tab_dispatch_click(tab, button);
    js_tab_dispatch_click(tab, button);
    check(evaluates_to(tab, "removedSelf", "1"), "remove_self_during_dispatch", NULL);

    // A detached node's click still reaches its own ancestors, not the document.
    run(tab, "var detachedLog = []; var lone = document.createElement('div'); var child = document.createElement('span');"
             "lone.appendChild(child); lone.addEventListener('click', function () { detachedLog.push('lone'); });"
             "document.addEventListener('click', function () { detachedLog.push('document'); });"
             "window.detachedChild = child;");
    int threw;
    char *index_text = evaluate(tab, "0", &threw);
    free(index_text);
    const Document *document = js_tab_document(tab);
    uint32_t child = NODE_NONE;
    for (uint32_t node = document->node_count; node-- > 0;) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_SPAN) {
            child = node;
            break;
        }
    }
    js_tab_dispatch_click(tab, child);
    check(evaluates_to(tab, "detachedLog.join()", "lone"), "detached_path_stops_at_root", NULL);
    js_tab_destroy(tab);
}

static void test_load_events(void)
{
    JsTab *tab = page_tab();
    run(tab, "var log = [];"
             "window.addEventListener('load', function (e) { log.push('window load target=' + (e.target === window)); });"
             "document.addEventListener('load', function () { log.push('document load (wrong)'); });"
             "window.addEventListener('DOMContentLoaded', function (e) { log.push('window DCL target=' + (e.target === document)); });"
             "document.addEventListener('DOMContentLoaded', function (e) { log.push('document DCL'); });");
    js_tab_dispatch_loaded(tab);
    check(evaluates_to(tab, "log.join(' | ')", "document DCL | window DCL target=true | window load target=true"), "dcl_bubbles_then_load_on_window",
          NULL);
    js_tab_destroy(tab);
}

static void test_listener_budget(void)
{
    JsTab *tab = page_tab();
    js_process_set_time_budget_ms(process, 200);
    run(tab, "var later = false;"
             "document.body.addEventListener('click', function () { while (true) {} });"
             "document.addEventListener('click', function () { later = true; });");
    free(take_console(tab));
    int64_t started = js_monotonic_ms();
    js_tab_dispatch_click(tab, element_by_id(tab, "button"));
    int64_t elapsed = js_monotonic_ms() - started;
    char *console = take_console(tab);
    check(strstr(console, "listener ran past the 200 ms budget and was stopped") != NULL, "spinning_listener_stopped", console);
    free(console);
    char detail[64];
    snprintf(detail, sizeof detail, "%lld ms", (long long)elapsed);
    check(elapsed >= 190 && elapsed < 2000, "spinning_listener_cut_at_budget", detail);
    check(evaluates_to(tab, "later", "false"), "dispatch_abandoned_after_overrun", NULL);
    js_process_set_time_budget_ms(process, 5000);
    js_tab_destroy(tab);
}

// Position of the first TEXT item whose bytes start with text, from the real display
// list: a point just inside its left edge, on its line.
static int find_text(const Document *document, const FontMetrics *metrics, const char *text, float *x, float *y)
{
    size_t length;
    Arena *frame = arena_create(64 * 1024);
    char *list = layout_document(document, metrics, 400, frame, &length);
    size_t position = 16;
    uint32_t count;
    memcpy(&count, list + 4, 4);
    int found = 0;
    for (uint32_t index = 0; index < count && !found; index++) {
        uint32_t kind;
        memcpy(&kind, list + position, 4);
        if (kind == DISPLAY_TEXT) {
            float item_x, baseline, size;
            uint32_t bytes;
            memcpy(&item_x, list + position + 4, 4);
            memcpy(&baseline, list + position + 8, 4);
            memcpy(&size, list + position + 12, 4);
            memcpy(&bytes, list + position + 24, 4);
            if (bytes >= strlen(text) && memmem(list + position + 28, bytes, text, strlen(text)) != NULL) {
                *x = item_x + 1;
                *y = baseline - size * 0.5f;
                found = 1;
            }
            position += 28 + ((bytes + 3u) & ~3u);
        } else if (kind == DISPLAY_RECT) {
            position += 28;
        } else {
            uint32_t bytes;
            memcpy(&bytes, list + position + 20, 4);
            position += 24 + ((bytes + 3u) & ~3u);
        }
    }
    arena_destroy(frame);
    return found;
}

// INBOX 23:05 (4): <details>/<summary>. Closed shows only the summary; tapping it opens
// the details and fires 'toggle'; tapping again closes it.
static void test_details_summary(void)
{
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<details id=d><summary id=s>More</summary><p id=p>Hidden words</p></details><p>after</p>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    const Document *document = js_tab_document(tab);
    float x;
    float y;
    uint32_t hit;
    size_t href_length;
    check(!find_text(document, &metrics, "Hidden", &x, &y) && find_text(document, &metrics, "More", &x, &y), "closed_details_shows_summary_only", NULL);
    run(tab, "var toggles = 0; document.getElementById('d').addEventListener('toggle', function () { toggles++; });");
    char *href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(href == NULL && evaluates_to(tab, "document.getElementById('d').hasAttribute('open') + ':' + toggles", "true:1") &&
              find_text(document, &metrics, "Hidden", &x, &y),
          "summary_tap_opens_and_fires_toggle", NULL);
    find_text(document, &metrics, "More", &x, &y);
    href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(evaluates_to(tab, "document.getElementById('d').hasAttribute('open') + ':' + toggles", "false:2"), "summary_tap_closes", NULL);
    js_tab_destroy(tab);
    arena_destroy(frame);
}

static void test_taps(void)
{
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    JsTab *tab = page_tab();
    const Document *document = js_tab_document(tab);
    float x;
    float y;
    uint32_t hit;
    size_t href_length;

    check(find_text(document, &metrics, "tap", &x, &y), "found_tap_text", NULL);
    run(tab, "var targets = []; document.addEventListener('click', function (e) { targets.push(e.target.id); });");
    char *href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(hit == element_by_id(tab, "bold") && href == NULL, "tap_hits_deepest_element", NULL);
    check(evaluates_to(tab, "targets.join()", "bold"), "tap_dispatches_to_deepest", NULL);
    if (href)
        document_release(js_tab_document(tab), href);

    check(find_text(document, &metrics, "text", &x, &y), "found_link_inner_text", NULL);
    href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(hit == element_by_id(tab, "inner"), "tap_inside_link_hits_inner", NULL);
    check(href && strcmp(href, "/next") == 0 && href_length == 5, "unprevented_link_tap_returns_href", href);
    if (href)
        document_release(js_tab_document(tab), href);

    run(tab, "document.getElementById('link').addEventListener('click', function (e) { e.preventDefault(); });");
    href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(href == NULL && hit == element_by_id(tab, "inner"), "prevent_default_stops_navigation", href);
    if (href)
        document_release(js_tab_document(tab), href);

    check(find_text(document, &metrics, "Press", &x, &y), "found_button_text", NULL);
    href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &href_length);
    check(hit == element_by_id(tab, "button") && href == NULL, "tap_button", NULL);
    if (href)
        document_release(js_tab_document(tab), href);

    href = js_tab_click(tab, &metrics, frame, 400, 200, 5000, &hit, &href_length);
    check(hit == NODE_NONE && href == NULL, "tap_below_content_hits_nothing", NULL);
    if (href)
        document_release(js_tab_document(tab), href);

    // A hidden element is not hit: its old position now holds whatever moved up.
    float hidden_x;
    float hidden_y;
    find_text(document, &metrics, "tap", &hidden_x, &hidden_y);
    run(tab, "document.getElementById('outer').style.display = 'none';");
    href = js_tab_click(tab, &metrics, frame, 400, hidden_x, hidden_y, &hit, &href_length);
    check(hit != element_by_id(tab, "bold") && hit != element_by_id(tab, "item"), "hidden_not_hit", NULL);
    if (href)
        document_release(js_tab_document(tab), href);
    check(evaluates_to(tab, "targets.slice(-1)[0] !== 'bold'", "true"), "hidden_not_dispatched", NULL);
    js_tab_destroy(tab);
    arena_destroy(frame);
}

// m8.3 (owner: "after ~5 s Start Test can no longer be tapped"): the shell learns a new view
// height (the keyboard went away, the first scroll report) after the list on screen was laid
// out. The tap is aimed at what is on screen, so the hit test must use that geometry, and
// the shell must be told the shown list is stale so it lays the page out again.
static void test_tap_after_viewport_change(void)
{
    static const char html[] =
        "<style>body{margin:0} section{position:absolute;top:50%;left:0;width:300px;height:200px;margin-top:-100px}"
        " button{display:block;margin-top:90px}</style><section id=section><button id=start>Start</button></section>";
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://viewport.example/");
    run(tab, "var started = 0; document.getElementById('start').onclick = function () { started++; };");
    layout_set_viewport(556, 1);
    // What the shell does to show the page: the list on screen is laid out at 556.
    size_t length;
    js_tab_set_layout(tab, &metrics, 400);
    layout_document(js_tab_document(tab), &metrics, 400, frame, &length);
    arena_reset(frame);
    js_tab_take_dirty(tab);
    float x;
    float y;
    check(find_text(js_tab_document(tab), &metrics, "Start", &x, &y), "found_start_text", NULL);
    // The view grows to 780 (keyboard hidden); no layout has happened since.
    layout_set_viewport(780, 1);
    check(js_tab_take_dirty(tab) == 1, "viewport_change_marks_shown_list_stale", NULL);
    uint32_t hit;
    char *href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &length);
    arena_reset(frame);
    char detail[64];
    snprintf(detail, sizeof detail, "hit %u, start is %u", hit, element_by_id(tab, "start"));
    check(hit == element_by_id(tab, "start"), "tap_hits_what_is_on_screen", detail);
    check(evaluates_to(tab, "started", "1"), "tap_after_viewport_change_clicks", NULL);
    if (href)
        document_release(js_tab_document(tab), href);
    // Laid out again at 780 (the click itself dirtied the page, which the shell takes first):
    // nothing stale any more, and taps use the new geometry.
    js_tab_take_dirty(tab);
    js_tab_set_layout(tab, &metrics, 400);
    layout_document(js_tab_document(tab), &metrics, 400, frame, &length);
    arena_reset(frame);
    check(js_tab_take_dirty(tab) == 0, "relaid_out_list_is_current", NULL);
    check(find_text(js_tab_document(tab), &metrics, "Start", &x, &y), "found_start_text_again", NULL);
    href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &length);
    check(hit == element_by_id(tab, "start") && evaluates_to(tab, "started", "2"), "tap_after_relayout_clicks", NULL);
    if (href)
        document_release(js_tab_document(tab), href);
    layout_set_viewport(800, 1);
    js_tab_destroy(tab);
    arena_destroy(frame);
}

// m8.3: Speedometer's Details link is <a href="#details">: a fragment link changes
// location.hash in place and fires hashchange (the runner switches sections on it); the
// shell is not asked to load anything.
static void test_fragment_link_tap(const char *fixtures)
{
    JsProcess *saved = process;
    process = js_test_process_with_prelude(fixtures);
    static const char html[] = "<style>body{margin:0}</style><p><a id=details href=\"#details\">Details</a></p>";
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://bench.example/Speedometer/index.html");
    run(tab, "var changes = []; window.addEventListener('hashchange', function (e) { changes.push(location.hash + ' ' + e.newURL); });");
    float x;
    float y;
    check(find_text(js_tab_document(tab), &metrics, "Details", &x, &y), "found_details_text", NULL);
    uint32_t hit;
    size_t length;
    char *href = js_tab_click(tab, &metrics, frame, 400, x, y, &hit, &length);
    check(href == NULL, "fragment_link_not_handed_to_shell", href);
    if (href)
        document_release(js_tab_document(tab), href);
    check(evaluates_to(tab, "location.hash", "#details"), "fragment_link_sets_hash", NULL);
    js_tab_run_timers(tab);
    check(evaluates_to(tab, "changes.join()", "#details https://bench.example/Speedometer/index.html#details"), "fragment_link_fires_hashchange", NULL);
    js_tab_destroy(tab);
    arena_destroy(frame);
    js_process_destroy(process);
    process = saved;
}

// #139: an uncaught exception is reported as HTML "report an exception" says: an ErrorEvent
// at the window (message, filename, lineno, colno, error), window.onerror called with those five,
// and a true return or preventDefault() keeps it off the console. Before, it was only logged.
static int console_mentions(JsTab *tab, const char *needle)
{
    size_t length = 0;
    js_tab_console_format(tab);
    const char *text = js_tab_console(tab, &length);
    return text && strstr(text, needle) != NULL;
}

static void test_error_event(const char *fixtures)
{
    // ErrorEvent, window.onerror and dispatch live in the prelude.
    JsProcess *with_prelude = js_test_process_with_prelude(fixtures);
    JsTab *tab = js_tab_create(with_prelude);
    js_tab_navigate(tab, html_parse(page_html, sizeof page_html - 1), "https://events.example/");
    run(tab, "window.seen = []; window.cancel = false;"
             "window.addEventListener('error', function (e) {"
             "  seen.push(['listener', e instanceof ErrorEvent, e.cancelable, /app\\.js$/.test(e.filename), e.lineno, e.colno > 0,"
             "             e.error instanceof TypeError || (e.error && e.error.message)].join('|'));"
             "  if (String(e.message).indexOf('prevented') >= 0) e.preventDefault(); });"
             "window.onerror = function (message, source, lineno, colno, error) {"
             "  seen.push(['onerror', String(message).indexOf('TypeError') >= 0 || String(message).indexOf('Error') >= 0, /app\\.js$/.test(source), lineno,"
             "             colno > 0, !!error, arguments.length].join('|'));"
             "  return window.cancel; };");
    static const char thrower[] = "var a = 1;\nnull.x = a;";
    js_tab_run_script(tab, thrower, sizeof thrower - 1, "https://events.example/app.js");
    char *seen = evaluate(tab, "seen.join(' ; ')", &(int){0});
    check(strstr(seen, "listener|true|true|true|2|true|true") != NULL, "uncaught_fires_error_event_at_window", seen);
    check(strstr(seen, "onerror|true|true|2|true|true|5") != NULL, "onerror_gets_five_arguments", seen);
    check(console_mentions(tab, "TypeError"), "uncancelled_error_still_logged", seen);
    free(seen);

    run(tab, "seen = []; window.cancel = true;");
    static const char quiet[] = "throw new Error('quiet one');";
    js_tab_run_script(tab, quiet, sizeof quiet - 1, "https://events.example/app.js");
    static const char prevented[] = "throw new Error('prevented one');";
    run(tab, "window.cancel = false;");
    js_tab_run_script(tab, prevented, sizeof prevented - 1, "https://events.example/app.js");
    seen = evaluate(tab, "seen.join(' ; ')", &(int){0});
    check(!console_mentions(tab, "quiet one") && strstr(seen, "onerror|true|true|1") != NULL, "onerror_true_suppresses_report", seen);
    check(!console_mentions(tab, "prevented one"), "prevent_default_suppresses_report", seen);
    free(seen);

    // A timer's uncaught error goes the same way (#111's probe).
    run(tab, "seen = []; setTimeout(function () { null.y = 1; }, 0);");
    js_tab_run_timers(tab);
    seen = evaluate(tab, "seen.length + ' ' + seen.join(' ; ')", &(int){0});
    check(strncmp(seen, "2 ", 2) == 0, "timer_error_fires_error_event", seen);
    free(seen);
    js_tab_destroy(tab);
    js_process_destroy(with_prelude);
}

int main(int argc, char **argv)
{
    process = js_process_create();
    test_propagation_order();
    test_stopping_and_preventing();
    test_listener_bookkeeping();
    test_load_events();
    test_listener_budget();
    test_taps();
    test_details_summary();
    test_tap_after_viewport_change();
    test_fragment_link_tap(argc > 1 ? argv[1] : "tests/fixtures");
    test_error_event(argc > 1 ? argv[1] : "tests/fixtures");
    js_process_destroy(process);
    return check_summary("js_events");
}
