// The media element and Media Source Extensions objects in C (#89, NOTES.md "#89"): the HTML
// media element's state machine (load algorithm, resource selection, ready states, play/pause,
// seeking, the end), the clock, decoder feeding and A/V sync; MediaSource and SourceBuffer
// state over media.c's algorithms. The element lives here, not in script, so it plays with
// JavaScript off and about:media can read it; src/js/media.js is the IDL on top.
//
// Lifetimes (one owner each):
//   MediaPage      per realm (a top page or a frame), in its page arena; made on first use.
//   MediaPlayer    one per media element that was ever seen, a record in the page arena.
//   MediaResource  what one load holds beside the arena: file bytes, track buffers, decoded
//                  frames, PCM, and the platform's decoders, sink and surface. malloc'd and
//                  given back in one step by media_resource_end (a new load, the page's end).
//   MediaSourceObject / SourceBufferSlot: records in the page arena; a SourceBuffer's track
//                  buffers are malloc'd and freed when it is removed, detached or the page ends.
#ifndef BROWSER_MEDIA_PLAYER_H
#define BROWSER_MEDIA_PLAYER_H

#include <stdint.h>

#include "js_page.h"
#include "media.h"

struct MediaPage;

// The page (or frame) ends: every resource is ended, every MediaSource detached. No event fires.
void media_page_gone(JsPage *page);
// New elements are collected, queued media tasks run (events, play promises, appends), players
// tick (decode, present, the clock). Returns ms until it wants to run again, -1 when idle.
int64_t media_page_run(JsPage *page);
// The microtask checkpoint after a script or an event: resource selection steps waiting for a
// stable state run now (HTML "await a stable state").
void media_stable_state(JsPage *page);
// An attribute of a media element or <source> changed (js_dom.c): src starts the load
// algorithm; muted, controls and poster change what is drawn.
void media_attribute_changed(JsPage *page, uint32_t node, const char *name, size_t name_length);
// A node was inserted (js_dom.c): a <source> into a media element waiting for one restarts
// resource selection; a media element is collected at the next run.
void media_node_inserted(JsPage *page, uint32_t parent, uint32_t node);
// node (and its subtree) left its place in the tree: media elements in it pause at the next
// stable state if they are still out of the document then (HTML).
void media_subtree_removed(JsPage *page, uint32_t root);
// A user gesture reached the page (a tap): unmuted play() is allowed from now on.
void media_user_activation(JsPage *page);
// A tap whose click was not cancelled, on node: a media element with controls (or something
// inside one) plays or pauses. Returns 1 when it did.
int media_controls_tap(JsPage *page, uint32_t node);
// A network answer: 1 when it was a media resource's (then it is taken here).
int media_net_answer(JsPage *page, uint32_t id, int status, const char *headers, size_t headers_length, const char *body, size_t body_length,
                     const char *error, int last);
// The natives media.js uses (native.mediaNatives()).
JSValue js_media_natives(JSContext *context);

// ---- about:media ----------------------------------------------------------------------------------

typedef struct MediaReport {
    uint32_t node;
    uint32_t realm;
    int video;                  // <video> (else <audio>)
    const char *current_src;    // valid until the next call into the tab
    int network_state;
    int ready_state;
    int paused;
    int ended;
    int seeking;
    double current_time;
    double duration;            // NaN unknown, INFINITY live
    int error_code;
    const char *error_message;
    int source_kind;            // 0 none, 1 progressive, 2 MediaSource
    uint32_t track_count;
    const char *codecs[4];      // the active tracks' codec strings
    int decoder_open[2];        // video, audio
    int decoder_failed[2];
    uint64_t frames_decoded;
    uint64_t frames_shown;
    uint64_t frames_dropped;
    uint64_t frames_superseded;  // of the dropped: passed over because a newer one was due by the tick
    uint64_t frames_late;        // of the dropped: out of the decoder with the queue full (#108)
    int64_t picture_gap_max_ms;  // the longest a picture stood while the clock ran (#108)
    int sink_open;
    int clock_audio;            // 1: the audio sink drives the clock
    int clock_running;
    int64_t clock_moved_ago_ms;  // since the clock last moved forward (-1: never)
    int64_t tick_gap_max_ms;     // the longest gap between two ticks while it ran
    uint32_t sink_dry;           // underruns the core saw: all audio written was heard, more was due
    size_t bytes_held;          // file bytes or SourceBuffer bytes
    size_t bytes_cap;
    uint32_t buffered_count;
    MediaRange buffered[8];
    uint32_t source_buffers;    // MediaSource: SourceBuffers attached
    char source_buffer_types[2][128];
    int source_buffer_mode[2];
    size_t source_buffer_bytes[2];
} MediaReport;

uint32_t js_tab_media_reports(JsTab *tab, MediaReport *reports, uint32_t capacity);

// The media thread and the media lock (#108): about:media's line on who ticks the players and
// how long the core thread held the lock, per kind of work.
typedef struct MediaHoldReport {
    const char *kind;           // "append", "remove", "seek", "page end", "other"
    uint64_t count;
    int64_t longest_us;
    int64_t p99_us;             // over the last 1024 holds of the kind
} MediaHoldReport;

typedef struct MediaRuntimeReport {
    int exists;                 // 0: no media in this process yet
    int threaded;               // 1: the media thread ticks the players; 0: the core thread does
    uint64_t passes;
    int64_t pass_longest_us;
    MediaHoldReport holds[5];
} MediaRuntimeReport;

// percentiles 0 leaves every p99_us 0 and skips sorting the hold samples (up to 1024 per kind:
// about 60 us of a panel refresh once they fill, measured in #104); the counts and longests are
// always filled.
void js_tab_media_runtime(JsTab *tab, MediaRuntimeReport *report, int percentiles);
// Platform.media_status under the media lock (the media thread changes what it counts).
void js_process_media_status(JsProcess *process, char *text, size_t capacity);
// js_process_destroy: stops the media thread (after every page is gone) and frees the lock.
void media_process_end(JsProcess *process);

#endif
