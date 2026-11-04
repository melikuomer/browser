// The error log: one process-lifetime ring of the last 256 errors (uncaught JS errors,
// console.error, missing web APIs, network and HTTP failures, parse limits, crashes), kept
// in memory and written out only when the user exports it or the process crashes.
//
// Cost model, measured (PROGRESS.md "Milestone 5.2"): the ring is a static array, so no call
// ever allocates; a call is a mutex, two clock reads and three bounded memcpys. Nothing
// touches the disk during normal use.
//
// Threads: any thread may add (the JS thread, the shell's network threads through JNI). The
// crash handler and the exporter read without the lock (the handler may interrupt a writer
// holding it): every slot's sequence number is zeroed first and written last, and a reader
// copies a slot and re-checks the sequence after (a seqlock), so a slot written meanwhile is
// skipped, never shown torn.
//
// Build with -DBROWSER_ERROR_LOG_OFF and every function below is an empty inline: the A/B
// that shows what logging costs.
#ifndef BROWSER_ERROR_LOG_H
#define BROWSER_ERROR_LOG_H

#include <stddef.h>
#include <stdint.h>

typedef enum ErrorKind {
    ERROR_JS_UNCAUGHT = 1,
    ERROR_JS_CONSOLE_ERROR,
    ERROR_MISSING_WEB_API,
    ERROR_NETWORK,
    ERROR_HTTP_STATUS,
    ERROR_PARSE_LIMIT,
    ERROR_NATIVE_CRASH,
    ERROR_JAVA_CRASH,
    ERROR_CONFIG,  // config.txt refused at start (#86): kept as config.bad
    ERROR_JS_HEAP,  // a page load's first JS out-of-memory, with what its heap held (#161)
    ERROR_KIND_COUNT,
} ErrorKind;

#define ERROR_LOG_SLOTS 256
#define ERROR_LOG_SLOT_BYTES 1024
// Field caps inside a slot (bytes, UTF-8, cut at a character boundary).
#define ERROR_LOG_URL_BYTES 192
#define ERROR_LOG_SOURCE_BYTES 96
#define ERROR_LOG_MESSAGE_BYTES 688

#ifndef BROWSER_ERROR_LOG_OFF

// Adds one entry. Strings need not be NUL-terminated; NULL means empty. Never allocates.
void error_log_add(ErrorKind kind, uint32_t tab, const char *url, size_t url_length, const char *message, size_t message_length,
                   const char *source, size_t source_length);
// The same with the time it happened (wall and CLOCK_MONOTONIC ms), for an entry written later
// than its event: a console.error is formatted only when someone looks (#162), so its line can
// sit after newer ones in the ring while its time says when the page logged it.
void error_log_add_at(ErrorKind kind, int64_t wall_ms, int64_t monotonic_ms, uint32_t tab, const char *url, size_t url_length,
                      const char *message, size_t message_length, const char *source, size_t source_length);
// The clocks error_log_add reads, for error_log_add_at's callers.
void error_log_now(int64_t *wall_ms, int64_t *monotonic_ms);
// The ring as text, oldest first, one entry per line:
//   <wall ISO-8601 UTC> +<monotonic ms> tab <n> <kind> <url> <source> | <message>
// (tabs and newlines inside fields become spaces). Writes at most capacity - 1 bytes and a
// NUL; returns the full length it needed.
size_t error_log_format(char *output, size_t capacity);
// Entries currently held (<= ERROR_LOG_SLOTS) and the total ever added.
uint32_t error_log_count(void);
uint64_t error_log_total(void);
// Empties the ring (tests).
void error_log_clear(void);
const char *error_kind_name(ErrorKind kind);

// Crash files go to directory/crash-<unix seconds>-<signal>.log. Installs handlers for
// SIGSEGV, SIGABRT, SIGBUS and SIGFPE (on an alternate stack, so a stack overflow can
// still be reported). Returns 0, or -1 when the path is too long.
int error_log_install_crash_handler(const char *directory);
// Writes the ring now (the Java uncaught-exception handler): what the signal handler does,
// with reason as the first line. Async-signal-safe. Returns 0 when the file was written.
int error_log_write_crash_file(const char *reason, size_t reason_length);

#else

static inline void error_log_add(ErrorKind kind, uint32_t tab, const char *url, size_t url_length, const char *message,
                                 size_t message_length, const char *source, size_t source_length)
{
    (void)kind;
    (void)tab;
    (void)url;
    (void)url_length;
    (void)message;
    (void)message_length;
    (void)source;
    (void)source_length;
}
static inline void error_log_add_at(ErrorKind kind, int64_t wall_ms, int64_t monotonic_ms, uint32_t tab, const char *url, size_t url_length,
                                    const char *message, size_t message_length, const char *source, size_t source_length)
{
    (void)kind;
    (void)wall_ms;
    (void)monotonic_ms;
    (void)tab;
    (void)url;
    (void)url_length;
    (void)message;
    (void)message_length;
    (void)source;
    (void)source_length;
}
static inline void error_log_now(int64_t *wall_ms, int64_t *monotonic_ms)
{
    *wall_ms = 0;
    *monotonic_ms = 0;
}
static inline size_t error_log_format(char *output, size_t capacity)
{
    if (capacity)
        output[0] = 0;
    return 0;
}
static inline uint32_t error_log_count(void)
{
    return 0;
}
static inline uint64_t error_log_total(void)
{
    return 0;
}
static inline void error_log_clear(void)
{
}
static inline const char *error_kind_name(ErrorKind kind)
{
    (void)kind;
    return "";
}
static inline int error_log_install_crash_handler(const char *directory)
{
    (void)directory;
    return 0;
}
static inline int error_log_write_crash_file(const char *reason, size_t reason_length)
{
    (void)reason;
    (void)reason_length;
    return -1;
}

#endif

#endif
