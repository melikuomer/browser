// Script order and errors. A fixture loader stands in for the network: document_scripts
// gives the run order, external sources come from tests/fixtures/scripts/, each runs
// through js_tab_run_script, then the load events fire. The shell (PageScripts.java) does
// the same steps with HTTP; JsEngineTest drives that Java path with a map loader.
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static const char *fixtures;
static JsProcess *process;

static uint32_t get_u32(const char *bytes)
{
    const unsigned char *unsigned_bytes = (const unsigned char *)bytes;
    return (uint32_t)unsigned_bytes[0] | (uint32_t)unsigned_bytes[1] << 8 | (uint32_t)unsigned_bytes[2] << 16 | (uint32_t)unsigned_bytes[3] << 24;
}

// Runs the page the way the shell does. Missing external scripts are skipped with a
// console note (the shell writes the same note).
static void run_page(JsTab *tab, Document *document, const char *directory, const char *url)
{
    size_t length;
    char *scripts = document_scripts(document, &length);
    js_tab_navigate(tab, document, url);
    if (!scripts)
        return;
    uint32_t count = get_u32(scripts);
    size_t position = 4;
    int inline_number = 0;
    for (uint32_t index = 0; index < count; index++) {
        int external = scripts[position];
        int module = (scripts[position + 1] & 2) != 0;
        uint32_t size = get_u32(scripts + position + 2);
        const char *bytes = scripts + position + 6;
        position += 6 + size;
        char name[512];
        if (!external) {
            inline_number++;
            // An inline module's name is its base URL for imports; the fragment keeps it
            // apart from the page and from other inline modules, and resolution drops it.
            if (module) {
                snprintf(name, sizeof name, "%s#inline-module-%d", url, inline_number);
                js_tab_run_module(tab, bytes, size, name);
            } else {
                snprintf(name, sizeof name, "%s inline script %d", url, inline_number);
                js_tab_run_script(tab, bytes, size, name);
            }
            continue;
        }
        char src[256];
        snprintf(src, sizeof src, "%.*s", (int)size, bytes);
        size_t source_length;
        char *source = read_file(directory, src, &source_length);
        if (!source) {
            char note[300];
            int written = snprintf(note, sizeof note, "[script not loaded: %s]", src);
            js_tab_note(tab, note, (size_t)written);
            continue;
        }
        snprintf(name, sizeof name, "https://scripts.example/%s", src);
        if (module)
            js_tab_run_module(tab, source, source_length, name);
        else
            js_tab_run_script(tab, source, source_length, name);
        free(source);
    }
    document_release(document, scripts);
    js_tab_dispatch_loaded(tab);
}

// The network for module imports: https://scripts.example/<path> is tests/fixtures/scripts/<path>.
// Every fetch is logged, so a module fetched twice shows up.
static char fetch_log[4096];

static char *fixture_module_fetch(void *opaque, const char *url, size_t *length)
{
    const char *directory = opaque;
    size_t used = strlen(fetch_log);
    snprintf(fetch_log + used, sizeof fetch_log - used, "%s\n", url);
    static const char prefix[] = "https://scripts.example/";
    if (strncmp(url, prefix, sizeof prefix - 1) != 0)
        return NULL;
    return read_file(directory, url + sizeof prefix - 1, length);
}

static int count_lines_with(const char *text, const char *needle)
{
    int count = 0;
    for (const char *found = strstr(text, needle); found; found = strstr(found + 1, needle))
        count++;
    return count;
}

// ES modules (milestone 8, G1): deferred order, static imports resolved against the
// importing module's URL, one instance per URL, import.meta.url, dynamic import(), module
// scope and strictness, top-level await, and the failures each reported once.
static void test_modules(void)
{
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/scripts", fixtures);
    js_process_set_module_fetch(process, fixture_module_fetch, directory);
    fetch_log[0] = 0;
    JsTab *tab = js_tab_create(process);
    static const char html[] =
        "<script type=module src=modules/main.mjs></script>"
        "<script type=module>import { add } from './modules/lib/math.mjs'; console.log('inline module', add(1, 1), import.meta.url);</script>"
        "<script>console.log('classic runs first');</script>"
        "<script type=module src=modules/throws.mjs></script>"
        "<script type=module src=modules/imports-missing.mjs></script>"
        "<script type=module src=modules/bare.mjs></script>"
        "<script type=module>console.log('after the failures');</script>";
    run_page(tab, html_parse(html, sizeof html - 1), directory, "https://scripts.example/page.html");
    char *console = take_console(tab);
    static const char *const in_order[] = {
        "classic runs first",
        "math evaluated",
        "shared evaluated",
        "main add 5 shared default",
        "live binding 1 1",
        "meta https://scripts.example/modules/main.mjs",
        "scoped undefined",
        "strict true",
        "currentScript true",
        "inline module 2 https://scripts.example/page.html#inline-module-2",
        "before throw",
        "Uncaught Error: module boom",
        "after the failures",
    };
    const char *cursor = console;
    int ordered = 1;
    for (size_t index = 0; index < sizeof in_order / sizeof in_order[0]; index++) {
        const char *found = strstr(cursor, in_order[index]);
        if (!found) {
            printf("  (missing or out of order: %s)\n", in_order[index]);
            ordered = 0;
            break;
        }
        cursor = found + strlen(in_order[index]);
    }
    check(ordered, "modules_deferred_imports_in_order", console);
    check(count_lines_with(console, "math evaluated") == 1, "module_evaluated_once_per_url", console);
    check(strstr(console, "top-level await 42") != NULL, "top_level_await", console);
    check(strstr(console, "dynamic late loaded") != NULL, "dynamic_import", console);
    check(strstr(console, "modules/throws.mjs:2") != NULL, "module_error_has_file_and_line", console);
    check(strstr(console, "must not run") == NULL, "failed_graph_not_evaluated", console);
    check(strstr(console, "https://scripts.example/modules/nope.mjs") != NULL, "missing_import_named", console);
    check(strstr(console, "TypeError") != NULL && strstr(console, "\"lodash\"") != NULL, "bare_specifier_type_error", console);
    check(count_lines_with(fetch_log, "modules/lib/math.mjs\n") == 1, "module_fetched_once", fetch_log);
    check(strstr(fetch_log, "lodash") == NULL, "bare_specifier_not_fetched", fetch_log);
    free(console);
    js_tab_destroy(tab);
    js_process_set_module_fetch(process, NULL, NULL);
}

// Bug #53: WPT nested-imports.html crashed the JVM in js_create_module_function (freeing a
// value, recursing). Its graph: a -> b -> c -> d -> e -> f -> g -> h -> c (a cycle), d also
// imports a module that fails to load, and e is a second entry point.
static void test_module_cycle_with_failed_import(void)
{
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/scripts", fixtures);
    js_process_set_module_fetch(process, fixture_module_fetch, directory);
    JsTab *tab = js_tab_create(process);
    static const char html[] =
        "<script type=module src=modules/cycle/a.mjs></script>"
        "<script type=module src=modules/cycle/e.mjs></script>"
        "<script>console.log('page ran');</script>";
    run_page(tab, html_parse(html, sizeof html - 1), directory, "https://scripts.example/page.html");
    char *console = take_console(tab);
    check(strstr(console, "page ran") != NULL, "module_cycle_failed_import_no_crash", console);
    check(strstr(console, "missing.mjs") != NULL, "module_cycle_failed_import_reported", console);
    free(console);
    js_tab_destroy(tab);
    js_process_set_module_fetch(process, NULL, NULL);
}

static void test_packed_order(void)
{
    Document *document = parse_fixture(fixtures, "scripts/page.html");
    size_t length;
    char *scripts = document_scripts(document, &length);
    check(scripts != NULL, "scripts_found", NULL);
    uint32_t count = get_u32(scripts);
    check(count == 10, "nine_classic_scripts_and_a_module", NULL);
    static const char *const expected[] = { "i", "a.js", "i", "broken.js", "missing.js", "b.js", "i", "deferred.js", "async.js", "i" };
    size_t position = 4;
    int all = 1;
    for (uint32_t index = 0; index < count && index < 10; index++) {
        int external = scripts[position];
        int deferred = scripts[position + 1];
        uint32_t size = get_u32(scripts + position + 2);
        const char *bytes = scripts + position + 6;
        int expected_external = strcmp(expected[index], "i") != 0;
        int expected_flags = index == 9 ? 3 : index >= 7 ? 1 : 0;
        int good = external == expected_external && deferred == expected_flags &&
                   (!external || (size == strlen(expected[index]) && memcmp(bytes, expected[index], size) == 0));
        if (!good) {
            printf("  (entry %u: external %d deferred %d '%.*s')\n", index, external, deferred, (int)(size < 40 ? size : 40), bytes);
            all = 0;
        }
        position += 6 + size;
    }
    check(all && position == length, "blocking_in_document_order_then_deferred", NULL);
    check(memmem(scripts, length, "nomodule scripts must not run", 29) == NULL && memmem(scripts, length, "not code", 8) == NULL,
          "nomodule_and_data_scripts_excluded", NULL);
    document_release(document, scripts);
    document_destroy(document);

    // (The length was 54 until m9, one short: the last "</script" then ended at EOF, which
    // the spec makes text, not an end tag.)
    static const char no_scripts[] = "<p>no scripts<script src=''></script><script> </script>";
    Document *none = html_parse(no_scripts, sizeof no_scripts - 1);
    check(document_scripts(none, &length) == NULL && length == 0, "empty_src_and_blank_skipped", NULL);
    document_destroy(none);
}

static void test_execution(void)
{
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/scripts", fixtures);
    JsTab *tab = js_tab_create(process);
    run_page(tab, parse_fixture(directory, "page.html"), directory, "https://scripts.example/page.html");
    char *console = take_console(tab);
    static const char *const in_order[] = {
        "1 inline head",
        "2 external a.js",
        "3 inline body sees text",
        "Uncaught Error: boom from broken.js",
        "[script not loaded: missing.js]",
        "4 external b.js runs after the broken one",
        "5 deferred.js after all blocking scripts",
        "6 async.js treated as defer, after deferred.js",
        "7 inline module after the deferred scripts",
        "DOMContentLoaded inline-head,a,inline-body,broken-start,b,deferred,async,module",
        "load",
    };
    const char *cursor = console;
    int ordered = 1;
    for (size_t index = 0; index < sizeof in_order / sizeof in_order[0]; index++) {
        const char *found = strstr(cursor, in_order[index]);
        if (!found) {
            printf("  (missing or out of order: %s)\n", in_order[index]);
            ordered = 0;
            break;
        }
        cursor = found + strlen(in_order[index]);
    }
    check(ordered, "scripts_run_in_order_then_load_events", console);
    check(strstr(console, "https://scripts.example/broken.js:3") != NULL, "error_has_file_and_line", console);
    check(strstr(console, "nomodule scripts must not run") == NULL, "nomodule_not_run", NULL);
    free(console);
    js_tab_destroy(tab);
}

static void test_syntax_error_location(void)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<script>\nvar fine = 1;\nvar broken = ;\n</script><script>console.log('second still runs', fine)</script>";
    run_page(tab, html_parse(html, sizeof html - 1), fixtures, "https://syntax.example/");
    char *console = take_console(tab);
    check(strstr(console, "Uncaught SyntaxError") != NULL, "syntax_error_reported", console);
    check(strstr(console, "https://syntax.example/ inline script 1:3") != NULL, "syntax_error_has_name_and_line", console);
    // The broken script declared nothing: a syntax error stops the whole script.
    check(strstr(console, "fine is not defined") != NULL || strstr(console, "second still runs") != NULL, "next_script_runs", console);
    free(console);
    js_tab_destroy(tab);
}

// libgen.gl and cdn2.booksdl.lc load popper.js@1.12.5/dist/popper.min.js, an ES module build
// ending in `export default Popper`, as a classic <script> (owner 2026-10-28). Browsers throw a
// SyntaxError for it too; what matters is the same failure and the page's later scripts running.
static void test_module_file_as_classic_script(void)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<script>var before = 1;</script><script>var Popper = function () {};\nexport default Popper</script>"
                               "<script>console.log('after runs', before, typeof Popper)</script>";
    run_page(tab, html_parse(html, sizeof html - 1), fixtures, "https://libgen.example/");
    char *console = take_console(tab);
    check(strstr(console, "Uncaught SyntaxError") != NULL, "module_file_as_classic_script_is_syntax_error", console);
    check(strstr(console, "after runs 1 undefined") != NULL, "module_file_as_classic_script_page_goes_on", console);
    free(console);
    js_tab_destroy(tab);
}

static uint32_t element_by_id(JsTab *tab, const char *id)
{
    const Document *document = js_tab_document(tab);
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

// tests/fixtures/demo.html, the page the owner loads on the phone, driven the same way:
// scripts and load events, then clicks on its buttons.
static void test_demo_page(void)
{
    JsTab *tab = js_tab_create(process);
    run_page(tab, parse_fixture(fixtures, "demo.html"), fixtures, "https://demo.example/demo.html");
    char *console = take_console(tab);
    check(strcmp(console, "demo ready\n") == 0, "demo_scripts_ran_clean", console);
    free(console);
    check(evaluates_to(tab, "document.getElementById('status').textContent", "Scripts ran; DOMContentLoaded fired. Tap the buttons."),
          "demo_dom_content_loaded", NULL);
    for (int index = 0; index < 3; index++)
        js_tab_dispatch_click(tab, element_by_id(tab, "increment"));
    js_tab_dispatch_click(tab, element_by_id(tab, "decrement"));
    check(evaluates_to(tab, "document.getElementById('count').textContent", "2"), "demo_counter", NULL);
    js_tab_dispatch_click(tab, element_by_id(tab, "add"));
    js_tab_dispatch_click(tab, element_by_id(tab, "add"));
    js_tab_dispatch_click(tab, element_by_id(tab, "add"));
    check(evaluates_to(tab, "document.querySelectorAll('#todos > li').length + ' ' + document.getElementById('empty').style.display", "3 none"),
          "demo_todo_added", NULL);
    // The [ done ] button of the second item, then [ x ] of the first: one delegated listener.
    const Document *document = js_tab_document(tab);
    uint32_t done_button = NODE_NONE;
    uint32_t remove_button = NODE_NONE;
    int done_seen = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *class_name = document_attribute(document, node, "class", &length);
        if (!class_name || !document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, node))
            continue;
        if (length == 4 && memcmp(class_name, "done", 4) == 0 && ++done_seen == 2)
            done_button = node;
        if (length == 6 && memcmp(class_name, "remove", 6) == 0 && remove_button == NODE_NONE)
            remove_button = node;
    }
    js_tab_dispatch_click(tab, done_button);
    js_tab_dispatch_click(tab, remove_button);
    check(evaluates_to(tab, "Array.prototype.map.call(document.querySelectorAll('#todos .label'), function (e) { return e.textContent; }).join()",
                       "(done) Item 2,Item 3"),
          "demo_todo_done_and_removed", NULL);
    js_tab_dispatch_click(tab, element_by_id(tab, "clear-done"));
    check(evaluates_to(tab, "document.querySelectorAll('#todos > li').length", "1"), "demo_remove_done_items", NULL);
    js_tab_dispatch_click(tab, element_by_id(tab, "toggle"));
    check(!layout_shows(js_tab_document(tab), "The box.") && layout_shows(js_tab_document(tab), "[ show the box ]"), "demo_box_hidden", NULL);
    js_tab_dispatch_click(tab, element_by_id(tab, "toggle"));
    check(layout_shows(js_tab_document(tab), "The box."), "demo_box_shown_again", NULL);
    int first = js_tab_dispatch_click(tab, element_by_id(tab, "guarded"));
    int second = js_tab_dispatch_click(tab, element_by_id(tab, "guarded"));
    check(first == 1 && second == 0, "demo_guarded_link_prevented_once", NULL);
    check(js_tab_run_timers(tab) >= 0, "demo_interval_pending", NULL);
    check(tree_is_consistent(js_tab_document(tab)), "demo_tree_consistent", NULL);
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    process = js_process_create();
    test_packed_order();
    test_execution();
    test_syntax_error_location();
    test_module_file_as_classic_script();
    test_demo_page();
    test_modules();
    test_module_cycle_with_failed_import();
    js_process_destroy(process);
    return check_summary("js_scripts");
}
