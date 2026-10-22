// The per-URL bytecode cache (#63): a second visit reads a script's bytecode back from the
// cache directory instead of compiling it; a changed script, a corrupted or truncated file,
// or a file from another engine build is compiled again; inline and small scripts are left
// alone; modules and their imports are cached too; the directory stays under its cap.
#include <dirent.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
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

static char *visit(JsProcess *process, const char *script_url, const char *body)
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
    empty_directory();
    rmdir(directory);
    return check_summary("script_cache");
}
