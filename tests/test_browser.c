// The browser core on the host platform (#67): page loads from fixtures and from a loopback
// HTTP server written here, through the same code the APK runs. The cases carry the m18
// shell's tests over (PageTest's network cases, the load path SiteProbe drove), plus the
// orchestration that only existed in MainActivity before: progressive first paint, stored
// copies, history, session restore, script-driven navigations.
#include <arpa/inet.h>
#include <errno.h>
#include <malloc.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "cookie.h"
#include "error_log.h"
#include "host_platform.h"
#include "js_page.h"
#include "layout.h"
#include "linux_bindings.h"
#include "script_cache.h"
#include "url.h"
#include "win32_bindings.h"

#define HONEST_UA "Mozilla/5.0 (Android 16; Mobile) Browser/0.0-test"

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
    config.honest_user_agent = HONEST_UA;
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

// Every user action goes in by name (#85), as the skins post it.
static void post_command(Browser *browser, const char *name, const char *argument)
{
    browser_post_command(browser, name, argument ? argument : "", argument ? strlen(argument) : 0);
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
    post_command(browser, "navigate", "news.ycombinator.com");
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Hacker News") == 0, "typed_address_loads_hackernews",
          browser_tab_title(browser, browser_active_tab(browser)));
    // The HN sheet came from the fixture map and styles the page: the orange header bar.
    char *color = evaluate(browser, "getComputedStyle(document.querySelector('td[bgcolor]') || document.body).backgroundColor");
    check(strstr(color, "255, 102, 0") != NULL, "hackernews_sheet_applied", color);
    check(strcmp(host.url, "https://news.ycombinator.com") == 0, "typed_url_in_chrome", host.url);
    post_command(browser, "back", NULL);
    host_run_until_loaded(&host, 10000);
    check(strcmp(browser_tab_title(browser, browser_active_tab(browser)), "Example Domain") == 0, "back_returns", NULL);
    if (console_has(browser, "Uncaught"))
        print_console(browser);
    stop(&host);
}

// #100: the owner's m46 console on sahibinden.com's login page, through the whole load path.
// The fixture is a reconstruction around the four real scripts (sites/sahibinden-login.html
// says why). Before the fix this printed the owner's three errors at the owner's positions:
// "unsupported selector" (AngularJS's [ng\:jq] probe), 'controller' of undefined (the login
// controller, after the bundle died) and 'length' of undefined (analytics reading
// document.referrer from a requestAnimationFrame poll, hence the run after load).
static void sahibinden_login_loads(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    char map[1024];
    snprintf(map, sizeof map, "%s/loads/sahibinden-login.map", fixtures);
    host_platform_load_map(&host, map, fixtures);
    host.fixtures_only = 1;
    browser_post_navigate(browser, "https://secure.sahibinden.com/login", 35);
    check(host_run_until_loaded(&host, 15000), "sahibinden_login_loads", NULL);
    host_run_for(&host, 2000);
    int clean = !console_has(browser, "unsupported selector") && !console_has(browser, "'controller'") && !console_has(browser, "'length'");
    check(clean, "sahibinden_login_no_owner_errors", NULL);
    if (!clean)
        print_console(browser);
    check(strcmp(evaluate(browser, "[typeof responsiveApp, typeof angular.element(document.body).injector].join()"), "object,function") == 0,
          "sahibinden_login_angular_ran", evaluate(browser, "typeof responsiveApp"));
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
    // 128 distinct request paths: past that hits() stops seeing new ones (it was 64 and full).
    char paths[128][128];
    int hits[128];
    int path_count;
    char last_cookie[512];
    char last_image_accept[256];  // the Accept of the last /accept-image request
    char agent_requests[32][160];  // #190: "<target> <User-Agent>" of every /uaprobe request, in arrival order
    int agent_request_count;
} Server;

static Server server;

static void count_hit(const char *path)
{
    pthread_mutex_lock(&server.lock);
    int index = 0;
    while (index < server.path_count && strcmp(server.paths[index], path) != 0)
        index++;
    if (index == server.path_count && index < 128) {
        snprintf(server.paths[index], sizeof server.paths[0], "%.127s", path);
        server.path_count++;
    }
    if (index < 128)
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
    if (strncmp(path, "/uaprobe", 8) == 0) {
        char agent[256];
        request_header(request, "User-Agent", agent, sizeof agent);
        pthread_mutex_lock(&server.lock);
        if (server.agent_request_count < 32)
            snprintf(server.agent_requests[server.agent_request_count++], sizeof server.agent_requests[0], "%.60s %.90s", target, agent);
        pthread_mutex_unlock(&server.lock);
    }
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
    } else if (strcmp(path, "/accept") == 0) {
        request_header(request, "Accept", value[0], sizeof value[0]);
        snprintf(answer, sizeof answer, "<title>%s</title><img src='/accept-image'>", value[0]);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/accept-image") == 0) {
        request_header(request, "Accept", value[0], sizeof value[0]);
        pthread_mutex_lock(&server.lock);
        snprintf(server.last_image_accept, sizeof server.last_image_accept, "%s", value[0]);
        pthread_mutex_unlock(&server.lock);
        respond(connection, 404, "", "", 0);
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
    } else if (strcmp(path, "/to-file") == 0) {
        // #191: a web server answering with a redirect to a local file.
        respond(connection, 302, "Location: file:///etc/hostname\r\n", "", 0);
    } else if (strcmp(path, "/cookie-next") == 0) {
        request_header(request, "Cookie", value[0], sizeof value[0]);
        snprintf(answer, sizeof answer, "<title>cookie %s</title>", value[0]);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/turkish-header") == 0) {
        // "Şişli ğ" in windows-1254: the header names the charset.
        respond(connection, 200, "Content-Type: text/html; charset=windows-1254\r\n", "<title>\xDE\x69\xFE\x6C\x69 \xF0</title>", 22);
    } else if (strcmp(path, "/server-timing") == 0) {
        // #190: two Server-Timing lines reach the navigation entry as one list.
        respond(connection, 200, "Content-Type: text/html\r\nServer-Timing: db;dur=53, cache;desc=\"Cache Read\"\r\nserver-timing: app;dur=1.5\r\n",
                "<title>timing</title>", 21);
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
    } else if (strcmp(path, "/mime-page") == 0) {
        // #113 (7): an AdSense frame logged "SyntaxError: unexpected token '<'" at an HTML answer
        // run as script. Fetch blocks a script whose type is image/audio/video/text/csv, and any
        // non-JavaScript type under X-Content-Type-Options: nosniff (doubleclick's output=html sends it).
        const char *page = "<title>mime</title><script>window.events = [];</script>"
                           "<script src='/mime/html-nosniff.js' onload=\"events.push('parser html load')\" onerror=\"events.push('parser html error')\"></script>"
                           "<script src='/mime/image.js' onload=\"events.push('parser image load')\" onerror=\"events.push('parser image error')\"></script>"
                           "<script src='/mime/plain.js'></script><script src='/mime/js-nosniff.js'></script>"
                           "<script>document.write('<script type=\"text/html\"><div>template</div><\\/script>');"
                           "var s = document.createElement('script'); s.onload = function () { events.push('inserted html load'); };"
                           " s.onerror = function () { events.push('inserted html error'); }; s.src = '/mime/html-nosniff.js?inserted';"
                           " document.head.appendChild(s);</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/mime/html-nosniff.js") == 0) {
        const char *html = "<!doctype html><html><body>an ad</body></html>";
        respond(connection, 200, "Content-Type: text/html; charset=UTF-8\r\nX-Content-Type-Options: nosniff\r\n", html, strlen(html));
    } else if (strcmp(path, "/mime/image.js") == 0) {
        respond(connection, 200, "Content-Type: image/png\r\n", "window.imageRan = 1;", 20);
    } else if (strcmp(path, "/mime/plain.js") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "window.plainRan = 1;", 20);
    } else if (strcmp(path, "/mime/js-nosniff.js") == 0) {
        respond(connection, 200, "Content-Type: text/javascript; charset=utf-8\r\nX-Content-Type-Options: NoSniff, x\r\n", "window.jsRan = 1;", 17);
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
    } else if (strcmp(path, "/open-page") == 0) {
        // #111: window.open from a script (no user activation) and from a tap's click listener.
        const char *page = "<title>open</title><div id=b style='display:block;width:300px;height:100px'>open</div>"
                           "<script>window.scripted = typeof window.open + ' ' + window.open('/landing', '_blank');"
                           "document.getElementById('b').addEventListener('click', function () {"
                           " window.tapped = String(window.open('/landing', '_blank', 'noopener')); window.again = String(window.open('/landing')); });</script>";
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
            {"/w/digest.js", "text/javascript", "crypto.subtle.digest('SHA-256', new TextEncoder().encode('abc')).then(function (b) {"
                                                " postMessage(Object.prototype.toString.call(crypto.subtle) + ' ' + new Uint8Array(b).slice(0, 4).join('.')); },"
                                                " function (e) { postMessage('rejected ' + e.name); });"},
            {"/w/fetch-refused.js", "text/javascript", "fetch('http://127.0.0.1:1/i/x').then(function (r) { postMessage('resolved ' + r.status); },"
                                                       " function (e) { postMessage('rejected ' + e.name); });"},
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
    } else if (strcmp(path, "/features-page") == 0) {
        // #86 per-site features: one of everything a feature switch removes.
        const char *page = "<title>features</title><noscript><meta name=no-js content=1></noscript><img src=/feature.png width=10 height=10>"
                           "<noscript><p id=fallback>no script here</p></noscript>"
                           "<script src=/feature.js></script><script>window.inline = 1; window.hasWorker = 'Worker' in window</script>"
                           "<a id=next href=/landing style='display:block;width:200px;height:40px'>next</a>"
                           "<form action=/posted method=get><input name=q value=nojs><input type=submit id=go value=Go"
                           " style='display:block;width:100px;height:40px'></form>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/feature.js") == 0) {
        respond(connection, 200, "Content-Type: text/javascript\r\n", "window.external = 1;", 20);
    } else if (strcmp(path, "/feature.png") == 0) {
        respond(connection, 200, "Content-Type: image/png\r\n", "not really a png", 16);
    } else if (strcmp(path, "/big-script-page") == 0) {
        const char *page = "<title>big</title><script src=/big.js></script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/big.js") == 0) {
        // Past SCRIPT_CACHE_MINIMUM_SOURCE, so the cache would keep it.
        char script[4096];
        size_t length = (size_t)snprintf(script, sizeof script, "window.big = 1;\n");
        while (length + 40 < sizeof script)
            length += (size_t)snprintf(script + length, sizeof script - length, "window.filler%zu = %zu;\n", length, length);
        respond(connection, 200, "Content-Type: text/javascript\r\n", script, length);
    } else if (strcmp(path, "/huge-script-page") == 0) {
        const char *page = "<title>huge</title><script src=/huge.js></script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/huge.js") == 0) {
        // #93: YouTube's app script is 10.8 MB. Whitespace up to the last statement, so only a whole
        // body sets the global.
        const char *tail = "window.hugeTail = 'whole';";
        size_t length = (size_t)11 * 1024 * 1024;
        char *script = malloc(length);
        memset(script, ' ', length);
        memcpy(script + length - strlen(tail), tail, strlen(tail));
        respond(connection, 200, "Content-Type: text/javascript\r\n", script, length);
        free(script);
    } else if (strcmp(path, "/uaprobe-top") == 0) {
        // #190: a page with a frame on another host (localhost, the page is 127.0.0.1), which fetches and starts a worker.
        snprintf(answer, sizeof answer,
                 "<title>top</title><iframe id=f src='http://localhost:%d/uaprobe-frame'></iframe>"
                 "<script>window.workerUa = 'none'; window.xhrUa = 'none';"
                 "var w = new Worker('/uaprobe-worker.js'); w.onmessage = function (e) { window.workerUa = e.data; };</script>",
                 server.port);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/uaprobe-frame") == 0) {
        const char *page = "<title>frame</title><script>window.frameWorkerUa = 'none';"
                           "var x = new XMLHttpRequest(); x.open('GET', '/uaprobe-xhr-frame'); x.send();"
                           "fetch('/uaprobe-fetch-frame');"
                           "var w = new Worker('/uaprobe-worker.js?frame'); w.onmessage = function (e) { window.frameWorkerUa = e.data; };</script>"
                           "<img src='/uaprobe-image-frame.png'>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strncmp(path, "/uaprobe-worker.js", 18) == 0) {
        const char *script = "fetch('/uaprobe-fetch-worker').then(function () { postMessage(navigator.userAgent + '|' + navigator.vendor + '|' + navigator.appVersion); });";
        respond(connection, 200, "Content-Type: text/javascript\r\n", script, strlen(script));
    } else if (strncmp(path, "/uaprobe-", 9) == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\n", "ok", 2);
    } else if (strcmp(path, "/ua") == 0) {
        request_header(request, "User-Agent", value[0], sizeof value[0]);
        snprintf(answer, sizeof answer, "<title>%s</title>", value[0]);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/find-page") == 0) {
        // #85 find: two matches a screen apart, one inside a script (not drawn: not a match).
        const char *page = "<title>find</title><p>Alpha one</p><script>var alpha = 1;</script><div style='height:3000px'></div>"
                           "<p>beta</p><p>the second ALPHA</p>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/cancel-images") == 0) {
        const char *page = "<title>images</title><img src='/slow?i1' width=20 height=20><img src='/slow?i2' width=20 height=20>"
                           "<img src='/slow?i3' width=20 height=20><img src='/slow?i4' width=20 height=20>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/frame-twice") == 0) {
        // #124: deepmind.google's YouTube embed. The iframe API sets the frame's src, then sets it
        // again (with &playsinline=1) in a later task, before the first document has answered.
        const char *page = "<title>frame twice</title><iframe id=f></iframe><script>var f = document.getElementById('f');"
                           " f.src = '/frame-doc?first'; setTimeout(function () { f.src = '/frame-doc?second'; }, 20);</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/frame-doc") == 0) {
        // The first navigation answers first; the second arrives while the first's external
        // script is still in flight. Three inline scripts each, so a document parsed twice into
        // one load shows up as a doubled run count (or a crash: its script array overflows).
        int first = strstr(target, "first") != NULL;
        sleep_ms(first ? 50 : 300);
        snprintf(answer, sizeof answer,
                 "<title>%s</title><script>window.runs = (window.runs || 0) + 1</script><script>window.runs++</script>"
                 "<script>window.runs++</script><script src='/slow?frame-%s'></script>",
                 first ? "first" : "second", first ? "first" : "second");
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/frame-images") == 0) {
        // #151: images inside iframes. Each frame makes one Image (a data: URL, an http GIF, a
        // 404) and a 300 ms timer, and posts what fires to the top page (a postMessage is a task
        // in the receiving window: #148's "lost" frame timer was a message nobody ran).
        const char *page = "<title>frame images</title><script>window.got = []; window.addEventListener('message', function (e) { got.push(e.data); });</script>"
                           "<iframe src='/frame-img?data'></iframe><iframe src='/frame-img?http'></iframe><iframe src='/frame-img?missing'></iframe>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/frame-img") == 0) {
        const char *kind = strstr(target, "data") ? "data" : strstr(target, "http") ? "http" : "missing";
        const char *source = strcmp(kind, "data") == 0 ? "data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7"
                             : strcmp(kind, "http") == 0 ? "/pixel.gif" : "/gone.gif";
        snprintf(answer, sizeof answer,
                 "<script>var img = new Image(); img.onload = function () { parent.postMessage('%s load ' + img.naturalWidth, '*'); };"
                 " img.onerror = function () { parent.postMessage('%s error', '*'); }; img.src = '%s';"
                 " setTimeout(function () { parent.postMessage('%s timer', '*'); }, 300);</script>",
                 kind, kind, source, kind);
        respond(connection, 200, "Content-Type: text/html\r\n", answer, strlen(answer));
    } else if (strcmp(path, "/size-only-images") == 0) {
        // #173: an image whose dimensions decode and whose pixels do not, in the top document and
        // in a frame. Each reports load/error with the natural size, then what decode() says.
        const char *page = "<title>size only</title><script>window.got = []; window.addEventListener('message', function (e) { got.push(e.data); });"
                           " var img = new Image(); img.onload = function () { got.push('top load ' + img.naturalWidth + 'x' + img.naturalHeight + ' ' + img.complete);"
                           " img.decode().then(function () { got.push('top decode resolved'); }, function (e) { got.push('top decode ' + e.name); }); };"
                           " img.onerror = function () { got.push('top error'); }; img.src = '/size-only.png';</script>"
                           "<iframe src='/size-only-frame'></iframe>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/size-only-frame") == 0) {
        const char *page = "<script>var img = new Image(); img.onload = function () { parent.postMessage('frame load ' + img.naturalWidth + 'x' + img.naturalHeight, '*');"
                           " img.decode().then(function () { parent.postMessage('frame decode resolved', '*'); },"
                           " function (e) { parent.postMessage('frame decode ' + e.name, '*'); }); };"
                           " img.onerror = function () { parent.postMessage('frame error', '*'); }; img.src = '/size-only.png';</script>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/size-only.png") == 0) {
        // A valid 3x2 gray IHDR over an IDAT that is not a zlib stream (CRCs valid).
        static const unsigned char png[] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
            0x00, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0xb8, 0x1f, 0x39, 0xc6, 0x00, 0x00, 0x00, 0x08, 0x49, 0x44, 0x41, 0x54, 0x01, 0xe0, 0x07,
            0x1f, 0x55, 0xaa, 0x12, 0x34, 0xaf, 0x8b, 0x68, 0xa5, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
        respond(connection, 200, "Content-Type: image/png\r\n", (const char *)png, sizeof png);
    } else if (strcmp(path, "/pixel.gif") == 0) {
        static const unsigned char gif[] = {0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x01, 0x00, 0x01, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00,
                                            0xff, 0xff, 0xff, 0x21, 0xf9, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x00,
                                            0x01, 0x00, 0x01, 0x00, 0x00, 0x02, 0x01, 0x44, 0x00, 0x3b};
        respond(connection, 200, "Content-Type: image/gif\r\n", (const char *)gif, sizeof gif);
    } else if (strcmp(path, "/dl-page") == 0) {
        // #134: a page with a download link whose server would have it shown, and a failing one.
        const char *page = "<title>downloads</title><p><a id=named href='/dl-html' download='chosen.bin'>save</a></p>"
                           "<p><a id=missing href='/dl-missing' download>missing</a></p>";
        respond(connection, 200, "Content-Type: text/html\r\n", page, strlen(page));
    } else if (strcmp(path, "/dl-attachment") == 0) {
        respond(connection, 200, "Content-Type: text/plain\r\nContent-Disposition: attachment; filename=\"report.txt\"\r\n", "report body", 11);
    } else if (strcmp(path, "/dl-html") == 0) {
        const char *html = "<p>shown, unless the link said download</p>";
        respond(connection, 200, "Content-Type: text/html\r\n", html, strlen(html));
    } else if (strcmp(path, "/dl-big.zip") == 0) {
        // Past FETCH_MAXIMUM_BODY_BYTES (32 MB): a page's body would be cut there, a download is not.
        size_t length = (size_t)40 * 1024 * 1024 + 7;
        char *bytes = malloc(length);
        for (size_t index = 0; index < length; index++)
            bytes[index] = (char)(index * 31 + 7);
        respond(connection, 200, "Content-Type: application/zip\r\n", bytes, length);
        free(bytes);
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

// A platform WebP/AVIF decoder that is never asked: only its presence matters below.
static int decode_image_stub(void *context, const uint8_t *bytes, size_t length, uint32_t maximum_width, uint32_t maximum_height,
                             PlatformImage *image)
{
    (void)context;
    (void)bytes;
    (void)length;
    (void)maximum_width;
    (void)maximum_height;
    (void)image;
    return -1;
}

// #155: myanimelist.net picks .webp cover URLs when the document request's Accept names
// image/webp. Every request said image/avif,image/webp, while the Windows skin has no
// decode_image (src/win32/win32_platform.c): every cover there was broken. Accept names those
// two only when the platform can decode them; the host platform has no decoder, like Windows.
static void accept_follows_decoders(void)
{
    HostPlatform host;
    start(&host, 0, NULL);
    go(&host, "/accept");
    host_run_for(&host, 1000);
    char document_accept[256];
    snprintf(document_accept, sizeof document_accept, "%s", title_of(host.browser));
    pthread_mutex_lock(&server.lock);
    char image_accept[256];
    snprintf(image_accept, sizeof image_accept, "%s", server.last_image_accept);
    pthread_mutex_unlock(&server.lock);
    char detail[600];
    snprintf(detail, sizeof detail, "document '%s', image '%s'", document_accept, image_accept);
    check(strcmp(document_accept, "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8") == 0 &&
              strcmp(image_accept, "image/apng,image/*,*/*;q=0.8") == 0,
          "accept_without_platform_decoder_names_no_webp", detail);
    stop(&host);

    host_platform_init(&host, 0);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(&host);
    config.platform.decode_image = decode_image_stub;
    config.user_agent = "Mozilla/5.0";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 1;
    host.browser = browser_create(&config);
    go(&host, "/accept");
    host_run_for(&host, 1000);
    snprintf(document_accept, sizeof document_accept, "%s", title_of(host.browser));
    pthread_mutex_lock(&server.lock);
    snprintf(image_accept, sizeof image_accept, "%s", server.last_image_accept);
    pthread_mutex_unlock(&server.lock);
    snprintf(detail, sizeof detail, "document '%s', image '%s'", document_accept, image_accept);
    check(strcmp(document_accept, "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8") == 0 &&
              strcmp(image_accept, "image/avif,image/webp,image/apng,image/*,*/*;q=0.8") == 0,
          "accept_with_platform_decoder_names_webp", detail);
    stop(&host);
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
    // #93: a script past the old 5 MB body cut runs whole (the cut one was a SyntaxError).
    go(&host, "/huge-script-page");
    char *tail = evaluate(browser, "String(window.hugeTail)");
    check(strcmp(tail, "whole") == 0, "script_over_5_mb_runs_whole", tail);
    evaluate(browser, "fetch('/huge.js').then(function (r) { return r.text(); }).then(function (t) { window.hugeLength = t.length; })");
    host_run_for(&host, 3000);
    char *huge_length = evaluate(browser, "String(window.hugeLength)");
    check(strcmp(huge_length, "11534336") == 0, "fetch_body_over_5_mb_whole", huge_length);
    // #124: a frame navigated again before its first document answered. Both answers used to
    // find the newer load (same frame, same generation), so it parsed two documents into one
    // script array sized for the first: out-of-bounds writes in the load arena, then a SIGSEGV in
    // prepare_subresources on deepmind.google. The newer navigation must win, the older load
    // must be gone, and each of the shown document's scripts must run once.
    go(&host, "/frame-twice");
    host_run_for(&host, 2500);
    char *frame_state = evaluate(browser, "[f.contentDocument && f.contentDocument.title, f.contentWindow && f.contentWindow.runs].join()");
    BrowserTab *frame_tab = browser_find_tab(browser, browser_active_tab(browser));
    check(strcmp(frame_state, "second,3") == 0, "frame_renavigated_before_answer_newest_wins", frame_state);
    check(frame_tab && frame_tab->frame_loads == NULL, "frame_renavigated_before_answer_no_stale_load", NULL);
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
    // #190: a path or file: URL given to the skin (tab.new is what the command line posts) is read
    // from disk, with its relative sheet; it is neither a search nor a fetch, and a web page cannot
    // name a file.
    {
        char directory[] = "/tmp/browser-test-file-XXXXXX";
        check(mkdtemp(directory) != NULL, "file_load_temp_directory", directory);
        char page_path[300];
        char sheet_path[300];
        snprintf(page_path, sizeof page_path, "%s/my page.html", directory);
        snprintf(sheet_path, sizeof sheet_path, "%s/s.css", directory);
        FILE *page_file = fopen(page_path, "w");
        FILE *sheet_file = fopen(sheet_path, "w");
        check(page_file && sheet_file, "file_load_fixture_written", directory);
        if (page_file && sheet_file) {
            fputs("<title>from a file</title><link rel=stylesheet href=s.css><p id=p>x</p>", page_file);
            fputs("#p { color: rgb(1, 2, 3) }", sheet_file);
        }
        if (page_file)
            fclose(page_file);
        if (sheet_file)
            fclose(sheet_file);
        uint64_t fetches_before = browser->counters.fetches;
        browser_post_command(host.browser, "tab.new", page_path, strlen(page_path));
        host_run_until_loaded(&host, 15000);
        check(strcmp(title_of(browser), "from a file") == 0, "file_load_absolute_path_title", title_of(browser));
        char expected_url[400];
        snprintf(expected_url, sizeof expected_url, "file://%s/my%%20page.html", directory);
        const char *loaded_url = browser_tab_url(browser, browser_active_tab(browser));
        check(strcmp(loaded_url, expected_url) == 0, "file_load_url_is_file_url", loaded_url);
        char *color = evaluate(browser, "getComputedStyle(document.getElementById('p')).color");
        check(strcmp(color, "rgb(1, 2, 3)") == 0, "file_load_relative_sheet_applied", color);
        check(browser->counters.fetches == fetches_before, "file_load_no_platform_fetch", NULL);
        char missing[300];
        snprintf(missing, sizeof missing, "file://%s/missing.html", directory);
        browser_post_command(host.browser, "tab.new", missing, strlen(missing));
        host_run_until_loaded(&host, 15000);
        loaded_url = browser_tab_url(browser, browser_active_tab(browser));
        check(strstr(loaded_url, "/missing.html") != NULL && strncmp(loaded_url, "file://", 7) == 0, "file_load_missing_stays_a_file_url", loaded_url);
        char *directory_url = NULL;
        check(asprintf(&directory_url, "file://%s", directory) > 0, "file_load_directory_url", NULL);
        browser_post_command(host.browser, "tab.new", directory_url, strlen(directory_url));
        host_run_until_loaded(&host, 15000);
        loaded_url = browser_tab_url(browser, browser_active_tab(browser));
        check(strncmp(loaded_url, "file://", 7) == 0, "file_load_directory_is_not_a_search", loaded_url);
        free(directory_url);
        // A web page's own request for a file is refused (fetch from an http page).
        go(&host, "/server-timing");
        char *refused = evaluate(browser, "var r = 'pending'; fetch('file:///etc/hostname').then(function () { r = 'read'; }, function () { r = 'refused'; }); r");
        (void)refused;
        host_run_for(&host, 500);
        char *refused_state = evaluate(browser, "r");
        check(strcmp(refused_state, "refused") == 0, "web_page_fetch_of_file_refused", refused_state);
        // #191: a web server redirecting to a file: URL is refused, for a navigation and for a fetch.
        go(&host, "/to-file");
        loaded_url = browser_tab_url(browser, browser_active_tab(browser));
        check(strncmp(loaded_url, "file://", 7) != 0, "http_redirect_to_file_navigation_refused", loaded_url);
        go(&host, "/server-timing");
        evaluate(browser, "var rr = 'pending'; fetch('/to-file').then(function (r) { rr = 'read'; }, function () { rr = 'refused'; }); rr");
        host_run_for(&host, 500);
        char *redirect_state = evaluate(browser, "rr");
        check(strcmp(redirect_state, "refused") == 0, "http_redirect_to_file_fetch_refused", redirect_state);
        unlink(page_path);
        unlink(sheet_path);
        rmdir(directory);
    }
    // #191: a page that is itself a file may load its subresources from disk (as Chrome does) but its
    // script cannot read the disk. The JS layer already refuses file: in fetch, XHR, EventSource, workers
    // and module imports (net.js); these pin that, and the last check pins the core's own wall under it.
    {
        char directory[] = "/tmp/browser-test-file-script-XXXXXX";
        check(mkdtemp(directory) != NULL, "file_script_temp_directory", directory);
        static const uint8_t png[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
                                      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
                                      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xFF, 0xFF, 0x3F,
                                      0x00, 0x05, 0xFE, 0x02, 0xFE, 0xA7, 0x35, 0x81, 0x84, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
                                      0x44, 0xAE, 0x42, 0x60, 0x82};
        const struct {
            const char *name;
            const char *text;
        } files[] = {
            {"secret.txt", "secret"},
            {"lib.js", "window.libLoaded = 'yes';"},
            {"mod.mjs", "export var leaked = 'module read';"},
            {"worker.js", "var x = new XMLHttpRequest(); try { x.open('GET', 'secret.txt', false); x.send(); postMessage('read ' + x.status); } catch (e) { postMessage('refused'); }"},
            {"main.html",
             "<title>file script</title><script src=lib.js></script><img src=pix.png>"
             "<script>window.r = {};"
             "function t(name, p) { p.then(function () { r[name] = 'read'; }, function () { r[name] = 'refused'; }); }"
             "t('fetch_sibling', fetch('secret.txt')); t('fetch_outside', fetch('file:///etc/hostname'));"
             "t('module', import('./mod.mjs'));"
             "var x = new XMLHttpRequest(); x.onload = function () { r.xhr = 'read'; }; x.onerror = function () { r.xhr = 'refused'; };"
             "x.open('GET', 'file:///etc/hostname'); x.send();"
             "try { var s = new XMLHttpRequest(); s.open('GET', 'secret.txt', false); s.send(); r.sync = s.status ? 'read' : 'refused'; } catch (e) { r.sync = 'refused'; }"
             "try { var es = new EventSource('secret.txt'); es.onopen = function () { r.eventsource = 'read'; }; es.onerror = function () { if (!r.eventsource) r.eventsource = 'refused'; }; } catch (e) { r.eventsource = 'refused'; }"
             "try { var w = new Worker('worker.js'); w.onmessage = function (e) { r.worker = e.data.indexOf('read') == 0 ? 'read' : 'refused'; }; } catch (e) { r.worker = 'refused'; }"
             "</script>"},
        };
        for (size_t index = 0; index < sizeof files / sizeof files[0]; index++) {
            char path[300];
            snprintf(path, sizeof path, "%s/%s", directory, files[index].name);
            FILE *file = fopen(path, "w");
            if (file) {
                fputs(files[index].text, file);
                fclose(file);
            }
        }
        char png_path[300];
        snprintf(png_path, sizeof png_path, "%s/pix.png", directory);
        FILE *png_file = fopen(png_path, "wb");
        if (png_file) {
            fwrite(png, 1, sizeof png, png_file);
            fclose(png_file);
        }
        char main_path[300];
        snprintf(main_path, sizeof main_path, "%s/main.html", directory);
        browser_post_command(host.browser, "tab.new", main_path, strlen(main_path));
        host_run_until_loaded(&host, 15000);
        host_run_for(&host, 1000);
        char *state = evaluate(browser, "window.libLoaded + ' ' + document.images[0].naturalWidth");
        check(strcmp(state, "yes 1") == 0, "file_page_subresources_still_load", state);
        const char *keys[] = {"fetch_sibling", "fetch_outside", "module", "xhr", "sync", "eventsource"};
        for (size_t index = 0; index < sizeof keys / sizeof keys[0]; index++) {
            char expression[64];
            char label[64];
            snprintf(expression, sizeof expression, "String(r.%s)", keys[index]);
            snprintf(label, sizeof label, "file_page_script_%s_refused", keys[index]);
            char *value = evaluate(browser, expression);
            check(strcmp(value, "refused") == 0, label, value);
        }
        char *worker_state = evaluate(browser, "String(r.worker)");
        check(strcmp(worker_state, "read") != 0, "file_page_worker_cannot_read_file", worker_state);
        char secret_url[400];
        snprintf(secret_url, sizeof secret_url, "file://%s/secret.txt", directory);
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = OWNER_BLOCKING;
        spec.destination = DESTINATION_SCRIPT;
        spec.tab = browser_active_tab(browser);
        spec.url = secret_url;
        spec.accept = "*/*";
        FetchSlot *blocked = NULL;
        int blocked_result = fetch_blocking(browser, &spec, &blocked);
        check(blocked_result == 0 && blocked && blocked->result_error != NULL && blocked->result_body_length == 0, "file_page_script_owner_cannot_read_file",
              blocked && blocked->result_error ? blocked->result_error : "read");
        if (blocked)
            fetch_release(browser, blocked);
        for (size_t index = 0; index < sizeof files / sizeof files[0]; index++) {
            char path[300];
            snprintf(path, sizeof path, "%s/%s", directory, files[index].name);
            unlink(path);
        }
        unlink(png_path);
        rmdir(directory);
    }
    // #190: the document's Server-Timing header lines reach performance.getEntriesByType('navigation'),
    // and a later page without one starts with none.
    go(&host, "/server-timing");
    char *server_timing = evaluate(browser, "performance.getEntriesByType('navigation')[0].serverTiming.map(function (e) { return e.name + '=' + e.duration + '/' + e.description; }).join(' ')");
    check(strcmp(server_timing, "db=53/ cache=0/Cache Read app=1.5/") == 0, "server_timing_from_response_headers", server_timing);
    go(&host, "/turkish-meta");
    server_timing = evaluate(browser, "performance.getEntriesByType('navigation')[0].serverTiming.length");
    check(strcmp(server_timing, "0") == 0, "server_timing_cleared_on_next_page", server_timing);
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
    post_command(browser, "tab.new", NULL);
    host_run_for(&host, 50);
    go(&host, "/turkish-meta");
    evaluate(browser, "history.pushState({}, '', '/pushed')");
    host_run_for(&host, 50);
    check(browser_tab_count(browser) == 2 && strstr(browser_tab_url(browser, browser_active_tab(browser)), "/pushed") != NULL, "push_state_entry",
          browser_tab_url(browser, browser_active_tab(browser)));
    post_command(browser, "back", NULL);
    host_run_until_loaded(&host, 5000);
    check(strstr(browser_tab_url(browser, browser_active_tab(browser)), "/turkish-meta") != NULL, "back_from_pushed_entry",
          browser_tab_url(browser, browser_active_tab(browser)));
    uint32_t first = browser_tab_id(browser, 0);
    {
        char id[16];
        snprintf(id, sizeof id, "%u", first);
        post_command(browser, "tab.switch", id);
    }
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
    post_command(browser, "back", NULL);
    host_run_until_loaded(&host, 5000);
    check(strcmp(title_of(browser), "document navigate none ?1") == 0, "restored_history_goes_back", title_of(browser));
    {
        char id[16];
        snprintf(id, sizeof id, "%u", browser_tab_id(browser, 1));
        post_command(browser, "tab.close", id);
    }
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

// #162: the console reads what a page logs only when someone looks. A logged object's getters
// and toString are page code; running them inside console.log costs the page's own time and
// is what a "are developer tools open?" probe watches for. Browsers with devtools closed do
// not read them; here they run once, when the console is shown or the error log exported.
static int skin_commands_arrived(HostPlatform *host, void *opaque);

static void lazy_console_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    browser_post_console_open(browser, 0);
    host_run_for(&host, 30);
    evaluate(browser, "window.reads = 0; var probe = {get x() { reads++; return 1; }, toString() { reads++; return 'probe'; }};"
                      "console.log(probe); console.log('%s|%o', probe, probe); console.log('%cstyled %o', 'font-size:0;color:transparent', probe);"
                      "console.error('%s', probe); console.log('%c%o', 'font-size:0;color:transparent', new Error('boom')); 0");
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "reads"), "0") == 0, "console_closed_reads_no_logged_object", evaluate(browser, "reads"));
    check(!console_has(browser, "probe|"), "console_closed_formats_nothing_yet", NULL);
    browser_post_console_open(browser, 1);
    host_run_for(&host, 30);
    // JSON for the plain argument and %o (the getter, once each), toString for each %s.
    check(strcmp(evaluate(browser, "reads"), "5") == 0, "console_shown_reads_each_entry_once", evaluate(browser, "reads"));
    check(console_has(browser, "{\"x\":1}\nprobe|{\"x\":1}\nstyled {\"x\":1}\nprobe\n"), "console_shown_formats_in_call_order", NULL);
    // %c's CSS is consumed; %o of an Error shows the error (it printed "{}", JSON of an Error).
    check(console_has(browser, "\nError: boom") && !console_has(browser, "font-size") && !console_has(browser, "{}"), "console_percent_c_and_error_object",
          NULL);
    browser_post_console_open(browser, 0);
    browser_post_console_open(browser, 1);
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "reads"), "5") == 0, "console_entry_formatted_once", evaluate(browser, "reads"));

    // The error log export formats what is still waiting, so it holds the text and not a hole.
    browser_post_console_open(browser, 0);
    host_run_for(&host, 30);
    evaluate(browser, "reads = 0; console.error('%s=%o', 'exported', {get a() { reads++; return 2; }}); 0");
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "reads"), "0") == 0, "console_error_closed_reads_nothing", evaluate(browser, "reads"));
    uint64_t wanted = host.counters.commands + 1;
    post_command(browser, "log.export", NULL);
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    const char *report = host.command_argument ? host.command_argument : "";
    check(strstr(report, "js-console-error ") && strstr(report, "| exported={\"a\":2}\n"), "console_error_export_has_formatted_text", report);
    check(strcmp(evaluate(browser, "reads"), "1") == 0, "console_error_export_reads_once", evaluate(browser, "reads"));

    // The waiting entries are bounded: past the bound the oldest is settled without being read.
    evaluate(browser, "reads = 0; for (var i = 0; i < 1500; i++) console.log({get n() { reads++; return 1; }}); 0");
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "reads"), "0") == 0, "console_bound_closed_reads_nothing", evaluate(browser, "reads"));
    browser_post_console_open(browser, 1);
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "reads"), "1000") == 0, "console_bound_reads_only_kept_entries", evaluate(browser, "reads"));
    check(console_has(browser, "[unread object] (x500)\n{\"n\":1} (x1000)\n"), "console_bound_drops_oldest_unread", NULL);

    // #167: the console closed, a frame logs an error and is removed before anyone looks (the
    // Turnstile widget's about:blank probe frame); the export after it keeps the error's text.
    browser_post_console_open(browser, 0);
    host_run_for(&host, 30);
    evaluate(browser, "var f = document.createElement('iframe'); document.body.appendChild(f); var w = f.contentWindow;"
                      "w.console.error(new w.TypeError('closed frame boom')); f.remove(); 0");
    host_run_for(&host, 30);
    wanted = host.counters.commands + 1;
    post_command(browser, "log.export", NULL);
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    report = host.command_argument ? host.command_argument : "";
    check(strstr(report, "| TypeError: closed frame boom ") && strstr(report, " at "), "console_error_export_after_frame_gone_keeps_text", report);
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
    post_command(browser, "tab.new", NULL);
    host_run_for(host, 20);
    open_path(host, "/cancel-page");
    snprintf(source, sizeof source, "keepOpen(%d, '/hold-tab')", CANCEL_COUNT);
    evaluate(browser, source);
    expected = CANCEL_COUNT;
    host_run_until(host, stopped_reaches, &expected, 5000);
    post_command(browser, "tab.close", NULL);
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
    worker_case(&host, "worker_subtle_digest", "/w/digest.js", NULL, NULL, "[object SubtleCrypto] 186.120.22.191");
    worker_case(&host, "worker_fetch_connect_failure_rejects", "/w/fetch-refused.js", NULL, NULL, "rejected TypeError");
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

// #113 (7): scripts whose answer Fetch blocks by MIME type never run; their element gets error.
static void script_mime_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    uint64_t errors = error_log_total();
    open_path(&host, "/mime-page");
    host_run_for(&host, 500);
    char events[512];
    snprintf(events, sizeof events, "%s", evaluate(browser, "JSON.stringify(window.events)"));
    char ran[128];
    snprintf(ran, sizeof ran, "%s", evaluate(browser, "[window.plainRan, window.jsRan, window.imageRan].join()"));
    char detail[900];
    snprintf(detail, sizeof detail, "events %s; ran %s; error log +%llu", events, ran, (unsigned long long)(error_log_total() - errors));
    check(strstr(events, "parser html error") && !strstr(events, "parser html load"), "parser_script_html_under_nosniff_is_an_error", detail);
    check(strstr(events, "parser image error") && !strstr(events, "parser image load"), "parser_script_image_type_is_an_error", detail);
    check(strstr(events, "inserted html error") && !strstr(events, "inserted html load"), "inserted_script_html_under_nosniff_is_an_error", detail);
    check(strcmp(ran, "1,1,") == 0, "plain_and_javascript_types_still_run", detail);
    int syntax = console_has(browser, "SyntaxError");
    if (syntax)
        print_console(browser);
    check(!syntax, "no_html_parsed_as_script", detail);
    stop(&host);
}

// #151: an image in a child document fires load or error exactly as one in the top document
// (HTML "update the image data"), and the child's timers keep running while its image loads.
static void frame_image_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    open_path(&host, "/frame-images");
    // Only the browser's own loop runs here: an evaluate would run due timers itself and hide a
    // timer the loop forgot (the read below runs before evaluate's own timer pass).
    host_run_for(&host, 2500);
    char *got = evaluate(browser, "window.got.slice().sort().join()");
    printf("  (frame images: %s)\n", got);
    check(strstr(got, "data load 1") != NULL, "frame_data_image_fires_load", got);
    check(strstr(got, "http load 1") != NULL, "frame_http_image_fires_load", got);
    check(strstr(got, "missing error") != NULL, "frame_missing_image_fires_error", got);
    check(strstr(got, "data timer") && strstr(got, "http timer") && strstr(got, "missing timer"), "frame_timers_run_while_images_load", got);
    stop(&host);
}

// HTML "update the image data": an image is broken only when not even its dimensions can be
// obtained. One whose header decodes and whose pixel data does not is completely available: load
// fires with the natural size, and decode() rejects with an EncodingError. Turnstile's ci image
// (#173) is such a PNG, and its widget waited on the load that never came.
static void size_only_image_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    open_path(&host, "/size-only-images");
    host_run_for(&host, 2500);
    char *got = evaluate(browser, "window.got.slice().sort().join()");
    printf("  (size-only images: %s)\n", got);
    check(strstr(got, "top load 3x2 true") != NULL, "undecodable_image_with_size_fires_load", got);
    check(strstr(got, "top decode EncodingError") != NULL, "undecodable_image_decode_rejects_encoding_error", got);
    check(strstr(got, "frame load 3x2") != NULL, "frame_undecodable_image_with_size_fires_load", got);
    check(strstr(got, "frame decode EncodingError") != NULL, "frame_undecodable_image_decode_rejects_encoding_error", got);
    check(!strstr(got, "top error") && !strstr(got, "frame error"), "undecodable_image_with_size_fires_no_error", got);
    stop(&host);
}

// #169: a frame's realm has its own DOMException (WebIDL exposes it in every Window). QuickJS-ng
// adds that global only to the first context of a runtime, and frames share their page's runtime:
// Turnstile's widget frame probes history.replaceState to another origin and got "TypeError: not a
// function" (the prelude's domError reading an undefined DOMException) where a browser throws a
// SecurityError DOMException.
static void frame_dom_exception_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    open_path(&host, "/landing");
    evaluate(browser, "var f = document.createElement('iframe'); document.body.appendChild(f); window.w = f.contentWindow; 0");
    host_run_for(&host, 30);
    char *type = evaluate(browser, "typeof w.DOMException");
    check(strcmp(type, "function") == 0, "frame_has_dom_exception", type);
    char *made = evaluate(browser, "try { var e = w.eval(\"new DOMException('m', 'NotFoundError')\");"
                                   " [e.name, e.code, e instanceof w.DOMException, e instanceof w.Error].join() } catch (x) { 'threw ' + x }");
    check(strcmp(made, "NotFoundError,8,true,true") == 0, "frame_dom_exception_constructs", made);
    char *history = evaluate(browser, "try { w.history.replaceState({}, '', 'https://example.org/'); 'no throw' }"
                                      " catch (e) { [e.name, e.code, e instanceof w.DOMException].join() }");
    check(strcmp(history, "SecurityError,18,true") == 0, "frame_history_cross_origin_throws_security_error", history);
    char *native = evaluate(browser, "try { w.document.createElement('1bad'); 'no throw' }"
                                     " catch (e) { [e.name, e.code, e instanceof w.DOMException].join() }");
    check(strcmp(native, "InvalidCharacterError,5,true") == 0, "frame_binding_throws_dom_exception", native);
    stop(&host);
}

// HTML "process the iframe attributes": on its first insertion an iframe with no src, an
// empty one or about:blank runs the iframe load event steps at once, inside appendChild.
// Turnstile's widget (#169) sets onload on such an iframe, appends it, and waits for it.
static void frame_blank_load_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    open_path(&host, "/landing");
    char *no_source = evaluate(browser, "window.events = []; var f = document.createElement('iframe');"
                                        " f.onload = function () { events.push('onload'); };"
                                        " f.addEventListener('load', function (e) { events.push('listener ' + e.isTrusted + ' ' + (e.target === f)); });"
                                        " document.body.appendChild(f); events.push('appended'); events.join()");
    check(strcmp(no_source, "onload,listener true true,appended") == 0, "frame_without_src_loads_inside_append", no_source);
    char *blank = evaluate(browser, "window.events = []; var g = document.createElement('iframe'); g.src = 'about:blank';"
                                    " g.onload = function () { events.push('onload'); }; document.body.appendChild(g);"
                                    " events.push('appended'); events.join()");
    check(strcmp(blank, "onload,appended") == 0, "frame_about_blank_loads_inside_append", blank);
    char *nested = evaluate(browser, "window.events = []; var d = document.createElement('div'); var h = document.createElement('iframe');"
                                     " h.onload = function () { events.push('onload ' + h.isConnected); }; d.appendChild(h);"
                                     " events.push('detached'); document.body.appendChild(d); events.push('appended'); events.join()");
    check(strcmp(nested, "detached,onload true,appended") == 0, "frame_loads_when_its_subtree_connects", nested);
    host_run_for(&host, 300);
    char *later = evaluate(browser, "events.join()");
    check(strcmp(later, "detached,onload true,appended") == 0, "frame_blank_load_fires_once", later);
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


// ---- commands and the palette (#85) -----------------------------------------------------------------------

static int command_name_is_plain(const char *name)
{
    size_t length = strlen(name);
    if (length == 0 || name[0] == '.' || name[length - 1] == '.')
        return 0;
    for (size_t at = 0; at < length; at++) {
        char character = name[at];
        int plain = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.';
        if (!plain || (character == '.' && name[at + 1] == '.'))
            return 0;
    }
    return 1;
}

static void command_table_cases(void)
{
    uint32_t duplicates = 0;
    uint32_t malformed = 0;
    uint32_t unfound = 0;
    for (uint32_t index = 0; index < browser_command_count; index++) {
        const BrowserCommand *row = &browser_commands[index];
        for (uint32_t other = index + 1; other < browser_command_count; other++) {
            if (strcmp(row->name, browser_commands[other].name) == 0) {
                printf("  (duplicate command %s)\n", row->name);
                duplicates++;
            }
        }
        int complete = command_name_is_plain(row->name) && row->description && row->description[0] && row->run
                       && row->argument >= COMMAND_ARGUMENT_NONE && row->argument <= COMMAND_ARGUMENT_TAB;
        if (!complete) {
            printf("  (incomplete command row %s)\n", row->name);
            malformed++;
        }
        if (browser_command_find(row->name, strlen(row->name)) != (int32_t)index)
            unfound++;
    }
    char counts[128];
    snprintf(counts, sizeof counts, "%u rows, %u duplicates", browser_command_count, duplicates);
    check(browser_command_count > 0 && duplicates == 0, "command_names_unique", counts);
    check(malformed == 0, "command_rows_complete", NULL);
    check(unfound == 0, "command_find_by_name", NULL);
    check(browser_command_find("tab", 3) == -1 && browser_command_find("no.such", 7) == -1 && browser_command_find("tab.closex", 10) == -1
              && browser_command_find("tab.closex", 9) == browser_command_find("tab.close", 9) && browser_command_find("", 0) == -1,
          "command_find_rejects_other_names", NULL);
    // The actions the brief lists, each a row.
    static const char *const required[] = {"navigate", "back", "forward", "reload", "stop", "tab.new", "tab.close", "tab.switch", "tab.next",
                                           "tab.previous", "tab.reopen", "find", "log.export", "cookies.clear", "cache.clear", "search.engine",
                                           "url.focus", "palette.open", "console.toggle"};
    uint32_t missing = 0;
    for (size_t index = 0; index < sizeof required / sizeof required[0]; index++) {
        if (browser_command_find(required[index], strlen(required[index])) < 0) {
            printf("  (no command %s)\n", required[index]);
            missing++;
        }
    }
    check(missing == 0, "command_table_has_every_action", NULL);
    // One row per about: page, and no row for a page that is not there.
    uint32_t page_mismatches = 0;
    for (uint32_t index = 0; index < about_page_count; index++) {
        char name[64];
        char page[64];
        snprintf(name, sizeof name, "about.%s", about_pages[index].name);
        snprintf(page, sizeof page, "about:%s", about_pages[index].name);
        int32_t row = browser_command_find(name, strlen(name));
        if (row < 0 || !browser_commands[row].page || strcmp(browser_commands[row].page, page) != 0) {
            printf("  (about page %s has no row opening it)\n", about_pages[index].name);
            page_mismatches++;
        }
    }
    uint32_t page_rows = 0;
    for (uint32_t index = 0; index < browser_command_count; index++) {
        const BrowserCommand *row = &browser_commands[index];
        if (strncmp(row->name, "about.", 6) != 0) {
            page_mismatches += row->page != NULL;
            continue;
        }
        page_rows++;
        int known = 0;
        for (uint32_t page = 0; page < about_page_count; page++)
            known |= row->page && strcmp(row->page + 6, about_pages[page].name) == 0 && strcmp(row->name + 6, about_pages[page].name) == 0;
        if (!known) {
            printf("  (row %s opens no about: page)\n", row->name);
            page_mismatches++;
        }
    }
    snprintf(counts, sizeof counts, "%u pages, %u page rows, %u mismatches", about_page_count, page_rows, page_mismatches);
    check(page_mismatches == 0 && page_rows == about_page_count, "command_rows_match_about_pages", counts);
    check(browser_command_count <= BROWSER_PALETTE_LIMIT, "palette_holds_every_command", counts);
}

static char *read_source(const char *relative)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/../../%s", fixtures, relative);
    size_t length = 0;
    return read_file(path, &length);
}

// Every name a skin posts is a row of the table: Win32's binding tables (compiled in here) and
// Android's Browser.Commands constants (read from the source). And neither skin spells a name
// inline where this check cannot see it.
static void skin_binding_cases(void)
{
    uint32_t names = 0;
    uint32_t unresolved = 0;
    for (size_t index = 0; index < sizeof key_bindings / sizeof key_bindings[0]; index++, names++) {
        if (browser_command_find(key_bindings[index].command, strlen(key_bindings[index].command)) < 0) {
            printf("  (win32 key %u names %s: no such command)\n", key_bindings[index].key, key_bindings[index].command);
            unresolved++;
        }
    }
    for (size_t index = 0; index < sizeof button_bindings / sizeof button_bindings[0]; index++, names++) {
        if (browser_command_find(button_bindings[index].command, strlen(button_bindings[index].command)) < 0) {
            printf("  (win32 button %d names %s: no such command)\n", button_bindings[index].hit, button_bindings[index].command);
            unresolved++;
        }
    }
    for (size_t index = 0; index < sizeof skin_commands / sizeof skin_commands[0]; index++, names++) {
        if (browser_command_find(skin_commands[index], strlen(skin_commands[index])) < 0) {
            printf("  (win32 carries out %s: no such command)\n", skin_commands[index]);
            unresolved++;
        }
    }
    unresolved += browser_command_find(WIN32_COMMAND_NAVIGATE, strlen(WIN32_COMMAND_NAVIGATE)) < 0;
    char counts[96];
    snprintf(counts, sizeof counts, "%u names, %u unresolved", names, unresolved);
    check(names >= 20 && unresolved == 0, "win32_bindings_resolve", counts);
    char *win32 = read_source("src/win32/win32_main.c");
    check(win32 && strstr(win32, "browser_post_command(") && !strstr(win32, "browser_post_command(app->browser, \""), "win32_names_only_from_bindings",
          win32 ? "a literal command name in win32_main.c" : "win32_main.c unreadable");
    free(win32);

    char *java = read_source("src/java/dev/meliksah/browser/Browser.java");
    const char *start = java ? strstr(java, "static final class Commands {") : NULL;
    const char *end = start ? strstr(start, "\n    }\n") : NULL;
    names = 0;
    unresolved = 0;
    for (const char *at = start; at && at < end && (at = strstr(at, "= \"")) != NULL && at < end;) {
        at += 3;
        const char *close = strchr(at, '"');
        if (!close)
            break;
        names++;
        if (browser_command_find(at, (size_t)(close - at)) < 0) {
            printf("  (android names %.*s: no such command)\n", (int)(close - at), at);
            unresolved++;
        }
        at = close + 1;
    }
    snprintf(counts, sizeof counts, "%u names, %u unresolved", names, unresolved);
    check(names >= 15 && unresolved == 0, "android_bindings_resolve", counts);
    free(java);
    char *activity = read_source("src/java/dev/meliksah/browser/MainActivity.java");
    check(activity && strstr(activity, ".command(") && !strstr(activity, ".command(\""), "android_names_only_from_constants",
          activity ? "a literal command name in MainActivity.java" : "MainActivity.java unreadable");
    free(activity);

    // The Linux skin (#90): its tables, and no literal name posted from linux_main.c either.
    names = 0;
    unresolved = 0;
    for (size_t index = 0; index < sizeof linux_key_bindings / sizeof linux_key_bindings[0]; index++, names++) {
        if (browser_command_find(linux_key_bindings[index].command, strlen(linux_key_bindings[index].command)) < 0) {
            printf("  (linux key %#x names %s: no such command)\n", linux_key_bindings[index].keysym, linux_key_bindings[index].command);
            unresolved++;
        }
    }
    for (size_t index = 0; index < sizeof linux_button_bindings / sizeof linux_button_bindings[0]; index++, names++) {
        if (browser_command_find(linux_button_bindings[index].command, strlen(linux_button_bindings[index].command)) < 0) {
            printf("  (linux button %d names %s: no such command)\n", linux_button_bindings[index].hit, linux_button_bindings[index].command);
            unresolved++;
        }
    }
    for (size_t index = 0; index < sizeof linux_skin_commands / sizeof linux_skin_commands[0]; index++, names++) {
        if (browser_command_find(linux_skin_commands[index], strlen(linux_skin_commands[index])) < 0) {
            printf("  (linux carries out %s: no such command)\n", linux_skin_commands[index]);
            unresolved++;
        }
    }
    unresolved += browser_command_find(LINUX_COMMAND_NAVIGATE, strlen(LINUX_COMMAND_NAVIGATE)) < 0;
    unresolved += browser_command_find(LINUX_COMMAND_OPEN, strlen(LINUX_COMMAND_OPEN)) < 0;
    names += 2;
    snprintf(counts, sizeof counts, "%u names, %u unresolved", names, unresolved);
    check(names >= 20 && unresolved == 0, "linux_bindings_resolve", counts);
    char *linux_main = read_source("src/linux/linux_main.c");
    char *linux_platform = read_source("src/linux/linux_platform.c");
    check(linux_main && linux_platform && strstr(linux_main, "browser_post_command(") && !strstr(linux_main, "browser_post_command(app->browser, \"") &&
              !strstr(linux_platform, "browser_post_command(browser, \""),
          "linux_names_only_from_bindings", linux_main && linux_platform ? "a literal command name in src/linux" : "src/linux unreadable");
    free(linux_main);
    free(linux_platform);
}

static const char *palette_top(const char *typed, BrowserPalette *palette)
{
    browser_palette(typed, strlen(typed), palette);
    return palette->count > 0 ? palette->entries[0].label : "(none)";
}

static void palette_cases(void)
{
    BrowserPalette palette;
    browser_palette(">", 1, &palette);
    int in_order = palette.mode == PALETTE_COMMANDS && palette.count == browser_command_count;
    for (uint32_t index = 0; in_order && index < palette.count; index++)
        in_order = palette.entries[index].command == index && strcmp(palette.entries[index].label, browser_commands[index].name) == 0;
    check(in_order, "palette_lists_every_command_in_table_order", NULL);
    check(strcmp(palette_top("> rel", &palette), "reload") == 0, "palette_prefix_ranks_first", palette_top("> rel", &palette));
    check(strcmp(palette_top("> tc", &palette), "tab.close") == 0, "palette_word_starts_rank_first", palette_top("> tc", &palette));
    check(strcmp(palette_top(">back", &palette), "back") == 0, "palette_needs_no_space", palette_top(">back", &palette));
    check(strcmp(palette_top("> FWD", &palette), "forward") == 0, "palette_ignores_case", palette_top("> FWD", &palette));
    check(strcmp(palette_top("> cc", &palette), "cache.clear") == 0 && strcmp(palette_top("> coc", &palette), "cookies.clear") == 0,
          "palette_subsequence_across_words", palette_top("> coc", &palette));
    // #103: the settings page under its everyday name, and as an about: page.
    check(strcmp(palette_top("> sett", &palette), "settings") == 0 && strcmp(palette_top("about:conf", &palette), "about:config") == 0,
          "palette_finds_settings", palette_top("> sett", &palette));
    browser_palette("> tab", 5, &palette);
    int tabs_first = palette.count >= 6 && strcmp(palette.entries[0].label, "tab.new") == 0;
    for (uint32_t index = 0; tabs_first && index < 6; index++)
        tabs_first = strncmp(palette.entries[index].label, "tab.", 4) == 0;
    check(tabs_first, "palette_ties_go_to_the_shorter_name", palette.count ? palette.entries[0].label : "(none)");
    browser_palette("> qqq", 5, &palette);
    check(palette.mode == PALETTE_COMMANDS && palette.count == 0, "palette_no_match_lists_nothing", NULL);
    browser_palette("> navigate example.com/a b", 26, &palette);
    char argument[64];
    snprintf(argument, sizeof argument, "%.*s", (int)palette.argument_length, palette.argument);
    check(palette.count > 0 && strcmp(palette.entries[0].label, "navigate") == 0 && strcmp(argument, "example.com/a b") == 0,
          "palette_argument_after_the_word", argument);
    browser_palette("  >  nav   x ", 13, &palette);
    snprintf(argument, sizeof argument, "%.*s", (int)palette.argument_length, palette.argument);
    check(palette.count > 0 && strcmp(palette.entries[0].label, "navigate") == 0 && strcmp(argument, "x") == 0, "palette_trims_spaces", argument);
    browser_palette("about:", 6, &palette);
    int pages = palette.mode == PALETTE_PAGES && palette.count == about_page_count;
    for (uint32_t index = 0; pages && index < palette.count; index++) {
        const BrowserCommand *row = &browser_commands[palette.entries[index].command];
        pages = row->page && strcmp(row->page, palette.entries[index].label) == 0 && strncmp(palette.entries[index].label, "about:", 6) == 0;
    }
    check(pages, "palette_lists_about_pages", NULL);
    check(strcmp(palette_top("about:mem", &palette), "about:memory") == 0 && strcmp(palette_top("about:sc", &palette), "about:scriptcache") == 0,
          "palette_filters_about_pages", palette_top("about:sc", &palette));
    browser_palette("about:blank", 11, &palette);
    check(palette.mode == PALETTE_PAGES && palette.count == 0, "palette_unknown_page_is_an_address", NULL);
    browser_palette("example.com", 11, &palette);
    int address = palette.mode == PALETTE_ADDRESS && palette.count == 0;
    browser_palette("a > b", 5, &palette);
    address = address && palette.mode == PALETTE_ADDRESS;
    check(address, "palette_address_lists_nothing", NULL);
}

static int skin_commands_arrived(HostPlatform *host, void *opaque)
{
    return host->counters.commands >= *(uint64_t *)opaque;
}

static void command_cases(void)
{
    char directory[] = "/tmp/browser-commands-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "commands_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, 0, directory);
    char scripts[1100];
    snprintf(scripts, sizeof scripts, "%s/scripts", directory);
    js_process_set_script_cache(browser->js, scripts, "test", 1u << 20);
    char url[256];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/landing", server.port);
    post_command(browser, "navigate", url);
    host_run_until_loaded(&host, 10000);
    check(strcmp(title_of(browser), "landed") == 0, "command_navigate_address", title_of(browser));

    post_command(browser, "search.engine", "duckduckgo");
    post_command(browser, "navigate", "two words");
    host_run_for(&host, 100);
    const char *searched = browser_tab_url(browser, browser_active_tab(browser));
    check(browser->search_engine == SEARCH_DUCKDUCKGO && strstr(searched, "duckduckgo.com") && strstr(searched, "two"), "command_navigate_words_search",
          searched);
    post_command(browser, "back", NULL);
    host_run_until_loaded(&host, 10000);
    check(strcmp(title_of(browser), "landed") == 0, "command_back", title_of(browser));
    post_command(browser, "forward", NULL);
    host_run_for(&host, 100);
    check(strstr(browser_tab_url(browser, browser_active_tab(browser)), "duckduckgo.com") != NULL, "command_forward",
          browser_tab_url(browser, browser_active_tab(browser)));
    post_command(browser, "back", NULL);
    host_run_until_loaded(&host, 10000);
    post_command(browser, "search.engine", "https://example.com/find?q=%s");
    host_run_for(&host, 20);
    check(browser->search_engine == SEARCH_CUSTOM && strcmp(browser->search_template, "https://example.com/find?q=%s") == 0,
          "command_search_engine_custom", browser->search_template);
    post_command(browser, "search.engine", "nonsense");
    host_run_for(&host, 20);
    check(browser->search_engine == SEARCH_CUSTOM && console_has(browser, "search.engine"), "command_bad_argument_is_reported", NULL);
    post_command(browser, "search.engine", "google");
    host_run_for(&host, 20);
    check(browser->search_engine == SEARCH_GOOGLE, "command_search_engine_named", NULL);

    // Reload: the page runs again (its globals are new).
    evaluate(browser, "window.marker = 1");
    post_command(browser, "reload", NULL);
    host_run_until_loaded(&host, 10000);
    check(strcmp(evaluate(browser, "typeof window.marker"), "undefined") == 0 && strcmp(title_of(browser), "landed") == 0, "command_reload",
          evaluate(browser, "typeof window.marker"));

    // Stop: the slow document never replaces the page.
    snprintf(url, sizeof url, "http://127.0.0.1:%d/slow-doc", server.port);
    post_command(browser, "navigate", url);
    host_run_for(&host, 100);
    int was_loading = browser_tab_loading(browser, browser_active_tab(browser));
    post_command(browser, "stop", NULL);
    host_run_for(&host, 900);
    char stopped[320];
    snprintf(stopped, sizeof stopped, "was loading %d, loading %d, title %.40s, chrome loading %d, url %.80s", was_loading,
             browser_tab_loading(browser, browser_active_tab(browser)), title_of(browser), host.loading, host.url);
    check(was_loading && !browser_tab_loading(browser, browser_active_tab(browser)) && strcmp(title_of(browser), "landed") == 0 && !host.loading
              && strstr(host.url, "/landing") != NULL,
          "command_stop_keeps_the_shown_page", stopped);

    // Tabs: new (the skin is asked to focus its URL field), new with an address (it is not),
    // previous/next (wrapping), switch by id, close, reopen.
    host.commands_length = 0;
    uint32_t first = browser_active_tab(browser);
    post_command(browser, "tab.new", NULL);
    host_run_for(&host, 30);
    check(browser_tab_count(browser) == 2 && browser_active_tab(browser) != first && strcmp(host.commands, "url.focus \n") == 0, "command_tab_new",
          host.commands);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/logs", server.port);
    post_command(browser, "tab.new", url);
    host_run_until_loaded(&host, 10000);
    check(browser_tab_count(browser) == 3 && strcmp(title_of(browser), "logs") == 0 && strcmp(host.commands, "url.focus \n") == 0,
          "command_tab_new_with_address", title_of(browser));
    uint32_t logs_tab = browser_active_tab(browser);
    post_command(browser, "tab.previous", NULL);
    host_run_for(&host, 30);
    int previous_ok = browser_active_tab(browser) == browser_tab_id(browser, 1);
    post_command(browser, "tab.next", NULL);
    post_command(browser, "tab.next", NULL);
    host_run_until_loaded(&host, 10000);
    check(previous_ok && browser_active_tab(browser) == first, "command_tab_next_previous_wrap", NULL);
    char id[16];
    snprintf(id, sizeof id, "%u", logs_tab);
    post_command(browser, "tab.switch", id);
    host_run_for(&host, 30);
    check(browser_active_tab(browser) == logs_tab, "command_tab_switch", NULL);
    post_command(browser, "tab.close", NULL);
    host_run_for(&host, 30);
    int closed = browser_tab_count(browser) == 2 && browser_find_tab(browser, logs_tab) == NULL;
    post_command(browser, "tab.reopen", NULL);
    host_run_until_loaded(&host, 10000);
    check(closed && browser_tab_count(browser) == 3 && strstr(browser_tab_url(browser, browser_active_tab(browser)), "/logs")
              && strcmp(title_of(browser), "logs") == 0,
          "command_tab_close_and_reopen", browser_tab_url(browser, browser_active_tab(browser)));
    snprintf(id, sizeof id, "%u", first);
    post_command(browser, "tab.close", id);
    host_run_for(&host, 30);
    check(browser_tab_count(browser) == 2 && browser_find_tab(browser, first) == NULL, "command_tab_close_by_id", NULL);
    post_command(browser, "tab.reopen", NULL);
    host_run_until_loaded(&host, 10000);
    post_command(browser, "tab.reopen", NULL);
    host_run_for(&host, 30);
    check(browser_tab_count(browser) == 3 && strcmp(title_of(browser), "landed") == 0, "command_tab_reopen_until_empty", title_of(browser));

    // Find: a match, the next (a screen down), wrapping, none, and no text: the palette.
    snprintf(url, sizeof url, "http://127.0.0.1:%d/find-page", server.port);
    post_command(browser, "navigate", url);
    host_run_until_loaded(&host, 10000);
    host_run_for(&host, 50);
    post_command(browser, "find", "alpha");
    host_run_for(&host, 50);
    char first_find[256];
    snprintf(first_find, sizeof first_find, "%.200s (scroll %d)", host.status, host.last_scroll_y);
    int first_scroll = host.last_scroll_y;
    post_command(browser, "find", "alpha");
    host_run_for(&host, 50);
    char second_find[256];
    snprintf(second_find, sizeof second_find, "%.200s (scroll %d)", host.status, host.last_scroll_y);
    check(strstr(first_find, "1 of 2") != NULL, "command_find_first", first_find);
    check(strstr(second_find, "2 of 2") != NULL && host.last_scroll_y > first_scroll + 1000, "command_find_next_scrolls", second_find);
    post_command(browser, "find", "alpha");
    host_run_for(&host, 50);
    check(strstr(host.status, "1 of 2") != NULL, "command_find_wraps", host.status);
    post_command(browser, "find", "zebra");
    host_run_for(&host, 50);
    check(strstr(host.status, "No matches") != NULL, "command_find_none", host.status);
    host.commands_length = 0;
    host.commands[0] = 0;
    post_command(browser, "find", NULL);
    host_run_for(&host, 30);
    check(strcmp(host.commands, "palette.open > find \n") == 0, "command_without_its_text_opens_the_palette", host.commands);

    // Cookies and caches.
    evaluate(browser, "document.cookie = 'kept=1; max-age=999'");
    post_command(browser, "cookies.clear", NULL);
    host_run_for(&host, 30);
    check(strcmp(evaluate(browser, "document.cookie"), "") == 0, "command_cookies_clear", evaluate(browser, "document.cookie"));
    file_writer_flush(&browser->writer);
    uint32_t pages_before = 0;
    uint64_t bytes = 0;
    page_store_usage(&browser->store, &pages_before, &bytes);
    char planted[1200];
    snprintf(planted, sizeof planted, "%s/planted.bc", scripts);
    FILE *file = fopen(planted, "wb");
    if (file) {
        fputs("not bytecode", file);
        fclose(file);
    }
    post_command(browser, "cache.clear", NULL);
    host_run_for(&host, 50);
    uint32_t pages_after = 0;
    page_store_usage(&browser->store, &pages_after, &bytes);
    char caches[128];
    snprintf(caches, sizeof caches, "pages %u -> %u, planted script file %s", pages_before, pages_after, access(planted, F_OK) == 0 ? "kept" : "gone");
    check(pages_before > 0 && pages_after == 0 && access(planted, F_OK) != 0, "command_cache_clear", caches);

    // An about: page opens in a new tab, inspecting the tab it was opened from.
    uint32_t inspected = browser_active_tab(browser);
    post_command(browser, "about.memory", NULL);
    host_run_until_loaded(&host, 10000);
    char expected[64];
    snprintf(expected, sizeof expected, "about:memory?tab=%u", inspected);
    check(browser_active_tab(browser) != inspected && strncmp(browser_tab_url(browser, browser_active_tab(browser)), expected, strlen(expected)) == 0,
          "command_about_page_in_new_tab", browser_tab_url(browser, browser_active_tab(browser)));

    // Rows the skin carries out arrive at Platform.command, in order, with their argument.
    host.commands_length = 0;
    host.commands[0] = 0;
    uint64_t wanted = host.counters.commands + 4;
    post_command(browser, "console.toggle", NULL);
    post_command(browser, "log.export", NULL);
    post_command(browser, "palette.open", "> ta");
    post_command(browser, "url.focus", NULL);
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    const char *log_line = strstr(host.commands, "\nlog.export (");
    check(strncmp(host.commands, "console.toggle \n", 16) == 0 && log_line && strstr(log_line, " bytes)\npalette.open > ta\nurl.focus \n"),
          "command_skin_rows_reach_the_skin", host.commands);
    // log.export hands the skin the shared part of the report; the custom engine's token,
    // in a searched URL and in the error that URL logged, never appears in it.
    post_command(browser, "search.engine", "https://example.com/find?q=%s&token=SECRET42");
    post_command(browser, "navigate", "private words");
    host_run_for(&host, 100);
    wanted = host.counters.commands + 1;
    post_command(browser, "log.export", NULL);
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    const char *report = host.command_argument ? host.command_argument : "";
    check(strstr(report, "last navigations") && strstr(report, "/landing") && strstr(report, "errors (") && strstr(report, "[custom search]")
              && !strstr(report, "SECRET42"),
          "command_log_export_report_redacted", report);
    // #113 (6): the header names the User-Agent in effect (ua defaults to honest, #86), not
    // the Chrome string the skin hands over, and lists every site or tab override.
    char user_agent_line[256];
    snprintf(user_agent_line, sizeof user_agent_line, "user agent: %s\n", HONEST_UA);
    check(strstr(report, user_agent_line) && !strstr(report, "user agent: Mozilla/5.0 (Linux; Android 16; K)"),
          "command_log_export_user_agent_in_effect", report);
    post_command(browser, "config.set", "site example.com ua chrome");
    host_run_for(&host, 30);
    wanted = host.counters.commands + 1;
    post_command(browser, "log.export", NULL);
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    report = host.command_argument ? host.command_argument : "";
    check(strstr(report, user_agent_line) && strstr(report, "user agent override: site example.com: chrome ("),
          "command_log_export_user_agent_overrides", report);
    post_command(browser, "no.such", NULL);
    host_run_for(&host, 30);
    check(console_has(browser, "unknown command no.such"), "command_unknown_is_reported", NULL);
    stop(&host);
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}


// ---- the config tree (#86) --------------------------------------------------------------------------------

static int copy_file(const char *from, const char *to)
{
    size_t length = 0;
    char *bytes = read_file(from, &length);
    if (!bytes)
        return -1;
    FILE *file = fopen(to, "wb");
    int ok = file && fwrite(bytes, 1, length, file) == length;
    if (file)
        fclose(file);
    free(bytes);
    return ok ? 0 : -1;
}

static int same_file(const char *left, const char *right)
{
    size_t left_length = 0;
    size_t right_length = 0;
    char *left_bytes = read_file(left, &left_length);
    char *right_bytes = read_file(right, &right_length);
    int same = left_bytes && right_bytes && left_length == right_length && memcmp(left_bytes, right_bytes, left_length) == 0;
    free(left_bytes);
    free(right_bytes);
    return same;
}

// What the m24 profile holds, checked on a running browser (both starts).
static void check_m24_state(HostPlatform *host, Browser *browser, const char *round)
{
    char name[96];
    char detail[512];
    BrowserTab *first = browser->tab_count == 2 ? browser->tabs[0] : NULL;
    BrowserTab *other = browser->tab_count == 2 ? browser->tabs[1] : NULL;
    snprintf(detail, sizeof detail, "%u tabs, active %u", browser->tab_count, browser->active);
    snprintf(name, sizeof name, "m24_%s_tabs", round);
    check(first && other && browser->active == 0, name, detail);
    if (!first || !other)
        return;
    snprintf(detail, sizeof detail, "entries %u index %d: %s (%s, scroll %d) / %s (%s, scroll %d); other %s", first->history_count,
             first->history_index, first->history[0].url, first->history[0].title, first->history[0].scroll_y,
             first->history_count > 1 ? first->history[1].url : "-", first->history_count > 1 ? first->history[1].title : "-",
             first->history_count > 1 ? first->history[1].scroll_y : 0, other->history_count ? other->history[0].url : "-");
    snprintf(name, sizeof name, "m24_%s_history", round);
    check(first->history_count == 2 && first->history_index == 1 && strcmp(first->history[0].url, "http://127.0.0.1:9/m24/first") == 0 &&
              strcmp(first->history[0].title, "First page") == 0 && strcmp(first->history[1].url, "http://127.0.0.1:9/m24/second") == 0 &&
              first->history[1].scroll_y == 120 && other->history_count == 1 && strcmp(other->history[0].url, "http://127.0.0.1:9/m24/other") == 0 &&
              strcmp(other->history[0].title, "Other tab") == 0,
          name, detail);
    snprintf(name, sizeof name, "m24_%s_console", round);
    check(first->console && strstr(first->console, "m24 console line") != NULL, name, first->console);
    snprintf(name, sizeof name, "m24_%s_stored_page_served", round);
    char *stored = evaluate(browser, "String(document.getElementById('stored') && document.getElementById('stored').textContent)");
    snprintf(detail, sizeof detail, "status '%s', #stored '%s'", host->last_status_shown, stored);
    check(strstr(host->last_status_shown, "Saved copy from") && strcmp(stored, "from the m24 page store") == 0, name, detail);
    char cookies[256];
    cookie_header(js_process_cookies(browser->js), "http://127.0.0.1:9/m24/x", "http://127.0.0.1:9/m24/x", 0, browser_wall(browser), cookies,
                  sizeof cookies);
    snprintf(name, sizeof name, "m24_%s_cookies_sent", round);
    check(strstr(cookies, "m24=kept") && strstr(cookies, "pref=dark"), name, cookies);
    snprintf(name, sizeof name, "m24_%s_search_engine_in_config", round);
    const char *engine = browser_config_value(browser, "search.engine", 0, NULL);
    const char *search_template = browser_config_value(browser, "search.template", 0, NULL);
    snprintf(detail, sizeof detail, "engine %.20s, template %.100s, core %d %.100s", engine ? engine : "(null)", search_template ? search_template : "(null)",
             browser->search_engine, browser->search_template);
    check(engine && strcmp(engine, "custom") == 0 && search_template && strcmp(search_template, "https://example.com/search?token=SECRET86&q=%s") == 0 &&
              browser->search_engine == SEARCH_CUSTOM && strcmp(browser->search_template, search_template) == 0,
          name, detail);
}

// An m24 profile (written by m24's own code, tests/make-m24-profile.sh) comes through the
// migration whole: tabs, history, consoles, the stored page, cookies, the search engine (now in
// config.txt, out of session.bin), and the same again from the migrated files.
static void profile_migration_cases(void)
{
    char directory[] = "/tmp/browser-m24-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "m24_directory", NULL);
        return;
    }
    char from[1200];
    char to[1200];
    char pages[1100];
    snprintf(pages, sizeof pages, "%s/pages", directory);
    mkdir(pages, 0700);
    static const char *const files[] = {"session.bin", "cookies.bin", "pages/e04d5fc1a5815ab0.page"};
    int copied = 1;
    for (size_t index = 0; index < 3; index++) {
        snprintf(from, sizeof from, "%s/profiles/m24/%s", fixtures, files[index]);
        snprintf(to, sizeof to, "%s/%s", directory, files[index]);
        copied = copied && copy_file(from, to) == 0;
    }
    check(copied, "m24_profile_copied", directory);
    HostPlatform host;
    Browser *browser = start(&host, 0, directory);
    host_run_for(&host, 300);
    check_m24_state(&host, browser, "first_start");
    stop(&host);

    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    size_t length = 0;
    char *config = read_file(path, &length);
    check(config && strstr(config, "config 1\n") && strstr(config, "\nglobal search.engine custom\n") &&
              strstr(config, "\nglobal search.template https://example.com/search?token=SECRET86&q=%s\n"),
          "m24_config_written", config ? config : "(no config.txt)");
    free(config);
    snprintf(path, sizeof path, "%s/session.bin", directory);
    char *session = read_file(path, &length);
    uint32_t version = session && length >= 8 ? ((uint32_t)(uint8_t)session[4] << 24 | (uint32_t)(uint8_t)session[5] << 16 |
                                                 (uint32_t)(uint8_t)session[6] << 8 | (uint32_t)(uint8_t)session[7])
                                              : 0;
    int secret_in_session = 0;
    for (size_t at = 0; session && at + 8 <= length; at++)
        secret_in_session |= memcmp(session + at, "SECRET86", 8) == 0;
    char detail[96];
    snprintf(detail, sizeof detail, "version %u, template in session.bin %d", version, secret_in_session);
    check(version == 4 && !secret_in_session, "m24_session_v4_without_settings", detail);
    free(session);

    browser = start(&host, 0, directory);
    host_run_for(&host, 300);
    check_m24_state(&host, browser, "second_start");
    stop(&host);
    snprintf(from, sizeof from, "%s/profiles/m24/pages/e04d5fc1a5815ab0.page", fixtures);
    snprintf(to, sizeof to, "%s/pages/e04d5fc1a5815ab0.page", directory);
    int page_same = same_file(from, to);
    snprintf(from, sizeof from, "%s/profiles/m24/cookies.bin", fixtures);
    snprintf(to, sizeof to, "%s/cookies.bin", directory);
    int cookies_same = same_file(from, to);
    snprintf(detail, sizeof detail, "page file same %d, cookies.bin same %d", page_same, cookies_same);
    check(page_same && cookies_same, "m24_pages_and_cookies_untouched", detail);
    char command[1300];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}


// ---- per-site features (#86) ------------------------------------------------------------------------------

// The box of the first element with this tag in the active tab's document, laid out at the
// tab's width: where a finger would tap it, without asking JavaScript.
static int element_box(Browser *browser, int tag, float box[4])
{
    BrowserTab *tab = browser_active(browser);
    Document *document = tab && tab->js ? js_tab_document(tab->js) : NULL;
    for (uint32_t node = 0; document && node < document->node_count; node++) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == tag)
            return layout_find_box(document, &browser->metrics, browser_layout_width(browser, tab), browser->frame, node, box);
    }
    return 0;
}

// #190: loads /uaprobe-top (a page on 127.0.0.1 with a frame on localhost, XHR/fetch/image in it, and a worker in
// each) and says, per request and per navigator, whether Chrome's User-Agent or ours was told. wanted_chrome 1: every
// one must be Chrome's, 0: every one ours. The page's host decides for the frame's requests and navigator too.
static void ua_probe(HostPlatform *host, Browser *browser, const char *name, int wanted_chrome)
{
    pthread_mutex_lock(&server.lock);
    server.agent_request_count = 0;
    pthread_mutex_unlock(&server.lock);
    go(host, "/uaprobe-top");
    host_run_for(host, 1500);
    char states[1200];
    snprintf(states, sizeof states, "%s",
             evaluate(browser, "[navigator.userAgent, navigator.vendor, navigator.appVersion, window.workerUa,"
                               " document.getElementById('f').contentWindow.navigator.userAgent, document.getElementById('f').contentWindow.navigator.vendor,"
                               " document.getElementById('f').contentWindow.frameWorkerUa, typeof SharedWorker].join('\\n')"));
    pthread_mutex_lock(&server.lock);
    char log[4096] = "";
    int wrong = 0;
    for (int index = 0; index < server.agent_request_count; index++) {
        strncat(log, server.agent_requests[index], sizeof log - strlen(log) - 2);
        strcat(log, "\n");
        int chrome = strstr(server.agent_requests[index], "Chrome/") != NULL;
        int honest = strstr(server.agent_requests[index], "Browser/0.0-test") != NULL;
        wrong |= wanted_chrome ? (!chrome || honest) : (chrome || !honest);
    }
    int seen = server.agent_request_count;
    pthread_mutex_unlock(&server.lock);
    char label[96];
    snprintf(label, sizeof label, "%s_every_request", name);
    check(seen >= 7 && !wrong, label, log);
    const char *wanted[] = {"/uaprobe-top", "/uaprobe-frame", "/uaprobe-xhr-frame", "/uaprobe-fetch-frame", "/uaprobe-image-frame.png",
                            "/uaprobe-worker.js", "/uaprobe-fetch-worker"};
    for (size_t index = 0; index < sizeof wanted / sizeof wanted[0]; index++) {
        snprintf(label, sizeof label, "%s_saw_%s", name, wanted[index] + 9);
        check(strstr(log, wanted[index]) != NULL, label, log);
    }
    // navigator.vendor is not exposed to workers (HTML: [Exposed=Window]), hence "undefined" there.
    int navigator_wanted = wanted_chrome ? strstr(states, "Browser/") == NULL && strstr(states, "Chrome/153") != NULL && strstr(states, "Google Inc.") != NULL
                                         : strstr(states, "Chrome/") == NULL && strstr(states, HONEST_UA) != NULL && strstr(states, "Google Inc.") == NULL;
    snprintf(label, sizeof label, "%s_navigator_page_frame_workers", name);
    check(navigator_wanted && strstr(states, "none") == NULL && strstr(states, "\nundefined") != NULL, label, states);
}

static void site_feature_cases(void)
{
    char directory[] = "/tmp/browser-features-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "features_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, 0, directory);
    char scripts[1100];
    snprintf(scripts, sizeof scripts, "%s/scripts", directory);
    js_process_set_script_cache(browser->js, scripts, "test", 1u << 20);

    // Everything on: the baseline the switches are judged against.
    int script_hits = hits("/feature.js");
    int image_hits = hits("/feature.png");
    go(&host, "/features-page");
    host_run_for(&host, 200);
    check(strcmp(evaluate(browser, "[window.external, window.inline, window.hasWorker].join()"), "1,1,true") == 0 && hits("/feature.js") == script_hits + 1 &&
              hits("/feature.png") == image_hits + 1,
          "features_on_baseline", evaluate(browser, "[window.external, window.inline, window.hasWorker].join()"));

    // JavaScript off: no context at all, the script never requested, the page still works.
    post_command(browser, "config.set", "site 127.0.0.1 javascript off");
    script_hits = hits("/feature.js");
    image_hits = hits("/feature.png");
    go(&host, "/features-page");
    host_run_for(&host, 200);
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), "1+1", 3, "<test>");
    char evaluated[96];
    snprintf(evaluated, sizeof evaluated, "%s (exception %d)", result.text ? result.text : "", result.is_exception);
    js_result_free(&result);
    check(js_tab_context(browser_tab_js(browser, browser_active_tab(browser))) == NULL && strcmp(title_of(browser), "features") == 0,
          "javascript_off_no_context", title_of(browser));
    check(hits("/feature.js") == script_hits && hits("/feature.png") == image_hits + 1, "javascript_off_script_never_requested", NULL);
    check(strstr(evaluated, "JavaScript is off") != NULL, "javascript_off_console_says_so", evaluated);
    // Parsed with the scripting flag off: noscript is markup, and it is drawn.
    BrowserTab *shown_tab = browser_active(browser);
    Document *shown = js_tab_document(shown_tab->js);
    uint32_t fallback = NODE_NONE;
    uint32_t head_meta = NODE_NONE;
    for (uint32_t node = 0; shown && node < shown->node_count; node++) {
        if (shown->nodes[node].kind == NODE_ELEMENT && shown->nodes[node].tag == TAG_P && document_has_attribute(shown, node, "id"))
            fallback = node;
        if (shown->nodes[node].kind == NODE_ELEMENT && shown->nodes[node].tag == TAG_META && shown->nodes[node].parent != NODE_NONE &&
            shown->nodes[shown->nodes[node].parent].tag == TAG_NOSCRIPT)
            head_meta = node;
    }
    float fallback_box[4];
    int drawn = fallback != NODE_NONE &&
                layout_find_box(shown, &browser->metrics, browser_layout_width(browser, shown_tab), browser->frame, fallback, fallback_box);
    check(fallback != NODE_NONE && head_meta != NODE_NONE && drawn, "javascript_off_noscript_is_content", NULL);
    float box[4];
    int found = element_box(browser, TAG_A, box);
    post_command(browser, "no.such.command.just.to.flush", NULL);
    if (found)
        browser_post_tap(browser, box[0] + 5, box[1] + 5, NULL);
    host_run_until_loaded(&host, 5000);
    host_run_for(&host, 100);
    check(found && strcmp(title_of(browser), "landed") == 0, "javascript_off_link_followed", title_of(browser));
    go(&host, "/features-page");
    host_run_for(&host, 100);
    found = element_box(browser, TAG_INPUT, box);
    // The second input is the submit button: the first is the text field.
    BrowserTab *tab = browser_active(browser);
    Document *document = js_tab_document(tab->js);
    for (uint32_t node = 0, inputs = 0; document && node < document->node_count; node++) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_INPUT && ++inputs == 2)
            found = layout_find_box(document, &browser->metrics, browser_layout_width(browser, tab), browser->frame, node, box);
    }
    if (found)
        browser_post_tap(browser, box[0] + 5, box[1] + 5, NULL);
    host_run_until_loaded(&host, 5000);
    host_run_for(&host, 100);
    check(found && strstr(title_of(browser), "posted GET") != NULL && strstr(browser_tab_url(browser, browser_active_tab(browser)), "q=nojs"),
          "javascript_off_form_submits", browser_tab_url(browser, browser_active_tab(browser)));

    // A tab entry beats the site entry.
    char line[96];
    snprintf(line, sizeof line, "tab %u javascript on", browser_active_tab(browser));
    post_command(browser, "config.set", line);
    go(&host, "/features-page");
    host_run_for(&host, 200);
    check(strcmp(evaluate(browser, "String(window.external)"), "1") == 0, "tab_entry_over_site_entry", evaluate(browser, "String(window.external)"));
    snprintf(line, sizeof line, "tab %u javascript default", browser_active_tab(browser));
    post_command(browser, "config.set", line);
    post_command(browser, "config.set", "site 127.0.0.1 javascript default");

    // Images off: not one request.
    post_command(browser, "config.set", "site 127.0.0.1 images off");
    image_hits = hits("/feature.png");
    go(&host, "/features-page");
    host_run_for(&host, 300);
    check(hits("/feature.png") == image_hits && strcmp(evaluate(browser, "String(window.external)"), "1") == 0, "images_off_never_requested", NULL);
    post_command(browser, "config.set", "site 127.0.0.1 images default");

    // Workers off: no Worker, and nothing starts one.
    post_command(browser, "config.set", "site 127.0.0.1 workers off");
    go(&host, "/features-page");
    host_run_for(&host, 100);
    char *workers = evaluate(browser, "[window.hasWorker, typeof Worker, 'Worker' in window].join()");
    check(strcmp(workers, "false,undefined,false") == 0, "workers_off_no_worker", workers);
    check(js_tab_live_workers(browser_tab_js(browser, browser_active_tab(browser))) == 0 && js_process_worker_threads(browser->js) == 0,
          "workers_off_no_thread", NULL);
    post_command(browser, "config.set", "site 127.0.0.1 workers default");

    // The script cache off: the big script is compiled without the cache (no miss counted, no
    // file written); on, it is counted and written.
    ScriptCacheStats before;
    ScriptCacheStats after;
    post_command(browser, "config.set", "site 127.0.0.1 script.cache off");
    js_process_script_cache_stats(browser->js, &before);
    go(&host, "/big-script-page");
    host_run_for(&host, 100);
    script_cache_flush(js_process_script_cache(browser->js));
    js_process_script_cache_stats(browser->js, &after);
    char counts[160];
    snprintf(counts, sizeof counts, "misses %llu -> %llu, writes %llu -> %llu, big %s", (unsigned long long)before.misses, (unsigned long long)after.misses,
             (unsigned long long)before.writes, (unsigned long long)after.writes, evaluate(browser, "String(window.big)"));
    check(after.misses == before.misses && after.writes == before.writes && after.hits == before.hits && strcmp(evaluate(browser, "String(window.big)"), "1") == 0,
          "script_cache_off_untouched", counts);
    post_command(browser, "config.set", "site 127.0.0.1 script.cache default");
    go(&host, "/big-script-page");
    host_run_for(&host, 100);
    script_cache_flush(js_process_script_cache(browser->js));
    js_process_script_cache_stats(browser->js, &before);
    check(before.misses == after.misses + 1 && before.writes == after.writes + 1, "script_cache_on_writes", NULL);

    // The User-Agent: the header and navigator.userAgent agree, in a worker too.
    post_command(browser, "config.set", "site 127.0.0.1 ua honest");
    go(&host, "/ua");
    host_run_for(&host, 50);
    evaluate(browser, "window.workerUa = null; var w = new Worker(URL.createObjectURL(new Blob(['postMessage(navigator.userAgent)'])));"
                      " w.onmessage = function (e) { window.workerUa = e.data; }; 1");
    host_run_for(&host, 300);
    char honest[400];
    snprintf(honest, sizeof honest, "header '%s', navigator '%s', worker '%s'", title_of(browser), evaluate(browser, "navigator.userAgent"),
             evaluate(browser, "String(window.workerUa)"));
    check(strcmp(title_of(browser), HONEST_UA) == 0 && strstr(honest, "navigator '" HONEST_UA "'") && strstr(honest, "worker '" HONEST_UA "'"),
          "ua_honest_everywhere", honest);
    check(strcmp(evaluate(browser, "navigator.vendor"), "") == 0, "ua_honest_no_vendor_claim", evaluate(browser, "navigator.vendor"));
    post_command(browser, "site.ua", "chrome");
    host_run_until_loaded(&host, 5000);
    host_run_for(&host, 50);
    check(strstr(title_of(browser), "Chrome/") && strstr(evaluate(browser, "navigator.userAgent"), "Chrome/"), "ua_chrome_everywhere", title_of(browser));

    // #190: with "global ua chrome" every request the page makes says Chrome, whoever made it, and navigator agrees in
    // the page, the frame and both workers. The page's host decides, also for a frame on another host: "site 127.0.0.1
    // ua chrome" covers the localhost frame, "site localhost ua chrome" alone does not (the page is not on it).
    post_command(browser, "config.set", "global ua chrome");
    ua_probe(&host, browser, "ua_global_chrome", 1);
    post_command(browser, "config.set", "global ua honest");
    post_command(browser, "config.set", "site 127.0.0.1 ua chrome");
    ua_probe(&host, browser, "ua_page_host_chrome_covers_frame_host", 1);
    post_command(browser, "config.set", "site 127.0.0.1 ua honest");
    post_command(browser, "config.set", "site localhost ua chrome");
    ua_probe(&host, browser, "ua_frame_host_chrome_alone_does_not_count", 0);
    post_command(browser, "config.set", "site localhost ua honest");
    post_command(browser, "config.set", "global ua honest");

    // site.javascript toggles this site and reloads.
    go(&host, "/features-page");
    post_command(browser, "site.javascript", NULL);
    host_run_until_loaded(&host, 5000);
    host_run_for(&host, 100);
    check(js_tab_context(browser_tab_js(browser, browser_active_tab(browser))) == NULL && console_has(browser, "javascript off for 127.0.0.1"),
          "site_javascript_toggles_and_reloads", NULL);
    post_command(browser, "site.javascript", NULL);
    host_run_until_loaded(&host, 5000);
    host_run_for(&host, 100);
    check(js_tab_context(browser_tab_js(browser, browser_active_tab(browser))) != NULL, "site_javascript_toggles_back", NULL);

    // A refused line changes nothing and says why.
    uint32_t generation = browser->config->generation;
    post_command(browser, "config.set", "global javascipt off");
    host_run_for(&host, 20);
    check(browser->config->generation == generation && console_has(browser, "[config.set] unknown key 'javascipt'"), "config_set_refuses_unknown_key", NULL);
    post_command(browser, "config.set", "site example.org images off");
    host_run_for(&host, 20);
    stop(&host);

    // What the commands wrote is the user's file: site entries yes, tab entries no.
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    size_t length = 0;
    char *config = read_file(path, &length);
    // site.javascript toggled back and forth left no entry (back to what the site gets anyway).
    check(config && strstr(config, "\nsite example.org images off\n") && !strstr(config, "\ntab ") && !strstr(config, "javascript"),
          "config_file_has_site_entries", config ? config : "(none)");
    free(config);

    // A file that does not parse is kept aside and the browser starts from the defaults.
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs("config 1\nsite 127.0.0.1 images nope\n", file);
        fclose(file);
    }
    uint64_t errors = error_log_total();
    browser = start(&host, 0, directory);
    snprintf(path, sizeof path, "%s/config.bad", directory);
    int kept = access(path, F_OK) == 0;
    snprintf(path, sizeof path, "%s/config.txt", directory);
    check(kept && access(path, F_OK) != 0 && error_log_total() == errors + 1 && config_switch(browser->config, CONFIG_IMAGES, 0, "127.0.0.1"),
          "bad_config_kept_as_config_bad", NULL);
    stop(&host);
    char command[1300];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// ---- pages written by the test ----------------------------------------------------------------------

// A page only this test serves: written into directory, answered from the fixture map at url.
static void fixture_page(HostPlatform *host, const char *directory, const char *url, const char *html)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/page-%u.html", directory, host->fixture_count);
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs(html, file);
        fclose(file);
    }
    host_platform_add_fixture(host, url, path);
}

static void open_fixture(HostPlatform *host, const char *url)
{
    browser_post_navigate(host->browser, url, strlen(url));
    host_run_until_loaded(host, 10000);
}

// #133: text a page puts on the clipboard (navigator.clipboard.writeText, execCommand('copy'))
// reaches the skin as the clipboard.write row with the text as its argument.
static void clipboard_case(void)
{
    char directory[] = "/tmp/browser-clipboard-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "clipboard_directory", NULL);
        return;
    }
    HostPlatform host;
    start(&host, 0, directory);
    fixture_page(&host, directory, "https://clipboard.test/",
                 "<p id=p>Copied words</p><script>navigator.clipboard.writeText('from the page');"
                 "var range = document.createRange(); range.selectNodeContents(document.getElementById('p'));"
                 "getSelection().addRange(range); setTimeout(function () { document.execCommand('copy'); }, 10);</script>");
    host.commands_length = 0;
    host.commands[0] = 0;
    uint64_t wanted = host.counters.commands + 2;
    open_fixture(&host, "https://clipboard.test/");
    host_run_until(&host, skin_commands_arrived, &wanted, 2000);
    check(strstr(host.commands, "clipboard.write from the page\nclipboard.write Copied words\n") != NULL, "page_clipboard_text_reaches_the_skin",
          host.commands);
    stop(&host);
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// #111: window.open (YouTube's player calls it from click listeners, base.js `a.open(b,c,d)`).
// HTML's window open steps: a new browsing context only with transient activation (a tap), which
// the first call consumes; otherwise the popup is blocked and the answer is null.
static void window_open_case(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    go(&host, "/open-page");
    char *scripted = evaluate(browser, "window.scripted");
    check(strcmp(scripted, "function null") == 0 && browser_tab_count(browser) == 1, "window_open_without_activation_is_blocked", scripted);
    uint32_t first = browser_active_tab(browser);
    char *box = evaluate(browser, "var r = document.getElementById('b').getBoundingClientRect(); (r.left + r.width / 2) + ' ' + (r.top + r.height / 2)");
    float x = 0;
    float y = 0;
    sscanf(box, "%f %f", &x, &y);
    browser_post_tap(browser, x, y, NULL);
    host_run_for(&host, 100);
    host_run_until_loaded(&host, 15000);
    int opened = browser_tab_count(browser) == 2 && browser_active_tab(browser) != first && strcmp(title_of(browser), "landed") == 0;
    check(opened, "window_open_from_a_tap_opens_a_tab", title_of(browser));
    // The new tab runs in its own context, so the opener gets null, as with noopener; a second
    // call in the same listener finds the activation consumed.
    const char *source = "window.tapped + ' ' + window.again";
    JsResult answers = browser_evaluate(browser, first, source, strlen(source), "<test>");
    check(answers.text && strcmp(answers.text, "null null") == 0 && browser_tab_count(browser) == 2, "window_open_consumes_the_activation",
          answers.text);
    js_result_free(&answers);
    const char *first_title = browser_tab_title(browser, first);
    check(first_title && strcmp(first_title, "open") == 0, "window_open_leaves_the_opener", first_title);
    stop(&host);
}

// #134: downloads end to end over the loopback server and the host platform's files.
static int download_closed(HostPlatform *host, void *opaque)
{
    return host->downloads_closed >= *(uint32_t *)opaque;
}

static int64_t file_size(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    fseek(file, 0, SEEK_END);
    int64_t size = ftell(file);
    fclose(file);
    return size;
}

static void download_cases(void)
{
    char directory[] = "/tmp/browser-downloads-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "downloads_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    snprintf(host.download_directory, sizeof host.download_directory, "%s", directory);
    go(&host, "/dl-page");
    check(strcmp(title_of(browser), "downloads") == 0, "download_page_loads", title_of(browser));
    // An attachment, navigated to: saved under its Content-Disposition name, the page stays.
    uint32_t wanted = host.downloads_closed + 1;
    char url[512];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/dl-attachment", server.port);
    browser_post_navigate(browser, url, strlen(url));
    host_run_until(&host, download_closed, &wanted, 5000);
    host_run_for(&host, 50);
    char expected[1200];
    snprintf(expected, sizeof expected, "%s/report.txt", directory);
    char detail[1600];
    snprintf(detail, sizeof detail, "path %.600s, written %llu, failed %d, title %.80s, url %.300s", host.download_path,
             (unsigned long long)host.download_written, host.download_failed, title_of(browser), host.url);
    check(strcmp(host.download_path, expected) == 0 && host.download_written == 11 && !host.download_failed && file_size(expected) == 11,
          "attachment_saved_under_its_name", detail);
    check(strcmp(title_of(browser), "downloads") == 0 && strstr(host.url, "/dl-page") && !browser_tab_loading(browser, browser_active_tab(browser)),
          "download_keeps_the_page_and_url", detail);
    // The same again: never written over.
    wanted = host.downloads_closed + 1;
    browser_post_navigate(browser, url, strlen(url));
    host_run_until(&host, download_closed, &wanted, 5000);
    snprintf(expected, sizeof expected, "%s/report (1).txt", directory);
    check(strcmp(host.download_path, expected) == 0 && file_size(expected) == 11, "second_download_gets_number_1", host.download_path);
    // A type the browser cannot show, bigger than a page may be: streamed whole to the file.
    wanted = host.downloads_closed + 1;
    snprintf(url, sizeof url, "http://127.0.0.1:%d/dl-big.zip", server.port);
    browser_post_navigate(browser, url, strlen(url));
    host_run_until(&host, download_closed, &wanted, 30000);
    snprintf(expected, sizeof expected, "%s/dl-big.zip", directory);
    int64_t size = file_size(expected);
    int pattern = 0;
    FILE *file = fopen(expected, "rb");
    if (file) {
        unsigned char bytes[4];
        fseek(file, 33 * 1024 * 1024, SEEK_SET);
        size_t offset = (size_t)33 * 1024 * 1024;
        pattern = fread(bytes, 1, 4, file) == 4;
        for (int index = 0; pattern && index < 4; index++)
            pattern = bytes[index] == (unsigned char)((offset + (size_t)index) * 31 + 7);
        fclose(file);
    }
    snprintf(detail, sizeof detail, "size %lld, pattern %d, failed %d", (long long)size, pattern, host.download_failed);
    check(size == 40LL * 1024 * 1024 + 7 && pattern && !host.download_failed, "large_download_streams_past_the_page_cap", detail);
    // <a download='chosen.bin'> on an HTML answer: saved under the attribute's name, not shown.
    float box[4];
    int found = element_box(browser, TAG_A, box);
    wanted = host.downloads_closed + 1;
    if (found)
        browser_post_tap(browser, box[0] + 5, box[1] + 5, NULL);
    host_run_until(&host, download_closed, &wanted, 5000);
    snprintf(expected, sizeof expected, "%s/chosen.bin", directory);
    snprintf(detail, sizeof detail, "found %d, path %.600s, title %.80s", found, host.download_path, title_of(browser));
    check(found && strcmp(host.download_path, expected) == 0 && file_size(expected) > 0 && strcmp(title_of(browser), "downloads") == 0,
          "download_attribute_saves_html", detail);
    // about:downloads lists them, newest last, with the paths and a failed one's reason.
    post_command(browser, "navigate", "about:downloads");
    host_run_until_loaded(&host, 5000);
    char *page = evaluate(browser, "document.body.innerText");
    snprintf(detail, sizeof detail, "%.600s", page);
    check(strstr(page, "report.txt") && strstr(page, "report (1).txt") && strstr(page, "dl-big.zip") && strstr(page, "chosen.bin") &&
              strstr(page, directory) && strstr(page, "show in folder"),
          "about_downloads_lists_them", detail);
    // "show in folder" asks the platform, once: the canonical URL drops the action.
    post_command(browser, "navigate", "about:downloads?reveal=1");
    host_run_until_loaded(&host, 5000);
    snprintf(expected, sizeof expected, "%s/report.txt", directory);
    check(strcmp(host.revealed, expected) == 0 && strstr(host.url, "reveal") == NULL, "show_in_folder_reveals_once", host.url);
    // The about page carries the build.
    post_command(browser, "navigate", "about:");
    host_run_until_loaded(&host, 5000);
    page = evaluate(browser, "document.body.innerText");
    snprintf(detail, sizeof detail, "%.400s", page);
    check(strstr(page, "This browser") && strstr(page, "build") && strstr(page, "QuickJS-ng") && strstr(page, "about:downloads"),
          "about_index_has_build_and_downloads", detail);
    stop(&host);
    char command[256];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// ---- #90's core findings ------------------------------------------------------------------------------------

// A background tab whose script changes its title shows the new title in its tab label without
// being brought to the front (the title used to be read only when a tab was laid out).
static void background_title_cases(void)
{
    char directory[] = "/tmp/browser-title-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "title_directory", NULL);
        return;
    }
    // The real clock: page timers run on it (the host's virtual clock moves only the core's).
    HostPlatform host;
    Browser *browser = start(&host, 0, NULL);
    host.fixtures_only = 1;
    fixture_page(&host, directory, "https://title.test/later",
                 "<!DOCTYPE html><title>Before</title><p>page<script>setTimeout(function () { document.title = 'After'; }, 100)</script>");
    open_fixture(&host, "https://title.test/later");
    uint32_t first = browser_active_tab(browser);
    check(strcmp(browser_tab_title(browser, first), "Before") == 0, "background_title_starts", browser_tab_title(browser, first));
    post_command(browser, "tab.new", NULL);
    host_run_for(&host, 600);
    char detail[700];
    snprintf(detail, sizeof detail, "title '%s', labels '%s'", browser_tab_title(browser, first), host.tab_labels);
    check(browser_active_tab(browser) != first && strcmp(browser_tab_title(browser, first), "After") == 0 && strncmp(host.tab_labels, "After\n", 6) == 0,
          "background_tab_title_updates_label", detail);
    stop(&host);
    char command[1100];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// The core thread's per-thread scratch (style.c's computed styles, selector caches, restyle
// marks; css.c's sheet arrays) belongs to that thread's browser: a skin whose core thread ends
// before the process (Linux, Win32) left it behind. A browser lives and dies on a thread of its
// own twice; the heap after the second must be where it was after the first (the first warms
// what is process lifetime on purpose). Under ASan the leak checker sees the same thing.
static void *core_thread_life(void *argument)
{
    (void)argument;
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    char map[1024];
    snprintf(map, sizeof map, "%s/loads/hackernews.map", fixtures);
    host_platform_load_map(&host, map, fixtures);
    host.fixtures_only = 1;
    post_command(browser, "navigate", "news.ycombinator.com");
    host_run_until_loaded(&host, 10000);
    stop(&host);
    return NULL;
}

static size_t heap_in_use(void)
{
    struct mallinfo2 heap = mallinfo2();
    return heap.uordblks + heap.hblkhd;
}

static void core_thread_scratch_cases(void)
{
    pthread_t thread;
    if (pthread_create(&thread, NULL, core_thread_life, NULL) != 0) {
        check(0, "core_thread_starts", NULL);
        return;
    }
    pthread_join(thread, NULL);
    size_t before = heap_in_use();
    if (pthread_create(&thread, NULL, core_thread_life, NULL) != 0) {
        check(0, "core_thread_starts", NULL);
        return;
    }
    pthread_join(thread, NULL);
    size_t after = heap_in_use();
    char detail[128];
    snprintf(detail, sizeof detail, "heap %zu bytes before, %zu after (%+lld)", before, after, (long long)after - (long long)before);
    // mallinfo2 counts nothing under ASan (its allocator is its own): there, leak checking does.
    check(after <= before + 4096, "core_thread_scratch_freed", detail);
}

// ---- text widths past Latin (#94) -------------------------------------------------------------------------

// Lines with no code point under the advance table's 768 (no spaces, no ASCII), so every width
// in them comes from the platform: the combining acute in the second, the Hebrew points and
// the Thai vowel and tone marks are marks, which take no room in a line.
static const struct {
    const char *name;
    const char *line;
} TEXT_LINES[] = {
    {"cyrillic", "\xD0\xA1\xD1\x8A\xD0\xB5\xD1\x88\xD1\x8C\xD0\xB6\xD0\xB5\xD0\xB5\xD1\x89\xD1\x91\xD1\x8D\xD1\x82\xD0\xB8\xD1\x85\xD0\xBC\xD1\x8F"
                 "\xD0\xB3\xD0\xBA\xD0\xB8\xD1\x85\xD1\x84\xD1\x80\xD0\xB0\xD0\xBD\xD1\x86\xD1\x83\xD0\xB7\xD1\x81\xD0\xBA\xD0\xB8\xD1\x85\xD0\xB1\xD1\x83"
                 "\xD0\xBB\xD0\xBE\xD0\xBA"},
    {"cyrillic_accent", "\xD0\xBC\xD0\xBE\xD1\x81\xD0\xBA\xD0\xBE\xCC\x81\xD0\xB2\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9"},
    {"greek", "\xCE\x9E\xCE\xB5\xCF\x83\xCE\xBA\xCE\xB5\xCF\x80\xCE\xAC\xCE\xB6\xCF\x89\xCF\x84\xCE\xB7\xCE\xBD\xCF\x88\xCF\x85\xCF\x87\xCE\xBF"
              "\xCF\x86\xCE\xB8\xCF\x8C\xCF\x81\xCE\xB1"},
    {"armenian", "\xD4\xB2\xD5\xA1\xD6\x80\xD6\x87\xD5\xA1\xD5\xB7\xD5\xAD\xD5\xA1\xD6\x80\xD5\xB0"},
    {"hebrew_points", "\xD7\xA9\xD7\x81\xD6\xB8\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D\xD7\xA2\xD7\x95\xD6\xB9\xD7\x9C\xD6\xB8\xD7\x9D"},
    {"thai", "\xE0\xB8\xAA\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\xAA\xE0\xB8\x94\xE0\xB8\xB5\xE0\xB8\x8A\xE0\xB8\xB2\xE0\xB8\xA7\xE0\xB9\x82\xE0\xB8\xA5"
             "\xE0\xB8\x81"},
};

static void text_width_cases(void)
{
    char directory[] = "/tmp/browser-text-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "text_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, 1, NULL);
    host.fixtures_only = 1;
    // Each line in the regular face (a span) and the bold one (b): layout's width of the run
    // against the platform's own measure of the whole line.
    for (uint32_t index = 0; index < sizeof TEXT_LINES / sizeof TEXT_LINES[0]; index++) {
        for (int bold = 0; bold <= 1; bold++) {
            char html[1024];
            snprintf(html, sizeof html,
                     "<!DOCTYPE html><meta charset=utf-8><body style=\"margin:0\"><p style=\"white-space:nowrap\">%s%s%s</p>",
                     bold ? "<b>" : "<span>", TEXT_LINES[index].line, bold ? "</b>" : "</span>");
            char url[256];
            snprintf(url, sizeof url, "https://text.test/%s/%s", TEXT_LINES[index].name, bold ? "bold" : "regular");
            fixture_page(&host, directory, url, html);
            open_fixture(&host, url);
            float box[4] = {0, 0, 0, 0};
            int found = element_box(browser, bold ? TAG_B : TAG_SPAN, box);
            const char *line = TEXT_LINES[index].line;
            float expected = host_measure_line(bold ? FONT_FACE_BOLD : FONT_FACE_REGULAR, 16, line, strlen(line));
            char name[128];
            snprintf(name, sizeof name, "text_width_%s_%s", TEXT_LINES[index].name, bold ? "bold" : "regular");
            char detail[256];
            snprintf(detail, sizeof detail, "laid out %.2f px wide, the platform measures the line %.2f px", box[2], expected);
            check(found && fabsf(box[2] - expected) < 0.05f, name, detail);
        }
    }
    stop(&host);

    // A page in Russian asks for each distinct letter once per face, one call per run, and a
    // second layout of the same page asks for nothing. а б в regular (3), а б bold (2).
    browser = start(&host, 1, NULL);
    host.fixtures_only = 1;
    fixture_page(&host, directory, "https://text.test/letters",
                 "<!DOCTYPE html><meta charset=utf-8><p>\xD0\xB0\xD0\xB0\xD0\xB1\xD0\xB1\xD0\xB2\xD0\xB2</p>"
                 "<p><b>\xD0\xB0\xD0\xB1</b></p>");
    uint64_t calls = host.counters.advance_calls;
    uint64_t code_points = host.counters.advance_code_points;
    open_fixture(&host, "https://text.test/letters");
    uint64_t first_calls = host.counters.advance_calls - calls;
    uint64_t first_code_points = host.counters.advance_code_points - code_points;
    char detail[256];
    snprintf(detail, sizeof detail, "%llu calls asking for %llu code points", (unsigned long long)first_calls, (unsigned long long)first_code_points);
    check(first_calls == 2 && first_code_points == 5, "text_each_letter_measured_once", detail);
    uint64_t presents = host.counters.presents;
    browser_post_viewport(browser, 300, 780, 0, 0, 2.625f);
    host_run_for(&host, 200);
    snprintf(detail, sizeof detail, "%llu more calls, %llu more presents", (unsigned long long)(host.counters.advance_calls - calls - first_calls),
             (unsigned long long)(host.counters.presents - presents));
    check(host.counters.advance_calls == calls + first_calls && host.counters.presents > presents, "text_relayout_measures_nothing", detail);
    // #128: a drag-resize hands the core a burst of widths; only the newest is laid out, once, at the next
    // frame, instead of one full layout per width queued behind each other.
    presents = host.counters.presents;
    for (int step = 1; step <= 10; step++)
        browser_post_viewport(browser, 300.0f + (float)step * 10, 780, 0, 0, 2.625f);
    host_run_for(&host, 200);
    char *inner = evaluate(browser, "String(innerWidth)");
    snprintf(detail, sizeof detail, "%llu presents for 10 widths, innerWidth %s", (unsigned long long)(host.counters.presents - presents), inner);
    check(host.counters.presents - presents == 1 && strcmp(inner, "400") == 0, "resize_burst_lays_out_once", detail);
    // Canvas measureText measures as layout does (10px sans-serif: two 'ж').
    char *width = evaluate(browser, "document.createElement('canvas').getContext('2d').measureText('\xD0\xB6\xD0\xB6').width.toFixed(2)");
    char expected[32];
    snprintf(expected, sizeof expected, "%.2f", 2 * host_advance(FONT_FACE_REGULAR, 0x436) * 10);
    snprintf(detail, sizeof detail, "measureText %s, the platform %s", width, expected);
    check(strcmp(width, expected) == 0, "text_canvas_measure", detail);
    stop(&host);
    char command[1100];
    snprintf(command, sizeof command, "rm -rf '%s'", directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", directory);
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
    command_table_cases();
    palette_cases();
    skin_binding_cases();
    profile_migration_cases();
    fixture_loads();
    sahibinden_login_loads();
    text_width_cases();
    background_title_cases();
    core_thread_scratch_cases();
    console_cases();
    lazy_console_cases();
    if (server_start() == 0) {
        network_cases();
        request_and_input_cases();
        worker_cases();
        command_cases();
        clipboard_case();
        window_open_case();
        site_feature_cases();
        session_cases();
        cancel_cases();
        slot_table_full_cases();
        frame_image_cases();
        size_only_image_cases();
        frame_dom_exception_cases();
        frame_blank_load_cases();
        script_mime_cases();
        download_cases();
        accept_follows_decoders();
    } else
        check(0, "loopback_server_starts", NULL);
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("browser");
}
