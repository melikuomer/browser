// The phone's chrome drawn by the core (#107, android.chrome core): the state the Android skin
// keeps for it and what a touch on it means. chrome.c builds the pictures; this file turns
// touches, the IME's edits and the back key into one ChromeAction the skin carries out (post a
// command, show or hide the soft keyboard, post the panel area again, ...). It is plain C with no
// JNI in it so the host tests drive it exactly as MainActivity does through jni_browser.c.
//
// Threads: the skin's core thread writes what the core showed (chrome_phone_shown,
// chrome_phone_panels, chrome_phone_console) and its UI thread does everything else; the skin
// holds one lock around every call (jni_browser.c), so nothing here locks.
//
// Lifetime: process. The Android core outlives Activities (MainActivity's SHELL), and so does
// this: a recreated Activity finds the editors and the last layout where they were.
#ifndef BROWSER_CHROME_PHONE_H
#define BROWSER_CHROME_PHONE_H

#include "chrome.h"

#include <stddef.h>
#include <stdint.h>

#define CHROME_PHONE_PANELS 16
// The native BottomBar's numbers: a swipe is 48 dp of travel, more along its axis than across.
#define CHROME_PHONE_SWIPE 48.0f

typedef struct ChromePhonePanel {
    uint32_t id;
    ChromeRect rect;
    char *list;  // malloc'd copy of the core's display list for it
    size_t length;
} ChromePhonePanel;

typedef struct ChromePhone {
    ChromeView view;     // UI thread
    ChromeShown shown;   // core thread writes, UI reads (under the skin's lock)
    ChromeLayout layout; // the core's answer (laid_out), else chrome_phone_layout's
    int laid_out;
    ChromePhonePanel panels[CHROME_PHONE_PANELS];
    uint32_t panel_count;
    char *console;       // the active tab's console text (malloc'd), NULL: none yet
    size_t console_length;
    float width;         // the window, CSS px, as last built
    float height;
    float drag_rows;     // a drag in a panel: what is left of a row not yet scrolled
    char console_line[8192];  // CHROME_ACTION_CONSOLE_LINE's argument (the input is emptied at once)
    char tab_text[16];        // a tab id as text: tab.switch / tab.close's argument
} ChromePhone;

typedef enum ChromeTouchKind {
    CHROME_TOUCH_TAP = 1,
    CHROME_TOUCH_LONG_PRESS = 2,
    CHROME_TOUCH_SWIPE = 3,  // released after moving past the touch slop: x, y where it went down, dx, dy its travel
    CHROME_TOUCH_DRAG = 4,   // still moving: dx, dy since the last DRAG (scrolls a panel)
} ChromeTouchKind;

typedef struct ChromeTouch {
    ChromeTouchKind kind;
    float x;  // window CSS px
    float y;
    float dx;
    float dy;
} ChromeTouch;

typedef enum ChromeActionKind {
    CHROME_ACTION_NONE = 0,
    CHROME_ACTION_REDRAW,         // only the chrome's picture changed
    CHROME_ACTION_COMMAND,        // post command with argument (the command table's name)
    CHROME_ACTION_EDIT,           // the URL field or the console input took the keyboard: load the
                                  // skin's text field from chrome_phone_editor and show the IME
    CHROME_ACTION_AREA,           // the room changed (the tab strip or the console): post the area again
    CHROME_ACTION_PANEL,          // browser_post_panel_input(panel, panel_kind, x, y, delta)
    CHROME_ACTION_CONSOLE_LINE,   // post argument as a console line; the input is empty again
    CHROME_ACTION_BACKGROUND,     // back with nothing to go back to: the app goes to the background
    CHROME_ACTION_SEARCH_ENGINES, // the skin's search engine menu (a long press on the URL field)
} ChromeActionKind;

typedef struct ChromeAction {
    ChromeActionKind kind;
    const char *command;   // CHROME_ACTION_COMMAND
    // Into the ChromePhone (its tab id text, its console line or the URL editor), never into the
    // action itself: an action is a value the caller may copy. Valid until the next call.
    const char *argument;
    size_t argument_length;
    uint32_t panel;        // CHROME_ACTION_PANEL
    int panel_kind;        // 1 click, 2 wheel, 3 close, 4 focus (browser_post_panel_input's)
    float x;
    float y;
    int32_t delta;
    int keyboard;          // 1 show the soft keyboard, -1 hide it, 0 leave it as it is
} ChromeAction;

// The core thread's copies.
void chrome_phone_shown(ChromePhone *phone, const PlatformChrome *chrome);
void chrome_phone_panels(ChromePhone *phone, const PlatformPanels *panels);
void chrome_phone_console(ChromePhone *phone, const char *text, size_t length);
void chrome_phone_free(ChromePhone *phone);

// The flags for browser_post_panel_area (PANEL_AREA_*): the console when open, the tab strip
// only while the tabs button shows it.
int chrome_phone_area_flags(const ChromePhone *phone);

// Rebuilds the chrome for a window of width x height CSS px. Returns 1 when the core moved the
// keyboard into the URL field or the console (the skin shows the IME), -1 when out of one (hide
// it), 0 otherwise.
int chrome_phone_build(ChromePhone *phone, float width, float height, const FontMetrics *metrics);

// The page's rect, CSS px (the core's answer, or the shipped arithmetic before it).
ChromeRect chrome_phone_page(const ChromePhone *phone);

// Who a touch that went down at (x, y) belongs to: 0 the page (the skin's own scrolling and taps
// as before), 1 the chrome, 2 a panel. Asked at the finger's down; the rest of that touch follows.
int chrome_phone_owner(const ChromePhone *phone, float x, float y);

// A touch on the chrome or a panel (chrome_phone_owner said 1 or 2).
void chrome_phone_touch(ChromePhone *phone, const ChromeTouch *touch, ChromeAction *action);

// The page was tapped: an editor that had the keyboard gives it up. 1 when the IME should hide.
int chrome_phone_page_tapped(ChromePhone *phone);

// The skin's text field changed (the IME): its text and selection and composing region, byte
// offsets. Goes into the focused editor; nothing when no editor has the keyboard.
void chrome_phone_mirror(ChromePhone *phone, const char *text, size_t length, size_t selection_start, size_t selection_end,
                         size_t composition_start, size_t composition_end);
// The focused editor (URL field or console input), or NULL: what the skin's text field loads on
// CHROME_ACTION_EDIT.
const ChromeLineEditor *chrome_phone_editor(const ChromePhone *phone);
// Enter (the IME's Go or Done) in the focused editor.
void chrome_phone_enter(ChromePhone *phone, ChromeAction *action);
// The system back key.
void chrome_phone_back(ChromePhone *phone, ChromeAction *action);
// A command the core handed back to the skin (Platform.command: url.focus, palette.open,
// console.toggle). Others: CHROME_ACTION_NONE (the skin's own code handles them, as log.export).
void chrome_phone_skin_command(ChromePhone *phone, const char *name, const char *argument, size_t length, ChromeAction *action);

#endif
