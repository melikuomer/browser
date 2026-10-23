// The browser core on the host platform (#67): page loads from fixtures and from a loopback
// HTTP server written here, through the same code the APK runs. The cases carry the m18
// shell's tests over (PageTest's network cases, the load path SiteProbe drove), plus the
// orchestration that only existed in MainActivity before: progressive first paint, stored
// copies, history, session restore, script-driven navigations.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <strings.h>
#include <time.h>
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

static Browser *start(HostPlatform *host, int virtual_clock, const char *files_directory)
{
    host_platform_init(host, virtual_clock);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.files_directory = files_directory;
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
    config.accept_language = "tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.restore_session = files_directory != NULL;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 2.625f;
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
    // HTTP threads post into the browser, so it must outlive them: a request its platform
    // never ends keeps one reading until the server gives up (#81's red run crashed here).
    host_run_until(host, threads_done, NULL, 15000);
    browser_destroy(host->browser);
    host_platform_destroy(host);
}

static int console_has(Browser *browser, const char *needle)
{
    size_t length = 0;
    const char *text = browser_tab_console(browser, browser_active_tab(browser), &length);
    return strstr(text, needle) != NULL;
}

static void print_console(Browser *browser)
{
    size_t length = 0;
    const char *text = browser_tab_console(browser, browser_active_tab(browser), &length);
    printf("  console: %.*s\n", (int)(length > 2000 ? 2000 : length), text);
}

static char *evaluate(Browser *browser, const char *source)
{
    static char text[4096];
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), source, strlen(source), "<test>");
    snprintf(text, sizeof text, "%s", result.text ? result.text : "");
    js_result_free(&result);
    return text;
}

// ---- fixtures ---------------------------------------------------------------------------------------------

static void fixture_loads(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    char map[1024];
    snprintf(map, sizeof map, "%s/loads/example.map", fixtures);
    host_platform_load_map(&host, map, fixtures);
    snprintf(map, sizeof map, "%s/loads/hackernews.map", fixtures);
    host_platform_load_map(&host, map, fixtures);
    host.fixtures_only = 1;
    browser_post_navigate(browser, "https://example.com/", 20);
    int loaded = host_run_until_loaded(&host, 10000);
    check(loaded, "fixture_example_loads", NULL);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Example Domain") == 0, "fixture_example_title",
          browser_tab_title(browser, browser_active_tab(browser)));
    uint32_t magic = 0;
    if (host.display_list_length >= 4)
        memcpy(&magic, host.display_list, 4);
    check(host.counters.presents >= 1 && magic == DISPLAY_LIST_MAGIC, "fixture_example_presented", NULL);
    check(strcmp(host.title, "Example Domain") == 0 && strcmp(host.url, "https://example.com/") == 0 && !host.loading, "fixture_example_chrome",
          host.url);
    browser_post_typed(browser, "news.ycombinator.com", 20);
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Hacker News") == 0, "typed_address_loads_hackernews",
          browser_tab_title(browser, browser_active_tab(browser)));
    // The HN sheet came from the fixture map and styles the page: the orange header bar.
    char *color = evaluate(browser, "getComputedStyle(document.querySelector('td[bgcolor]') || document.body).backgroundColor");
    check(strstr(color, "255, 102, 0") != NULL, "hackernews_sheet_applied", color);
    check(strcmp(host.url, "https://news.ycombinator.com") == 0, "typed_url_in_chrome", host.url);
    browser_post_back(browser);
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Example Domain") == 0, "back_returns", NULL);
    if (console_has(browser, "Uncaught"))
        print_console(browser);
    stop(&host);
}


// ---- a loopback HTTP server ----------------------------------------------------------------------------
//
// One thread accepting, one thread per connection (the core's parallel fetches must really
// overlap), Connection: close. Routes are the cases below; every request is counted by path.

typedef struct Server {
    int listener;
    int port;
    pthread_t thread;
    pthread_mutex_t lock;
    char paths[64][128];
    int hits[64];
    int path_count;
    char last_cookie[512];
} Server;

static Server server;

static void count_hit(const char *path)
{
    pthread_mutex_lock(&server.lock);
    int index = 0;
    while (index < server.path_count && strcmp(server.paths[index], path) != 0)
        index++;
    if (index == server.path_count && index < 64) {
        snprintf(server.paths[index], sizeof server.paths[0], "%.127s", path);
        server.path_count++;
    }
    if (index < 64)
        server.hits[index]++;
    pthread_mutex_unlock(&server.lock);
}

static int hits(const char *path)
{
    pthread_mutex_lock(&server.lock);
    int count = 0;
    for (int index = 0; index < server.path_count; index++) {
        if (strcmp(server.paths[index], path) == 0)
            count = server.hits[index];
    }
    pthread_mutex_unlock(&server.lock);
    return count;
}

static const char *request_header(const char *request, const char *name, char *value, size_t capacity)
{
    size_t name_length = strlen(name);
    const char *line = strstr(request, "\r\n");
    while (line && line[2] != '\r') {
        line += 2;
        if (strncasecmp(line, name, name_length) == 0 && line[name_length] == ':') {
            const char *start = line + name_length + 1;
            while (*start == ' ')
                start++;
            const char *end = strstr(start, "\r\n");
            snprintf(value, capacity, "%.*s", (int)(end - start), start);
            return value;
        }
        line = strstr(line, "\r\n");
    }
    snprintf(value, capacity, "null");
    return NULL;
}

static void respond(int connection, int status, const char *extra_headers, const char *body, size_t body_length)
{
    char head[2048];
    int length = snprintf(head, sizeof head, "HTTP/1.1 %d X\r\nContent-Length: %zu\r\nConnection: close\r\n%s\r\n", status, body_length,
                          extra_headers ? extra_headers : "");
    send(connection, head, (size_t)length, MSG_NOSIGNAL);
    if (body_length)
        send(connection, body, body_length, MSG_NOSIGNAL);
}

static void sleep_ms(int milliseconds)
{
    struct timespec wait = {milliseconds / 1000, (long)(milliseconds % 1000) * 1000000};
    nanosleep(&wait, NULL);
}

// #81: every way a page stops a request. Shared word for word with tests/BrowserTest.java,
// which runs the same rounds over Browser.java's platform.
#define CANCEL_PAGE                                                                                                                   \
    "<title>cancels</title><script>window.stopped = 0;"                                                                                 \
    "function abortNow(count, path) { for (var i = 0; i < count; i++) { var controller = new AbortController();"                       \
    " fetch(path + '?' + i, {signal: controller.signal}).catch(function () {}); controller.abort(); } }"                                \
    "function closeNow(count, path) { for (var i = 0; i < count; i++) new EventSource(path + '?' + i).close(); }"                        \
    "function abortAfterHead(count, path) { for (var i = 0; i < count; i++) (function (controller) {"                                  \
    " fetch(path + '?' + i, {signal: controller.signal}).then(function () { controller.abort(); window.stopped++; }, function () {});" \
    " })(new AbortController()); }"                                                                                                     \
    "function closeAfterMessage(count, path) { for (var i = 0; i < count; i++) (function (source) {"                                    \
    " source.onmessage = function () { source.close(); window.stopped++; }; })(new EventSource(path + '?' + i)); }"                     \
    "function keepOpen(count, path) { for (var i = 0; i < count; i++) {"                                                                \
    " fetch(path + '?' + i).then(function () { window.stopped++; }, function () {});"                                                   \
    " var request = new XMLHttpRequest(); request.open('GET', '/slow?x' + i); request.send(); } }"                                      \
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
        char *end = strstr(request, "\r\n\r\n");
        if (end) {
            char length_text[32];
            long content_length = request_header(request, "Content-Length", length_text, sizeof length_text) ? strtol(length_text, NULL, 10) : 0;
            if ((long)(used - (size_t)(end + 4 - request)) >= content_length)
                break;
        }
    }
    request[used] = 0;
    char method[16] = {0};
    char target[4096] = {0};
    sscanf(request, "%15s %4095s", method, target);
    char path[4096];
    snprintf(path, sizeof path, "%.*s", (int)strcspn(target, "?"), target);
    count_hit(path);
    char *body = strstr(request, "\r\n\r\n");
    body = body ? body + 4 : request + used;
    char value[4][256];
    char answer[8192];
    if (strcmp(path, "/start") == 0) {
        respond(connection, 302, "Location: /next?scope=openid email profile&x=|{}\r\n", "", 0);
    } else if (strcmp(path, "/next") == 0 || strncmp(path, "/typed", 6) == 0) {
        snprintf(answer, sizeof answer, "<title>echo</title><pre id=echo>%s</pre>", target);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/sorry/index") == 0) {
        respond(connection, 429, "Content-Type: text/html\r\n", "<p>unusual traffic</p>", 22);
    } else if (strcmp(path, "/headers") == 0) {
        request_header(request, "Sec-Fetch-Dest", value[0], sizeof value[0]);
        request_header(request, "Sec-Fetch-Mode", value[1], sizeof value[1]);
        request_header(request, "Sec-Fetch-Site", value[2], sizeof value[2]);
        request_header(request, "Sec-Fetch-User", value[3], sizeof value[3]);
        if (strstr(target, "js=1"))
            snprintf(answer, sizeof answer, "window.seen = (window.seen || '') + '%s %s %s %s;';", value[0], value[1], value[2], value[3]);
        else
            snprintf(answer, sizeof answer, "<title>%s %s %s %s</title>", value[0], value[1], value[2], value[3]);
        respond(connection, 200, strstr(target, "js=1") ? "" : "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/script-headers") == 0) {
        snprintf(answer, sizeof answer, "<title>scripts</title><script src='/headers?js=1'></script><script src='http://localhost:%d/headers?js=1'></script>",
                 server.port);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/echo") == 0) {
        request_header(request, "X-Custom", value[0], sizeof value[0]);
        request_header(request, "Sec-Fetch-Mode", value[1], sizeof value[1]);
        request_header(request, "Cookie", value[2], sizeof value[2]);
        snprintf(answer, sizeof answer, "%s %s %s %s cookie=%s", method, value[0], value[1], body, value[2]);
        respond(connection, 200, "X-Answer: yes\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/cookie-start") == 0) {
        respond(connection, 302, "Location: /cookie-next\r\nSet-Cookie: hop=1; Path=/\r\n", "", 0);
    } else if (strcmp(path, "/cookie-next") == 0) {
        request_header(request, "Cookie", value[0], sizeof value[0]);
        snprintf(answer, sizeof answer, "<title>cookie %s</title>", value[0]);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/turkish-header") == 0) {
        // "Şişli ğ" in windows-1254: the header names the charset.
        respond(connection, 200, "Content-Type: text/html; charset=windows-1254\r\n", "<title>\xDE\x69\xFE\x6C\x69 \xF0</title>", 22);
    } else if (strcmp(path, "/turkish-meta") == 0) {
        const char *page = "<meta charset=iso-8859-9><title>\xDE\x69\xFE\x6C\x69 \xF0</title>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/sheets") == 0) {
        const char *page = "<title>sheets</title><link rel=stylesheet href=a.css><link rel=stylesheet href=b.css>"
                           "<link rel=stylesheet href=a.css><link rel=stylesheet href=c.css><p id=p>text</p>"
                           "<script src=s1.js></script><script>window.order = (window.order || '') + 'inline;'</script>"
                           "<script src=s2.js></script><script src=s3.js></script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/a.css") == 0 || strcmp(path, "/b.css") == 0 || strcmp(path, "/c.css") == 0) {
        sleep_ms(300);
        const char *sheet = strcmp(path, "/a.css") == 0 ? "#p{color:rgb(1,1,1)}" : (strcmp(path, "/b.css") == 0 ? "#p{color:rgb(2,2,2)}" : "body{margin:3px}");
        respond(connection, 200, "Content-Type: text/css\r\n", sheet, strlen(sheet));
    } else if (strcmp(path, "/s1.js") == 0 || strcmp(path, "/s2.js") == 0 || strcmp(path, "/s3.js") == 0) {
        sleep_ms(strcmp(path, "/s1.js") == 0 ? 450 : 300);
        snprintf(answer, sizeof answer, "window.order = (window.order || '') + '%s;';", path + 1);
        respond(connection, 200, "", answer, strlen(answer));
    } else if (strcmp(path, "/goes-away") == 0) {
        const char *page = "<title>leaving</title><script>setTimeout(function () { location.href = '/landing'; }, 10)</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/landing") == 0) {
        respond(connection, 200, "Content-Type: text/html\r\n", "<title>landed</title>", 21);
    } else if (strcmp(path, "/form") == 0) {
        const char *page = "<title>form</title><form id=f method=post action=/posted><input name=q value='a b'></form>"
                           "<script>setTimeout(function () { document.getElementById('f').submit(); }, 10)</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/posted") == 0) {
        snprintf(answer, sizeof answer, "<title>posted %s %s</title>", method, body);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/events") == 0) {
        // EventSource: two events, then the server closes the stream.
        const char *head = "HTTP/1.1 200 X\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
        send(connection, head, strlen(head), MSG_NOSIGNAL);
        send(connection, "data: one\n\n", 11, MSG_NOSIGNAL);
        sleep_ms(50);
        send(connection, "data: two\n\n", 11, MSG_NOSIGNAL);
    } else if (strcmp(path, "/stream-page") == 0) {
        const char *page = "<title>stream</title><script>window.got = ''; var source = new EventSource('/events');"
                           " source.onmessage = function (e) { window.got += e.data + ';'; if (window.got === 'one;two;') source.close(); };</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/sync-page") == 0) {
        const char *page = "<title>sync</title><script>var x = new XMLHttpRequest(); x.open('POST', '/echo', false); x.setRequestHeader('X-Custom', 's');"
                           " x.send('body'); window.sync = x.status + ' ' + x.responseText;</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/beacon") == 0) {
        respond(connection, 204, "", "", 0);
    } else if (strcmp(path, "/beacon-page") == 0) {
        const char *page = "<title>beacon</title><script>window.queued = navigator.sendBeacon('/beacon', 'payload');</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/field-page") == 0) {
        const char *page = "<title>field</title><input id=q value=hi style='display:block;width:200px;height:30px'>"
                           "<script>document.getElementById('q').addEventListener('input', function (e) { window.typed = e.target.value; });</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/logs") == 0) {
        const char *page = "<title>logs</title><script>console.log('same'); console.log('same'); console.log('same'); console.log('other')</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strncmp(path, "/drip", 5) == 0 || strncmp(path, "/hold", 5) == 0) {
        // #81 streams to cancel. drip: an event every 50 ms for 3 s. hold: one event, then
        // silence for 10 s (Kagi's stream when the next search aborts it). Both stop as soon as
        // the client goes away, so the test's server threads do not pile up.
        const char *head = "HTTP/1.1 200 X\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
        int drip = strncmp(path, "/drip", 5) == 0;
        int alive = send(connection, head, strlen(head), MSG_NOSIGNAL) > 0 && send(connection, "data: x\n\n", 9, MSG_NOSIGNAL) > 0;
        for (int tick = 0; alive && tick < (drip ? 60 : 200); tick++) {
            sleep_ms(50);
            char probe;
            ssize_t got = recv(connection, &probe, 1, MSG_DONTWAIT);
            alive = got > 0 || (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
            if (alive && drip)
                alive = send(connection, "data: x\n\n", 9, MSG_NOSIGNAL) > 0;
        }
    } else if (strcmp(path, "/slow") == 0) {
        sleep_ms(600);
        respond(connection, 200, "", "slow", 4);
    } else if (strcmp(path, "/slow-doc") == 0) {
        sleep_ms(600);
        respond(connection, 200, "Content-Type: text/html\r\n", "<title>slow</title>", 19);
    } else if (strcmp(path, "/cancel-page") == 0) {
        respond(connection, 200, "Content-Type: text/html\r\n", CANCEL_PAGE, strlen(CANCEL_PAGE));
    } else if (strcmp(path, "/cancel-sheets") == 0) {
        const char *page = "<title>sheets</title><link rel=stylesheet href='/slow?s1'><link rel=stylesheet href='/slow?s2'>"
                           "<link rel=stylesheet href='/slow?s3'><link rel=stylesheet href='/slow?s4'><p>text</p>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strncmp(path, "/w/", 3) == 0 || strcmp(path, "/worker-page") == 0) {
        // Dedicated workers (#83): their scripts, imports and modules, served as a site would.
        static const struct {
            const char *path;
            const char *type;
            const char *body;
        } files[] = {
            {"/worker-page", "text/html", "<title>workers</title><p>w"},
            {"/w/echo.js", "text/javascript", "onmessage = function (e) { postMessage('echo ' + e.data); };"},
            {"/w/imports.js", "application/javascript", "importScripts('lib.js', '/w/lib2.js'); postMessage([typeof libValue, lib2Value].join());"},
            {"/w/lib.js", "text/javascript", "var libValue = 1;"},
            {"/w/lib2.js", "text/javascript; charset=utf-8", "var lib2Value = 'two';"},
            {"/w/import-missing.js", "text/javascript", "try { importScripts('/w/nope.js'); postMessage('ran'); } catch (e) { postMessage(e.name); }"},
            {"/w/import-html.js", "text/javascript", "try { importScripts('/w/page.html'); postMessage('ran'); } catch (e) { postMessage(e.name); }"},
            {"/w/page.html", "text/html", "postMessage('html ran');"},
            {"/w/fetcher.js", "text/javascript", "fetch('/echo', { method: 'POST', headers: { 'X-Custom': 'w' }, body: 'payload' })"
                                                 ".then(function (r) { return r.text(); }).then(function (t) { postMessage(t); },"
                                                 " function (e) { postMessage('failed ' + e); });"},
            {"/w/sync.js", "text/javascript", "var x = new XMLHttpRequest(); x.open('GET', '/w/lib.js', false); x.send(); postMessage(x.status + ' ' + x.responseText);"},
            {"/w/module.js", "text/javascript", "import { value } from './mod-dep.js'; var refused = 'no throw'; try { importScripts('/w/lib.js'); } catch (e) { refused = e.name; }"
                                                " postMessage('module ' + value + ' ' + import.meta.url.slice(-9) + ' ' + refused);"},
            {"/w/mod-dep.js", "text/javascript", "export const value = 7;"},
            {"/w/es.js", "text/javascript", "var got = ''; var es = new EventSource('/events');"
                                            " es.onmessage = function (e) { got += e.data + ';'; if (got === 'one;two;') { es.close(); postMessage(got); } };"},
            {"/w/stream.js", "text/javascript", "fetch('/events').then(function (r) { return r.body.getReader().read(); })"
                                                ".then(function (piece) { postMessage(new TextDecoder().decode(piece.value).slice(0, 9)); });"},
            {"/w/cookies.js", "text/javascript", "fetch('/echo').then(function (r) { return r.text(); }).then(function (t) { postMessage(t.slice(t.indexOf('cookie='))); });"},
            {"/w/html-type.js", "text/html", "postMessage('should not run');"},
            {"/w/nest-parent.js", "text/javascript", "var c = new Worker('nest-child.js'); c.onmessage = function (e) { postMessage('parent: ' + e.data); };"},
            {"/w/nest-child.js", "text/javascript", "importScripts('/w/lib.js'); fetch('/echo', { method: 'POST', body: 'deep' })"
                                                    ".then(function (r) { return r.text(); }).then(function (t) { postMessage(libValue + ' ' + t); });"},
            {"/w/nest-stream-parent.js", "text/javascript", "var c = new Worker('es.js'); c.onmessage = function (e) { postMessage('parent: ' + e.data); };"},
        };
        size_t index = 0;
        while (index < sizeof files / sizeof files[0] && strcmp(files[index].path, path) != 0)
            index++;
        if (index == sizeof files / sizeof files[0]) {
            respond(connection, 404, "Content-Type: text/plain\r\n", "missing", 7);
        } else {
            char type[160];
            snprintf(type, sizeof type, "Content-Type: %s\r\n", files[index].type);
            respond(connection, 200, type, files[index].body, strlen(files[index].body));
        }
    } else if (strcmp(path, "/cancel-images") == 0) {
        const char *page = "<title>images</title><img src='/slow?i1' width=20 height=20><img src='/slow?i2' width=20 height=20>"
                           "<img src='/slow?i3' width=20 height=20><img src='/slow?i4' width=20 height=20>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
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
        int connection = accept(server.listener, NULL, NULL);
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
    pthread_mutex_init(&server.lock, NULL);
    server.listener = socket(AF_INET, SOCK_STREAM, 0);
    int reuse = 1;
    setsockopt(server.listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(server.listener, (struct sockaddr *)&address, sizeof address) != 0 || listen(server.listener, 64) != 0)
        return -1;
    socklen_t length = sizeof address;
    getsockname(server.listener, (struct sockaddr *)&address, &length);
    server.port = ntohs(address.sin_port);
    pthread_create(&server.thread, NULL, serve, NULL);
    return 0;
}

static int64_t wall_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void go(HostPlatform *host, const char *path)
{
    char url[512];
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", server.port, path);
    browser_post_navigate(host->browser, url, strlen(url));
    host_run_until_loaded(host, 15000);
}

static const char *title_of(Browser *browser)
{
    return browser_tab_title(browser, browser_active_tab(browser));
}

static void network_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    // m7.1 leftover (INBOX 23:05-2): a Location with raw spaces is percent-encoded before the
    // next request line; sent raw, nginx/Google answer 400.
    go(&host, "/start");
    char *echo = evaluate(browser, "document.getElementById('echo').textContent");
    check(strcmp(echo, "/next?scope=openid%20email%20profile&x=%7C%7B%7D") == 0, "redirect_location_percent_encoded", echo);
    // INBOX 23:05-1: a 429 keeps its page and says so in the console.
    go(&host, "/sorry/index?continue=x");
    char *text = evaluate(browser, "document.body.textContent");
    check(strstr(text, "unusual traffic") != NULL && console_has(browser, "[HTTP 429 for"), "status_429_keeps_page", text);
    // m.facebook.com answers 400 to a navigation without Chrome's Sec-Fetch-* headers.
    go(&host, "/headers");
    check(strcmp(title_of(browser), "document navigate none ?1") == 0, "navigation_sec_fetch_headers", title_of(browser));
    // Parsed scripts (Page.fetchScript in m18): no-cors, judged against the page's site.
    go(&host, "/script-headers");
    char *seen = evaluate(browser, "window.seen");
    check(strcmp(seen, "script no-cors same-origin null;script no-cors cross-site null;") == 0, "script_sec_fetch_headers", seen);
    // Script-inserted scripts go through the page's fetch machinery, as they did in m18.
    evaluate(browser, "window.seen = ''; var s = document.createElement('script'); s.src = '/headers?js=1'; document.head.appendChild(s);");
    host_run_for(&host, 1500);
    seen = evaluate(browser, "window.seen");
    check(strcmp(seen, "empty cors same-origin null;") == 0, "inserted_script_fetched_like_m18", seen);
    // #40 (4): fetch() through the core's fetch layer: method, the page's header, the body,
    // and a Cookie header the page may not set.
    evaluate(browser, "fetch('/echo', {method: 'put', headers: {'x-custom': '1', 'cookie': 'no'}, body: '{}'})"
                      ".then(function (r) { return r.text().then(function (t) { window.got = r.status + ' ' + t + ' ' + r.headers.get('x-answer'); }); })");
    host_run_for(&host, 1500);
    char *got = evaluate(browser, "window.got");
    check(strcmp(got, "200 PUT 1 cors {} cookie=null yes") == 0, "fetch_for_script", got);
    go(&host, "/typed path?q=a b");
    echo = evaluate(browser, "document.getElementById('echo').textContent");
    check(strcmp(echo, "/typed%20path?q=a%20b") == 0, "request_url_percent_encoded", echo);
    // Cookies set on a redirect's 302 are sent on the next hop (why redirects are followed by
    // the core and not the platform).
    go(&host, "/cookie-start");
    check(strcmp(title_of(browser), "cookie hop=1") == 0, "cookie_from_redirect_sent_on_next_hop", title_of(browser));
    // Charsets: the header's, then the <meta> sniff.
    go(&host, "/turkish-header");
    check(strcmp(title_of(browser), "\xC5\x9E" "i\xC5\x9F" "li \xC4\x9F") == 0, "charset_from_header_windows_1254", title_of(browser));
    go(&host, "/turkish-meta");
    check(strcmp(title_of(browser), "\xC5\x9E" "i\xC5\x9F" "li \xC4\x9F") == 0, "charset_from_meta_iso_8859_9", title_of(browser));
    // m7.2 (INBOX 23:15): sheets and scripts in parallel, a repeated sheet fetched once and
    // handed over at its last position, scripts in document order; the page is shown after
    // the sheets, before the scripts.
    uint64_t presents_before = host.counters.presents;
    int64_t started = wall_ms();
    char sheets_url[256];
    snprintf(sheets_url, sizeof sheets_url, "http://127.0.0.1:%d/sheets", server.port);
    browser_post_navigate(browser, sheets_url, strlen(sheets_url));
    int shown_early = 0;
    int64_t shown_at = 0;
    while (wall_ms() - started < 5000) {
        host_run_for(&host, 20);
        if (!shown_early && host.counters.presents > presents_before && browser_tab_loading(browser, browser_active_tab(browser))) {
            shown_early = 1;
            shown_at = wall_ms() - started;
        }
        if (!browser_tab_loading(browser, browser_active_tab(browser)))
            break;
    }
    int64_t total = wall_ms() - started;
    char detail[256];
    snprintf(detail, sizeof detail, "shown at %lld ms, done at %lld ms", (long long)shown_at, (long long)total);
    check(shown_early, "first_paint_before_scripts", detail);
    check(hits("/a.css") == 1 && hits("/b.css") == 1, "repeated_sheet_fetched_once", detail);
    char *color = evaluate(browser, "getComputedStyle(document.getElementById('p')).color");
    check(strcmp(color, "rgb(1, 1, 1)") == 0, "repeated_sheet_at_last_position", color);
    check(shown_at > 0 && shown_at < 800, "sheets_fetched_in_parallel", detail);
    char *order = evaluate(browser, "window.order");
    check(strcmp(order, "s1.js;inline;s2.js;s3.js;") == 0, "scripts_keep_document_order", order);
    check(total < 1100, "scripts_fetched_in_parallel", detail);
    // Navigations script asks for go through the inbox and land.
    go(&host, "/goes-away");
    host_run_for(&host, 500);
    host_run_until_loaded(&host, 5000);
    check(strcmp(title_of(browser), "landed") == 0, "script_navigation_lands", title_of(browser));
    go(&host, "/form");
    host_run_for(&host, 500);
    host_run_until_loaded(&host, 5000);
    check(strcmp(title_of(browser), "posted POST q=a+b") == 0, "form_post_submission", title_of(browser));
    // Tab console: repeats collapse to "(xN)".
    go(&host, "/logs");
    check(console_has(browser, "same (x3)\nother\n"), "console_collapses_repeats", NULL);
    if (!console_has(browser, "same (x3)"))
        print_console(browser);
    stop(&host);
}

// Script requests and input the m18 shell carried in MainActivity: EventSource pieces as they
// arrive, a synchronous XHR (the core thread waits for its own fetch), and a text field the
// platform mirrors (focus on tap, edits back into the page).
static void request_and_input_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    go(&host, "/stream-page");
    int64_t until = wall_ms() + 5000;
    while (wall_ms() < until && strcmp(evaluate(browser, "window.got"), "one;two;") != 0)
        host_run_for(&host, 20);
    char *got = evaluate(browser, "window.got");
    check(strcmp(got, "one;two;") == 0, "event_source_pieces_arrive", got);
    go(&host, "/sync-page");
    char *sync = evaluate(browser, "window.sync");
    check(strcmp(sync, "200 POST s cors body cookie=null") == 0, "synchronous_xhr_waits_for_its_fetch", sync);
    // #74's navigator.sendBeacon rides the page's fetch path, which #67 moved into the core.
    int beacons = hits("/beacon");
    go(&host, "/beacon-page");
    until = wall_ms() + 3000;
    while (wall_ms() < until && hits("/beacon") == beacons)
        host_run_for(&host, 20);
    check(strcmp(evaluate(browser, "window.queued"), "true") == 0 && hits("/beacon") == beacons + 1, "send_beacon_posts_through_core", NULL);
    go(&host, "/field-page");
    char *box = evaluate(browser, "var r = document.getElementById('q').getBoundingClientRect(); (r.left + r.width / 2) + ' ' + (r.top + r.height / 2)");
    float x = 0;
    float y = 0;
    sscanf(box, "%f %f", &x, &y);
    browser_post_tap(browser, x, y, NULL);
    host_run_for(&host, 100);
    check(host.field_shown && strcmp(host.field_value, "hi") == 0, "tap_focuses_field_for_the_platform", host.field_value);
    const uint16_t hey[3] = {'h', 'e', 'y'};
    browser_post_edit(browser, hey, 3, 3, -1, -1);
    host_run_for(&host, 100);
    char *typed = evaluate(browser, "window.typed + ' ' + document.getElementById('q').value");
    check(strcmp(typed, "hey hey") == 0, "platform_edit_reaches_page", typed);
    stop(&host);
}

// Session and page store through the core: a restart restores tabs and history, the active
// tab shows its stored copy first ("Saved copy from ..."), then the network's copy.
static void session_cases(void)
{
    char directory[] = "/tmp/browser-core-test-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "session_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, 0, directory);
    go(&host, "/headers");
    go(&host, "/logs");
    browser_post_tab_open(browser);
    host_run_for(&host, 50);
    go(&host, "/turkish-meta");
    evaluate(browser, "history.pushState({}, '', '/pushed')");
    host_run_for(&host, 50);
    check(browser_tab_count(browser) == 2 && strstr(browser_tab_url(browser, browser_active_tab(browser)), "/pushed") != NULL, "push_state_entry",
          browser_tab_url(browser, browser_active_tab(browser)));
    browser_post_back(browser);
    host_run_until_loaded(&host, 5000);
    check(strstr(browser_tab_url(browser, browser_active_tab(browser)), "/turkish-meta") != NULL, "back_from_pushed_entry",
          browser_tab_url(browser, browser_active_tab(browser)));
    uint32_t first = browser_tab_id(browser, 0);
    browser_post_tab_switch(browser, first);
    host_run_until_loaded(&host, 5000);
    check(browser_active_tab(browser) == first && strcmp(title_of(browser), "logs") == 0, "switch_tab_shows_its_page", title_of(browser));
    stop(&host);

    browser = start(&host, 0, directory);
    host_run_for(&host, 30);
    check(browser_tab_count(browser) == 2 && browser_active_tab(browser) == browser_tab_id(browser, 0), "session_restores_tabs", NULL);
    host_run_until_loaded(&host, 5000);
    char restored[1024];
    snprintf(restored, sizeof restored, "status '%s', url %s, title '%s', chromes %llu, presents %llu", host.last_status_shown,
             browser_tab_url(browser, browser_active_tab(browser)), title_of(browser), (unsigned long long)host.counters.chromes,
             (unsigned long long)host.counters.presents);
    check(strstr(host.last_status_shown, "Saved copy from") != NULL && strcmp(title_of(browser), "logs") == 0, "restore_shows_stored_copy_first",
          restored);
    if (!strstr(host.last_status_shown, "Saved copy from"))
        printf("  trace:\n%s", host.trace);
    check(host.status[0] == 0, "network_copy_replaces_stored", host.status);
    browser_post_back(browser);
    host_run_until_loaded(&host, 5000);
    check(strcmp(title_of(browser), "document navigate none ?1") == 0, "restored_history_goes_back", title_of(browser));
    browser_post_tab_close(browser, browser_tab_id(browser, 1));
    host_run_for(&host, 30);
    check(browser_tab_count(browser) == 1, "close_tab", NULL);
    stop(&host);
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// Tab.appendConsole's cases from the m18 shell: repeats collapse to "(xN)" across appends, a
// form-feed line (console.clear()) empties it, a partial line is kept and ends a run.
static void console_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    BrowserTab *tab = browser_find_tab(browser, browser_active_tab(browser));
    tab_console_clear(tab);
    tab_console_append(tab, "a\nb\nb\nb\nc\n", strlen("a\nb\nb\nb\nc\n"));
    check(strcmp(tab->console, "a\nb (x3)\nc\n") == 0, "console_collapses_repeats_unit", tab->console);
    tab_console_append(tab, "c\n", strlen("c\n"));
    tab_console_append(tab, "c\n", strlen("c\n"));
    check(strcmp(tab->console, "a\nb (x3)\nc (x3)\n") == 0, "console_collapses_across_appends", tab->console);
    tab_console_append(tab, "before\n\f\nafter\n", strlen("before\n\f\nafter\n"));
    check(strcmp(tab->console, "after\n") == 0, "console_form_feed_clears", tab->console);
    tab_console_append(tab, "after\n", strlen("after\n"));
    check(strcmp(tab->console, "after (x2)\n") == 0, "console_repeat_after_clear", tab->console);
    tab_console_clear(tab);
    tab_console_append(tab, "x", strlen("x"));
    tab_console_append(tab, "x\n", strlen("x\n"));
    check(strcmp(tab->console, "xx\n") == 0, "console_partial_line_not_collapsed", tab->console);
    // The cap keeps the newest TAB_CONSOLE_LIMIT bytes, cut on a character boundary.
    char line[64];
    for (int index = 0; index < 30000; index++) {
        int length = snprintf(line, sizeof line, "line %d \xC3\xBC\n", index);
        tab_console_append(tab, line, (size_t)length);
    }
    check(tab->console_length <= TAB_CONSOLE_LIMIT && strstr(tab->console, "line 29999") != NULL && ((unsigned char)tab->console[0] & 0xC0) != 0x80,
          "console_capped_on_character_boundary", NULL);
    stop(&host);
}

// ---- #81: cancelled requests end ---------------------------------------------------------------------------
//
// The core frees a fetch slot (FetchSlot + its 4 KB arena) only when the platform answers the
// request; a cancel the platform never answers holds the slot for the process lifetime. Every
// way a page stops a request, CANCEL_COUNT times each, in the turn that started it (before the
// platform's thread got to it, mostly) and after the answer began; then nothing may stay in
// use, and a second round must reuse the first round's slots.

enum { CANCEL_COUNT = 12 };

static BrowserCounters counters_of(Browser *browser)
{
    BrowserCounters counters;
    browser_counters(browser, &counters);
    return counters;
}

static int no_slot_in_use(HostPlatform *host, void *opaque)
{
    (void)opaque;
    return counters_of(host->browser).fetch_slots_in_use == 0;
}

static int tab_settled(HostPlatform *host, void *opaque)
{
    (void)opaque;
    return !browser_tab_loading(host->browser, browser_active_tab(host->browser));
}

static int stopped_reaches(HostPlatform *host, void *opaque)
{
    char *stopped = evaluate(host->browser, "window.stopped");
    return atoi(stopped) >= *(int *)opaque;
}

// go() waits for the platform's threads to finish; with streams open that is never.
static void open_path(HostPlatform *host, const char *path)
{
    char url[512];
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", server.port, path);
    browser_post_navigate(host->browser, url, strlen(url));
    host_run_until(host, tab_settled, NULL, 5000);
}

static void post_path(HostPlatform *host, const char *path)
{
    char url[512];
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", server.port, path);
    browser_post_navigate(host->browser, url, strlen(url));
}

static void cancel_round(HostPlatform *host)
{
    Browser *browser = host->browser;
    char source[512];
    open_path(host, "/cancel-page");
    // In the turn that started them: start and cancel reach the platform in one poll.
    snprintf(source, sizeof source, "abortNow(%d, '/drip-now'); closeNow(%d, '/drip-close-now')", CANCEL_COUNT, CANCEL_COUNT);
    evaluate(browser, source);
    // Once the answer began: the server still sending (drip), or silent after one event (hold).
    snprintf(source, sizeof source, "abortAfterHead(%d, '/drip-head'); abortAfterHead(%d, '/hold-head'); closeAfterMessage(%d, '/hold-close')",
             CANCEL_COUNT, CANCEL_COUNT, CANCEL_COUNT);
    evaluate(browser, source);
    int expected = 3 * CANCEL_COUNT;
    host_run_until(host, stopped_reaches, &expected, 5000);
    // Whole answers. A navigation leaves its sheets in flight.
    post_path(host, "/cancel-sheets");
    host_run_for(host, 200);
    open_path(host, "/landing?1");
    // Images of a page that is left: the next page's first paint drops them.
    open_path(host, "/cancel-images");
    host_run_for(host, 200);
    open_path(host, "/landing?2");
    // A navigation replaced before its document came.
    post_path(host, "/slow-doc");
    post_path(host, "/landing?3");
    host_run_until(host, tab_settled, NULL, 5000);
    // A tab closed with streams and XHRs open.
    browser_post_tab_open(browser);
    host_run_for(host, 20);
    open_path(host, "/cancel-page");
    snprintf(source, sizeof source, "keepOpen(%d, '/hold-tab')", CANCEL_COUNT);
    evaluate(browser, source);
    expected = CANCEL_COUNT;
    host_run_until(host, stopped_reaches, &expected, 5000);
    browser_post_tab_close(browser, browser_active_tab(browser));
    // Well under the 10 s a held stream lasts and the 300 s stream timeout: the platform must
    // end them, not the server.
    host_run_until(host, no_slot_in_use, NULL, 3000);
}

// Dedicated workers through the core (#83): scripts, importScripts, fetch, sync XHR, EventSource
// and streamed bodies in a worker go out as the page's requests and come back to the worker.
static int until_value(HostPlatform *host, const char *expression, const char *expected, int timeout_ms)
{
    int64_t until = wall_ms() + timeout_ms;
    while (wall_ms() < until && strcmp(evaluate(host->browser, expression), expected) != 0)
        host_run_for(host, 20);
    return strcmp(evaluate(host->browser, expression), expected) == 0;
}

static void worker_case(HostPlatform *host, const char *name, const char *url, const char *options, const char *send, const char *expected)
{
    char source[1024];
    snprintf(source, sizeof source,
             "(function () { var w = new Worker('%s'%s%s); w.onmessage = function (e) { window.r['%s'] = String(e.data); };"
             " w.onerror = function (e) { window.r['%s'] = 'error ' + e.constructor.name; if (e.cancelable) e.preventDefault(); };"
             " %s%s%s })(); 'started'",
             url, options ? ", " : "", options ? options : "", name, name, send ? "w.postMessage(" : "", send ? send : "", send ? ");" : "");
    evaluate(host->browser, source);
    char expression[128];
    snprintf(expression, sizeof expression, "String(window.r['%s'])", name);
    int got = until_value(host, expression, expected, 5000);
    check(got, name, got ? NULL : evaluate(host->browser, expression));
}

static void worker_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    go(&host, "/worker-page");
    evaluate(browser, "window.r = {}; document.cookie = 'w=1; path=/'; 'ok'");
    worker_case(&host, "worker_script_over_http", "/w/echo.js", NULL, "'hi'", "echo hi");
    worker_case(&host, "import_scripts_in_order", "/w/imports.js", NULL, NULL, "number,two");
    worker_case(&host, "import_scripts_missing_is_network_error", "/w/import-missing.js", NULL, NULL, "NetworkError");
    worker_case(&host, "import_scripts_needs_javascript_type", "/w/import-html.js", NULL, NULL, "NetworkError");
    worker_case(&host, "fetch_in_worker_through_core", "/w/fetcher.js", NULL, NULL, "POST w cors payload cookie=w=1");
    worker_case(&host, "worker_fetch_sends_same_origin_cookies", "/w/cookies.js", NULL, NULL, "cookie=w=1");
    worker_case(&host, "sync_xhr_in_worker", "/w/sync.js", NULL, NULL, "200 var libValue = 1;");
    worker_case(&host, "module_worker_imports", "/w/module.js", "{ type: 'module' }", NULL, "module 7 module.js TypeError");
    worker_case(&host, "event_source_in_worker", "/w/es.js", NULL, NULL, "one;two;");
    worker_case(&host, "streamed_body_in_worker", "/w/stream.js", NULL, NULL, "data: one");
    worker_case(&host, "data_url_worker", "data:text/javascript,postMessage(location.protocol)", NULL, NULL, "data:");
    worker_case(&host, "nested_worker_requests_go_through_parent", "/w/nest-parent.js", NULL, NULL, "parent: 1 POST null cors deep cookie=w=1");
    worker_case(&host, "nested_worker_stream_through_parent", "/w/nest-stream-parent.js", NULL, NULL, "parent: one;two;");
    worker_case(&host, "missing_worker_script_fires_error", "/w/missing.js", NULL, NULL, "error Event");
    worker_case(&host, "html_worker_script_refused", "/w/html-type.js", NULL, NULL, "error Event");
    if (!console_has(browser, "did not load"))
        print_console(browser);
    check(console_has(browser, "Worker script http://127.0.0.1:") && console_has(browser, "did not load: HTTP 404"),
          "load_failure_said_on_console", NULL);
    // A navigation ends the page's workers; the core keeps running and the next page works.
    evaluate(browser, "new Worker('/w/es.js'); 'ok'");
    go(&host, "/worker-page");
    evaluate(browser, "window.r = {}; 'ok'");
    worker_case(&host, "workers_after_navigation", "/w/echo.js", NULL, "'again'", "echo again");
    stop(&host);
}

static void cancel_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    char detail[256];
    cancel_round(&host);
    BrowserCounters first = counters_of(browser);
    snprintf(detail, sizeof detail, "%llu of %llu slots in use", (unsigned long long)first.fetch_slots_in_use, (unsigned long long)first.fetch_slots);
    check(first.fetch_slots_in_use == 0, "cancelled_requests_release_their_slots", detail);
    cancel_round(&host);
    BrowserCounters second = counters_of(browser);
    snprintf(detail, sizeof detail, "%llu of %llu slots in use, %llu made after round one", (unsigned long long)second.fetch_slots_in_use,
             (unsigned long long)second.fetch_slots, (unsigned long long)first.fetch_slots);
    // A leak makes a slot per cancelled request (more than 80 a round); the in-flight peak of
    // the two rounds differs by timing only.
    check(second.fetch_slots_in_use == 0 && second.fetch_slots < first.fetch_slots + CANCEL_COUNT, "second_round_reuses_slots", detail);
    printf("  (slots made: %llu after round one, %llu after round two; the server saw %d of %d fetches and %d of %d EventSources"
           " cancelled in their own turn, %llu platform cancels in all)\n",
           (unsigned long long)first.fetch_slots, (unsigned long long)second.fetch_slots, hits("/drip-now"), 2 * CANCEL_COUNT,
           hits("/drip-close-now"), 2 * CANCEL_COUNT, (unsigned long long)host.counters.fetch_cancels);
    stop(&host);
}

// What a page sees when the fetch table is full. FETCH_SLOT_LIMIT (65535) is out of a test's
// reach, so the limit drops to 4 and four held streams fill it.
static void slot_table_full_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    open_path(&host, "/cancel-page");
    check(counters_of(browser).fetch_slots <= 4, "page_made_at_most_four_slots", NULL);
    browser->fetch_slot_limit = 4;
    evaluate(browser, "window.holds = []; for (var i = 0; i < 4; i++) (function (controller) { window.holds.push(controller);"
                      " fetch('/hold-full?' + i, {signal: controller.signal}).then(function () { window.stopped++; }, function () {}); })(new AbortController());");
    int expected = 4;
    host_run_until(&host, stopped_reaches, &expected, 5000);
    check(counters_of(browser).fetch_slots_in_use == 4, "four_streams_fill_the_table", NULL);
    evaluate(browser, "window.seen = {};"
                      "fetch('/slow?full').then(function (r) { seen.fetch = 'resolved ' + r.status; }, function (e) { seen.fetch = e.name + ': ' + e.message; });"
                      "var x = new XMLHttpRequest(); x.onload = function () { seen.xhr = 'load ' + x.status; };"
                      " x.onerror = function () { seen.xhr = 'error ' + x.status; }; x.open('GET', '/slow?fullx'); x.send();"
                      "var s = document.createElement('script'); s.onload = function () { seen.script = 'load'; };"
                      " s.onerror = function () { seen.script = 'error'; }; s.src = '/slow?fulls'; document.head.appendChild(s);"
                      "var image = new Image(); image.onload = function () { seen.image = 'load'; };"
                      " image.onerror = function () { seen.image = 'error'; }; image.src = '/slow?fulli'; document.body.appendChild(image);");
    host_run_for(&host, 1000);
    char *seen = evaluate(browser, "JSON.stringify(window.seen)");
    printf("  (full table, page side: %s)\n", seen);
    post_path(&host, "/landing");
    host_run_for(&host, 1000);
    uint32_t tab = browser_active_tab(browser);
    printf("  (full table, navigation to /landing: tab url %s, title \"%s\", loading %d; chrome url %s, loading %d, progress %.2f)\n",
           browser_tab_url(browser, tab), title_of(browser), browser_tab_loading(browser, tab), host.url, host.loading, host.progress);
    char console[600];
    size_t length = 0;
    const char *text = browser_tab_console(browser, tab, &length);
    snprintf(console, sizeof console, "%.*s", (int)(length > 500 ? 500 : length), text);
    printf("  (full table, console: %s)\n", console);
    // Freed slots serve again.
    evaluate(browser, "window.holds.forEach(function (controller) { controller.abort(); })");
    host_run_until(&host, no_slot_in_use, NULL, 3000);
    open_path(&host, "/landing");
    check(strcmp(title_of(browser), "landed") == 0, "navigation_after_the_table_frees", title_of(browser));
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
    fixture_loads();
    console_cases();
    if (server_start() == 0) {
        network_cases();
        request_and_input_cases();
        worker_cases();
        session_cases();
        cancel_cases();
        slot_table_full_cases();
    } else
        check(0, "loopback_server_starts", NULL);
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("browser");
}
