// The cookie jar (milestone 7.1): an RFC 6265 subset, process lifetime, shared by the network
// thread (Cookie / Set-Cookie through JNI) and the JS thread (document.cookie). Every call
// takes the jar's lock; nothing here keeps a pointer into the jar past the call.
//
// What is modelled: Domain / Path / Expires / Max-Age / Secure / HttpOnly / SameSite
// (default Lax), the __Secure- and __Host- prefixes, host-only cookies, a small public-suffix
// list (registrable domains such as example.com.tr), and one hard rule beyond the RFC:
// third-party cookies are blocked both ways, so a request whose host is not same-site with
// the page that made it neither sends nor stores cookies. Persistence: cookie_serialize gives
// the persistent (non-session) cookies as a versioned, CRC-checked byte string the shell
// writes atomically; a file that fails any check loads as an empty jar.
#ifndef BROWSER_COOKIE_H
#define BROWSER_COOKIE_H
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "arena.h"

#define COOKIE_LIMIT 3000         // whole jar
#define COOKIE_SITE_LIMIT 180     // per registrable domain (Chrome's number)
#define COOKIE_BYTES_LIMIT 4096   // name + value

enum {
    COOKIE_SAME_SITE_LAX = 0,
    COOKIE_SAME_SITE_STRICT = 1,
    COOKIE_SAME_SITE_NONE = 2,
};

// Request flags.
enum {
    COOKIE_FROM_SCRIPT = 1,          // document.cookie: HttpOnly cookies are invisible and untouchable
    COOKIE_CROSS_SITE_INITIATOR = 2, // a navigation started by another site's page: Strict cookies stay home
    COOKIE_UNSAFE_METHOD = 4,        // POST and friends: with CROSS_SITE_INITIATOR, Lax stays home too
};

typedef struct Cookie {
    char *storage;          // one arena block: name, value, domain, path back to back
    uint16_t name_length;
    uint32_t value_length;
    uint16_t domain_length; // lowercase, no leading dot
    uint16_t path_length;
    uint8_t host_only;
    uint8_t secure;
    uint8_t http_only;
    uint8_t same_site;
    int64_t expires_ms;     // wall clock; 0 = session cookie
    int64_t created_ms;     // creation order breaks ties in the Cookie header
} Cookie;

typedef struct CookieJar {
    pthread_mutex_t lock;
    Arena *arena;           // cookies' storage blocks (released when replaced or expired)
    Cookie *cookies;        // malloc'd array, grown by doubling (process lifetime, rare)
    uint32_t count;
    uint32_t capacity;
    int64_t last_created_ms; // creation times are made strictly increasing
} CookieJar;

int cookie_jar_init(CookieJar *jar);
void cookie_jar_destroy(CookieJar *jar);
void cookie_jar_clear(CookieJar *jar);
uint32_t cookie_jar_count(CookieJar *jar);

// The Cookie header value (or document.cookie's string) for a request to url made by the
// page at site_url (NULL: a top-level navigation, the site is url itself). Writes at most
// capacity - 1 bytes plus a NUL; returns the full length (more than capacity - 1: cut).
size_t cookie_header(CookieJar *jar, const char *url, const char *site_url, int flags, int64_t now_ms, char *output, size_t capacity);

// One Set-Cookie header (or a document.cookie assignment) received for url. Returns 1 when
// the cookie was stored or deleted, 0 when refused.
int cookie_store(CookieJar *jar, const char *url, const char *site_url, const char *header, size_t length, int flags, int64_t now_ms);

// Persistent cookies as bytes (malloc'd; the caller frees). NULL when out of memory.
uint8_t *cookie_serialize(CookieJar *jar, int64_t now_ms, size_t *length);
// Replaces the jar's contents. 0 on success; -1 when the bytes fail a check (the jar is then
// empty, never half-loaded).
int cookie_deserialize(CookieJar *jar, const uint8_t *bytes, size_t length, int64_t now_ms);

// The registrable domain ("eTLD+1") of a lowercase host: a suffix of host. For hosts that
// are a public suffix themselves, IP literals and single labels, the host.
const char *cookie_registrable_domain(const char *host, size_t length, size_t *result_length);

// RFC 6265 5.1.1 cookie-date; -1 when it is not one.
int64_t cookie_parse_date(const char *text, size_t length);

#endif
