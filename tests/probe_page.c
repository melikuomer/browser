// Host probe: runs a saved page the way the app does (parse, inline scripts in order,
// DOMContentLoaded + load, due timers) and prints the display list it lays out at a given
// viewport width, one item per line. External scripts are skipped and listed: the probe
// has no network. Debugging aid, not a suite.
//   out/host/probe_page <file.html> [width] [--no-scripts]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_seam.h"
#include "js_test_util.h"

static uint32_t read_u32(const char *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, 4);
    return value;
}

static float read_f32(const char *bytes)
{
    float value;
    memcpy(&value, bytes, 4);
    return value;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: probe_page <file.html> [width] [--no-scripts]\n");
        return 2;
    }
    float width = argc > 2 ? (float)atof(argv[2]) : 412.0f;
    int run_scripts = !(argc > 3 && strcmp(argv[3], "--no-scripts") == 0);
    size_t html_length;
    char *html = read_file(".", argv[1], &html_length);
    if (!html) {
        html = read_file("", argv[1], &html_length);
    }
    if (!html) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    Document *document = html_parse(html, html_length);
    free(html);
    JsProcess *process = js_process_create();
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, document, argv[1]);
    document = js_tab_document(tab);
    if (run_scripts) {
        size_t scripts_length;
        char *scripts = document_scripts(document, &scripts_length);
        if (scripts) {
            uint32_t count = read_u32(scripts);
            size_t at = 4;
            for (uint32_t index = 0; index < count; index++) {
                int kind = scripts[at];
                at += 2;
                uint32_t length = read_u32(scripts + at);
                at += 4;
                if (kind == 0) {
                    char name[32];
                    snprintf(name, sizeof name, "inline-%u", index);
                    js_tab_run_script(tab, scripts + at, length, name);
                } else {
                    printf("# external script skipped: %.*s\n", (int)length, scripts + at);
                }
                at += length;
            }
            document_release(document, scripts);
        }
        js_tab_dispatch_loaded(tab);
        js_tab_run_timers(tab);
    }
    size_t console_length;
    const char *console = js_tab_console(tab, &console_length);
    if (console_length)
        printf("# console:\n%.*s", (int)console_length, console);
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    size_t length;
    char *list = layout_document(js_tab_document(tab), &metrics, width, frame, &length);
    if (!list) {
        fprintf(stderr, "layout failed\n");
        return 1;
    }
    uint32_t items = read_u32(list + 4);
    printf("# items %u content %.1f x %.1f\n", items, read_f32(list + 8), read_f32(list + 12));
    size_t at = 16;
    for (uint32_t index = 0; index < items && at < length; index++) {
        uint32_t kind = read_u32(list + at);
        if (kind == DISPLAY_TEXT) {
            uint32_t text_length = read_u32(list + at + 24);
            printf("TEXT x=%.1f y=%.1f size=%.1f flags=%u color=%08x \"%.*s\"\n", read_f32(list + at + 4),
                   read_f32(list + at + 8), read_f32(list + at + 12), read_u32(list + at + 16), read_u32(list + at + 20),
                   (int)text_length, list + at + 28);
            at += 28 + ((text_length + 3u) & ~3u);
        } else if (kind == DISPLAY_RECT) {
            printf("RECT x=%.1f y=%.1f w=%.1f h=%.1f color=%08x flags=%u\n", read_f32(list + at + 4), read_f32(list + at + 8),
                   read_f32(list + at + 12), read_f32(list + at + 16), read_u32(list + at + 20), read_u32(list + at + 24));
            at += 28;
        } else if (kind == DISPLAY_LINK) {
            uint32_t href_length = read_u32(list + at + 20);
            printf("LINK x=%.1f y=%.1f w=%.1f h=%.1f \"%.*s\"\n", read_f32(list + at + 4), read_f32(list + at + 8),
                   read_f32(list + at + 12), read_f32(list + at + 16), (int)href_length, list + at + 24);
            at += 24 + ((href_length + 3u) & ~3u);
        } else {
            printf("# unknown item kind %u, stopping\n", kind);
            break;
        }
    }
    arena_destroy(frame);
    js_tab_destroy(tab);
    js_process_destroy(process);
    return 0;
}
