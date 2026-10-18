// Cookie jar: see cookie.h for what is modelled. RFC 6265 section numbers in the comments.
#include "cookie.h"

#include <stdlib.h>
#include <string.h>

// ---- small text helpers -------------------------------------------------------------------

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int is_space(char character)
{
    return character == ' ' || character == '\t';
}

static void trim(const char **text, size_t *length)
{
    while (*length && is_space(**text)) {
        (*text)++;
        (*length)--;
    }
    while (*length && is_space((*text)[*length - 1]))
        (*length)--;
}

static int equals_ignoring_case(const char *text, size_t length, const char *word)
{
    size_t word_length = strlen(word);
    if (length != word_length)
        return 0;
    for (size_t index = 0; index < length; index++) {
        if (lower(text[index]) != word[index])
            return 0;
    }
    return 1;
}

// ---- URLs -----------------------------------------------------------------------------------

typedef struct UrlParts {
    int https;
    char host[256];  // lowercase, no trailing dot
    size_t host_length;
    const char *path;  // points into the URL; "/" when it has none
    size_t path_length;
} UrlParts;

// http(s) URLs only: cookies mean nothing to data:, file: or about:. 0 on success.
static int parse_url(const char *url, UrlParts *parts)
{
    if (!url)
        return -1;
    const char *scheme_end = strstr(url, "://");
    if (!scheme_end)
        return -1;
    size_t scheme_length = (size_t)(scheme_end - url);
    if (equals_ignoring_case(url, scheme_length, "https"))
        parts->https = 1;
    else if (equals_ignoring_case(url, scheme_length, "http"))
        parts->https = 0;
    else
        return -1;
    const char *authority = scheme_end + 3;
    size_t authority_length = strcspn(authority, "/?#");
    // userinfo@ never names the host.
    const char *at = memchr(authority, '@', authority_length);
    const char *host = at ? at + 1 : authority;
    size_t host_room = authority_length - (size_t)(host - authority);
    size_t host_length;
    if (host_room && host[0] == '[') {
        const char *close = memchr(host, ']', host_room);
        host_length = close ? (size_t)(close - host) + 1 : host_room;
    } else {
        const char *colon = memchr(host, ':', host_room);
        host_length = colon ? (size_t)(colon - host) : host_room;
    }
    while (host_length && host[host_length - 1] == '.')
        host_length--;
    if (host_length == 0 || host_length >= sizeof parts->host)
        return -1;
    for (size_t index = 0; index < host_length; index++)
        parts->host[index] = lower(host[index]);
    parts->host[host_length] = 0;
    parts->host_length = host_length;
    const char *path = authority + authority_length;
    if (*path == '/') {
        parts->path = path;
        parts->path_length = strcspn(path, "?#");
    } else {
        parts->path = "/";
        parts->path_length = 1;
    }
    return 0;
}

static int is_ip_address(const char *host, size_t length)
{
    if (length && host[0] == '[')
        return 1;
    for (size_t index = 0; index < length; index++) {
        if (!((host[index] >= '0' && host[index] <= '9') || host[index] == '.'))
            return 0;
    }
    return 1;
}

// Suffixes under which anyone can register a name. Not the whole public-suffix list (that
// is ~10K rules): every single-label TLD, plus the two-label ones common enough to matter
// here (the owner's .com.tr first). A suffix missing from this list makes cookies for
// "a.example.co.xx" settable on "example.co.xx"'s neighbours only via Domain=co.xx, which
// the single-label rule still refuses; the leak is one level, between co.xx sites.
static const char *const two_label_suffixes[] = {
    "com.tr", "net.tr", "org.tr", "gov.tr", "edu.tr", "k12.tr", "gen.tr", "biz.tr", "info.tr", "av.tr", "bel.tr", "pol.tr",
    "tsk.tr", "web.tr", "name.tr", "tel.tr", "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "ltd.uk", "plc.uk", "com.au",
    "net.au", "org.au", "edu.au", "co.jp", "ne.jp", "or.jp", "ac.jp", "co.in", "net.in", "org.in", "com.br", "net.br",
    "com.cn", "net.cn", "org.cn", "co.nz", "co.za", "com.mx", "com.ar", "com.tw", "co.kr", "com.sg", "com.hk", "co.id",
    "com.ua", "com.pl", "co.il", "com.de", "github.io", "gitlab.io", "blogspot.com", "appspot.com", "herokuapp.com",
    "vercel.app", "netlify.app", "pages.dev", "workers.dev", "web.app", "firebaseapp.com", "azurewebsites.net",
    "cloudfront.net", "s3.amazonaws.com",
};

static int is_public_suffix(const char *domain, size_t length)
{
    if (!memchr(domain, '.', length))
        return 1;
    for (size_t index = 0; index < sizeof two_label_suffixes / sizeof two_label_suffixes[0]; index++) {
        size_t suffix_length = strlen(two_label_suffixes[index]);
        if (suffix_length == length && memcmp(two_label_suffixes[index], domain, length) == 0)
            return 1;
    }
    return 0;
}

// The suffix of host made of its last `labels` labels (or the whole host).
static const char *last_labels(const char *host, size_t length, int labels, size_t *result_length)
{
    size_t position = length;
    int seen = 0;
    while (position > 0) {
        if (host[position - 1] == '.' && ++seen == labels)
            break;
        position--;
    }
    *result_length = length - position;
    return host + position;
}

const char *cookie_registrable_domain(const char *host, size_t length, size_t *result_length)
{
    *result_length = length;
    if (is_ip_address(host, length) || is_public_suffix(host, length))
        return host;
    size_t two_length;
    const char *two = last_labels(host, length, 2, &two_length);
    if (!is_public_suffix(two, two_length)) {
        *result_length = two_length;
        return two;
    }
    return last_labels(host, length, 3, result_length);
}

static int same_site(const UrlParts *request, const UrlParts *site)
{
    size_t request_length;
    size_t site_length;
    const char *request_domain = cookie_registrable_domain(request->host, request->host_length, &request_length);
    const char *site_domain = cookie_registrable_domain(site->host, site->host_length, &site_length);
    return request_length == site_length && memcmp(request_domain, site_domain, site_length) == 0;
}

// 5.1.3: host equals domain, or ends with "." + domain and is a host name.
static int domain_matches(const char *host, size_t host_length, const char *domain, size_t domain_length)
{
    if (host_length == domain_length)
        return memcmp(host, domain, host_length) == 0;
    if (host_length < domain_length + 1 || is_ip_address(host, host_length))
        return 0;
    return host[host_length - domain_length - 1] == '.' && memcmp(host + host_length - domain_length, domain, domain_length) == 0;
}

// 5.1.4
static int path_matches(const char *request_path, size_t request_length, const char *cookie_path, size_t cookie_length)
{
    if (cookie_length > request_length || memcmp(request_path, cookie_path, cookie_length) != 0)
        return 0;
    return cookie_length == request_length || cookie_path[cookie_length - 1] == '/' || request_path[cookie_length] == '/';
}

// ---- 5.1.1 dates ------------------------------------------------------------------------------

static int64_t days_from_civil(int64_t year, int month, int day)
{
    year -= month <= 2;
    int64_t era = (year >= 0 ? year : year - 399) / 400;
    int64_t year_of_era = year - era * 400;
    int64_t day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int64_t day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + day_of_era - 719468;
}

static int is_delimiter(char character)
{
    unsigned char byte = (unsigned char)character;
    return byte == 0x09 || (byte >= 0x20 && byte <= 0x2F) || (byte >= 0x3B && byte <= 0x40) || (byte >= 0x5B && byte <= 0x60) ||
           (byte >= 0x7B && byte <= 0x7E);
}

static int leading_digits(const char *text, size_t length, int minimum, int maximum, int *value)
{
    int count = 0;
    int number = 0;
    while ((size_t)count < length && text[count] >= '0' && text[count] <= '9') {
        number = number * 10 + (text[count] - '0');
        count++;
        if (count > maximum)
            return 0;
    }
    if (count < minimum)
        return 0;
    *value = number;
    return count;
}

int64_t cookie_parse_date(const char *text, size_t length)
{
    static const char months[12][4] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    int found_time = 0;
    int found_day = 0;
    int found_month = 0;
    int found_year = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int day = 0;
    int month = 0;
    int year = 0;
    size_t position = 0;
    while (position < length) {
        while (position < length && is_delimiter(text[position]))
            position++;
        size_t start = position;
        while (position < length && !is_delimiter(text[position]))
            position++;
        const char *token = text + start;
        size_t token_length = position - start;
        if (!token_length)
            continue;
        int used;
        if (!found_time && (used = leading_digits(token, token_length, 1, 2, &hour)) && (size_t)used < token_length && token[used] == ':') {
            const char *rest = token + used + 1;
            size_t rest_length = token_length - (size_t)used - 1;
            int minute_used = leading_digits(rest, rest_length, 1, 2, &minute);
            if (minute_used && (size_t)minute_used < rest_length && rest[minute_used] == ':' &&
                leading_digits(rest + minute_used + 1, rest_length - (size_t)minute_used - 1, 1, 2, &second)) {
                found_time = 1;
                continue;
            }
        }
        if (!found_day && leading_digits(token, token_length, 1, 2, &day)) {
            found_day = 1;
            continue;
        }
        if (!found_month && token_length >= 3) {
            for (int index = 0; index < 12; index++) {
                if (lower(token[0]) == months[index][0] && lower(token[1]) == months[index][1] && lower(token[2]) == months[index][2]) {
                    month = index + 1;
                    found_month = 1;
                    break;
                }
            }
            if (found_month)
                continue;
        }
        if (!found_year && leading_digits(token, token_length, 2, 4, &year)) {
            found_year = 1;
            continue;
        }
    }
    if (found_year && year >= 70 && year <= 99)
        year += 1900;
    if (found_year && year >= 0 && year <= 69)
        year += 2000;
    if (!found_time || !found_day || !found_month || !found_year || day < 1 || day > 31 || year < 1601 || hour > 23 || minute > 59 ||
        second > 59)
        return -1;
    int64_t days = days_from_civil(year, month, day);
    return ((days * 24 + hour) * 60 + minute) * 60000 + (int64_t)second * 1000;
}

// ---- the jar --------------------------------------------------------------------------------

int cookie_jar_init(CookieJar *jar)
{
    memset(jar, 0, sizeof *jar);
    if (pthread_mutex_init(&jar->lock, NULL) != 0)
        return -1;
    jar->arena = arena_create(16 * 1024);
    return jar->arena ? 0 : -1;
}

void cookie_jar_destroy(CookieJar *jar)
{
    if (jar->arena)
        arena_destroy(jar->arena);
    free(jar->cookies);
    pthread_mutex_destroy(&jar->lock);
    memset(jar, 0, sizeof *jar);
}

static void remove_at(CookieJar *jar, uint32_t index)
{
    arena_release(jar->arena, jar->cookies[index].storage);
    jar->cookies[index] = jar->cookies[jar->count - 1];
    jar->count--;
}

static void remove_all(CookieJar *jar)
{
    while (jar->count)
        remove_at(jar, jar->count - 1);
}

void cookie_jar_clear(CookieJar *jar)
{
    pthread_mutex_lock(&jar->lock);
    remove_all(jar);
    pthread_mutex_unlock(&jar->lock);
}

uint32_t cookie_jar_count(CookieJar *jar)
{
    pthread_mutex_lock(&jar->lock);
    uint32_t count = jar->count;
    pthread_mutex_unlock(&jar->lock);
    return count;
}

static void remove_expired(CookieJar *jar, int64_t now_ms)
{
    uint32_t index = 0;
    while (index < jar->count) {
        if (jar->cookies[index].expires_ms && jar->cookies[index].expires_ms <= now_ms)
            remove_at(jar, index);
        else
            index++;
    }
}

static const char *cookie_name(const Cookie *cookie)
{
    return cookie->storage;
}

static const char *cookie_value(const Cookie *cookie)
{
    return cookie->storage + cookie->name_length;
}

static const char *cookie_domain(const Cookie *cookie)
{
    return cookie->storage + cookie->name_length + cookie->value_length;
}

static const char *cookie_path(const Cookie *cookie)
{
    return cookie->storage + cookie->name_length + cookie->value_length + cookie->domain_length;
}

// Adds a cookie whose strings are copied into one block; limits make room first. 0 or -1.
static int insert(CookieJar *jar, Cookie *cookie, const char *name, const char *value, const char *domain, const char *path)
{
    size_t site_length;
    const char *site = cookie_registrable_domain(domain, cookie->domain_length, &site_length);
    // Make room: per site, then overall. The oldest goes first (creation order).
    for (int pass = 0; pass < 2; pass++) {
        for (;;) {
            uint32_t in_scope = 0;
            uint32_t oldest = UINT32_MAX;
            for (uint32_t index = 0; index < jar->count; index++) {
                if (pass == 0) {
                    size_t other_length;
                    const char *other = cookie_registrable_domain(cookie_domain(&jar->cookies[index]), jar->cookies[index].domain_length,
                                                                  &other_length);
                    if (other_length != site_length || memcmp(other, site, site_length) != 0)
                        continue;
                }
                in_scope++;
                if (oldest == UINT32_MAX || jar->cookies[index].created_ms < jar->cookies[oldest].created_ms)
                    oldest = index;
            }
            if (in_scope < (pass == 0 ? COOKIE_SITE_LIMIT : COOKIE_LIMIT) || oldest == UINT32_MAX)
                break;
            remove_at(jar, oldest);
        }
    }
    if (jar->count == jar->capacity) {
        uint32_t capacity = jar->capacity ? jar->capacity * 2 : 64;
        Cookie *grown = realloc(jar->cookies, (size_t)capacity * sizeof *grown);
        if (!grown)
            return -1;
        jar->cookies = grown;
        jar->capacity = capacity;
    }
    size_t total = (size_t)cookie->name_length + cookie->value_length + cookie->domain_length + cookie->path_length;
    char *storage = arena_alloc(jar->arena, total ? total : 1);
    if (!storage)
        return -1;
    char *at = storage;
    memcpy(at, name, cookie->name_length);
    at += cookie->name_length;
    memcpy(at, value, cookie->value_length);
    at += cookie->value_length;
    memcpy(at, domain, cookie->domain_length);
    at += cookie->domain_length;
    memcpy(at, path, cookie->path_length);
    cookie->storage = storage;
    jar->cookies[jar->count++] = *cookie;
    return 0;
}

int cookie_store(CookieJar *jar, const char *url, const char *site_url, const char *header, size_t length, int flags, int64_t now_ms)
{
    UrlParts request;
    UrlParts site;
    if (parse_url(url, &request) != 0)
        return 0;
    if (site_url && parse_url(site_url, &site) != 0)
        return 0;
    if (site_url && !same_site(&request, &site))
        return 0;  // third party: blocked
    // 5.2 step 1-4: the name-value pair up to the first ';'.
    const char *semicolon = memchr(header, ';', length);
    const char *pair = header;
    size_t pair_length = semicolon ? (size_t)(semicolon - header) : length;
    const char *equals = memchr(pair, '=', pair_length);
    const char *name = pair;
    size_t name_length = equals ? (size_t)(equals - pair) : 0;
    const char *value = equals ? equals + 1 : pair;
    size_t value_length = equals ? pair_length - name_length - 1 : pair_length;
    trim(&name, &name_length);
    trim(&value, &value_length);
    if (name_length + value_length == 0 || name_length + value_length > COOKIE_BYTES_LIMIT)
        return 0;
    for (size_t index = 0; index < name_length + value_length; index++) {
        unsigned char byte = (unsigned char)(index < name_length ? name[index] : value[index - name_length]);
        if (byte < 0x20 && byte != '\t')
            return 0;  // control characters: refused (6265bis)
    }
    int64_t expires = 0;
    int have_max_age = 0;
    const char *domain = NULL;
    size_t domain_length = 0;
    const char *path = NULL;
    size_t path_length = 0;
    int secure = 0;
    int http_only = 0;
    int same_site_mode = COOKIE_SAME_SITE_LAX;
    const char *position = semicolon ? semicolon + 1 : header + length;
    const char *end = header + length;
    while (position < end) {
        const char *next = memchr(position, ';', (size_t)(end - position));
        const char *attribute_end = next ? next : end;
        const char *key = position;
        const char *attribute_equals = memchr(key, '=', (size_t)(attribute_end - key));
        size_t key_length = (size_t)((attribute_equals ? attribute_equals : attribute_end) - key);
        const char *attribute_value = attribute_equals ? attribute_equals + 1 : attribute_end;
        size_t attribute_length = (size_t)(attribute_end - attribute_value);
        trim(&key, &key_length);
        trim(&attribute_value, &attribute_length);
        if (equals_ignoring_case(key, key_length, "expires")) {
            int64_t date = cookie_parse_date(attribute_value, attribute_length);
            if (date >= 0 && !have_max_age)
                expires = date > 0 ? date : 1;
        } else if (equals_ignoring_case(key, key_length, "max-age")) {
            // 5.2.2: digits with an optional leading '-'; anything else ignores the attribute.
            int negative = attribute_length && attribute_value[0] == '-';
            size_t digits = (size_t)negative;
            int64_t seconds = 0;
            while (digits < attribute_length && attribute_value[digits] >= '0' && attribute_value[digits] <= '9') {
                if (seconds < (int64_t)1e12)
                    seconds = seconds * 10 + (attribute_value[digits] - '0');
                digits++;
            }
            if (digits == attribute_length && digits > (size_t)negative) {
                have_max_age = 1;
                expires = negative || seconds == 0 ? 1 : now_ms + seconds * 1000;  // 1 ms after the epoch: expired
            }
        } else if (equals_ignoring_case(key, key_length, "domain")) {
            if (attribute_length && attribute_value[0] == '.') {
                attribute_value++;
                attribute_length--;
            }
            if (attribute_length) {
                domain = attribute_value;
                domain_length = attribute_length;
            }
        } else if (equals_ignoring_case(key, key_length, "path")) {
            if (attribute_length && attribute_value[0] == '/' && attribute_length <= 1024) {
                path = attribute_value;
                path_length = attribute_length;
            } else {
                path = NULL;  // 5.2.4: the default path
            }
        } else if (equals_ignoring_case(key, key_length, "secure")) {
            secure = 1;
        } else if (equals_ignoring_case(key, key_length, "httponly")) {
            http_only = 1;
        } else if (equals_ignoring_case(key, key_length, "samesite")) {
            if (equals_ignoring_case(attribute_value, attribute_length, "strict"))
                same_site_mode = COOKIE_SAME_SITE_STRICT;
            else if (equals_ignoring_case(attribute_value, attribute_length, "none"))
                same_site_mode = COOKIE_SAME_SITE_NONE;
            else
                same_site_mode = COOKIE_SAME_SITE_LAX;
        }
        position = next ? next + 1 : end;
    }
    if ((flags & COOKIE_FROM_SCRIPT) && http_only)
        return 0;
    if (secure && !request.https)
        return 0;  // a Secure cookie only comes from a secure origin (6265bis)
    if (same_site_mode == COOKIE_SAME_SITE_NONE && !secure)
        return 0;  // what Chrome does with SameSite=None without Secure
    // 5.3 step 5-6: Domain must cover the request host and not be a public suffix.
    char domain_lowered[256];
    int host_only = 1;
    if (domain) {
        if (domain_length >= sizeof domain_lowered)
            return 0;
        for (size_t index = 0; index < domain_length; index++)
            domain_lowered[index] = lower(domain[index]);
        if (is_public_suffix(domain_lowered, domain_length)) {
            if (domain_length != request.host_length || memcmp(domain_lowered, request.host, domain_length) != 0)
                return 0;
        } else {
            if (!domain_matches(request.host, request.host_length, domain_lowered, domain_length))
                return 0;
            host_only = 0;
        }
    }
    if (host_only) {
        memcpy(domain_lowered, request.host, request.host_length);
        domain_length = request.host_length;
    }
    if (!path) {
        // 5.1.4 default-path: the request path up to its last '/', or "/".
        path = request.path;
        path_length = request.path_length;
        while (path_length > 1 && path[path_length - 1] != '/')
            path_length--;
        if (path_length > 1)
            path_length--;
        if (path_length <= 1) {
            path = "/";
            path_length = 1;
        }
    }
    // Prefixes (6265bis 4.1.3).
    if (name_length >= 9 && memcmp(name, "__Secure-", 9) == 0 && !secure)
        return 0;
    if (name_length >= 7 && memcmp(name, "__Host-", 7) == 0 && (!secure || !host_only || path_length != 1 || path[0] != '/'))
        return 0;
    pthread_mutex_lock(&jar->lock);
    remove_expired(jar, now_ms);
    int64_t created = now_ms > jar->last_created_ms ? now_ms : jar->last_created_ms + 1;
    // 5.3 step 11: an existing cookie with the same name, domain and path is replaced (and
    // keeps its creation time). Script cannot replace an HttpOnly one; plain http cannot
    // replace a Secure one (6265bis "leave secure cookies alone").
    for (uint32_t index = 0; index < jar->count; index++) {
        Cookie *old = &jar->cookies[index];
        if (old->name_length != name_length || memcmp(cookie_name(old), name, name_length) != 0)
            continue;
        if (old->secure && !request.https &&
            (domain_matches(domain_lowered, domain_length, cookie_domain(old), old->domain_length) ||
             domain_matches(cookie_domain(old), old->domain_length, domain_lowered, domain_length))) {
            pthread_mutex_unlock(&jar->lock);
            return 0;
        }
        if (old->domain_length != domain_length || memcmp(cookie_domain(old), domain_lowered, domain_length) != 0 ||
            old->path_length != path_length || memcmp(cookie_path(old), path, path_length) != 0)
            continue;
        if (old->http_only && (flags & COOKIE_FROM_SCRIPT)) {
            pthread_mutex_unlock(&jar->lock);
            return 0;
        }
        created = old->created_ms;
        remove_at(jar, index);
        break;
    }
    int stored = 1;
    if (!(expires && expires <= now_ms)) {
        Cookie cookie;
        memset(&cookie, 0, sizeof cookie);
        cookie.name_length = (uint16_t)name_length;
        cookie.value_length = (uint32_t)value_length;
        cookie.domain_length = (uint16_t)domain_length;
        cookie.path_length = (uint16_t)path_length;
        cookie.host_only = (uint8_t)host_only;
        cookie.secure = (uint8_t)secure;
        cookie.http_only = (uint8_t)http_only;
        cookie.same_site = (uint8_t)same_site_mode;
        cookie.expires_ms = expires;
        cookie.created_ms = created;
        stored = insert(jar, &cookie, name, value, domain_lowered, path) == 0;
    }
    if (created > jar->last_created_ms)
        jar->last_created_ms = created;
    pthread_mutex_unlock(&jar->lock);
    return stored;
}

typedef struct Selected {
    uint32_t index;
    uint16_t path_length;
    int64_t created_ms;
} Selected;

size_t cookie_header(CookieJar *jar, const char *url, const char *site_url, int flags, int64_t now_ms, char *output, size_t capacity)
{
    if (capacity)
        output[0] = 0;
    UrlParts request;
    UrlParts site;
    if (parse_url(url, &request) != 0)
        return 0;
    if (site_url && (parse_url(site_url, &site) != 0 || !same_site(&request, &site)))
        return 0;  // third party: nothing sent
    pthread_mutex_lock(&jar->lock);
    remove_expired(jar, now_ms);
    Selected *selected = jar->count ? malloc((size_t)jar->count * sizeof *selected) : NULL;
    uint32_t count = 0;
    for (uint32_t index = 0; selected && index < jar->count; index++) {
        const Cookie *cookie = &jar->cookies[index];
        if (cookie->host_only ? (cookie->domain_length != request.host_length || memcmp(cookie_domain(cookie), request.host, request.host_length) != 0)
                              : !domain_matches(request.host, request.host_length, cookie_domain(cookie), cookie->domain_length))
            continue;
        if (!path_matches(request.path, request.path_length, cookie_path(cookie), cookie->path_length))
            continue;
        if (cookie->secure && !request.https)
            continue;
        if (cookie->http_only && (flags & COOKIE_FROM_SCRIPT))
            continue;
        if ((flags & COOKIE_CROSS_SITE_INITIATOR) && cookie->same_site == COOKIE_SAME_SITE_STRICT)
            continue;
        if ((flags & COOKIE_CROSS_SITE_INITIATOR) && (flags & COOKIE_UNSAFE_METHOD) && cookie->same_site == COOKIE_SAME_SITE_LAX)
            continue;
        // Insertion into the order 5.4 step 2 asks for: longer paths first, then older.
        uint32_t at = count;
        while (at > 0 && (selected[at - 1].path_length < cookie->path_length ||
                          (selected[at - 1].path_length == cookie->path_length && selected[at - 1].created_ms > cookie->created_ms))) {
            selected[at] = selected[at - 1];
            at--;
        }
        selected[at] = (Selected){index, cookie->path_length, cookie->created_ms};
        count++;
    }
    size_t written = 0;
    for (uint32_t position = 0; position < count; position++) {
        const Cookie *cookie = &jar->cookies[selected[position].index];
        const char *pieces[4] = {position ? "; " : "", cookie_name(cookie), cookie->name_length ? "=" : "", cookie_value(cookie)};
        size_t lengths[4] = {position ? 2u : 0u, cookie->name_length, cookie->name_length ? 1u : 0u, cookie->value_length};
        for (int piece = 0; piece < 4; piece++) {
            if (written + lengths[piece] < capacity)
                memcpy(output + written, pieces[piece], lengths[piece]);
            written += lengths[piece];
        }
    }
    if (capacity)
        output[written < capacity ? written : capacity - 1] = 0;
    free(selected);
    pthread_mutex_unlock(&jar->lock);
    return written;
}

// ---- persistence ----------------------------------------------------------------------------
//
//   u32 magic "BRCK", u32 version, u32 payload length, u32 CRC-32 of the payload, payload:
//   u32 count, then per cookie: i64 expires, i64 created, u8 flags (secure 1, http-only 2,
//   host-only 4), u8 same-site, u16 name length, u32 value length, u16 domain length,
//   u16 path length, the four strings. Little-endian. Session cookies are not written.

#define COOKIE_FILE_MAGIC 0x4B435242u  // "BRCK"
#define COOKIE_FILE_VERSION 1u
#define COOKIE_RECORD_HEADER 28

static uint32_t crc32_of(const uint8_t *bytes, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t index = 0; index < length; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put(uint8_t **at, uint64_t value, int bytes)
{
    for (int index = 0; index < bytes; index++)
        (*at)[index] = (uint8_t)(value >> (8 * index));
    *at += bytes;
}

static uint64_t get(const uint8_t **at, int bytes)
{
    uint64_t value = 0;
    for (int index = 0; index < bytes; index++)
        value |= (uint64_t)(*at)[index] << (8 * index);
    *at += bytes;
    return value;
}

uint8_t *cookie_serialize(CookieJar *jar, int64_t now_ms, size_t *length)
{
    pthread_mutex_lock(&jar->lock);
    remove_expired(jar, now_ms);
    size_t payload = 4;
    uint32_t persistent = 0;
    for (uint32_t index = 0; index < jar->count; index++) {
        const Cookie *cookie = &jar->cookies[index];
        if (!cookie->expires_ms)
            continue;
        payload += COOKIE_RECORD_HEADER + cookie->name_length + cookie->value_length + cookie->domain_length + cookie->path_length;
        persistent++;
    }
    uint8_t *bytes = malloc(16 + payload);
    if (!bytes) {
        pthread_mutex_unlock(&jar->lock);
        return NULL;
    }
    uint8_t *at = bytes + 16;
    put(&at, persistent, 4);
    for (uint32_t index = 0; index < jar->count; index++) {
        const Cookie *cookie = &jar->cookies[index];
        if (!cookie->expires_ms)
            continue;
        put(&at, (uint64_t)cookie->expires_ms, 8);
        put(&at, (uint64_t)cookie->created_ms, 8);
        put(&at, (uint64_t)(cookie->secure | cookie->http_only << 1 | cookie->host_only << 2), 1);
        put(&at, cookie->same_site, 1);
        put(&at, cookie->name_length, 2);
        put(&at, cookie->value_length, 4);
        put(&at, cookie->domain_length, 2);
        put(&at, cookie->path_length, 2);
        size_t strings = (size_t)cookie->name_length + cookie->value_length + cookie->domain_length + cookie->path_length;
        memcpy(at, cookie->storage, strings);
        at += strings;
    }
    pthread_mutex_unlock(&jar->lock);
    uint8_t *header = bytes;
    put(&header, COOKIE_FILE_MAGIC, 4);
    put(&header, COOKIE_FILE_VERSION, 4);
    put(&header, payload, 4);
    put(&header, crc32_of(bytes + 16, payload), 4);
    *length = 16 + payload;
    return bytes;
}

int cookie_deserialize(CookieJar *jar, const uint8_t *bytes, size_t length, int64_t now_ms)
{
    pthread_mutex_lock(&jar->lock);
    remove_all(jar);
    int status = -1;
    const uint8_t *at = bytes;
    if (!bytes || length < 20 || get(&at, 4) != COOKIE_FILE_MAGIC || get(&at, 4) != COOKIE_FILE_VERSION)
        goto done;
    uint64_t payload = get(&at, 4);
    uint32_t crc = (uint32_t)get(&at, 4);
    if (payload != length - 16 || crc32_of(bytes + 16, (size_t)payload) != crc)
        goto done;
    const uint8_t *end = bytes + length;
    uint32_t count = (uint32_t)get(&at, 4);
    if (count > COOKIE_LIMIT)
        goto done;
    for (uint32_t record = 0; record < count; record++) {
        if ((size_t)(end - at) < COOKIE_RECORD_HEADER)
            goto done;
        Cookie cookie;
        memset(&cookie, 0, sizeof cookie);
        cookie.expires_ms = (int64_t)get(&at, 8);
        cookie.created_ms = (int64_t)get(&at, 8);
        uint8_t flags = (uint8_t)get(&at, 1);
        cookie.secure = flags & 1;
        cookie.http_only = (flags >> 1) & 1;
        cookie.host_only = (flags >> 2) & 1;
        cookie.same_site = (uint8_t)get(&at, 1);
        cookie.name_length = (uint16_t)get(&at, 2);
        cookie.value_length = (uint32_t)get(&at, 4);
        cookie.domain_length = (uint16_t)get(&at, 2);
        cookie.path_length = (uint16_t)get(&at, 2);
        size_t strings = (size_t)cookie.name_length + cookie.value_length + cookie.domain_length + cookie.path_length;
        if ((size_t)(end - at) < strings || cookie.name_length + cookie.value_length > COOKIE_BYTES_LIMIT || cookie.domain_length == 0 ||
            cookie.domain_length > 255 || cookie.path_length == 0 || cookie.same_site > COOKIE_SAME_SITE_NONE)
            goto done;
        const char *name = (const char *)at;
        const char *value = name + cookie.name_length;
        const char *domain = value + cookie.value_length;
        const char *path = domain + cookie.domain_length;
        at += strings;
        if (cookie.expires_ms <= now_ms)
            continue;
        if (insert(jar, &cookie, name, value, domain, path) != 0)
            goto done;
        if (cookie.created_ms > jar->last_created_ms)
            jar->last_created_ms = cookie.created_ms;
    }
    status = at == end ? 0 : -1;
done:
    if (status != 0)
        remove_all(jar);
    pthread_mutex_unlock(&jar->lock);
    return status;
}
