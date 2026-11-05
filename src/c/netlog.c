// The network log (#112): every request a tab's page makes, as the fetch layer saw it, kept for the
// tab.network view, about:network and network.export's HAR file. browser_internal.h has the types
// and the caps; NOTES.md "#112" the reasons.
//
// The fetch layer calls the net_* hooks with the slot it is handling; a slot carries its record's id,
// never a pointer, because a record can leave the ring (the caps, network.clear, a new page) while
// its request is still in flight: the hook then finds nothing and does nothing.
//
// What the core cannot know is said rather than guessed: DNS, connect and TLS times are the
// platform's (the Platform interface reports none of them), and the size on the wire is known only
// when an encoded answer states its Content-Length (the platforms decompress).
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser_internal.h"
#include "panels.h"

static const char *const type_names[NET_TYPE_COUNT] = {
    "other", "document", "frame", "style", "script", "module", "image", "fetch", "xhr", "sync-xhr", "eventsource", "media", "worker", "download",
};

// ---- the ring ----------------------------------------------------------------------------------------

static void record_free(NetLog *log, NetRecord *record)
{
    free(record->method);
    free(record->url);
    free(record->final_url);
    free(record->initiator);
    free(record->mime);
    free(record->error);
    free(record->request_headers);
    free(record->response_headers);
    free(record->body);
    log->text_bytes -= record->text_bytes;
    log->body_bytes -= record->body_length;
    memset(record, 0, sizeof *record);
}

static NetRecord *record_at(NetLog *log, uint32_t position)
{
    return &log->records[(log->first + position) % NET_RECORDS];
}

static void drop_oldest(NetLog *log)
{
    record_free(log, record_at(log, 0));
    log->first = (log->first + 1) % NET_RECORDS;
    log->count--;
    log->dropped++;
}

void net_clear(BrowserTab *tab)
{
    NetLog *log = &tab->net;
    while (log->count > 0) {
        drop_oldest(log);
    }
    log->dropped = 0;
    free(log->records);
    log->records = NULL;
    log->first = 0;
}

static NetRecord *find(NetLog *log, uint32_t id)
{
    if (!log->records || log->count == 0 || id == 0)
        return NULL;
    uint32_t oldest = record_at(log, 0)->id;
    if (id < oldest || id - oldest >= log->count)
        return NULL;
    NetRecord *record = record_at(log, id - oldest);
    return record->id == id ? record : NULL;
}

static NetRecord *record_of(Browser *browser, FetchSlot *slot, NetLog **log)
{
    if (!slot->net_record)
        return NULL;
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab)
        return NULL;
    *log = &tab->net;
    return find(&tab->net, slot->net_record);
}

// A copy counted against the text cap; the oldest records go while the log is over it (never the
// one being written: it is the newest).
static char *keep_text(NetLog *log, NetRecord *record, const char *text, size_t length, size_t limit)
{
    if (!text)
        return NULL;
    if (length > limit) {
        length = limit;
        record->truncated = 1;
    }
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length);
    copy[length] = 0;
    record->text_bytes += length + 1;
    log->text_bytes += length + 1;
    while (log->text_bytes > NET_TEXT_BYTES && log->count > 1 && record_at(log, 0) != record)
        drop_oldest(log);
    return copy;
}

static void replace_text(NetLog *log, NetRecord *record, char **field, const char *text, size_t length, size_t limit)
{
    if (*field) {
        size_t old = strlen(*field) + 1;
        record->text_bytes -= old;
        log->text_bytes -= old;
        free(*field);
    }
    *field = keep_text(log, record, text, length, limit);
}

static uint8_t type_of(const FetchSpec *spec)
{
    if (spec->net_type)
        return spec->net_type;
    switch (spec->owner) {
    case OWNER_DOCUMENT:
        return NET_TYPE_DOCUMENT;
    case OWNER_FRAME_DOCUMENT:
        return NET_TYPE_FRAME;
    case OWNER_SHEET:
    case OWNER_FRAME_SHEET:
        return NET_TYPE_STYLE;
    case OWNER_SCRIPT:
    case OWNER_FRAME_SCRIPT:
        return NET_TYPE_SCRIPT;
    case OWNER_IMAGE:
    case OWNER_FRAME_IMAGE:
        return NET_TYPE_IMAGE;
    case OWNER_NET:
        return NET_TYPE_FETCH;
    case OWNER_STREAM:
        return NET_TYPE_FETCH;
    case OWNER_BLOCKING:
        return spec->destination == DESTINATION_SCRIPT ? NET_TYPE_MODULE : NET_TYPE_SYNC_XHR;
    case OWNER_DOWNLOAD:
        return NET_TYPE_DOWNLOAD;
    default:
        return NET_TYPE_OTHER;
    }
}

void net_begin(Browser *browser, FetchSlot *slot, const FetchSpec *spec)
{
    BrowserTab *tab = browser_find_tab(browser, spec->tab);
    if (!tab)
        return;
    NetLog *log = &tab->net;
    uint8_t type = type_of(spec);
    // A new page's document starts a new list, as the page's own view of its requests does.
    if (type == NET_TYPE_DOCUMENT)
        net_clear(tab);
    if (!log->records) {
        log->records = calloc(NET_RECORDS, sizeof *log->records);
        if (!log->records)
            return;
    }
    if (log->count == NET_RECORDS)
        drop_oldest(log);
    NetRecord *record = record_at(log, log->count);
    memset(record, 0, sizeof *record);
    log->count++;
    record->id = ++log->next_id;
    record->request = spec->index;
    record->type = type;
    record->wire = -1;
    record->wall_ms = browser_wall(browser);
    record->queued_ms = browser_now(browser);
    const char *method = spec->method ? spec->method : spec->body ? "POST" : "GET";
    record->method = keep_text(log, record, method, strlen(method), 32);
    record->url = keep_text(log, record, spec->url, strlen(spec->url), 8192);
    const char *initiator = spec->initiator;
    if (!initiator) {
        initiator = type == NET_TYPE_DOCUMENT ? "navigation"
                    : type == NET_TYPE_STYLE || type == NET_TYPE_SCRIPT || type == NET_TYPE_IMAGE || type == NET_TYPE_FRAME
                        ? "parser"
                        : "";
    }
    record->initiator = keep_text(log, record, initiator, strlen(initiator), 2048);
    slot->net_record = record->id;
}

void net_sent(Browser *browser, FetchSlot *slot, const char *method, const char *headers, size_t headers_length)
{
    NetLog *log = NULL;
    NetRecord *record = record_of(browser, slot, &log);
    if (!record)
        return;
    if (record->sent_ms == 0)
        record->sent_ms = browser_now(browser);
    else {
        // A redirect hop: the URL and method it went to.
        record->redirects++;
        replace_text(log, record, &record->final_url, slot->url, strlen(slot->url), 8192);
        replace_text(log, record, &record->method, method, strlen(method), 32);
    }
    replace_text(log, record, &record->request_headers, headers, headers_length, NET_HEADER_BYTES);
    record->request_headers_length = record->request_headers ? strlen(record->request_headers) : 0;
}

// network_ms is when the platform's network side posted the event (0: the core made this
// event up itself, so now is right). A core stuck in a long script handles the event late; the
// time the reply took is not the time it waited in the queue (#183 Q2, #185).
void net_head(Browser *browser, FetchSlot *slot, int status, const char *headers, size_t headers_length, int64_t network_ms)
{
    NetLog *log = NULL;
    NetRecord *record = record_of(browser, slot, &log);
    if (!record)
        return;
    record->status = status;
    record->head_ms = network_ms && network_ms >= record->queued_ms ? network_ms : browser_now(browser);
    replace_text(log, record, &record->response_headers, headers, headers_length, NET_HEADER_BYTES);
    record->response_headers_length = record->response_headers ? strlen(record->response_headers) : 0;
    size_t length = 0;
    const char *type = fetch_header_value(headers, headers_length, "content-type", &length);
    size_t mime_length = 0;
    while (type && mime_length < length && type[mime_length] != ';' && type[mime_length] != ' ')
        mime_length++;
    replace_text(log, record, &record->mime, type ? type : "", type ? mime_length : 0, 200);
    // The size on the wire is the platform's to know; an encoded answer's Content-Length says it.
    size_t encoding_length = 0;
    const char *encoding = fetch_header_value(headers, headers_length, "content-encoding", &encoding_length);
    const char *content_length = fetch_header_value(headers, headers_length, "content-length", &length);
    int identity = !encoding || (encoding_length == 8 && memcmp(encoding, "identity", 8) == 0);
    record->wire = -1;
    if (content_length && length < 20) {
        char number[24];
        memcpy(number, content_length, length);
        number[length] = 0;
        record->wire = strtoll(number, NULL, 10);
        if (identity)
            record->wire = -1;  // the received count is the same number
    }
}

// Bodies are kept while someone looks: a network view built rows for this tab lately, or the
// tab's network.bodies switch is on.
static int capturing(Browser *browser, BrowserTab *tab)
{
    if (tab->net.view_ms && browser_now(browser) - tab->net.view_ms < NET_VIEW_MS)
        return 1;
    return config_switch(browser->config, CONFIG_NETWORK_BODIES, tab->id, NULL);
}

void net_body(Browser *browser, FetchSlot *slot, const uint8_t *bytes, size_t length)
{
    NetLog *log = NULL;
    NetRecord *record = record_of(browser, slot, &log);
    if (!record || length == 0)
        return;
    record->received += length;
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || !capturing(browser, tab) || record->body_length >= NET_BODY_PREVIEW)
        return;
    size_t room = NET_BODY_PREVIEW - record->body_length;
    size_t take = length < room ? length : room;
    if (take < length)
        record->truncated = 1;
    // The body store's own cap: the oldest records' bodies go first (the records stay).
    for (uint32_t position = 0; log->body_bytes + take > NET_BODY_BYTES && position < log->count; position++) {
        NetRecord *old = record_at(log, position);
        if (old == record || !old->body)
            continue;
        log->body_bytes -= old->body_length;
        free(old->body);
        old->body = NULL;
        old->body_length = 0;
    }
    if (log->body_bytes + take > NET_BODY_BYTES)
        return;
    uint8_t *grown = realloc(record->body, record->body_length + take);
    if (!grown)
        return;
    memcpy(grown + record->body_length, bytes, take);
    record->body = grown;
    record->body_length += (uint32_t)take;
    log->body_bytes += take;
}

void net_end(Browser *browser, FetchSlot *slot, int cancelled, const char *error, int64_t network_ms)
{
    NetLog *log = NULL;
    NetRecord *record = record_of(browser, slot, &log);
    slot->net_record = 0;
    if (!record || record->done_ms)
        return;
    int64_t now = browser_now(browser);
    record->done_ms = network_ms && network_ms >= record->head_ms && network_ms >= record->queued_ms ? network_ms : now;
    record->seen_ms = now > record->done_ms ? now : record->done_ms;
    record->cancelled |= (uint8_t)(cancelled != 0);
    if (error)
        replace_text(log, record, &record->error, error, strlen(error), 1024);
}

void net_note_blocked(Browser *browser, BrowserTab *tab, uint32_t request)
{
    (void)browser;
    NetLog *log = &tab->net;
    // The newest record with that request id (ids are the page's, reused by a later page only
    // after a navigation cleared the log).
    for (uint32_t position = log->count; position > 0; position--) {
        NetRecord *record = record_at(log, position - 1);
        if (record->request == request && (record->type == NET_TYPE_FETCH || record->type == NET_TYPE_XHR || record->type == NET_TYPE_EVENTSOURCE)) {
            record->blocked = 1;
            return;
        }
    }
}

// ---- rows ----------------------------------------------------------------------------------------------

static void format_size(char *text, size_t capacity, uint64_t bytes)
{
    if (bytes < 1024)
        snprintf(text, capacity, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024)
        snprintf(text, capacity, "%.1f KB", (double)bytes / 1024.0);
    else
        snprintf(text, capacity, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

static int is_secret(const char *name, size_t length)
{
    static const char *const secrets[] = {"cookie", "set-cookie", "authorization", "proxy-authorization"};
    for (size_t index = 0; index < sizeof secrets / sizeof secrets[0]; index++) {
        size_t secret_length = strlen(secrets[index]);
        if (length != secret_length)
            continue;
        size_t at = 0;
        while (at < length && (name[at] | 0x20) == secrets[index][at])
            at++;
        if (at == length)
            return 1;
    }
    return 0;
}

static const char *status_word(const NetRecord *record)
{
    if (record->blocked)
        return "blocked (CORS)";
    if (record->cancelled)
        return "cancelled";
    if (record->error)
        return "failed";
    if (record->done_ms == 0)
        return record->head_ms ? "receiving" : "pending";
    return NULL;
}

// One word of the filter: "type:script", "status:404", "status:4xx", "status:failed" (also
// blocked, cancelled, pending), or text the URL must contain.
static int matches_word(const NetRecord *record, const char *word, size_t length)
{
    if (length > 5 && memcmp(word, "type:", 5) == 0) {
        const char *name = type_names[record->type];
        return strlen(name) >= length - 5 && memcmp(name, word + 5, length - 5) == 0;
    }
    if (length > 7 && memcmp(word, "status:", 7) == 0) {
        const char *want = word + 7;
        size_t want_length = length - 7;
        const char *state = status_word(record);
        if (state && strlen(state) >= want_length && memcmp(state, want, want_length) == 0)
            return 1;
        char code[8];
        snprintf(code, sizeof code, "%d", record->status);
        if (want_length != 3 || record->status == 0)
            return 0;
        for (size_t at = 0; at < 3; at++) {
            if (want[at] != 'x' && want[at] != code[at])
                return 0;
        }
        return 1;
    }
    const char *url = record->final_url ? record->final_url : record->url ? record->url : "";
    if (!url)
        return 0;
    size_t url_length = strlen(url);
    for (size_t at = 0; at + length <= url_length; at++) {
        if (memcmp(url + at, word, length) == 0)
            return 1;
    }
    return 0;
}

static int matches(const NetRecord *record, const char *filter)
{
    const char *at = filter;
    while (*at) {
        while (*at == ' ')
            at++;
        size_t length = 0;
        while (at[length] && at[length] != ' ')
            length++;
        if (length && !matches_word(record, at, length))
            return 0;
        at += length;
    }
    return 1;
}

// A header block as rows; the values that are credentials are a row of their own to open, so a
// screenshot of the view shows that they are there but not what they are.
static void header_rows(RowSink *sink, const char *headers, size_t length)
{
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && headers[end] != '\n')
            end++;
        size_t colon = at;
        while (colon < end && headers[colon] != ':')
            colon++;
        if (colon < end) {
            size_t value = colon + 1;
            while (value < end && headers[value] == ' ')
                value++;
            size_t value_end = end;
            if (value_end > value && headers[value_end - 1] == '\r')
                value_end--;
            if (is_secret(headers + at, colon - at)) {
                // Keyed by its offset in the block: two Set-Cookie lines open one at a time.
                int open = row_open_id(sink, ROW_TEXT, 0, (uint64_t)at, "", "(hidden: open to show)");
                Row *row = row_last(sink);
                if (row)
                    row->name = row_format(sink, "%.*s", (int)(colon - at), headers + at);
                if (open)
                    row_leaf_named(sink, ROW_CODE, 0, "", "%.*s", (int)(value_end - value), headers + value);
                row_close(sink);
            } else {
                row_leaf_named(sink, ROW_CODE, 0, "", "%.*s: %.*s", (int)(colon - at), headers + at, (int)(value_end - value), headers + value);
            }
        }
        at = end + 1;
    }
}

static void timing_value(char *text, size_t capacity, int64_t from, int64_t to)
{
    if (from && to && to >= from)
        snprintf(text, capacity, "%lld ms", (long long)(to - from));
    else
        snprintf(text, capacity, "-");
}

// The waterfall: the record's span in the whole list's [start, end], 24 characters: '.' waiting
// for the head, '=' receiving. text holds 2 * 24 + 1 bytes.
static void waterfall(char *text, const NetRecord *record, int64_t start, int64_t end, int64_t now)
{
    enum { WIDTH = 24 };
    double span = end > start ? (double)(end - start) : 1.0;
    int64_t done = record->done_ms ? record->done_ms : now;
    int64_t head = record->head_ms ? record->head_ms : done;
    int begin = (int)((double)(record->queued_ms - start) / span * WIDTH);
    int middle = (int)((double)(head - start) / span * WIDTH);
    int finish = (int)((double)(done - start) / span * WIDTH);
    if (begin >= WIDTH)
        begin = WIDTH - 1;
    // Blanks are no-break spaces (two UTF-8 bytes): about:network's HTML would fold ordinary ones.
    size_t used = 0;
    for (int at = 0; at < WIDTH; at++) {
        if (at < begin || at > finish) {
            text[used++] = (char)0xC2;
            text[used++] = (char)0xA0;
        } else {
            text[used++] = at < middle ? '.' : '=';
        }
    }
    text[used] = 0;
}

void net_rows(RowSink *sink, const SourceContext *context)
{
    BrowserTab *tab = context->tab;
    Browser *browser = context->browser;
    NetLog *log = &tab->net;
    log->view_ms = browser_now(browser);
    const char *filter = context->filter && context->filter[0] ? context->filter : browser->net_filter;
    int64_t now = browser_now(browser);
    int64_t start = 0;
    int64_t end = 0;
    uint64_t received = 0;
    uint32_t shown = 0;
    for (uint32_t position = 0; position < log->count; position++) {
        const NetRecord *record = record_at(log, position);
        if (!matches(record, filter))
            continue;
        shown++;
        received += record->received;
        if (!start || record->queued_ms < start)
            start = record->queued_ms;
        int64_t done = record->done_ms ? record->done_ms : now;
        if (done > end)
            end = done;
    }
    char size[32];
    format_size(size, sizeof size, received);
    row_leaf(sink, ROW_TEXT, 0, "requests", "%u shown of %u%s, %s received, %lld ms", shown, log->count, filter[0] ? " (filtered)" : "", size,
             (long long)(end > start ? end - start : 0));
    if (filter[0])
        row_leaf(sink, ROW_CODE, 0, "filter", "%s", filter);
    if (log->dropped)
        row_leaf(sink, ROW_NOTE, 0, "Older requests left the log: it keeps 512 and 2 MB of text a tab.", NULL);
    row_leaf(sink, ROW_NOTE, 0,
             capturing(browser, tab) ? "Bodies are kept while this view is open (64 KB each)." : "Bodies are not kept (network.bodies on keeps them).",
             NULL);
    for (uint32_t position = 0; position < log->count; position++) {
        const NetRecord *record = record_at(log, position);
        if (!matches(record, filter))
            continue;
        const char *url = record->final_url ? record->final_url : record->url ? record->url : "";
        const char *state = status_word(record);
        char status[32];
        if (state)
            snprintf(status, sizeof status, "%s", state);
        else
            snprintf(status, sizeof status, "%d", record->status);
        char bar[64];
        waterfall(bar, record, start, end, now);
        format_size(size, sizeof size, record->received);
        int64_t done = record->done_ms ? record->done_ms : now;
        int failed = record->error || record->blocked || record->status >= 400;
        char late[32] = "";
        if (record->done_ms && record->seen_ms - record->done_ms > NET_SEEN_LATE_MS)
            snprintf(late, sizeof late, " (seen +%lld ms)", (long long)(record->seen_ms - record->done_ms));
        int open = row_open_id(sink, failed ? ROW_GONE : ROW_CODE, 0, record->id, "", "%s %s %s %lld ms%s |%s|", status, type_names[record->type], size,
                               (long long)(done - record->queued_ms), late, bar);
        Row *row = row_last(sink);
        if (row)
            row->name = row_format(sink, "%s %.200s", record->method ? record->method : "GET", url);
        if (open) {
            row_leaf(sink, ROW_CODE, 0, "url", "%s", record->url ? record->url : "");
            if (record->final_url)
                row_leaf(sink, ROW_CODE, 0, "final url", "%s (%u redirect%s)", record->final_url, record->redirects, record->redirects == 1 ? "" : "s");
            row_leaf(sink, ROW_TEXT, 0, "type", "%s%s%s", type_names[record->type], record->mime && record->mime[0] ? ", " : "",
                     record->mime ? record->mime : "");
            row_leaf(sink, ROW_CODE, 0, "initiator", "%s", record->initiator && record->initiator[0] ? record->initiator : "(not known)");
            if (record->error)
                row_leaf(sink, ROW_GONE, 0, "error", "%s", record->error);
            if (record->blocked)
                row_leaf(sink, ROW_GONE, 0, "error", "the answer came; CORS kept it from the page (no Access-Control-Allow-Origin for it)");
            if (record->cancelled)
                row_leaf(sink, ROW_NOTE, 0, "Its owner stopped it (abort, close, the page or load went away).", NULL);
            char wire[48] = "not known (decoded by the platform)";
            if (record->wire >= 0)
                format_size(wire, sizeof wire, (uint64_t)record->wire);
            else if (record->done_ms && record->received)
                snprintf(wire, sizeof wire, "%s", size);
            row_leaf(sink, ROW_NUMBER, 0, "size", "%s received, %s on the wire", size, wire);
            row_leaf(sink, ROW_TEXT, 0, "cache", "%s",
                     record->status == 304 ? "revalidated: 304 Not Modified" : "none (the core keeps no HTTP cache; scripts' compiled code: about:scriptcache)");
            if (row_open(sink, ROW_TEXT, ROW_OPEN_BY_DEFAULT, "timing", "%lld ms%s", (long long)(done - record->queued_ms), late)) {
                char value[32];
                timing_value(value, sizeof value, record->queued_ms, record->sent_ms);
                row_leaf(sink, ROW_NUMBER, 0, "queued", "%s", value);
                row_leaf(sink, ROW_NOTE, 0, "DNS, connect, TLS: the platform's, not reported to the core.", NULL);
                timing_value(value, sizeof value, record->sent_ms, record->head_ms);
                row_leaf(sink, ROW_NUMBER, 0, "sent to first byte", "%s", value);
                timing_value(value, sizeof value, record->head_ms, record->done_ms);
                row_leaf(sink, ROW_NUMBER, 0, "receiving", "%s", value);
                if (late[0])
                    row_leaf(sink, ROW_NOTE, 0, "The times above are when the network side had each piece. The core handled the end later: it was busy (a long script task).", NULL);
            }
            row_close(sink);
            if (row_open(sink, ROW_TEXT, 0, "request headers", "%zu bytes", record->request_headers_length)) {
                header_rows(sink, record->request_headers ? record->request_headers : "", record->request_headers_length);
            }
            row_close(sink);
            if (row_open(sink, ROW_TEXT, 0, "response headers", "%zu bytes", record->response_headers_length)) {
                header_rows(sink, record->response_headers ? record->response_headers : "", record->response_headers_length);
            }
            row_close(sink);
            if (record->body_length) {
                if (row_open(sink, ROW_TEXT, 0, "body", "%u bytes kept%s", record->body_length, record->truncated ? " (cut)" : "")) {
                    // Text as lines; anything else as hex, 16 bytes a row.
                    int text = 1;
                    for (uint32_t at = 0; at < record->body_length && text; at++) {
                        uint8_t byte = record->body[at];
                        text = byte >= 0x20 || byte == '\n' || byte == '\r' || byte == '\t';
                    }
                    uint32_t at = 0;
                    for (uint32_t line = 0; at < record->body_length && line < 400; line++) {
                        if (text) {
                            uint32_t end = at;
                            while (end < record->body_length && record->body[end] != '\n' && end - at < 200)
                                end++;
                            row_leaf_named(sink, ROW_CODE, 0, "", "%.*s", (int)(end - at), (const char *)record->body + at);
                            at = end < record->body_length && record->body[end] == '\n' ? end + 1 : end;
                        } else {
                            char hex[64];
                            size_t used = 0;
                            for (uint32_t byte = at; byte < at + 16 && byte < record->body_length; byte++)
                                used += (size_t)snprintf(hex + used, sizeof hex - used, "%02x ", record->body[byte]);
                            row_leaf_named(sink, ROW_CODE, 0, "", "%08x  %s", at, hex);
                            at += 16;
                        }
                    }
                }
                row_close(sink);
            }
        }
        row_close(sink);
    }
}

// ---- HAR 1.2 ---------------------------------------------------------------------------------------------

typedef struct Text {
    char *bytes;
    size_t length;
    size_t capacity;
    int failed;
} Text;

static void text_add(Text *text, const char *bytes, size_t length)
{
    if (text->failed)
        return;
    if (text->length + length + 1 > text->capacity) {
        size_t capacity = text->capacity ? text->capacity * 2 : 65536;
        while (capacity < text->length + length + 1)
            capacity *= 2;
        char *grown = realloc(text->bytes, capacity);
        if (!grown) {
            text->failed = 1;
            return;
        }
        text->bytes = grown;
        text->capacity = capacity;
    }
    memcpy(text->bytes + text->length, bytes, length);
    text->length += length;
    text->bytes[text->length] = 0;
}

// A string literal, its length from sizeof: counted by hand once, wrong once.
#define text_literal(text, literal) text_add((text), (literal), sizeof(literal) - 1)

static void text_format(Text *text, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void text_format(Text *text, const char *format, ...)
{
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (written > 0)
        text_add(text, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
}

// A JSON string: quotes, backslashes and control characters escaped; UTF-8 passes through.
static void text_string(Text *text, const char *bytes, size_t length)
{
    text_literal(text, "\"");
    size_t run = 0;
    for (size_t at = 0; at < length; at++) {
        unsigned char character = (unsigned char)bytes[at];
        if (character >= 0x20 && character != '"' && character != '\\')
            continue;
        text_add(text, bytes + run, at - run);
        char escape[8];
        if (character == '"' || character == '\\')
            snprintf(escape, sizeof escape, "\\%c", character);
        else if (character == '\n')
            snprintf(escape, sizeof escape, "\\n");
        else
            snprintf(escape, sizeof escape, "\\u%04x", character);
        text_add(text, escape, strlen(escape));
        run = at + 1;
    }
    text_add(text, bytes + run, length - run);
    text_literal(text, "\"");
}

static void har_headers(Text *text, const char *headers, size_t length, int redact)
{
    text_literal(text, "[");
    int first = 1;
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && headers[end] != '\n')
            end++;
        size_t colon = at;
        while (colon < end && headers[colon] != ':')
            colon++;
        if (colon < end) {
            size_t value = colon + 1;
            while (value < end && headers[value] == ' ')
                value++;
            size_t value_end = end;
            if (value_end > value && headers[value_end - 1] == '\r')
                value_end--;
            if (first)
                text_literal(text, "{\"name\":");
            else
                text_literal(text, ",{\"name\":");
            text_string(text, headers + at, colon - at);
            text_literal(text, ",\"value\":");
            if (redact && is_secret(headers + at, colon - at))
                text_string(text, "(redacted)", 10);
            else
                text_string(text, headers + value, value_end - value);
            text_literal(text, "}");
            first = 0;
        }
        at = end + 1;
    }
    text_literal(text, "]");
}

static void iso_time(char *text, size_t capacity, int64_t wall_ms)
{
    time_t seconds = (time_t)(wall_ms / 1000);
    struct tm parts;
#ifdef _WIN32
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    snprintf(text, capacity, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min,
             parts.tm_sec, (int)(wall_ms % 1000));
}

static void base64(Text *text, const uint8_t *bytes, size_t length)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char group[4];
    for (size_t at = 0; at < length; at += 3) {
        uint32_t value = (uint32_t)bytes[at] << 16;
        if (at + 1 < length)
            value |= (uint32_t)bytes[at + 1] << 8;
        if (at + 2 < length)
            value |= bytes[at + 2];
        group[0] = alphabet[(value >> 18) & 63];
        group[1] = alphabet[(value >> 12) & 63];
        group[2] = at + 1 < length ? alphabet[(value >> 6) & 63] : '=';
        group[3] = at + 2 < length ? alphabet[value & 63] : '=';
        text_add(text, group, 4);
    }
}

char *net_har(Browser *browser, BrowserTab *tab, int redact, size_t *length)
{
    Text text = {0};
    NetLog *log = &tab->net;
    text_literal(&text, "{\"log\":{\"version\":\"1.2\",\"creator\":{\"name\":\"browser\",\"version\":");
    text_string(&text, browser->build_label, strlen(browser->build_label));
    text_literal(&text, "},\"entries\":[");
    int64_t now = browser_now(browser);
    for (uint32_t position = 0; position < log->count; position++) {
        const NetRecord *record = record_at(log, position);
        char started[40];
        iso_time(started, sizeof started, record->wall_ms);
        int64_t done = record->done_ms ? record->done_ms : now;
        text_format(&text, "%s{\"startedDateTime\":\"%s\",\"time\":%lld,\"request\":{\"method\":", position ? "," : "", started,
                    (long long)(done - record->queued_ms));
        text_string(&text, record->method ? record->method : "GET", strlen(record->method ? record->method : "GET"));
        text_literal(&text, ",\"url\":");
        const char *url = record->final_url ? record->final_url : record->url ? record->url : "";
        text_string(&text, url, strlen(url));
        text_literal(&text, ",\"httpVersion\":\"HTTP/1.1\",\"cookies\":[],\"headers\":");
        har_headers(&text, record->request_headers ? record->request_headers : "", record->request_headers_length, redact);
        text_format(&text, ",\"queryString\":[],\"headersSize\":-1,\"bodySize\":-1},\"response\":{\"status\":%d,\"statusText\":\"\",", record->status);
        text_literal(&text, "\"httpVersion\":\"HTTP/1.1\",\"cookies\":[],\"headers\":");
        har_headers(&text, record->response_headers ? record->response_headers : "", record->response_headers_length, redact);
        text_format(&text, ",\"content\":{\"size\":%llu,\"mimeType\":", (unsigned long long)record->received);
        text_string(&text, record->mime ? record->mime : "", record->mime ? strlen(record->mime) : 0);
        if (record->body_length) {
            text_literal(&text, ",\"encoding\":\"base64\",\"text\":\"");
            base64(&text, record->body, record->body_length);
            text_literal(&text, "\"");
            if (record->body_length < record->received)
                text_literal(&text, ",\"comment\":\"the first 64 KB only\"");
        }
        text_literal(&text, "},\"redirectURL\":\"\",\"headersSize\":-1,");
        text_format(&text, "\"bodySize\":%lld},\"cache\":{},", (long long)(record->wire >= 0 ? record->wire : -1));
        // The phases the core sees. HAR wants blocked/dns/connect/ssl as -1 when not known.
        int64_t send = record->sent_ms ? record->sent_ms - record->queued_ms : 0;
        int64_t wait = record->head_ms && record->sent_ms ? record->head_ms - record->sent_ms : -1;
        int64_t receive = record->done_ms && record->head_ms ? record->done_ms - record->head_ms : -1;
        text_format(&text, "\"timings\":{\"blocked\":-1,\"dns\":-1,\"connect\":-1,\"ssl\":-1,\"send\":%lld,\"wait\":%lld,\"receive\":%lld},",
                    (long long)send, (long long)wait, (long long)receive);
        text_format(&text, "\"_resourceType\":\"%s\",\"_initiator\":", type_names[record->type]);
        text_string(&text, record->initiator ? record->initiator : "", record->initiator ? strlen(record->initiator) : 0);
        if (record->error || record->blocked || record->cancelled) {
            const char *error = record->error ? record->error : record->blocked ? "blocked by CORS" : "cancelled";
            text_literal(&text, ",\"_error\":");
            text_string(&text, error, strlen(error));
        }
        text_literal(&text, "}");
    }
    text_literal(&text, "]}}\n");
    if (text.failed) {
        free(text.bytes);
        return NULL;
    }
    *length = text.length;
    return text.bytes;
}
