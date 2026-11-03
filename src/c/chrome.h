// The desktop chrome (#105): the tab strip, the toolbar with the URL field, the status bubble,
// the console, a <select>'s option list and the palette under the URL field, built as one
// display list (layout.h's format) plus the hit regions beside it. Until #105 each desktop
// skin carried its own copy of all this (about 1 100 lines in win32_main.c and again in
// linux_main.c, the same code with different key codes); now a skin keeps the window, its
// input events, the clipboard, the input method and presenting pixels, and asks this file
// what the chrome looks like and what a click or an editing key did.
//
// Everything here runs on the skin's UI thread and owns no threads and no locks: the skin
// copies what the core showed (ChromeShown, ChromeSelect) under its own lock, as before, and
// hands chrome_build pointers to those copies while it holds that lock. ChromeView is the UI
// thread's state for one window: focus, the three line editors, the list and the hits as last
// built. Window lifetime; the list's buffer is the only allocation, grown by doubling and freed
// by chrome_view_free.
#ifndef BROWSER_CHROME_H
#define BROWSER_CHROME_H

#include "layout.h"
#include "platform.h"

#include <stddef.h>
#include <stdint.h>

// Geometry, CSS px. The skins used the same numbers; they live here now so both agree.
#define CHROME_TAB_STRIP_HEIGHT 34.0f
#define CHROME_TOOLBAR_HEIGHT 40.0f
#define CHROME_HEIGHT (CHROME_TAB_STRIP_HEIGHT + CHROME_TOOLBAR_HEIGHT)
#define CHROME_TAB_WIDTH 200.0f
#define CHROME_BUTTON_WIDTH 36.0f
#define CHROME_TEXT 13.0f
#define CHROME_CONSOLE_TEXT 12.0f
#define CHROME_CONSOLE_LINE 16.0f
#define CHROME_PALETTE_ROW 30.0f
#define CHROME_PALETTE_ROWS_SHOWN 12

#define CHROME_TABS 64

// What the core last showed about the window (Platform.chrome), as the skin copied it.
typedef struct ChromeShown {
    uint32_t tab_ids[CHROME_TABS];
    char tab_labels[CHROME_TABS][80];
    uint32_t tab_count;
    uint32_t active;  // index into tab_ids
    char url[4096];
    char title[512];
    char status[256];
    float progress;
    int loading;
    int can_go_back;
    int can_go_forward;
    // #106: each tab's address, for a page that is not live (its toolbar shows it). Last: 16 KB
    // the per-paint fields above should not be spread across.
    char tab_urls[CHROME_TABS][256];
} ChromeShown;

// An open <select>'s options (Platform.select), as the skin copied them.
typedef struct ChromeSelect {
    int active;
    uint32_t select;
    char **labels;
    uint8_t *disabled;
    uint32_t count;
    int32_t selected;
} ChromeSelect;

typedef enum ChromeFocus {
    CHROME_FOCUS_PAGE = 0,
    CHROME_FOCUS_URL = 1,
    CHROME_FOCUS_FIELD = 2,
    CHROME_FOCUS_CONSOLE = 3,
    CHROME_FOCUS_PANEL = 4,  // #106: a view (ChromeView.focused_panel): Up/Down/Page keys scroll it
} ChromeFocus;

// A one-line text editor (URL bar, console input, the mirror of a page's field): UTF-8 text
// and a byte caret. select_all: the whole text is selected (the next keystroke replaces it).
typedef struct ChromeLineEditor {
    char text[8192];
    size_t length;
    size_t caret;
    int select_all;
    // #107: the phone's soft keyboard edits a platform text field and hands over its whole state
    // (chrome_editor_mirror): a selection and the IME's composing region, byte offsets into text.
    // Empty (start == end) everywhere else: the desktop editors never set them.
    size_t selection_start;
    size_t selection_end;
    size_t composition_start;
    size_t composition_end;
} ChromeLineEditor;

// The editing keys, whatever the skin's key codes are (X keysyms, Win32 virtual keys).
typedef enum ChromeEditKey {
    CHROME_EDIT_NONE = 0,
    CHROME_EDIT_BACKSPACE,
    CHROME_EDIT_DELETE,
    CHROME_EDIT_LEFT,
    CHROME_EDIT_RIGHT,
    CHROME_EDIT_HOME,
    CHROME_EDIT_END,
    CHROME_EDIT_SELECT_ALL,
} ChromeEditKey;

// The clickable regions. The skins' button tables (linux_bindings.h, win32_bindings.h) map
// the ones that run a command to its name.
enum {
    CHROME_HIT_NONE = 0,
    CHROME_HIT_TAB,
    CHROME_HIT_TAB_CLOSE,
    CHROME_HIT_NEW_TAB,
    CHROME_HIT_BACK,
    CHROME_HIT_FORWARD,
    CHROME_HIT_RELOAD,
    CHROME_HIT_STOP,
    CHROME_HIT_URL,
    CHROME_HIT_CONSOLE_TOGGLE,
    CHROME_HIT_CONSOLE_INPUT,
    CHROME_HIT_OPTION,
    CHROME_HIT_SELECT_BACKDROP,
    CHROME_HIT_PALETTE_ENTRY,
    CHROME_HIT_OTHER_PAGE,  // #106: a page that is not live, or its toolbar (value: the page's id)
    CHROME_HIT_SEAM,        // #106: an edge between panels to drag (value: index into ChromeLayout.seams)
    CHROME_HIT_TABS_TOGGLE, // #107: the phone toolbar's tab count: shows or hides the tab strip
};

typedef struct ChromeHit {
    int kind;
    float x;
    float y;
    float width;
    float height;
    uint32_t value;  // tab id, option index, palette row
} ChromeHit;

#define CHROME_OTHER_PAGES 3
#define CHROME_SEAMS 32
#define CHROME_HITS (CHROME_TABS * 2 + 32 + CHROME_PALETTE_ROWS_SHOWN + CHROME_OTHER_PAGES * 2 + CHROME_SEAMS)

typedef struct ChromeView {
    ChromeFocus focus;
    uint32_t focused_panel;     // CHROME_FOCUS_PANEL: the view's id
    uint32_t core_focus;        // the core's focus as last applied (chrome_apply_focus)
    ChromeLineEditor url_editor;
    ChromeLineEditor console_editor;
    ChromeLineEditor field_editor;
    int console_open;
    int tabs_shown;             // #107, the phone: the tab strip is shown (it takes room only then)
    uint32_t palette_selected;  // the highlighted palette entry while the URL field lists some
    float url_x;                // the URL field as last built, CSS px: the palette hangs under it
    float url_y;                // the toolbar's top
    float url_width;
    char *list;                 // the chrome's display list, rebuilt per paint
    size_t list_length;
    size_t list_capacity;
    ChromeHit hits[CHROME_HITS];
    uint32_t hit_count;
} ChromeView;

// #105: where the page and the chrome's pieces are in the window, CSS px. The core places them
// from the layout lines (panels.c; Platform.panels brings them); an empty rect is a piece the
// layout leaves out, and it is neither drawn nor hit.
typedef struct ChromeRect {
    float x, y, width, height;
} ChromeRect;

// #106: a page that is not live (platform.h PlatformPage).
typedef struct ChromeOtherPage {
    ChromeRect page;
    ChromeRect toolbar;
    uint32_t page_id;
    uint32_t tab;
} ChromeOtherPage;

// #106: an edge to drag (platform.h PlatformSeam).
typedef struct ChromeSeam {
    ChromeRect band;
    uint32_t split;
    uint32_t before;
    int vertical;
} ChromeSeam;

typedef struct ChromeLayout {
    ChromeRect page;
    ChromeRect tabs;
    ChromeRect toolbar;
    ChromeRect console;
    // #106: the pieces' ids for browser_post_panel_input's FOCUS, the core's focus, the pages
    // that are not live and the seams. All 0 in chrome_default_layout's answer.
    uint32_t page_id;
    uint32_t toolbar_id;
    uint32_t console_id;
    uint32_t focus;
    uint32_t other_count;
    ChromeOtherPage others[CHROME_OTHER_PAGES];
    uint32_t seam_count;
    ChromeSeam seams[CHROME_SEAMS];
} ChromeLayout;

// What a Platform.panels call placed, as the skin keeps it (copied under the skin's lock).
void chrome_layout_from_panels(ChromeLayout *layout, const PlatformPanels *panels);

// The core moved the keyboard (panel.focus.*, a split, a click it was told of): the view's
// focus follows when layout->focus differs from the last one applied. The URL field opens with
// the live tab's address selected, as Ctrl+L opens it. Returns 1 when the focus changed.
int chrome_apply_focus(ChromeView *view, const ChromeLayout *layout, const ChromeShown *shown);

// What the shipped layout lines (config_shipped.c) place, computed here for a skin that has no
// answer from the core yet (its first paint, or a core with no config at all). The two are the
// same arithmetic and test_chrome holds them equal; the core's answer wins once it arrives.
void chrome_default_layout(float width, float height, int console_open, ChromeLayout *layout);
// #107: the same for the phone's shipped lines (config_shipped_phone): the page, the console, the
// tab strip, the 48 px toolbar at the bottom. area_flags: browser_post_panel_area's.
void chrome_phone_layout(float width, float height, int area_flags, ChromeLayout *layout);
#define CHROME_PHONE_TOOLBAR_HEIGHT 48.0f
#define CHROME_PHONE_BUTTON_WIDTH 52.0f

// One paint's inputs besides the view. Pointers are the skin's copies, read under its lock.
typedef struct ChromeFrame {
    float width;         // the window, CSS px
    float height;
    const ChromeShown *shown;
    const ChromeSelect *select;
    const char *console;  // the active tab's console text (NULL: none)
    size_t console_length;
    const ChromeLayout *layout;  // the status bubble sits on the page's bottom-left corner
    int phone;                   // #107: the phone's toolbar (back, the URL field, tab count, console)
} ChromeFrame;

// Rebuilds view->list and view->hits: the strip and the toolbar in their rects, the status
// bubble, the console in its rect when open, the select when active, the palette under the URL
// field when it lists entries. Text is
// measured with metrics (the skin's glyph source), so the list matches what raster.c draws.
void chrome_build(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics);
void chrome_view_free(ChromeView *view);

// The region under (x, y) in window CSS px as last built, or NULL. Overlays win (added last).
const ChromeHit *chrome_hit_at(const ChromeView *view, float x, float y);


void chrome_editor_set(ChromeLineEditor *editor, const char *text, size_t length);
// #107: the platform text field's whole state (the phone's IME): text, the selection [start, end)
// with the caret at end, the composing region (start == end: none). Byte offsets, clamped to the
// text and moved back to a code point's first byte.
void chrome_editor_mirror(ChromeLineEditor *editor, const char *text, size_t length, size_t selection_start, size_t selection_end,
                          size_t composition_start, size_t composition_end);
void chrome_editor_insert(ChromeLineEditor *editor, const char *text, size_t length);
// Applies an editing key; 1 when key was one (the caret moved or the text changed).
int chrome_editor_key(ChromeLineEditor *editor, ChromeEditKey key);
// The editor the keyboard types into, or NULL when the page has it.
ChromeLineEditor *chrome_focused_editor(ChromeView *view);

// Up or Down in the URL field: the palette's highlighted row moves (wrapping). The core keeps
// no state for it; it is only what Enter will take.
void chrome_palette_move(ChromeView *view, int down);

// Enter in the URL field (entry -1: the highlighted row, if any) or a click on palette row
// entry. Writes the command to post into *name (the command table's string) and its argument
// (pointing into the URL editor's text, valid until the next edit) and returns 1; returns 0 when nothing is
// posted (no command matches: the field stays open to fix the word). Focus leaves the field
// whenever something is posted or the field was empty.
int chrome_url_enter(ChromeView *view, int32_t entry, const char **name, const char **argument, size_t *argument_length);

#endif
