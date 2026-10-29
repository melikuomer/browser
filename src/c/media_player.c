// The media element and MSE objects in C (#89); media_player.h has the lifetimes, NOTES.md
// "#89" the design (the clock, the A/V sync policy, the caps).
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "media_player.h"
#include "platform.h"

// ---- limits and policy, stated once --------------------------------------------------------------

#define PLAYERS_PER_PAGE 64
#define SOURCES_PER_PAGE 1024          // MediaSource objects a page may make (test pages make dozens)
#define SOURCE_BUFFERS_PER_SOURCE 4
#define PROGRESSIVE_CAP ((size_t)64 << 20)
// Samples fed and not answered. A hardware H.264 decoder may hold a whole DPB (16 frames when
// the stream's VUI does not say how much it reorders) before its first output, so a cap below
// that never sees one (#91); the platform's own input queue is the real limit (feed says full).
#define VIDEO_OUTSTANDING 24
#define AUDIO_OUTSTANDING 16
#define DECODED_FRAMES PLATFORM_MEDIA_HELD_FRAMES  // decoded video frames waiting to be shown
#define PCM_RING_SECONDS 1
#define TIMEUPDATE_MS 250
#define PROGRESS_MS 350
#define ENOUGH_AHEAD_US 3000000      // HAVE_ENOUGH_DATA: this much buffered past the position
#define END_SLACK_US 1000            // within this of the duration counts as the end
#define START_SLACK_US 1000000       // a position this close before a buffered range is in it

enum {
    NETWORK_EMPTY = 0,
    NETWORK_IDLE = 1,
    NETWORK_LOADING = 2,
    NETWORK_NO_SOURCE = 3,
};

enum {
    HAVE_NOTHING = 0,
    HAVE_METADATA = 1,
    HAVE_CURRENT_DATA = 2,
    HAVE_FUTURE_DATA = 3,
    HAVE_ENOUGH_DATA = 4,
};

enum {
    MEDIA_ERR_ABORTED = 1,
    MEDIA_ERR_NETWORK = 2,
    MEDIA_ERR_DECODE = 3,
    MEDIA_ERR_SRC_NOT_SUPPORTED = 4,
};

enum {
    SOURCE_NONE = 0,
    SOURCE_PROGRESSIVE = 1,
    SOURCE_MSE = 2,
};

#define DURATION_NAN INT64_MIN
#define DURATION_INFINITE INT64_MAX

// Event names, in one table: element events, then MediaSource / SourceBuffer ones.
enum {
    EV_LOADSTART, EV_PROGRESS, EV_SUSPEND, EV_ABORT, EV_ERROR, EV_EMPTIED, EV_STALLED, EV_LOADEDMETADATA, EV_LOADEDDATA, EV_CANPLAY,
    EV_CANPLAYTHROUGH, EV_PLAYING, EV_WAITING, EV_SEEKING, EV_SEEKED, EV_ENDED, EV_DURATIONCHANGE, EV_TIMEUPDATE, EV_PLAY, EV_PAUSE,
    EV_RATECHANGE, EV_RESIZE, EV_VOLUMECHANGE,
    EV_SOURCEOPEN, EV_SOURCEENDED, EV_SOURCECLOSE, EV_UPDATESTART, EV_UPDATE, EV_UPDATEEND, EV_ADDSOURCEBUFFER, EV_REMOVESOURCEBUFFER,
};

static const char *const event_names[] = {
    "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled", "loadedmetadata", "loadeddata", "canplay",
    "canplaythrough", "playing", "waiting", "seeking", "seeked", "ended", "durationchange", "timeupdate", "play", "pause",
    "ratechange", "resize", "volumechange",
    "sourceopen", "sourceended", "sourceclose", "updatestart", "update", "updateend", "addsourcebuffer", "removesourcebuffer",
};

static const char *const rejection_names[] = {"", "AbortError", "NotAllowedError", "NotSupportedError"};

enum {
    TASK_EVENT,       // an event at an element (the player's, or a <source> child)
    TASK_PROMISES,    // settle the first `count` pending play promises (detail: 0 resolve, else rejection_names)
    TASK_SELECT,      // the resource selection algorithm, after "await a stable state"
    TASK_SOURCE,      // an event at a MediaSource
    TASK_BUFFER,      // an event at a SourceBuffer
    TASK_LIST,        // an event at a MediaSource's sourceBuffers list
    TASK_APPEND,      // run a SourceBuffer's buffer append
    TASK_REMOVE,      // run a SourceBuffer's range removal
    TASK_DISCONNECTED,// a media element left its document: at a stable state, paused if still out
};

typedef struct MediaTask {
    uint8_t kind;
    uint8_t event;
    uint8_t detail;
    uint32_t player;   // index into MediaPage.players, or the source / buffer id
    uint32_t node;     // TASK_EVENT target
    uint32_t serial;   // the player's load serial when queued (TASK_SELECT goes stale)
    uint32_t count;    // TASK_PROMISES
} MediaTask;

typedef struct MediaPipe {
    TrackBuffer *track;        // NULL: no active track of this kind
    uint64_t decoder;
    uint16_t decoder_config;
    uint8_t decoder_failed;
    uint8_t fed_end;           // end of stream was fed
    uint8_t output_ended;      // nothing more will come out (drained)
    uint32_t next_index;       // the next sample to feed, in decode order
    int64_t next_dts;          // its dts: how next_index is found again after a merge
    uint32_t cursor_generation;
    int have_cursor;
    uint32_t outstanding;
    int64_t show_from_us;      // after a seek: output before this is decoded, never shown or played
    uint64_t fed;
} MediaPipe;

typedef struct DecodedFrame {
    int64_t pts_us;
    int64_t duration_us;
    uint32_t width;
    uint32_t height;
    uint8_t *pixels;           // malloc'd, reused by the slot
    size_t capacity;
    uint64_t handle;
} DecodedFrame;

typedef struct MediaSourceObject MediaSourceObject;

typedef struct MediaResource {
    // A progressive file.
    uint32_t request;          // the page's request id while one is out, else 0
    uint8_t *file;
    size_t file_length;
    size_t file_capacity;
    uint8_t file_complete;
    uint8_t metadata;          // tracks known, metadata established
    MediaDemuxer demuxer;
    int demuxer_ready;
    size_t parsed;
    TrackBuffer tracks[MEDIA_MAXIMUM_TRACKS];
    uint32_t track_count;
    int64_t last_progress_ms;
    // A MediaSource.
    MediaSourceObject *source;
    // The pipeline.
    MediaPipe video;
    MediaPipe audio;
    DecodedFrame frames[DECODED_FRAMES];
    uint32_t frame_count;
    int64_t shown_pts_us;      // the frame on the skin's surface (INT64_MIN: none yet)
    uint64_t sink;
    uint32_t sink_rate;
    uint32_t sink_channels;
    float *pcm;                // decoded PCM not yet written to the sink, interleaved
    uint32_t pcm_frames;
    uint32_t pcm_capacity;     // frames
    int64_t pcm_start_us;      // media time of pcm's first frame
    int64_t sink_written;      // frames written to the sink since it opened (flushes count as played)
    int64_t sink_end_us;       // media time just past the last frame written
    float sink_gain;           // the volume last told a sink that applies it (platform audio_volume); -1 none yet
    // The clock.
    int clock_running;
    int clock_audio;
    int64_t anchor_media_us;
    int64_t anchor_ms;
    // The pace the core thread kept, for about:media (#99): playback freezes when ticks stop
    // coming (page script on the same thread). The worst of it is kept on the player, which
    // outlives its resources (an ad, then the video, in one element).
    int64_t last_tick_ms;      // the last tick with the clock running (0: none since it started)
    int64_t clock_seen_us;     // the furthest the clock has been
    int64_t clock_moved_ms;    // when it last moved forward (0: never)
    uint8_t sink_was_dry;
    // #108: an append or removal is running on the core thread with the media lock let go; the
    // ticks stay off the track buffers meanwhile (tick_busy) and hold the clock at busy_limit_us,
    // the end of the buffered range the last full tick saw.
    uint32_t tracks_busy;
    int64_t busy_limit_us;
} MediaResource;

typedef struct MediaPlayer {
    JsPage *page;
    uint32_t node;
    uint32_t index;            // in MediaPage.players
    uint32_t surface;
    uint8_t video;
    uint8_t network_state;
    uint8_t ready_state;
    uint8_t paused;
    uint8_t seeking;
    uint8_t muted;             // the setter's value, once muted_latched
    uint8_t muted_latched;     // the muted setter was used: the content attribute no longer decides
    uint8_t can_autoplay;
    uint8_t loaded_data_fired;
    uint8_t ended_handled;     // the end was reached and its events queued (until the position moves)
    uint8_t deferred;          // preload=none: the fetch waits for play() or load()
    uint8_t error_code;
    char error_message[200];
    double volume;
    double playback_rate;
    double default_playback_rate;
    int64_t position_us;       // the official playback position
    int64_t duration_us;       // DURATION_NAN, DURATION_INFINITE or microseconds
    int64_t default_start_us;  // a seek asked for before metadata
    double default_start_seconds;  // ... as script wrote it (currentTime reads it back exactly)
    MediaRange played[16];     // played: the union of what the clock ran over
    uint32_t played_count;
    int64_t played_from_us;    // where the current stretch of playing began (-1: not playing)
    char *current_src;         // malloc'd
    uint32_t load_serial;
    uint32_t pending_promises;
    uint32_t source_child;     // the <source> being tried, NODE_NONE
    uint32_t revoked_source;   // a MediaSource whose URL was revoked while this element's selection waited
    uint8_t selection_children;
    uint8_t source_kind;
    int64_t last_timeupdate_ms;
    MediaResource *resource;
    uint64_t frames_decoded;
    uint64_t frames_shown;
    uint64_t frames_dropped;     // every decoded frame never shown (getVideoPlaybackQuality's)
    uint64_t frames_superseded;  // of which: a newer frame was already due when a tick came
    int64_t tick_gap_max_ms;     // the longest gap between two ticks while the clock ran
    uint32_t sink_dry;           // times the sink had played everything written while more was due
    int64_t due_ms;            // when it wants to tick, -1 never
    // #108: what a tick reads of the element's attributes, mirrored by the core thread (player_make,
    // media_attribute_changed, every media run): the media thread never reads the DOM.
    uint8_t attr_loop;
    uint8_t attr_autoplay;
    uint8_t attr_controls;
    uint8_t attr_muted;
    // What the element draws, kept here and copied into the document's DocumentMedia by the core
    // thread (drawing_sync): the media thread never writes the document.
    uint8_t draw_has_frame;
    uint8_t draw_paused;
    uint8_t draw_dirty;        // changed since the last copy (redraw when copied)
    uint32_t natural_width;    // the video's size once known, 0 before
    uint32_t natural_height;
    uint64_t frames_late;        // of the dropped: out of the decoder already passed, or over the queue
    int64_t picture_gap_max_ms;  // the longest gap between two pictures shown while the clock ran
    int64_t last_picture_ms;     // when the last one was shown while it ran (0: none since it started)
    // #127 (video.offscreen.pause): playing now only by the muted-autoplay allowance (autoplay
    // attribute, or play() before any user gesture on the page), and paused by us for being off
    // screen. A pause or play from the page clears offscreen_paused: its choice wins over ours.
    uint8_t muted_autoplaying;
    uint8_t offscreen_paused;
} MediaPlayer;

typedef struct SourceBufferSlot {
    uint32_t id;
    MediaSourceObject *source;
    uint8_t removed;
    uint8_t updating;
    uint8_t pending_kind;      // TASK_APPEND / TASK_REMOVE while updating
    uint8_t active;            // in activeSourceBuffers: its first init segment came (its tracks are selected)
    double offset_seconds;     // timestampOffset as script set it (exact), while the buffer's own is still offset_us
    int64_t offset_us;
    char type[128];
    MediaSourceBuffer buffer;
    uint8_t *pending;          // appendBuffer bytes waiting for the append task (malloc'd)
    size_t pending_length;
    int64_t remove_start_us;
    int64_t remove_end_us;
} SourceBufferSlot;

struct MediaSourceObject {
    uint32_t id;
    JsPage *page;
    uint8_t ready_state;       // 0 closed, 1 open, 2 ended
    int64_t duration_us;
    double duration_seconds;   // what script reads: exact (Number.MAX_VALUE stays itself)
    MediaPlayer *attached;
    SourceBufferSlot *buffers[SOURCE_BUFFERS_PER_SOURCE];
    uint32_t buffer_count;
    int has_live_range;
    int64_t live_start_us;
    int64_t live_end_us;
};

typedef struct MediaUrl {
    char *url;                 // page arena
    uint32_t source;
} MediaUrl;

typedef struct MediaPage {
    MediaPlayer *players[PLAYERS_PER_PAGE];
    uint32_t player_count;
    MediaSourceObject **sources;   // page arena, grown
    uint32_t source_count;
    uint32_t source_capacity;
    uint32_t next_source_id;
    uint32_t next_buffer_id;
    SourceBufferSlot **slots;      // page arena, grown
    uint32_t slot_count;
    uint32_t slot_capacity;

    MediaTask *tasks;
    uint32_t task_count;
    uint32_t task_capacity;
    uint32_t elements_seen;    // Document.media_elements_made at the last collection
    MediaUrl *urls;
    uint32_t url_count;
    uint32_t url_capacity;
    int64_t offscreen_checked_ms;  // the last off-screen check (#127), 0: none yet
} MediaPage;

// ---- the media thread and the media lock (#108, NOTES.md "#108") ----------------------------------
//
// One per process (JsProcess.media_runtime). The lock guards every record in this file (MediaPage,
// MediaPlayer, MediaResource, MediaSource, SourceBuffer) and serialises every platform media call.
// The core thread takes it inside media code only (media_enter/media_leave around each entry
// point), never while page script runs: run_page lets go of it to dispatch events and settle
// promises (script_begin/script_end). The media thread holds it for a pass over every player and
// waits on `changed` with it released. Recursive, because an entry point can be reached from
// inside another (a native called from a media hook would otherwise deadlock).
//
// Without Platform.media_threaded there is no media thread: run_page ticks the players itself,
// on the core thread, exactly as before #108 (the virtual-clock tests depend on that).

enum { HOLD_APPEND, HOLD_REMOVE, HOLD_SEEK, HOLD_PAGE_END, HOLD_OTHER, HOLD_KINDS };
static const char *const hold_names[HOLD_KINDS] = {"append", "remove", "seek", "page end", "other"};
#define HOLD_SAMPLES 1024          // the last this many core-thread holds per kind, for the p99

typedef struct MediaHolds {
    uint64_t count;
    int64_t longest_us;
    int64_t samples[HOLD_SAMPLES];
} MediaHolds;

typedef struct MediaRuntime {
    pthread_mutex_t lock;
    pthread_cond_t changed;    // the media thread sleeps on it; media_leave signals it
    pthread_t thread;
    int threaded;              // the media thread runs (the platform asked and pthread_create worked)
    int stopping;
    int kicked;                // the core changed something since the pass began: pass again
    int core_wanted;           // the media thread queued tasks or drawing changes: wake the core
    int core_due;              // ... and the core's next run must run the media of every tab (js_process_media_due)
    const Platform *platform;
    JsPage **pages;            // malloc'd: every page or frame with a MediaPage, in making order
    uint32_t page_count;
    uint32_t page_capacity;
    // The core thread's holds of the lock (only the core thread writes these).
    uint32_t depth;
    int hold_kind;             // the most telling kind seen in the outermost hold
    int64_t hold_start_us;
    MediaHolds holds[HOLD_KINDS];
    // The media thread's passes (written under the lock, read by about:media under it).
    uint64_t passes;
    int64_t pass_longest_us;
} MediaRuntime;

static int64_t clock_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static MediaRuntime *runtime_of(const JsPage *page)
{
    return page && page->tab ? page->tab->process->media_runtime : NULL;
}

static int on_media_thread(const MediaRuntime *runtime)
{
    return runtime && runtime->threaded && pthread_equal(pthread_self(), runtime->thread);
}

static int64_t media_pass(MediaRuntime *runtime);

static void *media_thread_main(void *argument)
{
    MediaRuntime *runtime = argument;
    const Platform *platform = runtime->platform;
    if (platform->media_thread_begin)
        platform->media_thread_begin(platform->context);
    pthread_mutex_lock(&runtime->lock);
    while (!runtime->stopping) {
        runtime->kicked = 0;
        int64_t start = clock_us();
        int64_t next = media_pass(runtime);
        int64_t took = clock_us() - start;
        runtime->passes++;
        if (took > runtime->pass_longest_us)
            runtime->pass_longest_us = took;
        if (runtime->core_wanted && platform->wake) {
            // Outside the lock: a skin's wake takes its own locks, and the core may be waiting for this one.
            runtime->core_wanted = 0;
            runtime->core_due = 1;
            pthread_mutex_unlock(&runtime->lock);
            platform->wake(platform->context);
            pthread_mutex_lock(&runtime->lock);
        }
        if (runtime->kicked || runtime->stopping)
            continue;
        if (next < 0) {
            pthread_cond_wait(&runtime->changed, &runtime->lock);
        } else {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += (long)(next % 1000) * 1000000;
            until.tv_sec += next / 1000 + until.tv_nsec / 1000000000;
            until.tv_nsec %= 1000000000;
            pthread_cond_timedwait(&runtime->changed, &runtime->lock, &until);
        }
    }
    pthread_mutex_unlock(&runtime->lock);
    if (platform->media_thread_end)
        platform->media_thread_end(platform->context);
    return NULL;
}

// Made by the process's first media entry point, on the core thread.
static MediaRuntime *runtime_make(JsProcess *process)
{
    if (process->media_runtime)
        return process->media_runtime;
    MediaRuntime *runtime = calloc(1, sizeof *runtime);
    if (!runtime)
        return NULL;
    pthread_mutexattr_t attributes;
    pthread_mutexattr_init(&attributes);
    pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&runtime->lock, &attributes);
    pthread_mutexattr_destroy(&attributes);
    pthread_cond_init(&runtime->changed, NULL);
    runtime->platform = process->platform;
    process->media_runtime = runtime;
    if (runtime->platform && runtime->platform->media_threaded) {
        // Set before the thread starts: on_media_thread reads it there.
        runtime->threaded = 1;
        pthread_mutex_lock(&runtime->lock);
        if (pthread_create(&runtime->thread, NULL, media_thread_main, runtime) != 0)
            runtime->threaded = 0;  // no thread: inline, as before #108
        pthread_mutex_unlock(&runtime->lock);
    }
    return runtime;
}

void media_process_end(JsProcess *process)
{
    MediaRuntime *runtime = process->media_runtime;
    if (!runtime)
        return;
    if (runtime->threaded) {
        pthread_mutex_lock(&runtime->lock);
        runtime->stopping = 1;
        pthread_cond_signal(&runtime->changed);
        pthread_mutex_unlock(&runtime->lock);
        pthread_join(runtime->thread, NULL);
    }
    pthread_mutex_destroy(&runtime->lock);
    pthread_cond_destroy(&runtime->changed);
    free(runtime->pages);
    free(runtime);
    process->media_runtime = NULL;
}

// The core thread enters media code: the lock, and the clock on how long it is held.
static MediaRuntime *media_enter(JsPage *page, int kind)
{
    MediaRuntime *runtime = page && page->tab ? runtime_make(page->tab->process) : NULL;
    if (!runtime)
        return NULL;
    pthread_mutex_lock(&runtime->lock);
    if (runtime->depth++ == 0) {
        runtime->hold_kind = kind;
        runtime->hold_start_us = clock_us();
    } else if (kind < runtime->hold_kind) {
        runtime->hold_kind = kind;
    }
    return runtime;
}

static void hold_record(MediaRuntime *runtime)
{
    int64_t held = clock_us() - runtime->hold_start_us;
    MediaHolds *holds = &runtime->holds[runtime->hold_kind];
    holds->samples[holds->count % HOLD_SAMPLES] = held;
    holds->count++;
    if (held > holds->longest_us)
        holds->longest_us = held;
}

static void media_leave(MediaRuntime *runtime)
{
    if (!runtime)
        return;
    if (--runtime->depth == 0) {
        hold_record(runtime);
        if (runtime->threaded) {
            // Whatever the core changed (play, a seek, an append) is looked at now, not at the
            // next frame's tick.
            runtime->kicked = 1;
            pthread_cond_signal(&runtime->changed);
        }
    }
    pthread_mutex_unlock(&runtime->lock);
}

// The hold under way ends here and a new one of `kind` begins (run_page: each append or removal
// is a hold of its own, apart from the events around it).
static void hold_split(MediaRuntime *runtime, int kind)
{
    if (!runtime || runtime->depth == 0)
        return;
    hold_record(runtime);
    runtime->hold_kind = kind;
    runtime->hold_start_us = clock_us();
}

// The hold under way does something heavier than "other" (an append, a seek...): it is counted so.
static void hold_mark(JsPage *page, int kind)
{
    MediaRuntime *runtime = runtime_of(page);
    if (runtime && !on_media_thread(runtime) && runtime->depth > 0 && kind < runtime->hold_kind)
        runtime->hold_kind = kind;
}

// Page script is about to run (an event listener, a promise settlement, a media hook): the core
// lets go of the lock entirely, so the media thread keeps ticking however long the script runs.
static uint32_t script_begin(MediaRuntime *runtime)
{
    if (!runtime)
        return 0;
    uint32_t depth = runtime->depth;
    hold_record(runtime);
    runtime->depth = 0;
    if (runtime->threaded)
        pthread_cond_signal(&runtime->changed);
    for (uint32_t index = 0; index < depth; index++)
        pthread_mutex_unlock(&runtime->lock);
    return depth;
}

static void script_end(MediaRuntime *runtime, uint32_t depth)
{
    if (!runtime)
        return;
    for (uint32_t index = 0; index < depth; index++)
        pthread_mutex_lock(&runtime->lock);
    runtime->depth = depth;
    runtime->hold_kind = HOLD_OTHER;
    runtime->hold_start_us = clock_us();
}

static void runtime_add_page(MediaRuntime *runtime, JsPage *page)
{
    if (!runtime)
        return;
    if (runtime->page_count == runtime->page_capacity) {
        uint32_t capacity = runtime->page_capacity ? runtime->page_capacity * 2 : 8;
        JsPage **grown = realloc(runtime->pages, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;  // out of memory: the media thread never ticks this page, its media stays still
        runtime->pages = grown;
        runtime->page_capacity = capacity;
    }
    runtime->pages[runtime->page_count++] = page;
}

static void runtime_remove_page(MediaRuntime *runtime, JsPage *page)
{
    if (!runtime)
        return;
    for (uint32_t index = 0; index < runtime->page_count; index++) {
        if (runtime->pages[index] != page)
            continue;
        memmove(runtime->pages + index, runtime->pages + index + 1, (runtime->page_count - index - 1) * sizeof *runtime->pages);
        runtime->page_count--;
        return;
    }
}

// ---- small helpers -------------------------------------------------------------------------------

static int has_attribute(const Document *document, uint32_t node, const char *name);
struct MediaPlayer;
static int player_muted(const struct MediaPlayer *player);

static const Platform *platform_of(JsPage *page)
{
    return page->tab ? page->tab->process->platform : NULL;
}

static int64_t now_ms(JsPage *page)
{
    const Platform *platform = platform_of(page);
    if (platform && platform->monotonic_ms)
        return platform->monotonic_ms(platform->context);
    return js_process_now(page->tab->process);
}

// Made on the core thread (inside an entry point), where the page joins the media thread's list.
static MediaPage *media_page(JsPage *page, int make)
{
    if (!page->media && make && !on_media_thread(runtime_of(page))) {
        page->media = arena_alloc(page->document->arena, sizeof *page->media);
        if (page->media) {
            memset(page->media, 0, sizeof *page->media);
            runtime_add_page(runtime_of(page), page);
        }
    }
    return page->media;
}

static double us_to_seconds(int64_t us)
{
    if (us == DURATION_NAN)
        return NAN;
    if (us == DURATION_INFINITE)
        return INFINITY;
    return (double)us / 1e6;
}

static int64_t seconds_to_us(double seconds)
{
    if (isnan(seconds))
        return DURATION_NAN;
    if (seconds >= 9.2e12)
        return DURATION_INFINITE;
    if (seconds <= -9.2e12)
        return INT64_MIN + 1;
    return (int64_t)llround(seconds * 1e6);
}

static int is_media_element(const Document *document, uint32_t node)
{
    return node < document->node_count && document->nodes[node].kind == NODE_ELEMENT &&
           (document->nodes[node].tag == TAG_VIDEO || document->nodes[node].tag == TAG_AUDIO);
}

static int has_attribute(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    return document_attribute(document, node, name, &length) != NULL;
}

static MediaPlayer *player_for(JsPage *page, uint32_t node)
{
    MediaPage *media = page->media;
    if (!media)
        return NULL;
    for (uint32_t index = 0; index < media->player_count; index++)
        if (media->players[index]->node == node)
            return media->players[index];
    return NULL;
}

static DocumentMedia *drawing_of(MediaPlayer *player)
{
    Document *document = player->page->document;
    for (uint32_t index = 0; index < document->media_count; index++)
        if (document->media[index].node == player->node)
            return &document->media[index];
    return NULL;
}

static void redraw(MediaPlayer *player)
{
    player->page->dirty = 1;
    player->page->document->layout_generation++;
}

static int player_muted(const MediaPlayer *player)
{
    if (player->muted_latched)
        return player->muted;
    return player->attr_muted;
}

// Core thread: the attributes a tick needs, read from the DOM into the player.
static void mirror_attributes(MediaPlayer *player)
{
    const Document *document = player->page->document;
    player->attr_loop = (uint8_t)has_attribute(document, player->node, "loop");
    player->attr_autoplay = (uint8_t)has_attribute(document, player->node, "autoplay");
    player->attr_controls = (uint8_t)has_attribute(document, player->node, "controls");
    player->attr_muted = (uint8_t)has_attribute(document, player->node, "muted");
}

// Core thread: what the player draws, into the document's record for layout; a redraw when that
// changed what is on screen.
static void drawing_sync(MediaPlayer *player)
{
    if (!player->draw_dirty)
        return;
    player->draw_dirty = 0;
    DocumentMedia *drawing = drawing_of(player);
    if (!drawing)
        return;
    int changed = drawing->has_frame != player->draw_has_frame || drawing->natural_width != player->natural_width ||
                  drawing->natural_height != player->natural_height || (drawing->paused != player->draw_paused && player->attr_controls);
    drawing->has_frame = player->draw_has_frame;
    drawing->natural_width = player->natural_width;
    drawing->natural_height = player->natural_height;
    drawing->paused = player->draw_paused;
    if (changed)
        redraw(player);
}

// What the element draws changed: into the document now on the core thread; from the media
// thread, at the core's next media run, which it is woken for.
static void drawing_changed(MediaPlayer *player)
{
    player->draw_dirty = 1;
    MediaRuntime *runtime = runtime_of(player->page);
    if (on_media_thread(runtime)) {
        runtime->core_wanted = 1;
        return;
    }
    drawing_sync(player);
}

static MediaPlayer *player_make(JsPage *page, uint32_t node)
{
    MediaPlayer *existing = player_for(page, node);
    if (existing)
        return existing;
    MediaPage *media = media_page(page, 1);
    if (!media || media->player_count == PLAYERS_PER_PAGE)
        return NULL;
    Document *document = page->document;
    if (document->media_count == document->media_capacity) {
        uint32_t capacity = document->media_capacity ? document->media_capacity * 2 : 4;
        DocumentMedia *grown = arena_resize(document->arena, document->media, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        document->media = grown;
        document->media_capacity = capacity;
    }
    MediaPlayer *player = arena_alloc(document->arena, sizeof *player);
    if (!player)
        return NULL;
    memset(player, 0, sizeof *player);
    player->page = page;
    player->node = node;
    player->index = media->player_count;
    player->video = document->nodes[node].tag == TAG_VIDEO;
    player->paused = 1;
    player->can_autoplay = 1;
    player->volume = 1;
    player->playback_rate = 1;
    player->default_playback_rate = 1;
    player->duration_us = DURATION_NAN;
    player->played_from_us = -1;
    player->source_child = NODE_NONE;
    player->due_ms = -1;
    // muted follows the muted content attribute while its state is default, then the setter (HTML).
    JsProcess *process = page->tab->process;
    player->surface = ++process->next_media_surface;
    player->draw_paused = 1;
    media->players[media->player_count++] = player;
    DocumentMedia *drawing = &document->media[document->media_count++];
    memset(drawing, 0, sizeof *drawing);
    drawing->node = node;
    drawing->surface = player->surface;
    drawing->paused = 1;
    mirror_attributes(player);
    return player;
}

// ---- the task queue ----------------------------------------------------------------------------------

static MediaTask *task_push(JsPage *page)
{
    MediaPage *media = media_page(page, 1);
    if (!media)
        return NULL;
    if (media->task_count == media->task_capacity) {
        // malloc'd, not the page arena: the media thread queues tasks too (#108), and the arena is
        // the core thread's. Freed by media_page_gone.
        uint32_t capacity = media->task_capacity ? media->task_capacity * 2 : 32;
        MediaTask *grown = realloc(media->tasks, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        media->tasks = grown;
        media->task_capacity = capacity;
    }
    MediaTask *task = &media->tasks[media->task_count++];
    memset(task, 0, sizeof *task);
    MediaRuntime *runtime = runtime_of(page);
    if (on_media_thread(runtime))
        runtime->core_wanted = 1;  // the core runs the page when the pass ends (Platform.wake)
    else
        page->requests.wants_frame = 1;  // the shell runs the page soon
    return task;
}

static void queue_event_at(MediaPlayer *player, int event, uint32_t node)
{
    MediaTask *task = task_push(player->page);
    if (!task)
        return;
    task->kind = TASK_EVENT;
    task->event = (uint8_t)event;
    task->player = player->index;
    task->node = node;
    task->serial = player->load_serial;
}

static void queue_event(MediaPlayer *player, int event)
{
    queue_event_at(player, event, player->node);
}

// "Take pending play promises" now, settle them in a queued task.
static void queue_promises(MediaPlayer *player, int rejection)
{
    if (player->pending_promises == 0)
        return;
    MediaTask *task = task_push(player->page);
    if (!task)
        return;
    task->kind = TASK_PROMISES;
    task->detail = (uint8_t)rejection;
    task->player = player->index;
    task->count = player->pending_promises;
    player->pending_promises = 0;
}

static void queue_object_event(JsPage *page, int kind, uint32_t id, int event)
{
    MediaTask *task = task_push(page);
    if (!task)
        return;
    task->kind = (uint8_t)kind;
    task->event = (uint8_t)event;
    task->player = id;
}

// addsourcebuffer / removesourcebuffer at sourceBuffers (active 0) or activeSourceBuffers (1).
static void queue_list_event(JsPage *page, uint32_t source_id, int event, int active)
{
    MediaTask *task = task_push(page);
    if (!task)
        return;
    task->kind = TASK_LIST;
    task->event = (uint8_t)event;
    task->player = source_id;
    task->detail = (uint8_t)active;
}

// hooks.media(kind, target, a, b): media.js settles promises and fires the MSE objects' events.
static void call_hook(JsPage *page, const char *kind, JSValue target, JSValue a, JSValue b)
{
    JSContext *context = page->context;
    if (!context || JS_IsUndefined(page->hooks)) {
        JS_FreeValue(context, target);
        JS_FreeValue(context, a);
        JS_FreeValue(context, b);
        return;
    }
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "media");
    JSValue arguments[4] = {JS_NewString(context, kind), target, a, b};
    if (JS_IsFunction(context, hook)) {
        js_budget_begin(page, page->tab->process->time_budget_ms);
        JSValue result = JS_Call(context, hook, JS_UNDEFINED, 4, (JSValueConst *)arguments);
        if (JS_IsException(result))
            js_report_exception(page, "Uncaught ");
        JS_FreeValue(context, result);
        js_run_pending_jobs(page);
        js_budget_end(page);
    }
    for (int index = 0; index < 4; index++)
        JS_FreeValue(context, arguments[index]);
    JS_FreeValue(context, hook);
}

static void settle_promises(MediaPlayer *player, uint32_t count, int rejection)
{
    JsPage *page = player->page;
    if (!page->context || count == 0)
        return;
    JSContext *context = page->context;
    call_hook(page, "play", js_dom_wrap(page, player->node), JS_NewUint32(context, count),
              rejection ? JS_NewString(context, rejection_names[rejection]) : JS_NULL);
}

static void dispatch_element_event(JsPage *page, uint32_t node, int event)
{
    if (!page->context)
        return;
    js_budget_begin(page, page->tab->process->time_budget_ms);
    js_dom_dispatch(page, node, event_names[event], 0, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

static void dispatch_object_event(JsPage *page, const char *kind, uint32_t id, int event, int detail)
{
    if (!page->context)
        return;
    call_hook(page, kind, JS_NewUint32(page->context, id), JS_NewString(page->context, event_names[event]), JS_NewInt32(page->context, detail));
}

// ---- forward declarations ------------------------------------------------------------------------------

static void resource_end(MediaPlayer *player);
static void load_algorithm(MediaPlayer *player);
static void run_selection(MediaPlayer *player);
static void update_ready_state(MediaPlayer *player);
static void source_detach(MediaSourceObject *source);
static void run_append(JsPage *page, uint32_t buffer_id);
static void run_remove(JsPage *page, uint32_t buffer_id);
static void pipes_select(MediaPlayer *player);
static void clock_stop(MediaPlayer *player);
static int64_t clock_now(MediaPlayer *player);

// ---- the media resource ----------------------------------------------------------------------------------

static MediaResource *resource_make(MediaPlayer *player)
{
    MediaResource *resource = calloc(1, sizeof *resource);
    if (!resource)
        return NULL;
    resource->shown_pts_us = INT64_MIN;
    player->resource = resource;
    return resource;
}

static void pipe_close(JsPage *page, MediaPipe *pipe)
{
    const Platform *platform = platform_of(page);
    if (pipe->decoder && platform && platform->decoder_close)
        platform->decoder_close(platform->context, pipe->decoder);
    pipe->decoder = 0;
    pipe->outstanding = 0;
    pipe->fed_end = 0;
    pipe->output_ended = 0;
}

// Ends what one load holds: the request, decoders, sink, surface, file, track buffers.
static void resource_end(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    if (!resource)
        return;
    JsPage *page = player->page;
    const Platform *platform = platform_of(page);
    if (resource->request)
        js_page_cancel_request(page, resource->request);
    pipe_close(page, &resource->video);
    pipe_close(page, &resource->audio);
    if (resource->sink && platform && platform->audio_close)
        platform->audio_close(platform->context, resource->sink);
    if (resource->shown_pts_us != INT64_MIN && platform && platform->video_frame)
        platform->video_frame(platform->context, player->surface, NULL, 0, 0, 0, 0);
    for (uint32_t index = 0; index < DECODED_FRAMES; index++)
        free(resource->frames[index].pixels);
    free(resource->pcm);
    media_demux_free(&resource->demuxer);
    for (uint32_t index = 0; index < resource->track_count; index++)
        track_buffer_free(&resource->tracks[index]);
    free(resource->file);
    if (resource->source && resource->source->attached == player)
        source_detach(resource->source);
    free(resource);
    player->resource = NULL;
    if (player->draw_has_frame || player->natural_width) {
        player->draw_has_frame = 0;
        player->natural_width = 0;
        player->natural_height = 0;
        drawing_changed(player);
    }
}

// ---- the load algorithm and resource selection (HTML 4.8.11.5) -----------------------------------------

static void set_paused(MediaPlayer *player, int paused)
{
    player->paused = (uint8_t)paused;
    if (player->draw_paused != paused) {
        player->draw_paused = (uint8_t)paused;
        drawing_changed(player);  // redrawn when it has controls (drawing_sync)
    }
}

static void set_duration(MediaPlayer *player, int64_t duration)
{
    if (player->duration_us == duration)
        return;
    player->duration_us = duration;
    queue_event(player, EV_DURATIONCHANGE);
}

static void load_algorithm(MediaPlayer *player)
{
    JsPage *page = player->page;
    MediaPage *media = page->media;
    // Pending tasks of this element go: promise settlements happen now, in order, the rest
    // are dropped (HTML load algorithm steps 3-4).
    if (media) {
        uint32_t kept = 0;
        for (uint32_t index = 0; index < media->task_count; index++) {
            MediaTask task = media->tasks[index];
            int mine = (task.kind == TASK_EVENT || task.kind == TASK_PROMISES || task.kind == TASK_SELECT) && task.player == player->index;
            if (!mine) {
                media->tasks[kept++] = task;
                continue;
            }
            if (task.kind == TASK_PROMISES)
                settle_promises(player, task.count, task.detail);
        }
        media->task_count = kept;
    }
    player->load_serial++;
    if (player->network_state == NETWORK_LOADING || player->network_state == NETWORK_IDLE)
        queue_event(player, EV_ABORT);
    if (player->network_state != NETWORK_EMPTY) {
        queue_event(player, EV_EMPTIED);
        resource_end(player);
        player->source_kind = SOURCE_NONE;
        player->network_state = NETWORK_EMPTY;
        player->ready_state = HAVE_NOTHING;
        player->loaded_data_fired = 0;
        if (!player->paused) {
            set_paused(player, 1);
            queue_promises(player, 1);
        }
        player->seeking = 0;
        if (player->position_us != 0) {
            player->position_us = 0;
            queue_event(player, EV_TIMEUPDATE);
        }
        set_duration(player, DURATION_NAN);
    }
    player->ended_handled = 0;
    player->played_count = 0;
    player->played_from_us = -1;
    player->playback_rate = player->default_playback_rate;
    player->error_code = 0;
    player->error_message[0] = 0;
    player->can_autoplay = 1;
    player->deferred = 0;
    free(player->current_src);
    player->current_src = NULL;
    // Resource selection: the synchronous part, then the rest after "await a stable state".
    player->network_state = NETWORK_NO_SOURCE;
    MediaTask *task = task_push(page);
    if (task) {
        task->kind = TASK_SELECT;
        task->player = player->index;
        task->serial = player->load_serial;
    }
}

// The dedicated media source failure steps: MEDIA_ERR_SRC_NOT_SUPPORTED, error event, the
// pending play promises rejected with NotSupportedError.
static void source_failure(MediaPlayer *player, const char *message)
{
    resource_end(player);
    player->source_kind = SOURCE_NONE;
    player->error_code = MEDIA_ERR_SRC_NOT_SUPPORTED;
    snprintf(player->error_message, sizeof player->error_message, "%s", message);
    player->network_state = NETWORK_NO_SOURCE;
    queue_event(player, EV_ERROR);
    queue_promises(player, 3);
    char line[200];
    snprintf(line, sizeof line, "[media] %s: %s", player->current_src ? player->current_src : "(no source)", message);
    js_tab_note(player->page->tab, line, strlen(line));
}

// Resolves a URL against the page: the prelude's URL parser when script runs here, else a
// plain RFC 3986 join (a page without JavaScript only has parsed src attributes).
static char *resolve(JsPage *page, const char *href, size_t length)
{
    while (length > 0 && (*href == ' ' || *href == '\t' || *href == '\n' || *href == '\r')) {
        href++;
        length--;
    }
    while (length > 0 && (href[length - 1] == ' ' || href[length - 1] == '\t' || href[length - 1] == '\n' || href[length - 1] == '\r'))
        length--;
    if (page->context && !JS_IsUndefined(page->hooks)) {
        JSContext *context = page->context;
        JSValue hook = JS_GetPropertyStr(context, page->hooks, "resolveUrl");
        JSValue raw = JS_NewStringLen(context, href, length);
        JSValue resolved = JS_IsFunction(context, hook) ? JS_Call(context, hook, JS_UNDEFINED, 1, (JSValueConst *)&raw) : JS_DupValue(context, raw);
        JS_FreeValue(context, hook);
        JS_FreeValue(context, raw);
        size_t text_length = 0;
        const char *text = JS_IsException(resolved) ? NULL : JS_ToCStringLen(context, &text_length, resolved);
        char *copy = NULL;
        if (text) {
            copy = malloc(text_length + 1);
            if (copy) {
                memcpy(copy, text, text_length);
                copy[text_length] = 0;
            }
            JS_FreeCString(context, text);
        }
        JS_FreeValue(context, resolved);
        if (JS_IsException(resolved))
            JS_FreeValue(context, JS_GetException(context));
        return copy;
    }
    const char *base = page->url ? page->url : "";
    size_t scheme = 0;
    while (scheme < length && ((href[scheme] >= 'a' && href[scheme] <= 'z') || (href[scheme] >= 'A' && href[scheme] <= 'Z') ||
                               (scheme > 0 && ((href[scheme] >= '0' && href[scheme] <= '9') || href[scheme] == '+' || href[scheme] == '-' ||
                                               href[scheme] == '.'))))
        scheme++;
    size_t prefix = 0;
    if (scheme > 0 && scheme < length && href[scheme] == ':') {
        prefix = 0;  // absolute
    } else if (length >= 2 && href[0] == '/' && href[1] == '/') {
        const char *colon = strchr(base, ':');
        prefix = colon ? (size_t)(colon - base) + 1 : 0;
    } else if (length >= 1 && href[0] == '/') {
        const char *authority = strstr(base, "://");
        const char *path = authority ? strchr(authority + 3, '/') : NULL;
        prefix = path ? (size_t)(path - base) : strlen(base);
    } else {
        const char *end = base + strlen(base);
        const char *query = strpbrk(base, "?#");
        if (query)
            end = query;
        while (end > base && end[-1] != '/')
            end--;
        prefix = (size_t)(end - base);
    }
    char *copy = malloc(prefix + length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, base, prefix);
    memcpy(copy + prefix, href, length);
    copy[prefix + length] = 0;
    return copy;
}

static MediaSourceObject *source_for_url(JsPage *page, const char *url)
{
    MediaPage *media = page->media;
    if (!media)
        return NULL;
    for (uint32_t index = 0; index < media->url_count; index++) {
        if (strcmp(media->urls[index].url, url) != 0)
            continue;
        for (uint32_t source = 0; source < media->source_count; source++)
            if (media->sources[source]->id == media->urls[index].source)
                return media->sources[source];
    }
    return NULL;
}

static MediaSourceObject *source_by_id(JsPage *page, uint32_t id);

static int codec_query(void *context, const char *codec)
{
    const Platform *platform = context;
    return platform && platform->media_supports ? platform->media_supports(platform->context, codec) : 0;
}

static void start_fetch(MediaPlayer *player);
static void attach_source(MediaPlayer *player, MediaSourceObject *source);

// Tries one URL (attribute mode or a <source>). Returns 0 when a fetch or attach began.
static int try_url(MediaPlayer *player, const char *raw, size_t raw_length)
{
    JsPage *page = player->page;
    char *url = resolve(page, raw, raw_length);
    if (!url || !url[0]) {
        free(url);
        return -1;
    }
    free(player->current_src);
    player->current_src = url;
    MediaSourceObject *source = source_for_url(page, url);
    if (!source && player->revoked_source)
        source = source_by_id(page, player->revoked_source);
    player->revoked_source = 0;
    if (source) {
        if (source->ready_state != 0)
            return -1;  // attached elsewhere already
        attach_source(player, source);
        return 0;
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)
        return -1;  // data: and blob: files are later items; MediaSource URLs are handled above
    start_fetch(player);
    return 0;
}

// The next <source> child after `after` (NODE_NONE: the first).
static uint32_t next_source_child(const Document *document, uint32_t parent, uint32_t after)
{
    uint32_t child = after == NODE_NONE ? document->nodes[parent].first_child : document->nodes[after].next_sibling;
    for (; child != NODE_NONE; child = document->nodes[child].next_sibling)
        if (document->nodes[child].kind == NODE_ELEMENT && document->nodes[child].tag == TAG_SOURCE)
            return child;
    return NODE_NONE;
}

// Children mode: candidates in order; a type nobody decodes, a URL that does not resolve or a
// fetch that fails fires error at that <source> and moves on.
static void try_next_child(MediaPlayer *player)
{
    Document *document = player->page->document;
    const Platform *platform = platform_of(player->page);
    for (;;) {
        uint32_t candidate = next_source_child(document, player->node, player->source_child);
        player->source_child = candidate;
        if (candidate == NODE_NONE) {
            // Waiting for another <source>: no error on the element (HTML).
            player->network_state = NETWORK_NO_SOURCE;
            return;
        }
        size_t src_length = 0;
        const char *src = document_attribute(document, candidate, "src", &src_length);
        size_t type_length = 0;
        const char *type = document_attribute(document, candidate, "type", &type_length);
        int usable = src && src_length > 0;
        if (usable && type && type_length > 0 &&
            media_type_support(type, type_length, codec_query, (void *)platform, NULL) == MEDIA_SUPPORT_NO)
            usable = 0;
        if (usable && try_url(player, src, src_length) == 0)
            return;
        queue_event_at(player, EV_ERROR, candidate);
    }
}

static void run_selection(MediaPlayer *player)
{
    Document *document = player->page->document;
    size_t src_length = 0;
    const char *src = document_attribute(document, player->node, "src", &src_length);
    uint32_t first_child = next_source_child(document, player->node, NODE_NONE);
    if (!src && first_child == NODE_NONE) {
        player->network_state = NETWORK_EMPTY;
        return;
    }
    player->network_state = NETWORK_LOADING;
    queue_event(player, EV_LOADSTART);
    size_t preload_length = 0;
    const char *preload = document_attribute(document, player->node, "preload", &preload_length);
    int media_source = 0;
    if (src && src_length >= 5 && memcmp(src, "blob:", 5) == 0) {
        char copy[1024];
        snprintf(copy, sizeof copy, "%.*s", (int)(src_length < sizeof copy - 1 ? src_length : sizeof copy - 1), src);
        media_source = source_for_url(player->page, copy) != NULL || player->revoked_source != 0;
    }
    if (preload && preload_length == 4 && strncmp(preload, "none", 4) == 0 && !has_attribute(document, player->node, "autoplay") &&
        player->paused && !media_source) {
        // preload=none: stop here until play() or load() asks for data.
        player->deferred = 1;
        player->network_state = NETWORK_IDLE;
        queue_event(player, EV_SUSPEND);
        return;
    }
    if (src) {
        player->selection_children = 0;
        if (src_length == 0 || try_url(player, src, src_length) != 0)
            source_failure(player, src_length == 0 ? "empty src" : "the URL cannot be fetched here");
        return;
    }
    player->selection_children = 1;
    player->source_child = NODE_NONE;
    try_next_child(player);
}

// A failure before metadata: the attribute's is the element's error, a <source>'s moves on.
static void candidate_failed(MediaPlayer *player, const char *message)
{
    if (!player->selection_children) {
        source_failure(player, message);
        return;
    }
    resource_end(player);
    player->source_kind = SOURCE_NONE;
    char line[200];
    snprintf(line, sizeof line, "[media] %s: %s", player->current_src ? player->current_src : "(no source)", message);
    js_tab_note(player->page->tab, line, strlen(line));
    queue_event_at(player, EV_ERROR, player->source_child);
    try_next_child(player);
}

// ---- progressive files -------------------------------------------------------------------------------------

static void start_fetch(MediaPlayer *player)
{
    MediaResource *resource = resource_make(player);
    if (!resource) {
        source_failure(player, "out of memory");
        return;
    }
    player->source_kind = SOURCE_PROGRESSIVE;
    // Media requests carry cookies (no-cors, credentials included), and stream: progress
    // events and metadata come while the file is still arriving.
    resource->request = js_page_queue_request(player->page, "GET", player->current_src, strlen(player->current_src), 1, 1);
    if (!resource->request)
        source_failure(player, "the request could not be made");
}

static int on_progressive_tracks(void *context, const MediaDemuxer *demuxer)
{
    MediaPlayer *player = context;
    MediaResource *resource = player->resource;
    if (resource->track_count > 0)
        return 0;  // a later moov in the same file: the first one stands
    for (uint32_t index = 0; index < demuxer->track_count; index++) {
        if (track_buffer_init(&resource->tracks[index], &demuxer->tracks[index], 1) < 0)
            return 1;
        resource->track_count = index + 1;
    }
    return 0;
}

static int on_progressive_frame(void *context, const MediaFrame *frame)
{
    MediaPlayer *player = context;
    MediaResource *resource = player->resource;
    if (frame->track >= resource->track_count)
        return 0;
    MediaSample sample;
    memset(&sample, 0, sizeof sample);
    sample.pts_us = frame->pts_us;
    sample.dts_us = frame->dts_us;
    sample.duration_us = frame->duration_us;
    sample.offset = frame->offset;
    sample.length = frame->length;
    sample.keyframe = frame->keyframe;
    return track_buffer_stage(&resource->tracks[frame->track], &sample, NULL) < 0;
}

static int track_playable(JsPage *page, const TrackBuffer *track)
{
    const Platform *platform = platform_of(page);
    const char *codec = track->configs[0].codec;
    return media_codec_valid(codec, strlen(codec)) && codec_query((void *)platform, codec);
}

static double fragment_start(const char *url)
{
    const char *hash = strchr(url, '#');
    if (!hash)
        return 0;
    char decoded[256];
    size_t length = 0;
    for (const char *at = hash + 1; *at && length + 1 < sizeof decoded; at++) {
        int high;
        int low;
        if (*at == '%' && at[1] && at[2] && sscanf(at + 1, "%1x%1x", &high, &low) == 2) {
            decoded[length++] = (char)(high << 4 | low);
            at += 2;
        } else {
            decoded[length++] = *at;
        }
    }
    decoded[length] = 0;
    for (char *pair = decoded; pair && *pair;) {
        char *next = strchr(pair, '&');
        if (next)
            *next++ = 0;
        if (pair[0] == 't' && pair[1] == '=') {
            char *value = pair + 2;
            if (strncmp(value, "npt:", 4) == 0)
                value += 4;
            // [[hh:]mm:]ss[.frac]
            double parts[3] = {0, 0, 0};
            int count = 0;
            char *at = value;
            while (count < 3) {
                char *end = NULL;
                double part = strtod(at, &end);
                if (end == at || part < 0)
                    break;
                parts[count++] = part;
                if (*end != ':')
                    break;
                at = end + 1;
            }
            if (count == 0)
                return 0;
            double seconds = count == 1 ? parts[0] : count == 2 ? parts[0] * 60 + parts[1] : parts[0] * 3600 + parts[1] * 60 + parts[2];
            return isfinite(seconds) ? seconds : 0;
        }
        pair = next;
    }
    return 0;
}

// The media data processing steps' metadata: duration, size, HAVE_METADATA.
static void establish_metadata(MediaPlayer *player, int64_t duration)
{
    MediaResource *resource = player->resource;
    resource->metadata = 1;
    pipes_select(player);
    set_duration(player, duration);
    if (player->video && resource->video.track) {
        const MediaTrackConfig *config = &resource->video.track->configs[0];
        if (config->width > 0 && config->height > 0) {
            player->natural_width = config->width;
            player->natural_height = config->height;
            drawing_changed(player);
            queue_event(player, EV_RESIZE);
        }
    }
    player->ready_state = HAVE_METADATA;
    queue_event(player, EV_LOADEDMETADATA);
    // A media fragment names where to start (Media Fragments URI 1.0: #t=[npt:]start[,end], the
    // start as seconds or [[hh:]mm:]ss[.frac], percent-encoded or not, among other &-pairs).
    double start = player->current_src ? fragment_start(player->current_src) : 0;
    if (start > 0 && player->default_start_us == 0) {
        int64_t target = seconds_to_us(start);
        if (duration != DURATION_NAN && duration != DURATION_INFINITE && target > duration)
            target = duration;
        player->default_start_us = target;
    }
    // A seek asked for before metadata, now.
    if (player->default_start_us > 0) {
        player->position_us = player->default_start_us;
        player->default_start_us = 0;
    }
}

static void progressive_bytes(MediaPlayer *player, const char *body, size_t length)
{
    MediaResource *resource = player->resource;
    if (length > 0) {
        if (resource->file_length + length > PROGRESSIVE_CAP) {
            candidate_failed(player, "file over the 64 MB a progressive file may have here");
            return;
        }
        if (resource->file_length + length > resource->file_capacity) {
            size_t capacity = resource->file_capacity ? resource->file_capacity : 256 * 1024;
            while (capacity < resource->file_length + length)
                capacity *= 2;
            uint8_t *grown = realloc(resource->file, capacity);
            if (!grown) {
                candidate_failed(player, "out of memory");
                return;
            }
            resource->file = grown;
            resource->file_capacity = capacity;
        }
        memcpy(resource->file + resource->file_length, body, length);
        resource->file_length += length;
    }
    if (!resource->demuxer_ready) {
        int format = media_sniff(resource->file, resource->file_length);
        if (format == MEDIA_FORMAT_NONE) {
            if (resource->file_length >= 16 || resource->file_complete)
                candidate_failed(player, "not a container this browser reads (mp4, webm)");
            return;
        }
        media_demux_init(&resource->demuxer, format, 0);
        resource->demuxer_ready = 1;
    }
    MediaDemuxSink sink = {player, on_progressive_tracks, on_progressive_frame};
    long consumed = media_demux_feed(&resource->demuxer, resource->file + resource->parsed, resource->file_length - resource->parsed,
                                     resource->parsed, resource->file_complete, &sink);
    for (uint32_t index = 0; index < resource->track_count; index++)
        track_buffer_merge(&resource->tracks[index]);
    if (consumed < 0) {
        if (!resource->metadata) {
            candidate_failed(player, resource->demuxer.error);
        } else {
            // Corrupt data after metadata: MEDIA_ERR_DECODE, playback of what was read goes on.
            player->error_code = MEDIA_ERR_DECODE;
            snprintf(player->error_message, sizeof player->error_message, "%s", resource->demuxer.error);
            queue_event(player, EV_ERROR);
        }
        return;
    }
    resource->parsed += (size_t)consumed;
    if (!resource->metadata && resource->track_count > 0) {
        int playable = 0;
        for (uint32_t index = 0; index < resource->track_count; index++)
            playable |= track_playable(player->page, &resource->tracks[index]);
        if (!playable) {
            char message[160];
            snprintf(message, sizeof message, "no decoder here for %s", resource->tracks[0].configs[0].codec);
            candidate_failed(player, message);
            return;
        }
        int64_t duration = resource->demuxer.duration_us;
        if (duration <= 0)
            duration = resource->file_complete ? -1 : DURATION_INFINITE;
        if (duration == -1) {
            duration = 0;
            for (uint32_t index = 0; index < resource->track_count; index++) {
                uint32_t count;
                const MediaRange *ranges = track_buffer_ranges(&resource->tracks[index], &count);
                if (count > 0 && ranges[count - 1].end_us > duration)
                    duration = ranges[count - 1].end_us;
            }
        }
        establish_metadata(player, duration);
    }
    int64_t now = now_ms(player->page);
    if (resource->file_complete || now - resource->last_progress_ms >= PROGRESS_MS) {
        resource->last_progress_ms = now;
        queue_event(player, EV_PROGRESS);
    }
    update_ready_state(player);
}

static int net_answer(JsPage *page, uint32_t id, int status, const char *body, size_t body_length, const char *error, int last);

int media_net_answer(JsPage *page, uint32_t id, int status, const char *headers, size_t headers_length, const char *body, size_t body_length,
                     const char *error, int last)
{
    (void)headers;
    (void)headers_length;
    MediaPage *media = page->media;
    if (!media)
        return 0;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    int taken = net_answer(page, id, status, body, body_length, error, last);
    media_leave(runtime);
    return taken;
}

static int net_answer(JsPage *page, uint32_t id, int status, const char *body, size_t body_length, const char *error, int last)
{
    MediaPage *media = page->media;
    for (uint32_t index = 0; index < media->player_count; index++) {
        MediaPlayer *player = media->players[index];
        MediaResource *resource = player->resource;
        if (!resource || resource->request != id)
            continue;
        if (error || status == 0 || status >= 400) {
            resource->request = 0;
            if (!resource->metadata) {
                char message[96];
                snprintf(message, sizeof message, status >= 400 ? "HTTP %d" : "network error", status);
                candidate_failed(player, message);
            } else {
                // The fatal network error steps (after metadata): MEDIA_ERR_NETWORK.
                player->error_code = MEDIA_ERR_NETWORK;
                snprintf(player->error_message, sizeof player->error_message, "the download failed");
                player->network_state = NETWORK_IDLE;
                queue_event(player, EV_ERROR);
            }
            return 1;
        }
        if (last) {
            resource->request = 0;
            resource->file_complete = 1;
        }
        progressive_bytes(player, body, body_length);
        if (last && player->resource == resource && resource->metadata) {
            player->network_state = NETWORK_IDLE;
            queue_event(player, EV_SUSPEND);
        }
        return 1;
    }
    return 0;
}

// ---- the pipeline: tracks, decoders, sink -------------------------------------------------------------------

// The active track buffers: the first decodable video and audio track (a <audio> takes no video).
static void pipes_select(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    JsPage *page = player->page;
    TrackBuffer *video = NULL;
    TrackBuffer *audio = NULL;
    TrackBuffer *candidates[MEDIA_MAXIMUM_TRACKS * SOURCE_BUFFERS_PER_SOURCE];
    uint32_t count = 0;
    if (player->source_kind == SOURCE_PROGRESSIVE) {
        for (uint32_t index = 0; index < resource->track_count; index++)
            candidates[count++] = &resource->tracks[index];
    } else if (player->source_kind == SOURCE_MSE && resource->source) {
        MediaSourceObject *source = resource->source;
        for (uint32_t slot = 0; slot < source->buffer_count; slot++)
            for (uint32_t index = 0; index < source->buffers[slot]->buffer.track_count; index++)
                candidates[count++] = &source->buffers[slot]->buffer.tracks[index];
    }
    for (uint32_t index = 0; index < count; index++) {
        TrackBuffer *track = candidates[index];
        if (!track_playable(page, track))
            continue;
        if (track->configs[0].kind == MEDIA_TRACK_VIDEO && !video && player->video)
            video = track;
        if (track->configs[0].kind == MEDIA_TRACK_AUDIO && !audio)
            audio = track;
    }
    if (resource->video.track != video) {
        pipe_close(page, &resource->video);
        resource->video.track = video;
        resource->video.have_cursor = 0;
    }
    if (resource->audio.track != audio) {
        pipe_close(page, &resource->audio);
        resource->audio.track = audio;
        resource->audio.have_cursor = 0;
    }
}

// Where the stream is complete: a progressive file fully read, a MediaSource ended.
static int stream_complete(const MediaPlayer *player)
{
    const MediaResource *resource = player->resource;
    if (!resource)
        return 0;
    if (player->source_kind == SOURCE_PROGRESSIVE)
        return resource->file_complete;
    return resource->source && resource->source->ready_state == 2;
}

static int64_t source_highest_end(MediaSourceObject *source);

// buffered: the intersection of the active tracks' ranges (MSE: of the SourceBuffers').
static uint32_t element_buffered(MediaPlayer *player, MediaRange *output, uint32_t capacity)
{
    MediaResource *resource = player->resource;
    if (!resource || !resource->metadata)
        return 0;
    if (player->source_kind == SOURCE_MSE && resource->source) {
        MediaSourceObject *source = resource->source;
        MediaRange scratch[2][64];
        uint32_t count = 0;
        int64_t ended_end = source->ready_state == 2 ? source_highest_end(source) : 0;
        for (uint32_t slot = 0; slot < source->buffer_count; slot++) {
            MediaRange ranges[64];
            uint32_t got = media_source_buffer_ranges(&source->buffers[slot]->buffer, ended_end, ranges, 64);
            if (got > 64)
                got = 64;
            if (slot == 0) {
                memcpy(scratch[0], ranges, got * sizeof ranges[0]);
                count = got;
            } else {
                count = media_ranges_intersect(scratch[0], count, ranges, got, scratch[1], 64);
                if (count > 64)
                    count = 64;
                memcpy(scratch[0], scratch[1], count * sizeof scratch[0][0]);
            }
        }
        uint32_t written = count < capacity ? count : capacity;
        memcpy(output, scratch[0], written * sizeof *output);
        return written;
    }
    MediaRange first[64];
    uint32_t count = 0;
    TrackBuffer *tracks[2] = {resource->video.track, resource->audio.track};
    int seen = 0;
    for (int index = 0; index < 2; index++) {
        if (!tracks[index])
            continue;
        uint32_t got;
        const MediaRange *ranges = track_buffer_ranges(tracks[index], &got);
        if (got > 64)
            got = 64;
        if (!seen) {
            memcpy(first, ranges, got * sizeof *ranges);
            count = got;
            seen = 1;
        } else {
            MediaRange both[64];
            count = media_ranges_intersect(first, count, ranges, got, both, 64);
            if (count > 64)
                count = 64;
            memcpy(first, both, count * sizeof *both);
        }
    }
    if (count > 0 && stream_complete(player) && player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE &&
        first[count - 1].end_us < player->duration_us && player->duration_us - first[count - 1].end_us <= 200000)
        first[count - 1].end_us = player->duration_us;
    uint32_t written = count < capacity ? count : capacity;
    memcpy(output, first, written * sizeof *output);
    return written;
}

static int open_decoder(MediaPlayer *player, MediaPipe *pipe, uint16_t config_index)
{
    const Platform *platform = platform_of(player->page);
    if (!platform || !platform->decoder_open || pipe->decoder_failed)
        return -1;
    const MediaTrackConfig *config = &pipe->track->configs[config_index];
    PlatformMediaConfig open;
    memset(&open, 0, sizeof open);
    open.kind = config->kind;
    open.codec = config->codec;
    open.extra = config->extra;
    open.extra_length = config->extra_length;
    open.width = config->width;
    open.height = config->height;
    open.sample_rate = config->sample_rate;
    open.channels = config->channels;
    open.codec_delay_us = config->codec_delay_us;
    open.surface = config->kind == MEDIA_TRACK_VIDEO ? player->surface : 0;
    pipe->decoder = platform->decoder_open(platform->context, &open);
    pipe->decoder_config = config_index;
    if (!pipe->decoder) {
        pipe->decoder_failed = 1;
        return -1;
    }
    return 0;
}

static const uint8_t *sample_bytes(MediaPlayer *player, MediaPipe *pipe, const MediaSample *sample)
{
    MediaResource *resource = player->resource;
    return track_buffer_data(pipe->track, sample, resource->file, resource->file_length);
}

// Feeds samples from the cursor while the decoder takes them and the caps allow. The cursor is
// an index, re-found by dts whenever the track buffer was merged (an append moved frames).
static void pipe_feed(MediaPlayer *player, MediaPipe *pipe, uint32_t cap)
{
    const Platform *platform = platform_of(player->page);
    if (!pipe->track || pipe->decoder_failed || !platform || !platform->decoder_feed)
        return;
    TrackBuffer *track = pipe->track;
    if (pipe->have_cursor && pipe->cursor_generation != track->generation) {
        pipe->next_index = track_buffer_index_at_dts(track, pipe->next_dts);
        pipe->cursor_generation = track->generation;
    }
    while (pipe->outstanding < cap && !pipe->fed_end) {
        if (!pipe->have_cursor) {
            uint32_t start = track_buffer_seek_index(track, player->position_us);
            if (start == UINT32_MAX)
                return;  // nothing buffered at the position yet
            pipe->next_index = start;
            pipe->cursor_generation = track->generation;
            pipe->have_cursor = 1;
        }
        uint32_t index = pipe->next_index;
        if (index >= track->count) {
            if (stream_complete(player)) {
                if (pipe->decoder)
                    platform->decoder_feed(platform->context, pipe->decoder, NULL);
                pipe->fed_end = 1;
                if (!pipe->decoder)
                    pipe->output_ended = 1;
            }
            return;
        }
        const MediaSample *sample = &track->samples[index];
        const uint8_t *bytes = sample_bytes(player, pipe, sample);
        if (!bytes)
            return;  // a progressive file not arrived that far
        if (!pipe->decoder || pipe->decoder_config != sample->config) {
            // A new configuration (an adaptive switch) starts at a keyframe: reopen there.
            if (pipe->decoder)
                pipe_close(player->page, pipe);
            if (open_decoder(player, pipe, sample->config) < 0)
                return;
        }
        PlatformMediaSample feed;
        feed.bytes = bytes;
        feed.length = sample->length;
        feed.pts_us = sample->pts_us;
        feed.dts_us = sample->dts_us;
        feed.duration_us = sample->duration_us;
        feed.keyframe = sample->keyframe;
        int result = platform->decoder_feed(platform->context, pipe->decoder, &feed);
        if (result == 1)
            return;  // full until output is taken
        if (result < 0) {
            pipe->decoder_failed = 1;
            player->error_code = MEDIA_ERR_DECODE;
            snprintf(player->error_message, sizeof player->error_message, "the decoder refused a sample");
            queue_event(player, EV_ERROR);
            return;
        }
        pipe->outstanding++;
        pipe->fed++;
        pipe->next_index = index + 1;
        pipe->next_dts = index + 1 < track->count ? track->samples[index + 1].dts_us : sample->dts_us + 1;
    }
}

static void ensure_sink(MediaPlayer *player, uint32_t rate, uint32_t channels)
{
    MediaResource *resource = player->resource;
    const Platform *platform = platform_of(player->page);
    if (resource->sink || !platform || !platform->audio_open)
        return;
    resource->sink = platform->audio_open(platform->context, rate, channels);
    if (!resource->sink)
        return;
    resource->sink_rate = rate;
    resource->sink_channels = channels;
    resource->sink_gain = -1.0f;
    resource->sink_written = platform->audio_position ? platform->audio_position(platform->context, resource->sink) : 0;
    if (resource->sink_written < 0)
        resource->sink_written = 0;
    resource->sink_end_us = player->position_us;
    if (platform->audio_pause)
        platform->audio_pause(platform->context, resource->sink, 1);
}

// Decoded PCM into the ring (trimmed at a seek target), in the sink's layout.
static void take_pcm(MediaPlayer *player, const PlatformMediaOutput *output)
{
    MediaResource *resource = player->resource;
    if (output->frames == 0 || output->channels == 0 || output->sample_rate == 0)
        return;
    ensure_sink(player, output->sample_rate, output->channels);
    if (!resource->sink || output->sample_rate != resource->sink_rate)
        return;  // a rate change mid-stream would need resampling: not here
    uint32_t skip = 0;
    if (output->pts_us < resource->audio.show_from_us) {
        int64_t early = resource->audio.show_from_us - output->pts_us;
        int64_t frames = early * output->sample_rate / 1000000;
        if (frames >= output->frames)
            return;
        skip = (uint32_t)frames;
    }
    uint32_t frames = output->frames - skip;
    uint32_t channels = resource->sink_channels;
    if (resource->pcm_frames == 0)
        resource->pcm_start_us = output->pts_us + (int64_t)skip * 1000000 / output->sample_rate;
    if (resource->pcm_frames + frames > resource->pcm_capacity) {
        uint32_t capacity = resource->pcm_capacity ? resource->pcm_capacity : resource->sink_rate * PCM_RING_SECONDS;
        while (capacity < resource->pcm_frames + frames)
            capacity *= 2;
        float *grown = realloc(resource->pcm, (size_t)capacity * channels * sizeof *grown);
        if (!grown)
            return;
        resource->pcm = grown;
        resource->pcm_capacity = capacity;
    }
    float *to = resource->pcm + (size_t)resource->pcm_frames * channels;
    for (uint32_t frame = 0; frame < frames; frame++)
        for (uint32_t channel = 0; channel < channels; channel++)
            to[(size_t)frame * channels + channel] = channel < output->channels ? output->pcm[(size_t)(frame + skip) * output->channels + channel] : 0;
    resource->pcm_frames += frames;
}

// Volume and mute go in here, so every platform hears the same thing: scaled into the PCM, or
// told to a sink that applies it as it plays (one that holds seconds: a mute must not wait them).
static void write_pcm(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    const Platform *platform = platform_of(player->page);
    if (!resource->sink || !platform || !platform->audio_write)
        return;
    float gain = player_muted(player) ? 0.0f : (float)player->volume;
    if (platform->audio_volume) {
        if (gain != resource->sink_gain) {
            platform->audio_volume(platform->context, resource->sink, gain);
            resource->sink_gain = gain;
        }
        gain = 1.0f;
    }
    if (resource->pcm_frames == 0)
        return;
    uint32_t channels = resource->sink_channels;
    if (gain != 1.0f) {
        size_t count = (size_t)resource->pcm_frames * channels;
        for (size_t index = 0; index < count; index++)
            resource->pcm[index] *= gain;
    }
    uint32_t taken = platform->audio_write(platform->context, resource->sink, resource->pcm, resource->pcm_frames);
    if (gain != 1.0f && gain != 0.0f) {
        // What stayed behind is restored (it is scaled again when written).
        size_t count = (size_t)(resource->pcm_frames - taken) * channels;
        float *rest = resource->pcm + (size_t)taken * channels;
        for (size_t index = 0; index < count; index++)
            rest[index] /= gain;
    }
    if (taken == 0)
        return;
    resource->sink_written += taken;
    resource->pcm_start_us += (int64_t)taken * 1000000 / resource->sink_rate;
    resource->sink_end_us = resource->pcm_start_us;
    memmove(resource->pcm, resource->pcm + (size_t)taken * channels, (size_t)(resource->pcm_frames - taken) * channels * sizeof *resource->pcm);
    resource->pcm_frames -= taken;
}

static void take_frame(MediaPlayer *player, const PlatformMediaOutput *output)
{
    MediaResource *resource = player->resource;
    player->frames_decoded++;
    if (output->pts_us < resource->video.show_from_us - 1 && output->pts_us + output->duration_us <= resource->video.show_from_us)
        return;  // before a seek target: decoded only to reach it
    if (resource->frame_count == DECODED_FRAMES) {
        // Full: the oldest goes unshown.
        player->frames_dropped++;
        player->frames_late++;
        DecodedFrame dropped = resource->frames[0];
        memmove(resource->frames, resource->frames + 1, (DECODED_FRAMES - 1) * sizeof resource->frames[0]);
        resource->frames[DECODED_FRAMES - 1] = dropped;
        resource->frame_count--;
    }
    // Insert by pts (a decoder hands frames out in presentation order; keep it so anyway).
    uint32_t at = resource->frame_count;
    DecodedFrame slot = resource->frames[at];
    while (at > 0 && resource->frames[at - 1].pts_us > output->pts_us) {
        resource->frames[at] = resource->frames[at - 1];
        at--;
    }
    size_t bytes = (size_t)output->height * output->width * 4;
    if (output->bgra && bytes > slot.capacity) {
        uint8_t *grown = realloc(slot.pixels, bytes);
        if (!grown) {
            resource->frames[at] = slot;  // keeps the order valid; the frame is lost
            memmove(resource->frames + at, resource->frames + at + 1, (resource->frame_count - at) * sizeof resource->frames[0]);
            resource->frames[resource->frame_count] = slot;
            player->frames_dropped++;
            return;
        }
        slot.pixels = grown;
        slot.capacity = bytes;
    }
    if (output->bgra)
        for (uint32_t row = 0; row < output->height; row++)
            memcpy(slot.pixels + (size_t)row * output->width * 4, output->bgra + (size_t)row * output->stride, (size_t)output->width * 4);
    slot.pts_us = output->pts_us;
    slot.duration_us = output->duration_us;
    slot.width = output->width;
    slot.height = output->height;
    slot.handle = output->surface;
    resource->frames[at] = slot;
    resource->frame_count++;
}

// Takes what the decoders have, while there is room for it.
static void pipe_drain(MediaPlayer *player, MediaPipe *pipe, int video)
{
    const Platform *platform = platform_of(player->page);
    MediaResource *resource = player->resource;
    if (!pipe->decoder || !platform || !platform->decoder_output)
        return;
    for (;;) {
        if (video && resource->frame_count == DECODED_FRAMES)
            return;
        if (!video && resource->pcm_frames > resource->sink_rate * PCM_RING_SECONDS / 2 && resource->sink)
            return;
        PlatformMediaOutput output;
        int result = platform->decoder_output(platform->context, pipe->decoder, &output);
        if (result == 0)
            return;
        if (result == 2) {
            pipe->output_ended = 1;  // drained after end of stream: nothing more will come
            pipe->outstanding = 0;
            return;
        }
        if (result < 0) {
            pipe->decoder_failed = 1;
            player->error_code = MEDIA_ERR_DECODE;
            snprintf(player->error_message, sizeof player->error_message, "the decoder failed");
            queue_event(player, EV_ERROR);
            return;
        }
        if (pipe->outstanding > 0)
            pipe->outstanding--;
        if (video)
            take_frame(player, &output);
        else
            take_pcm(player, &output);
    }
}

// Shows the newest decoded frame at or before time_us (or the first one at all, before
// playback); frames passed over unshown are dropped and counted.
static void present(MediaPlayer *player, int64_t time_us)
{
    MediaResource *resource = player->resource;
    if (resource->frame_count == 0)
        return;
    uint32_t chosen = UINT32_MAX;
    for (uint32_t index = 0; index < resource->frame_count; index++)
        if (resource->frames[index].pts_us <= time_us)
            chosen = index;
    if (chosen == UINT32_MAX) {
        if (resource->shown_pts_us != INT64_MIN)
            return;
        chosen = 0;  // nothing shown yet: the first frame is the picture until playback
    }
    player->frames_dropped += chosen;
    player->frames_superseded += chosen;
    DecodedFrame frame = resource->frames[chosen];
    const Platform *platform = platform_of(player->page);
    if (platform && platform->video_frame)
        platform->video_frame(platform->context, player->surface, frame.handle ? NULL : frame.pixels, frame.width, frame.height, frame.width * 4,
                              frame.handle);
    player->frames_shown++;
    resource->shown_pts_us = frame.pts_us;
    if (resource->clock_running) {
        // The longest the picture stood still while it should have moved (#108: page script on
        // the core thread did that before the media thread).
        int64_t now = now_ms(player->page);
        if (player->last_picture_ms > 0 && now - player->last_picture_ms > player->picture_gap_max_ms)
            player->picture_gap_max_ms = now - player->last_picture_ms;
        player->last_picture_ms = now;
    }
    if (frame.width > 0 && frame.height > 0 && player->natural_width > 0 &&
        (player->natural_width != frame.width || player->natural_height != frame.height)) {
        // The video's size changed mid-stream (a new init segment, a resolution switch).
        player->natural_width = frame.width;
        player->natural_height = frame.height;
        drawing_changed(player);
        queue_event(player, EV_RESIZE);
    }
    // The shown slot and the ones before it go back to the end for reuse.
    DecodedFrame recycled[DECODED_FRAMES];
    uint32_t used = chosen + 1;
    memcpy(recycled, resource->frames, used * sizeof recycled[0]);
    memmove(resource->frames, resource->frames + used, (resource->frame_count - used) * sizeof resource->frames[0]);
    memcpy(resource->frames + (resource->frame_count - used), recycled, used * sizeof recycled[0]);
    resource->frame_count -= used;
    if (!player->draw_has_frame) {
        player->draw_has_frame = 1;
        drawing_changed(player);
    }
}

// A seek or a new start: decoders, queues and the sink forget everything; feeding restarts
// at the keyframe at or before the position.
static void pipeline_reset(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    const Platform *platform = platform_of(player->page);
    MediaPipe *pipes[2] = {&resource->video, &resource->audio};
    for (int index = 0; index < 2; index++) {
        MediaPipe *pipe = pipes[index];
        if (pipe->decoder && platform && platform->decoder_flush)
            platform->decoder_flush(platform->context, pipe->decoder);
        pipe->outstanding = 0;
        pipe->fed_end = 0;
        pipe->output_ended = 0;
        pipe->have_cursor = 0;
        pipe->show_from_us = player->position_us;
    }
    resource->frame_count = 0;
    resource->pcm_frames = 0;
    if (resource->sink && platform) {
        if (platform->audio_flush)
            platform->audio_flush(platform->context, resource->sink);
        if (platform->audio_position) {
            int64_t position = platform->audio_position(platform->context, resource->sink);
            resource->sink_written = position > 0 ? position : 0;
        }
    }
    resource->sink_end_us = player->position_us;
}

// ---- the clock ------------------------------------------------------------------------------------------

static int64_t clock_now(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    if (!resource || !resource->clock_running)
        return player->position_us;
    if (resource->clock_audio) {
        const Platform *platform = platform_of(player->page);
        int64_t position = platform && platform->audio_position ? platform->audio_position(platform->context, resource->sink) : -1;
        if (position >= 0 && resource->sink_rate > 0) {
            int64_t queued = resource->sink_written - position;
            if (queued < 0)
                queued = 0;
            // Dry: everything written was heard while more was due (not the end of the audio).
            int dry = queued == 0 && !(resource->audio.output_ended && resource->pcm_frames == 0);
            if (dry && !resource->sink_was_dry)
                player->sink_dry++;
            resource->sink_was_dry = (uint8_t)dry;
            int64_t time = resource->sink_end_us - queued * 1000000 / resource->sink_rate;
            return time > resource->anchor_media_us ? time : resource->anchor_media_us;
        }
    }
    int64_t elapsed = now_ms(player->page) - resource->anchor_ms;
    return resource->anchor_media_us + (int64_t)((double)elapsed * 1000.0 * player->playback_rate);
}

static uint32_t element_buffered(MediaPlayer *player, MediaRange *output, uint32_t capacity);

// Where playback is now: the clock, held at the end of the buffered range it is in and at the
// duration. What script reads between ticks, without moving the official position (a tick does).
static int64_t playback_position(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    if (!resource || !resource->clock_running)
        return player->position_us;
    int64_t time = clock_now(player);
    MediaRange ranges[64];
    uint32_t count = element_buffered(player, ranges, 64);
    for (uint32_t index = 0; index < count; index++) {
        if (player->position_us >= ranges[index].start_us - START_SLACK_US && player->position_us <= ranges[index].end_us) {
            if (time > ranges[index].end_us)
                time = ranges[index].end_us;
            break;
        }
    }
    if (player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE && time > player->duration_us)
        time = player->duration_us;
    return time;
}

// played: the stretch from played_from_us to the position joins the union.
static void played_commit(MediaPlayer *player)
{
    if (player->played_from_us < 0)
        return;
    MediaRange range = {player->played_from_us, player->position_us};
    player->played_from_us = -1;
    if (player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE && range.end_us > player->duration_us)
        range.end_us = player->duration_us;
    if (range.end_us <= range.start_us)
        return;
    MediaRange merged[17];
    uint32_t count = 0;
    int placed = 0;
    for (uint32_t index = 0; index <= player->played_count; index++) {
        MediaRange next;
        if (index < player->played_count && (placed || player->played[index].start_us <= range.start_us)) {
            next = player->played[index];
        } else if (!placed) {
            next = range;
            placed = 1;
            index--;
        } else {
            break;
        }
        if (count > 0 && next.start_us <= merged[count - 1].end_us) {
            if (next.end_us > merged[count - 1].end_us)
                merged[count - 1].end_us = next.end_us;
        } else if (count < 17) {
            merged[count++] = next;
        }
    }
    if (count > 16)
        count = 16;  // past 16 disjoint stretches the newest ones are not kept
    memcpy(player->played, merged, count * sizeof merged[0]);
    player->played_count = count;
}

static void clock_start(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    if (resource->clock_running)
        return;
    player->played_from_us = player->position_us;
    const Platform *platform = platform_of(player->page);
    resource->clock_running = 1;
    resource->anchor_media_us = player->position_us;
    resource->anchor_ms = now_ms(player->page);
    resource->last_tick_ms = 0;
    player->last_picture_ms = 0;
    // Audio drives the clock at rate 1 while there is audio to play; otherwise wall time.
    resource->clock_audio = resource->audio.track && !resource->audio.decoder_failed && player->playback_rate == 1.0 && platform &&
                            platform->audio_open && !(resource->audio.output_ended && resource->pcm_frames == 0);
    if (resource->sink && platform && platform->audio_pause)
        platform->audio_pause(platform->context, resource->sink, 0);
}

static void clock_stop(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    if (!resource || !resource->clock_running)
        return;
    player->position_us = clock_now(player);
    resource->clock_running = 0;
    played_commit(player);
    const Platform *platform = platform_of(player->page);
    if (resource->sink && platform && platform->audio_pause)
        platform->audio_pause(platform->context, resource->sink, 1);
}

// The audio has all been heard but the media goes on (a video track longer than its audio):
// wall time takes over from where the sink stopped.
static void clock_to_wall(MediaPlayer *player)
{
    MediaResource *resource = player->resource;
    int64_t now = clock_now(player);
    resource->clock_audio = 0;
    resource->anchor_media_us = now;
    resource->anchor_ms = now_ms(player->page);
}

// ---- ready states, playing, the end -------------------------------------------------------------------------

static int potentially_playing(const MediaPlayer *player)
{
    return !player->paused && !player->seeking && player->ready_state >= HAVE_FUTURE_DATA && player->error_code != MEDIA_ERR_SRC_NOT_SUPPORTED;
}

static int has_ended(const MediaPlayer *player)
{
    return player->ready_state >= HAVE_METADATA && player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE &&
           player->position_us >= player->duration_us - END_SLACK_US && !player->attr_loop;
}

static int autoplay_allowed(const MediaPlayer *player)
{
    const JsPage *top = player->page;
    while (top->parent)
        top = top->parent;
    return player_muted(player) || player->volume == 0 || top->user_activated || player->page->user_activated ||
           player->page->tab->process->media_autoplay;
}

// A user gesture reached this page or its top page: what lets unmuted media play.
static int page_has_gesture(const MediaPlayer *player)
{
    const JsPage *top = player->page;
    while (top->parent)
        top = top->parent;
    return top->user_activated || player->page->user_activated;
}

static void notify_playing(MediaPlayer *player)
{
    queue_event(player, EV_PLAYING);
    queue_promises(player, 0);
}

static void set_ready_state(MediaPlayer *player, int ready)
{
    int old = player->ready_state;
    if (old == ready)
        return;
    player->ready_state = (uint8_t)ready;
    if (old >= HAVE_FUTURE_DATA && ready <= HAVE_CURRENT_DATA && !player->paused && !has_ended(player)) {
        queue_event(player, EV_TIMEUPDATE);
        queue_event(player, EV_WAITING);
        clock_stop(player);
    }
    if (ready >= HAVE_CURRENT_DATA && !player->loaded_data_fired) {
        player->loaded_data_fired = 1;
        queue_event(player, EV_LOADEDDATA);
    }
    if (old <= HAVE_CURRENT_DATA && ready >= HAVE_FUTURE_DATA) {
        queue_event(player, EV_CANPLAY);
        if (!player->paused)
            notify_playing(player);
    }
    if (ready == HAVE_ENOUGH_DATA) {
        // canplaythrough, then autoplay's play and playing: the order browsers fire (WPT
        // ready-states/autoplay.html pins it).
        queue_event(player, EV_CANPLAYTHROUGH);
        if (player->can_autoplay && player->paused && player->attr_autoplay && autoplay_allowed(player)) {
            player->muted_autoplaying = !page_has_gesture(player);
            set_paused(player, 0);
            queue_event(player, EV_PLAY);
            notify_playing(player);
            player->can_autoplay = 0;
        }
    }
}

static void update_ready_state(MediaPlayer *player)
{
    if (!player->resource || !player->resource->metadata) {
        return;
    }
    MediaRange ranges[64];
    uint32_t count = element_buffered(player, ranges, 64);
    int64_t position = player->position_us;
    int ready = HAVE_METADATA;
    for (uint32_t index = 0; index < count; index++) {
        // A position less than a second before a range counts as in it: the first frame of a
        // stream with B-frames or an edit list starts a little after 0, and a seek just before
        // a range lands in it (players do this; MSE's text has no such slack).
        int before = position < ranges[index].start_us && ranges[index].start_us - position <= START_SLACK_US &&
                     (index == 0 || position >= ranges[index - 1].end_us);
        if ((position < ranges[index].start_us && !before) || position > ranges[index].end_us)
            continue;
        int64_t ahead = ranges[index].end_us - position;
        int at_end = stream_complete(player) && index == count - 1;
        if (at_end && (player->duration_us == DURATION_NAN || player->duration_us == DURATION_INFINITE ||
                       ranges[index].end_us >= player->duration_us - 200000))
            ready = HAVE_ENOUGH_DATA;
        else if (ahead >= ENOUGH_AHEAD_US)
            ready = HAVE_ENOUGH_DATA;
        else if (ahead > 100000)
            ready = HAVE_FUTURE_DATA;
        else
            ready = HAVE_CURRENT_DATA;
        break;
    }
    // At the very end, all data is there: the position is in the last range's end.
    if (ready == HAVE_METADATA && count > 0 && stream_complete(player) && position >= ranges[count - 1].end_us)
        ready = HAVE_ENOUGH_DATA;
    set_ready_state(player, ready);
}

// HTML "reached the end": loop seeks to the start; otherwise timeupdate, pause, ended.
static void seek_to(MediaPlayer *player, int64_t target);

static void reached_end(MediaPlayer *player)
{
    if (player->attr_loop) {
        seek_to(player, 0);
        return;
    }
    clock_stop(player);
    player->position_us = player->duration_us;
    if (player->ended_handled)
        return;
    player->ended_handled = 1;
    queue_event(player, EV_TIMEUPDATE);
    if (!player->paused) {
        set_paused(player, 1);
        queue_event(player, EV_PAUSE);
        queue_promises(player, 1);
    }
    queue_event(player, EV_ENDED);
}

static void seek_to(MediaPlayer *player, int64_t target)
{
    if (player->ready_state == HAVE_NOTHING || !player->resource) {
        player->default_start_us = target;
        return;
    }
    int running = player->resource->clock_running;
    clock_stop(player);
    if (target < 0)
        target = 0;
    if (player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE && target > player->duration_us)
        target = player->duration_us;
    player->seeking = 1;
    player->ended_handled = 0;
    player->position_us = target;
    queue_event(player, EV_SEEKING);
    hold_mark(player->page, HOLD_SEEK);
    pipeline_reset(player);
    (void)running;
}

// ---- one tick --------------------------------------------------------------------------------------------

// While an append or a removal runs with the lock let go (#108): no feeding, no ready state, no
// end, nothing that reads the track buffers. What the decoders already hold keeps the picture
// and the sound going, against the clock held at the end of the range the last full tick saw.
static int64_t tick_busy(MediaPlayer *player, int64_t now)
{
    MediaResource *resource = player->resource;
    pipe_drain(player, &resource->video, 1);
    pipe_drain(player, &resource->audio, 0);
    if (!resource->clock_running)
        return 5;
    if (resource->last_tick_ms > 0 && now - resource->last_tick_ms > player->tick_gap_max_ms)
        player->tick_gap_max_ms = now - resource->last_tick_ms;
    resource->last_tick_ms = now;
    write_pcm(player);
    int64_t time = clock_now(player);
    if (time > resource->busy_limit_us)
        time = resource->busy_limit_us;
    if (time > player->position_us)
        player->position_us = time;
    present(player, player->position_us);
    int64_t due = 5;
    if (resource->frame_count > 0) {
        int64_t until = (int64_t)((double)(resource->frames[0].pts_us - player->position_us) / 1000.0 / player->playback_rate);
        due = until < 20 ? until : 20;
    }
    return due < 1 ? 1 : due;
}

static int64_t tick(MediaPlayer *player, int64_t now)
{
    MediaResource *resource = player->resource;
    if (!resource || !resource->metadata || player->error_code == MEDIA_ERR_SRC_NOT_SUPPORTED)
        return -1;
    if (resource->tracks_busy)
        return tick_busy(player, now);
    // Parked off screen (#127): no decoder is fed, so none reopens, until it plays again. A paused
    // element would otherwise decode the picture at its position, which is what we just let go.
    if (player->offscreen_paused)
        return -1;
    // Feed and take output first: what the decoders hold decides what can be shown.
    pipe_feed(player, &resource->video, VIDEO_OUTSTANDING);
    pipe_drain(player, &resource->video, 1);
    pipe_feed(player, &resource->video, VIDEO_OUTSTANDING);
    pipe_feed(player, &resource->audio, AUDIO_OUTSTANDING);
    pipe_drain(player, &resource->audio, 0);
    pipe_feed(player, &resource->audio, AUDIO_OUTSTANDING);
    update_ready_state(player);
    if (player->seeking) {
        // Seeked once data at the new position is there (HAVE_CURRENT_DATA or better).
        if (player->ready_state >= HAVE_CURRENT_DATA) {
            player->seeking = 0;
            queue_event(player, EV_TIMEUPDATE);
            queue_event(player, EV_SEEKED);
            player->last_timeupdate_ms = now;
        }
    }
    if (potentially_playing(player) && !has_ended(player))
        clock_start(player);
    if (resource->clock_running) {
        if (resource->clock_audio && resource->audio.output_ended && resource->pcm_frames == 0) {
            const Platform *platform = platform_of(player->page);
            int64_t heard = platform && platform->audio_position ? platform->audio_position(platform->context, resource->sink) : -1;
            if (heard >= resource->sink_written || !resource->sink)
                clock_to_wall(player);
        }
        if (resource->last_tick_ms > 0 && now - resource->last_tick_ms > player->tick_gap_max_ms)
            player->tick_gap_max_ms = now - resource->last_tick_ms;
        resource->last_tick_ms = now;
        write_pcm(player);
        int64_t time = clock_now(player);
        if (time > resource->clock_seen_us || resource->clock_moved_ms == 0) {
            resource->clock_seen_us = time;
            resource->clock_moved_ms = now;
        }
        // The clock never passes buffered data: at its end it waits (or the media ended).
        MediaRange ranges[64];
        uint32_t count = element_buffered(player, ranges, 64);
        int64_t limit = INT64_MAX;
        for (uint32_t index = 0; index < count; index++)
            if (player->position_us >= ranges[index].start_us - START_SLACK_US && player->position_us <= ranges[index].end_us) {
                limit = ranges[index].end_us;
                break;
            }
        if (count == 0)
            limit = player->position_us;
        resource->busy_limit_us = limit;
        if (time > limit)
            time = limit;
        player->position_us = time;
        if (has_ended(player) || (stream_complete(player) && limit != INT64_MAX && time >= limit && count > 0 && limit >= ranges[count - 1].end_us)) {
            if (player->duration_us != DURATION_NAN && player->duration_us != DURATION_INFINITE && time >= player->duration_us - 200000)
                player->position_us = player->duration_us;
            if (has_ended(player) || player->attr_loop) {
                present(player, player->position_us);
                reached_end(player);
                return 0;
            }
        }
        update_ready_state(player);
        if (now - player->last_timeupdate_ms >= TIMEUPDATE_MS) {
            player->last_timeupdate_ms = now;
            queue_event(player, EV_TIMEUPDATE);
        }
    } else {
        write_pcm(player);
    }
    present(player, player->position_us);
    // When to come back: the next frame, the PCM refill, the next timeupdate.
    if (resource->clock_running) {
        int64_t due = TIMEUPDATE_MS - (now - player->last_timeupdate_ms);
        if (resource->frame_count > 0) {
            int64_t until = (int64_t)((double)(resource->frames[0].pts_us - player->position_us) / 1000.0 / player->playback_rate);
            if (until < due)
                due = until;
        } else if (resource->video.track && !resource->video.output_ended) {
            due = due < 5 ? due : 5;
        }
        if (resource->audio.track && due > 20)
            due = 20;
        return due < 1 ? 1 : due;
    }
    // Paused: decode until the picture at the position is up, then nothing.
    int picture_pending = resource->video.track && resource->shown_pts_us == INT64_MIN && !resource->video.decoder_failed &&
                          resource->video.have_cursor;
    if (player->seeking || picture_pending)
        return 5;
    return -1;
}

// ---- MediaSource / SourceBuffer ----------------------------------------------------------------------------

static MediaSourceObject *source_by_id(JsPage *page, uint32_t id)
{
    MediaPage *media = page->media;
    if (!media)
        return NULL;
    for (uint32_t index = 0; index < media->source_count; index++)
        if (media->sources[index]->id == id)
            return media->sources[index];
    return NULL;
}

static SourceBufferSlot *slot_by_id(JsPage *page, uint32_t id)
{
    MediaPage *media = page->media;
    if (!media)
        return NULL;
    for (uint32_t index = 0; index < media->slot_count; index++)
        if (media->slots[index]->id == id)
            return media->slots[index];
    return NULL;
}

static void slot_release(SourceBufferSlot *slot)
{
    media_source_buffer_free(&slot->buffer);
    free(slot->pending);
    slot->pending = NULL;
    slot->pending_length = 0;
    slot->removed = 1;
    slot->updating = 0;
}

// MSE duration change. seconds: the exact value script gave (NaN when the change came from
// microseconds inside, which then decide it).
static void source_duration_change(MediaSourceObject *source, int64_t duration, double seconds)
{
    double exact = isnan(seconds) ? us_to_seconds(duration) : seconds;
    if (source->duration_us == duration && (source->duration_seconds == exact || (isnan(exact) && isnan(source->duration_seconds))))
        return;
    source->duration_us = duration;
    source->duration_seconds = exact;
    if (source->attached) {
        MediaPlayer *player = source->attached;
        if (player->duration_us != duration)
            set_duration(player, duration);
        else
            queue_event(player, EV_DURATIONCHANGE);  // the same microseconds, another exact value
        // HTML duration change: a position past the new end seeks to it.
        if (duration != DURATION_NAN && duration != DURATION_INFINITE && player->position_us > duration && player->ready_state > HAVE_NOTHING)
            seek_to(player, duration);
    }
}

static void attach_source(MediaPlayer *player, MediaSourceObject *source)
{
    MediaResource *resource = resource_make(player);
    if (!resource) {
        source_failure(player, "out of memory");
        return;
    }
    player->source_kind = SOURCE_MSE;
    resource->source = source;
    source->attached = player;
    source->ready_state = 1;
    queue_object_event(player->page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
}

// The element let go (a new load, the page's end): closed, every SourceBuffer removed.
static void source_detach(MediaSourceObject *source)
{
    JsPage *page = source->page;
    source->ready_state = 0;
    source->duration_us = DURATION_NAN;
    source->duration_seconds = NAN;
    source->attached = NULL;
    for (uint32_t index = 0; index < source->buffer_count; index++) {
        if (source->buffers[index]->active)
            queue_list_event(page, source->id, EV_REMOVESOURCEBUFFER, 1);
        queue_list_event(page, source->id, EV_REMOVESOURCEBUFFER, 0);
        slot_release(source->buffers[index]);
    }
    source->buffer_count = 0;
    queue_object_event(page, TASK_SOURCE, source->id, EV_SOURCECLOSE);
}

static int64_t source_highest_end(MediaSourceObject *source)
{
    int64_t highest = 0;
    for (uint32_t slot = 0; slot < source->buffer_count; slot++) {
        MediaSourceBuffer *buffer = &source->buffers[slot]->buffer;
        for (uint32_t index = 0; index < buffer->track_count; index++) {
            uint32_t count;
            const MediaRange *ranges = track_buffer_ranges(&buffer->tracks[index], &count);
            if (count > 0 && ranges[count - 1].end_us > highest)
                highest = ranges[count - 1].end_us;
        }
    }
    return highest;
}

// After an append or removal: metadata once every SourceBuffer had its init segment, then the
// ready state from buffered (MSE "SourceBuffer monitoring").
static void source_monitor(MediaSourceObject *source)
{
    MediaPlayer *player = source->attached;
    if (!player || !player->resource)
        return;
    if (!player->resource->metadata) {
        int all = source->buffer_count > 0;
        for (uint32_t index = 0; index < source->buffer_count; index++)
            all &= source->buffers[index]->buffer.first_init_received;
        if (!all)
            return;
        establish_metadata(player, source->duration_us);
    }
    pipes_select(player);
    update_ready_state(player);
    player->due_ms = 0;
}

// The SourceBuffer work of an append or a removal runs with the media lock let go (#108): a
// 30 MB append parses for tens of ms, and the media thread must not wait for it. The attached
// player's ticks keep off its track buffers meanwhile (tick_busy). Nothing else on the core
// thread runs during it, so nothing else touches the SourceBuffer.
static uint32_t buffer_work_begin(JsPage *page, MediaSourceObject *source)
{
    MediaPlayer *player = source->attached;
    if (player && player->resource)
        player->resource->tracks_busy++;
    return script_begin(runtime_of(page));
}

static void buffer_work_end(JsPage *page, MediaSourceObject *source, MediaResource *resource, uint32_t depth, int kind)
{
    MediaRuntime *runtime = runtime_of(page);
    script_end(runtime, depth);
    if (runtime)
        runtime->hold_kind = kind;  // what follows under the lock is still the append's (or removal's)
    MediaPlayer *player = source->attached;
    if (player && player->resource == resource && resource && resource->tracks_busy > 0)
        resource->tracks_busy--;
}

static void run_append(JsPage *page, uint32_t buffer_id)
{
    SourceBufferSlot *slot = slot_by_id(page, buffer_id);
    if (!slot || slot->removed || !slot->updating || slot->pending_kind != TASK_APPEND)
        return;
    MediaSourceObject *source = slot->source;
    MediaAppendResult result;
    MediaResource *busy = source->attached ? source->attached->resource : NULL;
    uint32_t depth = buffer_work_begin(page, source);
    int status = media_source_buffer_append(&slot->buffer, slot->pending, slot->pending_length, &result);
    buffer_work_end(page, source, busy, depth, HOLD_APPEND);
    free(slot->pending);
    slot->pending = NULL;
    slot->pending_length = 0;
    slot->updating = 0;
    if (status < 0) {
        // The append error algorithm: error, updateend, then endOfStream("decode").
        char line[256];
        snprintf(line, sizeof line, "[media] SourceBuffer append failed: %s", slot->buffer.error);
        js_tab_note(page->tab, line, strlen(line));
        queue_object_event(page, TASK_BUFFER, buffer_id, EV_ERROR);
        queue_object_event(page, TASK_BUFFER, buffer_id, EV_UPDATEEND);
        if (source->ready_state == 1) {
            source->ready_state = 2;
            queue_object_event(page, TASK_SOURCE, source->id, EV_SOURCEENDED);
            MediaPlayer *player = source->attached;
            if (player) {
                if (player->ready_state == HAVE_NOTHING) {
                    source_failure(player, slot->buffer.error);
                } else {
                    player->error_code = MEDIA_ERR_DECODE;
                    snprintf(player->error_message, sizeof player->error_message, "%s", slot->buffer.error);
                    queue_event(player, EV_ERROR);
                }
            }
        }
        return;
    }
    if (result.first_init && !slot->active) {
        // Its tracks are selected: it joins activeSourceBuffers (MSE 3.5.7 step 5).
        slot->active = 1;
        queue_list_event(page, source->id, EV_ADDSOURCEBUFFER, 1);
    }
    if (result.init_received && source->duration_us == DURATION_NAN)
        source_duration_change(source, result.init_duration_us > 0 ? result.init_duration_us : DURATION_INFINITE, NAN);
    if (result.frames > 0 && source->duration_us != DURATION_NAN && source->duration_us != DURATION_INFINITE &&
        result.group_end_us > source->duration_us)
        source_duration_change(source, result.group_end_us, NAN);
    queue_object_event(page, TASK_BUFFER, buffer_id, EV_UPDATE);
    queue_object_event(page, TASK_BUFFER, buffer_id, EV_UPDATEEND);
    source_monitor(source);
}

static void run_remove(JsPage *page, uint32_t buffer_id)
{
    SourceBufferSlot *slot = slot_by_id(page, buffer_id);
    if (!slot || slot->removed || !slot->updating || slot->pending_kind != TASK_REMOVE)
        return;
    MediaResource *busy = slot->source->attached ? slot->source->attached->resource : NULL;
    uint32_t depth = buffer_work_begin(page, slot->source);
    media_source_buffer_remove(&slot->buffer, slot->remove_start_us, slot->remove_end_us);
    buffer_work_end(page, slot->source, busy, depth, HOLD_REMOVE);
    slot->updating = 0;
    queue_object_event(page, TASK_BUFFER, buffer_id, EV_UPDATE);
    queue_object_event(page, TASK_BUFFER, buffer_id, EV_UPDATEEND);
    MediaPlayer *player = slot->source->attached;
    if (player && player->resource) {
        // Frames the decoders were fed may be gone: start feeding again from the position.
        pipeline_reset(player);
    }
    source_monitor(slot->source);
}

// ---- running a page's media ---------------------------------------------------------------------------------

// New media elements (parsed, or made by script) get players; elements with a source start loading.
static void collect(JsPage *page)
{
    Document *document = page->document;
    MediaPage *media = page->media;
    if (!page->parsed_scripts_done)
        return;
    if (document->media_elements_made == (media ? media->elements_seen : 0))
        return;
    media = media_page(page, 1);
    if (!media)
        return;
    media->elements_seen = document->media_elements_made;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (!is_media_element(document, node) || player_for(page, node))
            continue;
        MediaPlayer *player = player_make(page, node);
        if (!player)
            break;
        if (has_attribute(document, node, "src") || next_source_child(document, node, NODE_NONE) != NODE_NONE)
            load_algorithm(player);
    }
}

static void run_task(JsPage *page, MediaTask task)
{
    MediaPage *media = page->media;
    switch (task.kind) {
    case TASK_EVENT:
        if (task.player < media->player_count)
            dispatch_element_event(page, task.node, task.event);
        break;
    case TASK_PROMISES:
        if (task.player < media->player_count)
            settle_promises(media->players[task.player], task.count, task.detail);
        break;
    case TASK_SELECT:
        if (task.player < media->player_count && media->players[task.player]->load_serial == task.serial)
            run_selection(media->players[task.player]);
        break;
    case TASK_SOURCE:
        dispatch_object_event(page, "source", task.player, task.event, 0);
        break;
    case TASK_BUFFER:
        dispatch_object_event(page, "buffer", task.player, task.event, 0);
        break;
    case TASK_LIST:
        dispatch_object_event(page, "list", task.player, task.event, task.detail);
        break;
    case TASK_APPEND:
        run_append(page, task.player);
        break;
    case TASK_REMOVE:
        run_remove(page, task.player);
        break;
    default:
        break;
    }
}

// Ticks the page's players that are due (or not waiting on a running clock); ms until the
// earliest one wants the next tick, -1 none. The media thread's pass, or run_page inline.
static int64_t tick_players(JsPage *page)
{
    MediaPage *media = page->media;
    if (!media)
        return -1;
    int64_t now = now_ms(page);
    int64_t next = -1;
    for (uint32_t index = 0; index < media->player_count; index++) {
        MediaPlayer *player = media->players[index];
        if (!player->resource)
            continue;
        if (player->due_ms > now && player->resource->clock_running) {
            int64_t wait = player->due_ms - now;
            if (next < 0 || wait < next)
                next = wait;
            continue;
        }
        int64_t wait = tick(player, now);
        player->due_ms = wait >= 0 ? now + wait : -1;
        if (wait >= 0 && (next < 0 || wait < next))
            next = wait;
    }
    return next;
}

// The media thread's pass over every page of the process (the lock held).
static int64_t media_pass(MediaRuntime *runtime)
{
    int64_t next = -1;
    for (uint32_t index = 0; index < runtime->page_count; index++) {
        int64_t wait = tick_players(runtime->pages[index]);
        if (wait >= 0 && (next < 0 || wait < next))
            next = wait;
    }
    return next;
}

// Tasks that run page script: dispatched with the media lock let go (script_begin).
static int task_runs_script(int kind)
{
    return kind == TASK_EVENT || kind == TASK_PROMISES || kind == TASK_SOURCE || kind == TASK_BUFFER || kind == TASK_LIST;
}

// ---- off-screen muted autoplay (#127, video.offscreen.pause) -------------------------------------------
//
// A muted video playing only by the muted-autoplay allowance is paused while its box is off
// screen and its decoders are closed; it plays again when its box comes back into view.
// That is what Chrome does, and it bounds a page of muted autoplay videos at the ones on
// screen: deepmind.google's genie-4 blog played 13 1080p VP9 videos, 12 of them off screen,
// at ~76 MB each (NOTES.md "#124"). The page sees it: pause, then play and playing, events it
// would not get with the setting off. The top page only: a frame's box would have to be
// mapped through its iframe's, which nothing here does yet. Checked at most every
// OFFSCREEN_CHECK_MS, on the core thread, from the same layout pass getBoundingClientRect
// uses (no pass at all while no player is a candidate).
#define OFFSCREEN_CHECK_MS 250

static const char *player_play(MediaPlayer *player, int with_promise);
static void player_pause(MediaPlayer *player);

static void offscreen_pause(MediaPlayer *player)
{
    player_pause(player);
    player->offscreen_paused = 1;
    MediaResource *resource = player->resource;
    if (!resource)
        return;
    // The picture on the skin stays (shown_pts_us): the element keeps showing its last frame.
    // pipeline_reset drops what was queued and makes feeding restart from the keyframe before
    // the position, so the decoders reopen lazily in pipe_feed when it plays again.
    pipeline_reset(player);
    pipe_close(player->page, &resource->video);
    pipe_close(player->page, &resource->audio);
    for (uint32_t index = 0; index < DECODED_FRAMES; index++) {
        free(resource->frames[index].pixels);
        resource->frames[index].pixels = NULL;
        resource->frames[index].capacity = 0;
    }
}

static void offscreen_check(JsPage *page, MediaPage *media)
{
    if (!page->offscreen_video_pause || page->parent || !page->tab)
        return;
    int64_t now = now_ms(page);
    if (media->offscreen_checked_ms && now - media->offscreen_checked_ms < OFFSCREEN_CHECK_MS)
        return;
    const float *viewport = page->tab->viewport;
    if (viewport[1] <= 0)
        return;  // no view yet: nothing can be said to be on screen
    float top = viewport[3];
    float bottom = top + viewport[1];
    int checked = 0;
    for (uint32_t index = 0; index < media->player_count; index++) {
        MediaPlayer *player = media->players[index];
        if (!player->video)
            continue;
        int playing_candidate = !player->paused && player->muted_autoplaying && player_muted(player);
        if (!playing_candidate && !player->offscreen_paused)
            continue;
        checked = 1;
        float box[4];
        // No box (display: none, not in the tree) says nothing about the screen: left alone.
        if (!js_page_node_box(page, player->node, box))
            continue;
        int on_screen = box[1] < bottom && box[1] + box[3] > top;
        if (playing_candidate && !on_screen)
            offscreen_pause(player);
        else if (player->offscreen_paused && on_screen)
            player_play(player, 0);
    }
    if (checked)
        media->offscreen_checked_ms = now;
}

static int64_t run_page(JsPage *page, MediaRuntime *runtime)
{
    collect(page);
    MediaPage *media = page->media;
    if (!media)
        return -1;
    int threaded = runtime && runtime->threaded;
    for (uint32_t index = 0; index < media->player_count; index++) {
        mirror_attributes(media->players[index]);
        drawing_sync(media->players[index]);
    }
    offscreen_check(page, media);
    int64_t next = -1;
    for (int round = 0; round < 8; round++) {
        // Tasks in order; tasks they queue run in the same drain (up to a bound per run).
        uint32_t ran = 0;
        while (media->task_count > 0 && ran < 4096) {
            MediaTask task = media->tasks[0];
            memmove(media->tasks, media->tasks + 1, (media->task_count - 1) * sizeof *media->tasks);
            media->task_count--;
            if (task_runs_script(task.kind)) {
                uint32_t depth = script_begin(runtime);
                run_task(page, task);
                script_end(runtime, depth);
            } else if (task.kind == TASK_APPEND || task.kind == TASK_REMOVE) {
                hold_split(runtime, task.kind == TASK_APPEND ? HOLD_APPEND : HOLD_REMOVE);
                run_task(page, task);
                hold_split(runtime, HOLD_OTHER);
            } else {
                run_task(page, task);
            }
            ran++;
            if (!page->media)
                return -1;
        }
        // With a media thread the ticks are its; inline, they run here between task drains.
        next = threaded ? -1 : tick_players(page);
        if (media->task_count == 0)
            break;
    }
    for (uint32_t index = 0; index < media->player_count; index++)
        drawing_sync(media->players[index]);
    if (media->task_count > 0)
        next = 0;
    return next;
}

// HTML "await a stable state": the resource selection algorithm's waiting part runs when the
// script that started it has finished (js_run_pending_jobs, the microtask checkpoint), not at the
// next run of the media core: the next <script> already sees networkState EMPTY or LOADING.
static void stable_state(JsPage *page)
{
    MediaPage *media = page->media;
    for (uint32_t index = 0; media && index < media->task_count;) {
        MediaTask task = media->tasks[index];
        if (task.kind != TASK_SELECT && task.kind != TASK_DISCONNECTED) {
            index++;
            continue;
        }
        memmove(media->tasks + index, media->tasks + index + 1, (media->task_count - index - 1) * sizeof *media->tasks);
        media->task_count--;
        if (task.kind == TASK_SELECT && task.player < media->player_count && media->players[task.player]->load_serial == task.serial)
            run_selection(media->players[task.player]);
        if (task.kind == TASK_DISCONNECTED && task.player < media->player_count) {
            MediaPlayer *player = media->players[task.player];
            // HTML: removed from a Document -> at a stable state, if still out of one, the
            // internal pause steps (no resource selection).
            if (!document_is_connected(page->document, player->node)) {
                player->can_autoplay = 0;
                if (!player->paused) {
                    clock_stop(player);
                    set_paused(player, 1);
                    queue_event(player, EV_TIMEUPDATE);
                    queue_event(player, EV_PAUSE);
                    queue_promises(player, 1);
                }
            }
        }
        media = page->media;
    }
    for (uint32_t index = 0; index < page->frame_count; index++)
        stable_state(page->frames[index]);
}

// Media anywhere in this page or its frames (read on the core thread, which alone writes these).
static int tree_has_media(const JsPage *page)
{
    if (page->media || (page->document && page->document->media_elements_made > 0))
        return 1;
    for (uint32_t index = 0; index < page->frame_count; index++)
        if (tree_has_media(page->frames[index]))
            return 1;
    return 0;
}

void media_stable_state(JsPage *page)
{
    if (!tree_has_media(page))
        return;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    stable_state(page);
    media_leave(runtime);
}

static int64_t page_run(JsPage *page, MediaRuntime *runtime)
{
    int64_t next = -1;
    if (page->document && (page->media || page->document->media_elements_made > 0))
        next = run_page(page, runtime);
    for (uint32_t index = 0; index < page->frame_count; index++) {
        int64_t frame_next = page_run(page->frames[index], runtime);
        if (frame_next >= 0 && (next < 0 || frame_next < next))
            next = frame_next;
    }
    return next;
}

int64_t media_page_run(JsPage *page)
{
    if (!tree_has_media(page))
        return -1;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    int64_t next = page_run(page, runtime);
    media_leave(runtime);
    return next;
}

void media_page_gone(JsPage *page)
{
    MediaPage *media = page->media;
    if (!media)
        return;
    MediaRuntime *runtime = media_enter(page, HOLD_PAGE_END);
    runtime_remove_page(runtime, page);
    for (uint32_t index = 0; index < media->player_count; index++) {
        MediaPlayer *player = media->players[index];
        resource_end(player);
        free(player->current_src);
        player->current_src = NULL;
    }
    for (uint32_t index = 0; index < media->slot_count; index++)
        if (!media->slots[index]->removed)
            slot_release(media->slots[index]);
    free(media->tasks);
    media->tasks = NULL;
    media->task_count = 0;
    media->task_capacity = 0;
    page->media = NULL;
    media_leave(runtime);
}

void media_attribute_changed(JsPage *page, uint32_t node, const char *name, size_t name_length)
{
    Document *document = page->document;
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return;
    int tag = document->nodes[node].tag;
    if (tag == TAG_SOURCE)
        return;  // a <source>'s src changing does nothing until the next selection (HTML)
    if (tag != TAG_VIDEO && tag != TAG_AUDIO)
        return;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    MediaPlayer *existing = player_for(page, node);
    if (existing)
        mirror_attributes(existing);  // loop, autoplay, controls, muted: what a tick reads
    if (name_length == 3 && memcmp(name, "src", 3) == 0) {
        MediaPlayer *player = player_make(page, node);
        if (player && has_attribute(document, node, "src"))
            load_algorithm(player);
        media_leave(runtime);
        return;
    }
    if ((name_length == 8 && memcmp(name, "controls", 8) == 0) || (name_length == 6 && memcmp(name, "poster", 6) == 0)) {
        page->dirty = 1;
        document->layout_generation++;
    }
    media_leave(runtime);
}

void media_node_inserted(JsPage *page, uint32_t parent, uint32_t node)
{
    Document *document = page->document;
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_SOURCE)
        return;
    if (!is_media_element(document, parent))
        return;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    MediaPlayer *player = player_make(page, parent);
    if (player && player->network_state == NETWORK_EMPTY && !has_attribute(document, parent, "src"))
        load_algorithm(player);
    else if (player && player->network_state == NETWORK_NO_SOURCE && player->selection_children && player->source_child == NODE_NONE)
        try_next_child(player);
    media_leave(runtime);
}

void media_subtree_removed(JsPage *page, uint32_t root)
{
    MediaPage *media = page->media;
    if (!media)
        return;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    const Document *document = page->document;
    for (uint32_t index = 0; index < media->player_count; index++) {
        MediaPlayer *player = media->players[index];
        uint32_t node = player->node;
        while (node != NODE_NONE && node != root)
            node = document->nodes[node].parent;
        if (node != root)
            continue;
        MediaTask *task = task_push(page);
        if (task) {
            task->kind = TASK_DISCONNECTED;
            task->player = player->index;
        }
    }
    media_leave(runtime);
}

// Written under the lock: the media thread reads it (autoplay_allowed, at HAVE_ENOUGH_DATA).
void media_user_activation(JsPage *page)
{
    MediaRuntime *runtime = runtime_of(page);
    if (runtime)
        pthread_mutex_lock(&runtime->lock);
    page->user_activated = 1;
    if (runtime)
        pthread_mutex_unlock(&runtime->lock);
}

// ---- the element's natives (media.js) ------------------------------------------------------------------------

enum {
    FIELD_NETWORK_STATE, FIELD_READY_STATE, FIELD_PAUSED, FIELD_ENDED, FIELD_SEEKING, FIELD_CURRENT_TIME, FIELD_DURATION, FIELD_VOLUME,
    FIELD_MUTED, FIELD_RATE, FIELD_DEFAULT_RATE, FIELD_ERROR_CODE, FIELD_ERROR_MESSAGE, FIELD_VIDEO_WIDTH, FIELD_VIDEO_HEIGHT,
    FIELD_CURRENT_SRC, FIELD_FRAMES_TOTAL, FIELD_FRAMES_DROPPED,
};

static MediaPlayer *player_argument(JSContext *context, JSValueConst value, JsPage **page_out)
{
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return NULL;
    JsPage *owner = js_dom_page_of_node(page, value);
    if (!owner)
        owner = page;
    uint32_t node = js_dom_node_of(owner, value);
    if (node == NODE_NONE || !is_media_element(owner->document, node))
        return NULL;
    if (page_out)
        *page_out = owner;
    return player_make(owner, node);
}

static JSValue native_get(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    int32_t field = 0;
    if (argument_count < 2 || JS_ToInt32(context, &field, arguments[1]) != 0)
        return JS_UNDEFINED;
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (!player)
        return JS_UNDEFINED;
    switch (field) {
    case FIELD_NETWORK_STATE:
        return JS_NewInt32(context, player->network_state);
    case FIELD_READY_STATE:
        return JS_NewInt32(context, player->ready_state);
    case FIELD_PAUSED:
        return JS_NewBool(context, player->paused);
    case FIELD_ENDED:
        return JS_NewBool(context, has_ended(player));
    case FIELD_SEEKING:
        return JS_NewBool(context, player->seeking);
    case FIELD_CURRENT_TIME:
        if (player->ready_state == HAVE_NOTHING && player->default_start_us != 0)
            return JS_NewFloat64(context, player->default_start_seconds);
        return JS_NewFloat64(context, (double)playback_position(player) / 1e6);
    case FIELD_DURATION:
        if (player->source_kind == SOURCE_MSE && player->resource && player->resource->source)
            return JS_NewFloat64(context, player->resource->source->duration_seconds);
        return JS_NewFloat64(context, us_to_seconds(player->duration_us));
    case FIELD_VOLUME:
        return JS_NewFloat64(context, player->volume);
    case FIELD_MUTED:
        return JS_NewBool(context, player_muted(player));
    case FIELD_RATE:
        return JS_NewFloat64(context, player->playback_rate);
    case FIELD_DEFAULT_RATE:
        return JS_NewFloat64(context, player->default_playback_rate);
    case FIELD_ERROR_CODE:
        return JS_NewInt32(context, player->error_code);
    case FIELD_ERROR_MESSAGE:
        return JS_NewString(context, player->error_message);
    case FIELD_VIDEO_WIDTH:
    case FIELD_VIDEO_HEIGHT: {
        if (player->ready_state == HAVE_NOTHING)
            return JS_NewInt32(context, 0);
        return JS_NewInt32(context, (int32_t)(field == FIELD_VIDEO_WIDTH ? player->natural_width : player->natural_height));
    }
    case FIELD_CURRENT_SRC:
        return JS_NewString(context, player->current_src ? player->current_src : "");
    case FIELD_FRAMES_TOTAL:
        return JS_NewFloat64(context, (double)(player->frames_shown + player->frames_dropped));
    case FIELD_FRAMES_DROPPED:
        return JS_NewFloat64(context, (double)player->frames_dropped);
    default:
        return JS_UNDEFINED;
    }
}

// set(element, field, value): volume, muted, rates, currentTime. Returns an error name or undefined.
static JSValue native_set(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    int32_t field = 0;
    if (argument_count < 3 || JS_ToInt32(context, &field, arguments[1]) != 0)
        return JS_UNDEFINED;
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (!player)
        return JS_UNDEFINED;
    double value = 0;
    if (field != FIELD_MUTED && JS_ToFloat64(context, &value, arguments[2]) != 0)
        return JS_EXCEPTION;
    switch (field) {
    case FIELD_VOLUME:
        if (!(value >= 0 && value <= 1))
            return JS_NewString(context, "IndexSizeError");
        if (player->volume != value) {
            player->volume = value;
            queue_event(player, EV_VOLUMECHANGE);
        }
        break;
    case FIELD_MUTED: {
        int muted = JS_ToBool(context, arguments[2]);
        int was = player_muted(player);
        player->muted_latched = 1;
        player->muted = (uint8_t)muted;
        if (was != muted) {
            queue_event(player, EV_VOLUMECHANGE);
            // Unmuting without a gesture pauses a muted autoplay (the policy's other half).
            if (!muted && !player->paused && !autoplay_allowed(player)) {
                clock_stop(player);
                set_paused(player, 1);
                queue_event(player, EV_TIMEUPDATE);
                queue_event(player, EV_PAUSE);
            }
        }
        break;
    }
    case FIELD_RATE:
    case FIELD_DEFAULT_RATE: {
        if (!isfinite(value))
            return JS_NewString(context, "NotSupportedError");
        double *target = field == FIELD_RATE ? &player->playback_rate : &player->default_playback_rate;
        if (*target != value) {
            int running = player->resource && player->resource->clock_running;
            if (running)
                clock_stop(player);
            *target = value;
            queue_event(player, EV_RATECHANGE);
        }
        break;
    }
    case FIELD_CURRENT_TIME:
        if (!isfinite(value))
            return JS_NewString(context, "TypeError");
        if (player->ready_state == HAVE_NOTHING)
            player->default_start_seconds = value;
        seek_to(player, seconds_to_us(value));
        player->due_ms = 0;
        break;
    default:
        break;
    }
    return JS_UNDEFINED;
}

// HTML play(): NULL when it went ahead (with_promise: a promise joined the pending ones), else
// the rejection's name.
static const char *player_play(MediaPlayer *player, int with_promise)
{
    if (player->error_code == MEDIA_ERR_SRC_NOT_SUPPORTED)
        return "NotSupportedError";
    if (!autoplay_allowed(player))
        return "NotAllowedError";
    if (with_promise)
        player->pending_promises++;
    if (player->network_state == NETWORK_EMPTY)
        load_algorithm(player);
    if (player->deferred) {
        player->deferred = 0;
        player->network_state = NETWORK_LOADING;
        size_t src_length = 0;
        const char *src = document_attribute(player->page->document, player->node, "src", &src_length);
        if (src && try_url(player, src, src_length) != 0)
            source_failure(player, "the URL cannot be fetched here");
        else if (!src)
            try_next_child(player);
    }
    if (has_ended(player))
        seek_to(player, 0);
    player->offscreen_paused = 0;
    if (player->paused) {
        player->muted_autoplaying = !page_has_gesture(player);
        set_paused(player, 0);
        queue_event(player, EV_PLAY);
        if (player->ready_state <= HAVE_CURRENT_DATA)
            queue_event(player, EV_WAITING);
        else
            notify_playing(player);
    } else if (player->ready_state >= HAVE_FUTURE_DATA) {
        queue_promises(player, 0);
    }
    player->can_autoplay = 0;
    player->ended_handled = 0;
    player->due_ms = 0;
    return NULL;
}

static void player_pause(MediaPlayer *player)
{
    if (player->network_state == NETWORK_EMPTY)
        load_algorithm(player);
    player->can_autoplay = 0;
    player->offscreen_paused = 0;
    if (!player->paused) {
        clock_stop(player);
        set_paused(player, 1);
        queue_event(player, EV_TIMEUPDATE);
        queue_event(player, EV_PAUSE);
        queue_promises(player, 1);
    }
}

// play(element): undefined when a promise was added to the pending ones, else the rejection name.
static JSValue native_play(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_UNDEFINED;
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (!player)
        return JS_NewString(context, "NotSupportedError");
    const char *rejection = player_play(player, 1);
    return rejection ? JS_NewString(context, rejection) : JS_UNDEFINED;
}

static JSValue native_pause(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_UNDEFINED;
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (player)
        player_pause(player);
    return JS_UNDEFINED;
}

// A tap on a media element with controls (or inside one): play or pause, as its button would.
// The tap is the user gesture, so unmuted play is allowed. Returns 1 when it acted.
int media_controls_tap(JsPage *page, uint32_t node)
{
    Document *document = page->document;
    while (node != NODE_NONE && node < document->node_count && !is_media_element(document, node))
        node = document->nodes[node].parent;
    if (node == NODE_NONE || node >= document->node_count || !has_attribute(document, node, "controls"))
        return 0;
    MediaRuntime *runtime = media_enter(page, HOLD_OTHER);
    MediaPlayer *player = player_make(page, node);
    if (player && player->paused)
        player_play(player, 0);
    else if (player)
        player_pause(player);
    media_leave(runtime);
    return player != NULL;
}

static JSValue native_load(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_UNDEFINED;
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (player)
        load_algorithm(player);
    return JS_UNDEFINED;
}

static JSValue ranges_value(JSContext *context, const MediaRange *ranges, uint32_t count)
{
    JSValue array = JS_NewArray(context);
    for (uint32_t index = 0; index < count; index++) {
        JS_SetPropertyUint32(context, array, index * 2, JS_NewFloat64(context, (double)ranges[index].start_us / 1e6));
        JS_SetPropertyUint32(context, array, index * 2 + 1, JS_NewFloat64(context, (double)ranges[index].end_us / 1e6));
    }
    return array;
}

// ranges(element, which): 0 buffered, 1 seekable, 2 played (flat [start, end, ...] in seconds).
static JSValue native_ranges(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    int32_t which = 0;
    if (argument_count < 2 || JS_ToInt32(context, &which, arguments[1]) != 0)
        return JS_NewArray(context);
    MediaPlayer *player = player_argument(context, arguments[0], NULL);
    if (!player)
        return JS_NewArray(context);
    MediaRange ranges[64];
    uint32_t count = 0;
    if (which == 0) {
        count = element_buffered(player, ranges, 64);
    } else if (which == 1) {
        if (player->duration_us != DURATION_NAN && (player->ready_state >= HAVE_METADATA || player->source_kind == SOURCE_MSE)) {
            MediaResource *resource = player->resource;
            if (player->duration_us == DURATION_INFINITE) {
                // MSE 2.4.x seekable: the live range united with buffered, else 0 to buffered's end.
                MediaRange buffered[64];
                uint32_t buffered_count = element_buffered(player, buffered, 64);
                if (resource && resource->source && resource->source->has_live_range) {
                    ranges[0].start_us = resource->source->live_start_us;
                    ranges[0].end_us = resource->source->live_end_us;
                    if (buffered_count > 0) {
                        if (buffered[0].start_us < ranges[0].start_us)
                            ranges[0].start_us = buffered[0].start_us;
                        if (buffered[buffered_count - 1].end_us > ranges[0].end_us)
                            ranges[0].end_us = buffered[buffered_count - 1].end_us;
                    }
                    count = 1;
                } else if (buffered_count > 0) {
                    ranges[0].start_us = 0;
                    ranges[0].end_us = buffered[buffered_count - 1].end_us;
                    count = 1;
                }
            } else {
                ranges[0].start_us = 0;
                ranges[0].end_us = player->duration_us;
                count = 1;
            }
        }
    } else {
        for (uint32_t index = 0; index < player->played_count; index++)
            ranges[count++] = player->played[index];
        if (player->played_from_us >= 0) {
            // The stretch playing now, up to where the clock is.
            int64_t now = playback_position(player);
            MediaRange live = {player->played_from_us, now};
            if (live.end_us > live.start_us && count < 64) {
                uint32_t at = count;
                while (at > 0 && ranges[at - 1].start_us > live.start_us) {
                    ranges[at] = ranges[at - 1];
                    at--;
                }
                ranges[at] = live;
                count++;
                uint32_t merged = 0;
                for (uint32_t index = 0; index < count; index++) {
                    if (merged > 0 && ranges[index].start_us <= ranges[merged - 1].end_us) {
                        if (ranges[index].end_us > ranges[merged - 1].end_us)
                            ranges[merged - 1].end_us = ranges[index].end_us;
                    } else {
                        ranges[merged++] = ranges[index];
                    }
                }
                count = merged;
            }
        }
    }
    return ranges_value(context, ranges, count);
}

static JSValue native_can_play_type(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || argument_count < 1)
        return JS_NewString(context, "");
    size_t length = 0;
    const char *type = JS_ToCStringLen(context, &length, arguments[0]);
    if (!type)
        return JS_EXCEPTION;
    int answer = media_type_support(type, length, codec_query, (void *)platform_of(page), NULL);
    JS_FreeCString(context, type);
    return JS_NewString(context, answer == MEDIA_SUPPORT_PROBABLY ? "probably" : answer == MEDIA_SUPPORT_MAYBE ? "maybe" : "");
}

// ---- MediaSource natives ---------------------------------------------------------------------------------

static JSValue native_source_create(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = JS_GetContextOpaque(context);
    MediaPage *media = page ? media_page(page, 1) : NULL;
    if (!media || media->source_count == SOURCES_PER_PAGE)
        return JS_NewString(context, "QuotaExceededError");
    if (media->source_count == media->source_capacity) {
        uint32_t capacity = media->source_capacity ? media->source_capacity * 2 : 8;
        MediaSourceObject **grown = arena_resize(page->document->arena, media->sources, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        media->sources = grown;
        media->source_capacity = capacity;
    }
    MediaSourceObject *source = arena_alloc(page->document->arena, sizeof *source);
    if (!source)
        return JS_ThrowOutOfMemory(context);
    memset(source, 0, sizeof *source);
    source->id = ++media->next_source_id;
    source->page = page;
    source->duration_us = DURATION_NAN;
    source->duration_seconds = NAN;
    media->sources[media->source_count++] = source;
    return JS_NewUint32(context, source->id);
}

static MediaSourceObject *source_argument(JSContext *context, JSValueConst value)
{
    JsPage *page = JS_GetContextOpaque(context);
    uint32_t id = 0;
    if (!page || JS_ToUint32(context, &id, value) != 0)
        return NULL;
    return source_by_id(page, id);
}

// sourceState(id): [readyState, duration seconds, buffer ids...]
static JSValue native_source_state(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 0 ? source_argument(context, arguments[0]) : NULL;
    JSValue array = JS_NewArray(context);
    if (!source)
        return array;
    JS_SetPropertyUint32(context, array, 0, JS_NewInt32(context, source->ready_state));
    JS_SetPropertyUint32(context, array, 1, JS_NewFloat64(context, source->duration_seconds));
    JSValue all = JS_NewArray(context);
    JSValue active = JS_NewArray(context);
    uint32_t active_count = 0;
    for (uint32_t index = 0; index < source->buffer_count; index++) {
        JS_SetPropertyUint32(context, all, index, JS_NewUint32(context, source->buffers[index]->id));
        if (source->buffers[index]->active)
            JS_SetPropertyUint32(context, active, active_count++, JS_NewUint32(context, source->buffers[index]->id));
    }
    JS_SetPropertyUint32(context, array, 2, all);
    JS_SetPropertyUint32(context, array, 3, active);
    return array;
}

static int any_updating(const MediaSourceObject *source)
{
    for (uint32_t index = 0; index < source->buffer_count; index++)
        if (source->buffers[index]->updating)
            return 1;
    return 0;
}

static JSValue native_source_set_duration(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 1 ? source_argument(context, arguments[0]) : NULL;
    double value = 0;
    if (!source || JS_ToFloat64(context, &value, arguments[1]) != 0)
        return JS_NewString(context, "InvalidStateError");
    if (isnan(value) || value < 0)
        return JS_NewString(context, "TypeError");
    if (source->ready_state != 1 || any_updating(source))
        return JS_NewString(context, "InvalidStateError");
    int64_t duration = seconds_to_us(value);
    // Not below what is buffered (MSE 2.4.6 duration change: that would remove media).
    int64_t highest = 0;
    for (uint32_t slot = 0; slot < source->buffer_count; slot++) {
        MediaSourceBuffer *buffer = &source->buffers[slot]->buffer;
        for (uint32_t index = 0; index < buffer->track_count; index++) {
            const TrackBuffer *track = &buffer->tracks[index];
            for (uint32_t sample = 0; sample < track->count; sample++)
                if (track->samples[sample].pts_us > highest)
                    highest = track->samples[sample].pts_us;
        }
    }
    if (duration < highest)
        return JS_NewString(context, "InvalidStateError");
    source_duration_change(source, duration, value);
    return JS_UNDEFINED;
}

// addSourceBuffer(id, type) -> buffer id, or the error name.
static JSValue native_source_add(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 1 ? source_argument(context, arguments[0]) : NULL;
    if (!source)
        return JS_NewString(context, "InvalidStateError");
    JsPage *page = source->page;
    size_t length = 0;
    const char *type = JS_ToCStringLen(context, &length, arguments[1]);
    if (!type)
        return JS_EXCEPTION;
    int format = MEDIA_FORMAT_NONE;
    int answer = length == 0 ? -1 : media_type_support(type, length, codec_query, (void *)platform_of(page), &format);
    JSValue result;
    MediaPage *media = page->media;
    if (answer < 0) {
        result = JS_NewString(context, "TypeError");
    } else if (answer == MEDIA_SUPPORT_NO || (format == MEDIA_FORMAT_MP3 && answer != MEDIA_SUPPORT_MAYBE)) {
        result = JS_NewString(context, "NotSupportedError");
    } else if (source->ready_state != 1) {
        result = JS_NewString(context, "InvalidStateError");
    } else if (source->buffer_count == SOURCE_BUFFERS_PER_SOURCE || !media ||
               media->slot_count == SOURCES_PER_PAGE * SOURCE_BUFFERS_PER_SOURCE) {
        result = JS_NewString(context, "QuotaExceededError");
    } else if (media->slot_count == media->slot_capacity &&
               !(media->slots = arena_resize(page->document->arena, media->slots,
                                             (size_t)(media->slot_capacity = media->slot_capacity ? media->slot_capacity * 2 : 8) *
                                                 sizeof *media->slots))) {
        result = JS_ThrowOutOfMemory(context);
    } else {
        SourceBufferSlot *slot = arena_alloc(page->document->arena, sizeof *slot);
        if (!slot) {
            result = JS_ThrowOutOfMemory(context);
        } else {
            memset(slot, 0, sizeof *slot);
            slot->id = ++media->next_buffer_id;
            slot->source = source;
            snprintf(slot->type, sizeof slot->type, "%.*s", (int)length, type);
            media_source_buffer_init(&slot->buffer, format, codec_query, (void *)platform_of(page));
            source->buffers[source->buffer_count++] = slot;
            media->slots[media->slot_count++] = slot;
            queue_list_event(page, source->id, EV_ADDSOURCEBUFFER, 0);
            // audio/mpeg has no timestamps of its own: MSE's "generate timestamps" (sequence mode).
            if (format == MEDIA_FORMAT_MP3) {
                slot->buffer.generate_timestamps = 1;
                media_source_buffer_set_mode(&slot->buffer, MEDIA_APPEND_SEQUENCE);
            }
            result = JS_NewUint32(context, slot->id);
        }
    }
    JS_FreeCString(context, type);
    return result;
}

static SourceBufferSlot *slot_argument(JSContext *context, JSValueConst value)
{
    JsPage *page = JS_GetContextOpaque(context);
    uint32_t id = 0;
    if (!page || JS_ToUint32(context, &id, value) != 0)
        return NULL;
    return slot_by_id(page, id);
}

static JSValue native_source_remove(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 1 ? source_argument(context, arguments[0]) : NULL;
    SourceBufferSlot *slot = argument_count > 1 ? slot_argument(context, arguments[1]) : NULL;
    if (!source || !slot || slot->source != source || slot->removed)
        return JS_NewString(context, "NotFoundError");
    JsPage *page = source->page;
    if (slot->updating) {
        slot->updating = 0;
        queue_object_event(page, TASK_BUFFER, slot->id, EV_ABORT);
        queue_object_event(page, TASK_BUFFER, slot->id, EV_UPDATEEND);
    }
    uint32_t kept = 0;
    for (uint32_t index = 0; index < source->buffer_count; index++)
        if (source->buffers[index] != slot)
            source->buffers[kept++] = source->buffers[index];
    source->buffer_count = kept;
    if (source->attached && source->attached->resource)
        pipes_select(source->attached);  // its tracks are about to be freed
    if (slot->active)
        queue_list_event(page, source->id, EV_REMOVESOURCEBUFFER, 1);
    queue_list_event(page, source->id, EV_REMOVESOURCEBUFFER, 0);
    slot_release(slot);
    return JS_UNDEFINED;
}

// endOfStream(id, error): error "" for none, "network" or "decode".
static JSValue native_source_end(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 1 ? source_argument(context, arguments[0]) : NULL;
    if (!source || source->ready_state != 1 || any_updating(source))
        return JS_NewString(context, "InvalidStateError");
    size_t length = 0;
    const char *error = JS_ToCStringLen(context, &length, arguments[1]);
    if (!error)
        return JS_EXCEPTION;
    JsPage *page = source->page;
    source->ready_state = 2;
    queue_object_event(page, TASK_SOURCE, source->id, EV_SOURCEENDED);
    MediaPlayer *player = source->attached;
    if (length == 0) {
        source_duration_change(source, source_highest_end(source), NAN);
        if (player && player->resource) {
            pipes_select(player);
            source_monitor(source);
        }
    } else if (player) {
        int network = length == 7 && memcmp(error, "network", 7) == 0;
        if (player->ready_state == HAVE_NOTHING) {
            source_failure(player, network ? "endOfStream('network')" : "endOfStream('decode')");
        } else {
            player->error_code = network ? MEDIA_ERR_NETWORK : MEDIA_ERR_DECODE;
            snprintf(player->error_message, sizeof player->error_message, "endOfStream('%s')", network ? "network" : "decode");
            queue_event(player, EV_ERROR);
        }
    }
    JS_FreeCString(context, error);
    if (player)
        player->due_ms = 0;
    return JS_UNDEFINED;
}

static JSValue native_source_live(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 0 ? source_argument(context, arguments[0]) : NULL;
    if (!source || source->ready_state != 1)
        return JS_NewString(context, "InvalidStateError");
    if (argument_count < 3) {
        source->has_live_range = 0;
        return JS_UNDEFINED;
    }
    double start = 0;
    double end = 0;
    if (JS_ToFloat64(context, &start, arguments[1]) != 0 || JS_ToFloat64(context, &end, arguments[2]) != 0)
        return JS_EXCEPTION;
    if (!(start >= 0) || !(end >= start))
        return JS_NewString(context, "TypeError");
    source->has_live_range = 1;
    source->live_start_us = seconds_to_us(start);
    source->live_end_us = seconds_to_us(end);
    return JS_UNDEFINED;
}

static JSValue native_url_register(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    MediaSourceObject *source = argument_count > 1 ? source_argument(context, arguments[0]) : NULL;
    if (!source)
        return JS_UNDEFINED;
    JsPage *page = source->page;
    MediaPage *media = page->media;
    size_t length = 0;
    const char *url = JS_ToCStringLen(context, &length, arguments[1]);
    if (!url)
        return JS_EXCEPTION;
    if (media->url_count == media->url_capacity) {
        uint32_t capacity = media->url_capacity ? media->url_capacity * 2 : 8;
        MediaUrl *grown = arena_resize(page->document->arena, media->urls, (size_t)capacity * sizeof *grown);
        if (!grown) {
            JS_FreeCString(context, url);
            return JS_ThrowOutOfMemory(context);
        }
        media->urls = grown;
        media->url_capacity = capacity;
    }
    char *copy = arena_alloc(page->document->arena, length + 1);
    if (copy) {
        memcpy(copy, url, length);
        copy[length] = 0;
        media->urls[media->url_count].url = copy;
        media->urls[media->url_count].source = source->id;
        media->url_count++;
    }
    JS_FreeCString(context, url);
    return JS_UNDEFINED;
}

static JSValue native_url_revoke(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || !page->media || argument_count < 1)
        return JS_UNDEFINED;
    MediaPage *media = page->media;
    const char *url = JS_ToCString(context, arguments[0]);
    if (!url)
        return JS_EXCEPTION;
    for (uint32_t index = 0; index < media->url_count; index++) {
        if (strcmp(media->urls[index].url, url) != 0)
            continue;
        // An element whose src named this URL before the revoke, with its selection still
        // waiting for a stable state, gets the MediaSource anyway (browsers resolve it when src
        // is set). Later uses of the URL find nothing.
        for (uint32_t player = 0; player < media->player_count; player++) {
            MediaPlayer *waiting = media->players[player];
            size_t length = 0;
            const char *src = document_attribute(page->document, waiting->node, "src", &length);
            if (src && waiting->network_state == NETWORK_NO_SOURCE && length >= 5 && strstr(url, "blob:") == url &&
                strlen(url) >= length && memcmp(url + strlen(url) - length, src, length) == 0)
                waiting->revoked_source = media->urls[index].source;
        }
        media->urls[index] = media->urls[--media->url_count];
        break;
    }
    JS_FreeCString(context, url);
    return JS_UNDEFINED;
}

// ---- SourceBuffer natives ----------------------------------------------------------------------------

static int64_t current_position(MediaSourceObject *source)
{
    MediaPlayer *player = source->attached;
    if (!player)
        return 0;
    return playback_position(player);
}

// appendBuffer(id, bytes): MSE "prepare append", then the bytes wait for the append task.
static JSValue native_buffer_append(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 1 ? slot_argument(context, arguments[0]) : NULL;
    if (!slot || slot->removed)
        return JS_NewString(context, "InvalidStateError");
    MediaSourceObject *source = slot->source;
    if (slot->updating)
        return JS_NewString(context, "InvalidStateError");
    MediaPlayer *player = source->attached;
    if (player && player->error_code)
        return JS_NewString(context, "InvalidStateError");
    size_t length = 0;
    size_t offset = 0;
    size_t element_size = 0;
    JSValue buffer = JS_GetTypedArrayBuffer(context, arguments[1], &offset, &length, &element_size);
    uint8_t *bytes;
    size_t size;
    if (JS_IsException(buffer)) {
        JS_FreeValue(context, JS_GetException(context));
        bytes = JS_GetArrayBuffer(context, &size, arguments[1]);
        if (!bytes) {
            JS_FreeValue(context, JS_GetException(context));
            return JS_NewString(context, "TypeError");
        }
        offset = 0;
        length = size;
    } else {
        bytes = JS_GetArrayBuffer(context, &size, buffer);
        JS_FreeValue(context, buffer);
        if (!bytes || offset + length > size)
            return JS_NewString(context, "TypeError");
    }
    JsPage *page = source->page;
    if (source->ready_state == 2) {
        source->ready_state = 1;
        queue_object_event(page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
    }
    if (media_source_buffer_prepare(&slot->buffer, length, current_position(source)) < 0)
        return JS_NewString(context, "QuotaExceededError");
    uint8_t *copy = malloc(length > 0 ? length : 1);
    if (!copy)
        return JS_NewString(context, "QuotaExceededError");
    if (length) {
        // Tens of MB copy for ms: not with the media thread waiting (#108). The bytes are the
        // page's ArrayBuffer; only this thread runs script, so nothing changes them meanwhile.
        MediaRuntime *runtime = runtime_of(page);
        uint32_t depth = script_begin(runtime);
        memcpy(copy, bytes + offset, length);
        script_end(runtime, depth);
    }
    slot->pending = copy;
    slot->pending_length = length;
    slot->updating = 1;
    slot->pending_kind = TASK_APPEND;
    queue_object_event(page, TASK_BUFFER, slot->id, EV_UPDATESTART);
    queue_object_event(page, TASK_APPEND, slot->id, 0);
    return JS_UNDEFINED;
}

static JSValue native_buffer_abort(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 0 ? slot_argument(context, arguments[0]) : NULL;
    if (!slot || slot->removed || slot->source->ready_state != 1)
        return JS_NewString(context, "InvalidStateError");
    if (slot->updating && slot->pending_kind == TASK_REMOVE)
        return JS_NewString(context, "InvalidStateError");
    JsPage *page = slot->source->page;
    if (slot->updating) {
        free(slot->pending);
        slot->pending = NULL;
        slot->pending_length = 0;
        slot->updating = 0;
        queue_object_event(page, TASK_BUFFER, slot->id, EV_ABORT);
        queue_object_event(page, TASK_BUFFER, slot->id, EV_UPDATEEND);
    }
    media_source_buffer_reset(&slot->buffer);
    slot->buffer.append_window_start_us = 0;
    slot->buffer.append_window_end_us = MEDIA_TIME_INFINITE;
    return JS_UNDEFINED;
}

static JSValue native_buffer_remove(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 2 ? slot_argument(context, arguments[0]) : NULL;
    if (!slot || slot->removed || slot->updating)
        return JS_NewString(context, "InvalidStateError");
    MediaSourceObject *source = slot->source;
    double start = 0;
    double end = 0;
    if (JS_ToFloat64(context, &start, arguments[1]) != 0 || JS_ToFloat64(context, &end, arguments[2]) != 0)
        return JS_EXCEPTION;
    double duration = us_to_seconds(source->duration_us);
    if (isnan(duration) || start < 0 || start > duration || !(end > start) || isnan(end))
        return JS_NewString(context, "TypeError");
    JsPage *page = source->page;
    if (source->ready_state == 2) {
        source->ready_state = 1;
        queue_object_event(page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
    }
    slot->remove_start_us = seconds_to_us(start);
    slot->remove_end_us = isinf(end) ? INT64_MAX : seconds_to_us(end);
    slot->updating = 1;
    slot->pending_kind = TASK_REMOVE;
    queue_object_event(page, TASK_BUFFER, slot->id, EV_UPDATESTART);
    queue_object_event(page, TASK_REMOVE, slot->id, 0);
    return JS_UNDEFINED;
}

enum {
    BUFFER_UPDATING, BUFFER_MODE, BUFFER_OFFSET, BUFFER_WINDOW_START, BUFFER_WINDOW_END, BUFFER_REMOVED,
};

static JSValue native_buffer_get(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 0 ? slot_argument(context, arguments[0]) : NULL;
    JSValue array = JS_NewArray(context);
    if (!slot)
        return array;
    JS_SetPropertyUint32(context, array, BUFFER_UPDATING, JS_NewBool(context, slot->updating));
    JS_SetPropertyUint32(context, array, BUFFER_MODE, JS_NewString(context, slot->buffer.mode == MEDIA_APPEND_SEQUENCE ? "sequence" : "segments"));
    double offset = slot->buffer.timestamp_offset_us == slot->offset_us ? slot->offset_seconds : (double)slot->buffer.timestamp_offset_us / 1e6;
    JS_SetPropertyUint32(context, array, BUFFER_OFFSET, JS_NewFloat64(context, offset));
    JS_SetPropertyUint32(context, array, BUFFER_WINDOW_START, JS_NewFloat64(context, (double)slot->buffer.append_window_start_us / 1e6));
    JS_SetPropertyUint32(context, array, BUFFER_WINDOW_END,
                         JS_NewFloat64(context, slot->buffer.append_window_end_us == MEDIA_TIME_INFINITE ? INFINITY
                                                                                                      : (double)slot->buffer.append_window_end_us / 1e6));
    JS_SetPropertyUint32(context, array, BUFFER_REMOVED, JS_NewBool(context, slot->removed));
    return array;
}

// set(id, field, value) -> error name or undefined (the IDL setters' checks).
static JSValue native_buffer_set(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 2 ? slot_argument(context, arguments[0]) : NULL;
    int32_t field = 0;
    if (!slot || JS_ToInt32(context, &field, arguments[1]) != 0)
        return JS_NewString(context, "InvalidStateError");
    if (slot->removed || slot->updating)
        return JS_NewString(context, "InvalidStateError");
    MediaSourceObject *source = slot->source;
    // In the middle of a media segment (MSE append state PARSING_MEDIA_SEGMENT) mode and
    // timestampOffset cannot change: frames already read used the old ones.
    const MediaDemuxer *demuxer = &slot->buffer.demuxer;
    int mid_segment = demuxer->mp4_moof_pending || demuxer->webm_in_cluster || (slot->buffer.input_length > 0 && demuxer->have_init);
    if ((field == BUFFER_MODE || field == BUFFER_OFFSET) && mid_segment)
        return JS_NewString(context, "InvalidStateError");
    if (field == BUFFER_MODE) {
        const char *mode = JS_ToCString(context, arguments[2]);
        if (!mode)
            return JS_EXCEPTION;
        int sequence = strcmp(mode, "sequence") == 0;
        JS_FreeCString(context, mode);
        if (!sequence && slot->buffer.generate_timestamps)
            return JS_NewString(context, "TypeError");
        if (source->ready_state == 2) {
            source->ready_state = 1;
            queue_object_event(source->page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
        }
        media_source_buffer_set_mode(&slot->buffer, sequence ? MEDIA_APPEND_SEQUENCE : MEDIA_APPEND_SEGMENTS);
        return JS_UNDEFINED;
    }
    double value = 0;
    if (JS_ToFloat64(context, &value, arguments[2]) != 0)
        return JS_EXCEPTION;
    if (field == BUFFER_OFFSET) {
        if (source->ready_state == 2) {
            source->ready_state = 1;
            queue_object_event(source->page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
        }
        slot->buffer.timestamp_offset_us = seconds_to_us(value);
        slot->offset_seconds = value;
        slot->offset_us = slot->buffer.timestamp_offset_us;
        if (slot->buffer.mode == MEDIA_APPEND_SEQUENCE) {
            slot->buffer.group_start_us = slot->buffer.timestamp_offset_us;
            slot->buffer.have_group_start = 1;
        }
    } else if (field == BUFFER_WINDOW_START) {
        if (!(value >= 0) || isinf(value) || value >= us_to_seconds(slot->buffer.append_window_end_us))
            return JS_NewString(context, "TypeError");
        slot->buffer.append_window_start_us = seconds_to_us(value);
    } else if (field == BUFFER_WINDOW_END) {
        if (isnan(value) || value <= (double)slot->buffer.append_window_start_us / 1e6)
            return JS_NewString(context, "TypeError");
        slot->buffer.append_window_end_us = isinf(value) ? MEDIA_TIME_INFINITE : seconds_to_us(value);
    }
    return JS_UNDEFINED;
}

static JSValue native_buffer_ranges(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 0 ? slot_argument(context, arguments[0]) : NULL;
    if (!slot || slot->removed)
        return JS_NewArray(context);
    MediaRange ranges[64];
    // A SourceBuffer's own highest end (MSE SourceBuffer.buffered); the element's uses all of them.
    uint32_t count = media_source_buffer_ranges(&slot->buffer, slot->source->ready_state == 2 ? 1 : 0, ranges, 64);
    return ranges_value(context, ranges, count < 64 ? count : 64);
}

static JSValue native_buffer_change_type(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    SourceBufferSlot *slot = argument_count > 1 ? slot_argument(context, arguments[0]) : NULL;
    if (!slot || slot->removed || slot->updating)
        return JS_NewString(context, "InvalidStateError");
    size_t length = 0;
    const char *type = JS_ToCStringLen(context, &length, arguments[1]);
    if (!type)
        return JS_EXCEPTION;
    int format = MEDIA_FORMAT_NONE;
    int answer = length == 0 ? -1 : media_type_support(type, length, codec_query, (void *)platform_of(slot->source->page), &format);
    JS_FreeCString(context, type);
    if (answer < 0)
        return JS_NewString(context, "TypeError");
    if (answer == MEDIA_SUPPORT_NO)
        return JS_NewString(context, "NotSupportedError");
    MediaSourceObject *source = slot->source;
    if (source->ready_state == 2) {
        source->ready_state = 1;
        queue_object_event(source->page, TASK_SOURCE, source->id, EV_SOURCEOPEN);
    }
    if (format != slot->buffer.format) {
        // Another container: the parser starts over; the track buffers stay.
        media_demux_free(&slot->buffer.demuxer);
        media_demux_init(&slot->buffer.demuxer, format, 1);
        slot->buffer.format = format;
    }
    media_source_buffer_reset(&slot->buffer);
    // A byte stream without timestamps (audio/mpeg) puts the buffer in sequence mode (MSE changeType).
    slot->buffer.generate_timestamps = format == MEDIA_FORMAT_MP3;
    if (slot->buffer.generate_timestamps)
        media_source_buffer_set_mode(&slot->buffer, MEDIA_APPEND_SEQUENCE);
    return JS_UNDEFINED;
}

// MSE's answer, as WPT pins it: WebM needs its codecs named (VP8, VP9 or AV1 is ambiguous), mp4
// may leave them out, audio/mpeg must name none (its byte stream format has no codecs parameter).
static int mse_supported(int answer, int format)
{
    if (format == MEDIA_FORMAT_MP3)
        return answer == MEDIA_SUPPORT_MAYBE;
    if (format == MEDIA_FORMAT_MP4)
        return answer != MEDIA_SUPPORT_NO;
    return answer == MEDIA_SUPPORT_PROBABLY;
}

static JSValue native_is_type_supported(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || argument_count < 1)
        return JS_FALSE;
    size_t length = 0;
    const char *type = JS_ToCStringLen(context, &length, arguments[0]);
    if (!type)
        return JS_EXCEPTION;
    int format = MEDIA_FORMAT_NONE;
    int answer = media_type_support(type, length, codec_query, (void *)platform_of(page), &format);
    JS_FreeCString(context, type);
    return JS_NewBool(context, mse_supported(answer, format));
}

static const struct {
    const char *name;
    JSCFunction *function;
    int length;
} media_natives[] = {
    {"get", native_get, 2}, {"set", native_set, 3}, {"play", native_play, 1}, {"pause", native_pause, 1}, {"load", native_load, 1},
    {"ranges", native_ranges, 2}, {"canPlayType", native_can_play_type, 1}, {"isTypeSupported", native_is_type_supported, 1},
    {"sourceCreate", native_source_create, 0}, {"sourceState", native_source_state, 1}, {"sourceSetDuration", native_source_set_duration, 2},
    {"sourceAdd", native_source_add, 2}, {"sourceRemove", native_source_remove, 2}, {"sourceEnd", native_source_end, 2},
    {"sourceLive", native_source_live, 3}, {"urlRegister", native_url_register, 2}, {"urlRevoke", native_url_revoke, 1},
    {"bufferAppend", native_buffer_append, 2}, {"bufferAbort", native_buffer_abort, 1}, {"bufferRemove", native_buffer_remove, 3},
    {"bufferGet", native_buffer_get, 1}, {"bufferSet", native_buffer_set, 3}, {"bufferRanges", native_buffer_ranges, 1},
    {"bufferChangeType", native_buffer_change_type, 2},
};

// Every native runs with the media lock held (#108): one place takes it, so no native can
// return early past an unlock.
static JSValue native_locked(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int which)
{
    JsPage *page = JS_GetContextOpaque(context);
    MediaRuntime *runtime = page ? media_enter(page, HOLD_OTHER) : NULL;
    JSValue result = media_natives[which].function(context, this_value, argument_count, arguments);
    media_leave(runtime);
    return result;
}

JSValue js_media_natives(JSContext *context)
{
    JSValue natives = JS_NewObject(context);
    for (size_t index = 0; index < sizeof media_natives / sizeof media_natives[0]; index++)
        JS_SetPropertyStr(context, natives, media_natives[index].name,
                          JS_NewCFunctionMagic(context, native_locked, media_natives[index].name, media_natives[index].length, JS_CFUNC_generic_magic,
                                               (int)index));
    return natives;
}

// ---- about:media ----------------------------------------------------------------------------------

static uint32_t reports_of(JsPage *page, MediaReport *reports, uint32_t at, uint32_t capacity)
{
    MediaPage *media = page->media;
    for (uint32_t index = 0; media && index < media->player_count && at < capacity; index++) {
        MediaPlayer *player = media->players[index];
        MediaReport *report = &reports[at++];
        memset(report, 0, sizeof *report);
        MediaResource *resource = player->resource;
        report->node = player->node;
        report->realm = page->realm_id;
        report->video = player->video;
        report->current_src = player->current_src ? player->current_src : "";
        report->network_state = player->network_state;
        report->ready_state = player->ready_state;
        report->paused = player->paused;
        report->ended = has_ended(player);
        report->seeking = player->seeking;
        report->current_time = (double)playback_position(player) / 1e6;
        report->duration = us_to_seconds(player->duration_us);
        report->error_code = player->error_code;
        report->error_message = player->error_message;
        report->source_kind = player->source_kind;
        report->frames_decoded = player->frames_decoded;
        report->frames_shown = player->frames_shown;
        report->frames_dropped = player->frames_dropped;
        report->frames_superseded = player->frames_superseded;
        report->frames_late = player->frames_late;
        report->picture_gap_max_ms = player->picture_gap_max_ms;
        report->tick_gap_max_ms = player->tick_gap_max_ms;
        report->sink_dry = player->sink_dry;
        report->clock_moved_ago_ms = -1;
        if (!resource)
            continue;
        report->clock_running = resource->clock_running;
        report->clock_moved_ago_ms = resource->clock_moved_ms > 0 ? now_ms(page) - resource->clock_moved_ms : -1;
        MediaPipe *pipes[2] = {&resource->video, &resource->audio};
        for (int kind = 0; kind < 2; kind++) {
            report->decoder_open[kind] = pipes[kind]->decoder != 0;
            report->decoder_failed[kind] = pipes[kind]->decoder_failed;
            if (pipes[kind]->track && report->track_count < 4)
                report->codecs[report->track_count++] = pipes[kind]->track->configs[pipes[kind]->decoder_config < pipes[kind]->track->config_count
                                                                                          ? pipes[kind]->decoder_config
                                                                                          : 0]
                                                            .codec;
        }
        report->sink_open = resource->sink != 0;
        report->clock_audio = resource->clock_audio;
        report->buffered_count = element_buffered(player, report->buffered, 8);
        if (player->source_kind == SOURCE_PROGRESSIVE) {
            report->bytes_held = resource->file_length;
            report->bytes_cap = PROGRESSIVE_CAP;
        } else if (resource->source) {
            MediaSourceObject *source = resource->source;
            report->source_buffers = source->buffer_count;
            for (uint32_t slot = 0; slot < source->buffer_count; slot++) {
                size_t bytes = media_source_buffer_bytes(&source->buffers[slot]->buffer);
                report->bytes_held += bytes;
                report->bytes_cap += source->buffers[slot]->buffer.cap_bytes;
                if (slot < 2) {
                    snprintf(report->source_buffer_types[slot], sizeof report->source_buffer_types[slot], "%s", source->buffers[slot]->type);
                    report->source_buffer_mode[slot] = source->buffers[slot]->buffer.mode;
                    report->source_buffer_bytes[slot] = bytes;
                }
            }
        }
    }
    for (uint32_t index = 0; index < page->frame_count && at < capacity; index++)
        at = reports_of(page->frames[index], reports, at, capacity);
    return at;
}

static int compare_int64(const void *a, const void *b)
{
    int64_t left = *(const int64_t *)a;
    int64_t right = *(const int64_t *)b;
    return left < right ? -1 : left > right;
}

int js_process_media_due(JsProcess *process)
{
    MediaRuntime *runtime = process ? process->media_runtime : NULL;
    if (!runtime || !runtime->threaded)
        return 0;
    pthread_mutex_lock(&runtime->lock);
    int due = runtime->core_due;
    runtime->core_due = 0;
    pthread_mutex_unlock(&runtime->lock);
    return due;
}

void js_process_media_status(JsProcess *process, char *text, size_t capacity)
{
    const Platform *platform = process ? process->platform : NULL;
    if (!platform || !platform->media_status)
        return;
    MediaRuntime *runtime = process->media_runtime;
    if (runtime)
        pthread_mutex_lock(&runtime->lock);
    platform->media_status(platform->context, text, capacity);
    if (runtime)
        pthread_mutex_unlock(&runtime->lock);
}

void js_tab_media_runtime(JsTab *tab, MediaRuntimeReport *report, int percentiles)
{
    memset(report, 0, sizeof *report);
    MediaRuntime *runtime = tab->process->media_runtime;
    if (!runtime)
        return;
    pthread_mutex_lock(&runtime->lock);
    report->exists = 1;
    report->threaded = runtime->threaded;
    report->passes = runtime->passes;
    report->pass_longest_us = runtime->pass_longest_us;
    for (int kind = 0; kind < HOLD_KINDS; kind++) {
        const MediaHolds *holds = &runtime->holds[kind];
        MediaHoldReport *out = &report->holds[kind];
        out->kind = hold_names[kind];
        out->count = holds->count;
        out->longest_us = holds->longest_us;
        uint32_t kept = holds->count < HOLD_SAMPLES ? (uint32_t)holds->count : HOLD_SAMPLES;
        if (percentiles && kept > 0) {
            int64_t sorted[HOLD_SAMPLES];
            memcpy(sorted, holds->samples, kept * sizeof sorted[0]);
            qsort(sorted, kept, sizeof sorted[0], compare_int64);
            out->p99_us = sorted[(kept * 99) / 100 < kept ? (kept * 99) / 100 : kept - 1];
        }
    }
    pthread_mutex_unlock(&runtime->lock);
}

uint32_t js_tab_media_reports(JsTab *tab, MediaReport *reports, uint32_t capacity)
{
    if (!tab->page)
        return 0;
    MediaRuntime *runtime = tab->process->media_runtime;
    if (runtime)
        pthread_mutex_lock(&runtime->lock);
    uint32_t count = reports_of(tab->page, reports, 0, capacity);
    if (runtime)
        pthread_mutex_unlock(&runtime->lock);
    return count;
}
