// The per-URL bytecode cache (#63): a second visit reads a script's bytecode back from the
// cache directory instead of compiling it; a changed script, a corrupted or truncated file,
// or a file from another engine build is compiled again; inline and small scripts are left
// alone; modules and their imports are cached too; the directory stays under its cap.
// Files are written by the cache's writer thread (#65): the JS thread only queues them, a full
// queue drops the write instead of waiting, a reader never sees half a file, and closing the
// cache finishes what is queued.
#include <dirent.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static char directory[256];

// Every test script is padded past the cache's size floor with a comment, so the cached
// path is the one under test.
static char *padded(const char *body, size_t *length)
{
    size_t body_length = strlen(body);
    size_t padding = 6000;
    char *source = malloc(body_length + padding + 8);
    memcpy(source, body, body_length);
    memcpy(source + body_length, "\n/*", 3);
    memset(source + body_length + 3, 'p', padding);
    memcpy(source + body_length + 3 + padding, "*/\n", 4);
    *length = body_length + padding + 6;
    return source;
}

static int cache_files(void)
{
    int count = 0;
    DIR *listing = opendir(directory);
    if (!listing)
        return -1;
    for (struct dirent *entry; (entry = readdir(listing));) {
        size_t length = strlen(entry->d_name);
        if (length > 3 && strcmp(entry->d_name + length - 3, ".bc") == 0)
            count++;
    }
    closedir(listing);
    return count;
}

static void cache_file_path(char *path, size_t capacity)
{
    path[0] = 0;
    DIR *listing = opendir(directory);
    for (struct dirent *entry; listing && (entry = readdir(listing));) {
        size_t length = strlen(entry->d_name);
        if (length > 3 && strcmp(entry->d_name + length - 3, ".bc") == 0)
            snprintf(path, capacity, "%s/%s", directory, entry->d_name);
    }
    if (listing)
        closedir(listing);
}

static void empty_directory(void)
{
    DIR *listing = opendir(directory);
    for (struct dirent *entry; listing && (entry = readdir(listing));) {
        if (entry->d_name[0] == '.')
            continue;
        char path[512];
        snprintf(path, sizeof path, "%s/%s", directory, entry->d_name);
        unlink(path);
    }
    if (listing)
        closedir(listing);
}

// One page running one script; returns as soon as the page is done, writes may still be queued.
static char *run_page(JsProcess *process, const char *script_url, const char *body)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://a.example/page.html");
    size_t length;
    char *source = padded(body, &length);
    js_tab_run_script(tab, source, length, script_url);
    free(source);
    char *console = take_console(tab);
    js_tab_destroy(tab);
    return console;
}

// run_page, then wait for the writer thread to finish what the page queued.
static char *visit(JsProcess *process, const char *script_url, const char *body)
{
    char *console = run_page(process, script_url, body);
    script_cache_flush(process->script_cache);
    return console;
}

static const char script[] = "function g(a) { return a * 7 }\nconsole.log('ran', g(6), String(g));\nnull.boom;";

static void test_hit_and_miss(void)
{
    JsProcess *process = js_process_create();
    check(js_process_set_script_cache(process, directory, "engine-1", 1 << 20) == 0, "cache_opens", NULL);
    char *first = visit(process, "https://a.example/app.js", script);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.misses == 1 && stats.writes == 1 && stats.hits == 0 && cache_files() == 1, "first_visit_compiles_and_writes", first);
    char *second = visit(process, "https://a.example/app.js", script);
    js_process_script_cache_stats(process, &stats);
    check(stats.hits == 1 && stats.writes == 1, "second_visit_reads_bytecode", second);
    // Same console both times: the result, the function's source text (kept in the cache:
    // Function.prototype.toString must not change between visits), the error's file:line.
    check(strstr(second, "ran 42 function g(a) { return a * 7 }") != NULL && strstr(second, "app.js:3") != NULL &&
              strcmp(first, second) == 0,
          "cached_script_behaves_the_same", second);
    free(first);
    free(second);
    char *changed = visit(process, "https://a.example/app.js", "console.log('v2')");
    js_process_script_cache_stats(process, &stats);
    check(stats.misses == 2 && stats.writes == 2 && cache_files() == 1 && strstr(changed, "v2") != NULL, "changed_script_replaces_its_entry",
          changed);
    free(changed);
    js_process_destroy(process);
}

static void corrupt_file(int truncate_it)
{
    char path[512];
    cache_file_path(path, sizeof path);
    FILE *file = fopen(path, "r+b");
    if (!file)
        return;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    if (truncate_it) {
        fclose(file);
        truncate(path, size / 2);
        return;
    }
    fseek(file, size / 2, SEEK_SET);
    int byte = fgetc(file);
    fseek(file, size / 2, SEEK_SET);
    fputc(byte ^ 0x5A, file);
    fclose(file);
}

static void test_rejections(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    free(visit(process, "https://a.example/app.js", script));
    corrupt_file(0);
    char *after_flip = visit(process, "https://a.example/app.js", script);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.rejected_corrupt == 1 && stats.hits == 0 && strstr(after_flip, "ran 42") != NULL, "flipped_byte_rejected_before_reading",
          after_flip);
    free(after_flip);
    corrupt_file(1);
    char *after_truncate = visit(process, "https://a.example/app.js", script);
    js_process_script_cache_stats(process, &stats);
    check(stats.rejected_corrupt == 2 && strstr(after_truncate, "ran 42") != NULL, "truncated_file_rejected", after_truncate);
    free(after_truncate);
    js_process_destroy(process);
    // Another engine build: the same file is stale, never read.
    JsProcess *other = js_process_create();
    js_process_set_script_cache(other, directory, "engine-2", 1 << 20);
    char *stale = visit(other, "https://a.example/app.js", script);
    js_process_script_cache_stats(other, &stats);
    check(stats.rejected_engine == 1 && stats.hits == 0 && stats.writes == 1 && strstr(stale, "ran 42") != NULL, "other_engine_build_rejected",
          stale);
    free(stale);
    js_process_destroy(other);
}

static void test_not_cached(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    free(visit(process, "https://a.example/page.html inline script 1", script));
    free(visit(process, "<test>", script));
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://a.example/page.html");
    static const char small[] = "console.log('small')";
    js_tab_run_script(tab, small, sizeof small - 1, "https://a.example/small.js");
    js_tab_destroy(tab);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.writes == 0 && stats.misses == 0 && cache_files() == 0, "inline_named_and_small_scripts_not_cached", NULL);
    js_process_destroy(process);
}

// Modules: https://m.example/<name> from memory, each padded past the size floor.
static int lib_offline;

static char *module_fetch(void *opaque, const char *url, size_t *length)
{
    (void)opaque;
    if (strcmp(url, "https://m.example/lib.mjs") == 0 && !lib_offline)
        return padded("export const seven = 7; export function times(a) { return a * seven }", length);
    return NULL;
}

static char *module_visit(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://m.example/page.html");
    size_t length;
    char *source = padded("import { times } from './lib.mjs'; console.log('module', times(6), import.meta.url);", &length);
    js_tab_run_module(tab, source, length, "https://m.example/main.mjs");
    free(source);
    char *console = take_console(tab);
    js_tab_destroy(tab);
    script_cache_flush(process->script_cache);
    return console;
}

static void test_modules(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_module_fetch(process, module_fetch, NULL);
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    char *first = module_visit(process);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.misses == 2 && stats.writes == 2 && cache_files() == 2, "module_and_import_cached", first);
    char *second = module_visit(process);
    js_process_script_cache_stats(process, &stats);
    check(stats.hits == 2 && strstr(second, "module 42 https://m.example/main.mjs") != NULL && strcmp(first, second) == 0,
          "cached_module_graph_runs_the_same", second);
    free(first);
    free(second);
    // A cached module whose import cannot be fetched now: reported once, nothing crashes, and
    // the same page works again once the import is back (run under ASan by tests/run.sh's
    // sanitized mode: this is the bug #53 shape, a module failing after others were loaded).
    lib_offline = 1;
    js_process_set_module_fetch(process, module_fetch, NULL);
    char *offline = module_visit(process);
    lib_offline = 0;
    char *back = module_visit(process);
    check(strstr(offline, "Uncaught") != NULL && strstr(offline, "module 42") == NULL && strstr(back, "module 42") != NULL,
          "cached_module_with_failing_import_fails_cleanly", offline);
    free(offline);
    free(back);
    js_process_destroy(process);
}

static void test_cap(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    // An entry is ~310 bytes (the padding is a comment: no function's source keeps it), so a
    // 1500-byte cap holds four or five.
    js_process_set_script_cache(process, directory, "engine-1", 1500);
    for (int index = 0; index < 10; index++) {
        char url[64];
        snprintf(url, sizeof url, "https://a.example/s%d.js", index);
        free(visit(process, url, script));
        // A hit keeps an entry fresh: s0 is read again after every write.
        free(visit(process, "https://a.example/s0.js", script));
    }
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    struct stat info;
    long total = 0;
    DIR *listing = opendir(directory);
    for (struct dirent *entry; listing && (entry = readdir(listing));) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", directory, entry->d_name);
        if (entry->d_name[0] != '.' && stat(path, &info) == 0)
            total += info.st_size;
    }
    if (listing)
        closedir(listing);
    char detail[160];
    snprintf(detail, sizeof detail, "total %ld B, evictions %llu, bytes %llu, files %d", total, (unsigned long long)stats.evictions,
             (unsigned long long)stats.bytes, cache_files());
    check(total <= 1500 && stats.evictions > 0 && (uint64_t)total == stats.bytes, "directory_stays_under_cap", detail);
    char *last = visit(process, "https://a.example/s0.js", script);
    ScriptCacheStats after;
    js_process_script_cache_stats(process, &after);
    check(after.hits == stats.hits + 1, "recently_read_entry_survives_eviction", detail);
    free(last);
    js_process_destroy(process);
}

// The JS thread queues the file and returns; the writer thread writes it.
static void test_write_is_queued(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    script_cache_pause_writer(process->script_cache, 1);
    char *first = run_page(process, "https://a.example/app.js", script);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.misses == 1 && stats.queued == 1 && stats.writes == 0 && cache_files() == 0 && strstr(first, "ran 42") != NULL,
          "miss_queues_the_write_and_returns", first);
    free(first);
    // The same script again before the file exists: compiled (a miss), not queued twice.
    char *again = run_page(process, "https://a.example/app.js", script);
    js_process_script_cache_stats(process, &stats);
    check(stats.misses == 2 && stats.queued == 1 && stats.hits == 0 && strstr(again, "ran 42") != NULL, "pending_key_not_queued_twice", again);
    free(again);
    script_cache_pause_writer(process->script_cache, 0);
    script_cache_flush(process->script_cache);
    js_process_script_cache_stats(process, &stats);
    check(stats.queued == 0 && stats.writes == 1 && cache_files() == 1, "writer_thread_writes_it", NULL);
    char *hit = visit(process, "https://a.example/app.js", script);
    js_process_script_cache_stats(process, &stats);
    check(stats.hits == 1 && strstr(hit, "ran 42") != NULL, "written_file_is_read_back", hit);
    free(hit);
    js_process_destroy(process);
}

// A writer that cannot keep up costs the JS thread nothing: past the queue's bound, writes
// are dropped (the next visit compiles and queues again).
static void test_full_queue_drops(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    script_cache_pause_writer(process->script_cache, 1);
    for (int index = 0; index < SCRIPT_CACHE_QUEUE_JOBS + 5; index++) {
        char url[64];
        snprintf(url, sizeof url, "https://a.example/q%d.js", index);
        free(run_page(process, url, script));
    }
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    char detail[128];
    snprintf(detail, sizeof detail, "queued %llu dropped %llu", (unsigned long long)stats.queued, (unsigned long long)stats.dropped);
    check(stats.queued == SCRIPT_CACHE_QUEUE_JOBS && stats.dropped == 5 && cache_files() == 0, "full_queue_drops_writes", detail);
    script_cache_pause_writer(process->script_cache, 0);
    script_cache_flush(process->script_cache);
    js_process_script_cache_stats(process, &stats);
    check(stats.writes == SCRIPT_CACHE_QUEUE_JOBS && cache_files() == SCRIPT_CACHE_QUEUE_JOBS, "queued_writes_land_after_resume", NULL);
    js_process_destroy(process);
}

// Destroying the process finishes the queued writes: the next process reads them.
static void test_close_finishes_queue(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    script_cache_pause_writer(process->script_cache, 1);
    free(run_page(process, "https://a.example/app.js", script));
    js_process_destroy(process);
    JsProcess *next = js_process_create();
    js_process_set_script_cache(next, directory, "engine-1", 1 << 20);
    char *hit = visit(next, "https://a.example/app.js", script);
    ScriptCacheStats stats;
    js_process_script_cache_stats(next, &stats);
    check(stats.hits == 1 && strstr(hit, "ran 42") != NULL, "close_finishes_queued_writes", hit);
    free(hit);
    js_process_destroy(next);
}

// A temporary file from a killed process is deleted at startup (by the writer thread).
static void test_leftover_temporary_removed(void)
{
    empty_directory();
    char path[512];
    snprintf(path, sizeof path, "%s/0123456789abcdef.bc.1.1.tmp", directory);
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs("half a file", file);
        fclose(file);
    }
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    script_cache_flush(process->script_cache);
    check(access(path, F_OK) != 0, "leftover_temporary_file_removed", NULL);
    js_process_destroy(process);
}

// Two processes on one directory, one key: the writer flips the entry between two sources
// every page while the reader reads it with the first. Every read sees a whole file, the
// first source (a hit) or the second (a miss), never a torn one: no corrupt rejections, and
// every page runs its script.
static void test_concurrent_write_and_read(void)
{
    empty_directory();
    JsProcess *writer = js_process_create();
    JsProcess *reader = js_process_create();
    js_process_set_script_cache(writer, directory, "engine-1", 1 << 20);
    js_process_set_script_cache(reader, directory, "engine-1", 1 << 20);
    int pages_ok = 0;
    int rounds = 150;
    for (int round = 0; round < rounds; round++) {
        char body[160];
        snprintf(body, sizeof body, "function w(a) { return a + %d }\nconsole.log('w', w(0));", round % 2);
        char *written = run_page(writer, "https://a.example/shared.js", body);
        char *read = run_page(reader, "https://a.example/shared.js", "function w(a) { return a + 0 }\nconsole.log('w', w(0));");
        char expected[32];
        snprintf(expected, sizeof expected, "w %d", round % 2);
        pages_ok += strstr(written, expected) != NULL && strstr(read, "w 0") != NULL;
        free(written);
        free(read);
    }
    script_cache_flush(writer->script_cache);
    script_cache_flush(reader->script_cache);
    ScriptCacheStats writer_stats;
    ScriptCacheStats reader_stats;
    js_process_script_cache_stats(writer, &writer_stats);
    js_process_script_cache_stats(reader, &reader_stats);
    char detail[200];
    snprintf(detail, sizeof detail, "pages ok %d/%d; writer: writes %llu corrupt %llu; reader: hits %llu misses %llu writes %llu corrupt %llu", pages_ok,
             rounds, (unsigned long long)writer_stats.writes, (unsigned long long)writer_stats.rejected_corrupt, (unsigned long long)reader_stats.hits,
             (unsigned long long)reader_stats.misses, (unsigned long long)reader_stats.writes, (unsigned long long)reader_stats.rejected_corrupt);
    check(pages_ok == rounds && writer_stats.rejected_corrupt == 0 && reader_stats.rejected_corrupt == 0 && writer_stats.writes > 0,
          "concurrent_write_and_read_never_torn", detail);
    printf("  (%s)\n", detail);
    js_process_destroy(writer);
    js_process_destroy(reader);
}

// Every kind of function keeps its source text across a cached visit (Function.prototype
// .toString is read back from the script itself, #65), and the cache file holds no copy of
// any function's text: the marker comment inside inner's body (comments compile to nothing)
// is in the script, not in the file.
static const char shapes[] =
    "function outer(a) { function inner(b) { /* zqxj_marker */ return b + 1 } return inner(a) }\n"
    "class Point { constructor(x) { this.x = x } get double() { return this.x * 2 } static make() { return new Point(1) } }\n"
    "const arrow = (a, b) => a + b;\n"
    "const object = { method() { return 1 }, async later() { return 2 }, *steps() { yield 3 } };\n"
    "console.log([String(outer), String(outer(1)), String(Point), String(Object.getOwnPropertyDescriptor(Point.prototype, 'double').get),\n"
    "  String(Point.make), String(arrow), String(object.method), String(object.later), String(object.steps),\n"
    "  String(function () { return 'anonymous' })].join(' | '));";

static int file_contains(const char *path, const char *needle)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    bytes[got] = 0;
    int found = memmem(bytes, got, needle, strlen(needle)) != NULL;
    free(bytes);
    return found;
}

static void test_function_sources(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    char *first = visit(process, "https://a.example/shapes.js", shapes);
    char *second = visit(process, "https://a.example/shapes.js", shapes);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    check(stats.hits == 1 && strcmp(first, second) == 0 && strstr(second, "class Point { constructor(x)") != NULL &&
              strstr(second, "get double() { return this.x * 2 }") != NULL && strstr(second, "(a, b) => a + b") != NULL &&
              strstr(second, "async later() { return 2 }") != NULL && strstr(second, "function inner") != NULL,
          "every_function_source_survives_a_cached_visit", second);
    free(first);
    free(second);
    char path[512];
    cache_file_path(path, sizeof path);
    check(file_contains(path, "zqxj_marker") == 0, "cache_file_holds_no_function_text", path);
    js_process_destroy(process);
}

// Bug hunt m17 F21: the directory is made once, when the cache opens. Removed under a running
// process (Android clearing the app's cache, "Clear cache"), every later write failed at its
// temporary file and nothing made the directory again: each script compiled on every visit
// until a restart. A write that finds no directory makes it and tries once more.
static void test_directory_removed_while_running(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 1 << 20);
    free(visit(process, "https://a.example/a.js", script));
    empty_directory();
    rmdir(directory);
    for (int index = 0; index < 3; index++)
        free(visit(process, "https://a.example/b.js", script));
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    struct stat info;
    int exists = stat(directory, &info) == 0;
    char detail[128];
    snprintf(detail, sizeof detail, "writes %llu, hits %llu, misses %llu, directory exists %d", (unsigned long long)stats.writes,
             (unsigned long long)stats.hits, (unsigned long long)stats.misses, exists);
    check(stats.hits >= 1 && exists, "cache_recovers_after_directory_removed", detail);
    js_process_destroy(process);
    mkdir(directory, 0700);  // for the tests after this one, whatever happened above
}

static ScriptCache *paused_cache;
static volatile int flush_returned;

static void *flush_in_thread(void *unused)
{
    (void)unused;
    script_cache_flush(paused_cache);
    flush_returned = 1;
    return NULL;
}

// Bug hunt m17 F12: script_cache_flush waits on `idle` for "nothing queued that may run, nothing
// in hand". Pausing the writer mid-job makes that true once the job ends, but the writer only
// signalled `idle` with an empty queue, so flush slept until someone unpaused.
//
// Driven through the writer's states, with no sleeps that assume how long a write takes (#122:
// the old version paused 10 ms after the flush started and allowed 2 s; when the writer had
// already finished job 1 the pause landed on job 2, which under ASan at nice 10 took longer).
// The writer is paused while the three scripts are queued, so it holds nothing; unpaused, it
// takes job 1, and it is paused again the moment the queue shows that. A 2 MB script takes the
// writer far longer than that check, and the test says so if it ever did not (writes != 0).
static void test_flush_returns_when_paused_mid_job(void)
{
    empty_directory();
    JsProcess *process = js_process_create();
    js_process_set_script_cache(process, directory, "engine-1", 256u << 20);
    script_cache_flush(process->script_cache);
    paused_cache = process->script_cache;
    script_cache_pause_writer(paused_cache, 1);
    size_t size = (size_t)2 << 20;
    char *body = malloc(size);
    for (int which = 0; which < 3; which++) {
        size_t at = 0;
        for (int index = 0; at + 120 < size; index++)
            at += (size_t)snprintf(body + at, size - at, "function f%d_%d(a) { return [a, %d].map(function (v) { return v + a; }); }\n", which, index, index);
        char url[64];
        snprintf(url, sizeof url, "https://a.example/big%d.js", which);
        free(run_page(process, url, body));
    }
    free(body);
    ScriptCacheStats stats;
    js_process_script_cache_stats(process, &stats);
    int queued_while_paused = stats.queued == 3 && stats.writes == 0;
    script_cache_pause_writer(paused_cache, 0);
    do {
        sched_yield();
        js_process_script_cache_stats(process, &stats);
    } while (stats.queued == 3);
    script_cache_pause_writer(paused_cache, 1);
    js_process_script_cache_stats(process, &stats);
    int job_in_hand = stats.queued == 2 && stats.writes == 0;
    flush_returned = 0;
    pthread_t thread;
    pthread_create(&thread, NULL, flush_in_thread, NULL);
    // Flush returns when job 1 ends; with F12 it would wait for an unpause that never comes.
    // The deadline only bounds a failing run: a write never takes a minute.
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 60;
    int joined = pthread_timedjoin_np(thread, NULL, &deadline) == 0;
    js_process_script_cache_stats(process, &stats);
    uint64_t written = stats.writes;
    uint64_t queued = stats.queued;
    script_cache_pause_writer(paused_cache, 0);
    if (!joined)
        pthread_join(thread, NULL);
    char detail[200];
    snprintf(detail, sizeof detail, "queued while paused %d, job 1 in hand at the pause %d, flush %s, then writes %llu queued %llu",
             queued_while_paused, job_in_hand, joined ? "returned" : "still waiting after 60 s", (unsigned long long)written,
             (unsigned long long)queued);
    check(queued_while_paused && job_in_hand && joined && written == 1 && queued == 2, "flush_returns_when_paused_mid_job", detail);
    js_process_destroy(process);
}

int main(void)
{
    snprintf(directory, sizeof directory, "/tmp/script-cache-test-XXXXXX");
    if (!mkdtemp(directory)) {
        perror("mkdtemp");
        return 2;
    }
    test_hit_and_miss();
    test_rejections();
    test_not_cached();
    test_modules();
    test_cap();
    test_write_is_queued();
    test_full_queue_drops();
    test_close_finishes_queue();
    test_leftover_temporary_removed();
    test_concurrent_write_and_read();
    test_function_sources();
    test_directory_removed_while_running();
    test_flush_returns_when_paused_mid_job();
    empty_directory();
    rmdir(directory);
    return check_summary("script_cache");
}
