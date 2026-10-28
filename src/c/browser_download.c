// Downloads (#134): the core's list and the path from an answer to a file. Which answers are
// downloads and what they are called is download.c; the file itself is the platform's
// (download_open / write / close), or, on a platform without those (Android today), one
// download() call with the whole body at the end.
//
// A navigation's answer becomes a download at its head (browser_fetch.c: documents stream), so
// a large file goes to disk piece by piece and the page on screen stays. <a download href=...>
// starts one here directly (download_fetch). Downloads belong to no tab: closing the tab that
// started one does not stop it.
#include "browser_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "download.h"
#include "error_log.h"

static void copy_text(char *out, size_t capacity, const char *text, size_t length)
{
    if (length >= capacity)
        length = capacity - 1;
    memcpy(out, text, length);
    out[length] = 0;
}

BrowserDownload *download_find(Browser *browser, uint32_t id)
{
    for (uint32_t index = 0; index < browser->download_count; index++) {
        if (browser->downloads[index].id == id)
            return &browser->downloads[index];
    }
    return NULL;
}

// A new entry at the end; the oldest finished one goes when the list is full (an active one is
// never dropped: past the limit with all active, the new one is refused).
static BrowserDownload *new_entry(Browser *browser)
{
    if (browser->download_count == DOWNLOAD_LIST_LIMIT) {
        uint32_t oldest = UINT32_MAX;
        for (uint32_t index = 0; index < browser->download_count; index++) {
            if (browser->downloads[index].state != DOWNLOAD_ACTIVE) {
                oldest = index;
                break;
            }
        }
        if (oldest == UINT32_MAX)
            return NULL;
        free(browser->downloads[oldest].buffer);
        memmove(browser->downloads + oldest, browser->downloads + oldest + 1, (browser->download_count - oldest - 1) * sizeof *browser->downloads);
        browser->download_count--;
    }
    if (browser->download_count == browser->download_capacity) {
        uint32_t capacity = browser->download_capacity ? browser->download_capacity * 2 : 8;
        BrowserDownload *grown = realloc(browser->downloads, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        browser->downloads = grown;
        browser->download_capacity = capacity;
    }
    BrowserDownload *entry = &browser->downloads[browser->download_count++];
    memset(entry, 0, sizeof *entry);
    entry->id = ++browser->next_download_id;
    entry->started_ms = browser_wall(browser);
    return entry;
}

static void fail(Browser *browser, BrowserDownload *entry, const char *error)
{
    if (entry->state != DOWNLOAD_ACTIVE)
        return;
    entry->state = DOWNLOAD_FAILED;
    entry->ended_ms = browser_wall(browser);
    snprintf(entry->error, sizeof entry->error, "%s", error);
    if (entry->handle && browser->platform.download_close) {
        browser->counters.platform_calls++;
        browser->platform.download_close(browser->platform.context, entry->handle, 1);
    }
    entry->handle = 0;
    free(entry->buffer);
    entry->buffer = NULL;
    entry->buffer_length = 0;
    error_log_add(ERROR_NETWORK, entry->tab, entry->url, strlen(entry->url), entry->error, strlen(entry->error), NULL, 0);
}

static uint64_t header_number(const char *headers, size_t length, const char *name)
{
    size_t name_length = strlen(name);
    size_t start = 0;
    while (headers && start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > name_length && headers[start + name_length] == ':' && strncasecmp(headers + start, name, name_length) == 0) {
            uint64_t value = 0;
            size_t at = start + name_length + 1;
            while (at < end && headers[at] == ' ')
                at++;
            while (at < end && headers[at] >= '0' && headers[at] <= '9' && value < (UINT64_MAX - 9) / 10)
                value = value * 10 + (uint64_t)(headers[at++] - '0');
            return value;
        }
        start = end + 1;
    }
    return 0;
}

static void header_text(const char *headers, size_t length, const char *name, char *out, size_t capacity)
{
    out[0] = 0;
    size_t name_length = strlen(name);
    size_t start = 0;
    while (headers && start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > name_length && headers[start + name_length] == ':' && strncasecmp(headers + start, name, name_length) == 0) {
            size_t at = start + name_length + 1;
            while (at < end && headers[at] == ' ')
                at++;
            size_t stop = at;
            while (stop < end && headers[stop] != ';' && headers[stop] != '\r' && headers[stop] != ' ')
                stop++;
            copy_text(out, capacity, headers + at, stop - at);
            return;
        }
        start = end + 1;
    }
}

void download_refused(Browser *browser, uint32_t tab, const char *url, const char *suggested, const char *error)
{
    BrowserDownload *entry = new_entry(browser);
    if (!entry)
        return;
    entry->tab = tab;
    copy_text(entry->url, sizeof entry->url, url ? url : "", url ? strlen(url) : 0);
    download_file_name(url, NULL, 0, suggested, entry->name, sizeof entry->name);
    fail(browser, entry, error);
    browser_mark_chrome(browser);
}

uint32_t download_begin(Browser *browser, uint32_t tab, const char *url, const char *headers, size_t headers_length, const char *suggested)
{
    BrowserDownload *entry = new_entry(browser);
    if (!entry)
        return 0;
    entry->tab = tab;
    copy_text(entry->url, sizeof entry->url, url ? url : "", url ? strlen(url) : 0);
    download_file_name(url, headers, headers_length, suggested, entry->name, sizeof entry->name);
    header_text(headers, headers_length, "content-type", entry->type, sizeof entry->type);
    if (!entry->type[0])
        snprintf(entry->type, sizeof entry->type, "application/octet-stream");
    entry->expected = header_number(headers, headers_length, "content-length");
    if (browser->platform.download_open) {
        browser->counters.platform_calls++;
        entry->handle = browser->platform.download_open(browser->platform.context, tab, entry->name, entry->type, entry->path, sizeof entry->path);
        if (!entry->handle) {
            entry->path[0] = 0;
            fail(browser, entry, "the file could not be made");
            return 0;
        }
    } else if (browser->platform.download) {
        entry->buffered = 1;
    } else {
        fail(browser, entry, "this platform saves no downloads");
        return 0;
    }
    browser_mark_chrome(browser);
    return entry->id;
}

void download_data(Browser *browser, uint32_t id, const uint8_t *bytes, size_t length)
{
    BrowserDownload *entry = download_find(browser, id);
    if (!entry || entry->state != DOWNLOAD_ACTIVE || length == 0)
        return;
    if (entry->buffered) {
        // The platform takes a whole body only: kept here up to the cap a document has.
        if (entry->buffer_length + length > FETCH_MAXIMUM_BODY_BYTES) {
            fail(browser, entry, "too large for this platform (more than 32 MB)");
            return;
        }
        if (entry->buffer_length + length > entry->buffer_capacity) {
            size_t capacity = entry->buffer_capacity ? entry->buffer_capacity : 65536;
            while (capacity < entry->buffer_length + length)
                capacity *= 2;
            uint8_t *grown = realloc(entry->buffer, capacity);
            if (!grown) {
                fail(browser, entry, "out of memory");
                return;
            }
            entry->buffer = grown;
            entry->buffer_capacity = capacity;
        }
        memcpy(entry->buffer + entry->buffer_length, bytes, length);
        entry->buffer_length += length;
        entry->received += length;
        return;
    }
    browser->counters.platform_calls++;
    if (browser->platform.download_write(browser->platform.context, entry->handle, bytes, length) != 0) {
        fail(browser, entry, "writing the file failed");
        return;
    }
    entry->received += length;
}

void download_finish(Browser *browser, uint32_t id, const char *error)
{
    BrowserDownload *entry = download_find(browser, id);
    if (!entry || entry->state != DOWNLOAD_ACTIVE)
        return;
    if (error) {
        fail(browser, entry, error);
        browser_mark_chrome(browser);
        return;
    }
    if (entry->expected && entry->received < entry->expected) {
        fail(browser, entry, "the connection ended before the whole file came");
        browser_mark_chrome(browser);
        return;
    }
    if (entry->buffered) {
        browser->counters.platform_calls++;
        browser->platform.download(browser->platform.context, entry->tab, entry->name, entry->type, entry->buffer ? entry->buffer : (const uint8_t *)"",
                                   entry->buffer_length);
        free(entry->buffer);
        entry->buffer = NULL;
        entry->buffer_length = 0;
    } else {
        browser->counters.platform_calls++;
        browser->platform.download_close(browser->platform.context, entry->handle, 0);
        entry->handle = 0;
    }
    entry->state = DOWNLOAD_DONE;
    entry->ended_ms = browser_wall(browser);
    browser_mark_chrome(browser);
}

uint32_t download_fetch(Browser *browser, BrowserTab *tab, const char *url, const char *suggested)
{
    FetchSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.owner = OWNER_DOWNLOAD;
    spec.destination = DESTINATION_DOCUMENT;
    spec.send_cookies = 1;
    spec.stream = 1;
    spec.tab = tab->id;
    spec.url = url;
    spec.site = tab->base_url;
    spec.accept = "*/*";
    uint32_t slot_number = fetch_start(browser, &spec);
    if (slot_number == 0)
        return 0;
    FetchSlot *slot = browser->fetches[slot_number - 1];
    if (suggested && *suggested) {
        size_t length = strlen(suggested);
        char *copy = arena_push(slot->arena, length + 1);
        if (copy) {
            memcpy(copy, suggested, length + 1);
            slot->suggested_name = copy;
        }
    }
    return slot_number;
}

void download_shutdown(Browser *browser)
{
    for (uint32_t index = 0; index < browser->download_count; index++)
        fail(browser, &browser->downloads[index], "the browser closed");
    for (uint32_t index = 0; index < browser->download_count; index++)
        free(browser->downloads[index].buffer);
    free(browser->downloads);
    browser->downloads = NULL;
    browser->download_count = 0;
    browser->download_capacity = 0;
}
