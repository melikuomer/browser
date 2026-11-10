// HTTP/1.1 for the Linux skin (#90): platform.h's one exchange over our own sockets, TLS by the
// system's OpenSSL, gzip and deflate by the system's zlib. Redirects, cookies, caps and charsets
// are the core's policy; this file moves bytes. It grew from the host platform's client
// (src/host/host_platform.c) with what a real network needs:
//
//   keep-alive   an idle pool keyed by "scheme://host:port". A pooled socket that polls readable
//                is dead (the server closed it, or sent bytes nobody asked for) and is dropped
//                before use. If a reused connection still dies before the first answer byte, an
//                idempotent request is sent once more on a new connection; a POST is not (it
//                may have been processed).
//   per host     at most 6 exchanges in flight per scheme://host:port, as browsers do on
//                HTTP/1.1, so a page of 200 images reuses 6 connections instead of opening 200.
//                Streams (EventSource, fetch bodies) count too, as in Chrome.
//   framing      Content-Length, chunked (extensions and trailers skipped), or to the close.
//   encodings    "Accept-Encoding: gzip, deflate" on every request (a page cannot set it: the
//                Fetch spec forbids it). The answer is inflated as it arrives, whole answers and
//                stream pieces alike, and its Content-Encoding and Content-Length lines are taken
//                off what the core sees, as OkHttp does on Android. br/zstd are never asked for.
//   TLS          1.2 and up, the system trust store (SSL_CERT_FILE/SSL_CERT_DIR honoured, which
//                is how the tests trust their throwaway CA), SNI, the host name checked, ALPN
//                "http/1.1" so no server picks h2 for us. A TCP close without close_notify reads
//                as the end of the stream; truncation is caught by the framing instead.
//   cancel       shutdown() on the exchange's socket, so a read blocked on a silent stream returns
//                now. Every request still ends with exactly one answer (platform.h, #81).
//
//   connect      RFC 8305 (Happy Eyeballs v2): AAAA and A looked up separately and concurrently,
//                attempts raced across families 250 ms apart, first connect wins (#149, below).
//
// Not here: proxies (HTTP_PROXY is not read), HTTP/2, TLS session resumption, and a cancelled
// exchange cannot stop its lookups (it stops waiting for them; they finish on their own).
#include "browser.h"
#include "url.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <zlib.h>

#include "linux_skin.h"
#include "../posix/websocket_link.h"

#define CANCELLED "IOException: Canceled"
#define PER_HOST_LIMIT 6
#define HEAD_LIMIT (256u * 1024)
#define POOL_IDLE_MS 60000
#define HOST_SLOTS 128

// Exchanges in flight per scheme://host:port (Http.lock). A fixed table: past HOST_SLOTS hosts
// at once, the extra hosts go unlimited rather than wait for a slot.
typedef struct HostSlot {
    char key[300];
    uint32_t active;
} HostSlot;
static HostSlot host_slots[HOST_SLOTS];
static pthread_cond_t host_slot_freed = PTHREAD_COND_INITIALIZER;
static int stopping;  // Http.lock: http_stop began; nothing posts into the core any more

// One connection while an exchange uses it: the socket, its TLS, and the bytes read past what
// was consumed (a head's tail is the body's start).
typedef struct Connection {
    int socket;
    SSL *tls;
    uint8_t *buffer;
    size_t capacity;
    size_t start;
    size_t end;
    int reused;
    char key[300];
} Connection;

typedef struct Body {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
} Body;

enum {
    FRAMING_NONE = 0,
    FRAMING_LENGTH,
    FRAMING_CHUNKED,
    FRAMING_CLOSE,
};

enum {
    CHUNK_SIZE = 0,
    CHUNK_DATA,
    CHUNK_DATA_END,
    CHUNK_TRAILER,
    CHUNK_DONE,
};

typedef struct BodyReader {
    int framing;
    uint64_t left;       // LENGTH: bytes left; CHUNKED: bytes left in this chunk
    int chunk_state;
    int ended;
} BodyReader;

// What a read error was, in the words Java's exceptions use on Android (the core shows them
// and pages see them as fetch's message), so error pages read the same on every skin.
enum {
    READ_END = 0,
    READ_ERROR = -1,
    READ_TIMEOUT = -2,
    READ_CUT = -3,       // the server closed before the end its framing promised
};

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// ---- posting into the core: never after http_stop began ------------------------------------------

static void post_complete(App *app, uint32_t id, int status, const char *headers, size_t headers_length, const uint8_t *body,
                          size_t body_length, const char *error)
{
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_fetch_complete(app->browser, id, status, headers, headers_length, body, body_length, error);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void post_head(App *app, uint32_t id, int status, const char *headers, size_t headers_length)
{
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_fetch_head(app->browser, id, status, headers, headers_length);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void post_piece(App *app, uint32_t id, const uint8_t *bytes, size_t length)
{
    if (length == 0)
        return;
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_fetch_body(app->browser, id, bytes, length);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void post_end(App *app, uint32_t id, const char *error)
{
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_fetch_end(app->browser, id, error);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static int is_cancelled(App *app, HttpJob *job)
{
    pthread_mutex_lock(&app->http.lock);
    int cancelled = job->cancelled || stopping;
    pthread_mutex_unlock(&app->http.lock);
    return cancelled;
}

// The socket a cancel shuts down; -1 when the exchange holds none (a pooled one is not its).
static int set_job_socket(App *app, HttpJob *job, int socket_descriptor)
{
    pthread_mutex_lock(&app->http.lock);
    job->socket = socket_descriptor;
    int cancelled = job->cancelled || stopping;
    pthread_mutex_unlock(&app->http.lock);
    return cancelled;
}

static int body_append(Body *body, const uint8_t *bytes, size_t length)
{
    if (body->length + length > body->capacity) {
        size_t capacity = body->capacity ? body->capacity * 2 : 65536;
        while (capacity < body->length + length)
            capacity *= 2;
        uint8_t *grown = realloc(body->bytes, capacity);
        if (!grown)
            return -1;
        body->bytes = grown;
        body->capacity = capacity;
    }
    memcpy(body->bytes + body->length, bytes, length);
    body->length += length;
    return 0;
}

// ---- connections ------------------------------------------------------------------------------------

static void connection_close(Connection *connection)
{
    if (connection->tls)
        SSL_free(connection->tls);
    if (connection->socket >= 0)
        close(connection->socket);
    free(connection->buffer);
    connection->tls = NULL;
    connection->socket = -1;
    connection->buffer = NULL;
}

static int connection_send(Connection *connection, const void *bytes, size_t length)
{
    const uint8_t *at = bytes;
    while (length > 0) {
        ssize_t count;
        if (connection->tls) {
            int chunk = length > (1u << 30) ? 1 << 30 : (int)length;
            count = SSL_write(connection->tls, at, chunk);
            if (count <= 0)
                return -1;
        } else {
            count = send(connection->socket, at, length, MSG_NOSIGNAL);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                return -1;
        }
        at += count;
        length -= (size_t)count;
    }
    return 0;
}

// Reads more into the buffer. > 0 bytes read, READ_END at the peer's close, else READ_ERROR or
// READ_TIMEOUT (SO_RCVTIMEO elapsed).
static int connection_fill(Connection *connection)
{
    if (connection->start == connection->end) {
        connection->start = 0;
        connection->end = 0;
    }
    if (connection->end + 16384 > connection->capacity) {
        if (connection->start > 0) {
            memmove(connection->buffer, connection->buffer + connection->start, connection->end - connection->start);
            connection->end -= connection->start;
            connection->start = 0;
        }
        if (connection->end + 16384 > connection->capacity) {
            size_t capacity = connection->capacity ? connection->capacity * 2 : 32768;
            uint8_t *grown = realloc(connection->buffer, capacity);
            if (!grown)
                return READ_ERROR;
            connection->buffer = grown;
            connection->capacity = capacity;
        }
    }
    uint8_t *into = connection->buffer + connection->end;
    size_t room = connection->capacity - connection->end;
    for (;;) {
        if (connection->tls) {
            ERR_clear_error();
            int count = SSL_read(connection->tls, into, room > (1u << 30) ? 1 << 30 : (int)room);
            if (count > 0) {
                connection->end += (size_t)count;
                return count;
            }
            int error = SSL_get_error(connection->tls, count);
            if (error == SSL_ERROR_ZERO_RETURN)
                return READ_END;
            if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
                return READ_TIMEOUT;  // a blocking socket only "wants" more when SO_RCVTIMEO ran out
            if (error == SSL_ERROR_SYSCALL && (errno == EAGAIN || errno == EWOULDBLOCK))
                return READ_TIMEOUT;
            if (error == SSL_ERROR_SYSCALL && errno == 0)
                return READ_END;
            return READ_ERROR;
        }
        ssize_t count = recv(connection->socket, into, room, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return READ_TIMEOUT;
        if (count < 0)
            return READ_ERROR;
        if (count == 0)
            return READ_END;
        connection->end += (size_t)count;
        return (int)count;
    }
}

// One line (CRLF or LF) out of the buffer into line, without its ending. 1 on success, else
// a READ_* code (READ_END at a close before the line ended).
static int connection_line(Connection *connection, char *line, size_t capacity)
{
    for (;;) {
        uint8_t *start = connection->buffer + connection->start;
        size_t available = connection->end - connection->start;
        uint8_t *newline = available ? memchr(start, '\n', available) : NULL;
        if (newline) {
            size_t length = (size_t)(newline - start);
            size_t keep = length;
            if (keep > 0 && start[keep - 1] == '\r')
                keep--;
            if (keep >= capacity)
                keep = capacity - 1;
            memcpy(line, start, keep);
            line[keep] = 0;
            connection->start += length + 1;
            return 1;
        }
        if (available > 8192)
            return READ_ERROR;  // no line is this long in chunk framing
        int filled = connection_fill(connection);
        if (filled <= 0)
            return filled == READ_END ? READ_CUT : filled;
    }
}

// The next piece of the body with its framing taken off, at most capacity bytes, pointed to by
// *piece (inside the connection's buffer, valid until the next read). Bytes, or READ_END at the
// body's end, or a READ_* error.
static long body_read(Connection *connection, BodyReader *reader, const uint8_t **piece, size_t capacity)
{
    if (reader->ended)
        return READ_END;
    for (;;) {
        if (reader->framing == FRAMING_NONE || (reader->framing == FRAMING_LENGTH && reader->left == 0)) {
            reader->ended = 1;
            return READ_END;
        }
        if (reader->framing == FRAMING_CHUNKED && reader->chunk_state != CHUNK_DATA) {
            char line[1024];
            int status = connection_line(connection, line, sizeof line);
            if (status != 1)
                return status;
            if (reader->chunk_state == CHUNK_SIZE) {
                char *end = NULL;
                unsigned long long size = strtoull(line, &end, 16);
                if (end == line)
                    return READ_ERROR;
                reader->left = size;
                reader->chunk_state = size == 0 ? CHUNK_TRAILER : CHUNK_DATA;
            } else if (reader->chunk_state == CHUNK_DATA_END) {
                reader->chunk_state = CHUNK_SIZE;
            } else if (reader->chunk_state == CHUNK_TRAILER && line[0] == 0) {
                reader->ended = 1;
                return READ_END;
            }
            continue;
        }
        size_t available = connection->end - connection->start;
        if (available == 0) {
            int filled = connection_fill(connection);
            if (filled == READ_END && reader->framing == FRAMING_CLOSE) {
                reader->ended = 1;
                return READ_END;
            }
            if (filled == READ_END)
                return READ_CUT;
            if (filled < 0)
                return filled;
            available = connection->end - connection->start;
        }
        size_t take = available < capacity ? available : capacity;
        if (reader->framing != FRAMING_CLOSE && take > reader->left)
            take = (size_t)reader->left;
        *piece = connection->buffer + connection->start;
        connection->start += take;
        if (reader->framing != FRAMING_CLOSE) {
            reader->left -= take;
            if (reader->framing == FRAMING_CHUNKED && reader->left == 0)
                reader->chunk_state = CHUNK_DATA_END;
        }
        return (long)take;
    }
}

static int is_ip_literal(const char *host)
{
    unsigned char address[16];
    return inet_pton(AF_INET, host, address) == 1 || inet_pton(AF_INET6, host, address) == 1;
}

// ---- name lookup and connection racing (RFC 8305, Happy Eyeballs v2) ---------------------------------
//
// AAAA and A are looked up separately, at the same time, each on its own short-lived thread. One
// getaddrinfo(AF_UNSPEC) would send both queries in parallel from one socket, and on a network
// that loses one of the two answers glibc waits its whole 5 s retry timeout before falling back
// to one query at a time. That fallback is remembered per thread, and every exchange here is a
// new thread, so on such a network (the VM this was written on, #149: 5.1 s per new connection)
// every new connection paid it. One family per call is one query per socket, which never trips it.
//
// Connecting starts as soon as AAAA has answered, or 50 ms (the Resolution Delay) after A
// answered first. Attempts alternate families starting with IPv6, a new one starts every 250 ms
// (the Connection Attempt Delay) or at once when one fails, all of them in flight together; the
// first to connect wins and the rest are closed. A family whose lookup answers late joins the
// race when it answers.
//
// The sharp edge: getaddrinfo cannot be interrupted. An exchange that won (or was cancelled, or
// timed out) before a lookup answered leaves that lookup's thread running until the resolver
// gives up; the thread then frees what it shares with nobody. Those threads touch nothing but
// their Lookup, so http_stop does not wait for them.

#define RESOLUTION_DELAY_MS 50
#define CONNECTION_ATTEMPT_DELAY_MS 250
#define RACE_ADDRESS_LIMIT 16  // per family; a host with more is tried on its first 16

enum {
    LOOKUP_INET6 = 0,
    LOOKUP_INET = 1,
};

// Shared by an exchange thread and its two lookup threads (Lookup.lock); the last of them to let
// go frees it.
typedef struct Lookup {
    pthread_mutex_t lock;
    int holders;
    int next_family;               // which family the next lookup thread to start takes
    char *host;
    char port[16];
    struct addrinfo *answers[2];   // [LOOKUP_INET6], [LOOKUP_INET]; NULL when that family has none
    int done[2];
    int64_t done_at[2];
    int wake;                      // eventfd: written by a lookup thread when it answers
} Lookup;

static void lookup_release(Lookup *lookup)
{
    pthread_mutex_lock(&lookup->lock);
    int last = --lookup->holders == 0;
    pthread_mutex_unlock(&lookup->lock);
    if (!last)
        return;
    for (int family = 0; family < 2; family++) {
        if (lookup->answers[family])
            freeaddrinfo(lookup->answers[family]);
    }
    if (lookup->wake >= 0)
        close(lookup->wake);
    pthread_mutex_destroy(&lookup->lock);
    free(lookup->host);
    free(lookup);
}

static void lookup_family(Lookup *lookup, int family)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = family == LOOKUP_INET6 ? AF_INET6 : AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *answers = NULL;
    if (getaddrinfo(lookup->host, lookup->port, &hints, &answers) != 0)
        answers = NULL;
    pthread_mutex_lock(&lookup->lock);
    lookup->answers[family] = answers;
    lookup->done[family] = 1;
    lookup->done_at[family] = now_ms();
    pthread_mutex_unlock(&lookup->lock);
    uint64_t one = 1;
    ssize_t written = write(lookup->wake, &one, sizeof one);
    (void)written;  // the counter cannot overflow at two writes; a full one would still be readable
}

static void *lookup_main(void *argument)
{
    Lookup *lookup = argument;
    pthread_mutex_lock(&lookup->lock);
    int family = lookup->next_family++;
    pthread_mutex_unlock(&lookup->lock);
    lookup_family(lookup, family);
    lookup_release(lookup);
    return NULL;
}

// One address in the race, and where it stands.
typedef struct RaceAddress {
    struct sockaddr_storage address;
    socklen_t length;
} RaceAddress;

typedef struct Race {
    RaceAddress addresses[2][RACE_ADDRESS_LIMIT];  // per family, in getaddrinfo's order
    int count[2];
    int taken[2];                                  // how many of each have been attempted
    int copied[2];                                 // that family's answers are in addresses
    int next_family;                               // the family the next attempt prefers
    int sockets[2 * RACE_ADDRESS_LIMIT];           // attempts still connecting
    int socket_count;
    int attempted;
} Race;

static void race_copy(Race *race, int family, const struct addrinfo *answers)
{
    race->copied[family] = 1;
    for (const struct addrinfo *answer = answers; answer && race->count[family] < RACE_ADDRESS_LIMIT; answer = answer->ai_next) {
        if (answer->ai_addrlen > sizeof(struct sockaddr_storage))
            continue;
        RaceAddress *slot = &race->addresses[family][race->count[family]];
        memcpy(&slot->address, answer->ai_addr, answer->ai_addrlen);
        slot->length = answer->ai_addrlen;
        race->count[family]++;
    }
}

// A new connection: lookups and connection racing as above, then TLS on the winner only. One
// deadline, the request's timeout, covers the lookups and the race together. 0, or -1 with the
// error text in error.
static int connection_open(App *app, HttpJob *job, const char *host, const char *port, int secure, Connection *connection, char *error,
                           size_t error_capacity)
{
    int64_t deadline = now_ms() + job->timeout_ms;
    Lookup *lookup = calloc(1, sizeof *lookup);
    if (!lookup) {
        snprintf(error, error_capacity, "IOException: out of memory");
        return -1;
    }
    pthread_mutex_init(&lookup->lock, NULL);
    lookup->holders = 1;
    lookup->host = strdup(host);
    snprintf(lookup->port, sizeof lookup->port, "%s", port);
    lookup->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (!lookup->host || lookup->wake < 0) {
        lookup_release(lookup);
        snprintf(error, error_capacity, "IOException: out of memory");
        return -1;
    }
    if (is_ip_literal(host)) {
        // No query goes out for a literal; one numeric getaddrinfo fills in the family.
        struct addrinfo hints;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_NUMERICHOST;
        struct addrinfo *answers = NULL;
        if (getaddrinfo(host, port, &hints, &answers) != 0)
            answers = NULL;
        int family = answers && answers->ai_family == AF_INET6 ? LOOKUP_INET6 : LOOKUP_INET;
        lookup->answers[family] = answers;
        lookup->done[LOOKUP_INET6] = 1;
        lookup->done[LOOKUP_INET] = 1;
    } else {
        // Same stack size as the exchange threads, for the same reason: glibc carves the core's
        // 332 KB of static TLS out of every thread's stack.
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, 1u << 20);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        for (int family = 0; family < 2; family++) {
            pthread_mutex_lock(&lookup->lock);
            lookup->holders++;
            pthread_mutex_unlock(&lookup->lock);
            pthread_t thread;
            if (pthread_create(&thread, &attributes, lookup_main, lookup) != 0) {
                // No thread: this family is looked up here, before the race starts.
                pthread_mutex_lock(&lookup->lock);
                lookup->holders--;
                int next = lookup->next_family++;
                pthread_mutex_unlock(&lookup->lock);
                lookup_family(lookup, next);
            }
        }
        pthread_attr_destroy(&attributes);
    }

    Race race;
    memset(&race, 0, sizeof race);
    race.next_family = LOOKUP_INET6;
    int64_t next_attempt_at = 0;
    int socket_descriptor = -1;
    int lookups_done = 0;
    for (;;) {
        if (is_cancelled(app, job))
            break;
        int64_t now = now_ms();
        if (now >= deadline)
            break;
        int64_t inet_done_at = 0;
        pthread_mutex_lock(&lookup->lock);
        for (int family = 0; family < 2; family++) {
            if (lookup->done[family] && !race.copied[family])
                race_copy(&race, family, lookup->answers[family]);
        }
        lookups_done = lookup->done[LOOKUP_INET6] && lookup->done[LOOKUP_INET];
        inet_done_at = lookup->done_at[LOOKUP_INET];
        pthread_mutex_unlock(&lookup->lock);
        int64_t may_start_at = -1;  // -1: nothing to connect to yet
        if (race.count[LOOKUP_INET6] > 0 || (race.copied[LOOKUP_INET] && race.copied[LOOKUP_INET6]))
            may_start_at = 0;
        else if (race.count[LOOKUP_INET] > 0)
            may_start_at = inet_done_at ? inet_done_at + RESOLUTION_DELAY_MS : 0;
        int pending = race.taken[0] < race.count[0] || race.taken[1] < race.count[1];
        if (pending && may_start_at >= 0 && now >= may_start_at && now >= next_attempt_at) {
            int family = race.taken[race.next_family] < race.count[race.next_family] ? race.next_family : 1 - race.next_family;
            RaceAddress *target = &race.addresses[family][race.taken[family]++];
            race.next_family = 1 - family;
            race.attempted++;
            int candidate = socket(target->address.ss_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_TCP);
            if (candidate < 0) {
                next_attempt_at = 0;  // no socket for this family (out of descriptors, or no IPv6 in this kernel)
                continue;
            }
            if (connect(candidate, (struct sockaddr *)&target->address, target->length) == 0) {
                socket_descriptor = candidate;
                break;
            }
            if (errno != EINPROGRESS) {
                close(candidate);  // refused, unreachable: the next one starts now
                next_attempt_at = 0;
                continue;
            }
            race.sockets[race.socket_count++] = candidate;
            next_attempt_at = now + CONNECTION_ATTEMPT_DELAY_MS;
            continue;
        }
        if (!pending && race.socket_count == 0 && lookups_done)
            break;  // every address failed, or there were none
        // Sleep until an attempt connects or fails, a lookup answers, the next attempt is due, or
        // 100 ms pass (a cancel is only seen between polls).
        int64_t wait = deadline - now;
        if (wait > 100)
            wait = 100;
        if (pending && may_start_at >= 0) {
            int64_t due = (may_start_at > next_attempt_at ? may_start_at : next_attempt_at) - now;
            if (due < wait)
                wait = due < 0 ? 0 : due;
        }
        struct pollfd waiting[2 * RACE_ADDRESS_LIMIT + 1];
        for (int index = 0; index < race.socket_count; index++) {
            waiting[index].fd = race.sockets[index];
            waiting[index].events = POLLOUT;
            waiting[index].revents = 0;
        }
        waiting[race.socket_count].fd = lookup->wake;
        waiting[race.socket_count].events = POLLIN;
        waiting[race.socket_count].revents = 0;
        int ready = poll(waiting, (nfds_t)race.socket_count + 1, (int)wait);
        if (ready <= 0)
            continue;
        if (waiting[race.socket_count].revents) {
            uint64_t count;
            ssize_t drained = read(lookup->wake, &count, sizeof count);
            (void)drained;
        }
        int kept = 0;
        for (int index = 0; index < race.socket_count; index++) {
            int candidate = race.sockets[index];
            if (!waiting[index].revents || socket_descriptor >= 0) {
                race.sockets[kept++] = candidate;
                continue;
            }
            int socket_error = 0;
            socklen_t size = sizeof socket_error;
            getsockopt(candidate, SOL_SOCKET, SO_ERROR, &socket_error, &size);
            if (socket_error == 0) {
                socket_descriptor = candidate;
                continue;
            }
            close(candidate);
            next_attempt_at = 0;
        }
        race.socket_count = kept;
        if (socket_descriptor >= 0)
            break;
    }
    for (int index = 0; index < race.socket_count; index++)
        close(race.sockets[index]);
    int resolved = race.count[LOOKUP_INET6] + race.count[LOOKUP_INET] > 0;
    lookup_release(lookup);
    if (socket_descriptor < 0) {
        if (is_cancelled(app, job))
            snprintf(error, error_capacity, CANCELLED);
        else if (!resolved && lookups_done)
            snprintf(error, error_capacity, "UnknownHostException: Unable to resolve host \"%s\": No address associated with hostname", host);
        else if (!resolved)
            snprintf(error, error_capacity, "UnknownHostException: Unable to resolve host \"%s\": timed out after %ums", host, job->timeout_ms);
        else if (now_ms() >= deadline)
            snprintf(error, error_capacity, "SocketTimeoutException: failed to connect to %s (port %s) after %ums", host, port, job->timeout_ms);
        else
            snprintf(error, error_capacity, "ConnectException: Failed to connect to %s/%s", host, port);
        return -1;
    }
    // Blocking from here, with the request's timeout on every read and write.
    int flags = fcntl(socket_descriptor, F_GETFL);
    fcntl(socket_descriptor, F_SETFL, flags & ~O_NONBLOCK);
    struct timeval timeout = {(time_t)(job->timeout_ms / 1000), (suseconds_t)(job->timeout_ms % 1000) * 1000};
    setsockopt(socket_descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(socket_descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    int on = 1;
    setsockopt(socket_descriptor, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    connection->socket = socket_descriptor;
    connection->tls = NULL;
    if (set_job_socket(app, job, socket_descriptor)) {
        snprintf(error, error_capacity, CANCELLED);
        return -1;
    }
    pthread_mutex_lock(&app->http.lock);
    app->http.counters.connections_opened++;
    pthread_mutex_unlock(&app->http.lock);
    if (!secure)
        return 0;
    SSL *tls = SSL_new(app->http.tls_context);
    if (!tls) {
        snprintf(error, error_capacity, "SSLException: no TLS state");
        return -1;
    }
    connection->tls = tls;
    SSL_set_fd(tls, socket_descriptor);
    SSL_set_mode(tls, SSL_MODE_AUTO_RETRY);
    if (is_ip_literal(host)) {
        X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(tls), host);
    } else {
        SSL_set_tlsext_host_name(tls, host);
        SSL_set1_host(tls, host);
    }
    ERR_clear_error();
    if (SSL_connect(tls) != 1) {
        long verified = SSL_get_verify_result(tls);
        if (is_cancelled(app, job)) {
            snprintf(error, error_capacity, CANCELLED);
        } else if (verified != X509_V_OK) {
            snprintf(error, error_capacity, "SSLHandshakeException: certificate verify failed: %s", X509_verify_cert_error_string(verified));
        } else {
            char reason[200];
            unsigned long code = ERR_get_error();
            if (code)
                ERR_error_string_n(code, reason, sizeof reason);
            else
                snprintf(reason, sizeof reason, "%s", errno == EAGAIN ? "handshake timed out" : "connection closed during the handshake");
            snprintf(error, error_capacity, "SSLHandshakeException: %s", reason);
        }
        return -1;
    }
    pthread_mutex_lock(&app->http.lock);
    app->http.counters.tls_handshakes++;
    pthread_mutex_unlock(&app->http.lock);
    return 0;
}

// A pooled connection for key, alive as far as a poll can tell. 1 with *connection set, 0 when
// the pool has none.
static int pool_take(App *app, const char *key, Connection *connection)
{
    Http *http = &app->http;
    for (;;) {
        HttpConnection found;
        int have = 0;
        pthread_mutex_lock(&http->lock);
        for (uint32_t index = http->pool_count; index > 0; index--) {
            if (strcmp(http->pool[index - 1].key, key) == 0) {
                found = http->pool[index - 1];
                memmove(&http->pool[index - 1], &http->pool[index], (http->pool_count - index) * sizeof http->pool[0]);
                http->pool_count--;
                have = 1;
                break;
            }
        }
        pthread_mutex_unlock(&http->lock);
        if (!have)
            return 0;
        // Readable while idle means the server closed it (or sent something unasked): dead.
        struct pollfd waiting = {found.socket, POLLIN, 0};
        int readable = poll(&waiting, 1, 0) != 0;
        if (readable || now_ms() - found.idle_since_ms > POOL_IDLE_MS) {
            if (found.tls)
                SSL_free(found.tls);
            close(found.socket);
            continue;
        }
        memset(connection, 0, sizeof *connection);
        connection->socket = found.socket;
        connection->tls = found.tls;
        connection->reused = 1;
        snprintf(connection->key, sizeof connection->key, "%s", key);
        return 1;
    }
}

static void pool_put(App *app, Connection *connection)
{
    Http *http = &app->http;
    HttpConnection evicted = {-1, NULL, "", 0};
    pthread_mutex_lock(&http->lock);
    if (stopping) {
        pthread_mutex_unlock(&http->lock);
        connection_close(connection);
        return;
    }
    if (http->pool_count == HTTP_POOL_LIMIT) {
        evicted = http->pool[0];
        memmove(&http->pool[0], &http->pool[1], (HTTP_POOL_LIMIT - 1) * sizeof http->pool[0]);
        http->pool_count--;
    }
    HttpConnection *slot = &http->pool[http->pool_count++];
    slot->socket = connection->socket;
    slot->tls = connection->tls;
    slot->idle_since_ms = now_ms();
    snprintf(slot->key, sizeof slot->key, "%s", connection->key);
    pthread_mutex_unlock(&http->lock);
    if (evicted.socket >= 0) {
        if (evicted.tls)
            SSL_free(evicted.tls);
        close(evicted.socket);
    }
    free(connection->buffer);
    connection->buffer = NULL;
    connection->tls = NULL;
    connection->socket = -1;
}

// Waits for one of the host's PER_HOST_LIMIT places. 0 with a place held, -1 when cancelled.
static int host_enter(App *app, HttpJob *job, const char *key)
{
    Http *http = &app->http;
    pthread_mutex_lock(&http->lock);
    for (;;) {
        if (job->cancelled || stopping) {
            pthread_mutex_unlock(&http->lock);
            return -1;
        }
        HostSlot *slot = NULL;
        HostSlot *empty = NULL;
        for (uint32_t index = 0; index < HOST_SLOTS; index++) {
            if (host_slots[index].active > 0 && strcmp(host_slots[index].key, key) == 0)
                slot = &host_slots[index];
            else if (!empty && host_slots[index].active == 0)
                empty = &host_slots[index];
        }
        if (!slot && !empty)
            break;  // every slot busy with other hosts: no limit for this one
        if (!slot) {
            snprintf(empty->key, sizeof empty->key, "%s", key);
            slot = empty;
        }
        if (slot->active < PER_HOST_LIMIT) {
            slot->active++;
            break;
        }
        pthread_cond_wait(&host_slot_freed, &http->lock);
    }
    pthread_mutex_unlock(&http->lock);
    return 0;
}

static void host_leave(App *app, const char *key)
{
    pthread_mutex_lock(&app->http.lock);
    for (uint32_t index = 0; index < HOST_SLOTS; index++) {
        if (host_slots[index].active > 0 && strcmp(host_slots[index].key, key) == 0) {
            host_slots[index].active--;
            break;
        }
    }
    pthread_cond_broadcast(&host_slot_freed);
    pthread_mutex_unlock(&app->http.lock);
}

// ---- answers ----------------------------------------------------------------------------------------------

typedef struct Answer {
    int status;
    int minor_version;         // HTTP/1.x
    int framing;
    uint64_t content_length;
    int connection_close;
    int encoding;              // 0 none, 1 gzip, 2 deflate
    char *lines;               // "Name: value\n" for the core (encoding lines taken off when inflating)
    size_t lines_length;
} Answer;

static int header_is(const char *line, size_t length, const char *name)
{
    size_t name_length = strlen(name);
    return length > name_length && line[name_length] == ':' && strncasecmp(line, name, name_length) == 0;
}

static const char *header_value(const char *line, size_t length, size_t name_length, size_t *value_length)
{
    const char *value = line + name_length + 1;
    const char *end = line + length;
    while (value < end && (*value == ' ' || *value == '\t'))
        value++;
    while (end > value && (end[-1] == ' ' || end[-1] == '\t'))
        end--;
    *value_length = (size_t)(end - value);
    return value;
}

static int contains_token(const char *value, size_t length, const char *token)
{
    size_t token_length = strlen(token);
    for (size_t at = 0; at + token_length <= length; at++) {
        if (strncasecmp(value + at, token, token_length) == 0) {
            int before = at == 0 || value[at - 1] == ',' || value[at - 1] == ' ';
            int after = at + token_length == length || value[at + token_length] == ',' || value[at + token_length] == ' ' ||
                        value[at + token_length] == ';';
            if (before && after)
                return 1;
        }
    }
    return 0;
}

// Reads one head (status line + header lines) and parses it. 1, or a READ_* code; *received
// says whether any byte came (a reused connection that answers nothing is retried).
static int read_head(Connection *connection, const char *method, Answer *answer, int *received)
{
    size_t head_end = 0;
    for (;;) {
        // A head ends at an empty line: "\n\r\n", or "\n\n" from servers that drop the CRs.
        // Rescanned from the start after each fill: heads are a few KB.
        for (size_t at = connection->start; at < connection->end; at++) {
            if (connection->buffer[at] != '\n')
                continue;
            if (at + 1 < connection->end && connection->buffer[at + 1] == '\n') {
                head_end = at + 2;
                break;
            }
            if (at + 2 < connection->end && connection->buffer[at + 1] == '\r' && connection->buffer[at + 2] == '\n') {
                head_end = at + 3;
                break;
            }
        }
        if (head_end)
            break;
        if (connection->end - connection->start > HEAD_LIMIT)
            return READ_ERROR;
        int filled = connection_fill(connection);
        if (filled <= 0)
            return filled == READ_END ? READ_CUT : filled;
        *received = 1;
    }
    *received = 1;
    const char *head = (const char *)connection->buffer + connection->start;
    size_t head_length = head_end - connection->start;
    connection->start = head_end;
    memset(answer, 0, sizeof *answer);
    int major = 0;
    if (sscanf(head, "HTTP/%d.%d %d", &major, &answer->minor_version, &answer->status) != 3 || major != 1)
        return READ_ERROR;
    answer->lines = malloc(head_length + 1);
    if (!answer->lines)
        return READ_ERROR;
    const char *line = memchr(head, '\n', head_length);
    line = line ? line + 1 : head + head_length;
    const char *end = head + head_length;
    long long content_length = -1;
    int chunked = 0;
    while (line < end) {
        const char *newline = memchr(line, '\n', (size_t)(end - line));
        size_t length = newline ? (size_t)(newline - line) : (size_t)(end - line);
        size_t text_length = length > 0 && line[length - 1] == '\r' ? length - 1 : length;
        if (text_length > 0) {
            size_t value_length = 0;
            const char *value;
            if (header_is(line, text_length, "content-length")) {
                value = header_value(line, text_length, 14, &value_length);
                char digits[32];
                if (value_length > 0 && value_length < sizeof digits) {
                    memcpy(digits, value, value_length);
                    digits[value_length] = 0;
                    char *digits_end = NULL;
                    long long parsed = strtoll(digits, &digits_end, 10);
                    if (*digits_end == 0 && parsed >= 0)
                        content_length = parsed;
                }
            } else if (header_is(line, text_length, "transfer-encoding")) {
                value = header_value(line, text_length, 17, &value_length);
                chunked = contains_token(value, value_length, "chunked");
            } else if (header_is(line, text_length, "connection")) {
                value = header_value(line, text_length, 10, &value_length);
                answer->connection_close = contains_token(value, value_length, "close");
            } else if (header_is(line, text_length, "content-encoding")) {
                value = header_value(line, text_length, 16, &value_length);
                if (value_length == 4 && strncasecmp(value, "gzip", 4) == 0)
                    answer->encoding = 1;
                else if (value_length == 6 && strncasecmp(value, "x-gzip", 6) == 0)
                    answer->encoding = 1;
                else if (value_length == 7 && strncasecmp(value, "deflate", 7) == 0)
                    answer->encoding = 2;
            }
            memcpy(answer->lines + answer->lines_length, line, text_length);
            answer->lines_length += text_length;
            answer->lines[answer->lines_length++] = '\n';
        }
        line += length + 1;
    }
    answer->lines[answer->lines_length] = 0;
    int no_body = strcmp(method, "HEAD") == 0 || answer->status == 204 || answer->status == 304 || (answer->status >= 100 && answer->status < 200);
    if (no_body)
        answer->framing = FRAMING_NONE;
    else if (chunked)
        answer->framing = FRAMING_CHUNKED;
    else if (content_length >= 0)
        answer->framing = FRAMING_LENGTH;
    else
        answer->framing = FRAMING_CLOSE;
    answer->content_length = content_length >= 0 ? (uint64_t)content_length : 0;
    if (no_body)
        answer->encoding = 0;
    return 1;
}

// Content-Encoding and Content-Length describe the bytes on the wire; the core gets the inflated
// ones, so both lines go (OkHttp's transparent gzip does the same on Android).
static void drop_encoding_lines(Answer *answer)
{
    size_t read = 0;
    size_t written = 0;
    while (read < answer->lines_length) {
        char *newline = memchr(answer->lines + read, '\n', answer->lines_length - read);
        size_t length = newline ? (size_t)(newline - (answer->lines + read)) + 1 : answer->lines_length - read;
        const char *line = answer->lines + read;
        if (!header_is(line, length, "content-encoding") && !header_is(line, length, "content-length")) {
            memmove(answer->lines + written, line, length);
            written += length;
        }
        read += length;
    }
    answer->lines_length = written;
    answer->lines[written] = 0;
}

// gzip (and zlib) through zlib's header detection; "deflate" checks its first two bytes, since
// servers send either zlib-wrapped or raw deflate under that name.
typedef struct Inflater {
    z_stream stream;
    int encoding;
    int started;
    int finished;
} Inflater;

// Inflates input into output. 0, or -1 when the bytes are not what the encoding says.
static int inflate_piece(Inflater *inflater, const uint8_t *input, size_t length, Body *output)
{
    if (length == 0 || inflater->finished)
        return 0;
    if (!inflater->started) {
        int window = 15 + 32;
        if (inflater->encoding == 2) {
            int wrapped = length >= 2 && (input[0] & 0x0F) == 8 && ((input[0] << 8) | input[1]) % 31 == 0;
            window = wrapped ? 15 : -15;
        }
        memset(&inflater->stream, 0, sizeof inflater->stream);
        if (inflateInit2(&inflater->stream, window) != Z_OK)
            return -1;
        inflater->started = 1;
    }
    inflater->stream.next_in = (Bytef *)input;
    inflater->stream.avail_in = (uInt)length;
    while (inflater->stream.avail_in > 0) {
        uint8_t out[32768];
        inflater->stream.next_out = out;
        inflater->stream.avail_out = sizeof out;
        int result = inflate(&inflater->stream, Z_NO_FLUSH);
        size_t produced = sizeof out - inflater->stream.avail_out;
        if (produced > 0 && body_append(output, out, produced) != 0)
            return -1;
        if (result == Z_STREAM_END) {
            // Concatenated gzip members are one body; anything after a zlib/deflate end is ignored.
            if (inflater->encoding == 1 && inflater->stream.avail_in > 0) {
                inflateReset(&inflater->stream);
                continue;
            }
            inflater->finished = 1;
            return 0;
        }
        if (result == Z_BUF_ERROR && produced == 0)
            break;
        if (result != Z_OK && result != Z_BUF_ERROR)
            return -1;
    }
    // Output still pending inside zlib (avail_out ran out exactly): drain it.
    for (;;) {
        uint8_t out[32768];
        inflater->stream.next_out = out;
        inflater->stream.avail_out = sizeof out;
        int result = inflate(&inflater->stream, Z_NO_FLUSH);
        size_t produced = sizeof out - inflater->stream.avail_out;
        if (produced > 0 && body_append(output, out, produced) != 0)
            return -1;
        if (result == Z_STREAM_END)
            inflater->finished = 1;
        if (produced == 0 || result != Z_OK)
            break;
    }
    return 0;
}

static void inflater_end(Inflater *inflater)
{
    if (inflater->started)
        inflateEnd(&inflater->stream);
    inflater->started = 0;
}

static const char *read_error_text(int code)
{
    switch (code) {
    case READ_TIMEOUT:
        return "SocketTimeoutException: Read timed out";
    case READ_CUT:
        return "IOException: unexpected end of stream";
    default:
        return "IOException: Connection reset";
    }
}

static int idempotent(const char *method)
{
    return strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 || strcmp(method, "OPTIONS") == 0 || strcmp(method, "PUT") == 0 ||
           strcmp(method, "DELETE") == 0;
}

// The request bytes: the core's header lines with CRLF endings plus the transport's own.
static char *build_request(HttpJob *job, const char *target, size_t target_length, const char *host_header, size_t *length)
{
    size_t capacity = strlen(job->method) + target_length + strlen(host_header) + job->headers_length * 2 + 256;
    char *request = malloc(capacity);
    if (!request)
        return NULL;
    size_t written = (size_t)snprintf(request, capacity, "%s %.*s HTTP/1.1\r\nHost: %s\r\n", job->method, (int)target_length, target, host_header);
    size_t start = 0;
    while (start < job->headers_length) {
        size_t end = start;
        while (end < job->headers_length && job->headers[end] != '\n')
            end++;
        const char *line = job->headers + start;
        size_t line_length = end - start;
        if (line_length > 0 && line[line_length - 1] == '\r')
            line_length--;
        // The transport's own headers are this file's to send.
        int transport = header_is(line, line_length, "accept-encoding") || header_is(line, line_length, "host") ||
                        header_is(line, line_length, "connection") || header_is(line, line_length, "content-length") ||
                        header_is(line, line_length, "transfer-encoding") || header_is(line, line_length, "keep-alive");
        if (line_length > 0 && !transport) {
            memcpy(request + written, line, line_length);
            written += line_length;
            request[written++] = '\r';
            request[written++] = '\n';
        }
        start = end + 1;
    }
    written += (size_t)snprintf(request + written, capacity - written, "Accept-Encoding: gzip, deflate\r\n");
    int body_expected = strcmp(job->method, "POST") == 0 || strcmp(job->method, "PUT") == 0 || strcmp(job->method, "PATCH") == 0;
    if (job->body || body_expected)
        written += (size_t)snprintf(request + written, capacity - written, "Content-Length: %zu\r\n", job->body ? job->body_length : 0);
    request[written++] = '\r';
    request[written++] = '\n';
    *length = written;
    return request;
}

// ---- one exchange ------------------------------------------------------------------------------------------

static void free_job(HttpJob *job)
{
    free(job->method);
    free(job->url);
    free(job->headers);
    free(job->body);
    free(job);
}

static void *exchange_main(void *argument)
{
    HttpJob *job = argument;
    App *app = job->app;
    Http *http = &app->http;
    char error[512] = "";
    Connection connection;
    memset(&connection, 0, sizeof connection);
    connection.socket = -1;
    Answer answer;
    memset(&answer, 0, sizeof answer);
    Body body = {0};
    Body inflated = {0};
    Inflater inflater;
    memset(&inflater, 0, sizeof inflater);
    char *request = NULL;
    int head_posted = 0;
    int reusable = 0;
    int host_held = 0;
    char key[300] = "";

    UrlParts parts;
    size_t url_length = strlen(job->url);
    int secure = strncmp(job->url, "https://", 8) == 0;
    if (!secure && strncmp(job->url, "http://", 7) != 0) {
        snprintf(error, sizeof error, "MalformedURLException: unknown protocol");
        goto done;
    }
    if (url_split(job->url, url_length, &parts) != 0 || parts.host_length == 0 || parts.host_length > 255 || parts.port_length > 5) {
        snprintf(error, sizeof error, "MalformedURLException: no host");
        goto done;
    }
    // getaddrinfo takes an IPv6 literal without its brackets; the Host header keeps them.
    char host[256];
    const char *host_start = job->url + parts.host_start;
    size_t host_length = parts.host_length;
    if (host_length >= 2 && host_start[0] == '[' && host_start[host_length - 1] == ']') {
        host_start++;
        host_length -= 2;
    }
    memcpy(host, host_start, host_length);
    host[host_length] = 0;
    char port[8];
    if (parts.port_length > 0)
        snprintf(port, sizeof port, "%.*s", (int)parts.port_length, job->url + parts.port_start);
    else
        snprintf(port, sizeof port, "%s", secure ? "443" : "80");
    char host_header[300];
    int default_port = strcmp(port, secure ? "443" : "80") == 0;
    snprintf(host_header, sizeof host_header, "%.*s%s%s", (int)parts.host_length, job->url + parts.host_start, default_port ? "" : ":",
             default_port ? "" : port);
    snprintf(key, sizeof key, "%s://%s:%s", secure ? "https" : "http", host, port);
    // The path and query go out as they are; a fragment never does.
    const char *target = job->url + parts.path_start;
    size_t target_length = (parts.has_fragment ? parts.fragment_start - 1 : url_length) - parts.path_start;
    char slash_target[8192];
    if (target_length == 0 || target[0] == '?') {
        if (target_length + 2 > sizeof slash_target) {
            snprintf(error, sizeof error, "MalformedURLException: the URL is too long");
            goto done;
        }
        slash_target[0] = '/';
        memcpy(slash_target + 1, target, target_length);
        target = slash_target;
        target_length++;
    }
    size_t request_length = 0;
    request = build_request(job, target, target_length, host_header, &request_length);
    if (!request) {
        snprintf(error, sizeof error, "IOException: out of memory");
        goto done;
    }
    if (host_enter(app, job, key) != 0) {
        snprintf(error, sizeof error, CANCELLED);
        goto done;
    }
    host_held = 1;
    pthread_mutex_lock(&http->lock);
    http->counters.requests++;
    pthread_mutex_unlock(&http->lock);

    for (int attempt = 0;; attempt++) {
        int pooled = attempt == 0 && pool_take(app, key, &connection);
        if (pooled) {
            if (set_job_socket(app, job, connection.socket)) {
                snprintf(error, sizeof error, CANCELLED);
                goto done;
            }
        } else {
            memset(&connection, 0, sizeof connection);
            connection.socket = -1;
            snprintf(connection.key, sizeof connection.key, "%s", key);
            if (connection_open(app, job, host, port, secure, &connection, error, sizeof error) != 0)
                goto done;
        }
        int received = 0;
        int sent = connection_send(&connection, request, request_length) == 0 &&
                   (!job->body || job->body_length == 0 || connection_send(&connection, job->body, job->body_length) == 0);
        int status = sent ? read_head(&connection, job->method, &answer, &received) : READ_ERROR;
        // 1xx answers (100 Continue, 103 Early Hints) come before the real one; 101 would switch
        // protocols, which nothing here asks for.
        while (status == 1 && answer.status >= 100 && answer.status < 200 && answer.status != 101) {
            free(answer.lines);
            answer.lines = NULL;
            status = read_head(&connection, job->method, &answer, &received);
        }
        if (status == 1)
            break;
        set_job_socket(app, job, -1);
        connection_close(&connection);
        if (is_cancelled(app, job)) {
            snprintf(error, sizeof error, CANCELLED);
            goto done;
        }
        // A kept-alive connection the server closed while we sent: nothing reached the page, so
        // an idempotent request goes once more on a fresh connection.
        if (pooled && !received && idempotent(job->method)) {
            pthread_mutex_lock(&http->lock);
            http->counters.retries++;
            pthread_mutex_unlock(&http->lock);
            continue;
        }
        snprintf(error, sizeof error, "%s", sent ? (status == READ_ERROR && received ? "ProtocolException: malformed answer head" : read_error_text(status))
                                                 : "SocketException: Broken pipe");
        goto done;
    }
    if (connection.reused) {
        pthread_mutex_lock(&http->lock);
        http->counters.connections_reused++;
        pthread_mutex_unlock(&http->lock);
    }
    inflater.encoding = answer.encoding;
    if (answer.encoding) {
        drop_encoding_lines(&answer);
        pthread_mutex_lock(&http->lock);
        http->counters.decompressed++;
        pthread_mutex_unlock(&http->lock);
    }
    if (app->trace)
        fprintf(stderr, "http %u %s %s status=%d connection=%s encoding=%s\n", job->id, job->method, job->url, answer.status,
                connection.reused ? "reused" : "new", answer.encoding == 1 ? "gzip" : answer.encoding == 2 ? "deflate" : "-");
    BodyReader reader;
    memset(&reader, 0, sizeof reader);
    reader.framing = answer.framing;
    reader.left = answer.framing == FRAMING_LENGTH ? answer.content_length : 0;
    if (job->stream) {
        post_head(app, job->id, answer.status, answer.lines, answer.lines_length);
        head_posted = 1;
    }
    int cut = 0;
    for (;;) {
        if (is_cancelled(app, job)) {
            snprintf(error, sizeof error, CANCELLED);
            break;
        }
        const uint8_t *piece = NULL;
        long count = body_read(&connection, &reader, &piece, 65536);
        if (count == READ_END)
            break;
        if (count < 0) {
            snprintf(error, sizeof error, "%s", is_cancelled(app, job) ? CANCELLED : read_error_text((int)count));
            break;
        }
        Body *target_body = job->stream ? &inflated : &body;
        if (answer.encoding) {
            if (inflate_piece(&inflater, piece, (size_t)count, target_body) != 0) {
                snprintf(error, sizeof error, "ZipException: invalid %s body", answer.encoding == 1 ? "gzip" : "deflate");
                break;
            }
        } else if (body_append(target_body, piece, (size_t)count) != 0) {
            snprintf(error, sizeof error, "IOException: out of memory");
            break;
        }
        if (job->stream) {
            post_piece(app, job->id, inflated.bytes, inflated.length);
            inflated.length = 0;
            continue;
        }
        // A longer answer is cut, as platform.h allows (its connection is not reused).
        if (body.length >= job->maximum_body_bytes) {
            body.length = job->maximum_body_bytes;
            cut = 1;
            break;
        }
    }
    reusable = !error[0] && !cut && reader.ended && answer.framing != FRAMING_CLOSE && !answer.connection_close && answer.minor_version >= 1 &&
               connection.start == connection.end;
done:
    set_job_socket(app, job, -1);
    if (connection.socket >= 0) {
        if (reusable)
            pool_put(app, &connection);
        else
            connection_close(&connection);
    }
    if (host_held)
        host_leave(app, key);
    // Every request ends with exactly one complete or end, cancelled ones too: the core keeps a
    // cancelled request's slot until its platform says it is over.
    if (job->stream && head_posted)
        post_end(app, job->id, error[0] ? error : NULL);
    else if (job->stream)
        post_end(app, job->id, error[0] ? error : "IOException: no answer");
    else if (error[0])
        post_complete(app, job->id, 0, NULL, 0, NULL, 0, error);
    else
        post_complete(app, job->id, answer.status, answer.lines ? answer.lines : "", answer.lines_length, body.bytes, body.length, NULL);
    if (app->trace && error[0])
        fprintf(stderr, "http %u %s %s error=%s\n", job->id, job->method, job->url, error);
    inflater_end(&inflater);
    free(answer.lines);
    free(body.bytes);
    free(inflated.bytes);
    free(request);
    pthread_mutex_lock(&http->lock);
    for (HttpJob **link = &http->jobs; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    http->running--;
    pthread_cond_broadcast(&http->finished);
    pthread_mutex_unlock(&http->lock);
    free_job(job);
    return NULL;
}

// ---- WebSocket (#193) --------------------------------------------------------------------------------------
// src/posix/websocket_link.h drives the socket; this is the Linux half: the connection (the same
// racing connect and OpenSSL setup as an exchange, with the same SNI, name check and trust store:
// a wss: certificate is judged exactly as an https: one), TLS read and write for the link's
// non-blocking loop, and the posts into the core. The connect step is registered as an HttpJob
// (id 0, never a fetch's) so a shutdown of the process cancels it like any other.

static void ws_post_open(void *context, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length)
{
    App *app = context;
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_ws_open(app->browser, id, protocol, protocol_length, headers, headers_length);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void ws_post_message(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    App *app = context;
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_ws_message(app->browser, id, binary, bytes, length);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void ws_post_closed(void *context, uint32_t id, int code, const char *reason, size_t reason_length, int clean)
{
    App *app = context;
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_ws_closed(app->browser, id, code, reason, reason_length, clean);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

static void ws_post_error(void *context, uint32_t id)
{
    App *app = context;
    pthread_mutex_lock(&app->http.lock);
    int empty = !stopping && browser_post_ws_error(app->browser, id);
    pthread_mutex_unlock(&app->http.lock);
    if (empty)
        platform_wake(app);
}

// The link is looked up under websocket_links_lock by its caller; the job is found by address in
// Http.jobs, so a link whose thread already freed its job cancels nothing.
static void ws_cancel_connect(WebSocketLink *link)
{
    HttpJob *wanted = link->skin;
    App *app = wanted->app;
    pthread_mutex_lock(&app->http.lock);
    for (HttpJob *job = app->http.jobs; job; job = job->next) {
        if (job != wanted)
            continue;
        job->cancelled = 1;
        if (job->socket >= 0)
            shutdown(job->socket, SHUT_RDWR);
    }
    pthread_mutex_unlock(&app->http.lock);
}

static long ws_tls_read(WebSocketStream *stream, void *bytes, size_t length)
{
    SSL *tls = stream->tls;
    ERR_clear_error();
    int count = SSL_read(tls, bytes, length > (1u << 30) ? 1 << 30 : (int)length);
    if (count > 0)
        return count;
    int error = SSL_get_error(tls, count);
    if (error == SSL_ERROR_ZERO_RETURN)
        return 0;
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
        return WEBSOCKET_LINK_WOULD_BLOCK;
    if (error == SSL_ERROR_SYSCALL && errno == 0)
        return 0;  // a TCP close without close_notify: the Close handshake, not TLS, says whether it was clean
    return -1;
}

static long ws_tls_write(WebSocketStream *stream, const void *bytes, size_t length)
{
    SSL *tls = stream->tls;
    ERR_clear_error();
    int count = SSL_write(tls, bytes, length > (1u << 30) ? 1 << 30 : (int)length);
    if (count > 0)
        return count;
    int error = SSL_get_error(tls, count);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
        return WEBSOCKET_LINK_WOULD_BLOCK;
    return -1;
}

static size_t ws_tls_pending(WebSocketStream *stream)
{
    return (size_t)SSL_pending(stream->tls);
}

typedef struct WsStart {
    WebSocketLink *link;
    HttpJob *job;
    char host[256];
    char port[8];
    int secure;
} WsStart;

static void *ws_main(void *argument)
{
    WsStart *start = argument;
    WebSocketLink *link = start->link;
    HttpJob *job = start->job;
    App *app = job->app;
    Http *http = &app->http;
    Connection connection;
    memset(&connection, 0, sizeof connection);
    connection.socket = -1;
    char error[512] = "";
    if (connection_open(app, job, start->host, start->port, start->secure, &connection, error, sizeof error) != 0) {
        websocket_link_failed(link);
    } else {
        // From here the link's thread owns the descriptor; a cancel must not shut it down.
        set_job_socket(app, job, -1);
        if (connection.tls)
            SSL_set_mode(connection.tls, SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        pthread_mutex_lock(&link->lock);
        int cancelled = link->cancelled;
        pthread_mutex_unlock(&link->lock);
        if (cancelled) {
            websocket_link_failed(link);
        } else {
            WebSocketStream stream;
            memset(&stream, 0, sizeof stream);
            stream.socket = connection.socket;
            if (connection.tls) {
                stream.tls = connection.tls;
                stream.read = ws_tls_read;
                stream.write = ws_tls_write;
                stream.pending = ws_tls_pending;
            }
            websocket_link_run(link, &stream);
        }
    }
    if (app->trace && error[0])
        fprintf(stderr, "websocket %u error=%s\n", link->id, error);
    connection_close(&connection);
    websocket_link_finish(link);
    pthread_mutex_lock(&http->lock);
    for (HttpJob **at = &http->jobs; *at; at = &(*at)->next) {
        if (*at == job) {
            *at = job->next;
            break;
        }
    }
    http->running--;
    pthread_cond_broadcast(&http->finished);
    pthread_mutex_unlock(&http->lock);
    free_job(job);
    free(start);
    return NULL;
}

void http_ws_open(void *context, const PlatformWebSocket *socket)
{
    App *app = context;
    Http *http = &app->http;
    WebSocketLinkSink sink = {app, ws_post_open, ws_post_message, ws_post_closed, ws_post_error};
    WsStart *start = calloc(1, sizeof *start);
    HttpJob *job = calloc(1, sizeof *job);
    WebSocketLink *link = NULL;
    if (start && job) {
        link = websocket_link_create(&sink, socket->id, socket->url, socket->protocols, socket->headers, socket->headers_length, start->host,
                                     sizeof start->host, start->port, sizeof start->port, &start->secure);
    }
    if (!link) {
        free(start);
        free(job);
        ws_post_error(app, socket->id);
        ws_post_closed(app, socket->id, 1006, "", 0, 0);
        return;
    }
    job->app = app;
    job->socket = -1;
    job->timeout_ms = 30000;
    start->link = link;
    start->job = job;
    link->skin = job;
    link->cancel_connect = ws_cancel_connect;
    pthread_mutex_lock(&http->lock);
    job->next = http->jobs;
    http->jobs = job;
    http->running++;
    pthread_mutex_unlock(&http->lock);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 1u << 20);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    int started = pthread_create(&thread, &attributes, ws_main, start);
    pthread_attr_destroy(&attributes);
    if (started == 0)
        return;
    pthread_mutex_lock(&http->lock);
    for (HttpJob **at = &http->jobs; *at; at = &(*at)->next) {
        if (*at == job) {
            *at = job->next;
            break;
        }
    }
    http->running--;
    pthread_mutex_unlock(&http->lock);
    websocket_link_finish(link);
    free_job(job);
    free(start);
    ws_post_error(app, socket->id);
    ws_post_closed(app, socket->id, 1006, "", 0, 0);
}

void http_ws_send(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    (void)context;
    websocket_link_send(id, binary, bytes, length);
}

void http_ws_close(void *context, uint32_t id, int code, const char *reason, size_t reason_length)
{
    (void)context;
    websocket_link_close(id, code, reason, reason_length);
}

// ---- the Platform functions (core thread) ---------------------------------------------------------------

void http_fetch_start(void *context, const PlatformRequest *request)
{
    App *app = context;
    Http *http = &app->http;
    HttpJob *job = calloc(1, sizeof *job);
    if (job) {
        job->app = app;
        job->id = request->id;
        job->socket = -1;
        job->method = strdup(request->method ? request->method : "GET");
        job->url = strdup(request->url);
        job->headers = malloc(request->headers_length + 1);
        if (job->headers) {
            memcpy(job->headers, request->headers, request->headers_length);
            job->headers[request->headers_length] = 0;
        }
        job->headers_length = request->headers_length;
        job->maximum_body_bytes = request->maximum_body_bytes ? request->maximum_body_bytes : UINT32_MAX;
        job->timeout_ms = request->timeout_ms ? request->timeout_ms : 30000;
        job->stream = request->stream;
        if (request->body) {
            job->body = malloc(request->body_length ? request->body_length : 1);
            if (job->body)
                memcpy(job->body, request->body, request->body_length);
            job->body_length = request->body_length;
        }
    }
    if (!job || !job->method || !job->url || !job->headers || (request->body && !job->body)) {
        if (job)
            free_job(job);
        if (request->stream)
            browser_post_fetch_end(app->browser, request->id, "IOException: out of memory");
        else
            browser_post_fetch_complete(app->browser, request->id, 0, NULL, 0, NULL, 0, "IOException: out of memory");
        return;
    }
    pthread_mutex_lock(&http->lock);
    job->next = http->jobs;
    http->jobs = job;
    http->running++;
    pthread_mutex_unlock(&http->lock);
    // 1 MB of address space (committed as touched): glibc carves every thread's static TLS out
    // of its stack, and the core's is 332 KB (style.c's share table and match lists, css.c's
    // and selector.c's caches; readelf -l: TLS MemSiz 0x51160), so Win32's 256 KB fails here with
    // EINVAL. The thread itself moves bytes; OpenSSL's handshake is the deepest thing it runs.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 1u << 20);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    int started = pthread_create(&thread, &attributes, exchange_main, job);
    pthread_attr_destroy(&attributes);
    if (started == 0)
        return;
    pthread_mutex_lock(&http->lock);
    for (HttpJob **link = &http->jobs; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    http->running--;
    pthread_mutex_unlock(&http->lock);
    free_job(job);
    char error[96];
    snprintf(error, sizeof error, "IOException: no thread (%s)", strerror(started));
    if (request->stream)
        browser_post_fetch_end(app->browser, request->id, error);
    else
        browser_post_fetch_complete(app->browser, request->id, 0, NULL, 0, NULL, 0, error);
}

void http_fetch_cancel(void *context, uint32_t id)
{
    App *app = context;
    Http *http = &app->http;
    pthread_mutex_lock(&http->lock);
    for (HttpJob *job = http->jobs; job; job = job->next) {
        if (job->id != id)
            continue;
        job->cancelled = 1;
        // A read blocked on the socket returns now; a connect in progress sees the flag within
        // 100 ms; a wait for a host place wakes below.
        if (job->socket >= 0)
            shutdown(job->socket, SHUT_RDWR);
    }
    pthread_cond_broadcast(&host_slot_freed);
    pthread_mutex_unlock(&http->lock);
}

int http_start(App *app)
{
    Http *http = &app->http;
    pthread_mutex_init(&http->lock, NULL);
    pthread_cond_init(&http->finished, NULL);
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (!context)
        return -1;
    SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    // The system's trust store; SSL_CERT_FILE / SSL_CERT_DIR replace it when set.
    SSL_CTX_set_default_verify_paths(context);
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, NULL);
    // Servers that close without close_notify are common; the framing catches a cut answer.
    SSL_CTX_set_options(context, SSL_OP_IGNORE_UNEXPECTED_EOF);
    static const unsigned char protocols[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    SSL_CTX_set_alpn_protos(context, protocols, sizeof protocols);
    http->tls_context = context;
    return 0;
}

void http_stop(App *app)
{
    Http *http = &app->http;
    // WebSocket threads leave without posting (they own TLS objects the exchange code below never
    // sees); each is counted in http->running, so the wait below also covers their last steps.
    websocket_links_stop();
    pthread_mutex_lock(&http->lock);
    stopping = 1;
    for (HttpJob *job = http->jobs; job; job = job->next) {
        job->cancelled = 1;
        if (job->socket >= 0)
            shutdown(job->socket, SHUT_RDWR);
    }
    pthread_cond_broadcast(&host_slot_freed);
    // Each thread ends within one read of its socket closing; a DNS lookup cannot be cut short,
    // so the wait is bounded and a straggler finds `stopping` set and posts nothing.
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 3;
    while (http->running > 0) {
        if (pthread_cond_timedwait(&http->finished, &http->lock, &until) != 0)
            break;
    }
    HttpConnection pool[HTTP_POOL_LIMIT];
    uint32_t pool_count = http->pool_count;
    memcpy(pool, http->pool, sizeof pool);
    http->pool_count = 0;
    pthread_mutex_unlock(&http->lock);
    for (uint32_t index = 0; index < pool_count; index++) {
        if (pool[index].tls)
            SSL_free(pool[index].tls);
        close(pool[index].socket);
    }
    if (app->trace)
        fprintf(stderr, "http stop requests=%llu opened=%llu reused=%llu retries=%llu tls=%llu inflated=%llu\n",
                (unsigned long long)http->counters.requests, (unsigned long long)http->counters.connections_opened,
                (unsigned long long)http->counters.connections_reused, (unsigned long long)http->counters.retries,
                (unsigned long long)http->counters.tls_handshakes, (unsigned long long)http->counters.decompressed);
}
