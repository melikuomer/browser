// The browser core's own structs, shared by browser.c (process: inbox, run loop, input,
// session), browser_fetch.c (requests: redirects, cookies, blocking waits), browser_load.c
// (page loads and frames) and browser_tab.c (tabs: history, console, script requests,
// images, forms). Not for skins: they use browser.h.
//
// Ownership in one place:
//   Browser      process. Owns the tabs, the fetch slots, the inbox, the writer thread, the
//                decode worker, the JS process.
//   BrowserTab   tab. Owns its history and console (tab arena), its JsTab (which owns the
//                shown page and its document), and its PageLoads.
//   PageLoad     page load. Owns its arena (response bytes, decoded text, sheet and script
//                bodies) and, until it is shown, its Document; dies when its scripts have run
//                or a newer navigation of the tab replaces it.
//   FetchSlot    request. Owns its arena (URLs, headers, body to send), reset for reuse.
//                Points at its owner by (tab id, generation, index), never by pointer: a late
//                answer for a dead owner finds nothing and is dropped.
#ifndef BROWSER_BROWSER_INTERNAL_H
#define BROWSER_BROWSER_INTERNAL_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "browser.h"
#include "config.h"
#include "cookie.h"
#include "file_io.h"
#include "image.h"
#include "page_store.h"
#include "panels.h"

// ---- inbox ---------------------------------------------------------------------------------

typedef struct ByteBuffer {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
} ByteBuffer;

enum {
    EVENT_WAKE = 1,
    EVENT_FETCH_COMPLETE,
    EVENT_FETCH_HEAD,
    EVENT_FETCH_BODY,
    EVENT_FETCH_END,
    EVENT_FRAME,
    EVENT_VIEWPORT,
    EVENT_TAP,
    EVENT_NAVIGATE,
    EVENT_COMMAND,        // a user action by name (#85, browser_commands.c)
    EVENT_EDIT,
    EVENT_ENTER,
    EVENT_BLUR,
    EVENT_CHOOSE_OPTION,
    EVENT_CONSOLE_LINE,
    EVENT_CONSOLE_OPEN,
    EVENT_PAUSE,
    EVENT_IMAGE_DECODED,
    EVENT_TAB_NAVIGATE,   // a navigation script, a link or a form asked for (never run inline)
    EVENT_WORKER,         // a dedicated worker posted to its page (#83): poll the tabs' workers
    EVENT_PANEL_AREA,     // #104: the skin's area for the page and panels (float width, height)
    EVENT_PANEL_INPUT,    // #104: PanelInput
    // #193: a WebSocket's open, message, error and close (WebSocketEventHead, then the tail parts).
    EVENT_WS_OPEN,
    EVENT_WS_MESSAGE,
    EVENT_WS_ERROR,
    EVENT_WS_CLOSED,
};

// The head of every EVENT_WS_* record. open: first = the chosen subprotocol, second = the answer's
// header lines; message: number 1 when binary, first = the bytes; closed: number = the close code,
// flag = wasClean, first = the reason; error: nothing else.
typedef struct WebSocketEventHead {
    uint32_t id;
    int32_t number;
    int32_t flag;
    uint32_t first_length;
    uint32_t second_length;
} WebSocketEventHead;

// EVENT_COMMAND's head; the name's bytes, then the argument's, follow.
typedef struct CommandEvent {
    uint32_t name_length;
    uint32_t argument_length;
} CommandEvent;

// Every record: this header, then length payload bytes, padded to 8.
typedef struct EventHeader {
    uint32_t kind;
    uint32_t length;
} EventHeader;

typedef struct Inbox {
    pthread_mutex_t lock;
    pthread_cond_t posted;
    ByteBuffer back;      // posts land here, under the lock
    ByteBuffer front;     // browser_run's batch (core thread only)
    ByteBuffer deferred;  // what a blocking wait set aside, run after front (core thread only)
    ByteBuffer nested;    // a blocking wait's batch (core thread only)
} Inbox;

// ---- WebSockets (#193, browser_ws.c) ---------------------------------------------------------

// One socket from the page's open until the platform's closed. id 0: free. serial 0: the page is gone
// (the socket is closing; its events are dropped but the entry stays for the closed).
typedef struct WebSocketSlot {
    uint32_t id;           // the platform's name for it
    uint32_t tab;
    uint32_t serial;       // the page serial it belongs to
    uint32_t script_id;    // the id script knows it by
    char *http_url;        // the http(s) form of its URL: what the cookie jar judges Set-Cookie by
} WebSocketSlot;

struct BrowserTab;
void ws_operation(Browser *browser, struct BrowserTab *tab, uint32_t serial, uint32_t script_id, int operation, const char *url, size_t url_length,
                  const char *headers, size_t headers_length, const uint8_t *body, size_t body_length);
void ws_handle_event(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length);
void ws_tab_page_gone(Browser *browser, uint32_t tab);
void ws_free_all(Browser *browser);

// ---- fetches -------------------------------------------------------------------------------

enum {
    OWNER_NONE = 0,       // orphaned: its owner died; the answer is dropped
    OWNER_DOCUMENT,
    OWNER_SHEET,
    OWNER_SCRIPT,
    OWNER_FRAME_DOCUMENT,
    OWNER_FRAME_SHEET,
    OWNER_FRAME_SCRIPT,
    OWNER_IMAGE,
    OWNER_NET,
    OWNER_STREAM,
    OWNER_BLOCKING,       // a module import or synchronous XHR waiting on the core thread
    OWNER_DOWNLOAD,       // #134: written to a file as it arrives (browser_download.c); no tab owns it
    OWNER_FRAME_IMAGE,    // #151: an <img> in a frame's document; generation is the frame page's realm
};

enum {
    DESTINATION_DOCUMENT = 0,
    DESTINATION_STYLE,
    DESTINATION_SCRIPT,
    DESTINATION_IMAGE,
    DESTINATION_EMPTY,    // fetch() / XMLHttpRequest / EventSource
};

// A whole (not streamed) body is held by the platform, then the core, then the page: past this it is cut, and a
// cut script runs as a SyntaxError at the cut. The old 5 MB cut broke YouTube (its app script is 10.8 MB, #93).
// 32 MB is three times that; the Android read doubles its buffer and copies it once more, so the cap also bounds
// a ~100 MB peak in a Java heap of 256 MB (an estimate, not measured). fetch() and EventSource stream and are not
// cut; documents, sheets, scripts and XMLHttpRequest are.
#define FETCH_MAXIMUM_BODY_BYTES (32u * 1024u * 1024u)
#define FETCH_MAXIMUM_REDIRECTS 10
#define FETCH_TIMEOUT_MS 15000
#define FETCH_STREAM_TIMEOUT_MS 300000
// The platform id keeps a slot's index in its low 16 bits (send_hop), so the fetch table holds
// at most this many slots. A slot is made once (a FetchSlot and its 4 KB arena) and reused,
// never freed, so the table's footprint is its high-water mark. Past the limit fetch_start
// returns 0 and each owner fails its request the way it fails an allocation (#81 lists what a
// page sees).
#define FETCH_SLOT_LIMIT 0xFFFFu
// Requests one page load keeps in flight per kind (sheets, scripts): what browsers allow per host.
#define FETCH_PARALLELISM 6
#define IMAGE_FETCH_PARALLELISM 4

typedef struct FetchSlot {
    Arena *arena;          // request lifetime; reset (not freed) when the slot is released
    uint32_t serial;
    uint32_t platform_id;  // the hop in flight: (slot index + 1) | serial << 16
    uint8_t in_use;
    uint8_t owner;
    uint8_t destination;
    uint8_t send_cookies;
    uint8_t stream;
    uint8_t started_answer;// a stream's head was delivered
    uint8_t done;          // OWNER_BLOCKING: the answer is in result_*
    uint8_t unsafe_method;
    uint8_t cut;           // OWNER_DOCUMENT stream: the body passed FETCH_MAXIMUM_BODY_BYTES and was cut there
    uint32_t tab;
    uint32_t generation;
    uint32_t index;
    uint64_t frame;
    uint32_t version;      // images: the PageImage generation the request was made for
    uint32_t hops;
    char *url;
    char *site;            // the page the request is for; NULL for a navigation
    char *method;
    char *accept;
    char *page_headers;    // fetch()/XHR's own header lines, filtered when sent
    size_t page_headers_length;
    uint8_t *body;
    size_t body_length;
    int64_t started_ms;    // wall clock (performance.timing)
    int64_t response_ms;
    int64_t ended_ms;
    // OWNER_BLOCKING's answer, in the slot arena.
    int result_status;
    char *result_url;
    char *result_headers;
    size_t result_headers_length;
    uint8_t *result_body;
    size_t result_body_length;
    char *result_error;
    // #134: a navigation streams (so a download can go to a file as it arrives): its head's headers
    // and the HTML so far, malloc'd, freed at release. OWNER_DOWNLOAD: the download's id in index.
    char *head_headers;
    size_t head_headers_length;
    uint8_t *gathered;
    size_t gathered_length;
    size_t gathered_capacity;
    char *suggested_name;  // OWNER_DOWNLOAD from <a download="name">, in the slot arena
    uint32_t net_record;   // #112: its record in the tab's network log (NetLog), 0: none
} FetchSlot;

// What an owner hears when its request is over (redirects already followed). body and
// headers point into the inbox batch: valid during the call only.
typedef struct FetchAnswer {
    int status;            // 0 with error set: no answer
    const char *final_url;
    const char *headers;
    size_t headers_length;
    const uint8_t *body;
    size_t body_length;
    const char *error;
    int64_t started_ms;
    int64_t response_ms;
    int64_t ended_ms;
} FetchAnswer;

typedef struct FetchSpec {
    uint8_t owner;
    uint8_t destination;
    uint8_t send_cookies;
    uint8_t stream;
    uint32_t tab;
    uint32_t generation;
    uint32_t index;
    uint64_t frame;
    uint32_t version;
    const char *url;       // absolute http(s)
    const char *site;      // NULL: a navigation
    const char *method;    // NULL: GET (POST when body is set)
    const char *accept;
    const char *page_headers;
    size_t page_headers_length;
    const uint8_t *body;
    size_t body_length;
    uint8_t net_type;      // #112: NET_TYPE_* for the network log; 0: from owner and destination
    const char *initiator; // #112: who asked (a script's URL, "parser"); NULL: from the owner
} FetchSpec;

// The head of every EVENT_FETCH_* record. posted_ms is read by the platform's network thread when it
// posts, so the network log can say when the bytes arrived rather than when a busy core got to the
// event (#185). The tail parts follow the head: headers, body, error.
typedef struct FetchCompleteHead {
    int64_t posted_ms;     // browser_now, on the posting thread
    uint32_t id;
    int32_t status;
    uint32_t headers_length;
    uint32_t body_length;
    uint32_t error_length; // UINT32_MAX: no error
} FetchCompleteHead;

// ---- the network log (#112, netlog.c) ------------------------------------------------------------
//
// Every request a tab's page makes, as the fetch layer saw it: one NetRecord per request (redirect
// hops folded in), in a ring per tab. Tab lifetime: the strings and body previews are malloc'd per
// record and freed when the record is overwritten, the log cleared (a new page, network.clear) or the
// tab closed. Caps: NET_RECORDS records and NET_TEXT_BYTES of strings; bodies, captured only while a
// network view looked at the tab in the last NET_VIEW_MS or its network.bodies switch is on, have
// their own NET_BODY_BYTES (the oldest bodies go first) and NET_BODY_PREVIEW each.

enum {
    NET_TYPE_OTHER = 0,
    NET_TYPE_DOCUMENT,
    NET_TYPE_FRAME,       // a frame's document
    NET_TYPE_STYLE,
    NET_TYPE_SCRIPT,
    NET_TYPE_MODULE,      // a module import (fetched while script waits)
    NET_TYPE_IMAGE,
    NET_TYPE_FETCH,
    NET_TYPE_XHR,
    NET_TYPE_SYNC_XHR,
    NET_TYPE_EVENTSOURCE,
    NET_TYPE_MEDIA,       // a media element's file or a range of it
    NET_TYPE_WORKER,      // a request a Web Worker made
    NET_TYPE_DOWNLOAD,
    NET_TYPE_COUNT,
};

#define NET_RECORDS 512
#define NET_TEXT_BYTES (2u * 1024u * 1024u)
#define NET_BODY_BYTES (4u * 1024u * 1024u)
#define NET_BODY_PREVIEW (64u * 1024u)
#define NET_HEADER_BYTES (16u * 1024u)   // a header block longer than this is kept cut
#define NET_VIEW_MS 3000
#define NET_SEEN_LATE_MS 50   // the view mentions the core's own time only when it differs from the network's by more

typedef struct NetRecord {
    uint32_t id;           // per tab, from 1, never reused
    uint32_t request;      // the owner's index (a fetch()/XHR id), for notes from script
    uint8_t type;          // NET_TYPE_*
    uint8_t cancelled;     // its owner stopped it (abort(), a page left, a load stopped)
    uint8_t blocked;       // the answer came, but CORS kept it from the page
    uint8_t truncated;     // headers kept cut at NET_HEADER_BYTES, or the body preview at its cap
    int32_t status;        // HTTP status of the last hop; 0: none yet (or failed)
    uint32_t redirects;
    uint64_t received;     // body bytes as the platform delivered them (decoded)
    int64_t wire;          // Content-Length of an encoded answer: its size on the wire; -1: unknown
    int64_t wall_ms;       // wall clock at fetch_start (HAR's startedDateTime)
    int64_t queued_ms;     // monotonic: fetch_start
    int64_t sent_ms;       // the first hop handed to the platform
    int64_t head_ms;       // the last hop's status line and headers
    int64_t done_ms;       // 0: in flight. When the network side had the last byte (#185)
    int64_t seen_ms;       // when the core handled that event; later than done_ms while a long task held the core
    char *method;
    char *url;             // as asked
    char *final_url;       // after redirects; NULL: the same
    char *initiator;
    char *mime;
    char *error;
    char *request_headers; // the last hop's, as sent ("Name: value\n" lines)
    size_t request_headers_length;
    char *response_headers;
    size_t response_headers_length;
    uint8_t *body;         // preview, NET_BODY_PREVIEW at most
    uint32_t body_length;
    size_t text_bytes;     // malloc'd strings this record holds (the text cap)
} NetRecord;

typedef struct NetLog {
    NetRecord *records;    // NET_RECORDS, allocated at the first request
    uint32_t first;        // ring position of the oldest
    uint32_t count;
    uint32_t next_id;
    uint32_t dropped;      // records that left the ring for the caps since the last clear
    size_t text_bytes;
    size_t body_bytes;
    int64_t view_ms;       // monotonic: a network view last built rows for this tab
} NetLog;

// ---- page loads --------------------------------------------------------------------------------

// How a navigation moves through the tab's history (MainActivity's NAVIGATE_* in m18).
enum {
    NAVIGATE_NEW = 0,      // pushes the URL, dropping forward entries
    NAVIGATE_BACK = 1,
    NAVIGATE_FORWARD = 2,
    NAVIGATE_RESTORE = 3,  // loads the current entry of a restored tab (or a history.go)
    NAVIGATE_REPLACE = 4,  // location.replace(), reload: takes the current entry's place
};

enum {
    LOAD_NETWORK = 0,
    LOAD_STORED,           // the page store's copy, shown while the network is asked
    LOAD_FRAME,            // an <iframe>'s document
};

enum {
    PHASE_DOCUMENT = 0,    // waiting for the HTML
    PHASE_SUBRESOURCES,    // parsed; sheets (and, when not progressive, scripts) outstanding
    PHASE_SHOWN,           // the tab shows it; scripts outstanding
    PHASE_DONE,
};

typedef struct LoadSheet {
    char *href;            // raw, for failure notes
    char *url;             // resolved; NULL when it is not http(s)
    const char *text;      // bytes as received (the CSS parser reads UTF-8)
    size_t length;
    char *failure;
    uint8_t fetch;         // this position fetches its URL (the first of a repeated one)
    uint8_t handed;        // this position gets the text (the last of a repeated one)
    uint8_t pending;
    uint32_t source;       // for a repeat: the position that fetched it
} LoadSheet;

typedef struct LoadScript {
    uint8_t external;
    uint8_t deferred;
    uint8_t module;
    uint8_t pending;
    const char *text;      // inline source or raw src
    size_t text_length;
    char *name;            // URL, or "<page> inline script N"
    const char *source;    // NULL: not loaded
    size_t source_length;
    char *failure;
} LoadScript;

typedef struct PageLoad {
    Arena *arena;
    // The config generation this load decides by (#86): taken when it was created, released
    // with it, so a mid-load edit cannot make half the load one way and half the other.
    ConfigTree *config;
    uint32_t tab;
    uint32_t generation;
    uint8_t kind;
    uint8_t phase;
    uint8_t progressive;   // show after the sheets, run scripts when they arrive (a fresh navigation)
    uint8_t shown_stored;  // a stored copy is on screen: keep it if this load fails
    uint8_t xhtml;
    uint8_t store;         // save the answer in the page store
    uint8_t navigation_kind;
    uint8_t about_config;  // start_about made this about:config: show() lets its forms edit settings (#103)
    char *url;
    char *final_url;
    char *base_url;
    char *title;
    const uint8_t *post_body;
    size_t post_body_length;
    int status;
    char *error;
    Document *document;    // owned until shown
    float viewport_width;
    const char *html;
    size_t html_length;
    int64_t fetched_at;
    int64_t fetch_started;
    int64_t response_started;
    int64_t response_ended;
    char *server_timing;   // the document's Server-Timing header values joined with ", " (load arena), or NULL
    LoadSheet *sheets;
    uint32_t sheet_count;
    uint32_t sheets_pending;
    uint32_t sheets_in_flight;
    uint32_t next_sheet;
    LoadScript *scripts;
    uint32_t script_count;
    uint32_t scripts_pending;
    uint32_t scripts_in_flight;
    uint32_t next_script;
    uint32_t inline_count;
    int32_t scroll_y;
    uint64_t frame;
    uint32_t frame_serial; // a frame load's number: its fetches carry it as their version
    struct PageLoad *next; // the tab's list of frame loads
} PageLoad;

// ---- tabs ------------------------------------------------------------------------------------------

typedef struct HistoryEntry {
    char *url;             // tab arena block
    char *title;
    int32_t scroll_y;
} HistoryEntry;

#define TAB_HISTORY_LIMIT 100
#define TAB_CONSOLE_LIMIT 200000

typedef struct BrowserTab {
    uint32_t id;
    Arena *arena;
    JsTab *js;
    // The shown page's config generation and what it decided for the page (#86): the load's,
    // handed over at show. user_agent points at one of the Browser's strings.
    ConfigTree *config;
    uint8_t images_enabled;
    const char *user_agent;
    HistoryEntry *history;
    uint32_t history_count;
    uint32_t history_capacity;
    int32_t history_index;
    char *title;
    char *base_url;
    char *status;
    float progress;
    uint8_t loading;
    uint8_t loaded;        // 0: restored from the session, loads when first shown
    uint8_t scripts_pending;
    uint8_t relayout_pending;
    uint8_t title_stale;           // the page changed since its title was last read (background tabs read it at the frame)
    uint8_t script_frame_pending;
    uint8_t has_scroll_request;
    uint8_t console_dirty;
    uint32_t load_generation;
    // The stop command's way back while a navigation has shown nothing yet: the history index
    // of the page still shown, and whether the navigation pushed an entry past it. Set by the
    // first navigation that starts from a shown page (one started meanwhile keeps it).
    int32_t stop_index;
    uint8_t stop_pushed;
    PageLoad *load;        // the navigation in progress
    PageLoad *frame_loads;
    // Numbers each frame load; its fetches carry it (FetchSpec.version), so an answer finds the
    // load that asked and never a later load of the same frame (#124).
    uint32_t frame_load_serial;
    char *console;
    uint32_t console_length;
    uint32_t console_capacity;
    uint32_t last_line_start;
    uint32_t last_line_length;
    uint32_t last_line_repeats;
    uint8_t has_last_line;
    float page_width;      // <meta name=viewport> width of the shown page, 0 none
    float display_width;   // width the last presented list was laid out at
    float scroll_request_x;
    float scroll_request_y;
    int32_t pending_scroll_y; // scroll for the next present (PLATFORM_KEEP_SCROLL: none)
    int64_t timer_due;     // monotonic ms, -1: no timer
    // about:timing, monotonic ms: when the newest navigation began, and for the page shown when
    // its navigation began, its first paint and its scripts and load events done (0: not yet).
    int64_t navigation_started_ms;
    int64_t shown_started_ms;
    int64_t shown_paint_ms;
    int64_t shown_done_ms;
    int32_t focus_generation;
    // about:config (#103): the page serial (js_tab_page_serial) of the about:config page this tab
    // shows, 0 when it shows anything else. Set and cleared by show(); tab_poll_forms gives a
    // POST to the settings only from that page. outcome: what the last edit made from it did,
    // shown once by the next about:config made in this tab (tab arena; NULL: nothing to say).
    uint32_t about_config_page;
    uint8_t about_config_refused;
    char *about_config_outcome;
    float view_top;
    float view_bottom;
    float last_image_pump_top;
    uint32_t images_in_flight;
    uint32_t image_serial;
    // Image requests waiting for a free fetch (IMAGE_FETCH_PARALLELISM), FIFO.
    ImageRequest *image_queue;
    uint32_t image_queue_count;
    uint32_t image_queue_capacity;
    NetLog net;            // #112: this tab's requests (netlog.c)
} BrowserTab;

// ---- decode worker ----------------------------------------------------------------------------------

typedef struct DecodeJob DecodeJob;

typedef struct DecodeWorker {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    DecodeJob *head;
    DecodeJob *tail;
    int stopping;
    int started;
} DecodeWorker;

// ---- the process -------------------------------------------------------------------------------------

#define RECENT_NAVIGATIONS 20
#define CLOSED_TAB_LIMIT 10
#define CLOSED_TAB_URL_BYTES 2048

struct Browser {
    Platform platform;
    JsProcess *js;
    FontMetrics metrics;
    Arena *arena;          // process lifetime strings (directories, headers' values)
    Arena *frame;          // layout scratch, reset after each layout
    Arena *scratch;        // per event scratch, reset after each event
    char *files_directory;
    char *user_agent;          // Chrome's (ua = chrome)
    char *honest_user_agent;   // ours (ua = honest, #86)
    // navigator/screen for pages, per User-Agent: the skin's JSON with userAgent and vendor
    // set to each (process lifetime, browser arena).
    char *environment_chrome;
    char *environment_honest;
    char *accept_language;
    BrowserTab **tabs;
    uint32_t tab_count;
    uint32_t tab_capacity;
    uint32_t active;       // index into tabs
    uint32_t previous_tab; // id of the tab active before the current one (0: none): about: pages inspect it
    uint32_t next_tab_id;
    FetchSlot **fetches;   // each slot malloc'd once and reused: pointers stay valid as the table grows
    uint32_t fetch_count;
    uint32_t fetch_capacity;
    uint32_t fetch_slot_limit; // FETCH_SLOT_LIMIT; a test lowers it to reach a full table cheaply
    struct WebSocketSlot *sockets;  // #193 (browser_ws.c): WebSockets from open until the platform's closed
    uint32_t socket_count;
    uint32_t socket_capacity;
    uint32_t next_socket_id;
    Inbox inbox;
    FileWriter writer;
    int writer_started;
    PageStore store;
    int store_ready;
    DecodeWorker decoder;
    // The config tree (#86): the current generation (edits swap in the next) and the number
    // the next one gets. search_engine and search_template are the tree's answers, kept here
    // because every typed search reads them.
    ConfigTree *config;
    uint32_t config_generation;
    const char *config_shipped;   // #107: config_shipped, or config_shipped_phone (BrowserConfig.phone_layout)
    uint8_t config_file_missing;  // no config.txt at start: an old session's settings move into one
    int search_engine;
    char search_template[2100];
    float view_width;      // CSS px of the page view (unzoomed)
    float view_height;
    float scroll_x;
    float scroll_y;
    float density;
    uint8_t console_open;
    uint8_t chrome_dirty;
    uint8_t session_dirty;
    uint8_t frame_requested;
    uint8_t in_run;
    uint8_t start_pending; // the restored active tab loads in the first browser_run
    uint8_t load_all_images;
    int blocking_depth;
    char recent[RECENT_NAVIGATIONS][320];
    uint32_t recent_count;
    uint32_t recent_next;
    // tab.reopen (#85): the URLs closed tabs showed, oldest first.
    char closed_tabs[CLOSED_TAB_LIMIT][CLOSED_TAB_URL_BYTES];
    uint32_t closed_count;
    // find (#85): the text looked for last, in which tab, and which match was shown (from 1).
    char find_text[256];
    uint32_t find_tab;
    uint32_t find_match;
    BrowserCounters counters;
    // #134: downloads since the process started (browser_download.c), newest last; the oldest
    // finished ones go when the list is full. Process lifetime, malloc'd.
    struct BrowserDownload *downloads;
    uint32_t download_count;
    uint32_t download_capacity;
    uint32_t next_download_id;
    char build_label[64];          // the commit the skin was built from ("515612d1b25d"), or "dev"
    char net_filter[256];          // #112: network.filter's words ("type:script status:4xx text"); "" shows all
    char build_platform[64];
    // #104 panels (panels.c). panel_frame holds one refresh's tree, rows and lists: reset at the
    // start of each refresh; nothing in it outlives the Platform.panels call that copies them.
    // Not Browser.frame: the page's own display list lives there until its next layout.
    Arena *panel_frame;
    PanelState panel_states[PANEL_STATE_COUNT];  // scroll and expansion per panel id
    float panel_area_width;        // CSS px; 0: the skin has no panel area (Android, tests)
    float panel_area_height;
    uint8_t panel_console_shown;   // #105: the skin shows its console (the console panel takes room)
    uint64_t panel_refreshes;      // the refresh count: a state's last-touched mark
    int64_t panel_next_ms;         // the next timed refresh (monotonic), while any panel exists
    uint8_t panels_dirty;          // the layout, the area or a panel's state changed: refresh now
    uint8_t panels_shown;          // the last refresh sent views (they refresh every 250 ms)
    uint8_t panels_layout_dirty;   // the area, the console's open state or the config changed
    uint32_t panel_sent_count;
    uint32_t panel_sent_ids[PANEL_STATE_COUNT];
    uint64_t panel_sent_hashes[PANEL_STATE_COUNT];  // of each list last sent: an identical list is not sent again
    uint64_t panel_sent_shape;     // hash of the rects, ids, focus, pages and seams last sent
    // #106: the keyboard's panel (0: the live page) and which tab each page shows. Runtime only:
    // tab ids do not survive a restart (#86), so a layout's second page takes whatever tab no
    // other page shows when the browser starts, and the live page is always the active tab's.
    uint32_t panel_focus;
    uint32_t panel_live_page;      // the page showing the active tab
    uint32_t page_panels[PANEL_PAGES];
    uint32_t page_tabs[PANEL_PAGES];
    uint32_t panel_reported_generation;  // the config generation whose layout problems went to the error log (+1)
    uint8_t panel_dragging;        // a seam drag is under way: its edits are saved when it ends
};

// #104: a click or wheel in a panel, in CSS px from the panel's top left.
enum {
    PANEL_INPUT_CLICK = 1,
    PANEL_INPUT_WHEEL = 2,   // delta: rows, positive down
    PANEL_INPUT_CLOSE = 3,   // the header's close mark
    // #106. FOCUS: the user clicked into panel (a page, the toolbar, the console); a page's tab
    // becomes the active one. DRAG: panel is a split, delta the id of the child before the seam,
    // x and y the pointer in window CSS px. DRAG_END: the same, and the layout is saved.
    PANEL_INPUT_FOCUS = 4,
    PANEL_INPUT_DRAG = 5,
    PANEL_INPUT_DRAG_END = 6,
};
typedef struct PanelInput {
    uint32_t panel;
    uint32_t kind;
    float x;
    float y;
    int32_t delta;
} PanelInput;

// panels.c, core thread.
// Rebuilds and sends the panels when due (dirty, or the timed refresh came). Returns ms until the
// next timed refresh, or -1 when no panel exists.
int64_t panels_run(Browser *browser);
void panels_input(Browser *browser, const PanelInput *input);
void panels_area(Browser *browser, float width, float height, int console_shown);
// panel.add: a view of source for tab (0: whichever is active) beside the page; its id, or 0 with
// error filled in. panel.close: id's view (0: the newest) goes; -1 when there is none.
uint32_t panels_add(Browser *browser, const char *source, uint32_t tab, char *error, size_t error_capacity);
int panels_close(Browser *browser, uint32_t id);
// #106: the layout edits (NOTES.md "#106"). Each returns 0, or -1 with error filled in (a
// sentence for the console); id 0 means the focused panel. side: PANEL_SIDE_*. split_with: a
// source name, "page", or "" for the same as what is split. target 0: the window.
enum {
    PANEL_SIDE_LEFT = 1,
    PANEL_SIDE_RIGHT = 2,
    PANEL_SIDE_UP = 3,
    PANEL_SIDE_DOWN = 4,
    PANEL_SIDE_INTO = 5,  // into target as a stacked tab
};
int panels_split(Browser *browser, uint32_t id, int side, const char *split_with, char *error, size_t error_capacity);
int panels_close_checked(Browser *browser, uint32_t id, char *error, size_t error_capacity);
int panels_move(Browser *browser, uint32_t id, int side, uint32_t target, char *error, size_t error_capacity);
int panels_focus_toward(Browser *browser, int side);
int panels_focus(Browser *browser, uint32_t id, char *error, size_t error_capacity);
void panels_reset(Browser *browser);
// The rows of source `index` for tab into a fresh sink (tests and about: pages): capacity rows
// from first, every row's children wanted (as an about: page).
void panels_rows(Browser *browser, int32_t index, uint32_t tab, uint32_t node, const char *filter, BrowserTab *viewer, Arena *arena, uint32_t first,
                 uint32_t capacity, RowSink *sink);
// netlog.c (#112), core thread. The fetch layer's hooks: a record for a slot's request, each hop
// sent, the head, body pieces, the end (error NULL: done), and a stop by its owner.
void net_begin(Browser *browser, FetchSlot *slot, const FetchSpec *spec);
void net_sent(Browser *browser, FetchSlot *slot, const char *method, const char *headers, size_t headers_length);
void net_head(Browser *browser, FetchSlot *slot, int status, const char *headers, size_t headers_length, int64_t network_ms);
void net_body(Browser *browser, FetchSlot *slot, const uint8_t *bytes, size_t length);
void net_end(Browser *browser, FetchSlot *slot, int cancelled, const char *error, int64_t network_ms);
// Script's note that it refused an answer (CORS) for its request id.
void net_note_blocked(Browser *browser, BrowserTab *tab, uint32_t request);
void net_clear(BrowserTab *tab);
// The tab's log as HAR 1.2 JSON (malloc'd; NULL when out of memory). redact: Cookie,
// Set-Cookie and Authorization values written as "(redacted)".
char *net_har(Browser *browser, BrowserTab *tab, int redact, size_t *length);
// The tab.network source's rows (sources.c lists it).
void net_rows(RowSink *sink, const SourceContext *context);

// sources.c: the title a tab shows, read in place.
void source_tab_identity(BrowserTab *tab, char *output, size_t capacity);

// What a page of url is allowed and told (#86), from tree for tab.
typedef struct PageDecision {
    uint8_t javascript;
    uint8_t images;
    uint8_t workers;
    uint8_t script_cache;
    uint8_t offscreen_video_pause;  // video.offscreen.pause
    const char *user_agent;   // one of the Browser's strings
    const char *environment;  // the matching navigator JSON (NULL: the process's)
} PageDecision;

// browser.c
void browser_decide_page(Browser *browser, const ConfigTree *tree, uint32_t tab, const char *url, PageDecision *decision);
// The User-Agent alone (per request: one lookup, not five).
const char *browser_page_user_agent(Browser *browser, const ConfigTree *tree, uint32_t tab, const char *url);
// The lowercase host of url into host (capacity bytes); "" when it has none (about:, data:).
void browser_url_host(const char *url, char *host, size_t capacity);
int64_t browser_now(Browser *browser);
int64_t browser_wall(Browser *browser);
BrowserTab *browser_find_tab(Browser *browser, uint32_t id);
BrowserTab *browser_active(Browser *browser);
void browser_request_frame(Browser *browser);
void browser_mark_chrome(Browser *browser);
void browser_mark_session(Browser *browser);
void browser_record_navigation(Browser *browser, const char *url);
void browser_present(Browser *browser, BrowserTab *tab, int32_t scroll_y);
float browser_layout_width(Browser *browser, BrowserTab *tab);
float browser_layout_height(Browser *browser, BrowserTab *tab);
void inbox_post_internal(Browser *browser, uint32_t kind, const void *head, size_t head_length, const void *tail, size_t tail_length);
// The user's tab and history actions; the commands (browser_commands.c) run them.
void browser_open_tab(Browser *browser);
void browser_switch_to(Browser *browser, uint32_t index);
void browser_close_tab(Browser *browser, uint32_t id);
void browser_go_back(Browser *browser);
void browser_go_forward(Browser *browser);
void browser_save_cookies(Browser *browser);
// The next config generation: entry set (or, with remove, the user's entry for its slot
// dropped), written to config.txt. 0, or -1 when out of memory.
int browser_config_edit(Browser *browser, const ConfigEntry *entry, int remove);
// #106: tree (the caller's hold passes to the Browser) becomes current, written to config.txt
// when save is set: a layout edit made of several entries is one generation, and a seam drag
// writes the file once, when it ends (browser_config_save).
void browser_config_install(Browser *browser, ConfigTree *tree, int save);
void browser_config_save(Browser *browser);

// browser_commands.c: an EVENT_COMMAND record, on the core thread.
void command_handle(Browser *browser, const uint8_t *payload, size_t length);
int inbox_wait_nested(Browser *browser, int64_t timeout_ms, int (*handle)(Browser *, uint32_t, const uint8_t *, size_t, void *), void *opaque);

// browser_download.c (#134)
enum { DOWNLOAD_ACTIVE = 0, DOWNLOAD_DONE = 1, DOWNLOAD_FAILED = 2 };
#define DOWNLOAD_LIST_LIMIT 64
typedef struct BrowserDownload {
    uint32_t id;
    uint32_t tab;
    uint8_t state;           // DOWNLOAD_*
    uint8_t buffered;        // no download_open: the body is kept in buffer and handed over at the end
    uint64_t handle;         // download_open's
    uint64_t received;
    uint64_t expected;       // Content-Length, 0 when unknown
    int64_t started_ms;      // wall clock
    int64_t ended_ms;
    char url[1024];
    char name[256];
    char type[128];
    char path[1024];         // where the platform put it ("" until opened, or when buffered)
    char error[160];
    uint8_t *buffer;
    size_t buffer_length;
    size_t buffer_capacity;
} BrowserDownload;
// A download starts with its answer's headers (name, type, size): returns its id, 0 when it could
// not start (it is then in the list as failed). suggested: <a download> value or NULL.
uint32_t download_begin(Browser *browser, uint32_t tab, const char *url, const char *headers, size_t headers_length, const char *suggested);
void download_data(Browser *browser, uint32_t id, const uint8_t *bytes, size_t length);
// error NULL: done.
void download_finish(Browser *browser, uint32_t id, const char *error);
// <a download href=...> on an http(s) URL: fetched straight to a file. 0 when it could not start.
uint32_t download_fetch(Browser *browser, BrowserTab *tab, const char *url, const char *suggested);
BrowserDownload *download_find(Browser *browser, uint32_t id);
// A download that failed before any answer (a connection error): listed as failed, no file made.
void download_refused(Browser *browser, uint32_t tab, const char *url, const char *suggested, const char *error);
// browser_destroy: active downloads fail (their partial files removed), the list is freed.
void download_shutdown(Browser *browser);

// browser_fetch.c
uint32_t fetch_start(Browser *browser, const FetchSpec *spec);  // slot index + 1, 0 on failure
void fetch_orphan(Browser *browser, uint32_t tab, uint32_t generation, int owner_kinds_mask);
void fetch_handle_event(Browser *browser, uint32_t kind, const uint8_t *payload, size_t length);
int fetch_blocking(Browser *browser, const FetchSpec *spec, FetchSlot **result); // waits on the core thread
void fetch_release(Browser *browser, FetchSlot *slot);
int fetch_owner_mask(int owner);
void fetch_free_all(Browser *browser);
// The first header named name (case-insensitive) in "Name: value\n" lines, or NULL.
const char *fetch_header_value(const char *headers, size_t length, const char *name, size_t *value_length);

// browser_load.c
void load_navigate(Browser *browser, BrowserTab *tab, const char *url, int kind, const uint8_t *post_body, size_t post_length);
void load_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer);
void load_destroy(PageLoad *load);
void load_frame(Browser *browser, BrowserTab *tab, uint64_t frame, const char *url, size_t length);
void load_cancel_all(Browser *browser, BrowserTab *tab);
void load_stop(Browser *browser, BrowserTab *tab);

// browser_about.c: the about: pages (#84), generated from the core's own state into arena (the
// page load's). tab is the tab the page opens in; the page inspects the tab its URL names
// (tab=N), else the tab active before it, else tab itself, whose page is still the one shown
// (the about: page replaces it only after this returns). *resolved gets the URL with tab=
// filled in: what the URL bar and history show, so a reload inspects the same tab. Never
// NULL unless the arena is out of memory.
char *about_page(Browser *browser, BrowserTab *tab, Arena *arena, const char *url, size_t *length, char **resolved);
// The pages there are, for about:about, the palette's "about:" list and the commands' tests.
typedef struct AboutPage {
    const char *name;
    const char *source;    // #104: the source (panels.h) whose rows the page shows
    const char *question;  // what the page answers (about:about lists them)
} AboutPage;
extern const AboutPage about_pages[];
extern const uint32_t about_page_count;
// "about:config", alone or with a query: the page that gets no JavaScript engine and whose
// forms may edit settings (#103).
int about_is_config(const char *url);
// A POST made by about:config's own page (tab_poll_forms checked that): its form body
// (application/x-www-form-urlencoded) applied as one config edit and the outcome kept on tab
// for the next about:config made there (the caller makes the page again, in place). What was
// posted never becomes a URL or a request.
void about_config_submit(Browser *browser, BrowserTab *tab, const char *body, size_t length);

// browser_tab.c
BrowserTab *tab_create(Browser *browser);
void tab_destroy(Browser *browser, BrowserTab *tab);
void tab_after_script(Browser *browser, BrowserTab *tab);
void tab_console_append(BrowserTab *tab, const char *text, size_t length);
void tab_console_clear(BrowserTab *tab);
// #162: formats a tab's waiting console calls (runs page code), or every tab's: the console
// shown, the error log exported, about:log or the errors command read.
void tab_console_format(Browser *browser, BrowserTab *tab);
void browser_console_format_all(Browser *browser);
void tab_set_text(BrowserTab *tab, char **field, const char *text, size_t length);
HistoryEntry *tab_current(BrowserTab *tab);
void tab_history_push(BrowserTab *tab, const char *url, size_t length, const char *title, size_t title_length);
void tab_history_trim_forward(BrowserTab *tab);
void tab_run_frame(Browser *browser, BrowserTab *tab, double time_ms);
void tab_pump_images(Browser *browser, BrowserTab *tab, float width);
void tab_image_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer);
void tab_image_decoded(Browser *browser, const uint8_t *payload, size_t length);
void tab_frame_image_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer);
uint32_t tab_pump_frame_images(Browser *browser, BrowserTab *tab);
void tab_net_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer);
void tab_stream_piece(Browser *browser, FetchSlot *slot, int status, const char *headers, size_t headers_length, const uint8_t *body,
                      size_t body_length);
void tab_tap(Browser *browser, BrowserTab *tab, float x, float y, const char *nearby_href);
void tab_poll_forms(Browser *browser, BrowserTab *tab);
void tab_reset_images(Browser *browser, BrowserTab *tab);
void tab_console_command(Browser *browser, BrowserTab *tab, const char *text, size_t length);
void tab_navigate_event(Browser *browser, const uint8_t *payload, size_t length);
int decode_worker_start(Browser *browser);
void decode_worker_stop(Browser *browser);

#endif
