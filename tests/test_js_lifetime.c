// Page lifetime: what survives a navigation (the tab's console) and what must not (globals,
// listeners, timers, node wrappers), and the guard that makes a binding called without a
// page throw instead of touching memory.
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static const char *fixtures;
static JsProcess *process;

static void test_console_survives_with_separator(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>one", 6), "https://one.example/");
    int threw;
    free(evaluate(tab, "console.log('from page one')", &threw));
    js_tab_navigate(tab, html_parse("<p>two", 6), "https://two.example/");
    free(evaluate(tab, "console.log('from page two')", &threw));
    char *console = take_console(tab);
    check(strcmp(console, "from page one\n---- navigated to https://two.example/ ----\nfrom page two\n") == 0, "console_kept_with_separator",
          console);
    free(console);
    js_tab_destroy(tab);

    tab = js_tab_create(process);
    js_tab_navigate(tab, NULL, "https://first.example/");
    console = take_console(tab);
    check(console[0] == 0, "first_navigation_no_separator", console);
    free(console);
    js_tab_destroy(tab);
}

static void test_globals_do_not_survive(void)
{
    JsTab *tab = js_tab_create(process);
    int threw;
    free(evaluate(tab, "var leftover = 1; globalThis.alsoLeftover = 2;", &threw));
    js_tab_navigate(tab, html_parse("<p>next", 7), "https://next.example/");
    check(evaluates_to(tab, "typeof leftover + ' ' + typeof alsoLeftover", "undefined undefined"), "globals_fresh_per_page", NULL);
    check(evaluates_to(tab, "document.querySelector('p').textContent", "next"), "new_page_document", NULL);
    js_tab_destroy(tab);
}

// Calls a zero-argument function; returns "Name: message" of what it threw (malloc'd), or
// NULL when it did not throw.
static char *call_and_describe(JSContext *context, JSValueConst function)
{
    JSValue result = JS_Call(context, function, JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(result)) {
        JS_FreeValue(context, result);
        return NULL;
    }
    JSValue exception = JS_GetException(context);
    JSValue name = JS_GetPropertyStr(context, exception, "name");
    JSValue message = JS_GetPropertyStr(context, exception, "message");
    const char *name_text = JS_ToCString(context, name);
    const char *message_text = JS_ToCString(context, message);
    char *text = malloc(512);
    snprintf(text, 512, "%s: %s", name_text ? name_text : "?", message_text ? message_text : "?");
    JS_FreeCString(context, name_text);
    JS_FreeCString(context, message_text);
    JS_FreeValue(context, name);
    JS_FreeValue(context, message);
    JS_FreeValue(context, exception);
    return text;
}

// After navigation nothing of the old page exists: its runtime, context and every wrapper
// were in its arena, and the arena is gone (ASan would report any touch, LeakSanitizer any
// arena left behind). So the "old wrapper used after navigation" state cannot be built from
// outside either. What remains is the guard every binding runs first: no page behind the
// context means InvalidStateError, never a read of a freed arena. This test puts a live
// page in exactly that state (opaque cleared, as a teardown that runs code would) and calls
// wrappers and functions kept from it.
static void test_guard_without_page(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "dom_page.html"), "file:///dom_page.html");
    int threw;
    free(evaluate(tab,
                  "var savedBody = document.body; var savedItem = document.querySelector('li');"
                  "var savedList = savedItem.classList; var savedStyle = savedItem.style;"
                  "function readText() { return savedItem.textContent; }"
                  "function appendSomething() { return savedBody.appendChild(document.createElement('p')); }"
                  "function queryOld() { return document.querySelectorAll('li').length; }"
                  "function toggleClass() { return savedList.toggle('x'); }"
                  "function hide() { savedStyle.display = 'none'; }"
                  "function setTimer() { return setTimeout(function () {}, 0); }"
                  "function listen() { savedBody.addEventListener('click', function () {}); }"
                  "function logIt() { console.log('ghost'); return 'logged'; }",
                  &threw));
    check(!threw, "setup_ran", NULL);
    check(evaluates_to(tab, "readText()", "one"), "works_with_page", NULL);
    free(take_console(tab));

    JSContext *context = js_tab_context(tab);
    void *page = JS_GetContextOpaque(context);
    JSValue global = JS_GetGlobalObject(context);
    static const char *const names[] = { "readText", "appendSomething", "queryOld", "toggleClass", "hide", "setTimer", "listen" };
    JSValue functions[7];
    for (int index = 0; index < 7; index++)
        functions[index] = JS_GetPropertyStr(context, global, names[index]);
    JSValue log_it = JS_GetPropertyStr(context, global, "logIt");
    JS_FreeValue(context, global);

    JS_SetContextOpaque(context, NULL);
    for (int index = 0; index < 7; index++) {
        char *thrown = call_and_describe(context, functions[index]);
        char test_name[64];
        snprintf(test_name, sizeof test_name, "no_page_%s_throws", names[index]);
        check(thrown && strstr(thrown, "InvalidStateError") && strstr(thrown, "navigated away"), test_name, thrown ? thrown : "did not throw");
        free(thrown);
        JS_FreeValue(context, functions[index]);
    }
    JSValue logged = JS_Call(context, log_it, JS_UNDEFINED, 0, NULL);
    check(!JS_IsException(logged), "no_page_console_log_harmless", NULL);
    JS_FreeValue(context, logged);
    JS_FreeValue(context, log_it);
    JS_SetContextOpaque(context, page);

    char *console = take_console(tab);
    check(strstr(console, "ghost") == NULL, "no_page_console_log_dropped", console);
    free(console);
    check(evaluates_to(tab, "document.querySelectorAll('li').length", "3"), "page_untouched_by_guarded_calls", NULL);
    check(tree_is_consistent(js_tab_document(tab)), "tree_consistent", NULL);

    // And across a real navigation: the new page starts from nothing.
    js_tab_navigate(tab, html_parse("<p>new page", 11), "https://new.example/");
    check(evaluates_to(tab, "typeof savedBody + ' ' + typeof readText + ' ' + document.querySelector('p').textContent",
                       "undefined undefined new page"),
          "nothing_reachable_after_navigation", NULL);
    js_tab_destroy(tab);
}

static void test_old_listeners_do_not_fire(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>a", 4), "https://a.example/");
    int threw;
    free(evaluate(tab,
                  "document.body.addEventListener('click', function () { console.log('old body click'); });"
                  "window.addEventListener('click', function () { console.log('old window click'); });"
                  "document.addEventListener('DOMContentLoaded', function () { console.log('old loaded'); });",
                  &threw));
    js_tab_navigate(tab, html_parse("<p>b", 4), "https://b.example/");
    free(take_console(tab));
    js_tab_dispatch_click(tab, document_body_element(js_tab_document(tab)));
    js_tab_dispatch_loaded(tab);
    char *console = take_console(tab);
    check(console[0] == 0, "old_listeners_gone", console);
    free(console);
    js_tab_destroy(tab);
}

// A tab closed with everything still attached: listeners, timers, held wrappers with
// expandos in a cycle. The page arena takes all of it; LeakSanitizer is the check.
static void test_close_with_everything_attached(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "dom_page.html"), "file:///dom_page.html");
    int threw;
    free(evaluate(tab,
                  "var b = document.body; b.self = b; b.handler = function () { return b; };"
                  "b.addEventListener('click', b.handler); setInterval(b.handler, 10, b, document);"
                  "setTimeout(function (x) { return x; }, 1000, {cycle: b});"
                  "document.querySelectorAll('*').forEach(function (e) { e.back = document; });",
                  &threw));
    check(!threw, "attached_everything", NULL);
    js_tab_destroy(tab);
}

// #93: YouTube's desktop app measured 109 MB of live JS heap on a fresh results page and 186 MB
// after home -> search -> watch; the old 128 MB page limit failed it with "out of memory". A page
// holding 150 MB of live data works; past the limit it still gets an exception, not the process.
static void test_page_heap_holds_youtube(void)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "dom_page.html"), "file:///dom_page.html");
    int threw;
    char *held = evaluate(tab, "var keep = []; for (var i = 0; i < 150; i++) keep.push(new ArrayBuffer(1048576)); String(keep.length)", &threw);
    check(!threw && held && strcmp(held, "150") == 0, "page_heap_holds_150_mb", held);
    free(held);
    // At the limit even the error object may not fit: QuickJS then throws null.
    char *over = evaluate(tab, "var more = []; try { for (;;) more.push(new ArrayBuffer(16777216)); } catch (e) { more = null;"
                               " e === null ? 'out of memory (null)' : e.name + ': ' + e.message }", &threw);
    check(over && strstr(over, "out of memory") != NULL, "page_heap_limit_still_holds", over);
    free(over);
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    process = js_process_create();
    test_console_survives_with_separator();
    test_globals_do_not_survive();
    test_guard_without_page();
    test_old_listeners_do_not_fire();
    test_close_with_everything_attached();
    test_page_heap_holds_youtube();
    js_process_destroy(process);
    return check_summary("js_lifetime");
}
