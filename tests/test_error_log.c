// The error log ring: wraparound, truncation, concurrent writers, the crash handler in a
// child process (writes its file, then dies of the same signal), the export text, and the
// JS paths that feed it (uncaught errors, console.error, missing web APIs).
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "error_log.h"
#include "js_test_util.h"

static char *formatted(void)
{
    size_t needed = error_log_format(NULL, 0);
    char *text = malloc(needed + 1);
    error_log_format(text, needed + 1);
    return text;
}

static int count_lines(const char *text)
{
    int lines = 0;
    for (; *text; text++)
        lines += *text == '\n';
    return lines;
}

static void test_wraparound_and_format(void)
{
    error_log_clear();
    check(error_log_count() == 0 && error_log_format(NULL, 0) == 0, "empty_ring", NULL);
    char message[32];
    for (int index = 0; index < 300; index++) {
        int length = snprintf(message, sizeof message, "error %d", index);
        error_log_add(ERROR_NETWORK, 3, "https://a.test/", 15, message, (size_t)length, "x.js:1:2", 8);
    }
    char *text = formatted();
    check(error_log_count() == ERROR_LOG_SLOTS && error_log_total() == 300 && count_lines(text) == ERROR_LOG_SLOTS, "wraps_to_256", NULL);
    // Oldest kept is #44 (300 - 256), newest #299, in order.
    char *first = strstr(text, "| error 44\n");
    char *last = strstr(text, "| error 299\n");
    check(first && last && first < last && strstr(text, "| error 43\n") == NULL, "oldest_overwritten_order_kept", NULL);
    // Line format: <ISO time> +<ms> tab <n> <kind> <url> <source> | <message>
    char *line_end = strchr(text, '\n');
    *line_end = 0;
    int matches = strlen(text) > 30 && text[4] == '-' && text[10] == 'T' && text[23] == 'Z' && strstr(text, " tab 3 network https://a.test/ x.js:1:2 | error 44");
    check(matches, "line_format", text);
    free(text);
}

static void test_truncation(void)
{
    error_log_clear();
    // 2000 bytes of "ğ" (2 bytes each) plus a tab and a newline in the message.
    char big[4002];
    for (int index = 0; index < 2000; index++) {
        big[index * 2] = (char)0xC4;
        big[index * 2 + 1] = (char)0x9F;
    }
    big[0] = '\t';
    big[1] = '\n';
    error_log_add(ERROR_JS_UNCAUGHT, 1, big + 2, 3998, big, 4000, big + 2, 3998);
    char *text = formatted();
    // Fields cut at a character boundary (no lone 0xC4) and control characters made spaces.
    size_t length = strlen(text);
    int lone_lead = 0;
    for (size_t index = 0; index + 1 < length; index++)
        lone_lead |= (unsigned char)text[index] == 0xC4 && (unsigned char)text[index + 1] != 0x9F;
    check(!lone_lead && count_lines(text) == 1 && strchr(text, '\t') == NULL, "truncated_at_character_boundary", NULL);
    check(length < ERROR_LOG_URL_BYTES + ERROR_LOG_SOURCE_BYTES + ERROR_LOG_MESSAGE_BYTES + 100, "fields_capped", NULL);
    free(text);
    error_log_add(ERROR_HTTP_STATUS, 2, NULL, 0, "404", 3, NULL, 0);
    text = formatted();
    check(strstr(text, "http-status - - | 404\n") != NULL, "empty_fields_dash", text);
    free(text);
}

#define WRITES_PER_THREAD 200000

static void *writer(void *argument)
{
    const char *name = argument;
    for (int index = 0; index < WRITES_PER_THREAD; index++)
        error_log_add(ERROR_JS_CONSOLE_ERROR, 7, name, strlen(name), name, strlen(name), name, strlen(name));
    return NULL;
}

static void test_concurrent_writers(void)
{
    error_log_clear();
    pthread_t threads[2];
    // The JS thread and a network thread, as in the app.
    pthread_create(&threads[0], NULL, writer, (void *)"js-thread-message");
    pthread_create(&threads[1], NULL, writer, (void *)"network-thread-message-longer");
    // Meanwhile a reader formats (as an export would).
    int consistent = 1;
    for (int round = 0; round < 50; round++) {
        // Writers keep adding while this formats: size for a full ring, and stop at a line the
        // buffer cut short.
        size_t capacity = (size_t)ERROR_LOG_SLOTS * (ERROR_LOG_SLOT_BYTES + 128);
        char *text = malloc(capacity);
        error_log_format(text, capacity);
        for (char *line = text; *line;) {
            char *end = strchr(line, '\n');
            if (!end)
                break;
            *end = 0;
            int js = strstr(line, "js-thread-message js-thread-message | js-thread-message") != NULL;
            int network = strstr(line, "network-thread-message-longer network-thread-message-longer | network-thread-message-longer") != NULL;
            consistent &= js || network;
            line = end + 1;
        }
        free(text);
    }
    pthread_join(threads[0], NULL);
    pthread_join(threads[1], NULL);
    char *text = formatted();
    check(error_log_total() == 2 * WRITES_PER_THREAD && count_lines(text) == ERROR_LOG_SLOTS, "concurrent_total_and_full_ring", NULL);
    check(consistent, "concurrent_no_torn_entries_seen", NULL);
    free(text);
}

static void test_crash_child(void)
{
    char directory[] = "/tmp/error-log-test-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "crash_tempdir", NULL);
        return;
    }
    pid_t child = fork();
    if (child == 0) {
        error_log_clear();
        error_log_add(ERROR_JS_UNCAUGHT, 9, "https://crash.test/", 19, "before the crash", 16, NULL, 0);
        error_log_install_crash_handler(directory);
        volatile int *nowhere = (int *)(uintptr_t)8;
        *nowhere = 1;  // SIGSEGV
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
#if defined(__SANITIZE_ADDRESS__)
    // Under ASan the handler we restore before re-raising is ASan's own: it reports and exits
    // non-zero instead of dying of the signal. The plain build checks the exact signal.
    check((WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV) || (WIFEXITED(status) && WEXITSTATUS(status) != 0),
          "crash_reraised_to_previous_handler", NULL);
#else
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "crash_reraised_same_signal", NULL);
#endif
    DIR *listing = opendir(directory);
    char found[512] = "";
    struct dirent *entry;
    while (listing && (entry = readdir(listing))) {
        if (strncmp(entry->d_name, "crash-", 6) == 0)
            snprintf(found, sizeof found, "%s", entry->d_name);
    }
    if (listing)
        closedir(listing);
    char *text = NULL;
    size_t length = 0;
    if (found[0])
        text = read_file(directory, found, &length);
    check(text && strstr(found, "-11.log") && strncmp(text, "native crash: signal 11\n", 24) == 0 &&
              strstr(text, "tab 9 js-uncaught https://crash.test/ - | before the crash\n"),
          "crash_file_written", text ? text : found);
    free(text);
    if (found[0]) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", directory, found);
        unlink(path);
    }
    rmdir(directory);
    // The Java handler's path: same file shape, reason first.
    char java_directory[] = "/tmp/error-log-java-XXXXXX";
    mkdtemp(java_directory);
    pid_t java_child = fork();
    if (java_child == 0) {
        error_log_install_crash_handler(java_directory);
        _exit(error_log_write_crash_file("java crash: NullPointerException", 32) == 0 ? 0 : 1);
    }
    waitpid(java_child, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "java_crash_file_written", NULL);
    char command[256];
    snprintf(command, sizeof command, "rm -rf %s", java_directory);
    if (system(command) != 0)
        printf("  (could not remove %s)\n", java_directory);
}

static void test_js_paths(const char *fixtures)
{
    error_log_clear();
    JsProcess *process = js_test_process_with_prelude(fixtures);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("", 0), "https://site.test/page");
    js_tab_run_script(tab, "function f() { null.x; }\nf();", 28, "https://site.test/app.js");
    js_tab_run_script(tab, "console.error('boom', 1); console.log('fine');", 46, "inline");
    js_tab_run_script(tab, "SpeechSynthesisUtterance.foo", 28, "inline");
    char *text = formatted();
    check(strstr(text, "js-uncaught https://site.test/page https://site.test/app.js:1:") != NULL &&
              strstr(text, "| TypeError: cannot read property 'x' of null\n") != NULL,
          "js_uncaught_logged_with_source", text);
    check(strstr(text, "js-console-error https://site.test/page - | boom\n") != NULL && strstr(text, "| fine") == NULL,
          "console_error_logged_log_not", text);
    check(strstr(text, "missing-web-api https://site.test/page - | SpeechSynthesisUtterance\n") != NULL, "missing_api_logged", text);
    free(text);
    // #113 (4): the Console Standard's format specifiers apply in the console and the error log;
    // %c takes its CSS argument and prints nothing (the owner's log showed '%cHBDBRK%c...').
    error_log_clear();
    const char *formats = "console.error('%cHBDBRK%c %s=%d|%i|%f|%o', 'color:red', '', 'n', '42.9px', 7.5, '2.5e1', 'o', 'rest');";
    js_tab_run_script(tab, formats, strlen(formats), "inline");
    text = formatted();
    check(strstr(text, "| HBDBRK n=42|7|25|o\n") != NULL, "console_format_specifiers", text);
    free(text);
    // m7.3 (#40 (1)): a long script URL must not cost the line:column (the owner's log cut
    // ".../lite-yt-embed.min.js?v=vNF3IoW4dgYxczKRhApZx5jyOInGbqgRuq" before them), and a
    // missing method is named.
    error_log_clear();
    const char *long_name = "https://dotnet.microsoft.com/static/js/lite-yt-embed.min.js?v=vNF3IoW4dgYxczKRhApZx5jyOInGbqgRuqLZ3NGFGBe8gk";
    js_tab_run_script(tab, "var o = {};\n  o.missingMethod(1);", 33, long_name);
    js_tab_run_script(tab, "document.getElementsByTagName('p')[0] || document.notThere()", 60, "inline");
    text = formatted();
    check(strstr(text, ":2:") != NULL && strstr(text, "| TypeError: Object.missingMethod is not a function\n") != NULL, "uncaught_keeps_line_column_and_names_method",
          text);
    check(strstr(text, ".notThere is not a function") != NULL, "uncaught_names_dom_method", text);
    free(text);
    // #79 (b): a script-inserted classic script ran through (0, eval), so its errors named
    // "<input>" and not the script (the owner's Cloudflare log). An external one is named by
    // its URL, an inline one by the document's, as browsers do.
    error_log_clear();
    const char *inline_insert = "var s = document.createElement('script'); s.text = 'var a = 1;\\n null.inlineInserted;'; document.body.appendChild(s);";
    js_tab_run_script(tab, inline_insert, strlen(inline_insert), "inline");
    const char *external_insert = "var e = document.createElement('script'); e.src = 'https://site.test/inserted.js'; document.body.appendChild(e);";
    js_tab_run_script(tab, external_insert, strlen(external_insert), "inline");
    size_t packed_length;
    char *packed = js_tab_take_net_requests(tab, &packed_length);
    uint32_t request = 0;
    if (packed && packed_length >= 8)
        memcpy(&request, packed + 4, 4);
    free(packed);
    const char *body = "var b = 2;\n  null.externalInserted;";
    const char *headers = "content-type: text/javascript\n";
    const char *script_url = "https://site.test/inserted.js";
    js_tab_net_done(tab, js_tab_page_serial(tab), request, 200, script_url, strlen(script_url), headers, strlen(headers), body, strlen(body), NULL, 0);
    text = formatted();
    check(request != 0 && strstr(text, "https://site.test/inserted.js:2:") != NULL && strstr(text, "externalInserted") != NULL,
          "inserted_external_script_errors_name_its_url", text);
    check(strstr(text, "https://site.test/page:2:") != NULL && strstr(text, "inlineInserted") != NULL && strstr(text, "<input>") == NULL,
          "inserted_inline_script_errors_name_the_document", text);
    free(text);
    free(take_console(tab));
    js_tab_destroy(tab);
    js_process_destroy(process);
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_wraparound_and_format();
    test_truncation();
    test_concurrent_writers();
    test_crash_child();
    test_js_paths(fixtures);
    return check_summary("error_log");
}
