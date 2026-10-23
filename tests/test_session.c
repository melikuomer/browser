// session.bin and the page store in C (#67): SessionTest's cases from the m18 Java shell, plus
// golden files the Java writers produced (tests/fixtures/session/, MakeSessionFixtures.java):
// C must read what a phone has on disk and write the same bytes for the same session.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "file_io.h"
#include "page_store.h"
#include "session.h"
#include "url.h"

static Arena *arena;

static SessionText text_of(const char *text)
{
    SessionText value = {text, (uint32_t)strlen(text)};
    return value;
}

static char *format(const char *pattern, int first, int second)
{
    char buffer[256];
    snprintf(buffer, sizeof buffer, pattern, first, second);
    size_t length = strlen(buffer);
    char *copy = arena_push(arena, length + 1);
    memcpy(copy, buffer, length + 1);
    return copy;
}

// SessionTest.sample, string for string.
static Session sample(int tab_count, int entries_per_tab)
{
    Session session;
    memset(&session, 0, sizeof session);
    session.tabs = arena_push(arena, (size_t)(tab_count ? tab_count : 1) * sizeof *session.tabs);
    session.tab_count = (uint32_t)tab_count;
    for (int tab = 0; tab < tab_count; tab++) {
        SessionTab *state = &session.tabs[tab];
        state->entries = arena_push(arena, (size_t)(entries_per_tab ? entries_per_tab : 1) * sizeof *state->entries);
        state->entry_count = (uint32_t)entries_per_tab;
        for (int entry = 0; entry < entries_per_tab; entry++) {
            state->entries[entry].url = text_of(format("https://site%d.example/page/%d?q=\xC3\xA9\xF0\x9F\x98\x80", tab, entry));
            state->entries[entry].title = text_of(format("Title %d.%d \xE2\x9C\x93", tab, entry));
            state->entries[entry].scroll_y = entry * 137;
        }
        state->index = entries_per_tab == 0 ? -1 : (tab * 7) % entries_per_tab;
        state->console = text_of(format("> 1+1\n< 2\nfrom tab %d\n", tab, 0));
    }
    session.active = tab_count == 0 ? 0 : tab_count - 1;
    session.search_template = text_of("");
    return session;
}

static int same_text(SessionText left, SessionText right)
{
    return left.length == right.length && (left.length == 0 || memcmp(left.bytes, right.bytes, left.length) == 0);
}

static int same(const Session *left, const Session *right)
{
    if (left->tab_count != right->tab_count || left->active != right->active || left->search_engine != right->search_engine
        || !same_text(left->search_template, right->search_template))
        return 0;
    for (uint32_t tab = 0; tab < left->tab_count; tab++) {
        const SessionTab *a = &left->tabs[tab];
        const SessionTab *b = &right->tabs[tab];
        if (a->index != b->index || a->entry_count != b->entry_count || !same_text(a->console, b->console))
            return 0;
        for (uint32_t entry = 0; entry < a->entry_count; entry++) {
            if (!same_text(a->entries[entry].url, b->entries[entry].url) || !same_text(a->entries[entry].title, b->entries[entry].title)
                || a->entries[entry].scroll_y != b->entries[entry].scroll_y)
                return 0;
        }
    }
    return 1;
}

// Versions 2 and 3 as m18-m31 wrote them (the search engine and template in the session), kept
// here so the reader's old paths stay tested now that the writer makes version 4 (#86).
static uint8_t *put_text(uint8_t *at, SessionText value)
{
    write_be32(at, value.length);
    memcpy(at + 4, value.bytes, value.length);
    return at + 4 + value.length;
}

static uint8_t *encode_legacy(const Session *session, uint32_t version, size_t *length)
{
    size_t payload = 12 + (version >= 3 ? 4 + session->search_template.length : 0);
    for (uint32_t tab = 0; tab < session->tab_count; tab++) {
        const SessionTab *state = &session->tabs[tab];
        payload += 8 + 4 + state->console.length;
        for (uint32_t entry = 0; entry < state->entry_count; entry++)
            payload += 8 + state->entries[entry].url.length + state->entries[entry].title.length + 4;
    }
    uint8_t *bytes = malloc(16 + payload);
    uint8_t *at = bytes + 16;
    write_be32(at, session->tab_count);
    write_be32(at + 4, (uint32_t)session->active);
    write_be32(at + 8, (uint32_t)session->search_engine);
    at += 12;
    if (version >= 3)
        at = put_text(at, session->search_template);
    for (uint32_t tab = 0; tab < session->tab_count; tab++) {
        const SessionTab *state = &session->tabs[tab];
        write_be32(at, state->entry_count);
        write_be32(at + 4, (uint32_t)state->index);
        at += 8;
        for (uint32_t entry = 0; entry < state->entry_count; entry++) {
            at = put_text(at, state->entries[entry].url);
            at = put_text(at, state->entries[entry].title);
            write_be32(at, (uint32_t)state->entries[entry].scroll_y);
            at += 4;
        }
        at = put_text(at, state->console);
    }
    write_be32(bytes, SESSION_MAGIC);
    write_be32(bytes + 4, version);
    write_be32(bytes + 8, (uint32_t)payload);
    write_be32(bytes + 12, crc32_bytes(bytes + 16, payload));
    *length = 16 + payload;
    return bytes;
}

static int decode(const uint8_t *bytes, size_t length, Session *session)
{
    const char *error = NULL;
    return session_decode(arena, bytes, length, session, &error);
}

static void round_trip(void)
{
    Session original = sample(10, 20);
    size_t length = 0;
    uint8_t *bytes = session_encode(&original, &length);
    Session decoded;
    check(bytes && decode(bytes, length, &decoded) == 0 && same(&original, &decoded), "round_trip_10_tabs_20_entries", NULL);
    check(strcmp(decoded.tabs[3].entries[5].url.bytes, "https://site3.example/page/5?q=\xC3\xA9\xF0\x9F\x98\x80") == 0, "restore_order_and_utf8", NULL);
    check(decoded.active == 9 && decoded.tabs[4].index == 8, "active_tab_and_history_index", NULL);
    free(bytes);
    Session empty = sample(0, 0);
    bytes = session_encode(&empty, &length);
    check(decode(bytes, length, &decoded) == 0 && decoded.tab_count == 0 && decoded.active == 0, "empty_session_round_trip", NULL);
    free(bytes);
    Session never = sample(2, 0);
    bytes = session_encode(&never, &length);
    check(decode(bytes, length, &decoded) == 0 && decoded.tab_count == 2 && decoded.tabs[0].index == -1, "tabs_without_history", NULL);
    free(bytes);
    Session big = sample(1, 1);
    char *console = malloc(300000);
    size_t used = 0;
    for (int line = 0; line < 20000; line++)
        used += (size_t)sprintf(console + used, "line %d\n", line);
    big.tabs[0].console.bytes = console;
    big.tabs[0].console.length = (uint32_t)used;
    bytes = session_encode(&big, &length);
    int ok = decode(bytes, length, &decoded) == 0;
    SessionText kept = decoded.tabs[0].console;
    check(ok && kept.length == SESSION_CONSOLE_SAVE_BYTES && memcmp(kept.bytes + kept.length - 11, "line 19999\n", 11) == 0,
          "console_capped_keeps_newest", NULL);
    free(bytes);
    free(console);
}

static uint8_t *read_fixture(const char *directory, const char *name, size_t *length)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/session/%s", directory, name);
    return file_read_all(path, 1 << 20, length, NULL);
}

static void golden(const char *fixtures)
{
    size_t length = 0;
    uint8_t *java = read_fixture(fixtures, "m18-v3.bin", &length);
    Session expected = sample(3, 4);
    expected.search_engine = SEARCH_CUSTOM;
    expected.search_template = text_of("https://kagi.com/search?token=secret&q=%s");
    Session decoded;
    check(java && decode(java, length, &decoded) == 0 && same(&expected, &decoded), "reads_m18_java_session", NULL);
    size_t legacy_length = 0;
    uint8_t *legacy = encode_legacy(&expected, 3, &legacy_length);
    check(java && legacy_length == length && memcmp(legacy, java, length) == 0, "legacy_encoder_matches_m18_bytes", NULL);
    free(legacy);
    // Since #86 the writer makes version 4: the same tabs, no settings (config.txt has them).
    size_t c_length = 0;
    uint8_t *c_bytes = session_encode(&expected, &c_length);
    Session written;
    int secret = 0;
    for (size_t at = 0; c_bytes && at + 6 <= c_length; at++)
        secret |= memcmp(c_bytes + at, "secret", 6) == 0;
    check(c_bytes && read_be32(c_bytes + 4) == 4 && decode(c_bytes, c_length, &written) == 0 && !written.has_settings && written.tab_count == 3 &&
              written.search_engine == SEARCH_GOOGLE && written.search_template.length == 0 && !secret,
          "writes_v4_without_settings", NULL);
    written.search_engine = expected.search_engine;
    written.search_template = expected.search_template;
    check(same(&expected, &written), "v4_keeps_every_tab", NULL);
    check(decode(java, length, &decoded) == 0 && decoded.has_settings, "v3_hands_over_its_settings", NULL);
    free(c_bytes);
    free(java);
    java = read_fixture(fixtures, "m4-v1.bin", &length);
    check(java && decode(java, length, &decoded) == 0 && decoded.search_engine == SEARCH_GOOGLE && decoded.tab_count == 2
              && decoded.tabs[1].entry_count == 3 && same_text(decoded.tabs[1].entries[2].title, text_of("Title 1.2 \xE2\x9C\x93")),
          "v1_file_still_loads", NULL);
    free(java);
}

static void fix_crc(uint8_t *bytes, size_t length)
{
    write_be32(bytes + 12, crc32_bytes(bytes + 16, length - 16));
}

static void versions(void)
{
    Session with_engine = sample(2, 3);
    with_engine.search_engine = SEARCH_DUCKDUCKGO;
    size_t length = 0;
    uint8_t *bytes = encode_legacy(&with_engine, 2, &length);
    Session decoded;
    check(decode(bytes, length, &decoded) == 0 && decoded.search_engine == SEARCH_DUCKDUCKGO && decoded.tab_count == 2,
          "v2_round_trip_search_engine", NULL);
    write_be32(bytes + 16 + 8, 7);
    fix_crc(bytes, length);
    const char *error = NULL;
    check(session_decode(arena, bytes, length, &decoded, &error) != 0 && error && strstr(error, "search engine"), "v2_bad_search_engine_refused", error);
    free(bytes);
    bytes = session_encode(&with_engine, &length);
    write_be32(bytes + 4, SESSION_VERSION + 1);
    fix_crc(bytes, length);
    check(decode(bytes, length, &decoded) != 0, "future_version_refused", NULL);
    free(bytes);

    Session custom = sample(1, 2);
    custom.search_engine = SEARCH_CUSTOM;
    custom.search_template = text_of("https://kagi.com/search?token=secret&q=%s");
    bytes = encode_legacy(&custom, 3, &length);
    check(decode(bytes, length, &decoded) == 0 && decoded.search_engine == SEARCH_CUSTOM && same_text(decoded.search_template, custom.search_template),
          "v3_custom_engine_round_trip", NULL);
    free(bytes);
    Session no_template = sample(1, 1);
    no_template.search_engine = SEARCH_CUSTOM;
    bytes = encode_legacy(&no_template, 3, &length);
    check(decode(bytes, length, &decoded) != 0, "custom_engine_without_template_refused", NULL);
    free(bytes);
}

// Every truncation, then random bit flips and byte overwrites (half with the CRC fixed up so
// the structural checks behind it run): decode refuses or returns a session, and under ASan
// nothing reads out of bounds.
static void fuzz(void)
{
    Session good_session = sample(4, 6);
    size_t length = 0;
    uint8_t *good = session_encode(&good_session, &length);
    int accepted = 0;
    Arena *scratch = arena_create(64 * 1024);
    for (size_t cut = 0; cut < length; cut++) {
        uint8_t *copy = malloc(cut ? cut : 1);
        memcpy(copy, good, cut);
        Session decoded;
        const char *error;
        if (session_decode(scratch, copy, cut, &decoded, &error) == 0)
            accepted++;
        free(copy);
        arena_reset(scratch);
    }
    check(accepted == 0, "no_truncation_accepted", NULL);
    uint32_t random = 20261018u;
    int iterations = 20000;
    accepted = 0;
    uint8_t *bytes = malloc(length);
    for (int iteration = 0; iteration < iterations; iteration++) {
        memcpy(bytes, good, length);
        random = random * 1664525u + 1013904223u;
        int flips = 1 + (int)((random >> 16) % 8);
        for (int flip = 0; flip < flips; flip++) {
            random = random * 1664525u + 1013904223u;
            size_t at = (random >> 8) % length;
            random = random * 1664525u + 1013904223u;
            if (random & 0x10000)
                bytes[at] ^= (uint8_t)(1u << ((random >> 20) % 8));
            else
                bytes[at] = (uint8_t)(random >> 24);
        }
        random = random * 1664525u + 1013904223u;
        if (random & 0x20000)
            fix_crc(bytes, length);
        Session decoded;
        const char *error;
        if (session_decode(scratch, bytes, length, &decoded, &error) == 0)
            accepted++;
        arena_reset(scratch);
    }
    printf("  (bit-flip fuzz: %d variants, %d still decoded to a valid session, rest refused)\n", iterations, accepted);
    check(1, "bit_flips_never_crash_20000", NULL);
    free(bytes);
    free(good);
    arena_destroy(scratch);
}

static int exists(const char *directory, const char *name)
{
    char path[2100];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    struct stat status;
    return stat(path, &status) == 0;
}

static long size_of(const char *directory, const char *name)
{
    char path[2100];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    struct stat status;
    return stat(path, &status) == 0 ? (long)status.st_size : -1;
}

static void fallback_on_disk(const char *scratch)
{
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/session", scratch);
    mkdir(directory, 0700);
    Session loaded;
    check(session_load(arena, directory, &loaded) != 0, "missing_file_is_no_session", NULL);
    Session original = sample(3, 4);
    size_t length = 0;
    uint8_t *bytes = session_encode(&original, &length);
    check(file_write_atomically(directory, SESSION_FILE_NAME, bytes, length) == 0 && !exists(directory, SESSION_FILE_NAME ".tmp"),
          "atomic_write_leaves_no_temp", NULL);
    check(session_load(arena, directory, &loaded) == 0 && same(&original, &loaded), "load_from_disk", NULL);
    file_write_atomically(directory, SESSION_FILE_NAME, bytes, length / 2);
    check(session_load(arena, directory, &loaded) != 0, "truncated_file_falls_back", NULL);
    check(exists(directory, SESSION_BAD_FILE_NAME) && !exists(directory, SESSION_FILE_NAME), "bad_file_kept_as_session_bad", NULL);
    uint8_t garbage[3] = {1, 2, 3};
    file_write_atomically(directory, SESSION_FILE_NAME, garbage, 3);
    check(session_load(arena, directory, &loaded) != 0 && size_of(directory, SESSION_BAD_FILE_NAME) == 3, "garbage_replaces_older_bad_file", NULL);
    free(bytes);
}

static StoredPage page_of(const char *url, const char *final_url, const char *title, int64_t fetched_at, const char *html)
{
    StoredPage page = {url, (uint32_t)strlen(url), final_url, (uint32_t)strlen(final_url), title, (uint32_t)strlen(title),
                       html, (uint32_t)strlen(html), fetched_at};
    return page;
}

static void save(PageStore *store, FileWriter *writer, StoredPage page)
{
    page_store_save(store, writer, &page);
    file_writer_flush(writer);
}

static int loads(PageStore *store, const char *url)
{
    StoredPage page;
    return page_store_load(store, arena, url, &page) == 0;
}

static void page_store(const char *scratch, const char *fixtures)
{
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/pages", scratch);
    PageStore store;
    FileWriter writer;
    page_store_init(&store, directory, 3, 10000);
    file_writer_start(&writer);
    save(&store, &writer, page_of("https://a.example/", "https://a.example/home", "A \xF0\x9F\x98\x80", 1000, "<p>a</p>"));
    StoredPage a;
    int found = page_store_load(&store, arena, "https://a.example/", &a) == 0;
    check(found && strcmp(a.final_url, "https://a.example/home") == 0 && strcmp(a.title, "A \xF0\x9F\x98\x80") == 0 && a.fetched_at == 1000
              && strcmp(a.html, "<p>a</p>") == 0,
          "page_round_trip", NULL);
    check(!loads(&store, "https://missing.example/"), "missing_page_is_null", NULL);
    save(&store, &writer, page_of("https://b.example/", "https://b.example/", "B", 2000, "<p>b</p>"));
    save(&store, &writer, page_of("https://c.example/", "https://c.example/", "C", 3000, "<p>c</p>"));
    save(&store, &writer, page_of("https://d.example/", "https://d.example/", "D", 4000, "<p>d</p>"));
    uint32_t pages = 0;
    uint64_t bytes = 0;
    page_store_usage(&store, &pages, &bytes);
    check(!loads(&store, "https://a.example/") && loads(&store, "https://d.example/") && pages == 3, "evicts_oldest_past_count", NULL);
    save(&store, &writer, page_of("https://b.example/", "https://b.example/", "B again", 5000, "<p>b2</p>"));
    save(&store, &writer, page_of("https://e.example/", "https://e.example/", "E", 6000, "<p>e</p>"));
    StoredPage b;
    check(!loads(&store, "https://c.example/") && page_store_load(&store, arena, "https://b.example/", &b) == 0 && strcmp(b.title, "B again") == 0,
          "resave_refreshes_age", NULL);
    char big[4001];
    for (int index = 0; index < 4000; index++)
        big[index] = (char)('0' + index % 10);
    big[4000] = 0;
    save(&store, &writer, page_of("https://f.example/", "https://f.example/", "F", 7000, big));
    save(&store, &writer, page_of("https://g.example/", "https://g.example/", "G", 8000, big));
    save(&store, &writer, page_of("https://h.example/", "https://h.example/", "H", 9000, big));
    page_store_usage(&store, &pages, &bytes);
    check(bytes <= 10000 && loads(&store, "https://h.example/"), "evicts_oldest_past_bytes", NULL);
    char *huge = malloc(20001);
    for (int index = 0; index < 20000; index++)
        huge[index] = (char)('0' + index % 10);
    huge[20000] = 0;
    save(&store, &writer, page_of("https://huge.example/", "https://huge.example/", "Huge", 10000, huge));
    free(huge);
    check(!loads(&store, "https://huge.example/") && loads(&store, "https://h.example/"), "over_cap_page_not_kept_nothing_evicted", NULL);
    char name[24];
    page_store_file_name("https://h.example/", 18, name);
    char path[1200];
    file_path(path, sizeof path, directory, name);
    size_t length = 0;
    uint8_t *file = file_read_all(path, 1 << 20, &length, NULL);
    file[length - 3] ^= 0x40;
    file_write_atomically(directory, name, file, length);
    free(file);
    check(!loads(&store, "https://h.example/") && !exists(directory, name), "corrupt_page_deleted_reads_missing", NULL);
    // A file under one URL's name that holds another URL (a hash collision) is not served.
    StoredPage other = page_of("https://y.example/", "https://y.example/", "Y", 1, "<p>y</p>");
    uint8_t *encoded = page_store_encode(&other, &length);
    page_store_file_name("https://x.example/", 18, name);
    file_write_atomically(directory, name, encoded, length);
    free(encoded);
    check(!loads(&store, "https://x.example/"), "collision_not_served", NULL);

    // The m18 Java writer's page file: same name, same bytes, readable.
    page_store_file_name("https://a.example/", 18, name);
    check(strcmp(name, "d79a344b16693546.page") == 0, "file_name_matches_java", name);
    uint8_t *java = read_fixture(fixtures, "m18-page.page", &length);
    StoredPage golden_page;
    check(java && page_store_decode(arena, java, length, &golden_page) == 0 && strcmp(golden_page.html, "<p>a \xC3\xBC</p>") == 0
              && strcmp(golden_page.title, "A \xF0\x9F\x98\x80") == 0 && golden_page.fetched_at == 1000,
          "reads_m18_java_page", NULL);
    StoredPage same_page = page_of("https://a.example/", "https://a.example/home", "A \xF0\x9F\x98\x80", 1000, "<p>a \xC3\xBC</p>");
    size_t c_length = 0;
    uint8_t *c_bytes = page_store_encode(&same_page, &c_length);
    check(java && c_length == length && memcmp(c_bytes, java, length) == 0, "writes_m18_page_bytes_exactly", NULL);
    free(c_bytes);
    free(java);
    file_writer_stop(&writer);
}

static void remove_tree(const char *path)
{
    char command[1200];
    snprintf(command, sizeof command, "rm -rf '%s'", path);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", path);
}

int main(int argument_count, char **arguments)
{
    const char *fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    arena = arena_create(1 << 20);
    char scratch[] = "/tmp/browser-session-test-XXXXXX";
    if (!mkdtemp(scratch))
        return 2;
    round_trip();
    golden(fixtures);
    versions();
    fuzz();
    fallback_on_disk(scratch);
    page_store(scratch, fixtures);
    remove_tree(scratch);
    arena_destroy(arena);
    return check_summary("session");
}
