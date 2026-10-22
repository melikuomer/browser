// See session.h.
#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "file_io.h"
#include "os.h"
#include "url.h"

// The longest prefix of text no longer than limit that does not cut a UTF-8 sequence.
static uint32_t cut_to_boundary(const char *text, uint32_t length, uint32_t limit)
{
    if (length <= limit)
        return length;
    uint32_t cut = limit;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
        cut--;
    return cut;
}

static uint32_t string_bytes(SessionText text)
{
    return 4 + cut_to_boundary(text.bytes, text.length, SESSION_MAXIMUM_STRING_BYTES);
}

static uint8_t *put_string(uint8_t *at, SessionText text)
{
    uint32_t length = cut_to_boundary(text.bytes, text.length, SESSION_MAXIMUM_STRING_BYTES);
    write_be32(at, length);
    if (length)
        memcpy(at + 4, text.bytes, length);
    return at + 4 + length;
}

// The newest SESSION_CONSOLE_SAVE_BYTES of a console, starting on a character boundary.
static SessionText console_tail(SessionText console)
{
    if (console.length <= SESSION_CONSOLE_SAVE_BYTES)
        return console;
    uint32_t start = console.length - SESSION_CONSOLE_SAVE_BYTES;
    while (start < console.length && ((unsigned char)console.bytes[start] & 0xC0) == 0x80)
        start++;
    SessionText tail = {console.bytes + start, console.length - start};
    return tail;
}

uint8_t *session_encode(const Session *session, size_t *length)
{
    size_t payload = 12 + string_bytes(session->search_template);
    for (uint32_t tab = 0; tab < session->tab_count; tab++) {
        const SessionTab *state = &session->tabs[tab];
        payload += 8;
        for (uint32_t entry = 0; entry < state->entry_count; entry++)
            payload += string_bytes(state->entries[entry].url) + string_bytes(state->entries[entry].title) + 4;
        payload += string_bytes(console_tail(state->console));
    }
    uint8_t *bytes = malloc(16 + payload);
    if (!bytes)
        return NULL;
    uint8_t *at = bytes + 16;
    write_be32(at, session->tab_count);
    write_be32(at + 4, (uint32_t)session->active);
    write_be32(at + 8, (uint32_t)session->search_engine);
    at = put_string(at + 12, session->search_template);
    for (uint32_t tab = 0; tab < session->tab_count; tab++) {
        const SessionTab *state = &session->tabs[tab];
        write_be32(at, state->entry_count);
        write_be32(at + 4, (uint32_t)state->index);
        at += 8;
        for (uint32_t entry = 0; entry < state->entry_count; entry++) {
            at = put_string(at, state->entries[entry].url);
            at = put_string(at, state->entries[entry].title);
            write_be32(at, (uint32_t)state->entries[entry].scroll_y);
            at += 4;
        }
        at = put_string(at, console_tail(state->console));
    }
    write_be32(bytes, SESSION_MAGIC);
    write_be32(bytes + 4, SESSION_VERSION);
    write_be32(bytes + 8, (uint32_t)payload);
    write_be32(bytes + 12, crc32_bytes(bytes + 16, payload));
    *length = 16 + payload;
    return bytes;
}

typedef struct Reader {
    const uint8_t *at;
    const uint8_t *end;
    Arena *arena;
    const char *error;
} Reader;

static int read_u32(Reader *reader, uint32_t *value, const char *what)
{
    if (reader->end - reader->at < 4) {
        reader->error = what;
        return -1;
    }
    *value = read_be32(reader->at);
    reader->at += 4;
    return 0;
}

static int read_string(Reader *reader, SessionText *text)
{
    uint32_t length;
    if (read_u32(reader, &length, "string length") != 0)
        return -1;
    if (length > SESSION_MAXIMUM_STRING_BYTES || length > (uint64_t)(reader->end - reader->at)) {
        reader->error = "string length";
        return -1;
    }
    char *copy = arena_push(reader->arena, length + 1);
    if (!copy) {
        reader->error = "out of memory";
        return -1;
    }
    memcpy(copy, reader->at, length);
    copy[length] = 0;
    reader->at += length;
    text->bytes = copy;
    text->length = length;
    return 0;
}

int session_decode(Arena *arena, const uint8_t *bytes, size_t length, Session *session, const char **error)
{
    memset(session, 0, sizeof *session);
    *error = NULL;
    if (length < 16) {
        *error = "shorter than the header";
        return -1;
    }
    if (read_be32(bytes) != SESSION_MAGIC) {
        *error = "not a session file";
        return -1;
    }
    uint32_t version = read_be32(bytes + 4);
    if (version < SESSION_OLDEST_READABLE_VERSION || version > SESSION_VERSION) {
        *error = "version";
        return -1;
    }
    uint32_t payload = read_be32(bytes + 8);
    if (payload > SESSION_MAXIMUM_PAYLOAD_BYTES || payload != length - 16) {
        *error = "payload length";
        return -1;
    }
    if (crc32_bytes(bytes + 16, payload) != read_be32(bytes + 12)) {
        *error = "checksum mismatch";
        return -1;
    }
    Reader reader = {bytes + 16, bytes + length, arena, NULL};
    uint32_t tab_count;
    uint32_t active;
    if (read_u32(&reader, &tab_count, "tab count") != 0 || read_u32(&reader, &active, "active tab") != 0)
        goto bad;
    session->active = (int32_t)active;
    session->search_engine = SEARCH_GOOGLE;
    if (version >= 2) {
        uint32_t engine;
        if (read_u32(&reader, &engine, "search engine") != 0)
            goto bad;
        if (engine >= SEARCH_ENGINE_COUNT) {
            reader.error = "search engine";
            goto bad;
        }
        session->search_engine = (int32_t)engine;
    }
    session->search_template.bytes = "";
    if (version >= 3) {
        if (read_string(&reader, &session->search_template) != 0)
            goto bad;
    }
    if (session->search_engine == SEARCH_CUSTOM && !url_is_search_template(session->search_template.bytes)) {
        reader.error = "custom search engine without a template";
        goto bad;
    }
    if (tab_count > SESSION_MAXIMUM_TABS) {
        reader.error = "tab count";
        goto bad;
    }
    if (tab_count > 0 ? (session->active < 0 || (uint32_t)session->active >= tab_count) : session->active != 0) {
        reader.error = "active tab";
        goto bad;
    }
    session->tabs = arena_push(arena, (tab_count ? tab_count : 1) * sizeof *session->tabs);
    if (!session->tabs) {
        reader.error = "out of memory";
        goto bad;
    }
    for (uint32_t tab = 0; tab < tab_count; tab++) {
        SessionTab *state = &session->tabs[tab];
        uint32_t entry_count;
        uint32_t index;
        if (read_u32(&reader, &entry_count, "entry count") != 0 || read_u32(&reader, &index, "history index") != 0)
            goto bad;
        state->index = (int32_t)index;
        if (entry_count > SESSION_MAXIMUM_ENTRIES) {
            reader.error = "entry count";
            goto bad;
        }
        if (entry_count > 0 ? (state->index < 0 || (uint32_t)state->index >= entry_count) : state->index != -1) {
            reader.error = "history index";
            goto bad;
        }
        state->entries = arena_push(arena, (entry_count ? entry_count : 1) * sizeof *state->entries);
        if (!state->entries) {
            reader.error = "out of memory";
            goto bad;
        }
        for (uint32_t entry = 0; entry < entry_count; entry++) {
            SessionEntry *item = &state->entries[entry];
            uint32_t scroll;
            if (read_string(&reader, &item->url) != 0 || read_string(&reader, &item->title) != 0 || read_u32(&reader, &scroll, "scroll") != 0)
                goto bad;
            item->scroll_y = (int32_t)scroll;
            if (item->scroll_y < 0) {
                reader.error = "negative scroll";
                goto bad;
            }
        }
        state->entry_count = entry_count;
        if (read_string(&reader, &state->console) != 0)
            goto bad;
        session->tab_count = tab + 1;
    }
    if (reader.at != reader.end) {
        reader.error = "trailing bytes";
        goto bad;
    }
    session->tab_count = tab_count;
    return 0;
bad:
    *error = reader.error ? reader.error : "malformed";
    memset(session, 0, sizeof *session);
    return -1;
}

int session_load(Arena *arena, const char *directory, Session *session)
{
    char path[4096];
    char bad_path[4096];
    memset(session, 0, sizeof *session);
    if (file_path(path, sizeof path, directory, SESSION_FILE_NAME) != 0 || file_path(bad_path, sizeof bad_path, directory, SESSION_BAD_FILE_NAME) != 0)
        return -1;
    FILE *exists = fopen(path, "rb");
    if (!exists)
        return -1;
    fclose(exists);
    size_t length = 0;
    int too_large = 0;
    uint8_t *bytes = file_read_all(path, SESSION_MAXIMUM_PAYLOAD_BYTES + 16, &length, &too_large);
    const char *error = "unreadable";
    if (bytes && session_decode(arena, bytes, length, session, &error) == 0) {
        free(bytes);
        return 0;
    }
    free(bytes);
    remove(bad_path);
    if (os_replace_file(path, bad_path) != 0)
        remove(path);
    return -1;
}
