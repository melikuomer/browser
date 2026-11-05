// Loads pages through the browser core on the host platform (#67), the C twin of the m18
// SiteProbe.java: the core's own load path (fetches, sheets, scripts, frames, modules,
// fetch()/XHR, timers, frames), then runs the page for a while and prints its console and an
// expression's value. Real clock by default (pages that measure time, Speedometer).
//
//   site_probe [options] url...
//     --prelude <src/js/prelude.js>   the web globals (its directory has the modules)
//     --map <file.map> --fixtures <dir>  answer from saved fixtures (repeatable); others go to the network
//     --fixtures-only                 URLs outside the maps answer 404
//     --log-requests                  every request's method and URL to stderr
//     --run-ms <ms>                   after the load, run this long (default 2000)
//     --until <js>                    stop as soon as this evaluates to true (checked every 100 ms)
//     --eval <js>                     printed at the end as "[end] <value>"
//     --eval-every <ms>               and every so often as "[t ms] <value>"
//     --tap <ms>:<selector>           tap the element's laid-out centre at that time (repeatable)
//     --virtual                       virtual clock (timers fast-forward)
//     --script-cache <dir>            the bytecode cache in that directory
//     --counters                      print the platform crossings (JNI transitions on Android)
//     --ua honest|chrome              which User-Agent the pages are told (#86; default: the config's)
//     --size <W>x<H>                  the viewport and screen in CSS px (default 412x780 at 2.625x; with --size the
//                                     density is 1, a desktop window)
//     --raster <out.bgra> --fonts <dir>  after the run, lay the page out at the viewport width and draw the
//                                     top of it with raster.c (test fonts from <dir>) to a BGRA dump that
//                                     tests/bgra2png.py turns into a PNG (#192). Text advances come from
//                                     the host platform's table, glyphs from the test font: the picture
//                                     shows structure, not exact line breaks.
//     --summary                       one line per URL: title, final URL, display-list bytes, error
//                                     lines, fetches (tests/measure/ua-compare.sh reads it)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser.h"
#include "host_platform.h"
#include "raster.h"
#include "raster_font.h"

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

static void print_evaluation(Browser *browser, const char *label, const char *source)
{
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), source, strlen(source), "<probe>");
    printf("  [%s] %s\n", label, result.text ? result.text : "");
    js_result_free(&result);
}

static int is_true(Browser *browser, const char *source)
{
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), source, strlen(source), "<probe>");
    int yes = !result.is_exception && result.text && strcmp(result.text, "true") == 0;
    js_result_free(&result);
    return yes;
}

typedef struct Tap {
    int64_t at;
    const char *selector;
    int done;
} Tap;

int main(int argument_count, char **arguments)
{
    const char *prelude_path = "src/js/prelude.js";
    const char *maps[64];
    int map_count = 0;
    const char *fixtures = "tests/fixtures";
    const char *urls[64];
    int url_count = 0;
    const char *until = NULL;
    const char *eval = NULL;
    const char *script_cache = NULL;
    int64_t run_ms = 2000;
    int64_t eval_every = 0;
    int fixtures_only = 0;
    int log_requests = 0;
    int virtual_clock = 0;
    int counters = 0;
    const char *ua = NULL;
    int summary = 0;
    float viewport_width = 412;
    float viewport_height = 780;
    float density = 2.625f;
    const char *raster_path = NULL;
    const char *font_directory = "out/fonts";
    Tap taps[16];
    int tap_count = 0;
    for (int index = 1; index < argument_count; index++) {
        const char *argument = arguments[index];
        const char *value = index + 1 < argument_count ? arguments[index + 1] : NULL;
        if (strcmp(argument, "--prelude") == 0 && value) {
            prelude_path = value;
            index++;
        } else if (strcmp(argument, "--map") == 0 && value && map_count < 64) {
            maps[map_count++] = value;
            index++;
        } else if (strcmp(argument, "--fixtures") == 0 && value) {
            fixtures = value;
            index++;
        } else if (strcmp(argument, "--fixtures-only") == 0) {
            fixtures_only = 1;
        } else if (strcmp(argument, "--log-requests") == 0) {
            log_requests = 1;
        } else if (strcmp(argument, "--run-ms") == 0 && value) {
            run_ms = strtoll(value, NULL, 10);
            index++;
        } else if (strcmp(argument, "--until") == 0 && value) {
            until = value;
            index++;
        } else if (strcmp(argument, "--eval") == 0 && value) {
            eval = value;
            index++;
        } else if (strcmp(argument, "--eval-every") == 0 && value) {
            eval_every = strtoll(value, NULL, 10);
            index++;
        } else if (strcmp(argument, "--tap") == 0 && value && tap_count < 16) {
            const char *colon = strchr(value, ':');
            if (colon) {
                taps[tap_count].at = strtoll(value, NULL, 10);
                taps[tap_count].selector = colon + 1;
                taps[tap_count].done = 0;
                tap_count++;
            }
            index++;
        } else if (strcmp(argument, "--virtual") == 0) {
            virtual_clock = 1;
        } else if (strcmp(argument, "--counters") == 0) {
            counters = 1;
        } else if (strcmp(argument, "--ua") == 0 && value) {
            ua = value;
            index++;
        } else if (strcmp(argument, "--size") == 0 && value) {
            float width = 0;
            float height = 0;
            if (sscanf(value, "%fx%f", &width, &height) == 2 && width > 0 && height > 0) {
                viewport_width = width;
                viewport_height = height;
                density = 1.0f;
            }
            index++;
        } else if (strcmp(argument, "--raster") == 0 && value) {
            raster_path = value;
            index++;
        } else if (strcmp(argument, "--fonts") == 0 && value) {
            font_directory = value;
            index++;
        } else if (strcmp(argument, "--summary") == 0) {
            summary = 1;
        } else if (strcmp(argument, "--script-cache") == 0 && value) {
            script_cache = value;
            index++;
        } else if (url_count < 64) {
            urls[url_count++] = argument;
        }
    }
    size_t prelude_length = 0;
    char *prelude = read_file(prelude_path, &prelude_length);
    if (!prelude) {
        fprintf(stderr, "no prelude at %s\n", prelude_path);
        return 2;
    }
    char directory[1024];
    const char *slash = strrchr(prelude_path, '/');
    snprintf(directory, sizeof directory, "%.*s", slash ? (int)(slash - prelude_path) : 1, slash ? prelude_path : ".");
    BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
    uint32_t module_count = 0;
    for (uint32_t index = 0; index < BROWSER_PRELUDE_MODULE_COUNT; index++) {
        char path[1200];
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
    host_platform_init(&host, virtual_clock);
    for (int index = 0; index < map_count; index++) {
        if (host_platform_load_map(&host, maps[index], fixtures) != 0)
            fprintf(stderr, "map %s unreadable\n", maps[index]);
    }
    host.fixtures_only = fixtures_only;
    host.log_requests = log_requests;
    char environment[1024];
    snprintf(environment, sizeof environment, "{\"userAgent\":\"Mozilla/5.0 (Linux; Android 16; Linux) AppleWebKit/537.36 (KHTML, like Gecko) "
                                      "Chrome/153.0.0.0 Mobile Safari/537.36\",\"languages\":[\"tr-TR\",\"tr\",\"en-US\",\"en\"],"
                                      "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,"
                                      "\"maxTouchPoints\":5,\"screenWidth\":%d,\"screenHeight\":%d,\"devicePixelRatio\":%g}",
             (int)viewport_width, (int)viewport_height, (double)density);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(&host);
    config.cache_directory = script_cache;
    config.engine_id = "site-probe";
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; Linux) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
    // What the Android skin tells a site with ua = honest (Browser.honestUserAgent), version aside.
    config.honest_user_agent = "Mozilla/5.0 (Android 16; Mobile) Browser/0.32";
    config.accept_language = "tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7";
    config.environment_json = environment;
    config.environment_length = strlen(environment);
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = viewport_width;
    config.viewport_height = viewport_height;
    config.device_pixel_ratio = density;
    Browser *browser = browser_create(&config);
    if (!browser) {
        fprintf(stderr, "browser_create failed\n");
        return 2;
    }
    host.browser = browser;
    if (ua) {
        char line[64];
        snprintf(line, sizeof line, "global ua %s", ua);
        browser_post_command(browser, "config.set", line, strlen(line));
        host_run_for(&host, 10);
    }
    for (int index = 0; index < url_count; index++) {
        int64_t started = host_now(&host);
        browser_post_navigate(browser, urls[index], strlen(urls[index]));
        int loaded = host_run_until_loaded(&host, 60000);
        uint32_t tab = browser_active_tab(browser);
        printf("==== %s -> %s (%s, load %lld ms%s)\n", urls[index], browser_tab_url(browser, tab), browser_tab_title(browser, tab),
               (long long)(host_now(&host) - started), loaded ? "" : ", not finished");
        int64_t run_start = host_now(&host);
        int64_t next_eval = eval_every;
        int64_t next_until = 0;
        for (;;) {
            int64_t elapsed = host_now(&host) - run_start;
            if (elapsed >= run_ms)
                break;
            for (int tap = 0; tap < tap_count; tap++) {
                if (taps[tap].done || elapsed < taps[tap].at)
                    continue;
                taps[tap].done = 1;
                char source[1024];
                snprintf(source, sizeof source,
                         "(function () { var e = document.querySelector('%s'); if (!e) return 'none'; var r = e.getBoundingClientRect();"
                         " return (r.left + r.width / 2) + ' ' + (r.top + r.height / 2); })()",
                         taps[tap].selector);
                JsResult box = browser_evaluate(browser, tab, source, strlen(source), "<probe>");
                printf("  [%lld ms] tap %s centre %s\n", (long long)elapsed, taps[tap].selector, box.text);
                float x = 0;
                float y = 0;
                if (sscanf(box.text, "%f %f", &x, &y) == 2)
                    browser_post_tap(browser, x, y, NULL);
                js_result_free(&box);
            }
            if (eval && eval_every > 0 && elapsed >= next_eval) {
                char label[32];
                snprintf(label, sizeof label, "%lld ms", (long long)elapsed);
                print_evaluation(browser, label, eval);
                next_eval += eval_every;
            }
            if (until && elapsed >= next_until) {
                if (is_true(browser, until))
                    break;
                next_until = elapsed + 100;
            }
            host_run_for(&host, 20);
        }
        size_t length = 0;
        const char *console = browser_tab_console(browser, tab, &length);
        printf("%.*s", (int)length, console);
        if (summary) {
            uint32_t errors = 0;
            for (size_t at = 0; at < length; at++) {
                int line_start = at == 0 || console[at - 1] == '\n';
                if (line_start && (strncmp(console + at, "Uncaught", 8) == 0 || strncmp(console + at, "[script not loaded", 18) == 0 ||
                                   strncmp(console + at, "[HTTP ", 6) == 0))
                    errors++;
            }
            size_t list_length = 0;
            const char *list = browser_layout(browser, tab, 412, &list_length);
            printf("[summary] %s | title=%s | final=%s | list=%zu | errors=%u | fetches=%llu\n", urls[index], browser_tab_title(browser, tab),
                   browser_tab_url(browser, tab), list ? list_length : 0, errors, (unsigned long long)host.counters.fetch_starts);
        }
        if (raster_path) {
            static TestFont font;
            if (!test_font_load(&font, font_directory)) {
                fprintf(stderr, "fonts missing in %s\n", font_directory);
                return 2;
            }
            static FontMetrics font_metrics;
            test_font_metrics(&font, &font_metrics);
            size_t list_length = 0;
            const char *list = browser_layout(browser, tab, viewport_width, &list_length);
            if (!list) {
                fprintf(stderr, "no display list\n");
                return 2;
            }
            float content_height;
            memcpy(&content_height, list + 12, sizeof content_height);
            float shown = content_height > viewport_height ? viewport_height : content_height;
            RasterTarget target;
            target.width = (int32_t)(viewport_width * density + 0.5f);
            target.height = (int32_t)(shown * density + 0.5f);
            target.stride = target.width;
            size_t pixel_count = (size_t)target.width * (size_t)target.height;
            uint32_t *pixels = calloc(4 + pixel_count, 4);
            target.pixels = pixels + 4;
            RasterView view = { density, 0, 0, 0xFFFFFFFFu };
            RasterPlatform raster_platform = { test_font_glyph, NULL, &font, NULL };
            RasterStats stats;
            Arena *raster_frame = arena_create(1 << 20);
            int whole = raster_draw(&target, &view, &raster_platform, list, list_length, raster_frame, &stats);
            uint32_t header[4] = { 0x41524742u, (uint32_t)target.width, (uint32_t)target.height, 0 };
            memcpy(&header[3], &density, sizeof density);
            memcpy(pixels, header, sizeof header);
            FILE *output = fopen(raster_path, "wb");
            if (output) {
                fwrite(pixels, 4, 4 + pixel_count, output);
                fclose(output);
            }
            printf("  [raster] %dx%d content %.0f px, %s, %u glyphs -> %s\n", target.width, target.height, content_height, whole ? "whole" : "BROKEN",
                   stats.glyphs, raster_path);
            arena_destroy(raster_frame);
            free(pixels);
            test_font_free(&font);
        }
        printf("  [presents] %llu, %llu fetches\n", (unsigned long long)host.counters.presents, (unsigned long long)host.counters.fetch_starts);
        if (eval)
            print_evaluation(browser, "end", eval);
    }
    if (counters) {
        BrowserCounters crossings;
        browser_counters(browser, &crossings);
        printf("  [crossings] posts %llu runs %llu platform calls %llu (fetches %llu, presents %llu, chromes %llu)\n",
               (unsigned long long)crossings.posts, (unsigned long long)crossings.runs, (unsigned long long)crossings.platform_calls,
               (unsigned long long)crossings.fetches, (unsigned long long)crossings.presents, (unsigned long long)crossings.chromes);
    }
    browser_destroy(browser);
    host_platform_destroy(&host);
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return 0;
}
