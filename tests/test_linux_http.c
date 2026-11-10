// The Linux skin's connection setup (src/linux/linux_http.c, included whole so connection_open can
// be driven directly): name lookup and connection racing as RFC 8305 (Happy Eyeballs v2) has them.
//
// The resolver is faked (getaddrinfo is renamed below) so a case decides which addresses each
// family answers with and how long each lookup takes; the sockets are real, on loopback. An
// address that "never answers" is a listener whose accept queue is full: Linux drops the SYN, so
// the connect neither succeeds nor fails, the same thing a network that blackholes IPv6 does.
//
// The stalling AF_UNSPEC lookup models what #149 measured on this VM: the first AF_UNSPEC
// getaddrinfo on a thread waits 5.1 s (glibc's parallel A+AAAA, one answer lost), while one lookup
// per family answers in ~65 ms. The cases scale those numbers down.
#include <netdb.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>

static int fake_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result);
static void fake_freeaddrinfo(struct addrinfo *addresses);
#define getaddrinfo fake_getaddrinfo
#define freeaddrinfo fake_freeaddrinfo
#include "linux_http.c"
#undef getaddrinfo
#undef freeaddrinfo

#include <dirent.h>

#include "check.h"

// The core is not linked: an exchange that posts into it is never run here.
int browser_post_fetch_complete(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length, const uint8_t *body,
                                size_t body_length, const char *error)
{
    (void)browser, (void)id, (void)status, (void)headers, (void)headers_length, (void)body, (void)body_length, (void)error;
    return 0;
}
int browser_post_fetch_head(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length)
{
    (void)browser, (void)id, (void)status, (void)headers, (void)headers_length;
    return 0;
}
int browser_post_fetch_body(Browser *browser, uint32_t id, const uint8_t *bytes, size_t length)
{
    (void)browser, (void)id, (void)bytes, (void)length;
    return 0;
}
int browser_post_fetch_end(Browser *browser, uint32_t id, const char *error)
{
    (void)browser, (void)id, (void)error;
    return 0;
}
int browser_post_ws_open(Browser *browser, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length)
{
    (void)browser, (void)id, (void)protocol, (void)protocol_length, (void)headers, (void)headers_length;
    return 0;
}
int browser_post_ws_message(Browser *browser, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    (void)browser, (void)id, (void)binary, (void)bytes, (void)length;
    return 0;
}
int browser_post_ws_error(Browser *browser, uint32_t id)
{
    (void)browser, (void)id;
    return 0;
}
int browser_post_ws_closed(Browser *browser, uint32_t id, int code, const char *reason, size_t reason_length, int clean)
{
    (void)browser, (void)id, (void)code, (void)reason, (void)reason_length, (void)clean;
    return 0;
}
void platform_wake(App *app)
{
    (void)app;
}

// ---- the fake resolver --------------------------------------------------------------------------------

#define FAKE_ADDRESS_LIMIT 8

typedef struct FakeResolver {
    struct sockaddr_storage addresses[FAKE_ADDRESS_LIMIT];  // in the order AF_UNSPEC answers
    socklen_t lengths[FAKE_ADDRESS_LIMIT];
    int count;
    int unspec_delay_ms;
    int inet6_delay_ms;
    int inet_delay_ms;
} FakeResolver;

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static FakeResolver fake;
static atomic_int fake_lookups_running;  // a lookup the code under test gave up on may still be asleep
static atomic_int fake_lookups_unspec;

static void sleep_ms(int milliseconds)
{
    struct timespec duration = {milliseconds / 1000, (long)(milliseconds % 1000) * 1000000};
    while (nanosleep(&duration, &duration) != 0 && errno == EINTR) {
    }
}

static int fake_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result)
{
    (void)node, (void)service;
    atomic_fetch_add(&fake_lookups_running, 1);
    pthread_mutex_lock(&fake_lock);
    FakeResolver answer = fake;
    pthread_mutex_unlock(&fake_lock);
    int family = hints ? hints->ai_family : AF_UNSPEC;
    if (family == AF_UNSPEC)
        atomic_fetch_add(&fake_lookups_unspec, 1);
    int delay = family == AF_INET6 ? answer.inet6_delay_ms : family == AF_INET ? answer.inet_delay_ms : answer.unspec_delay_ms;
    sleep_ms(delay);
    struct addrinfo *first = NULL;
    struct addrinfo **link = &first;
    for (int index = 0; index < answer.count; index++) {
        int address_family = answer.addresses[index].ss_family;
        if (family != AF_UNSPEC && family != address_family)
            continue;
        struct addrinfo *entry = calloc(1, sizeof *entry + sizeof(struct sockaddr_storage));
        entry->ai_family = address_family;
        entry->ai_socktype = SOCK_STREAM;
        entry->ai_protocol = IPPROTO_TCP;
        entry->ai_addr = (struct sockaddr *)(entry + 1);
        entry->ai_addrlen = answer.lengths[index];
        memcpy(entry->ai_addr, &answer.addresses[index], answer.lengths[index]);
        *link = entry;
        link = &entry->ai_next;
    }
    *result = first;
    atomic_fetch_sub(&fake_lookups_running, 1);
    return first ? 0 : EAI_NONAME;
}

static void fake_freeaddrinfo(struct addrinfo *addresses)
{
    while (addresses) {
        struct addrinfo *next = addresses->ai_next;
        free(addresses);
        addresses = next;
    }
}

static void fake_reset(int unspec_delay_ms, int inet6_delay_ms, int inet_delay_ms)
{
    pthread_mutex_lock(&fake_lock);
    memset(&fake, 0, sizeof fake);
    fake.unspec_delay_ms = unspec_delay_ms;
    fake.inet6_delay_ms = inet6_delay_ms;
    fake.inet_delay_ms = inet_delay_ms;
    pthread_mutex_unlock(&fake_lock);
}

static void fake_add(int family, int port)
{
    pthread_mutex_lock(&fake_lock);
    struct sockaddr_storage *address = &fake.addresses[fake.count];
    memset(address, 0, sizeof *address);
    if (family == AF_INET6) {
        struct sockaddr_in6 *inet6 = (struct sockaddr_in6 *)address;
        inet6->sin6_family = AF_INET6;
        inet6->sin6_port = htons((uint16_t)port);
        inet6->sin6_addr = in6addr_loopback;
        fake.lengths[fake.count] = sizeof *inet6;
    } else {
        struct sockaddr_in *inet = (struct sockaddr_in *)address;
        inet->sin_family = AF_INET;
        inet->sin_port = htons((uint16_t)port);
        inet->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        fake.lengths[fake.count] = sizeof *inet;
    }
    fake.count++;
    pthread_mutex_unlock(&fake_lock);
}

// ---- loopback endpoints -------------------------------------------------------------------------------

typedef struct Endpoint {
    int listener;
    int fillers[16];
    int filler_count;
    int port;
} Endpoint;

static int endpoint_listen(Endpoint *endpoint, int family, int backlog)
{
    memset(endpoint, 0, sizeof *endpoint);
    endpoint->listener = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (endpoint->listener < 0)
        return -1;
    struct sockaddr_storage address;
    memset(&address, 0, sizeof address);
    socklen_t length;
    if (family == AF_INET6) {
        struct sockaddr_in6 *inet6 = (struct sockaddr_in6 *)&address;
        inet6->sin6_family = AF_INET6;
        inet6->sin6_addr = in6addr_loopback;
        length = sizeof *inet6;
    } else {
        struct sockaddr_in *inet = (struct sockaddr_in *)&address;
        inet->sin_family = AF_INET;
        inet->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        length = sizeof *inet;
    }
    if (bind(endpoint->listener, (struct sockaddr *)&address, length) != 0 || listen(endpoint->listener, backlog) != 0) {
        close(endpoint->listener);
        endpoint->listener = -1;
        return -1;
    }
    getsockname(endpoint->listener, (struct sockaddr *)&address, &length);
    endpoint->port = ntohs(family == AF_INET6 ? ((struct sockaddr_in6 *)&address)->sin6_port : ((struct sockaddr_in *)&address)->sin_port);
    return 0;
}

// A listener that answers no new SYN: backlog 0, its accept queue filled with connections nobody
// accepts. 0 once a probe connect is seen to hang for 200 ms, -1 if the kernel would not oblige.
static int endpoint_blackhole(Endpoint *endpoint, int family)
{
    if (endpoint_listen(endpoint, family, 0) != 0)
        return -1;
    struct sockaddr_storage address;
    socklen_t length = sizeof address;
    getsockname(endpoint->listener, (struct sockaddr *)&address, &length);
    while (endpoint->filler_count < 16) {
        int probe = socket(family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        int started = connect(probe, (struct sockaddr *)&address, length);
        if (started != 0 && errno != EINPROGRESS) {
            close(probe);
            return -1;
        }
        struct pollfd waiting = {probe, POLLOUT, 0};
        int ready = started == 0 ? 1 : poll(&waiting, 1, 200);
        endpoint->fillers[endpoint->filler_count++] = probe;
        if (ready == 0)
            return 0;  // this one hangs: the queue is full, and the probe keeps it so
    }
    return -1;
}

static void endpoint_close(Endpoint *endpoint)
{
    for (int index = 0; index < endpoint->filler_count; index++)
        close(endpoint->fillers[index]);
    if (endpoint->listener >= 0)
        close(endpoint->listener);
    endpoint->listener = -1;
    endpoint->filler_count = 0;
}

// A port with nothing listening: connect is refused at once.
static int refused_port(void)
{
    Endpoint endpoint;
    if (endpoint_listen(&endpoint, AF_INET, 1) != 0)
        return -1;
    int port = endpoint.port;
    endpoint_close(&endpoint);
    return port;
}

static int peer_port(int socket_descriptor)
{
    struct sockaddr_storage address;
    socklen_t length = sizeof address;
    if (getpeername(socket_descriptor, (struct sockaddr *)&address, &length) != 0)
        return -1;
    return ntohs(address.ss_family == AF_INET6 ? ((struct sockaddr_in6 *)&address)->sin6_port : ((struct sockaddr_in *)&address)->sin_port);
}

static int open_descriptor_count(void)
{
    DIR *directory = opendir("/proc/self/fd");
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL)
        count++;
    closedir(directory);
    return count;
}

// ---- driving connection_open --------------------------------------------------------------------------

static App app;

typedef struct Attempt {
    int result;
    int64_t elapsed_ms;
    int peer_port;
    char error[300];
} Attempt;

static Attempt attempt_open(HttpJob *job)
{
    Attempt attempt;
    memset(&attempt, 0, sizeof attempt);
    Connection connection;
    memset(&connection, 0, sizeof connection);
    connection.socket = -1;
    int64_t start = now_ms();
    attempt.result = connection_open(&app, job, "racer.test", "80", 0, &connection, attempt.error, sizeof attempt.error);
    attempt.elapsed_ms = now_ms() - start;
    attempt.peer_port = attempt.result == 0 ? peer_port(connection.socket) : -1;
    set_job_socket(&app, job, -1);
    connection_close(&connection);
    return attempt;
}

static HttpJob job_with_timeout(uint32_t timeout_ms)
{
    HttpJob job;
    memset(&job, 0, sizeof job);
    job.app = &app;
    job.timeout_ms = timeout_ms;
    job.socket = -1;
    return job;
}

static void report(const char *name, int condition, const Attempt *attempt, const char *expected)
{
    char detail[600];
    snprintf(detail, sizeof detail, "%s; got result %d after %lld ms, peer port %d, error \"%s\"", expected, attempt->result,
             (long long)attempt->elapsed_ms, attempt->peer_port, attempt->error);
    printf("  (%s: %lld ms)\n", name, (long long)attempt->elapsed_ms);
    check(condition, name, detail);
}

// The first address never answers, the second does: the second is tried after the Connection
// Attempt Delay (250 ms), not after the first one's whole timeout.
static void test_blackholed_first_address_loses_to_the_second(void)
{
    Endpoint hole;
    Endpoint good;
    if (endpoint_blackhole(&hole, AF_INET) != 0 || endpoint_listen(&good, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP blackholed_first_address_loses_to_the_second: could not fill a loopback accept queue\n");
        return;
    }
    fake_reset(0, 0, 0);
    fake_add(AF_INET, hole.port);
    fake_add(AF_INET, good.port);
    int descriptors_before = open_descriptor_count();
    HttpJob job = job_with_timeout(3000);
    Attempt attempt = attempt_open(&job);
    int descriptors_after = open_descriptor_count();
    report("blackholed_first_address_loses_to_the_second", attempt.result == 0 && attempt.peer_port == good.port && attempt.elapsed_ms < 500,
           &attempt, "connected to the second address in under 500 ms");
    char detail[100];
    snprintf(detail, sizeof detail, "%d descriptors before, %d after", descriptors_before, descriptors_after);
    check(descriptors_after == descriptors_before, "race_losers_are_closed", detail);
    endpoint_close(&hole);
    endpoint_close(&good);
}

// AAAA answers with two addresses that blackhole, A with one that works: families interleave
// (v6, v4, v6), so the v4 address is the second attempt, not the third.
static void test_families_interleave(void)
{
    Endpoint hole6;
    Endpoint hole6_second;
    Endpoint good4;
    if (endpoint_blackhole(&hole6, AF_INET6) != 0 || endpoint_blackhole(&hole6_second, AF_INET6) != 0 || endpoint_listen(&good4, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP families_interleave: no ::1 here, or its accept queue would not fill\n");
        return;
    }
    fake_reset(0, 0, 0);
    fake_add(AF_INET6, hole6.port);
    fake_add(AF_INET6, hole6_second.port);
    fake_add(AF_INET, good4.port);
    HttpJob job = job_with_timeout(2000);
    Attempt attempt = attempt_open(&job);
    report("families_interleave", attempt.result == 0 && attempt.peer_port == good4.port && attempt.elapsed_ms < 500, &attempt,
           "connected to the IPv4 address as the second attempt, under 500 ms");
    endpoint_close(&hole6);
    endpoint_close(&hole6_second);
    endpoint_close(&good4);
}

// A refused attempt starts the next one at once, without waiting out the 250 ms.
static void test_refused_address_moves_on_at_once(void)
{
    Endpoint good;
    int refused = refused_port();
    if (refused < 0 || endpoint_listen(&good, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP refused_address_moves_on_at_once: no loopback listener\n");
        return;
    }
    fake_reset(0, 0, 0);
    fake_add(AF_INET, refused);
    fake_add(AF_INET, good.port);
    HttpJob job = job_with_timeout(3000);
    Attempt attempt = attempt_open(&job);
    report("refused_address_moves_on_at_once", attempt.result == 0 && attempt.peer_port == good.port && attempt.elapsed_ms < 150, &attempt,
           "connected to the second address in under 150 ms");
    endpoint_close(&good);
}

// Every address blackholes: one deadline (the request's timeout) for the whole race, not one per
// address.
static void test_all_blackholed_time_out_once(void)
{
    Endpoint hole;
    Endpoint hole_second;
    if (endpoint_blackhole(&hole, AF_INET) != 0 || endpoint_blackhole(&hole_second, AF_INET) != 0) {
        skipped_count++;
        printf("SKIP all_blackholed_time_out_once: could not fill a loopback accept queue\n");
        return;
    }
    fake_reset(0, 0, 0);
    fake_add(AF_INET, hole.port);
    fake_add(AF_INET, hole_second.port);
    HttpJob job = job_with_timeout(800);
    Attempt attempt = attempt_open(&job);
    report("all_blackholed_time_out_once",
           attempt.result != 0 && strncmp(attempt.error, "SocketTimeoutException", 22) == 0 && attempt.elapsed_ms >= 750 && attempt.elapsed_ms < 1300,
           &attempt, "SocketTimeoutException after the one 800 ms deadline");
    endpoint_close(&hole);
    endpoint_close(&hole_second);
}

// The resolver stalls on AF_UNSPEC (this VM: 5.1 s on a fresh thread) but answers one family at a
// time quickly: the lookups are made per family.
static void test_lookups_are_made_per_family(void)
{
    Endpoint good;
    if (endpoint_listen(&good, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP lookups_are_made_per_family: no loopback listener\n");
        return;
    }
    fake_reset(1500, 20, 20);
    fake_add(AF_INET, good.port);
    atomic_store(&fake_lookups_unspec, 0);
    HttpJob job = job_with_timeout(5000);
    Attempt attempt = attempt_open(&job);
    int unspec_lookups = atomic_load(&fake_lookups_unspec);
    report("lookups_are_made_per_family", attempt.result == 0 && attempt.peer_port == good.port && attempt.elapsed_ms < 400 && unspec_lookups == 0,
           &attempt, "connected in under 400 ms, no AF_UNSPEC lookup made");
    endpoint_close(&good);
}

// A answers first: AAAA gets the 50 ms Resolution Delay, and an AAAA answer inside it is tried
// first. An AAAA answer later than that does not hold the connect up.
static void test_resolution_delay(void)
{
    Endpoint good6;
    Endpoint good4;
    if (endpoint_listen(&good6, AF_INET6, 16) != 0 || endpoint_listen(&good4, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP resolution_delay_*: no ::1 here\n");
        return;
    }
    fake_reset(0, 10, 0);
    fake_add(AF_INET6, good6.port);
    fake_add(AF_INET, good4.port);
    HttpJob job = job_with_timeout(3000);
    Attempt attempt = attempt_open(&job);
    report("resolution_delay_prefers_a_prompt_aaaa", attempt.result == 0 && attempt.peer_port == good6.port, &attempt,
           "connected over IPv6 (AAAA came 10 ms after A, inside the 50 ms Resolution Delay)");
    fake_reset(0, 600, 0);
    fake_add(AF_INET6, good6.port);
    fake_add(AF_INET, good4.port);
    attempt = attempt_open(&job);
    report("resolution_delay_does_not_wait_for_a_slow_aaaa", attempt.result == 0 && attempt.peer_port == good4.port && attempt.elapsed_ms < 300,
           &attempt, "connected over IPv4 in under 300 ms (AAAA takes 600 ms)");
    endpoint_close(&good6);
    endpoint_close(&good4);
}

// Neither family has an address: UnknownHostException, as before. One family failing is not an
// error when the other answers.
static void test_lookup_failures(void)
{
    fake_reset(0, 0, 0);
    HttpJob job = job_with_timeout(3000);
    Attempt attempt = attempt_open(&job);
    report("no_address_is_unknown_host", attempt.result != 0 && strncmp(attempt.error, "UnknownHostException", 20) == 0, &attempt,
           "UnknownHostException");
    Endpoint good;
    if (endpoint_listen(&good, AF_INET, 16) != 0) {
        skipped_count++;
        printf("SKIP ipv4_only_host_connects: no loopback listener\n");
        return;
    }
    fake_add(AF_INET, good.port);
    attempt = attempt_open(&job);
    report("ipv4_only_host_connects", attempt.result == 0 && attempt.peer_port == good.port, &attempt, "connected over IPv4");
    endpoint_close(&good);
}

static void *cancel_later(void *argument)
{
    HttpJob *job = argument;
    sleep_ms(200);
    pthread_mutex_lock(&app.http.lock);
    job->cancelled = 1;
    pthread_mutex_unlock(&app.http.lock);
    return NULL;
}

// A cancel is seen while the lookups are still out, and while attempts are still connecting.
static void test_cancel(void)
{
    fake_reset(2000, 2000, 2000);
    fake_add(AF_INET, 9);
    HttpJob job = job_with_timeout(5000);
    pthread_t canceller;
    pthread_create(&canceller, NULL, cancel_later, &job);
    Attempt attempt = attempt_open(&job);
    pthread_join(canceller, NULL);
    report("cancel_during_lookup", attempt.result != 0 && strcmp(attempt.error, CANCELLED) == 0 && attempt.elapsed_ms < 500, &attempt,
           "Canceled in under 500 ms");
    Endpoint hole;
    if (endpoint_blackhole(&hole, AF_INET) != 0) {
        skipped_count++;
        printf("SKIP cancel_while_connecting: could not fill a loopback accept queue\n");
        return;
    }
    fake_reset(0, 0, 0);
    fake_add(AF_INET, hole.port);
    job = job_with_timeout(5000);
    pthread_create(&canceller, NULL, cancel_later, &job);
    attempt = attempt_open(&job);
    pthread_join(canceller, NULL);
    report("cancel_while_connecting", attempt.result != 0 && strcmp(attempt.error, CANCELLED) == 0 && attempt.elapsed_ms < 500, &attempt,
           "Canceled in under 500 ms");
    endpoint_close(&hole);
}

int main(void)
{
    pthread_mutex_init(&app.http.lock, NULL);
    test_blackholed_first_address_loses_to_the_second();
    test_families_interleave();
    test_refused_address_moves_on_at_once();
    test_all_blackholed_time_out_once();
    test_lookups_are_made_per_family();
    test_resolution_delay();
    test_lookup_failures();
    test_cancel();
    // Lookups the code gave up on (cancelled, or beaten) finish on their own; wait for them so a
    // leak check at exit sees their memory freed.
    for (int waited = 0; atomic_load(&fake_lookups_running) > 0 && waited < 50; waited++)
        sleep_ms(100);
    sleep_ms(100);  // and for the thread that ran it to free its Lookup after getaddrinfo returned
    return check_summary("linux_http");
}
