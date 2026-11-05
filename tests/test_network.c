// The network log (#112): a page served from a server in this process makes every kind of request
// (document, style, script, image, fetch, XHR, EventSource, a redirect, a 304, a CORS refusal, an
// abort, a worker's fetch, a media element's file) and each is checked field by field in the tab's
// NetLog; then the view's rows (credentials hidden), the filter, the body capture rule, the HAR
// file (redacted unless asked), the caps, and clearing on navigation.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "host_platform.h"
#include "panels.h"

static char *prelude;
static size_t prelude_length;
static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
static uint32_t module_count;
static const char *fixtures;
static int port;
static int listener;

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

// ---- the server ------------------------------------------------------------------------------------

static void respond(int connection, int status, const char *extra_headers, const char *body, size_t body_length)
{
    char head[2048];
    int length = snprintf(head, sizeof head, "HTTP/1.1 %d X\r\nContent-Length: %zu\r\nConnection: close\r\n%s\r\n", status, body_length,
                          extra_headers ? extra_headers : "");
    send(connection, head, (size_t)length, MSG_NOSIGNAL);
    if (body_length)
        send(connection, body, body_length, MSG_NOSIGNAL);
}

#define PAGE                                                                                                                                  \
    "<!doctype html><title>net</title><link rel=stylesheet href=/style.css><script src=/app.js></script>"                                     \
    "<img src=/pic.gif><video src=/clip.mp4 muted></video><script>"                                                                           \
    "window.done = 0; function mark() { window.done++; }"                                                                                     \
    "fetch('/data.json').then(function (r) { return r.text(); }).then(mark, mark);"                                                           \
    "var x = new XMLHttpRequest(); x.open('GET', '/xhr'); x.onloadend = mark; x.send();"                                                       \
    "fetch('/redirect').then(mark, mark);"                                                                                                    \
    "fetch('/etag', {headers: {'If-None-Match': '\"v1\"'}}).then(mark, mark);"                                                                \
    "fetch('http://localhost:%d/cors').then(mark, mark);"                                                                                     \
    "var controller = new AbortController(); fetch('/slow', {signal: controller.signal}).then(mark, mark); controller.abort();"               \
    "var source = new EventSource('/events'); source.onmessage = function () { source.close(); mark(); };"                                     \
    "new Worker('/worker.js').onmessage = mark;"                                                                                              \
    "</script>"

static void *serve_connection(void *argument)
{
    int connection = (int)(intptr_t)argument;
    char request[16384];
    size_t used = 0;
    while (used + 1 < sizeof request) {
        ssize_t count = recv(connection, request + used, sizeof request - 1 - used, 0);
        if (count <= 0)
            break;
        used += (size_t)count;
        request[used] = 0;
        if (strstr(request, "\r\n\r\n"))
            break;
    }
    request[used] = 0;
    char target[4096] = {0};
    sscanf(request, "%*15s %4095s", target);
    char path[4096];
    snprintf(path, sizeof path, "%.*s", (int)strcspn(target, "?"), target);
    char page[8192];
    if (strcmp(path, "/page") == 0) {
        snprintf(page, sizeof page, PAGE, port);
        respond(connection, 200, "Content-Type: text/html; charset=utf-8\r\nSet-Cookie: session=SECRET-COOKIE-VALUE; Path=/\r\n", page, strlen(page));
    } else if (strcmp(path, "/second") == 0) {
        respond(connection, 200, "Content-Type: text/html\r\n", "<title>second</title><p>another page", 36);
    } else if (strcmp(path, "/many") == 0) {
        const char *script = "<title>many</title><script>window.left = 600; for (var i = 0; i < 600; i++)"
                             " fetch('/data.json?' + i).then(function () { window.left--; }, function () { window.left--; });</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", script, strlen(script));
    } else if (strcmp(path, "/style.css") == 0) {
        respond(connection, 200, "Content-Type: text/css\r\n", "p { color: red }", 16);
    } else if (strcmp(path, "/app.js") == 0) {
        respond(connection, 200, "Content-Type: text/javascript\r\n", "window.app = 1;", 15);
    } else if (strcmp(path, "/pic.gif") == 0) {
        size_t length = 0;
        char file[1200];
        snprintf(file, sizeof file, "%s/images/quad.gif", fixtures);
        char *bytes = read_file(file, &length);
        respond(connection, 200, "Content-Type: image/gif\r\n", bytes ? bytes : "", bytes ? length : 0);
        free(bytes);
    } else if (strcmp(path, "/clip.mp4") == 0) {
        size_t length = 0;
        char file[1200];
        snprintf(file, sizeof file, "%s/media/h264-aac-faststart.mp4", fixtures);
        char *bytes = read_file(file, &length);
        respond(connection, 200, "Content-Type: video/mp4\r\n", bytes ? bytes : "", bytes ? length : 0);
        free(bytes);
    } else if (strcmp(path, "/data.json") == 0) {
        respond(connection, 200, "Content-Type: application/json\r\n", "{\"answer\": 42}", 14);
    } else if (strcmp(path, "/xhr") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "xhr body", 8);
    } else if (strcmp(path, "/redirect") == 0) {
        respond(connection, 302, "Location: /final\r\n", "", 0);
    } else if (strcmp(path, "/final") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "arrived", 7);
    } else if (strcmp(path, "/etag") == 0) {
        respond(connection, 304, "ETag: \"v1\"\r\n", "", 0);
    } else if (strcmp(path, "/cors") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "not for you", 11);
    } else if (strcmp(path, "/slow") == 0) {
        struct timespec wait = {0, 300000000};
        nanosleep(&wait, NULL);
        respond(connection, 200, "Content-Type: text/plain\r\n", "late", 4);
    } else if (strcmp(path, "/later") == 0) {
        struct timespec wait = {0, 300000000};
        nanosleep(&wait, NULL);
        respond(connection, 200, "Content-Type: text/plain\r\n", "later", 5);
    } else if (strcmp(path, "/events") == 0) {
        respond(connection, 200, "Content-Type: text/event-stream\r\n", "data: hello\n\n", 13);
    } else if (strcmp(path, "/worker.js") == 0) {
        const char *script = "fetch('/from-worker').then(function () { postMessage('ok'); }, function () { postMessage('no'); });";
        respond(connection, 200, "Content-Type: text/javascript\r\n", script, strlen(script));
    } else if (strcmp(path, "/from-worker") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "worker data", 11);
    } else {
        respond(connection, 404, "Content-Type: text/html\r\n", "", 0);
    }
    close(connection);
    return NULL;
}

static void *serve(void *argument)
{
    (void)argument;
    for (;;) {
        int connection = accept(listener, NULL, NULL);
        if (connection < 0)
            return NULL;
        pthread_t thread;
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        pthread_create(&thread, &attributes, serve_connection, (void *)(intptr_t)connection);
        pthread_attr_destroy(&attributes);
    }
}

static int server_start(void)
{
    listener = socket(AF_INET, SOCK_STREAM, 0);
    int reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&address, sizeof address) != 0 || listen(listener, 128) != 0)
        return -1;
    socklen_t length = sizeof address;
    getsockname(listener, (struct sockaddr *)&address, &length);
    port = ntohs(address.sin_port);
    pthread_t thread;
    pthread_create(&thread, NULL, serve, NULL);
    pthread_detach(thread);
    return 0;
}

// ---- the browser -----------------------------------------------------------------------------------

static Browser *start(HostPlatform *host, const char *files_directory)
{
    host_platform_init(host, 0);
    host->panels_enabled = 1;
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.files_directory = files_directory;
    config.engine_id = "test-network";
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
    config.accept_language = "en-US,en;q=0.9";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 1;
    Browser *browser = browser_create(&config);
    host->browser = browser;
    return browser;
}

static int threads_done(HostPlatform *host, void *opaque)
{
    (void)opaque;
    pthread_mutex_lock(&host->lock);
    int running = host->threads_running;
    pthread_mutex_unlock(&host->lock);
    return running == 0;
}

static void stop(HostPlatform *host)
{
    host_run_until(host, threads_done, NULL, 15000);
    browser_destroy(host->browser);
    host_platform_destroy(host);
}

static void command(HostPlatform *host, const char *name, const char *argument)
{
    browser_post_command(host->browser, name, argument, strlen(argument));
    host_run_for(host, 100);
}

static void go(HostPlatform *host, const char *path)
{
    char url[256];
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, path);
    browser_post_command(host->browser, "navigate", url, strlen(url));
    host_run_until_loaded(host, 10000);
}

static NetLog *log_of(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    return tab ? &tab->net : NULL;
}

// The newest record whose URL ends with suffix.
static const NetRecord *record_ending(NetLog *log, const char *suffix)
{
    for (uint32_t position = log ? log->count : 0; position > 0; position--) {
        const NetRecord *record = &log->records[(log->first + position - 1) % NET_RECORDS];
        size_t length = record->url ? strlen(record->url) : 0;
        size_t suffix_length = strlen(suffix);
        if (length >= suffix_length && strcmp(record->url + length - suffix_length, suffix) == 0)
            return record;
    }
    return NULL;
}

static int all_ended(HostPlatform *host, void *opaque)
{
    (void)opaque;
    NetLog *log = log_of(host->browser);
    uint32_t ended = 0;
    for (uint32_t position = 0; log && position < log->count; position++)
        ended += log->records[(log->first + position) % NET_RECORDS].done_ms != 0;
    return log && log->count >= 13 && ended == log->count;
}

static void rows_of(Browser *browser, Arena *arena, RowSink *sink)
{
    arena_reset(arena);
    panels_rows(browser, source_find("tab.network", 11), browser_active_tab(browser), NODE_NONE, "", NULL, arena, 0, 50000, sink);
}

static int rows_contain(const RowSink *sink, const char *text)
{
    for (uint32_t index = 0; index < sink->count; index++) {
        if (strstr(sink->rows[index].name, text) || strstr(sink->rows[index].value, text))
            return 1;
    }
    return 0;
}

static void network_cases(void)
{
    char directory[] = "/tmp/test-network-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "network_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, directory);
    go(&host, "/page");
    host_run_until(&host, all_ended, NULL, 10000);
    host_run_for(&host, 500);
    NetLog *log = log_of(browser);
    char detail[1024];
    snprintf(detail, sizeof detail, "%u records", log ? log->count : 0);
    check(log && log->count >= 13, "every_request_recorded", detail);

    struct {
        const char *suffix;
        uint8_t type;
        const char *name;
    } kinds[] = {
        {"/page", NET_TYPE_DOCUMENT, "type_document"}, {"/style.css", NET_TYPE_STYLE, "type_style"},   {"/app.js", NET_TYPE_SCRIPT, "type_script"},
        {"/pic.gif", NET_TYPE_IMAGE, "type_image"},    {"/data.json", NET_TYPE_FETCH, "type_fetch"},   {"/xhr", NET_TYPE_XHR, "type_xhr"},
        {"/events", NET_TYPE_EVENTSOURCE, "type_eventsource"}, {"/clip.mp4", NET_TYPE_MEDIA, "type_media"},
        {"/from-worker", NET_TYPE_WORKER, "type_worker"},
    };
    for (size_t index = 0; index < sizeof kinds / sizeof kinds[0]; index++) {
        const NetRecord *record = record_ending(log, kinds[index].suffix);
        snprintf(detail, sizeof detail, "%s: %s type %d", kinds[index].suffix, record ? "found" : "missing", record ? record->type : -1);
        check(record && record->type == kinds[index].type, kinds[index].name, detail);
    }
    const NetRecord *page = record_ending(log, "/page");
    snprintf(detail, sizeof detail, "status %d mime %s initiator %s queued %lld sent %lld head %lld done %lld received %llu", page ? page->status : -1,
             page && page->mime ? page->mime : "-", page && page->initiator ? page->initiator : "-", page ? (long long)page->queued_ms : 0,
             page ? (long long)page->sent_ms : 0, page ? (long long)page->head_ms : 0, page ? (long long)page->done_ms : 0,
             page ? (unsigned long long)page->received : 0);
    check(page && page->status == 200 && page->mime && strcmp(page->mime, "text/html") == 0 && page->queued_ms <= page->sent_ms &&
              page->sent_ms <= page->head_ms && page->head_ms <= page->done_ms && page->received > 100,
          "document_fields", detail);
    check(page && page->request_headers && strstr(page->request_headers, "User-Agent:") && page->response_headers &&
              strstr(page->response_headers, "SECRET-COOKIE-VALUE"),
          "headers_kept", NULL);
    const NetRecord *data = record_ending(log, "/data.json");
    snprintf(detail, sizeof detail, "initiator '%s'", data && data->initiator ? data->initiator : "-");
    check(data && data->initiator && strstr(data->initiator, "/page"), "fetch_initiator_is_the_page_script", detail);
    check(data && data->request_headers && strstr(data->request_headers, "SECRET-COOKIE-VALUE"), "cookie_sent_and_kept", NULL);
    const NetRecord *redirect = record_ending(log, "/redirect");
    snprintf(detail, sizeof detail, "status %d redirects %u final %s", redirect ? redirect->status : -1, redirect ? redirect->redirects : 0,
             redirect && redirect->final_url ? redirect->final_url : "-");
    check(redirect && redirect->status == 200 && redirect->redirects == 1 && redirect->final_url && strstr(redirect->final_url, "/final"),
          "redirect_folded_in", detail);
    const NetRecord *etag = record_ending(log, "/etag");
    check(etag && etag->status == 304, "not_modified_recorded", NULL);
    const NetRecord *cors = record_ending(log, "/cors");
    snprintf(detail, sizeof detail, "status %d blocked %u", cors ? cors->status : -1, cors ? cors->blocked : 0);
    check(cors && cors->status == 200 && cors->blocked, "cors_refusal_noted", detail);
    const NetRecord *slow = record_ending(log, "/slow");
    snprintf(detail, sizeof detail, "cancelled %u done %lld error %s", slow ? slow->cancelled : 0, slow ? (long long)slow->done_ms : 0,
             slow && slow->error ? slow->error : "-");
    check(slow && slow->cancelled && slow->done_ms, "abort_recorded", detail);

    // Bodies: none kept while no view looked; a view's rows start the capture for what follows.
    check(data && data->body_length == 0, "bodies_not_kept_without_a_view", NULL);
    Arena *arena = arena_create(1 << 20);
    RowSink sink;
    rows_of(browser, arena, &sink);
    check(rows_contain(&sink, "GET http://127.0.0.1") && rows_contain(&sink, "/style.css"), "rows_list_requests", NULL);
    check(rows_contain(&sink, "(hidden: open to show)"), "cookie_row_marked_hidden", NULL);
    const char *line = "fetch('/data.json?captured')";
    browser_post_console_line(browser, line, strlen(line));
    host_run_for(&host, 1000);
    const NetRecord *captured = record_ending(log_of(browser), "/data.json?captured");
    snprintf(detail, sizeof detail, "body %u bytes", captured ? captured->body_length : 0);
    check(captured && captured->body_length == 14 && memcmp(captured->body, "{\"answer\": 42}", 14) == 0, "bodies_kept_while_viewed", detail);

    // A panel's rows show credentials closed: the HTML of about:network opens every row, so the
    // check is on a panel window (expand_all off).
    arena_reset(arena);
    PanelState state;
    memset(&state, 0, sizeof state);
    row_sink_begin(&sink, arena, 0, 50000, &state, 0);
    SourceContext context;
    memset(&context, 0, sizeof context);
    context.browser = browser;
    context.tab = browser_active(browser);
    context.tab_id = browser_active_tab(browser);
    context.node = NODE_NONE;
    context.filter = "";
    context.scratch = arena;
    // Open the document's record, its response headers, and leave Set-Cookie closed.
    uint64_t record_key = 0;
    net_rows(&sink, &context);
    for (uint32_t index = 0; index < sink.count; index++) {
        if (strstr(sink.rows[index].name, "/page") && (sink.rows[index].flags & ROW_HAS_CHILDREN) && !record_key)
            record_key = sink.rows[index].key;
    }
    panel_state_toggle(&state, record_key);
    arena_reset(arena);
    row_sink_begin(&sink, arena, 0, 50000, &state, 0);
    net_rows(&sink, &context);
    for (uint32_t index = 0; index < sink.count; index++) {
        if (strcmp(sink.rows[index].name, "response headers") == 0)
            panel_state_toggle(&state, sink.rows[index].key);
    }
    arena_reset(arena);
    row_sink_begin(&sink, arena, 0, 50000, &state, 0);
    net_rows(&sink, &context);
    check(record_key && rows_contain(&sink, "(hidden: open to show)") && rows_contain(&sink, "text/html") && !rows_contain(&sink, "SECRET-COOKIE-VALUE"),
          "set_cookie_hidden_in_a_panel", NULL);
    uint64_t secret_key = 0;
    for (uint32_t index = 0; index < sink.count; index++) {
        if (strcasecmp(sink.rows[index].name, "set-cookie") == 0)
            secret_key = sink.rows[index].key;
    }
    panel_state_toggle(&state, secret_key);
    arena_reset(arena);
    row_sink_begin(&sink, arena, 0, 50000, &state, 0);
    net_rows(&sink, &context);
    check(secret_key && rows_contain(&sink, "SECRET-COOKIE-VALUE"), "set_cookie_shown_when_opened", NULL);

    // The filter.
    command(&host, "network.filter", "type:script");
    rows_of(browser, arena, &sink);
    check(rows_contain(&sink, "/app.js") && !rows_contain(&sink, "/style.css") && rows_contain(&sink, "type:script"), "filter_by_type", NULL);
    command(&host, "network.filter", "status:3xx");
    rows_of(browser, arena, &sink);
    check(rows_contain(&sink, "/etag") && !rows_contain(&sink, "/app.js"), "filter_by_status", NULL);
    command(&host, "network.filter", "status:blocked");
    rows_of(browser, arena, &sink);
    check(rows_contain(&sink, "/cors") && !rows_contain(&sink, "/etag"), "filter_blocked", NULL);
    command(&host, "network.filter", "");

    // HAR: redacted by default, the values with unredacted.
    size_t length = 0;
    char *har = net_har(browser, browser_active(browser), 1, &length);
    check(har && strstr(har, "\"version\":\"1.2\"") && strstr(har, "(redacted)") && !strstr(har, "SECRET-COOKIE-VALUE") && strstr(har, "/style.css"),
          "har_redacted", NULL);
    free(har);
    har = net_har(browser, browser_active(browser), 0, &length);
    check(har && strstr(har, "SECRET-COOKIE-VALUE"), "har_unredacted", NULL);
    free(har);
    snprintf(host.download_directory, sizeof host.download_directory, "%s", directory);
    command(&host, "network.export", "");
    host_run_for(&host, 500);
    size_t file_length = 0;
    char *file = host.download_path[0] ? read_file(host.download_path, &file_length) : NULL;
    snprintf(detail, sizeof detail, "path '%.900s', %zu bytes", host.download_path, file_length);
    // NETWORK_HAR_OUT=path keeps the file for a JSON check outside (a HAR reader, python's json).
    if (file && getenv("NETWORK_HAR_OUT")) {
        FILE *out = fopen(getenv("NETWORK_HAR_OUT"), "wb");
        if (out) {
            fwrite(file, 1, file_length, out);
            fclose(out);
        }
    }
    check(file && strstr(host.download_path, "network-tab") && strstr(file, "\"entries\"") && strstr(file, "(redacted)") &&
              !strstr(file, "SECRET-COOKIE-VALUE"),
          "network_export_writes_har", detail);
    free(file);

    // A new page: a new list.
    go(&host, "/second");
    log = log_of(browser);
    snprintf(detail, sizeof detail, "%u records", log ? log->count : 0);
    check(log && log->count == 1 && record_ending(log, "/second"), "navigation_starts_a_new_list", detail);
    command(&host, "network.clear", "");
    check(log_of(browser)->count == 0, "network_clear", NULL);

    // The caps: 600 requests keep the newest 512.
    go(&host, "/many");
    host_run_for(&host, 4000);
    log = log_of(browser);
    snprintf(detail, sizeof detail, "%u records, %u dropped, %zu text bytes", log->count, log->dropped, log->text_bytes);
    check(log->count == NET_RECORDS && log->dropped >= 600 + 1 - NET_RECORDS && log->text_bytes <= NET_TEXT_BYTES, "ring_keeps_the_newest", detail);

    // network.bodies switches the capture on for the tab without a view.
    command(&host, "network.bodies", "");
    check(config_switch(browser->config, CONFIG_NETWORK_BODIES, browser_active_tab(browser), NULL) == 1, "bodies_switch_on", NULL);

    arena_destroy(arena);
    stop(&host);
    char remove_command[1100];
    snprintf(remove_command, sizeof remove_command, "rm -rf '%s'", directory);
    if (system(remove_command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// #185 (#183 Q2): the duration is when the network side got the last byte, not when a busy core got
// round to the event. The answer to /later arrives about 300 ms after the request, while the page
// holds the core in a 900 ms script; the old stamp (taken when the core handled the event) read
// the whole 900 ms, which made every reply behind a long task look slow.
static void timing_cases(void)
{
    char directory[] = "/tmp/test-network-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "timing_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, directory);
    go(&host, "/second");
    const char *line = "fetch('/later').then(function () {}); setTimeout(function () { var start = Date.now(); while (Date.now() - start < 900); }, 60);";
    browser_post_console_line(browser, line, strlen(line));
    host_run_for(&host, 2500);
    const NetRecord *later = record_ending(log_of(browser), "/later");
    char detail[512];
    snprintf(detail, sizeof detail, "queued %lld head %lld done %lld seen %lld", later ? (long long)later->queued_ms : 0, later ? (long long)later->head_ms : 0,
             later ? (long long)later->done_ms : 0, later ? (long long)later->seen_ms : 0);
    check(later && later->done_ms - later->queued_ms >= 250 && later->done_ms - later->queued_ms < 600, "done_is_when_the_network_side_finished", detail);
    check(later && later->seen_ms - later->done_ms >= 300, "core_observed_time_kept_as_a_second_field", detail);
    check(later && later->queued_ms <= later->sent_ms && later->sent_ms <= later->head_ms && later->head_ms <= later->done_ms && later->done_ms <= later->seen_ms,
          "stamps_stay_in_order", detail);
    Arena *arena = arena_create(1 << 20);
    RowSink sink;
    rows_of(browser, arena, &sink);
    check(rows_contain(&sink, "seen +"), "view_shows_seen_plus_when_the_core_was_late", NULL);
    const NetRecord *page = record_ending(log_of(browser), "/second");
    check(page && page->seen_ms - page->done_ms <= 50, "no_gap_when_the_core_was_idle", NULL);
    arena_destroy(arena);
    stop(&host);
    char remove_command[1100];
    snprintf(remove_command, sizeof remove_command, "rm -rf '%s'", directory);
    if (system(remove_command) != 0)
        printf("  (could not remove %s)\n", directory);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    prelude = read_file(prelude_path, &prelude_length);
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
    if (server_start() != 0) {
        printf("  (no server)\n");
        return 1;
    }
    network_cases();
    timing_cases();
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("network");
}
