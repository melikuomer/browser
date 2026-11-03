// The config tree: see config.h for the grammar and the rules, NOTES.md "#86" for the reasons.
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cookie.h"
#include "url.h"

#define ALL_SCOPES (CONFIG_SCOPE_GLOBAL | CONFIG_SCOPE_SITE | CONFIG_SCOPE_TAB)

const ConfigKey config_keys[CONFIG_KEY_COUNT] = {
    [CONFIG_SEARCH_ENGINE] = {"search.engine", CONFIG_CHOICE, "google", "google duckduckgo custom", CONFIG_SCOPE_GLOBAL,
                              "Where words typed in the address bar are searched"},
    // A secret (the owner's Kagi token rides in it): never in the error log or an about: page.
    [CONFIG_SEARCH_TEMPLATE] = {"search.template", CONFIG_TEXT, "", NULL, CONFIG_SCOPE_GLOBAL,
                                "The custom engine: an http(s) URL with %s where the words go"},
    [CONFIG_JAVASCRIPT] = {"javascript", CONFIG_SWITCH, "on", NULL, ALL_SCOPES, "Run the page's scripts (off: no JavaScript engine at all)"},
    [CONFIG_IMAGES] = {"images", CONFIG_SWITCH, "on", NULL, ALL_SCOPES, "Load images (off: none is requested)"},
    [CONFIG_WORKERS] = {"workers", CONFIG_SWITCH, "on", NULL, ALL_SCOPES, "Let the page start Web Workers"},
    [CONFIG_SCRIPT_CACHE] = {"script.cache", CONFIG_SWITCH, "on", NULL, ALL_SCOPES, "Keep the page's compiled scripts for the next visit"},
    // honest by default: on the 15 saved sites and 13 live pages measured (NOTES.md "#86") no
    // page broke with ours that worked with Chrome's.
    [CONFIG_UA] = {"ua", CONFIG_CHOICE, "honest", "honest chrome", ALL_SCOPES,
                   "The User-Agent the site is told: ours (honest) or Chrome's"},
    // #127: on by default, as Chrome does: a page of muted autoplay videos (deepmind.google's genie-4 blog, 14 of
    // them at ~76 MB each) otherwise decodes every one of them, on screen or not. The page sees pause and play.
    [CONFIG_VIDEO_OFFSCREEN_PAUSE] = {"video.offscreen.pause", CONFIG_SWITCH, "on", NULL, ALL_SCOPES,
                                      "Pause muted autoplay videos while off screen and free their decoders (they resume in view)"},
    // #104: a node of the panel layout. Set by panel.add / panel.close or by hand; one line per node.
    // #112: response bodies kept for the network view (64 KB each, 4 MB a tab) even while no view is open.
    [CONFIG_NETWORK_BODIES] = {"network.bodies", CONFIG_SWITCH, "off", NULL, CONFIG_SCOPE_GLOBAL | CONFIG_SCOPE_TAB,
                               "Keep response bodies for the network view while it is closed (64 KB each, 4 MB a tab)"},
    [CONFIG_LAYOUT] = {"layout", CONFIG_TEXT, "", NULL, CONFIG_SCOPE_PANEL,
                       "A panel's place: parent, split-x/split-y/page/view/tabs/toolbar/console/stack, size, and a view's source and tab"},
    // #107: native until the owner has tried the core-drawn bar on the phone. Desktop skins always draw the core's
    // chrome and ignore it.
    [CONFIG_ANDROID_CHROME] = {"android.chrome", CONFIG_CHOICE, "native", "native core", CONFIG_SCOPE_GLOBAL,
                               "Android: the bottom bar as the platform's views (native) or drawn by the core as panels (core)"},
};

int config_key_find(const char *name, size_t length)
{
    for (int key = 0; key < CONFIG_KEY_COUNT; key++) {
        if (strlen(config_keys[key].name) == length && memcmp(config_keys[key].name, name, length) == 0)
            return key;
    }
    return -1;
}

// ---- one line ----------------------------------------------------------------------------------------

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\r';
}

// The next space-separated word of line from *at.
static size_t next_word(const char *line, size_t length, size_t *at, const char **word)
{
    while (*at < length && is_space(line[*at]))
        (*at)++;
    *word = line + *at;
    size_t start = *at;
    while (*at < length && !is_space(line[*at]))
        (*at)++;
    return *at - start;
}

static char *copy_text(Arena *arena, const char *text, size_t length)
{
    char *copy = arena_push(arena, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
    }
    return copy;
}

// Hosts as the address bar shows them: lowercase letters, digits, '-', '.', and an IPv6
// literal's brackets and colons. Uppercase is refused rather than folded: the file is what
// grep sees, so it says exactly what is matched.
static int is_host(const char *host, size_t length)
{
    if (length == 0 || length > 253)
        return 0;
    for (size_t at = 0; at < length; at++) {
        char character = host[at];
        int fits = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '-' || character == '.' ||
                   character == ':' || character == '[' || character == ']';
        if (!fits)
            return 0;
    }
    return 1;
}

static int is_choice(const char *choices, const char *word, size_t length)
{
    const char *at = choices;
    while (*at) {
        size_t span = strcspn(at, " ");
        if (span == length && memcmp(at, word, length) == 0)
            return 1;
        at += span;
        while (*at == ' ')
            at++;
    }
    return 0;
}

int config_parse_line(Arena *arena, const char *line, size_t length, ConfigEntry *entry, char *error, size_t error_capacity)
{
    memset(entry, 0, sizeof *entry);
    size_t at = 0;
    const char *word = NULL;
    size_t word_length = next_word(line, length, &at, &word);
    if (word_length == 6 && memcmp(word, "global", 6) == 0) {
        entry->scope = CONFIG_SCOPE_GLOBAL;
    } else if (word_length == 4 && memcmp(word, "site", 4) == 0) {
        entry->scope = CONFIG_SCOPE_SITE;
    } else if (word_length == 3 && memcmp(word, "tab", 3) == 0) {
        entry->scope = CONFIG_SCOPE_TAB;
    } else if (word_length == 5 && memcmp(word, "panel", 5) == 0) {
        entry->scope = CONFIG_SCOPE_PANEL;
    } else {
        snprintf(error, error_capacity, "'%.*s' is not a scope (global, site, tab or panel)", (int)(word_length > 40 ? 40 : word_length), word);
        return -1;
    }
    if (entry->scope == CONFIG_SCOPE_SITE) {
        word_length = next_word(line, length, &at, &word);
        if (!is_host(word, word_length)) {
            snprintf(error, error_capacity, "'%.*s' is not a host (lowercase, as the address bar shows it)", (int)(word_length > 60 ? 60 : word_length),
                     word);
            return -1;
        }
        entry->target = copy_text(arena, word, word_length);
        if (!entry->target) {
            snprintf(error, error_capacity, "out of memory");
            return -1;
        }
    } else if (entry->scope == CONFIG_SCOPE_TAB || entry->scope == CONFIG_SCOPE_PANEL) {
        word_length = next_word(line, length, &at, &word);
        char *end = NULL;
        unsigned long id = word_length > 0 && word_length < 11 ? strtoul(word, &end, 10) : 0;
        if (id == 0 || id > UINT32_MAX || end != word + word_length) {
            snprintf(error, error_capacity, "'%.*s' is not a %s id", (int)(word_length > 20 ? 20 : word_length), word,
                     entry->scope == CONFIG_SCOPE_TAB ? "tab" : "panel");
            return -1;
        }
        entry->tab = (uint32_t)id;
    }
    word_length = next_word(line, length, &at, &word);
    int key = config_key_find(word, word_length);
    if (key < 0) {
        snprintf(error, error_capacity, "unknown key '%.*s'", (int)(word_length > 40 ? 40 : word_length), word);
        return -1;
    }
    const ConfigKey *row = &config_keys[key];
    if (!(row->scopes & entry->scope)) {
        snprintf(error, error_capacity, "%s cannot be set per %s", row->name,
                 entry->scope == CONFIG_SCOPE_SITE     ? "site"
                 : entry->scope == CONFIG_SCOPE_TAB    ? "tab"
                 : entry->scope == CONFIG_SCOPE_PANEL  ? "panel"
                                                       : "global");
        return -1;
    }
    entry->key = (uint8_t)key;
    while (at < length && is_space(line[at]))
        at++;
    size_t end = length;
    while (end > at && is_space(line[end - 1]))
        end--;
    const char *value = line + at;
    size_t value_length = end - at;
    if (row->type == CONFIG_SWITCH && !(value_length == 2 && memcmp(value, "on", 2) == 0) && !(value_length == 3 && memcmp(value, "off", 3) == 0)) {
        snprintf(error, error_capacity, "%s is on or off, not '%.*s'", row->name, (int)(value_length > 40 ? 40 : value_length), value);
        return -1;
    }
    if (row->type == CONFIG_CHOICE && !is_choice(row->choices, value, value_length)) {
        snprintf(error, error_capacity, "%s is one of: %s; not '%.*s'", row->name, row->choices, (int)(value_length > 40 ? 40 : value_length), value);
        return -1;
    }
    entry->value = copy_text(arena, value, value_length);
    if (!entry->value) {
        snprintf(error, error_capacity, "out of memory");
        return -1;
    }
    // Per-key checks of free text. The template's text is never echoed: it may hold a token.
    if (key == CONFIG_SEARCH_TEMPLATE && value_length > 0 && !url_is_search_template(entry->value)) {
        snprintf(error, error_capacity, "search.template wants an http(s) URL with %%s where the words go");
        return -1;
    }
    if (key == CONFIG_LAYOUT) {
        ConfigPanelLine panel;
        return config_panel_parse(entry->value, value_length, &panel, error, error_capacity);
    }
    return 0;
}

int config_panel_parse(const char *value, size_t length, ConfigPanelLine *line, char *error, size_t error_capacity)
{
    memset(line, 0, sizeof *line);
    size_t at = 0;
    const char *word = NULL;
    size_t word_length = next_word(value, length, &at, &word);
    char *end = NULL;
    unsigned long parent = word_length > 0 && word_length < 11 ? strtoul(word, &end, 10) : 0;
    if (word_length == 0 || word_length >= 11 || parent > UINT32_MAX || end != word + word_length) {
        snprintf(error, error_capacity, "layout wants '<parent> <kind> <size> [<source> [active|<tab>]]'; '%.*s' is not a parent id",
                 (int)(word_length > 20 ? 20 : word_length), word);
        return -1;
    }
    line->parent = (uint32_t)parent;
    word_length = next_word(value, length, &at, &word);
    if (word_length == 7 && memcmp(word, "split-x", 7) == 0)
        line->kind = CONFIG_PANEL_SPLIT_X;
    else if (word_length == 7 && memcmp(word, "split-y", 7) == 0)
        line->kind = CONFIG_PANEL_SPLIT_Y;
    else if (word_length == 4 && memcmp(word, "page", 4) == 0)
        line->kind = CONFIG_PANEL_PAGE;
    else if (word_length == 4 && memcmp(word, "view", 4) == 0)
        line->kind = CONFIG_PANEL_VIEW;
    else if (word_length == 4 && memcmp(word, "tabs", 4) == 0)
        line->kind = CONFIG_PANEL_TABS;
    else if (word_length == 7 && memcmp(word, "toolbar", 7) == 0)
        line->kind = CONFIG_PANEL_TOOLBAR;
    else if (word_length == 7 && memcmp(word, "console", 7) == 0)
        line->kind = CONFIG_PANEL_CONSOLE;
    else if (word_length == 5 && memcmp(word, "stack", 5) == 0)
        line->kind = CONFIG_PANEL_STACK;
    else {
        snprintf(error, error_capacity, "layout: '%.*s' is not split-x, split-y, page, view, tabs, toolbar, console or stack",
                 (int)(word_length > 20 ? 20 : word_length), word);
        return -1;
    }
    word_length = next_word(value, length, &at, &word);
    char number[24];
    if (word_length == 0 || word_length >= sizeof number) {
        snprintf(error, error_capacity, "layout: a size (a share 0 to 1, '40px' or '0.4,140px') must follow the kind");
        return -1;
    }
    memcpy(number, word, word_length);
    number[word_length] = 0;
    // "<share>", "<n>px" or "<share>,<n>px": one strtof per number, and the whole word must be
    // used, so "0.5x" or "40 px" is refused here rather than read as something else.
    char *number_end = NULL;
    float first = strtof(number, &number_end);
    int sized = 0;
    if (number_end == number + word_length && first > 0.0f && first <= 1.0f) {
        line->fraction = first;
        sized = 1;
    } else if (number_end != number && strcmp(number_end, "px") == 0 && first > 0.0f && first <= 100000.0f) {
        line->pixels = first;
        sized = 1;
    } else if (number_end != number && *number_end == ',' && first > 0.0f && first <= 1.0f) {
        char *floor_start = number_end + 1;
        char *floor_end = NULL;
        float floor = strtof(floor_start, &floor_end);
        if (floor_end != floor_start && strcmp(floor_end, "px") == 0 && floor > 0.0f && floor <= 100000.0f) {
            line->fraction = first;
            line->pixels = floor;
            sized = 1;
        }
    }
    if (!sized) {
        snprintf(error, error_capacity, "layout: '%s' is not a size (a share above 0 and at most 1, '40px' or '0.4,140px')", number);
        return -1;
    }
    word_length = next_word(value, length, &at, &word);
    if (line->kind == CONFIG_PANEL_STACK && word_length) {
        // The shown child's id. Whether it is a child is the tree's business (the first one is
        // shown otherwise), as with every other id here.
        end = NULL;
        unsigned long shown = word_length < 11 ? strtoul(word, &end, 10) : 0;
        if (shown == 0 || shown > UINT32_MAX || end != word + word_length || next_word(value, length, &at, &word)) {
            snprintf(error, error_capacity, "layout: a stack names only the panel id it shows");
            return -1;
        }
        line->tab = (uint32_t)shown;
        return 0;
    }
    if (line->kind != CONFIG_PANEL_VIEW) {
        if (word_length) {
            snprintf(error, error_capacity, "layout: only a view names a source");
            return -1;
        }
        return 0;
    }
    if (word_length == 0) {
        snprintf(error, error_capacity, "layout: a view names its source (browser.tabs, tab.media...)");
        return -1;
    }
    for (size_t index = 0; index < word_length; index++) {
        char character = word[index];
        int allowed = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' || character == '-';
        if (!allowed) {
            snprintf(error, error_capacity, "layout: '%.*s' is not a source name", (int)(word_length > 40 ? 40 : word_length), word);
            return -1;
        }
    }
    line->source = word;
    line->source_length = word_length;
    word_length = next_word(value, length, &at, &word);
    if (word_length == 0 || (word_length == 6 && memcmp(word, "active", 6) == 0))
        return 0;
    end = NULL;
    unsigned long tab = word_length < 11 ? strtoul(word, &end, 10) : 0;
    if (tab == 0 || tab > UINT32_MAX || end != word + word_length) {
        snprintf(error, error_capacity, "layout: '%.*s' is not 'active' or a tab id", (int)(word_length > 20 ? 20 : word_length), word);
        return -1;
    }
    line->tab = (uint32_t)tab;
    if (next_word(value, length, &at, &word)) {
        snprintf(error, error_capacity, "layout: nothing follows the tab");
        return -1;
    }
    return 0;
}

// ---- trees ------------------------------------------------------------------------------------------

static ConfigTree *tree_create(uint32_t generation)
{
    Arena *arena = arena_create(16 * 1024);
    if (!arena)
        return NULL;
    ConfigTree *tree = arena_push(arena, sizeof *tree);
    if (!tree) {
        arena_destroy(arena);
        return NULL;
    }
    memset(tree, 0, sizeof *tree);
    tree->arena = arena;
    tree->generation = generation;
    tree->holders = 1;
    return tree;
}

static ConfigEntry *tree_append(ConfigTree *tree)
{
    if (tree->count == tree->capacity) {
        uint32_t capacity = tree->capacity ? tree->capacity * 2 : 32;
        ConfigEntry *grown = arena_resize(tree->arena, tree->entries, capacity * sizeof *grown);
        if (!grown)
            return NULL;
        tree->entries = grown;
        tree->capacity = capacity;
    }
    ConfigEntry *entry = &tree->entries[tree->count++];
    memset(entry, 0, sizeof *entry);
    return entry;
}

static int same_slot(const ConfigEntry *left, const ConfigEntry *right)
{
    if (left->key == CONFIG_COMMENT || right->key == CONFIG_COMMENT)
        return 0;
    if (left->key != right->key || left->scope != right->scope || left->tab != right->tab)
        return 0;
    if (left->scope != CONFIG_SCOPE_SITE)
        return 1;
    return strcmp(left->target, right->target) == 0;
}

// Entry copied into tree, its strings with it.
static int tree_add_copy(ConfigTree *tree, const ConfigEntry *source)
{
    ConfigEntry *entry = tree_append(tree);
    if (!entry)
        return -1;
    *entry = *source;
    entry->target = source->target ? copy_text(tree->arena, source->target, strlen(source->target)) : NULL;
    entry->value = copy_text(tree->arena, source->value, strlen(source->value));
    return (source->target && !entry->target) || !entry->value ? -1 : 0;
}

// One text's lines into tree. A slot set twice in the same text is an error (which line
// meant it?); the user's text replaces a shipped entry in place.
static int parse_text(ConfigTree *tree, const char *text, size_t length, int shipped, const char *which, char *error, size_t error_capacity)
{
    size_t at = 0;
    uint32_t line_number = 0;
    int seen_version = 0;
    uint32_t first_of_text = tree->count;
    while (at < length) {
        size_t end = at;
        while (end < length && text[end] != '\n')
            end++;
        line_number++;
        const char *line = text + at;
        size_t line_length = end - at;
        at = end + 1;
        size_t start = 0;
        while (start < line_length && is_space(line[start]))
            start++;
        if (start == line_length || line[start] == '#') {
            // Comments and blank lines are the user's; the shipped text's explain the shipped
            // entries and stay in the source.
            if (!shipped) {
                ConfigEntry comment = {CONFIG_COMMENT, 0, 0, 0, NULL, NULL};
                ConfigEntry *added = tree_append(tree);
                if (!added)
                    goto out_of_memory;
                *added = comment;
                added->value = copy_text(tree->arena, line, line_length);
                if (!added->value)
                    goto out_of_memory;
            }
            continue;
        }
        if (!seen_version) {
            const char *word = NULL;
            size_t cursor = start;
            size_t word_length = next_word(line, line_length, &cursor, &word);
            const char *number = NULL;
            size_t number_length = next_word(line, line_length, &cursor, &number);
            char *number_end = NULL;
            unsigned long version = number_length ? strtoul(number, &number_end, 10) : 0;
            if (word_length != 6 || memcmp(word, "config", 6) != 0 || number_end != number + number_length || version == 0) {
                snprintf(error, error_capacity, "%s line %u: the first line must be 'config %d'", which, line_number, CONFIG_VERSION);
                return -1;
            }
            if (version > CONFIG_VERSION) {
                snprintf(error, error_capacity, "%s line %u: config %lu is newer than this browser reads (%d)", which, line_number, version,
                         CONFIG_VERSION);
                return -1;
            }
            seen_version = 1;
            continue;
        }
        ConfigEntry entry;
        char why[200];
        if (config_parse_line(tree->arena, line + start, line_length - start, &entry, why, sizeof why) != 0) {
            snprintf(error, error_capacity, "%s line %u: %s", which, line_number, why);
            return -1;
        }
        entry.shipped = (uint8_t)shipped;
        // Set twice in one text: which line was meant? The user's entry for a slot the shipped
        // text also sets sits beside it and resolves first (config_value), so removing it later
        // uncovers the shipped one again.
        for (uint32_t index = first_of_text; index < tree->count; index++) {
            if (same_slot(&tree->entries[index], &entry)) {
                snprintf(error, error_capacity, "%s line %u: %s is set twice", which, line_number, config_keys[entry.key].name);
                return -1;
            }
        }
        ConfigEntry *added = tree_append(tree);
        if (!added)
            goto out_of_memory;
        *added = entry;
    }
    if (!seen_version && length > 0) {
        snprintf(error, error_capacity, "%s: no 'config %d' line", which, CONFIG_VERSION);
        return -1;
    }
    return 0;
out_of_memory:
    snprintf(error, error_capacity, "%s: out of memory", which);
    return -1;
}

ConfigTree *config_tree_parse(const char *shipped, size_t shipped_length, const char *user, size_t user_length, uint32_t generation, char *error,
                              size_t error_capacity)
{
    if (error_capacity)
        error[0] = 0;
    ConfigTree *tree = tree_create(generation);
    if (!tree) {
        snprintf(error, error_capacity, "out of memory");
        return NULL;
    }
    if ((shipped && parse_text(tree, shipped, shipped_length, 1, "shipped defaults", error, error_capacity) != 0) ||
        (user && parse_text(tree, user, user_length, 0, CONFIG_FILE_NAME, error, error_capacity) != 0)) {
        arena_destroy(tree->arena);
        return NULL;
    }
    return tree;
}

ConfigTree *config_tree_edit(const ConfigTree *base, const ConfigEntry *change, int remove, uint32_t generation)
{
    ConfigTree *tree = tree_create(generation);
    if (!tree)
        return NULL;
    int placed = 0;
    for (uint32_t index = 0; index < base->count; index++) {
        const ConfigEntry *entry = &base->entries[index];
        if (!entry->shipped && same_slot(entry, change)) {
            placed = 1;
            if (remove)
                continue;
            ConfigEntry replaced = *change;
            replaced.shipped = 0;
            if (tree_add_copy(tree, &replaced) != 0)
                goto failed;
            continue;
        }
        if (tree_add_copy(tree, entry) != 0)
            goto failed;
    }
    if (!placed && !remove) {
        ConfigEntry added = *change;
        added.shipped = 0;
        if (tree_add_copy(tree, &added) != 0)
            goto failed;
    }
    return tree;
failed:
    arena_destroy(tree->arena);
    return NULL;
}

ConfigTree *config_tree_without_tab(const ConfigTree *base, uint32_t tab, uint32_t generation)
{
    ConfigTree *tree = tree_create(generation);
    if (!tree)
        return NULL;
    for (uint32_t index = 0; index < base->count; index++) {
        const ConfigEntry *entry = &base->entries[index];
        if (entry->key != CONFIG_COMMENT && entry->scope == CONFIG_SCOPE_TAB && entry->tab == tab)
            continue;
        if (tree_add_copy(tree, entry) != 0) {
            arena_destroy(tree->arena);
            return NULL;
        }
    }
    return tree;
}

void config_tree_hold(ConfigTree *tree)
{
    tree->holders++;
}

void config_tree_release(ConfigTree *tree)
{
    if (!tree)
        return;
    tree->holders--;
    if (tree->holders == 0)
        arena_destroy(tree->arena);
}

// ---- resolution -----------------------------------------------------------------------------------------

static const ConfigEntry *find_entry(const ConfigTree *tree, ConfigKeyId key, uint8_t scope, uint32_t tab, const char *host, size_t host_length,
                                     int shipped)
{
    for (uint32_t index = 0; index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (entry->key != key || entry->scope != scope || entry->shipped != shipped)
            continue;
        if (scope == CONFIG_SCOPE_TAB && entry->tab != tab)
            continue;
        if (scope == CONFIG_SCOPE_SITE && (strlen(entry->target) != host_length || memcmp(entry->target, host, host_length) != 0))
            continue;
        return entry;
    }
    return NULL;
}

const ConfigEntry *config_resolve(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host)
{
    if (key >= CONFIG_KEY_COUNT)
        return NULL;
    const ConfigEntry *entry = NULL;
    if (tree && tab && (config_keys[key].scopes & CONFIG_SCOPE_TAB))
        entry = find_entry(tree, key, CONFIG_SCOPE_TAB, tab, NULL, 0, 0);
    if (tree && !entry && host && host[0] && (config_keys[key].scopes & CONFIG_SCOPE_SITE)) {
        size_t host_length = strlen(host);
        size_t domain_length = 0;
        const char *domain = cookie_registrable_domain(host, host_length, &domain_length);
        // The user's word before the shipped guess; within each, the exact host before the
        // registrable domain.
        for (int shipped = 0; shipped <= 1 && !entry; shipped++) {
            entry = find_entry(tree, key, CONFIG_SCOPE_SITE, 0, host, host_length, shipped);
            if (!entry && domain && domain_length != host_length)
                entry = find_entry(tree, key, CONFIG_SCOPE_SITE, 0, domain, domain_length, shipped);
        }
    }
    for (int shipped = 0; tree && shipped <= 1 && !entry; shipped++)
        entry = find_entry(tree, key, CONFIG_SCOPE_GLOBAL, 0, NULL, 0, shipped);
    return entry;
}

const char *config_value(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host)
{
    if (key >= CONFIG_KEY_COUNT)
        return "";
    const ConfigEntry *entry = config_resolve(tree, key, tab, host);
    return entry ? entry->value : config_keys[key].default_value;
}

int config_switch(const ConfigTree *tree, ConfigKeyId key, uint32_t tab, const char *host)
{
    return strcmp(config_value(tree, key, tab, host), "on") == 0;
}

// ---- the user's file ----------------------------------------------------------------------------------

char *config_tree_text(const ConfigTree *tree, size_t *length)
{
    size_t capacity = 64;
    for (uint32_t index = 0; index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        capacity += strlen(entry->value) + (entry->target ? strlen(entry->target) : 0) + 64;
    }
    char *text = malloc(capacity);
    if (!text)
        return NULL;
    size_t used = (size_t)snprintf(text, capacity, "config %d\n", CONFIG_VERSION);
    for (uint32_t index = 0; index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (entry->shipped || (entry->key != CONFIG_COMMENT && entry->scope == CONFIG_SCOPE_TAB))
            continue;
        if (entry->key == CONFIG_COMMENT)
            used += (size_t)snprintf(text + used, capacity - used, "%s\n", entry->value);
        else if (entry->scope == CONFIG_SCOPE_SITE)
            used += (size_t)snprintf(text + used, capacity - used, "site %s %s %s\n", entry->target, config_keys[entry->key].name, entry->value);
        else if (entry->scope == CONFIG_SCOPE_PANEL)
            used += (size_t)snprintf(text + used, capacity - used, "panel %u %s %s\n", entry->tab, config_keys[entry->key].name, entry->value);
        else
            used += (size_t)snprintf(text + used, capacity - used, "global %s %s\n", config_keys[entry->key].name, entry->value);
    }
    *length = used;
    return text;
}
