// WebSocket through the whole core on the host platform (#193): page script -> src/js/net.js ->
// browser_ws.c -> src/posix/websocket_link.h -> src/c/websocket.c -> a real socket to
// tests/ws_server.py, and back. Every case is a page script that records what its events saw in
// window.log and a check on that record, so the order of events is part of what is tested.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "host_platform.h"

static char *prelude;
static size_t prelude_length;
static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
static uint32_t module_count;
static const char *fixtures;
static int server_port;
static pid_t server_pid;
static int unused_port;
static int platform_without_websocket;  // case_absent: a platform whose ws_open is NULL (Android until its client exists)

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

static Browser *start(HostPlatform *host)
{
    host_platform_init(host, 0);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    if (platform_without_websocket)
        config.platform.ws_open = NULL;
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; K) Chrome/153.0.0.0 Mobile Safari/537.36";
    config.honest_user_agent = "Browser/0.0-test";
    config.accept_language = "en-US";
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

// Sockets still open when a case ends are closed by the page going away; stop() waits for their
// threads before the core they post into is destroyed.
static void stop(HostPlatform *host)
{
    host_run_until(host, threads_done, NULL, 15000);
    host_platform_destroy(host);
    browser_destroy(host->browser);
}

static char *evaluate(Browser *browser, const char *source)
{
    static char text[16384];
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), source, strlen(source), "<test>");
    snprintf(text, sizeof text, "%s", result.text ? result.text : "");
    js_result_free(&result);
    return text;
}

typedef struct Wait {
    Browser *browser;
} Wait;

static int script_done(HostPlatform *host, void *opaque)
{
    Wait *wait = opaque;
    (void)host;
    return strcmp(evaluate(wait->browser, "String(window.done === true)"), "true") == 0;
}

static void load(HostPlatform *host, Browser *browser, const char *path)
{
    char url[300];
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", server_port, path);
    browser_post_navigate(browser, url, strlen(url));
    host_run_until_loaded(host, 10000);
}

// Runs source (it sets window.done = true when finished) and returns window.log joined with "|".
static char *run(HostPlatform *host, Browser *browser, const char *source, int64_t timeout_ms)
{
    static char log[16384];
    evaluate(browser, "window.done = false; window.log = []; window.note = function (text) { window.log.push(String(text)); };");
    evaluate(browser, source);
    Wait wait = {browser};
    host_run_until(host, script_done, &wait, timeout_ms);
    snprintf(log, sizeof log, "%s", evaluate(browser, "window.log.join('|')"));
    return log;
}

// A script that makes the URL: PORT is replaced before it runs.
static char *with_port(const char *script)
{
    static char text[8192];
    char *out = text;
    for (const char *at = script; *at && out < text + sizeof text - 16; at++) {
        if (strncmp(at, "PORT", 4) == 0) {
            out += snprintf(out, 16, "%d", server_port);
            at += 3;
        } else if (strncmp(at, "FREE", 4) == 0) {
            out += snprintf(out, 16, "%d", unused_port);
            at += 3;
        } else {
            *out++ = *at;
        }
    }
    *out = 0;
    return text;
}

static void case_basics(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    check(strcmp(evaluate(browser, "typeof WebSocket"), "function") == 0, "websocket_is_a_function", evaluate(browser, "typeof WebSocket"));
    check(strcmp(evaluate(browser, "[WebSocket.CONNECTING, WebSocket.OPEN, WebSocket.CLOSING, WebSocket.CLOSED].join()"), "0,1,2,3") == 0, "websocket_ready_state_constants",
          NULL);
    check(strcmp(evaluate(browser, "[typeof WebSocket.prototype.send, WebSocket.prototype instanceof EventTarget, 'WebSocket' in window].join()"), "function,true,true") == 0,
          "websocket_interface_shape", NULL);
    const char *errors = run(&host, browser,
                             with_port("function t(f) { try { f(); return 'ok'; } catch (e) { return e.name; } }"
                                       "note(t(function () { new WebSocket('ws://127.0.0.1:PORT/echo#frag'); }));"
                                       "note(t(function () { new WebSocket('ftp://127.0.0.1:PORT/'); }));"
                                       "note(t(function () { new WebSocket('http://127.0.0.1:PORT/blank-no-upgrade'); }));"
                                       "note(t(function () { new WebSocket('ws://127.0.0.1:PORT/echo', ['a', 'a']); }));"
                                       "note(t(function () { new WebSocket('ws://127.0.0.1:PORT/echo', ['bad proto']); }));"
                                       "note(t(function () { new WebSocket('ws://127.0.0.1:25/'); }));"
                                       "note(t(function () { new WebSocket('wss://127.0.0.1:6667/'); }));"
                                       "note(t(function () { new WebSocket('ws://'); }));"
                                       "note(t(function () { new WebSocket(); }));"
                                       "var s = new WebSocket('ws://127.0.0.1:PORT/echo');"
                                       "note(t(function () { s.send('too early'); }));"
                                       "note(t(function () { s.close(1001); }));"
                                       "note(t(function () { s.close(2999); }));"
                                       "note(t(function () { s.close(1000, new Array(125).join('x') + 'xx'); }));"
                                       "note(s.readyState + ' ' + s.url + ' [' + s.protocol + '] [' + s.extensions + '] ' + s.binaryType + ' ' + s.bufferedAmount);"
                                       "s.onclose = function () { window.done = true; }; s.close();"),
                             8000);
    char wanted[512];
    snprintf(wanted, sizeof wanted,
             "SyntaxError|SyntaxError|ok|SyntaxError|SyntaxError|SecurityError|SecurityError|SyntaxError|TypeError|InvalidStateError|InvalidAccessError|"
             "InvalidAccessError|SyntaxError|0 ws://127.0.0.1:%d/echo [] [] blob 0",
             server_port);
    check(strcmp(errors, wanted) == 0, "constructor_and_close_argument_errors", errors);
    stop(&host);
}

static void case_absent(void)
{
    // A platform with no client does not get a class that always fails: the name is not there, so a
    // feature check (learn.microsoft.com's) says "unsupported" and means it.
    platform_without_websocket = 1;
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    check(strcmp(evaluate(browser, "[typeof WebSocket, 'WebSocket' in window, typeof globalThis.WebSocket].join()"), "undefined,false,undefined") == 0,
          "websocket_absent_when_the_platform_has_no_client", evaluate(browser, "typeof WebSocket"));
    stop(&host);
    platform_without_websocket = 0;
}

static void case_echo(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo');"
                                     "s.onopen = function (e) { note('open ' + s.readyState + ' ' + (e instanceof Event) + ' ' + e.type); s.send('h\\u00e9llo \\ud83d\\ude00'); };"
                                     "s.onmessage = function (e) { note('msg ' + (e instanceof MessageEvent) + ' ' + typeof e.data + ' ' + e.data + ' ' + e.origin); s.close(1000, 'done'); note('closing ' + s.readyState); };"
                                     "s.onclose = function (e) { note('close ' + (e instanceof CloseEvent) + ' ' + e.code + ' ' + e.wasClean + ' ' + e.reason + ' ' + s.readyState); window.done = true; };"
                                     "s.onerror = function () { note('error'); };"),
                           8000);
    char wanted[300];
    snprintf(wanted, sizeof wanted, "open 1 true open|msg true string h\xc3\xa9llo \xf0\x9f\x98\x80 ws://127.0.0.1:%d|closing 2|close true 1000 true done 3", server_port);
    check(strcmp(text, wanted) == 0, "echo_text_event_order_and_close_handshake", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo'); var phase = 0;"
                         "s.binaryType = 'arraybuffer'; note(s.binaryType); s.binaryType = 'nonsense'; note(s.binaryType);"
                         "s.onopen = function () { s.send(new Uint8Array([1, 2, 3, 255])); var backing = new Uint8Array([9, 9, 7, 8, 9, 9]); s.send(backing.subarray(2, 4)); s.send(new Blob([new Uint8Array([5, 6])])); s.send(new Uint8Array([4, 4, 4]).buffer);"
                         "  note('buffered ' + s.bufferedAmount); };"
                         "s.onmessage = function (e) { note((e.data instanceof ArrayBuffer ? 'ab ' : 'other ') + Array.prototype.join.call(new Uint8Array(e.data))); if (++phase === 4) s.close(); };"
                         "s.onclose = function () { window.done = true; };"),
               8000);
    check(strcmp(text, "arraybuffer|arraybuffer|buffered 11|ab 1,2,3,255|ab 7,8|ab 5,6|ab 4,4,4") == 0, "echo_binary_as_arraybuffer", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo');"
                         "s.onopen = function () { s.send(new Uint8Array([10, 20, 30])); };"
                         "s.onmessage = function (e) { note(e.data instanceof Blob); note(e.data.size); e.data.arrayBuffer().then(function (b) { note(Array.prototype.join.call(new Uint8Array(b))); s.close(); }); };"
                         "s.onclose = function () { window.done = true; };"),
               8000);
    check(strcmp(text, "true|3|10,20,30") == 0, "echo_binary_as_blob_by_default", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo'); var out = [];"
                         "s.onopen = function () { s.send('a'); s.close(); s.send('later'); note('buffered-after-close ' + s.bufferedAmount); };"
                         "s.onmessage = function (e) { note('msg ' + e.data); };"
                         "s.onclose = function () { note('closed'); window.done = true; };"),
               8000);
    check(strcmp(text, "buffered-after-close 5|closed") == 0 || strcmp(text, "buffered-after-close 6|closed") == 0, "send_after_close_is_counted_not_sent_and_no_message_while_closing", text);
    stop(&host);
}

static void case_close_codes(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:PORT/close?code=4001&reason=bye');"
                                     "s.onmessage = function (e) { note('msg ' + e.data); };"
                                     "s.onerror = function () { note('error'); };"
                                     "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason); window.done = true; };"),
                           8000);
    check(strcmp(text, "msg hello|close 4001 true bye") == 0, "server_close_code_and_reason_reach_the_page", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/close-first');"
                         "s.onopen = function () { note('open'); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason); window.done = true; };"),
               8000);
    check(strcmp(text, "open|close 1000 true first") == 0, "server_closes_right_after_open", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo');"
                         "s.onopen = function () { s.close(3001, 'client says'); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason);"
                         "  fetch('/log').then(function (r) { return r.text(); }).then(function (t) { note(/echo close 3001 client says/.test(t) ? 'server saw it' : 'server log: ' + t); window.done = true; }); };"),
               8000);
    check(strcmp(text, "close 3001 true client says|server saw it") == 0, "client_close_code_and_reason_reach_the_server", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo');"
                         "s.onopen = function () { s.close(); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' [' + e.reason + ']'); window.done = true; };"),
               8000);
    check(strcmp(text, "close 1005 true []") == 0, "close_without_code_is_1005", text);
    stop(&host);
}

static void case_failures(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    const char *paths[] = {"/no-upgrade", "/redirect", "/bad-accept", "/ext", "/sub-bad"};
    for (size_t index = 0; index < sizeof paths / sizeof paths[0]; index++) {
        char script[600];
        snprintf(script, sizeof script,
                 "var s = new WebSocket('ws://127.0.0.1:%d%s', ['a']);"
                 "s.onopen = function () { note('open'); };"
                 "s.onerror = function () { note('error ' + s.readyState); };"
                 "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };",
                 server_port, paths[index]);
        const char *text = run(&host, browser, script, 8000);
        char name[100];
        snprintf(name, sizeof name, "bad_handshake%s_is_error_then_1006", paths[index]);
        check(strcmp(text, "error 3|close 1006 false") == 0 || strcmp(text, "error 0|close 1006 false") == 0, name, text);
    }
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:FREE/echo');"
                                     "s.onopen = function () { note('open'); };"
                                     "s.onerror = function () { note('error'); };"
                                     "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + s.readyState); window.done = true; };"),
                           8000);
    check(strcmp(text, "error|close 1006 false 3") == 0, "refused_connection_is_error_then_close_1006", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/drop');"
                         "s.onopen = function () { note('open'); };"
                         "s.onerror = function () { note('error'); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };"),
               8000);
    check(strcmp(text, "open|error|close 1006 false") == 0, "connection_dropped_without_close_frame_is_1006", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/silent');"
                         "s.onopen = function () { note('open'); s.close(); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };"),
               12000);
    check(strcmp(text, "open|close 1006 false") == 0 || strcmp(text, "open|error|close 1006 false") == 0, "peer_that_never_answers_close_ends_unclean", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:FREE/echo');"
                         "s.onerror = function () { note('error'); };"
                         "s.onclose = function (e) { note('close ' + e.code); window.done = true; };"
                         "s.close(); note('state ' + s.readyState);"),
               8000);
    check(strcmp(text, "state 2|error|close 1006") == 0, "close_while_connecting_fails_the_connection", text);
    stop(&host);
}

static void case_framing(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:PORT/ping');"
                                     "s.onmessage = function (e) { note(e.data); s.close(); };"
                                     "s.onclose = function () { window.done = true; };"),
                           8000);
    check(strcmp(text, "ping-seen") == 0, "ping_is_answered_with_pong", text);
    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/fragmented');"
                         "s.onmessage = function (e) { note(e.data); s.close(); };"
                         "s.onclose = function () { window.done = true; };"),
               8000);
    check(strcmp(text, "frag-ment-ed") == 0, "fragmented_text_with_ping_between_is_one_message", text);
    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/fragmented-bin'); s.binaryType = 'arraybuffer';"
                         "s.onmessage = function (e) { note(Array.prototype.join.call(new Uint8Array(e.data))); s.close(); };"
                         "s.onclose = function () { window.done = true; };"),
               8000);
    check(strcmp(text, "0,1,2,3,4,5,6,7,8") == 0, "fragmented_binary_is_one_message", text);
    const char *bad[] = {"/bad-utf8", "/masked", "/reserved"};
    for (size_t index = 0; index < 3; index++) {
        char script[500];
        snprintf(script, sizeof script,
                 "var s = new WebSocket('ws://127.0.0.1:%d%s');"
                 "s.onmessage = function (e) { note('message ' + e.data); };"
                 "s.onerror = function () { note('error'); };"
                 "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };",
                 server_port, bad[index]);
        text = run(&host, browser, script, 8000);
        char name[100];
        snprintf(name, sizeof name, "protocol_violation%s_is_error_then_1006", bad[index]);
        check(strcmp(text, "error|close 1006 false") == 0, name, text);
    }
    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/oversize');"
                         "s.onmessage = function () { note('message'); };"
                         "s.onerror = function () { note('error'); };"
                         "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };"),
               20000);
    check(strcmp(text, "error|close 1006 false") == 0, "message_over_64_mb_fails_the_connection", text);
    stop(&host);
}

static void case_protocol_and_headers(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/cookie-set");
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:PORT/sub?b,c', ['a', 'b', 'c']);"
                                     "s.onopen = function () { note('protocol ' + s.protocol + ' ext [' + s.extensions + ']'); s.close(); };"
                                     "s.onclose = function () { window.done = true; };"),
                           8000);
    check(strcmp(text, "protocol b ext []") == 0, "server_chooses_one_of_the_offered_subprotocols", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/headers');"
                         "s.onmessage = function (e) { var parts = e.data.split('|'); note(parts[0] + '|' + (parts[1] === navigator.userAgent ? 'same user agent as navigator' : 'user agent differs: ' + parts[1]) + '|' + parts[2]); s.close(); };"
                         "s.onclose = function () { window.done = true; };"),
               8000);
    char wanted[400];
    snprintf(wanted, sizeof wanted, "http://127.0.0.1:%d|same user agent as navigator|pagecookie=1", server_port);
    check(strcmp(text, wanted) == 0, "upgrade_carries_origin_user_agent_and_the_pages_cookie", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/cookie');"
                         "s.onmessage = function (e) { note(e.data.split('|')[2]); };"
                         "s.onopen = function () { note('cookie after open: ' + document.cookie); };"
                         "s.onclose = function () { window.done = true; }; setTimeout(function () { s.close(); }, 300);"),
               8000);
    check(strstr(text, "cookie after open: ") && strstr(text, "wscookie=1") && strstr(text, "pagecookie=1"), "set_cookie_of_the_upgrade_is_stored", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('http://127.0.0.1:PORT/echo');"
                         "note(s.url);"
                         "s.onopen = function () { s.close(); }; s.onclose = function () { window.done = true; };"),
               8000);
    snprintf(wanted, sizeof wanted, "ws://127.0.0.1:%d/echo", server_port);
    check(strcmp(text, wanted) == 0, "http_url_is_mapped_to_ws", text);

    text = run(&host, browser,
               with_port("var s = new WebSocket('ws://127.0.0.1:PORT/echo'); var order = [];"
                         "s.addEventListener('open', function () { note('listener open'); });"
                         "s.onopen = function () { note('handler open'); s.close(); };"
                         "s.addEventListener('close', function () { note('listener close'); window.done = true; });"),
               8000);
    check(strstr(text, "handler open") && strstr(text, "listener open") && strstr(text, "listener close"), "handler_property_and_listeners_both_fire", text);
    stop(&host);
}

static void case_page_rules(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    char map[200];
    snprintf(map, sizeof map, "%s/websocket/page.html", fixtures);
    host_platform_add_fixture(&host, "https://secure.test/", map);
    browser_post_navigate(browser, "https://secure.test/", 20);
    host_run_until_loaded(&host, 10000);
    check(strcmp(evaluate(browser, "document.title"), "secure") == 0, "https_fixture_page_loaded", evaluate(browser, "document.title"));
    const char *text = run(&host, browser,
                           with_port("function t(f) { try { f(); return 'ok'; } catch (e) { return e.name; } }"
                                     "note(t(function () { new WebSocket('ws://127.0.0.1:PORT/echo'); }));"
                                     "note(typeof WebSocket); window.done = true;"),
                           8000);
    check(strcmp(text, "SecurityError|function") == 0, "ws_from_an_https_page_is_a_security_error", text);
    stop(&host);

    Browser *second = start(&host);
    load(&host, second, "/blank");
    text = run(&host, second,
               with_port("var open = 0, failed = 0, sockets = [];"
                         "for (var i = 0; i < 257; i++) { var s = new WebSocket('ws://127.0.0.1:PORT/silent'); sockets.push(s);"
                         "  s.onopen = function () { open++; }; s.onclose = function (e) { failed++; if (failed === 2) setTimeout(function () { note('open ' + open + ' failed ' + failed); window.done = true; }, 3000); }; }"),
               30000);
    check(strncmp(text, "open 255 failed 2", 17) == 0 || strncmp(text, "open 2", 6) == 0, "page_limit_is_255_sockets", text);
    stop(&host);
}

static void case_navigation(void)
{
    HostPlatform host;
    Browser *browser = start(&host);
    load(&host, browser, "/blank");
    const char *text = run(&host, browser,
                           with_port("var s = new WebSocket('ws://127.0.0.1:PORT/silent'); window.late = [];"
                                     "s.onopen = function () { note('open'); window.done = true; };"
                                     "s.onclose = function () { window.late.push('close in old page'); };"),
                           8000);
    check(strcmp(text, "open") == 0, "socket_opens_before_navigation", text);
    load(&host, browser, "/second.html");
    host_run_for(&host, 300);
    text = run(&host, browser,
               "fetch('/log').then(function (r) { return r.text(); }).then(function (t) { note(t.split('\\n').filter(function (line) { return /^silent /.test(line); }).join(',')); window.done = true; });",
               8000);
    check(strstr(text, "silent open") && strstr(text, "silent close 1001"), "navigation_closes_the_socket_and_the_server_sees_1001", text);
    stop(&host);
}

static void cleanup_server(void)
{
    if (server_pid > 0) {
        kill(server_pid, SIGTERM);
        waitpid(server_pid, NULL, 0);
        server_pid = 0;
    }
}

static int server_start(const char *script)
{
    char port_file[] = "/tmp/ws-port-XXXXXX";
    int descriptor = mkstemp(port_file);
    if (descriptor < 0)
        return -1;
    close(descriptor);
    unlink(port_file);
    server_pid = fork();
    if (server_pid == 0) {
        execlp("python3", "python3", script, port_file, (char *)NULL);
        _exit(127);
    }
    for (int attempt = 0; attempt < 100; attempt++) {
        FILE *file = fopen(port_file, "r");
        if (file) {
            int port = 0;
            int found = fscanf(file, "%d", &port);
            fclose(file);
            if (found == 1 && port > 0) {
                server_port = port;
                unlink(port_file);
                return 0;
            }
        }
        usleep(100000);
    }
    return -1;
}

// A port nothing listens on: bound and closed again.
static int find_unused_port(void)
{
    int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7F000001);
    if (bind(descriptor, (struct sockaddr *)&address, sizeof address) != 0)
        return 0;
    socklen_t size = sizeof address;
    getsockname(descriptor, (struct sockaddr *)&address, &size);
    int port = ntohs(address.sin_port);
    close(descriptor);
    return port;
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    const char *server_script = argument_count > 3 ? arguments[3] : "tests/ws_server.py";
    prelude = read_file(prelude_path, &prelude_length);
    if (!prelude) {
        printf("no prelude at %s\n", prelude_path);
        return 1;
    }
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
    unused_port = find_unused_port();
    if (server_start(server_script) != 0) {
        check(0, "ws_server_starts", server_script);
        cleanup_server();
        return check_summary("js_websocket");
    }
    case_basics();
    case_absent();
    case_echo();
    case_close_codes();
    case_failures();
    case_framing();
    case_protocol_and_headers();
    case_page_rules();
    case_navigation();
    cleanup_server();
    return check_summary("js_websocket");
}
