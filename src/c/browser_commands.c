// Every user action as a row of one table, and the URL bar's palette over it (#85). browser.h
// "commands" has the contract; NOTES.md "#85" the reasons.
//
// A row is data: its name is what skins bind keys and buttons to, its description is what the
// palette shows, its argument kind says what the palette does on Enter, and run is the action.
// Rows a skin must carry out (its URL field, its console panel, its log export with the
// platform's own details) run by handing the name back through Platform.command: the skin then
// has one way in for every action, and the core has the one list of them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser.h"
#include "browser_internal.h"
#include "cookie.h"
#include "error_log.h"
#include "layout.h"
#include "script_cache.h"
#include "url.h"

// ---- what the rows run ------------------------------------------------------------------------------

// A line in the active tab's console: what a command could not do, and why.
static void report(Browser *browser, const char *format, const char *name, const char *detail)
{
    BrowserTab *tab = browser_active(browser);
    if (!tab)
        return;
    char line[600];
    int written = snprintf(line, sizeof line, format, name, detail);
    if (written <= 0)
        return;
    size_t length = (size_t)written < sizeof line ? (size_t)written : sizeof line - 1;
    tab_console_append(tab, line, length);
}

static void ask_skin(Browser *browser, const char *name, const char *argument, size_t length)
{
    if (!browser->platform.command)
        return;
    browser->counters.platform_calls++;
    browser->platform.command(browser->platform.context, name, argument, length);
}

static void run_in_skin(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    ask_skin(browser, command->name, argument, length);
}

// An address, or words for the search engine: what the URL bar's Enter did before #85.
static void navigate_typed(Browser *browser, BrowserTab *tab, const char *text, size_t length)
{
    char *url = url_from_typed(browser->scratch, text, length, browser->search_engine, browser->search_template);
    if (url && tab)
        load_navigate(browser, tab, url, NAVIGATE_NEW, NULL, 0);
}

static void run_navigate(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    navigate_typed(browser, browser_active(browser), argument, length);
}

static void run_back(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    browser_go_back(browser);
}

static void run_forward(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    browser_go_forward(browser);
}

static void run_reload(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    BrowserTab *tab = browser_active(browser);
    if (tab && tab_current(tab))
        load_navigate(browser, tab, tab_current(tab)->url, NAVIGATE_REPLACE, NULL, 0);
}

// The document, its sheets, scripts and frames stop coming; what is shown stays. Images keep
// loading (they are the page's, not the navigation's). Stopped before the new document was
// shown, the tab's history goes back to the page still on screen (the entry a new navigation
// pushed is dropped), so the URL bar, the title and back all agree with what is seen.
static void run_stop(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    BrowserTab *tab = browser_active(browser);
    if (tab)
        load_stop(browser, tab);
}

// "" is the active tab; else a decimal id. NULL when it names no tab.
static BrowserTab *tab_argument(Browser *browser, const char *argument, size_t length)
{
    if (length == 0)
        return browser_active(browser);
    char *end = NULL;
    unsigned long id = strtoul(argument, &end, 10);
    if (end != argument + length || id == 0 || id > UINT32_MAX)
        return NULL;
    return browser_find_tab(browser, (uint32_t)id);
}

static void run_tab_new(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    browser_open_tab(browser);
    if (length > 0) {
        navigate_typed(browser, browser_active(browser), argument, length);
        return;
    }
    // An empty tab is there to type into.
    ask_skin(browser, "url.focus", "", 0);
}

static void run_tab_close(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    BrowserTab *tab = tab_argument(browser, argument, length);
    if (!tab) {
        report(browser, "[%s] no tab %s\n", command->name, argument);
        return;
    }
    browser_close_tab(browser, tab->id);
}

static void run_tab_switch(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    BrowserTab *tab = tab_argument(browser, argument, length);
    if (!tab) {
        report(browser, "[%s] no tab %s\n", command->name, argument);
        return;
    }
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        if (browser->tabs[index] == tab)
            browser_switch_to(browser, index);
    }
}

// tab.next and tab.previous: one step along the strip, wrapping at the ends.
static void run_tab_step(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)argument;
    (void)length;
    if (browser->tab_count < 2)
        return;
    uint32_t step = strcmp(command->name, "tab.next") == 0 ? 1 : browser->tab_count - 1;
    browser_switch_to(browser, (browser->active + step) % browser->tab_count);
}

static void run_tab_reopen(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    if (browser->closed_count == 0)
        return;
    browser->closed_count--;
    // Copied out first: the slot is free from here on.
    char *url = arena_push(browser->scratch, CLOSED_TAB_URL_BYTES);
    if (!url)
        return;
    memcpy(url, browser->closed_tabs[browser->closed_count], CLOSED_TAB_URL_BYTES);
    browser_open_tab(browser);
    BrowserTab *tab = browser_active(browser);
    if (tab)
        load_navigate(browser, tab, url, NAVIGATE_NEW, NULL, 0);
}

static int ascii_lower(int character)
{
    return character >= 'A' && character <= 'Z' ? character + ('a' - 'A') : character;
}

// Occurrences of needle in text, ASCII letters folded (other bytes compare as they are).
static uint32_t count_occurrences(const char *text, size_t length, const char *needle, size_t needle_length)
{
    uint32_t count = 0;
    for (size_t at = 0; at + needle_length <= length; at++) {
        size_t matched = 0;
        while (matched < needle_length && ascii_lower((unsigned char)text[at + matched]) == ascii_lower((unsigned char)needle[matched]))
            matched++;
        if (matched == needle_length) {
            count++;
            at += needle_length - 1;
        }
    }
    return count;
}

// Find in page: the same text again shows the next match (wrapping), new text the first.
// Matches are counted in the text that is drawn (a script's text is not), and the view goes
// to the top of the box holding the match's text, so two matches in one long paragraph
// scroll to the same place. No highlight yet: the status line says which
// match of how many is in view.
static void run_find(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    BrowserTab *tab = browser_active(browser);
    const Document *document = tab && tab->js ? js_tab_document(tab->js) : NULL;
    if (!document || length >= sizeof browser->find_text)
        return;
    int again = browser->find_tab == tab->id && strcmp(browser->find_text, argument) == 0;
    uint32_t wanted = again ? browser->find_match + 1 : 1;
    uint32_t count = document->node_count;
    float *boxes = arena_push(browser->scratch, (size_t)count * 4 * sizeof *boxes);
    uint8_t *found = arena_push(browser->scratch, count);
    if (!boxes || !found)
        return;
    layout_all_boxes(document, &browser->metrics, browser_layout_width(browser, tab), browser->scratch, boxes, found);
    uint32_t matches = 0;
    float first_y = -1;
    float wanted_y = -1;
    for (uint32_t node = 0; node < count; node++) {
        const Node *item = &document->nodes[node];
        if (item->kind != NODE_TEXT)
            continue;
        // Line items name the element their text run belongs to, so a drawn text node shows
        // up as its parent's box (a <script>'s or <title>'s parent box is never drawn).
        uint32_t drawn = found[node] ? node : (item->parent < count && found[item->parent] ? item->parent : NODE_NONE);
        if (drawn == NODE_NONE)
            continue;
        uint32_t here = count_occurrences(document->strings + item->data_offset, item->data_length, argument, length);
        if (here == 0)
            continue;
        if (matches == 0)
            first_y = boxes[drawn * 4 + 1];
        if (wanted > matches && wanted <= matches + here)
            wanted_y = boxes[drawn * 4 + 1];
        matches += here;
    }
    if (matches > 0 && wanted > matches) {
        wanted = 1;
        wanted_y = first_y;
    }
    char status[400];
    if (matches == 0)
        snprintf(status, sizeof status, "No matches for \xE2\x80\x9C%s\xE2\x80\x9D", argument);
    else
        snprintf(status, sizeof status, "Match %u of %u for \xE2\x80\x9C%s\xE2\x80\x9D", wanted, matches, argument);
    tab_set_text(tab, &tab->status, status, strlen(status));
    browser_mark_chrome(browser);
    memcpy(browser->find_text, argument, length + 1);
    browser->find_tab = tab->id;
    browser->find_match = matches > 0 ? wanted : 0;
    if (matches > 0) {
        // A quarter of the view above the match, so it is not glued to the top edge.
        float top = wanted_y - browser->view_height / 4;
        browser_present(browser, tab, (int32_t)(top > 0 ? top : 0));
    }
}

// The custom engine's URL may carry the owner's token (url.h SEARCH_CUSTOM): every address
// that starts like it, up to its '?', and runs to the next space becomes "[custom search]",
// as the Android export's ErrorReport.redact does. A new malloc'd copy (the caller frees it),
// or text itself when there is nothing to redact against.
static char *redact_custom_search(char *text, size_t *length, const char *search_template)
{
    if (!url_is_search_template(search_template))
        return text;
    size_t stem = (size_t)(strstr(search_template, "%s") - search_template);
    const char *query = memchr(search_template, '?', stem);
    if (query)
        stem = (size_t)(query - search_template) + 1;
    static const char replacement[] = "[custom search]";
    size_t replacement_length = sizeof replacement - 1;
    // Each match eats at least stem bytes and writes the replacement: room for every one.
    char *output = malloc(*length + (*length / (stem ? stem : 1) + 1) * replacement_length + 1);
    if (!output)
        return NULL;
    size_t read = 0;
    size_t written = 0;
    while (read < *length) {
        if (stem > 0 && *length - read >= stem && memcmp(text + read, search_template, stem) == 0) {
            size_t end = read + stem;
            while (end < *length && text[end] != ' ' && text[end] != '\n' && text[end] != '\t')
                end++;
            memcpy(output + written, replacement, replacement_length);
            written += replacement_length;
            read = end;
            continue;
        }
        output[written++] = text[read++];
    }
    output[written] = 0;
    *length = written;
    return output;
}

// The part of the error log every platform shares: the last navigations and the error ring,
// redacted. It goes to the skin as the row's argument; the skin saves or shares it with what
// only it knows added (Android: the device, the APK's hash, a crash file).
static void run_log_export(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)argument;
    (void)length;
    // console.error calls still waiting (#162) are formatted first, so the ring holds their text.
    browser_console_format_all(browser);
    size_t navigations_capacity = RECENT_NAVIGATIONS * 330;
    size_t log_capacity = (size_t)ERROR_LOG_SLOTS * ERROR_LOG_SLOT_BYTES;
    // The User-Agent in effect (#86's ua key, global), then each site or tab override with
    // the string it sends: browser->user_agent alone is Chrome's even when ua is honest.
    const ConfigTree *tree = browser->config;
    uint32_t overrides = 0;
    size_t longest = strlen(browser->user_agent) + strlen(browser->honest_user_agent);
    for (uint32_t index = 0; index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (entry->key == CONFIG_UA && (entry->scope == CONFIG_SCOPE_SITE || entry->scope == CONFIG_SCOPE_TAB))
            overrides++;
    }
    size_t capacity = 512 + longest + (size_t)overrides * (longest + 320) + navigations_capacity + log_capacity;
    char *report = malloc(capacity);
    if (!report)
        return;
    int global_honest = strcmp(config_value(tree, CONFIG_UA, 0, NULL), "honest") == 0;
    size_t used = (size_t)snprintf(report, capacity, "dev.meliksah.browser error log\nuser agent: %s\n",
                                   global_honest ? browser->honest_user_agent : browser->user_agent);
    for (uint32_t index = 0; index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (entry->key != CONFIG_UA || (entry->scope != CONFIG_SCOPE_SITE && entry->scope != CONFIG_SCOPE_TAB))
            continue;
        const char *sent = strcmp(entry->value, "honest") == 0 ? browser->honest_user_agent : browser->user_agent;
        if (entry->scope == CONFIG_SCOPE_SITE)
            used += (size_t)snprintf(report + used, capacity - used, "user agent override: site %.255s: %s (%s)\n", entry->target, entry->value, sent);
        else
            used += (size_t)snprintf(report + used, capacity - used, "user agent override: tab %u: %s (%s)\n", entry->tab, entry->value, sent);
    }
    used += (size_t)snprintf(report + used, capacity - used, "\nlast navigations (oldest first, up to %d):\n", RECENT_NAVIGATIONS);
    size_t navigations = browser_recent_navigations(browser, report + used, navigations_capacity);
    used += navigations;
    if (navigations == 0)
        used += (size_t)snprintf(report + used, capacity - used, "  (none)\n");
    else if (report[used - 1] != '\n')
        report[used++] = '\n';
    used += (size_t)snprintf(report + used, capacity - used,
                             "\nerrors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n");
    size_t needed = error_log_format(report + used, capacity - used);
    used += needed < capacity - used ? needed : capacity - used - 1;
    char *redacted = redact_custom_search(report, &used, browser->search_template);
    if (redacted)
        ask_skin(browser, command->name, redacted, used);
    if (redacted != report)
        free(redacted);
    free(report);
}

static void run_cookies_clear(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    CookieJar *jar = js_process_cookies(browser->js);
    if (jar)
        cookie_jar_clear(jar);
    browser_save_cookies(browser);
}

// The bytecode cache and the saved copies of pages. Not the platform's own HTTP cache: neither
// skin keeps one (Android's HttpURLConnection has none installed, WinHTTP caches nothing).
static void run_cache_clear(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)argument;
    (void)length;
    uint32_t scripts = script_cache_clear(js_process_script_cache(browser->js));
    uint32_t pages = 0;
    if (browser->store_ready) {
        if (browser->writer_started)
            file_writer_flush(&browser->writer);
        pages = page_store_clear(&browser->store);
    }
    char detail[96];
    snprintf(detail, sizeof detail, "%u saved pages and %u compiled scripts deleted", pages, scripts);
    report(browser, "[%s] %s\n", command->name, detail);
}

// search.engine: a name, or a template (which becomes the custom engine). Both are config
// entries (#86): this edits the tree like config.set would.
static void run_search_engine(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    const char *engine = NULL;
    if (length == 6 && count_occurrences(argument, length, "google", 6) == 1)
        engine = "google";
    else if (length == 10 && count_occurrences(argument, length, "duckduckgo", 10) == 1)
        engine = "duckduckgo";
    else if (length == 6 && count_occurrences(argument, length, "custom", 6) == 1 && url_is_search_template(browser->search_template))
        engine = "custom";
    if (!engine && length < sizeof browser->search_template && url_is_search_template(argument)) {
        ConfigEntry template_entry = {CONFIG_SEARCH_TEMPLATE, CONFIG_SCOPE_GLOBAL, 0, 0, NULL, argument};
        if (browser_config_edit(browser, &template_entry, 0) == 0)
            engine = "custom";
    }
    if (!engine) {
        report(browser, "[%s] wants google, duckduckgo, custom, or an http(s) URL with %%s where the words go; not %s\n", command->name, argument);
        return;
    }
    ConfigEntry entry = {CONFIG_SEARCH_ENGINE, CONFIG_SCOPE_GLOBAL, 0, 0, NULL, engine};
    browser_config_edit(browser, &entry, 0);
}

// config.set: one line of config.txt's grammar (config.h), the way to set any key in any
// scope by hand. The value "default" drops the user's entry for that slot instead.
static void run_config_set(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    char *line = arena_push(browser->scratch, length + 64);
    if (!line)
        return;
    memcpy(line, argument, length + 1);
    size_t line_length = length;
    int remove = 0;
    // "... default": parsed with the key's own default in its place, then removed.
    if (length > 8 && memcmp(argument + length - 8, " default", 8) == 0) {
        size_t cut = length - 8;
        size_t key_end = cut;
        while (key_end > 0 && argument[key_end - 1] == ' ')
            key_end--;
        size_t key_start = key_end;
        while (key_start > 0 && argument[key_start - 1] != ' ')
            key_start--;
        int key = config_key_find(argument + key_start, key_end - key_start);
        if (key >= 0) {
            line_length = (size_t)snprintf(line, length + 64, "%.*s %s", (int)key_end, argument, config_keys[key].default_value);
            remove = 1;
        }
    }
    ConfigEntry entry;
    char error[300];
    if (config_parse_line(browser->scratch, line, line_length, &entry, error, sizeof error) != 0) {
        report(browser, "[%s] %s\n", command->name, error);
        return;
    }
    if (entry.scope == CONFIG_SCOPE_TAB && !browser_find_tab(browser, entry.tab)) {
        report(browser, "[%s] no tab %s\n", command->name, argument);
        return;
    }
    browser_config_edit(browser, &entry, remove);
}

// The host of the active tab's page, NUL-terminated in the scratch arena, or NULL (no page, or
// not an http(s) one: about: pages have no site to set things for).
static char *active_host(Browser *browser)
{
    BrowserTab *tab = browser_active(browser);
    HistoryEntry *entry = tab ? tab_current(tab) : NULL;
    const char *url = entry && entry->url ? entry->url : "";
    UrlParts parts;
    if (!url_is_http(url, strlen(url)) || url_split(url, strlen(url), &parts) != 0 || parts.host_length == 0)
        return NULL;
    char *host = arena_push(browser->scratch, parts.host_length + 1);
    if (!host)
        return NULL;
    for (uint32_t at = 0; at < parts.host_length; at++) {
        char character = url[parts.host_start + at];
        host[at] = character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
    }
    host[parts.host_length] = 0;
    return host;
}

// Sets key for the active tab's site to value and loads the page again under it (a page made
// with or without a JavaScript engine cannot switch: it is a new load). The entry goes where it
// takes effect: the user's entry for this exact host if there is one, else the registrable
// domain, so "this site" covers its subdomains.
static void set_for_site(Browser *browser, const BrowserCommand *command, ConfigKeyId key, const char *value)
{
    char *host = active_host(browser);
    if (!host) {
        report(browser, "[%s] %s\n", command->name, "this page is not a site (http or https)");
        return;
    }
    size_t domain_length = 0;
    const char *domain = cookie_registrable_domain(host, strlen(host), &domain_length);
    const char *target = host;
    int host_entry = 0;
    for (uint32_t index = 0; index < browser->config->count; index++) {
        const ConfigEntry *entry = &browser->config->entries[index];
        host_entry |= entry->key == key && entry->scope == CONFIG_SCOPE_SITE && !entry->shipped && strcmp(entry->target, host) == 0;
    }
    if (!host_entry && domain) {
        char *copy = arena_push(browser->scratch, domain_length + 1);
        if (copy) {
            memcpy(copy, domain, domain_length);
            copy[domain_length] = 0;
            target = copy;
        }
    }
    ConfigEntry entry = {(uint8_t)key, CONFIG_SCOPE_SITE, 0, 0, target, value};
    int remove = strcmp(value, "default") == 0;
    if (remove)
        entry.value = config_keys[key].default_value;
    // Toggling back to what the site would get anyway drops the entry instead of writing a
    // second one that says the same: the file keeps only what differs.
    ConfigTree *without = remove ? NULL : config_tree_edit(browser->config, &entry, 1, 0);
    if (without && strcmp(config_value(without, key, 0, host), value) == 0)
        remove = 1;
    config_tree_release(without);
    if (browser_config_edit(browser, &entry, remove) != 0)
        return;
    BrowserTab *tab = browser_active(browser);
    char line[400];
    snprintf(line, sizeof line, "[%s] %s %s for %s\n", command->name, config_keys[key].name,
             config_value(browser->config, key, tab ? tab->id : 0, host), target);
    if (tab)
        tab_console_append(tab, line, strlen(line));
    if (tab && tab_current(tab))
        load_navigate(browser, tab, tab_current(tab)->url, NAVIGATE_REPLACE, NULL, 0);
}

// site.javascript, site.images, site.workers, site.scriptcache: the switch flipped for this site.
static void run_site_switch(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)argument;
    (void)length;
    ConfigKeyId key = strcmp(command->name, "site.javascript") == 0 ? CONFIG_JAVASCRIPT
                      : strcmp(command->name, "site.images") == 0   ? CONFIG_IMAGES
                      : strcmp(command->name, "site.workers") == 0  ? CONFIG_WORKERS
                                                                    : CONFIG_SCRIPT_CACHE;
    int on = config_switch(browser->config, key, 0, active_host(browser));
    set_for_site(browser, command, key, on ? "off" : "on");
}

static void run_site_ua(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)length;
    if (strcmp(argument, "honest") != 0 && strcmp(argument, "chrome") != 0 && strcmp(argument, "default") != 0) {
        report(browser, "[%s] wants honest, chrome or default; not %s\n", command->name, argument);
        return;
    }
    set_for_site(browser, command, CONFIG_UA, argument);
}

// An about: page in a new tab, looking at the tab it was opened from (named in its URL, so a
// reload looks at the same one).
static void open_about_page(Browser *browser, const char *page)
{
    BrowserTab *inspected = browser_active(browser);
    char url[96];
    if (inspected)
        snprintf(url, sizeof url, "%s?tab=%u", page, inspected->id);
    else
        snprintf(url, sizeof url, "%s", page);
    browser_open_tab(browser);
    BrowserTab *tab = browser_active(browser);
    if (tab && tab != inspected)
        load_navigate(browser, tab, url, NAVIGATE_NEW, NULL, 0);
}

static void run_about_page(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)argument;
    (void)length;
    open_about_page(browser, command->page);
}

// The word a user looks for: about:config under its everyday name (#103).
static void run_settings(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    open_about_page(browser, "about:config");
}

// ---- the table ---------------------------------------------------------------------------------------

// panel.add <source> [active|<tab id>] (#104): a view of that source beside the page. The layout
// is config lines (NOTES.md "#104"), so this is an edit like site.*: config.txt is rewritten.
static void run_panel_add(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    char source[64];
    size_t at = 0;
    while (at < length && argument[at] == ' ')
        at++;
    size_t word = 0;
    while (at + word < length && argument[at + word] != ' ' && word + 1 < sizeof source) {
        source[word] = argument[at + word];
        word++;
    }
    source[word] = 0;
    at += word;
    while (at < length && argument[at] == ' ')
        at++;
    uint32_t tab = 0;
    if (at < length && strcmp(argument + at, "active") != 0) {
        char *end = NULL;
        unsigned long id = strtoul(argument + at, &end, 10);
        if (id == 0 || id > UINT32_MAX || !end || *end != 0 || !browser_find_tab(browser, (uint32_t)id)) {
            report(browser, "[%s] no tab %s\n", command->name, argument + at);
            return;
        }
        tab = (uint32_t)id;
    }
    char error[160];
    uint32_t id = panels_add(browser, source, tab, error, sizeof error);
    if (!id)
        report(browser, "[%s] %s\n", command->name, error);
}

static void run_panel_close(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    char *end = NULL;
    unsigned long id = length ? strtoul(argument, &end, 10) : 0;
    if (length && (!end || *end != 0 || id > UINT32_MAX)) {
        report(browser, "[%s] wants a panel id; not %s\n", command->name, argument);
        return;
    }
    char error[200];
    if (panels_close_checked(browser, (uint32_t)id, error, sizeof error) != 0)
        report(browser, "[%s] %s\n", command->name, error);
}

// #106: up to two panel ids from the argument ("", "6", "6 9"); -1 when it is something else.
static int panel_ids(const char *argument, size_t length, uint32_t *ids)
{
    uint32_t count = 0;
    size_t at = 0;
    while (at < length) {
        while (at < length && argument[at] == ' ')
            at++;
        if (at == length)
            break;
        char *end = NULL;
        unsigned long id = strtoul(argument + at, &end, 10);
        if (count == 2 || end == argument + at || id == 0 || id > UINT32_MAX || (*end != 0 && *end != ' '))
            return -1;
        ids[count++] = (uint32_t)id;
        at = (size_t)(end - argument);
    }
    return (int)count;
}

// The side a command's name ends in: panel.split.right, panel.move.up, panel.focus.left...
static int panel_side(const char *name)
{
    const char *word = strrchr(name, '.');
    if (!word)
        return 0;
    return strcmp(word, ".left") == 0 ? PANEL_SIDE_LEFT : strcmp(word, ".right") == 0 ? PANEL_SIDE_RIGHT : strcmp(word, ".up") == 0 ? PANEL_SIDE_UP
           : strcmp(word, ".down") == 0 ? PANEL_SIDE_DOWN : strcmp(word, ".into") == 0 ? PANEL_SIDE_INTO : 0;
}

// panel.split.right / panel.split.down [<source>|page]: the focused panel split in two.
static void run_panel_split(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)length;
    char error[200];
    if (panels_split(browser, 0, panel_side(command->name), argument, error, sizeof error) != 0)
        report(browser, "[%s] %s\n", command->name, error);
}

// panel.move.left/-right/-up/-down [<id> [<beside id>]]: to that side of the window (or of the
// second panel). panel.move.into <target> | <id> <target>: into target as a stacked tab.
static void run_panel_move(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    uint32_t ids[2] = {0, 0};
    int count = panel_ids(argument, length, ids);
    int side = panel_side(command->name);
    if (count < 0 || (side == PANEL_SIDE_INTO && count == 0)) {
        report(browser, "[%s] wants panel ids; not '%s'\n", command->name, argument);
        return;
    }
    uint32_t id = ids[0];
    uint32_t target = ids[1];
    if (side == PANEL_SIDE_INTO && count == 1) {
        id = 0;
        target = ids[0];
    }
    char error[200];
    if (panels_move(browser, id, side, target, error, sizeof error) != 0)
        report(browser, "[%s] %s\n", command->name, error);
}

// panel.focus <id>, panel.focus.left/-right/-up/-down: where the keyboard goes.
static void run_panel_focus(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    int side = panel_side(command->name);
    if (side) {
        panels_focus_toward(browser, side);
        return;
    }
    uint32_t ids[2] = {0, 0};
    if (panel_ids(argument, length, ids) != 1) {
        report(browser, "[%s] wants a panel id; not '%s'\n", command->name, argument);
        return;
    }
    char error[200];
    if (panels_focus(browser, ids[0], error, sizeof error) != 0)
        report(browser, "[%s] %s\n", command->name, error);
}

static void run_panel_reset(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    panels_reset(browser);
}

// ---- the network log (#112) -------------------------------------------------------------------------

static void run_network_clear(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    BrowserTab *tab = browser_active(browser);
    if (tab)
        net_clear(tab);
    browser->panels_dirty = 1;
}

// network.filter <words>: what the network views list ("type:script status:4xx example.com");
// nothing: everything again.
static void run_network_filter(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    snprintf(browser->net_filter, sizeof browser->net_filter, "%.*s", (int)length, argument);
    browser->panels_dirty = 1;
}

// network.export [unredacted]: the active tab's log as a HAR 1.2 file, through the download path
// (a free name in the download folder and an about:downloads row), as a page's own download is.
// Cookie, Set-Cookie and Authorization values are "(redacted)" unless asked.
static void run_network_export(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    BrowserTab *tab = browser_active(browser);
    if (!tab)
        return;
    int redact = !(length == 10 && memcmp(argument, "unredacted", 10) == 0);
    size_t har_length = 0;
    char *har = net_har(browser, tab, redact, &har_length);
    if (!har) {
        report(browser, "[%s] %s\n", command->name, "out of memory");
        return;
    }
    char name[64];
    snprintf(name, sizeof name, "network-tab%u%s.har", tab->id, redact ? "" : "-unredacted");
    const char *headers = "content-type: application/json\n";
    const char *page = tab_current(tab) && tab_current(tab)->url ? tab_current(tab)->url : "about:blank";
    uint32_t id = download_begin(browser, tab->id, page, headers, strlen(headers), name);
    download_data(browser, id, (const uint8_t *)har, har_length);
    download_finish(browser, id, NULL);
    free(har);
}

// network.bodies: this tab keeps response bodies even while no network view is open (a tab entry,
// gone with the tab).
static void run_network_bodies(Browser *browser, const BrowserCommand *command, const char *argument, size_t length)
{
    (void)command;
    (void)argument;
    (void)length;
    BrowserTab *tab = browser_active(browser);
    if (!tab)
        return;
    int on = config_switch(browser->config, CONFIG_NETWORK_BODIES, tab->id, NULL);
    ConfigEntry entry = {CONFIG_NETWORK_BODIES, CONFIG_SCOPE_TAB, 0, tab->id, NULL, on ? "off" : "on"};
    browser_config_edit(browser, &entry, 0);
    char line[96];
    snprintf(line, sizeof line, "[network.bodies] tab %u keeps bodies: %s\n", tab->id, on ? "off" : "on");
    tab_console_append(tab, line, strlen(line));
}

#define ABOUT_ROW(page_name, what) {"about." page_name, what, COMMAND_ARGUMENT_NONE, "about:" page_name, run_about_page}

const BrowserCommand browser_commands[] = {
    {"navigate", "Go to an address, or search the web for words", COMMAND_ARGUMENT_TEXT, NULL, run_navigate},
    {"back", "Go back one page in this tab", COMMAND_ARGUMENT_NONE, NULL, run_back},
    {"forward", "Go forward one page in this tab", COMMAND_ARGUMENT_NONE, NULL, run_forward},
    {"reload", "Load this page again", COMMAND_ARGUMENT_NONE, NULL, run_reload},
    {"stop", "Stop loading this page", COMMAND_ARGUMENT_NONE, NULL, run_stop},
    {"tab.new", "Open a new tab (at an address, if given)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_tab_new},
    {"tab.close", "Close this tab (or the tab with this id)", COMMAND_ARGUMENT_TAB, NULL, run_tab_close},
    {"tab.switch", "Show the tab with this id", COMMAND_ARGUMENT_TAB, NULL, run_tab_switch},
    {"tab.next", "Show the next tab", COMMAND_ARGUMENT_NONE, NULL, run_tab_step},
    {"tab.previous", "Show the previous tab", COMMAND_ARGUMENT_NONE, NULL, run_tab_step},
    {"tab.reopen", "Open the last closed tab again", COMMAND_ARGUMENT_NONE, NULL, run_tab_reopen},
    {"find", "Find text in this page (again: the next match)", COMMAND_ARGUMENT_TEXT, NULL, run_find},
    {"url.focus", "Edit the address", COMMAND_ARGUMENT_NONE, NULL, run_in_skin},
    {"palette.open", "List the commands", COMMAND_ARGUMENT_OPTIONAL, NULL, run_in_skin},
    {"console.toggle", "Show or hide the JavaScript console", COMMAND_ARGUMENT_NONE, NULL, run_in_skin},
    {"log.export", "Save the error log to share it", COMMAND_ARGUMENT_NONE, NULL, run_log_export},
    {"clipboard.write", "Put this text on the system clipboard", COMMAND_ARGUMENT_TEXT, NULL, run_in_skin},
    {"cookies.clear", "Delete every cookie", COMMAND_ARGUMENT_NONE, NULL, run_cookies_clear},
    {"cache.clear", "Delete saved pages and compiled scripts", COMMAND_ARGUMENT_NONE, NULL, run_cache_clear},
    {"search.engine", "Search with google, duckduckgo, or a URL with %s", COMMAND_ARGUMENT_TEXT, NULL, run_search_engine},
    {"site.javascript", "JavaScript on or off for this site (reloads)", COMMAND_ARGUMENT_NONE, NULL, run_site_switch},
    {"site.images", "Images on or off for this site (reloads)", COMMAND_ARGUMENT_NONE, NULL, run_site_switch},
    {"site.workers", "Web Workers on or off for this site (reloads)", COMMAND_ARGUMENT_NONE, NULL, run_site_switch},
    {"site.scriptcache", "The compiled-script cache on or off for this site", COMMAND_ARGUMENT_NONE, NULL, run_site_switch},
    {"site.ua", "Tell this site our User-Agent (honest), Chrome's, or the default", COMMAND_ARGUMENT_TEXT, NULL, run_site_ua},
    {"config.set", "Set any setting: a line like 'site example.com images off'", COMMAND_ARGUMENT_TEXT, NULL, run_config_set},
    {"settings", "Open the settings (about:config) for this tab's site", COMMAND_ARGUMENT_NONE, NULL, run_settings},
    {"panel.add", "Show a source beside the page: browser.tabs, tab.media, tab.log, config...", COMMAND_ARGUMENT_TEXT, NULL, run_panel_add},
    {"panel.close", "Close a panel (its id; none: the focused one, else the newest view)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_close},
    {"panel.split.right", "Split the focused panel; the new half on the right (a source, or page)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_split},
    {"panel.split.down", "Split the focused panel; the new half below (a source, or page)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_split},
    {"panel.move.left", "Move the focused panel (or an id) to the window's left (or beside a second id)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_move},
    {"panel.move.right", "Move the focused panel (or an id) to the window's right", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_move},
    {"panel.move.up", "Move the focused panel (or an id) to the window's top", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_move},
    {"panel.move.down", "Move the focused panel (or an id) to the window's bottom", COMMAND_ARGUMENT_OPTIONAL, NULL, run_panel_move},
    {"panel.move.into", "Put the focused view into another panel as a stacked tab (its id)", COMMAND_ARGUMENT_TEXT, NULL, run_panel_move},
    {"panel.focus", "Put the keyboard in a panel (its id)", COMMAND_ARGUMENT_TEXT, NULL, run_panel_focus},
    {"panel.focus.left", "Put the keyboard in the panel to the left", COMMAND_ARGUMENT_NONE, NULL, run_panel_focus},
    {"panel.focus.right", "Put the keyboard in the panel to the right", COMMAND_ARGUMENT_NONE, NULL, run_panel_focus},
    {"panel.focus.up", "Put the keyboard in the panel above", COMMAND_ARGUMENT_NONE, NULL, run_panel_focus},
    {"panel.focus.down", "Put the keyboard in the panel below", COMMAND_ARGUMENT_NONE, NULL, run_panel_focus},
    {"network.clear", "Empty this tab's network log", COMMAND_ARGUMENT_NONE, NULL, run_network_clear},
    {"network.filter", "Show only requests matching: type:script status:4xx or text", COMMAND_ARGUMENT_OPTIONAL, NULL, run_network_filter},
    {"network.export", "Save this tab's requests as a HAR file (cookies redacted)", COMMAND_ARGUMENT_OPTIONAL, NULL, run_network_export},
    {"network.bodies", "Keep response bodies for this tab while no network view is open", COMMAND_ARGUMENT_NONE, NULL, run_network_bodies},
    {"panel.reset", "Put every panel back where the default layout has it", COMMAND_ARGUMENT_NONE, NULL, run_panel_reset},
    ABOUT_ROW("dom", "Inspect: the document and computed styles"),
    ABOUT_ROW("layout", "Inspect: where layout put each box"),
    ABOUT_ROW("displaylist", "Inspect: what is drawn, in paint order"),
    ABOUT_ROW("memory", "Inspect: arenas by lifetime"),
    ABOUT_ROW("fetch", "Inspect: requests in flight and done"),
    ABOUT_ROW("scriptcache", "Inspect: the compiled-script cache"),
    ABOUT_ROW("workers", "Inspect: running Web Workers"),
    ABOUT_ROW("media", "Inspect: media elements, buffers, decoders"),
    ABOUT_ROW("timing", "Inspect: where the load time went"),
    ABOUT_ROW("network", "Inspect: this page's requests, their headers and timing"),
    ABOUT_ROW("log", "Inspect: the error log"),
    ABOUT_ROW("config", "Settings: what is in effect here, and change it"),
    ABOUT_ROW("downloads", "Downloads: what was saved and where"),
    ABOUT_ROW("tabs", "Inspect: the open tabs"),
    ABOUT_ROW("about", "Inspect: the list of about: pages"),
};
const uint32_t browser_command_count = sizeof browser_commands / sizeof browser_commands[0];

int32_t browser_command_find(const char *name, size_t length)
{
    for (uint32_t index = 0; index < browser_command_count; index++) {
        const char *candidate = browser_commands[index].name;
        if (strlen(candidate) == length && memcmp(candidate, name, length) == 0)
            return (int32_t)index;
    }
    return -1;
}

void command_handle(Browser *browser, const uint8_t *payload, size_t length)
{
    CommandEvent event;
    if (length < sizeof event)
        return;
    memcpy(&event, payload, sizeof event);
    if (sizeof event + (size_t)event.name_length + event.argument_length > length)
        return;
    const char *name = (const char *)payload + sizeof event;
    char *argument = arena_push(browser->scratch, (size_t)event.argument_length + 1);
    if (!argument)
        return;
    memcpy(argument, name + event.name_length, event.argument_length);
    argument[event.argument_length] = 0;
    int32_t index = browser_command_find(name, event.name_length);
    if (index < 0) {
        char *copy = arena_push(browser->scratch, (size_t)event.name_length + 1);
        if (copy) {
            memcpy(copy, name, event.name_length);
            copy[event.name_length] = 0;
            report(browser, "[command] unknown command %s%s\n", copy, "");
        }
        return;
    }
    const BrowserCommand *command = &browser_commands[index];
    if (command->argument == COMMAND_ARGUMENT_TEXT && event.argument_length == 0) {
        // A key bound to a command that needs words (Ctrl+F: find) opens the palette on it.
        char typed[64];
        int written = snprintf(typed, sizeof typed, "> %s ", command->name);
        ask_skin(browser, "palette.open", typed, written > 0 ? (size_t)written : 0);
        return;
    }
    command->run(browser, command, argument, event.argument_length);
}

// ---- the palette --------------------------------------------------------------------------------------

#define MATCH_NONE INT32_MIN
#define MATCH_LONGEST 64

// How well query (already lowercase) matches name as a subsequence; MATCH_NONE when it does
// not. Each query character placed scores 1, plus 8 at the name's start, 6 just after a '.',
// 4 right after the character placed before it; each name character skipped costs 1. The
// best placement counts, not the first found: "cc" in "cache.clear" is both word starts, not
// "c-a-c". Names and queries are short, so the table is small.
static int32_t match_score(const char *query, size_t query_length, const char *name)
{
    size_t name_length = strlen(name);
    if (query_length == 0)
        return 0;
    if (query_length > name_length || name_length > MATCH_LONGEST)
        return MATCH_NONE;
    // best[i][j]: the best score with query[0..i] placed and query[i] at name[j].
    int32_t best[MATCH_LONGEST][MATCH_LONGEST];
    for (size_t at = 0; at < query_length; at++) {
        for (size_t position = 0; position < name_length; position++) {
            best[at][position] = MATCH_NONE;
            if (ascii_lower((unsigned char)name[position]) != query[at])
                continue;
            int32_t bonus = position == 0 ? 8 : (name[position - 1] == '.' ? 6 : 0);
            if (at == 0) {
                best[at][position] = 1 + bonus - (int32_t)position;
                continue;
            }
            for (size_t previous = at - 1; previous < position; previous++) {
                if (best[at - 1][previous] == MATCH_NONE)
                    continue;
                int32_t skipped = (int32_t)(position - previous - 1);
                int32_t score = best[at - 1][previous] + 1 + bonus + (skipped == 0 ? 4 : 0) - skipped;
                if (score > best[at][position])
                    best[at][position] = score;
            }
        }
    }
    int32_t result = MATCH_NONE;
    for (size_t position = 0; position < name_length; position++) {
        if (best[query_length - 1][position] > result)
            result = best[query_length - 1][position];
    }
    return result;
}

static int is_space(char character)
{
    return character == ' ' || character == '\t';
}

// Higher score first; equal scores: the shorter label, then the table's order.
static int ranks_before(const BrowserPaletteEntry *left, const BrowserPaletteEntry *right)
{
    if (left->score != right->score)
        return left->score > right->score;
    size_t left_length = strlen(left->label);
    size_t right_length = strlen(right->label);
    if (left_length != right_length)
        return left_length < right_length;
    return left->command < right->command;
}

void browser_palette(const char *typed, size_t length, BrowserPalette *palette)
{
    memset(palette, 0, sizeof *palette);
    palette->argument = "";
    size_t at = 0;
    while (at < length && is_space(typed[at]))
        at++;
    int pages = length - at >= 6 && count_occurrences(typed + at, 6, "about:", 6) == 1;
    if (at >= length || (typed[at] != '>' && !pages))
        return;
    char query[MATCH_LONGEST + 1];
    size_t query_length = 0;
    if (pages) {
        palette->mode = PALETTE_PAGES;
        at += 6;
        while (at < length && query_length < MATCH_LONGEST)
            query[query_length++] = (char)ascii_lower((unsigned char)typed[at++]);
        if (at < length)
            return;  // longer than any page name
    } else {
        palette->mode = PALETTE_COMMANDS;
        at++;
        while (at < length && is_space(typed[at]))
            at++;
        while (at < length && !is_space(typed[at])) {
            if (query_length == MATCH_LONGEST)
                return;  // longer than any command name
            query[query_length++] = (char)ascii_lower((unsigned char)typed[at++]);
        }
        while (at < length && is_space(typed[at]))
            at++;
        size_t end = length;
        while (end > at && is_space(typed[end - 1]))
            end--;
        palette->argument = typed + at;
        palette->argument_length = end - at;
    }
    query[query_length] = 0;
    for (uint32_t index = 0; index < browser_command_count && palette->count < BROWSER_PALETTE_LIMIT; index++) {
        const BrowserCommand *command = &browser_commands[index];
        if (pages && !command->page)
            continue;
        const char *label = pages ? command->page : command->name;
        int32_t score = match_score(query, query_length, pages ? command->page + 6 : command->name);
        if (score == MATCH_NONE)
            continue;
        // Insertion into the ranked list (a few dozen rows at most). With nothing typed every
        // score is 0 and the order is the table's: shorter-first would scramble it.
        BrowserPaletteEntry entry = {index, score, label};
        uint32_t place = palette->count;
        while (query_length > 0 && place > 0 && ranks_before(&entry, &palette->entries[place - 1])) {
            palette->entries[place] = palette->entries[place - 1];
            place--;
        }
        palette->entries[place] = entry;
        palette->count++;
    }
}
