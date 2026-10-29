// #104: what one panel refresh costs, and that it never touches the page. A tab.media panel
// beside a playing (looping) video, and a tab.dom panel beside Hacker News for scale. Each
// sample: the host runs 20 ms of virtual time (the video moves on), then one forced refresh
// (panels_run with panels_dirty set) is timed with CLOCK_MONOTONIC. Per round the median of
// SAMPLES; ROUNDS rounds; the spread of the round medians is the noise floor this VM gives.
// Layout passes and presents are counted across the timed calls only.
//   tests/measure/panels_refresh.sh   (builds with the shipped compiler at -O2, logs to logs/)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser.h"
#include "browser_internal.h"
#include "host_platform.h"
#include "layout.h"
#include "media_player.h"
#include "panels.h"

#define SAMPLES 101
#define ROUNDS 15

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    if (bytes) {
        bytes[size] = 0;
        *length = (size_t)size;
    }
    return bytes;
}

static int64_t now_ns(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (int64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static int compare(const void *left, const void *right)
{
    int64_t a = *(const int64_t *)left;
    int64_t b = *(const int64_t *)right;
    return a < b ? -1 : a > b;
}

static void measure(HostPlatform *host, const char *name)
{
    Browser *browser = host->browser;
    int64_t medians[ROUNDS];
    uint64_t passes = 0;
    uint64_t presents = 0;
    uint64_t sent = 0;
    for (int round = 0; round < ROUNDS; round++) {
        int64_t samples[SAMPLES];
        for (int sample = 0; sample < SAMPLES; sample++) {
            host_run_for(host, 20);
            uint64_t passes_before = layout_pass_count();
            uint64_t presents_before = host->counters.presents;
            uint64_t calls_before = host->counters.panel_calls;
            browser->panels_dirty = 1;
            int64_t start = now_ns();
            panels_run(browser);
            samples[sample] = now_ns() - start;
            passes += layout_pass_count() - passes_before;
            presents += host->counters.presents - presents_before;
            sent += host->counters.panel_calls - calls_before;
        }
        qsort(samples, SAMPLES, sizeof samples[0], compare);
        medians[round] = samples[SAMPLES / 2];
        // The part a media panel pays for the lock holds' p99 (a sort of up to 1024 samples per
        // kind, media_player.c js_tab_media_runtime), timed alone.
        int64_t runtime_samples[SAMPLES];
        BrowserTab *active = browser_active(browser);
        for (int sample = 0; sample < SAMPLES; sample++) {
            MediaRuntimeReport report;
            int64_t start = now_ns();
            if (active && active->js)
                js_tab_media_runtime(active->js, &report, 1);
            runtime_samples[sample] = now_ns() - start;
        }
        qsort(runtime_samples, SAMPLES, sizeof runtime_samples[0], compare);
        // Proof the page kept moving while the panel watched it: the video's clock, every round.
        const char *probe = "var v = document.getElementById('v'); v ? v.currentTime.toFixed(3) + ' frames ' + v.getVideoPlaybackQuality().totalVideoFrames : '-'";
        JsResult result = browser_evaluate(browser, browser_active_tab(browser), probe, strlen(probe), "<bench>");
        printf("round %s %d median_us %.1f min_us %.1f media_runtime_us %.1f video %s\n", name, round, (double)samples[SAMPLES / 2] / 1000.0,
               (double)samples[0] / 1000.0, (double)runtime_samples[SAMPLES / 2] / 1000.0, result.text ? result.text : "?");
        js_result_free(&result);
    }
    int64_t sorted[ROUNDS];
    memcpy(sorted, medians, sizeof sorted);
    qsort(sorted, ROUNDS, sizeof sorted[0], compare);
    uint32_t rows = host->panel_count ? host->panels[0].total_rows : 0;
    printf("result %s: refresh median %.1f us (round medians %.1f..%.1f us, n=%d rounds x %d), rows %u, list %zu B; "
           "over %d refreshes: layout passes %llu, presents %llu, lists sent %llu\n",
           name, (double)sorted[ROUNDS / 2] / 1000.0, (double)sorted[0] / 1000.0, (double)sorted[ROUNDS - 1] / 1000.0, ROUNDS, SAMPLES, rows,
           host->panel_count ? host->panels[0].length : (size_t)0, ROUNDS * SAMPLES, (unsigned long long)passes, (unsigned long long)presents,
           (unsigned long long)sent);
}

int main(int argument_count, char **arguments)
{
    const char *fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    size_t prelude_length = 0;
    char *prelude = read_file(prelude_path, &prelude_length);
    static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
    uint32_t module_count = 0;
    char directory[1024];
    snprintf(directory, sizeof directory, "%.*s", (int)(strrchr(prelude_path, '/') - prelude_path), prelude_path);
    for (uint32_t index = 0; index < BROWSER_PRELUDE_MODULE_COUNT; index++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/%s.js", directory, browser_prelude_modules[index]);
        size_t length = 0;
        char *source = read_file(path, &length);
        if (!source)
            continue;
        modules[module_count].name = browser_prelude_modules[index];
        modules[module_count].source = source;
        modules[module_count].length = length;
        module_count++;
    }
    HostPlatform host;
    host_platform_init(&host, 1);
    host.panels_enabled = 1;
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(&host);
    config.engine_id = "panels-bench";
    config.user_agent = "Mozilla/5.0 (X11; Linux x86_64) Browser/bench";
    config.accept_language = "en-US";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 868;
    config.viewport_height = 726;
    config.device_pixel_ratio = 1;
    config.autoplay_allowed = 1;
    Browser *browser = browser_create(&config);
    host.browser = browser;
    static const char *const names[] = {"element.html", "watch.js", "h264-aac.mp4"};
    for (size_t index = 0; index < 3; index++) {
        char url[256];
        char path[1024];
        snprintf(url, sizeof url, "http://media.test/%s", names[index]);
        snprintf(path, sizeof path, "%s/media/%s", fixtures, names[index]);
        host_platform_add_fixture(&host, url, path);
    }
    char map[1024];
    snprintf(map, sizeof map, "%s/loads/hackernews.map", fixtures);
    host_platform_load_map(&host, map, fixtures);
    browser_post_panel_area(browser, 1280, 726, 0);
    const char *url = "http://media.test/element.html";
    browser_post_navigate(browser, url, strlen(url));
    host_run_until_loaded(&host, 10000);
    const char *play = "var v = document.getElementById('v'); v.loop = true; v.play(); 'ok'";
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), play, strlen(play), "<bench>");
    js_result_free(&result);
    host_run_for(&host, 500);
    browser_post_command(browser, "panel.add", "tab.media", 9);
    host_run_for(&host, 100);
    const char *state = "document.getElementById('v').paused + ' ' + document.getElementById('v').currentTime";
    result = browser_evaluate(browser, browser_active_tab(browser), state, strlen(state), "<bench>");
    printf("video paused/currentTime before: %s\n", result.text ? result.text : "?");
    js_result_free(&result);
    measure(&host, "tab.media");
    result = browser_evaluate(browser, browser_active_tab(browser), state, strlen(state), "<bench>");
    printf("video paused/currentTime after: %s (looping)\n", result.text ? result.text : "?");
    js_result_free(&result);
    // For scale: a large source. Hacker News' DOM in a panel of the same size.
    browser_post_command(browser, "panel.close", "", 0);
    browser_post_command(browser, "navigate", "news.ycombinator.com", 20);
    host_run_until_loaded(&host, 10000);
    browser_post_command(browser, "panel.add", "tab.dom", 7);
    host_run_for(&host, 100);
    measure(&host, "tab.dom");
    browser_destroy(browser);
    host_platform_destroy(&host);
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return 0;
}
