// Requests (#67, moved from Page.fetch): the headers a request carries, cookies sent and
// stored on every hop, redirects followed here (the platform does one exchange), the body
// cap, and the blocking wait module imports and synchronous XHR need. See browser_internal.h.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_internal.h"
#include "download.h"
#include "file_io.h"
#include "url.h"

static FetchSlot *slot_of_id(Browser *browser, uint32_t id)
{
    uint32_t index = (id & 0xFFFF);
    if (index == 0 || index > browser->fetch_count)
        return NULL;
    FetchSlot *slot = browser->fetches[index - 1];
    return slot->in_use && slot->platform_id == id ? slot : NULL;
}

static uint32_t slot_index(Browser *browser, FetchSlot *slot)
{
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        if (browser->fetches[index] == slot)
            return index;
    }
    return UINT32_MAX;
}

static FetchSlot *slot_acquire(Browser *browser)
{
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        if (!browser->fetches[index]->in_use)
            return browser->fetches[index];
    }
    if (browser->fetch_count >= browser->fetch_slot_limit)
        return NULL;
    if (browser->fetch_count == browser->fetch_capacity) {
        uint32_t capacity = browser->fetch_capacity ? browser->fetch_capacity * 2 : 32;
        FetchSlot **grown = realloc(browser->fetches, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        browser->fetches = grown;
        browser->fetch_capacity = capacity;
    }
    FetchSlot *slot = calloc(1, sizeof *slot);
    if (!slot)
        return NULL;
    slot->arena = arena_create(4096);
    if (!slot->arena) {
        free(slot);
        return NULL;
    }
    browser->fetches[browser->fetch_count++] = slot;
    return slot;
}

void fetch_release(Browser *browser, FetchSlot *slot)
{
    (void)browser;
    free(slot->head_headers);
    free(slot->gathered);
    Arena *arena = slot->arena;
    uint32_t serial = slot->serial;
    arena_reset(arena);
    memset(slot, 0, sizeof *slot);
    slot->arena = arena;
    slot->serial = serial;
}

void fetch_free_all(Browser *browser)
{
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        arena_destroy(browser->fetches[index]->arena);
        free(browser->fetches[index]);
    }
    free(browser->fetches);
    browser->fetches = NULL;
    browser->fetch_count = 0;
    browser->fetch_capacity = 0;
}

static char *slot_copy(FetchSlot *slot, const char *text, size_t length)
{
    char *copy = arena_push(slot->arena, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
    }
    return copy;
}

// ---- request headers --------------------------------------------------------------------------

typedef struct HeaderList {
    const char *names[48];
    size_t name_lengths[48];
    const char *values[48];
    size_t value_lengths[48];
    uint32_t count;
} HeaderList;

static int same_name(const char *left, size_t left_length, const char *right, size_t right_length)
{
    if (left_length != right_length)
        return 0;
    for (size_t index = 0; index < left_length; index++) {
        char a = left[index];
        char b = right[index];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z')
            b = (char)(b + 32);
        if (a != b)
            return 0;
    }
    return 1;
}

// setRequestProperty's rule: a name set again replaces the earlier value.
static void header_set(HeaderList *list, const char *name, size_t name_length, const char *value, size_t value_length)
{
    for (uint32_t index = 0; index < list->count; index++) {
        if (same_name(list->names[index], list->name_lengths[index], name, name_length)) {
            list->values[index] = value;
            list->value_lengths[index] = value_length;
            return;
        }
    }
    if (list->count >= 48)
        return;
    list->names[list->count] = name;
    list->name_lengths[list->count] = name_length;
    list->values[list->count] = value;
    list->value_lengths[list->count] = value_length;
    list->count++;
}

static void header_set_text(HeaderList *list, const char *name, const char *value)
{
    header_set(list, name, strlen(name), value, strlen(value));
}

static int starts_with_lowercase(const char *name, size_t length, const char *prefix)
{
    size_t prefix_length = strlen(prefix);
    return length >= prefix_length && same_name(name, prefix_length, prefix, prefix_length);
}

// The page's own header lines (fetch()/XHR) minus the ones a page may not set: the browser
// owns those.
static void add_page_headers(HeaderList *list, const char *text, size_t length)
{
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && text[end] != '\n')
            end++;
        size_t colon = start;
        while (colon < end && text[colon] != ':')
            colon++;
        if (colon < end && colon > start) {
            const char *name = text + start;
            size_t name_length = colon - start;
            while (name_length > 0 && (name[name_length - 1] == ' ' || name[name_length - 1] == '\t'))
                name_length--;
            while (name_length > 0 && (name[0] == ' ' || name[0] == '\t')) {
                name++;
                name_length--;
            }
            const char *value = text + colon + 1;
            size_t value_length = end - colon - 1;
            while (value_length > 0 && (value[0] == ' ' || value[0] == '\t')) {
                value++;
                value_length--;
            }
            while (value_length > 0 && (value[value_length - 1] == ' ' || value[value_length - 1] == '\t' || value[value_length - 1] == '\r'))
                value_length--;
            int forbidden = same_name(name, name_length, "host", 4) || same_name(name, name_length, "cookie", 6)
                            || same_name(name, name_length, "content-length", 14) || same_name(name, name_length, "connection", 10)
                            || starts_with_lowercase(name, name_length, "sec-") || starts_with_lowercase(name, name_length, "proxy-")
                            || same_name(name, name_length, "user-agent", 10) || same_name(name, name_length, "referer", 7);
            if (name_length > 0 && !forbidden)
                header_set(list, name, name_length, value, value_length);
        }
        start = end + 1;
    }
}

static const char *destination_name(int destination)
{
    switch (destination) {
    case DESTINATION_DOCUMENT:
        return "document";
    case DESTINATION_STYLE:
        return "style";
    case DESTINATION_SCRIPT:
        return "script";
    case DESTINATION_IMAGE:
        return "image";
    default:
        return "empty";
    }
}

static void post_failure(Browser *browser, uint32_t id, const char *error)
{
    // Through the inbox, so the owner hears it the way it hears any answer: later, never
    // inside the call that started the request.
    browser_post_fetch_complete(browser, id, 0, NULL, 0, NULL, 0, error);
}

// The User-Agent a request goes out with (#86): a navigation's each hop by its own host under
// its load's config generation (a redirect to another site asks again), the load's sheets
// and scripts by the page they are for, everything later by what the shown page was told.
// So the header always agrees with the navigator.userAgent of the page it is for.
static const char *user_agent_for(Browser *browser, const FetchSlot *slot)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab)
        return browser_page_user_agent(browser, browser->config, 0, slot->site ? slot->site : slot->url);
    PageLoad *load = tab->load;
    int load_owned = slot->owner == OWNER_DOCUMENT || slot->owner == OWNER_SHEET || slot->owner == OWNER_SCRIPT;
    if (load_owned && load && load->generation == slot->generation)
        return browser_page_user_agent(browser, load->config, tab->id, slot->owner == OWNER_DOCUMENT ? slot->url : load->final_url);
    return tab->user_agent;
}

// Sends the slot's current hop.
static void send_hop(Browser *browser, FetchSlot *slot)
{
    uint32_t index = slot_index(browser, slot);
    slot->serial = (slot->serial + 1) & 0xFFFF;
    slot->platform_id = (index + 1) | (slot->serial << 16);
    if (url_is_file(slot->url, strlen(slot->url))) {
        // A local file (#190), read here: the platforms only speak http. The rule is by who asked:
        // a navigation (its URL came from the URL bar or the command line; never from a
        // redirect, see follow_redirect), and the subresources a file: page declares in its markup
        // (sheet, script, image, frame), which Chrome also lets a local page load. Never the
        // requests a page's script makes (fetch, XHR, EventSource, workers, module imports,
        // downloads): a saved HTML file would otherwise read ~/.ssh/id_rsa and post it. Chrome
        // gives file: pages an opaque origin for the same reason. A web page gets nothing.
        BrowserTab *tab = browser_find_tab(browser, slot->tab);
        const char *page = tab && tab->load && tab->load->generation == slot->generation ? tab->load->final_url : NULL;
        if (!page && tab)
            page = tab->base_url;
        int markup_owner = slot->owner == OWNER_SHEET || slot->owner == OWNER_SCRIPT || slot->owner == OWNER_IMAGE
                           || slot->owner == OWNER_FRAME_DOCUMENT || slot->owner == OWNER_FRAME_SHEET
                           || slot->owner == OWNER_FRAME_SCRIPT || slot->owner == OWNER_FRAME_IMAGE;
        int allowed = (slot->owner == OWNER_DOCUMENT && slot->hops == 0) || (markup_owner && page && url_is_file(page, strlen(page)));
        char *path = allowed ? url_file_path(slot->arena, slot->url, strlen(slot->url)) : NULL;
        if (!path) {
            post_failure(browser, slot->platform_id, allowed ? "not a readable file URL" : "a web page cannot read local files");
            return;
        }
        // By extension, as a server would: the few types a local page is made of; anything else is
        // shown as text rather than offered as a download.
        static const struct {
            const char *extension;
            const char *type;
        } types[] = {
            {"html", "text/html"}, {"htm", "text/html"}, {"xhtml", "application/xhtml+xml"}, {"css", "text/css"},
            {"js", "text/javascript"}, {"mjs", "text/javascript"}, {"json", "application/json"}, {"svg", "image/svg+xml"},
            {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"},
            {"ico", "image/x-icon"}, {"woff2", "font/woff2"}, {"woff", "font/woff"}, {"ttf", "font/ttf"}, {"wasm", "application/wasm"},
        };
        const char *type = "text/plain; charset=utf-8";
        const char *dot = strrchr(path, '.');
        const char *slash = strrchr(path, '/');
        for (size_t index = 0; dot && (!slash || dot > slash) && index < sizeof types / sizeof types[0]; index++) {
            if (strcasecmp(dot + 1, types[index].extension) == 0)
                type = types[index].type;
        }
        size_t file_length = 0;
        int too_large = 0;
        uint8_t *bytes = file_read_all(path, FETCH_MAXIMUM_BODY_BYTES, &file_length, &too_large);
        if (!bytes) {
            post_failure(browser, slot->platform_id, too_large ? "file too large" : "file not found or not readable");
            return;
        }
        char headers[160];
        int headers_length = snprintf(headers, sizeof headers, "content-type: %s\ncontent-length: %zu\n", type, file_length);
        browser_post_fetch_complete(browser, slot->platform_id, 200, headers, (size_t)headers_length, bytes, file_length, NULL);
        free(bytes);
        return;
    }
    if (!url_is_http(slot->url, strlen(slot->url))) {
        post_failure(browser, slot->platform_id, "not an http(s) URL");
        return;
    }
    HeaderList headers;
    headers.count = 0;
    header_set_text(&headers, "User-Agent", user_agent_for(browser, slot));
    header_set_text(&headers, "Accept", slot->accept ? slot->accept : "*/*");
    header_set_text(&headers, "Accept-Language", browser->accept_language);
    // Chrome's fetch metadata. Some sites refuse a navigation without it (m.facebook.com
    // answers 400). Navigations are "none" (the core does not track which page started
    // them); subresources are judged against their page.
    header_set_text(&headers, "Sec-Fetch-Dest", destination_name(slot->destination));
    if (slot->destination == DESTINATION_DOCUMENT) {
        header_set_text(&headers, "Sec-Fetch-Mode", "navigate");
        header_set_text(&headers, "Sec-Fetch-Site", "none");
        header_set_text(&headers, "Sec-Fetch-User", "?1");
        header_set_text(&headers, "Upgrade-Insecure-Requests", "1");
    } else {
        header_set_text(&headers, "Sec-Fetch-Mode", slot->destination == DESTINATION_EMPTY ? "cors" : "no-cors");
        header_set_text(&headers, "Sec-Fetch-Site", url_fetch_site(slot->url, slot->site));
    }
    if (slot->page_headers)
        add_page_headers(&headers, slot->page_headers, slot->page_headers_length);
    CookieJar *jar = slot->send_cookies ? js_process_cookies(browser->js) : NULL;
    char cookie_buffer[8192];
    char *cookies = NULL;
    if (jar) {
        int flags = slot->unsafe_method ? COOKIE_UNSAFE_METHOD : 0;
        size_t length = cookie_header(jar, slot->url, slot->site, flags, browser_wall(browser), cookie_buffer, sizeof cookie_buffer);
        if (length >= sizeof cookie_buffer) {
            cookies = arena_push(slot->arena, length + 1);
            if (cookies)
                cookie_header(jar, slot->url, slot->site, flags, browser_wall(browser), cookies, length + 1);
        } else if (length > 0) {
            cookies = cookie_buffer;
        }
        if (cookies)
            header_set_text(&headers, "Cookie", cookies);
    }
    const char *method = slot->method ? slot->method : (slot->body ? "POST" : "GET");
    if (slot->body && !slot->method)
        header_set_text(&headers, "Content-Type", "application/x-www-form-urlencoded");
    size_t total = 0;
    for (uint32_t header = 0; header < headers.count; header++)
        total += headers.name_lengths[header] + 2 + headers.value_lengths[header] + 1;
    char *lines = arena_push(browser->scratch, total + 1);
    char *wire = url_request_form(browser->scratch, slot->url, strlen(slot->url));
    if (!lines || !wire) {
        post_failure(browser, slot->platform_id, "out of memory");
        return;
    }
    size_t written = 0;
    for (uint32_t header = 0; header < headers.count; header++) {
        memcpy(lines + written, headers.names[header], headers.name_lengths[header]);
        written += headers.name_lengths[header];
        lines[written++] = ':';
        lines[written++] = ' ';
        memcpy(lines + written, headers.values[header], headers.value_lengths[header]);
        written += headers.value_lengths[header];
        lines[written++] = '\n';
    }
    lines[written] = 0;
    net_sent(browser, slot, method, lines, written);
    PlatformRequest request;
    request.id = slot->platform_id;
    request.method = method;
    request.url = wire;
    request.headers = lines;
    request.headers_length = written;
    request.body = slot->body;
    request.body_length = slot->body ? slot->body_length : 0;
    // A streamed navigation may turn out to be a download of any size: the core cuts a page's
    // HTML at the cap itself (document_stream_event). A navigation keeps the whole-request
    // timeout it always had; script streams and downloads wait longer between pieces.
    int navigation_or_download = slot->owner == OWNER_DOCUMENT || slot->owner == OWNER_DOWNLOAD;
    request.maximum_body_bytes = slot->stream && navigation_or_download ? UINT32_MAX : FETCH_MAXIMUM_BODY_BYTES;
    request.timeout_ms = slot->stream && slot->owner != OWNER_DOCUMENT ? FETCH_STREAM_TIMEOUT_MS : FETCH_TIMEOUT_MS;
    request.stream = slot->stream;
    browser->counters.platform_calls++;
    browser->counters.fetches++;
    browser->platform.fetch_start(browser->platform.context, &request);
}

uint32_t fetch_start(Browser *browser, const FetchSpec *spec)
{
    FetchSlot *slot = slot_acquire(browser);
    if (!slot)
        return 0;
    slot->in_use = 1;
    slot->owner = spec->owner;
    slot->destination = spec->destination;
    slot->send_cookies = spec->send_cookies;
    slot->stream = spec->stream;
    slot->tab = spec->tab;
    slot->generation = spec->generation;
    slot->index = spec->index;
    slot->frame = spec->frame;
    slot->version = spec->version;
    slot->url = slot_copy(slot, spec->url, strlen(spec->url));
    slot->site = spec->site ? slot_copy(slot, spec->site, strlen(spec->site)) : NULL;
    slot->method = spec->method ? slot_copy(slot, spec->method, strlen(spec->method)) : NULL;
    slot->accept = spec->accept ? slot_copy(slot, spec->accept, strlen(spec->accept)) : NULL;
    if (spec->page_headers) {
        slot->page_headers = slot_copy(slot, spec->page_headers, spec->page_headers_length);
        slot->page_headers_length = spec->page_headers_length;
    }
    if (spec->body) {
        slot->body = arena_push(slot->arena, spec->body_length + 1);
        if (slot->body)
            memcpy(slot->body, spec->body, spec->body_length);
        slot->body_length = spec->body_length;
    }
    slot->unsafe_method = spec->body != NULL || (spec->method && strcmp(spec->method, "GET") != 0 && strcmp(spec->method, "HEAD") != 0);
    if (!slot->url) {
        fetch_release(browser, slot);
        return 0;
    }
    slot->started_ms = browser_wall(browser);
    net_begin(browser, slot, spec);
    send_hop(browser, slot);
    return slot_index(browser, slot) + 1;
}

int fetch_owner_mask(int owner)
{
    return 1 << owner;
}

void fetch_orphan(Browser *browser, uint32_t tab, uint32_t generation, int owner_kinds_mask)
{
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        FetchSlot *slot = browser->fetches[index];
        if (!slot->in_use || slot->tab != tab || !(owner_kinds_mask & (1 << slot->owner)))
            continue;
        if (generation != UINT32_MAX && slot->generation != generation)
            continue;
        slot->owner = OWNER_NONE;
        if (browser->platform.fetch_cancel) {
            browser->counters.platform_calls++;
            browser->platform.fetch_cancel(browser->platform.context, slot->platform_id);
        }
    }
}

// ---- answers --------------------------------------------------------------------------------------

// Every "set-cookie:" line of a hop's headers goes to the jar, redirects included: sign-in
// flows set their state on the 302 that sends you on (why redirects are followed here).
static void store_cookies(Browser *browser, FetchSlot *slot, const char *headers, size_t length)
{
    CookieJar *jar = slot->send_cookies ? js_process_cookies(browser->js) : NULL;
    if (!jar)
        return;
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > 11 && same_name(headers + start, 11, "set-cookie:", 11)) {
            size_t value = start + 11;
            while (value < end && headers[value] == ' ')
                value++;
            size_t value_end = end;
            if (value_end > value && headers[value_end - 1] == '\r')
                value_end--;
            cookie_store(jar, slot->url, slot->site, headers + value, value_end - value, 0, browser_wall(browser));
        }
        start = end + 1;
    }
}

// The value of the first header named name (case-insensitive), or NULL.
static const char *header_value(const char *headers, size_t length, const char *name, size_t *value_length)
{
    size_t name_length = strlen(name);
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > name_length && headers[start + name_length] == ':' && same_name(headers + start, name_length, name, name_length)) {
            size_t value = start + name_length + 1;
            while (value < end && (headers[value] == ' ' || headers[value] == '\t'))
                value++;
            size_t value_end = end;
            while (value_end > value && (headers[value_end - 1] == '\r' || headers[value_end - 1] == ' '))
                value_end--;
            *value_length = value_end - value;
            return headers + value;
        }
        start = end + 1;
    }
    return NULL;
}

const char *fetch_header_value(const char *headers, size_t length, const char *name, size_t *value_length)
{
    return header_value(headers, length, name, value_length);
}

static void deliver(Browser *browser, FetchSlot *slot, const FetchAnswer *answer)
{
    switch (slot->owner) {
    case OWNER_DOCUMENT:
    case OWNER_SHEET:
    case OWNER_SCRIPT:
    case OWNER_FRAME_DOCUMENT:
    case OWNER_FRAME_SHEET:
    case OWNER_FRAME_SCRIPT:
        load_answer(browser, slot, answer);
        break;
    case OWNER_IMAGE:
        tab_image_answer(browser, slot, answer);
        break;
    case OWNER_FRAME_IMAGE:
        tab_frame_image_answer(browser, slot, answer);
        break;
    case OWNER_NET:
    case OWNER_STREAM:
        tab_net_answer(browser, slot, answer);
        break;
    case OWNER_BLOCKING:
        slot->done = 1;
        slot->result_status = answer->status;
        slot->result_url = slot_copy(slot, answer->final_url, strlen(answer->final_url));
        if (answer->headers)
            slot->result_headers = slot_copy(slot, answer->headers, answer->headers_length);
        slot->result_headers_length = answer->headers ? answer->headers_length : 0;
        if (answer->body) {
            slot->result_body = (uint8_t *)slot_copy(slot, (const char *)answer->body, answer->body_length);
            slot->result_body_length = answer->body_length;
        }
        if (answer->error)
            slot->result_error = slot_copy(slot, answer->error, strlen(answer->error));
        return;  // the waiter releases it
    default:
        break;
    }
    fetch_release(browser, slot);
}

// Lowercase header names, Set-Cookie left out: what a page's fetch()/XHR may read.
static char *page_visible_headers(Browser *browser, const char *headers, size_t length, size_t *output_length)
{
    char *output = arena_push(browser->scratch, length + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        int cookie = end - start >= 11 && same_name(headers + start, 11, "set-cookie:", 11);
        if (!cookie && end > start) {
            size_t colon = start;
            while (colon < end && headers[colon] != ':')
                colon++;
            for (size_t at = start; at < end; at++) {
                char character = headers[at];
                if (at < colon && character >= 'A' && character <= 'Z')
                    character = (char)(character + 32);
                if (character != '\r')
                    output[written++] = character;
            }
            output[written++] = '\n';
        }
        start = end + 1;
    }
    output[written] = 0;
    *output_length = written;
    return output;
}

// A hop's answer: cookies, then a redirect (a new hop from the same slot) or the end.
// Returns 1 when the slot moved on to another hop.
static int follow_redirect(Browser *browser, FetchSlot *slot, int status, const char *headers, size_t headers_length)
{
    if (status < 300 || status >= 400)
        return 0;
    size_t location_length = 0;
    const char *location = header_value(headers, headers_length, "location", &location_length);
    if (!location)
        return 0;
    if (slot->hops >= FETCH_MAXIMUM_REDIRECTS) {
        FetchAnswer failure;
        memset(&failure, 0, sizeof failure);
        failure.final_url = slot->url;
        failure.error = "IOException: more than 10 redirects";
        failure.started_ms = slot->started_ms;
        net_end(browser, slot, 0, failure.error, 0);
        deliver(browser, slot, &failure);
        return 1;
    }
    char *next = url_resolve(slot->arena, slot->url, location, location_length);
    if (!next) {
        FetchAnswer failure;
        memset(&failure, 0, sizeof failure);
        failure.final_url = slot->url;
        failure.error = "IOException: redirect to a URL that is not http(s)";
        failure.started_ms = slot->started_ms;
        net_end(browser, slot, 0, failure.error, 0);
        deliver(browser, slot, &failure);
        return 1;
    }
    // A server may not send the browser to the disk (Chrome refuses it too); url_resolve is not
    // trusted to have said so, since it does resolve absolute URLs of any scheme it knows.
    if (url_is_file(next, strlen(next))) {
        FetchAnswer failure;
        memset(&failure, 0, sizeof failure);
        failure.final_url = slot->url;
        failure.error = "IOException: redirect to a local file";
        failure.started_ms = slot->started_ms;
        net_end(browser, slot, 0, failure.error, 0);
        deliver(browser, slot, &failure);
        return 1;
    }
    // 301/302/303 turn a POST into a GET (what browsers do); 307/308 repeat it.
    if (status != 307 && status != 308) {
        slot->body = NULL;
        slot->body_length = 0;
        slot->unsafe_method = 0;
        if (slot->method && strcmp(slot->method, "HEAD") != 0)
            slot->method = NULL;
    }
    slot->url = next;
    slot->hops++;
    send_hop(browser, slot);
    return 1;
}

// The platform stops sending: its answer to this id is dropped by number when it comes.
static void stop_slot(Browser *browser, FetchSlot *slot)
{
    slot->owner = OWNER_NONE;
    if (browser->platform.fetch_cancel) {
        browser->counters.platform_calls++;
        browser->platform.fetch_cancel(browser->platform.context, slot->platform_id);
    }
}

// A navigation's answer turned out to be a download: the slot becomes the download's, the tab's
// load stops (the page on screen stays). Returns the download id (0: it could not start; the
// slot is stopped then).
static uint32_t become_download(Browser *browser, FetchSlot *slot, const char *headers, size_t headers_length)
{
    int was_navigation = slot->owner == OWNER_DOCUMENT;
    uint32_t id = download_begin(browser, slot->tab, slot->url, headers, headers_length, slot->suggested_name);
    slot->owner = OWNER_DOWNLOAD;  // before load_stop: it cancels the tab's document requests
    slot->index = id;
    if (was_navigation) {
        BrowserTab *tab = browser_find_tab(browser, slot->tab);
        if (tab && tab->load && tab->load->generation == slot->generation)
            load_stop(browser, tab);
    }
    return id;
}

// #134: navigations stream so that a download can go to a file as it arrives (a page's HTML is
// gathered here and delivered whole at the end, as before), and <a download> fetches stream
// straight to one. Returns 1 when the event was taken here.
static int document_stream_event(Browser *browser, FetchSlot *slot, uint32_t kind, int status, const char *headers, size_t headers_length,
                                 const uint8_t *body, size_t body_length, const char *error)
{
    if (kind == EVENT_FETCH_COMPLETE) {
        // Answered whole (fixture networks, failures before any head).
        if (slot->owner == OWNER_DOCUMENT && (error || !download_reason(status, headers, headers_length)))
            return 0;  // a page or its error: delivered as it always was
        if (error) {
            if (slot->index)
                download_finish(browser, slot->index, error);
            else
                download_refused(browser, slot->tab, slot->url, slot->suggested_name, error);
            fetch_release(browser, slot);
            return 1;
        }
        uint32_t id = slot->index ? slot->index : become_download(browser, slot, headers, headers_length);
        if (id && (status < 200 || status >= 300)) {
            char reason[32];
            snprintf(reason, sizeof reason, "HTTP %d", status);
            download_finish(browser, id, reason);
        } else if (id) {
            download_data(browser, id, body, body_length);
            download_finish(browser, id, NULL);
        }
        fetch_release(browser, slot);
        return 1;
    }
    if (kind == EVENT_FETCH_HEAD) {
        if (slot->owner == OWNER_DOWNLOAD || download_reason(status, headers, headers_length)) {
            uint32_t id = become_download(browser, slot, headers, headers_length);
            if (id && (status < 200 || status >= 300)) {
                char reason[32];
                snprintf(reason, sizeof reason, "HTTP %d", status);
                download_finish(browser, id, reason);
                id = 0;
            }
            if (!id)
                stop_slot(browser, slot);
            return 1;
        }
        slot->result_status = status;
        free(slot->head_headers);
        slot->head_headers = malloc(headers_length + 1);
        if (slot->head_headers) {
            memcpy(slot->head_headers, headers, headers_length);
            slot->head_headers[headers_length] = 0;
            slot->head_headers_length = headers_length;
        }
        return 1;
    }
    if (kind == EVENT_FETCH_BODY) {
        if (slot->owner == OWNER_DOWNLOAD) {
            download_data(browser, slot->index, body, body_length);
            BrowserDownload *entry = download_find(browser, slot->index);
            if (!entry || entry->state != DOWNLOAD_ACTIVE)
                stop_slot(browser, slot);
            return 1;
        }
        size_t room = FETCH_MAXIMUM_BODY_BYTES - slot->gathered_length;
        size_t take = body_length < room ? body_length : room;
        if (slot->gathered_length + take > slot->gathered_capacity) {
            size_t capacity = slot->gathered_capacity ? slot->gathered_capacity : 65536;
            while (capacity < slot->gathered_length + take)
                capacity *= 2;
            uint8_t *grown = realloc(slot->gathered, capacity);
            if (!grown) {
                take = 0;
                slot->cut = 1;
            } else {
                slot->gathered = grown;
                slot->gathered_capacity = capacity;
            }
        }
        if (take)
            memcpy(slot->gathered + slot->gathered_length, body, take);
        slot->gathered_length += take;
        if (take < body_length)
            slot->cut = 1;
        if (!slot->cut)
            return 1;
        // Past the cap (or out of memory): the page gets what came, as a whole answer would
        // have been cut by the platform before; the rest is not waited for.
        kind = EVENT_FETCH_END;
        error = NULL;
    }
    if (kind == EVENT_FETCH_END) {
        if (slot->owner == OWNER_DOWNLOAD) {
            if (slot->index)
                download_finish(browser, slot->index, error);
            else
                download_refused(browser, slot->tab, slot->url, slot->suggested_name, error ? error : "no answer");
            fetch_release(browser, slot);
            return 1;
        }
        FetchAnswer answer;
        memset(&answer, 0, sizeof answer);
        answer.status = error ? 0 : slot->result_status;
        answer.final_url = slot->url;
        answer.error = error;
        answer.started_ms = slot->started_ms;
        answer.response_ms = slot->response_ms;
        answer.ended_ms = browser_wall(browser);
        if (!error) {
            answer.headers = slot->head_headers ? slot->head_headers : "";
            answer.headers_length = slot->head_headers ? slot->head_headers_length : 0;
            answer.body = slot->gathered;
            answer.body_length = slot->gathered_length;
        }
        int cut = slot->cut;
        uint32_t platform_id = slot->platform_id;
        deliver(browser, slot, &answer);  // releases the slot
        if (cut && browser->platform.fetch_cancel) {
            // The platform's answer for the cut request comes later and is dropped by number.
            browser->counters.platform_calls++;
            browser->platform.fetch_cancel(browser->platform.context, platform_id);
        }
        return 1;
    }
    return 0;
}

void fetch_handle_event(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length)
{
    (void)length;
    FetchCompleteHead head;
    memcpy(&head, payload, sizeof head);
    uint32_t id = head.id;
    int32_t status = head.status;
    uint32_t headers_length = head.headers_length;
    uint32_t body_length = head.body_length;
    uint32_t error_length = head.error_length;
    const char *headers = (const char *)payload + sizeof head;
    const uint8_t *body = payload + sizeof head + headers_length;
    const char *error = NULL;
    if (error_length != UINT32_MAX) {
        char *copy = arena_push(browser->scratch, error_length + 1);
        if (copy) {
            memcpy(copy, payload + sizeof head + headers_length + body_length, error_length);
            copy[error_length] = 0;
        }
        error = copy ? copy : "error";
    }
    FetchSlot *slot = slot_of_id(browser, id);
    if (!slot)
        return;
    if (kind == EVENT_FETCH_COMPLETE || kind == EVENT_FETCH_BODY)
        browser->counters.fetch_bytes += body_length;
    if (slot->owner == OWNER_NONE) {
        // Its owner died; a stream's earlier pieces may still come, but the slot is gone.
        if (kind == EVENT_FETCH_COMPLETE || kind == EVENT_FETCH_END) {
            browser->counters.fetch_cancelled++;
            net_end(browser, slot, 1, NULL, 0);
            fetch_release(browser, slot);
        }
        return;
    }
    if (kind == EVENT_FETCH_COMPLETE || kind == EVENT_FETCH_HEAD) {
        if (!error) {
            store_cookies(browser, slot, headers, headers_length);
            if (slot->response_ms == 0)
                slot->response_ms = browser_wall(browser);
            net_head(browser, slot, status, headers, headers_length, head.posted_ms);
            if (follow_redirect(browser, slot, status, headers, headers_length))
                return;
        }
    }
    // #112: the network log hears every piece and the end before the owner does (an owner may
    // release the slot).
    if ((kind == EVENT_FETCH_COMPLETE || kind == EVENT_FETCH_BODY) && body_length > 0)
        net_body(browser, slot, body, body_length);
    if (kind == EVENT_FETCH_COMPLETE || kind == EVENT_FETCH_END || error)
        net_end(browser, slot, 0, error, head.posted_ms);
    if ((slot->owner == OWNER_DOCUMENT || slot->owner == OWNER_DOWNLOAD) &&
        document_stream_event(browser, slot, kind, status, headers, headers_length, body, body_length, error))
        return;
    if (kind == EVENT_FETCH_COMPLETE && slot->owner == OWNER_STREAM && !error) {
        // A streamed request answered whole (fixture networks, a platform that read it all):
        // the owner hears head, body and end all the same, so fetch() has one path.
        size_t visible_length = 0;
        char *visible = page_visible_headers(browser, headers, headers_length, &visible_length);
        slot->result_status = status;
        tab_stream_piece(browser, slot, status, visible ? visible : "", visible ? visible_length : 0, NULL, 0);
        if (body_length > 0 && slot->owner == OWNER_STREAM)
            tab_stream_piece(browser, slot, status, NULL, 0, body, body_length);
    }
    if (kind == EVENT_FETCH_HEAD || kind == EVENT_FETCH_BODY) {
        if (slot->owner == OWNER_STREAM) {
            size_t visible_length = 0;
            char *visible = kind == EVENT_FETCH_HEAD ? page_visible_headers(browser, headers, headers_length, &visible_length) : NULL;
            if (kind == EVENT_FETCH_HEAD)
                slot->result_status = status;
            tab_stream_piece(browser, slot, slot->result_status, visible, visible_length, kind == EVENT_FETCH_BODY ? body : NULL,
                             kind == EVENT_FETCH_BODY ? body_length : 0);
        }
        return;
    }
    FetchAnswer answer;
    memset(&answer, 0, sizeof answer);
    answer.status = error ? 0 : (kind == EVENT_FETCH_END ? slot->result_status : status);
    answer.final_url = slot->url;
    answer.error = error;
    answer.started_ms = slot->started_ms;
    answer.response_ms = slot->response_ms;
    answer.ended_ms = browser_wall(browser);
    if (kind == EVENT_FETCH_COMPLETE && !error) {
        // Owners of script requests read the page-visible header form.
        if (slot->owner == OWNER_NET || slot->owner == OWNER_BLOCKING) {
            answer.headers = page_visible_headers(browser, headers, headers_length, &answer.headers_length);
        } else {
            answer.headers = headers;
            answer.headers_length = headers_length;
        }
        answer.body = body;
        answer.body_length = body_length;
    }
    deliver(browser, slot, &answer);
}

// ---- blocking waits --------------------------------------------------------------------------------

static int handle_blocking(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length, void *opaque)
{
    (void)opaque;
    if (kind != EVENT_FETCH_COMPLETE && kind != EVENT_FETCH_HEAD && kind != EVENT_FETCH_BODY && kind != EVENT_FETCH_END)
        return 0;
    FetchCompleteHead head;
    memcpy(&head, payload, sizeof head);
    FetchSlot *slot = slot_of_id(browser, head.id);
    if (!slot || slot->owner != OWNER_BLOCKING)
        return 0;
    fetch_handle_event(browser, kind, payload, length);
    return 1;
}

int fetch_blocking(Browser *browser, const FetchSpec *spec, FetchSlot **result)
{
    *result = NULL;
    uint32_t number = fetch_start(browser, spec);
    if (number == 0)
        return -1;
    FetchSlot *slot = browser->fetches[number - 1];
    // A hard ceiling on top of the platform's timeouts: a platform that never answers must
    // not wedge the core thread for good.
    int64_t deadline = browser_now(browser) + 4 * (int64_t)FETCH_TIMEOUT_MS;
    browser->blocking_depth++;
    while (!slot->done) {
        int64_t left = deadline - browser_now(browser);
        if (left <= 0)
            break;
        inbox_wait_nested(browser, left < 1000 ? left : 1000, handle_blocking, NULL);
    }
    browser->blocking_depth--;
    if (!slot->done) {
        slot->owner = OWNER_NONE;
        if (browser->platform.fetch_cancel) {
            browser->counters.platform_calls++;
            browser->platform.fetch_cancel(browser->platform.context, slot->platform_id);
        }
        return -1;
    }
    *result = slot;
    return 0;
}
