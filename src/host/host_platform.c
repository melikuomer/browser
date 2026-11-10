// See host_platform.h.
#include "host_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <iconv.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "../posix/websocket_link.h"
#include "download.h"
#include "file_io.h"
#include "url.h"
#include "zero_width.h"

static int64_t real_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int64_t host_now(HostPlatform *host)
{
    if (host->virtual_clock)
        return host->virtual_now;
    return real_ms() - host->real_start;
}

static void wake_loop(HostPlatform *host)
{
    pthread_mutex_lock(&host->lock);
    host->pending_wake = 1;
    pthread_cond_signal(&host->changed);
    pthread_mutex_unlock(&host->lock);
}

// ---- fixtures --------------------------------------------------------------------------------

void host_platform_add_fixture(HostPlatform *host, const char *url, const char *path)
{
    if (host->fixture_count == host->fixture_capacity) {
        uint32_t capacity = host->fixture_capacity ? host->fixture_capacity * 2 : 64;
        HostFixture *grown = realloc(host->fixtures, capacity * sizeof *grown);
        if (!grown)
            return;
        host->fixtures = grown;
        host->fixture_capacity = capacity;
    }
    // Stored in request form: that is what fetch_start sees.
    Arena *arena = arena_create(4096);
    char *wire = url_request_form(arena, url, strlen(url));
    host->fixtures[host->fixture_count].url = strdup(wire ? wire : url);
    host->fixtures[host->fixture_count].path = strdup(path);
    host->fixture_count++;
    arena_destroy(arena);
}

int host_platform_load_map(HostPlatform *host, const char *map_file, const char *fixtures_directory)
{
    size_t length = 0;
    uint8_t *bytes = file_read_all(map_file, 1 << 20, &length, NULL);
    if (!bytes)
        return -1;
    char *text = (char *)bytes;
    char *line = text;
    while (line && *line) {
        char *end = strchr(line, '\n');
        if (end)
            *end = 0;
        char *tab = strchr(line, '\t');
        if (tab) {
            *tab = 0;
            char path[2048];
            snprintf(path, sizeof path, "%s/%s", fixtures_directory, tab + 1);
            host_platform_add_fixture(host, line, path);
        }
        line = end ? end + 1 : NULL;
    }
    free(bytes);
    return 0;
}

// Same URL for a server: "https://host" and "https://host/" both request "/" (HttpURLConnection
// and this file's client alike), so an empty path matches the map's "/".
static int same_request(const char *left, const char *right)
{
    size_t left_length = strcspn(left, "#");
    size_t right_length = strcspn(right, "#");
    if (left_length == right_length && memcmp(left, right, left_length) == 0)
        return 1;
    UrlParts left_parts;
    UrlParts right_parts;
    if (url_split(left, left_length, &left_parts) != 0 || url_split(right, right_length, &right_parts) != 0)
        return 0;
    if (left_parts.path_start != right_parts.path_start || memcmp(left, right, left_parts.path_start) != 0)
        return 0;
    const char *left_rest = left + left_parts.path_start;
    const char *right_rest = right + right_parts.path_start;
    size_t left_rest_length = left_length - left_parts.path_start;
    size_t right_rest_length = right_length - right_parts.path_start;
    if (left_parts.path_length == 0 && right_rest_length == left_rest_length + 1 && right_rest[0] == '/')
        return memcmp(left_rest, right_rest + 1, left_rest_length) == 0;
    if (right_parts.path_length == 0 && left_rest_length == right_rest_length + 1 && left_rest[0] == '/')
        return memcmp(right_rest, left_rest + 1, right_rest_length) == 0;
    return 0;
}

static const char *fixture_path(HostPlatform *host, const char *url)
{
    for (uint32_t index = 0; index < host->fixture_count; index++) {
        if (same_request(host->fixtures[index].url, url))
            return host->fixtures[index].path;
    }
    return NULL;
}

// ---- HTTP/1.1 over a socket (http:// only) ----------------------------------------------------------

typedef struct HttpJob {
    HostPlatform *host;
    struct HttpJob *next;      // HostPlatform.jobs, under host->lock
    int socket_descriptor;     // -1 until connected; under host->lock, so a cancel never shuts a closed one
    int cancelled;             // under host->lock
    uint32_t id;
    uint32_t maximum;
    uint32_t timeout_ms;
    int stream;
    char *method;
    char *host_name;
    char *port;
    char *target;
    char *headers;
    size_t headers_length;
    uint8_t *body;
    size_t body_length;
} HttpJob;

static int is_cancelled(HostPlatform *host, HttpJob *job)
{
    pthread_mutex_lock(&host->lock);
    int cancelled = job->cancelled;
    pthread_mutex_unlock(&host->lock);
    return cancelled;
}

#define CANCELLED "IOException: Canceled"

static void post_complete(HostPlatform *host, uint32_t id, int status, const char *headers, size_t headers_length, const uint8_t *body,
                          size_t body_length, const char *error)
{
    __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
    browser_post_fetch_complete(host->browser, id, status, headers, headers_length, body, body_length, error);
    wake_loop(host);
}

static int send_all(int socket_descriptor, const char *bytes, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t count = send(socket_descriptor, bytes + done, length - done, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        done += (size_t)count;
    }
    return 0;
}

typedef struct Received {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
} Received;

static int receive_more(int socket_descriptor, Received *received)
{
    if (received->length + 16384 > received->capacity) {
        size_t capacity = received->capacity ? received->capacity * 2 : 65536;
        uint8_t *grown = realloc(received->bytes, capacity);
        if (!grown)
            return -1;
        received->bytes = grown;
        received->capacity = capacity;
    }
    // One byte kept for a NUL after what arrived: http_main sscanf's the status line, and glibc's
    // sscanf reads its input to a NUL (under TSan that ran off the buffer's mapping: #108).
    ssize_t count = recv(socket_descriptor, received->bytes + received->length, received->capacity - received->length - 1, 0);
    if (count < 0 && errno == EINTR)
        return 1;
    if (count < 0)
        return -2;
    received->length += (size_t)count;
    received->bytes[received->length] = 0;
    return count == 0 ? 0 : 1;
}

static void *http_main(void *argument)
{
    HttpJob *job = argument;
    HostPlatform *host = job->host;
    char error[512] = {0};
    int socket_descriptor = -1;
    Received received = {0};
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *addresses = NULL;
    if (is_cancelled(host, job)) {
        // Cancelled before this thread got to it: no connection, still one answer.
        snprintf(error, sizeof error, CANCELLED);
        goto done;
    }
    if (getaddrinfo(job->host_name, job->port, &hints, &addresses) != 0 || !addresses) {
        snprintf(error, sizeof error, "UnknownHostException: %s", job->host_name);
        goto done;
    }
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        socket_descriptor = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (socket_descriptor < 0)
            continue;
        struct timeval timeout = {(time_t)(job->timeout_ms / 1000), (suseconds_t)(job->timeout_ms % 1000) * 1000};
        setsockopt(socket_descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        setsockopt(socket_descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
        if (connect(socket_descriptor, address->ai_addr, address->ai_addrlen) == 0)
            break;
        close(socket_descriptor);
        socket_descriptor = -1;
    }
    freeaddrinfo(addresses);
    if (socket_descriptor < 0) {
        snprintf(error, sizeof error, "ConnectException: Connection refused");
        goto done;
    }
    pthread_mutex_lock(&host->lock);
    job->socket_descriptor = socket_descriptor;
    int cancelled = job->cancelled;
    pthread_mutex_unlock(&host->lock);
    if (cancelled) {
        // The cancel came while connecting, with no socket yet to shut down.
        snprintf(error, sizeof error, CANCELLED);
        goto done;
    }
    // The request: the core's header lines as CRLF lines, plus the transport's own.
    size_t request_capacity = strlen(job->method) + strlen(job->target) + strlen(job->host_name) + job->headers_length * 2 + 256;
    char *request = malloc(request_capacity);
    if (!request) {
        snprintf(error, sizeof error, "IOException: out of memory");
        goto done;
    }
    size_t written = (size_t)snprintf(request, request_capacity, "%s %s HTTP/1.1\r\nHost: %s%s%s\r\nConnection: close\r\n", job->method, job->target,
                                      job->host_name, strcmp(job->port, "80") ? ":" : "", strcmp(job->port, "80") ? job->port : "");
    size_t start = 0;
    while (start < job->headers_length) {
        size_t end = start;
        while (end < job->headers_length && job->headers[end] != '\n')
            end++;
        memcpy(request + written, job->headers + start, end - start);
        written += end - start;
        request[written++] = '\r';
        request[written++] = '\n';
        start = end + 1;
    }
    if (job->body)
        written += (size_t)snprintf(request + written, request_capacity - written, "Content-Length: %zu\r\n", job->body_length);
    request[written++] = '\r';
    request[written++] = '\n';
    int sent = send_all(socket_descriptor, request, written) == 0 && (!job->body || send_all(socket_descriptor, (const char *)job->body, job->body_length) == 0);
    free(request);
    if (!sent) {
        snprintf(error, sizeof error, "SocketException: Broken pipe");
        goto done;
    }
    // Status line and headers.
    size_t header_end = 0;
    size_t scanned = 0;
    while (!header_end) {
        for (; scanned + 4 <= received.length; scanned++) {
            if (memcmp(received.bytes + scanned, "\r\n\r\n", 4) == 0) {
                header_end = scanned + 4;
                break;
            }
        }
        if (header_end)
            break;
        int status = receive_more(socket_descriptor, &received);
        if (status <= 0) {
            snprintf(error, sizeof error, status == -2 ? "SocketTimeoutException: Read timed out" : "IOException: unexpected end of stream");
            goto done;
        }
    }
    int status_code = 0;
    if (sscanf((const char *)received.bytes, "HTTP/%*s %d", &status_code) != 1) {
        snprintf(error, sizeof error, "IOException: malformed status line");
        goto done;
    }
    // Header lines as "Name: value\n".
    char *lines = malloc(header_end + 1);
    size_t lines_length = 0;
    long content_length = -1;
    int chunked = 0;
    const char *line = (const char *)received.bytes;
    const char *headers_end = (const char *)received.bytes + header_end - 2;
    line = strstr(line, "\r\n") + 2;
    while (lines && line < headers_end) {
        const char *end = strstr(line, "\r\n");
        if (!end || end > headers_end)
            break;
        memcpy(lines + lines_length, line, (size_t)(end - line));
        lines_length += (size_t)(end - line);
        lines[lines_length++] = '\n';
        if (strncasecmp(line, "content-length:", 15) == 0)
            content_length = strtol(line + 15, NULL, 10);
        if (strncasecmp(line, "transfer-encoding:", 18) == 0 && strstr(line, "chunked") && strstr(line, "chunked") < end)
            chunked = 1;
        line = end + 2;
    }
    int no_body = strcmp(job->method, "HEAD") == 0 || status_code == 204 || status_code == 304 || (status_code >= 100 && status_code < 200);
    size_t body_start = header_end;
    if (job->stream) {
        __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
        browser_post_fetch_head(host->browser, job->id, status_code, lines, lines_length);
        wake_loop(host);
        // The body as it arrives, framing taken off: chunked pieces, else up to Content-Length,
        // else until the server closes. Consumed bytes are dropped from the buffer as they go,
        // so a long stream does not pile up here.
        enum { STREAM_SIZE_LINE, STREAM_DATA, STREAM_DATA_END, STREAM_DONE } state = no_body ? STREAM_DONE : chunked ? STREAM_SIZE_LINE : STREAM_DATA;
        size_t chunk_left = 0;
        long length_left = content_length;
        size_t consumed = body_start;
        const char *stream_error = NULL;
        for (;;) {
            int progress = 1;
            while (progress && state != STREAM_DONE) {
                progress = 0;
                size_t available = received.length - consumed;
                if (state == STREAM_SIZE_LINE) {
                    const uint8_t *line_end = available >= 2 ? memmem(received.bytes + consumed, available, "\r\n", 2) : NULL;
                    if (line_end) {
                        chunk_left = strtoul((const char *)received.bytes + consumed, NULL, 16);
                        consumed = (size_t)(line_end - received.bytes) + 2;
                        state = chunk_left == 0 ? STREAM_DONE : STREAM_DATA;
                        progress = 1;
                    }
                } else if (state == STREAM_DATA && available > 0) {
                    size_t take = available;
                    if (chunked && take > chunk_left)
                        take = chunk_left;
                    if (!chunked && length_left >= 0 && take > (size_t)length_left)
                        take = (size_t)length_left;
                    if (take > 0) {
                        __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
                        browser_post_fetch_body(host->browser, job->id, received.bytes + consumed, take);
                        wake_loop(host);
                        consumed += take;
                    }
                    if (chunked) {
                        chunk_left -= take;
                        if (chunk_left == 0)
                            state = STREAM_DATA_END;
                    } else if (length_left >= 0) {
                        length_left -= (long)take;
                        if (length_left == 0)
                            state = STREAM_DONE;
                    }
                    progress = 1;
                } else if (state == STREAM_DATA_END && available >= 2) {
                    consumed += 2;
                    state = STREAM_SIZE_LINE;
                    progress = 1;
                } else if (state == STREAM_DATA && !chunked && length_left == 0) {
                    state = STREAM_DONE;
                }
            }
            memmove(received.bytes, received.bytes + consumed, received.length - consumed);
            received.length -= consumed;
            consumed = 0;
            if (state == STREAM_DONE || is_cancelled(host, job))
                break;
            int more = receive_more(socket_descriptor, &received);
            if (more == -2)
                stream_error = "SocketTimeoutException: Read timed out";
            if (more <= 0) {
                // A close before a promised end is a cut answer, as Java's reader reports it.
                if (more == 0 && (chunked || length_left > 0))
                    stream_error = "IOException: unexpected end of stream";
                break;
            }
        }
        if (is_cancelled(host, job))
            stream_error = CANCELLED;
        __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
        browser_post_fetch_end(host->browser, job->id, stream_error);
        wake_loop(host);
        free(lines);
        goto finish;
    }
    while (!no_body) {
        size_t have = received.length - body_start;
        if (!chunked && content_length >= 0 && have >= (size_t)content_length)
            break;
        if (have >= job->maximum)
            break;
        if (is_cancelled(host, job))
            break;
        int more = receive_more(socket_descriptor, &received);
        if (more == -2) {
            snprintf(error, sizeof error, "SocketTimeoutException: Read timed out");
            free(lines);
            goto done;
        }
        if (more <= 0)
            break;
        if (chunked && received.length >= 5 && memcmp(received.bytes + received.length - 5, "0\r\n\r\n", 5) == 0)
            break;
    }
    if (is_cancelled(host, job)) {
        // Whatever was read is not the answer.
        free(lines);
        goto done;
    }
    uint8_t *body = no_body ? NULL : received.bytes + body_start;
    size_t body_length = no_body ? 0 : received.length - body_start;
    if (!chunked && content_length >= 0 && body_length > (size_t)content_length)
        body_length = (size_t)content_length;
    if (chunked && body) {
        // Decoded in place: chunk sizes in hex, CRLF, data, CRLF.
        size_t read = 0;
        size_t kept = 0;
        while (read < body_length) {
            char *size_end = NULL;
            unsigned long size = strtoul((const char *)body + read, &size_end, 16);
            const char *data = strstr((const char *)body + read, "\r\n");
            if (!data || size == 0)
                break;
            data += 2;
            size_t offset = (size_t)((const uint8_t *)data - body);
            if (offset + size > body_length)
                size = body_length - offset;
            memmove(body + kept, data, size);
            kept += size;
            read = offset + size + 2;
        }
        body_length = kept;
    }
    if (body_length > job->maximum)
        body_length = job->maximum;
    post_complete(host, job->id, status_code, lines, lines_length, body, body_length, NULL);
    free(lines);
    goto finish;
done:
    // A cancel's shut-down socket reads as a cut answer: say what it was.
    if (is_cancelled(host, job))
        snprintf(error, sizeof error, CANCELLED);
    if (job->stream && error[0]) {
        __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
        browser_post_fetch_end(host->browser, job->id, error);
        wake_loop(host);
    } else {
        post_complete(host, job->id, 0, NULL, 0, NULL, 0, error[0] ? error : "IOException: failed");
    }
finish:
    pthread_mutex_lock(&host->lock);
    for (HttpJob **link = &host->jobs; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    host->threads_running--;
    pthread_cond_signal(&host->changed);
    pthread_mutex_unlock(&host->lock);
    if (socket_descriptor >= 0)
        close(socket_descriptor);
    free(received.bytes);
    free(job->method);
    free(job->host_name);
    free(job->port);
    free(job->target);
    free(job->headers);
    free(job->body);
    free(job);
    return NULL;
}

// ---- WebSocket (#193): src/posix/websocket_link.h over a plain socket ---------------------------------
// ws:// only: this platform has no TLS (the Linux skin's wss is exercised by tests/linux_smoke).

typedef struct HostWebSocketStart {
    HostPlatform *host;
    WebSocketLink *link;
    char host_name[256];
    char port[8];
} HostWebSocketStart;

static void host_ws_open_event(void *context, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length)
{
    HostPlatform *host = context;
    __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
    browser_post_ws_open(host->browser, id, protocol, protocol_length, headers, headers_length);
    wake_loop(host);
}

static void host_ws_message_event(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    HostPlatform *host = context;
    __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
    browser_post_ws_message(host->browser, id, binary, bytes, length);
    wake_loop(host);
}

static void host_ws_closed_event(void *context, uint32_t id, int code, const char *reason, size_t reason_length, int clean)
{
    HostPlatform *host = context;
    __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
    browser_post_ws_closed(host->browser, id, code, reason, reason_length, clean);
    wake_loop(host);
}

static void host_ws_error_event(void *context, uint32_t id)
{
    HostPlatform *host = context;
    __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
    browser_post_ws_error(host->browser, id);
    wake_loop(host);
}

static void host_ws_cancel_connect(WebSocketLink *link)
{
    pthread_mutex_lock(&link->lock);
    if (link->socket >= 0)
        shutdown(link->socket, SHUT_RDWR);
    pthread_mutex_unlock(&link->lock);
}

static void *host_ws_main(void *argument)
{
    HostWebSocketStart *start = argument;
    HostPlatform *host = start->host;
    WebSocketLink *link = start->link;
    int socket_descriptor = -1;
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(start->host_name, start->port, &hints, &addresses) == 0) {
        for (struct addrinfo *address = addresses; address && socket_descriptor < 0; address = address->ai_next) {
            int candidate = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
            if (candidate < 0)
                continue;
            fcntl(candidate, F_SETFL, fcntl(candidate, F_GETFL) | O_NONBLOCK);
            pthread_mutex_lock(&link->lock);
            link->socket = candidate;
            pthread_mutex_unlock(&link->lock);
            int status = connect(candidate, address->ai_addr, address->ai_addrlen);
            int connected = status == 0;
            if (status < 0 && errno == EINPROGRESS) {
                // Up to 30 s, looking at the cancel flag every 100 ms.
                for (int waited = 0; waited < 300 && !connected; waited++) {
                    struct pollfd wait = {candidate, POLLOUT, 0};
                    int ready = poll(&wait, 1, 100);
                    pthread_mutex_lock(&link->lock);
                    int cancelled = link->cancelled;
                    pthread_mutex_unlock(&link->lock);
                    if (cancelled)
                        break;
                    if (ready > 0) {
                        int error = 0;
                        socklen_t size = sizeof error;
                        getsockopt(candidate, SOL_SOCKET, SO_ERROR, &error, &size);
                        connected = error == 0;
                        break;
                    }
                }
            }
            if (connected) {
                // From here the link's thread owns the descriptor; a cancel must no longer shut it.
                socket_descriptor = candidate;
                pthread_mutex_lock(&link->lock);
                link->socket = -1;
                pthread_mutex_unlock(&link->lock);
            } else {
                pthread_mutex_lock(&link->lock);
                link->socket = -1;
                pthread_mutex_unlock(&link->lock);
                close(candidate);
            }
        }
        freeaddrinfo(addresses);
    }
    pthread_mutex_lock(&link->lock);
    int cancelled = link->cancelled;
    pthread_mutex_unlock(&link->lock);
    if (socket_descriptor < 0 || cancelled) {
        websocket_link_failed(link);
    } else {
        WebSocketStream stream;
        memset(&stream, 0, sizeof stream);
        stream.socket = socket_descriptor;
        websocket_link_run(link, &stream);
    }
    pthread_mutex_lock(&link->lock);
    link->socket = -1;
    pthread_mutex_unlock(&link->lock);
    if (socket_descriptor >= 0)
        close(socket_descriptor);
    websocket_link_finish(link);
    free(start);
    pthread_mutex_lock(&host->lock);
    host->threads_running--;
    pthread_cond_signal(&host->changed);
    pthread_mutex_unlock(&host->lock);
    return NULL;
}

static void host_ws_open(void *context, const PlatformWebSocket *socket)
{
    HostPlatform *host = context;
    WebSocketLinkSink sink = {host, host_ws_open_event, host_ws_message_event, host_ws_closed_event, host_ws_error_event};
    char host_name[256];
    char port[8];
    int secure = 0;
    WebSocketLink *link = websocket_link_create(&sink, socket->id, socket->url, socket->protocols, socket->headers, socket->headers_length, host_name,
                                                sizeof host_name, port, sizeof port, &secure);
    HostWebSocketStart *start = link ? calloc(1, sizeof *start) : NULL;
    if (!link || !start || secure) {
        // No TLS here (see above), or no memory: the page sees a failed connection.
        host_ws_error_event(host, socket->id);
        host_ws_closed_event(host, socket->id, 1006, "", 0, 0);
        if (link)
            websocket_link_finish(link);
        free(start);
        return;
    }
    start->host = host;
    start->link = link;
    snprintf(start->host_name, sizeof start->host_name, "%s", host_name);
    snprintf(start->port, sizeof start->port, "%s", port);
    link->cancel_connect = host_ws_cancel_connect;
    pthread_mutex_lock(&host->lock);
    host->threads_running++;
    pthread_mutex_unlock(&host->lock);
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    int created = pthread_create(&thread, &attributes, host_ws_main, start);
    pthread_attr_destroy(&attributes);
    if (created != 0) {
        pthread_mutex_lock(&host->lock);
        host->threads_running--;
        pthread_mutex_unlock(&host->lock);
        host_ws_error_event(host, socket->id);
        host_ws_closed_event(host, socket->id, 1006, "", 0, 0);
        websocket_link_finish(link);
        free(start);
    }
}

static void host_ws_send(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    (void)context;
    websocket_link_send(id, binary, bytes, length);
}

static void host_ws_close(void *context, uint32_t id, int code, const char *reason, size_t reason_length)
{
    (void)context;
    websocket_link_close(id, code, reason, reason_length);
}

// ---- the Platform functions ------------------------------------------------------------------------

static void host_fetch_start(void *context, const PlatformRequest *request)
{
    HostPlatform *host = context;
    host->counters.fetch_starts++;
    if (host->log_requests)
        fprintf(stderr, "[request] %s %s\n", request->method ? request->method : "GET", request->url);
    const char *path = fixture_path(host, request->url);
    if (path || host->fixtures_only) {
        size_t length = 0;
        uint8_t *bytes = path ? file_read_all(path, request->maximum_body_bytes, &length, NULL) : NULL;
        if (bytes)
            post_complete(host, request->id, 200, "", 0, bytes, length, NULL);
        else
            post_complete(host, request->id, 404, "", 0, NULL, 0, NULL);
        free(bytes);
        return;
    }
    if (strncmp(request->url, "http://", 7) != 0) {
        post_complete(host, request->id, 0, NULL, 0, NULL, 0, "IOException: https is not available on the host platform (no TLS)");
        return;
    }
    UrlParts parts;
    size_t url_length = strlen(request->url);
    if (url_split(request->url, url_length, &parts) != 0 || parts.host_length == 0) {
        post_complete(host, request->id, 0, NULL, 0, NULL, 0, "MalformedURLException: no host");
        return;
    }
    HttpJob *job = calloc(1, sizeof *job);
    if (!job) {
        post_complete(host, request->id, 0, NULL, 0, NULL, 0, "IOException: out of memory");
        return;
    }
    job->host = host;
    job->id = request->id;
    job->maximum = request->maximum_body_bytes;
    job->timeout_ms = request->timeout_ms;
    job->stream = request->stream;
    job->method = strdup(request->method);
    job->host_name = strndup(request->url + parts.host_start, parts.host_length);
    job->port = parts.port_length ? strndup(request->url + parts.port_start, parts.port_length) : strdup("80");
    const char *target = request->url + parts.path_start;
    job->target = strdup(*target ? target : "/");
    char *fragment = strchr(job->target, '#');
    if (fragment)
        *fragment = 0;
    if (job->target[0] != '/') {
        char *rooted = malloc(strlen(job->target) + 2);
        if (rooted) {
            rooted[0] = '/';
            strcpy(rooted + 1, job->target);
        }
        free(job->target);
        job->target = rooted;
    }
    job->headers = malloc(request->headers_length + 1);
    if (job->headers) {
        memcpy(job->headers, request->headers, request->headers_length);
        job->headers[request->headers_length] = 0;
    }
    job->headers_length = request->headers_length;
    if (request->body) {
        job->body = malloc(request->body_length + 1);
        if (job->body)
            memcpy(job->body, request->body, request->body_length);
        job->body_length = request->body_length;
    }
    job->socket_descriptor = -1;
    pthread_mutex_lock(&host->lock);
    job->next = host->jobs;
    host->jobs = job;
    host->threads_running++;
    pthread_mutex_unlock(&host->lock);
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attributes, http_main, job) != 0) {
        pthread_mutex_lock(&host->lock);
        host->jobs = job->next;  // still first: only this thread adds jobs, at the head
        host->threads_running--;
        pthread_mutex_unlock(&host->lock);
        post_complete(host, request->id, 0, NULL, 0, NULL, 0, "IOException: no thread");
        free(job->method);
        free(job->host_name);
        free(job->port);
        free(job->target);
        free(job->headers);
        free(job->body);
        free(job);
    }
    pthread_attr_destroy(&attributes);
}

static void host_fetch_cancel(void *context, uint32_t id)
{
    HostPlatform *host = context;
    host->counters.fetch_cancels++;
    pthread_mutex_lock(&host->lock);
    for (HttpJob *job = host->jobs; job; job = job->next) {
        if (job->id != id)
            continue;
        job->cancelled = 1;
        if (job->socket_descriptor >= 0)
            shutdown(job->socket_descriptor, SHUT_RDWR);
    }
    pthread_mutex_unlock(&host->lock);
}

static void host_wake(void *context)
{
    HostPlatform *host = context;
    host->counters.wakes++;
    wake_loop(host);
}

static void host_request_frame(void *context)
{
    HostPlatform *host = context;
    host->counters.frame_requests++;
    host->frame_requested = 1;
}

static int64_t host_monotonic(void *context)
{
    return host_now(context);
}

static int64_t host_wall(void *context)
{
    // Wall time moves with the host clock, so cookie expiry and "Saved copy from" agree with it.
    HostPlatform *host = context;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t real = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    return host->virtual_clock ? real + host->virtual_now : real;
}

// A short line into the trace ring (oldest lines dropped from the front).
static void trace(HostPlatform *host, const char *format, ...)
{
    char line[256];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (length <= 0)
        return;
    size_t size = (size_t)length < sizeof line ? (size_t)length : sizeof line - 1;
    if (host->trace_length + size + 1 > sizeof host->trace) {
        size_t drop = host->trace_length + size + 1 - sizeof host->trace;
        memmove(host->trace, host->trace + drop, host->trace_length - drop);
        host->trace_length -= drop;
    }
    memcpy(host->trace + host->trace_length, line, size);
    host->trace_length += size;
    host->trace[host->trace_length] = 0;
}

static void host_present(void *context, const PlatformFrame *frame)
{
    HostPlatform *host = context;
    host->counters.presents++;
    trace(host, "present %lld tab %u scroll %d\n", (long long)host_now(host), frame->tab, frame->scroll_y);
    char *copy = realloc(host->display_list, frame->length ? frame->length : 1);
    if (!copy)
        return;
    memcpy(copy, frame->display_list, frame->length);
    host->display_list = copy;
    host->display_list_length = frame->length;
    host->display_tab = frame->tab;
    host->last_scroll_y = frame->scroll_y;
}

static void host_panels(void *context, const PlatformPanels *panels)
{
    HostPlatform *host = context;
    host->counters.panel_calls++;
    trace(host, "panels %lld count %u page %.0f,%.0f %.0fx%.0f\n", (long long)host_now(host), panels->count, (double)panels->page_x,
          (double)panels->page_y, (double)panels->page_width, (double)panels->page_height);
    host->page_rect[0] = panels->page_x;
    host->page_rect[1] = panels->page_y;
    host->page_rect[2] = panels->page_width;
    host->page_rect[3] = panels->page_height;
    const PlatformRect *pieces[3] = {&panels->tabs, &panels->toolbar, &panels->console};
    float *rects[3] = {host->tabs_rect, host->toolbar_rect, host->console_rect};
    for (uint32_t piece = 0; piece < 3; piece++) {
        rects[piece][0] = pieces[piece]->x;
        rects[piece][1] = pieces[piece]->y;
        rects[piece][2] = pieces[piece]->width;
        rects[piece][3] = pieces[piece]->height;
    }
    host->page_id = panels->page_id;
    host->toolbar_id = panels->toolbar_id;
    host->tabs_id = panels->tabs_id;
    host->console_id = panels->console_id;
    host->focus = panels->focus;
    host->other_count = panels->other_count < 4 ? panels->other_count : 4;
    if (host->other_count)
        memcpy(host->others, panels->others, host->other_count * sizeof host->others[0]);
    host->seam_count = panels->seam_count < 32 ? panels->seam_count : 32;
    if (host->seam_count)
        memcpy(host->seams, panels->seams, host->seam_count * sizeof host->seams[0]);
    for (uint32_t index = 0; index < host->panel_count; index++) {
        free(host->panels[index].list);
        host->panels[index].list = NULL;
    }
    host->panel_count = 0;
    for (uint32_t index = 0; index < panels->count && index < HOST_PANEL_LIMIT; index++) {
        const PlatformPanel *panel = &panels->panels[index];
        HostPanel *copy = &host->panels[host->panel_count];
        copy->list = malloc(panel->length ? panel->length : 1);
        if (!copy->list)
            break;
        memcpy(copy->list, panel->display_list, panel->length);
        copy->length = panel->length;
        copy->id = panel->id;
        copy->x = panel->x;
        copy->y = panel->y;
        copy->width = panel->width;
        copy->height = panel->height;
        copy->first_row = panel->first_row;
        copy->total_rows = panel->total_rows;
        host->panel_count++;
    }
}

static void host_chrome(void *context, const PlatformChrome *chrome)
{
    HostPlatform *host = context;
    host->counters.chromes++;
    snprintf(host->url, sizeof host->url, "%s", chrome->url);
    snprintf(host->title, sizeof host->title, "%s", chrome->title);
    snprintf(host->status, sizeof host->status, "%s", chrome->status);
    if (chrome->status[0])
        snprintf(host->last_status_shown, sizeof host->last_status_shown, "%s", chrome->status);
    trace(host, "chrome %lld status '%.40s' progress %.2f loading %d\n", (long long)host_now(host), chrome->status, chrome->progress, chrome->loading);
    host->progress = chrome->progress;
    host->loading = chrome->loading;
    host->tab_count = chrome->tab_count;
    size_t written = 0;
    host->tab_labels[0] = 0;
    for (uint32_t index = 0; index < chrome->tab_count; index++) {
        int count = snprintf(host->tab_labels + written, sizeof host->tab_labels - written, "%s\n", chrome->tabs[index].label);
        if (count < 0 || written + (size_t)count >= sizeof host->tab_labels)
            break;
        written += (size_t)count;
    }
}

static void host_console(void *context, uint32_t tab, const char *text, size_t length)
{
    (void)tab;
    HostPlatform *host = context;
    host->counters.consoles++;
    char *copy = realloc(host->console, length + 1);
    if (!copy)
        return;
    memcpy(copy, text, length);
    copy[length] = 0;
    host->console = copy;
    host->console_length = length;
}

static void host_field(void *context, const PlatformField *field)
{
    HostPlatform *host = context;
    host->counters.fields++;
    host->field_shown = field != NULL;
    if (field)
        snprintf(host->field_value, sizeof host->field_value, "%.*s", (int)field->value_length, field->value);
}

static void host_select(void *context, const PlatformSelect *select)
{
    (void)select;
    HostPlatform *host = context;
    host->counters.selects++;
}

static void host_download(void *context, uint32_t tab, const char *name, const char *type, const uint8_t *bytes, size_t length)
{
    (void)tab;
    (void)type;
    (void)bytes;
    HostPlatform *host = context;
    host->counters.downloads++;
    snprintf(host->download_name, sizeof host->download_name, "%s", name);
    host->download_length = length;
}

// #134: as the desktop skins do it: O_EXCL on "name", "name (1)"... in the download directory.
typedef struct HostDownload {
    FILE *file;
    char path[1400];
} HostDownload;

static uint64_t host_download_open(void *context, uint32_t tab, const char *name, const char *type, char *path, size_t capacity)
{
    (void)tab;
    (void)type;
    HostPlatform *host = context;
    if (!host->download_directory[0])
        return 0;
    HostDownload *download = calloc(1, sizeof *download);
    if (!download)
        return 0;
    for (uint32_t number = 0; number < 1000 && !download->file; number++) {
        char candidate[300];
        download_numbered_name(name, number, candidate, sizeof candidate);
        snprintf(download->path, sizeof download->path, "%s/%s", host->download_directory, candidate);
        int descriptor = open(download->path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (descriptor >= 0)
            download->file = fdopen(descriptor, "wb");
        else if (errno != EEXIST)
            break;
    }
    if (!download->file) {
        free(download);
        return 0;
    }
    host->downloads_opened++;
    snprintf(host->download_path, sizeof host->download_path, "%s", download->path);
    snprintf(path, capacity, "%s", download->path);
    host->download_written = 0;
    host->download_failed = 0;
    return (uint64_t)(uintptr_t)download;
}

static int host_download_write(void *context, uint64_t handle, const uint8_t *bytes, size_t length)
{
    HostPlatform *host = context;
    HostDownload *download = (HostDownload *)(uintptr_t)handle;
    if (fwrite(bytes, 1, length, download->file) != length)
        return -1;
    host->download_written += length;
    return 0;
}

static void host_download_close(void *context, uint64_t handle, int failed)
{
    HostPlatform *host = context;
    HostDownload *download = (HostDownload *)(uintptr_t)handle;
    fclose(download->file);
    if (failed)
        unlink(download->path);
    host->download_failed = failed;
    host->downloads_closed++;
    free(download);
}

static void host_download_reveal(void *context, const char *path)
{
    HostPlatform *host = context;
    snprintf(host->revealed, sizeof host->revealed, "%s", path);
}

static void host_command(void *context, const char *name, const char *argument, size_t length)
{
    HostPlatform *host = context;
    host->counters.commands++;
    size_t room = sizeof host->commands - host->commands_length;
    int written = length > 100 ? snprintf(host->commands + host->commands_length, room, "%s (%zu bytes)\n", name, length)
                               : snprintf(host->commands + host->commands_length, room, "%s %.*s\n", name, (int)length, argument);
    free(host->command_argument);
    host->command_argument = malloc(length + 1);
    host->command_argument_length = host->command_argument ? length : 0;
    if (host->command_argument) {
        memcpy(host->command_argument, argument, length);
        host->command_argument[length] = 0;
    }
    if (written > 0 && (size_t)written < room)
        host->commands_length += (size_t)written;
}

static void host_image_ready(void *context, uint32_t tab, uint32_t index, const uint8_t *rgba, uint32_t width, uint32_t height, uint64_t handle)
{
    (void)tab;
    (void)index;
    (void)rgba;
    (void)width;
    (void)height;
    (void)handle;
    HostPlatform *host = context;
    host->counters.images_ready++;
}

static void host_images_dropped(void *context, uint32_t tab, const uint32_t *indices, uint32_t count)
{
    (void)tab;
    (void)indices;
    (void)count;
    HostPlatform *host = context;
    host->counters.images_dropped++;
}

// glibc's iconv stands in for the platform charset tables (Java's Charset on Android).
static int host_decode_text(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length)
{
    (void)context;
    iconv_t converter = iconv_open("UTF-8", label);
    if (converter == (iconv_t)-1)
        return -1;
    size_t capacity = length * 4 + 16;
    char *output = malloc(capacity);
    if (!output) {
        iconv_close(converter);
        return -1;
    }
    char *in = (char *)bytes;
    size_t in_left = length;
    char *out = output;
    size_t out_left = capacity - 1;
    while (in_left > 0) {
        if (iconv(converter, &in, &in_left, &out, &out_left) == (size_t)-1) {
            if (errno == EILSEQ || errno == EINVAL) {
                // One undecodable byte becomes U+FFFD, as Java's decoder replaced it.
                if (out_left < 3)
                    break;
                memcpy(out, "\xEF\xBF\xBD", 3);
                out += 3;
                out_left -= 3;
                in++;
                in_left--;
                continue;
            }
            break;
        }
    }
    iconv_close(converter);
    *out = 0;
    *utf8 = output;
    *utf8_length = (size_t)(out - output);
    return 0;
}

// ---- media (#89): media_fake.c on this platform's clock --------------------------------------------

static int host_media_supports(void *context, const char *codec)
{
    HostPlatform *host = context;
    return host->no_media ? 0 : media_fake_supports(&host->media, codec);
}

static uint64_t host_decoder_open(void *context, const PlatformMediaConfig *config)
{
    HostPlatform *host = context;
    if (config->kind == 1)
        host->last_decoder_surface = config->surface;
    return host->no_media ? 0 : media_fake_decoder_open(&host->media, config);
}

static int host_decoder_feed(void *context, uint64_t decoder, const PlatformMediaSample *sample)
{
    return media_fake_decoder_feed(&((HostPlatform *)context)->media, decoder, sample);
}

static int host_decoder_output(void *context, uint64_t decoder, PlatformMediaOutput *output)
{
    return media_fake_decoder_output(&((HostPlatform *)context)->media, decoder, output);
}

static void host_decoder_flush(void *context, uint64_t decoder)
{
    media_fake_decoder_flush(&((HostPlatform *)context)->media, decoder);
}

static void host_decoder_close(void *context, uint64_t decoder)
{
    media_fake_decoder_close(&((HostPlatform *)context)->media, decoder);
}

static uint64_t host_audio_open(void *context, uint32_t sample_rate, uint32_t channels)
{
    return media_fake_audio_open(&((HostPlatform *)context)->media, sample_rate, channels);
}

static uint32_t host_audio_write(void *context, uint64_t sink, const float *pcm, uint32_t frames)
{
    return media_fake_audio_write(&((HostPlatform *)context)->media, sink, pcm, frames);
}

static int64_t host_audio_position(void *context, uint64_t sink)
{
    return media_fake_audio_position(&((HostPlatform *)context)->media, sink);
}

static void host_audio_pause(void *context, uint64_t sink, int paused)
{
    media_fake_audio_pause(&((HostPlatform *)context)->media, sink, paused);
}

static void host_audio_flush(void *context, uint64_t sink)
{
    media_fake_audio_flush(&((HostPlatform *)context)->media, sink);
}

static void host_audio_close(void *context, uint64_t sink)
{
    media_fake_audio_close(&((HostPlatform *)context)->media, sink);
}

static void host_video_frame(void *context, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                             uint64_t handle)
{
    (void)stride;
    HostPlatform *host = context;
    if (!bgra && handle == 0) {
        host->counters.surfaces_gone++;
        return;
    }
    host->counters.video_frames++;
    host->last_surface = surface;
    host->last_frame_width = width;
    host->last_frame_height = height;
    host->last_frame_pixel = bgra ? (uint32_t)bgra[0] | (uint32_t)bgra[1] << 8 | (uint32_t)bgra[2] << 16 | (uint32_t)bgra[3] << 24 : 0;
    if (!bgra || width == 0 || height == 0)
        return;
    // #108: when each picture reached the skin and what it was, for the A/V and stall tests.
    const uint8_t *last = bgra + (size_t)(height - 1) * stride + (size_t)(width - 1) * 4;
    HostPicture picture;
    picture.at_ms = host_now(host);
    picture.pts_ms = (int64_t)last[0] | (int64_t)last[1] << 8 | (int64_t)last[2] << 16;
    picture.audio_ms = media_fake_single_sink_ms(&host->media);
    picture.width = width;
    picture.height = height;
    pthread_mutex_lock(&host->lock);
    if (host->picture_count == host->picture_capacity) {
        uint32_t capacity = host->picture_capacity ? host->picture_capacity * 2 : 1024;
        HostPicture *grown = realloc(host->pictures, (size_t)capacity * sizeof *grown);
        if (grown) {
            host->pictures = grown;
            host->picture_capacity = capacity;
        }
    }
    if (host->picture_count < host->picture_capacity)
        host->pictures[host->picture_count++] = picture;
    pthread_mutex_unlock(&host->lock);
}

static void host_media_status(void *context, char *text, size_t capacity)
{
    HostPlatform *host = context;
    if (host->no_media)
        snprintf(text, capacity, "none: this host platform was told to decode nothing");
    else
        media_fake_status(&host->media, text, capacity);
}

// ---- text (#94) ---------------------------------------------------------------------------------------

float host_advance(int face, uint32_t code_point)
{
    // Monospace is a fixed 0.6 em, as real monospace fonts are; the rest spreads over
    // 0.35..0.75 em so that two different letters rarely share a width and a wrong one shows.
    if (face == FONT_FACE_MONOSPACE || face == FONT_FACE_MONOSPACE_BOLD)
        return 0.6f;
    float advance = 0.35f + (float)((code_point * 7u) % 41u) * 0.01f;
    return face == FONT_FACE_BOLD ? advance + 0.05f : advance;
}

static int host_zero_width(uint32_t code_point)
{
    uint32_t low = 0;
    uint32_t high = (uint32_t)(sizeof ZERO_WIDTH_RANGES / sizeof ZERO_WIDTH_RANGES[0]);
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (code_point < ZERO_WIDTH_RANGES[middle][0])
            high = middle;
        else if (code_point > ZERO_WIDTH_RANGES[middle][1])
            low = middle + 1;
        else
            return 1;
    }
    return 0;
}

// Platform.measure_advances: the table above, each code point alone (marks included: the core
// is the one that knows they take no room in a line).
static void host_measure_advances(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances)
{
    HostPlatform *host = context;
    host->counters.advance_calls++;
    host->counters.advance_code_points += count;
    for (uint32_t index = 0; index < count; index++)
        advances[index] = host_advance(face, code_points[index]);
}

float host_measure_line(int face, float size, const char *text, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)text;
    float total = 0;
    size_t position = 0;
    while (position < length) {
        // Well-formed UTF-8 only: the tests write these lines.
        uint32_t code_point = bytes[position];
        size_t step = 1;
        if (code_point >= 0xF0) {
            code_point &= 0x07;
            step = 4;
        } else if (code_point >= 0xE0) {
            code_point &= 0x0F;
            step = 3;
        } else if (code_point >= 0xC0) {
            code_point &= 0x1F;
            step = 2;
        }
        for (size_t index = 1; index < step && position + index < length; index++)
            code_point = (code_point << 6) | (bytes[position + index] & 0x3F);
        position += step;
        if (!host_zero_width(code_point))
            total += host_advance(face, code_point);
    }
    return total * size;
}

static int64_t media_clock(void *opaque)
{
    return host_now(opaque);
}

Platform host_platform_interface(HostPlatform *host)
{
    Platform platform;
    memset(&platform, 0, sizeof platform);
    platform.context = host;
    platform.fetch_start = host_fetch_start;
    platform.fetch_cancel = host_fetch_cancel;
    platform.ws_open = host_ws_open;
    platform.ws_send = host_ws_send;
    platform.ws_close = host_ws_close;
    platform.wake = host_wake;
    platform.request_frame = host_request_frame;
    platform.monotonic_ms = host_monotonic;
    platform.wall_ms = host_wall;
    platform.present = host_present;
    platform.panels = host->panels_enabled ? host_panels : NULL;
    platform.chrome = host_chrome;
    platform.console = host_console;
    platform.field = host_field;
    platform.select = host_select;
    platform.download = host_download;
    platform.download_open = host_download_open;
    platform.download_write = host_download_write;
    platform.download_close = host_download_close;
    platform.download_reveal = host_download_reveal;
    platform.command = host_command;
    platform.image_ready = host_image_ready;
    platform.images_dropped = host_images_dropped;
    platform.decode_text = host_decode_text;
    platform.measure_advances = host_measure_advances;
    platform.media_supports = host_media_supports;
    platform.decoder_open = host_decoder_open;
    platform.decoder_feed = host_decoder_feed;
    platform.decoder_output = host_decoder_output;
    platform.decoder_flush = host_decoder_flush;
    platform.decoder_close = host_decoder_close;
    platform.audio_open = host_audio_open;
    platform.audio_write = host_audio_write;
    platform.audio_position = host_audio_position;
    platform.audio_pause = host_audio_pause;
    platform.audio_flush = host_audio_flush;
    platform.audio_close = host_audio_close;
    platform.video_frame = host_video_frame;
    platform.media_status = host_media_status;
    platform.media_threaded = host->media_threaded;
    return platform;
}

void host_platform_init(HostPlatform *host, int virtual_clock)
{
    memset(host, 0, sizeof *host);
    pthread_mutex_init(&host->lock, NULL);
    pthread_cond_init(&host->changed, NULL);
    host->virtual_clock = virtual_clock;
    host->virtual_now = 1000;
    host->real_start = real_ms();
    media_fake_init(&host->media, media_clock, host);
}

void host_platform_destroy(HostPlatform *host)
{
    // WebSocket threads first: they leave without posting, and the wait below counts them.
    websocket_links_stop();
    // HTTP threads still reading would post into a destroyed browser: wait them out.
    pthread_mutex_lock(&host->lock);
    while (host->threads_running > 0)
        pthread_cond_wait(&host->changed, &host->lock);
    pthread_mutex_unlock(&host->lock);
    for (uint32_t index = 0; index < host->fixture_count; index++) {
        free(host->fixtures[index].url);
        free(host->fixtures[index].path);
    }
    free(host->fixtures);
    free(host->display_list);
    for (uint32_t index = 0; index < host->panel_count; index++)
        free(host->panels[index].list);
    free(host->console);
    free(host->command_argument);
    free(host->pictures);
    media_fake_free(&host->media);
    pthread_mutex_destroy(&host->lock);
    pthread_cond_destroy(&host->changed);
}

// ---- the run loop --------------------------------------------------------------------------------------

int host_run_until(HostPlatform *host, int (*done)(HostPlatform *, void *), void *opaque, int64_t timeout_ms)
{
    int64_t start = host_now(host);
    for (;;) {
        pthread_mutex_lock(&host->lock);
        host->pending_wake = 0;
        pthread_mutex_unlock(&host->lock);
        int64_t run_start = host_now(host);
        int64_t next = browser_run(host->browser);
        int64_t run_end = host_now(host);
        if (run_end - run_start > host->longest_run_end - host->longest_run_start) {
            host->longest_run_start = run_start;
            host->longest_run_end = run_end;
        }
        if (done && done(host, opaque))
            return 1;
        int64_t now = host_now(host);
        if (now - start >= timeout_ms)
            return 0;
        if (next == 0)
            continue;
        if (host->frame_requested && now >= host->next_frame) {
            host->frame_requested = 0;
            host->next_frame = now + 16;
            __atomic_add_fetch(&host->counters.posts, 1, __ATOMIC_RELAXED);
            browser_post_frame(host->browser, (double)now);
            continue;
        }
        int64_t wait = timeout_ms - (now - start);
        if (next > 0 && next < wait)
            wait = next;
        if (host->frame_requested && host->next_frame - now < wait)
            wait = host->next_frame - now;
        pthread_mutex_lock(&host->lock);
        if (host->pending_wake) {
            pthread_mutex_unlock(&host->lock);
            continue;
        }
        int idle_forever = next < 0 && !host->frame_requested && host->threads_running == 0;
        if (host->virtual_clock && host->threads_running == 0) {
            pthread_mutex_unlock(&host->lock);
            if (idle_forever) {
                // Nothing can happen any more: time moves to the end.
                host->virtual_now = start + timeout_ms;
                continue;
            }
            host->virtual_now += wait > 0 ? wait : 1;
            continue;
        }
        if (wait > 50)
            wait = 50;
        if (wait < 1)
            wait = 1;
        int64_t before = real_ms();
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += (long)wait * 1000000;
        until.tv_sec += until.tv_nsec / 1000000000;
        until.tv_nsec %= 1000000000;
        pthread_cond_timedwait(&host->changed, &host->lock, &until);
        pthread_mutex_unlock(&host->lock);
        if (host->virtual_clock)
            host->virtual_now += real_ms() - before;
    }
}

void host_run_for(HostPlatform *host, int64_t duration_ms)
{
    host_run_until(host, NULL, NULL, duration_ms);
}

static int loaded(HostPlatform *host, void *opaque)
{
    (void)opaque;
    uint32_t tab = browser_active_tab(host->browser);
    pthread_mutex_lock(&host->lock);
    int quiet = host->threads_running == 0 && !host->pending_wake;
    pthread_mutex_unlock(&host->lock);
    return quiet && !browser_tab_loading(host->browser, tab);
}

int host_run_until_loaded(HostPlatform *host, int64_t timeout_ms)
{
    return host_run_until(host, loaded, NULL, timeout_ms);
}
