// #105: what one paint of the desktop chrome costs in chrome_build, the per-frame work both
// skins do (the tab strip, toolbar, status bubble and console, 3 tabs, 1280x800), so a change to
// how the chrome is placed can be A/B'd against the commit before it (tests/measure/chrome_ab.sh).
// BENCH_LAYOUT: the #105 step B API (ChromeFrame.layout from chrome_default_layout); without it,
// step A's page_* fields. B_FLAGS in chrome_ab.sh picks the variant.
// Prints one line: the median and the minimum ns per chrome_build over ROUNDS batches.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser.h"
#include "chrome.h"
#include "layout.h"

// The palette lives in the browser core; the bench never focuses the URL field, so these only
// satisfy the linker.
const BrowserCommand browser_commands[1];
void browser_palette(const char *typed, size_t length, BrowserPalette *palette)
{
    (void)typed;
    (void)length;
    memset(palette, 0, sizeof *palette);
}

static double now_ns(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1e9 + (double)time.tv_nsec;
}

static int compare(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return a < b ? -1 : a > b;
}

int main(void)
{
    static FontMetrics metrics;
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.55f;
        metrics.fallback_advance[face] = 0.55f;
    }
    metrics.wide_advance = 1.0f;
    static ChromeView view;
    static ChromeShown shown;
    static ChromeSelect select;
    shown.tab_count = 3;
    for (uint32_t index = 0; index < 3; index++) {
        shown.tab_ids[index] = index + 1;
        snprintf(shown.tab_labels[index], sizeof shown.tab_labels[index], "A page title %u", index);
    }
    strcpy(shown.url, "https://en.wikipedia.org/wiki/Special:Random");
    strcpy(shown.status, "https://en.wikipedia.org/wiki/Main_Page");
    shown.progress = 0.5f;
    shown.loading = 1;
    const char *console = "hello\nError: boom\nsome more output from the page\n";
    enum { ROUNDS = 41, BUILDS = 20000 };
    double per_build[ROUNDS];
    volatile size_t sink = 0;
    for (int round = 0; round < ROUNDS; round++) {
        double start = now_ns();
        for (int build = 0; build < BUILDS; build++) {
            view.console_open = build & 1;
            float width = 1280;
            float height = 800;
#ifdef BENCH_LAYOUT
            // Recomputed per paint, as a skin does before the core's first answer; with
            // BENCH_LAYOUT_SENT the two layouts are made once, as a skin holds the core's answer.
            // #106: by pointer, as the skins hand it over (ChromeLayout grew to ~1.1 KB with the
            // other pages and the seams; a copy per build measured the copy, 30 ns, not the chrome).
            ChromeLayout layout;
            const ChromeLayout *used = &layout;
#ifdef BENCH_LAYOUT_SENT
            static ChromeLayout sent[2];
            static int made;
            if (!made) {
                chrome_default_layout(width, height, 0, &sent[0]);
                chrome_default_layout(width, height, 1, &sent[1]);
                made = 1;
            }
            used = &sent[view.console_open];
#else
            chrome_default_layout(width, height, view.console_open, &layout);
#endif
            ChromeFrame frame = {.width = width, .height = height, .shown = &shown, .select = &select, .console = console,
                                 .console_length = strlen(console), .layout = used};
#else
            float console_height = chrome_console_height(&view, height);
            ChromeFrame frame = {.width = width, .height = height, .shown = &shown, .select = &select, .console = console,
                                 .console_length = strlen(console), .page_left = 0, .page_top = CHROME_HEIGHT,
                                 .page_height = height - CHROME_HEIGHT - console_height};
#endif
            chrome_build(&view, &frame, &metrics);
            sink += view.list_length + view.hit_count;
        }
        per_build[round] = (now_ns() - start) / BUILDS;
    }
    qsort(per_build, ROUNDS, sizeof per_build[0], compare);
    printf("chrome_build median_ns %.1f min_ns %.1f (sink %zu)\n", per_build[ROUNDS / 2], per_build[0], (size_t)sink);
    chrome_view_free(&view);
    return 0;
}
