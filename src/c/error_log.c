// The error log ring and its crash path. See error_log.h for the model.
#include "error_log.h"

#ifndef BROWSER_ERROR_LOG_OFF

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "os.h"

// One slot. sequence is 0 while empty or being written; the writer stores it last.
typedef struct ErrorSlot {
    uint64_t sequence;
    int64_t wall_ms;
    int64_t monotonic_ms;
    uint32_t tab;
    uint8_t kind;
    uint8_t url_length;
    uint8_t source_length;
    uint8_t padding;
    uint16_t message_length;
    char url[ERROR_LOG_URL_BYTES];
    char source[ERROR_LOG_SOURCE_BYTES];
    char message[ERROR_LOG_MESSAGE_BYTES];
} ErrorSlot;

_Static_assert(sizeof(ErrorSlot) <= ERROR_LOG_SLOT_BYTES, "a slot must fit its budget");

// Process lifetime, static: 256 KB of zeroed memory the kernel only backs once written.
static ErrorSlot slots[ERROR_LOG_SLOTS];
static uint64_t next_sequence = 1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static const char *const kind_names[ERROR_KIND_COUNT] = {
    "unknown", "js-uncaught", "js-console-error", "missing-web-api", "network", "http-status", "parse-limit", "native-crash", "java-crash", "config", "js-heap",
};

const char *error_kind_name(ErrorKind kind)
{
    return (unsigned)kind < ERROR_KIND_COUNT ? kind_names[kind] : "unknown";
}

// At most maximum bytes of text, cut back to a UTF-8 character boundary.
static size_t clamp_utf8(const char *text, size_t length, size_t maximum)
{
    if (!text)
        return 0;
    if (length <= maximum)
        return length;
    size_t cut = maximum;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
        cut--;
    return cut;
}

static int64_t clock_ms(clockid_t clock)
{
    struct timespec now;
    clock_gettime(clock, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void error_log_now(int64_t *wall_ms, int64_t *monotonic_ms)
{
    *wall_ms = clock_ms(CLOCK_REALTIME);
    *monotonic_ms = clock_ms(CLOCK_MONOTONIC);
}

void error_log_add(ErrorKind kind, uint32_t tab, const char *url, size_t url_length, const char *message, size_t message_length,
                   const char *source, size_t source_length)
{
    error_log_add_at(kind, clock_ms(CLOCK_REALTIME), clock_ms(CLOCK_MONOTONIC), tab, url, url_length, message, message_length, source,
                     source_length);
}

void error_log_add_at(ErrorKind kind, int64_t wall, int64_t monotonic, uint32_t tab, const char *url, size_t url_length,
                      const char *message, size_t message_length, const char *source, size_t source_length)
{
    url_length = clamp_utf8(url, url_length, ERROR_LOG_URL_BYTES);
    // A source ("<script url>:line:column") keeps its end: the position is what a long
    // script URL would otherwise push out. The cut start is marked with "...".
    char source_tail[ERROR_LOG_SOURCE_BYTES];
    if (source && source_length > ERROR_LOG_SOURCE_BYTES) {
        size_t keep = ERROR_LOG_SOURCE_BYTES - 3;
        size_t start = source_length - keep;
        while (start < source_length && ((unsigned char)source[start] & 0xC0) == 0x80)
            start++;
        memcpy(source_tail, "...", 3);
        memcpy(source_tail + 3, source + start, source_length - start);
        source_length = 3 + (source_length - start);
        source = source_tail;
    }
    source_length = clamp_utf8(source, source_length, ERROR_LOG_SOURCE_BYTES);
    message_length = clamp_utf8(message, message_length, ERROR_LOG_MESSAGE_BYTES);
    pthread_mutex_lock(&lock);
    uint64_t sequence = next_sequence++;
    ErrorSlot *slot = &slots[sequence % ERROR_LOG_SLOTS];
    __atomic_store_n(&slot->sequence, 0, __ATOMIC_RELEASE);
    slot->wall_ms = wall;
    slot->monotonic_ms = monotonic;
    slot->tab = tab;
    slot->kind = (uint8_t)kind;
    slot->url_length = (uint8_t)url_length;
    slot->source_length = (uint8_t)source_length;
    slot->message_length = (uint16_t)message_length;
    if (url_length)
        memcpy(slot->url, url, url_length);
    if (source_length)
        memcpy(slot->source, source, source_length);
    if (message_length)
        memcpy(slot->message, message, message_length);
    __atomic_store_n(&slot->sequence, sequence, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&lock);
}

uint32_t error_log_count(void)
{
    uint32_t count = 0;
    for (uint32_t index = 0; index < ERROR_LOG_SLOTS; index++)
        count += __atomic_load_n(&slots[index].sequence, __ATOMIC_ACQUIRE) != 0;
    return count;
}

uint64_t error_log_total(void)
{
    pthread_mutex_lock(&lock);
    uint64_t total = next_sequence - 1;
    pthread_mutex_unlock(&lock);
    return total;
}

void error_log_clear(void)
{
    pthread_mutex_lock(&lock);
    memset(slots, 0, sizeof slots);
    next_sequence = 1;
    pthread_mutex_unlock(&lock);
}

// ---- formatting (async-signal-safe: no locale, no malloc, no stdio) ----------------------

typedef struct Writer {
    char *output;
    size_t capacity;
    size_t length;  // what was needed, may exceed capacity
} Writer;

static void put(Writer *writer, const char *bytes, size_t count)
{
    for (size_t index = 0; index < count; index++) {
        if (writer->length + 1 < writer->capacity)
            writer->output[writer->length] = bytes[index];
        writer->length++;
    }
}

// A field with tabs, newlines and other control characters as spaces (one entry, one line).
static void put_field(Writer *writer, const char *bytes, size_t count)
{
    for (size_t index = 0; index < count; index++) {
        char character = (unsigned char)bytes[index] < 0x20 ? ' ' : bytes[index];
        put(writer, &character, 1);
    }
}

static void put_number(Writer *writer, uint64_t value, int minimum_digits)
{
    char digits[24];
    int count = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count < minimum_digits)
        digits[count++] = '0';
    while (count > 0)
        put(writer, &digits[--count], 1);
}

// Civil date from days since 1970-01-01 (Howard Hinnant's algorithm): no gmtime_r, which is
// not on the async-signal-safe list.
static void put_iso_time(Writer *writer, int64_t milliseconds)
{
    int64_t seconds = milliseconds / 1000;
    int64_t days = seconds / 86400;
    int64_t remainder = seconds % 86400;
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t day_of_era = days - era * 146097;
    int64_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    int64_t year = year_of_era + era * 400;
    int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    int64_t month_index = (5 * day_of_year + 2) / 153;
    int64_t day = day_of_year - (153 * month_index + 2) / 5 + 1;
    int64_t month = month_index < 10 ? month_index + 3 : month_index - 9;
    if (month <= 2)
        year++;
    put_number(writer, (uint64_t)year, 4);
    put(writer, "-", 1);
    put_number(writer, (uint64_t)month, 2);
    put(writer, "-", 1);
    put_number(writer, (uint64_t)day, 2);
    put(writer, "T", 1);
    put_number(writer, (uint64_t)(remainder / 3600), 2);
    put(writer, ":", 1);
    put_number(writer, (uint64_t)(remainder / 60 % 60), 2);
    put(writer, ":", 1);
    put_number(writer, (uint64_t)(remainder % 60), 2);
    put(writer, ".", 1);
    put_number(writer, (uint64_t)(milliseconds % 1000), 3);
    put(writer, "Z", 1);
}

static size_t format_into(Writer *writer)
{
    // Oldest first: the slots in sequence order. Find the smallest live sequence, then walk.
    uint64_t smallest = UINT64_MAX;
    for (uint32_t index = 0; index < ERROR_LOG_SLOTS; index++) {
        uint64_t sequence = __atomic_load_n(&slots[index].sequence, __ATOMIC_ACQUIRE);
        if (sequence && sequence < smallest)
            smallest = sequence;
    }
    if (smallest != UINT64_MAX) {
        for (uint64_t sequence = smallest; sequence < smallest + ERROR_LOG_SLOTS; sequence++) {
            const ErrorSlot *shared = &slots[sequence % ERROR_LOG_SLOTS];
            if (__atomic_load_n(&shared->sequence, __ATOMIC_ACQUIRE) != sequence)
                continue;  // empty, being written, or already overwritten by a newer one
            // Seqlock read: a writer lapping the ring may rewrite this slot while it is being
            // read, so copy it, then check the sequence again; a changed one means the copy
            // may be torn, and the entry is skipped (it was overwritten anyway). Found by
            // tests/test_error_log.c concurrent_no_torn_entries_seen.
            ErrorSlot copy;
            memcpy(&copy, (const void *)shared, sizeof copy);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&shared->sequence, __ATOMIC_ACQUIRE) != sequence)
                continue;
            const ErrorSlot *slot = &copy;
            put_iso_time(writer, slot->wall_ms);
            put(writer, " +", 2);
            put_number(writer, (uint64_t)slot->monotonic_ms, 1);
            put(writer, " tab ", 5);
            put_number(writer, slot->tab, 1);
            put(writer, " ", 1);
            const char *kind = error_kind_name((ErrorKind)slot->kind);
            put(writer, kind, strlen(kind));
            put(writer, " ", 1);
            put_field(writer, slot->url_length ? slot->url : "-", slot->url_length ? slot->url_length : 1);
            put(writer, " ", 1);
            put_field(writer, slot->source_length ? slot->source : "-", slot->source_length ? slot->source_length : 1);
            put(writer, " | ", 3);
            put_field(writer, slot->message, slot->message_length);
            put(writer, "\n", 1);
        }
    }
    if (writer->capacity)
        writer->output[writer->length < writer->capacity ? writer->length : writer->capacity - 1] = 0;
    return writer->length;
}

size_t error_log_format(char *output, size_t capacity)
{
    Writer writer = {output, capacity, 0};
    return format_into(&writer);
}

// ---- crash path --------------------------------------------------------------------------

static char crash_directory[512];
static size_t crash_directory_length;
#ifndef _WIN32
static struct sigaction previous_actions[32];
static const int crash_signals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGFPE};
#endif
// The formatted ring for the crash file. Static: the handler may not allocate, and 256
// entries of at most ~1.1 KB of text each fit.
static char crash_text[ERROR_LOG_SLOTS * (ERROR_LOG_SLOT_BYTES + 128)];
#ifndef _WIN32
static char alternate_stack[64 * 1024];
#endif

static void write_all(int file, const char *bytes, size_t length)
{
    while (length > 0) {
        ssize_t written = write(file, bytes, length);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        bytes += written;
        length -= (size_t)written;
    }
}

static int write_crash(const char *reason, size_t reason_length, int signal_number)
{
    if (crash_directory_length == 0)
        return -1;
    char path[600];
    Writer name = {path, sizeof path, 0};
    put(&name, crash_directory, crash_directory_length);
    put(&name, "/crash-", 7);
    put_number(&name, (uint64_t)(clock_ms(CLOCK_REALTIME) / 1000), 1);
    put(&name, "-", 1);
    put_number(&name, (uint64_t)signal_number, 1);
    put(&name, ".log", 4);
    if (name.length >= sizeof path)
        return -1;
    path[name.length] = 0;
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC | OS_OPEN_FLAGS, 0600);
    if (file < 0)
        return -1;
    write_all(file, reason, reason_length);
    write_all(file, "\n", 1);
    Writer writer = {crash_text, sizeof crash_text, 0};
    size_t length = format_into(&writer);
    write_all(file, crash_text, length < sizeof crash_text ? length : sizeof crash_text - 1);
    close(file);
    return 0;
}

int error_log_write_crash_file(const char *reason, size_t reason_length)
{
    return write_crash(reason, reason_length, 0);
}

#ifndef _WIN32
static void on_crash_signal(int signal_number, siginfo_t *information, void *context)
{
    (void)information;
    (void)context;
    char reason[64];
    Writer writer = {reason, sizeof reason, 0};
    put(&writer, "native crash: signal ", 21);
    put_number(&writer, (uint64_t)signal_number, 1);
    write_crash(reason, writer.length < sizeof reason ? writer.length : sizeof reason - 1, signal_number);
    // Put back whoever handled it before us (Android's crash reporter) and let it happen
    // again with that handler: the platform's tombstone is still made.
    if (signal_number > 0 && signal_number < 32)
        sigaction(signal_number, &previous_actions[signal_number], NULL);
    raise(signal_number);
}
#endif

int error_log_install_crash_handler(const char *directory)
{
    size_t length = strlen(directory);
    if (length >= sizeof crash_directory - 1)
        return -1;
    memcpy(crash_directory, directory, length + 1);
    crash_directory_length = length;
#ifdef _WIN32
    // Windows has no signals for these: the skin's unhandled-exception filter calls
    // error_log_write_crash_file (win32_main.c), with the directory recorded here.
    return 0;
#else
    stack_t stack;
    memset(&stack, 0, sizeof stack);
    stack.ss_sp = alternate_stack;
    stack.ss_size = sizeof alternate_stack;
    sigaltstack(&stack, NULL);
    for (size_t index = 0; index < sizeof crash_signals / sizeof crash_signals[0]; index++) {
        struct sigaction action;
        memset(&action, 0, sizeof action);
        action.sa_sigaction = on_crash_signal;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        sigaction(crash_signals[index], &action, &previous_actions[crash_signals[index]]);
    }
    return 0;
#endif
}

#endif
