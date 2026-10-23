// The about: pages (#84): visualizers over the core's own state, generated as HTML by the core
// (no network, no platform call) and rendered by the engine itself. Each case opens a page
// from a second tab over a fixture page in the first and asserts the rows a reader would look
// for; the last case proves the pages only look: the inspected page's display list is
// byte-identical before and after all of them were opened.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "host_platform.h"
#include "layout.h"

static const char *fixtures;
static char *prelude;
static size_t prelude_length;
static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
static uint32_t module_count;

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    if (bytes) {
        bytes[size] = 0;
        *length = (size_t)size;
    }
    return bytes;
}

// virtual_clock 0 where real threads must make progress (workers): a virtual clock skips ahead
// whenever the core is idle, which a worker thread at work looks like.
static Browser *start(HostPlatform *host, const char *cache_directory, int virtual_clock)
{
    host_platform_init(host, virtual_clock);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.cache_directory = cache_directory;
    config.engine_id = "test-about";
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
    config.accept_language = "en-US,en;q=0.9";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 2.625f;
    Browser *browser = browser_create(&config);
    host->browser = browser;
    char map[1024];
    const char *maps[] = {"hackernews", "example", "wikipedia-portal"};
    for (int index = 0; index < 3; index++) {
        snprintf(map, sizeof map, "%s/loads/%s.map", fixtures, maps[index]);
        host_platform_load_map(host, map, fixtures);
    }
    host->fixtures_only = 1;
    return browser;
}

static void stop(HostPlatform *host)
{
    browser_destroy(host->browser);
    host_platform_destroy(host);
}

static char *evaluate_in(Browser *browser, uint32_t tab, const char *source)
{
    static char text[8192];
    JsResult result = browser_evaluate(browser, tab, source, strlen(source), "<test>");
    snprintf(text, sizeof text, "%s", result.text ? result.text : "");
    js_result_free(&result);
    return text;
}

static char *evaluate(Browser *browser, const char *source)
{
    return evaluate_in(browser, browser_active_tab(browser), source);
}

static long evaluate_number(Browser *browser, const char *source)
{
    return atol(evaluate(browser, source));
}

static void typed(HostPlatform *host, const char *text)
{
    browser_post_command(host->browser, "navigate", text, strlen(text));
    host_run_until_loaded(host, 10000);
}

static const char *active_url(Browser *browser)
{
    const char *url = browser_tab_url(browser, browser_active_tab(browser));
    return url ? url : "";
}

static int console_has(Browser *browser, uint32_t tab, const char *needle)
{
    size_t length = 0;
    const char *text = browser_tab_console(browser, tab, &length);
    return text && strstr(text, needle) != NULL;
}

static uint32_t list_item_count(const char *list, size_t length)
{
    uint32_t count = 0;
    if (list && length >= 16)
        memcpy(&count, list + 4, 4);
    return count;
}

static float list_content_width(const char *list, size_t length)
{
    float width = 0;
    if (list && length >= 16)
        memcpy(&width, list + 8, 4);
    return width;
}

// The page must fit a 412 px phone: nothing wider than the viewport.
static void check_fits(Browser *browser, const char *name)
{
    size_t length = 0;
    const char *list = browser_layout(browser, browser_active_tab(browser), 412, &length);
    float width = list_content_width(list, length);
    char detail[96];
    snprintf(detail, sizeof detail, "content width %.1f", width);
    char test_name[96];
    snprintf(test_name, sizeof test_name, "%s_fits_412", name);
    check(list && width <= 412.5f, test_name, detail);
}

static void check_no_uncaught(Browser *browser, const char *name)
{
    char test_name[96];
    snprintf(test_name, sizeof test_name, "%s_no_uncaught", name);
    uint32_t tab = browser_active_tab(browser);
    int clean = !console_has(browser, tab, "Uncaught");
    size_t length = 0;
    const char *text = browser_tab_console(browser, tab, &length);
    check(clean, test_name, clean ? NULL : text);
}

// ---- the pages ---------------------------------------------------------------------------------------

static void page_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, NULL, 1);
    typed(&host, "news.ycombinator.com");
    uint32_t inspected = browser_active_tab(browser);
    check(strcmp(browser_tab_title(browser, inspected), "Hacker News") == 0, "inspected_page_loads", browser_tab_title(browser, inspected));
    // An error log entry the log page must show (console.error lands in the error log).
    evaluate(browser, "console.error('about-log-probe')");
    long element_count = evaluate_number(browser, "document.getElementsByTagName('*').length");
    size_t before_length = 0;
    const char *list = browser_layout(browser, inspected, 412, &before_length);
    char *before = malloc(before_length ? before_length : 1);
    if (list)
        memcpy(before, list, before_length);
    uint32_t inspected_items = list_item_count(before, before_length);
    // The inspected page's own arena (DOM, JS heap): opening the pages must not take a byte of it.
    JsArenaReport arenas[16];
    uint32_t arena_count = js_tab_arenas(browser_tab_js(browser, inspected), arenas, 16);
    size_t page_pushed_before = 0;
    for (uint32_t index = 0; index < arena_count && index < 16; index++)
        page_pushed_before += strcmp(arenas[index].lifetime, "page") == 0 ? arenas[index].arena->pushed_bytes : 0;

    // A second tab: its about: pages inspect the tab that was active before it.
    browser_post_command(browser, "tab.new", "", 0);
    host_run_for(&host, 50);
    uint32_t viewer = browser_active_tab(browser);
    check(viewer != inspected, "second_tab_opens", NULL);

    typed(&host, "about:about");
    char expected[128];
    snprintf(expected, sizeof expected, "about:about?tab=%u", inspected);
    check(strcmp(active_url(browser), expected) == 0, "about_url_names_the_previous_tab", active_url(browser));
    check(strcmp(evaluate(browser, "document.querySelector('h1') && document.querySelector('h1').textContent"), "about:about") == 0,
          "about_heading", evaluate(browser, "document.body.textContent.slice(0, 300)"));
    long links = evaluate_number(browser, "[...document.querySelectorAll('a[href^=\"about:\"]')].length");
    check(links >= 10, "about_links_every_page", evaluate(browser, "document.body.textContent.slice(0, 400)"));
    check(strstr(evaluate(browser, "document.getElementById('inspected').textContent"), "Hacker News") != NULL, "about_names_inspected_tab",
          evaluate(browser, "document.body.textContent.slice(0, 300)"));
    check_fits(browser, "about");
    check_no_uncaught(browser, "about");

    typed(&host, "about:dom");
    snprintf(expected, sizeof expected, "about:dom?tab=%u", inspected);
    check(strcmp(active_url(browser), expected) == 0, "dom_url", active_url(browser));
    long shown_elements = evaluate_number(browser, "document.getElementById('counts').dataset.elements");
    char detail[256];
    snprintf(detail, sizeof detail, "page says %ld, inspected tab has %ld", shown_elements, element_count);
    check(shown_elements == element_count && element_count > 100, "dom_counts_every_element", detail);
    check(evaluate_number(browser, "document.querySelectorAll('details').length") > 50, "dom_tree_is_collapsible",
          evaluate(browser, "document.querySelectorAll('details').length"));
    check(strstr(evaluate(browser, "[...document.querySelectorAll('.tag')].map(e => e.textContent).join(' ')"), "<table") != NULL,
          "dom_rows_name_tags", evaluate(browser, "document.body.textContent.slice(0, 300)"));
    // Computed style per node: <body> on HN is a block with Verdana-sized text.
    char *body_style = evaluate(browser, "[...document.querySelectorAll('summary')].find(s => s.querySelector('.tag') && "
                                         "s.querySelector('.tag').textContent.startsWith('<body')).querySelector('.style').textContent");
    check(strstr(body_style, "block") != NULL && strstr(body_style, "px") != NULL, "dom_body_has_computed_style", body_style);
    check_fits(browser, "dom");
    check_no_uncaught(browser, "dom");

    // A subtree: node= roots the tree there.
    long table_node = evaluate_number(browser, "[...document.querySelectorAll('summary')].find(s => s.querySelector('.tag') && "
                                               "s.querySelector('.tag').textContent.startsWith('<table')).dataset.node");
    char url[512];
    snprintf(url, sizeof url, "about:dom?tab=%u&node=%ld", inspected, table_node);
    typed(&host, url);
    check(strstr(evaluate(browser, "document.querySelector('summary .tag') && document.querySelector('summary .tag').textContent"), "<table")
              != NULL,
          "dom_subtree_roots_at_node", evaluate(browser, "document.body.textContent.slice(0, 300)"));

    typed(&host, "about:layout");
    long boxes = evaluate_number(browser, "document.getElementById('counts').dataset.boxes");
    long rows = evaluate_number(browser, "document.querySelectorAll('tr.box').length");
    snprintf(detail, sizeof detail, "boxes %ld rows %ld", boxes, rows);
    check(boxes > 100 && rows == boxes, "layout_row_per_box", detail);
    check(evaluate_number(browser, "document.getElementById('counts').dataset.width") == 412, "layout_at_inspected_width",
          evaluate(browser, "document.getElementById('counts').textContent"));
    check(evaluate_number(browser, "document.querySelectorAll('#wireframe div').length") > 10, "layout_wireframe",
          evaluate(browser, "document.querySelectorAll('#wireframe div').length"));
    check_fits(browser, "layout");
    check_no_uncaught(browser, "layout");

    typed(&host, "about:displaylist");
    long items = evaluate_number(browser, "document.getElementById('counts').dataset.items");
    long item_rows = evaluate_number(browser, "document.querySelectorAll('tr.item').length");
    snprintf(detail, sizeof detail, "page says %ld items (%ld rows), the inspected list has %u", items, item_rows, inspected_items);
    check(items == (long)inspected_items && item_rows == items, "displaylist_row_per_item", detail);
    char *kinds = evaluate(browser, "[...new Set([...document.querySelectorAll('tr.item td.kind')].map(e => e.textContent))].sort().join(',')");
    check(strstr(kinds, "TEXT") && strstr(kinds, "RECT") && strstr(kinds, "LINK"), "displaylist_kinds", kinds);
    check(evaluate_number(browser, "document.querySelectorAll('tr.item td.clip').length") == item_rows, "displaylist_clip_column", NULL);
    check_fits(browser, "displaylist");
    check_no_uncaught(browser, "displaylist");

    typed(&host, "about:memory");
    char *lifetimes = evaluate(browser, "[...new Set([...document.querySelectorAll('tr.arena td.lifetime')].map(e => e.textContent))].join(',')");
    check(strstr(lifetimes, "process") && strstr(lifetimes, "tab") && strstr(lifetimes, "page") && strstr(lifetimes, "request"),
          "memory_every_lifetime", lifetimes);
    check(evaluate_number(browser, "[...document.querySelectorAll('tr.arena')].filter(r => r.dataset.highWater > 0).length") >= 4,
          "memory_high_water", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    snprintf(url, sizeof url, "[...document.querySelectorAll('tr.arena')].filter(r => r.dataset.tab == '%u' && "
                              "r.querySelector('td.lifetime').textContent == 'page').length",
             inspected);
    check(evaluate_number(browser, url) >= 1, "memory_inspected_page_arena", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "memory");
    check_no_uncaught(browser, "memory");

    BrowserCounters counters;
    browser_counters(browser, &counters);
    typed(&host, "about:fetch");
    long started = evaluate_number(browser, "document.querySelector('#summary tr[data-key=started] td').textContent");
    snprintf(detail, sizeof detail, "page %ld, counters %llu", started, (unsigned long long)counters.fetches);
    check(started == (long)counters.fetches && started >= 2, "fetch_requests_started", detail);
    check(evaluate_number(browser, "document.querySelector('#summary tr[data-key=bytes] td').textContent") > 1000, "fetch_bytes_received",
          evaluate(browser, "document.getElementById('summary').textContent"));
    check(strcmp(evaluate(browser, "document.querySelector('#summary tr[data-key=in_use] td').textContent"), "0") == 0, "fetch_none_in_flight",
          evaluate(browser, "document.getElementById('summary').textContent"));
    check(evaluate(browser, "document.querySelector('#summary tr[data-key=cancelled] td')")[0] != 0, "fetch_cancelled_row", NULL);
    check_fits(browser, "fetch");
    check_no_uncaught(browser, "fetch");

    typed(&host, "about:scriptcache");
    check(strstr(evaluate(browser, "document.body.textContent"), "no bytecode cache") != NULL, "scriptcache_none_without_directory",
          evaluate(browser, "document.body.textContent.slice(0, 400)"));
    check_fits(browser, "scriptcache");

    typed(&host, "about:workers");
    check(strstr(evaluate(browser, "document.querySelector('h1').textContent"), "about:workers") != NULL
              && evaluate_number(browser, "document.querySelectorAll('#workers').length") == 1,
          "workers_page", evaluate(browser, "document.body.textContent.slice(0, 400)"));
    check_fits(browser, "workers");

    typed(&host, "about:timing");
    check(evaluate_number(browser, "document.querySelector('tr[data-key=layout_passes] td').textContent") > 0, "timing_layout_passes",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(evaluate(browser, "document.querySelector('#summary tr[data-key=first_paint] td')")[0] != 0, "timing_inspected_first_paint",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "timing");
    check_no_uncaught(browser, "timing");

    typed(&host, "about:log");
    check(strstr(evaluate(browser, "[...document.querySelectorAll('tr.entry')].map(r => r.textContent).join('\\n')"), "about-log-probe") != NULL,
          "log_shows_entries", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "log");
    check_no_uncaught(browser, "log");

    // Navigation rules: links between about: pages are followed (the skin's nearby-link path),
    // a typed about:blank is the empty page, an unknown page says so, an explicit tab= wins.
    browser_post_tap(browser, 5, 99999, "about:memory");
    host_run_until_loaded(&host, 10000);
    check(strncmp(active_url(browser), "about:memory", 12) == 0, "about_link_followed_from_about_page", active_url(browser));
    typed(&host, "about:nothing-here");
    check(strstr(evaluate(browser, "document.body.textContent"), "no about: page") != NULL, "unknown_about_page",
          evaluate(browser, "document.body.textContent.slice(0, 300)"));
    snprintf(url, sizeof url, "about:dom?tab=%u", viewer);
    typed(&host, url);
    check(strcmp(active_url(browser), url) == 0 && strstr(evaluate(browser, "document.getElementById('inspected').textContent"), "about:") != NULL,
          "explicit_tab_wins", evaluate(browser, "document.getElementById('inspected') && document.getElementById('inspected').textContent"));
    typed(&host, "about:dom?tab=999");
    check(strstr(evaluate(browser, "document.body.textContent"), "no tab 999") != NULL, "missing_tab_said",
          evaluate(browser, "document.body.textContent.slice(0, 300)"));
    browser_post_navigate(browser, "about:timing", 12);
    host_run_until_loaded(&host, 10000);
    check(strncmp(active_url(browser), "about:timing", 12) == 0, "navigate_post_takes_about", active_url(browser));
    typed(&host, "about:blank");
    check(strcmp(active_url(browser), "about:blank") == 0 && evaluate_number(browser, "document.body ? document.body.childNodes.length : 0") == 0,
          "about_blank_is_empty", active_url(browser));

    // Only looking: the inspected page draws exactly what it drew before.
    size_t after_length = 0;
    const char *after = browser_layout(browser, inspected, 412, &after_length);
    check(after && after_length == before_length && memcmp(after, before, before_length) == 0, "inspected_display_list_unchanged", NULL);
    arena_count = js_tab_arenas(browser_tab_js(browser, inspected), arenas, 16);
    size_t page_pushed_after = 0;
    for (uint32_t index = 0; index < arena_count && index < 16; index++)
        page_pushed_after += strcmp(arenas[index].lifetime, "page") == 0 ? arenas[index].arena->pushed_bytes : 0;
    snprintf(detail, sizeof detail, "page arenas handed out %zu bytes before, %zu after", page_pushed_before, page_pushed_after);
    check(page_pushed_after == page_pushed_before, "inspected_page_arena_untouched", detail);
    check(strtol(evaluate_in(browser, inspected, "document.getElementsByTagName('*').length"), NULL, 10) == element_count, "inspected_dom_unchanged",
          NULL);
    free(before);

    // A web page cannot send the user to an about: page.
    char inspected_id[16];
    snprintf(inspected_id, sizeof inspected_id, "%u", inspected);
    browser_post_command(browser, "tab.switch", inspected_id, strlen(inspected_id));
    host_run_for(&host, 50);
    browser_post_tap(browser, 5, 99999, "about:dom");
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, inspected), "Hacker News") == 0 && console_has(browser, inspected, "[link not followed: about:dom]"),
          "web_page_link_to_about_refused", browser_tab_title(browser, inspected));

    // Typed into the tab whose page it inspects (nothing active before it): the page it
    // replaces is the one shown.
    stop(&host);
    browser = start(&host, NULL, 1);
    typed(&host, "example.com");
    typed(&host, "about:dom");
    check(strcmp(active_url(browser), "about:dom?tab=1") == 0, "same_tab_url", active_url(browser));
    check(strstr(evaluate(browser, "document.getElementById('inspected').textContent"), "Example Domain") != NULL,
          "same_tab_inspects_the_page_it_replaces", evaluate(browser, "document.body.textContent.slice(0, 300)"));
    browser_post_command(browser, "back", "", 0);
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Example Domain") == 0, "back_from_about_page", active_url(browser));
    stop(&host);
}

// With a bytecode cache: entries on disk, hits and misses, the writer's queue.
static void script_cache_cases(void)
{
    char directory[] = "/tmp/test-about-cache-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "scriptcache_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, directory, 1);
    typed(&host, "https://www.wikipedia.org/");
    // Let the writer thread write what the first visit compiled.
    host_run_for(&host, 500);
    usleep(300 * 1000);
    browser_post_command(browser, "tab.new", "", 0);
    host_run_for(&host, 50);
    typed(&host, "about:scriptcache");
    long misses = evaluate_number(browser, "document.querySelector('#summary tr[data-key=misses] td').textContent");
    check(misses >= 1, "scriptcache_misses", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(strstr(evaluate(browser, "[...document.querySelectorAll('tr.entry')].map(r => r.textContent).join('\\n')"), "index-43aa8c7b47.js") != NULL,
          "scriptcache_entries_name_urls", evaluate(browser, "document.body.textContent.slice(0, 800)"));
    check(evaluate(browser, "document.querySelector('#summary tr[data-key=queued] td')")[0] != 0, "scriptcache_writer_queue_row", NULL);
    check_fits(browser, "scriptcache_entries");
    check_no_uncaught(browser, "scriptcache");
    stop(&host);
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

static int title_is_answer(HostPlatform *host, void *opaque)
{
    (void)opaque;
    const char *title = browser_tab_title(host->browser, 1);
    return title && strcmp(title, "answer 42") == 0;
}

// A page with a running worker: about:workers lists it from the page's handle, and after
// terminate() says the handle let go.
static void worker_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, NULL, 0);
    char path[1024];
    snprintf(path, sizeof path, "%s/about/worker.html", fixtures);
    host_platform_add_fixture(&host, "https://worker.test/", path);
    typed(&host, "https://worker.test/");
    host_run_until(&host, title_is_answer, NULL, 10000);
    check(strcmp(browser_tab_title(browser, 1), "answer 42") == 0, "worker_page_runs", browser_tab_title(browser, 1));
    browser_post_command(browser, "tab.new", "", 0);
    host_run_for(&host, 50);
    typed(&host, "about:workers");
    char *rows = evaluate(browser, "[...document.querySelectorAll('tr.worker')].map(r => r.dataset.state + ' ' + r.textContent).join('\\n')");
    check(strstr(rows, "running") && strstr(rows, "doubler") && strstr(rows, "blob:"), "workers_lists_running_worker", rows);
    check(evaluate_number(browser, "document.querySelector('#summary tr[data-key=threads] td').textContent") == 1, "workers_counts_threads",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "workers_list");
    check_no_uncaught(browser, "workers");
    evaluate_in(browser, 1, "worker.terminate()");
    host_run_for(&host, 200);
    browser_post_command(browser, "reload", "", 0);
    host_run_until_loaded(&host, 10000);
    rows = evaluate(browser, "[...document.querySelectorAll('tr.worker')].map(r => r.dataset.state).join(',')");
    check(strcmp(rows, "let-go") == 0, "workers_terminated_let_go", rows);
    stop(&host);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    prelude = read_file(prelude_path, &prelude_length);
    if (!prelude)
        printf("  (no prelude at %s: pages run without web globals)\n", prelude_path);
    char directory[1024];
    snprintf(directory, sizeof directory, "%.*s", (int)(strrchr(prelude_path, '/') ? strrchr(prelude_path, '/') - prelude_path : 1),
             strrchr(prelude_path, '/') ? prelude_path : ".");
    for (uint32_t index = 0; index < BROWSER_PRELUDE_MODULE_COUNT; index++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/%s.js", directory, browser_prelude_modules[index]);
        size_t length = 0;
        char *source = read_file(path, &length);
        if (!source)
            continue;
        modules[module_count].name = browser_prelude_modules[index];
        modules[module_count].source = source;
        modules[module_count].length = length;
        module_count++;
    }
    page_cases();
    script_cache_cases();
    worker_cases();
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("about");
}
