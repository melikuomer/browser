// Dedicated workers (#83). NOTES.md "#83" has the design; the short of it:
//
//   JsWorker       the page's handle, in the owning page's arena (the top page or the frame that
//                  said `new Worker`): an id, a realm id for network routes, the mailbox. Core
//                  thread only.
//   WorkerMailbox  malloc'd and shared: one lock, one condvar, a record queue each way and the
//                  terminating flag. Two references, the handle's and the thread's; the last one
//                  to let go frees it.
//   WorkerThread   malloc'd, owned by its thread: the worker's arena and, in it, the QuickJS
//                  runtime and context, timers and everything script made. It ends in one
//                  arena_destroy, as a page does.
//
// Nothing crosses between the two sides but records of bytes (messages are structured-serialized
// by js_web.c), so a page never touches a worker's heap and a worker never touches a page. The
// page side runs when the core calls js_tab_poll_workers, which it does when the process's wake
// callback says a worker posted. A navigation never waits for a worker: the handle sets
// `terminating` and lets go; the thread notices (its interrupt handler stops any running script,
// every wait wakes on the condvar) and ends on its own. js_process_destroy waits for the last one,
// since the threads read the process's prelude bytecode.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error_log.h"
#include "js_page.h"
#include "os.h"

// A thread and a JS heap each; a phone has 2-8 cores and a few GB. The 17th Worker object is
// made, fires error, and the console says why.
#define WORKER_LIMIT_PER_TAB 16
// Nested workers (a worker's own `new Worker`) are bounded by the threads already running in the
// process; a chain or a tree of them stops here.
#define WORKER_LIMIT_NESTED_TOTAL 64
// QuickJS recurses on the C stack: the thread gets 4 MB and QuickJS stops at 3 MB, so a deep
// recursion is a RangeError, not a crash.
#define WORKER_STACK_BYTES ((size_t)4 << 20)
#define WORKER_JS_STACK_BYTES ((size_t)3 << 20)
#define WORKER_JS_MEMORY_LIMIT ((size_t)64 << 20)
#define WORKER_TIMER_LIMIT 10000
#define WORKER_INTERVAL_MINIMUM_MS 4
#define WORKER_PENDING_JOB_LIMIT 100000

// Records to the worker.
enum {
    TO_WORKER_MESSAGE = 1,  // serialized value
    TO_WORKER_ANSWER,       // AnswerRecord + url, headers, body, error
};

// Records to the page.
enum {
    TO_PAGE_MESSAGE = 1,    // serialized value
    TO_PAGE_ERROR,          // ErrorRecord + message, filename: an uncaught exception the worker did not handle
    TO_PAGE_LOAD_FAILED,    // reason text: the script could not be fetched or is not JavaScript
    TO_PAGE_CONSOLE,        // ConsoleRecord + one line of text
    TO_PAGE_REQUEST,        // RequestRecord + method, url, headers, body
    TO_PAGE_CANCEL,         // uint32_t id: stop a streamed request
    TO_PAGE_ENDED,          // the thread is gone (close(), a failed load, or after terminate)
};

typedef struct RecordHeader {
    uint32_t kind;
    uint32_t length;
} RecordHeader;

typedef struct RecordQueue {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
} RecordQueue;

typedef struct AnswerRecord {
    uint32_t id;
    int32_t status;
    uint32_t last;        // 0: a piece of a streamed answer; 1: the end (or the whole answer)
    uint32_t has_error;
    uint32_t lengths[4];  // url, headers, body, error
} AnswerRecord;

typedef struct RequestRecord {
    uint32_t id;          // the worker's own number for it
    uint32_t flags;       // bit 0 credentials, bit 1 stream (js_web.c native_net)
    uint32_t lengths[4];  // method, url, headers, body
    uint32_t has_body;
} RequestRecord;

typedef struct ErrorRecord {
    uint32_t lineno;
    uint32_t colno;
    uint32_t lengths[2];  // message, filename
} ErrorRecord;

typedef struct ConsoleRecord {
    uint32_t is_error;
} ConsoleRecord;

typedef struct WorkerMailbox WorkerMailbox;

struct WorkerMailbox {
    pthread_mutex_t lock;
    pthread_cond_t posted;  // the worker thread waits on it
    RecordQueue to_worker;
    RecordQueue to_page;
    int references;
    // Set by the page side under the lock; the interrupt handler reads it without one (atomic).
    int terminating;
    // A child of this mailbox's worker posted: its thread polls its children (nested workers).
    int children_posted;
    JsProcess *process;
};

typedef struct WorkerTimer {
    int32_t id;
    int64_t due_ms;
    int64_t interval_ms;  // -1 for setTimeout
    JSValue callback;
    JSValue *arguments;   // arena, argument_count values held by the timer
    int argument_count;
} WorkerTimer;

// A nested worker's request this worker passed up under an id of its own.
typedef struct ForwardedRequest {
    uint32_t id;             // this worker's id for it, up
    uint32_t child;          // the child's handle id
    uint32_t child_request;  // the child's id for it, down
} ForwardedRequest;

typedef struct WorkerThread {
    WorkerMailbox *mailbox;
    // navigator's JSON for this worker: its page's (#86: the page's User-Agent), or its parent
    // worker's; malloc'd, NULL: the process's.
    char *environment;
    // A nested worker: the parent worker's mailbox (a reference, held until this thread ends), whose
    // thread it wakes when it posts. NULL when a page owns this worker.
    WorkerMailbox *parent_mailbox;
    JsProcess *process;
    Arena *arena;
    JSRuntime *runtime;
    JSContext *context;
    CloneRealm clone;
    JSValue hooks;            // the global scope's {message, messageError, netDone, netChunk, reportException}
    char *url;                // malloc'd: the script's URL (location, import base)
    char *name;               // malloc'd
    uint8_t *script;          // malloc'd bytes the page read (blob:), NULL: fetch url
    size_t script_length;
    int has_script;
    int module;
    int credentials;          // the request credentials bit for the script and its imports
    int closing;              // close() was called: this task ends the worker
    int64_t start_ms;         // performance.now()'s zero, process clock
    double time_origin;       // performance.timeOrigin, wall clock ms
    WorkerTimer *timers;
    uint32_t timer_count;
    uint32_t timer_capacity;
    int32_t next_timer_id;
    uint32_t next_request_id;
    // Records a blocking wait (importScripts, sync XHR, a module import) set aside: they came
    // before anything still in the mailbox and run first.
    RecordQueue held;
    JSValue *rejections;      // unhandled rejections of this job run: (promise, reason) pairs
    uint32_t rejection_count;
    uint32_t rejection_capacity;
    // Nested workers this worker started, and their requests it passed up (arena).
    WorkerHandles children;
    ForwardedRequest *forwarded;
    uint32_t forwarded_count;
    uint32_t forwarded_capacity;
} WorkerThread;

static int forward_answer(WorkerThread *thread, const RecordHeader *header, const uint8_t *payload);
static void poll_children(WorkerThread *thread);
static void children_gone(WorkerThread *thread);

// ---- records ------------------------------------------------------------------------------------

static size_t record_size(size_t payload)
{
    return sizeof(RecordHeader) + ((payload + 7) & ~(size_t)7);
}

// One record of the parts' bytes. -1 when out of memory: the record is lost.
static int queue_append(RecordQueue *queue, uint32_t kind, const void *const *parts, const size_t *lengths, int count)
{
    size_t payload = 0;
    for (int index = 0; index < count; index++)
        payload += lengths[index];
    if (payload > UINT32_MAX - 8)
        return -1;
    size_t needed = record_size(payload);
    if (needed > queue->capacity - queue->length) {
        size_t capacity = queue->capacity ? queue->capacity : 1024;
        while (capacity - queue->length < needed) {
            if (capacity > SIZE_MAX / 2)
                return -1;
            capacity *= 2;
        }
        uint8_t *grown = realloc(queue->bytes, capacity);
        if (!grown)
            return -1;
        queue->bytes = grown;
        queue->capacity = capacity;
    }
    uint8_t *at = queue->bytes + queue->length;
    RecordHeader header = {kind, (uint32_t)payload};
    memcpy(at, &header, sizeof header);
    at += sizeof header;
    for (int index = 0; index < count; index++) {
        if (lengths[index])
            memcpy(at, parts[index], lengths[index]);
        at += lengths[index];
    }
    memset(at, 0, needed - sizeof header - payload);
    queue->length += needed;
    return 0;
}

// Moves every record of from to the end of to; from is left empty.
static int queue_move(RecordQueue *to, RecordQueue *from)
{
    if (from->length == 0)
        return 0;
    if (to->length == 0) {
        free(to->bytes);
        *to = *from;
        memset(from, 0, sizeof *from);
        return 0;
    }
    if (from->length > to->capacity - to->length) {
        size_t capacity = to->capacity;
        while (capacity - to->length < from->length)
            capacity *= 2;
        uint8_t *grown = realloc(to->bytes, capacity);
        if (!grown)
            return -1;
        to->bytes = grown;
        to->capacity = capacity;
    }
    memcpy(to->bytes + to->length, from->bytes, from->length);
    to->length += from->length;
    from->length = 0;
    return 0;
}

// The record at offset at, or 0 when there is none whole.
static int record_at(const RecordQueue *queue, size_t at, RecordHeader *header, const uint8_t **payload)
{
    if (at + sizeof *header > queue->length)
        return 0;
    memcpy(header, queue->bytes + at, sizeof *header);
    if (record_size(header->length) > queue->length - at)
        return 0;
    *payload = queue->bytes + at + sizeof *header;
    return 1;
}

static void mailbox_release(WorkerMailbox *mailbox)
{
    pthread_mutex_lock(&mailbox->lock);
    int left = --mailbox->references;
    pthread_mutex_unlock(&mailbox->lock);
    if (left > 0)
        return;
    pthread_mutex_destroy(&mailbox->lock);
    pthread_cond_destroy(&mailbox->posted);
    free(mailbox->to_worker.bytes);
    free(mailbox->to_page.bytes);
    free(mailbox);
}

static int terminating(const WorkerMailbox *mailbox)
{
    return __atomic_load_n(&mailbox->terminating, __ATOMIC_ACQUIRE);
}

// ---- the worker thread: posting to the page ---------------------------------------------------------

// Nothing goes out once the page let go. The first record of a batch wakes the core (one
// js_tab_poll_workers takes them all).
static int post_to_page(WorkerThread *thread, uint32_t kind, const void *const *parts, const size_t *lengths, int count)
{
    WorkerMailbox *mailbox = thread->mailbox;
    pthread_mutex_lock(&mailbox->lock);
    if (mailbox->terminating) {
        pthread_mutex_unlock(&mailbox->lock);
        return -1;
    }
    int was_empty = mailbox->to_page.length == 0;
    int status = queue_append(&mailbox->to_page, kind, parts, lengths, count);
    pthread_mutex_unlock(&mailbox->lock);
    if (status != 0 || !was_empty)
        return status;
    WorkerMailbox *parent = thread->parent_mailbox;
    if (parent) {
        pthread_mutex_lock(&parent->lock);
        parent->children_posted = 1;
        pthread_cond_broadcast(&parent->posted);
        pthread_mutex_unlock(&parent->lock);
    } else if (thread->process->wake) {
        thread->process->wake(thread->process->wake_opaque);
    }
    return status;
}

static void post_console(WorkerThread *thread, const char *text, size_t length, int is_error)
{
    ConsoleRecord record = {(uint32_t)is_error};
    const void *parts[2] = {&record, text};
    size_t lengths[2] = {sizeof record, length};
    post_to_page(thread, TO_PAGE_CONSOLE, parts, lengths, 2);
}

static void post_error(WorkerThread *thread, const char *message, size_t message_length, const char *filename, size_t filename_length,
                       uint32_t lineno, uint32_t colno)
{
    ErrorRecord record = {lineno, colno, {(uint32_t)message_length, (uint32_t)filename_length}};
    const void *parts[3] = {&record, message, filename};
    size_t lengths[3] = {sizeof record, message_length, filename_length};
    post_to_page(thread, TO_PAGE_ERROR, parts, lengths, 3);
}

// ---- the worker thread: its heap ------------------------------------------------------------------

static void *worker_js_malloc(void *opaque, size_t size)
{
    return arena_alloc(opaque, size);
}

static void *worker_js_calloc(void *opaque, size_t count, size_t size)
{
    if (size && count > SIZE_MAX / size)
        return NULL;
    void *block = arena_alloc(opaque, count * size);
    if (block)
        memset(block, 0, count * size);
    return block;
}

static void worker_js_free(void *opaque, void *block)
{
    arena_release(opaque, block);
}

static void *worker_js_realloc(void *opaque, void *block, size_t size)
{
    if (size == 0) {
        arena_release(opaque, block);
        return NULL;
    }
    return arena_resize(opaque, block, size);
}

static size_t worker_js_usable_size(const void *block)
{
    return block ? arena_block_size(block) : 0;
}

static const JSMallocFunctions worker_malloc_functions = {
    worker_js_calloc, worker_js_malloc, worker_js_free, worker_js_realloc, worker_js_usable_size,
};

static WorkerThread *thread_of(JSContext *context)
{
    // A page's context has a JsPage as its opaque; a worker's has none, and its runtime's
    // opaque is the WorkerThread.
    if (JS_GetContextOpaque(context))
        return NULL;
    return JS_GetRuntimeOpaque(JS_GetRuntime(context));
}

CloneRealm *js_worker_clone_realm(JSContext *context)
{
    WorkerThread *thread = thread_of(context);
    return thread ? &thread->clone : NULL;
}

JsProcess *js_worker_process(JSContext *context)
{
    WorkerThread *thread = thread_of(context);
    return thread ? thread->process : NULL;
}

// Stops running script once the page let go (terminate(), navigation, the page's end).
static int worker_interrupt(JSContext *context, void *opaque)
{
    (void)context;
    WorkerThread *thread = opaque;
    return terminating(thread->mailbox);
}

// ---- the worker thread: uncaught errors and jobs -------------------------------------------------

// What a task threw: the global scope's reportException fires ErrorEvent at self and, unless a
// handler cancelled it, posts the error to the page. A throw from that machinery itself (or no
// hooks) goes straight to the page.
static void report_exception(WorkerThread *thread)
{
    JSContext *context = thread->context;
    JSValue exception = JS_GetException(context);
    if (terminating(thread->mailbox) || JS_IsUncatchableError(exception)) {
        JS_FreeValue(context, exception);
        return;
    }
    if (JS_IsObject(thread->hooks)) {
        JSValue hook = JS_GetPropertyStr(context, thread->hooks, "reportException");
        JSValue result = JS_Call(context, hook, JS_UNDEFINED, 1, (JSValueConst *)&exception);
        JS_FreeValue(context, hook);
        if (!JS_IsException(result)) {
            JS_FreeValue(context, result);
            JS_FreeValue(context, exception);
            return;
        }
        JS_FreeValue(context, JS_GetException(context));
    }
    size_t length = 0;
    char *text = js_display_string(context, thread->arena, exception, &length);
    if (text) {
        size_t first_line = 0;
        while (first_line < length && text[first_line] != '\n')
            first_line++;
        post_error(thread, text, first_line, thread->url, strlen(thread->url), 0, 0);
        arena_release(thread->arena, text);
    }
    JS_FreeValue(context, exception);
}

static void track_rejection(JSContext *context, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque)
{
    WorkerThread *thread = opaque;
    (void)context;
    if (is_handled) {
        for (uint32_t index = 0; index < thread->rejection_count; index += 2) {
            if (JS_VALUE_GET_PTR(thread->rejections[index]) != JS_VALUE_GET_PTR(promise))
                continue;
            JS_FreeValue(thread->context, thread->rejections[index]);
            JS_FreeValue(thread->context, thread->rejections[index + 1]);
            thread->rejections[index] = thread->rejections[thread->rejection_count - 2];
            thread->rejections[index + 1] = thread->rejections[thread->rejection_count - 1];
            thread->rejection_count -= 2;
            return;
        }
        return;
    }
    if (thread->rejection_count + 2 > thread->rejection_capacity) {
        uint32_t capacity = thread->rejection_capacity ? thread->rejection_capacity * 2 : 16;
        JSValue *grown = arena_resize(thread->arena, thread->rejections, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        thread->rejections = grown;
        thread->rejection_capacity = capacity;
    }
    thread->rejections[thread->rejection_count++] = JS_DupValue(thread->context, promise);
    thread->rejections[thread->rejection_count++] = JS_DupValue(thread->context, reason);
}

// Promise jobs, then the rejections nobody handled, to the page's console as browsers log them.
static void run_jobs(WorkerThread *thread)
{
    for (int count = 0; count < WORKER_PENDING_JOB_LIMIT && JS_IsJobPending(thread->runtime); count++) {
        JSContext *job_context = NULL;
        if (JS_ExecutePendingJob(thread->runtime, &job_context) < 0 && job_context)
            report_exception(thread);
        if (terminating(thread->mailbox))
            return;
    }
    while (thread->rejection_count > 0) {
        JSValue promise = thread->rejections[thread->rejection_count - 2];
        JSValue reason = thread->rejections[thread->rejection_count - 1];
        thread->rejection_count -= 2;
        size_t length = 0;
        char *text = js_display_string(thread->context, thread->arena, reason, &length);
        static const char prefix[] = "Uncaught (in promise) ";
        size_t line_length = sizeof prefix - 1 + (text ? length : 0) + 1;
        char *line = arena_alloc(thread->arena, line_length);
        if (line) {
            memcpy(line, prefix, sizeof prefix - 1);
            if (text)
                memcpy(line + sizeof prefix - 1, text, length);
            line[line_length - 1] = '\n';
            post_console(thread, line, line_length, 1);
            arena_release(thread->arena, line);
        }
        if (text)
            arena_release(thread->arena, text);
        JS_FreeValue(thread->context, promise);
        JS_FreeValue(thread->context, reason);
    }
}

// ---- the worker thread: blocking network waits ---------------------------------------------------

static int post_request(WorkerThread *thread, uint32_t id, uint32_t flags, const char *method, size_t method_length, const char *url,
                        size_t url_length, const char *headers, size_t headers_length, const uint8_t *body, size_t body_length, int has_body)
{
    if (method_length > UINT32_MAX || url_length > UINT32_MAX || headers_length > UINT32_MAX || body_length > UINT32_MAX)
        return -1;
    RequestRecord record = {id, flags, {(uint32_t)method_length, (uint32_t)url_length, (uint32_t)headers_length, (uint32_t)body_length},
                            (uint32_t)has_body};
    const void *parts[5] = {&record, method, url, headers, body};
    size_t lengths[5] = {sizeof record, method_length, url_length, headers_length, body_length};
    return post_to_page(thread, TO_PAGE_REQUEST, parts, lengths, 5);
}

// The answer record for request id (malloc'd payload copy), waiting on this thread for it; NULL
// when the page let go first. Every other record keeps its place in `held`, in order.
static uint8_t *wait_answer(WorkerThread *thread, uint32_t id, size_t *length)
{
    WorkerMailbox *mailbox = thread->mailbox;
    for (;;) {
        size_t at = 0;
        RecordHeader header;
        const uint8_t *payload;
        while (record_at(&thread->held, at, &header, &payload)) {
            AnswerRecord answer;
            if (header.kind == TO_WORKER_ANSWER && header.length >= sizeof answer) {
                memcpy(&answer, payload, sizeof answer);
                if (answer.id == id && answer.last) {
                    uint8_t *copy = malloc(header.length ? header.length : 1);
                    if (!copy)
                        return NULL;
                    memcpy(copy, payload, header.length);
                    *length = header.length;
                    size_t size = record_size(header.length);
                    memmove(thread->held.bytes + at, thread->held.bytes + at + size, thread->held.length - at - size);
                    thread->held.length -= size;
                    return copy;
                }
            }
            at += record_size(header.length);
        }
        pthread_mutex_lock(&mailbox->lock);
        while (mailbox->to_worker.length == 0 && !mailbox->terminating)
            pthread_cond_wait(&mailbox->posted, &mailbox->lock);
        int stop = mailbox->terminating;
        if (!stop && queue_move(&thread->held, &mailbox->to_worker) != 0)
            stop = 1;
        pthread_mutex_unlock(&mailbox->lock);
        if (stop)
            return NULL;
    }
}

// A whole GET (or the given request) on this thread: [status, final url, headers, body] in out;
// 0, or -1 with a reason in error (a static string) when there is no answer.
typedef struct BlockingAnswer {
    uint8_t *record;  // malloc'd; the fields below point into it
    int status;
    const char *url;
    size_t url_length;
    const char *headers;
    size_t headers_length;
    const uint8_t *body;
    size_t body_length;
    const char *error;
    size_t error_length;
} BlockingAnswer;

static int fetch_blocking(WorkerThread *thread, const char *method, const char *url, size_t url_length, const char *headers,
                          size_t headers_length, const uint8_t *body, size_t body_length, int has_body, int credentials, BlockingAnswer *out)
{
    memset(out, 0, sizeof *out);
    uint32_t id = ++thread->next_request_id;
    if (post_request(thread, id, credentials ? 1u : 0u, method, strlen(method), url, url_length, headers, headers_length, body, body_length,
                     has_body) != 0)
        return -1;
    size_t length = 0;
    uint8_t *record = wait_answer(thread, id, &length);
    if (!record)
        return -1;
    AnswerRecord answer;
    memcpy(&answer, record, sizeof answer);
    size_t total = sizeof answer;
    for (int index = 0; index < 4; index++)
        total += answer.lengths[index];
    if (total > length) {
        free(record);
        return -1;
    }
    out->record = record;
    out->status = answer.status;
    const uint8_t *at = record + sizeof answer;
    out->url = (const char *)at;
    out->url_length = answer.lengths[0];
    at += answer.lengths[0];
    out->headers = (const char *)at;
    out->headers_length = answer.lengths[1];
    at += answer.lengths[1];
    out->body = at;
    out->body_length = answer.lengths[2];
    at += answer.lengths[2];
    if (answer.has_error) {
        out->error = (const char *)at;
        out->error_length = answer.lengths[3];
    }
    return 0;
}

// The first header named name in "Name: value\n" lines (case-insensitive), or NULL.
static const char *header_value(const char *headers, size_t length, const char *name, size_t *value_length)
{
    size_t name_length = strlen(name);
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - at > name_length && headers[at + name_length] == ':') {
            int same = 1;
            for (size_t index = 0; index < name_length && same; index++) {
                char character = headers[at + index];
                if (character >= 'A' && character <= 'Z')
                    character = (char)(character + 32);
                same = character == name[index];
            }
            if (same) {
                size_t start = at + name_length + 1;
                while (start < end && (headers[start] == ' ' || headers[start] == '\t'))
                    start++;
                size_t stop = end;
                while (stop > start && (headers[stop - 1] == ' ' || headers[stop - 1] == '\r'))
                    stop--;
                *value_length = stop - start;
                return headers + start;
            }
        }
        at = end + 1;
    }
    return NULL;
}

// The HTML standard's JavaScript MIME type essences (parameters ignored).
static int javascript_mime(const char *type, size_t length)
{
    static const char *const names[] = {
        "application/ecmascript", "application/javascript", "application/x-ecmascript", "application/x-javascript", "text/ecmascript",
        "text/javascript", "text/javascript1.0", "text/javascript1.1", "text/javascript1.2", "text/javascript1.3", "text/javascript1.4",
        "text/javascript1.5", "text/jscript", "text/livescript", "text/x-ecmascript", "text/x-javascript",
    };
    size_t essence = 0;
    while (essence < length && type[essence] != ';')
        essence++;
    while (essence > 0 && (type[essence - 1] == ' ' || type[essence - 1] == '\t'))
        essence--;
    size_t start = 0;
    while (start < essence && (type[start] == ' ' || type[start] == '\t'))
        start++;
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        size_t name_length = strlen(names[index]);
        if (name_length != essence - start)
            continue;
        int same = 1;
        for (size_t at = 0; at < name_length && same; at++) {
            char character = type[start + at];
            if (character >= 'A' && character <= 'Z')
                character = (char)(character + 32);
            same = character == names[index][at];
        }
        if (same)
            return 1;
    }
    return 0;
}

// A worker script, an imported one or a module, fetched as the standard's "fetch a classic
// worker script" and friends do: an ok status and a JavaScript MIME type. every_scheme: the type is
// checked whatever the scheme (importScripts and modules); else only for http(s) (a classic
// worker's own script: `new Worker('data:,postMessage(1)')` is text/plain and runs). On success a
// malloc'd NUL-terminated copy of the body; else NULL and a reason.
static char *fetch_script(WorkerThread *thread, const char *url, size_t *length, char *reason, size_t reason_size, int every_scheme)
{
    BlockingAnswer answer;
    reason[0] = 0;
    if (fetch_blocking(thread, "GET", url, strlen(url), "", 0, NULL, 0, 0, thread->credentials, &answer) != 0) {
        snprintf(reason, reason_size, "no answer");
        return NULL;
    }
    char *source = NULL;
    if (answer.error) {
        snprintf(reason, reason_size, "%.*s", (int)(answer.error_length > 200 ? 200 : answer.error_length), answer.error);
    } else if (answer.status < 200 || answer.status > 299) {
        snprintf(reason, reason_size, "HTTP %d", answer.status);
    } else {
        int checked = every_scheme || strncmp(url, "http:", 5) == 0 || strncmp(url, "https:", 6) == 0;
        size_t type_length = 0;
        const char *type = header_value(answer.headers, answer.headers_length, "content-type", &type_length);
        if (checked && (!type || !javascript_mime(type, type_length))) {
            snprintf(reason, reason_size, "not JavaScript (Content-Type %.*s)", type ? (int)(type_length > 80 ? 80 : type_length) : 6,
                     type ? type : "absent");
        } else {
            source = malloc(answer.body_length + 1);
            if (source) {
                memcpy(source, answer.body, answer.body_length);
                source[answer.body_length] = 0;
                *length = answer.body_length;
            } else {
                snprintf(reason, reason_size, "out of memory");
            }
        }
    }
    free(answer.record);
    return source;
}

// ---- the worker thread: natives ---------------------------------------------------------------

static WorkerThread *native_thread(JSContext *context)
{
    return thread_of(context);
}

// A JS string or buffer's bytes, malloc'd (they leave this heap in a record) with a NUL after
// them (JS_Eval reads script text up to one). *present = 0 for null/undefined.
static uint8_t *value_bytes(JSContext *context, JSValueConst value, size_t *length, int *present)
{
    *length = 0;
    *present = !(JS_IsNull(value) || JS_IsUndefined(value));
    if (!*present)
        return NULL;
    const uint8_t *bytes = NULL;
    size_t size = 0;
    const char *text = NULL;
    JSValue buffer = JS_UNDEFINED;
    if (JS_IsString(value)) {
        text = JS_ToCStringLen(context, &size, value);
        bytes = (const uint8_t *)text;
    } else {
        bytes = JS_GetArrayBuffer(context, &size, value);
        if (!bytes) {
            JS_FreeValue(context, JS_GetException(context));
            size_t offset = 0;
            size_t element_size = 0;
            buffer = JS_GetTypedArrayBuffer(context, value, &offset, &size, &element_size);
            if (JS_IsException(buffer)) {
                JS_FreeValue(context, JS_GetException(context));
                text = JS_ToCStringLen(context, &size, value);
                bytes = (const uint8_t *)text;
            } else {
                size_t whole;
                const uint8_t *base = JS_GetArrayBuffer(context, &whole, buffer);
                bytes = base ? base + offset : NULL;
            }
        }
    }
    uint8_t *copy = malloc(size + 1);
    if (copy) {
        if (bytes) {
            memcpy(copy, bytes, size);
            *length = size;
        }
        copy[*length] = 0;
    }
    if (text)
        JS_FreeCString(context, text);
    JS_FreeValue(context, buffer);
    return copy;
}

// native.net(method, url, headers, body, flags) -> id: as js_web.c's, through the page's request
// list (the core fetches it with the page as the site) and back as netChunk/netDone.
static JSValue worker_net(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread || argument_count < 5)
        return JS_ThrowTypeError(context, "net: bad arguments");
    size_t lengths[4];
    int present[4];
    uint8_t *parts[4];
    for (int index = 0; index < 4; index++)
        parts[index] = value_bytes(context, arguments[index], &lengths[index], &present[index]);
    int32_t flags = 0;
    if (JS_IsBool(arguments[4]))
        flags = JS_ToBool(context, arguments[4]);
    else
        JS_ToInt32(context, &flags, arguments[4]);
    uint32_t id = ++thread->next_request_id;
    int status = post_request(thread, id, (uint32_t)flags & 3u, (const char *)parts[0], lengths[0], (const char *)parts[1], lengths[1],
                              (const char *)parts[2], lengths[2], parts[3], lengths[3], present[3]);
    for (int index = 0; index < 4; index++)
        free(parts[index]);
    // A request that could not be posted (the page let go) simply never answers.
    (void)status;
    return JS_NewUint32(context, id);
}

// #112: a worker's CORS refusals are not noted (its requests are logged as the page's, under the
// page's ids, which the worker does not know): net.js calls this all the same.
static JSValue worker_net_note(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)context;
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    return JS_UNDEFINED;
}

static JSValue worker_net_cancel(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    uint32_t id;
    if (!thread || argument_count < 1 || JS_ToUint32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    const void *parts[1] = {&id};
    size_t lengths[1] = {sizeof id};
    post_to_page(thread, TO_PAGE_CANCEL, parts, lengths, 1);
    return JS_UNDEFINED;
}

// native.syncFetch(method, url, headerLines, body, credentials) -> [status, url, headers,
// ArrayBuffer] or null: synchronous XMLHttpRequest, waiting on this thread (not the page's).
static JSValue worker_sync_fetch(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread || argument_count < 5)
        return JS_ThrowTypeError(context, "syncFetch: bad arguments");
    size_t lengths[4];
    int present[4];
    uint8_t *parts[4];
    for (int index = 0; index < 4; index++)
        parts[index] = value_bytes(context, arguments[index], &lengths[index], &present[index]);
    char method[16];
    snprintf(method, sizeof method, "%.*s", (int)(lengths[0] < 15 ? lengths[0] : 15), parts[0] ? (const char *)parts[0] : "GET");
    BlockingAnswer answer;
    int status = fetch_blocking(thread, method, (const char *)parts[1], lengths[1], (const char *)parts[2], lengths[2], parts[3], lengths[3],
                                present[3], JS_ToBool(context, arguments[4]), &answer);
    for (int index = 0; index < 4; index++)
        free(parts[index]);
    if (status != 0 || answer.error || answer.status == 0) {
        free(answer.record);
        return JS_NULL;
    }
    JSValue result = JS_NewArray(context);
    JS_SetPropertyUint32(context, result, 0, JS_NewUint32(context, (uint32_t)answer.status));
    JS_SetPropertyUint32(context, result, 1, JS_NewStringLen(context, answer.url, answer.url_length));
    JS_SetPropertyUint32(context, result, 2, JS_NewStringLen(context, answer.headers, answer.headers_length));
    JS_SetPropertyUint32(context, result, 3, JS_NewArrayBufferCopy(context, answer.body_length ? answer.body : (const uint8_t *)"", answer.body_length));
    free(answer.record);
    return result;
}

// native.importScript(url): fetch, then run as a classic script of this global; what it throws
// is thrown. A load failure is a NetworkError DOMException.
static JSValue worker_import_script(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread || argument_count < 1)
        return JS_UNDEFINED;
    const char *url = JS_ToCString(context, arguments[0]);
    if (!url)
        return JS_EXCEPTION;
    char reason[300];
    size_t length = 0;
    char *source = fetch_script(thread, url, &length, reason, sizeof reason, 1);
    JSValue result;
    if (!source) {
        if (terminating(thread->mailbox))
            result = JS_ThrowTypeError(context, "worker terminated");
        else
            result = JS_ThrowDOMException(context, "NetworkError", "Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '%s' failed to load (%s).",
                                          url, reason);
    } else {
        result = JS_Eval(context, source, length, url, JS_EVAL_TYPE_GLOBAL);
        free(source);
    }
    JS_FreeCString(context, url);
    if (JS_IsException(result))
        return result;
    JS_FreeValue(context, result);
    return JS_UNDEFINED;
}

// native.post(value, transfer): serialized here, deserialized in the page.
static JSValue worker_post(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread)
        return JS_UNDEFINED;
    size_t length = 0;
    uint8_t *bytes = js_clone_serialize(context, &thread->clone, argument_count > 0 ? arguments[0] : JS_UNDEFINED,
                                        argument_count > 1 ? arguments[1] : JS_UNDEFINED, &length);
    if (!bytes)
        return JS_EXCEPTION;
    const void *parts[1] = {bytes};
    size_t lengths[1] = {length};
    post_to_page(thread, TO_PAGE_MESSAGE, parts, lengths, 1);
    free(bytes);
    return JS_UNDEFINED;
}

static JSValue worker_close(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    WorkerThread *thread = native_thread(context);
    if (thread)
        thread->closing = 1;
    return JS_UNDEFINED;
}

// native.postError(message, filename, lineno, colno): an uncaught exception the worker's own
// error handlers left alone, for the Worker object in the page.
static JSValue worker_post_error(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread || argument_count < 4)
        return JS_UNDEFINED;
    size_t message_length = 0;
    size_t filename_length = 0;
    const char *message = JS_ToCStringLen(context, &message_length, arguments[0]);
    const char *filename = message ? JS_ToCStringLen(context, &filename_length, arguments[1]) : NULL;
    uint32_t lineno = 0;
    uint32_t colno = 0;
    JS_ToUint32(context, &lineno, arguments[2]);
    JS_ToUint32(context, &colno, arguments[3]);
    if (message && filename)
        post_error(thread, message, message_length, filename, filename_length, lineno, colno);
    JS_FreeCString(context, message);
    JS_FreeCString(context, filename);
    return JS_UNDEFINED;
}

static JSValue worker_now(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    WorkerThread *thread = native_thread(context);
    if (!thread)
        return JS_NewFloat64(context, 0);
    return JS_NewFloat64(context, js_process_now_precise(thread->process) - (double)thread->start_ms);
}

// magic 0: setTimeout, 1: setInterval. As the page's (js_dom.c window_set_timer): function
// callbacks only, extra arguments passed on, intervals floored at 4 ms.
static JSValue worker_set_timer(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread)
        return JS_UNDEFINED;
    if (argument_count < 1 || !JS_IsFunction(context, arguments[0]))
        return JS_ThrowTypeError(context, "%s needs a function (string callbacks are not supported)", magic ? "setInterval" : "setTimeout");
    double delay = 0;
    if (argument_count > 1 && JS_ToFloat64(context, &delay, arguments[1]) != 0)
        return JS_EXCEPTION;
    if (!(delay >= 0))
        delay = 0;
    if (delay > 2147483647.0)
        delay = 2147483647.0;
    if (magic && delay < WORKER_INTERVAL_MINIMUM_MS)
        delay = WORKER_INTERVAL_MINIMUM_MS;
    if (thread->timer_count >= WORKER_TIMER_LIMIT)
        return JS_ThrowRangeError(context, "too many pending timers (%d)", WORKER_TIMER_LIMIT);
    if (thread->timer_count == thread->timer_capacity) {
        uint32_t capacity = thread->timer_capacity ? thread->timer_capacity * 2 : 16;
        WorkerTimer *grown = arena_resize(thread->arena, thread->timers, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        thread->timers = grown;
        thread->timer_capacity = capacity;
    }
    int extra = argument_count > 2 ? argument_count - 2 : 0;
    JSValue *extra_arguments = NULL;
    if (extra > 0) {
        extra_arguments = arena_alloc(thread->arena, (size_t)extra * sizeof *extra_arguments);
        if (!extra_arguments)
            return JS_ThrowOutOfMemory(context);
        for (int index = 0; index < extra; index++)
            extra_arguments[index] = JS_DupValue(context, arguments[index + 2]);
    }
    WorkerTimer *timer = &thread->timers[thread->timer_count++];
    timer->id = thread->next_timer_id;
    thread->next_timer_id = thread->next_timer_id == INT32_MAX ? 1 : thread->next_timer_id + 1;
    timer->due_ms = js_process_now(thread->process) + (int64_t)delay;
    timer->interval_ms = magic ? (int64_t)delay : -1;
    timer->callback = JS_DupValue(context, arguments[0]);
    timer->arguments = extra_arguments;
    timer->argument_count = extra;
    return JS_NewInt32(context, timer->id);
}

static void timer_free(WorkerThread *thread, WorkerTimer *timer)
{
    JS_FreeValue(thread->context, timer->callback);
    for (int index = 0; index < timer->argument_count; index++)
        JS_FreeValue(thread->context, timer->arguments[index]);
    if (timer->arguments)
        arena_release(thread->arena, timer->arguments);
}

static JSValue worker_clear_timer(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    int32_t id;
    if (!thread || argument_count < 1 || JS_ToInt32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    for (uint32_t index = 0; index < thread->timer_count; index++) {
        if (thread->timers[index].id != id)
            continue;
        timer_free(thread, &thread->timers[index]);
        memmove(&thread->timers[index], &thread->timers[index + 1], (thread->timer_count - index - 1) * sizeof thread->timers[0]);
        thread->timer_count--;
        break;
    }
    return JS_UNDEFINED;
}

// console.log and friends: one line to the page's console (magic 1: console.error, which the
// page also puts in the error log).
static JSValue worker_console(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    (void)this_value;
    WorkerThread *thread = native_thread(context);
    if (!thread)
        return JS_UNDEFINED;
    size_t total = 1;
    char *pieces[16];
    size_t lengths[16];
    int count = argument_count < 16 ? argument_count : 16;
    for (int index = 0; index < count; index++) {
        pieces[index] = js_display_string(context, thread->arena, arguments[index], &lengths[index]);
        if (!pieces[index])
            lengths[index] = 13;  // "<unprintable>"
        total += lengths[index] + 1;
    }
    char *line = arena_alloc(thread->arena, total);
    if (line) {
        size_t at = 0;
        for (int index = 0; index < count; index++) {
            if (index > 0)
                line[at++] = ' ';
            memcpy(line + at, pieces[index] ? pieces[index] : "<unprintable>", lengths[index]);
            at += lengths[index];
        }
        line[at++] = '\n';
        post_console(thread, line, at, magic == 1);
        arena_release(thread->arena, line);
    }
    for (int index = 0; index < count; index++) {
        if (pieces[index])
            arena_release(thread->arena, pieces[index]);
    }
    return JS_UNDEFINED;
}

// ---- the worker thread: module workers -------------------------------------------------------------

static JSModuleDef *worker_module_load(JSContext *context, const char *url, void *opaque)
{
    WorkerThread *thread = opaque;
    char reason[300];
    size_t length = 0;
    char *source = fetch_script(thread, url, &length, reason, sizeof reason, 1);
    if (!source) {
        JS_ThrowTypeError(context, "Failed to fetch module %s (%s)", url, reason);
        return NULL;
    }
    JSValue compiled = JS_Eval(context, source, length, url, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(source);
    if (JS_IsException(compiled))
        return NULL;
    JSModuleDef *module = JS_VALUE_GET_PTR(compiled);
    js_set_import_meta_url(context, module, url);
    JS_FreeValue(context, compiled);
    return module;
}

// ---- the worker thread: its life -----------------------------------------------------------------

static void call_hook(WorkerThread *thread, const char *name, int argument_count, JSValue *arguments)
{
    JSContext *context = thread->context;
    JSValue hook = JS_GetPropertyStr(context, thread->hooks, name);
    JSValue result = JS_Call(context, hook, JS_UNDEFINED, argument_count, (JSValueConst *)arguments);
    if (JS_IsException(result))
        report_exception(thread);
    JS_FreeValue(context, result);
    JS_FreeValue(context, hook);
    for (int index = 0; index < argument_count; index++)
        JS_FreeValue(context, arguments[index]);
}

// One record from the page: a task.
static void handle_record(WorkerThread *thread, const RecordHeader *header, const uint8_t *payload)
{
    JSContext *context = thread->context;
    if (header->kind == TO_WORKER_MESSAGE) {
        JSValue value = js_clone_deserialize(context, &thread->clone, payload, header->length);
        if (JS_IsException(value)) {
            JS_FreeValue(context, JS_GetException(context));
            call_hook(thread, "messageError", 0, NULL);
        } else {
            JSValue arguments[1] = {value};
            call_hook(thread, "message", 1, arguments);
        }
    } else if (header->kind == TO_WORKER_ANSWER && header->length >= sizeof(AnswerRecord)) {
        if (forward_answer(thread, header, payload))
            return;
        AnswerRecord answer;
        memcpy(&answer, payload, sizeof answer);
        size_t total = sizeof answer;
        for (int index = 0; index < 4; index++)
            total += answer.lengths[index];
        if (total > header->length)
            return;
        const uint8_t *at = payload + sizeof answer;
        JSValue arguments[6];
        arguments[0] = JS_NewUint32(context, answer.id);
        arguments[1] = JS_NewInt32(context, answer.status);
        arguments[2] = JS_NewStringLen(context, (const char *)at, answer.lengths[0]);
        at += answer.lengths[0];
        arguments[3] = JS_NewStringLen(context, (const char *)at, answer.lengths[1]);
        at += answer.lengths[1];
        arguments[4] = JS_NewArrayBufferCopy(context, answer.lengths[2] ? at : (const uint8_t *)"", answer.lengths[2]);
        at += answer.lengths[2];
        arguments[5] = answer.has_error ? JS_NewStringLen(context, (const char *)at, answer.lengths[3]) : JS_NULL;
        call_hook(thread, answer.last ? "netDone" : "netChunk", answer.last ? 6 : 5, arguments);
        if (!answer.last)
            JS_FreeValue(context, arguments[5]);
    }
    run_jobs(thread);
}

static int64_t next_timer_delay(WorkerThread *thread)
{
    if (thread->timer_count == 0)
        return -1;
    int64_t now = js_process_now(thread->process);
    int64_t soonest = INT64_MAX;
    for (uint32_t index = 0; index < thread->timer_count; index++) {
        if (thread->timers[index].due_ms < soonest)
            soonest = thread->timers[index].due_ms;
    }
    return soonest > now ? soonest - now : 0;
}

// Due timers, each a task, in due order; only those that existed when the round began (a
// callback's setTimeout(f, 0) runs next time round, after any message that arrived meanwhile).
// Ids only grow (a wrap past INT32_MAX would let a new timer in early: 2^31 timers first).
static void run_timers(WorkerThread *thread)
{
    JSContext *context = thread->context;
    int64_t now = js_process_now(thread->process);
    int32_t limit_id = thread->next_timer_id;
    for (;;) {
        if (thread->closing || terminating(thread->mailbox))
            return;
        int best = -1;
        for (uint32_t index = 0; index < thread->timer_count; index++) {
            const WorkerTimer *timer = &thread->timers[index];
            if (timer->due_ms > now || timer->id >= limit_id)
                continue;
            if (best < 0 || timer->due_ms < thread->timers[best].due_ms ||
                (timer->due_ms == thread->timers[best].due_ms && timer->id < thread->timers[best].id))
                best = (int)index;
        }
        if (best < 0)
            return;
        WorkerTimer taken = thread->timers[best];
        JSValue callback = JS_DupValue(context, taken.callback);
        int argument_count = taken.argument_count;
        JSValue arguments[32];
        if (argument_count > 32)
            argument_count = 32;
        for (int index = 0; index < argument_count; index++)
            arguments[index] = JS_DupValue(context, taken.arguments[index]);
        if (taken.interval_ms >= 0) {
            // Rescheduled before the call (the callback may clear it). Intervals are at least
            // 4 ms, so it is not due again in this round.
            thread->timers[best].due_ms = now + taken.interval_ms;
        } else {
            timer_free(thread, &thread->timers[best]);
            memmove(&thread->timers[best], &thread->timers[best + 1], (thread->timer_count - (uint32_t)best - 1) * sizeof thread->timers[0]);
            thread->timer_count--;
        }
        JSValue global = JS_GetGlobalObject(context);
        JSValue result = JS_Call(context, callback, global, argument_count, (JSValueConst *)arguments);
        if (JS_IsException(result))
            report_exception(thread);
        JS_FreeValue(context, result);
        JS_FreeValue(context, global);
        JS_FreeValue(context, callback);
        for (int index = 0; index < argument_count; index++)
            JS_FreeValue(context, arguments[index]);
        run_jobs(thread);
    }
}

// The global scope (src/js/workerscope.js) over this context, its natives, and the hooks it
// returns. 0, or -1 with the reason posted to the console.
static int install_scope(WorkerThread *thread)
{
    JSContext *context = thread->context;
    JsProcess *process = thread->process;
    int slot = 0;
    while (slot < process->module_count && strcmp(process->module_names[slot], "workerscope") != 0)
        slot++;
    if (slot == process->module_count) {
        static const char missing[] = "[worker] the worker global scope (workerscope.js) is not loaded\n";
        post_console(thread, missing, sizeof missing - 1, 1);
        return -1;
    }
    JSValue function = JS_ReadObject(context, process->module_bytecode[slot], process->module_bytecode_length[slot], JS_READ_OBJ_BYTECODE);
    JSValue factory = JS_IsException(function) ? function : JS_EvalFunction(context, function);
    if (JS_IsException(factory)) {
        report_exception(thread);
        return -1;
    }
    JSValue global = JS_GetGlobalObject(context);
    JSValue console = JS_NewObject(context);
    static const char *const levels[] = {"log", "info", "warn", "error", "debug"};
    for (size_t index = 0; index < sizeof levels / sizeof levels[0]; index++)
        JS_SetPropertyStr(context, console, levels[index],
                          JS_NewCFunctionMagic(context, worker_console, levels[index], 1, JS_CFUNC_generic_magic, strcmp(levels[index], "error") == 0));
    JS_DefinePropertyValueStr(context, global, "console", console, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(context, global);
    JSValue native = JS_NewObject(context);
    const char *environment = thread->environment ? thread->environment : process->environment ? process->environment : "{}";
    JS_SetPropertyStr(context, native, "environment", JS_NewString(context, environment));
    JS_SetPropertyStr(context, native, "url", JS_NewString(context, thread->url));
    JS_SetPropertyStr(context, native, "name", JS_NewString(context, thread->name));
    JS_SetPropertyStr(context, native, "isModule", JS_NewBool(context, thread->module));
    JS_SetPropertyStr(context, native, "timeOrigin", JS_NewFloat64(context, thread->time_origin));
    static const struct {
        const char *name;
        JSCFunction *function;
        int length;
    } functions[] = {
        {"net", worker_net, 5},           {"netCancel", worker_net_cancel, 1}, {"netNote", worker_net_note, 1},
        {"syncFetch", worker_sync_fetch, 5}, {"importScript", worker_import_script, 1},
        {"post", worker_post, 2},         {"close", worker_close, 0},
        {"postError", worker_post_error, 4}, {"now", worker_now, 0},
        {"clearTimer", worker_clear_timer, 1},
        {"module", js_native_module, 1},  {"platformPrototype", js_native_platform_prototype, 1},
        {"structuredClone", js_native_structured_clone, 2}, {"random", js_native_random, 1},
        {"cryptoDigest", js_native_crypto_digest, 2}, {"cryptoHmac", js_native_crypto_hmac, 3}, {"cryptoAesGcm", js_native_crypto_aes_gcm, 6}, {"cryptoP256", js_native_crypto_p256, 3},
        {"decodeUtf8", js_native_decode_utf8, 1}, {"atob", js_native_atob, 1}, {"evalScript", js_native_eval_script, 2},
        {"workerStart", js_native_worker_start, 5}, {"workerPost", js_native_worker_post, 3},
        {"workerTerminate", js_native_worker_terminate, 1},
    };
    for (size_t index = 0; index < sizeof functions / sizeof functions[0]; index++)
        JS_SetPropertyStr(context, native, functions[index].name,
                          JS_NewCFunction(context, functions[index].function, functions[index].name, functions[index].length));
    JS_SetPropertyStr(context, native, "setTimeout", JS_NewCFunctionMagic(context, worker_set_timer, "setTimeout", 2, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(context, native, "setInterval", JS_NewCFunctionMagic(context, worker_set_timer, "setInterval", 2, JS_CFUNC_generic_magic, 1));
    JSValue hooks = JS_Call(context, factory, JS_UNDEFINED, 1, (JSValueConst *)&native);
    JS_FreeValue(context, native);
    JS_FreeValue(context, factory);
    if (JS_IsException(hooks)) {
        report_exception(thread);
        return -1;
    }
    thread->hooks = hooks;
    return 0;
}

static void post_load_failed(WorkerThread *thread, const char *reason)
{
    char line[600];
    int written = snprintf(line, sizeof line, "Worker script %s did not load: %s", thread->url, reason);
    if (written < 0)
        return;
    size_t length = (size_t)written < sizeof line ? (size_t)written : sizeof line - 1;
    const void *parts[1] = {line};
    size_t lengths[1] = {length};
    post_to_page(thread, TO_PAGE_LOAD_FAILED, parts, lengths, 1);
}

// Runs the worker's script, then its event loop, until close(), terminate or the page's end.
static void worker_run(WorkerThread *thread)
{
    WorkerMailbox *mailbox = thread->mailbox;
    thread->arena = arena_create(64 * 1024);
    if (!thread->arena) {
        post_load_failed(thread, "out of memory");
        return;
    }
    thread->runtime = JS_NewRuntime2(&worker_malloc_functions, thread->arena);
    if (!thread->runtime) {
        post_load_failed(thread, "out of memory");
        return;
    }
    JS_SetRuntimeOpaque(thread->runtime, thread);
    JS_SetMemoryLimit(thread->runtime, WORKER_JS_MEMORY_LIMIT);
    JS_SetMaxStackSize(thread->runtime, WORKER_JS_STACK_BYTES);
    JS_UpdateStackTop(thread->runtime);
    JS_SetInterruptHandler(thread->runtime, worker_interrupt, thread);
    JS_SetModuleLoaderFunc(thread->runtime, js_module_normalize, worker_module_load, thread);
    JS_SetHostPromiseRejectionTracker(thread->runtime, track_rejection, thread);
    thread->context = JS_NewContext(thread->runtime);
    if (!thread->context) {
        post_load_failed(thread, "out of memory");
        return;
    }
    JSContext *context = thread->context;
    thread->hooks = JS_UNDEFINED;
    js_clone_realm_init(&thread->clone, context, thread->arena);
    if (install_scope(thread) != 0) {
        post_load_failed(thread, "the worker global scope did not start");
        return;
    }
    char *source = NULL;
    size_t source_length = 0;
    if (thread->has_script) {
        source = (char *)thread->script;
        source_length = thread->script_length;
        thread->script = NULL;
    } else {
        char reason[300];
        source = fetch_script(thread, thread->url, &source_length, reason, sizeof reason, thread->module);
        if (!source) {
            if (!terminating(mailbox))
                post_load_failed(thread, reason);
            return;
        }
    }
    // A script that does not parse never started: the page hears a plain `error` Event, as for
    // one that did not load (HTML "run a worker"); a module whose import fails to load or parse
    // is the same. What throws while running is an ErrorEvent.
    JSValue compiled = JS_Eval(context, source, source_length, thread->url,
                               (thread->module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) | JS_EVAL_FLAG_COMPILE_ONLY);
    free(source);
    if (JS_IsException(compiled)) {
        JSValue exception = JS_GetException(context);
        size_t length = 0;
        char *text = js_display_string(context, thread->arena, exception, &length);
        JS_FreeValue(context, exception);
        char reason[400];
        snprintf(reason, sizeof reason, "%.*s", text ? (int)(strcspn(text, "\n") < 380 ? strcspn(text, "\n") : 380) : 8, text ? text : "no parse");
        if (!terminating(mailbox))
            post_load_failed(thread, reason);
        return;
    }
    if (thread->module) {
        js_set_import_meta_url(context, JS_VALUE_GET_PTR(compiled), thread->url);
        // Links and evaluates; a throw in the module body is the promise's rejection.
        JSValue promise = JS_EvalFunction(context, compiled);
        if (JS_IsException(promise)) {
            report_exception(thread);
        } else {
            run_jobs(thread);
            if (JS_PromiseState(context, promise) == JS_PROMISE_REJECTED) {
                JS_Throw(context, JS_PromiseResult(context, promise));
                report_exception(thread);
            }
            JS_FreeValue(context, promise);
        }
    } else {
        JSValue result = JS_EvalFunction(context, compiled);
        if (JS_IsException(result))
            report_exception(thread);
        JS_FreeValue(context, result);
    }
    run_jobs(thread);
    // The event loop: records from the page (messages, network answers) and timers, until
    // close() or the page lets go.
    RecordQueue batch;
    memset(&batch, 0, sizeof batch);
    while (!thread->closing && !terminating(mailbox)) {
        if (thread->held.length > 0) {
            batch = thread->held;
            memset(&thread->held, 0, sizeof thread->held);
        } else {
            int64_t delay = next_timer_delay(thread);
            pthread_mutex_lock(&mailbox->lock);
            if (delay != 0) {
                int64_t deadline = delay > 0 ? js_monotonic_ms() + delay : 0;
                while (mailbox->to_worker.length == 0 && !mailbox->terminating && !mailbox->children_posted) {
                    if (delay < 0) {
                        pthread_cond_wait(&mailbox->posted, &mailbox->lock);
                        continue;
                    }
                    int64_t now = js_monotonic_ms();
                    if (now >= deadline)
                        break;
                    struct timespec until;
                    clock_gettime(CLOCK_REALTIME, &until);
                    int64_t wait_ms = deadline - now;
                    until.tv_sec += (time_t)(wait_ms / 1000);
                    until.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
                    if (until.tv_nsec >= 1000000000L) {
                        until.tv_sec++;
                        until.tv_nsec -= 1000000000L;
                    }
                    pthread_cond_timedwait(&mailbox->posted, &mailbox->lock, &until);
                }
            }
            batch = mailbox->to_worker;
            memset(&mailbox->to_worker, 0, sizeof mailbox->to_worker);
            mailbox->children_posted = 0;
            pthread_mutex_unlock(&mailbox->lock);
        }
        size_t at = 0;
        RecordHeader header;
        const uint8_t *payload;
        while (!thread->closing && !terminating(mailbox) && record_at(&batch, at, &header, &payload)) {
            handle_record(thread, &header, payload);
            at += record_size(header.length);
        }
        free(batch.bytes);
        memset(&batch, 0, sizeof batch);
        if (thread->children.count > 0)
            poll_children(thread);
        run_timers(thread);
    }
}

static void *worker_main(void *argument)
{
    WorkerThread *thread = argument;
    worker_run(thread);
    // Ended: the page drops its Worker from its list of live ones. Then everything this thread
    // made goes at once (the runtime and context live in the arena, as a page's do).
    post_to_page(thread, TO_PAGE_ENDED, NULL, NULL, 0);
    JsProcess *process = thread->process;
    children_gone(thread);
    if (thread->arena)
        arena_destroy(thread->arena);
    mailbox_release(thread->mailbox);
    if (thread->parent_mailbox)
        mailbox_release(thread->parent_mailbox);
    free(thread->held.bytes);
    free(thread->script);
    free(thread->url);
    free(thread->name);
    free(thread->environment);
    free(thread);
    pthread_mutex_lock(&process->worker_lock);
    process->workers_live--;
    pthread_cond_broadcast(&process->worker_ended);
    pthread_mutex_unlock(&process->worker_lock);
    return NULL;
}

// ---- owners: a page (core thread) or a parent worker (its own thread) ----------------------------------
//
// A worker's handle lives with whoever said `new Worker`: a page's realm (JsPage.workers, on the
// core thread) or a worker (WorkerThread.children, on that worker's thread: nested workers). Start,
// post and terminate are the same for both. What differs is where a worker's records end up: a page
// puts them in its tab's console and request list; a parent worker passes them up as its own (its
// requests under ids of its own, which it maps back when the answers come down).

void js_process_set_wake(JsProcess *process, void (*wake)(void *opaque), void *opaque)
{
    process->wake = wake;
    process->wake_opaque = opaque;
}

void js_workers_process_wait(JsProcess *process)
{
    pthread_mutex_lock(&process->worker_lock);
    while (process->workers_live > 0)
        pthread_cond_wait(&process->worker_ended, &process->worker_lock);
    pthread_mutex_unlock(&process->worker_lock);
}

typedef struct WorkerOwner {
    JsPage *page;          // exactly one of the two
    WorkerThread *thread;
    WorkerHandles *handles;
    Arena *arena;          // where handles grow
    CloneRealm *clone;
    JsProcess *process;
} WorkerOwner;

static int owner_of(JSContext *context, WorkerOwner *owner)
{
    memset(owner, 0, sizeof *owner);
    JsPage *page = JS_GetContextOpaque(context);
    if (page) {
        owner->page = page;
        owner->handles = &page->workers;
        owner->arena = page->document->arena;
        owner->clone = &page->clone;
        owner->process = page->tab->process;
        return 1;
    }
    WorkerThread *thread = thread_of(context);
    if (!thread)
        return 0;
    owner->thread = thread;
    owner->handles = &thread->children;
    owner->arena = thread->arena;
    owner->clone = &thread->clone;
    owner->process = thread->process;
    return 1;
}

static JsWorker *worker_by_id(WorkerHandles *handles, uint32_t id)
{
    for (uint32_t index = 0; index < handles->count; index++) {
        if (handles->items[index].id == id)
            return &handles->items[index];
    }
    return NULL;
}

// The handle lets go: the thread is told to stop (if it has not ended) and the handle forgets the
// mailbox. Records not yet taken are dropped with it. tab: a page's worker (its tab counts them).
static void handle_release(JsWorker *worker, JsTab *tab)
{
    WorkerMailbox *mailbox = worker->mailbox;
    if (!mailbox)
        return;
    pthread_mutex_lock(&mailbox->lock);
    __atomic_store_n(&mailbox->terminating, 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&mailbox->posted);
    pthread_mutex_unlock(&mailbox->lock);
    mailbox_release(mailbox);
    worker->mailbox = NULL;
    if (tab && tab->live_workers > 0)
        tab->live_workers--;
}

void js_workers_page_gone(JsPage *page)
{
    for (uint32_t index = 0; index < page->workers.count; index++)
        handle_release(&page->workers.items[index], page->tab);
}

// A parent worker ends: its children are told to stop, and its forwarded requests are forgotten.
static void children_gone(WorkerThread *thread)
{
    for (uint32_t index = 0; index < thread->children.count; index++)
        handle_release(&thread->children.items[index], NULL);
    thread->forwarded_count = 0;
}

static void refuse_start(WorkerOwner *owner, const char *line)
{
    if (owner->page)
        js_console_append(owner->page->tab, line, strlen(line));
    else
        post_console(owner->thread, line, strlen(line), 0);
}

// native.workerStart(url, bytes, module, name, credentials) -> id, or 0 when no worker could start
// (the Worker object fires error; the console line is said here).
JSValue js_native_worker_start(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerOwner owner;
    if (!owner_of(context, &owner) || argument_count < 5)
        return JS_ThrowTypeError(context, "workerStart: bad arguments");
    JsProcess *process = owner.process;
    // Workers off for this site (#86): the prelude left `Worker` undefined; a script that kept
    // the native start anyway gets nothing either.
    if (owner.page && !owner.page->workers_allowed) {
        refuse_start(&owner, "Worker not started: Web Workers are off for this site\n");
        return JS_NewUint32(context, 0);
    }
    if (owner.page && owner.page->tab->live_workers >= WORKER_LIMIT_PER_TAB) {
        char line[160];
        snprintf(line, sizeof line, "Worker not started: this tab already runs %d workers (the limit)\n", WORKER_LIMIT_PER_TAB);
        refuse_start(&owner, line);
        return JS_NewUint32(context, 0);
    }
    if (owner.thread) {
        pthread_mutex_lock(&process->worker_lock);
        int live = process->workers_live;
        pthread_mutex_unlock(&process->worker_lock);
        if (live >= WORKER_LIMIT_NESTED_TOTAL) {
            char line[160];
            snprintf(line, sizeof line, "Worker not started: %d worker threads already run in this browser (the limit for nested ones)\n",
                     WORKER_LIMIT_NESTED_TOTAL);
            refuse_start(&owner, line);
            return JS_NewUint32(context, 0);
        }
    }
    WorkerHandles *handles = owner.handles;
    if (handles->count == handles->capacity) {
        uint32_t capacity = handles->capacity ? handles->capacity * 2 : 4;
        JsWorker *grown = arena_resize(owner.arena, handles->items, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        handles->items = grown;
        handles->capacity = capacity;
    }
    WorkerThread *thread = calloc(1, sizeof *thread);
    WorkerMailbox *mailbox = calloc(1, sizeof *mailbox);
    const char *url = JS_ToCString(context, arguments[0]);
    const char *name = url ? JS_ToCString(context, arguments[3]) : NULL;
    int failed = !thread || !mailbox || !url || !name;
    char *shown_url = NULL;
    char *shown_name = NULL;
    if (!failed) {
        thread->url = strdup(url);
        thread->name = strdup(name);
        failed = !thread->url || !thread->name;
        const char *environment = owner.page ? owner.page->environment : owner.thread->environment;
        if (!failed && environment) {
            thread->environment = strdup(environment);
            failed = !thread->environment;
        }
        shown_url = arena_alloc(owner.arena, strlen(url) + 1);
        shown_name = arena_alloc(owner.arena, strlen(name) + 1);
        if (shown_url)
            memcpy(shown_url, url, strlen(url) + 1);
        if (shown_name)
            memcpy(shown_name, name, strlen(name) + 1);
    }
    if (!failed && !JS_IsNull(arguments[1]) && !JS_IsUndefined(arguments[1])) {
        int present;
        thread->script = value_bytes(context, arguments[1], &thread->script_length, &present);
        thread->has_script = 1;
        failed = !thread->script;
    }
    JS_FreeCString(context, url);
    JS_FreeCString(context, name);
    if (failed) {
        if (thread) {
            free(thread->url);
            free(thread->name);
            free(thread->environment);
            free(thread->script);
        }
        free(thread);
        free(mailbox);
        arena_release(owner.arena, shown_url);
        arena_release(owner.arena, shown_name);
        return JS_ThrowOutOfMemory(context);
    }
    thread->module = JS_ToBool(context, arguments[2]) > 0;
    thread->credentials = JS_ToBool(context, arguments[4]) > 0;
    thread->process = process;
    thread->mailbox = mailbox;
    thread->next_timer_id = 1;
    thread->start_ms = js_process_now(process);
    thread->time_origin = (double)js_wall_clock_ms();
    pthread_mutex_init(&mailbox->lock, NULL);
    pthread_cond_init(&mailbox->posted, NULL);
    mailbox->references = 2;
    mailbox->process = process;
    // A nested worker wakes its parent's thread, so it keeps the parent's mailbox until it ends.
    if (owner.thread) {
        WorkerMailbox *parent = owner.thread->mailbox;
        pthread_mutex_lock(&parent->lock);
        parent->references++;
        pthread_mutex_unlock(&parent->lock);
        thread->parent_mailbox = parent;
    }
    pthread_mutex_lock(&process->worker_lock);
    process->workers_live++;
    pthread_mutex_unlock(&process->worker_lock);
    // The thread owns thread from pthread_create on (and may free it at once): what the handle
    // keeps is read before.
    uint8_t module = (uint8_t)thread->module;
    int64_t started_ms = thread->start_ms;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, WORKER_STACK_BYTES);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t handle;
    int started = pthread_create(&handle, &attributes, worker_main, thread) == 0;
    pthread_attr_destroy(&attributes);
    if (!started) {
        pthread_mutex_lock(&process->worker_lock);
        process->workers_live--;
        pthread_mutex_unlock(&process->worker_lock);
        if (thread->parent_mailbox)
            mailbox_release(thread->parent_mailbox);
        pthread_mutex_destroy(&mailbox->lock);
        pthread_cond_destroy(&mailbox->posted);
        free(mailbox);
        free(thread->url);
        free(thread->name);
        free(thread->environment);
        free(thread->script);
        free(thread);
        arena_release(owner.arena, shown_url);
        arena_release(owner.arena, shown_name);
        refuse_start(&owner, "Worker not started: the system refused a thread\n");
        return JS_NewUint32(context, 0);
    }
    JsWorker *worker = &handles->items[handles->count++];
    worker->id = ++handles->next_id;
    // A page's worker gets a realm id for its requests' routes (core thread only); a nested one's
    // requests go up as its parent's.
    worker->realm_id = owner.page ? ++process->next_realm_id : 0;
    worker->mailbox = mailbox;
    worker->url = shown_url;
    worker->name = shown_name;
    worker->module = module;
    worker->started_ms = started_ms;
    if (owner.page)
        owner.page->tab->live_workers++;
    return JS_NewUint32(context, worker->id);
}

static void queue_for_worker(WorkerMailbox *mailbox, uint32_t kind, const void *const *parts, const size_t *lengths, int count)
{
    pthread_mutex_lock(&mailbox->lock);
    if (!mailbox->terminating && queue_append(&mailbox->to_worker, kind, parts, lengths, count) == 0)
        pthread_cond_broadcast(&mailbox->posted);
    pthread_mutex_unlock(&mailbox->lock);
}

// native.workerPost(id, value, transfer): serialized now (a DataCloneError throws here, as it
// does in browsers), queued for the worker. Nothing is queued once the worker was let go.
JSValue js_native_worker_post(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerOwner owner;
    uint32_t id;
    if (!owner_of(context, &owner) || argument_count < 2 || JS_ToUint32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    size_t length = 0;
    uint8_t *bytes = js_clone_serialize(context, owner.clone, arguments[1], argument_count > 2 ? arguments[2] : JS_UNDEFINED, &length);
    if (!bytes)
        return JS_EXCEPTION;
    JsWorker *worker = worker_by_id(owner.handles, id);
    if (worker && worker->mailbox) {
        const void *parts[1] = {bytes};
        size_t lengths[1] = {length};
        queue_for_worker(worker->mailbox, TO_WORKER_MESSAGE, parts, lengths, 1);
    }
    free(bytes);
    return JS_UNDEFINED;
}

JSValue js_native_worker_terminate(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    WorkerOwner owner;
    uint32_t id;
    if (!owner_of(context, &owner) || argument_count < 1 || JS_ToUint32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    JsWorker *worker = worker_by_id(owner.handles, id);
    if (worker)
        handle_release(worker, owner.page ? owner.page->tab : NULL);
    return JS_UNDEFINED;
}

// A network answer (or a piece of one) for a request a worker made: into its mailbox.
static void answer_worker(WorkerMailbox *mailbox, uint32_t local, int status, const char *url, size_t url_length, const char *headers,
                          size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length, int last)
{
    if (!mailbox)
        return;
    AnswerRecord record = {local, status, (uint32_t)last, error != NULL,
                           {(uint32_t)url_length, (uint32_t)headers_length, (uint32_t)body_length, (uint32_t)error_length}};
    const void *parts[5] = {&record, url, headers, body, error};
    size_t lengths[5] = {sizeof record, url_length, headers_length, body_length, error ? error_length : 0};
    queue_for_worker(mailbox, TO_WORKER_ANSWER, parts, lengths, 5);
}

static JsWorker *worker_by_realm(JsPage *page, uint32_t realm)
{
    for (uint32_t index = 0; index < page->workers.count; index++) {
        if (page->workers.items[index].realm_id == realm)
            return &page->workers.items[index];
    }
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsWorker *found = worker_by_realm(page->frames[index], realm);
        if (found)
            return found;
    }
    return NULL;
}

int js_worker_deliver_net(JsPage *top, uint32_t realm, uint32_t local, int status, const char *url, size_t url_length, const char *headers,
                          size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length, int last)
{
    JsWorker *worker = worker_by_realm(top, realm);
    if (!worker)
        return 0;
    answer_worker(worker->mailbox, local, status, url ? url : "", url ? url_length : 0, headers ? headers : "", headers ? headers_length : 0,
                  body ? body : "", body ? body_length : 0, error, error_length, last);
    return 1;
}

// A request record's four byte runs (method, url, headers, body), checked against its length.
static int request_fields(const uint8_t *payload, uint32_t length, RequestRecord *record, const uint8_t **runs)
{
    if (length < sizeof *record)
        return -1;
    memcpy(record, payload, sizeof *record);
    size_t total = sizeof *record;
    for (int index = 0; index < 4; index++) {
        runs[index] = payload + total;
        total += record->lengths[index];
    }
    return total > length ? -1 : 0;
}

// A worker's request joins its owner page's list, numbered by the top page like the page's own;
// js_web.c pack_net_requests records the route back to the worker.
static void queue_worker_request(JsPage *page, JsWorker *worker, const uint8_t *payload, uint32_t length)
{
    RequestRecord record;
    const uint8_t *runs[4];
    if (request_fields(payload, length, &record, runs) != 0)
        return;
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    NetRequest *request = &page->net_requests[page->net_request_count];
    memset(request, 0, sizeof *request);
    char **fields[4] = {&request->method, &request->url, &request->headers, &request->body};
    uint32_t *field_lengths[4] = {&request->method_length, &request->url_length, &request->headers_length, &request->body_length};
    for (int index = 0; index < 4; index++) {
        uint32_t size = record.lengths[index];
        if (index == 3 && !record.has_body)
            continue;
        char *copy = arena_alloc(page->document->arena, size ? size : 1);
        if (!copy)
            return;
        memcpy(copy, runs[index], size);
        *fields[index] = copy;
        *field_lengths[index] = size;
    }
    request->credentials = (uint8_t)(record.flags & 1);
    request->stream = (uint8_t)((record.flags >> 1) & 1);
    request->worker_realm = worker->realm_id;
    request->worker_id = record.id;
    JsPage *top = page;
    while (top->parent)
        top = top->parent;
    request->id = ++top->next_net_id;
    page->net_request_count++;
    page->requests.wants_frame = 1;
}

// The worker no longer wants a streamed request: the core is told by the id it knows.
static void queue_worker_cancel(JsPage *page, JsWorker *worker, uint32_t local)
{
    JsPage *top = page;
    while (top->parent)
        top = top->parent;
    for (uint32_t index = 0; index < top->net_route_count; index++) {
        NetRoute *route = &top->net_routes[index];
        if (route->realm != worker->realm_id || route->local != local)
            continue;
        uint32_t id = route->id;
        *route = top->net_routes[--top->net_route_count];
        if (page->net_request_count == page->net_request_capacity) {
            uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
            NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
            if (!grown)
                return;
            page->net_requests = grown;
            page->net_request_capacity = capacity;
        }
        NetRequest *request = &page->net_requests[page->net_request_count++];
        memset(request, 0, sizeof *request);
        request->id = id;
        request->cancel = 1;
        page->requests.wants_frame = 1;
        return;
    }
}

// hooks.worker(id, kind, a, b, c, d) in the owner page; its return value (for 'errorcheck': was the
// error cancelled) or JS_UNDEFINED.
static JSValue call_page_hook(JsPage *page, int argument_count, JSValue *arguments)
{
    JSContext *context = page->context;
    JSValue result = JS_UNDEFINED;
    if (JS_IsObject(page->hooks)) {
        JSValue hook = JS_GetPropertyStr(context, page->hooks, "worker");
        if (JS_IsFunction(context, hook)) {
            result = JS_Call(context, hook, JS_UNDEFINED, argument_count, (JSValueConst *)arguments);
            if (JS_IsException(result)) {
                js_report_exception(page, "Uncaught ");
                result = JS_UNDEFINED;
            }
        }
        JS_FreeValue(context, hook);
    }
    for (int index = 0; index < argument_count; index++)
        JS_FreeValue(context, arguments[index]);
    return result;
}

static int error_fields(const RecordHeader *header, const uint8_t *payload, ErrorRecord *record, const char **message, const char **filename)
{
    if (header->length < sizeof *record)
        return -1;
    memcpy(record, payload, sizeof *record);
    if (sizeof *record + (size_t)record->lengths[0] + record->lengths[1] > header->length)
        return -1;
    *message = (const char *)payload + sizeof *record;
    *filename = *message + record->lengths[0];
    return 0;
}

// One record from a worker, on the core thread, in the owner page's realm.
static void handle_page_record(JsPage *page, JsWorker *worker, const RecordHeader *header, const uint8_t *payload)
{
    JSContext *context = page->context;
    JsTab *tab = page->tab;
    uint32_t id = worker->id;
    switch (header->kind) {
    case TO_PAGE_MESSAGE: {
        JSValue value = js_clone_deserialize(context, &page->clone, payload, header->length);
        if (JS_IsException(value)) {
            JS_FreeValue(context, JS_GetException(context));
            JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "messageerror")};
            JS_FreeValue(context, call_page_hook(page, 2, arguments));
        } else {
            JSValue arguments[3] = {JS_NewUint32(context, id), JS_NewString(context, "message"), value};
            JS_FreeValue(context, call_page_hook(page, 3, arguments));
        }
        break;
    }
    case TO_PAGE_ERROR: {
        ErrorRecord record;
        const char *message;
        const char *filename;
        if (error_fields(header, payload, &record, &message, &filename) != 0)
            break;
        JSValue arguments[6] = {JS_NewUint32(context, id), JS_NewString(context, "error"), JS_NewStringLen(context, message, record.lengths[0]),
                                JS_NewStringLen(context, filename, record.lengths[1]), JS_NewUint32(context, record.lineno),
                                JS_NewUint32(context, record.colno)};
        JS_FreeValue(context, call_page_hook(page, 6, arguments));
        // Microtasks run after the listeners, as they would after each callback in a browser: a
        // promise reaction that calls preventDefault() still cancels the event.
        js_run_pending_jobs(page);
        JSValue check[2] = {JS_NewUint32(context, id), JS_NewString(context, "errorcheck")};
        JSValue cancelled = call_page_hook(page, 2, check);
        // Cancelled neither at the Worker nor at the window: an uncaught error of this page, from
        // the worker's script (console and error log).
        if (JS_ToBool(context, cancelled) <= 0) {
            char source[600];
            int written = snprintf(source, sizeof source, "%.*s:%u:%u", (int)(record.lengths[1] > 500 ? 500 : record.lengths[1]), filename, record.lineno,
                                   record.colno);
            // The worker's message already reads "Uncaught ..." (as Chrome's does).
            static const char marker[] = " (in worker)\n    at ";
            js_console_append(tab, message, record.lengths[0]);
            js_console_append(tab, marker, sizeof marker - 1);
            if (written > 0)
                js_console_append(tab, source, (size_t)written < sizeof source ? (size_t)written : sizeof source - 1);
            js_console_append(tab, "\n", 1);
            error_log_add(ERROR_JS_UNCAUGHT, tab->id, page->url, page->url_length, message, record.lengths[0], source,
                          written > 0 ? strlen(source) : 0);
        }
        JS_FreeValue(context, cancelled);
        break;
    }
    case TO_PAGE_LOAD_FAILED: {
        js_console_append(tab, (const char *)payload, header->length);
        js_console_append(tab, "\n", 1);
        JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "loadfailed")};
        JS_FreeValue(context, call_page_hook(page, 2, arguments));
        break;
    }
    case TO_PAGE_CONSOLE: {
        ConsoleRecord record;
        if (header->length < sizeof record)
            break;
        memcpy(&record, payload, sizeof record);
        const char *text = (const char *)payload + sizeof record;
        size_t length = header->length - sizeof record;
        js_console_append(tab, text, length);
        if (record.is_error) {
            size_t first_line = 0;
            while (first_line < length && text[first_line] != '\n')
                first_line++;
            error_log_add(ERROR_JS_CONSOLE_ERROR, tab->id, page->url, page->url_length, text, first_line, NULL, 0);
        }
        break;
    }
    case TO_PAGE_REQUEST:
        queue_worker_request(page, worker, payload, header->length);
        break;
    case TO_PAGE_CANCEL: {
        uint32_t local;
        if (header->length >= sizeof local) {
            memcpy(&local, payload, sizeof local);
            queue_worker_cancel(page, worker, local);
        }
        break;
    }
    case TO_PAGE_ENDED: {
        handle_release(worker, tab);
        JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "ended")};
        JS_FreeValue(context, call_page_hook(page, 2, arguments));
        break;
    }
    default:
        break;
    }
}

static int poll_page_workers(JsPage *page)
{
    int handled = 0;
    for (uint32_t index = 0; index < page->workers.count; index++) {
        if (!page->workers.items[index].mailbox)
            continue;
        WorkerMailbox *mailbox = page->workers.items[index].mailbox;
        pthread_mutex_lock(&mailbox->lock);
        RecordQueue batch = mailbox->to_page;
        memset(&mailbox->to_page, 0, sizeof mailbox->to_page);
        pthread_mutex_unlock(&mailbox->lock);
        if (batch.length == 0) {
            free(batch.bytes);
            continue;
        }
        js_budget_begin(page, page->tab->process->time_budget_ms);
        size_t at = 0;
        RecordHeader header;
        const uint8_t *payload;
        // The handle can let go mid-batch (a handler calls terminate(), or ENDED): its remaining
        // records go with it. The array can move while a handler starts another worker, so the
        // handle is looked up again for each record.
        while (record_at(&batch, at, &header, &payload)) {
            JsWorker *worker = &page->workers.items[index];
            if (!worker->mailbox)
                break;
            handle_page_record(page, worker, &header, payload);
            js_run_pending_jobs(page);
            at += record_size(header.length);
            handled++;
        }
        js_budget_end(page);
        free(batch.bytes);
    }
    for (uint32_t index = 0; index < page->frame_count; index++) {
        if (page->frames[index]->context)
            handled += poll_page_workers(page->frames[index]);
    }
    return handled;
}

int js_tab_poll_workers(JsTab *tab)
{
    if (!tab->page)
        return 0;
    return poll_page_workers(tab->page);
}

// ---- a parent worker's children (the parent's thread) --------------------------------------------------

static JSValue call_worker_hook(WorkerThread *thread, int argument_count, JSValue *arguments)
{
    JSContext *context = thread->context;
    JSValue result = JS_UNDEFINED;
    JSValue hook = JS_GetPropertyStr(context, thread->hooks, "worker");
    if (JS_IsFunction(context, hook)) {
        result = JS_Call(context, hook, JS_UNDEFINED, argument_count, (JSValueConst *)arguments);
        if (JS_IsException(result)) {
            report_exception(thread);
            result = JS_UNDEFINED;
        }
    }
    JS_FreeValue(context, hook);
    for (int index = 0; index < argument_count; index++)
        JS_FreeValue(context, arguments[index]);
    return result;
}

static void forget_forwarded(WorkerThread *thread, uint32_t index)
{
    thread->forwarded[index] = thread->forwarded[--thread->forwarded_count];
}

// A child's request goes up as this worker's own, under an id of this worker's; the answer comes
// down by forward_answer.
static void forward_request(WorkerThread *thread, JsWorker *child, const uint8_t *payload, uint32_t length)
{
    RequestRecord record;
    const uint8_t *runs[4];
    if (request_fields(payload, length, &record, runs) != 0)
        return;
    if (thread->forwarded_count == thread->forwarded_capacity) {
        uint32_t capacity = thread->forwarded_capacity ? thread->forwarded_capacity * 2 : 8;
        ForwardedRequest *grown = arena_resize(thread->arena, thread->forwarded, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;  // that request is never answered; the child's fetch waits like a lost one
        thread->forwarded = grown;
        thread->forwarded_capacity = capacity;
    }
    uint32_t id = ++thread->next_request_id;
    thread->forwarded[thread->forwarded_count++] = (ForwardedRequest){id, child->id, record.id};
    post_request(thread, id, record.flags, (const char *)runs[0], record.lengths[0], (const char *)runs[1], record.lengths[1], (const char *)runs[2],
                 record.lengths[2], runs[3], record.lengths[3], (int)record.has_body);
}

// An answer under a forwarded id: down to the child under the child's id. 1 when it was one.
static int forward_answer(WorkerThread *thread, const RecordHeader *header, const uint8_t *payload)
{
    AnswerRecord answer;
    memcpy(&answer, payload, sizeof answer);
    for (uint32_t index = 0; index < thread->forwarded_count; index++) {
        ForwardedRequest *forwarded = &thread->forwarded[index];
        if (forwarded->id != answer.id)
            continue;
        JsWorker *child = worker_by_id(&thread->children, forwarded->child);
        if (child && child->mailbox) {
            AnswerRecord renamed = answer;
            renamed.id = forwarded->child_request;
            const void *parts[2] = {&renamed, payload + sizeof answer};
            size_t lengths[2] = {sizeof renamed, header->length - sizeof answer};
            queue_for_worker(child->mailbox, TO_WORKER_ANSWER, parts, lengths, 2);
        }
        if (answer.last)
            forget_forwarded(thread, index);
        return 1;
    }
    return 0;
}

static void handle_child_record(WorkerThread *thread, JsWorker *child, const RecordHeader *header, const uint8_t *payload)
{
    JSContext *context = thread->context;
    uint32_t id = child->id;
    switch (header->kind) {
    case TO_PAGE_MESSAGE: {
        JSValue value = js_clone_deserialize(context, &thread->clone, payload, header->length);
        if (JS_IsException(value)) {
            JS_FreeValue(context, JS_GetException(context));
            JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "messageerror")};
            JS_FreeValue(context, call_worker_hook(thread, 2, arguments));
        } else {
            JSValue arguments[3] = {JS_NewUint32(context, id), JS_NewString(context, "message"), value};
            JS_FreeValue(context, call_worker_hook(thread, 3, arguments));
        }
        break;
    }
    case TO_PAGE_ERROR: {
        ErrorRecord record;
        const char *message;
        const char *filename;
        if (error_fields(header, payload, &record, &message, &filename) != 0)
            break;
        JSValue arguments[6] = {JS_NewUint32(context, id), JS_NewString(context, "error"), JS_NewStringLen(context, message, record.lengths[0]),
                                JS_NewStringLen(context, filename, record.lengths[1]), JS_NewUint32(context, record.lineno),
                                JS_NewUint32(context, record.colno)};
        JS_FreeValue(context, call_worker_hook(thread, 6, arguments));
        run_jobs(thread);
        JSValue check[2] = {JS_NewUint32(context, id), JS_NewString(context, "errorcheck")};
        JSValue cancelled = call_worker_hook(thread, 2, check);
        // Not cancelled at the Worker nor at this worker's global: it goes up as this worker's own.
        if (JS_ToBool(context, cancelled) <= 0)
            post_error(thread, message, record.lengths[0], filename, record.lengths[1], record.lineno, record.colno);
        JS_FreeValue(context, cancelled);
        break;
    }
    case TO_PAGE_LOAD_FAILED: {
        char line[700];
        int written = snprintf(line, sizeof line, "%.*s\n", (int)(header->length > 680 ? 680 : header->length), (const char *)payload);
        if (written > 0)
            post_console(thread, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1, 0);
        JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "loadfailed")};
        JS_FreeValue(context, call_worker_hook(thread, 2, arguments));
        break;
    }
    case TO_PAGE_CONSOLE: {
        const void *parts[1] = {payload};
        size_t lengths[1] = {header->length};
        post_to_page(thread, TO_PAGE_CONSOLE, parts, lengths, 1);
        break;
    }
    case TO_PAGE_REQUEST:
        forward_request(thread, child, payload, header->length);
        break;
    case TO_PAGE_CANCEL: {
        uint32_t local;
        if (header->length < sizeof local)
            break;
        memcpy(&local, payload, sizeof local);
        for (uint32_t index = 0; index < thread->forwarded_count; index++) {
            if (thread->forwarded[index].child != id || thread->forwarded[index].child_request != local)
                continue;
            uint32_t up = thread->forwarded[index].id;
            forget_forwarded(thread, index);
            const void *parts[1] = {&up};
            size_t lengths[1] = {sizeof up};
            post_to_page(thread, TO_PAGE_CANCEL, parts, lengths, 1);
            break;
        }
        break;
    }
    case TO_PAGE_ENDED: {
        handle_release(child, NULL);
        for (uint32_t index = thread->forwarded_count; index > 0; index--) {
            if (thread->forwarded[index - 1].child == id)
                forget_forwarded(thread, index - 1);
        }
        JSValue arguments[2] = {JS_NewUint32(context, id), JS_NewString(context, "ended")};
        JS_FreeValue(context, call_worker_hook(thread, 2, arguments));
        break;
    }
    default:
        break;
    }
}

// What the children posted since the last look, each record a task of this worker.
static void poll_children(WorkerThread *thread)
{
    for (uint32_t index = 0; index < thread->children.count; index++) {
        WorkerMailbox *mailbox = thread->children.items[index].mailbox;
        if (!mailbox)
            continue;
        pthread_mutex_lock(&mailbox->lock);
        RecordQueue batch = mailbox->to_page;
        memset(&mailbox->to_page, 0, sizeof mailbox->to_page);
        pthread_mutex_unlock(&mailbox->lock);
        size_t at = 0;
        RecordHeader header;
        const uint8_t *payload;
        while (!thread->closing && !terminating(thread->mailbox) && record_at(&batch, at, &header, &payload)) {
            JsWorker *child = &thread->children.items[index];
            if (!child->mailbox)
                break;
            handle_child_record(thread, child, &header, payload);
            run_jobs(thread);
            at += record_size(header.length);
        }
        free(batch.bytes);
    }
}

// ---- about:workers (#84): what the page side can see, read-only ------------------------------

uint32_t js_tab_workers(JsTab *tab, JsWorkerReport *reports, uint32_t capacity)
{
    uint32_t count = 0;
    JsPage *stack[64];
    uint32_t depth = 0;
    if (tab->page)
        stack[depth++] = tab->page;
    while (depth > 0) {
        JsPage *page = stack[--depth];
        for (uint32_t index = 0; index < page->workers.count; index++, count++) {
            if (count >= capacity)
                continue;
            const JsWorker *worker = &page->workers.items[index];
            JsWorkerReport *report = &reports[count];
            memset(report, 0, sizeof *report);
            report->id = worker->id;
            report->realm = worker->realm_id;
            report->page_realm = page->realm_id;
            report->url = worker->url ? worker->url : "";
            report->name = worker->name ? worker->name : "";
            report->module = worker->module;
            report->started_ms = worker->started_ms;
            WorkerMailbox *mailbox = worker->mailbox;
            if (!mailbox) {
                report->state = JS_WORKER_LET_GO;
                continue;
            }
            // The mailbox lock only: the thread's own state (its arena, its heap, its children)
            // is its thread's, and reading it from here would race.
            pthread_mutex_lock(&mailbox->lock);
            report->to_worker_bytes = mailbox->to_worker.length;
            report->to_page_bytes = mailbox->to_page.length;
            report->state = mailbox->terminating ? JS_WORKER_TERMINATING : JS_WORKER_RUNNING;
            pthread_mutex_unlock(&mailbox->lock);
        }
        for (uint32_t index = 0; index < page->frame_count && depth < 64; index++)
            stack[depth++] = page->frames[index];
    }
    return count;
}

uint32_t js_tab_live_workers(JsTab *tab)
{
    return tab->live_workers;
}

int js_process_worker_threads(JsProcess *process)
{
    pthread_mutex_lock(&process->worker_lock);
    int live = process->workers_live;
    pthread_mutex_unlock(&process->worker_lock);
    return live;
}
