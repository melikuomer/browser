// Tab lifetime (#67, moved from Tab.java and MainActivity's afterScript, pollForms,
// pollRequests, pollNet, startStream, onPageTapped, runConsoleLine, pumpImages and loadImage):
// history, the console with its "(xN)" collapse, what a page's script asks of the browser
// after every task, fetch()/XHR/EventSource, taps and links, the image pipeline and its decode
// worker. See browser_internal.h for who owns what.
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_internal.h"
#include "download.h"
#include "error_log.h"
#include "form.h"
#include "url.h"

// ---- creation -----------------------------------------------------------------------------------

BrowserTab *tab_create(Browser *browser)
{
    if (browser->tab_count == browser->tab_capacity) {
        uint32_t capacity = browser->tab_capacity ? browser->tab_capacity * 2 : 8;
        BrowserTab **grown = realloc(browser->tabs, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        browser->tabs = grown;
        browser->tab_capacity = capacity;
    }
    BrowserTab *tab = calloc(1, sizeof *tab);
    if (!tab)
        return NULL;
    tab->arena = arena_create(16 * 1024);
    tab->js = js_tab_create(browser->js);
    if (!tab->arena || !tab->js) {
        if (tab->js)
            js_tab_destroy(tab->js);
        if (tab->arena)
            arena_destroy(tab->arena);
        free(tab);
        return NULL;
    }
    tab->id = browser->next_tab_id++;
    tab->history_index = -1;
    tab->stop_index = -1;
    // Before its first page a tab shows about:blank, made with everything on, and is told what
    // the config says when no site applies.
    tab->images_enabled = 1;
    tab->user_agent = browser_page_user_agent(browser, browser->config, 0, NULL);
    tab->loaded = 1;
    tab->timer_due = -1;
    tab->pending_scroll_y = PLATFORM_KEEP_SCROLL;
    tab->focus_generation = -1;
    tab->last_image_pump_top = -1e9f;
    tab->view_bottom = 2000;
    browser->tabs[browser->tab_count++] = tab;
    return tab;
}

void tab_destroy(Browser *browser, BrowserTab *tab)
{
    load_cancel_all(browser, tab);
    ws_tab_page_gone(browser, tab->id);
    int mask = fetch_owner_mask(OWNER_IMAGE) | fetch_owner_mask(OWNER_FRAME_IMAGE) | fetch_owner_mask(OWNER_NET) | fetch_owner_mask(OWNER_STREAM);
    fetch_orphan(browser, tab->id, UINT32_MAX, mask);
    if (tab->js)
        js_tab_destroy(tab->js);
    config_tree_release(tab->config);
    net_clear(tab);
    arena_destroy(tab->arena);
    free(tab->image_queue);
    free(tab);
}

// ---- text fields and history ---------------------------------------------------------------------

void tab_set_text(BrowserTab *tab, char **field, const char *text, size_t length)
{
    char *copy = arena_alloc(tab->arena, length + 1);
    if (!copy)
        return;
    if (length)
        memcpy(copy, text, length);
    copy[length] = 0;
    if (*field)
        arena_release(tab->arena, *field);
    *field = copy;
}

HistoryEntry *tab_current(BrowserTab *tab)
{
    if (!tab || tab->history_index < 0 || (uint32_t)tab->history_index >= tab->history_count)
        return NULL;
    return &tab->history[tab->history_index];
}

static void release_entry(BrowserTab *tab, HistoryEntry *entry)
{
    if (entry->url)
        arena_release(tab->arena, entry->url);
    if (entry->title)
        arena_release(tab->arena, entry->title);
    entry->url = NULL;
    entry->title = NULL;
}

void tab_history_trim_forward(BrowserTab *tab)
{
    while (tab->history_count > (uint32_t)(tab->history_index + 1)) {
        tab->history_count--;
        release_entry(tab, &tab->history[tab->history_count]);
    }
}

void tab_history_push(BrowserTab *tab, const char *url, size_t length, const char *title, size_t title_length)
{
    if (tab->history_count == tab->history_capacity) {
        uint32_t capacity = tab->history_capacity ? tab->history_capacity * 2 : 8;
        HistoryEntry *grown = arena_resize(tab->arena, tab->history, capacity * sizeof *grown);
        if (!grown)
            return;
        tab->history = grown;
        tab->history_capacity = capacity;
    }
    HistoryEntry *entry = &tab->history[tab->history_count];
    memset(entry, 0, sizeof *entry);
    tab_set_text(tab, &entry->url, url, length);
    tab_set_text(tab, &entry->title, title ? title : "", title ? title_length : 0);
    tab->history_count++;
    // Back stays useful long before the limit; past it the oldest entries go.
    while (tab->history_count > TAB_HISTORY_LIMIT) {
        release_entry(tab, &tab->history[0]);
        memmove(&tab->history[0], &tab->history[1], (tab->history_count - 1) * sizeof *tab->history);
        tab->history_count--;
    }
    tab->history_index = (int32_t)tab->history_count - 1;
}

// ---- console -------------------------------------------------------------------------------------------

static int console_reserve(BrowserTab *tab, uint32_t more)
{
    if (tab->console_length + more + 1 <= tab->console_capacity)
        return 0;
    uint32_t capacity = tab->console_capacity ? tab->console_capacity : 1024;
    while (capacity < tab->console_length + more + 1)
        capacity *= 2;
    char *grown = arena_resize(tab->arena, tab->console, capacity);
    if (!grown)
        return -1;
    tab->console = grown;
    tab->console_capacity = capacity;
    return 0;
}

static void console_put(BrowserTab *tab, const char *text, size_t length)
{
    if (console_reserve(tab, (uint32_t)length) != 0)
        return;
    memcpy(tab->console + tab->console_length, text, length);
    tab->console_length += (uint32_t)length;
    tab->console[tab->console_length] = 0;
}

void tab_console_clear(BrowserTab *tab)
{
    tab->console_length = 0;
    if (tab->console)
        tab->console[0] = 0;
    tab->has_last_line = 0;
    tab->last_line_repeats = 0;
    tab->last_line_start = 0;
    tab->console_dirty = 1;
}

// Line by line: an identical consecutive line becomes "(xN)" on the first one (a page logging
// one error in a loop costs one line), a form-feed line (console.clear()) empties it.
void tab_console_append(BrowserTab *tab, const char *text, size_t length)
{
    size_t start = 0;
    tab->console_dirty = 1;
    while (start < length) {
        size_t end = start;
        while (end < length && text[end] != '\n')
            end++;
        if (end >= length) {
            // A partial line (only the shell's own notes could do that): kept as is, and it
            // ends any run of repeats.
            console_put(tab, text + start, length - start);
            tab->has_last_line = 0;
            break;
        }
        const char *line = text + start;
        size_t line_length = end - start;
        start = end + 1;
        if (line_length == 1 && line[0] == '\f') {
            tab_console_clear(tab);
            continue;
        }
        if (tab->has_last_line && line_length == tab->last_line_length && tab->console
            && memcmp(tab->console + tab->last_line_start, line, line_length) == 0) {
            tab->last_line_repeats++;
            tab->console_length = tab->last_line_start + (uint32_t)line_length;
            char suffix[32];
            int suffix_length = snprintf(suffix, sizeof suffix, " (x%u)\n", tab->last_line_repeats);
            console_put(tab, suffix, (size_t)suffix_length);
            continue;
        }
        tab->last_line_start = tab->console_length;
        console_put(tab, line, line_length);
        console_put(tab, "\n", 1);
        tab->has_last_line = 1;
        tab->last_line_length = (uint32_t)line_length;
        tab->last_line_repeats = 1;
    }
    if (tab->console_length > TAB_CONSOLE_LIMIT) {
        uint32_t excess = tab->console_length - TAB_CONSOLE_LIMIT;
        while (excess < tab->console_length && ((unsigned char)tab->console[excess] & 0xC0) == 0x80)
            excess++;
        memmove(tab->console, tab->console + excess, tab->console_length - excess + 1);
        tab->console_length -= excess;
        if (tab->last_line_start < excess)
            tab->has_last_line = 0;
        else
            tab->last_line_start -= excess;
    }
}

static void take_console(BrowserTab *tab)
{
    size_t length = 0;
    const char *text = js_tab_console(tab->js, &length);
    if (text && length) {
        tab_console_append(tab, text, length);
        js_tab_console_consume(tab->js, length);
    }
}

// #162: someone is looking (the console shown, the log exported, about:log): what the page
// logged and nobody has read yet is formatted now, running its getters once.
void tab_console_format(Browser *browser, BrowserTab *tab)
{
    if (!tab->js || js_tab_console_waiting(tab->js) == 0)
        return;
    js_tab_console_format(tab->js);
    take_console(tab);
    // The getters are the page's code and may have changed its document.
    if (js_tab_take_dirty(tab->js)) {
        tab->relayout_pending = 1;
        tab->title_stale = 1;
        browser_request_frame(browser);
    }
}

void browser_console_format_all(Browser *browser)
{
    for (uint32_t index = 0; index < browser->tab_count; index++)
        tab_console_format(browser, browser->tabs[index]);
}

// ---- navigations script asked for ---------------------------------------------------------------------

typedef struct TabNavigateHead {
    uint32_t tab;
    uint32_t generation;
    int32_t kind;
    uint32_t url_length;
    uint32_t body_length;  // UINT32_MAX: GET
} TabNavigateHead;

// Script, links and forms navigate through the inbox, never inline: a navigation ends the
// page whose script is still on the stack, and every caller up that stack (a load showing
// its page, a timer, a tap) would be left holding a dead page.
static void queue_navigation(Browser *browser, BrowserTab *tab, const char *url, int kind, const uint8_t *body, size_t body_length)
{
    size_t url_length = strlen(url);
    char *record = malloc(url_length + body_length + 1);
    if (!record)
        return;
    memcpy(record, url, url_length);
    if (body)
        memcpy(record + url_length, body, body_length);
    TabNavigateHead head = {tab->id, tab->load_generation, kind, (uint32_t)url_length, body ? (uint32_t)body_length : UINT32_MAX};
    inbox_post_internal(browser, EVENT_TAB_NAVIGATE, &head, sizeof head, record, url_length + (body ? body_length : 0));
    free(record);
}

void tab_navigate_event(Browser *browser, const uint8_t *payload, size_t length)
{
    (void)length;
    TabNavigateHead head;
    memcpy(&head, payload, sizeof head);
    BrowserTab *tab = browser_find_tab(browser, head.tab);
    if (!tab || head.generation != tab->load_generation)
        return;
    char *url = arena_push(browser->scratch, head.url_length + 1);
    if (!url)
        return;
    memcpy(url, payload + sizeof head, head.url_length);
    url[head.url_length] = 0;
    const uint8_t *body = head.body_length == UINT32_MAX ? NULL : payload + sizeof head + head.url_length;
    load_navigate(browser, tab, url, head.kind, body, body ? head.body_length : 0);
}

// ---- forms ---------------------------------------------------------------------------------------------

static int field_hint(const Document *document, uint32_t node, FormKind kind)
{
    if (kind == FORM_KIND_PASSWORD)
        return FIELD_HINT_PASSWORD;
    if (kind == FORM_KIND_TEXTAREA)
        return FIELD_HINT_TEXTAREA;
    static const char *const types[] = {"search", "email", "url", "tel", "number"};
    size_t length;
    const char *value = document_attribute(document, node, "type", &length);
    for (int index = 0; value && index < 5; index++) {
        size_t type_length = strlen(types[index]);
        if (length != type_length)
            continue;
        size_t position = 0;
        while (position < length && (value[position] | 0x20) == types[index][position])
            position++;
        if (position == length)
            return index + 1;
    }
    return FIELD_HINT_TEXT;
}

static void send_field(Browser *browser, BrowserTab *tab)
{
    if (!browser->platform.field || tab != browser_active(browser))
        return;
    Document *document = js_tab_document(tab->js);
    uint32_t node = document ? document->focused : NODE_NONE;
    FormKind kind = node != NODE_NONE ? form_kind(document, node) : FORM_KIND_NONE;
    browser->counters.platform_calls++;
    if (node == NODE_NONE || !form_kind_is_text(kind)) {
        browser->platform.field(browser->platform.context, NULL);
        return;
    }
    size_t length;
    const char *value = form_value(document, node, &length);
    FormControl *control = form_control(document, node);
    uint32_t caret = control ? control->caret : (uint32_t)length;
    if (caret > length)
        caret = (uint32_t)length;
    size_t maximum_length;
    const char *maximum = document_attribute(document, node, "maxlength", &maximum_length);
    int32_t limit = -1;
    if (maximum && maximum_length > 0 && maximum_length < 9) {
        limit = 0;
        for (size_t index = 0; index < maximum_length && limit >= 0; index++)
            limit = maximum[index] >= '0' && maximum[index] <= '9' ? limit * 10 + (maximum[index] - '0') : -1;
    }
    PlatformField field;
    memset(&field, 0, sizeof field);
    field.tab = tab->id;
    field.hint = field_hint(document, node, kind);
    field.value = value ? value : "";
    field.value_length = value ? length : 0;
    field.caret = (int32_t)form_utf16_length(value, caret);
    field.maximum_length = limit;
    float width = tab->display_width > 0 ? tab->display_width : browser_layout_width(browser, tab);
    if (!layout_find_box(document, &browser->metrics, width, browser->frame, node, field.box))
        memset(field.box, 0, sizeof field.box);
    arena_reset(browser->frame);
    browser->platform.field(browser->platform.context, &field);
}

static void send_select(Browser *browser, BrowserTab *tab, uint32_t select)
{
    Document *document = js_tab_document(tab->js);
    if (!browser->platform.select || tab != browser_active(browser) || !document || form_kind(document, select) != FORM_KIND_SELECT)
        return;
    uint32_t count = form_select_option_count(document, select);
    const char **labels = arena_push(browser->scratch, (count ? count : 1) * sizeof *labels);
    uint8_t *disabled = arena_push(browser->scratch, count ? count : 1);
    if (!labels || !disabled)
        return;
    for (uint32_t index = 0; index < count; index++) {
        uint32_t option = form_select_option(document, select, (int32_t)index);
        size_t label_length = 0;
        char *label = form_option_label(document, option, &label_length);
        char *copy = arena_push(browser->scratch, label_length + 1);
        if (copy) {
            if (label_length)
                memcpy(copy, label, label_length);
            copy[label_length] = 0;
        }
        labels[index] = copy ? copy : "";
        disabled[index] = (uint8_t)form_disabled(document, option);
        if (label)
            document_release(document, label);
    }
    PlatformSelect list = {tab->id, select, labels, disabled, count, form_select_index(document, select)};
    browser->counters.platform_calls++;
    browser->platform.select(browser->platform.context, &list);
}

void tab_poll_forms(Browser *browser, BrowserTab *tab)
{
    JsFormState state;
    js_tab_form_state(tab->js, &state);
    if ((int32_t)state.focus_generation != tab->focus_generation) {
        tab->focus_generation = (int32_t)state.focus_generation;
        send_field(browser, tab);
    }
    if (state.open_select != NODE_NONE)
        send_select(browser, tab, state.open_select);
    if (state.has_submission) {
        FormSubmission submission;
        if (js_tab_take_submission(tab->js, &submission)) {
            Document *document = js_tab_document(tab->js);
            char *action = arena_push(browser->scratch, submission.action_length + 1);
            char *encoded = arena_push(browser->scratch, submission.encoded_length + 1);
            if (action && encoded) {
                memcpy(action, submission.action, submission.action_length);
                action[submission.action_length] = 0;
                memcpy(encoded, submission.encoded, submission.encoded_length);
                encoded[submission.encoded_length] = 0;
            }
            int is_post = submission.is_post;
            document_release(document, submission.action);
            document_release(document, submission.encoded);
            // A POST from the about:config page this tab shows is a settings edit (#103), and
            // nothing else is: the page serial, not the URL or the fields, says where it came
            // from, and that page has no JavaScript engine, so only the user's taps and keys
            // reach its forms. Its body is never sent anywhere; the handler makes the page again.
            int settings_edit = is_post && tab->about_config_page != 0 && tab->about_config_page == js_tab_page_serial(tab->js);
            if (settings_edit && encoded) {
                if (browser->platform.field && tab == browser_active(browser)) {
                    browser->counters.platform_calls++;
                    browser->platform.field(browser->platform.context, NULL);
                }
                about_config_submit(browser, tab, encoded, strlen(encoded));
                if (tab_current(tab))
                    queue_navigation(browser, tab, tab_current(tab)->url, NAVIGATE_REPLACE, NULL, 0);
            } else if (action && encoded) {
                char *url = url_submission(browser->scratch, tab->base_url ? tab->base_url : "", action, strlen(action), encoded, is_post);
                if (!url) {
                    char line[2200];
                    snprintf(line, sizeof line, "[form not submitted: action %s]\n", action);
                    tab_console_append(tab, line, strlen(line));
                } else {
                    if (browser->platform.field && tab == browser_active(browser)) {
                        browser->counters.platform_calls++;
                        browser->platform.field(browser->platform.context, NULL);
                    }
                    queue_navigation(browser, tab, url, NAVIGATE_NEW, is_post ? (const uint8_t *)encoded : NULL, is_post ? strlen(encoded) : 0);
                }
            }
        }
    }
}

// ---- after every task -----------------------------------------------------------------------------------

static void poll_requests(Browser *browser, BrowserTab *tab)
{
    JsPageRequests requests;
    if (!js_tab_take_requests(tab->js, &requests))
        return;
    if (requests.wants_frame) {
        tab->script_frame_pending = 1;
        browser_request_frame(browser);
    }
    for (uint32_t index = 0; index < requests.frame_navigation_count; index++)
        load_frame(browser, tab, requests.frame_navigations[index].frame, requests.frame_navigations[index].url,
                   requests.frame_navigations[index].url_length);
    // #133: the page's clipboard text goes to the skin as the clipboard.write row (Platform.command).
    if (requests.has_clipboard && browser->platform.command) {
        browser->counters.platform_calls++;
        browser->platform.command(browser->platform.context, "clipboard.write", requests.clipboard_text, requests.clipboard_text_length);
    }
    if (requests.has_download) {
        // <a download href=blob:...>: the page has the bytes; through the download list like any
        // other download (#134), so it gets a free name and an about:downloads row.
        char *name = arena_push(browser->scratch, requests.download_name_length + 1);
        char *headers = arena_push(browser->scratch, requests.download_type_length + 16);
        if (name && headers) {
            memcpy(name, requests.download_name, requests.download_name_length);
            name[requests.download_name_length] = 0;
            int written = snprintf(headers, requests.download_type_length + 16, "content-type: %.*s\n", (int)requests.download_type_length,
                                   requests.download_type);
            const char *page = tab->js ? js_tab_url(tab->js) : "";
            uint32_t id = download_begin(browser, tab->id, page, headers, written > 0 ? (size_t)written : 0, name);
            download_data(browser, id, (const uint8_t *)requests.download_bytes, requests.download_length);
            download_finish(browser, id, NULL);
        }
    }
    if (requests.open_url) {
        // window.open with a tap behind it (#111): a new tab, made active, loading the URL. The
        // opener keeps running in its own tab; what else it asked for is handled below as usual.
        char *target = url_resolve(browser->scratch, tab->base_url ? tab->base_url : "", requests.open_url, requests.open_url_length);
        if (!target) {
            char line[2200];
            snprintf(line, sizeof line, "[window.open refused: %.2000s]\n", requests.open_url);
            tab_console_append(tab, line, strlen(line));
        } else {
            browser_open_tab(browser);
            BrowserTab *opened = browser_active(browser);
            if (opened && opened != tab)
                queue_navigation(browser, opened, target, NAVIGATE_NEW, NULL, 0);
        }
    }
    if (requests.navigate_url) {
        char *raw = arena_push(browser->scratch, requests.navigate_url_length + 1);
        if (raw) {
            memcpy(raw, requests.navigate_url, requests.navigate_url_length);
            raw[requests.navigate_url_length] = 0;
            char *target = url_resolve(browser->scratch, tab->base_url ? tab->base_url : "", raw, requests.navigate_url_length);
            if (!target) {
                char line[2200];
                snprintf(line, sizeof line, "[navigation refused: %s]\n", raw);
                tab_console_append(tab, line, strlen(line));
            } else {
                queue_navigation(browser, tab, target, requests.navigate_replace ? NAVIGATE_REPLACE : NAVIGATE_NEW, NULL, 0);
            }
        }
        js_page_requests_free(&requests);
        return;  // the page is going away; its other requests go with it
    }
    if (requests.reload && tab_current(tab)) {
        queue_navigation(browser, tab, tab_current(tab)->url, NAVIGATE_NEW, NULL, 0);
        js_page_requests_free(&requests);
        return;
    }
    if (requests.history_url) {
        // pushState/replaceState/#fragment: a new entry (or the current one renamed), no load.
        HistoryEntry *current = tab_current(tab);
        if (requests.history_replace && current) {
            tab_set_text(tab, &current->url, requests.history_url, requests.history_url_length);
        } else {
            if (current && tab == browser_active(browser) && tab->loaded && !tab->loading)
                current->scroll_y = (int32_t)(browser->scroll_y + 0.5f);
            tab_history_trim_forward(tab);
            tab_history_push(tab, requests.history_url, requests.history_url_length, tab->title ? tab->title : "",
                             tab->title ? strlen(tab->title) : 0);
        }
        js_tab_set_history_length(tab->js, (int)tab->history_count);
        browser_mark_session(browser);
    }
    if (requests.has_history_delta && requests.history_delta != 0) {
        int32_t target = tab->history_index + requests.history_delta;
        if (target < 0)
            target = 0;
        if ((uint32_t)target >= tab->history_count)
            target = (int32_t)tab->history_count - 1;
        if (target != tab->history_index) {
            HistoryEntry *current = tab_current(tab);
            if (current && tab == browser_active(browser) && tab->loaded && !tab->loading)
                current->scroll_y = (int32_t)(browser->scroll_y + 0.5f);
            tab->history_index = target;
            queue_navigation(browser, tab, tab->history[target].url, NAVIGATE_RESTORE, NULL, 0);
            js_page_requests_free(&requests);
            return;
        }
    }
    if (requests.has_scroll && tab == browser_active(browser)) {
        tab->has_scroll_request = 1;
        tab->scroll_request_x = requests.scroll_x;
        tab->scroll_request_y = requests.scroll_y;
        tab->relayout_pending = 1;
        browser_request_frame(browser);
    }
    js_page_requests_free(&requests);
}

static uint32_t read_le32(const char *at)
{
    return (uint32_t)(uint8_t)at[0] | ((uint32_t)(uint8_t)at[1] << 8) | ((uint32_t)(uint8_t)at[2] << 16) | ((uint32_t)(uint8_t)at[3] << 24);
}

// fetch()/XMLHttpRequest/EventSource: data: URLs answer from themselves; the rest go out
// through the fetch layer with the page as the site (third-party cookie rule) and come back
// to the page that asked (the page serial: an answer for a page that has gone is dropped).
static void poll_net(Browser *browser, BrowserTab *tab)
{
    size_t length = 0;
    char *packed = js_tab_take_net_requests(tab->js, &length);
    if (!packed)
        return;
    uint32_t serial = js_tab_page_serial(tab->js);
    const char *site = tab->base_url ? tab->base_url : "";
    uint32_t count = length >= 4 ? read_le32(packed) : 0;
    size_t at = 4;
    for (uint32_t index = 0; index < count && at + 8 <= length; index++) {
        uint32_t id = read_le32(packed + at);
        uint32_t flags = read_le32(packed + at + 4);
        at += 8;
        // method, url, headers, body, initiator (js_web.c pack_net_requests).
        const char *fields[5];
        uint32_t lengths[5];
        int broken = 0;
        for (int field = 0; field < 5; field++) {
            if (at + 4 > length) {
                broken = 1;
                break;
            }
            lengths[field] = read_le32(packed + at);
            at += 4;
            if (lengths[field] > length - at) {
                broken = 1;
                break;
            }
            fields[field] = packed + at;
            at += lengths[field];
        }
        if (broken)
            break;
        int credentials = (flags & 1) != 0;
        int stream = (flags & 2) != 0;
        int cancel = (flags & 4) != 0;
        if (flags & 8) {
            net_note_blocked(browser, tab, id);
            continue;
        }
        // #112: what made it, for the network log (js_page.h NET_REQUEST_*, in order).
        static const uint8_t net_types[] = {NET_TYPE_FETCH, NET_TYPE_XHR, NET_TYPE_EVENTSOURCE, NET_TYPE_MEDIA, NET_TYPE_WORKER};
        uint32_t kind = (flags >> 8) & 0xFF;
        if (kind == NET_REQUEST_WEBSOCKET) {
            // #193: a WebSocket's open, send or close; fields are url, headers and body as js_web.c native_ws set them.
            ws_operation(browser, tab, serial, id, (int)((flags >> 16) & 0xFF), fields[1], lengths[1], fields[2], lengths[2],
                         (const uint8_t *)fields[3], lengths[3]);
            continue;
        }
        if (cancel) {
            for (uint32_t slot_index = 0; slot_index < browser->fetch_count; slot_index++) {
                FetchSlot *slot = browser->fetches[slot_index];
                if (slot->in_use && slot->owner == OWNER_STREAM && slot->tab == tab->id && slot->index == id) {
                    slot->owner = OWNER_NONE;
                    if (browser->platform.fetch_cancel) {
                        browser->counters.platform_calls++;
                        browser->platform.fetch_cancel(browser->platform.context, slot->platform_id);
                    }
                }
            }
            continue;
        }
        char *method = arena_push(browser->scratch, lengths[0] + 1);
        char *url = arena_push(browser->scratch, lengths[1] + 1);
        if (!method || !url)
            continue;
        for (uint32_t character = 0; character < lengths[0]; character++) {
            char value = fields[0][character];
            method[character] = (char)(value >= 'a' && value <= 'z' ? value - 32 : value);
        }
        method[lengths[0]] = 0;
        memcpy(url, fields[1], lengths[1]);
        url[lengths[1]] = 0;
        size_t data_length = 0;
        char *data_type = NULL;
        uint8_t *data = url_data_bytes(browser->scratch, url, lengths[1], &data_length, &data_type);
        if (data && !stream) {
            char headers[600];
            snprintf(headers, sizeof headers, "content-type: %s\n", data_type && data_type[0] ? data_type : "text/plain;charset=US-ASCII");
            js_tab_net_done(tab->js, serial, id, 200, url, lengths[1], headers, strlen(headers), (const char *)data, data_length, NULL, 0);
            continue;
        }
        int has_body = lengths[3] > 0 && strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0;
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = stream ? OWNER_STREAM : OWNER_NET;
        spec.destination = DESTINATION_EMPTY;
        spec.send_cookies = (uint8_t)credentials;
        spec.stream = (uint8_t)stream;
        spec.tab = tab->id;
        spec.generation = serial;
        spec.index = id;
        spec.url = url;
        spec.site = site;
        spec.method = method;
        // fetch() streams too (#75); EventSource sends its own Accept: text/event-stream.
        spec.accept = "*/*";
        spec.page_headers = fields[2];
        spec.page_headers_length = lengths[2];
        spec.body = has_body ? (const uint8_t *)fields[3] : NULL;
        spec.body_length = has_body ? lengths[3] : 0;
        spec.net_type = kind < sizeof net_types ? net_types[kind] : NET_TYPE_OTHER;
        char *initiator = lengths[4] ? arena_push(browser->scratch, lengths[4] + 1) : NULL;
        if (initiator) {
            memcpy(initiator, fields[4], lengths[4]);
            initiator[lengths[4]] = 0;
        }
        spec.initiator = initiator                              ? initiator
                         : spec.net_type == NET_TYPE_MEDIA  ? "a media element"
                         : spec.net_type == NET_TYPE_WORKER ? "a worker"
                                                            : NULL;
        if (fetch_start(browser, &spec) == 0)
            js_tab_net_done(tab->js, serial, id, 0, NULL, 0, NULL, 0, NULL, 0, "out of memory", 13);
    }
    free(packed);
}

void tab_after_script(Browser *browser, BrowserTab *tab)
{
    if (!tab->js)
        return;
    // Frame images around the timers: before, for what scripts asked since the last pass; after,
    // for what the timers' callbacks asked. One that cannot even start fires error at once, and
    // what its listener schedules must count in the due time, hence the second timer pass.
    tab_pump_frame_images(browser, tab);
    int64_t delay = js_tab_run_timers(tab->js);
    if (tab_pump_frame_images(browser, tab) > 0)
        delay = js_tab_run_timers(tab->js);
    tab->timer_due = delay >= 0 ? browser_now(browser) + delay : -1;
    take_console(tab);
    if (js_tab_take_dirty(tab->js)) {
        // One layout per frame no matter how many mutations: the first asks for the frame,
        // later ones ride along with it.
        tab->relayout_pending = 1;
        tab->title_stale = 1;
        browser_request_frame(browser);
    }
    tab_poll_forms(browser, tab);
    poll_requests(browser, tab);
    poll_net(browser, tab);
}

void tab_run_frame(Browser *browser, BrowserTab *tab, double time_ms)
{
    if (!tab->js || !js_tab_document(tab->js))
        return;
    float width = tab->display_width > 0 ? tab->display_width : browser_layout_width(browser, tab);
    int more = js_tab_run_frame(tab->js, &browser->metrics, browser->frame, width, time_ms);
    arena_reset(browser->frame);
    tab_after_script(browser, tab);
    if (more) {
        tab->script_frame_pending = 1;
        browser_request_frame(browser);
    }
}

// ---- answers to script requests ------------------------------------------------------------------------

void tab_net_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || !tab->js)
        return;
    const char *url = answer->final_url ? answer->final_url : "";
    if (slot->owner == OWNER_STREAM) {
        const char *headers = slot->result_headers ? slot->result_headers : "";
        js_tab_net_done(tab->js, slot->generation, slot->index, answer->error ? 0 : slot->result_status, url, strlen(url), headers, strlen(headers), "",
                        0, answer->error, answer->error ? strlen(answer->error) : 0);
    } else {
        js_tab_net_done(tab->js, slot->generation, slot->index, answer->status, answer->error ? NULL : url, answer->error ? 0 : strlen(url),
                        answer->headers, answer->headers_length, (const char *)answer->body, answer->body_length, answer->error,
                        answer->error ? strlen(answer->error) : 0);
    }
    tab_after_script(browser, tab);
}

void tab_stream_piece(Browser *browser, FetchSlot *slot, int status, const char *headers, size_t headers_length, const uint8_t *body,
                      size_t body_length)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || !tab->js)
        return;
    if (headers) {
        char *copy = arena_push(slot->arena, headers_length + 1);
        if (copy) {
            memcpy(copy, headers, headers_length);
            copy[headers_length] = 0;
            slot->result_headers = copy;
            slot->result_headers_length = headers_length;
        }
    }
    // The headers go with the head only: a body piece carries none (script reads them once).
    const char *kept = headers && slot->result_headers ? slot->result_headers : "";
    js_tab_net_chunk(tab->js, slot->generation, slot->index, status, slot->url, strlen(slot->url), kept, strlen(kept), (const char *)body,
                     body ? body_length : 0);
    tab_after_script(browser, tab);
}

// ---- taps and the console --------------------------------------------------------------------------------

// The download attribute of the link around node ("" when it has no value), or NULL when the
// link has none. Valid until the document changes; tab_tap copies nothing out of it.
static const char *download_attribute(const Document *document, uint32_t node)
{
    for (; document && node != NODE_NONE && node < document->node_count; node = document->nodes[node].parent) {
        if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_A)
            continue;
        size_t length = 0;
        const char *value = document_attribute(document, node, "download", &length);
        if (!value)
            return NULL;
        static char copy[256];  // core thread only
        if (length >= sizeof copy)
            length = sizeof copy - 1;
        memcpy(copy, value, length);
        copy[length] = 0;
        return copy;
    }
    return NULL;
}

void tab_tap(Browser *browser, BrowserTab *tab, float x, float y, const char *nearby_href)
{
    if (!tab->js || !js_tab_document(tab->js))
        return;
    // The width the shown list was laid out at, so the hit test sees the same lines.
    float width = tab->display_width > 0 ? tab->display_width : browser_layout_width(browser, tab);
    uint32_t hit = NODE_NONE;
    size_t href_length = 0;
    char *href = js_tab_click(tab->js, &browser->metrics, browser->frame, width, x, y, &hit, &href_length);
    arena_reset(browser->frame);
    char *follow = NULL;
    if (href) {
        follow = arena_push(browser->scratch, href_length + 1);
        if (follow) {
            memcpy(follow, href, href_length);
            follow[href_length] = 0;
        }
        document_release(js_tab_document(tab->js), href);
    } else if (hit == NODE_NONE && nearby_href) {
        follow = (char *)nearby_href;
    }
    uint32_t generation = tab->load_generation;
    tab_after_script(browser, tab);
    // Tapping the field that already has focus moves no focus, so the forms poll stays quiet;
    // the keyboard may have been dismissed with back, so the field goes to the skin again.
    Document *document = js_tab_document(tab->js);
    if (document && document->focused != NODE_NONE && form_kind_is_text(form_kind(document, document->focused)))
        send_field(browser, tab);
    if (!follow || generation != tab->load_generation)
        return;
    const char *trimmed = follow;
    while (*trimmed == ' ' || *trimmed == '\t' || *trimmed == '\n' || *trimmed == '\r')
        trimmed++;
    if (trimmed[0] == '#')
        return;  // same-document fragment: there are no anchor positions to scroll to yet
    // One about: page links to another; a web page cannot send anyone to one (url_resolve
    // refuses every scheme but http(s), so the link is not followed below).
    const char *base = tab->base_url ? tab->base_url : "";
    if (url_is_about(base, strlen(base)) && url_is_about(trimmed, strlen(trimmed))) {
        queue_navigation(browser, tab, trimmed, NAVIGATE_NEW, NULL, 0);
        return;
    }
    char *target = url_resolve(browser->scratch, base, follow, strlen(follow));
    if (!target) {
        char line[2200];
        snprintf(line, sizeof line, "[link not followed: %s]\n", follow);
        tab_console_append(tab, line, strlen(line));
        return;
    }
    // <a download href=...> (#134): saved, not shown, whatever the server says it is.
    const char *suggested = download_attribute(document, hit);
    if (suggested) {
        if (download_fetch(browser, tab, target, suggested) == 0)
            download_refused(browser, tab->id, target, suggested, "no request slot free");
        return;
    }
    queue_navigation(browser, tab, target, NAVIGATE_NEW, NULL, 0);
}

void tab_console_command(Browser *browser, BrowserTab *tab, const char *text, size_t length)
{
    const char *trimmed = text;
    size_t trimmed_length = length;
    while (trimmed_length > 0 && (unsigned char)trimmed[0] <= 0x20) {
        trimmed++;
        trimmed_length--;
    }
    while (trimmed_length > 0 && (unsigned char)trimmed[trimmed_length - 1] <= 0x20)
        trimmed_length--;
    if (trimmed_length == 0)
        return;
    if (trimmed_length == 5 && memcmp(trimmed, "clear", 5) == 0) {
        // A console command, as in desktop devtools: empties this tab's console (and anything
        // C still holds for it).
        tab_console_clear(tab);
        if (tab->js)
            js_tab_clear_console(tab->js);
        return;
    }
    char *echo = arena_push(browser->scratch, length + 4);
    if (echo) {
        echo[0] = '>';
        echo[1] = ' ';
        memcpy(echo + 2, text, length);
        echo[length + 2] = '\n';
        tab_console_append(tab, echo, length + 3);
    }
    if (!tab->js)
        return;
    static const char *const commands[] = {"help", "reload", "cookies", "errors", "ls"};
    int command = -1;
    for (int index = 0; index < 5; index++) {
        if (strlen(commands[index]) == trimmed_length && memcmp(commands[index], trimmed, trimmed_length) == 0)
            command = index;
    }
    if (command >= 0) {
        // Only when the page has no global by that name (a page's own `help` or `ls` wins).
        char probe[32];
        snprintf(probe, sizeof probe, "typeof %s", commands[command]);
        JsResult kind = js_tab_evaluate(tab->js, probe, strlen(probe), "<console>");
        int undefined = !kind.is_exception && strcmp(kind.text, "undefined") == 0;
        js_result_free(&kind);
        if (undefined) {
            char *output = NULL;
            JsResult listed = {0};
            int has_listed = 0;
            if (command == 0) {
                output = "commands: help, clear, reload, cookies (this site's, values cut), errors (this page's log entries), ls (globals the page added)";
            } else if (command == 1) {
                output = "reloading";
                if (tab_current(tab))
                    queue_navigation(browser, tab, tab_current(tab)->url, NAVIGATE_REPLACE, NULL, 0);
            } else if (command == 3) {
                browser_console_format_all(browser);
                size_t capacity = (size_t)ERROR_LOG_SLOTS * ERROR_LOG_SLOT_BYTES + 1;
                char *all = malloc(capacity);
                const char *url = tab_current(tab) && tab_current(tab)->url ? tab_current(tab)->url : "";
                size_t url_length = strlen(url);
                char *lines = arena_push(browser->scratch, capacity);
                size_t written = 0;
                if (all && lines) {
                    size_t total = error_log_format(all, capacity);
                    size_t start = 0;
                    while (start < total) {
                        size_t end = start;
                        while (end < total && all[end] != '\n')
                            end++;
                        // " <url> " inside the line: this page's entries.
                        int match = 0;
                        for (size_t at = start; url_length && at + url_length + 2 <= end && !match; at++)
                            match = all[at] == ' ' && memcmp(all + at + 1, url, url_length) == 0 && all[at + 1 + url_length] == ' ';
                        if (match) {
                            memcpy(lines + written, all + start, end - start);
                            written += end - start;
                            lines[written++] = '\n';
                        }
                        start = end + 1;
                    }
                    while (written > 0 && lines[written - 1] == '\n')
                        written--;
                    lines[written] = 0;
                }
                free(all);
                output = written ? lines : "(no errors logged for this page)";
            } else {
                char source[96];
                snprintf(source, sizeof source, "globalThis[Symbol.for('dev.meliksah.browser.console')].%s()", commands[command]);
                listed = js_tab_evaluate(tab->js, source, strlen(source), "<console>");
                has_listed = 1;
                output = listed.text;
            }
            if (output) {
                tab_console_append(tab, output, strlen(output));
                tab_console_append(tab, "\n", 1);
            }
            if (has_listed)
                js_result_free(&listed);
            return;
        }
    }
    JsResult result = js_tab_evaluate(tab->js, text, length, "<console>");
    take_console(tab);
    const char *prefix = result.is_exception ? "Uncaught " : "< ";
    tab_console_append(tab, prefix, strlen(prefix));
    tab_console_append(tab, result.text, result.length);
    tab_console_append(tab, "\n", 1);
    js_result_free(&result);
    // A console line can change the page like any script.
    tab_after_script(browser, tab);
}

// ---- images ------------------------------------------------------------------------------------------------

struct DecodeJob {
    DecodeJob *next;
    uint32_t tab;
    uint32_t serial;
    uint32_t index;
    uint32_t version;
    uint32_t frame_realm;  // 0: the top document's image; else the frame page's realm (#151)
    uint32_t maximum_width;
    uint32_t maximum_height;
    size_t length;
    uint8_t bytes[];
};

enum {
    DECODED_BROKEN = 0,
    DECODED_PIXELS = 1,
    DECODED_PLATFORM = 2,
    DECODED_SIZE_ONLY = 3,  // image.natural_* only: the header decoded, the pixels did not
};

typedef struct DecodedEvent {
    uint32_t tab;
    uint32_t serial;
    uint32_t index;
    uint32_t version;
    uint32_t frame_realm;
    uint32_t kind;
    DecodedImage image;
    PlatformImage platform_image;
} DecodedEvent;

static Browser *decode_owner(DecodeWorker *worker)
{
    return (Browser *)((char *)worker - offsetof(Browser, decoder));
}

// Decode worker thread: stb for PNG/JPEG/GIF/BMP, the platform for WebP and AVIF (and
// anything else stb does not take); the result goes back through the inbox.
static void *decode_main(void *argument)
{
    DecodeWorker *worker = argument;
    Browser *browser = decode_owner(worker);
    pthread_mutex_lock(&worker->lock);
    for (;;) {
        while (!worker->head && !worker->stopping)
            pthread_cond_wait(&worker->wake, &worker->lock);
        DecodeJob *job = worker->head;
        if (!job || worker->stopping)
            break;
        worker->head = job->next;
        if (!worker->head)
            worker->tail = NULL;
        pthread_mutex_unlock(&worker->lock);
        DecodedEvent event;
        memset(&event, 0, sizeof event);
        event.tab = job->tab;
        event.serial = job->serial;
        event.index = job->index;
        event.version = job->version;
        event.frame_realm = job->frame_realm;
        event.kind = DECODED_BROKEN;
        ImageDecodeStatus status = IMAGE_DECODE_UNSUPPORTED;
        if (!image_needs_platform_decoder(job->bytes, job->length))
            status = image_decode(job->bytes, job->length, job->maximum_width, job->maximum_height, &event.image);
        if (status == IMAGE_DECODE_OK) {
            event.kind = DECODED_PIXELS;
        } else if (status == IMAGE_DECODE_SIZE_ONLY) {
            event.kind = DECODED_SIZE_ONLY;
        } else if (status == IMAGE_DECODE_UNSUPPORTED && browser->platform.decode_image
                   && browser->platform.decode_image(browser->platform.context, job->bytes, job->length, job->maximum_width, job->maximum_height,
                                                     &event.platform_image) == 0) {
            event.kind = DECODED_PLATFORM;
        }
        free(job);
        inbox_post_internal(browser, EVENT_IMAGE_DECODED, &event, sizeof event, NULL, 0);
        pthread_mutex_lock(&worker->lock);
    }
    pthread_mutex_unlock(&worker->lock);
    return NULL;
}

int decode_worker_start(Browser *browser)
{
    DecodeWorker *worker = &browser->decoder;
    memset(worker, 0, sizeof *worker);
    pthread_mutex_init(&worker->lock, NULL);
    pthread_cond_init(&worker->wake, NULL);
    if (pthread_create(&worker->thread, NULL, decode_main, worker) != 0)
        return -1;
    worker->started = 1;
    return 0;
}

void decode_worker_stop(Browser *browser)
{
    DecodeWorker *worker = &browser->decoder;
    if (!worker->started)
        return;
    pthread_mutex_lock(&worker->lock);
    worker->stopping = 1;
    pthread_cond_signal(&worker->wake);
    pthread_mutex_unlock(&worker->lock);
    pthread_join(worker->thread, NULL);
    while (worker->head) {
        DecodeJob *next = worker->head->next;
        free(worker->head);
        worker->head = next;
    }
    pthread_mutex_destroy(&worker->lock);
    pthread_cond_destroy(&worker->wake);
    worker->started = 0;
}

static void queue_decode(Browser *browser, uint32_t tab, uint32_t serial, uint32_t index, uint32_t version, uint32_t frame_realm,
                         const uint8_t *bytes, size_t length, uint32_t maximum_width, uint32_t maximum_height)
{
    DecodeWorker *worker = &browser->decoder;
    DecodeJob *job = malloc(sizeof *job + length);
    if (!job || !worker->started) {
        free(job);
        DecodedEvent event;
        memset(&event, 0, sizeof event);
        event.tab = tab;
        event.serial = serial;
        event.index = index;
        event.version = version;
        event.frame_realm = frame_realm;
        inbox_post_internal(browser, EVENT_IMAGE_DECODED, &event, sizeof event, NULL, 0);
        return;
    }
    job->next = NULL;
    job->tab = tab;
    job->serial = serial;
    job->index = index;
    job->version = version;
    job->frame_realm = frame_realm;
    job->maximum_width = maximum_width;
    job->maximum_height = maximum_height;
    job->length = length;
    memcpy(job->bytes, bytes, length);
    pthread_mutex_lock(&worker->lock);
    if (worker->tail)
        worker->tail->next = job;
    else
        worker->head = job;
    worker->tail = job;
    pthread_cond_signal(&worker->wake);
    pthread_mutex_unlock(&worker->lock);
}

// avif and webp only when the platform decodes them, as for documents (browser_load.c
// accept_document, #155).
static const char *accept_image(const Browser *browser)
{
    return browser->platform.decode_image ? "image/avif,image/webp,image/apng,image/*,*/*;q=0.8" : "image/apng,image/*,*/*;q=0.8";
}

static void start_image_fetches(Browser *browser, BrowserTab *tab)
{
    Document *document = tab->js ? js_tab_document(tab->js) : NULL;
    while (document && tab->image_queue_count > 0 && tab->images_in_flight < IMAGE_FETCH_PARALLELISM) {
        ImageRequest request = tab->image_queue[0];
        memmove(&tab->image_queue[0], &tab->image_queue[1], (tab->image_queue_count - 1) * sizeof *tab->image_queue);
        tab->image_queue_count--;
        uint32_t serial = js_tab_page_serial(tab->js);
        // The image's generation now (it is LOADING): an answer for an older source (script
        // changed src meanwhile) finds a newer generation and is dropped, not applied.
        uint32_t version = request.index < document->image_count ? document->images[request.index].generation : 0;
        const char *raw = document->strings + request.source_offset;
        size_t raw_length = request.source_length;
        while (raw_length > 0 && (unsigned char)raw[0] <= 0x20) {
            raw++;
            raw_length--;
        }
        while (raw_length > 0 && (unsigned char)raw[raw_length - 1] <= 0x20)
            raw_length--;
        size_t data_length = 0;
        uint8_t *data = url_data_bytes(browser->scratch, raw, raw_length, &data_length, NULL);
        if (data) {
            tab->images_in_flight++;
            queue_decode(browser, tab->id, serial, request.index, version, 0, data, data_length, request.max_width, request.max_height);
            continue;
        }
        char *url = url_resolve(browser->scratch, tab->base_url ? tab->base_url : "", raw, raw_length);
        if (!url) {
            js_tab_image_broken(tab->js, serial, request.index);
            tab->relayout_pending = 1;
            browser_request_frame(browser);
            continue;
        }
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = OWNER_IMAGE;
        spec.destination = DESTINATION_IMAGE;
        spec.send_cookies = 1;
        spec.tab = tab->id;
        spec.generation = serial;
        spec.index = request.index;
        spec.frame = ((uint64_t)request.max_width << 32) | request.max_height;
        spec.version = version;
        spec.url = url;
        spec.site = tab_current(tab) ? tab_current(tab)->url : NULL;
        spec.accept = accept_image(browser);
        if (fetch_start(browser, &spec) == 0) {
            js_tab_image_broken(tab->js, serial, request.index);
            continue;
        }
        tab->images_in_flight++;
    }
}

void tab_pump_images(Browser *browser, BrowserTab *tab, float width)
{
    // Images off for this page's site (#86): not one request, ever; they lay out as their
    // placeholders.
    if (!tab->js || !tab->images_enabled)
        return;
    Document *document = js_tab_document(tab->js);
    if (!document)
        return;
    tab->last_image_pump_top = tab->view_top;
    image_set_device_pixel_ratio(document, browser->density > 0 ? browser->density : 1);
    ImageRequest requests[32];
    float top = browser->load_all_images ? 0 : tab->view_top;
    float bottom = browser->load_all_images ? 1000000 : tab->view_bottom;
    uint32_t count = js_tab_image_requests(tab->js, &browser->metrics, browser->frame, width, top, bottom, requests, 32);
    arena_reset(browser->frame);
    if (count > 0 && tab->image_queue_count + count > tab->image_queue_capacity) {
        uint32_t capacity = tab->image_queue_capacity ? tab->image_queue_capacity : 32;
        while (capacity < tab->image_queue_count + count)
            capacity *= 2;
        ImageRequest *grown = realloc(tab->image_queue, capacity * sizeof *grown);
        if (!grown)
            return;
        tab->image_queue = grown;
        tab->image_queue_capacity = capacity;
    }
    for (uint32_t index = 0; index < count; index++)
        tab->image_queue[tab->image_queue_count++] = requests[index];
    start_image_fetches(browser, tab);
}

// Images in frames (#151): every one a frame asks for is started now. No queue and no
// parallelism cap: frames hold few images and none of them is painted (js_seam.h).
uint32_t tab_pump_frame_images(Browser *browser, BrowserTab *tab)
{
    if (!tab->js || !tab->images_enabled)
        return 0;
    JsFrameImageRequest requests[32];
    uint32_t count = js_tab_frame_image_requests(tab->js, requests, 32);
    uint32_t serial = js_tab_page_serial(tab->js);
    for (uint32_t index = 0; index < count; index++) {
        JsFrameImageRequest *request = &requests[index];
        const char *raw = request->source;
        size_t raw_length = request->request.source_length;
        while (raw_length > 0 && (unsigned char)raw[0] <= 0x20) {
            raw++;
            raw_length--;
        }
        while (raw_length > 0 && (unsigned char)raw[raw_length - 1] <= 0x20)
            raw_length--;
        size_t data_length = 0;
        uint8_t *data = url_data_bytes(browser->scratch, raw, raw_length, &data_length, NULL);
        if (data) {
            queue_decode(browser, tab->id, serial, request->request.index, request->version, request->realm, data, data_length,
                         request->request.max_width, request->request.max_height);
            continue;
        }
        char *url = url_resolve(browser->scratch, request->base, raw, raw_length);
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = OWNER_FRAME_IMAGE;
        spec.destination = DESTINATION_IMAGE;
        spec.send_cookies = 1;
        spec.tab = tab->id;
        spec.generation = request->realm;
        spec.index = request->request.index;
        spec.frame = ((uint64_t)request->request.max_width << 32) | request->request.max_height;
        spec.version = request->version;
        spec.url = url;
        spec.site = request->base;
        spec.accept = accept_image(browser);
        if (!url || fetch_start(browser, &spec) == 0)
            js_tab_frame_image_settled(tab->js, request->realm, request->request.index, request->version, NULL, NULL);
    }
    return count;
}

void tab_frame_image_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || !tab->js)
        return;
    if (answer->error || answer->status >= 400 || !answer->body) {
        js_tab_frame_image_settled(tab->js, slot->generation, slot->index, slot->version, NULL, NULL);
        tab_after_script(browser, tab);
        return;
    }
    queue_decode(browser, tab->id, js_tab_page_serial(tab->js), slot->index, slot->version, slot->generation, answer->body, answer->body_length,
                 (uint32_t)(slot->frame >> 32), (uint32_t)slot->frame);
}

void tab_reset_images(Browser *browser, BrowserTab *tab)
{
    fetch_orphan(browser, tab->id, UINT32_MAX, fetch_owner_mask(OWNER_IMAGE) | fetch_owner_mask(OWNER_FRAME_IMAGE));
    tab->image_queue_count = 0;
    tab->images_in_flight = 0;
    tab->last_image_pump_top = -1e9f;
    if (browser->platform.images_dropped) {
        browser->counters.platform_calls++;
        browser->platform.images_dropped(browser->platform.context, tab->id, NULL, 0);
    }
}

// 1 when image index still has the generation a request was made for (no src change since).
static int image_current(BrowserTab *tab, uint32_t index, uint32_t version)
{
    Document *document = tab->js ? js_tab_document(tab->js) : NULL;
    return document && index < document->image_count && document->images[index].generation == version;
}

void tab_image_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || !tab->js)
        return;
    uint32_t maximum_width = (uint32_t)(slot->frame >> 32);
    uint32_t maximum_height = (uint32_t)slot->frame;
    if (answer->error || answer->status >= 400 || !answer->body) {
        if (tab->images_in_flight > 0)
            tab->images_in_flight--;
        if (image_current(tab, slot->index, slot->version))
            js_tab_image_broken(tab->js, slot->generation, slot->index);
        tab->relayout_pending = 1;
        browser_request_frame(browser);
        start_image_fetches(browser, tab);
        return;
    }
    queue_decode(browser, tab->id, slot->generation, slot->index, slot->version, 0, answer->body, answer->body_length, maximum_width, maximum_height);
}

void tab_image_decoded(Browser *browser, const uint8_t *payload, size_t length)
{
    (void)length;
    DecodedEvent event;
    memcpy(&event, payload, sizeof event);
    BrowserTab *tab = browser_find_tab(browser, event.tab);
    if (!tab || !tab->js || !js_tab_document(tab->js)) {
        image_decoded_free(&event.image);
        if (event.kind == DECODED_PLATFORM && browser->platform.image_discard)
            browser->platform.image_discard(browser->platform.context, event.platform_image.handle);
        return;
    }
    if (event.frame_realm) {
        // A frame's image: only its size and its event matter (js_seam.h), so a platform-decoded
        // bitmap goes back at once.
        uint32_t platform_size[4] = {event.platform_image.pixel_width, event.platform_image.pixel_height, event.platform_image.natural_width,
                                     event.platform_image.natural_height};
        if (event.kind == DECODED_PLATFORM && browser->platform.image_discard)
            browser->platform.image_discard(browser->platform.context, event.platform_image.handle);
        if (event.serial != js_tab_page_serial(tab->js)) {
            image_decoded_free(&event.image);
        } else {
            int has_size = event.kind == DECODED_PIXELS || event.kind == DECODED_SIZE_ONLY;
            js_tab_frame_image_settled(tab->js, event.frame_realm, event.index, event.version, has_size ? &event.image : NULL,
                                       event.kind == DECODED_PLATFORM ? platform_size : NULL);
        }
        tab_after_script(browser, tab);
        return;
    }
    if (tab->images_in_flight > 0)
        tab->images_in_flight--;
    Document *document = js_tab_document(tab->js);
    if (event.serial == js_tab_page_serial(tab->js) && !image_current(tab, event.index, event.version)) {
        // Script changed this image's source while the old one decoded: the newer request
        // answers for it. Applying this one would mark it broken or show the old picture.
        image_decoded_free(&event.image);
        if (event.kind == DECODED_PLATFORM && browser->platform.image_discard)
            browser->platform.image_discard(browser->platform.context, event.platform_image.handle);
        start_image_fetches(browser, tab);
        return;
    }
    if (event.kind == DECODED_PIXELS || event.kind == DECODED_SIZE_ONLY) {
        if (js_tab_image_install(tab->js, event.serial, event.index, &event.image) && event.index < document->image_count) {
            PageImage *image = &document->images[event.index];
            if (image->state == IMAGE_DECODED && image->pixels) {
                // Every tab's bitmaps, not only the shown one's: the skin keeps them per tab, and
                // C keeps no copy after this.
                if (browser->platform.image_ready) {
                    browser->counters.platform_calls++;
                    browser->platform.image_ready(browser->platform.context, tab->id, event.index, image->pixels, image->pixel_width,
                                                  image->pixel_height, 0);
                }
                // The skin made its bitmap from the pixels (or keeps none): C's copy goes.
                image_uploaded(document, event.index);
            }
        }
    } else if (event.kind == DECODED_PLATFORM) {
        PlatformImage *made = &event.platform_image;
        int installed = js_tab_image_install_platform(tab->js, event.serial, event.index, made->pixel_width, made->pixel_height,
                                                      made->natural_width, made->natural_height);
        if (installed && browser->platform.image_ready) {
            browser->counters.platform_calls++;
            browser->platform.image_ready(browser->platform.context, tab->id, event.index, NULL, made->pixel_width, made->pixel_height,
                                          made->handle);
        } else if (browser->platform.image_discard) {
            browser->platform.image_discard(browser->platform.context, made->handle);
        }
    } else {
        js_tab_image_broken(tab->js, event.serial, event.index);
    }
    uint32_t evicted[256];
    uint32_t count = image_take_evicted(document, evicted, 256);
    if (count > 0 && browser->platform.images_dropped) {
        browser->counters.platform_calls++;
        browser->platform.images_dropped(browser->platform.context, tab->id, evicted, count);
    }
    tab->relayout_pending = 1;
    browser_request_frame(browser);
    start_image_fetches(browser, tab);
}
