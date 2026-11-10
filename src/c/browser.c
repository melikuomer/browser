// The browser core's process lifetime: creation, the inbox, the run loop, input events, the
// chrome, the session file and the error-export navigation list. See browser.h and
// browser_internal.h; the design is NOTES.md "#67".
#include "browser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "browser_internal.h"
#include "error_log.h"
#include "os.h"
#include "session.h"
#include "style.h"
#include "url.h"

#define COOKIE_FILE_NAME "cookies.bin"

const char *const browser_prelude_modules[BROWSER_PRELUDE_MODULE_COUNT] = {
    "url", "observers", "net", "intl", "messaging", "canvas", "traversal", "eventtarget", "stylesheets", "customelements", "blob", "selection", "forms", "streams", "worker", "workerscope",
    "media", "webcrypto", "webapis",
};

// ---- clocks ------------------------------------------------------------------------------------

static int64_t system_monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int64_t browser_now(Browser *browser)
{
    return browser->platform.monotonic_ms ? browser->platform.monotonic_ms(browser->platform.context) : system_monotonic_ms();
}

int64_t browser_wall(Browser *browser)
{
    return browser->platform.wall_ms ? browser->platform.wall_ms(browser->platform.context) : js_wall_clock_ms();
}

// ---- inbox ---------------------------------------------------------------------------------------

static int buffer_reserve(ByteBuffer *buffer, size_t more)
{
    if (buffer->length + more <= buffer->capacity)
        return 0;
    size_t capacity = buffer->capacity ? buffer->capacity : 64 * 1024;
    while (capacity < buffer->length + more)
        capacity *= 2;
    uint8_t *grown = realloc(buffer->bytes, capacity);
    if (!grown)
        return -1;
    buffer->bytes = grown;
    buffer->capacity = capacity;
    return 0;
}

static size_t padded(size_t length)
{
    return (length + 7) & ~(size_t)7;
}

// Appends one record (header, head, up to three tail parts) to buffer. The caller holds
// whatever lock the buffer needs.
static int buffer_append_record(ByteBuffer *buffer, uint32_t kind, const void *head, size_t head_length, const void *const *parts,
                                const size_t *part_lengths, int part_count)
{
    size_t payload = head_length;
    for (int part = 0; part < part_count; part++)
        payload += part_lengths[part];
    if (payload > UINT32_MAX - 16)
        return -1;
    size_t total = sizeof(EventHeader) + padded(payload);
    if (buffer_reserve(buffer, total) != 0)
        return -1;
    uint8_t *at = buffer->bytes + buffer->length;
    EventHeader header = {kind, (uint32_t)payload};
    memcpy(at, &header, sizeof header);
    at += sizeof header;
    if (head_length)
        memcpy(at, head, head_length);
    at += head_length;
    for (int part = 0; part < part_count; part++) {
        if (part_lengths[part])
            memcpy(at, parts[part], part_lengths[part]);
        at += part_lengths[part];
    }
    buffer->length += total;
    return 0;
}

static int post(Browser *browser, uint32_t kind, const void *head, size_t head_length, const void *const *parts, const size_t *part_lengths,
                int part_count)
{
    Inbox *inbox = &browser->inbox;
    pthread_mutex_lock(&inbox->lock);
    int was_empty = inbox->back.length == 0;
    int status = buffer_append_record(&inbox->back, kind, head, head_length, parts, part_lengths, part_count);
    browser->counters.posts++;
    pthread_cond_signal(&inbox->posted);
    pthread_mutex_unlock(&inbox->lock);
    return status == 0 && was_empty;
}

static int post_simple(Browser *browser, uint32_t kind, const void *head, size_t head_length)
{
    return post(browser, kind, head, head_length, NULL, NULL, 0);
}

// From the core's own threads (decode worker): post, then make sure the core runs.
void inbox_post_internal(Browser *browser, uint32_t kind, const void *head, size_t head_length, const void *tail, size_t tail_length)
{
    const void *parts[1] = {tail};
    size_t lengths[1] = {tail_length};
    post(browser, kind, head, head_length, parts, lengths, tail ? 1 : 0);
    if (browser->platform.wake)
        browser->platform.wake(browser->platform.context);
}

// ---- posts -----------------------------------------------------------------------------------------

int browser_post_fetch_complete(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length, const uint8_t *body,
                                size_t body_length, const char *error)
{
    size_t error_length = error ? strlen(error) : 0;
    if (!headers)
        headers_length = 0;
    if (!body)
        body_length = 0;
    FetchCompleteHead head = {browser_now(browser), id, status, (uint32_t)headers_length, (uint32_t)body_length, error ? (uint32_t)error_length : UINT32_MAX};
    const void *parts[3] = {headers, body, error};
    size_t lengths[3] = {headers_length, body_length, error_length};
    return post(browser, EVENT_FETCH_COMPLETE, &head, sizeof head, parts, lengths, 3);
}

int browser_post_fetch_head(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length)
{
    FetchCompleteHead head = {browser_now(browser), id, status, headers ? (uint32_t)headers_length : 0, 0, UINT32_MAX};
    const void *parts[1] = {headers};
    size_t lengths[1] = {headers ? headers_length : 0};
    return post(browser, EVENT_FETCH_HEAD, &head, sizeof head, parts, lengths, 1);
}

int browser_post_fetch_body(Browser *browser, uint32_t id, const uint8_t *bytes, size_t length)
{
    FetchCompleteHead head = {browser_now(browser), id, 0, 0, (uint32_t)length, UINT32_MAX};
    const void *parts[1] = {bytes};
    size_t lengths[1] = {length};
    return post(browser, EVENT_FETCH_BODY, &head, sizeof head, parts, lengths, 1);
}

int browser_post_fetch_end(Browser *browser, uint32_t id, const char *error)
{
    size_t error_length = error ? strlen(error) : 0;
    FetchCompleteHead head = {browser_now(browser), id, 0, 0, 0, error ? (uint32_t)error_length : UINT32_MAX};
    const void *parts[1] = {error};
    size_t lengths[1] = {error_length};
    return post(browser, EVENT_FETCH_END, &head, sizeof head, parts, lengths, 1);
}

int browser_post_ws_open(Browser *browser, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length)
{
    WebSocketEventHead head = {id, 0, 0, (uint32_t)(protocol ? protocol_length : 0), (uint32_t)(headers ? headers_length : 0)};
    const void *parts[2] = {protocol, headers};
    size_t lengths[2] = {head.first_length, head.second_length};
    return post(browser, EVENT_WS_OPEN, &head, sizeof head, parts, lengths, 2);
}

int browser_post_ws_message(Browser *browser, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    WebSocketEventHead head = {id, binary != 0, 0, (uint32_t)length, 0};
    const void *parts[1] = {bytes};
    size_t lengths[1] = {length};
    return post(browser, EVENT_WS_MESSAGE, &head, sizeof head, parts, lengths, 1);
}

int browser_post_ws_error(Browser *browser, uint32_t id)
{
    WebSocketEventHead head = {id, 0, 0, 0, 0};
    return post(browser, EVENT_WS_ERROR, &head, sizeof head, NULL, NULL, 0);
}

int browser_post_ws_closed(Browser *browser, uint32_t id, int code, const char *reason, size_t reason_length, int clean)
{
    WebSocketEventHead head = {id, code, clean != 0, (uint32_t)(reason ? reason_length : 0), 0};
    const void *parts[1] = {reason};
    size_t lengths[1] = {head.first_length};
    return post(browser, EVENT_WS_CLOSED, &head, sizeof head, parts, lengths, 1);
}

int browser_post_frame(Browser *browser, double time_ms)
{
    return post_simple(browser, EVENT_FRAME, &time_ms, sizeof time_ms);
}

typedef struct ViewportEvent {
    float width;
    float height;
    float scroll_x;
    float scroll_y;
    float density;
} ViewportEvent;

int browser_post_viewport(Browser *browser, float width, float height, float scroll_x, float scroll_y, float density)
{
    ViewportEvent event = {width, height, scroll_x, scroll_y, density};
    return post_simple(browser, EVENT_VIEWPORT, &event, sizeof event);
}

int browser_post_panel_area(Browser *browser, float width, float height, int console_shown)
{
    float area[3] = {width, height, (float)(console_shown & (PANEL_AREA_CONSOLE | PANEL_AREA_NO_TABS))};
    return post_simple(browser, EVENT_PANEL_AREA, area, sizeof area);
}

int browser_post_panel_input(Browser *browser, uint32_t panel, int kind, float x, float y, int32_t delta)
{
    PanelInput input = {panel, (uint32_t)kind, x, y, delta};
    return post_simple(browser, EVENT_PANEL_INPUT, &input, sizeof input);
}

typedef struct TapEvent {
    float x;
    float y;
    uint32_t href_length;  // UINT32_MAX: none
} TapEvent;

int browser_post_tap(Browser *browser, float x, float y, const char *nearby_href)
{
    size_t length = nearby_href ? strlen(nearby_href) : 0;
    TapEvent event = {x, y, nearby_href ? (uint32_t)length : UINT32_MAX};
    const void *parts[1] = {nearby_href};
    size_t lengths[1] = {length};
    return post(browser, EVENT_TAP, &event, sizeof event, parts, lengths, 1);
}

static int post_text(Browser *browser, uint32_t kind, const char *text, size_t length)
{
    uint32_t size = (uint32_t)length;
    const void *parts[1] = {text};
    size_t lengths[1] = {length};
    return post(browser, kind, &size, sizeof size, parts, lengths, 1);
}

int browser_post_navigate(Browser *browser, const char *url, size_t length)
{
    return post_text(browser, EVENT_NAVIGATE, url, length);
}

int browser_post_command(Browser *browser, const char *name, const char *argument, size_t argument_length)
{
    CommandEvent event = {(uint32_t)strlen(name), (uint32_t)argument_length};
    const void *parts[2] = {name, argument ? argument : ""};
    size_t lengths[2] = {event.name_length, argument ? argument_length : 0};
    event.argument_length = (uint32_t)lengths[1];
    return post(browser, EVENT_COMMAND, &event, sizeof event, parts, lengths, 2);
}

typedef struct EditEvent {
    int32_t caret;
    int32_t composition_start;
    int32_t composition_end;
    uint32_t units;
} EditEvent;

int browser_post_edit(Browser *browser, const uint16_t *text, size_t units, int32_t caret, int32_t composition_start, int32_t composition_end)
{
    EditEvent event = {caret, composition_start, composition_end, (uint32_t)units};
    const void *parts[1] = {text};
    size_t lengths[1] = {units * 2};
    return post(browser, EVENT_EDIT, &event, sizeof event, parts, lengths, 1);
}

int browser_post_enter(Browser *browser)
{
    return post_simple(browser, EVENT_ENTER, NULL, 0);
}

int browser_post_blur(Browser *browser)
{
    return post_simple(browser, EVENT_BLUR, NULL, 0);
}

int browser_post_choose_option(Browser *browser, uint32_t select, int32_t index)
{
    int32_t event[2] = {(int32_t)select, index};
    return post_simple(browser, EVENT_CHOOSE_OPTION, event, sizeof event);
}

int browser_post_console_line(Browser *browser, const char *text, size_t length)
{
    return post_text(browser, EVENT_CONSOLE_LINE, text, length);
}

int browser_post_console_open(Browser *browser, int open)
{
    int32_t value = open;
    return post_simple(browser, EVENT_CONSOLE_OPEN, &value, sizeof value);
}

int browser_post_pause(Browser *browser)
{
    return post_simple(browser, EVENT_PAUSE, NULL, 0);
}

// ---- small shared pieces ------------------------------------------------------------------------

BrowserTab *browser_find_tab(Browser *browser, uint32_t id)
{
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        if (browser->tabs[index]->id == id)
            return browser->tabs[index];
    }
    return NULL;
}

BrowserTab *browser_active(Browser *browser)
{
    return browser->tab_count ? browser->tabs[browser->active] : NULL;
}

void browser_request_frame(Browser *browser)
{
    if (browser->frame_requested)
        return;
    browser->frame_requested = 1;
    if (browser->platform.request_frame) {
        browser->counters.platform_calls++;
        browser->platform.request_frame(browser->platform.context);
    }
}

void browser_mark_chrome(Browser *browser)
{
    browser->chrome_dirty = 1;
    // Whatever changed the chrome (a tab switched, opened or closed, a load began or ended) can
    // change what a panel watching "the active tab" shows: refresh at the next run, not 250 ms on.
    browser->panels_dirty = 1;
}

void browser_mark_session(Browser *browser)
{
    browser->session_dirty = 1;
    browser->chrome_dirty = 1;
}

// The width the page is laid out at: the view's, or the page's <meta name=viewport> width
// when that is wider (the skin zooms out to fit it; no pinch zoom gets out of it).
float browser_layout_width(Browser *browser, BrowserTab *tab)
{
    float view = browser->view_width > 0 ? browser->view_width : 412;
    return tab && tab->page_width > view ? tab->page_width : view;
}

float browser_layout_height(Browser *browser, BrowserTab *tab)
{
    float view = browser->view_width > 0 ? browser->view_width : 412;
    float height = browser->view_height > 0 ? browser->view_height : 780;
    return height * browser_layout_width(browser, tab) / view;
}

void browser_record_navigation(Browser *browser, const char *url)
{
    time_t now = (time_t)(browser_wall(browser) / 1000);
    struct tm local;
    os_local_time(now, &local);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &local);
    // A custom engine's search URL may carry its token: the log never sees it.
    const char *shown = url_redact_custom_search(url, browser->search_template);
    snprintf(browser->recent[browser->recent_next], sizeof browser->recent[0], "%s %s", stamp, shown ? shown : "");
    browser->recent_next = (browser->recent_next + 1) % RECENT_NAVIGATIONS;
    if (browser->recent_count < RECENT_NAVIGATIONS)
        browser->recent_count++;
}

size_t browser_recent_navigations(Browser *browser, char *output, size_t capacity)
{
    size_t written = 0;
    uint32_t first = (browser->recent_next + RECENT_NAVIGATIONS - browser->recent_count) % RECENT_NAVIGATIONS;
    for (uint32_t index = 0; index < browser->recent_count; index++) {
        const char *line = browser->recent[(first + index) % RECENT_NAVIGATIONS];
        int count = snprintf(output + written, capacity > written ? capacity - written : 0, "%s\n", line);
        if (count < 0 || written + (size_t)count >= capacity)
            break;
        written += (size_t)count;
    }
    return written;
}

// ---- present and chrome ---------------------------------------------------------------------------

// Script may have changed the title; the URL bar and the tab's label show it once the load is
// over. Runs where a tab is laid out, and at the frame for background tabs whose page changed
// (they are laid out only when shown, and their label must not wait for that).
static void sync_title(Browser *browser, BrowserTab *tab, Document *document)
{
    tab->title_stale = 0;
    size_t title_length = 0;
    char *title = document_title(document, &title_length);
    const char *current = tab->title ? tab->title : "";
    if (!tab->loading && (strlen(current) != title_length || (title_length && memcmp(current, title, title_length) != 0))) {
        tab_set_text(tab, &tab->title, title ? title : "", title_length);
        HistoryEntry *entry = tab_current(tab);
        if (entry)
            tab_set_text(tab, &entry->title, title ? title : "", title_length);
        browser_mark_session(browser);
    }
    if (title)
        document_release(document, title);
}

void browser_present(Browser *browser, BrowserTab *tab, int32_t scroll_y)
{
    if (!tab || !tab->js)
        return;
    Document *document = js_tab_document(tab->js);
    if (!document)
        return;
    float width = browser_layout_width(browser, tab);
    js_tab_take_dirty(tab->js);
    js_tab_set_layout(tab->js, &browser->metrics, width);
    size_t length = 0;
    char *list = layout_document(document, &browser->metrics, width, browser->frame, &length);
    tab->display_width = width;
    tab->relayout_pending = 0;
    if (tab->pending_scroll_y != PLATFORM_KEEP_SCROLL && scroll_y == PLATFORM_KEEP_SCROLL) {
        scroll_y = tab->pending_scroll_y;
    }
    tab->pending_scroll_y = PLATFORM_KEEP_SCROLL;
    int32_t scroll_x = PLATFORM_KEEP_SCROLL;
    if (tab->has_scroll_request && scroll_y == PLATFORM_KEEP_SCROLL) {
        scroll_y = (int32_t)tab->scroll_request_y;
        scroll_x = (int32_t)tab->scroll_request_x;
    }
    tab->has_scroll_request = 0;
    if (list && tab == browser_active(browser) && browser->platform.present) {
        PlatformFrame frame = {tab->id, list, length, width, tab->page_width, scroll_y, scroll_x};
        browser->counters.platform_calls++;
        browser->counters.presents++;
        browser->platform.present(browser->platform.context, &frame);
    } else if (tab != browser_active(browser) && scroll_y != PLATFORM_KEEP_SCROLL && tab_current(tab)) {
        // A background tab keeps where it should open.
        tab_current(tab)->scroll_y = scroll_y;
    }
    arena_reset(browser->frame);
    tab_pump_images(browser, tab, width);
    sync_title(browser, tab, document);
}

// The label the tab strip shows: Tab.label() of the m18 shell, cut at 18 characters.
static const char *tab_label(BrowserTab *tab, char *buffer, size_t capacity)
{
    if (tab->loading) {
        snprintf(buffer, capacity, "Loading\xE2\x80\xA6");
        return buffer;
    }
    HistoryEntry *entry = tab_current(tab);
    const char *name = tab->title && tab->title[0] ? tab->title : NULL;
    if (!name && entry && entry->url && entry->url[0]) {
        name = entry->url;
        if (strncmp(name, "https://", 8) == 0)
            name += 8;
        else if (strncmp(name, "http://", 7) == 0)
            name += 7;
    }
    if (!name)
        name = "New tab";
    size_t characters = 0;
    size_t bytes = 0;
    size_t cut = 0;
    while (name[bytes]) {
        if (((unsigned char)name[bytes] & 0xC0) != 0x80) {
            characters++;
            if (characters == 18)
                cut = bytes;
        }
        bytes++;
    }
    if (characters > 18 && cut + 4 < capacity) {
        memcpy(buffer, name, cut);
        memcpy(buffer + cut, "\xE2\x80\xA6", 4);
        return buffer;
    }
    snprintf(buffer, capacity, "%s", name);
    return buffer;
}

static void send_chrome(Browser *browser)
{
    browser->chrome_dirty = 0;
    if (!browser->platform.chrome || browser->tab_count == 0)
        return;
    PlatformTabLabel *labels = arena_push(browser->scratch, browser->tab_count * sizeof *labels);
    if (!labels)
        return;
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        char *buffer = arena_push(browser->scratch, 96);
        labels[index].id = browser->tabs[index]->id;
        labels[index].label = buffer ? tab_label(browser->tabs[index], buffer, 96) : "";
        HistoryEntry *current = tab_current(browser->tabs[index]);
        labels[index].url = current && current->url ? current->url : "";
    }
    BrowserTab *tab = browser_active(browser);
    HistoryEntry *entry = tab_current(tab);
    PlatformChrome chrome;
    chrome.tabs = labels;
    chrome.tab_count = browser->tab_count;
    chrome.active = browser->active;
    chrome.url = entry && entry->url ? entry->url : "";
    chrome.title = tab->title ? tab->title : "";
    chrome.status = tab->status ? tab->status : "";
    chrome.progress = tab->progress;
    chrome.loading = tab->loading;
    chrome.can_go_back = tab->history_index > 0;
    chrome.can_go_forward = tab->history_index >= 0 && (uint32_t)(tab->history_index + 1) < tab->history_count;
    chrome.search_engine = browser->search_engine;
    chrome.search_template = browser->search_template;
    chrome.chrome_panels = strcmp(config_value(browser->config, CONFIG_ANDROID_CHROME, 0, NULL), "core") == 0;
    browser->counters.platform_calls++;
    browser->counters.chromes++;
    browser->platform.chrome(browser->platform.context, &chrome);
    arena_reset(browser->scratch);
}

static void send_console(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    if (!tab)
        return;
    // Only the shown tab's console is formatted; a background tab's waits until it is shown.
    if (browser->console_open)
        tab_console_format(browser, tab);
    if (!tab->console_dirty)
        return;
    tab->console_dirty = 0;
    if (!browser->console_open || !browser->platform.console)
        return;
    browser->counters.platform_calls++;
    browser->platform.console(browser->platform.context, tab->id, tab->console ? tab->console : "", tab->console_length);
}

// ---- session -------------------------------------------------------------------------------------

static void save_session(Browser *browser)
{
    browser->session_dirty = 0;
    if (!browser->files_directory || !browser->writer_started || browser->tab_count == 0)
        return;
    Arena *arena = browser->scratch;
    Session session;
    memset(&session, 0, sizeof session);
    session.tab_count = browser->tab_count;
    session.tabs = arena_push(arena, browser->tab_count * sizeof *session.tabs);
    if (!session.tabs)
        return;
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        SessionTab *state = &session.tabs[index];
        state->entry_count = tab->history_count;
        state->entries = arena_push(arena, (tab->history_count ? tab->history_count : 1) * sizeof *state->entries);
        if (!state->entries)
            return;
        for (uint32_t entry = 0; entry < tab->history_count; entry++) {
            HistoryEntry *item = &tab->history[entry];
            state->entries[entry].url.bytes = item->url ? item->url : "";
            state->entries[entry].url.length = item->url ? (uint32_t)strlen(item->url) : 0;
            state->entries[entry].title.bytes = item->title ? item->title : "";
            state->entries[entry].title.length = item->title ? (uint32_t)strlen(item->title) : 0;
            state->entries[entry].scroll_y = item->scroll_y < 0 ? 0 : item->scroll_y;
        }
        state->index = tab->history_index;
        state->console.bytes = tab->console ? tab->console : "";
        state->console.length = tab->console_length;
    }
    session.active = (int32_t)browser->active;
    size_t length = 0;
    uint8_t *bytes = session_encode(&session, &length);
    arena_reset(arena);
    if (bytes)
        file_writer_queue(&browser->writer, browser->files_directory, SESSION_FILE_NAME, bytes, length, NULL, NULL);
}

void browser_save_cookies(Browser *browser)
{
    CookieJar *jar = js_process_cookies(browser->js);
    if (!jar || !browser->files_directory || !browser->writer_started)
        return;
    size_t length = 0;
    uint8_t *bytes = cookie_serialize(jar, browser_wall(browser), &length);
    if (bytes)
        file_writer_queue(&browser->writer, browser->files_directory, COOKIE_FILE_NAME, bytes, length, NULL, NULL);
}

// Records where the user is on the shown page before a navigation or tab change moves away.
static void remember_scroll(Browser *browser, BrowserTab *tab)
{
    if (tab && tab == browser_active(browser) && tab_current(tab) && tab->loaded && !tab->loading)
        tab_current(tab)->scroll_y = (int32_t)(browser->scroll_y + 0.5f);
}

// ---- the config tree (#86) ------------------------------------------------------------------------------

// The skin's navigator JSON with userAgent (and vendor, when given) set: appended after the
// skin's own fields, where JSON.parse keeps the last of two equal keys. NULL json: just these.
static char *environment_for(Arena *arena, const char *json, size_t length, const char *user_agent, const char *vendor)
{
    size_t end = json ? length : 0;
    while (end > 0 && json[end - 1] != '}')
        end--;
    int has_fields = 0;
    for (size_t at = 0; end > 0 && at + 1 < end; at++)
        has_fields |= json[at] != '{' && json[at] != ' ' && json[at] != '\n';
    size_t capacity = end + strlen(user_agent) * 2 + 96;
    char *text = arena_push(arena, capacity);
    if (!text)
        return NULL;
    size_t used = 0;
    if (end > 0) {
        memcpy(text, json, end - 1);
        used = end - 1;
    } else {
        text[used++] = '{';
    }
    used += (size_t)snprintf(text + used, capacity - used, "%s\"userAgent\":\"", end > 0 && has_fields ? "," : "");
    for (const char *at = user_agent; *at && used + 3 < capacity; at++) {
        if (*at == '"' || *at == '\\')
            text[used++] = '\\';
        text[used++] = *at;
    }
    used += (size_t)snprintf(text + used, capacity - used, "\"%s%s%s}", vendor ? ",\"vendor\":\"" : "", vendor ? vendor : "", vendor ? "\"" : "");
    return text;
}

// tree becomes current (the Browser holds it from here); the old one loses the Browser as a
// holder. The cached answers every typed search reads follow.
static void config_use(Browser *browser, ConfigTree *tree)
{
    ConfigTree *old = browser->config;
    browser->config = tree;
    config_tree_release(old);
    const char *engine = config_value(tree, CONFIG_SEARCH_ENGINE, 0, NULL);
    browser->search_engine = strcmp(engine, "duckduckgo") == 0 ? SEARCH_DUCKDUCKGO : strcmp(engine, "custom") == 0 ? SEARCH_CUSTOM : SEARCH_GOOGLE;
    snprintf(browser->search_template, sizeof browser->search_template, "%s", config_value(tree, CONFIG_SEARCH_TEMPLATE, 0, NULL));
    browser->panels_layout_dirty = 1;
    browser_mark_chrome(browser);
}

static void config_save(Browser *browser)
{
    if (!browser->files_directory || !browser->writer_started)
        return;
    size_t length = 0;
    char *text = config_tree_text(browser->config, &length);
    if (text)
        file_writer_queue(&browser->writer, browser->files_directory, CONFIG_FILE_NAME, (uint8_t *)text, length, NULL, NULL);
    browser->config_file_missing = 0;
}

int browser_config_edit(Browser *browser, const ConfigEntry *entry, int remove)
{
    ConfigTree *tree = config_tree_edit(browser->config, entry, remove, browser->config_generation++);
    if (!tree)
        return -1;
    config_use(browser, tree);
    // Tab entries live as long as their tab: the file never holds them.
    if (remove || entry->scope != CONFIG_SCOPE_TAB)
        config_save(browser);
    return 0;
}

void browser_config_install(Browser *browser, ConfigTree *tree, int save)
{
    config_use(browser, tree);
    if (save)
        config_save(browser);
}

void browser_config_save(Browser *browser)
{
    config_save(browser);
}

// The shipped defaults under the user's config.txt. A file that does not parse is kept as
// config.bad (never overwritten by the next save) and the browser starts from the defaults.
static void config_load(Browser *browser)
{
    char error[300];
    char path[1100];
    char *user = NULL;
    size_t length = 0;
    int have_path = browser->files_directory && file_path(path, sizeof path, browser->files_directory, CONFIG_FILE_NAME) == 0;
    if (have_path) {
        struct stat status;
        browser->config_file_missing = stat(path, &status) != 0;
        user = (char *)file_read_all(path, 1u << 20, &length, NULL);
    }
    const char *shipped = browser->config_shipped;
    ConfigTree *tree = config_tree_parse(shipped, strlen(shipped), user, length, browser->config_generation++, error, sizeof error);
    if (!tree && user) {
        char bad[1100];
        if (file_path(bad, sizeof bad, browser->files_directory, CONFIG_BAD_FILE_NAME) == 0)
            rename(path, bad);
        error_log_add(ERROR_CONFIG, 0, CONFIG_FILE_NAME, strlen(CONFIG_FILE_NAME), error, strlen(error), NULL, 0);
        tree = config_tree_parse(shipped, strlen(shipped), NULL, 0, browser->config_generation++, error, sizeof error);
    }
    free(user);
    if (!tree)
        tree = config_tree_parse(NULL, 0, NULL, 0, browser->config_generation++, error, sizeof error);
    if (tree)
        config_use(browser, tree);
}

// Sessions before version 4 held the search engine and template; with no config.txt yet they
// become the user's first entries, written at once (the next session write no longer has them).
static void config_migrate_session(Browser *browser, const Session *saved)
{
    if (!saved->has_settings || !browser->config_file_missing)
        return;
    static const char *const engines[SEARCH_ENGINE_COUNT] = {"google", "duckduckgo", "custom"};
    int engine = saved->search_engine >= 0 && saved->search_engine < SEARCH_ENGINE_COUNT ? saved->search_engine : SEARCH_GOOGLE;
    ConfigEntry entry = {CONFIG_SEARCH_ENGINE, CONFIG_SCOPE_GLOBAL, 0, 0, NULL, engines[engine]};
    browser_config_edit(browser, &entry, 0);
    if (saved->search_template.bytes && saved->search_template.bytes[0]) {
        ConfigEntry template_entry = {CONFIG_SEARCH_TEMPLATE, CONFIG_SCOPE_GLOBAL, 0, 0, NULL, saved->search_template.bytes};
        browser_config_edit(browser, &template_entry, 0);
    }
}

static void restore_session(Browser *browser)
{
    Arena *arena = arena_create(64 * 1024);
    Session saved;
    if (!arena || session_load(arena, browser->files_directory, &saved) != 0) {
        if (arena)
            arena_destroy(arena);
        return;
    }
    config_migrate_session(browser, &saved);
    if (saved.tab_count == 0) {
        arena_destroy(arena);
        return;
    }
    for (uint32_t index = 0; index < saved.tab_count; index++) {
        BrowserTab *tab = tab_create(browser);
        if (!tab)
            break;
        SessionTab *state = &saved.tabs[index];
        for (uint32_t entry = 0; entry < state->entry_count; entry++) {
            tab_history_push(tab, state->entries[entry].url.bytes, state->entries[entry].url.length, state->entries[entry].title.bytes,
                             state->entries[entry].title.length);
            tab->history[tab->history_count - 1].scroll_y = state->entries[entry].scroll_y;
        }
        tab->history_index = state->index;
        tab_console_append(tab, state->console.bytes, state->console.length);
        HistoryEntry *current = tab_current(tab);
        tab_set_text(tab, &tab->title, current && current->title ? current->title : "", current && current->title ? strlen(current->title) : 0);
        tab->loaded = current == NULL;
    }
    browser->active = (uint32_t)saved.active < browser->tab_count ? (uint32_t)saved.active : 0;
    arena_destroy(arena);
}

// ---- tabs and navigation input ---------------------------------------------------------------------

void browser_open_tab(Browser *browser)
{
    BrowserTab *before = browser_active(browser);
    remember_scroll(browser, before);
    BrowserTab *tab = tab_create(browser);
    if (!tab)
        return;
    browser->previous_tab = before ? before->id : 0;
    browser->active = browser->tab_count - 1;
    browser_mark_session(browser);
}

void browser_switch_to(Browser *browser, uint32_t index)
{
    if (index >= browser->tab_count || index == browser->active)
        return;
    remember_scroll(browser, browser_active(browser));
    browser->previous_tab = browser_active(browser) ? browser_active(browser)->id : 0;
    browser->active = index;
    BrowserTab *tab = browser->tabs[index];
    browser_mark_session(browser);
    tab->console_dirty = 1;
    if (!tab->loaded && tab_current(tab)) {
        load_navigate(browser, tab, NULL, NAVIGATE_RESTORE, NULL, 0);
        return;
    }
    HistoryEntry *entry = tab_current(tab);
    browser_present(browser, tab, entry ? entry->scroll_y : 0);
}

void browser_close_tab(Browser *browser, uint32_t id)
{
    uint32_t index = 0;
    while (index < browser->tab_count && browser->tabs[index]->id != id)
        index++;
    if (index >= browser->tab_count)
        return;
    BrowserTab *tab = browser->tabs[index];
    int was_active = index == browser->active;
    // tab.reopen brings back where the tab was: its current URL only, not its history (a
    // URL too long for the slot is not kept). The oldest goes when the list is full.
    HistoryEntry *closing = tab_current(tab);
    size_t closing_length = closing && closing->url ? strlen(closing->url) : 0;
    if (closing_length > 0 && closing_length < CLOSED_TAB_URL_BYTES) {
        if (browser->closed_count == CLOSED_TAB_LIMIT) {
            memmove(browser->closed_tabs[0], browser->closed_tabs[1], (CLOSED_TAB_LIMIT - 1) * sizeof browser->closed_tabs[0]);
            browser->closed_count--;
        }
        memcpy(browser->closed_tabs[browser->closed_count], closing->url, closing_length + 1);
        browser->closed_count++;
    }
    memmove(&browser->tabs[index], &browser->tabs[index + 1], (browser->tab_count - index - 1) * sizeof *browser->tabs);
    browser->tab_count--;
    if (browser->platform.images_dropped) {
        browser->counters.platform_calls++;
        browser->platform.images_dropped(browser->platform.context, tab->id, NULL, 0);
    }
    tab_destroy(browser, tab);
    // Tab entries of the config tree die with their tab (they are never in the file).
    int has_tab_entries = 0;
    for (uint32_t entry = 0; browser->config && entry < browser->config->count; entry++) {
        const ConfigEntry *item = &browser->config->entries[entry];
        has_tab_entries |= item->key != CONFIG_COMMENT && item->scope == CONFIG_SCOPE_TAB && item->tab == id;
    }
    if (has_tab_entries) {
        ConfigTree *without = config_tree_without_tab(browser->config, id, browser->config_generation++);
        if (without)
            config_use(browser, without);
    }
    if (browser->tab_count == 0) {
        // Always one tab: an empty strip has no URL field to type into.
        browser->active = 0;
        browser_open_tab(browser);
        return;
    }
    if (index < browser->active || browser->active >= browser->tab_count)
        browser->active = browser->active > 0 ? browser->active - 1 : 0;
    if (was_active) {
        browser->active = index < browser->tab_count ? index : browser->tab_count - 1;
        BrowserTab *shown = browser_active(browser);
        shown->console_dirty = 1;
        if (!shown->loaded && tab_current(shown)) {
            load_navigate(browser, shown, NULL, NAVIGATE_RESTORE, NULL, 0);
        } else {
            HistoryEntry *entry = tab_current(shown);
            browser_present(browser, shown, entry ? entry->scroll_y : 0);
        }
    }
    browser_mark_session(browser);
}

// Back/forward between entries of one document that differ only in the fragment: no load,
// the page keeps its state and gets hashchange (Speedometer's results live only in the page).
static int move_in_document(Browser *browser, BrowserTab *tab, int delta)
{
    HistoryEntry *from = tab_current(tab);
    int32_t index = tab->history_index + delta;
    if (!from || index < 0 || (uint32_t)index >= tab->history_count || !tab->js)
        return 0;
    const char *target = tab->history[index].url;
    const char *target_hash = strchr(target, '#');
    const char *from_hash = strchr(from->url, '#');
    size_t from_document = from_hash ? (size_t)(from_hash - from->url) : strlen(from->url);
    size_t target_document = target_hash ? (size_t)(target_hash - target) : strlen(target);
    if (!target_hash || from_document != target_document || memcmp(from->url, target, from_document) != 0 || strcmp(from->url, target) == 0)
        return 0;
    remember_scroll(browser, tab);
    tab->history_index = index;
    // location.replace: the URL changes and hashchange is queued.
    size_t length = strlen(target);
    char *source = arena_push(browser->scratch, length * 6 + 32);
    if (!source)
        return 1;
    size_t written = (size_t)sprintf(source, "location.replace(\"");
    for (size_t at = 0; at < length; at++) {
        unsigned char character = (unsigned char)target[at];
        if (character == '"' || character == '\\') {
            source[written++] = '\\';
            source[written++] = (char)character;
        } else if (character < 0x20) {
            written += (size_t)sprintf(source + written, "\\u%04x", character);
        } else {
            source[written++] = (char)character;
        }
    }
    written += (size_t)sprintf(source + written, "\")");
    JsResult result = js_tab_evaluate(tab->js, source, written, "<history>");
    js_result_free(&result);
    tab_after_script(browser, tab);
    browser_mark_session(browser);
    return 1;
}

void browser_go_back(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    if (!tab || tab->history_index <= 0)
        return;
    if (move_in_document(browser, tab, -1))
        return;
    load_navigate(browser, tab, NULL, NAVIGATE_BACK, NULL, 0);
}

void browser_go_forward(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    if (!tab || tab->history_index < 0 || (uint32_t)(tab->history_index + 1) >= tab->history_count)
        return;
    if (move_in_document(browser, tab, 1))
        return;
    load_navigate(browser, tab, NULL, NAVIGATE_FORWARD, NULL, 0);
}

// ---- viewport and frames ----------------------------------------------------------------------------

static void apply_viewport(Browser *browser, const ViewportEvent *event)
{
    float old_width = browser->view_width;
    browser->view_width = event->width;
    browser->view_height = event->height;
    browser->scroll_x = event->scroll_x;
    browser->scroll_y = event->scroll_y;
    if (event->density > 0)
        browser->density = event->density;
    BrowserTab *tab = browser_active(browser);
    if (!tab || !tab->js)
        return;
    float width = browser_layout_width(browser, tab);
    float height = browser_layout_height(browser, tab);
    js_tab_set_viewport(tab->js, width, height, event->scroll_x, event->scroll_y);
    layout_set_viewport(height, browser->density);
    tab->view_top = event->scroll_y;
    tab->view_bottom = event->scroll_y + height;
    if (old_width != event->width && js_tab_document(tab->js)) {
        // A new width is a new layout (rotation, a split screen, a drag-resize), done at the next
        // frame: a drag posts a width per mouse move, and laying each out as it came queued
        // full layouts of widths already gone (#128: 60 events, 60 layouts, desktop Wikipedia
        // settling 347 ms after the last one). The newest width is the one laid out.
        tab->relayout_pending = 1;
        browser_request_frame(browser);
    } else if (event->scroll_y - tab->last_image_pump_top > height / 2 || tab->last_image_pump_top - event->scroll_y > height / 2) {
        // Lazy images: ask again once the viewport moved half a screen (each ask is one
        // image-box layout pass, too much for every scrolled frame).
        tab_pump_images(browser, tab, tab->display_width > 0 ? tab->display_width : width);
    }
    if (js_tab_document(tab->js)) {
        int more = js_tab_run_frame(tab->js, &browser->metrics, browser->frame, tab->display_width > 0 ? tab->display_width : width,
                                    (double)browser_now(browser));
        arena_reset(browser->frame);
        tab_after_script(browser, tab);
        if (more) {
            tab->script_frame_pending = 1;
            browser_request_frame(browser);
        }
    }
}

static void run_frame(Browser *browser, double time_ms)
{
    browser->frame_requested = 0;
    BrowserTab *active = browser_active(browser);
    if (active && active->relayout_pending && active->js)
        browser_present(browser, active, PLATFORM_KEEP_SCROLL);
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        // A background tab is laid out only when shown; its title is read now, once per change.
        Document *document = tab != active && tab->title_stale && tab->js ? js_tab_document(tab->js) : NULL;
        if (document)
            sync_title(browser, tab, document);
        if (tab->script_frame_pending) {
            tab->script_frame_pending = 0;
            tab_run_frame(browser, tab, time_ms);
        }
    }
}

// ---- events -------------------------------------------------------------------------------------------

static void handle_event(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length)
{
    BrowserTab *tab = browser_active(browser);
    switch (kind) {
    case EVENT_WAKE:
        break;
    case EVENT_FETCH_COMPLETE:
    case EVENT_FETCH_HEAD:
    case EVENT_FETCH_BODY:
    case EVENT_FETCH_END:
        fetch_handle_event(browser, kind, payload, length);
        break;
    case EVENT_WS_OPEN:
    case EVENT_WS_MESSAGE:
    case EVENT_WS_ERROR:
    case EVENT_WS_CLOSED:
        ws_handle_event(browser, kind, payload, length);
        break;
    case EVENT_FRAME: {
        double time_ms;
        memcpy(&time_ms, payload, sizeof time_ms);
        run_frame(browser, time_ms);
        break;
    }
    case EVENT_VIEWPORT: {
        ViewportEvent event;
        memcpy(&event, payload, sizeof event);
        apply_viewport(browser, &event);
        break;
    }
    case EVENT_TAP: {
        TapEvent event;
        memcpy(&event, payload, sizeof event);
        char *href = NULL;
        if (event.href_length != UINT32_MAX) {
            href = arena_push(browser->scratch, event.href_length + 1);
            if (href) {
                memcpy(href, payload + sizeof event, event.href_length);
                href[event.href_length] = 0;
            }
        }
        if (tab)
            tab_tap(browser, tab, event.x, event.y, href);
        break;
    }
    case EVENT_NAVIGATE: {
        uint32_t text_length;
        memcpy(&text_length, payload, 4);
        char *url = url_normalize_typed(browser->scratch, (const char *)payload + 4, text_length);
        if (url && tab)
            load_navigate(browser, tab, url, NAVIGATE_NEW, NULL, 0);
        break;
    }
    case EVENT_COMMAND:
        command_handle(browser, payload, length);
        break;
    case EVENT_EDIT: {
        EditEvent event;
        memcpy(&event, payload, sizeof event);
        if (!tab || !tab->js)
            break;
        uint16_t *units = arena_push(browser->scratch, (size_t)event.units * 2 + 2);
        if (!units)
            break;
        memcpy(units, payload + sizeof event, (size_t)event.units * 2);
        int32_t caret = event.caret < 0 ? 0 : event.caret;
        uint32_t start = event.composition_start < 0 ? (uint32_t)caret : (uint32_t)event.composition_start;
        uint32_t end = event.composition_end < 0 ? (uint32_t)caret : (uint32_t)event.composition_end;
        js_tab_edit(tab->js, units, event.units, (uint32_t)caret, start, end);
        tab_after_script(browser, tab);
        break;
    }
    case EVENT_ENTER:
        if (tab && tab->js) {
            js_tab_enter(tab->js);
            tab_after_script(browser, tab);
        }
        break;
    case EVENT_BLUR:
        if (tab && tab->js) {
            js_tab_blur(tab->js);
            tab_after_script(browser, tab);
        }
        break;
    case EVENT_CHOOSE_OPTION: {
        int32_t event[2];
        memcpy(event, payload, sizeof event);
        if (tab && tab->js) {
            js_tab_choose_option(tab->js, (uint32_t)event[0], event[1]);
            tab_after_script(browser, tab);
        }
        break;
    }
    case EVENT_CONSOLE_LINE: {
        uint32_t text_length;
        memcpy(&text_length, payload, 4);
        if (tab)
            tab_console_command(browser, tab, (const char *)payload + 4, text_length);
        break;
    }
    case EVENT_CONSOLE_OPEN: {
        int32_t open;
        memcpy(&open, payload, 4);
        browser->console_open = open != 0;
        if (tab)
            tab->console_dirty = 1;
        break;
    }
    case EVENT_PAUSE:
        remember_scroll(browser, tab);
        save_session(browser);
        browser_save_cookies(browser);
        break;
    case EVENT_IMAGE_DECODED:
        tab_image_decoded(browser, payload, length);
        break;
    case EVENT_PANEL_AREA: {
        float area[3];
        memcpy(area, payload, sizeof area);
        panels_area(browser, area[0], area[1], (int)area[2]);
        break;
    }
    case EVENT_PANEL_INPUT: {
        PanelInput input;
        memcpy(&input, payload, sizeof input);
        panels_input(browser, &input);
        break;
    }
    case EVENT_WORKER:
        // One post per batch from any worker of any tab: every tab's workers are polled (a few
        // handles each), and a tab that heard something runs what follows script.
        for (uint32_t index = 0; index < browser->tab_count; index++) {
            BrowserTab *worker_tab = browser->tabs[index];
            if (worker_tab->js && js_tab_poll_workers(worker_tab->js) > 0)
                tab_after_script(browser, worker_tab);
        }
        break;
    case EVENT_TAB_NAVIGATE:
        tab_navigate_event(browser, payload, length);
        break;
    default:
        break;
    }
    arena_reset(browser->scratch);
}

static void process_buffer(Browser *browser, ByteBuffer *buffer)
{
    size_t offset = 0;
    while (offset < buffer->length) {
        EventHeader header;
        memcpy(&header, buffer->bytes + offset, sizeof header);
        const uint8_t *payload = buffer->bytes + offset + sizeof header;
        handle_event(browser, header.kind, payload, header.length);
        offset += sizeof header + padded(header.length);
    }
    buffer->length = 0;
}

// The blocking waits' half of the inbox (browser_fetch.c): takes what was posted since,
// hands fetch events of blocking slots to handle (returns 1 to consume), and sets every
// other event aside, in order, for browser_run to process after its current batch.
int inbox_wait_nested(Browser *browser, int64_t timeout_ms, int (*handle)(Browser *, uint32_t, const uint8_t *, size_t, void *), void *opaque)
{
    Inbox *inbox = &browser->inbox;
    pthread_mutex_lock(&inbox->lock);
    if (inbox->back.length == 0 && timeout_ms > 0) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += timeout_ms / 1000;
        until.tv_nsec += (timeout_ms % 1000) * 1000000;
        if (until.tv_nsec >= 1000000000) {
            until.tv_sec++;
            until.tv_nsec -= 1000000000;
        }
        pthread_cond_timedwait(&inbox->posted, &inbox->lock, &until);
    }
    ByteBuffer taken = inbox->back;
    inbox->back = inbox->nested;
    inbox->nested = taken;
    pthread_mutex_unlock(&inbox->lock);
    int handled = 0;
    size_t offset = 0;
    while (offset < inbox->nested.length) {
        EventHeader header;
        memcpy(&header, inbox->nested.bytes + offset, sizeof header);
        const uint8_t *payload = inbox->nested.bytes + offset + sizeof header;
        if (handle(browser, header.kind, payload, header.length, opaque)) {
            handled = 1;
        } else {
            const void *parts[1] = {payload};
            size_t lengths[1] = {header.length};
            buffer_append_record(&inbox->deferred, header.kind, NULL, 0, parts, lengths, 1);
        }
        offset += sizeof header + padded(header.length);
    }
    inbox->nested.length = 0;
    return handled;
}

int64_t browser_run(Browser *browser)
{
    browser->counters.runs++;
    browser->in_run = 1;
    int64_t run_started = system_monotonic_ms();
    Inbox *inbox = &browser->inbox;
    pthread_mutex_lock(&inbox->lock);
    ByteBuffer taken = inbox->back;
    inbox->back = inbox->front;
    inbox->front = taken;
    pthread_mutex_unlock(&inbox->lock);
    // After the swap: whatever the first load's requests answer lands in the next run, so the
    // skin hears the state this run left (a stored copy shown) before the network replaces it.
    if (browser->start_pending) {
        browser->start_pending = 0;
        BrowserTab *active = browser_active(browser);
        if (active && !active->loaded && tab_current(active))
            load_navigate(browser, active, NULL, NAVIGATE_RESTORE, NULL, 0);
    }
    for (;;) {
        process_buffer(browser, &inbox->front);
        if (inbox->deferred.length == 0)
            break;
        ByteBuffer swap = inbox->front;
        inbox->front = inbox->deferred;
        inbox->deferred = swap;
    }
    // Timers that are due, in every tab; every tab when the media thread queued events for its
    // pages (#108: its ticks are not the core's timers, so no due time says so).
    int64_t now = browser_now(browser);
    int media_due = js_process_media_due(browser->js);
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        BrowserTab *tab = browser->tabs[index];
        if (((tab->timer_due >= 0 && tab->timer_due <= now) || media_due) && tab->js)
            tab_after_script(browser, tab);
    }
    send_console(browser);
    if (browser->chrome_dirty)
        send_chrome(browser);
    if (browser->session_dirty)
        save_session(browser);
    browser->in_run = 0;
    int64_t run_length = system_monotonic_ms() - run_started;
    if (run_length > browser->counters.run_longest_ms)
        browser->counters.run_longest_ms = run_length;
    browser->counters.runs_over_100_ms += run_length > 100;
    // The core posted to itself (a navigation script asked for, a decoded image): run again
    // at once rather than at the next deadline.
    pthread_mutex_lock(&inbox->lock);
    int pending = inbox->back.length > 0;
    pthread_mutex_unlock(&inbox->lock);
    if (pending)
        return 0;
    // Panels last: they show what this run left. With no layout lines this is a compare or two.
    int64_t next = panels_run(browser);
    now = browser_now(browser);
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        int64_t due = browser->tabs[index]->timer_due;
        if (due < 0)
            continue;
        int64_t delay = due > now ? due - now : 0;
        if (next < 0 || delay < next)
            next = delay;
    }
    return next;
}

// ---- creation -------------------------------------------------------------------------------------------

static char *copy_string(Arena *arena, const char *text)
{
    if (!text)
        return NULL;
    size_t length = strlen(text);
    char *copy = arena_push(arena, length + 1);
    if (copy)
        memcpy(copy, text, length + 1);
    return copy;
}

// The module loader's fetch (js_seam.h JsModuleFetch): a blocking fetch on the core thread.
static char *module_fetch(void *opaque, const char *url, size_t *length)
{
    Browser *browser = opaque;
    size_t url_length = strlen(url);
    char *source = NULL;
    size_t inline_length = 0;
    uint8_t *inline_bytes = url_data_bytes(browser->scratch, url, url_length, &inline_length, NULL);
    if (inline_bytes) {
        source = malloc(inline_length + 1);
        if (source) {
            memcpy(source, inline_bytes, inline_length);
            source[inline_length] = 0;
            *length = inline_length;
        }
        return source;
    }
    FetchSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.owner = OWNER_BLOCKING;
    spec.destination = DESTINATION_SCRIPT;
    spec.send_cookies = 1;
    spec.url = url;
    spec.accept = "*/*";
    FetchSlot *slot = NULL;
    if (fetch_blocking(browser, &spec, &slot) != 0 || !slot)
        return NULL;
    if (!slot->result_error && slot->result_status > 0 && slot->result_status < 400) {
        source = malloc(slot->result_body_length + 1);
        if (source) {
            memcpy(source, slot->result_body, slot->result_body_length);
            source[slot->result_body_length] = 0;
            *length = slot->result_body_length;
        }
    }
    fetch_release(browser, slot);
    return source;
}

// Synchronous XMLHttpRequest (js_seam.h JsSyncFetch formats), blocking like module imports.
static char *sync_fetch(void *opaque, const char *request, size_t request_length, size_t *answer_length)
{
    Browser *browser = opaque;
    const char *parts[3];
    uint32_t lengths[3];
    size_t at = 0;
    for (int part = 0; part < 3; part++) {
        if (at + 4 > request_length)
            return NULL;
        memcpy(&lengths[part], request + at, 4);
        at += 4;
        if (lengths[part] > request_length - at)
            return NULL;
        parts[part] = request + at;
        at += lengths[part];
    }
    if (at + 4 > request_length)
        return NULL;
    uint32_t body_length;
    memcpy(&body_length, request + at, 4);
    at += 4;
    const uint8_t *body = NULL;
    if (body_length != UINT32_MAX) {
        if (body_length > request_length - at)
            return NULL;
        body = (const uint8_t *)request + at;
        at += body_length;
    } else {
        body_length = 0;
    }
    int credentials = at < request_length && request[at] != 0;
    char *method = arena_push(browser->scratch, lengths[0] + 1);
    char *url = arena_push(browser->scratch, lengths[1] + 1);
    if (!method || !url)
        return NULL;
    memcpy(method, parts[0], lengths[0]);
    method[lengths[0]] = 0;
    memcpy(url, parts[1], lengths[1]);
    url[lengths[1]] = 0;
    for (char *upper = method; *upper; upper++) {
        if (*upper >= 'a' && *upper <= 'z')
            *upper = (char)(*upper - 32);
    }
    FetchSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.owner = OWNER_BLOCKING;
    spec.destination = DESTINATION_EMPTY;
    spec.send_cookies = (uint8_t)credentials;
    spec.url = url;
    spec.site = url;
    spec.method = method;
    spec.accept = "*/*";
    spec.page_headers = parts[2];
    spec.page_headers_length = lengths[2];
    int has_body = strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0;
    spec.body = has_body ? body : NULL;
    spec.body_length = has_body ? body_length : 0;
    FetchSlot *slot = NULL;
    int status = 0;
    const char *final_url = "";
    const char *headers = "";
    size_t headers_length = 0;
    const uint8_t *answer_body = (const uint8_t *)"";
    size_t answer_body_length = 0;
    if (fetch_blocking(browser, &spec, &slot) == 0 && slot && !slot->result_error) {
        status = slot->result_status > 0 ? slot->result_status : 1;
        final_url = slot->result_url ? slot->result_url : url;
        headers = slot->result_headers ? slot->result_headers : "";
        headers_length = slot->result_headers_length;
        answer_body = slot->result_body ? slot->result_body : (const uint8_t *)"";
        answer_body_length = slot->result_body_length;
    }
    size_t url_length = strlen(final_url);
    size_t total = 16 + url_length + headers_length + answer_body_length;
    char *answer = malloc(total + 1);
    if (answer) {
        uint32_t value = (uint32_t)status;
        memcpy(answer, &value, 4);
        value = (uint32_t)url_length;
        memcpy(answer + 4, &value, 4);
        memcpy(answer + 8, final_url, url_length);
        size_t offset = 8 + url_length;
        value = (uint32_t)headers_length;
        memcpy(answer + offset, &value, 4);
        memcpy(answer + offset + 4, headers, headers_length);
        offset += 4 + headers_length;
        value = (uint32_t)answer_body_length;
        memcpy(answer + offset, &value, 4);
        memcpy(answer + offset + 4, answer_body, answer_body_length);
        *answer_length = total;
    }
    if (slot)
        fetch_release(browser, slot);
    return answer;
}

static void default_metrics(FontMetrics *metrics)
{
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics->advance[face][code_point] = 0.5f;
        metrics->fallback_advance[face] = 0.5f;
    }
    metrics->wide_advance = 1.0f;
}

// A dedicated worker posted to its page (any thread, #83): the core polls the tabs' workers.
// The browser outlives every worker thread (js_process_destroy waits for them).
static void worker_wake(void *opaque)
{
    uint32_t nothing = 0;
    inbox_post_internal(opaque, EVENT_WORKER, &nothing, sizeof nothing, NULL, 0);
}

Browser *browser_create(const BrowserConfig *config)
{
    Browser *browser = calloc(1, sizeof *browser);
    if (!browser)
        return NULL;
    browser->platform = config->platform;
    browser->arena = arena_create(16 * 1024);
    browser->frame = arena_create(256 * 1024);
    browser->scratch = arena_create(64 * 1024);
    browser->panel_frame = arena_create(64 * 1024);
    browser->js = js_process_create();
    if (!browser->arena || !browser->frame || !browser->scratch || !browser->panel_frame || !browser->js) {
        browser_destroy(browser);
        return NULL;
    }
    pthread_mutex_init(&browser->inbox.lock, NULL);
    pthread_cond_init(&browser->inbox.posted, NULL);
    js_process_set_wake(browser->js, worker_wake, browser);
    // Media decoders, the audio sink and video surfaces are the skin's (#89).
    js_process_set_platform(browser->js, &browser->platform);
    js_process_set_autoplay(browser->js, config->autoplay_allowed);
    if (config->font_metrics)
        browser->metrics = *config->font_metrics;
    else
        default_metrics(&browser->metrics);
    // Past the table, the core thread measures through the platform into a cache of its own
    // (#94); a cache the skin hung on its FontMetrics is its UI thread's, never this thread's.
    browser->metrics.measured = NULL;
    if (browser->platform.measure_advances)
        browser->metrics.measured = font_advance_cache_create(browser->arena, browser->platform.measure_advances, browser->platform.context);
    browser->user_agent = copy_string(browser->arena, config->user_agent ? config->user_agent : "Mozilla/5.0");
    browser->honest_user_agent = copy_string(browser->arena, config->honest_user_agent ? config->honest_user_agent : browser->user_agent);
    // The build (about:about, #134): what the skin says, else the label in our own User-Agent
    // token ("Browser/515612d1b25d"), which every skin puts there.
    const char *label = config->build_label;
    const char *token = !label && browser->honest_user_agent ? strstr(browser->honest_user_agent, "Browser/") : NULL;
    snprintf(browser->build_label, sizeof browser->build_label, "%.*s", label ? 63 : token ? (int)strcspn(token + 8, " ;)") : 7,
             label ? label : token ? token + 8 : "unknown");
    snprintf(browser->build_platform, sizeof browser->build_platform, "%s", config->build_platform ? config->build_platform : "");
    browser->accept_language = copy_string(browser->arena, config->accept_language ? config->accept_language : "en-US,en;q=0.9");
    browser->view_width = config->viewport_width > 0 ? config->viewport_width : 412;
    browser->view_height = config->viewport_height > 0 ? config->viewport_height : 780;
    browser->density = config->device_pixel_ratio > 0 ? config->device_pixel_ratio : 1;
    browser->next_tab_id = 1;
    browser->search_engine = SEARCH_GOOGLE;
    browser->load_all_images = (uint8_t)(config->load_all_images != 0);
    browser->config_shipped = config->phone_layout ? config_shipped_phone : config_shipped;
    browser->fetch_slot_limit = FETCH_SLOT_LIMIT;
    layout_set_viewport(browser->view_height, browser->density);
    if (config->files_directory) {
        browser->files_directory = copy_string(browser->arena, config->files_directory);
        os_make_directory(browser->files_directory);
        char pages[1100];
        if (snprintf(pages, sizeof pages, "%s/pages", browser->files_directory) < (int)sizeof pages
            && page_store_init(&browser->store, pages, PAGE_STORE_DEFAULT_MAXIMUM_PAGES, PAGE_STORE_DEFAULT_MAXIMUM_BYTES) == 0)
            browser->store_ready = 1;
        // A missing or damaged file is an empty jar (cookie_deserialize checks everything).
        char path[1100];
        CookieJar *jar = js_process_cookies(browser->js);
        if (jar && file_path(path, sizeof path, browser->files_directory, COOKIE_FILE_NAME) == 0) {
            size_t length = 0;
            uint8_t *bytes = file_read_all(path, 8u << 20, &length, NULL);
            if (bytes)
                cookie_deserialize(jar, bytes, length, browser_wall(browser));
            free(bytes);
        }
    }
    if (file_writer_start(&browser->writer) == 0)
        browser->writer_started = 1;
    decode_worker_start(browser);
    if (config->cache_directory) {
        char scripts[1100];
        if (snprintf(scripts, sizeof scripts, "%s/scripts", config->cache_directory) < (int)sizeof scripts) {
            os_make_directory(config->cache_directory);
            js_process_set_script_cache(browser->js, scripts, config->engine_id ? config->engine_id : "unversioned",
                                        config->script_cache_bytes ? config->script_cache_bytes : (64ull << 20));
        }
    }
    js_process_set_module_fetch(browser->js, module_fetch, browser);
    js_process_set_sync_fetch(browser->js, sync_fetch, browser);
    if (config->prelude)
        js_process_set_prelude(browser->js, config->prelude, config->prelude_length);
    for (uint32_t index = 0; index < config->module_count; index++)
        js_process_add_module(browser->js, config->modules[index].name, config->modules[index].source, config->modules[index].length);
    js_process_set_websocket(browser->js, browser->platform.ws_open != NULL);
    if (config->environment_json)
        js_process_set_environment(browser->js, config->environment_json, config->environment_length);
    const char *environment = config->environment_json ? config->environment_json : js_default_environment;
    size_t environment_length = config->environment_json ? config->environment_length : strlen(js_default_environment);
    // Chrome's UA goes with Chrome's vendor: the Android skin reports its own vendor as "" (it is
    // honest there), and a "Chrome/153" UA over navigator.vendor "" is how a script tells the two apart.
    browser->environment_chrome = environment_for(browser->arena, environment, environment_length, browser->user_agent, "Google Inc.");
    browser->environment_honest = environment_for(browser->arena, environment, environment_length, browser->honest_user_agent, "");
    config_load(browser);
    if (config->restore_session && browser->files_directory)
        restore_session(browser);
    if (browser->tab_count == 0 && config->open_tab)
        browser_open_tab(browser);
    browser_mark_chrome(browser);
    // The restored tab loads in the first browser_run, not here: a skin may not be ready for
    // answers until browser_create has returned (Java stores the handle the answers carry).
    browser->start_pending = 1;
    return browser;
}

void browser_destroy(Browser *browser)
{
    if (!browser)
        return;
    if (browser->js && browser->writer_started) {
        save_session(browser);
        browser_save_cookies(browser);
    }
    while (browser->tab_count > 0) {
        browser->tab_count--;
        tab_destroy(browser, browser->tabs[browser->tab_count]);
    }
    free(browser->tabs);
    decode_worker_stop(browser);
    if (browser->writer_started)
        file_writer_stop(&browser->writer);
    download_shutdown(browser);
    fetch_free_all(browser);
    ws_free_all(browser);
    config_tree_release(browser->config);
    if (browser->js)
        js_process_destroy(browser->js);
    // Style's and the sheet parser's per-thread scratch served this browser's pages on this,
    // the core thread. A skin whose core thread ends before the process (Linux, Win32) left it
    // behind (#90: 14 blocks at exit under ASan); it grows back if another browser comes.
    style_release_thread_scratch();
    css_release_thread_scratch();
    pthread_mutex_destroy(&browser->inbox.lock);
    pthread_cond_destroy(&browser->inbox.posted);
    free(browser->inbox.back.bytes);
    free(browser->inbox.front.bytes);
    free(browser->inbox.deferred.bytes);
    free(browser->inbox.nested.bytes);
    if (browser->arena)
        arena_destroy(browser->arena);
    if (browser->frame)
        arena_destroy(browser->frame);
    if (browser->scratch)
        arena_destroy(browser->scratch);
    if (browser->panel_frame)
        arena_destroy(browser->panel_frame);
    free(browser);
}

// ---- queries --------------------------------------------------------------------------------------------

uint32_t browser_active_tab(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    return tab ? tab->id : 0;
}

uint32_t browser_tab_count(Browser *browser)
{
    return browser->tab_count;
}

uint32_t browser_tab_id(Browser *browser, uint32_t index)
{
    return index < browser->tab_count ? browser->tabs[index]->id : 0;
}

JsTab *browser_tab_js(Browser *browser, uint32_t id)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    return tab ? tab->js : NULL;
}

int browser_tab_loading(Browser *browser, uint32_t id)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    return tab && (tab->loading || tab->load != NULL || tab->scripts_pending);
}

int browser_tab_busy(Browser *browser, uint32_t id)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    if (!tab)
        return 0;
    int busy = 0;
    if (tab->loading || tab->load || tab->scripts_pending)
        busy |= BROWSER_BUSY_LOAD;
    if (tab->images_in_flight || tab->image_queue_count)
        busy |= BROWSER_BUSY_IMAGES;
    if (tab->frame_loads)
        busy |= BROWSER_BUSY_FRAMES;
    if (tab->relayout_pending)
        busy |= BROWSER_BUSY_LAYOUT;
    for (uint32_t index = 0; index < browser->fetch_count; index++) {
        FetchSlot *slot = browser->fetches[index];
        if (slot->in_use && slot->tab == id && (slot->owner == OWNER_NET || slot->owner == OWNER_STREAM))
            busy |= BROWSER_BUSY_REQUESTS;
    }
    return busy;
}

void browser_url_host(const char *url, char *host, size_t capacity)
{
    host[0] = 0;
    UrlParts parts;
    size_t url_length = url ? strlen(url) : 0;
    if (!url_length || url_split(url, url_length, &parts) != 0 || parts.host_length == 0 || parts.host_length >= capacity)
        return;
    for (uint32_t at = 0; at < parts.host_length; at++) {
        char character = url[parts.host_start + at];
        host[at] = character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
    }
    host[parts.host_length] = 0;
}

const char *browser_page_user_agent(Browser *browser, const ConfigTree *tree, uint32_t tab, const char *url)
{
    char host[256];
    browser_url_host(url, host, sizeof host);
    int honest = strcmp(config_value(tree, CONFIG_UA, tab, host[0] ? host : NULL), "honest") == 0;
    return honest ? browser->honest_user_agent : browser->user_agent;
}

void browser_decide_page(Browser *browser, const ConfigTree *tree, uint32_t tab, const char *url, PageDecision *decision)
{
    char host[256];
    browser_url_host(url, host, sizeof host);
    const char *site = host[0] ? host : NULL;
    decision->javascript = (uint8_t)config_switch(tree, CONFIG_JAVASCRIPT, tab, site);
    decision->images = (uint8_t)config_switch(tree, CONFIG_IMAGES, tab, site);
    decision->workers = (uint8_t)config_switch(tree, CONFIG_WORKERS, tab, site);
    decision->script_cache = (uint8_t)config_switch(tree, CONFIG_SCRIPT_CACHE, tab, site);
    decision->offscreen_video_pause = (uint8_t)config_switch(tree, CONFIG_VIDEO_OFFSCREEN_PAUSE, tab, site);
    // about:config runs nothing (#103): with no engine in the page, only the user's own taps
    // and keys can submit its forms, and the console cannot evaluate there either.
    if (about_is_config(url)) {
        decision->javascript = 0;
        decision->workers = 0;
        decision->script_cache = 0;
    }
    int honest = strcmp(config_value(tree, CONFIG_UA, tab, site), "honest") == 0;
    decision->user_agent = honest ? browser->honest_user_agent : browser->user_agent;
    decision->environment = honest ? browser->environment_honest : browser->environment_chrome;
}

const char *browser_config_value(Browser *browser, const char *key, uint32_t tab, const char *host)
{
    int found = config_key_find(key, strlen(key));
    return found < 0 ? NULL : config_value(browser->config, (ConfigKeyId)found, tab, host);
}

const char *browser_tab_url(Browser *browser, uint32_t id)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    HistoryEntry *entry = tab ? tab_current(tab) : NULL;
    return entry && entry->url ? entry->url : "";
}

const char *browser_tab_title(Browser *browser, uint32_t id)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    return tab && tab->title ? tab->title : "";
}

const char *browser_tab_console(Browser *browser, uint32_t id, size_t *length)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    *length = tab ? tab->console_length : 0;
    return tab && tab->console ? tab->console : "";
}

JsResult browser_evaluate(Browser *browser, uint32_t id, const char *source, size_t length, const char *name)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    if (!tab || !tab->js) {
        JsResult none;
        none.text = malloc(1);
        if (none.text)
            none.text[0] = 0;
        none.length = 0;
        none.is_exception = 1;
        return none;
    }
    JsResult result = js_tab_evaluate(tab->js, source, length, name);
    tab_after_script(browser, tab);
    return result;
}

const char *browser_layout(Browser *browser, uint32_t id, float width, size_t *length)
{
    BrowserTab *tab = browser_find_tab(browser, id);
    *length = 0;
    if (!tab || !tab->js || !js_tab_document(tab->js))
        return NULL;
    arena_reset(browser->frame);
    js_tab_set_layout(tab->js, &browser->metrics, width);
    return layout_document(js_tab_document(tab->js), &browser->metrics, width, browser->frame, length);
}

void browser_counters(Browser *browser, BrowserCounters *counters)
{
    *counters = browser->counters;
    counters->fetch_slots = browser->fetch_count;
    counters->fetch_slots_in_use = 0;
    for (uint32_t index = 0; index < browser->fetch_count; index++)
        counters->fetch_slots_in_use += browser->fetches[index]->in_use;
}
