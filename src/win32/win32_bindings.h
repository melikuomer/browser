// The Windows skin's keys and buttons, as data: each names a command of the core's table
// (browser.h BrowserCommand) and nothing else. The skin looks a key or a click up here and
// posts the name; the host test compiles this header too and checks that every name is a row
// of the table, so a renamed command fails a test instead of a key going dead. That is why
// this file includes no windows.h: virtual-key codes are written as numbers.
#ifndef BROWSER_WIN32_BINDINGS_H
#define BROWSER_WIN32_BINDINGS_H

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
    BINDING_KEY_RIGHT = 0x27,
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
};

// The chrome's clickable regions. A region with a command posts it; its argument is the
// region's value (a tab id) when the command takes a tab.
enum {
    HIT_NONE = 0,
    HIT_TAB,
    HIT_TAB_CLOSE,
    HIT_NEW_TAB,
    HIT_BACK,
    HIT_FORWARD,
    HIT_RELOAD,
    HIT_STOP,
    HIT_URL,
    HIT_CONSOLE_TOGGLE,
    HIT_CONSOLE_INPUT,
    HIT_OPTION,
    HIT_SELECT_BACKDROP,
    HIT_PALETTE_ENTRY,
};

typedef struct ButtonBinding {
    int hit;
    const char *command;
} ButtonBinding;

static const ButtonBinding button_bindings[] = {
    {HIT_TAB, "tab.switch"},
    {HIT_TAB_CLOSE, "tab.close"},
    {HIT_NEW_TAB, "tab.new"},
    {HIT_BACK, "back"},
    {HIT_FORWARD, "forward"},
    {HIT_RELOAD, "reload"},
    {HIT_STOP, "stop"},
    {HIT_CONSOLE_TOGGLE, "console.toggle"},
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
