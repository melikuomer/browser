// URL rules of the browser core; see url.h. Moved from Page.java in #67 with its tests
// (tests/test_url.c carries PageTest's cases), so the behaviour the phone had is the
// behaviour the C core has.
#include "url.h"

#include <string.h>

static int ascii_lower(int character)
{
    return character >= 'A' && character <= 'Z' ? character + 32 : character;
}

static int equal_ignoring_case(const char *left, size_t left_length, const char *right, size_t right_length)
{
    if (left_length != right_length)
        return 0;
    for (size_t index = 0; index < left_length; index++) {
        if (ascii_lower((unsigned char)left[index]) != ascii_lower((unsigned char)right[index]))
            return 0;
    }
    return 1;
}

static int is_digit(int character)
{
    return character >= '0' && character <= '9';
}

static int is_scheme_character(int character, int first)
{
    if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z'))
        return 1;
    return !first && (is_digit(character) || character == '+' || character == '-' || character == '.');
}

// Java's String.trim: everything at or below U+0020 at either end.
static void trim(const char **text, size_t *length)
{
    while (*length > 0 && (unsigned char)(*text)[0] <= 0x20) {
        (*text)++;
        (*length)--;
    }
    while (*length > 0 && (unsigned char)(*text)[*length - 1] <= 0x20)
        (*length)--;
}

static char *copy_text(Arena *arena, const char *text, size_t length)
{
    char *copy = arena_push(arena, length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length);
    copy[length] = 0;
    return copy;
}

// ---- splitting ---------------------------------------------------------------------------

static size_t scheme_length_of(const char *text, size_t length)
{
    size_t scheme = 0;
    while (scheme < length && is_scheme_character((unsigned char)text[scheme], scheme == 0))
        scheme++;
    return scheme > 0 && scheme < length && text[scheme] == ':' ? scheme : 0;
}

int url_split(const char *url, size_t length, UrlParts *parts)
{
    memset(parts, 0, sizeof *parts);
    size_t scheme = scheme_length_of(url, length);
    if (scheme == 0)
        return -1;
    parts->scheme_length = (uint32_t)scheme;
    size_t position = scheme + 1;
    if (length - position >= 2 && url[position] == '/' && url[position + 1] == '/') {
        position += 2;
        parts->has_authority = 1;
        parts->authority_start = (uint32_t)position;
        size_t end = position;
        while (end < length && url[end] != '/' && url[end] != '?' && url[end] != '#')
            end++;
        parts->authority_length = (uint32_t)(end - position);
        // userinfo@ is skipped: the host starts after the last '@'.
        size_t host = position;
        for (size_t at = position; at < end; at++) {
            if (url[at] == '@')
                host = at + 1;
        }
        size_t host_end = end;
        if (host < end && url[host] == '[') {
            size_t close = host;
            while (close < end && url[close] != ']')
                close++;
            host_end = close < end ? close + 1 : end;
        } else {
            for (size_t colon = host; colon < end; colon++) {
                if (url[colon] == ':') {
                    host_end = colon;
                    break;
                }
            }
        }
        parts->host_start = (uint32_t)host;
        parts->host_length = (uint32_t)(host_end - host);
        if (host_end < end && url[host_end] == ':') {
            parts->port_start = (uint32_t)(host_end + 1);
            parts->port_length = (uint32_t)(end - host_end - 1);
        }
        position = end;
    }
    parts->path_start = (uint32_t)position;
    size_t path_end = position;
    while (path_end < length && url[path_end] != '?' && url[path_end] != '#')
        path_end++;
    parts->path_length = (uint32_t)(path_end - position);
    position = path_end;
    if (position < length && url[position] == '?') {
        parts->has_query = 1;
        parts->query_start = (uint32_t)(position + 1);
        size_t query_end = position + 1;
        while (query_end < length && url[query_end] != '#')
            query_end++;
        parts->query_length = (uint32_t)(query_end - position - 1);
        position = query_end;
    }
    if (position < length && url[position] == '#') {
        parts->has_fragment = 1;
        parts->fragment_start = (uint32_t)(position + 1);
        parts->fragment_length = (uint32_t)(length - position - 1);
    }
    return 0;
}

static int is_http_scheme(const char *url, const UrlParts *parts)
{
    return equal_ignoring_case(url, parts->scheme_length, "http", 4) || equal_ignoring_case(url, parts->scheme_length, "https", 5);
}

int url_is_http(const char *url, size_t length)
{
    UrlParts parts;
    if (url_split(url, length, &parts) != 0 || !is_http_scheme(url, &parts) || !parts.has_authority || parts.host_length == 0)
        return 0;
    // java.net.URL refused a port that is not a number ("https://javascript:alert(1)").
    uint32_t port = 0;
    for (uint32_t index = 0; index < parts.port_length; index++) {
        char character = url[parts.port_start + index];
        if (!is_digit((unsigned char)character))
            return 0;
        port = port * 10 + (uint32_t)(character - '0');
        if (port > 65535)
            return 0;
    }
    return 1;
}

int url_is_file(const char *url, size_t length)
{
    UrlParts parts;
    if (url_split(url, length, &parts) != 0 || !equal_ignoring_case(url, parts.scheme_length, "file", 4) || !parts.has_authority)
        return 0;
    int local = parts.authority_length == 0 || (parts.authority_length == 9 && equal_ignoring_case(url + parts.authority_start, 9, "localhost", 9));
    return local && parts.path_length > 0 && url[parts.path_start] == '/';
}

// ---- resolution (RFC 3986 5.2) -----------------------------------------------------------

// RFC 3986 5.2.4 over path (which starts with '/' or is empty), written to output; returns
// the length. "." and ".." as the last segment leave a trailing slash.
static size_t remove_dot_segments(char *output, const char *path, size_t length)
{
    size_t written = 0;
    size_t position = 0;
    if (length == 0)
        return 0;
    while (position < length) {
        size_t segment_start = path[position] == '/' ? position + 1 : position;
        size_t segment_end = segment_start;
        while (segment_end < length && path[segment_end] != '/')
            segment_end++;
        size_t segment_length = segment_end - segment_start;
        int last = segment_end >= length;
        if (segment_length == 1 && path[segment_start] == '.') {
            if (last)
                output[written++] = '/';
        } else if (segment_length == 2 && path[segment_start] == '.' && path[segment_start + 1] == '.') {
            while (written > 0 && output[written - 1] != '/')
                written--;
            if (written > 0)
                written--;
            if (last)
                output[written++] = '/';
        } else {
            output[written++] = '/';
            memcpy(output + written, path + segment_start, segment_length);
            written += segment_length;
        }
        position = segment_end;
    }
    if (written == 0)
        output[written++] = '/';
    return written;
}

// Lowercases the scheme of an absolute URL in place (java.net.URL's toString did).
static void lower_scheme(char *url, size_t scheme_length)
{
    for (size_t index = 0; index < scheme_length; index++)
        url[index] = (char)ascii_lower((unsigned char)url[index]);
}

// Lowercases the host of an absolute URL in place. Hosts are case-insensitive and every browser
// stores them lowercased (WHATWG host parser), so the request line, cookies and origin checks
// all see one spelling: open-slum.org links "https://Randombook.org", and with the host as
// typed the page's module scripts resolved against a host the JS side had lowercased (#126).
// ASCII only; a non-ASCII host would need IDNA, which nothing here does yet.
static void lower_host(char *url, size_t length)
{
    UrlParts parts;
    if (url_split(url, length, &parts) != 0 || !parts.has_authority)
        return;
    for (size_t index = parts.host_start; index < parts.host_start + parts.host_length; index++)
        url[index] = (char)ascii_lower((unsigned char)url[index]);
}

char *url_resolve(Arena *arena, const char *base, const char *href, size_t href_length)
{
    if (!base || !href)
        return NULL;
    size_t base_length = strlen(base);
    UrlParts base_parts;
    if (url_split(base, base_length, &base_parts) != 0)
        return NULL;
    // Tabs and newlines go anywhere in the href (hrefs split across source lines), then the
    // ends are trimmed.
    char *clean = arena_push(arena, href_length + 1);
    if (!clean)
        return NULL;
    size_t clean_length = 0;
    for (size_t index = 0; index < href_length; index++) {
        char character = href[index];
        if (character == '\t' || character == '\n' || character == '\r')
            continue;
        clean[clean_length++] = character;
    }
    const char *spec = clean;
    trim(&spec, &clean_length);
    // Worst case: the whole base plus the whole href plus a slash.
    size_t capacity = base_length + clean_length + 4;
    char *output = arena_push(arena, capacity);
    char *merged = arena_push(arena, capacity);
    if (!output || !merged)
        return NULL;
    size_t length = 0;
    size_t spec_scheme = scheme_length_of(spec, clean_length);
    // "http:foo" with the base's own scheme and no "//" is relative (RFC 3986 5.2.2 allows
    // it for backwards compatibility; java.net.URL and browsers do it).
    if (spec_scheme > 0 && equal_ignoring_case(spec, spec_scheme, base, base_parts.scheme_length)
        && !(clean_length >= spec_scheme + 3 && spec[spec_scheme + 1] == '/' && spec[spec_scheme + 2] == '/')) {
        spec += spec_scheme + 1;
        clean_length -= spec_scheme + 1;
        spec_scheme = 0;
    }
    if (spec_scheme > 0) {
        memcpy(output, spec, clean_length);
        length = clean_length;
        lower_scheme(output, spec_scheme);
    } else if (clean_length >= 2 && spec[0] == '/' && spec[1] == '/') {
        memcpy(output, base, base_parts.scheme_length + 1);
        length = base_parts.scheme_length + 1;
        memcpy(output + length, spec, clean_length);
        length += clean_length;
        lower_scheme(output, base_parts.scheme_length);
    } else {
        if (!base_parts.has_authority)
            return NULL;
        // scheme://authority from the base.
        size_t prefix = base_parts.path_start;
        memcpy(output, base, prefix);
        length = prefix;
        lower_scheme(output, base_parts.scheme_length);
        size_t spec_path_length = 0;
        while (spec_path_length < clean_length && spec[spec_path_length] != '?' && spec[spec_path_length] != '#')
            spec_path_length++;
        const char *rest = spec + spec_path_length;
        size_t rest_length = clean_length - spec_path_length;
        if (spec_path_length == 0) {
            // Empty path: the base's path, and its query unless the href brings one. A bare
            // "?q" keeps the last path segment (RFC 3986; java.net.URL dropped it).
            memcpy(output + length, base + base_parts.path_start, base_parts.path_length);
            length += base_parts.path_length;
            if (rest_length == 0 || rest[0] == '#') {
                if (base_parts.has_query) {
                    output[length++] = '?';
                    memcpy(output + length, base + base_parts.query_start, base_parts.query_length);
                    length += base_parts.query_length;
                }
            }
        } else {
            size_t merged_length = 0;
            if (spec[0] == '/') {
                memcpy(merged, spec, spec_path_length);
                merged_length = spec_path_length;
            } else {
                // The base path up to its last '/', then the href's path.
                size_t directory = base_parts.path_length;
                while (directory > 0 && base[base_parts.path_start + directory - 1] != '/')
                    directory--;
                if (directory == 0) {
                    merged[merged_length++] = '/';
                } else {
                    memcpy(merged, base + base_parts.path_start, directory);
                    merged_length = directory;
                }
                memcpy(merged + merged_length, spec, spec_path_length);
                merged_length += spec_path_length;
            }
            length += remove_dot_segments(output + length, merged, merged_length);
        }
        memcpy(output + length, rest, rest_length);
        length += rest_length;
    }
    output[length] = 0;
    // A page that is itself a local file may link to local files (its sheets, images, other pages);
    // no other page may, or any site could name /etc/passwd.
    if (!url_is_http(output, length) && !(url_is_file(base, base_length) && url_is_file(output, length)))
        return NULL;
    lower_host(output, length);
    return output;
}

// ---- request form and encodings ------------------------------------------------------------

static const char hex_digits[] = "0123456789ABCDEF";

char *url_request_form(Arena *arena, const char *url, size_t length)
{
    size_t unsafe = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)url[index];
        if (byte <= 0x20 || byte >= 0x7F || strchr("\"<>`{}|\\^", byte))
            unsafe++;
    }
    char *output = arena_push(arena, length + unsafe * 2 + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)url[index];
        if (byte <= 0x20 || byte >= 0x7F || (byte && strchr("\"<>`{}|\\^", byte))) {
            output[written++] = '%';
            output[written++] = hex_digits[byte >> 4];
            output[written++] = hex_digits[byte & 15];
        } else {
            output[written++] = (char)byte;
        }
    }
    output[written] = 0;
    return output;
}

char *url_form_encode(Arena *arena, const char *text, size_t length)
{
    char *output = arena_push(arena, length * 3 + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        int keep = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || is_digit(byte) || byte == '*' || byte == '-' || byte == '.'
                   || byte == '_';
        if (keep) {
            output[written++] = (char)byte;
        } else if (byte == ' ') {
            output[written++] = '+';
        } else {
            output[written++] = '%';
            output[written++] = hex_digits[byte >> 4];
            output[written++] = hex_digits[byte & 15];
        }
    }
    output[written] = 0;
    return output;
}

// ---- the URL bar -------------------------------------------------------------------------

static int find(const char *text, size_t length, const char *needle, size_t *at)
{
    size_t needle_length = strlen(needle);
    for (size_t index = 0; index + needle_length <= length; index++) {
        if (memcmp(text + index, needle, needle_length) == 0) {
            *at = index;
            return 1;
        }
    }
    return 0;
}

// Character.isWhitespace for the ASCII range (the URL bar's text is UTF-8; no non-ASCII
// character a host could contain is whitespace that matters here).
static int is_space(unsigned char character)
{
    return character == ' ' || (character >= 0x09 && character <= 0x0D) || (character >= 0x1C && character <= 0x1F);
}

int url_is_about(const char *url, size_t length)
{
    return length >= 6 && equal_ignoring_case(url, 6, "about:", 6);  // "about:" alone is the index (#134)
}

int url_looks_like_address(const char *text, size_t length)
{
    size_t scheme_end;
    if (find(text, length, "://", &scheme_end) && scheme_end > 0)
        return equal_ignoring_case(text, scheme_end, "http", 4) || equal_ignoring_case(text, scheme_end, "https", 5);
    size_t host_end = length;
    for (size_t index = 0; index < length; index++) {
        if (text[index] == '/' || text[index] == '?' || text[index] == '#') {
            host_end = index;
            break;
        }
    }
    if (host_end == 0)
        return 0;
    for (size_t index = 0; index < host_end; index++) {
        if (is_space((unsigned char)text[index]))
            return 0;
    }
    size_t port = host_end;
    for (size_t index = host_end; index > 0; index--) {
        if (text[index - 1] == ':') {
            port = index - 1;
            break;
        }
    }
    if (port < host_end) {
        if (port + 1 == host_end)
            return 0;
        for (size_t index = port + 1; index < host_end; index++) {
            if (!is_digit((unsigned char)text[index]))
                return 0;
        }
        host_end = port;
    }
    if (equal_ignoring_case(text, host_end, "localhost", 9))
        return 1;
    // Labels: at least two, none empty; four all-digit labels are an IPv4 address; else the
    // last label is two or more letters (non-ASCII counts as a letter: IDN top-level domains).
    uint32_t labels = 0;
    uint32_t digit_labels = 0;
    size_t label_start = 0;
    size_t last_start = 0;
    for (size_t index = 0; index <= host_end; index++) {
        if (index < host_end && text[index] != '.')
            continue;
        if (index == label_start)
            return 0;
        int digits = 1;
        for (size_t at = label_start; at < index; at++) {
            if (!is_digit((unsigned char)text[at]))
                digits = 0;
        }
        labels++;
        digit_labels += (uint32_t)digits;
        last_start = label_start;
        label_start = index + 1;
    }
    if (labels < 2)
        return 0;
    if (labels == 4 && digit_labels == 4)
        return 1;
    size_t characters = 0;
    for (size_t index = last_start; index < host_end; index++) {
        unsigned char byte = (unsigned char)text[index];
        if ((byte & 0xC0) == 0x80)
            continue;  // a UTF-8 continuation byte: same character
        characters++;
        int letter = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte >= 0x80;
        if (!letter)
            return 0;
    }
    return characters >= 2;
}

// An about: page as typed: the scheme lowercased, the rest as written. NULL when it holds
// whitespace: "about: dom" is a search, as in other browsers.
static char *about_typed(Arena *arena, const char *typed, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        if (is_space((unsigned char)typed[index]))
            return NULL;
    }
    char *copy = copy_text(arena, typed, length);
    if (copy)
        memcpy(copy, "about:", 6);
    return copy;
}

char *url_normalize_typed(Arena *arena, const char *typed, size_t length)
{
    trim(&typed, &length);
    if (length == 0)
        return NULL;
    if (url_is_about(typed, length))
        return about_typed(arena, typed, length);
    size_t scheme_end;
    char *candidate;
    size_t candidate_length;
    if (find(typed, length, "://", &scheme_end)) {
        candidate = copy_text(arena, typed, length);
        candidate_length = length;
    } else {
        candidate_length = length + 8;
        candidate = arena_push(arena, candidate_length + 1);
        if (candidate) {
            memcpy(candidate, "https://", 8);
            memcpy(candidate + 8, typed, length);
            candidate[candidate_length] = 0;
        }
    }
    if (!candidate)
        return NULL;
    UrlParts parts;
    if (url_split(candidate, candidate_length, &parts) != 0)
        return NULL;
    lower_scheme(candidate, parts.scheme_length);
    lower_host(candidate, candidate_length);
    return url_is_http(candidate, candidate_length) ? candidate : NULL;
}

int url_is_search_template(const char *search_template)
{
    if (!search_template || !strstr(search_template, "%s"))
        return 0;
    const char *text = search_template;
    size_t length = strlen(text);
    if (length > 2048)
        return 0;
    trim(&text, &length);
    return (length >= 8 && equal_ignoring_case(text, 8, "https://", 8)) || (length >= 7 && equal_ignoring_case(text, 7, "http://", 7));
}

char *url_search(Arena *arena, int engine, const char *query, size_t length, const char *search_template)
{
    trim(&query, &length);
    char *encoded = url_form_encode(arena, query, length);
    if (!encoded)
        return NULL;
    size_t encoded_length = strlen(encoded);
    const char *prefix = "https://www.google.com/search?q=";
    if (engine == SEARCH_DUCKDUCKGO)
        prefix = "https://html.duckduckgo.com/html/?q=";
    if (engine == SEARCH_CUSTOM && url_is_search_template(search_template)) {
        // Every %s is the query (String.replace replaced them all).
        size_t template_length = strlen(search_template);
        size_t holes = 0;
        for (const char *at = strstr(search_template, "%s"); at; at = strstr(at + 2, "%s"))
            holes++;
        char *output = arena_push(arena, template_length + holes * encoded_length + 1);
        if (!output)
            return NULL;
        size_t written = 0;
        const char *from = search_template;
        for (const char *at = strstr(from, "%s"); at; at = strstr(from, "%s")) {
            memcpy(output + written, from, (size_t)(at - from));
            written += (size_t)(at - from);
            memcpy(output + written, encoded, encoded_length);
            written += encoded_length;
            from = at + 2;
        }
        size_t tail = strlen(from);
        memcpy(output + written, from, tail);
        written += tail;
        output[written] = 0;
        return output;
    }
    size_t prefix_length = strlen(prefix);
    char *output = arena_push(arena, prefix_length + encoded_length + 1);
    if (!output)
        return NULL;
    memcpy(output, prefix, prefix_length);
    memcpy(output + prefix_length, encoded, encoded_length + 1);
    return output;
}

char *url_from_typed(Arena *arena, const char *typed, size_t length, int engine, const char *search_template)
{
    trim(&typed, &length);
    if (length == 0)
        return NULL;
    if (url_is_about(typed, length)) {
        char *page = about_typed(arena, typed, length);
        if (page)
            return page;
    }
    // data: is an address only when typed (links to it stay rejected, see url_resolve). Without
    // the comma it is not a valid data URL, so the words still go to search. javascript: is
    // deliberately not handled here.
    if (length >= 5 && equal_ignoring_case(typed, 5, "data:", 5) && memchr(typed, ',', length)) {
        char *data_url = copy_text(arena, typed, length);
        if (data_url)
            memcpy(data_url, "data:", 5);
        return data_url;
    }
    // A local file: "file:///x", "file:/x", "file://localhost/x", an absolute path ("/x") or a drive path
    // ("C:\\x", "C:/x"). An absolute path never was a search: #189 sent a path given on the command line
    // to google.com. Other hosts ("file://server/x") and the relative "file:x" are not files here.
    int drive_path = length >= 3 && ((typed[0] | 32) >= 'a' && (typed[0] | 32) <= 'z') && typed[1] == ':' && (typed[2] == '\\' || typed[2] == '/');
    int posix_path = length >= 1 && typed[0] == '/' && !(length >= 2 && typed[1] == '/');
    const char *file_path = NULL;
    size_t file_path_length = 0;
    int percent_is_literal = 0;
    if (length >= 5 && equal_ignoring_case(typed, 5, "file:", 5)) {
        file_path = typed + 5;
        file_path_length = length - 5;
        if (file_path_length >= 2 && file_path[0] == '/' && file_path[1] == '/') {
            file_path += 2;
            file_path_length -= 2;
            size_t host_length = 0;
            while (host_length < file_path_length && file_path[host_length] != '/')
                host_length++;
            if (host_length == 0 || (host_length == 9 && equal_ignoring_case(file_path, 9, "localhost", 9))) {
                file_path += host_length;
                file_path_length -= host_length;
            } else {
                file_path = NULL;
            }
        }
        if (file_path && (file_path_length == 0 || file_path[0] != '/'))
            file_path = NULL;
    } else if (posix_path || drive_path) {
        file_path = typed;
        file_path_length = length;
        percent_is_literal = 1;
    }
    if (file_path) {
        char *output = arena_push(arena, 7 + 1 + file_path_length * 3 + 1);
        if (!output)
            return NULL;
        size_t written = 0;
        memcpy(output, "file://", 7);
        written = 7;
        if (drive_path && file_path == typed)
            output[written++] = '/';
        for (size_t index = 0; index < file_path_length; index++) {
            unsigned char byte = (unsigned char)file_path[index];
            // What a URL cannot carry raw. A typed path is literal text, so its '%', '?' and '#' are
            // file name characters; a typed file: URL already is URL syntax and keeps them.
            int encode = byte <= 0x20 || byte == 0x7F || (percent_is_literal && (byte == '%' || byte == '?' || byte == '#'));
            if (drive_path && file_path == typed && byte == '\\')
                byte = '/';
            if (encode) {
                output[written++] = '%';
                output[written++] = hex_digits[byte >> 4];
                output[written++] = hex_digits[byte & 15];
            } else {
                output[written++] = (char)byte;
            }
        }
        output[written] = 0;
        return output;
    }
    if (url_looks_like_address(typed, length)) {
        char *url = url_normalize_typed(arena, typed, length);
        if (url)
            return url;
    }
    return url_search(arena, engine, typed, length, search_template);
}

const char *url_redact_custom_search(const char *url, const char *search_template)
{
    if (!url || !url_is_search_template(search_template))
        return url;
    size_t prefix_length = (size_t)(strstr(search_template, "%s") - search_template);
    return strncmp(url, search_template, prefix_length) == 0 ? "[custom search]" : url;
}

char *url_submission(Arena *arena, const char *base, const char *action, size_t action_length, const char *encoded, int is_post)
{
    const char *trimmed = action;
    size_t trimmed_length = action_length;
    trim(&trimmed, &trimmed_length);
    char *resolved = trimmed_length == 0 ? copy_text(arena, base, strlen(base)) : url_resolve(arena, base, action, action_length);
    if (!resolved)
        return NULL;
    if (is_post)
        return resolved;
    size_t cut = strcspn(resolved, "?#");
    size_t encoded_length = strlen(encoded);
    char *output = arena_push(arena, cut + 1 + encoded_length + 1);
    if (!output)
        return NULL;
    memcpy(output, resolved, cut);
    output[cut] = '?';
    memcpy(output + cut + 1, encoded, encoded_length + 1);
    return output;
}

// ---- data: URLs --------------------------------------------------------------------------

static int hex_value(int character)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    character = ascii_lower(character);
    if (character >= 'a' && character <= 'f')
        return character - 'a' + 10;
    return -1;
}

char *url_file_path(Arena *arena, const char *url, size_t length)
{
    if (!url_is_file(url, length))
        return NULL;
    UrlParts parts;
    url_split(url, length, &parts);
    const char *path = url + parts.path_start;
    char *output = arena_push(arena, parts.path_length + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    for (size_t index = 0; index < parts.path_length; index++) {
        int high = -1;
        int low = -1;
        if (path[index] == '%' && index + 2 < parts.path_length) {
            high = hex_value((unsigned char)path[index + 1]);
            low = hex_value((unsigned char)path[index + 2]);
        }
        if (high >= 0 && low >= 0) {
            output[written++] = (char)(high * 16 + low);
            index += 2;
        } else {
            output[written++] = path[index];
        }
    }
    output[written] = 0;
    // A NUL would end the path early: a different file than the one the URL names.
    if (strlen(output) != written)
        return NULL;
    // "/C:/x" is how a drive path sits in a URL; the filesystem wants "C:/x".
    int drive = written >= 3 && ((output[1] | 32) >= 'a' && (output[1] | 32) <= 'z') && output[2] == ':' && (written == 3 || output[3] == '/');
    if (drive)
        memmove(output, output + 1, written);
    return output;
}

static int base64_value(int character)
{
    if (character >= 'A' && character <= 'Z')
        return character - 'A';
    if (character >= 'a' && character <= 'z')
        return character - 'a' + 26;
    if (character >= '0' && character <= '9')
        return character - '0' + 52;
    if (character == '+' || character == '-')
        return 62;
    if (character == '/' || character == '_')
        return 63;
    return -1;
}

uint8_t *url_data_bytes(Arena *arena, const char *url, size_t length, size_t *byte_length, char **type)
{
    if (length < 5 || !equal_ignoring_case(url, 5, "data:", 5))
        return NULL;
    size_t comma = 5;
    while (comma < length && url[comma] != ',')
        comma++;
    if (comma >= length)
        return NULL;
    const char *header = url + 5;
    size_t header_length = comma - 5;
    int base64 = header_length >= 7 && equal_ignoring_case(header + header_length - 7, 7, ";base64", 7);
    if (type) {
        size_t type_length = base64 ? header_length - 7 : header_length;
        *type = copy_text(arena, header, type_length);
        if (!*type)
            return NULL;
    }
    const char *payload = url + comma + 1;
    size_t payload_length = length - comma - 1;
    uint8_t *bytes = arena_push(arena, payload_length + 1);
    if (!bytes)
        return NULL;
    size_t written = 0;
    if (base64) {
        // The MIME decoder's rule: characters outside the alphabet are skipped; %2B %2F %3D
        // (a URL-escaped payload) count as + / =.
        uint32_t accumulator = 0;
        int bits = 0;
        for (size_t index = 0; index < payload_length; index++) {
            int character = (unsigned char)payload[index];
            if (character == '%' && index + 2 < payload_length) {
                int high = hex_value((unsigned char)payload[index + 1]);
                int low = hex_value((unsigned char)payload[index + 2]);
                int decoded = high >= 0 && low >= 0 ? high * 16 + low : -1;
                if (decoded == '+' || decoded == '/' || decoded == '=') {
                    character = decoded;
                    index += 2;
                }
            }
            if (character == '=')
                break;
            int value = base64_value(character);
            if (value < 0)
                continue;
            accumulator = (accumulator << 6) | (uint32_t)value;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                bytes[written++] = (uint8_t)(accumulator >> bits);
            }
        }
    } else {
        for (size_t index = 0; index < payload_length; index++) {
            unsigned char character = (unsigned char)payload[index];
            if (character == '%') {
                if (index + 2 >= payload_length)
                    return NULL;
                int high = hex_value((unsigned char)payload[index + 1]);
                int low = hex_value((unsigned char)payload[index + 2]);
                if (high < 0 || low < 0)
                    return NULL;  // URLDecoder refused a broken escape; so does this
                bytes[written++] = (uint8_t)(high * 16 + low);
                index += 2;
            } else {
                bytes[written++] = character;
            }
        }
    }
    bytes[written] = 0;
    *byte_length = written;
    return bytes;
}

// ---- Sec-Fetch-Site ------------------------------------------------------------------------

static void last_two_labels(const char *host, size_t length, const char **start, size_t *result_length)
{
    size_t dots = 0;
    size_t cut = 0;
    for (size_t index = length; index > 0; index--) {
        if (host[index - 1] == '.') {
            dots++;
            if (dots == 2) {
                cut = index;
                break;
            }
        }
    }
    *start = host + cut;
    *result_length = length - cut;
}

const char *url_fetch_site(const char *url, const char *site)
{
    if (!site)
        return "none";
    UrlParts target;
    UrlParts from;
    size_t url_length = strlen(url);
    size_t site_length = strlen(site);
    if (url_split(url, url_length, &target) != 0 || url_split(site, site_length, &from) != 0)
        return "cross-site";
    if (!equal_ignoring_case(url, target.scheme_length, site, from.scheme_length))
        return "cross-site";
    const char *target_host = url + target.host_start;
    const char *from_host = site + from.host_start;
    if (equal_ignoring_case(target_host, target.host_length, from_host, from.host_length) && target.port_length == from.port_length
        && memcmp(url + target.port_start, site + from.port_start, target.port_length) == 0)
        return "same-origin";
    const char *target_labels;
    size_t target_labels_length;
    const char *from_labels;
    size_t from_labels_length;
    last_two_labels(target_host, target.host_length, &target_labels, &target_labels_length);
    last_two_labels(from_host, from.host_length, &from_labels, &from_labels_length);
    return equal_ignoring_case(target_labels, target_labels_length, from_labels, from_labels_length) ? "same-site" : "cross-site";
}

char *html_escape(Arena *arena, const char *text, size_t length)
{
    char *output = arena_push(arena, length * 6 + 1);
    if (!output)
        return NULL;
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {
        const char *replacement = NULL;
        switch (text[index]) {
        case '&':
            replacement = "&amp;";
            break;
        case '<':
            replacement = "&lt;";
            break;
        case '>':
            replacement = "&gt;";
            break;
        case '"':
            replacement = "&quot;";
            break;
        default:
            output[written++] = text[index];
            continue;
        }
        size_t replacement_length = strlen(replacement);
        memcpy(output + written, replacement, replacement_length);
        written += replacement_length;
    }
    output[written] = 0;
    return output;
}
