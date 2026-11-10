// WebSockets (#193): the core's half. The page's script asked (js_web.c native.ws, delivered here by
// browser_tab.c poll_net); this file applies the policy, hands the connection to the platform
// (platform.h PlatformWebSocket) and carries the platform's events back to the page that asked.
// NOTES.md "#193" has the design.
//
// Ownership: a socket belongs to the page that made it. Its slot says which tab and which page
// (the page serial, the same check fetch answers use); a navigation or a tab closing asks the
// platform to close it and clears the serial, so nothing reaches a later page. The slot itself
// lives until the platform's one `closed` event, which is what makes "exactly one closed per open"
// useful: after it, the platform holds nothing for this id and the core's entry can go.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "browser_internal.h"
#include "url.h"

#define WS_PAGE_SOCKET_LIMIT 255
// A message past this fails the connection (close code 1009). Chrome's own cap is far higher; a
// phone has to hold the message twice (the frame buffer and the JS copy).
#define WS_MAXIMUM_MESSAGE_BYTES (64u * 1024 * 1024)

// Fetch's bad ports (src/js/net.js BAD_PORTS is the same list: the page gets its SecurityError
// there, this is the backstop for a core driven some other way).
static const uint16_t bad_ports[] = {1, 7, 9, 11, 13, 15, 17, 19, 20, 21, 22, 23, 25, 37, 42, 43, 53, 69, 77, 79, 87, 95, 101, 102, 103, 104,
                                     109, 110, 111, 113, 115, 117, 119, 123, 135, 137, 139, 143, 161, 179, 389, 427, 465, 512, 513, 514, 515,
                                     526, 530, 531, 532, 540, 548, 554, 556, 563, 587, 601, 636, 989, 990, 993, 995, 1719, 1720, 1723, 2049,
                                     3659, 4045, 5060, 5061, 6000, 6566, 6665, 6666, 6667, 6668, 6669, 6679, 6697, 10080};

static WebSocketSlot *slot_of_id(Browser *browser, uint32_t id)
{
    for (uint32_t index = 0; index < browser->socket_count; index++) {
        if (browser->sockets[index].id == id)
            return &browser->sockets[index];
    }
    return NULL;
}

static WebSocketSlot *slot_of_script(Browser *browser, uint32_t tab, uint32_t serial, uint32_t script_id)
{
    for (uint32_t index = 0; index < browser->socket_count; index++) {
        WebSocketSlot *slot = &browser->sockets[index];
        if (slot->id && slot->tab == tab && slot->serial == serial && slot->script_id == script_id)
            return slot;
    }
    return NULL;
}

static void slot_release(WebSocketSlot *slot)
{
    free(slot->http_url);
    memset(slot, 0, sizeof *slot);
}

static WebSocketSlot *slot_acquire(Browser *browser)
{
    for (uint32_t index = 0; index < browser->socket_count; index++) {
        if (browser->sockets[index].id == 0)
            return &browser->sockets[index];
    }
    if (browser->socket_count == browser->socket_capacity) {
        uint32_t capacity = browser->socket_capacity ? browser->socket_capacity * 2 : 16;
        WebSocketSlot *grown = realloc(browser->sockets, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        browser->sockets = grown;
        browser->socket_capacity = capacity;
    }
    WebSocketSlot *slot = &browser->sockets[browser->socket_count++];
    memset(slot, 0, sizeof *slot);
    return slot;
}

// The page's socket failed before it began: error, then a 1006 close, now. A line in the console
// says why, because the page's events cannot (the standard gives script no reason).
static void refuse(BrowserTab *tab, uint32_t serial, uint32_t script_id, const char *url, const char *reason)
{
    char line[2400];
    int length = snprintf(line, sizeof line, "WebSocket connection to '%.1800s' failed: %s\n", url, reason);
    if (length > 0)
        tab_console_append(tab, line, (size_t)length < sizeof line ? (size_t)length : sizeof line - 1);
    js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_ERROR, 0, 0, NULL, 0);
    js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_CLOSED, 1006, 0, "", 0);
}

static int bad_port(uint32_t port)
{
    for (size_t index = 0; index < sizeof bad_ports / sizeof bad_ports[0]; index++) {
        if (bad_ports[index] == port)
            return 1;
    }
    return 0;
}

void ws_operation(Browser *browser, BrowserTab *tab, uint32_t serial, uint32_t script_id, int operation, const char *url_bytes, size_t url_length,
                  const char *headers_bytes, size_t headers_length, const uint8_t *body, size_t body_length)
{
    if (operation == NET_WS_TEXT || operation == NET_WS_BINARY) {
        WebSocketSlot *slot = slot_of_script(browser, tab->id, serial, script_id);
        if (slot && browser->platform.ws_send) {
            browser->counters.platform_calls++;
            browser->platform.ws_send(browser->platform.context, slot->id, operation == NET_WS_BINARY, body, body_length);
        }
        return;
    }
    if (operation == NET_WS_CLOSE) {
        WebSocketSlot *slot = slot_of_script(browser, tab->id, serial, script_id);
        if (!slot || !browser->platform.ws_close)
            return;
        int code = 0;
        for (size_t index = 0; index < url_length && url_bytes[index] >= '0' && url_bytes[index] <= '9' && code < 100000; index++)
            code = code * 10 + (url_bytes[index] - '0');
        browser->counters.platform_calls++;
        browser->platform.ws_close(browser->platform.context, slot->id, code, headers_bytes, headers_length);
        return;
    }
    if (operation != NET_WS_OPEN)
        return;

    char *url = arena_push(browser->scratch, url_length + 1);
    char *protocols = arena_push(browser->scratch, headers_length + 1);
    char *origin = arena_push(browser->scratch, body_length + 1);
    if (!url || !protocols || !origin) {
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_ERROR, 0, 0, NULL, 0);
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_CLOSED, 1006, 0, "", 0);
        return;
    }
    memcpy(url, url_bytes, url_length);
    url[url_length] = 0;
    memcpy(protocols, headers_bytes, headers_length);
    protocols[headers_length] = 0;
    memcpy(origin, body, body_length);
    origin[body_length] = 0;
    int secure = strncmp(url, "wss://", 6) == 0;
    if (!secure && strncmp(url, "ws://", 5) != 0) {
        refuse(tab, serial, script_id, url, "not a ws: or wss: URL");
        return;
    }
    // The origin text goes into a header line: refuse anything that could end it.
    if (strpbrk(origin, "\r\n") || strpbrk(protocols, "\r\n") || strlen(origin) > 1000) {
        refuse(tab, serial, script_id, url, "malformed request");
        return;
    }
    const char *page = tab->base_url ? tab->base_url : "";
    if (url_is_file(page, strlen(page)) || strncmp(origin, "file:", 5) == 0) {
        refuse(tab, serial, script_id, url, "a page loaded from a file cannot open a WebSocket");
        return;
    }
    if (!secure && strncmp(origin, "https:", 6) == 0) {
        refuse(tab, serial, script_id, url, "an insecure WebSocket connection may not be initiated from a page loaded over HTTPS");
        return;
    }
    // The cookie jar, the site rules and the Origin judge the connection as the https/http request
    // it starts as.
    char *http_form = arena_push(browser->scratch, url_length + 8);
    if (!http_form || snprintf(http_form, url_length + 8, "%s%s", secure ? "https://" : "http://", url + (secure ? 6 : 5)) < 0) {
        refuse(tab, serial, script_id, url, "out of memory");
        return;
    }
    UrlParts parts;
    if (url_split(http_form, strlen(http_form), &parts) != 0 || parts.host_length == 0) {
        refuse(tab, serial, script_id, url, "malformed URL");
        return;
    }
    uint32_t port = secure ? 443 : 80;
    if (parts.port_length > 0) {
        port = 0;
        for (uint32_t index = 0; index < parts.port_length && port < 100000; index++)
            port = port * 10 + (uint32_t)(http_form[parts.port_start + index] - '0');
    }
    if (bad_port(port)) {
        refuse(tab, serial, script_id, url, "the port is blocked");
        return;
    }
    if (!browser->platform.ws_open) {
        refuse(tab, serial, script_id, url, "this platform has no WebSocket client");
        return;
    }
    uint32_t on_page = 0;
    for (uint32_t index = 0; index < browser->socket_count; index++) {
        if (browser->sockets[index].id && browser->sockets[index].tab == tab->id && browser->sockets[index].serial == serial)
            on_page++;
    }
    if (on_page >= WS_PAGE_SOCKET_LIMIT) {
        refuse(tab, serial, script_id, url, "too many WebSockets are open on this page");
        return;
    }
    WebSocketSlot *slot = slot_acquire(browser);
    if (!slot) {
        refuse(tab, serial, script_id, url, "out of memory");
        return;
    }
    char *wire = url_request_form(browser->scratch, url, url_length);
    // Cookies, like a fetch from this page with credentials: the jar decides by the URL and the
    // top-level site.
    char cookies[8192];
    cookies[0] = 0;
    CookieJar *jar = js_process_cookies(browser->js);
    if (jar)
        cookie_header(jar, http_form, page, 0, browser_wall(browser), cookies, sizeof cookies);
    const char *user_agent = tab->user_agent ? tab->user_agent : "";
    size_t capacity = 400 + strlen(origin) + strlen(user_agent) + strlen(browser->accept_language) + strlen(cookies);
    char *lines = arena_push(browser->scratch, capacity);
    if (!wire || !lines) {
        refuse(tab, serial, script_id, url, "out of memory");
        return;
    }
    int written = snprintf(lines, capacity, "Origin: %s\nUser-Agent: %s\nAccept-Language: %s\nPragma: no-cache\nCache-Control: no-cache\n", origin, user_agent,
                           browser->accept_language);
    if (cookies[0] && written > 0)
        written += snprintf(lines + written, capacity - (size_t)written, "Cookie: %s\n", cookies);
    if (written <= 0 || (size_t)written >= capacity) {
        refuse(tab, serial, script_id, url, "malformed request");
        return;
    }
    slot->id = ++browser->next_socket_id;
    slot->tab = tab->id;
    slot->serial = serial;
    slot->script_id = script_id;
    slot->http_url = strdup(http_form);
    PlatformWebSocket socket;
    socket.id = slot->id;
    socket.url = wire;
    socket.protocols = protocols;
    socket.headers = lines;
    socket.headers_length = (size_t)written;
    socket.maximum_message_bytes = WS_MAXIMUM_MESSAGE_BYTES;
    browser->counters.platform_calls++;
    browser->platform.ws_open(browser->platform.context, &socket);
}

// The page the sockets belong to is going away (navigation, reload, tab close): each is closed with
// 1001 "going away" and stops talking to script. The platform still posts each one's closed.
void ws_tab_page_gone(Browser *browser, uint32_t tab)
{
    for (uint32_t index = 0; index < browser->socket_count; index++) {
        WebSocketSlot *slot = &browser->sockets[index];
        if (!slot->id || slot->tab != tab || slot->serial == 0)
            continue;
        slot->serial = 0;
        if (browser->platform.ws_close) {
            browser->counters.platform_calls++;
            browser->platform.ws_close(browser->platform.context, slot->id, 1001, "", 0);
        }
    }
}

void ws_free_all(Browser *browser)
{
    for (uint32_t index = 0; index < browser->socket_count; index++)
        free(browser->sockets[index].http_url);
    free(browser->sockets);
    browser->sockets = NULL;
    browser->socket_count = 0;
    browser->socket_capacity = 0;
}

// Every "set-cookie:" line of the upgrade answer goes to the jar, as a top-level same-site fetch's
// would (the headers arrive lowercased, "name: value\n", from websocket.c or the Windows skin).
static void store_cookies(Browser *browser, BrowserTab *tab, const char *url, const char *headers, size_t length)
{
    CookieJar *jar = js_process_cookies(browser->js);
    if (!jar)
        return;
    const char *page = tab->base_url ? tab->base_url : "";
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > 11 && strncasecmp(headers + start, "set-cookie:", 11) == 0) {
            size_t value = start + 11;
            while (value < end && headers[value] == ' ')
                value++;
            size_t value_end = end;
            if (value_end > value && headers[value_end - 1] == '\r')
                value_end--;
            cookie_store(jar, url, page, headers + value, value_end - value, 0, browser_wall(browser));
        }
        start = end + 1;
    }
}

void ws_handle_event(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length)
{
    (void)length;
    WebSocketEventHead head;
    memcpy(&head, payload, sizeof head);
    const uint8_t *first = payload + sizeof head;
    const uint8_t *second = first + head.first_length;
    WebSocketSlot *slot = slot_of_id(browser, head.id);
    if (!slot)
        return;
    uint32_t serial = slot->serial;
    uint32_t script_id = slot->script_id;
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    int deliver = serial != 0 && tab && tab->js;
    if (deliver && kind == EVENT_WS_OPEN && slot->http_url)
        store_cookies(browser, tab, slot->http_url, (const char *)second, head.second_length);
    if (!deliver) {
        if (kind == EVENT_WS_CLOSED)
            slot_release(slot);
        return;
    }
    // Script runs from here and may open sockets, moving the table: slot is not touched again.
    if (kind == EVENT_WS_OPEN)
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_OPEN, 0, 0, (const char *)first, head.first_length);
    else if (kind == EVENT_WS_MESSAGE)
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_MESSAGE, head.number, 0, (const char *)first, head.first_length);
    else if (kind == EVENT_WS_ERROR)
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_ERROR, 0, 0, NULL, 0);
    else if (kind == EVENT_WS_CLOSED)
        js_tab_ws_event(tab->js, serial, script_id, WS_EVENT_CLOSED, head.number, head.flag, (const char *)first, head.first_length);
    if (kind == EVENT_WS_MESSAGE)
        browser->counters.fetch_bytes += head.first_length;
    tab_after_script(browser, tab);
    if (kind == EVENT_WS_CLOSED) {
        slot = slot_of_id(browser, head.id);
        if (slot)
            slot_release(slot);
    }
}
