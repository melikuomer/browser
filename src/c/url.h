// URL rules the browser core applies (#67, moved from Page.java): resolving links against a
// page, the URL bar's address-or-search decision, form submission targets, data: URLs, the
// request form a URL goes on the wire in, and Sec-Fetch-Site.
//
// Results come from the arena the caller passes (the lifetime that needs them: page load,
// tab, or a frame's scratch), NUL-terminated. NULL means "refused" (not http(s), malformed),
// never out of memory in practice: these are short strings.
//
// Output follows java.net.URL's toString for the cases the m18 shell persisted (history
// entries and page-store keys are URLs): the host's case and an empty path are kept as
// written, so "example.com" types to "https://example.com", not ".../". Dot segments are
// removed per RFC 3986 5.2.4.
#ifndef BROWSER_URL_H
#define BROWSER_URL_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

enum {
    SEARCH_GOOGLE = 0,
    SEARCH_DUCKDUCKGO = 1,
    // A URL template with %s for the query. It may hold a secret (the owner's Kagi token): it
    // lives in the session file and nowhere else, never in the error log.
    SEARCH_CUSTOM = 2,
    SEARCH_ENGINE_COUNT = 3,
};

// The parts of an absolute URL, as offsets into it. Lengths exclude the delimiters
// ("https", "host", ":8080" -> port "8080", "/a", "q=1" without '?', "f" without '#').
typedef struct UrlParts {
    uint32_t scheme_length;
    uint32_t authority_start;   // after "//"; authority_length 0 when there is none
    uint32_t authority_length;
    uint32_t host_start;
    uint32_t host_length;
    uint32_t port_start;        // port_length 0: no port
    uint32_t port_length;
    uint32_t path_start;
    uint32_t path_length;
    uint32_t query_start;       // has_query: '?' present (the query may be empty)
    uint32_t query_length;
    uint32_t fragment_start;
    uint32_t fragment_length;
    uint8_t has_authority;
    uint8_t has_query;
    uint8_t has_fragment;
} UrlParts;

// Splits an absolute URL (a scheme first). 0 on success, -1 when it has no scheme.
int url_split(const char *url, size_t length, UrlParts *parts);

// 1 for an absolute http(s) URL with a host and a numeric (or absent) port.
int url_is_http(const char *url, size_t length);

// href against base, the way a link, <base href>, a stylesheet or a script src resolves:
// tabs and newlines dropped anywhere, spaces trimmed at the ends; NULL unless the result is
// http(s) with a host.
char *url_resolve(Arena *arena, const char *base, const char *href, size_t href_length);

// The URL percent-encoded the way a browser's URL parser leaves it for the request line:
// controls, space, non-ASCII bytes and " < > ` { } | \ ^ become %XX; '%' and everything else
// stay as written. Kagi's sign-in redirect carries raw spaces; sent raw they end the request
// target and the next hop answers 400.
char *url_request_form(Arena *arena, const char *url, size_t length);

// "about:..." in any case: the core's own pages (browser_about.c), never fetched.
int url_is_about(const char *url, size_t length);

// "file:///absolute/path" (empty or "localhost" authority, path from the root): a local file, which the
// core reads itself (browser_fetch.c send_hop). The only way into one is the URL bar and the command
// line (url_from_typed) or a link on a page that is already a file: url_resolve never makes a file: URL
// from an http(s) base, so a web page cannot name a local file.
int url_is_file(const char *url, size_t length);
// The filesystem path of a file: URL, percent-decoded, query and fragment cut; a "/C:/x" path is "C:/x".
// NULL when it is no file: URL, names another host, or decodes to a NUL.
char *url_file_path(Arena *arena, const char *url, size_t length);

// The URL bar: an address when the text looks like one (an about: page is one), else a search
// with engine (custom: template with %s). NULL for empty text.
char *url_from_typed(Arena *arena, const char *typed, size_t length, int engine, const char *search_template);
int url_looks_like_address(const char *text, size_t length);
// A bare host ("example.com/a") gets https://; NULL when the result is not an http(s) URL or
// an about: page.
char *url_normalize_typed(Arena *arena, const char *typed, size_t length);
char *url_search(Arena *arena, int engine, const char *query, size_t length, const char *search_template);
int url_is_search_template(const char *search_template);
// "[custom search]" for a URL made from the custom template (it may carry a token), else url.
const char *url_redact_custom_search(const char *url, const char *search_template);

// application/x-www-form-urlencoded, UTF-8, form.c's rules: alphanumerics and *-._ stay,
// space is '+', the rest %XX.
char *url_form_encode(Arena *arena, const char *text, size_t length);

// Where a form submission goes: action (raw attribute; empty = the document) against base;
// GET replaces query and fragment with the encoded entries, POST keeps the URL. NULL when
// the action is not http(s).
char *url_submission(Arena *arena, const char *base, const char *action, size_t action_length, const char *encoded, int is_post);

// data:[<type>][;base64],<data> -> bytes (arena, NUL after them) and the type (arena, "" when
// none). NULL when url is not a data: URL this reads.
uint8_t *url_data_bytes(Arena *arena, const char *url, size_t length, size_t *byte_length, char **type);

// Sec-Fetch-Site of a request for url made by the page at site (NULL: a navigation, "none"):
// same-origin, same-site (same scheme and last two host labels: a stand-in for the
// registrable domain that misjudges co.uk-style suffixes, as m18 did) or cross-site.
const char *url_fetch_site(const char *url, const char *site);

// HTML text escaped for the shell's own message pages: & < > ".
char *html_escape(Arena *arena, const char *text, size_t length);

#endif
