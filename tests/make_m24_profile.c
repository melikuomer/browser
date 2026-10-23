// Writes a profile directory the way m24 (4a9ef7e) wrote one: session.bin v3 (two tabs, history,
// scroll, consoles, the custom search engine and its template), cookies.bin (two persistent
// cookies) and pages/ (a stored copy of the active tab's page). Built against that commit's own
// session.c, cookie.c and page_store.c by tests/make-m24-profile.sh, so the bytes are m24's, not
// a re-creation of its format by today's code. The output is committed as a fixture
// (tests/fixtures/profiles/m24); #86's migration test starts the browser on a copy of it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cookie.h"
#include "page_store.h"
#include "session.h"

static int write_file(const char *path, const uint8_t *bytes, size_t length)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return -1;
    int ok = fwrite(bytes, 1, length, file) == length;
    return fclose(file) == 0 && ok ? 0 : -1;
}

static SessionText text(const char *value)
{
    SessionText result = {value, (uint32_t)strlen(value)};
    return result;
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 2) {
        fprintf(stderr, "usage: make_m24_profile <directory>\n");
        return 2;
    }
    const char *directory = arguments[1];
    char path[1024];
    // A fixed clock: the fixture's bytes do not depend on when it was made.
    int64_t now_ms = 1792713600000;  // 2026-10-23 00:00 UTC

    SessionEntry first_entries[2] = {
        {text("http://127.0.0.1:9/m24/first"), text("First page"), 0},
        {text("http://127.0.0.1:9/m24/second"), text("Second page"), 120},
    };
    SessionEntry other_entries[1] = {
        {text("http://127.0.0.1:9/m24/other"), text("Other tab"), 0},
    };
    SessionTab tabs[2] = {
        {first_entries, 2, 1, text("m24 console line\n")},
        {other_entries, 1, 0, text("")},
    };
    Session session = {tabs, 2, 0, 2, text("https://example.com/search?token=SECRET86&q=%s")};
    size_t length = 0;
    uint8_t *bytes = session_encode(&session, &length);
    snprintf(path, sizeof path, "%s/session.bin", directory);
    if (!bytes || write_file(path, bytes, length) != 0)
        return 1;
    free(bytes);

    CookieJar jar;
    if (cookie_jar_init(&jar) != 0)
        return 1;
    const char *site = "http://127.0.0.1:9/m24/second";
    static const char *const headers[] = {"m24=kept; Path=/; Expires=Fri, 01 Jan 2100 00:00:00 GMT",
                                          "pref=dark; Path=/m24; Expires=Fri, 01 Jan 2100 00:00:00 GMT"};
    for (size_t index = 0; index < 2; index++)
        cookie_store(&jar, site, site, headers[index], strlen(headers[index]), 0, now_ms);
    bytes = cookie_serialize(&jar, now_ms, &length);
    snprintf(path, sizeof path, "%s/cookies.bin", directory);
    if (!bytes || write_file(path, bytes, length) != 0)
        return 1;
    free(bytes);
    cookie_jar_destroy(&jar);

    static const char html[] = "<title>Second page (stored)</title><p id=stored>from the m24 page store</p>";
    StoredPage page = {site, (uint32_t)strlen(site), site, (uint32_t)strlen(site), "Second page (stored)", 20, html, (uint32_t)strlen(html),
                       now_ms};
    bytes = page_store_encode(&page, &length);
    char name[24];
    page_store_file_name(site, strlen(site), name);
    snprintf(path, sizeof path, "%s/pages", directory);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/pages/%s", directory, name);
    if (!bytes || write_file(path, bytes, length) != 0)
        return 1;
    free(bytes);
    printf("m24 profile in %s: session.bin, cookies.bin, pages/%s\n", directory, name);
    return 0;
}
