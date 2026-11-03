// Time to first byte through the Linux skin's connection setup (#149): lookup, connect, TLS,
// one GET, the first answer byte. linux_http.c is included whole (LINUX_HTTP_C names which copy,
// so ttfb_ab.sh can build the base and the change against this same harness). Each sample runs
// on a fresh thread because the browser runs every exchange on one, and glibc keeps resolver
// state per thread: a warm main thread would hide exactly the cost being measured.
//   ttfb_bench <label> <round> <host>...   one line per host: "<label> <round> <host> <ms> <ok|error>"
// TTFB_PORT=8149 TTFB_PLAIN=1 TTFB_REPEAT=40: another port, plain HTTP, and the median of that many
// samples per host (in microseconds then, "<host> <us>"): the loopback fixture A/B, where one
// connection setup is well under a millisecond.
#include LINUX_HTTP_C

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
void platform_wake(App *app)
{
    (void)app;
}

static App app;

typedef struct Sample {
    const char *host;
    const char *port;
    int secure;
    int64_t elapsed_us;
    char error[300];
} Sample;

static void *sample_main(void *argument)
{
    Sample *sample = argument;
    HttpJob job;
    memset(&job, 0, sizeof job);
    job.app = &app;
    job.timeout_ms = 30000;
    job.socket = -1;
    Connection connection;
    memset(&connection, 0, sizeof connection);
    connection.socket = -1;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    if (connection_open(&app, &job, sample->host, sample->port, sample->secure, &connection, sample->error, sizeof sample->error) == 0) {
        char request[512];
        int length = snprintf(request, sizeof request, "GET / HTTP/1.1\r\nHost: %s\r\nUser-Agent: ttfb_bench\r\nConnection: close\r\n\r\n", sample->host);
        if (connection_send(&connection, request, (size_t)length) != 0 || connection_fill(&connection) <= 0)
            snprintf(sample->error, sizeof sample->error, "no answer byte");
    }
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &end);
    sample->elapsed_us = (int64_t)(end.tv_sec - start.tv_sec) * 1000000 + (end.tv_nsec - start.tv_nsec) / 1000;
    set_job_socket(&app, &job, -1);
    connection_close(&connection);
    return NULL;
}

static int compare_int64(const void *left, const void *right)
{
    int64_t a = *(const int64_t *)left;
    int64_t b = *(const int64_t *)right;
    return (a > b) - (a < b);
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 4 || http_start(&app) != 0)
        return 2;
    const char *port = getenv("TTFB_PORT") ? getenv("TTFB_PORT") : "443";
    int secure = getenv("TTFB_PLAIN") ? 0 : 1;
    int repeat = getenv("TTFB_REPEAT") ? atoi(getenv("TTFB_REPEAT")) : 0;
    for (int index = 3; index < argument_count; index++) {
        int count = repeat > 0 ? repeat : 1;
        int64_t elapsed[1000];
        if (count > 1000)
            count = 1000;
        int errors = 0;
        for (int sample_index = 0; sample_index < count; sample_index++) {
            Sample sample;
            memset(&sample, 0, sizeof sample);
            sample.host = arguments[index];
            sample.port = port;
            sample.secure = secure;
            pthread_t thread;
            pthread_create(&thread, NULL, sample_main, &sample);
            pthread_join(thread, NULL);
            elapsed[sample_index] = sample.elapsed_us;
            if (sample.error[0]) {
                errors++;
                fprintf(stderr, "%s: %s\n", sample.host, sample.error);
            }
        }
        qsort(elapsed, (size_t)count, sizeof elapsed[0], compare_int64);
        if (repeat > 0)
            printf("%s %s %s %lld %s\n", arguments[1], arguments[2], arguments[index], (long long)elapsed[count / 2], errors ? "error" : "ok");
        else
            printf("%s %s %s %lld %s\n", arguments[1], arguments[2], arguments[index], (long long)(elapsed[0] / 1000), errors ? "error" : "ok");
        fflush(stdout);
    }
    return 0;
}
