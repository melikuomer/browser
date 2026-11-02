// The Linux skin's keys and buttons, as data (#90): each names a command of the core's table
// (browser.h BrowserCommand) and nothing else. The skin looks a key or a click up here and posts
// the name; tests/test_browser.c compiles this header too and checks every name is a row of the
// table, as it does for Win32's. That is why no X11 header is included: keysyms are numbers.
//
// Keys are matched on the keysym of the key's first level (XLookupKeysym index 0), so a letter
// is its lowercase keysym whatever Shift does, and Shift+Tab is still Tab with BINDING_SHIFT.
#ifndef BROWSER_LINUX_BINDINGS_H
#define BROWSER_LINUX_BINDINGS_H

#include "chrome.h"

#include <stdint.h>

enum {
    LINUX_BINDING_CONTROL = 1,
    LINUX_BINDING_SHIFT = 2,
    LINUX_BINDING_ALT = 4,
};

// keysymdef.h values the tables and the skin use.
enum {
    LINUX_KEY_TAB = 0xff09,
    LINUX_KEY_LEFT = 0xff51,
    LINUX_KEY_UP = 0xff52,
    LINUX_KEY_RIGHT = 0xff53,
    LINUX_KEY_DOWN = 0xff54,
    LINUX_KEY_F5 = 0xffc2,
    LINUX_KEY_F6 = 0xffc3,
    LINUX_KEY_F12 = 0xffc9,
};

typedef struct LinuxKeyBinding {
    uint32_t keysym;
    uint32_t modifiers;  // LINUX_BINDING_*: all of them held, and no other
    const char *command;
} LinuxKeyBinding;

// Checked before any focused editor sees the key, so these work from the URL field and from a
// page's text field alike. The same keys as Windows.
static const LinuxKeyBinding linux_key_bindings[] = {
    {'l', LINUX_BINDING_CONTROL, "url.focus"},
    {LINUX_KEY_F6, 0, "url.focus"},
    {'t', LINUX_BINDING_CONTROL, "tab.new"},
    {'t', LINUX_BINDING_CONTROL | LINUX_BINDING_SHIFT, "tab.reopen"},
    {'w', LINUX_BINDING_CONTROL, "tab.close"},
    {LINUX_KEY_TAB, LINUX_BINDING_CONTROL, "tab.next"},
    {LINUX_KEY_TAB, LINUX_BINDING_CONTROL | LINUX_BINDING_SHIFT, "tab.previous"},
    {'r', LINUX_BINDING_CONTROL, "reload"},
    {LINUX_KEY_F5, 0, "reload"},
    {LINUX_KEY_F12, 0, "console.toggle"},
    {LINUX_KEY_LEFT, LINUX_BINDING_ALT, "back"},
    {LINUX_KEY_RIGHT, LINUX_BINDING_ALT, "forward"},
    {'p', LINUX_BINDING_CONTROL | LINUX_BINDING_SHIFT, "palette.open"},
    {'f', LINUX_BINDING_CONTROL, "find"},
    // #106: panels. Ctrl+Alt+arrows move the keyboard between panels (as the RAD Debugger binds
    // them); with Shift they move the focused panel to that side of the window.
    {LINUX_KEY_LEFT, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.focus.left"},
    {LINUX_KEY_RIGHT, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.focus.right"},
    {LINUX_KEY_UP, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.focus.up"},
    {LINUX_KEY_DOWN, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.focus.down"},
    {LINUX_KEY_LEFT, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT | LINUX_BINDING_SHIFT, "panel.move.left"},
    {LINUX_KEY_RIGHT, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT | LINUX_BINDING_SHIFT, "panel.move.right"},
    {LINUX_KEY_UP, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT | LINUX_BINDING_SHIFT, "panel.move.up"},
    {LINUX_KEY_DOWN, LINUX_BINDING_CONTROL | LINUX_BINDING_ALT | LINUX_BINDING_SHIFT, "panel.move.down"},
    {'\\', LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.split.right"},
    {'-', LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.split.down"},
    {'w', LINUX_BINDING_CONTROL | LINUX_BINDING_ALT, "panel.close"},
};

// The chrome's clickable regions (chrome.h CHROME_HIT_*, #105) that run a command. Its argument
// is the region's value (a tab id) when the command takes a tab.
typedef struct LinuxButtonBinding {
    int hit;
    const char *command;
} LinuxButtonBinding;

static const LinuxButtonBinding linux_button_bindings[] = {
    {CHROME_HIT_TAB, "tab.switch"},
    {CHROME_HIT_TAB_CLOSE, "tab.close"},
    {CHROME_HIT_NEW_TAB, "tab.new"},
    {CHROME_HIT_BACK, "back"},
    {CHROME_HIT_FORWARD, "forward"},
    {CHROME_HIT_RELOAD, "reload"},
    {CHROME_HIT_STOP, "stop"},
    {CHROME_HIT_CONSOLE_TOGGLE, "console.toggle"},
};

// The names the skin posts outside the tables: Enter in the URL field with an address, and a
// URL given on the command line (a new tab at it). Here so the test checks them too.
#define LINUX_COMMAND_NAVIGATE "navigate"
#define LINUX_COMMAND_OPEN "tab.new"

// The rows the core hands back for this skin to carry out (Platform.command).
#define LINUX_SKIN_URL_FOCUS "url.focus"
#define LINUX_SKIN_PALETTE_OPEN "palette.open"
#define LINUX_SKIN_CONSOLE_TOGGLE "console.toggle"
#define LINUX_SKIN_LOG_EXPORT "log.export"
#define LINUX_SKIN_CLIPBOARD_WRITE "clipboard.write"  // #133: page text for the system clipboard
static const char *const linux_skin_commands[] = {LINUX_SKIN_URL_FOCUS, LINUX_SKIN_PALETTE_OPEN, LINUX_SKIN_CONSOLE_TOGGLE, LINUX_SKIN_LOG_EXPORT, LINUX_SKIN_CLIPBOARD_WRITE};

#endif
