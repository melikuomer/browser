// The browser core (#67): tabs, history, page loads, fetches (redirects, cookies, charsets),
// the session and page store, script requests (fetch/XHR/EventSource, frames, modules),
// images, input and forms. A skin implements platform.h and drives this file; NOTES.md "#67"
// has the design and the reasons.
//
// Threads: browser_create, browser_run, browser_destroy and every function marked "core
// thread" run on one thread, the core thread, which the skin owns. browser_post_* may be
// called from any thread: they copy their arguments into the inbox and return 1 when the
// inbox was empty before, which is the caller's cue to schedule browser_run.
//
// Lifetimes: Browser is process lifetime (one per process in the app; tests make several in
// turn). Tabs are addressed by id (1, 2, ...): an id is never reused, so a stale id from the
// skin names nothing instead of the wrong tab.
#ifndef BROWSER_BROWSER_H
#define BROWSER_BROWSER_H

#include <stddef.h>
#include <stdint.h>

#include "js_seam.h"
#include "layout.h"
#include "platform.h"

typedef struct Browser Browser;

// The field's keyboard hint (PlatformField.hint).
enum {
    FIELD_HINT_TEXT = 0,
    FIELD_HINT_SEARCH = 1,
    FIELD_HINT_EMAIL = 2,
    FIELD_HINT_URL = 3,
    FIELD_HINT_TEL = 4,
    FIELD_HINT_NUMBER = 5,
    FIELD_HINT_PASSWORD = 6,
    FIELD_HINT_TEXTAREA = 7,
};

// The prelude's lazily loaded parts (src/js/<name>.js), in the order js_process_add_module
// takes them. Skins read each file (Android: an asset) and pass it in BrowserConfig.modules.
#define BROWSER_PRELUDE_MODULE_COUNT 16
extern const char *const browser_prelude_modules[BROWSER_PRELUDE_MODULE_COUNT];

typedef struct BrowserModule {
    const char *name;
    const char *source;
    size_t length;
} BrowserModule;

typedef struct BrowserConfig {
    Platform platform;
    const char *files_directory;      // session.bin, cookies.bin, pages/; NULL: nothing persists (tests)
    const char *cache_directory;      // scripts/ bytecode cache; NULL: none
    uint64_t script_cache_bytes;
    const char *engine_id;            // which engine build wrote the cache (script_cache.h)
    const FontMetrics *font_metrics;  // NULL: half an em per character, a wide em for CJK
    const char *user_agent;           // the User-Agent header and navigator.userAgent
    const char *accept_language;
    const char *environment_json;     // navigator/screen for pages (js_process_set_environment)
    size_t environment_length;
    const char *prelude;              // src/js/prelude.js
    size_t prelude_length;
    const BrowserModule *modules;     // the prelude's lazily loaded parts
    uint32_t module_count;
    int restore_session;              // read files_directory/session.bin and reopen its tabs
    int open_tab;                     // with no session restored: start with one empty tab
    float viewport_width;             // CSS px of the page view, until the first browser_post_viewport
    float viewport_height;
    float device_pixel_ratio;
    // Tools only (the WPT runner): every laid-out image loads, not only those within two
    // screens of the viewport, as the m18 runner did.
    int load_all_images;
} BrowserConfig;

// Core thread. NULL when the JS process could not start.
Browser *browser_create(const BrowserConfig *config);
// Core thread. Writes the session and cookies, waits for the writer, frees everything.
void browser_destroy(Browser *browser);

// Core thread: everything that is due. Returns ms until the next deadline (a timer, a frame
// that must not wait for vsync), or -1 when only a post can give it work.
int64_t browser_run(Browser *browser);

// ---- posts: any thread --------------------------------------------------------------------

int browser_post_fetch_complete(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length, const uint8_t *body,
                                size_t body_length, const char *error);
int browser_post_fetch_head(Browser *browser, uint32_t id, int status, const char *headers, size_t headers_length);
int browser_post_fetch_body(Browser *browser, uint32_t id, const uint8_t *bytes, size_t length);
int browser_post_fetch_end(Browser *browser, uint32_t id, const char *error);
int browser_post_frame(Browser *browser, double time_ms);
// The page view: CSS px size, scroll position, device px per CSS px.
int browser_post_viewport(Browser *browser, float width, float height, float scroll_x, float scroll_y, float density);
// A tap at CSS px on the page as shown; nearby_href: the link within finger slop the skin
// found in the display list (NULL: none), used when the tap itself hit nothing.
int browser_post_tap(Browser *browser, float x, float y, const char *nearby_href);
int browser_post_typed(Browser *browser, const char *text, size_t length);
int browser_post_navigate(Browser *browser, const char *url, size_t length);
int browser_post_back(Browser *browser);
int browser_post_forward(Browser *browser);
int browser_post_reload(Browser *browser);
int browser_post_tab_open(Browser *browser);
int browser_post_tab_close(Browser *browser, uint32_t tab);
int browser_post_tab_switch(Browser *browser, uint32_t tab);
// The platform text field changed: its whole UTF-16 text, caret and composition (-1: none).
int browser_post_edit(Browser *browser, const uint16_t *text, size_t units, int32_t caret, int32_t composition_start, int32_t composition_end);
int browser_post_enter(Browser *browser);
int browser_post_blur(Browser *browser);
int browser_post_choose_option(Browser *browser, uint32_t select, int32_t index);
int browser_post_console_line(Browser *browser, const char *text, size_t length);
int browser_post_console_open(Browser *browser, int open);
int browser_post_search_engine(Browser *browser, int engine, const char *search_template);
int browser_post_clear_cookies(Browser *browser);
// The app goes to the background: session and cookies are written now.
int browser_post_pause(Browser *browser);

// ---- queries and test hooks: core thread ----------------------------------------------------

uint32_t browser_active_tab(Browser *browser);
uint32_t browser_tab_count(Browser *browser);
uint32_t browser_tab_id(Browser *browser, uint32_t index);
JsTab *browser_tab_js(Browser *browser, uint32_t tab);
// 1 while the tab's load has not finished: document, sheets or scripts outstanding.
int browser_tab_loading(Browser *browser, uint32_t tab);
// What the tab still waits for (tools wait on it): BROWSER_BUSY_* bits, 0 when quiet.
enum {
    BROWSER_BUSY_LOAD = 1,      // document, sheets or scripts
    BROWSER_BUSY_IMAGES = 2,    // image fetches or decodes
    BROWSER_BUSY_REQUESTS = 4,  // fetch()/XHR/EventSource answers
    BROWSER_BUSY_FRAMES = 8,    // <iframe> loads
    BROWSER_BUSY_LAYOUT = 16,   // a layout is waiting for the next frame (it may ask for images)
};
int browser_tab_busy(Browser *browser, uint32_t tab);
const char *browser_tab_url(Browser *browser, uint32_t tab);
const char *browser_tab_title(Browser *browser, uint32_t tab);
// The tab's console text (with the "(xN)" collapse), valid until the next call into the tab.
const char *browser_tab_console(Browser *browser, uint32_t tab, size_t *length);
JsResult browser_evaluate(Browser *browser, uint32_t tab, const char *source, size_t length, const char *name);
// Lays the tab's page out at width now (display list in the core's frame arena, valid until
// the next layout). NULL when the tab shows nothing.
const char *browser_layout(Browser *browser, uint32_t tab, float width, size_t *length);
// The last navigations (oldest first, "YYYY-MM-DD HH:MM:SS url", custom searches redacted),
// for the error log export; newline-separated into output. Returns the length.
size_t browser_recent_navigations(Browser *browser, char *output, size_t capacity);

// Crossings of the platform interface, by direction: on Android each one is a JNI
// transition, which is what #67 measures. The last two are the fetch table: a slot is in use
// from fetch_start until its platform's one answer (platform.h), so in-use slots that never
// come back to zero after the page went quiet are requests a platform never ended (#81).
typedef struct BrowserCounters {
    uint64_t posts;            // browser_post_* calls (skin -> core)
    uint64_t runs;             // browser_run calls
    uint64_t platform_calls;   // calls through Platform (core -> skin)
    uint64_t fetches;          // of which fetch_start
    uint64_t presents;         // of which present
    uint64_t chromes;          // of which chrome
    uint64_t fetch_slots;      // slots made so far: the high-water mark (slots are reused, never freed)
    uint64_t fetch_slots_in_use;
    uint64_t fetch_bytes;      // body bytes the platform answered with (whole answers and stream pieces)
    uint64_t fetch_cancelled;  // requests whose owner died before the answer, counted when the answer came
} BrowserCounters;
void browser_counters(Browser *browser, BrowserCounters *counters);

#endif
