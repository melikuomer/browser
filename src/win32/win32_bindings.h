// The Windows skin's keys and buttons, as data: each names a command of the core's table
// (browser.h BrowserCommand) and nothing else. The skin looks a key or a click up here and
// posts the name; the host test compiles this header too and checks that every name is a row
// of the table, so a renamed command fails a test instead of a key going dead. That is why
// this file includes no windows.h: virtual-key codes are written as numbers.
#ifndef BROWSER_WIN32_BINDINGS_H
#define BROWSER_WIN32_BINDINGS_H

#include "chrome.h"

#include <stdint.h>

enum {
    BINDING_CONTROL = 1,
    BINDING_SHIFT = 2,
    BINDING_ALT = 4,
};

// Virtual-key codes (winuser.h) the table uses. Letters are their ASCII capitals.
enum {
    BINDING_KEY_TAB = 0x09,
    BINDING_KEY_LEFT = 0x25,
    BINDING_KEY_UP = 0x26,
    BINDING_KEY_RIGHT = 0x27,
    BINDING_KEY_DOWN = 0x28,
    BINDING_KEY_BACKSLASH = 0xDC,  // VK_OEM_5 on a US layout
    BINDING_KEY_MINUS = 0xBD,      // VK_OEM_MINUS
    BINDING_KEY_F5 = 0x74,
    BINDING_KEY_F6 = 0x75,
    BINDING_KEY_F12 = 0x7B,
};

typedef struct KeyBinding {
    uint32_t key;        // virtual-key code
    uint32_t modifiers;  // BINDING_*: all of them held, and no other
    const char *command;
} KeyBinding;

// Checked before any focused editor sees the key, so these work from the URL field and from
// a page's text field alike.
static const KeyBinding key_bindings[] = {
    {'L', BINDING_CONTROL, "url.focus"},
    {BINDING_KEY_F6, 0, "url.focus"},
    {'T', BINDING_CONTROL, "tab.new"},
    {'T', BINDING_CONTROL | BINDING_SHIFT, "tab.reopen"},
    {'W', BINDING_CONTROL, "tab.close"},
    {BINDING_KEY_TAB, BINDING_CONTROL, "tab.next"},
    {BINDING_KEY_TAB, BINDING_CONTROL | BINDING_SHIFT, "tab.previous"},
    {'R', BINDING_CONTROL, "reload"},
    {BINDING_KEY_F5, 0, "reload"},
    {BINDING_KEY_F12, 0, "console.toggle"},
    {BINDING_KEY_LEFT, BINDING_ALT, "back"},
    {BINDING_KEY_RIGHT, BINDING_ALT, "forward"},
    {'P', BINDING_CONTROL | BINDING_SHIFT, "palette.open"},
    {'F', BINDING_CONTROL, "find"},
    // #106: panels, the same keys as Linux. Ctrl+Alt+arrows move the keyboard between panels;
    // with Shift they move the focused panel to that side of the window. (Some Intel graphics
    // drivers take Ctrl+Alt+arrows for screen rotation; the commands are in the palette too.)
    {BINDING_KEY_LEFT, BINDING_CONTROL | BINDING_ALT, "panel.focus.left"},
    {BINDING_KEY_RIGHT, BINDING_CONTROL | BINDING_ALT, "panel.focus.right"},
    {BINDING_KEY_UP, BINDING_CONTROL | BINDING_ALT, "panel.focus.up"},
    {BINDING_KEY_DOWN, BINDING_CONTROL | BINDING_ALT, "panel.focus.down"},
    {BINDING_KEY_LEFT, BINDING_CONTROL | BINDING_ALT | BINDING_SHIFT, "panel.move.left"},
    {BINDING_KEY_RIGHT, BINDING_CONTROL | BINDING_ALT | BINDING_SHIFT, "panel.move.right"},
    {BINDING_KEY_UP, BINDING_CONTROL | BINDING_ALT | BINDING_SHIFT, "panel.move.up"},
    {BINDING_KEY_DOWN, BINDING_CONTROL | BINDING_ALT | BINDING_SHIFT, "panel.move.down"},
    {BINDING_KEY_BACKSLASH, BINDING_CONTROL | BINDING_ALT, "panel.split.right"},
    {BINDING_KEY_MINUS, BINDING_CONTROL | BINDING_ALT, "panel.split.down"},
    {'W', BINDING_CONTROL | BINDING_ALT, "panel.close"},
};

// The chrome's clickable regions (chrome.h CHROME_HIT_*, #105) that run a command. Its argument
// is the region's value (a tab id) when the command takes a tab.
typedef struct ButtonBinding {
    int hit;
    const char *command;
} ButtonBinding;

static const ButtonBinding button_bindings[] = {
    {CHROME_HIT_TAB, "tab.switch"},
    {CHROME_HIT_TAB_CLOSE, "tab.close"},
    {CHROME_HIT_NEW_TAB, "tab.new"},
    {CHROME_HIT_BACK, "back"},
    {CHROME_HIT_FORWARD, "forward"},
    {CHROME_HIT_RELOAD, "reload"},
    {CHROME_HIT_STOP, "stop"},
    {CHROME_HIT_CONSOLE_TOGGLE, "console.toggle"},
};

// The one name the skin posts outside the tables: Enter in the URL field with an address
// (palette entries carry their own row). Here so the test checks it too.
#define WIN32_COMMAND_NAVIGATE "navigate"

// The rows the core hands back for this skin to carry out (Platform.command).
#define WIN32_SKIN_URL_FOCUS "url.focus"
#define WIN32_SKIN_PALETTE_OPEN "palette.open"
#define WIN32_SKIN_CONSOLE_TOGGLE "console.toggle"
#define WIN32_SKIN_LOG_EXPORT "log.export"
#define WIN32_SKIN_CLIPBOARD_WRITE "clipboard.write"  // #133: page text for the system clipboard
static const char *const skin_commands[] = {WIN32_SKIN_URL_FOCUS, WIN32_SKIN_PALETTE_OPEN, WIN32_SKIN_CONSOLE_TOGGLE, WIN32_SKIN_LOG_EXPORT, WIN32_SKIN_CLIPBOARD_WRITE};

#endif
