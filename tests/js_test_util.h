// Shared by the host suites (static inline: each suite uses a different subset): read fixtures, evaluate and get the display string back,
// drain the console. Test-only code; every helper aborts loudly rather than returning a
// half-result, since a broken helper must not read as a passing test.
#ifndef BROWSER_TESTS_JS_TEST_UTIL_H
#define BROWSER_TESTS_JS_TEST_UTIL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_seam.h"

static inline char *read_file(const char *directory, const char *name, size_t *length)
{
    char path[2304];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (!bytes) {
        fclose(file);
        return NULL;
    }
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    bytes[got] = 0;
    *length = got;
    return bytes;
}

static inline Document *parse_fixture(const char *directory, const char *name)
{
    size_t length;
    char *html = read_file(directory, name, &length);
    if (!html) {
        fprintf(stderr, "fixture missing: %s/%s\n", directory, name);
        exit(2);
    }
    Document *document = html_parse(html, length);
    free(html);
    return document;
}

// Evaluates source and returns its display text (malloc'd). *threw gets the exception flag.
static inline char *evaluate(JsTab *tab, const char *source, int *threw)
{
    JsResult result = js_tab_evaluate(tab, source, strlen(source), "<test>");
    *threw = result.is_exception;
    return result.text;
}

// 1 when source evaluates without throwing to exactly expected.
static inline int evaluates_to(JsTab *tab, const char *source, const char *expected)
{
    int threw;
    char *text = evaluate(tab, source, &threw);
    int same = !threw && text && strcmp(text, expected) == 0;
    if (!same)
        printf("  (evaluated %s -> %s%s, wanted %s)\n", source, threw ? "threw " : "", text ? text : "NULL", expected);
    free(text);
    return same;
}

// 1 when source throws and the exception text contains needle.
static inline int throws_with(JsTab *tab, const char *source, const char *needle)
{
    int threw;
    char *text = evaluate(tab, source, &threw);
    int matched = threw && text && strstr(text, needle) != NULL;
    if (!matched)
        printf("  (evaluated %s -> %s%s, wanted a throw containing %s)\n", source, threw ? "threw " : "", text ? text : "NULL", needle);
    free(text);
    return matched;
}

// The console since the last call, as a malloc'd string ("" when empty); then cleared. Reading
// it is looking at it: calls still waiting to be formatted (#162) are formatted first.
static inline char *take_console(JsTab *tab)
{
    size_t length;
    js_tab_console_format(tab);
    const char *console = js_tab_console(tab, &length);
    char *copy = malloc(length + 1);
    if (length)
        memcpy(copy, console, length);
    copy[length] = 0;
    js_tab_clear_console(tab);
    return copy;
}

// Every link in the arena agrees with its counterpart: a child's parent lists it, sibling
// links are mutual, first/last child are the ends of the chain, and no chain loops.
// Returns 1 when consistent; prints the first problem otherwise.
static inline int tree_is_consistent(const Document *document)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        const Node *current = &document->nodes[node];
        uint32_t previous = NODE_NONE;
        uint32_t steps = 0;
        for (uint32_t child = current->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (child >= document->node_count || document->nodes[child].parent != node ||
                document->nodes[child].previous_sibling != previous || ++steps > document->node_count) {
                printf("  (tree broken under node %u at child %u)\n", node, child);
                return 0;
            }
            previous = child;
        }
        if (current->last_child != previous) {
            printf("  (node %u last_child %u, chain ends at %u)\n", node, current->last_child, previous);
            return 0;
        }
        if (current->parent != NODE_NONE && current->parent >= document->node_count) {
            printf("  (node %u has parent %u out of range)\n", node, current->parent);
            return 0;
        }
        uint32_t depth = 0;
        for (uint32_t ancestor = current->parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
            if (++depth > DOM_MAXIMUM_DEPTH + 2) {
                printf("  (node %u is deeper than the cap, or in a cycle)\n", node);
                return 0;
            }
        }
    }
    return 1;
}

// A process with the web-globals prelude (src/js/prelude.js, found from the fixtures
// directory) and a fixed device description, the way the shell sets one up.
static inline JsProcess *js_test_process_with_prelude(const char *fixtures)
{
    JsProcess *process = js_process_create();
    char directory[1024];
    snprintf(directory, sizeof directory, "%s/../../src/js", fixtures);
    size_t length;
    char *source = read_file(directory, "prelude.js", &length);
    if (!source) {
        fprintf(stderr, "prelude missing: %s/prelude.js\n", directory);
        exit(2);
    }
    if (js_process_set_prelude(process, source, length) != 0) {
        fprintf(stderr, "prelude does not compile\n");
        exit(2);
    }
    free(source);
    static const char *const modules[] = {"url", "observers", "net", "intl", "messaging", "canvas", "traversal", "eventtarget", "stylesheets", "customelements", "blob", "selection", "forms", "streams", "worker", "workerscope", "webcrypto", "webapis"};
    for (size_t index = 0; index < sizeof modules / sizeof modules[0]; index++) {
        char name[32];
        snprintf(name, sizeof name, "%s.js", modules[index]);
        source = read_file(directory, name, &length);
        if (!source || js_process_add_module(process, modules[index], source, length) != 0) {
            fprintf(stderr, "prelude module %s missing or does not compile\n", name);
            exit(2);
        }
        free(source);
    }
    static const char environment[] =
        "{\"userAgent\":\"Mozilla/5.0 (Linux; Android) dev.meliksah.browser/0.5\",\"languages\":[\"tr-TR\",\"tr\",\"en-US\"],"
        "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,"
        "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}";
    js_process_set_environment(process, environment, sizeof environment - 1);
    return process;
}

// Half an em per character, the same guess the shell uses before it measures fonts.
static inline void test_font_metrics(FontMetrics *metrics)
{
    memset(metrics, 0, sizeof *metrics);  // measured: none (#94), estimates past the table
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics->advance[face][code_point] = 0.5f;
        metrics->fallback_advance[face] = 0.5f;
    }
    metrics->wide_advance = 1.0f;
}

// 1 when the document laid out at 400 px draws these bytes in some TEXT item.
static inline int layout_shows(const Document *document, const char *text)
{
    FontMetrics metrics;
    test_font_metrics(&metrics);
    size_t length;
    Arena *frame = arena_create(64 * 1024);
    char *list = layout_document(document, &metrics, 400, frame, &length);
    int found = list && memmem(list, length, text, strlen(text)) != NULL;
    arena_destroy(frame);
    return found;
}

#endif
