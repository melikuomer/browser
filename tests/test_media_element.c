// The media element through the whole core (#89): pages on the host platform (fixture network,
// virtual clock, media_fake.c decoders and sink), checked from the page's own JavaScript and
// from what the platform was handed (frames, sinks, decoders opened and closed).
//   test_media_element <fixtures dir> <prelude.js>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser.h"
#include "check.h"
#include "host_platform.h"

static const char *fixtures;
static char *prelude;
static size_t prelude_length;
static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
static uint32_t module_count;

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    bytes[got] = 0;
    *length = got;
    return bytes;
}

static void add_media_fixtures(HostPlatform *host)
{
    static const char *const names[] = {"element.html", "sources.html", "blank.html", "watch.js", "h264-aac.mp4", "h264-aac-faststart.mp4",
                                        "h264-frag.mp4", "aac-frag.mp4", "vp9-opus.webm", "av1.webm", "hevc.mp4", "sine.mp3"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        char url[256];
        char path[1024];
        snprintf(url, sizeof url, "http://media.test/%s", names[index]);
        snprintf(path, sizeof path, "%s/media/%s", fixtures, names[index]);
        host_platform_add_fixture(host, url, path);
    }
    // An HTML file served where a video is expected: bytes no demuxer takes.
    char path[1024];
    snprintf(path, sizeof path, "%s/media/blank.html", fixtures);
    host_platform_add_fixture(host, "http://media.test/not-media.mp4", path);
    host->fixtures_only = 1;
}

static Browser *start(HostPlatform *host, int no_media)
{
    host_platform_init(host, 1);
    host->no_media = no_media;
    add_media_fixtures(host);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.user_agent = "Mozilla/5.0 (test)";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 2;
    Browser *browser = browser_create(&config);
    host->browser = browser;
    return browser;
}

static void stop(HostPlatform *host)
{
    browser_destroy(host->browser);
    host_platform_destroy(host);
}

static const char *evaluate(Browser *browser, const char *source)
{
    static char text[8192];
    JsResult result = browser_evaluate(browser, browser_active_tab(browser), source, strlen(source), "<test>");
    snprintf(text, sizeof text, "%s%s", result.is_exception ? "threw " : "", result.text ? result.text : "");
    js_result_free(&result);
    return text;
}

static void go(HostPlatform *host, const char *page)
{
    char url[256];
    snprintf(url, sizeof url, "http://media.test/%s", page);
    browser_post_navigate(host->browser, url, strlen(url));
    host_run_until_loaded(host, 10000);
}

// Runs the virtual clock until expression evaluates to expected (or timeout_ms passes).
static int until_value(HostPlatform *host, const char *expression, const char *expected, int64_t timeout_ms)
{
    int64_t until = host_now(host) + timeout_ms;
    while (host_now(host) < until && strcmp(evaluate(host->browser, expression), expected) != 0)
        host_run_for(host, 20);
    return strcmp(evaluate(host->browser, expression), expected) == 0;
}

static void expect(HostPlatform *host, const char *name, const char *expression, const char *expected, int64_t timeout_ms)
{
    int got = until_value(host, expression, expected, timeout_ms);
    char detail[8400];
    snprintf(detail, sizeof detail, "%s -> %s (wanted %s)", expression, evaluate(host->browser, expression), expected);
    check(got, name, got ? NULL : detail);
}

static void progressive_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0);
    go(&host, "element.html");
    // HTML's media data processing steps: durationchange, resize and loadedmetadata at
    // metadata, then the ready-state ladder. preload=auto with the whole file here: up to
    // HAVE_ENOUGH_DATA.
    expect(&host, "parsed_video_event_sequence", "events()", "loadstart,durationchange,resize,loadedmetadata,loadeddata,canplay,canplaythrough",
           5000);
    expect(&host, "metadata_attributes",
           "var v = document.getElementById('v'); [v.duration.toFixed(2), v.videoWidth, v.videoHeight, v.readyState, v.networkState, v.paused,"
           " v.buffered.length, v.buffered.start(0).toFixed(2), v.buffered.end(0).toFixed(2), /h264-aac\\.mp4$/.test(v.currentSrc), v.muted,"
           " v.currentTime].join(' ')",
           "2.00 160 120 4 1 true 1 0.00 2.00 true true 0", 1000);
    expect(&host, "progress_seen", "log.indexOf('progress') >= 0 && log.indexOf('suspend') >= 0", "true", 1000);
    // Muted autoplay-style play(): the promise resolves, play and playing fire; the file plays
    // to its end on the virtual clock, then pause and ended (HTML's "reached the end").
    evaluate(browser, "window.played = 'pending'; v.play().then(function () { played = 'resolved'; }, function (e) { played = e.name; }); 'ok'");
    expect(&host, "play_promise_resolves", "played", "resolved", 1000);
    expect(&host, "plays_to_the_end", "[v.ended, v.paused, v.currentTime.toFixed(2)].join(' ')", "true true 2.00", 4000);
    expect(&host, "event_sequence_through_end", "events()",
           "loadstart,durationchange,resize,loadedmetadata,loadeddata,canplay,canplaythrough,play,playing,timeupdate,pause,ended", 1000);
    char detail[256];
    snprintf(detail, sizeof detail, "video_frame calls %llu, surface %u %ux%u", (unsigned long long)host.counters.video_frames, host.last_surface,
             host.last_frame_width, host.last_frame_height);
    // 48 frames in the file; every one decoded, and shown or (virtual clock steps) skipped.
    check(host.counters.video_frames >= 24 && host.last_frame_width == 160 && host.last_frame_height == 120, "frames_reach_the_skin", detail);
    // #91: the video decoder is told the element's surface, so a platform that decodes straight
    // into the skin's view (MediaCodec on a SurfaceTexture) knows which view it draws.
    snprintf(detail, sizeof detail, "decoder opened for surface %u, frames went to surface %u", host.last_decoder_surface, host.last_surface);
    check(host.last_surface != 0 && host.last_decoder_surface == host.last_surface, "video_decoder_knows_its_surface", detail);
    expect(&host, "playback_quality", "var q = v.getVideoPlaybackQuality(); [q.totalVideoFrames, q.corruptedVideoFrames].join(' ')", "48 0", 1000);
    snprintf(detail, sizeof detail, "sinks %llu, frames written %llu", (unsigned long long)host.media.sinks_opened,
             (unsigned long long)host.media.frames_written);
    // Muted audio still runs the sink (silence): the audio clock drives playback.
    check(host.media.sinks_opened >= 1 && host.media.frames_written >= 2 * 48000 * 9 / 10, "audio_sink_drives_the_clock", detail);
    // Seeking: seeking, timeupdate, seeked; the position is where it was asked.
    evaluate(browser, "log.length = 0; v.currentTime = 1; 'ok'");
    expect(&host, "seek_events", "events()", "seeking,timeupdate,seeked", 2000);
    expect(&host, "seek_position", "[v.currentTime, v.seeking, v.ended].join(' ')", "1 false false", 1000);
    // loop: reaching the end seeks back to the start and keeps playing.
    evaluate(browser, "v.loop = true; log.length = 0; v.currentTime = 1.8; v.play(); 'ok'");
    expect(&host, "loop_seeks_to_start", "[log.indexOf('seeking') >= 0, v.ended, v.paused, v.currentTime < 1.5].join(' ')", "true false false true",
           3000);
    evaluate(browser, "v.pause(); 'ok'");
    // Unmuted play() with no user gesture on the page: NotAllowedError (the autoplay policy).
    evaluate(browser, "var a = document.createElement('video'); a.src = 'h264-aac.mp4'; window.unmuted = 'pending';"
                      " a.play().then(function () { unmuted = 'resolved'; }, function (e) { unmuted = e.name; }); 'ok'");
    expect(&host, "unmuted_play_without_gesture_rejects", "unmuted", "NotAllowedError", 2000);
    // canPlayType from the platform's decoders (the fake decodes every family we demux).
    expect(&host, "can_play_type",
           "[v.canPlayType('video/mp4'), v.canPlayType('video/mp4; codecs=\"avc1.42E01E, mp4a.40.2\"'), v.canPlayType('video/ogg'),"
           " v.canPlayType('video/webm; codecs=\"vp9, opus\"')].join(',')",
           "maybe,probably,,probably", 1000);
    // A file that is not media, and one that is not there: MEDIA_ERR_SRC_NOT_SUPPORTED.
    evaluate(browser, "window.errors = []; ['not-media.mp4', 'missing.mp4'].forEach(function (name) { var e = document.createElement('video');"
                      " e.onerror = function () { errors.push(name + ' ' + e.error.code + ' ' + e.networkState); }; e.src = name; }); 'ok'");
    expect(&host, "errors_not_media_and_missing", "errors.sort().join(',')", "missing.mp4 4 3,not-media.mp4 4 3", 3000);
    // about:media over this page: the element, its state, buffered range, decoders and frames.
    browser_post_navigate(browser, "about:media", 11);
    host_run_until_loaded(&host, 5000);
    expect(&host, "about_media_lists_the_element",
           "var t = document.body.textContent; [/h264-aac\\.mp4/.test(t), /HAVE_ENOUGH_DATA/.test(t), /avc1\\.64000b/.test(t), /mp4a\\.40\\.2/.test(t),"
           " /[0-9]+ decoded/.test(t)].join(' ')",
           "true true true true true", 2000);
    // #99: the core thread's pace and the player's: what the owner reads while playback is stuck.
    expect(&host, "about_media_shows_the_pace",
           "var t = document.body.textContent; [/longest run [0-9]+ ms; [0-9]+ runs over 100 ms/.test(t), /clock (running|stopped), moved [0-9]+ ms ago/.test(t),"
           " /longest gap between ticks [0-9]+ ms/.test(t), /audio ran dry [0-9]+ times/.test(t), /\\([0-9]+ superseded\\)/.test(t)].join(' ')",
           "true true true true true", 2000);
    go(&host, "element.html");
    // Leaving the page ends every media resource: decoders and sinks closed, surfaces given back.
    uint64_t opened = host.media.decoders_opened;
    go(&host, "blank.html");
    snprintf(detail, sizeof detail, "decoders %llu opened %llu closed, sinks %llu opened %llu closed, surfaces gone %llu",
             (unsigned long long)opened, (unsigned long long)host.media.decoders_closed, (unsigned long long)host.media.sinks_opened,
             (unsigned long long)host.media.sinks_closed, (unsigned long long)host.counters.surfaces_gone);
    check(opened > 0 && host.media.decoders_closed == host.media.decoders_opened && host.media.sinks_closed == host.media.sinks_opened &&
              host.counters.surfaces_gone >= 1,
          "navigation_ends_media_resources", detail);
    // #91: about:media carries the platform's own counts, the phone's leak check: nothing open
    // once the page with the video is gone.
    browser_post_navigate(browser, "about:media", 11);
    host_run_until_loaded(&host, 5000);
    expect(&host, "about_media_platform_counts",
           "var p = document.getElementById('media-platform'); p ? [/decoders 0 open/.test(p.textContent),"
           " /audio sinks 0 open/.test(p.textContent), /\\(([1-9][0-9]*) opened, \\1 closed\\)/.test(p.textContent)].join(' ') : 'no line'",
           "true true true", 2000);
    stop(&host);
}

static void source_cases(void)
{
    HostPlatform host;
    start(&host, 0);
    go(&host, "sources.html");
    // <source> children in order: the ogg one is skipped by type, the webm one plays.
    expect(&host, "source_children_selection",
           "var v = document.getElementById('v'); [/vp9-opus\\.webm$/.test(v.currentSrc), v.readyState, v.videoWidth].join(' ')", "true 4 160",
           5000);
    stop(&host);
}

static void audio_cases(void)
{
    // new Audio(url) on an MP3: metadata from its frames, plays muted to its end on the sink's clock.
    HostPlatform host;
    Browser *browser = start(&host, 0);
    go(&host, "blank.html");
    evaluate(browser, "var a = new Audio('sine.mp3'); a.muted = true; watch(a); window.done = ''; a.onended = function () { done = 'ended'; };"
                      " a.play(); 'ok'");
    expect(&host, "mp3_audio_plays_to_its_end", "[done, a.duration.toFixed(2) === a.currentTime.toFixed(2), a.duration > 0.9].join(' ')",
           "ended true true", 4000);
    expect(&host, "audio_element_has_no_video_size", "[a instanceof HTMLAudioElement, a.preload, typeof a.videoWidth].join(' ')", "true auto undefined",
           500);
    stop(&host);
}

// #99: a sink that holds seconds of PCM (the phone's ring) applies the volume itself: the core
// tells it (Platform.audio_volume) instead of scaling what it writes, so a mute is heard at once.
static float told_gain = -1;
static int volume_calls;

static void recording_volume(void *context, uint64_t sink, float gain)
{
    (void)context;
    (void)sink;
    told_gain = gain;
    volume_calls++;
}

static void volume_cases(void)
{
    HostPlatform host;
    host_platform_init(&host, 1);
    add_media_fixtures(&host);
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(&host);
    config.platform.audio_volume = recording_volume;
    config.user_agent = "Mozilla/5.0 (test)";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 2;
    Browser *browser = browser_create(&config);
    host.browser = browser;
    go(&host, "blank.html");
    evaluate(browser, "var a = new Audio('sine.mp3'); a.muted = true; a.loop = true; a.play(); 'ok'");
    expect(&host, "muted_audio_plays", "a.currentTime > 0.1", "true", 3000);
    char detail[160];
    snprintf(detail, sizeof detail, "gain %.2f after %d calls", (double)told_gain, volume_calls);
    check(volume_calls >= 1 && told_gain == 0.0f, "sink_told_muted", detail);
    evaluate(browser, "a.muted = false; a.volume = 0.5; 'ok'");
    host_run_for(&host, 200);
    snprintf(detail, sizeof detail, "gain %.2f after %d calls", (double)told_gain, volume_calls);
    check(told_gain == 0.5f, "sink_told_new_volume", detail);
    int calls = volume_calls;
    host_run_for(&host, 500);
    snprintf(detail, sizeof detail, "%d calls in 500 ms with no change", volume_calls - calls);
    check(volume_calls == calls, "sink_told_only_on_change", detail);
    stop(&host);
}

static void controls_cases(void)
{
    // A tap on a <video controls> plays it, unmuted: the tap is the user gesture. A second tap
    // pauses it.
    HostPlatform host;
    Browser *browser = start(&host, 0);
    go(&host, "blank.html");
    evaluate(browser, "document.body.style.margin = '0'; var c = document.createElement('video'); c.controls = true; c.src = 'h264-aac.mp4';"
                      " document.body.appendChild(c); watch(c); 'ok'");
    expect(&host, "controls_video_ready", "c.readyState", "4", 3000);
    browser_post_tap(browser, 40, 40, NULL);
    expect(&host, "tap_on_controls_plays_unmuted", "[c.paused, c.muted, events().indexOf('play') >= 0].join(' ')", "false false true", 2000);
    browser_post_tap(browser, 40, 40, NULL);
    expect(&host, "second_tap_pauses", "c.paused", "true", 2000);
    stop(&host);
}

static void no_decoder_cases(void)
{
    // A platform with no decoders (the phone today): honest answers, and a <video> errors out.
    HostPlatform host;
    start(&host, 1);
    go(&host, "element.html");
    expect(&host, "no_decoders_can_play_type",
           "[document.createElement('video').canPlayType('video/mp4'), MediaSource.isTypeSupported('video/webm; codecs=\"vp9\"')].join(',')",
           ",false", 1000);
    expect(&host, "no_decoders_element_errors", "var v = document.getElementById('v'); v.error ? v.error.code : 'none'", "4", 3000);
    stop(&host);
}

static void mse_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0);
    go(&host, "blank.html");
    expect(&host, "is_type_supported",
           "[MediaSource.isTypeSupported('video/mp4; codecs=\"avc1.4d400b\"'), MediaSource.isTypeSupported('video/webm; codecs=\"vp9\"'),"
           " MediaSource.isTypeSupported('video/ogg'), MediaSource.isTypeSupported('video/mp4; codecs=\"avc1.42E01\"')].join(',')",
           "true,true,false,false", 1000);
    evaluate(browser,
             "var ms = new MediaSource(); var v = document.createElement('video'); v.muted = true; document.body.appendChild(v); watch(v);"
             " window.mse = []; ms.addEventListener('sourceopen', function () {"
             "   mse.push('sourceopen ' + ms.readyState + ' ' + isNaN(ms.duration));"
             "   var sb = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d400b\"');"
             "   sb.addEventListener('updatestart', function () { mse.push('updatestart ' + sb.updating); });"
             "   sb.addEventListener('updateend', function () {"
             "     mse.push('updateend ' + sb.updating + ' ' + sb.buffered.length + ' ' + sb.buffered.end(0).toFixed(3) + ' ' + ms.duration.toFixed(3));"
             "     ms.endOfStream(); });"
             "   fetch('h264-frag.mp4').then(function (r) { return r.arrayBuffer(); }).then(function (bytes) { sb.appendBuffer(bytes);"
             "     mse.push('appended ' + sb.updating); });"
             " });"
             " ms.addEventListener('sourceended', function () { mse.push('sourceended ' + ms.readyState); });"
             " v.src = URL.createObjectURL(ms); 'ok'");
    // The fixture's init segment has no duration (mvhd 0, no mehd): +Infinity until endOfStream
    // sets the highest end (MSE: the init segment's duration, else positive Infinity).
    expect(&host, "mse_open_append_end", "mse.join(',')",
           "sourceopen open true,appended true,updatestart true,updateend false 1 2.083 Infinity,sourceended ended", 5000);
    expect(&host, "mse_element_ready", "[v.readyState, v.duration.toFixed(3), v.buffered.end(0).toFixed(3)].join(' ')", "4 2.083 2.083", 2000);
    evaluate(browser, "v.play(); 'ok'");
    expect(&host, "mse_plays_to_the_end", "[v.ended, v.currentTime.toFixed(3)].join(' ')", "true 2.083", 4000);
    // Errors the IDL throws: a type nobody decodes, appending while updating, a removed buffer.
    expect(&host, "mse_add_source_buffer_unsupported",
           "var m2 = new MediaSource(); var v2 = document.createElement('video'); v2.src = URL.createObjectURL(m2); window.thrown = '';"
           " m2.onsourceopen = function () { try { m2.addSourceBuffer('video/ogg'); } catch (e) { thrown = e.name; } }; 'ok'",
           "ok", 100);
    expect(&host, "mse_not_supported_error", "thrown", "NotSupportedError", 2000);
    stop(&host);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    prelude = read_file(prelude_path, &prelude_length);
    if (!prelude) {
        fprintf(stderr, "cannot read %s\n", prelude_path);
        return 2;
    }
    char directory[1024];
    snprintf(directory, sizeof directory, "%s", prelude_path);
    char *slash = strrchr(directory, '/');
    if (slash)
        *slash = 0;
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
    progressive_cases();
    source_cases();
    audio_cases();
    volume_cases();
    controls_cases();
    no_decoder_cases();
    mse_cases();
    return check_summary("media_element");
}
