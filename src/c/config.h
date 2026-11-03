// The config tree (#86): every setting, global, per site or per tab, in one place with one
// grammar. NOTES.md "#86" has the design and the reasons; in short:
//
// Text, one entry per line, so grep finds every place a key is set:
//     config 1
//     # whole-line comments; blank lines kept
//     global search.engine duckduckgo
//     site example.com javascript off
//     tab 3 images off
// A line is <scope> [<target>] <key> <value>; the value is the rest of the line, trimmed.
// Every key is a row of config_keys (name, type, default, scopes, description); an unknown key,
// a key in a scope it does not take or a bad value fails the whole parse with the line number.
//
// Resolution: tab > site > global > the key's default. Site entries match the exact host, then
// its registrable domain (the more specific wins); the user's entries come before the shipped
// defaults' at the same scope (config_shipped.c: the layer under the user's file).
//
// Lifetimes: a tree is one generation: one arena with its entries and strings, and a count of
// who holds it. Edits never change a tree: they build the next generation. A reader that must
// see one consistent set of answers (a page load, from navigation to show) holds the tree it
// started with until it is done. Core thread only.
#ifndef BROWSER_CONFIG_H
#define BROWSER_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

#define CONFIG_VERSION 1
#define CONFIG_FILE_NAME "config.txt"
#define CONFIG_BAD_FILE_NAME "config.bad"

enum {
    CONFIG_SCOPE_GLOBAL = 1,
    CONFIG_SCOPE_SITE = 2,
    CONFIG_SCOPE_TAB = 4,
    // #104: one node of the panel layout per line ("panel <id> layout ..."); the id is in
    // ConfigEntry.tab. Written to the file like global and site entries.
    CONFIG_SCOPE_PANEL = 8,
};

typedef enum ConfigType {
    CONFIG_SWITCH,  // on | off
    CONFIG_CHOICE,  // one word of ConfigKey.choices
    CONFIG_TEXT,    // the rest of the line (validated per key)
} ConfigType;

typedef enum ConfigKeyId {
    CONFIG_SEARCH_ENGINE,
    CONFIG_SEARCH_TEMPLATE,
    CONFIG_JAVASCRIPT,
    CONFIG_IMAGES,
    CONFIG_WORKERS,
    CONFIG_SCRIPT_CACHE,
    CONFIG_UA,
    CONFIG_VIDEO_OFFSCREEN_PAUSE,
    CONFIG_LAYOUT,
    CONFIG_ANDROID_CHROME,
    CONFIG_NETWORK_BODIES,
    CONFIG_KEY_COUNT,
    // Not a key: a comment or blank line of the user's file, kept so a rewrite keeps it.
    CONFIG_COMMENT = 255,
} ConfigKeyId;

typedef struct ConfigKey {
    const char *name;
    ConfigType type;
    const char *default_value;
    const char *choices;  // CONFIG_CHOICE: the words, space-separated
    uint32_t scopes;      // CONFIG_SCOPE_* it may be set in
    const char *description;
} ConfigKey;

extern const ConfigKey config_keys[CONFIG_KEY_COUNT];

typedef struct ConfigEntry {
    uint8_t key;      // ConfigKeyId, or CONFIG_COMMENT
    uint8_t scope;    // CONFIG_SCOPE_*
    uint8_t shipped;  // from the shipped defaults: never written to the user's file
    uint32_t tab;     // CONFIG_SCOPE_TAB: the tab's id; CONFIG_SCOPE_PANEL: the panel's id
    const char *target;  // CONFIG_SCOPE_SITE: the host, lowercase; else NULL
    const char *value;   // comments: the whole line
} ConfigEntry;

typedef struct ConfigTree {
    Arena *arena;
    uint32_t generation;
    uint32_t holders;  // the Browser (while current) and every reader that took it
    ConfigEntry *entries;
    uint32_t count;
    uint32_t capacity;
} ConfigTree;

// The shipped defaults (config_shipped.c): text in the same grammar, reasons as comments.
// config_shipped_phone (#107) is the same settings with the phone's layout lines: the toolbar at
// the bottom within thumb reach. BrowserConfig.phone_layout picks it.
extern const char config_shipped[];
extern const char config_shipped_phone[];

// A tree from the shipped text and the user's (either may be NULL). On a bad line: NULL, and
// error gets "<which> line N: why". holders starts at 1 (the caller's).
ConfigTree *config_tree_parse(const char *shipped, size_t shipped_length, const char *user, size_t user_length, uint32_t generation,
                              char *error, size_t error_capacity);

// The next generation: base's entries with entry set (replacing the user's entry for the same
// scope, target and key, else added at the end) or, with remove, that user entry dropped. entry's
// strings are copied. holders starts at 1.
ConfigTree *config_tree_edit(const ConfigTree *base, const ConfigEntry *entry, int remove, uint32_t generation);

// The next generation without any entry for tab (the tab closed). holders starts at 1.
ConfigTree *config_tree_without_tab(const ConfigTree *base, uint32_t tab, uint32_t generation);

void config_tree_hold(ConfigTree *tree);
// Drops one holder; the tree is freed with its last. tree may be NULL.
void config_tree_release(ConfigTree *tree);

// One line of the grammar ("site example.com javascript off") into entry, its strings in arena.
// 0, or -1 with error filled in (no line number).
int config_parse_line(Arena *arena, const char *line, size_t length, ConfigEntry *entry, char *error, size_t error_capacity);

// The key named name (length bytes), or -1.
int config_key_find(const char *name, size_t length);

// The entry key resolves to for a page of host (NULL: none) in tab (0: none), by the rule
// above; NULL when the key's default applies. about:config shows where a value came from with
// it, so the page and the loads cannot disagree.
const ConfigEntry *config_resolve(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host);
// What key resolves to for a page of host (NULL: none) in tab (0: none): never NULL.
const char *config_value(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host);
// CONFIG_SWITCH keys: 1 for on.
int config_switch(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host);

// A layout line's value (#104): "<parent> <kind> <size> [<source> [active|<tab id>]]", kind
// split-x, split-y, page or view (a view names a source), or since #105 one of the chrome's
// pieces: tabs, toolbar, console. Only the shape is checked here: which sources exist and
// whether the parents form a tree is the panel tree's business each refresh (panels.c), so a
// file naming a source a later build dropped still loads.
//
// The size is the node's extent along its parent's axis, one of three forms (#105):
//   0.3        a share: what the fixed siblings leave is divided in proportion to the shares
//   40px       fixed CSS px (the toolbar is 40 px tall at every window size)
//   0.4,140px  a share with a floor: never less than 140 px while there is room
// Why px at all: the tab strip and toolbar are fixed heights today, and a share of the window
// would make them grow with it. Why the floor: the console has always been 40 % of the window
// but at least 140 px, and the default layout has to reproduce today's chrome exactly.
//
// #106: `stack` holds views as stacked tabs, one shown at a time: "<parent> stack <size>
// [<shown child's id>]" (none: its first child). Its children's sizes are not used.
enum {
    CONFIG_PANEL_SPLIT_X = 1,
    CONFIG_PANEL_SPLIT_Y = 2,
    CONFIG_PANEL_PAGE = 3,
    CONFIG_PANEL_VIEW = 4,
    CONFIG_PANEL_TABS = 5,
    CONFIG_PANEL_TOOLBAR = 6,
    CONFIG_PANEL_CONSOLE = 7,
    CONFIG_PANEL_STACK = 8,
};
typedef struct ConfigPanelLine {
    uint32_t parent;     // 0: the root's place
    uint8_t kind;        // CONFIG_PANEL_*
    float fraction;      // the share, (0, 1]; 0 when the size is fixed px
    float pixels;        // fixed px (fraction 0), or the share's floor (0: none)
    const char *source;  // into the value; NULL unless a view
    size_t source_length;
    uint32_t tab;        // a view's tab (0: the active tab); a stack's shown child (0: its first)
} ConfigPanelLine;
// 0, or -1 with error filled in.
int config_panel_parse(const char *value, size_t length, ConfigPanelLine *line, char *error, size_t error_capacity);

// The user's file for tree: "config 1", then the user's entries and comments in order (shipped
// and tab entries are not the file's). malloc'd, NUL-terminated.
char *config_tree_text(const ConfigTree *tree, size_t *length);

#endif
