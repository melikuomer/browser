// Host tests for src/c/js_seam.c, the same file the APK's libbrowser.so is built from.
// Prints one line per check and a summary "passed N failed N skipped N" at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_seam.h"

static int passed_count;
static int failed_count;
static int skipped_count;

static void check(int condition, const char *test_name, const char *detail)
{
    if (condition) {
        passed_count++;
        printf("PASS %s\n", test_name);
    } else {
        failed_count++;
        printf("FAIL %s: %s\n", test_name, detail ? detail : "");
    }
}

static JsResult evaluate(JsTab *tab, const char *source)
{
    return js_tab_evaluate(tab, source, strlen(source), "<test>");
}

static int result_is(JsTab *tab, const char *source, const char *expected, int expected_exception)
{
    JsResult result = evaluate(tab, source);
    int matches = result.text && result.is_exception == expected_exception && strcmp(result.text, expected) == 0;
    if (!matches)
        printf("  got %s'%s' for %s\n", result.is_exception ? "exception " : "", result.text ? result.text : "(null)", source);
    js_result_free(&result);
    return matches;
}

// The console since the last read as a malloc'd copy (NULL when empty), then cleared:
// the seam itself hands out its buffer in place.
static char *take_copy(JsTab *tab, size_t *length)
{
    const char *console = js_tab_console(tab, length);
    if (!console)
        return NULL;
    char *copy = malloc(*length + 1);
    memcpy(copy, console, *length);
    copy[*length] = 0;
    js_tab_clear_console(tab);
    return copy;
}

static int console_is(JsTab *tab, const char *expected)
{
    size_t length = 0;
    char *console = take_copy(tab, &length);
    int matches;
    if (!expected)
        matches = console == NULL && length == 0;
    else
        matches = console && length == strlen(expected) && memcmp(console, expected, length) == 0;
    if (!matches)
        printf("  console was '%.*s'\n", (int)length, console ? console : "");
    free(console);
    return matches;
}

static void test_evaluation(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    check(tab != NULL, "tab_create", NULL);
    check(result_is(tab, "1+2", "3", 0), "evaluate_arithmetic", NULL);
    check(result_is(tab, "'a' + 'b'", "ab", 0), "evaluate_string_is_raw", NULL);
    check(result_is(tab, "undefined", "undefined", 0), "evaluate_undefined", NULL);
    check(result_is(tab, "({a: 1, b: [2, 3]})", "{\"a\":1,\"b\":[2,3]}", 0), "evaluate_object_as_json", NULL);
    check(result_is(tab, "var cycle = {}; cycle.self = cycle; cycle", "[object Object]", 0), "evaluate_cycle_falls_back", NULL);
    // The JSON failure above must not leak into the next evaluation as a pending exception.
    check(result_is(tab, "40 + 2", "42", 0), "no_leaked_exception_after_cycle", NULL);
    check(result_is(tab, "'\xc3\xa7\xc3\xb6\xf0\x9f\x98\x80'", "\xc3\xa7\xc3\xb6\xf0\x9f\x98\x80", 0), "evaluate_utf8_roundtrip", NULL);
    // Source that is not NUL-terminated: only the first 3 bytes are code.
    JsResult partial = js_tab_evaluate(tab, "2*3GARBAGE", 3, "<test>");
    check(partial.text && !partial.is_exception && strcmp(partial.text, "6") == 0, "evaluate_respects_length", partial.text);
    js_result_free(&partial);
    js_tab_destroy(tab);
}

static void test_exceptions(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    check(result_is(tab, "missing_name", "ReferenceError: missing_name is not defined\n    at <eval> (<test>:1:1)", 1),
          "exception_reference_error", NULL);
    JsResult thrown = evaluate(tab, "function inner() { throw new TypeError('boom'); }\ninner()");
    check(thrown.is_exception && strncmp(thrown.text, "TypeError: boom\n", 16) == 0 && strstr(thrown.text, "at inner"),
          "exception_has_message_and_stack", thrown.text);
    js_result_free(&thrown);
    check(result_is(tab, "throw 7", "7", 1), "exception_non_error_value", NULL);
    JsResult syntax = evaluate(tab, "1 +");
    check(syntax.is_exception && strncmp(syntax.text, "SyntaxError", 11) == 0, "exception_syntax_error", syntax.text);
    js_result_free(&syntax);
    check(result_is(tab, "1+1", "2", 0), "evaluate_after_exception", NULL);
    js_tab_destroy(tab);
}

static void test_isolation(JsProcess *process)
{
    JsTab *first = js_tab_create(process);
    JsTab *second = js_tab_create(process);
    check(result_is(first, "var shared = 'first'; globalThis.marker = 1; shared", "first", 0), "isolation_define_in_first", NULL);
    check(result_is(second, "typeof shared", "undefined", 0), "isolation_var_not_visible", NULL);
    check(result_is(second, "typeof marker", "undefined", 0), "isolation_global_not_visible", NULL);
    check(result_is(first, "Array.prototype.extra = 5; [].extra", "5", 0), "isolation_patch_prototype_in_first", NULL);
    check(result_is(second, "[].extra", "undefined", 0), "isolation_prototype_not_shared", NULL);
    check(result_is(first, "shared", "first", 0), "isolation_state_persists_in_tab", NULL);
    js_tab_destroy(second);
    // The surviving tab keeps working after its neighbour is gone.
    check(result_is(first, "shared + '!'", "first!", 0), "isolation_survives_neighbour_destroy", NULL);
    js_tab_destroy(first);
}

static void test_console(JsProcess *process)
{
    JsTab *first = js_tab_create(process);
    JsTab *second = js_tab_create(process);
    check(console_is(first, NULL), "console_empty_initially", NULL);
    check(result_is(first, "console.log('hello', 1, {x: 2}, [3]); console.error('bad')", "undefined", 0), "console_log_returns_undefined", NULL);
    check(console_is(first, "hello 1 {\"x\":2} [3]\nbad\n"), "console_log_captured", NULL);
    check(console_is(first, NULL), "console_take_clears", NULL);
    check(result_is(second, "console.log('second')", "undefined", 0), "console_second_tab_logs", NULL);
    check(console_is(first, NULL), "console_not_shared_between_tabs", NULL);
    check(console_is(second, "second\n"), "console_lands_in_own_tab", NULL);
    check(result_is(first, "Promise.resolve(9).then(v => console.log('later', v)); 'now'", "now", 0), "console_promise_job_queued", NULL);
    check(console_is(first, "later 9\n"), "console_promise_job_ran", NULL);
    check(result_is(first, "console.log(new RangeError('r'))", "undefined", 0), "console_logs_error", NULL);
    JsResult dummy = evaluate(first, "0");
    js_result_free(&dummy);
    size_t length = 0;
    char *logged = take_copy(first, &length);
    check(logged && strncmp(logged, "RangeError: r\n", 14) == 0, "console_error_has_message", logged);
    free(logged);
    check(result_is(first, "for (let i = 0; i < 200000; i++) console.log('xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx'); 1", "1", 0), "console_flood_finishes", NULL);
    logged = take_copy(first, &length);
    check(logged && length <= 1024 * 1024 && strstr(logged, "[console output dropped"), "console_flood_capped", NULL);
    free(logged);
    check(result_is(first, "console.log('after flood')", "undefined", 0) && console_is(first, "after flood\n"), "console_recovers_after_take", NULL);
    js_tab_destroy(first);
    js_tab_destroy(second);
}

static void test_time_budget(JsProcess *process)
{
    js_process_set_time_budget_ms(process, 200);
    JsTab *tab = js_tab_create(process);
    JsResult looped = evaluate(tab, "while (true) {}");
    check(looped.is_exception && strstr(looped.text, "interrupted"), "budget_interrupts_infinite_loop", looped.text);
    js_result_free(&looped);
    check(result_is(tab, "3*3", "9", 0), "budget_tab_usable_after_interrupt", NULL);
    JsResult chain = evaluate(tab, "function again() { Promise.resolve().then(again); } again(); 'started'");
    check(chain.text && strcmp(chain.text, "started") == 0, "budget_endless_job_chain_returns", chain.text);
    js_result_free(&chain);
    js_tab_destroy(tab);
    js_process_set_time_budget_ms(process, 5000);
}

static void test_destroy_with_pending_job(JsProcess *process)
{
    JsTab *doomed = js_tab_create(process);
    JsTab *survivor = js_tab_create(process);
    // A job queued without running: an endless chain cut off by the job limit/time budget
    // leaves jobs queued that belong to `doomed`.
    js_process_set_time_budget_ms(process, 100);
    JsResult chain = evaluate(doomed, "function again() { console.log('tick'); Promise.resolve().then(again); } again(); 0");
    js_result_free(&chain);
    js_process_set_time_budget_ms(process, 5000);
    js_tab_destroy(doomed);
    // doomed's queued jobs went with its page's runtime: nothing of it can run now.
    js_process_set_time_budget_ms(process, 100);
    check(result_is(survivor, "'alive'", "alive", 0), "destroy_with_pending_job_no_crash", NULL);
    js_process_set_time_budget_ms(process, 5000);
    size_t length = 0;
    char *logged = take_copy(survivor, &length);
    check(logged == NULL || strstr(logged, "tick") == NULL, "destroy_pending_job_output_not_misrouted", logged);
    free(logged);
    js_tab_destroy(survivor);
}

// A rejected promise nobody handles is reported once its jobs have run, as browsers print
// "Uncaught (in promise)": Lit's update loop failed silently without it. A handler added
// in the same turn means no report.
static void test_unhandled_rejections(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    JsResult result = evaluate(tab, "Promise.reject(new Error('nobody handles this')); Promise.reject(1).catch(function () {});"
                                    "var later = Promise.reject(2); later.then(null, function () {});"
                                    "Promise.resolve().then(function () { throw new TypeError('thrown in a job'); }); 0");
    js_result_free(&result);
    size_t length = 0;
    char *logged = take_copy(tab, &length);
    int reported = logged && strstr(logged, "Uncaught (in promise) Error: nobody handles this") != NULL &&
                   strstr(logged, "Uncaught (in promise) TypeError: thrown in a job") != NULL;
    check(reported, "unhandled_rejections_reported", logged);
    check(logged && strstr(logged, "(in promise) 1") == NULL && strstr(logged, "(in promise) 2") == NULL, "handled_rejections_quiet", logged);
    free(logged);
    js_tab_destroy(tab);
}

int main(void)
{
    JsProcess *process = js_process_create();
    check(process != NULL, "process_create", NULL);
    if (!process)
        return 1;
    test_evaluation(process);
    test_exceptions(process);
    test_isolation(process);
    test_console(process);
    test_time_budget(process);
    test_destroy_with_pending_job(process);
    test_unhandled_rejections(process);
    js_process_destroy(process);
    printf("passed %d failed %d skipped %d\n", passed_count, failed_count, skipped_count);
    return failed_count == 0 ? 0 : 1;
}
