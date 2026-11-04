// Host probe: runs a saved page the way the app does (parse, inline scripts in order,
// DOMContentLoaded + load, due timers) and prints the display list it lays out at a given
// viewport width, one item per line. External scripts are skipped and listed: the probe
// has no network. Debugging aid, not a suite.
//   out/host/probe_page <file.html> [width] [--no-scripts] [--sheets <prefix>]
// --sheets loads <prefix>.0.css, .1.css ... (the Screenshot tool's fixtures) as the page's
// linked sheets in order; a missing ordinal is skipped, 64 at most.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_seam.h"
#include "style.h"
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
    int run_scripts = 1;
    const char *sheet_prefix = NULL;
    for (int argument = 3; argument < argc; argument++) {
        if (strcmp(argv[argument], "--no-scripts") == 0)
            run_scripts = 0;
        if (strcmp(argv[argument], "--sheets") == 0 && argument + 1 < argc)
            sheet_prefix = argv[++argument];
    }
    size_t html_length;
    char *html = read_file(".", argv[1], &html_length);
    if (!html) {
        html = read_file("", argv[1], &html_length);
    }
    if (!html) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    // .xht/.xhtml files are what WPT serves as application/xhtml+xml.
    size_t name_length = strlen(argv[1]);
    int xhtml = (name_length > 4 && strcmp(argv[1] + name_length - 4, ".xht") == 0) || (name_length > 6 && strcmp(argv[1] + name_length - 6, ".xhtml") == 0);
    Document *document = xhtml ? xhtml_parse(html, html_length) : html_parse(html, html_length);
    free(html);
    // The web globals (src/js/prelude.js and its modules) when PROBE_FIXTURES names the
    // tests/fixtures directory (the prelude is found from there), as the app has them.
    const char *fixtures_directory = getenv("PROBE_FIXTURES");
    JsProcess *process = fixtures_directory ? js_test_process_with_prelude(fixtures_directory) : js_process_create();
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, document, argv[1]);
    document = js_tab_document(tab);
    js_tab_set_viewport(tab, width, 780, 0, 0);
    for (int ordinal = 0; sheet_prefix && ordinal < 64; ordinal++) {
        char path[1024];
        snprintf(path, sizeof path, "%s.%d.css", sheet_prefix, ordinal);
        size_t sheet_length;
        char *sheet = read_file(path[0] == '/' ? "" : ".", path, &sheet_length);
        if (sheet) {
            style_set_link_sheet(document, (uint32_t)ordinal, sheet, sheet_length);
            free(sheet);
        }
    }
    if (run_scripts) {
        size_t scripts_length;
        char *scripts = document_scripts(document, &scripts_length);
        if (scripts) {
            uint32_t count = read_u32(scripts);
            size_t at = 4;
            for (uint32_t index = 0; index < count; index++) {
                int kind = scripts[at];
                int module = (scripts[at + 1] & 2) != 0;
                at += 2;
                uint32_t length = read_u32(scripts + at);
                at += 4;
                if (kind == 0 && module) {
                    // No fetch callback here: a module with imports fails with "Failed to fetch".
                    char name[64];
                    snprintf(name, sizeof name, "https://probe.example/#inline-module-%u", index);
                    js_tab_run_module(tab, scripts + at, length, name);
                } else if (kind == 0) {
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
    js_tab_console_format(tab);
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
        } else if (kind == DISPLAY_IMAGE || kind == DISPLAY_CLIP_PUSH) {
            printf("%s x=%.1f y=%.1f w=%.1f h=%.1f\n", kind == DISPLAY_IMAGE ? "IMAGE" : "CLIP", read_f32(list + at + 4),
                   read_f32(list + at + 8), read_f32(list + at + 12), read_f32(list + at + 16));
            at += kind == DISPLAY_IMAGE ? 28 : 20;
        } else if (kind == DISPLAY_PATTERN) {
            printf("PATTERN x=%.1f y=%.1f w=%.1f h=%.1f tile %.1f,%.1f %.1fx%.1f image %u repeat %u\n", read_f32(list + at + 4),
                   read_f32(list + at + 8), read_f32(list + at + 12), read_f32(list + at + 16), read_f32(list + at + 20),
                   read_f32(list + at + 24), read_f32(list + at + 28), read_f32(list + at + 32), read_u32(list + at + 36),
                   read_u32(list + at + 44));
            at += 48;
        } else if (kind == DISPLAY_PATH) {
            uint32_t float_count = read_u32(list + at + 28);
            printf("PATH x=%.1f y=%.1f fill=%08x stroke=%08x width=%.2f flags=%u floats=%u\n", read_f32(list + at + 4), read_f32(list + at + 8),
                   read_u32(list + at + 12), read_u32(list + at + 16), read_f32(list + at + 20), read_u32(list + at + 24), float_count);
            at += 32 + (size_t)float_count * 4;
        } else if (kind == DISPLAY_CLIP_POP || kind == DISPLAY_LAYER) {
            printf("%s %u\n", kind == DISPLAY_LAYER ? "LAYER" : "POP", read_u32(list + at + 4));
            at += 8;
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
