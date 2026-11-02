// Panels (#104): named sources of typed rows, one table that draws any of them, and the panel
// tree derived from config each refresh. NOTES.md "#104" has the design and the reasons; in
// short:
//
// A source is a C function that walks one structure of the core (the DOM, the arenas, the
// fetch table, a tab's media elements...) into rows through a RowSink. It never allocates and
// never writes to what it reads. The sink keeps only the rows inside its window and counts the
// rest, so a 10 000-node DOM in a 30-row panel formats 30 rows. The same rows become HTML for
// an about:X tab (table_write_html) or a display list for a panel (table_write_list).
//
// Lifetimes: rows and their strings live in the sink's arena, which is frame lifetime for its
// owner (a panel refresh's arena, or an about: page's load arena). Sources hold nothing across
// calls. Panel view state (scroll, expansion) is process lifetime, keyed by panel id.
//
// Core thread only.
#ifndef BROWSER_PANELS_H
#define BROWSER_PANELS_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

typedef struct Browser Browser;
typedef struct BrowserTab BrowserTab;
struct ConfigTree;

typedef enum RowKind {
    ROW_TEXT = 0,    // a name and a value
    ROW_NUMBER = 1,  // the value is a count or a size
    ROW_CODE = 2,    // the value is code-like (a URL, a tag, a path): monospace
    ROW_LINK = 3,    // Row.link is where it leads (an about: URL)
    ROW_NOTE = 4,    // a sentence: the name spans the row, no value
    ROW_GONE = 5,    // what the panel should show is not there (a closed tab, an unknown source)
    ROW_EDIT = 6,    // Row.edit names a config slot; the value is its current value
} RowKind;

enum {
    ROW_HAS_CHILDREN = 1,
    ROW_EXPANDED = 2,  // its children follow (open by the source's default or a user's toggle)
    ROW_MINE = 4,      // belongs to the inspected tab (drawn bold)
    ROW_OPEN_BY_DEFAULT = 8,
};

enum {
    ROW_EDIT_SET = 1,     // one control per choice (or a text field), posting op=set
    ROW_EDIT_REMOVE = 2,  // a Remove / Reset button, posting op=remove
    ROW_EDIT_ADD = 3,     // the add form: host, key, value typed
};

// A config slot a row edits: the five fields about:config's forms post (NOTES.md "#103"). The
// edit itself goes through config_parse_line and browser_config_edit, never through here.
typedef struct RowEdit {
    uint8_t op;          // ROW_EDIT_*
    uint8_t scope;       // CONFIG_SCOPE_*
    uint8_t key;         // ConfigKeyId
    uint8_t secret;      // the value is never shown or prefilled (search.template)
    const char *target;  // site host or tab id; NULL for global
    const char *current; // the value in effect (ROW_EDIT_SET draws it as chosen)
    const char *label;   // the button's text
} RowEdit;

typedef struct Row {
    uint64_t key;        // hash of the parent's key and this row's name: expansion is kept by it
    const char *name;
    const char *value;   // "" for none
    const char *link;    // ROW_LINK: an about: URL; else NULL
    const RowEdit *edit; // ROW_EDIT: the slot; else NULL
    uint32_t index;      // position in the whole walk (rows hidden under collapsed parents not counted)
    uint16_t depth;
    uint8_t kind;        // RowKind
    uint8_t flags;       // ROW_*
} Row;

#define ROW_DEPTH_LIMIT 64

// Where expansion comes from: the panel's toggled keys (a key whose state differs from the
// source's default), or for HTML every row with children opens (the page holds them all in
// <details>, collapsed ones closed).
typedef struct PanelState PanelState;

typedef struct RowSink {
    Arena *arena;
    Row *rows;            // the window: rows[0] is walk row `first`
    uint32_t capacity;
    uint32_t count;
    uint32_t first;
    uint32_t total;       // rows the walk visited (the window plus what it only counted)
    int expand_all;       // HTML: every child is wanted, whatever the toggles
    const PanelState *state;
    uint16_t depth;
    uint8_t skipping[ROW_DEPTH_LIMIT];  // children of a collapsed row: not counted, not kept
    uint64_t parents[ROW_DEPTH_LIMIT];  // key of the open row at each depth
    uint32_t hidden_depth;  // > 0: inside a collapsed row this many levels deep
    int out_of_memory;
} RowSink;

void row_sink_begin(RowSink *sink, Arena *arena, uint32_t first, uint32_t capacity, const PanelState *state, int expand_all);
// A row with children. Returns 1 when its children are wanted (it is expanded); the source then
// writes them and calls row_close. With 0 it calls row_close at once (or skips its children).
// value_format NULL: no value. flags: ROW_MINE, ROW_OPEN_BY_DEFAULT.
int row_open(RowSink *sink, uint8_t kind, uint8_t flags, const char *name, const char *value_format, ...)
    __attribute__((format(printf, 5, 6)));
// row_open with a number in the key instead of a unique name (DOM rows: the node index), so the
// name need only be formatted when row_wanted says the row is inside the window.
int row_open_id(RowSink *sink, uint8_t kind, uint8_t flags, uint64_t id, const char *name, const char *value_format, ...)
    __attribute__((format(printf, 6, 7)));
void row_close(RowSink *sink);
void row_leaf(RowSink *sink, uint8_t kind, uint8_t flags, const char *name, const char *value_format, ...) __attribute__((format(printf, 5, 6)));
// A leaf whose name is formatted too (only when it is inside the window).
void row_leaf_named(RowSink *sink, uint8_t kind, uint8_t flags, const char *value, const char *name_format, ...)
    __attribute__((format(printf, 5, 6)));
// The last row written, when it is inside the window (to attach a link or an edit); else NULL.
Row *row_last(RowSink *sink);
// 1 when the next row lands inside the window (a source may skip expensive work otherwise).
int row_wanted(const RowSink *sink);
// Strings for links and edits, in the sink's arena.
char *row_format(RowSink *sink, const char *format, ...) __attribute__((format(printf, 2, 3)));

// ---- sources ---------------------------------------------------------------------------------------

typedef struct SourceContext {
    Browser *browser;
    BrowserTab *tab;       // the tab a tab-bound source looks at; NULL when it is gone
    uint32_t tab_id;       // the id asked for (shown in the gone row)
    BrowserTab *viewer;    // the tab showing the rows (an about: page's own tab); NULL for a panel
    uint32_t node;         // tab.dom / tab.layout: root the walk here (NODE_NONE: the document)
    const char *filter;    // config: keep only rows whose text contains it ("" keeps all)
    Arena *scratch;        // per call: layout passes and copies the source needs (reset by the caller)
} SourceContext;

enum {
    SOURCE_BROWSER = 0,  // the process's state; the tab only marks rows as "mine"
    SOURCE_TAB = 1,      // looks at one tab: a gone tab is one ROW_GONE row
    SOURCE_TAB_PAGE = 2, // looks at the page a tab shows: no page is one ROW_GONE row too
};

typedef struct Source {
    const char *name;
    uint8_t target;  // SOURCE_*
    const char *question;
    void (*rows)(RowSink *sink, const SourceContext *context);
} Source;

extern const Source source_table[];
extern const uint32_t source_count;
// The source named by length bytes of name, or -1 (the nil source: the panel says so).
int32_t source_find(const char *name, size_t length);
// Runs source `index` (or writes the nil source's gone row for -1) with the gone rules above.
void source_rows(int32_t index, RowSink *sink, const SourceContext *context);

// ---- the table ---------------------------------------------------------------------------------------

// The window's rows as about: page HTML (details for rows with children, div for leaves,
// forms for edit rows) appended through write (the about: writer). Every string goes through
// escape.
typedef struct HtmlOut {
    void *context;
    void (*text)(void *context, const char *text);
    void (*escaped)(void *context, const char *text, size_t length, size_t limit);
} HtmlOut;
void table_write_html(const RowSink *sink, const HtmlOut *out);

#define PANEL_ROW_HEIGHT 18.0f
#define PANEL_HEADER_HEIGHT 22.0f
#define PANEL_FONT_SIZE 12.0f

// The window's rows as a display list (layout.h's format) for a panel width x height CSS px,
// with a header naming the panel: one title, or (#106) a stack's titles side by side in equal
// cells with titles[shown] raised. focused: the header is tinted (the keyboard's panel). In
// arena; NULL when out of memory.
const char *table_write_list(const RowSink *sink, Arena *arena, float width, float height, const char *const *titles, uint32_t title_count,
                             uint32_t shown, int focused, size_t *length);

// ---- panels ----------------------------------------------------------------------------------------

#define PANEL_STATE_COUNT 32
#define PANEL_TOGGLED_LIMIT 64
// A state untouched for this many refreshes belongs to a closed panel: its slot may be reused.
#define PANEL_STATE_IDLE_REFRESHES 64
#define PANEL_REFRESH_MS 250

struct PanelState {
    uint32_t panel;          // 0: free
    uint32_t first_row;      // the scroll
    uint64_t toggled[PANEL_TOGGLED_LIMIT];
    uint32_t toggled_count;
    uint64_t touched;        // the refresh that last used it
};

enum {
    PANEL_SPLIT_X = 1,
    PANEL_SPLIT_Y = 2,
    PANEL_PAGE = 3,
    PANEL_VIEW = 4,
    // #105: the chrome's pieces. The core only places them; the skin draws each in its rect
    // (chrome.c), because what they show (the URL being edited, the caret, the IME's text) is the
    // UI thread's and changes per keystroke, not per refresh.
    PANEL_TABS = 5,
    PANEL_TOOLBAR = 6,
    PANEL_CONSOLE = 7,
    // #106: views as stacked tabs, one shown (PanelNode.shown) in the whole rect.
    PANEL_STACK = 8,
};

// #106: pages (each with the toolbar of its column) a layout may hold. One is live (the active
// tab's); the others show their tab's last frame until they are focused.
#define PANEL_PAGES 4
// The smallest extent a drag or a split leaves a panel along the axis it changes.
#define PANEL_MINIMUM_SIZE 48.0f
// Seams sent to the skin (the edges between siblings that a drag can move).
#define PANEL_SEAMS 32
// Nodes a layout may hold; an edit refuses to grow past it.
#define PANEL_LINES 64

// One node of the tree derived from config (panel arena, rebuilt each refresh).
typedef struct PanelNode {
    uint32_t id;
    uint32_t parent;     // the parent's panel id; 0: the root's place
    uint8_t kind;        // PANEL_*
    uint8_t placed;      // reached from the root: it has a rect (a closed console's is empty)
    uint8_t shipped;     // the line is the shipped default's, not the user's
    uint8_t duplicate;   // a second tab strip or console, or a page past PANEL_PAGES: no room, not drawn
    uint8_t stacked;     // a child of a stack that is not the one shown: placed, no room
    float fraction;      // the share; 0: fixed px
    float pixels;        // fixed px when fraction is 0, else the share's floor (0: none)
    int32_t source;      // PANEL_VIEW: source_table index, -1: nil (unknown name)
    uint32_t tab;        // PANEL_VIEW: 0 for the active tab, else a tab id; PANEL_STACK: the shown child's id as written
    const char *source_name;
    float x, y, width, height;  // CSS px in the area (since #105 the whole window)
    int32_t first_child; // indices into the tree's nodes, -1: none
    int32_t next_sibling;
    int32_t shown;       // PANEL_STACK: the child shown; PANEL_TOOLBAR: the page it belongs to (-1: none)
} PanelNode;

// #106: an edge between two siblings of a split, as a band the skin can grab.
typedef struct PanelSeam {
    uint32_t split;      // the split's id
    uint32_t before;     // the child before the edge (its id); the next shown sibling is after it
    uint8_t axis;        // PANEL_SPLIT_X: a vertical edge dragged sideways; PANEL_SPLIT_Y: across
    float x, y, width, height;
} PanelSeam;

typedef struct PanelTree {
    PanelNode *nodes;
    uint32_t count;
    int32_t root;        // -1: no layout at all (no config): the skin's chrome_default_layout
    int32_t page;        // the first page leaf, -1 when none
    int32_t tabs;        // the first placed piece of each kind, -1 when the layout has none
    int32_t toolbar;
    int32_t console;
    int32_t pages[PANEL_PAGES];  // every page placed, tree order (pages[0] == page)
    uint32_t page_count;
    uint32_t views;      // placed views
    uint8_t fallback;    // the user's lines made no usable tree: this is the shipped one
    uint8_t user_only;   // #106: the user's lines alone made the tree (an edit command wrote them)
    PanelSeam seams[PANEL_SEAMS];
    uint32_t seam_count;
    // #106: what the lines said that the tree could not use (a missing parent, a cycle, an
    // unknown source...), one sentence per problem, for about:log. In the arena; "" for none.
    const char *problems;
    size_t problems_length;
} PanelTree;

// The tree for the layout lines of config (CONFIG_SCOPE_PANEL), laid out in width x height
// with the console open or closed (closed: its extent goes to its siblings). The user's lines
// alone when they make a usable tree (what the edit commands write, #106); else a user line
// replaces the shipped line with the same id, in its place. Never fails: what does not fit is
// left out, and a tree that places no page or no toolbar is replaced by the shipped one, so a
// bad hand edit can never hide the page or the URL field (the one way to fix the file from
// inside).
void panel_tree_from_config(const struct ConfigTree *config, Arena *arena, float width, float height, int console_open, PanelTree *tree);

// A node's size as the config line writes it ("0.3", "40px", "0.4,140px"), for panel.add and
// panel.close when they rewrite a line in place.
void panel_size_text(const PanelNode *node, char *text, size_t capacity);

// The panel ids in use and the largest, for panel.add and panel.close.
uint32_t panel_largest_id(const struct ConfigTree *config);

// Process-lifetime panel state for panel id (found, or a free or idle slot taken). Never NULL.
PanelState *panel_state(PanelState *states, uint32_t panel, uint64_t refresh);
// 1 when key's expansion differs from its source's default.
int panel_state_toggled(const PanelState *state, uint64_t key);
void panel_state_toggle(PanelState *state, uint64_t key);

#endif
