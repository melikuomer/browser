// The cookie jar (src/c/cookie.c): Set-Cookie parsing, domain and path matching, expiry,
// Secure / HttpOnly / SameSite, the third-party block, prefixes, limits, dates, the
// registrable-domain list, and the persisted format's round trip and corruption handling.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cookie.h"

#define NOW 1792360000000LL  // 2026-10-18, ms

static CookieJar jar;

static int set(const char *url, const char *header)
{
    return cookie_store(&jar, url, NULL, header, strlen(header), 0, NOW);
}

static const char *get(const char *url)
{
    static char header[4096];
    cookie_header(&jar, url, NULL, 0, NOW, header, sizeof header);
    return header;
}

static int is(const char *url, const char *wanted)
{
    const char *got = get(url);
    if (strcmp(got, wanted) != 0) {
        printf("  (%s: got \"%s\", wanted \"%s\")\n", url, got, wanted);
        return 0;
    }
    return 1;
}

static void reset(void)
{
    cookie_jar_clear(&jar);
}

static void test_basics(void)
{
    reset();
    check(set("https://www.example.com/", "a=1") && is("https://www.example.com/x", "a=1") && is("https://example.com/", "") &&
              is("https://sub.www.example.com/", ""),
          "host_only_by_default", NULL);
    reset();
    set("https://a.example.com/", "d=1; Domain=.Example.COM");
    check(is("https://b.example.com/", "d=1") && is("https://example.com/", "d=1") && is("https://example.org/", ""), "domain_attribute",
          NULL);
    reset();
    check(!set("https://a.example.com/", "x=1; Domain=other.com") && !set("https://a.example.com/", "x=1; Domain=com") &&
              !set("https://www.shop.com.tr/", "x=1; Domain=com.tr") && set("https://www.shop.com.tr/", "y=1; Domain=shop.com.tr") &&
              is("https://m.shop.com.tr/", "y=1"),
          "domain_refusals_and_public_suffixes", NULL);
    reset();
    set("https://example.com/a/b/page", "p=1");
    check(is("https://example.com/a/b/c", "p=1") && is("https://example.com/a/b", "p=1") && is("https://example.com/a/bc", "") &&
              is("https://example.com/a", ""),
          "default_path_and_path_match", NULL);
    reset();
    set("https://example.com/", "z=1");
    set("https://example.com/", "z=2");
    check(is("https://example.com/", "z=2") && cookie_jar_count(&jar) == 1, "same_name_domain_path_replaces", NULL);
    reset();
    set("https://example.com/", "flag");
    check(is("https://example.com/", "flag"), "no_equals_is_a_nameless_value", NULL);
    reset();
    set("https://example.com/", "short=1");
    set("https://example.com/", "long=1; Path=/deep");
    check(is("https://example.com/deep/x", "long=1; short=1"), "longer_path_first", NULL);
    check(!set("https://example.com/", "a\x01=1"), "control_characters_refused", NULL);
    check(!set("data:text/html,x", "a=1") && !set("file:///x", "a=1"), "non_http_urls_refused", NULL);
}

static void test_expiry(void)
{
    reset();
    set("https://example.com/", "a=1; Expires=Wed, 21 Oct 2015 07:28:00 GMT");
    check(is("https://example.com/", "") && cookie_jar_count(&jar) == 0, "past_expires_not_stored", NULL);
    set("https://example.com/", "b=1; Max-Age=60");
    int before = is("https://example.com/", "b=1");
    char header[64];
    cookie_header(&jar, "https://example.com/", NULL, 0, NOW + 61000, header, sizeof header);
    check(before && header[0] == 0, "max_age_expires", NULL);
    reset();
    set("https://example.com/", "c=1; Max-Age=3600; Expires=Wed, 21 Oct 2015 07:28:00 GMT");
    check(is("https://example.com/", "c=1"), "max_age_beats_expires", NULL);
    set("https://example.com/", "c=gone; Max-Age=0");
    check(is("https://example.com/", "") && cookie_jar_count(&jar) == 0, "max_age_zero_deletes", NULL);
    check(cookie_parse_date("Wed, 21 Oct 2015 07:28:00 GMT", 29) == 1445412480000LL &&
              cookie_parse_date("Sunday, 06-Nov-94 08:49:37 GMT", 30) == 784111777000LL &&
              cookie_parse_date("Sun Nov  6 08:49:37 1994", 24) == 784111777000LL && cookie_parse_date("not a date", 10) == -1 &&
              cookie_parse_date("32 Jan 2020 00:00:00", 20) == -1,
          "cookie_dates", NULL);
}

static void test_flags(void)
{
    reset();
    set("https://example.com/", "s=1; Secure");
    check(is("https://example.com/", "s=1") && is("http://example.com/", ""), "secure_only_over_https", NULL);
    check(!set("http://example.com/", "t=1; Secure") && !set("http://example.com/", "s=plain"), "secure_from_http_refused", NULL);
    reset();
    set("https://example.com/", "h=1; HttpOnly");
    set("https://example.com/", "v=1");
    char header[128];
    cookie_header(&jar, "https://example.com/", NULL, COOKIE_FROM_SCRIPT, NOW, header, sizeof header);
    int script_set = cookie_store(&jar, "https://example.com/", NULL, "h=2", 3, COOKIE_FROM_SCRIPT, NOW);
    int script_http_only = cookie_store(&jar, "https://example.com/", NULL, "n=1; HttpOnly", 13, COOKIE_FROM_SCRIPT, NOW);
    check(strcmp(header, "v=1") == 0 && !script_set && !script_http_only && is("https://example.com/", "h=1; v=1"), "http_only_hidden_from_script",
          NULL);
    reset();
    set("https://example.com/", "st=1; SameSite=Strict");
    set("https://example.com/", "lx=1");
    set("https://example.com/", "no=1; SameSite=None; Secure");
    cookie_header(&jar, "https://example.com/", NULL, COOKIE_CROSS_SITE_INITIATOR, NOW, header, sizeof header);
    int get_ok = strcmp(header, "lx=1; no=1") == 0;
    cookie_header(&jar, "https://example.com/", NULL, COOKIE_CROSS_SITE_INITIATOR | COOKIE_UNSAFE_METHOD, NOW, header, sizeof header);
    check(get_ok && strcmp(header, "no=1") == 0 && !set("https://example.com/", "bad=1; SameSite=None"), "same_site_modes", NULL);
    reset();
    check(!set("https://example.com/", "__Host-a=1; Secure; Path=/x") && !set("https://example.com/", "__Host-a=1; Secure; Domain=example.com") &&
              set("https://example.com/", "__Host-a=1; Secure; Path=/") && !set("https://example.com/", "__Secure-b=1"),
          "cookie_prefixes", NULL);
}

static void test_third_party(void)
{
    reset();
    int stored = cookie_store(&jar, "https://tracker.net/p", "https://news.example.com/", "t=1", 3, 0, NOW);
    set("https://tracker.net/", "own=1");
    char header[128];
    cookie_header(&jar, "https://tracker.net/p", "https://news.example.com/", 0, NOW, header, sizeof header);
    char same[128];
    int same_stored = cookie_store(&jar, "https://cdn.example.com/x", "https://news.example.com/", "c=1; Domain=example.com", 23, 0, NOW);
    cookie_header(&jar, "https://static.example.com/", "https://www.example.com/", 0, NOW, same, sizeof same);
    check(!stored && header[0] == 0 && same_stored && strcmp(same, "c=1") == 0, "third_party_blocked_same_site_allowed", NULL);
    size_t length;
    const char *domain = cookie_registrable_domain("www.google.com.tr", 17, &length);
    int ok = length == 13 && memcmp(domain, "google.com.tr", 13) == 0;
    domain = cookie_registrable_domain("a.b.co.uk", 9, &length);
    ok = ok && length == 7 && memcmp(domain, "b.co.uk", 7) == 0;
    domain = cookie_registrable_domain("127.0.0.1", 9, &length);
    ok = ok && length == 9;
    domain = cookie_registrable_domain("mail.google.com", 15, &length);
    check(ok && length == 10 && memcmp(domain, "google.com", 10) == 0, "registrable_domains", NULL);
}

static void test_limits(void)
{
    reset();
    char header[64];
    for (int index = 0; index < COOKIE_SITE_LIMIT + 20; index++) {
        snprintf(header, sizeof header, "c%d=1", index);
        cookie_store(&jar, "https://example.com/", NULL, header, strlen(header), 0, NOW + index);
    }
    char *big = malloc(COOKIE_BYTES_LIMIT + 16);
    memset(big, 'v', COOKIE_BYTES_LIMIT + 15);
    memcpy(big, "x=", 2);
    big[COOKIE_BYTES_LIMIT + 15] = 0;
    int big_stored = set("https://example.com/", big);
    free(big);
    char first[64];
    cookie_header(&jar, "https://example.com/", NULL, 0, NOW + 1000, first, sizeof first);
    check(cookie_jar_count(&jar) == COOKIE_SITE_LIMIT && strncmp(first, "c20=1", 5) == 0 && !big_stored, "per_site_limit_drops_oldest", NULL);
}

static void test_persistence(void)
{
    reset();
    set("https://example.com/", "keep=1; Max-Age=86400; Secure; HttpOnly; SameSite=Strict");
    set("https://a.example.com/", "wide=2; Domain=example.com; Path=/p; Expires=Fri, 01 Jan 2100 00:00:00 GMT");
    set("https://example.com/", "session=3");
    size_t length = 0;
    uint8_t *bytes = cookie_serialize(&jar, NOW, &length);
    reset();
    int loaded = cookie_deserialize(&jar, bytes, length, NOW);
    check(loaded == 0 && cookie_jar_count(&jar) == 2 && is("https://example.com/", "keep=1") && is("https://b.example.com/p/q", "wide=2"),
          "round_trip_keeps_persistent_only", NULL);
    char header[64];
    cookie_header(&jar, "https://example.com/", NULL, COOKIE_FROM_SCRIPT, NOW, header, sizeof header);
    check(header[0] == 0, "round_trip_keeps_flags", NULL);
    int corrupt_all = 1;
    for (size_t index = 0; index < length; index++) {
        bytes[index] ^= 0x40;
        int status = cookie_deserialize(&jar, bytes, length, NOW);
        if (status != -1 || cookie_jar_count(&jar) != 0)
            corrupt_all = 0;
        bytes[index] ^= 0x40;
    }
    check(corrupt_all, "any_flipped_byte_loads_empty", NULL);
    check(cookie_deserialize(&jar, bytes, length - 1, NOW) == -1 && cookie_jar_count(&jar) == 0 && cookie_deserialize(&jar, NULL, 0, NOW) == -1,
          "truncated_loads_empty", NULL);
    check(cookie_deserialize(&jar, bytes, length, NOW + 86400001LL) == 0 && cookie_jar_count(&jar) == 1, "expired_on_load_dropped", NULL);
    free(bytes);
}

int main(void)
{
    if (cookie_jar_init(&jar) != 0)
        return 1;
    test_basics();
    test_expiry();
    test_flags();
    test_third_party();
    test_limits();
    test_persistence();
    cookie_jar_destroy(&jar);
    return check_summary("cookies");
}
