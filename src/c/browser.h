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
#define BROWSER_PRELUDE_MODULE_COUNT 19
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
    const char *user_agent;           // Chrome's User-Agent (config key ua = chrome), header and navigator.userAgent
    const char *honest_user_agent;    // ours (ua = honest, #86); NULL: user_agent for both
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
    // Tools only (#89): unmuted play() needs no user gesture (WPT's media tests play unmuted, as
    // browsers' WPT runs allow by a flag). The app keeps the policy: muted, or after a tap.
    int autoplay_allowed;
    // #134: what about:about says this build is. NULL label: the token after "Browser/" in
    // honest_user_agent. platform: "Windows x86_64", "Linux x86_64", "Android"; NULL: not said.
    const char *build_label;
    const char *build_platform;
    // #107: the shipped layout is the phone's (config_shipped_phone: the toolbar at the bottom)
    // instead of the desktop window's. Android sets it; what the skin draws is android.chrome's call.
    int phone_layout;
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
// WebSocket answers (platform.h PlatformWebSocket): open once (protocol the server chose, its
// answer's header lines "name: value\n"), messages, one closed (clean: the closing handshake
// completed), error before an unclean closed.
int browser_post_ws_open(Browser *browser, uint32_t id, const char *protocol, size_t protocol_length, const char *headers, size_t headers_length);
int browser_post_ws_message(Browser *browser, uint32_t id, int binary, const uint8_t *bytes, size_t length);
int browser_post_ws_error(Browser *browser, uint32_t id);
int browser_post_ws_closed(Browser *browser, uint32_t id, int code, const char *reason, size_t reason_length, int clean);
int browser_post_frame(Browser *browser, double time_ms);
// The page view: CSS px size, scroll position, device px per CSS px.
int browser_post_viewport(Browser *browser, float width, float height, float scroll_x, float scroll_y, float density);
// A tap at CSS px on the page as shown; nearby_href: the link within finger slop the skin
// found in the display list (NULL: none), used when the tap itself hit nothing.
int browser_post_tap(Browser *browser, float x, float y, const char *nearby_href);
// Tools (the WPT runner, site probes, tests): load url in the active tab. A user's navigation
// is the "navigate" command, which also takes words to search for.
int browser_post_navigate(Browser *browser, const char *url, size_t length);
// The platform text field changed: its whole UTF-16 text, caret and composition (-1: none).
int browser_post_edit(Browser *browser, const uint16_t *text, size_t units, int32_t caret, int32_t composition_start, int32_t composition_end);
int browser_post_enter(Browser *browser);
int browser_post_blur(Browser *browser);
int browser_post_choose_option(Browser *browser, uint32_t select, int32_t index);
int browser_post_console_line(Browser *browser, const char *text, size_t length);
// The skin's console panel opened or closed: the core sends the console text only while open.
int browser_post_console_open(Browser *browser, int open);
// #104: the area the page and its panels share, CSS px; since #105 the whole window, the chrome's
// pieces being panels too, and console_shown is whether the skin shows its console (a closed
// console takes no room). Not browser_post_console_open: that one only says whether the console
// text is wanted, which a skin writing it to a file wants with the console closed. Until a skin
// posts an area, nothing is laid out (Android). Platform.panels answers.
// #107: console_shown is a set of flags now: PANEL_AREA_CONSOLE (1, what a desktop skin's 0/1 always
// meant) and PANEL_AREA_NO_TABS (the phone hides its tab strip until the tabs button shows it; the
// strip takes no room meanwhile, as a closed console).
enum {
    PANEL_AREA_CONSOLE = 1,
    PANEL_AREA_NO_TABS = 2,
};
int browser_post_panel_area(Browser *browser, float width, float height, int console_shown);
// A click (x, y from the panel's top left; the header's close mark closes it) or a wheel
// (delta rows) in panel id. kind: 1 click, 2 wheel, 3 close.
int browser_post_panel_input(Browser *browser, uint32_t panel, int kind, float x, float y, int32_t delta);
// The app goes to the background: session and cookies are written now.
int browser_post_pause(Browser *browser);

// ---- commands (#85): every user action, by name -------------------------------------------
//
// One table (browser_commands.c) holds every action a user can take. Skins bind buttons and
// keys to a row's name and post the name; they never call the action's code, so a new action
// is one row, and the palette (the URL bar after '>') lists it with nothing else to change.
// Rows that change the core run on the core thread. Rows only a skin can carry out (focus its
// URL field, open its console panel, export its log with the platform's details) come back to
// the skin through Platform.command, so a key, a button and the palette reach them the same way.

enum {
    COMMAND_ARGUMENT_NONE = 0,
    COMMAND_ARGUMENT_TEXT = 1,      // required: run without one, the palette opens with "> name " typed
    COMMAND_ARGUMENT_OPTIONAL = 2,  // free text that may be empty
    COMMAND_ARGUMENT_TAB = 3,       // a tab id in decimal; empty: the active tab
};

typedef struct BrowserCommand {
    const char *name;         // lowercase words joined by '.': "tab.close"
    const char *description;  // one line, for the palette
    int argument;             // COMMAND_ARGUMENT_*
    const char *page;         // the about: page an about.* row opens ("about:dom"); else NULL
    // Core thread. argument: length bytes, NUL-terminated, "" for none.
    void (*run)(Browser *browser, const struct BrowserCommand *command, const char *argument, size_t length);
} BrowserCommand;

extern const BrowserCommand browser_commands[];
extern const uint32_t browser_command_count;
// Any thread: the row named by length bytes of name, or -1.
int32_t browser_command_find(const char *name, size_t length);
// Any thread. An unknown name is reported in the active tab's console when it is handled.
int browser_post_command(Browser *browser, const char *name, const char *argument, size_t argument_length);

// The URL bar as a palette. Any thread, no Browser: the skin calls it on every edit of its URL
// field and lists the entries under it; Enter (or a tap) posts the chosen entry's command with
// palette.argument. ">" lists the commands, fuzzy-filtered by the word after it (a subsequence
// match, ranked); what follows that word is the argument. "about:" lists the about: pages.
// Anything else is an address: mode PALETTE_ADDRESS, no entries, Enter posts "navigate".
enum {
    PALETTE_ADDRESS = 0,
    PALETTE_COMMANDS = 1,
    PALETTE_PAGES = 2,
};
#define BROWSER_PALETTE_LIMIT 64  // every command fits (#106 brought the table to 56 rows)

typedef struct BrowserPaletteEntry {
    uint32_t command;   // index into browser_commands
    int32_t score;      // higher ranks first
    const char *label;  // the row's name, or for pages its page ("about:dom")
} BrowserPaletteEntry;

typedef struct BrowserPalette {
    int mode;                  // PALETTE_*
    uint32_t count;
    BrowserPaletteEntry entries[BROWSER_PALETTE_LIMIT];
    const char *argument;      // into typed (commands mode): the text after the command word, or ""
    size_t argument_length;
} BrowserPalette;

void browser_palette(const char *typed, size_t length, BrowserPalette *palette);

// ---- queries and test hooks: core thread ----------------------------------------------------

// The config tree's value for key (config.c's table) as tab and host would see it (tab 0 / host
// NULL: no tab or site entries apply). Valid until the next edit. NULL: no such key.
const char *browser_config_value(Browser *browser, const char *key, uint32_t tab, const char *host);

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
    // The core thread's longest browser_run, real time (#99): page script, layout and media all
    // run inside one, so nothing else on the core thread (a video tick, an audio refill) can
    // happen for that long. about:media shows it.
    int64_t run_longest_ms;
    uint64_t runs_over_100_ms;
} BrowserCounters;
void browser_counters(Browser *browser, BrowserCounters *counters);

#endif
