// See js_seam.h and js_page.h for the lifetimes. Everything here runs on the one JS thread.
#include "js_seam.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "error_log.h"
#include "js_page.h"
#include "media_player.h"
#include "os.h"
#include "style.h"
#include "timing.h"
#include "quickjs.h"

// A page that logs in a loop would otherwise grow this until the process dies. Past the
// cap we drop lines and leave one marker, so the user can see output went missing.
#define CONSOLE_CAPACITY_LIMIT (1024 * 1024)

// Promise reactions are run after each evaluation so `Promise.resolve(1).then(console.log)`
// prints. A chain that keeps queueing itself is cut off here and by the time budget.
#define PENDING_JOB_LIMIT 100000

int64_t js_monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int64_t monotonic_clock(void *opaque)
{
    (void)opaque;
    return js_monotonic_ms();
}

int64_t js_process_now(JsProcess *process)
{
    return process->clock(process->clock_opaque);
}

// performance.now()'s clock: the process clock with sub-millisecond precision when it is
// the real monotonic clock, coarsened to 5 us as browsers do. Benchmarks time steps of a
// few ms; whole milliseconds quantised them by up to 50 %. A test clock stays as it is.
double js_process_now_precise(JsProcess *process)
{
    if (process->clock != monotonic_clock)
        return (double)js_process_now(process);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t microseconds = (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
    return (double)(microseconds - microseconds % 5) / 1000.0;
}

// QuickJS-ng after v0.17 (#1802) passes the context, not the runtime; only opaque is used.
static int interrupt_when_over_budget(JSContext *context, void *opaque)
{
    (void)context;
    JsProcess *process = opaque;
    if (process->deadline_ms == 0)
        return 0;
    if (js_monotonic_ms() <= process->deadline_ms)
        return 0;
    process->interrupted = 1;
    return 1;
}

// Layout's way to the document an iframe shows (layout.h): the iframe's live frame page.
static const Document *frame_document_of(const Document *parent, uint32_t iframe)
{
    JsPage *page = parent->script_page;
    if (!page)
        return NULL;
    JsPage *frame = js_dom_frame_of(page, iframe);
    return frame ? frame->document : NULL;
}

JsProcess *js_process_create(void)
{
    layout_set_frame_resolver(frame_document_of);
    JsProcess *process = calloc(1, sizeof *process);
    if (!process)
        return NULL;
    // A script run, a task or a job that is still running this long is a runaway: it is
    // interrupted and reported. 5 s until #93 stopped real work: YouTube's watch page has runs of
    // 2.6, 3.3 and 4.1 s on this 2-core VM under load (a player script evaluated from a string,
    // interrupted once at 5 s), and a phone is slower (not measured). 20 s is about five times
    // the longest measured; the cost is that a real runaway holds the tab's thread that long.
    process->time_budget_ms = 20000;
    // A timer task gets what any task gets. It was 50 ms until milestone 8: that stopped
    // real work (React's first render in a Speedometer frame) on the host.
    process->timer_budget_ms = 20000;
    process->clock = monotonic_clock;
    process->cookies_ready = cookie_jar_init(&process->cookies) == 0;
    pthread_mutex_init(&process->worker_lock, NULL);
    pthread_cond_init(&process->worker_ended, NULL);
    return process;
}

struct CookieJar *js_process_cookies(JsProcess *process)
{
    return process && process->cookies_ready ? &process->cookies : NULL;
}

void js_process_destroy(JsProcess *process)
{
    if (!process)
        return;
    // Worker threads read the prelude's bytecode until they end; their pages have told them to.
    js_workers_process_wait(process);
    pthread_mutex_destroy(&process->worker_lock);
    pthread_cond_destroy(&process->worker_ended);
    script_cache_close(process->script_cache);
    js_web_process_destroy(process);
    media_process_end(process);  // #108: the media thread stops; every page with media is gone by now
    if (process->cookies_ready)
        cookie_jar_destroy(&process->cookies);
    free(process);
}

int js_process_set_script_cache(JsProcess *process, const char *directory, const char *engine_id, uint64_t capacity_bytes)
{
    script_cache_close(process->script_cache);
    process->script_cache = script_cache_open(directory, engine_id, capacity_bytes);
    return process->script_cache ? 0 : -1;
}

void js_process_script_cache_stats(const JsProcess *process, ScriptCacheStats *stats)
{
    script_cache_stats(process->script_cache, stats);
}

const char *js_tab_url(JsTab *tab)
{
    return tab->page && tab->page->url ? tab->page->url : "";
}

struct ScriptCache *js_process_script_cache(JsProcess *process)
{
    return process->script_cache;
}

static uint32_t report_arena(JsArenaReport *reports, uint32_t count, uint32_t capacity, const char *lifetime, const char *name, const Arena *arena,
                             uint32_t realm, size_t outside_bytes)
{
    if (!arena)
        return count;
    if (count < capacity) {
        reports[count].lifetime = lifetime;
        reports[count].name = name;
        reports[count].arena = arena;
        reports[count].realm = realm;
        reports[count].outside_bytes = outside_bytes;
    }
    return count + 1;
}

uint32_t js_process_arenas(JsProcess *process, JsArenaReport *reports, uint32_t capacity)
{
    uint32_t count = 0;
    count = report_arena(reports, count, capacity, "process", "localStorage", process->local_storage.arena, 0, 0);
    if (process->cookies_ready) {
        pthread_mutex_lock(&process->cookies.lock);
        count = report_arena(reports, count, capacity, "process", "cookie jar", process->cookies.arena, 0, 0);
        pthread_mutex_unlock(&process->cookies.lock);
    }
    return count;
}

// The page's own document, then its script-made documents, then its frames, depth first (the
// order js_page_by_realm searches).
uint32_t js_tab_arenas(JsTab *tab, JsArenaReport *reports, uint32_t capacity)
{
    uint32_t count = 0;
    count = report_arena(reports, count, capacity, "tab", "sessionStorage", tab->session_storage.arena, 0, 0);
    count = report_arena(reports, count, capacity, "tab", "geometry scratch (getBoundingClientRect)", tab->box_arena, 0, 0);
    JsPage *stack[64];
    uint32_t depth = 0;
    if (tab->page)
        stack[depth++] = tab->page;
    while (depth > 0) {
        JsPage *page = stack[--depth];
        const char *name = page->parent ? "frame: DOM, JsPage, wrappers" : "page: DOM, JS heap, wrappers, listeners, timers";
        count = report_arena(reports, count, capacity, "page", name, page->document->arena, page->realm_id, page->document->decoded_bytes);
        count = report_arena(reports, count, capacity, "page", "custom properties (style)", style_custom_arena(page->document), page->realm_id, 0);
        for (uint32_t index = 0; index < page->document_count; index++) {
            JsPage *made = page->documents[index];
            count = report_arena(reports, count, capacity, "page", "document made by script", made->document->arena, made->realm_id,
                                 made->document->decoded_bytes);
        }
        for (uint32_t index = 0; index < page->frame_count && depth < 64; index++)
            stack[depth++] = page->frames[index];
    }
    return count;
}

int js_tab_heap(JsTab *tab, JsHeapReport *report)
{
    memset(report, 0, sizeof *report);
    if (!tab->page || !tab->page->runtime)
        return 0;
    JSMemoryUsage usage;
    JS_ComputeMemoryUsage(tab->page->runtime, &usage);
    report->live_bytes = usage.malloc_size;
    report->peak_bytes = (int64_t)tab->page->js_heap.peak_bytes;
    report->limit_bytes = usage.malloc_limit;
    report->object_count = usage.obj_count;
    report->object_bytes = usage.obj_size;
    report->property_bytes = usage.prop_size;
    report->shape_bytes = usage.shape_size;
    report->string_count = usage.str_count;
    report->string_bytes = usage.str_size;
    report->atom_count = usage.atom_count;
    report->atom_bytes = usage.atom_size;
    report->function_count = usage.js_func_count;
    report->function_bytes = usage.js_func_size;
    report->bytecode_bytes = usage.js_func_code_size;
    report->line_table_bytes = usage.js_func_pc2line_size;
    report->array_elements = usage.fast_array_elements;
    report->binary_bytes = usage.binary_object_size;
    return 1;
}

void js_process_set_time_budget_ms(JsProcess *process, int64_t milliseconds)
{
    process->time_budget_ms = milliseconds;
}

void js_process_set_timer_budget_ms(JsProcess *process, int64_t milliseconds)
{
    process->timer_budget_ms = milliseconds;
}

void js_process_set_platform(JsProcess *process, const struct Platform *platform)
{
    process->platform = platform;
}

void js_process_set_autoplay(JsProcess *process, int allowed)
{
    process->media_autoplay = (uint8_t)(allowed != 0);
}

void js_process_set_clock(JsProcess *process, int64_t (*clock)(void *opaque), void *opaque)
{
    process->clock = clock ? clock : monotonic_clock;
    process->clock_opaque = opaque;
}

// How deep page JS may recurse, in bytes of native stack. QuickJS's own default (1 MB) gave
// a React-commit-shaped recursion ~330 fiber levels on the Windows build, where V8 gives ~3700,
// and claude.ai/login's commit overflowed it there (#176). 8 MB gives that shape ~3700 levels on
// Linux and ~2700 on Windows (3.1 KB per level there against 2.3 KB: Win64 frames are bigger);
// the numbers are in NOTES.md. It is half of the 16 MB core thread every skin starts. A cap,
// not a promise: set_stack_limit gives a smaller stack less.
#define PAGE_JS_STACK_BYTES ((size_t)8 << 20)

// The limit counts down from the stack top recorded here, so it follows whichever thread is
// calling (the core thread in the skins, main in the host tests, a JVM thread in the JNI
// tests). Half of what is left below this frame, capped: the other half is for the native
// code page JS calls into (bindings, layout, the regexp and JSON recursion) after the last
// check QuickJS makes. A fixed limit cannot be right for all of them: 1 MB on a 1 MB JVM
// thread ran off its end with SIGSEGV instead of throwing RangeError.
static void set_stack_limit(JSRuntime *runtime)
{
    // A thread's stack never moves, and glibc answers for the main thread by reading
    // /proc/self/maps: ask once per thread.
    static _Thread_local uintptr_t stack_low;
    static _Thread_local int stack_low_asked;
    if (!stack_low_asked) {
        stack_low = os_thread_stack_low();
        stack_low_asked = 1;
    }
    JS_UpdateStackTop(runtime);
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    size_t limit = JS_DEFAULT_STACK_SIZE;
    if (stack_low && here > stack_low) {
        limit = (here - stack_low) / 2;
        if (limit > PAGE_JS_STACK_BYTES)
            limit = PAGE_JS_STACK_BYTES;
    }
    JS_SetMaxStackSize(runtime, limit);
}

void js_budget_begin(JsPage *page, int64_t milliseconds)
{
    if (!page->runtime)
        return;  // a page without JavaScript: nothing to time
    JsProcess *process = page->tab->process;
    set_stack_limit(page->runtime);
    process->interrupted = 0;
    process->deadline_ms = js_monotonic_ms() + milliseconds;
}

void js_budget_end(JsPage *page)
{
    page->tab->process->deadline_ms = 0;
}

// ---- the page arena as QuickJS's allocator --------------------------------------------
//
// QuickJS-ng pools its small objects in 4 KB blocks of its own and asks these functions
// for those blocks and for anything larger, so they see a few hundred calls per page, not
// one per object. Freed blocks go to the arena's free lists and come back to this page;
// nothing is returned to the system before the page ends.

// The opaque is the page's JsHeapCount: live and peak bytes, for about:memory (#93: the page
// limit is set from YouTube's measured high-water mark).
static void heap_grew(JsHeapCount *heap, size_t bytes)
{
    heap->live_bytes += bytes;
    if (heap->live_bytes > heap->peak_bytes)
        heap->peak_bytes = heap->live_bytes;
}

static void *page_js_malloc(void *opaque, size_t size)
{
    JsHeapCount *heap = opaque;
    void *block = arena_alloc(heap->arena, size);
    if (block)
        heap_grew(heap, arena_block_size(block));
    return block;
}

static void *page_js_calloc(void *opaque, size_t count, size_t size)
{
    JsHeapCount *heap = opaque;
    if (size && count > SIZE_MAX / size)
        return NULL;
    void *block = arena_alloc(heap->arena, count * size);
    if (block) {
        memset(block, 0, count * size);
        heap_grew(heap, arena_block_size(block));
    }
    return block;
}

static void page_js_free(void *opaque, void *block)
{
    JsHeapCount *heap = opaque;
    if (!block)
        return;
    heap->live_bytes -= arena_block_size(block);
    arena_release(heap->arena, block);
}

static void *page_js_realloc(void *opaque, void *block, size_t size)
{
    JsHeapCount *heap = opaque;
    if (size == 0) {
        page_js_free(opaque, block);
        return NULL;
    }
    size_t before = block ? arena_block_size(block) : 0;
    void *grown = arena_resize(heap->arena, block, size);
    if (grown && grown != block) {
        heap->live_bytes -= before;
        heap_grew(heap, arena_block_size(grown));
    }
    return grown;
}

static size_t page_js_usable_size(const void *block)
{
    return block ? arena_block_size(block) : 0;
}

static const JSMallocFunctions page_malloc_functions = {
    page_js_calloc, page_js_malloc, page_js_free, page_js_realloc, page_js_usable_size,
};

// A page's JS heap may not grow past this: a runaway page gets out-of-memory exceptions
// instead of taking the app (and every other tab) down with it. Set from YouTube's desktop app,
// the largest page measured (#93, about:memory "JS heap", Linux x86-64): high-water 175.5 MB on a
// watch page loaded directly and played to the end, 205.0 MB for home -> search -> watch -> 19 s
// of playback in one document; 128 MB failed it. The limit is that 205 MB times 1.5, rounded up to
// 32 MB. Longer sessions (more in-app navigations) are not measured. One cap for every platform: a
// page needs the same heap on a phone, and a lower cap there fails the same site; what many tabs
// add up to is not bounded by a per-page cap at all. The arena keeps released blocks on its free
// lists, so the process holds more than this (355 MB of page arenas behind that 205 MB peak).
#define PAGE_JS_MEMORY_LIMIT ((size_t)320 * 1024 * 1024)


// Room for needed bytes (NUL included) in the tab's console buffer; 0 when there is none.
static int console_reserve(JsTab *tab, size_t needed)
{
    if (needed <= tab->console_capacity)
        return 1;
    size_t capacity = tab->console_capacity ? tab->console_capacity : 256;
    while (capacity < needed)
        capacity *= 2;
    char *grown = realloc(tab->console, capacity);
    if (!grown)
        return 0;
    tab->console = grown;
    tab->console_capacity = capacity;
    return 1;
}

static const char console_dropped_marker[] = "[console output dropped: over 1 MB since last read]\n";

void js_console_append(JsTab *tab, const char *bytes, size_t length)
{
    if (tab->console_overflowed)
        return;
    // Room for the marker is held back so the buffer, marker included, stays under the cap.
    if (tab->console_length + length + sizeof console_dropped_marker > CONSOLE_CAPACITY_LIMIT) {
        length = sizeof console_dropped_marker - 1;
        bytes = console_dropped_marker;
        tab->console_overflowed = 1;
    }
    if (!console_reserve(tab, tab->console_length + length + 1))
        return;
    memcpy(tab->console + tab->console_length, bytes, length);
    tab->console_length += length;
    tab->console[tab->console_length] = 0;
}

// Copies a QuickJS string into a page-arena block the caller releases, so every display
// path hands back the same kind of memory regardless of which QuickJS call produced it.
static char *copy_and_release(JSContext *context, Arena *arena, const char *text, size_t length, size_t *out_length)
{
    char *copy = arena_alloc(arena, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
        *out_length = length;
    }
    JS_FreeCString(context, text);
    return copy;
}

// One entry's line while it is being made (malloc'd).
typedef struct ConsoleText {
    char *bytes;
    size_t length;
    size_t capacity;
    int failed;
} ConsoleText;

static void console_text_put(ConsoleText *text, const char *bytes, size_t length)
{
    if (text->failed)
        return;
    size_t needed = text->length + length + 1;
    if (needed > text->capacity) {
        size_t capacity = text->capacity ? text->capacity : 128;
        while (capacity < needed)
            capacity *= 2;
        char *grown = realloc(text->bytes, capacity);
        if (!grown) {
            text->failed = 1;
            return;
        }
        text->bytes = grown;
        text->capacity = capacity;
    }
    memcpy(text->bytes + text->length, bytes, length);
    text->length += length;
    text->bytes[text->length] = 0;
}

static void console_text_put_string(ConsoleText *text, const char *string)
{
    console_text_put(text, string, strlen(string));
}

static void console_drop_exception(JSContext *context)
{
    JSValue discarded = JS_GetException(context);
    JS_FreeValue(context, discarded);
}

// ---- an error's text without running the page's code (#167) ----------------------------
//
// The console may not run page code when nobody looks (#162), and what a frame logged must
// be written before its context goes. An error still has text then: its name and message
// are data properties (own, or Error.prototype's), and its stack sits in the engine's slot
// behind Error.prototype.stack's getter, which is C and reads nothing else. What a getter of
// the page's would say is not known without running it, so such a field is named instead:
// the Turnstile widget's devtools probe is exactly that, an Error whose own name, message
// and stack are getters (logged as '%c%d' and '%c%o'), written "Error [getters: name,
// message, stack]". Proxies are never asked (their traps are page code). The engine's getter
// is recognised by identity with the one the realm had before its first script
// (JsPage.error_stack_getter), so an error from another realm's console reads as a getter.

// 1 found a string (*out, the caller frees it), 0 absent or not a string, -1 a getter (or a
// Proxy) is in the way. trusted_getter, when it is the getter found, is called: it is the
// engine's own.
static int error_field_without_page_code(JSContext *context, JSValueConst error, const char *name, JSValueConst trusted_getter, JSValue *out)
{
    *out = JS_UNDEFINED;
    JSAtom atom = JS_NewAtom(context, name);
    JSValue current = JS_DupValue(context, error);
    int found = 0;
    // Bounded: a prototype chain is finite, but this must not be the thing that spins.
    for (int depth = 0; depth < 64 && JS_IsObject(current); depth++) {
        if (JS_IsProxy(current)) {
            found = -1;
            break;
        }
        JSPropertyDescriptor descriptor;
        int has = JS_GetOwnProperty(context, &descriptor, current, atom);
        if (has < 0) {
            console_drop_exception(context);
            found = -1;
            break;
        }
        if (has > 0) {
            if (!(descriptor.flags & JS_PROP_GETSET)) {
                if (JS_IsString(descriptor.value)) {
                    *out = JS_DupValue(context, descriptor.value);
                    found = 1;
                }
            } else if (JS_IsObject(trusted_getter) && JS_IsObject(descriptor.getter)
                       && JS_VALUE_GET_PTR(descriptor.getter) == JS_VALUE_GET_PTR(trusted_getter)) {
                JSValue value = JS_Call(context, trusted_getter, error, 0, NULL);
                if (JS_IsString(value)) {
                    *out = value;
                    found = 1;
                } else {
                    if (JS_IsException(value))
                        console_drop_exception(context);
                    JS_FreeValue(context, value);
                }
            } else {
                found = -1;
            }
            JS_FreeValue(context, descriptor.value);
            JS_FreeValue(context, descriptor.getter);
            JS_FreeValue(context, descriptor.setter);
            break;
        }
        JSValue prototype = JS_GetPrototype(context, current);
        JS_FreeValue(context, current);
        current = prototype;
    }
    JS_FreeValue(context, current);
    JS_FreeAtom(context, atom);
    return found;
}

// Error.prototype.toString's text from data only, then "[getters: ...]" for the fields that
// are the page's getters, then (with_stack) a newline and the stack. stack_reads_page: the
// stack is read with an ordinary Get (someone is looking, page code may run); otherwise only
// through trusted_getter.
static void console_put_error_without_page_code(ConsoleText *text, JSContext *context, JSValueConst error, int with_stack, int stack_reads_page,
                                                JSValueConst trusted_getter)
{
    JSValue name;
    JSValue message;
    JSValue stack;
    int name_found = error_field_without_page_code(context, error, "name", JS_UNDEFINED, &name);
    int message_found = error_field_without_page_code(context, error, "message", JS_UNDEFINED, &message);
    int stack_found = error_field_without_page_code(context, error, "stack", trusted_getter, &stack);
    // Without the engine's getter to compare with (a worker's display), an inherited stack
    // accessor is the engine's as far as this can tell: only an own one is named.
    if (stack_found < 0 && !JS_IsObject(trusted_getter)) {
        JSAtom atom = JS_NewAtom(context, "stack");
        int own = JS_IsProxy(error) ? 1 : JS_GetOwnProperty(context, NULL, error, atom);
        JS_FreeAtom(context, atom);
        if (own < 0)
            console_drop_exception(context);
        if (own == 0)
            stack_found = 0;
    }
    size_t name_length = 0;
    size_t message_length = 0;
    const char *name_bytes = name_found > 0 ? JS_ToCStringLen(context, &name_length, name) : NULL;
    const char *message_bytes = message_found > 0 ? JS_ToCStringLen(context, &message_length, message) : NULL;
    if (!name_bytes) {
        name_bytes = "Error";
        name_length = 5;
    }
    if (name_length == 0 && message_bytes)
        console_text_put(text, message_bytes, message_length);
    else
        console_text_put(text, name_bytes, name_length);
    if (name_length > 0 && message_bytes && message_length > 0) {
        console_text_put(text, ": ", 2);
        console_text_put(text, message_bytes, message_length);
    }
    if (name_found > 0)
        JS_FreeCString(context, name_bytes);
    if (message_bytes)
        JS_FreeCString(context, message_bytes);
    if (name_found < 0 || message_found < 0 || stack_found < 0) {
        const char *names[3] = { name_found < 0 ? "name" : NULL, message_found < 0 ? "message" : NULL, stack_found < 0 ? "stack" : NULL };
        const char *separator = " [getters: ";
        for (int index = 0; index < 3; index++) {
            if (!names[index])
                continue;
            console_text_put_string(text, separator);
            console_text_put_string(text, names[index]);
            separator = ", ";
        }
        console_text_put_string(text, "]");
    }
    if (with_stack && stack_reads_page) {
        JS_FreeValue(context, stack);
        stack = JS_GetPropertyStr(context, error, "stack");
        if (JS_IsException(stack))
            console_drop_exception(context);
    }
    if (with_stack && JS_IsString(stack)) {
        size_t stack_length = 0;
        const char *stack_bytes = JS_ToCStringLen(context, &stack_length, stack);
        if (stack_bytes) {
            // Trailing newline in the stack would leave a blank line in the console.
            while (stack_length > 0 && stack_bytes[stack_length - 1] == '\n')
                stack_length--;
            if (stack_length > 0) {
                console_text_put(text, "\n", 1);
                console_text_put(text, stack_bytes, stack_length);
            }
            JS_FreeCString(context, stack_bytes);
        } else {
            console_drop_exception(context);
        }
    }
    JS_FreeValue(context, name);
    JS_FreeValue(context, message);
    JS_FreeValue(context, stack);
}

// The engine's stack getter of the realm that owns context (NULL opaque: none, the page is gone).
static JSValueConst realm_error_stack_getter(JSContext *context)
{
    JsPage *page = JS_GetContextOpaque(context);
    return page ? page->error_stack_getter : JS_UNDEFINED;
}

// Display form of a value, shared by console.log and the console line's result. Strings
// print raw; plain objects and arrays print as JSON because "[object Object]" tells the
// user nothing; errors print as "Name: message" then the stack. Returns a block in arena
// (the page's) that the caller releases, or NULL when even the fallback conversion threw.
// Errors proper and DOMExceptions. A DOMException is QuickJS-ng's own class, whose id is
// not exported: it is read once off an instance (class ids are process-wide). By class and
// not instanceof, so one thrown by another realm (a frame) is still recognised.
static int is_error_like(JSContext *context, JSValueConst value)
{
    // Read and written with atomics: worker threads' consoles come here too (#83). Every thread
    // finds the same id, so a race only costs one more probe.
    static JSClassID dom_exception_class;
    if (JS_IsError(value))
        return 1;
    if (!JS_IsObject(value))
        return 0;
    JSClassID known = __atomic_load_n(&dom_exception_class, __ATOMIC_RELAXED);
    if (known == 0) {
        JSValue global = JS_GetGlobalObject(context);
        JSValue constructor = JS_GetPropertyStr(context, global, "DOMException");
        JS_FreeValue(context, global);
        JSValue instance = JS_IsConstructor(context, constructor) ? JS_CallConstructor(context, constructor, 0, NULL) : JS_UNDEFINED;
        JS_FreeValue(context, constructor);
        if (JS_IsException(instance)) {
            JSValue discarded = JS_GetException(context);
            JS_FreeValue(context, discarded);
        } else if (JS_IsObject(instance)) {
            known = JS_GetClassID(instance);
            __atomic_store_n(&dom_exception_class, known, __ATOMIC_RELAXED);
        }
        JS_FreeValue(context, instance);
    }
    return known != 0 && JS_GetClassID(value) == known;
}

char *js_display_string(JSContext *context, Arena *arena, JSValueConst value, size_t *length)
{
    *length = 0;
    int error_like = is_error_like(context, value);
    if (JS_IsObject(value) && !JS_IsFunction(context, value) && !error_like) {
        JSValue json = JS_JSONStringify(context, value, JS_UNDEFINED, JS_UNDEFINED);
        if (JS_IsString(json)) {
            size_t json_length = 0;
            const char *text = JS_ToCStringLen(context, &json_length, json);
            JS_FreeValue(context, json);
            if (text)
                return copy_and_release(context, arena, text, json_length, length);
        } else {
            // Cycles or BigInt members make JSON throw. Fall through to toString and drop
            // that error so it does not surface as the next evaluation's exception.
            JS_FreeValue(context, json);
            JSValue discarded = JS_GetException(context);
            JS_FreeValue(context, discarded);
        }
    }
    if (!error_like) {
        size_t head_length = 0;
        const char *head = JS_ToCStringLen(context, &head_length, value);
        if (!head) {
            console_drop_exception(context);
            return NULL;
        }
        return copy_and_release(context, arena, head, head_length, length);
    }
    // String(error), then the stack (QuickJS's stack property is only the "    at ..." lines).
    // JS_ToString and not JS_ToCStringLen: when String() throws, the latter quietly answers
    // .message alone ("kept" for a TypeError('kept') whose toString throws); here the throw is
    // seen and the error is written from its data instead, never "<unprintable>" (#167).
    ConsoleText text = {0};
    JSValue head = JS_ToString(context, value);
    if (JS_IsException(head)) {
        console_drop_exception(context);
        console_put_error_without_page_code(&text, context, value, 1, 1, JS_UNDEFINED);
    } else {
        size_t head_length = 0;
        const char *head_bytes = JS_ToCStringLen(context, &head_length, head);
        if (head_bytes) {
            console_text_put(&text, head_bytes, head_length);
            JS_FreeCString(context, head_bytes);
        }
        JSValue stack = JS_GetPropertyStr(context, value, "stack");
        if (JS_IsException(stack))
            console_drop_exception(context);
        size_t stack_length = 0;
        const char *stack_bytes = JS_IsString(stack) ? JS_ToCStringLen(context, &stack_length, stack) : NULL;
        if (stack_bytes) {
            // Trailing newline in the stack would leave a blank line in the console.
            while (stack_length > 0 && stack_bytes[stack_length - 1] == '\n')
                stack_length--;
            if (stack_length > 0) {
                console_text_put(&text, "\n", 1);
                console_text_put(&text, stack_bytes, stack_length);
            }
            JS_FreeCString(context, stack_bytes);
        }
        JS_FreeValue(context, stack);
    }
    JS_FreeValue(context, head);
    char *copy = text.failed ? NULL : arena_alloc(arena, text.length + 1);
    if (copy) {
        memcpy(copy, text.bytes ? text.bytes : "", text.length);
        copy[text.length] = 0;
        *length = text.length;
    }
    free(text.bytes);
    return copy;
}

// ---- console.* (#162): recorded at the call, formatted when someone looks ----------------
//
// The call keeps its arguments (JsConsoleEntry, js_page.h) and reads none of them; the text is
// made when the console is shown, the error log exported or about:log opened, by the realm that
// logged it, once. The text goes where the call was in the stream of console output, so the
// console reads in call order whatever was formatted when. Uncaught errors, the browser's own
// lines and calls without an object are written at once: nothing of the page runs to make them.

// How much of a logged object the console may read. CONSOLE_UNREAD: the engine's class checks
// only. CONSOLE_UNREAD_SAFE: also an error's text from its data and the engine's stack slot
// (#167), for a console.error (the error log keeps it) and for a realm about to end (its
// last chance). CONSOLE_READ: someone is looking; getters and toString run.
enum { CONSOLE_UNREAD, CONSOLE_UNREAD_SAFE, CONSOLE_READ };

// What can be said of an object without running any of the page's code: the engine's own
// class checks, no property read (a Proxy's traps do not run either); under
// CONSOLE_UNREAD_SAFE an error's data-only text, its stack too when with_stack.
static void console_put_unread(ConsoleText *text, JSContext *context, JSValueConst value, int reading, int with_stack)
{
    if (reading == CONSOLE_UNREAD_SAFE && JS_IsError(value))
        console_put_error_without_page_code(text, context, value, with_stack, 0, realm_error_stack_getter(context));
    else if (JS_IsFunction(context, value))
        console_text_put_string(text, "[unread function]");
    else if (JS_IsError(value))
        console_text_put_string(text, "[unread error]");
    else if (JS_IsArray(value))
        console_text_put_string(text, "[unread array]");
    else
        console_text_put_string(text, "[unread object]");
}

static void console_put_value(ConsoleText *text, JSContext *context, Arena *arena, JSValueConst value, int reading)
{
    if (JS_IsObject(value) && reading != CONSOLE_READ) {
        console_put_unread(text, context, value, reading, 1);
        return;
    }
    size_t length = 0;
    char *display = js_display_string(context, arena, value, &length);
    if (!display) {
        console_text_put_string(text, "<unprintable>");
        return;
    }
    console_text_put(text, display, length);
    arena_release(arena, display);
}

// String(symbol): "Symbol(description)". From the symbol's atom, so no prototype method runs.
static void console_put_symbol(ConsoleText *text, JSContext *context, JSValueConst symbol)
{
    JSAtom atom = JS_ValueToAtom(context, symbol);
    JSValue description = JS_AtomToString(context, atom);
    JS_FreeAtom(context, atom);
    size_t length = 0;
    const char *bytes = JS_IsString(description) ? JS_ToCStringLen(context, &length, description) : NULL;
    console_text_put_string(text, "Symbol(");
    if (bytes) {
        console_text_put(text, bytes, length);
        JS_FreeCString(context, bytes);
    }
    console_text_put_string(text, ")");
    JS_FreeValue(context, description);
}

// Bytes of one StrWhiteSpaceChar or LineTerminator (ECMA-262) at text, 0 when there is none.
static size_t console_space_length(const unsigned char *text, size_t length)
{
    if (length == 0)
        return 0;
    if (text[0] == ' ' || (text[0] >= '\t' && text[0] <= '\r'))
        return 1;
    if (length >= 2 && text[0] == 0xC2 && text[1] == 0xA0)
        return 2;
    if (length < 3)
        return 0;
    if (text[0] == 0xEF && text[1] == 0xBB && text[2] == 0xBF)
        return 3;
    if (text[0] == 0xE1 && text[1] == 0x9A && text[2] == 0x80)
        return 3;
    if (text[0] == 0xE2 && text[1] == 0x80 && (text[2] <= 0x8A || text[2] == 0xA8 || text[2] == 0xA9 || text[2] == 0xAF))
        return 3;
    if (text[0] == 0xE2 && text[1] == 0x81 && text[2] == 0x9F)
        return 3;
    if (text[0] == 0xE3 && text[1] == 0x80 && text[2] == 0x80)
        return 3;
    return 0;
}

// %d %i %f: the Formatter's %parseInt%(current, 10) and %parseFloat%(current), the intrinsics
// and not whatever the page put on its global. The string's numeric prefix is cut here and
// turned into a number by the engine's own string-to-number, which runs no page code and,
// unlike strtod, does not care what locale the process is in.
static double console_parse_number(JSContext *context, const char *text, size_t length, int integer)
{
    size_t at = 0;
    for (size_t space = console_space_length((const unsigned char *)text, length); space > 0;
         space = console_space_length((const unsigned char *)text + at, length - at))
        at += space;
    size_t start = at;
    int negative = 0;
    if (at < length && (text[at] == '+' || text[at] == '-')) {
        negative = text[at] == '-';
        at++;
    }
    if (!integer && length - at >= 8 && memcmp(text + at, "Infinity", 8) == 0)
        return negative ? -INFINITY : INFINITY;
    size_t digits = 0;
    while (at < length && text[at] >= '0' && text[at] <= '9') {
        at++;
        digits++;
    }
    if (!integer && at < length && text[at] == '.') {
        at++;
        while (at < length && text[at] >= '0' && text[at] <= '9') {
            at++;
            digits++;
        }
    }
    if (digits == 0)
        return NAN;
    if (!integer && at < length && (text[at] == 'e' || text[at] == 'E')) {
        size_t exponent = at + 1;
        if (exponent < length && (text[exponent] == '+' || text[exponent] == '-'))
            exponent++;
        size_t exponent_digits = exponent;
        while (exponent_digits < length && text[exponent_digits] >= '0' && text[exponent_digits] <= '9')
            exponent_digits++;
        if (exponent_digits > exponent)
            at = exponent_digits;
    }
    JSValue literal = JS_NewStringLen(context, text + start, at - start);
    double number = NAN;
    if (JS_ToFloat64(context, &number, literal) < 0) {
        console_drop_exception(context);
        number = NAN;
    }
    JS_FreeValue(context, literal);
    return number;
}

static void console_put_number(ConsoleText *text, JSContext *context, double number)
{
    JSValue value = JS_NewFloat64(context, number);
    size_t length = 0;
    const char *bytes = JS_ToCStringLen(context, &length, value);
    if (bytes) {
        console_text_put(text, bytes, length);
        JS_FreeCString(context, bytes);
    } else {
        console_drop_exception(context);
        console_text_put_string(text, "NaN");
    }
    JS_FreeValue(context, value);
}

// One %s %d %i %f argument: String(current), with %d %i %f parsing that text.
static void console_put_converted(ConsoleText *text, JSContext *context, JSValueConst current, char specifier, int reading)
{
    if (JS_IsSymbol(current)) {
        if (specifier == 's')
            console_put_symbol(text, context, current);
        else
            console_text_put_string(text, "NaN");
        return;
    }
    // An error by %s %d %i %f is its String(), the head without the stack; unread, or when
    // String() throws, its data-only head (for %d too: the error log keeps what it was, where
    // the Formatter would print NaN).
    if (JS_IsObject(current) && reading != CONSOLE_READ) {
        console_put_unread(text, context, current, reading, 0);
        return;
    }
    // JS_ToString first: JS_ToCStringLen answers .message alone when String() of an error throws.
    JSValue converted = JS_ToString(context, current);
    if (JS_IsException(converted)) {
        console_drop_exception(context);
        if (JS_IsError(current))
            console_put_error_without_page_code(text, context, current, 0, 1, JS_UNDEFINED);
        else
            console_text_put_string(text, "<unprintable>");
        return;
    }
    size_t length = 0;
    const char *bytes = JS_ToCStringLen(context, &length, converted);
    JS_FreeValue(context, converted);
    if (!bytes) {
        console_drop_exception(context);
        console_text_put_string(text, "<unprintable>");
        return;
    }
    if (specifier == 's')
        console_text_put(text, bytes, length);
    else
        console_put_number(text, context, console_parse_number(context, bytes, length, specifier != 'f'));
    JS_FreeCString(context, bytes);
}

// The Console Standard's Formatter and Printer (#113): a first argument that is a string with a
// % in it and more arguments after takes them for %s %d %i %f %o %O %c (%c's CSS is consumed and
// not drawn; a specifier with nothing left to take stays as written); the rest follow, one space
// apart. *first_length is the first element's length (the formatted string, or the first
// argument): the error log keeps that. reading: how much of an object may be read (above).
static void console_format(ConsoleText *text, JSContext *context, Arena *arena, int argument_count, JSValueConst *arguments, int reading,
                           size_t *first_length)
{
    int used = 0;
    *first_length = 0;
    if (argument_count >= 2 && JS_IsString(arguments[0])) {
        size_t format_length = 0;
        const char *format = JS_ToCStringLen(context, &format_length, arguments[0]);
        if (format && memchr(format, '%', format_length)) {
            used = 1;
            size_t at = 0;
            while (at < format_length) {
                char specifier = format[at] == '%' && at + 1 < format_length ? format[at + 1] : 0;
                if (specifier == 0 || !strchr("sdifoOc", specifier)) {
                    console_text_put(text, format + at, 1);
                    at++;
                    continue;
                }
                if (used >= argument_count) {
                    console_text_put(text, format + at, 2);
                    at += 2;
                    continue;
                }
                JSValueConst current = arguments[used++];
                at += 2;
                if (specifier == 'c')
                    continue;
                if (specifier == 'o' || specifier == 'O')
                    console_put_value(text, context, arena, current, reading);
                else
                    console_put_converted(text, context, current, specifier, reading);
            }
            *first_length = text->length;
        }
        if (format)
            JS_FreeCString(context, format);
        else
            console_drop_exception(context);
    }
    for (int index = used; index < argument_count; index++) {
        if (index > 0)
            console_text_put(text, " ", 1);
        console_put_value(text, context, arena, arguments[index], reading);
        if (index == 0)
            *first_length = text->length;
    }
}

static JsConsoleEntry *console_entry_at(JsTab *tab, uint32_t index)
{
    return &tab->console_entries[(tab->console_entry_first + index) % CONSOLE_PENDING_LIMIT];
}

// The entry's line, '\n'-terminated, malloc'd (NULL when memory ran out); console.error's also
// goes to the error log here, with the call's time. A console.error written unread still
// reads its errors' data (CONSOLE_UNREAD_SAFE): the log entry is all that will be left of it.
static char *console_entry_text(JsTab *tab, const JsConsoleEntry *entry, int reading, size_t *length)
{
    JsPage *page = entry->page;
    ConsoleText text = {0};
    size_t first_length = 0;
    if (reading == CONSOLE_UNREAD && entry->is_error)
        reading = CONSOLE_UNREAD_SAFE;
    console_format(&text, page->context, page->document->arena, (int)entry->argument_count, entry->arguments, reading, &first_length);
    if (entry->arguments_not_kept) {
        char note[64];
        int written = snprintf(note, sizeof note, " [%u more arguments not kept]", entry->arguments_not_kept);
        if (written > 0)
            console_text_put(&text, note, (size_t)written);
    }
    if (entry->is_error && !text.failed)
        error_log_add_at(ERROR_JS_CONSOLE_ERROR, entry->wall_ms, entry->monotonic_ms, tab->id, page->url, page->url_length, text.bytes, first_length,
                         NULL, 0);
    console_text_put(&text, "\n", 1);
    if (text.failed) {
        free(text.bytes);
        return NULL;
    }
    *length = text.length;
    return text.bytes;
}

static void console_entry_release(JsConsoleEntry *entry)
{
    for (uint32_t index = 0; index < entry->argument_count; index++)
        JS_FreeValue(entry->page->context, entry->arguments[index]);
    free(entry->arguments);
    entry->arguments = NULL;
    entry->argument_count = 0;
}

// Puts a settled entry's line at offset; the waiting entries from ring position shift_from on
// sit at or after it in the text and move with it. Over the cap the line becomes the dropped
// marker, as an append would.
static void console_splice(JsTab *tab, size_t offset, const char *bytes, size_t length, uint32_t shift_from)
{
    if (tab->console_overflowed)
        return;
    if (tab->console_length + length + sizeof console_dropped_marker > CONSOLE_CAPACITY_LIMIT) {
        length = sizeof console_dropped_marker - 1;
        bytes = console_dropped_marker;
        tab->console_overflowed = 1;
    }
    if (!console_reserve(tab, tab->console_length + length + 1))
        return;
    memmove(tab->console + offset + length, tab->console + offset, tab->console_length - offset + 1);
    memcpy(tab->console + offset, bytes, length);
    tab->console_length += length;
    for (uint32_t index = shift_from; index < tab->console_entry_count; index++)
        console_entry_at(tab, index)->offset += length;
}

// The oldest waiting entry, formatted into its place, its values let go. CONSOLE_READ runs
// the page's code (getters, toString), which may log more (appended after: their offsets are
// past this one) or clear the console (the generation moves: the place is gone, the line too).
static void console_settle_oldest(JsTab *tab, int reading)
{
    JsConsoleEntry entry = *console_entry_at(tab, 0);
    tab->console_entry_first = (tab->console_entry_first + 1) % CONSOLE_PENDING_LIMIT;
    tab->console_entry_count--;
    uint32_t generation = tab->console_generation;
    size_t length = 0;
    char *line = console_entry_text(tab, &entry, reading, &length);
    if (line && generation == tab->console_generation)
        console_splice(tab, entry.offset, line, length, 0);
    free(line);
    console_entry_release(&entry);
}

// Every waiting entry logged by page or a frame inside it, settled without running page code:
// its realm is ending and no one looked. Errors keep their data-only text (CONSOLE_UNREAD_SAFE,
// #167), other objects are named. No page code runs, so the ring cannot change under the walk;
// the entries kept are packed down in order.
static void console_settle_page(JsTab *tab, JsPage *page)
{
    uint32_t count = tab->console_entry_count;
    uint32_t kept = 0;
    for (uint32_t index = 0; index < count; index++) {
        JsConsoleEntry entry = *console_entry_at(tab, index);
        JsPage *realm = entry.page;
        while (realm && realm != page)
            realm = realm->parent;
        if (!realm) {
            *console_entry_at(tab, kept++) = entry;
            continue;
        }
        size_t length = 0;
        char *line = console_entry_text(tab, &entry, CONSOLE_UNREAD_SAFE, &length);
        if (line)
            console_splice(tab, entry.offset, line, length, index + 1);
        free(line);
        console_entry_release(&entry);
    }
    tab->console_entry_count = kept;
}

// Keeps the call; 0, or -1 when there is no memory for it (the caller formats it unread now).
static int console_record(JsTab *tab, JsPage *page, int argument_count, JSValueConst *arguments, int is_error)
{
    if (!tab->console_entries) {
        tab->console_entries = malloc(CONSOLE_PENDING_LIMIT * sizeof *tab->console_entries);
        if (!tab->console_entries)
            return -1;
    }
    uint32_t kept = argument_count < CONSOLE_ARGUMENT_LIMIT ? (uint32_t)argument_count : CONSOLE_ARGUMENT_LIMIT;
    JSValue *held = malloc(kept * sizeof *held);
    if (!held)
        return -1;
    if (tab->console_entry_count == CONSOLE_PENDING_LIMIT)
        console_settle_oldest(tab, CONSOLE_UNREAD);
    JsConsoleEntry *entry = console_entry_at(tab, tab->console_entry_count);
    memset(entry, 0, sizeof *entry);
    entry->page = page;
    entry->arguments = held;
    for (uint32_t index = 0; index < kept; index++)
        held[index] = JS_DupValue(page->context, arguments[index]);
    entry->argument_count = kept;
    entry->arguments_not_kept = (uint32_t)argument_count - kept;
    entry->offset = tab->console_length;
    entry->is_error = (uint8_t)(is_error != 0);
    if (is_error)
        error_log_now(&entry->wall_ms, &entry->monotonic_ms);
    tab->console_entry_count++;
    return 0;
}

// magic 1: console.error, which also goes to the error log.
static JSValue console_log(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    // NULL once the page is gone: a promise job or a held function from an old page can
    // still run, and must not write into a tab that may be freed.
    if (!page)
        return JS_UNDEFINED;
    JsTab *tab = page->tab;
    // Past the console's cap the line would be dropped anyway; console.error still reaches
    // the error log (unread, below).
    if (tab->console_overflowed && magic != 1)
        return JS_UNDEFINED;
    int has_object = 0;
    for (int index = 0; index < argument_count && !has_object; index++)
        has_object = JS_IsObject(arguments[index]);
    if (has_object && !tab->console_overflowed && console_record(tab, page, argument_count, arguments, magic == 1) == 0)
        return JS_UNDEFINED;
    // Strings, numbers and the other primitives format without running page code: at once.
    JsConsoleEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.page = page;
    entry.arguments = (JSValue *)arguments;
    entry.argument_count = (uint32_t)argument_count;
    entry.is_error = (uint8_t)(magic == 1);
    if (entry.is_error)
        error_log_now(&entry.wall_ms, &entry.monotonic_ms);
    size_t length = 0;
    char *line = console_entry_text(tab, &entry, CONSOLE_UNREAD, &length);
    if (line)
        js_console_append(tab, line, length);
    else
        js_console_append(tab, "<unprintable>\n", 14);
    free(line);
    return JS_UNDEFINED;
}

void js_report_exception(JsPage *page, const char *prefix)
{
    JSValue exception = JS_GetException(page->context);
    // HTML "report an exception" (#139): an ErrorEvent at the window first; a handler that
    // cancels it (onerror returning true, preventDefault) keeps it off the console and the
    // error log. Unhandled rejections are another event (unhandledrejection, not modelled) and
    // the prelude's own failures have no window to fire at. An error thrown while the event
    // is out (a listener's own) is logged without a second event, as HTML's guard says.
    int fires = strcmp(prefix, "Uncaught ") == 0 || strcmp(prefix, "Uncaught (in job) ") == 0;
    if (fires && !page->reporting && JS_IsObject(page->hooks)) {
        JSValue hook = JS_GetPropertyStr(page->context, page->hooks, "reportException");
        int cancelled = 0;
        if (JS_IsFunction(page->context, hook)) {
            page->reporting = 1;
            JSValue answer = JS_Call(page->context, hook, JS_UNDEFINED, 1, (JSValueConst *)&exception);
            page->reporting = 0;
            if (JS_IsException(answer)) {
                JS_FreeValue(page->context, JS_GetException(page->context));
            } else {
                cancelled = JS_ToBool(page->context, answer) > 0;
            }
            JS_FreeValue(page->context, answer);
        }
        JS_FreeValue(page->context, hook);
        if (cancelled) {
            JS_FreeValue(page->context, exception);
            return;
        }
    }
    size_t length = 0;
    char *text = js_display_string(page->context, page->document->arena, exception, &length);
    js_console_append(page->tab, prefix, strlen(prefix));
    if (text) {
        js_console_append(page->tab, text, length);
        // Error log: the first line is the message; "(file:line:column)" from the first
        // stack line is the source when there is one.
        size_t message_length = 0;
        while (message_length < length && text[message_length] != '\n')
            message_length++;
        const char *source = NULL;
        size_t source_length = 0;
        const char *open = memchr(text + message_length, '(', length - message_length);
        if (open) {
            const char *close = memchr(open, ')', (size_t)(text + length - open));
            if (close) {
                source = open + 1;
                source_length = (size_t)(close - open - 1);
            }
        }
        error_log_add(ERROR_JS_UNCAUGHT, page->tab->id, page->url, page->url_length, text, message_length, source, source_length);
        // #161: a load's first out-of-memory also writes what the heap held, so an exported log
        // says which allocation grew instead of only "out of memory" and "null" once a second.
        // Once per load (on the top page: frames share its runtime and its cap), because a page
        // at the cap usually keeps failing and repeats would push the rest out of the ring.
        // QuickJS throws null when it cannot allocate the InternalError either, which is the
        // usual case at the cap; a page may also throw null itself, so null counts only when the
        // heap's high-water mark came within 1/16 of the limit. Sharp edge: QuickJS frees by
        // refcount as the stack unwinds, so the rows are what is still held when the exception
        // reaches us. A page whose growth is held (Taboola's lag samples) shows it; a transient
        // spike shows only in the peak. An exception that cannot be shown at all writes no entry.
        JsPage *top = page;
        while (top->parent)
            top = top->parent;
        // The usage walk visits every object, so it runs only for the two shapes an
        // out-of-memory takes, not for every uncaught error of a noisy page.
        int out_of_memory = message_length == 28 && memcmp(text, "InternalError: out of memory", 28) == 0;
        if (!top->heap_logged && (out_of_memory || JS_IsNull(exception))) {
            JSMemoryUsage usage;
            JS_ComputeMemoryUsage(page->runtime, &usage);
            size_t limit = (size_t)usage.malloc_limit;
            if (!out_of_memory && JS_IsNull(exception))
                out_of_memory = limit > 0 && top->js_heap.peak_bytes >= limit - limit / 16;
            if (out_of_memory) {
                top->heap_logged = 1;
                const char *frame = page == top ? "(the top page)" : page->url;
                size_t frame_length = page == top ? 14 : page->url_length;
                char line[ERROR_LOG_MESSAGE_BYTES];
                int written = snprintf(line, sizeof line,
                                       "out of memory: heap %lld B in %lld blocks, limit %lld B, peak %zu B; objects %lld (%lld B, properties %lld B);"
                                       " strings %lld (%lld B); arrays %lld (%lld fast, %lld elements); shapes %lld (%lld B); atoms %lld (%lld B);"
                                       " functions %lld (%lld B, bytecode %lld B); binary %lld (%lld B); exception %.*s; frame %.*s",
                                       (long long)usage.malloc_size, (long long)usage.malloc_count, (long long)usage.malloc_limit, top->js_heap.peak_bytes,
                                       (long long)usage.obj_count, (long long)usage.obj_size, (long long)usage.prop_size, (long long)usage.str_count,
                                       (long long)usage.str_size, (long long)usage.array_count, (long long)usage.fast_array_count,
                                       (long long)usage.fast_array_elements, (long long)usage.shape_count, (long long)usage.shape_size,
                                       (long long)usage.atom_count, (long long)usage.atom_size, (long long)usage.js_func_count,
                                       (long long)usage.js_func_size, (long long)usage.js_func_code_size, (long long)usage.binary_object_count,
                                       (long long)usage.binary_object_size, (int)(message_length < 80 ? message_length : 80), text, (int)frame_length, frame);
                size_t line_length = written < 0 ? 0 : (size_t)written < sizeof line ? (size_t)written : sizeof line - 1;
                error_log_add(ERROR_JS_HEAP, page->tab->id, top->url, top->url_length, line, line_length, source, source_length);
            }
        }
        arena_release(page->document->arena, text);
    } else {
        js_console_append(page->tab, "<unprintable>", 13);
    }
    js_console_append(page->tab, "\n", 1);
    // After the error itself, so the console reads cause then name.
    js_web_note_missing_api(page, exception);
    JS_FreeValue(page->context, exception);
}

// QuickJS's rejection tracker: a promise rejected with no handler joins the page's list; a
// handler added before the job run ends takes it off again.
static void track_rejection(JSContext *context, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque)
{
    (void)opaque;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return;
    if (is_handled) {
        for (uint32_t index = 0; index < page->rejection_count; index += 2) {
            if (JS_VALUE_GET_PTR(page->rejections[index]) == JS_VALUE_GET_PTR(promise)) {
                JS_FreeValue(context, page->rejections[index]);
                JS_FreeValue(context, page->rejections[index + 1]);
                page->rejections[index] = page->rejections[page->rejection_count - 2];
                page->rejections[index + 1] = page->rejections[page->rejection_count - 1];
                page->rejection_count -= 2;
                return;
            }
        }
        return;
    }
    if (page->rejection_count + 2 > page->rejection_capacity) {
        uint32_t capacity = page->rejection_capacity ? page->rejection_capacity * 2 : 16;
        JSValue *grown = arena_resize(page->document->arena, page->rejections, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        page->rejections = grown;
        page->rejection_capacity = capacity;
    }
    page->rejections[page->rejection_count++] = JS_DupValue(context, promise);
    page->rejections[page->rejection_count++] = JS_DupValue(context, reason);
}

// Drops promise from the unhandled list (its rejection is reported another way).
static void forget_rejection(JsPage *page, JSValueConst promise)
{
    track_rejection(page->context, promise, JS_UNDEFINED, true, NULL);
}

static void report_unhandled_rejections(JsPage *page)
{
    while (page->rejection_count > 0) {
        JSValue promise = page->rejections[page->rejection_count - 2];
        JSValue reason = page->rejections[page->rejection_count - 1];
        page->rejection_count -= 2;
        JS_Throw(page->context, reason);
        js_report_exception(page, "Uncaught (in promise) ");
        JS_FreeValue(page->context, promise);
    }
}

void js_run_pending_jobs(JsPage *page)
{
    if (!page->runtime)
        return;
    for (int job_count = 0; job_count < PENDING_JOB_LIMIT && JS_IsJobPending(page->runtime); job_count++) {
        JSContext *job_context = NULL;
        int status = JS_ExecutePendingJob(page->runtime, &job_context);
        if (status < 0 && job_context) {
            // An uncaught throw inside a job (not a rejected promise; those are values).
            JsPage *job_page = JS_GetContextOpaque(job_context);
            if (job_page) {
                js_report_exception(job_page, "Uncaught (in job) ");
            } else {
                JSValue exception = JS_GetException(job_context);
                JS_FreeValue(job_context, exception);
            }
        }
    }
    // A stable state (#89): resource selection waiting for one runs now.
    media_stable_state(page);
    // The page's frames share its runtime and so its job queue: each realm reports its own.
    report_unhandled_rejections(page);
    for (uint32_t index = 0; index < page->frame_count; index++) {
        if (page->frames[index]->context)
            report_unhandled_rejections(page->frames[index]);
    }
}

// The module hooks (ES modules section below), installed on every page runtime.
static JSModuleDef *module_load(JSContext *context, const char *url, void *opaque);

// A fresh page in document's arena: runtime, context, console, DOM bindings. The page owns
// document (and so its arena) from here on; on failure the document is destroyed. With a
// parent it is a frame: the parent's runtime, a new context in it.
static JsPage *page_create(JsTab *tab, Document *document, const char *url, JsPage *parent)
{
    if (!document)
        return NULL;
    Arena *arena = document->arena;
    JsPage *page = arena_push(arena, sizeof *page);
    if (!page) {
        document_destroy(document);
        return NULL;
    }
    memset(page, 0, sizeof *page);
    page->tab = tab;
    page->document = document;
    document->script_page = page;
    page->workers_allowed = parent ? parent->workers_allowed : tab->page_workers;
    page->offscreen_video_pause = parent ? parent->offscreen_video_pause : tab->page_offscreen_video_pause;
    page->script_cache_allowed = parent ? parent->script_cache_allowed : tab->page_script_cache;
    const char *environment = parent ? parent->environment : tab->page_environment;
    if (environment) {
        size_t environment_length = strlen(environment);
        char *copy = arena_push(arena, environment_length + 1);
        if (copy)
            memcpy(copy, environment, environment_length + 1);
        page->environment = copy;
    }
    page->realm_id = ++tab->process->next_realm_id;
    page->parent = parent;
    page->frame_element = NODE_NONE;
    page->next_timer_id = 1;
    page->open_select = NODE_NONE;
    page->node_prototype = JS_UNDEFINED;
    page->element_prototype = JS_UNDEFINED;
    page->text_prototype = JS_UNDEFINED;
    page->comment_prototype = JS_UNDEFINED;
    page->processing_instruction_prototype = JS_UNDEFINED;
    page->cdata_prototype = JS_UNDEFINED;
    page->svg_prototype = JS_UNDEFINED;
    page->shadow_root_prototype = JS_UNDEFINED;
    page->document_prototype = JS_UNDEFINED;
    page->fragment_prototype = JS_UNDEFINED;
    page->node_list_prototype = JS_UNDEFINED;
    page->token_list_prototype = JS_UNDEFINED;
    page->style_prototype = JS_UNDEFINED;
    page->event_prototype = JS_UNDEFINED;
    for (int tag = 0; tag < TAG_COUNT; tag++)
        page->tag_prototypes[tag] = JS_UNDEFINED;
    page->hooks = JS_UNDEFINED;
    page->realm_shared = JS_UNDEFINED;
    page->error_stack_getter = JS_UNDEFINED;
    if (!parent && !tab->page_javascript) {
        // JavaScript off (#86): the document, its URL and nothing else. No runtime, no context,
        // no prelude, no handler attributes compiled, no frames (they need the prelude).
        const char *page_url = url && url[0] ? url : "about:blank";
        size_t url_length = strlen(page_url);
        page->url = arena_alloc(arena, url_length + 1);
        if (page->url) {
            memcpy(page->url, page_url, url_length + 1);
            page->url_length = url_length;
        }
        page->current_script = NODE_NONE;
        return page;
    }
    if (parent) {
        page->runtime = parent->runtime;
    } else {
        page->js_heap.arena = arena;
        page->js_heap.live_bytes = 0;
        page->js_heap.peak_bytes = 0;
        page->runtime = JS_NewRuntime2(&page_malloc_functions, &page->js_heap);
        if (!page->runtime) {
            document_destroy(document);
            return NULL;
        }
        JS_SetMemoryLimit(page->runtime, PAGE_JS_MEMORY_LIMIT);
        set_stack_limit(page->runtime);
        JS_SetInterruptHandler(page->runtime, interrupt_when_over_budget, tab->process);
        JS_SetEvalObjectHook(page->runtime, js_web_eval_object_hook);
        JS_SetModuleLoaderFunc(page->runtime, js_module_normalize, module_load, tab->process);
        JS_SetHostPromiseRejectionTracker(page->runtime, track_rejection, NULL);
        js_dom_register_classes(page->runtime);
    }
    page->context = JS_NewContext(page->runtime);
    if (!page->context) {
        document_destroy(document);
        return NULL;
    }
    JS_SetContextOpaque(page->context, page);
    // QuickJS-ng adds DOMException only to the first context of a runtime (JS_AddIntrinsicAToB
    // asks whether the runtime has the class, not whether this realm has the constructor), and a
    // frame's context shares its page's runtime. Without this a frame has no DOMException global,
    // the prelude's domError throws "not a function" instead, and the bindings' DOMExceptions come
    // out with a null prototype. WebIDL exposes DOMException in every Window (#169: Turnstile's
    // widget frame probes history.replaceState to another origin and expects a SecurityError).
    JSValue realm_global = JS_GetGlobalObject(page->context);
    JSValue realm_dom_exception = JS_GetPropertyStr(page->context, realm_global, "DOMException");
    if (JS_IsUndefined(realm_dom_exception))
        JS_AddIntrinsicDOMException(page->context);
    JS_FreeValue(page->context, realm_dom_exception);
    JS_FreeValue(page->context, realm_global);
    // No page script has run yet: Error.prototype's stack accessor is still the engine's.
    JSValue fresh_error = JS_NewError(page->context);
    JSValue error_prototype = JS_GetPrototype(page->context, fresh_error);
    JSAtom stack_atom = JS_NewAtom(page->context, "stack");
    JSPropertyDescriptor stack_descriptor;
    if (JS_GetOwnProperty(page->context, &stack_descriptor, error_prototype, stack_atom) > 0) {
        page->error_stack_getter = stack_descriptor.getter;
        JS_FreeValue(page->context, stack_descriptor.value);
        JS_FreeValue(page->context, stack_descriptor.setter);
    }
    JS_FreeAtom(page->context, stack_atom);
    JS_FreeValue(page->context, error_prototype);
    JS_FreeValue(page->context, fresh_error);

    JSValue global = JS_GetGlobalObject(page->context);
    JSValue console = JS_NewObject(page->context);
    static const char *const method_names[] = { "log", "info", "warn", "error", "debug" };
    for (size_t index = 0; index < sizeof method_names / sizeof method_names[0]; index++) {
        int magic = strcmp(method_names[index], "error") == 0;
        TIMING_REGISTER_FUNCTION(console_log);
        JSValue function = JS_NewCFunctionMagic(page->context, console_log, method_names[index], 1, JS_CFUNC_generic_magic, magic);
        JS_SetPropertyStr(page->context, console, method_names[index], function);
    }
    JS_SetPropertyStr(page->context, global, "console", console);
    JS_FreeValue(page->context, global);
    if (js_dom_install(page) != 0) {
        JSValue discarded = JS_GetException(page->context);
        JS_FreeValue(page->context, discarded);
    }
    const char *page_url = url && url[0] ? url : "about:blank";
    size_t url_length = strlen(page_url);
    page->url = arena_alloc(arena, url_length + 1);
    if (page->url) {
        memcpy(page->url, page_url, url_length + 1);
        page->url_length = url_length;
    }
    js_web_install(page);
    // onload="..." and friends in the parsed markup, before any script runs.
    js_dom_attribute_handlers(page, DOCUMENT_NODE_INDEX);
    // <iframe> elements in the parsed markup get their documents (about:blank at once, a
    // load request for src): before m10 only iframes inserted by script ever loaded.
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = document_next_in_subtree(page->document, DOCUMENT_NODE_INDEX, node)) {
        if (page->document->nodes[node].kind == NODE_ELEMENT && page->document->nodes[node].tag == TAG_IFRAME &&
            !(page->document->nodes[node].flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML)) && !JS_IsUndefined(page->hooks))
            js_dom_frame_attach(page, node);
    }
    return page;
}

// The one place a page dies. Everything the page made, QuickJS's whole heap included, is
// in the page arena, and nothing outside points in (the tab forgets the page right after
// this). So the page ends in one arena_destroy without visiting a single object: no
// finalizer has anything to do that the arena drop does not do, and no QuickJS
// finalizer runs JS (FinalizationRegistry callbacks run from GC, not from this).
//
// Measured against JS_FreeRuntime-then-drop (logs/165151-measure-arenas.log): that
// variant cost 70-90 us more per navigation, all of it walking objects about to vanish.
//
// Frames: their JS heap is in this runtime, so it goes with this arena too; their DOM is in
// frame arenas of their own, dropped here without visiting anything else.
static void drop_frame_arenas(JsPage *page)
{
    // Script-made documents: their JS objects are in this runtime (gone with the arena);
    // their DOM arenas are their own.
    for (uint32_t index = 0; index < page->document_count; index++)
        document_destroy(page->documents[index]->document);
    page->document_count = 0;
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsPage *frame = page->frames[index];
        drop_frame_arenas(frame);
        document_destroy(frame->document);
    }
}

// Its workers are told to stop before anything of the page goes; none is waited for (#83).
static void workers_gone(JsPage *page)
{
    js_workers_page_gone(page);
    for (uint32_t index = 0; index < page->frame_count; index++)
        workers_gone(page->frames[index]);
}

// Media resources hold platform decoders, sinks and surfaces and malloc'd bytes: each is ended
// before the arena drop (#89).
static void media_gone(JsPage *page)
{
    media_page_gone(page);
    for (uint32_t index = 0; index < page->frame_count; index++)
        media_gone(page->frames[index]);
}

static void page_destroy(JsPage *page)
{
    if (!page)
        return;
    // Its context still works here: what it logged and nobody looked at is written unread.
    if (page->context)
        console_settle_page(page->tab, page);
    workers_gone(page);
    media_gone(page);
    drop_frame_arenas(page);
    document_destroy(page->document);
}

// ---- frames -----------------------------------------------------------------------------
//
// A frame cannot end the way a page does (one arena drop): its JS objects live in the
// page's runtime, which outlives it. So it gives back every value it holds, detaches its
// context (later calls into its functions throw "page gone": console_log, unwrap and
// page_of all check the opaque), frees the context and lets the GC take what is now
// unreachable, back into the page arena's free lists for the next frame. Then its own
// arena (DOM, JsPage, wrapper/listener/timer arrays) goes in one drop.

static void release_value(JSContext *context, JSValue *value)
{
    JS_FreeValue(context, *value);
    *value = JS_UNDEFINED;
}

// A script-made document's values (its realm stays): wrappers, listeners, handlers.
static void release_document_page(JsPage *page)
{
    JSContext *context = page->context;
    for (uint32_t index = 0; index < page->wrapper_capacity; index++)
        release_value(context, &page->wrappers[index]);
    for (uint32_t index = 0; index < page->listener_count; index++) {
        release_value(context, &page->listeners[index].callback);
        JS_FreeAtom(context, page->listeners[index].type);
    }
    page->listener_count = 0;
    for (uint32_t index = 0; index < page->handler_count; index++)
        release_value(context, &page->handlers[index].value);
    page->handler_count = 0;
}

static void frame_destroy(JsPage *frame)
{
    JSContext *context = frame->context;
    JSRuntime *runtime = frame->runtime;
    if (context)
        console_settle_page(frame->tab, frame);
    js_workers_page_gone(frame);
    media_page_gone(frame);
    for (uint32_t index = 0; index < frame->document_count; index++) {
        if (context)
            release_document_page(frame->documents[index]);
        document_destroy(frame->documents[index]->document);
    }
    frame->document_count = 0;
    for (uint32_t index = 0; index < frame->frame_count; index++)
        frame_destroy(frame->frames[index]);
    frame->frame_count = 0;
    if (context) {
        for (uint32_t index = 0; index < frame->wrapper_capacity; index++)
            release_value(context, &frame->wrappers[index]);
        for (uint32_t index = 0; index < frame->listener_count; index++) {
            release_value(context, &frame->listeners[index].callback);
            JS_FreeAtom(context, frame->listeners[index].type);
        }
        for (uint32_t index = 0; index < frame->timer_count; index++) {
            Timer *timer = &frame->timers[index];
            release_value(context, &timer->callback);
            for (int argument = 0; argument < timer->argument_count; argument++)
                JS_FreeValue(context, timer->arguments[argument]);
            free(timer->arguments);
        }
        for (uint32_t index = 0; index < frame->handler_count; index++)
            release_value(context, &frame->handlers[index].value);
        for (uint32_t index = 0; index < frame->rejection_count; index++)
            JS_FreeValue(context, frame->rejections[index]);
        frame->rejection_count = 0;
        JSValue *prototypes[] = { &frame->node_prototype, &frame->element_prototype, &frame->text_prototype, &frame->comment_prototype,
                                  &frame->processing_instruction_prototype, &frame->cdata_prototype, &frame->svg_prototype, &frame->shadow_root_prototype, &frame->document_prototype,
                                  &frame->fragment_prototype, &frame->node_list_prototype, &frame->token_list_prototype,
                                  &frame->style_prototype, &frame->event_prototype, &frame->hooks, &frame->realm_shared,
                                  &frame->error_stack_getter };
        for (size_t index = 0; index < sizeof prototypes / sizeof prototypes[0]; index++)
            release_value(context, prototypes[index]);
        js_clone_realm_release(&frame->clone, context);
        for (int tag = 0; tag < TAG_COUNT; tag++)
            release_value(context, &frame->tag_prototypes[tag]);
        JS_SetContextOpaque(context, NULL);
        JS_FreeContext(context);
        JS_RunGC(runtime);
    }
    document_destroy(frame->document);
}

JsPage *js_page_by_realm(JsTab *tab, uint32_t realm)
{
    JsPage *stack[64];
    uint32_t depth = 0;
    if (tab->page)
        stack[depth++] = tab->page;
    while (depth > 0) {
        JsPage *page = stack[--depth];
        if (page->realm_id == realm)
            return page;
        for (uint32_t index = 0; index < page->document_count; index++) {
            if (page->documents[index]->realm_id == realm)
                return page->documents[index];
        }
        for (uint32_t index = 0; index < page->frame_count && depth < 64; index++)
            stack[depth++] = page->frames[index];
    }
    return NULL;
}

JsPage *js_document_page_create(JsPage *page, Document *document)
{
    if (!document)
        return NULL;
    JsPage *realm = page->realm_page ? page->realm_page : page;
    if (realm->document_count == realm->document_capacity) {
        uint32_t capacity = realm->document_capacity ? realm->document_capacity * 2 : 4;
        JsPage **grown = arena_resize(realm->document->arena, realm->documents, (size_t)capacity * sizeof *grown);
        if (!grown) {
            document_destroy(document);
            return NULL;
        }
        realm->documents = grown;
        realm->document_capacity = capacity;
    }
    JsPage *made = arena_push(document->arena, sizeof *made);
    if (!made) {
        document_destroy(document);
        return NULL;
    }
    memset(made, 0, sizeof *made);
    made->tab = realm->tab;
    made->document = document;
    document->script_page = made;
    made->realm_id = ++realm->tab->process->next_realm_id;
    made->realm_page = realm;
    made->runtime = realm->runtime;
    made->context = realm->context;
    made->frame_element = NODE_NONE;
    made->next_timer_id = 1;
    made->open_select = NODE_NONE;
    made->hooks = JS_UNDEFINED;
    made->realm_shared = JS_UNDEFINED;
    made->error_stack_getter = JS_UNDEFINED;
    made->node_prototype = JS_UNDEFINED;
    made->element_prototype = JS_UNDEFINED;
    made->text_prototype = JS_UNDEFINED;
    made->comment_prototype = JS_UNDEFINED;
    made->processing_instruction_prototype = JS_UNDEFINED;
    made->cdata_prototype = JS_UNDEFINED;
    made->svg_prototype = JS_UNDEFINED;
    made->shadow_root_prototype = JS_UNDEFINED;
    made->document_prototype = JS_UNDEFINED;
    made->fragment_prototype = JS_UNDEFINED;
    made->node_list_prototype = JS_UNDEFINED;
    made->token_list_prototype = JS_UNDEFINED;
    made->style_prototype = JS_UNDEFINED;
    made->event_prototype = JS_UNDEFINED;
    for (int tag = 0; tag < TAG_COUNT; tag++)
        made->tag_prototypes[tag] = JS_UNDEFINED;
    made->url = realm->url;
    made->url_length = realm->url_length;
    realm->documents[realm->document_count++] = made;
    return made;
}

// Frames whose iframe is no longer in the document, shadow trees included (removeChild,
// innerHTML, textContent, a host removed, any path) end here. Only from the tab-level calls (timers, requests, frame loads), never
// while script runs: a frame's own code may be on the stack when its iframe is removed.
static void prune_frames(JsPage *page)
{
    uint32_t kept = 0;
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsPage *frame = page->frames[index];
        if (document_is_connected(page->document, frame->frame_element)) {
            page->frames[kept++] = frame;
            prune_frames(frame);
        } else {
            frame_destroy(frame);
        }
    }
    page->frame_count = kept;
}

JsPage *js_dom_frame_of(JsPage *page, uint32_t element)
{
    if (!document_is_connected(page->document, element))
        return NULL;
    for (uint32_t index = 0; index < page->frame_count; index++) {
        if (page->frames[index]->frame_element == element)
            return page->frames[index];
    }
    return NULL;
}

// The iframe's used size from its computed style: px widths and heights, else the HTML
// default of 300 x 150. Percentages are not resolved (the frame would need the parent's
// layout); none of the frames that matter here use them.
static void frame_size_of(JsPage *parent, uint32_t element, float size[2])
{
    size[0] = 300;
    size[1] = 150;
    float width = parent->tab->layout_width > 0 ? parent->tab->layout_width : parent->tab->viewport[0];
    layout_compute_styles(parent->document, width > 0 ? width : 412);
    const ComputedStyle *style = style_of(parent->document, element);
    if (!style)
        return;
    if (style->width.kind == LENGTH_FIXED && style->width.percent == 0 && style->width.px > 0)
        size[0] = style->width.px;
    if (style->height.kind == LENGTH_FIXED && style->height.percent == 0 && style->height.px > 0)
        size[1] = style->height.px;
}

// Puts frame in element's slot of parent (ending the frame that was there). Returns 0, or
// -1 when the slot list cannot grow (frame is destroyed then).
static int install_frame(JsPage *parent, uint32_t element, JsPage *frame)
{
    frame->frame_element = element;
    frame_size_of(parent, element, frame->frame_size);
    // The prelude made window.parent and window.top the frame's own global (right for a
    // top-level page); a frame points them up the chain, and frameElement at its iframe.
    {
        JsPage *top = parent;
        while (top->parent)
            top = top->parent;
        JSContext *context = frame->context;
        JSValue global = JS_GetGlobalObject(context);
        int flags = JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE;
        JS_DefinePropertyValueStr(context, global, "parent", JS_GetGlobalObject(parent->context), flags);
        JS_DefinePropertyValueStr(context, global, "top", JS_GetGlobalObject(top->context), flags);
        // frameElement is null unless the parent document is same origin (HTML "frameElement"):
        // a widget from another site must not reach into its embedder's DOM, and checks it
        // (#177). about:blank and about:srcdoc frames take their creator's origin; so does a
        // parent that is one of them, so the comparison is with the nearest non-about: ancestor.
        const JsPage *origin_parent = parent;
        while (origin_parent->parent && (!origin_parent->url || strncmp(origin_parent->url, "about:", 6) == 0))
            origin_parent = origin_parent->parent;
        int same_origin = 1;
        if (frame->url && strncmp(frame->url, "about:", 6) != 0 && origin_parent->url) {
            // The origin of an http(s) URL is its scheme and authority: the text before the
            // first '/', '?' or '#' after "://" (url.c is not in every program js_seam.c links into).
            const char *frame_origin_end = strstr(frame->url, "://");
            const char *parent_origin_end = strstr(origin_parent->url, "://");
            if (frame_origin_end)
                frame_origin_end += 3 + strcspn(frame_origin_end + 3, "/?#");
            if (parent_origin_end)
                parent_origin_end += 3 + strcspn(parent_origin_end + 3, "/?#");
            size_t frame_origin_length = frame_origin_end ? (size_t)(frame_origin_end - frame->url) : 0;
            size_t parent_origin_length = parent_origin_end ? (size_t)(parent_origin_end - origin_parent->url) : 0;
            same_origin = frame_origin_length > 0 && frame_origin_length == parent_origin_length &&
                          strncasecmp(frame->url, origin_parent->url, frame_origin_length) == 0;
        }
        JSValue frame_element = same_origin ? js_dom_wrap(parent, element) : JS_NULL;
        JS_DefinePropertyValueStr(context, global, "frameElement", frame_element, flags);
        JS_FreeValue(context, global);
    }
    for (uint32_t index = 0; index < parent->frame_count; index++) {
        if (parent->frames[index]->frame_element == element) {
            frame_destroy(parent->frames[index]);
            parent->frames[index] = frame;
            return 0;
        }
    }
    if (parent->frame_count == parent->frame_capacity) {
        uint32_t capacity = parent->frame_capacity ? parent->frame_capacity * 2 : 4;
        JsPage **grown = arena_resize(parent->document->arena, parent->frames, (size_t)capacity * sizeof *grown);
        if (!grown) {
            frame_destroy(frame);
            return -1;
        }
        parent->frames = grown;
        parent->frame_capacity = capacity;
    }
    parent->frames[parent->frame_count++] = frame;
    return 0;
}

// A load request for element's src, resolved by the reflected getter (the prelude's URL
// parser). An empty src or about:blank needs no load: the frame stays blank.
static void queue_frame_load(JsPage *page, uint32_t element)
{
    JSContext *context = page->context;
    JSValue wrapper = js_dom_wrap(page, element);
    JSValue source = JS_GetPropertyStr(context, wrapper, "src");
    JS_FreeValue(context, wrapper);
    size_t length = 0;
    const char *url = JS_IsString(source) ? JS_ToCStringLen(context, &length, source) : NULL;
    JS_FreeValue(context, source);
    if (!url)
        return;
    if (length > 0 && strcmp(url, "about:blank") != 0) {
        if (page->frame_navigation_count == page->frame_navigation_capacity) {
            uint32_t capacity = page->frame_navigation_capacity ? page->frame_navigation_capacity * 2 : 4;
            JsFrameNavigation *grown = arena_resize(page->document->arena, page->frame_navigations, (size_t)capacity * sizeof *grown);
            if (grown) {
                page->frame_navigations = grown;
                page->frame_navigation_capacity = capacity;
            }
        }
        char *copy = arena_alloc(page->document->arena, length + 1);
        if (copy && page->frame_navigation_count < page->frame_navigation_capacity) {
            memcpy(copy, url, length + 1);
            // A newer load for the same iframe replaces the queued one.
            uint64_t frame = ((uint64_t)page->realm_id << 32) | element;
            uint32_t index = 0;
            while (index < page->frame_navigation_count && page->frame_navigations[index].frame != frame)
                index++;
            if (index == page->frame_navigation_count)
                page->frame_navigation_count++;
            else
                arena_release(page->document->arena, page->frame_navigations[index].url);
            page->frame_navigations[index] = (JsFrameNavigation){ frame, copy, length };
        }
    }
    JS_FreeCString(context, url);
}

// Returns 1 when this was the iframe's first insertion and its src is absent, empty or
// about:blank: HTML then runs the iframe load event steps at once (the caller fires load
// after the whole inserted subtree is connected). Every other src loads later, as a navigation.
int js_dom_frame_attach(JsPage *page, uint32_t element)
{
    int initial_insertion = 0;
    if (!js_dom_frame_of(page, element)) {
        JsPage *frame = page_create(page->tab, html_parse("", 0), "about:blank", page);
        if (!frame || install_frame(page, element, frame) != 0)
            return 0;
        initial_insertion = 1;
    }
    if (!document_has_attribute(page->document, element, "src"))
        return initial_insertion;
    uint64_t key = ((uint64_t)page->realm_id << 32) | element;
    queue_frame_load(page, element);
    for (uint32_t index = 0; index < page->frame_navigation_count; index++) {
        if (page->frame_navigations[index].frame == key)
            return 0;
    }
    return initial_insertion;
}

void js_dom_frame_src_changed(JsPage *page, uint32_t element)
{
    if (document_is_connected(page->document, element))
        queue_frame_load(page, element);
}

static JsPage *frame_by_key(JsTab *tab, uint64_t key, JsPage **parent_out)
{
    JsPage *parent = js_page_by_realm(tab, (uint32_t)(key >> 32));
    if (parent_out)
        *parent_out = parent;
    return parent ? js_dom_frame_of(parent, (uint32_t)key) : NULL;
}

int js_tab_frame_navigate(JsTab *tab, uint64_t key, Document *document, const char *url)
{
    JsPage *parent = js_page_by_realm(tab, (uint32_t)(key >> 32));
    uint32_t element = (uint32_t)key;
    if (!parent || element >= parent->document->node_count || parent->document->nodes[element].kind != NODE_ELEMENT ||
        parent->document->nodes[element].tag != TAG_IFRAME ||
        !document_is_connected(parent->document, element)) {
        document_destroy(document);
        return -1;
    }
    prune_frames(parent);
    if (!document)
        document = html_parse("", 0);
    JsPage *frame = page_create(tab, document, url, parent);
    if (!frame)
        return -1;
    frame->dirty = 1;  // its parsed <img>s are collected at the next frame image pass
    return install_frame(parent, element, frame);
}

JsTab *js_tab_create(JsProcess *process)
{
    JsTab *tab = calloc(1, sizeof *tab);
    if (!tab)
        return NULL;
    static uint32_t next_tab_id;
    tab->id = __atomic_add_fetch(&next_tab_id, 1, __ATOMIC_RELAXED);
    tab->process = process;
    tab->page_javascript = 1;
    tab->page_workers = 1;
    tab->page_script_cache = 1;
    tab->page_offscreen_video_pause = 1;
    tab->page = page_create(tab, html_parse("", 0), NULL, NULL);
    if (!tab->page) {
        free(tab);
        return NULL;
    }
    return tab;
}

void js_tab_destroy(JsTab *tab)
{
    if (!tab)
        return;
    page_destroy(tab->page);
    js_web_tab_destroy(tab);
    free(tab->console_entries);
    free(tab->console);
    free(tab->page_environment);
    free(tab);
}

void js_tab_set_page_features(JsTab *tab, const JsPageFeatures *features)
{
    tab->page_javascript = (uint8_t)(features->javascript != 0);
    tab->page_workers = (uint8_t)(features->workers != 0);
    tab->page_script_cache = (uint8_t)(features->script_cache != 0);
    tab->page_offscreen_video_pause = (uint8_t)(features->offscreen_video_pause != 0);
    free(tab->page_environment);
    tab->page_environment = features->environment ? strdup(features->environment) : NULL;
}

int js_tab_navigate(JsTab *tab, Document *document, const char *url)
{
    page_destroy(tab->page);
    tab->page = NULL;
    // The console is the tab's, so the last page's output stays; a separator says where
    // the next page's starts. The first navigation of a tab has nothing above it.
    if (tab->navigation_count > 0) {
        char line[160];
        int written = snprintf(line, sizeof line, "---- navigated to %.120s ----\n", url ? url : "");
        if (written > 0)
            js_console_append(tab, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
    }
    tab->navigation_count++;
    if (!document)
        document = html_parse("", 0);
    if (document && document->out_of_memory) {
        // The page passed the DOM caps (node count or string bytes) while parsing: it shows
        // truncated, and the error log should say why.
        static const char message[] = "page truncated: DOM node or string limit reached while parsing";
        error_log_add(ERROR_PARSE_LIMIT, tab->id, url, url ? strlen(url) : 0, message, sizeof message - 1, NULL, 0);
    }
    tab->page = page_create(tab, document, url, NULL);
    if (tab->page)
        return 0;
    tab->page = page_create(tab, html_parse("", 0), NULL, NULL);
    return -1;
}

Document *js_tab_document(JsTab *tab)
{
    return tab->page ? tab->page->document : NULL;
}

JSContext *js_tab_context(JsTab *tab)
{
    return tab->page ? tab->page->context : NULL;
}

static JsResult result_from_bytes(const char *bytes, size_t length, int is_exception)
{
    JsResult result;
    result.text = malloc(length + 1);
    result.length = result.text ? length : 0;
    result.is_exception = is_exception;
    if (result.text) {
        memcpy(result.text, bytes, length);
        result.text[length] = 0;
    }
    return result;
}

// The result outlives the call (the shell reads it after), so it is copied out of the
// page arena: one malloc per typed console line.
static JsResult result_from_value(JsPage *page, JSValueConst value, int is_exception)
{
    size_t length = 0;
    char *text = js_display_string(page->context, page->document->arena, value, &length);
    if (!text)
        return result_from_bytes("<unprintable>", 13, is_exception);
    JsResult result = result_from_bytes(text, length, is_exception);
    arena_release(page->document->arena, text);
    return result;
}

// JS_Eval wants a NUL at source[source_length]; the caller's buffer (a JNI byte array)
// has none. Returns the completion value or JS_EXCEPTION, inside the evaluation budget.
static JSValue evaluate_budgeted(JsPage *page, const char *source, size_t source_length, const char *name)
{
    char *terminated = arena_alloc(page->document->arena, source_length + 1);
    if (!terminated)
        return JS_ThrowOutOfMemory(page->context);
    memcpy(terminated, source, source_length);
    terminated[source_length] = 0;
    JSValue value = JS_Eval(page->context, terminated, source_length, name, JS_EVAL_TYPE_GLOBAL);
    arena_release(page->document->arena, terminated);
    return value;
}

JsResult js_tab_evaluate(JsTab *tab, const char *source, size_t source_length, const char *name)
{
    JsPage *page = tab->page;
    if (!page)
        return result_from_bytes("no page", 7, 1);
    if (!page->context) {
        static const char off[] = "JavaScript is off for this site";
        return result_from_bytes(off, sizeof off - 1, 1);
    }
    JsProcess *process = tab->process;
    js_budget_begin(page, process->time_budget_ms);
    JSValue value = evaluate_budgeted(page, source, source_length, name);
    JsResult result;
    if (JS_IsException(value)) {
        JSValue exception = JS_GetException(page->context);
        result = result_from_value(page, exception, 1);
        JS_FreeValue(page->context, exception);
    } else {
        result = result_from_value(page, value, 0);
        JS_FreeValue(page->context, value);
    }
    js_run_pending_jobs(page);
    js_budget_end(page);
    return result;
}

// The bytecode cache this page's scripts go through: none when its site has it off (#86).
static ScriptCache *page_script_cache(JsPage *page)
{
    return page->script_cache_allowed ? page->tab->process->script_cache : NULL;
}

// A page script: compiled through the bytecode cache (script_cache_compile decides what is
// cacheable), then run. Compile-then-run is what JS_Eval does for a global script.
static JSValue run_classic(JsPage *page, const char *source, size_t source_length, const char *name)
{
    char *terminated = arena_alloc(page->document->arena, source_length + 1);
    if (!terminated)
        return JS_ThrowOutOfMemory(page->context);
    memcpy(terminated, source, source_length);
    terminated[source_length] = 0;
    JSValue compiled = script_cache_compile(page_script_cache(page), page->document->arena, page->context, terminated, source_length, name,
                                            JS_EVAL_TYPE_GLOBAL);
    arena_release(page->document->arena, terminated);
    if (JS_IsException(compiled))
        return compiled;
    return JS_EvalFunction(page->context, compiled);
}

static int page_run_script(JsPage *page, const char *source, size_t source_length, const char *name)
{
    if (!page->context)
        return 1;
    js_budget_begin(page, page->tab->process->time_budget_ms);
    JSValue value = run_classic(page, source, source_length, name);
    int threw = JS_IsException(value);
    if (threw)
        js_report_exception(page, "Uncaught ");
    else
        JS_FreeValue(page->context, value);
    js_run_pending_jobs(page);
    js_budget_end(page);
    // currentScript is only set for the script js_tab_set_current_script named.
    page->current_script = NODE_NONE;
    return threw;
}

int js_tab_run_script(JsTab *tab, const char *source, size_t source_length, const char *name)
{
    return tab->page ? page_run_script(tab->page, source, source_length, name) : 1;
}

int js_tab_frame_run_script(JsTab *tab, uint64_t frame, const char *source, size_t source_length, const char *name)
{
    JsPage *page = frame_by_key(tab, frame, NULL);
    return page ? page_run_script(page, source, source_length, name) : 1;
}

// ---- ES modules -------------------------------------------------------------------------
//
// QuickJS does the module semantics (linking, live bindings, cycles, top-level await, one
// instance per name in a context); the browser supplies names and sources. A module's
// name is its absolute URL, so the context's module list is the realm's module map: a
// frame's modules die with its context, a page's with the page arena.
//
// Imports are fetched synchronously, while the importing module compiles. A browser
// fetches the graph in parallel first; here a graph of n files costs n round trips on the
// JS thread. The Speedometer runner is ~10 files on one host. Prefetching the graph on the
// network thread is the follow-up if that shows up on the phone.

void js_process_set_module_fetch(JsProcess *process, JsModuleFetch *fetch, void *opaque)
{
    process->module_fetch = fetch;
    process->module_fetch_opaque = opaque;
}

void js_process_set_sync_fetch(JsProcess *process, JsSyncFetch *fetch, void *opaque)
{
    process->sync_fetch = fetch;
    process->sync_fetch_opaque = opaque;
}

static int is_url_scheme_character(char character, int first)
{
    if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z'))
        return 1;
    return !first && ((character >= '0' && character <= '9') || character == '+' || character == '-' || character == '.');
}

// Length of "scheme:" at the start of text, 0 when it has none.
static size_t url_scheme_length(const char *text)
{
    size_t length = 0;
    while (text[length] && is_url_scheme_character(text[length], length == 0))
        length++;
    return length > 0 && text[length] == ':' ? length + 1 : 0;
}

// RFC 3986 5.2.4 over path[0..length) (which starts with '/'), appended to output. "." and
// ".." as the last segment leave a trailing slash, as a browser does.
static size_t remove_dot_segments(char *output, const char *path, size_t length)
{
    size_t written = 0;
    size_t position = 0;
    while (position < length) {
        // path[position] is '/': the segment runs to the next '/' or the end.
        size_t segment_start = position + 1;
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

// The import specifier resolved against the importing module's URL (QuickJS's normalize
// hook). Only URL-like specifiers resolve: absolute URLs, "/", "./" and "../". A bare
// "lodash" needs an import map, which this browser does not have, and is the same
// TypeError a browser throws. Returns js_malloc'd text, or NULL with the exception set.
char *js_module_normalize(JSContext *context, const char *base, const char *specifier, void *opaque)
{
    (void)opaque;
    size_t specifier_length = strlen(specifier);
    if (url_scheme_length(specifier) > 0)
        return js_strdup(context, specifier);
    int relative = specifier[0] == '/' || strncmp(specifier, "./", 2) == 0 || strncmp(specifier, "../", 3) == 0;
    size_t scheme_length = url_scheme_length(base);
    if (!relative || scheme_length == 0 || strncmp(base + scheme_length, "//", 2) != 0) {
        JS_ThrowTypeError(context, "Failed to resolve module specifier \"%s\" from %s: relative references must start with \"/\", \"./\" or \"../\"",
                          specifier, base);
        return NULL;
    }
    // base = scheme "//" authority path [?query] [#fragment]; only scheme, authority and
    // the path's directory are used.
    size_t authority_end = scheme_length + 2;
    while (base[authority_end] && base[authority_end] != '/' && base[authority_end] != '?' && base[authority_end] != '#')
        authority_end++;
    size_t path_end = authority_end;
    while (base[path_end] && base[path_end] != '?' && base[path_end] != '#')
        path_end++;
    // The specifier's own query and fragment stay as written.
    size_t specifier_path_length = strcspn(specifier, "?#");
    size_t capacity = authority_end + (path_end - authority_end) + specifier_length + 4;
    char *joined = js_malloc(context, capacity);
    char *output = js_malloc(context, capacity);
    if (!joined || !output) {
        js_free(context, joined);
        js_free(context, output);
        return NULL;
    }
    size_t joined_length = 0;
    if (specifier[0] == '/' && specifier[1] == '/') {
        // Scheme-relative: the specifier brings its own authority.
        memcpy(output, base, scheme_length);
        memcpy(output + scheme_length, specifier, specifier_length + 1);
        js_free(context, joined);
        return output;
    }
    if (specifier[0] != '/') {
        size_t directory_end = path_end;
        while (directory_end > authority_end && base[directory_end - 1] != '/')
            directory_end--;
        if (directory_end == authority_end) {
            joined[joined_length++] = '/';
        } else {
            memcpy(joined, base + authority_end, directory_end - authority_end);
            joined_length = directory_end - authority_end;
        }
    }
    memcpy(joined + joined_length, specifier, specifier_path_length);
    joined_length += specifier_path_length;
    memcpy(output, base, authority_end);
    size_t written = authority_end + remove_dot_segments(output + authority_end, joined, joined_length);
    memcpy(output + written, specifier + specifier_path_length, specifier_length - specifier_path_length + 1);
    js_free(context, joined);
    return output;
}

void js_set_import_meta_url(JSContext *context, JSModuleDef *module, const char *url)
{
    JSValue meta = JS_GetImportMeta(context, module);
    if (JS_IsException(meta))
        return;
    JS_DefinePropertyValueStr(context, meta, "url", JS_NewString(context, url), JS_PROP_C_W_E);
    JS_FreeValue(context, meta);
}

// QuickJS's loader hook: url is what module_normalize returned, not yet in this realm's
// module list. Compiling it resolves its own imports, recursively, through here.
static JSModuleDef *module_load(JSContext *context, const char *url, void *opaque)
{
    JsProcess *process = opaque;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page) {
        JS_ThrowTypeError(context, "page gone");
        return NULL;
    }
    if (!process->module_fetch) {
        JS_ThrowTypeError(context, "Failed to fetch module %s: no module loader", url);
        return NULL;
    }
    int64_t started = js_monotonic_ms();
    size_t length = 0;
    char *source = process->module_fetch(process->module_fetch_opaque, url, &length);
    // Waiting on the network is not the script running: the budget pauses for it.
    if (process->deadline_ms != 0)
        process->deadline_ms += js_monotonic_ms() - started;
    if (!source) {
        JS_ThrowTypeError(context, "Failed to fetch module %s", url);
        return NULL;
    }
    JSValue compiled = script_cache_compile(page_script_cache(page), page->document->arena, context, source, length, url, JS_EVAL_TYPE_MODULE);
    free(source);
    if (JS_IsException(compiled))
        return NULL;
    JSModuleDef *module = JS_VALUE_GET_PTR(compiled);
    js_set_import_meta_url(context, module, url);
    // The realm's module list keeps the module; this reference is not needed.
    JS_FreeValue(context, compiled);
    return module;
}

static int page_run_module(JsPage *page, const char *source, size_t source_length, const char *name)
{
    JSContext *context = page->context;
    if (!context)
        return 1;
    js_budget_begin(page, page->tab->process->time_budget_ms);
    page->current_script = NODE_NONE;
    int failed = 0;
    char *terminated = arena_alloc(page->document->arena, source_length + 1);
    JSValue compiled = JS_EXCEPTION;
    if (terminated) {
        memcpy(terminated, source, source_length);
        terminated[source_length] = 0;
        // Compiling fetches and compiles the whole static import graph.
        compiled = script_cache_compile(page_script_cache(page), page->document->arena, context, terminated, source_length, name,
                                        JS_EVAL_TYPE_MODULE);
        arena_release(page->document->arena, terminated);
    } else {
        JS_ThrowOutOfMemory(context);
    }
    if (JS_IsException(compiled)) {
        js_report_exception(page, "Uncaught ");
        failed = 1;
    } else {
        js_set_import_meta_url(context, JS_VALUE_GET_PTR(compiled), name);
        // Links and evaluates; the result is the evaluation's promise (top-level await),
        // and a throw in a module body is its rejection, not an exception here.
        JSValue promise = JS_EvalFunction(context, compiled);
        if (JS_IsException(promise)) {
            js_report_exception(page, "Uncaught ");
            failed = 1;
        } else {
            // A rejection of the evaluation is reported below as "Uncaught ...", once.
            forget_rejection(page, promise);
            js_run_pending_jobs(page);
            forget_rejection(page, promise);
            if (JS_PromiseState(context, promise) == JS_PROMISE_REJECTED) {
                JS_Throw(context, JS_PromiseResult(context, promise));
                js_report_exception(page, "Uncaught ");
                failed = 1;
            }
            JS_FreeValue(context, promise);
        }
    }
    js_run_pending_jobs(page);
    js_budget_end(page);
    return failed;
}

int js_tab_run_module(JsTab *tab, const char *source, size_t source_length, const char *name)
{
    return tab->page ? page_run_module(tab->page, source, source_length, name) : 1;
}

int js_tab_frame_run_module(JsTab *tab, uint64_t frame, const char *source, size_t source_length, const char *name)
{
    JsPage *page = frame_by_key(tab, frame, NULL);
    return page ? page_run_module(page, source, source_length, name) : 1;
}

static void page_dispatch_loaded(JsPage *page)
{
    page->parsed_scripts_done = 1;
    int64_t budget = page->tab->process->time_budget_ms;
    js_budget_begin(page, budget);
    js_dom_dispatch(page, DOCUMENT_NODE_INDEX, "DOMContentLoaded", 1, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
    // Media elements delay the load event while resource selection is under way (HTML): their
    // queued events (loadstart, errors) go before window load.
    media_page_run(page);
    js_budget_begin(page, budget);
    js_dom_dispatch(page, TARGET_WINDOW, "load", 0, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

void js_tab_dispatch_loaded(JsTab *tab)
{
    if (tab->page)
        page_dispatch_loaded(tab->page);
}

Document *js_tab_frame_document(JsTab *tab, uint64_t frame)
{
    JsPage *page = frame_by_key(tab, frame, NULL);
    return page ? page->document : NULL;
}

void js_tab_frame_dispatch_loaded(JsTab *tab, uint64_t frame)
{
    JsPage *parent;
    JsPage *page = frame_by_key(tab, frame, &parent);
    if (!page)
        return;
    uint32_t element = page->frame_element;
    // Styled before load, as a browser renders a document before its load event: the
    // runner times the steps that follow, and they should not pay for the first style.
    layout_compute_styles(page->document, page->frame_size[0]);
    page_dispatch_loaded(page);
    // The frame's listeners may have removed the iframe; the parent's load event needs it.
    if (js_dom_frame_of(parent, element) != page)
        return;
    js_budget_begin(parent, parent->tab->process->time_budget_ms);
    js_dom_dispatch(parent, element, "load", 0, 0);
    js_run_pending_jobs(parent);
    js_budget_end(parent);
}

int js_tab_dispatch_click(JsTab *tab, uint32_t node)
{
    JsPage *page = tab->page;
    if (!page || node >= page->document->node_count)
        return 0;
    js_budget_begin(page, tab->process->time_budget_ms);
    int prevented = js_dom_dispatch(page, node, "click", 1, 1);
    js_run_pending_jobs(page);
    js_budget_end(page);
    return prevented;
}

// The element a tap activates, walking up from the node hit: the nearest form control,
// a <label>'s control, or nothing (links are looked up after the listeners ran).
// *via_label is set when the control came from a label, not from an ancestor.
static uint32_t activation_target(Document *document, uint32_t node, int *via_label)
{
    *via_label = 0;
    for (uint32_t current = node; current != NODE_NONE; current = document->nodes[current].parent) {
        const Node *element = &document->nodes[current];
        if (element->kind != NODE_ELEMENT)
            continue;
        if (element->tag == TAG_A && document_has_attribute(document, current, "href"))
            return NODE_NONE;
        FormKind kind = form_kind(document, current);
        if (kind != FORM_KIND_NONE && kind != FORM_KIND_OPTION)
            return current;
        size_t name_length;
        const char *name = document_element_name(document, current, &name_length);
        if (name_length == 5 && memcmp(name, "label", 5) == 0) {
            uint32_t control = form_label_control(document, current);
            if (control != NODE_NONE) {
                *via_label = 1;
                return control;
            }
        }
    }
    return NODE_NONE;
}

// Click on control with the spec's pre-activation: a checkbox or radio changes before
// the click event so listeners read the new state, and goes back if one cancels it.
// Then the activation behaviour. Runs inside a budget the caller opened. from_script
// (element.click()): no focus moves and no microtask checkpoint, the caller's script is
// still on the stack.
static void activate_control(JsPage *page, uint32_t click_target, uint32_t control, int from_script)
{
    Document *document = page->document;
    FormKind kind = form_kind(document, control);
    int disabled = form_disabled(document, control);
    int old_checked = 0;
    uint32_t old_radio = NODE_NONE;
    if (!disabled && kind == FORM_KIND_CHECKBOX) {
        old_checked = form_checked(document, control);
        form_set_checked(document, control, !old_checked);
    } else if (!disabled && kind == FORM_KIND_RADIO) {
        old_radio = form_checked_radio_in_group(document, control);
        form_set_checked(document, control, 1);
    }
    // Disabled controls get no click at all (browsers drop it).
    int prevented = disabled ? 1 : js_dom_dispatch(page, click_target, "click", 1, 1);
    if (!from_script)
        js_run_pending_jobs(page);
    if (prevented) {
        if (!disabled && kind == FORM_KIND_CHECKBOX)
            form_set_checked(document, control, old_checked);
        if (!disabled && kind == FORM_KIND_RADIO) {
            if (old_radio != NODE_NONE)
                form_set_checked(document, old_radio, 1);
            else
                form_set_checked(document, control, 0);
        }
        page->dirty = 1;
        return;
    }
    page->dirty = 1;
    switch (kind) {
    case FORM_KIND_CHECKBOX:
    case FORM_KIND_RADIO:
        if (!from_script)
            js_dom_focus(page, control);
        if (kind == FORM_KIND_CHECKBOX || old_radio != control) {
            js_dom_dispatch(page, control, "input", 1, 0);
            js_dom_dispatch(page, control, "change", 1, 0);
        }
        break;
    case FORM_KIND_SUBMIT:
        if (!from_script)
            js_dom_focus(page, NODE_NONE);
        js_dom_submit(page, form_owner(document, control), control, 1);
        break;
    case FORM_KIND_RESET: {
        if (!from_script)
            js_dom_focus(page, NODE_NONE);
        uint32_t form = form_owner(document, control);
        if (form != NODE_NONE)
            js_dom_reset(page, form);
        break;
    }
    case FORM_KIND_SELECT:
        if (from_script)
            break;
        js_dom_focus(page, control);
        page->open_select = control;
        break;
    default:
        // Text fields take focus (the shell then shows the keyboard); buttons too.
        if (!from_script)
            js_dom_focus(page, control);
        break;
    }
    if (!from_script)
        js_run_pending_jobs(page);
}

void js_dom_element_click(JsPage *page, uint32_t node)
{
    Document *document = page->document;
    for (uint32_t index = 0; index < page->clicking_count; index++) {
        if (page->clicking[index] == node)
            return;
    }
    // Deeper nesting than the set holds is a script clicking in a loop through listeners;
    // dropping the click there is what the flag would do a few levels later anyway.
    if (page->clicking_count == sizeof page->clicking / sizeof page->clicking[0])
        return;
    page->clicking[page->clicking_count++] = node;
    int via_label;
    uint32_t control = activation_target(document, node, &via_label);
    if (control != NODE_NONE) {
        int prevented = via_label ? js_dom_dispatch(page, node, "click", 1, 1) : 0;
        if (!prevented)
            activate_control(page, via_label ? control : node, control, 1);
    } else if (!js_dom_dispatch(page, node, "click", 1, 1)) {
        js_dom_summary_activate(page, node);
    }
    page->clicking_count--;
}

char *js_tab_click(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, float x, float y, uint32_t *hit,
                   size_t *href_length)
{
    *href_length = 0;
    *hit = NODE_NONE;
    JsPage *page = tab->page;
    if (!page)
        return NULL;
    media_user_activation(page);
    page->activation_ms = js_monotonic_ms();
    // Hit test the geometry on screen: if the viewport height changed since that list was
    // laid out, lay out at the old height for this one question (rare: one frame's window;
    // costs a restyle when media queries or vh units depend on the height).
    float current_height = layout_viewport_height();
    int stale = tab->layout_width > 0 && tab->layout_viewport_height > 0 && tab->layout_viewport_height != current_height;
    if (stale)
        layout_set_viewport(tab->layout_viewport_height, 0);
    uint32_t node = layout_hit_test(page->document, metrics, width, frame, x, y);
    if (stale)
        layout_set_viewport(current_height, 0);
    *hit = node;
    int64_t budget = tab->process->time_budget_ms;
    if (node == NODE_NONE) {
        js_tab_blur(tab);
        return NULL;
    }
    int via_label;
    uint32_t control = activation_target(page->document, node, &via_label);
    if (control != NODE_NONE) {
        js_budget_begin(page, budget);
        // A label gets its own click first; its activation then clicks the control.
        int prevented = via_label ? js_dom_dispatch(page, node, "click", 1, 1) : 0;
        if (!prevented)
            activate_control(page, via_label ? control : node, control, 0);
        js_run_pending_jobs(page);
        js_budget_end(page);
        return NULL;
    }
    if (js_tab_dispatch_click(tab, node))
        return NULL;
    js_budget_begin(page, budget);
    int toggled = js_dom_summary_activate(page, node);
    js_run_pending_jobs(page);
    js_budget_end(page);
    if (toggled)
        return NULL;
    // A media element's controls (#89): the tap plays or pauses it.
    if (tab->page == page && media_controls_tap(page, node))
        return NULL;
    // Tapping page content takes focus away from a field (and the keyboard with it).
    js_tab_blur(tab);
    // The default action: follow the nearest link around the target. Looked up after the
    // listeners ran, in the DOM they left behind (a listener may have rewritten href).
    const Document *document = tab->page->document;
    for (uint32_t current = node; current != NODE_NONE; current = document->nodes[current].parent) {
        const Node *element = &document->nodes[current];
        if (element->kind != NODE_ELEMENT || element->tag != TAG_A)
            continue;
        size_t length;
        const char *href = document_attribute(document, current, "href", &length);
        if (!href)
            continue;
        // A fragment link stays in the page: location.assign (the prelude) updates the URL,
        // pushes a history entry through the shell's requests and queues hashchange. The
        // shell used to drop "#..." links, so in-page tabs like Speedometer's Details never
        // opened. Without the prelude (tests), the shell still gets the href.
        if (length > 0 && href[0] == '#' && !JS_IsUndefined(page->hooks)) {
            JSContext *context = page->context;
            JSValue global = JS_GetGlobalObject(context);
            JSValue location = JS_GetPropertyStr(context, global, "location");
            JSValue assign = JS_GetPropertyStr(context, location, "assign");
            JSValue target = JS_NewStringLen(context, href, length);
            js_budget_begin(page, budget);
            JSValue result = JS_IsFunction(context, assign) ? JS_Call(context, assign, location, 1, (JSValueConst *)&target) : JS_UNDEFINED;
            if (JS_IsException(result))
                js_report_exception(page, "Uncaught ");
            js_run_pending_jobs(page);
            js_budget_end(page);
            JS_FreeValue(context, result);
            JS_FreeValue(context, target);
            JS_FreeValue(context, assign);
            JS_FreeValue(context, location);
            JS_FreeValue(context, global);
            return NULL;
        }
        char *copy = arena_alloc(document->arena, length + 1);
        if (!copy)
            return NULL;
        memcpy(copy, href, length);
        copy[length] = 0;
        *href_length = length;
        return copy;
    }
    return NULL;
}

void js_tab_form_state(JsTab *tab, JsFormState *state)
{
    memset(state, 0, sizeof *state);
    state->focused = NODE_NONE;
    state->open_select = NODE_NONE;
    JsPage *page = tab->page;
    if (!page)
        return;
    state->focused = page->document->focused;
    state->focused_kind = state->focused != NODE_NONE ? (int)form_kind(page->document, state->focused) : FORM_KIND_NONE;
    state->focus_generation = page->focus_generation;
    state->open_select = page->open_select;
    page->open_select = NODE_NONE;
    state->has_submission = page->has_submission;
}

int js_tab_take_submission(JsTab *tab, FormSubmission *submission)
{
    JsPage *page = tab->page;
    if (!page || !page->has_submission)
        return 0;
    *submission = page->submission;
    page->has_submission = 0;
    return 1;
}

int js_tab_edit(JsTab *tab, const uint16_t *text, size_t text_units, uint32_t caret_units, uint32_t composition_start_units,
                uint32_t composition_end_units)
{
    JsPage *page = tab->page;
    if (!page || page->document->focused == NODE_NONE)
        return 0;
    uint32_t field = page->document->focused;
    int changed = form_edit_sync(page->document, field, text, text_units, caret_units, composition_start_units, composition_end_units);
    page->dirty = 1;
    if (changed <= 0)
        return 0;
    js_budget_begin(page, tab->process->time_budget_ms);
    js_dom_dispatch(page, field, "input", 1, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
    return 1;
}

void js_tab_enter(JsTab *tab)
{
    JsPage *page = tab->page;
    if (!page)
        return;
    Document *document = page->document;
    uint32_t field = document->focused;
    FormKind kind = field != NODE_NONE ? form_kind(document, field) : FORM_KIND_NONE;
    if (kind != FORM_KIND_TEXT && kind != FORM_KIND_PASSWORD)
        return;
    js_budget_begin(page, tab->process->time_budget_ms);
    // The key events come first, as in other browsers: a search box bound to keydown/keyup Enter
    // (libgen.pw's Vue input has no form at all, #126) only ever hears about Enter this way, and a
    // prevented keydown means the page handled it, so neither keypress nor the implicit submission
    // happens. keyup goes out last either way.
    int handled = js_dom_dispatch_key(page, field, "keydown", "Enter", 13, 0);
    if (!handled)
        handled = js_dom_dispatch_key(page, field, "keypress", "Enter", 13, 13);
    if (handled || document->focused != field) {
        js_dom_dispatch_key(page, field, "keyup", "Enter", 13, 0);
        js_run_pending_jobs(page);
        js_budget_end(page);
        return;
    }
    FormControl *control = form_control(document, field);
    if (control && control->changed_since_focus) {
        control->changed_since_focus = 0;
        js_dom_dispatch(page, field, "change", 1, 0);
    }
    uint32_t form = form_owner(document, field);
    if (form != NODE_NONE) {
        int allowed;
        uint32_t submitter = form_implicit_submitter(document, form, &allowed);
        if (allowed && submitter != NODE_NONE)
            activate_control(page, submitter, submitter, 0);
        else if (allowed)
            js_dom_submit(page, form, NODE_NONE, 1);
    }
    js_dom_dispatch_key(page, field, "keyup", "Enter", 13, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

void js_tab_choose_option(JsTab *tab, uint32_t select, int32_t index)
{
    JsPage *page = tab->page;
    if (!page || form_kind(page->document, select) != FORM_KIND_SELECT)
        return;
    if (form_select_index(page->document, select) == index)
        return;
    form_set_select_index(page->document, select, index);
    page->dirty = 1;
    js_budget_begin(page, tab->process->time_budget_ms);
    js_dom_dispatch(page, select, "input", 1, 0);
    js_dom_dispatch(page, select, "change", 1, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

void js_tab_blur(JsTab *tab)
{
    JsPage *page = tab->page;
    if (!page || page->document->focused == NODE_NONE)
        return;
    js_budget_begin(page, tab->process->time_budget_ms);
    js_dom_focus(page, NODE_NONE);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

uint32_t js_tab_page_serial(JsTab *tab)
{
    return tab->navigation_count;
}

uint32_t js_tab_image_requests(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, float viewport_top,
                               float viewport_bottom, ImageRequest *output, uint32_t capacity)
{
    JsPage *page = tab->page;
    if (!page)
        return 0;
    Document *document = page->document;
    uint32_t count_before = document->image_count;
    uint32_t broken_before = 0;
    for (uint32_t index = 0; index < document->image_count; index++)
        broken_before += document->images[index].state == IMAGE_BROKEN;
    image_collect(document, width);
    // Backgrounds from the styles of the layout the shell just showed (it asks after each).
    image_collect_backgrounds(document);
    uint32_t broken_after = 0;
    for (uint32_t index = 0; index < document->image_count; index++)
        broken_after += document->images[index].state == IMAGE_BROKEN;
    // Images with no source turned BROKEN while collecting: their alt box may differ from
    // what the last layout drew. Only then: the shell asks after every layout, and an
    // unconditional dirty would relayout forever.
    if (broken_after != broken_before || document->image_count != count_before)
        page->dirty = 1;
    if (document->image_count == 0)
        return 0;
    float *tops = arena_alloc(frame, (size_t)document->image_count * 2 * sizeof *tops);
    if (!tops)
        return 0;
    float *bottoms = tops + document->image_count;
    layout_image_boxes(document, metrics, width, frame, tops, bottoms);
    image_update_boxes(document, tops, bottoms, document->image_count);
    arena_release(frame, tops);
    image_set_viewport(document, viewport_top, viewport_bottom);
    return image_requests(document, width, output, capacity);
}

// An <img>'s load or error event, once its fetch has settled (m10): pages and tests wait
// on them (onload sizing, testharness's image tests). Not cancelable, does not bubble.
static void dispatch_image_event(JsPage *page, uint32_t index, const char *type)
{
    if (index >= page->document->image_count || page->document->images[index].background)
        return;
    js_budget_begin(page, page->tab->process->time_budget_ms);
    js_dom_dispatch(page, page->document->images[index].node, type, 0, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

int js_tab_image_install(JsTab *tab, uint32_t serial, uint32_t index, DecodedImage *decoded)
{
    if (!tab->page || serial != tab->navigation_count) {
        image_decoded_free(decoded);
        return 0;
    }
    int installed = image_install(tab->page->document, index, decoded);
    tab->page->dirty |= installed;
    tab->page->document->layout_generation += installed;
    if (installed)
        dispatch_image_event(tab->page, index, "load");
    return installed;
}

int js_tab_image_install_platform(JsTab *tab, uint32_t serial, uint32_t index, uint32_t pixel_width, uint32_t pixel_height,
                                  uint32_t natural_width, uint32_t natural_height)
{
    if (!tab->page || serial != tab->navigation_count)
        return 0;
    int installed = image_install_platform(tab->page->document, index, pixel_width, pixel_height, natural_width, natural_height);
    tab->page->dirty |= installed;
    tab->page->document->layout_generation += installed;
    if (installed)
        dispatch_image_event(tab->page, index, "load");
    return installed;
}

void js_tab_image_broken(JsTab *tab, uint32_t serial, uint32_t index)
{
    if (!tab->page || serial != tab->navigation_count)
        return;
    image_mark_broken(tab->page->document, index);
    tab->page->dirty = 1;
    tab->page->document->layout_generation++;
    dispatch_image_event(tab->page, index, "error");
}

static uint32_t frame_image_requests(JsPage *page, JsFrameImageRequest *output, uint32_t capacity)
{
    uint32_t written = 0;
    prune_frames(page);
    for (uint32_t index = 0; index < page->frame_count && written < capacity; index++) {
        JsPage *frame = page->frames[index];
        Document *document = frame->document;
        float width = frame->frame_size[0] > 0 ? frame->frame_size[0] : 300;
        // A frame's dirty is taken here (the top page's is the shell's, js_tab_take_dirty): the
        // collection walks the whole tree, and this runs after every script.
        if (frame->dirty) {
            frame->dirty = 0;
            image_collect(document, width);
            for (uint32_t at = 0; at < document->image_count; at++) {
                if (!document->images[at].background)
                    document->images[at].unrendered = 1;  // asked for whatever its box: see js_seam.h
            }
        }
        ImageRequest requests[32];
        uint32_t room = capacity - written < 32 ? capacity - written : 32;
        uint32_t count = image_requests(document, width, requests, room);
        for (uint32_t at = 0; at < count; at++) {
            JsFrameImageRequest *request = &output[written++];
            request->realm = frame->realm_id;
            request->base = frame->url ? frame->url : "";
            request->source = document->strings + requests[at].source_offset;
            request->request = requests[at];
            request->version = document->images[requests[at].index].generation;
        }
        written += frame_image_requests(frame, output + written, capacity - written);
    }
    return written;
}

uint32_t js_tab_frame_image_requests(JsTab *tab, JsFrameImageRequest *output, uint32_t capacity)
{
    return tab->page ? frame_image_requests(tab->page, output, capacity) : 0;
}

Document *js_tab_frame_image_document(JsTab *tab, uint32_t realm)
{
    JsPage *page = js_page_by_realm(tab, realm);
    return page && page->frame_element != NODE_NONE ? page->document : NULL;
}

void js_tab_frame_image_settled(JsTab *tab, uint32_t realm, uint32_t index, uint32_t version, DecodedImage *decoded,
                                const uint32_t *platform_size)
{
    JsPage *page = js_page_by_realm(tab, realm);
    Document *document = page && page->frame_element != NODE_NONE ? page->document : NULL;
    if (!document || index >= document->image_count || document->images[index].generation != version) {
        if (decoded)
            image_decoded_free(decoded);
        return;
    }
    // As the top document's: an image no longer LOADING (cancelled, collected again) takes no
    // answer and fires nothing.
    const char *type = "error";
    if (decoded) {
        if (!image_install(document, index, decoded))
            return;
        PageImage *image = &document->images[index];
        if (image->state == IMAGE_DECODED && image->pixels)
            image_uploaded(document, index);  // nothing paints a frame's images: the pixels go now
        type = "load";
    } else if (platform_size) {
        if (!image_install_platform(document, index, platform_size[0], platform_size[1], platform_size[2], platform_size[3]))
            return;
        type = "load";
    } else {
        image_mark_broken(document, index);
    }
    document->layout_generation++;
    dispatch_image_event(page, index, type);
}

// The page's timers, then each frame's (depth first).
static void page_run_timers(JsPage *page)
{
    js_dom_run_timers(page);
    prune_frames(page);
    for (uint32_t index = 0; index < page->frame_count; index++)
        page_run_timers(page->frames[index]);
}

// The soonest due timer in the page and its frames, read after everything ran: a callback in
// one document can add a timer to another that already had its turn in this pass. That is
// every cross-document postMessage (a 0 ms task in the receiving window, prelude.js), and
// taking each page's answer from its own turn lost them: a frame's message to its parent sat
// until something else woke the tab (#151; #148 saw it as a frame's timer "never firing").
static int64_t page_next_timer(JsPage *page)
{
    int64_t next = js_dom_next_timer(page);
    for (uint32_t index = 0; index < page->frame_count; index++) {
        int64_t frame_next = page_next_timer(page->frames[index]);
        if (frame_next >= 0 && (next < 0 || frame_next < next))
            next = frame_next;
    }
    return next;
}

// Timers, then the media core (its tasks, the players' ticks: #89), which runs on pages
// without JavaScript too. One answer: ms until either wants to run again, timers counted after
// the media ran (its events run script, which can set them).
static int64_t page_run_timers_and_media(JsPage *page)
{
    page_run_timers(page);
    int64_t media = media_page_run(page);
    int64_t next = page_next_timer(page);
    if (media >= 0 && (next < 0 || media < next))
        next = media;
    return next;
}

int64_t js_tab_run_timers(JsTab *tab)
{
    if (!tab->page)
        return -1;
    return page_run_timers_and_media(tab->page);
}

int js_tab_take_dirty(JsTab *tab)
{
    if (!tab->page)
        return 0;
    int dirty = tab->page->dirty;
    tab->page->dirty = 0;
    if (tab->layout_width > 0 && tab->layout_viewport_height != layout_viewport_height())
        dirty = 1;
    return dirty;
}

void js_tab_note(JsTab *tab, const char *text, size_t length)
{
    js_console_append(tab, text, length);
    js_console_append(tab, "\n", 1);
}

void js_result_free(JsResult *result)
{
    free(result->text);
    result->text = NULL;
    result->length = 0;
}

// Waiting entries may hold back at most this much console text written after them (browser
// lines, primitive logs): past it the oldest are settled unread, so a closed console never sits
// on a page's whole output waiting for one logged object.
#define CONSOLE_HELD_TEXT_LIMIT (256 * 1024)

const char *js_tab_console(JsTab *tab, size_t *length)
{
    while (tab->console_entry_count > 0 && tab->console_length - console_entry_at(tab, 0)->offset > CONSOLE_HELD_TEXT_LIMIT)
        console_settle_oldest(tab, CONSOLE_UNREAD);
    size_t ready = tab->console_entry_count ? console_entry_at(tab, 0)->offset : tab->console_length;
    *length = ready;
    return ready ? tab->console : NULL;
}

void js_tab_console_consume(JsTab *tab, size_t length)
{
    size_t ready = tab->console_entry_count ? console_entry_at(tab, 0)->offset : tab->console_length;
    if (length > ready)
        length = ready;
    if (length == 0)
        return;
    memmove(tab->console, tab->console + length, tab->console_length - length + 1);
    tab->console_length -= length;
    for (uint32_t index = 0; index < tab->console_entry_count; index++)
        console_entry_at(tab, index)->offset -= length;
    // "since last read": what was over the cap has now been read.
    tab->console_overflowed = 0;
}

uint32_t js_tab_console_waiting(JsTab *tab)
{
    return tab->console_entry_count;
}

uint32_t js_tab_console_format(JsTab *tab)
{
    uint32_t count = tab->console_entry_count;
    if (count == 0 || !tab->page)
        return 0;
    // The page's code runs (getters, toString): under the script budget like any of it, unless
    // a budget is already running (a caller inside script).
    JsProcess *process = tab->process;
    int budgeted = process->deadline_ms == 0 && tab->page->runtime != NULL;
    if (budgeted)
        js_budget_begin(tab->page, process->time_budget_ms);
    // Only those waiting now: a getter that logs gets its entry formatted next time, not in a loop.
    for (uint32_t index = 0; index < count && tab->console_entry_count > 0; index++)
        console_settle_oldest(tab, CONSOLE_READ);
    if (budgeted)
        js_budget_end(tab->page);
    return count;
}

// Everything, the waiting entries too: they are let go unread.
void js_tab_clear_console(JsTab *tab)
{
    while (tab->console_entry_count > 0) {
        JsConsoleEntry entry = *console_entry_at(tab, 0);
        tab->console_entry_first = (tab->console_entry_first + 1) % CONSOLE_PENDING_LIMIT;
        tab->console_entry_count--;
        console_entry_release(&entry);
    }
    tab->console_generation++;
    tab->console_length = 0;
    tab->console_overflowed = 0;
    if (tab->console)
        tab->console[0] = 0;
}
