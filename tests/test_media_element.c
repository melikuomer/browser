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
#include "media_player.h"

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
                                        "h264-frag.mp4", "aac-frag.mp4", "vp9-opus.webm", "av1.webm", "hevc.mp4", "sine.mp3", "offscreen.html"};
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

// virtual_clock 0: the host's real clock (the #108 cases, which time what reaches the skin);
// threaded: Platform.media_threaded, the core's media thread.
static Browser *start_with(HostPlatform *host, int no_media, int virtual_clock, int threaded)
{
    host_platform_init(host, virtual_clock);
    host->no_media = no_media;
    host->media_threaded = threaded;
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

static Browser *start(HostPlatform *host, int no_media)
{
    return start_with(host, no_media, 1, 0);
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
           " /longest gap between ticks [0-9]+ ms/.test(t), /audio ran dry [0-9]+ times/.test(t), /\\([0-9]+ superseded, [0-9]+ late\\)/.test(t),"
           " /longest gap between pictures [0-9]+ ms/.test(t), /off \\(players tick on the core thread\\); [0-9]+ passes/.test(t),"
           " /other: [0-9]+, longest [0-9.]+ ms, p99 [0-9.]+ ms/.test(t)].join(' ')",
           "true true true true true true true true", 2000);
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
           "var p = document.querySelector('.row[data-name=platform]'); p ? [/decoders 0 open/.test(p.textContent),"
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

// ---- #108: the media thread -----------------------------------------------------------------------

typedef struct PictureStats {
    uint32_t shown;
    int64_t longest_gap_ms;   // between consecutive pictures, the window's edges counted as pictures
    int64_t worst_sync_ms;    // the largest |timestamp - audio clock| when a picture was handed over
    uint32_t sync_checked;
    int64_t first_pts_ms;
    int64_t last_pts_ms;
    uint32_t backwards;       // pictures older than the one before them
} PictureStats;

// What reached the skin in [from_ms, to_ms] of the host clock.
static PictureStats pictures_between(HostPlatform *host, int64_t from_ms, int64_t to_ms)
{
    PictureStats stats;
    memset(&stats, 0, sizeof stats);
    stats.first_pts_ms = -1;
    stats.last_pts_ms = -1;
    int64_t previous_at = from_ms;
    int64_t previous_pts = -1;
    pthread_mutex_lock(&host->lock);
    for (uint32_t index = 0; index < host->picture_count; index++) {
        const HostPicture *picture = &host->pictures[index];
        if (picture->at_ms < from_ms || picture->at_ms > to_ms)
            continue;
        stats.shown++;
        if (picture->at_ms - previous_at > stats.longest_gap_ms)
            stats.longest_gap_ms = picture->at_ms - previous_at;
        previous_at = picture->at_ms;
        if (stats.first_pts_ms < 0)
            stats.first_pts_ms = picture->pts_ms;
        if (previous_pts >= 0 && picture->pts_ms < previous_pts)
            stats.backwards++;
        previous_pts = picture->pts_ms;
        stats.last_pts_ms = picture->pts_ms;
        if (picture->audio_ms >= 0) {
            int64_t off = picture->pts_ms - picture->audio_ms;
            if (off < 0)
                off = -off;
            if (off > stats.worst_sync_ms)
                stats.worst_sync_ms = off;
            stats.sync_checked++;
        }
    }
    pthread_mutex_unlock(&host->lock);
    if (to_ms - previous_at > stats.longest_gap_ms)
        stats.longest_gap_ms = to_ms - previous_at;
    return stats;
}

static int64_t picture_count(HostPlatform *host)
{
    pthread_mutex_lock(&host->lock);
    int64_t count = host->picture_count;
    pthread_mutex_unlock(&host->lock);
    return count;
}

// element.html's 24 fps video plays on the real clock; once it has played 0.3 s, page script
// holds the core thread for a second (a busy loop in a timer, as YouTube's 904 ms run did). What
// reached the skin in that second, its first and last 100 ms left out.
static PictureStats stall_second(int threaded, int64_t *stall_ms)
{
    HostPlatform host;
    Browser *browser = start_with(&host, 0, 0, threaded);
    go(&host, "element.html");
    evaluate(browser, "var v = document.getElementById('v'); v.play(); 'ok'");
    until_value(&host, "v.currentTime > 0.3", "true", 5000);
    host.longest_run_start = 0;
    host.longest_run_end = 0;
    // 50 ms out, so it runs in the run loop's browser_run (timed there), not inside evaluate.
    evaluate(browser, "setTimeout(function () { var end = Date.now() + 1000; while (Date.now() < end) {} }, 50); 'ok'");
    host_run_for(&host, 1400);
    *stall_ms = host.longest_run_end - host.longest_run_start;
    PictureStats stats = pictures_between(&host, host.longest_run_start + 100, host.longest_run_end - 100);
    stop(&host);
    return stats;
}

// The stated bound (NOTES "#108"): one frame duration (24 fps: 41.7 ms) + 10 ms.
#define SYNC_BOUND_MS 52
// Two frames late, and a tick's slack: the longest a picture may stand while the clock runs.
#define GAP_BOUND_MS 100

static void threaded_stall_cases(void)
{
    char detail[512];
    int64_t inline_stall = 0;
    int64_t threaded_stall = 0;
    PictureStats inline_stats = stall_second(0, &inline_stall);
    PictureStats stats = stall_second(1, &threaded_stall);
    snprintf(detail, sizeof detail,
             "stalled %lld ms: inline (before #108) %u pictures, longest gap %lld ms; media thread %u pictures, longest gap %lld ms, "
             "worst A/V %lld ms over %u",
             (long long)threaded_stall, inline_stats.shown, (long long)inline_stats.longest_gap_ms, stats.shown, (long long)stats.longest_gap_ms,
             (long long)stats.worst_sync_ms, stats.sync_checked);
    printf("  (%s; inline stall %lld ms)\n", detail, (long long)inline_stall);
    // 800 ms at 24 fps is 19 pictures; 15 leaves room for a loaded machine.
    check(threaded_stall >= 900 && stats.shown >= 15, "stall_pictures_keep_coming", detail);
    check(threaded_stall >= 900 && stats.longest_gap_ms <= GAP_BOUND_MS, "stall_longest_picture_gap", detail);
    check(stats.sync_checked >= 15 && stats.worst_sync_ms <= SYNC_BOUND_MS, "stall_av_sync_within_bound", detail);
}

static void threaded_switch_cases(void)
{
    char detail[512];
    HostPlatform host;
    Browser *browser = start_with(&host, 0, 0, 1);
    go(&host, "element.html");
    evaluate(browser, "var v = document.getElementById('v'); v.play(); 'ok'");
    until_value(&host, "v.currentTime > 0.5", "true", 5000);
    // A seek while playing: nothing from before the target reaches the skin once seeked fired.
    evaluate(browser, "log.length = 0; v.currentTime = 1.5; 'ok'");
    expect(&host, "threaded_seek_events", "events().indexOf('seeking,timeupdate,seeked') == 0", "true", 3000);
    int64_t seeked_at = host_now(&host);
    host_run_for(&host, 300);
    PictureStats after_seek = pictures_between(&host, seeked_at, host_now(&host));
    snprintf(detail, sizeof detail, "after seeked: %u pictures, pts %lld..%lld ms, %u backwards", after_seek.shown, (long long)after_seek.first_pts_ms,
             (long long)after_seek.last_pts_ms, after_seek.backwards);
    check(after_seek.shown > 0 && after_seek.first_pts_ms >= 1500 - 42 && after_seek.backwards == 0, "threaded_seek_shows_nothing_older", detail);
    // A new source in the playing element (an ad, then the video): the old one's pictures stop.
    evaluate(browser, "v.src = 'vp9-opus.webm'; v.play(); 'ok'");
    int64_t switched_at = host_now(&host);
    expect(&host, "threaded_switch_plays", "v.currentTime > 0.5 && /vp9-opus/.test(v.currentSrc)", "true", 5000);
    PictureStats after_switch = pictures_between(&host, switched_at, host_now(&host));
    snprintf(detail, sizeof detail, "after the switch: %u pictures, pts %lld..%lld ms, %u backwards", after_switch.shown,
             (long long)after_switch.first_pts_ms, (long long)after_switch.last_pts_ms, after_switch.backwards);
    check(after_switch.shown > 5 && after_switch.first_pts_ms < 300 && after_switch.backwards == 0, "threaded_switch_old_pictures_stop", detail);
    // The media thread's events reach the page with no script asking (a skin calls nothing but
    // browser_run): timeupdate's listener runs on time while the run loop alone turns.
    evaluate(browser, "window.stamps = []; v.addEventListener('timeupdate', function () { stamps.push(performance.now()); }); 'ok'");
    host_run_for(&host, 1500);
    snprintf(detail, sizeof detail, "%s", evaluate(browser, "stamps.length + ' timeupdates, spread ' + (stamps.length > 1 ? (stamps[stamps.length - 1] - stamps[0]).toFixed(0) : 0) + ' ms'"));
    check(atoi(detail) >= 4 && strstr(detail, "spread ") && atoi(strstr(detail, "spread ") + 7) >= 750, "threaded_events_reach_the_page_on_time", detail);
    // Pause stops the pictures; play resumes them (from 0.2 s, clear of the end the run above reached).
    evaluate(browser, "v.currentTime = 0.2; v.play(); 'ok'");
    until_value(&host, "v.currentTime > 0.3 && !v.seeking", "true", 5000);
    evaluate(browser, "v.pause(); 'ok'");
    host_run_for(&host, 100);
    int64_t before_pause = picture_count(&host);
    host_run_for(&host, 400);
    int64_t during_pause = picture_count(&host) - before_pause;
    evaluate(browser, "window.resumedAt = v.currentTime; v.play(); 'ok'");
    until_value(&host, "v.currentTime > resumedAt + 0.3", "true", 5000);
    int64_t after_play = picture_count(&host) - before_pause - during_pause;
    snprintf(detail, sizeof detail, "while paused %lld pictures, after play %lld", (long long)during_pause, (long long)after_play);
    check(during_pause == 0 && after_play >= 5, "threaded_pause_play", detail);
    // about:media says who ticks.
    browser_post_navigate(browser, "about:media", 11);
    host_run_until_loaded(&host, 5000);
    expect(&host, "about_media_threaded", "/on \\(players tick off the core thread\\); [0-9]+ passes/.test(document.body.textContent)",
           "true", 2000);
    stop(&host);
}

// A 30 MB append while the video plays: a due picture waits at most GAP_BOUND_MS for the core
// thread's hold of the media lock (the coordinator's case on #108). Inline (threaded 0) is
// today's behaviour, reported, not checked: the picture waits for the whole append.
static void threaded_mse_cases(int threaded)
{
    char detail[600];
    HostPlatform host;
    Browser *browser = start_with(&host, 0, 0, threaded);
    go(&host, "blank.html");
    evaluate(browser,
             "var ms = new MediaSource(); var v = document.createElement('video'); v.muted = true; document.body.appendChild(v);"
             " window.stage = 'open';"
             " ms.addEventListener('sourceopen', function () {"
             "   var sb = window.sb = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d400b\"');"
             "   fetch('h264-frag.mp4').then(function (r) { return r.arrayBuffer(); }).then(function (bytes) {"
             "     window.frag = new Uint8Array(bytes); sb.appendBuffer(bytes);"
             "     sb.addEventListener('updateend', function once() { sb.removeEventListener('updateend', once); stage = 'h264'; v.play(); }); });"
             " });"
             " v.src = URL.createObjectURL(ms); 'ok'");
    expect(&host, threaded ? "threaded_mse_plays" : "inline_mse_plays", "stage + ' ' + (v.currentTime > 0.2)", "h264 true", 5000);
    // 30 MB in one append: the fixture's media part (after its init segment) repeated, in sequence
    // mode so the copies follow one another. Built in a timer, so the build and the append run in
    // the run loop's browser_run calls and not inside evaluate.
    evaluate(browser,
             "setTimeout(function () {"
             " var start = 0; for (var i = 0; i + 8 <= frag.length; i++) { if (frag[i + 4] == 0x6d && frag[i + 5] == 0x6f && frag[i + 6] == 0x6f &&"
             " frag[i + 7] == 0x66) { start = i; break; } }"
             " var part = frag.subarray(start); var copies = Math.ceil(30e6 / part.length); var huge = new Uint8Array(part.length * copies);"
             " for (var c = 0; c < copies; c++) huge.set(part, c * part.length); window.hugeLength = huge.length;"
             " sb.mode = 'sequence'; sb.appendBuffer(frag.subarray(0, start));"
             " sb.addEventListener('updateend', function once() { sb.removeEventListener('updateend', once);"
             "   window.appendFrom = performance.now(); sb.appendBuffer(huge);"
             "   sb.addEventListener('updateend', function done() { sb.removeEventListener('updateend', done); stage = 'huge';"
             "     window.appendTook = performance.now() - appendFrom; }); }); }, 50); 'ok'");
    expect(&host, threaded ? "threaded_mse_huge_appended" : "inline_mse_huge_appended", "stage", "huge", 30000);
    // performance.now() against the host clock, to find the append's span in host time.
    int64_t host_before = host_now(&host);
    double page_now = atof(evaluate(browser, "performance.now()"));
    int64_t offset = host_before - (int64_t)page_now;
    double from = atof(evaluate(browser, "appendFrom"));
    double took = atof(evaluate(browser, "appendTook"));
    PictureStats during = pictures_between(&host, offset + (int64_t)from, offset + (int64_t)(from + took));
    MediaRuntimeReport runtime;
    js_tab_media_runtime(browser_tab_js(browser, browser_active_tab(browser)), &runtime, 1);
    snprintf(detail, sizeof detail,
             "%s: %s bytes appended in %.0f ms (append task to updateend); pictures in that span %u, longest gap %lld ms; core holds of the "
             "media lock: append %llu, longest %.1f ms, p99 %.1f ms; other longest %.1f ms",
             threaded ? "media thread" : "inline", evaluate(browser, "hugeLength"), took, during.shown, (long long)during.longest_gap_ms,
             (unsigned long long)runtime.holds[0].count, (double)runtime.holds[0].longest_us / 1000.0, (double)runtime.holds[0].p99_us / 1000.0,
             (double)runtime.holds[4].longest_us / 1000.0);
    printf("  (%s)\n", detail);
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
    // Sanitized builds run several times slower: the races are what they check here, not the time.
    (void)threaded;
#else
    if (threaded)
        check(during.longest_gap_ms <= GAP_BOUND_MS && runtime.holds[0].longest_us <= GAP_BOUND_MS * 1000, "threaded_huge_append_keeps_pictures",
              detail);
#endif
    stop(&host);
}

// An MSE representation switch on the media thread: a new init segment whose configuration
// differs (the SPS's last byte changed: the fake decoder decodes anything) and the media after it
// at the old one's end (offset 2 s: the fixture's first frame is at 83 ms, its last ends at 2.083 s). The decoder reopens where the configuration changes; pictures keep coming
// across it, never an older one after a newer one. The reopen itself costs the pictures the old
// decoder still held (it is closed, not drained: pre-existing, NOTES "#108"), the same inline and
// threaded, so the gap there is reported against inline's rather than held to GAP_BOUND_MS.
static int64_t inline_switch_gap_ms = -1;

static void threaded_mse_switch_cases(int threaded)
{
    char detail[512];
    HostPlatform host;
    Browser *browser = start_with(&host, 0, 0, threaded);
    go(&host, "blank.html");
    evaluate(browser,
             "var ms = new MediaSource(); var v = document.createElement('video'); v.muted = true; document.body.appendChild(v);"
             " window.stage = 'open';"
             " ms.addEventListener('sourceopen', function () {"
             "   var sb = window.sb = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d400b\"');"
             "   fetch('h264-frag.mp4').then(function (r) { return r.arrayBuffer(); }).then(function (bytes) {"
             "     window.frag = new Uint8Array(bytes); sb.appendBuffer(bytes);"
             "     sb.addEventListener('updateend', function once() { sb.removeEventListener('updateend', once); stage = 'h264'; v.play(); }); });"
             " });"
             " v.src = URL.createObjectURL(ms); 'ok'");
    expect(&host, "threaded_switch_mse_plays", "stage + ' ' + (v.currentTime > 0.2)", "h264 true", 5000);
    uint64_t opened_before = host.media.decoders_opened;
    int64_t switch_from = host_now(&host);
    evaluate(browser,
             "var start = 0; for (var i = 0; i + 8 <= frag.length; i++) { if (frag[i + 4] == 0x6d && frag[i + 5] == 0x6f && frag[i + 6] == 0x6f &&"
             " frag[i + 7] == 0x66) { start = i; break; } }"
             " var init = frag.slice(0, start); var at = -1; for (var i = 0; i + 4 <= init.length; i++) { if (init[i] == 0x61 && init[i + 1] == 0x76 &&"
             " init[i + 2] == 0x63 && init[i + 3] == 0x43) { at = i; break; } }"
             " var spsLength = init[at + 10] << 8 | init[at + 11]; init[at + 12 + spsLength - 1] ^= 1; window.switchAt = at;"
             " sb.timestampOffset = 2; sb.appendBuffer(init);"
             " sb.addEventListener('updateend', function once() { sb.removeEventListener('updateend', once); sb.appendBuffer(frag.subarray(start));"
             "   sb.addEventListener('updateend', function done() { sb.removeEventListener('updateend', done); stage = 'switched'; }); }); 'ok'");
    expect(&host, "threaded_switch_mse_appended", "stage + ' ' + (switchAt > 0) + ' ' + sb.buffered.length + ' ' + sb.buffered.end(0).toFixed(3)", "switched true 1 4.083", 5000);
    expect(&host, "threaded_switch_mse_plays_on", "v.currentTime > 2.6", "true", 6000);
    PictureStats across = pictures_between(&host, switch_from, host_now(&host));
    snprintf(detail, sizeof detail, "across the switch: %u pictures, pts %lld..%lld ms, longest gap %lld ms, %u backwards; decoders opened %llu -> %llu",
             across.shown, (long long)across.first_pts_ms, (long long)across.last_pts_ms, (long long)across.longest_gap_ms, across.backwards,
             (unsigned long long)opened_before, (unsigned long long)host.media.decoders_opened);
    printf("  (%s: %s)\n", threaded ? "media thread" : "inline", detail);
    if (!threaded)
        inline_switch_gap_ms = across.longest_gap_ms;
    check(across.last_pts_ms > 2500 && across.backwards == 0 && host.media.decoders_opened == opened_before + 1 &&
              (!threaded || across.longest_gap_ms <= inline_switch_gap_ms + GAP_BOUND_MS),
          threaded ? "threaded_switch_mse_reopens_once" : "inline_switch_mse_reopens_once", detail);
    stop(&host);
}

// Decoders the fake platform holds open right now.
static uint64_t open_decoders(const HostPlatform *host)
{
    return host->media.decoders_opened - host->media.decoders_closed;
}

// #127, video.offscreen.pause: a muted autoplay video off screen is paused (the page sees pause) and its
// decoders closed; scrolled into view it plays again (the page sees play); with the setting off it just plays.
// offscreen.html: #top in view, #v 3000 px further down; the viewport is 780 px tall.
static void offscreen_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, 0);
    go(&host, "offscreen.html");
    expect(&host, "offscreen_muted_autoplay_pauses",
           "var v = document.getElementById('v'), t = document.getElementById('top');"
           " [t.paused, v.paused, /play,.*pause/.test(events())].join(' ')", "false true true", 3000);
    host_run_for(&host, 500);
    char detail[256];
    snprintf(detail, sizeof detail, "open decoders %llu (opened %llu, closed %llu)", (unsigned long long)open_decoders(&host),
             (unsigned long long)host.media.decoders_opened, (unsigned long long)host.media.decoders_closed);
    // #top keeps its video and audio decoders; #v's are closed.
    check(open_decoders(&host) == 2, "offscreen_pause_frees_its_decoders", detail);
    expect(&host, "offscreen_paused_position_holds", "var at = v.currentTime; String(at < 2)", "true", 100);
    browser_post_viewport(browser, 412, 780, 0, 2900, 2);
    expect(&host, "scrolled_into_view_resumes", "[v.paused, events().split(',').slice(-3).indexOf('play') >= 0].join(' ')", "false true", 3000);
    host_run_for(&host, 500);
    // Now #top is the one off screen: #v's two decoders are the open ones.
    expect(&host, "first_video_now_off_screen_pauses", "[t.paused, v.paused, v.currentTime > 0].join(' ')", "true false true", 1000);
    snprintf(detail, sizeof detail, "open decoders %llu", (unsigned long long)open_decoders(&host));
    check(open_decoders(&host) == 2, "resumed_video_decodes_again", detail);
    // A pause the page asked for is the page's: scrolling away and back does not undo it.
    evaluate(browser, "v.pause(); 'ok'");
    browser_post_viewport(browser, 412, 780, 0, 0, 2);
    host_run_for(&host, 600);
    browser_post_viewport(browser, 412, 780, 0, 2900, 2);
    expect(&host, "page_pause_not_undone", "String(v.paused)", "true", 600);
    browser_post_viewport(browser, 412, 780, 0, 0, 2);
    const char *off = "global video.offscreen.pause off";
    browser_post_command(browser, "config.set", off, strlen(off));
    host_run_for(&host, 50);
    go(&host, "offscreen.html");
    expect(&host, "setting_off_leaves_it_playing", "var v = document.getElementById('v'); [v.paused, v.currentTime > 0].join(' ')", "false true", 3000);
    host_run_for(&host, 800);
    expect(&host, "setting_off_still_playing", "[v.paused, /pause/.test(events())].join(' ')", "false false", 100);
    snprintf(detail, sizeof detail, "open decoders %llu", (unsigned long long)open_decoders(&host));
    check(open_decoders(&host) == 4, "setting_off_keeps_decoders", detail);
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
    offscreen_cases();
    source_cases();
    audio_cases();
    volume_cases();
    controls_cases();
    no_decoder_cases();
    mse_cases();
    threaded_stall_cases();
    threaded_switch_cases();
    threaded_mse_switch_cases(0);
    threaded_mse_switch_cases(1);
    threaded_mse_cases(0);
    threaded_mse_cases(1);
    return check_summary("media_element");
}
