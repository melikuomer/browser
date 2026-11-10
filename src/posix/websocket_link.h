// One WebSocket over a POSIX socket, driven by one thread (host tests and the Linux skin include
// this file; it is not compiled on its own, so no build script lists it). The protocol is
// src/c/websocket.c; this file is the I/O around it: a thread per connection that connects
// (the skin's way: plain, or TLS), writes the handshake, then polls the socket and a wake pipe,
// feeds what arrives to the state machine and writes what it queues.
//
// Threads: the core thread calls websocket_link_send and _close; they only queue a command
// and poke the pipe. Everything that touches the socket (and so the TLS object, which OpenSSL
// does not let two threads share) is on the link's own thread.
//
// Lifetime and the one-answer rule: a link posts exactly one CLOSED event, however it ends (a
// refused connection, a bad handshake, the page closing it, the process stopping is the one
// exception: after websocket_links_stop nothing is posted). The link removes itself from the
// table, under the table lock, before it frees itself; a send for an id that is gone finds
// nothing and is dropped.
#ifndef BROWSER_WEBSOCKET_LINK_H
#define BROWSER_WEBSOCKET_LINK_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "websocket.h"

#define WEBSOCKET_LINK_WOULD_BLOCK (-2)
#define WEBSOCKET_LINK_CLOSE_WAIT_MS 5000
#define WEBSOCKET_LINK_MAXIMUM_MESSAGE (64u * 1024 * 1024)

// The connected socket as the link reads and writes it. A skin with TLS sets read/write/pending to
// functions over its TLS object; plain sockets leave them NULL.
typedef struct WebSocketStream {
    int socket;
    void *tls;
    // > 0 bytes moved, 0 the peer closed, -1 error, WEBSOCKET_LINK_WOULD_BLOCK try after poll.
    long (*read)(struct WebSocketStream *stream, void *bytes, size_t length);
    long (*write)(struct WebSocketStream *stream, const void *bytes, size_t length);
    // Bytes the TLS layer holds that poll() cannot see (SSL_pending). NULL: none.
    size_t (*pending)(struct WebSocketStream *stream);
} WebSocketStream;

// What the link reports; the skin maps these to browser_post_ws_* (and wakes the core).
typedef struct WebSocketLinkSink {
    void *context;
    void (*open)(void *context, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length);
    void (*message)(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length);
    void (*closed)(void *context, uint32_t id, int code, const char *reason, size_t reason_length, int clean);
    void (*error)(void *context, uint32_t id);
} WebSocketLinkSink;

typedef struct WebSocketLink {
    struct WebSocketLink *next;
    WebSocketLinkSink sink;
    uint32_t id;
    int wake[2];                 // pipe: the core thread's pokes
    pthread_mutex_t lock;        // commands, flags
    uint8_t *commands;           // [kind u8][a u32 length... see command_*]
    size_t command_length;
    size_t command_capacity;
    int cancelled;               // close() while connecting, or the process stopping
    int aborted;                 // the process is stopping: leave without posting
    int socket;                  // -1 until connected; a cancel shuts it down
    // The skin's connect step is told to give up through this (it is its own thread's business).
    void (*cancel_connect)(struct WebSocketLink *link);
    void *skin;                  // the skin's per-link data
    char *host_header;
    char *target;
    char *protocols;
    char *headers;
    size_t headers_length;
} WebSocketLink;

enum {
    LINK_COMMAND_TEXT = 1,
    LINK_COMMAND_BINARY,
    LINK_COMMAND_CLOSE,
};

static pthread_mutex_t websocket_links_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t websocket_links_gone = PTHREAD_COND_INITIALIZER;
static WebSocketLink *websocket_links;
static uint32_t websocket_links_running;

static int64_t websocket_link_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// Under the link's lock.
static int websocket_link_command_add(WebSocketLink *link, int kind, uint32_t code, const void *bytes, size_t length)
{
    size_t record = 1 + 4 + 4 + length;
    if (link->command_length + record > link->command_capacity) {
        size_t capacity = link->command_capacity ? link->command_capacity * 2 : 4096;
        while (capacity < link->command_length + record)
            capacity *= 2;
        uint8_t *grown = realloc(link->commands, capacity);
        if (!grown)
            return -1;
        link->commands = grown;
        link->command_capacity = capacity;
    }
    uint8_t *at = link->commands + link->command_length;
    uint32_t length32 = (uint32_t)length;
    at[0] = (uint8_t)kind;
    memcpy(at + 1, &code, 4);
    memcpy(at + 5, &length32, 4);
    if (length)
        memcpy(at + 9, bytes, length);
    link->command_length += record;
    return 0;
}

static void websocket_link_poke(WebSocketLink *link)
{
    uint8_t byte = 1;
    ssize_t ignored = write(link->wake[1], &byte, 1);
    (void)ignored;
}

// Core thread. Dropped silently when the link is already gone (its CLOSED was posted).
static void websocket_link_send(uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    pthread_mutex_lock(&websocket_links_lock);
    for (WebSocketLink *link = websocket_links; link; link = link->next) {
        if (link->id != id)
            continue;
        pthread_mutex_lock(&link->lock);
        int added = websocket_link_command_add(link, binary ? LINK_COMMAND_BINARY : LINK_COMMAND_TEXT, 0, bytes, length);
        pthread_mutex_unlock(&link->lock);
        if (added == 0)
            websocket_link_poke(link);
        break;
    }
    pthread_mutex_unlock(&websocket_links_lock);
}

// Core thread. code 0: a Close with no code. While the link is still connecting this abandons the
// connection (the page called close() on a CONNECTING socket); the link then answers error + 1006.
static void websocket_link_close(uint32_t id, int code, const char *reason, size_t reason_length)
{
    pthread_mutex_lock(&websocket_links_lock);
    for (WebSocketLink *link = websocket_links; link; link = link->next) {
        if (link->id != id)
            continue;
        pthread_mutex_lock(&link->lock);
        websocket_link_command_add(link, LINK_COMMAND_CLOSE, (uint32_t)code, reason, reason_length);
        link->cancelled = 1;
        void (*cancel_connect)(WebSocketLink *) = link->cancel_connect;
        pthread_mutex_unlock(&link->lock);
        // The command is for a connection that is open (or is, by the time the thread looks); the flag
        // is for the skin's connect step, which checks it once when the connect returns.
        if (cancel_connect)
            cancel_connect(link);
        websocket_link_poke(link);
        break;
    }
    pthread_mutex_unlock(&websocket_links_lock);
}

static void websocket_link_free(WebSocketLink *link)
{
    if (link->wake[0] >= 0)
        close(link->wake[0]);
    if (link->wake[1] >= 0)
        close(link->wake[1]);
    pthread_mutex_destroy(&link->lock);
    free(link->commands);
    free(link->host_header);
    free(link->target);
    free(link->protocols);
    free(link->headers);
    free(link);
}

// A new link in the table (not yet running). url is ws:// or wss://, absolute, in request form.
// secure is set from the scheme. NULL when out of memory or the URL does not parse.
static WebSocketLink *websocket_link_create(const WebSocketLinkSink *sink, uint32_t id, const char *url, const char *protocols, const char *headers,
                                            size_t headers_length, char *host, size_t host_capacity, char *port, size_t port_capacity, int *secure)
{
    const char *rest = NULL;
    if (strncmp(url, "wss://", 6) == 0) {
        *secure = 1;
        rest = url + 6;
    } else if (strncmp(url, "ws://", 5) == 0) {
        *secure = 0;
        rest = url + 5;
    } else {
        return NULL;
    }
    size_t authority_length = strcspn(rest, "/?#");
    const char *target = rest + authority_length;
    char authority[300];
    if (authority_length == 0 || authority_length >= sizeof authority)
        return NULL;
    memcpy(authority, rest, authority_length);
    authority[authority_length] = 0;
    const char *colon = NULL;
    if (authority[0] == '[') {
        const char *close_bracket = strchr(authority, ']');
        if (!close_bracket)
            return NULL;
        size_t host_length = (size_t)(close_bracket - authority - 1);
        if (host_length >= host_capacity)
            return NULL;
        memcpy(host, authority + 1, host_length);
        host[host_length] = 0;
        colon = close_bracket[1] == ':' ? close_bracket + 1 : NULL;
    } else {
        colon = strrchr(authority, ':');
        size_t host_length = colon ? (size_t)(colon - authority) : strlen(authority);
        if (host_length == 0 || host_length >= host_capacity)
            return NULL;
        memcpy(host, authority, host_length);
        host[host_length] = 0;
    }
    snprintf(port, port_capacity, "%s", colon && colon[1] ? colon + 1 : (*secure ? "443" : "80"));
    WebSocketLink *link = calloc(1, sizeof *link);
    if (!link)
        return NULL;
    link->sink = *sink;
    link->id = id;
    link->socket = -1;
    link->wake[0] = -1;
    link->wake[1] = -1;
    pthread_mutex_init(&link->lock, NULL);
    // The Host header: the authority as written (default ports are omitted by the core's URL form).
    link->host_header = strdup(authority);
    link->target = strdup(*target ? (*target == '?' ? "/" : target) : "/");
    if (*target == '?') {
        size_t length = strlen(target) + 2;
        free(link->target);
        link->target = malloc(length);
        if (link->target)
            snprintf(link->target, length, "/%s", target);
    }
    link->protocols = strdup(protocols ? protocols : "");
    link->headers = malloc(headers_length + 1);
    if (link->headers) {
        memcpy(link->headers, headers, headers_length);
        link->headers[headers_length] = 0;
    }
    link->headers_length = headers_length;
    if (!link->host_header || !link->target || !link->protocols || !link->headers || pipe(link->wake) != 0) {
        websocket_link_free(link);
        return NULL;
    }
    for (int end = 0; end < 2; end++) {
        fcntl(link->wake[end], F_SETFL, fcntl(link->wake[end], F_GETFL) | O_NONBLOCK);
        fcntl(link->wake[end], F_SETFD, FD_CLOEXEC);
    }
    pthread_mutex_lock(&websocket_links_lock);
    link->next = websocket_links;
    websocket_links = link;
    websocket_links_running++;
    pthread_mutex_unlock(&websocket_links_lock);
    return link;
}

// The link's last act: out of the table, then freed. Called by the link's thread, or by the
// skin when it could not start one.
static void websocket_link_finish(WebSocketLink *link)
{
    pthread_mutex_lock(&websocket_links_lock);
    for (WebSocketLink **at = &websocket_links; *at; at = &(*at)->next) {
        if (*at == link) {
            *at = link->next;
            break;
        }
    }
    websocket_links_running--;
    pthread_cond_broadcast(&websocket_links_gone);
    pthread_mutex_unlock(&websocket_links_lock);
    websocket_link_free(link);
}

// Process shutdown: every link leaves without posting; waits (bounded) for the threads.
static void websocket_links_stop(void)
{
    pthread_mutex_lock(&websocket_links_lock);
    for (WebSocketLink *link = websocket_links; link; link = link->next) {
        pthread_mutex_lock(&link->lock);
        link->aborted = 1;
        link->cancelled = 1;
        void (*cancel_connect)(WebSocketLink *) = link->cancel_connect;
        pthread_mutex_unlock(&link->lock);
        if (cancel_connect)
            cancel_connect(link);
        websocket_link_poke(link);
    }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 3;
    while (websocket_links_running > 0) {
        if (pthread_cond_timedwait(&websocket_links_gone, &websocket_links_lock, &until) != 0)
            break;
    }
    pthread_mutex_unlock(&websocket_links_lock);
}

// ---- the thread's loop -----------------------------------------------------------------------------

static void websocket_link_event(void *context, const WebSocketEvent *event)
{
    WebSocketLink *link = context;
    pthread_mutex_lock(&link->lock);
    int aborted = link->aborted;
    pthread_mutex_unlock(&link->lock);
    if (aborted)
        return;
    const WebSocketLinkSink *sink = &link->sink;
    switch (event->kind) {
    case WEBSOCKET_EVENT_OPEN:
        sink->open(sink->context, link->id, event->protocol, event->protocol_length, event->headers, event->headers_length);
        break;
    case WEBSOCKET_EVENT_MESSAGE:
        sink->message(sink->context, link->id, event->binary, event->bytes, event->length);
        break;
    case WEBSOCKET_EVENT_ERROR:
        sink->error(sink->context, link->id);
        break;
    case WEBSOCKET_EVENT_CLOSED:
        sink->closed(sink->context, link->id, event->code, event->reason, event->reason_length, event->clean);
        break;
    }
}

static long websocket_stream_read(WebSocketStream *stream, void *bytes, size_t length)
{
    if (stream->read)
        return stream->read(stream, bytes, length);
    for (;;) {
        ssize_t count = recv(stream->socket, bytes, length, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return WEBSOCKET_LINK_WOULD_BLOCK;
        return count < 0 ? -1 : count;
    }
}

static long websocket_stream_write(WebSocketStream *stream, const void *bytes, size_t length)
{
    if (stream->write)
        return stream->write(stream, bytes, length);
    for (;;) {
        ssize_t count = send(stream->socket, bytes, length, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return WEBSOCKET_LINK_WOULD_BLOCK;
        return count <= 0 ? -1 : count;
    }
}

// Runs one connection on the calling thread until it is finished, over an already connected
// stream. Exactly one CLOSED is posted (unless aborted). Does not close the stream.
static void websocket_link_run(WebSocketLink *link, WebSocketStream *stream)
{
    WebSocketConnection connection;
    websocket_init(&connection, WEBSOCKET_LINK_MAXIMUM_MESSAGE);
    fcntl(stream->socket, F_SETFL, fcntl(stream->socket, F_GETFL) | O_NONBLOCK);
    int finished = 0;
    int64_t deadline = websocket_link_now_ms() + 30000;  // the handshake; reset once open
    int64_t close_deadline = 0;
    if (websocket_request(&connection, link->host_header, link->target, link->protocols, link->headers, link->headers_length) != 0) {
        websocket_transport_ended(&connection, websocket_link_event, link);
        finished = 1;
    }
    uint8_t buffer[65536];
    while (!finished) {
        // The core's commands first.
        pthread_mutex_lock(&link->lock);
        uint8_t *commands = link->commands;
        size_t command_length = link->command_length;
        int aborted = link->aborted;
        link->commands = NULL;
        link->command_length = 0;
        link->command_capacity = 0;
        pthread_mutex_unlock(&link->lock);
        if (aborted) {
            free(commands);
            break;
        }
        size_t at = 0;
        while (at + 9 <= command_length && !finished) {
            int kind = commands[at];
            uint32_t code;
            uint32_t length;
            memcpy(&code, commands + at + 1, 4);
            memcpy(&length, commands + at + 5, 4);
            const uint8_t *payload = commands + at + 9;
            at += 9 + length;
            if (kind == LINK_COMMAND_CLOSE && connection.phase == WEBSOCKET_PHASE_HANDSHAKE) {
                // close() before the connection opened: the standard fails it.
                websocket_transport_ended(&connection, websocket_link_event, link);
                finished = 1;
            } else if (kind == LINK_COMMAND_CLOSE) {
                if (websocket_close(&connection, (int)code, (const char *)payload, length) == 0 && close_deadline == 0)
                    close_deadline = websocket_link_now_ms() + WEBSOCKET_LINK_CLOSE_WAIT_MS;
            } else {
                websocket_send(&connection, kind == LINK_COMMAND_BINARY, payload, length);
            }
        }
        free(commands);
        if (finished)
            break;
        // Flush what the state machine queued.
        size_t pending;
        const uint8_t *output = websocket_output(&connection, &pending);
        while (pending > 0) {
            long written = websocket_stream_write(stream, output, pending);
            if (written == WEBSOCKET_LINK_WOULD_BLOCK)
                break;
            if (written <= 0) {
                websocket_transport_ended(&connection, websocket_link_event, link);
                finished = 1;
                break;
            }
            websocket_output_taken(&connection, (size_t)written);
            output = websocket_output(&connection, &pending);
        }
        if (finished)
            break;
        int64_t now = websocket_link_now_ms();
        int64_t limit = close_deadline ? close_deadline : connection.phase == WEBSOCKET_PHASE_HANDSHAKE ? deadline : 0;
        if (limit && now >= limit) {
            // No answer to the handshake, or no Close back: the connection is cut, uncleanly.
            websocket_transport_ended(&connection, websocket_link_event, link);
            break;
        }
        struct pollfd fds[2];
        fds[0].fd = stream->socket;
        fds[0].events = (short)(POLLIN | (pending > 0 ? POLLOUT : 0));
        fds[0].revents = 0;
        fds[1].fd = link->wake[0];
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        int wait_ms = limit ? (int)(limit - now) : 60000;
        if (wait_ms > 60000)
            wait_ms = 60000;
        int buffered = stream->pending ? stream->pending(stream) > 0 : 0;
        int ready = buffered ? 1 : poll(fds, 2, wait_ms);
        if (ready < 0 && errno != EINTR) {
            websocket_transport_ended(&connection, websocket_link_event, link);
            break;
        }
        if (!buffered && (fds[1].revents & POLLIN)) {
            uint8_t drain[64];
            while (read(link->wake[0], drain, sizeof drain) > 0) {
            }
        }
        if (buffered || (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                long count = websocket_stream_read(stream, buffer, sizeof buffer);
                if (count == WEBSOCKET_LINK_WOULD_BLOCK)
                    break;
                if (count <= 0) {
                    websocket_transport_ended(&connection, websocket_link_event, link);
                    finished = 1;
                    break;
                }
                if (websocket_feed(&connection, buffer, (size_t)count, websocket_link_event, link)) {
                    finished = 1;
                    break;
                }
                if (stream->pending && stream->pending(stream) == 0)
                    break;
                if (!stream->pending && (size_t)count < sizeof buffer)
                    break;
            }
        }
    }
    // A Close echo or a failure's Close frame is still in the output: best effort, half a second.
    size_t pending;
    const uint8_t *output = websocket_output(&connection, &pending);
    int64_t flush_until = websocket_link_now_ms() + 500;
    while (pending > 0 && websocket_link_now_ms() < flush_until) {
        long written = websocket_stream_write(stream, output, pending);
        if (written == WEBSOCKET_LINK_WOULD_BLOCK) {
            struct pollfd out = {stream->socket, POLLOUT, 0};
            poll(&out, 1, 50);
            continue;
        }
        if (written <= 0)
            break;
        websocket_output_taken(&connection, (size_t)written);
        output = websocket_output(&connection, &pending);
    }
    websocket_free(&connection);
}

// For a skin whose connect step failed or was cancelled: the page sees error then a 1006 close.
static void websocket_link_failed(WebSocketLink *link)
{
    pthread_mutex_lock(&link->lock);
    int aborted = link->aborted;
    pthread_mutex_unlock(&link->lock);
    if (aborted)
        return;
    link->sink.error(link->sink.context, link->id);
    link->sink.closed(link->sink.context, link->id, 1006, "", 0, 0);
}

#endif
