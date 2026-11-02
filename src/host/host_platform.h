// The host test harness as a platform of the browser core (#67): plain C on Linux, no JVM.
// Network: a fixture map (URL -> saved file, answered at once; tests/fixtures/loads/*.map) and
// a small HTTP/1.1 client over sockets for http:// (loopback test servers, the Speedometer
// mirror). https is not available here: TLS is the platform's job and this platform has none.
// Clock: real, or virtual (timers fast-forward when nothing else is due, so a 2 s page timer
// costs no real time). Frames: requested frames arrive every 16 ms of (real or virtual) time.
// Output: the last display list, chrome and console are kept for the test to read.
#ifndef BROWSER_HOST_PLATFORM_H
#define BROWSER_HOST_PLATFORM_H

#include <pthread.h>
#include <stdint.h>

#include "browser.h"
#include "media_fake.h"

typedef struct HostFixture {
    char *url;    // request form
    char *path;   // file
} HostFixture;

typedef struct HostPicture {
    int64_t at_ms;
    int64_t pts_ms;
    int64_t audio_ms;
    uint32_t width;
    uint32_t height;
} HostPicture;

typedef struct HostCounters {
    uint64_t fetch_starts;
    uint64_t fetch_cancels;
    uint64_t wakes;
    uint64_t frame_requests;
    uint64_t presents;
    uint64_t chromes;
    uint64_t consoles;
    uint64_t fields;
    uint64_t selects;
    uint64_t downloads;
    uint64_t commands;         // Platform.command calls: commands the skin carries out
    uint64_t images_ready;
    uint64_t images_dropped;
    uint64_t posts;            // browser_post_* calls this platform made (added to atomically: the HTTP threads post too)
    uint64_t video_frames;     // Platform.video_frame calls with pixels (#89)
    uint64_t surfaces_gone;    // ... and with none: a surface the core let go of
    uint64_t advance_calls;        // Platform.measure_advances calls (#94)
    uint64_t advance_code_points;  // ... and the code points they asked about, all faces
    uint64_t panel_calls;          // Platform.panels calls (#104)
} HostCounters;

// #104: what the last Platform.panels call said (copies, malloc'd per panel, freed by destroy).
#define HOST_PANEL_LIMIT 8
typedef struct HostPanel {
    uint32_t id;
    float x, y, width, height;
    char *list;
    size_t length;
    uint32_t first_row;
    uint32_t total_rows;
} HostPanel;

typedef struct HostPlatform {
    Browser *browser;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int pending_wake;
    int virtual_clock;
    int64_t virtual_now;
    int64_t real_start;
    int frame_requested;
    int64_t next_frame;
    int threads_running;
    // Fixtures (process lifetime for the harness).
    HostFixture *fixtures;
    uint32_t fixture_count;
    uint32_t fixture_capacity;
    int fixtures_only;         // URLs outside the map answer 404 (no network at all)
    int log_requests;          // each request's method and URL to stderr (site_probe --log-requests)
    uint32_t fixture_latency_ms;
    // What the core showed last.
    char *display_list;
    size_t display_list_length;
    uint32_t display_tab;
    int32_t last_scroll_y;
    char url[2048];
    char title[512];
    char status[256];
    char last_status_shown[256];   // the last non-empty status line (it may be gone by the time a test looks)
    char trace[4096];              // the last chromes and presents, one short line each (tests print it on failure)
    size_t trace_length;
    float progress;
    int loading;
    uint32_t tab_count;
    char tab_labels[512];          // the last chrome's tab labels, one per line, in strip order
    char *console;
    size_t console_length;
    int field_shown;
    char field_value[1024];
    char download_name[256];
    size_t download_length;
    // #134: downloads written as they arrive go to download_directory (a test sets it; "" refuses
    // them), under the first free numbered name. The newest one's path, bytes and outcome.
    char download_directory[1024];
    char download_path[1400];
    uint64_t download_written;
    int download_failed;
    uint32_t downloads_opened;
    uint32_t downloads_closed;
    char revealed[1400];           // the last download_reveal path
    // Skin commands the core handed over, "name argument\n" each, oldest first (cut when full);
    // an argument over 100 bytes is listed as "(N bytes)".
    char commands[2048];
    size_t commands_length;
    char *command_argument;        // the latest one's whole argument (malloc'd, freed by destroy)
    size_t command_argument_length;
    // HTTP exchanges in flight (host_platform.c HttpJob), under lock. A cancel marks its job and
    // shuts the socket down, so a read blocked on a silent stream returns now rather than at the
    // stream timeout; the job's thread then posts its one end or complete (platform.h).
    struct HttpJob *jobs;
    HostCounters counters;
    // #104: the last Platform.panels call. panels_enabled 0 leaves Platform.panels NULL (the
    // core then keeps no panels), as every test before #104 ran.
    int panels_enabled;
    float page_rect[4];
    float toolbar_rect[4];      // #105: the chrome's pieces as the core placed them
    float tabs_rect[4];
    float console_rect[4];
    uint32_t panel_count;
    HostPanel panels[HOST_PANEL_LIMIT];
    // #106: the pieces' ids, the focused panel, the pages that are not live, the seams.
    uint32_t page_id;
    uint32_t toolbar_id;
    uint32_t tabs_id;
    uint32_t console_id;
    uint32_t focus;
    uint32_t other_count;
    PlatformPage others[4];
    uint32_t seam_count;
    PlatformSeam seams[32];
    // Media (#89): the codec-free decoder and sink (media_fake.h) on this platform's clock, and
    // the last frame the core handed over (its surface, size and first pixel).
    MediaFake media;
    int no_media;                  // set before browser_create: this platform decodes nothing
    uint32_t last_surface;
    uint32_t last_decoder_surface;  // PlatformMediaConfig.surface of the last video decoder opened (#91)
    uint32_t last_frame_width;
    uint32_t last_frame_height;
    uint32_t last_frame_pixel;
    // #108: set before browser_create: the core runs media on its own thread (Platform.media_threaded).
    int media_threaded;
    // Every picture handed over (video_frame with pixels), under lock: when (host_now), its
    // timestamp (media_fake writes it into the last pixel), its size, and the audio clock then
    // (ms of the one open sink's played frames, -1 with no sink or several).
    HostPicture *pictures;
    uint32_t picture_count;
    uint32_t picture_capacity;
    // The longest browser_run of the run loop (host_now ms at its start and end): page script
    // holding the core thread shows here.
    int64_t longest_run_start;
    int64_t longest_run_end;
} HostPlatform;

void host_platform_init(HostPlatform *host, int virtual_clock);
void host_platform_destroy(HostPlatform *host);
// The Platform for browser_create; context is host.
Platform host_platform_interface(HostPlatform *host);
// URL<TAB>file lines; files relative to fixtures_directory. 0, or -1 when unreadable.
int host_platform_load_map(HostPlatform *host, const char *map_file, const char *fixtures_directory);
void host_platform_add_fixture(HostPlatform *host, const char *url, const char *path);

// Runs the browser (browser_run, frames, timers) until done(opaque) answers 1 or timeout_ms of
// the host clock (virtual or real) passed. Returns 1 when done.
int host_run_until(HostPlatform *host, int (*done)(HostPlatform *, void *), void *opaque, int64_t timeout_ms);
// Runs for duration_ms of the host clock.
void host_run_for(HostPlatform *host, int64_t duration_ms);
// Until the active tab's load has finished (document, sheets, scripts) and nothing is in flight.
int host_run_until_loaded(HostPlatform *host, int64_t timeout_ms);
int64_t host_now(HostPlatform *host);

// The font this platform measures with (#94): a deterministic table, so tests know every width.
// host_advance is a code point measured alone, in em (face: FONT_FACE_*). Marks get an advance of
// their own here, as on a real platform asked about an isolated mark (a dotted circle);
// host_measure_line is the platform's own measure of a line in px, as a shaper sees it: marks and
// other zero-width code points add nothing. Code points under FONT_TABLE_SIZE are the skin's
// table's business, not this font's: lines handed to host_measure_line hold none.
float host_advance(int face, uint32_t code_point);
float host_measure_line(int face, float size, const char *text, size_t length);

#endif
