// The about: pages (#84, #104): each is one source's rows drawn by the one table as HTML (no
// network, no platform call) and rendered by the engine itself. Rows are .row elements with
// data-name and data-value; a row with children is a <details>. Each case opens a page
// from a second tab over a fixture page in the first and asserts the rows a reader would look
// for; the last case proves the pages only look: the inspected page's display list is
// byte-identical before and after all of them were opened.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "host_platform.h"
#include "layout.h"
#include "selector.h"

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
static Browser *start_with_files(HostPlatform *host, const char *cache_directory, int virtual_clock, const char *files_directory)
{
    host_platform_init(host, virtual_clock);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.cache_directory = cache_directory;
    config.files_directory = files_directory;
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

static Browser *start(HostPlatform *host, const char *cache_directory, int virtual_clock)
{
    return start_with_files(host, cache_directory, virtual_clock, NULL);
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
    long shown_elements = evaluate_number(browser, "document.querySelector('.row[data-name=elements]').dataset.value");
    char detail[256];
    snprintf(detail, sizeof detail, "page says %ld, inspected tab has %ld", shown_elements, element_count);
    check(shown_elements == element_count && element_count > 100, "dom_counts_every_element", detail);
    check(evaluate_number(browser, "document.querySelectorAll('details').length") > 50, "dom_tree_is_collapsible",
          evaluate(browser, "document.querySelectorAll('details').length"));
    check(strstr(evaluate(browser, "[...document.querySelectorAll('.row')].map(e => e.dataset.name).join(' ')"), "<table") != NULL,
          "dom_rows_name_tags", evaluate(browser, "document.body.textContent.slice(0, 300)"));
    // Computed style per node: <body> on HN is a block with Verdana-sized text.
    char *body_style = evaluate(browser, "[...document.querySelectorAll('.row')].find(r => r.dataset.name.startsWith('<body')).dataset.value");
    check(strstr(body_style, "block") != NULL && strstr(body_style, "px") != NULL, "dom_body_has_computed_style", body_style);
    check_fits(browser, "dom");
    check_no_uncaught(browser, "dom");

    // A subtree: node= roots the tree there.
    long table_node = evaluate_number(browser, "/#(\\d+)$/.exec([...document.querySelectorAll('.row')].find(r => r.dataset.name.startsWith('<table')).dataset.name)[1]");
    char url[512];
    snprintf(url, sizeof url, "about:dom?tab=%u&node=%ld", inspected, table_node);
    typed(&host, url);
    check(strstr(evaluate(browser, "[...document.querySelectorAll('#rows .row')].find(r => r.dataset.depth == '0' && r.dataset.name.startsWith('<')).dataset.name"), "<table")
              != NULL,
          "dom_subtree_roots_at_node", evaluate(browser, "document.body.textContent.slice(0, 300)"));

    typed(&host, "about:layout");
    long boxes = evaluate_number(browser, "document.querySelector('.row[data-name=boxes]').dataset.value");
    long rows = evaluate_number(browser, "document.querySelector('.row[data-name=\\'box list\\']').querySelectorAll('.row').length");
    snprintf(detail, sizeof detail, "boxes %ld rows %ld", boxes, rows);
    check(boxes > 100 && rows == boxes, "layout_row_per_box", detail);
    check(evaluate_number(browser, "document.querySelector('.row[data-name=width]').dataset.value") == 412, "layout_at_inspected_width",
          evaluate(browser, "document.body.textContent.slice(0, 400)"));
    // #104: the wireframe went with the per-page HTML (a geometry visualizer is a later phase's).
    check_fits(browser, "layout");
    check_no_uncaught(browser, "layout");

    typed(&host, "about:displaylist");
    long items = evaluate_number(browser, "document.querySelector('.row[data-name=items]').dataset.value");
    long item_rows = evaluate_number(browser, "document.querySelector('.row[data-name=\\'item list\\']').querySelectorAll('.row').length");
    snprintf(detail, sizeof detail, "page says %ld items (%ld rows), the inspected list has %u", items, item_rows, inspected_items);
    check(items == (long)inspected_items && item_rows == items, "displaylist_row_per_item", detail);
    char *kinds = evaluate(browser, "[...document.querySelector('.row[data-name=\\'per kind\\']').querySelectorAll('.row')].map(e => e.dataset.name).sort().join(',')");
    check(strstr(kinds, "TEXT") && strstr(kinds, "RECT") && strstr(kinds, "LINK"), "displaylist_kinds", kinds);
    check(evaluate_number(browser, "[...document.querySelector('.row[data-name=\\'item list\\']').querySelectorAll('.row')].filter(r => r.dataset.value.includes(' clip ')).length") == item_rows,
          "displaylist_clip_column", NULL);
    check_fits(browser, "displaylist");
    check_no_uncaught(browser, "displaylist");

    typed(&host, "about:memory");
    char *lifetimes = evaluate(browser, "[...new Set([...document.querySelectorAll('.row')].filter(r => r.dataset.value && r.dataset.value.includes(' peak')).map(r => r.dataset.name.split(':')[0]))].join(',')");
    check(strstr(lifetimes, "process") && strstr(lifetimes, "tab") && strstr(lifetimes, "page") && strstr(lifetimes, "request"),
          "memory_every_lifetime", lifetimes);
    check(evaluate_number(browser, "[...document.querySelectorAll('.row')].filter(r => r.dataset.value && r.dataset.value.includes(' peak') && !r.dataset.value.includes(' 0 B peak')).length") >= 4,
          "memory_high_water", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    snprintf(url, sizeof url, "[...document.querySelector('.row[data-name=\\'tab %u\\']').querySelectorAll('.row')].filter(r => "
                              "r.dataset.name.startsWith('page:')).length",
             inspected);
    check(evaluate_number(browser, url) >= 1, "memory_inspected_page_arena", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "memory");
    check_no_uncaught(browser, "memory");

    BrowserCounters counters;
    browser_counters(browser, &counters);
    typed(&host, "about:fetch");
    long started = evaluate_number(browser, "document.querySelector('.row[data-name=started]').dataset.value");
    snprintf(detail, sizeof detail, "page %ld, counters %llu", started, (unsigned long long)counters.fetches);
    check(started == (long)counters.fetches && started >= 2, "fetch_requests_started", detail);
    check(evaluate_number(browser, "document.querySelector('.row[data-name=\\'body bytes received\\']').dataset.value") > 1000, "fetch_bytes_received",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(strcmp(evaluate(browser, "document.querySelector('.row[data-name=\\'in flight\\']').dataset.value"), "0") == 0, "fetch_none_in_flight",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(evaluate(browser, "document.querySelector('.row[data-name=cancelled]')")[0] != 0, "fetch_cancelled_row", NULL);
    check_fits(browser, "fetch");
    check_no_uncaught(browser, "fetch");

    typed(&host, "about:scriptcache");
    check(strstr(evaluate(browser, "document.body.textContent"), "no bytecode cache") != NULL, "scriptcache_none_without_directory",
          evaluate(browser, "document.body.textContent.slice(0, 400)"));
    check_fits(browser, "scriptcache");

    typed(&host, "about:workers");
    check(strstr(evaluate(browser, "document.querySelector('h1').textContent"), "about:workers") != NULL
              && strstr(evaluate(browser, "document.getElementById('rows').textContent"), "No page has started a worker") != NULL,
          "workers_page", evaluate(browser, "document.body.textContent.slice(0, 400)"));
    check_fits(browser, "workers");

    typed(&host, "about:timing");
    check(evaluate_number(browser, "document.querySelector('.row[data-name=\\'layout passes\\']').dataset.value") > 0, "timing_layout_passes",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(evaluate(browser, "document.querySelector('.row[data-name=\\'navigation to first paint\\']')")[0] != 0, "timing_inspected_first_paint",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "timing");
    check_no_uncaught(browser, "timing");

    typed(&host, "about:log");
    check(strstr(evaluate(browser, "document.querySelector('.row[data-name=entries]').textContent"), "about-log-probe") != NULL,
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
    long misses = evaluate_number(browser, "document.querySelector('.row[data-name=misses]').dataset.value");
    check(misses >= 1, "scriptcache_misses", evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check(strstr(evaluate(browser, "[...document.querySelectorAll('.row')].map(r => r.dataset.name).join('\\n')"), "index-43aa8c7b47.js") != NULL,
          "scriptcache_entries_name_urls", evaluate(browser, "document.body.textContent.slice(0, 800)"));
    check(evaluate(browser, "document.querySelector('.row[data-name=queued]')")[0] != 0, "scriptcache_writer_queue_row", NULL);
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
    char *rows = evaluate(browser, "[...document.querySelectorAll('.row')].filter(r => r.dataset.name.includes(' worker #')).map(r => r.dataset.value + ' ' + r.textContent).join('\\n')");
    check(strstr(rows, "running") && strstr(rows, "doubler") && strstr(rows, "blob:"), "workers_lists_running_worker", rows);
    check(evaluate_number(browser, "document.querySelector('.row[data-name=\\'worker threads alive in the process\\']').dataset.value") == 1, "workers_counts_threads",
          evaluate(browser, "document.body.textContent.slice(0, 600)"));
    check_fits(browser, "workers_list");
    check_no_uncaught(browser, "workers");
    evaluate_in(browser, 1, "worker.terminate()");
    host_run_for(&host, 200);
    browser_post_command(browser, "reload", "", 0);
    host_run_until_loaded(&host, 10000);
    rows = evaluate(browser, "[...document.querySelectorAll('.row')].filter(r => r.dataset.name.includes(' worker #')).map(r => r.dataset.value).join(',')");
    check(strcmp(rows, "let go (terminated, closed or ended)") == 0, "workers_terminated_let_go", rows);
    stop(&host);
}

// ---- about:config (#103) --------------------------------------------------------------------------
//
// The page runs no JavaScript: that is part of what protects it. So these cases read its document
// from C and drive it the way a user does: a tap on a box, the whole text of the focused field, a
// choice in a select. Settings are read back from the core (browser_config_value) and config.txt.

static SelectorList query_list;

static Document *active_document(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    return tab && tab->js ? js_tab_document(tab->js) : NULL;
}

static uint32_t query(Browser *browser, const char *selector)
{
    Document *document = active_document(browser);
    if (!document || selector_parse(selector, strlen(selector), &query_list) != 0)
        return NODE_NONE;
    return selector_query_first(document, &query_list, DOCUMENT_NODE_INDEX);
}

static uint32_t query_count(Browser *browser, const char *selector)
{
    Document *document = active_document(browser);
    if (!document || selector_parse(selector, strlen(selector), &query_list) != 0)
        return 0;
    uint32_t count = 0;
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node))
        count += document->nodes[node].kind == NODE_ELEMENT && selector_matches(document, &query_list, node);
    return count;
}

// The text under the first match, whitespace runs as one space; "" when nothing matches.
static char *text_of(Browser *browser, const char *selector)
{
    static char text[16384];
    text[0] = 0;
    uint32_t node = query(browser, selector);
    Document *document = active_document(browser);
    if (node == NODE_NONE)
        return text;
    size_t length = 0;
    char *content = document_text_content(document, node, &length);
    size_t used = 0;
    int space = 1;
    for (size_t at = 0; content && at < length && used + 1 < sizeof text; at++) {
        int is_space = (unsigned char)content[at] <= 0x20;
        if (is_space && space)
            continue;
        text[used++] = is_space ? ' ' : content[at];
        space = is_space;
    }
    text[used] = 0;
    if (content)
        document_release(document, content);
    return text;
}

static const char *attribute_of(Browser *browser, const char *selector, const char *name)
{
    static char value[1024];
    value[0] = 0;
    uint32_t node = query(browser, selector);
    size_t length = 0;
    const char *found = node != NODE_NONE ? document_attribute(active_document(browser), node, name, &length) : NULL;
    if (found)
        snprintf(value, sizeof value, "%.*s", (int)length, found);
    return value;
}

// A tap in the middle of the first match's box, then the core runs until the tab is quiet.
static int tap_on(HostPlatform *host, const char *selector)
{
    Browser *browser = host->browser;
    uint32_t node = query(browser, selector);
    BrowserTab *tab = browser_active(browser);
    float box[4];
    if (node == NODE_NONE ||
        !layout_find_box(active_document(browser), &browser->metrics, browser_layout_width(browser, tab), browser->frame, node, box)) {
        printf("  (nothing to tap at %s)\n", selector);
        return 0;
    }
    browser_post_tap(browser, box[0] + box[2] / 2, box[1] + box[3] / 2, NULL);
    host_run_for(host, 50);
    host_run_until_loaded(host, 10000);
    return 1;
}

// What the skin does when the user types into a field: focus it, then post its whole text.
static void type_into(HostPlatform *host, const char *selector, const char *text)
{
    tap_on(host, selector);
    uint16_t units[512];
    size_t count = 0;
    for (; text[count] && count < 512; count++)
        units[count] = (uint8_t)text[count];
    browser_post_edit(host->browser, units, count, (int32_t)count, -1, -1);
    host_run_for(host, 50);
}

// The skin's select list: the option whose value is value, by its index among the options.
static int choose(HostPlatform *host, const char *selector, const char *value)
{
    Browser *browser = host->browser;
    uint32_t select = query(browser, selector);
    Document *document = active_document(browser);
    int32_t index = 0;
    for (uint32_t node = select; select != NODE_NONE && node != NODE_NONE; node = document_next_in_subtree(document, select, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_OPTION)
            continue;
        size_t length = 0;
        const char *option = document_attribute(document, node, "value", &length);
        if (option && length == strlen(value) && memcmp(option, value, length) == 0) {
            tap_on(host, selector);
            browser_post_choose_option(browser, select, index);
            host_run_for(host, 50);
            return 1;
        }
        index++;
    }
    printf("  (no option %s in %s)\n", value, selector);
    return 0;
}

static char *config_file(Browser *browser, const char *directory)
{
    file_writer_flush(&browser->writer);
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    size_t length = 0;
    char *text = read_file(path, &length);
    return text;
}

static const char *setting(Browser *browser, const char *key)
{
    const char *value = browser_config_value(browser, key, 0, NULL);
    return value ? value : "(none)";
}

// A loopback server for what fixtures cannot say: a redirect whose Location is an about: URL.
static int redirect_listener = -1;
static int redirect_port;

static void *redirect_serve(void *argument)
{
    (void)argument;
    for (;;) {
        int connection = accept(redirect_listener, NULL, NULL);
        if (connection < 0)
            return NULL;
        char request[4096];
        ssize_t count = recv(connection, request, sizeof request - 1, 0);
        request[count > 0 ? count : 0] = 0;
        int temporary = strstr(request, "GET /307") != NULL;
        char answer[512];
        int length = snprintf(answer, sizeof answer,
                              "HTTP/1.1 %s\r\nLocation: about:config?tab=1&op=set&scope=global&key=javascript&value=off\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n",
                              temporary ? "307 Temporary Redirect" : "302 Found");
        send(connection, answer, (size_t)length, MSG_NOSIGNAL);
        close(connection);
    }
}

static int redirect_server_start(void)
{
    redirect_listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(redirect_listener, (struct sockaddr *)&address, sizeof address) != 0 || listen(redirect_listener, 16) != 0)
        return -1;
    socklen_t length = sizeof address;
    getsockname(redirect_listener, (struct sockaddr *)&address, &length);
    redirect_port = ntohs(address.sin_port);
    pthread_t thread;
    pthread_create(&thread, NULL, redirect_serve, NULL);
    pthread_detach(thread);
    return 0;
}

static char *make_directory(const char *pattern)
{
    static char directories[4][64];
    static int used;
    char *directory = directories[used++ % 4];
    snprintf(directory, 64, "%s", pattern);
    return mkdtemp(directory);
}

static void remove_directory(const char *directory)
{
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// What the page shows: every key with where its value came from, the overrides grouped by site,
// the file and its errors; and that nothing runs inside it.
// A setting's row in about:config (#104: the one table's rows): its value, and where it came from.
static const char *key_row(const char *key)
{
    static char selector[160];
    snprintf(selector, sizeof selector, "details.row[data-name=settings] details.row[data-name=\"%s\"]", key);
    return selector;
}

static const char *key_from(Browser *browser, const char *key)
{
    char selector[200];
    snprintf(selector, sizeof selector, "%s .row[data-name=from]", key_row(key));
    return attribute_of(browser, selector, "data-value");
}

static void config_view_cases(void)
{
    char *directory = make_directory("/tmp/test-about-config-XXXXXX");
    if (!directory) {
        check(0, "config_directory", NULL);
        return;
    }
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs("config 1\n# the user's own comment\nglobal workers off\nsite ycombinator.com images off\nsite news.ycombinator.com ua chrome\n"
              "site example.com javascript off\nglobal search.template https://search.test/s?token=SECRET-TOKEN&q=%s\n",
              file);
        fclose(file);
    }
    HostPlatform host;
    Browser *browser = start_with_files(&host, NULL, 1, directory);
    typed(&host, "news.ycombinator.com");
    uint32_t inspected = browser_active_tab(browser);
    browser_post_command(browser, "config.set", "tab 1 script.cache off", 22);
    host_run_for(&host, 50);
    browser_post_command(browser, "settings", "", 0);
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    uint32_t viewer = browser_active_tab(browser);
    char expected[128];
    snprintf(expected, sizeof expected, "about:config?tab=%u", inspected);
    check(viewer != inspected && strcmp(active_url(browser), expected) == 0, "settings_command_opens_config", active_url(browser));
    check(strcmp(text_of(browser, "h1"), "about:config") == 0, "config_heading", text_of(browser, "body"));

    // Every key of the table, with its description and default.
    // Every key a page's settings use: the layout key (#104) is the panels', not a setting.
    uint32_t rows = query_count(browser, "details.row[data-name=settings] details.row");
    uint32_t settings = 0;
    int every_key = 1;
    for (uint32_t key = 0; key < CONFIG_KEY_COUNT; key++) {
        if (!(config_keys[key].scopes & (CONFIG_SCOPE_GLOBAL | CONFIG_SCOPE_SITE | CONFIG_SCOPE_TAB)))
            continue;
        settings++;
        every_key &= strstr(text_of(browser, key_row(config_keys[key].name)), config_keys[key].description) != NULL;
    }
    every_key &= rows == settings;
    char detail[512];
    snprintf(detail, sizeof detail, "%u key rows of %u", rows, settings);
    check(every_key, "config_lists_every_key_with_description", detail);

    // The value in effect for the inspected tab's site (news.ycombinator.com), and where it came from.
    int from_default = strcmp(key_from(browser, "javascript"), "the default") == 0 &&
                       strcmp(attribute_of(browser, key_row("javascript"), "data-value"), "on") == 0;
    int from_global = strcmp(key_from(browser, "workers"), "your global setting") == 0 &&
                      strcmp(attribute_of(browser, key_row("workers"), "data-value"), "off") == 0;
    int from_host = strstr(key_from(browser, "ua"), "(this exact host)") != NULL && strcmp(attribute_of(browser, key_row("ua"), "data-value"), "chrome") == 0;
    int from_domain = strstr(key_from(browser, "images"), "(the registrable domain)") != NULL &&
                      strcmp(attribute_of(browser, key_row("images"), "data-value"), "off") == 0;
    int from_tab = strcmp(key_from(browser, "script.cache"), "tab 1's entry") == 0 &&
                   strcmp(attribute_of(browser, key_row("script.cache"), "data-value"), "off") == 0;
    snprintf(detail, sizeof detail, "javascript %s | workers %s | ua %s | images %s | script.cache %s", key_from(browser, "javascript"),
             key_from(browser, "workers"), key_from(browser, "ua"), key_from(browser, "images"), key_from(browser, "script.cache"));
    check(from_default && from_global && from_host && from_domain && from_tab, "config_value_and_where_it_came_from", detail);
    check(strstr(key_from(browser, "images"), "ycombinator.com") != NULL && strstr(key_from(browser, "ua"), "news.ycombinator.com") != NULL,
          "config_names_the_site_entry", text_of(browser, key_row("images")));

    // Every site and tab entry, grouped by site.
    int grouped = query(browser, "details.row[data-name=\"site example.com\"]") != NODE_NONE &&
                  query(browser, "details.row[data-name=\"site news.ycombinator.com\"]") != NODE_NONE &&
                  query(browser, "details.row[data-name=\"site ycombinator.com\"]") != NODE_NONE &&
                  query(browser, "details.row[data-name=\"site example.com\"] form[data-scope=site][data-target=\"example.com\"][data-key=javascript]") != NODE_NONE &&
                  query(browser, "form[data-scope=tab][data-target=\"1\"][data-key=\"script.cache\"]") != NODE_NONE;
    check(grouped, "config_overrides_grouped_by_site", text_of(browser, "details.row[data-name=\"site and tab entries\"]"));

    // The secret stays secret: neither the page's text nor any attribute holds the template.
    BrowserTab *tab = browser_active(browser);
    size_t html_length = 0;
    char *html = document_serialize_children(active_document(browser), DOCUMENT_NODE_INDEX, &html_length);
    check(html && !strstr(html, "SECRET-TOKEN") && strstr(text_of(browser, key_row("search.template")), "hidden") != NULL,
          "config_template_never_shown", text_of(browser, key_row("search.template")));
    if (html)
        document_release(active_document(browser), html);

    // The file's path; and nothing runs in the page: no engine, so the console cannot either.
    check(strstr(text_of(browser, "details.row[data-name=\"the file\"]"), path) != NULL, "config_names_the_file",
          text_of(browser, "details.row[data-name=\"the file\"]"));
    check(tab && strcmp(evaluate(browser, "1 + 1"), "JavaScript is off for this site") == 0, "config_page_has_no_javascript", evaluate(browser, "1 + 1"));
    check_fits(browser, "config");
    stop(&host);

    // A file that does not parse: kept as config.bad, and about:config shows why (the error log's entry).
    file = fopen(path, "wb");
    if (file) {
        fputs("config 1\nsite example.com javascript maybe\n", file);
        fclose(file);
    }
    browser = start_with_files(&host, NULL, 1, directory);
    typed(&host, "about:config");
    check(query(browser, "details.row[data-name=\"the file\"] .row.k-gone") != NODE_NONE &&
              strstr(text_of(browser, "details.row[data-name=\"the file\"] .row.k-gone"), "javascript is on or off") != NULL &&
              strstr(text_of(browser, "details.row[data-name=\"the file\"]"), "config.bad") != NULL,
          "config_shows_parse_errors", text_of(browser, "details.row[data-name=\"the file\"]"));
    stop(&host);
    remove_directory(directory);
}

// Each edit through the page, as a user makes it; each lands in the core and in config.txt.
static void config_edit_cases(void)
{
    char *directory = make_directory("/tmp/test-about-config-edit-XXXXXX");
    if (!directory) {
        check(0, "config_edit_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start_with_files(&host, NULL, 1, directory);
    typed(&host, "example.com");
    browser_post_command(browser, "settings", "", 0);
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    const char *url = active_url(browser);
    char page[128];
    snprintf(page, sizeof page, "%s", url);
    uint32_t history = 0;
    BrowserTab *viewer = browser_active(browser);
    history = viewer ? viewer->history_count : 0;

    // Set: an enumerated key offers its choices as buttons.
    tap_on(&host, "form[data-op=set][data-scope=global][data-key=javascript] input[type=submit][value=off]");
    char *file = config_file(browser, directory);
    check(strcmp(setting(browser, "javascript"), "off") == 0 && file && strstr(file, "\nglobal javascript off\n"), "config_edit_set",
          file ? file : setting(browser, "javascript"));
    free(file);
    check(strcmp(active_url(browser), page) == 0 && viewer->history_count == history, "config_edit_redraws_in_place", active_url(browser));
    check(strcmp(attribute_of(browser, "#outcome", "data-outcome"), "saved") == 0 &&
              strcmp(attribute_of(browser, key_row("javascript"), "data-value"), "off") == 0,
          "config_edit_set_shown", text_of(browser, "#outcome"));

    // Reset to default: the user's global entry goes.
    tap_on(&host, "form[data-op=remove][data-scope=global][data-key=javascript] input[type=submit]");
    file = config_file(browser, directory);
    check(strcmp(setting(browser, "javascript"), "on") == 0 && file && !strstr(file, "javascript") &&
              strcmp(key_from(browser, "javascript"), "the default") == 0,
          "config_edit_reset", file ? file : "(no file)");
    free(file);

    // Add a site override: host, key and value typed or chosen.
    type_into(&host, "#add input[name=target]", "news.ycombinator.com");
    choose(&host, "#add select[name=key]", "images");
    type_into(&host, "#add input[name=value]", "off");
    tap_on(&host, "#add input[type=submit]");
    file = config_file(browser, directory);
    check(file && strstr(file, "\nsite news.ycombinator.com images off\n") &&
              strcmp(browser_config_value(browser, "images", 0, "news.ycombinator.com"), "off") == 0 &&
              query(browser, "form[data-scope=site][data-target=\"news.ycombinator.com\"][data-key=images]") != NODE_NONE,
          "config_edit_add_site", file ? file : text_of(browser, "#outcome"));
    free(file);

    // Set an existing override's value in place.
    tap_on(&host, "form[data-op=set][data-target=\"news.ycombinator.com\"][data-key=images] input[type=submit][value=on]");
    file = config_file(browser, directory);
    check(file && strstr(file, "\nsite news.ycombinator.com images on\n") && !strstr(file, "images off"), "config_edit_set_site",
          file ? file : "(no file)");
    free(file);

    // Remove a site override.
    tap_on(&host, "form[data-op=remove][data-target=\"news.ycombinator.com\"][data-key=images] input[type=submit]");
    file = config_file(browser, directory);
    check(file && !strstr(file, "news.ycombinator.com") && query(browser, "form[data-target=\"news.ycombinator.com\"]") == NODE_NONE,
          "config_edit_remove_site", file ? file : "(no file)");
    free(file);

    // An invalid value is refused with config_parse_line's reason, and nothing changes.
    uint32_t generation = browser->config->generation;
    type_into(&host, "#add input[name=target]", "example.com");
    choose(&host, "#add select[name=key]", "javascript");
    type_into(&host, "#add input[name=value]", "maybe");
    tap_on(&host, "#add input[type=submit]");
    check(browser->config->generation == generation && strcmp(attribute_of(browser, "#outcome", "data-outcome"), "refused") == 0 &&
              strstr(text_of(browser, "#outcome"), "javascript is on or off, not 'maybe'") != NULL,
          "config_edit_invalid_refused_with_reason", text_of(browser, "#outcome"));
    // A host the grammar refuses, typed with markup: refused, and shown as text (escaped).
    type_into(&host, "#add input[name=target]", "<b>x</b>");
    type_into(&host, "#add input[name=value]", "on");
    tap_on(&host, "#add input[type=submit]");
    check(browser->config->generation == generation && strstr(text_of(browser, "#outcome"), "'<b>x</b>' is not a host") != NULL &&
              query(browser, "#outcome b") == NODE_NONE,
          "config_edit_bad_host_refused_escaped", text_of(browser, "#outcome"));

    // A text key: the field, never filled in with the secret, sets it.
    type_into(&host, "form[data-op=set][data-key=\"search.template\"] input[name=value]", "https://search.test/?q=%s&k=SECRET");
    tap_on(&host, "form[data-op=set][data-key=\"search.template\"] input[type=submit]");
    file = config_file(browser, directory);
    size_t html_length = 0;
    char *html = document_serialize_children(active_document(browser), DOCUMENT_NODE_INDEX, &html_length);
    check(file && strstr(file, "\nglobal search.template https://search.test/?q=%s&k=SECRET\n") && html && !strstr(html, "k=SECRET"),
          "config_edit_text_key_kept_secret", file ? file : "(no file)");
    if (html)
        document_release(active_document(browser), html);
    free(file);

    // The filter box: a GET of the page itself, keys and entries narrowed to the word.
    type_into(&host, "#filter input[name=filter]", "java");
    tap_on(&host, "#filter input[type=submit]");
    check(strstr(active_url(browser), "filter=java") != NULL && query_count(browser, "details.row[data-name=settings] details.row") == 1 &&
              query(browser, key_row("javascript")) != NODE_NONE,
          "config_filter", active_url(browser));
    stop(&host);
    remove_directory(directory);
}

// Every way a web page has to reach about:config, each with the fields about:config's own forms
// post. None may change a setting, show the page or read it. The last case is the control: the
// same edit made by the user on the page does change the setting, so the others are not
// vacuous.
static void config_security_cases(void)
{
    char *directory = make_directory("/tmp/test-about-config-attack-XXXXXX");
    if (!directory || redirect_server_start() != 0) {
        check(0, "config_security_setup", NULL);
        return;
    }
    char attack[1024];
    snprintf(attack, sizeof attack, "%s/about/config-attack.html", fixtures);
    HostPlatform host;
    Browser *browser = start_with_files(&host, NULL, 1, directory);
    host_platform_add_fixture(&host, "https://evil.test/", attack);
    // about:config open in a second tab the whole time: an attack must not borrow it.
    typed(&host, "https://evil.test/");
    uint32_t web = browser_active_tab(browser);
    browser_post_command(browser, "settings", "", 0);
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    uint32_t settings = browser_active_tab(browser);
    char web_id[16];
    snprintf(web_id, sizeof web_id, "%u", web);
    browser_post_command(browser, "tab.switch", web_id, strlen(web_id));
    host_run_for(&host, 50);
    uint32_t tabs = browser_tab_count(browser);

    // The page loaded (and its meta refresh did nothing).
    check(strcmp(browser_tab_title(browser, web), "Attacker") == 0 && strcmp(setting(browser, "javascript"), "on") == 0, "attack_page_loads",
          browser_tab_title(browser, web));

    tap_on(&host, "#link");
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0 &&
              (console_has(browser, web, "[link not followed: about:config") || console_has(browser, web, "[navigation refused: about:config")),
          "attack_link_refused", browser_tab_url(browser, web));
    // The skin's nearby-link path (a tap just beside the link).
    browser_post_tap(browser, 5, 99999, "about:config?tab=1&op=set&scope=global&key=javascript&value=off");
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0,
          "attack_nearby_link_refused", browser_tab_url(browser, web));

    tap_on(&host, "#post-submit");
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0 &&
              console_has(browser, web, "[form not submitted: action about:config"),
          "attack_form_post_refused", browser_tab_url(browser, web));
    tap_on(&host, "#get-submit");
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0,
          "attack_form_get_refused", browser_tab_url(browser, web));
    // The same fields posted to the page's own URL: an ordinary post of a web page.
    tap_on(&host, "#self-submit");
    check(strcmp(setting(browser, "javascript"), "on") == 0, "attack_same_fields_from_web_page_ignored", setting(browser, "javascript"));
    typed(&host, "https://evil.test/");
    evaluate(browser, "tryWrittenForm()");
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0,
          "attack_script_form_submit_refused", browser_tab_url(browser, web));

    typed(&host, "https://evil.test/");
    evaluate(browser, "location.href = edit");
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    int href_refused = strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0;
    evaluate(browser, "location.assign(edit)");
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    int assign_refused = strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0;
    evaluate(browser, "location.replace(edit)");
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    int replace_refused = strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0;
    check(strcmp(setting(browser, "javascript"), "on") == 0 && href_refused && assign_refused && replace_refused, "attack_location_refused",
          browser_tab_url(browser, web));

    typed(&host, "https://evil.test/");
    evaluate(browser, "tryOpen(); tryPush(); tryFetch(); tryXhr()");
    host_run_for(&host, 300);
    host_run_until_loaded(&host, 10000);
    evaluate(browser, "tryFrameRead()");
    char *results = evaluate(browser, "window.results.join(', ')");
    // #111: window.open exists now; from script with no tap it is a blocked popup (null), and
    // a tapped one still goes through url_resolve, which refuses about: URLs. The tab count is
    // the property under test.
    int opened = strstr(results, "open:object") != NULL || strstr(results, "open threw") != NULL;
    int pushed = strstr(results, "push threw SecurityError") != NULL;
    int fetched = (strstr(results, "fetch refused") || strstr(results, "fetch threw")) && !strstr(results, "fetch read");
    int requested = (strstr(results, "xhr refused") || strstr(results, "xhr threw")) && !strstr(results, "xhr read");
    int framed = strstr(results, "frame empty") != NULL;
    check(opened && browser_tab_count(browser) == tabs, "attack_window_open_refused", results);
    check(pushed && strncmp(browser_tab_url(browser, web), "https://evil.test/", 18) == 0, "attack_push_state_refused", results);
    check(fetched && requested, "attack_cannot_read_config", results);
    check(framed, "attack_cannot_frame_config", results);
    check(strcmp(setting(browser, "javascript"), "on") == 0, "attack_scripts_changed_nothing", setting(browser, "javascript"));

    // Loopback for the redirect server; the attack page itself is a fixture.
    host.fixtures_only = 0;
    char redirect[128];
    snprintf(redirect, sizeof redirect, "http://127.0.0.1:%d/302", redirect_port);
    browser_post_navigate(browser, redirect, strlen(redirect));
    host_run_until_loaded(&host, 10000);
    int found_refused = strncmp(browser_tab_url(browser, web), "about:", 6) != 0;
    snprintf(redirect, sizeof redirect, "http://127.0.0.1:%d/307", redirect_port);
    browser_post_navigate(browser, redirect, strlen(redirect));
    host_run_until_loaded(&host, 10000);
    int temporary_refused = strncmp(browser_tab_url(browser, web), "about:", 6) != 0;
    check(strcmp(setting(browser, "javascript"), "on") == 0 && found_refused && temporary_refused, "attack_redirect_refused",
          browser_tab_url(browser, web));
    host.fixtures_only = 1;

    // A URL carrying edit fields, typed by the user, only shows the page: no URL edits.
    typed(&host, "about:config?tab=1&op=set&scope=global&key=javascript&value=off");
    check(strcmp(setting(browser, "javascript"), "on") == 0 && strncmp(active_url(browser), "about:config?tab=1", 18) == 0 &&
              strstr(active_url(browser), "op=") == NULL,
          "config_url_cannot_edit", active_url(browser));
    char *file = config_file(browser, directory);
    check(!file || !strstr(file, "javascript"), "attacks_wrote_nothing", file);
    free(file);

    // In the tab that shows about:config: script typed into its console cannot run there.
    char settings_id[16];
    snprintf(settings_id, sizeof settings_id, "%u", settings);
    browser_post_command(browser, "tab.switch", settings_id, strlen(settings_id));
    host_run_for(&host, 50);
    const char *console_submit = "document.querySelector('form[data-op=set] input[value=off]').click()";
    browser_post_console_line(browser, console_submit, strlen(console_submit));
    host_run_for(&host, 50);
    host_run_until_loaded(&host, 10000);
    check(strcmp(setting(browser, "javascript"), "on") == 0, "attack_console_in_config_tab_runs_nothing", setting(browser, "javascript"));

    // The same tab, after it went from about:config to a web page: that page's post of the
    // same fields is a web page's post (show() cleared the about:config page it had).
    typed(&host, "https://evil.test/");
    tap_on(&host, "#self-submit");
    check(strcmp(setting(browser, "javascript"), "on") == 0, "attack_after_config_in_same_tab_ignored", setting(browser, "javascript"));

    // The control: back to about:config, and the user's own tap on the page does change it.
    for (int step = 0; step < 3 && strncmp(active_url(browser), "about:config", 12) != 0; step++) {
        browser_post_command(browser, "back", "", 0);
        host_run_for(&host, 50);
        host_run_until_loaded(&host, 10000);
    }
    check(strncmp(active_url(browser), "about:config", 12) == 0, "config_back_to_page", active_url(browser));
    tap_on(&host, "form[data-op=set][data-scope=global][data-key=javascript] input[type=submit][value=off]");
    check(strcmp(setting(browser, "javascript"), "off") == 0, "config_control_user_edit_works", setting(browser, "javascript"));
    stop(&host);
    remove_directory(directory);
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
    config_view_cases();
    config_edit_cases();
    config_security_cases();
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("about");
}
