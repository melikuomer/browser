// The about: pages (#84, #104): each is one source's rows (panels.h, sources.c) drawn by the one
// table as HTML. The HTML is written into the page load's arena, the same lifetime a network
// response has, and goes through the parser, the cascade and layout like any page: every
// about: page is an engine test too. The same rows show in a panel beside the page.
//
// This file keeps what belongs to the page and not to the rows: the request (which source,
// which tab, where the window starts), the heading and the page list, about:downloads' one-shot
// "show in folder", and about:config's edit path with its filter and outcome (NOTES.md "#103").
//
// Cost when no about: page is open: nothing runs here. The hooks elsewhere are a 6-byte
// compare per navigation (browser_load.c), a compare per arena_reset (the high-water mark), two
// counter adds per fetch answer and four clock stores per page load (about:timing). PROGRESS.md
// "#84" has the A/B.
//
// No scripts in these pages, and every byte that came from a web page goes through
// write_escaped: a page's text is shown, never parsed as markup.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "browser_internal.h"
#include "error_log.h"
#include "media_player.h"
#include "os.h"
#include "quickjs.h"
#include "script_cache.h"
#include "style.h"
#include "timing.h"
#include "url.h"

// Past this much HTML the writer drops the rest and the page says so. A page of this size
// parses and lays out in tens of ms on the host; the phone is slower (not measured).
#define ABOUT_HTML_LIMIT ((size_t)4 << 20)
// Rows per page: past it, a link continues where the page stopped.
#define ABOUT_ROW_LIMIT 3000

typedef struct AboutWriter {
    Arena *arena;
    char *bytes;
    size_t length;
    size_t capacity;
    size_t limit;   // ABOUT_HTML_LIMIT less room for the page's last lines
    int truncated;  // limit reached: later writes are dropped
} AboutWriter;

static void write_bytes(AboutWriter *writer, const char *text, size_t length)
{
    if (writer->truncated)
        return;
    if (writer->length + length + 1 > writer->limit) {
        writer->truncated = 1;
        return;
    }
    if (writer->length + length + 1 > writer->capacity) {
        size_t capacity = writer->capacity ? writer->capacity : 64 * 1024;
        while (capacity < writer->length + length + 1)
            capacity *= 2;
        char *grown = arena_resize(writer->arena, writer->bytes, capacity);
        if (!grown) {
            writer->truncated = 1;
            return;
        }
        writer->bytes = grown;
        writer->capacity = capacity;
    }
    memcpy(writer->bytes + writer->length, text, length);
    writer->length += length;
    writer->bytes[writer->length] = 0;
}

static void write_text(AboutWriter *writer, const char *text)
{
    write_bytes(writer, text, strlen(text));
}

// For the page's own markup and numbers only: never with a string that came from a web page.
static void write_format(AboutWriter *writer, const char *format, ...)
{
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (count > 0)
        write_bytes(writer, line, (size_t)count < sizeof line ? (size_t)count : sizeof line - 1);
}

// Text from anywhere, as HTML text or an attribute value: markup characters escaped, control
// bytes and whitespace runs as one space, cut at limit bytes (on a UTF-8 boundary) with an
// ellipsis.
static void write_escaped(AboutWriter *writer, const char *text, size_t length, size_t limit)
{
    int cut = 0;
    if (length > limit) {
        length = limit;
        while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80)
            length--;
        cut = 1;
    }
    size_t start = 0;
    int last_space = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        const char *replacement = NULL;
        if (byte == '&')
            replacement = "&amp;";
        else if (byte == '<')
            replacement = "&lt;";
        else if (byte == '>')
            replacement = "&gt;";
        else if (byte == '"')
            replacement = "&quot;";
        else if (byte == '\'')
            replacement = "&#39;";
        else if (byte <= 0x20 || byte == 0x7F)
            replacement = last_space ? "" : " ";
        last_space = byte <= 0x20 || byte == 0x7F;
        if (!replacement)
            continue;
        write_bytes(writer, text + start, index - start);
        write_text(writer, replacement);
        start = index + 1;
    }
    write_bytes(writer, text + start, length - start);
    if (cut)
        write_text(writer, "\xE2\x80\xA6");
}

// Short enough for a narrow number column: "912 B", "17.5 KB", "6.0 MB".
static void write_size(AboutWriter *writer, uint64_t bytes)
{
    if (bytes < 1024)
        write_format(writer, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024)
        write_format(writer, "%.1f KB", (double)bytes / 1024.0);
    else
        write_format(writer, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

// ---- the request -------------------------------------------------------------------------------

typedef struct AboutRequest {
    char name[32];        // lowercased, "" for "about:"
    uint32_t tab;
    int has_tab;
    uint32_t node;        // NODE_NONE: the document
    uint32_t from;        // NODE_NONE / 0: from the start
    int has_from;
    // about:config: lowercase letters, digits, ". - _ :" and spaces only (anything else is
    // dropped), so it goes back into the URL and the page without escaping.
    char filter[64];
    // about:downloads?reveal=<id>: show that download's folder (#134). A one-shot action: the
    // canonical URL leaves it out, so a reload or a restored session never repeats it.
    uint32_t reveal;
} AboutRequest;

// One caller, kept apart because it is the trust boundary: the URL is typed, comes from a link
// or from a restored session, and every field is bounded here (the name to 31 bytes, numbers
// to 32 bits; anything else in the query is ignored).
static void parse_request(const char *url, AboutRequest *request)
{
    memset(request, 0, sizeof *request);
    request->node = NODE_NONE;
    request->from = NODE_NONE;
    const char *at = url + 6;
    size_t name_length = 0;
    while (at[name_length] && at[name_length] != '?' && at[name_length] != '#' && (unsigned char)at[name_length] > 0x20)
        name_length++;
    for (size_t index = 0; index < name_length && index < sizeof request->name - 1; index++) {
        char character = at[index];
        request->name[index] = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
    }
    if (at[name_length] != '?')
        return;
    const char *query = at + name_length + 1;
    while (*query && *query != '#') {
        size_t key_length = 0;
        while (query[key_length] && query[key_length] != '=' && query[key_length] != '&' && query[key_length] != '#')
            key_length++;
        const char *value = query[key_length] == '=' ? query + key_length + 1 : NULL;
        char *end = NULL;
        unsigned long number = value ? strtoul(value, &end, 10) : 0;
        int numeric = value && end && end != value && number <= UINT32_MAX;
        if (numeric && key_length == 3 && memcmp(query, "tab", 3) == 0) {
            request->tab = (uint32_t)number;
            request->has_tab = 1;
        } else if (numeric && key_length == 4 && memcmp(query, "node", 4) == 0) {
            request->node = (uint32_t)number;
        } else if (numeric && key_length == 6 && memcmp(query, "reveal", 6) == 0) {
            request->reveal = (uint32_t)number;
        } else if (numeric && key_length == 4 && memcmp(query, "from", 4) == 0) {
            request->from = (uint32_t)number;
            request->has_from = 1;
        } else if (value && key_length == 6 && memcmp(query, "filter", 6) == 0) {
            size_t used = 0;
            for (const char *at = value; *at && *at != '&' && *at != '#' && used + 1 < sizeof request->filter; at++) {
                char character = *at == '+' ? ' ' : *at;
                if (character == '%' && at[1] && at[2]) {
                    char hex[3] = {at[1], at[2], 0};
                    character = (char)strtoul(hex, NULL, 16);
                    at += 2;
                }
                character = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
                int kept = (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' ||
                           character == '-' || character == '_' || character == ':' || character == ' ';
                if (kept)
                    request->filter[used++] = character;
            }
            request->filter[used] = 0;
        }
        while (*query && *query != '&' && *query != '#')
            query++;
        if (*query == '&')
            query++;
    }
}

const AboutPage about_pages[] = {
    {"dom", "tab.dom", "What is in the page's document, and which computed style did each element get?"},
    {"layout", "tab.layout", "Where did layout put each box, and how big is it?"},
    {"displaylist", "tab.displaylist", "What exactly is drawn, in paint order: kind, rect, clip, colour?"},
    {"memory", "browser.memory", "Which arenas hold how much, per lifetime, and the most each ever held?"},
    {"fetch", "browser.fetch", "Which requests are in flight or cancelled, how many were made, how many bytes came in?"},
    {"scriptcache", "browser.scriptcache", "Which scripts skip compiling, how often the cache hits, what waits to be written?"},
    {"workers", "browser.workers", "Which Web Workers run, and for which page?"},
    {"media", "tab.media", "Which media elements play what: state, buffered ranges, decoders, frames shown and dropped?"},
    {"timing", "tab.timing", "Where did the page's load time go, and what has the engine counted so far?"},
    {"network", "tab.network", "Which requests did this page make: what, from whom, how big, how long, and what went wrong?"},
    {"log", "tab.log", "What went wrong: uncaught errors, console.error, missing web APIs, network and HTTP failures?"},
    {"config", "config", "Which settings are in effect for this tab's site, where does each come from? Change them here."},
    {"downloads", "browser.downloads", "What was saved, where, how big, and did it finish?"},
    {"tabs", "browser.tabs", "Which tabs are open, what each shows, which is active?"},
    {"about", "sources", "Which pages and sources there are, which build this is, and every tab."},
};
const uint32_t about_page_count = sizeof about_pages / sizeof about_pages[0];

// "tab 3 · <b>title</b> · url": the title read in place (sources.c), as the rows do.
static void write_tab_identity(AboutWriter *writer, BrowserTab *tab)
{
    char title[256];
    source_tab_identity(tab, title, sizeof title);
    write_format(writer, "tab %u \xC2\xB7 <b>", tab->id);
    write_escaped(writer, title, strlen(title), 120);
    write_text(writer, "</b> \xC2\xB7 <span class=m>");
    const char *url = tab->js ? js_tab_url(tab->js) : "";
    write_escaped(writer, url, strlen(url), 300);
    write_text(writer, "</span>");
}

static const char about_style[] =
    "body{margin:8px;font-family:sans-serif;font-size:13px;line-height:1.4;color:#1d1d1f;background:#fff}"
    "h1{font-size:18px;margin:0 0 2px 0}"
    "h2{font-size:15px;margin:12px 0 4px 0}"
    "#inspected{margin:0 0 6px 0;color:#444;font-size:12px}"
    "nav{margin:0 0 8px 0;font-size:12px;line-height:24px}"
    "nav a{display:inline-block;margin:0 4px 0 0;padding:0 6px;border:1px solid #c9cbd6;border-radius:4px;color:#1a4fb4;"
    "text-decoration:none;line-height:20px}"
    "nav a.here{background:#1a4fb4;color:#fff;border-color:#1a4fb4}"
    ".m{font-family:monospace;font-size:11px;word-break:break-all}"
    ".note{color:#555;font-size:12px}"
    "#rows{font-size:12px}"
    ".row{padding:1px 0 1px 0;border-bottom:1px solid #eeeef2}"
    "details.row{margin:0 0 0 6px;padding:0 0 0 4px;border-left:1px solid #d8d8e4;border-bottom:none}"
    "div.row{margin:0 0 0 12px}"
    ".row .name{color:#1d1d1f}"
    ".row .value{color:#444;margin:0 0 0 8px;word-break:break-all}"
    ".row.k-number .value{font-family:monospace}"
    ".row.k-note .name{color:#555}"
    ".row.k-gone .name{color:#a3261e;font-style:italic}"
    ".row.k-code .name,.row.k-link .name{font-family:monospace;font-size:11px;word-break:break-all}"
    ".row.mine>.name,.row.mine>summary>.name{font-weight:bold}"
    "a.name{color:#1a4fb4;text-decoration:none}"
    "form.edit{display:inline}"
    "input{font-size:12px;margin:1px 4px 1px 0}"
    "input.chosen{font-weight:bold;background:#1a4fb4;color:#fff}"
    "#outcome{padding:4px 6px;border:1px solid #8bc48b;background:#eef8ee}"
    "#outcome.refused{border-color:#d08a8a;background:#fbeeee}";

int about_is_config(const char *url)
{
    return url && strncasecmp(url, "about:config", 12) == 0 && (url[12] == 0 || url[12] == '?' || url[12] == '#');
}

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

// search.template may hold a token: an outcome never echoes it.
static int is_secret(int key)
{
    return key == CONFIG_SEARCH_TEMPLATE;
}

static int hex_digit(char character)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    character = lower(character);
    return character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

// Field name of the posted body, decoded into output ('+' a space, %XX a byte); "" when the
// body has none. -1 when it does not fit or holds a control byte: no field of these forms has
// one (each is one line), and a newline in a value would end its line in config.txt, so the
// next start would refuse the whole file.
static int form_field(const char *body, size_t length, const char *name, char *output, size_t capacity)
{
    size_t name_length = strlen(name);
    output[0] = 0;
    for (size_t at = 0; at < length;) {
        size_t end = at;
        while (end < length && body[end] != '&')
            end++;
        int named = end - at > name_length && memcmp(body + at, name, name_length) == 0 && body[at + name_length] == '=';
        if (!named) {
            at = end + 1;
            continue;
        }
        size_t used = 0;
        for (size_t index = at + name_length + 1; index < end; index++) {
            int byte = (unsigned char)body[index];
            if (byte == '+') {
                byte = ' ';
            } else if (byte == '%') {
                int high = index + 2 < end ? hex_digit(body[index + 1]) : -1;
                int low = index + 2 < end ? hex_digit(body[index + 2]) : -1;
                if (high < 0 || low < 0)
                    return -1;
                byte = high * 16 + low;
                index += 2;
            }
            if (byte < 0x20 || byte == 0x7F || used + 1 >= capacity)
                return -1;
            output[used++] = (char)byte;
        }
        output[used] = 0;
        return 0;
    }
    return 0;
}

// The trust boundary for edits: body is whatever the form posted (the user typed some of it),
// so every field is bounded and the line it becomes is judged by config_parse_line alone.
void about_config_submit(Browser *browser, BrowserTab *tab, const char *body, size_t length)
{
    char op[16];
    char scope[16];
    char target[256];
    char key[64];
    char value[2048];
    char outcome[800];
    int refused = 1;
    if (form_field(body, length, "op", op, sizeof op) != 0 || form_field(body, length, "scope", scope, sizeof scope) != 0 ||
        form_field(body, length, "target", target, sizeof target) != 0 || form_field(body, length, "key", key, sizeof key) != 0 ||
        form_field(body, length, "value", value, sizeof value) != 0) {
        snprintf(outcome, sizeof outcome, "Not saved: a field is too long or holds a control character.");
    } else if (strcmp(op, "set") != 0 && strcmp(op, "remove") != 0) {
        snprintf(outcome, sizeof outcome, "Not saved: '%s' is not an edit (set or remove).", op);
    } else if (strcmp(scope, "global") != 0 && (target[0] == 0 || strchr(target, ' '))) {
        snprintf(outcome, sizeof outcome, "Not saved: '%s' is not a %s.", target, strcmp(scope, "tab") == 0 ? "tab id" : "host");
    } else {
        int remove = strcmp(op, "remove") == 0;
        // Hosts are compared lowercase and the grammar wants them so; a phone keyboard
        // capitalises the first letter typed.
        for (char *at = target; *at; at++)
            *at = lower(*at);
        int found = config_key_find(key, strlen(key));
        // A removal names a slot, not a value: the key's own default stands in, so the line
        // always parses (config.set's "default" does the same).
        const char *line_value = remove && found >= 0 ? config_keys[found].default_value : value;
        char line[2600];
        int written = strcmp(scope, "global") == 0 ? snprintf(line, sizeof line, "global %s %s", key, line_value)
                                                   : snprintf(line, sizeof line, "%s %s %s %s", scope, target, key, line_value);
        ConfigEntry entry;
        char why[300];
        if (written <= 0 || (size_t)written >= sizeof line) {
            snprintf(outcome, sizeof outcome, "Not saved: the line is too long.");
        } else if (config_parse_line(browser->scratch, line, (size_t)written, &entry, why, sizeof why) != 0) {
            snprintf(outcome, sizeof outcome, "Not saved: %s.", why);
        } else if (entry.scope == CONFIG_SCOPE_TAB && !browser_find_tab(browser, entry.tab)) {
            snprintf(outcome, sizeof outcome, "Not saved: there is no tab %u.", entry.tab);
        } else if (browser_config_edit(browser, &entry, remove) != 0) {
            snprintf(outcome, sizeof outcome, "Not saved: out of memory.");
        } else {
            refused = 0;
            const char *shown = is_secret(entry.key) ? "(hidden)" : entry.value;
            if (remove && entry.scope == CONFIG_SCOPE_GLOBAL)
                snprintf(outcome, sizeof outcome, "Reset: global %s is back to %s.", key,
                         is_secret(entry.key) ? "its default" : config_value(browser->config, entry.key, 0, NULL));
            else if (remove)
                snprintf(outcome, sizeof outcome, "Removed: %s %s %s.", scope, target, key);
            else if (entry.scope == CONFIG_SCOPE_GLOBAL)
                snprintf(outcome, sizeof outcome, "Saved: global %s %s.", key, shown);
            else
                snprintf(outcome, sizeof outcome, "Saved: %s %s %s %s.", scope, target, key, shown);
        }
    }
    tab_set_text(tab, &tab->about_config_outcome, outcome, strlen(outcome));
    tab->about_config_refused = (uint8_t)refused;
}

// ---- about:about ----------------------------------------------------------------------------------

// ---- about:downloads (#134) ------------------------------------------------------------------------

// ---- the entry point ------------------------------------------------------------------------------

// The table writes through these: the page's writer, its escaping and its limit.
static void out_text(void *context, const char *text)
{
    write_text(context, text);
}

static void out_escaped(void *context, const char *text, size_t length, size_t limit)
{
    write_escaped(context, text, length, limit);
}

char *about_page(Browser *browser, BrowserTab *tab, Arena *arena, const char *url, size_t *length, char **resolved)
{
    int64_t started = browser_now(browser);
    AboutRequest request;
    parse_request(url, &request);
    if (request.name[0] == 0)
        memcpy(request.name, "about", 6);  // "about:" alone is the index
    AboutWriter writer = {arena, NULL, 0, 0, ABOUT_HTML_LIMIT - 1024, 0};
    *length = 0;
    *resolved = NULL;
    if (strcmp(request.name, "blank") == 0) {
        static char blank_url[] = "about:blank";
        *resolved = blank_url;
        char *empty = arena_push(arena, 1);
        if (empty)
            empty[0] = 0;
        return empty;
    }
    const AboutPage *page = NULL;
    for (size_t index = 0; index < about_page_count; index++) {
        if (strcmp(about_pages[index].name, request.name) == 0)
            page = &about_pages[index];
    }
    BrowserTab *previous = browser_find_tab(browser, browser->previous_tab);
    uint32_t inspected_id = request.has_tab ? request.tab : previous && previous != tab ? previous->id : tab->id;
    BrowserTab *inspected = browser_find_tab(browser, inspected_id);
    uint32_t first = request.has_from && request.from != NODE_NONE ? request.from : 0;
    if (page) {
        char canonical[160];
        int written = snprintf(canonical, sizeof canonical, "about:%s?tab=%u", request.name, inspected_id);
        if (request.node != NODE_NONE)
            written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&node=%u", request.node);
        if (request.has_from)
            written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&from=%u", request.from);
        // The filter's characters need no escaping (parse_request keeps only safe ones).
        for (size_t at = 0; request.filter[at] && (size_t)written + 8 < sizeof canonical; at++) {
            if (at == 0)
                written += snprintf(canonical + written, sizeof canonical - (size_t)written, "&filter=");
            canonical[written++] = request.filter[at] == ' ' ? '+' : request.filter[at];
            canonical[written] = 0;
        }
        *resolved = arena_push(arena, strlen(canonical) + 1);
        if (*resolved)
            memcpy(*resolved, canonical, strlen(canonical) + 1);
    }
    write_text(&writer, "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content=\"width=device-width\"><title>about:");
    write_escaped(&writer, request.name, strlen(request.name), 31);
    write_format(&writer, " \xC2\xB7 tab %u</title><style>", inspected_id);
    write_text(&writer, about_style);
    write_text(&writer, "</style></head><body><h1>about:");
    write_escaped(&writer, request.name, strlen(request.name), 31);
    write_text(&writer, "</h1><p id=inspected>");
    if (inspected)
        write_tab_identity(&writer, inspected);
    else
        write_format(&writer, "no tab %u", inspected_id);
    write_text(&writer, "</p><nav>");
    for (size_t index = 0; index < about_page_count; index++) {
        int here = page == &about_pages[index];
        write_format(&writer, "<a%s href=\"about:%s?tab=%u\">%s</a>", here ? " class=here" : "", about_pages[index].name, inspected_id,
                     about_pages[index].name);
    }
    write_text(&writer, "</nav>");
    if (!page) {
        write_text(&writer, "<p>There is no about: page named <b>");
        write_escaped(&writer, request.name, strlen(request.name), 31);
        write_format(&writer, "</b>. <a href=\"about:about?tab=%u\">about:about</a> lists them.</p>", inspected_id);
    } else {
        write_text(&writer, "<p class=note id=question>");
        write_escaped(&writer, page->question, strlen(page->question), 300);
        write_text(&writer, " <span class=m>");
        write_escaped(&writer, page->source, strlen(page->source), 64);
        write_text(&writer, "</span></p>");
    }
    if (page && strcmp(page->name, "downloads") == 0 && request.reveal) {
        // A one-shot action, not a row: the canonical URL leaves reveal= out, so a reload or a
        // restored session never repeats it.
        BrowserDownload *entry = download_find(browser, request.reveal);
        if (entry && entry->state == DOWNLOAD_DONE && entry->path[0] && browser->platform.download_reveal) {
            browser->counters.platform_calls++;
            browser->platform.download_reveal(browser->platform.context, entry->path);
            write_text(&writer, "<p id=outcome>Showed the folder of ");
            write_escaped(&writer, entry->name, strlen(entry->name), 256);
            write_text(&writer, ".</p>");
        } else {
            write_text(&writer, "<p id=outcome class=refused>That download has no folder to show (gone from the list, not finished, or this "
                                "platform cannot show folders).</p>");
        }
    }
    if (page && strcmp(page->name, "config") == 0) {
        // What the last edit made from this tab's about:config did: said once, then dropped.
        if (tab->about_config_outcome) {
            write_format(&writer, "<p id=outcome class=%s data-outcome=%s>", tab->about_config_refused ? "refused" : "saved",
                         tab->about_config_refused ? "refused" : "saved");
            write_escaped(&writer, tab->about_config_outcome, strlen(tab->about_config_outcome), 700);
            write_text(&writer, "</p>");
            arena_release(tab->arena, tab->about_config_outcome);
            tab->about_config_outcome = NULL;
        }
        write_format(&writer, "<form id=filter method=get><input type=hidden name=tab value=%u><input name=filter value=\"", inspected_id);
        write_escaped(&writer, request.filter, strlen(request.filter), 63);
        write_text(&writer, "\" placeholder=\"filter: a key, a word or a host\"><input type=submit value=Filter></form>");
    }
    if (page) {
        // The rows: a window of ABOUT_ROW_LIMIT from from=, every child written (closed
        // <details> hold the collapsed ones), into this load's arena.
        RowSink sink;
        panels_rows(browser, source_find(page->source, strlen(page->source)), inspected_id, request.node, request.filter, tab, arena, first,
                    ABOUT_ROW_LIMIT, &sink);
        HtmlOut out = {&writer, out_text, out_escaped};
        table_write_html(&sink, &out);
        if (sink.out_of_memory)
            write_text(&writer, "<p class=note><b>Out of memory for the rows.</b></p>");
        if (sink.total > first + sink.count && sink.count > 0) {
            write_format(&writer, "<p class=note id=more>Rows %u to %u of %u. <a href=\"about:%s?tab=%u", first + 1, first + sink.count, sink.total,
                         page->name, inspected_id);
            if (request.node != NODE_NONE)
                write_format(&writer, "&amp;node=%u", request.node);
            write_format(&writer, "&amp;from=%u\">Next %u rows</a></p>", first + sink.count, ABOUT_ROW_LIMIT);
        }
    }
    // The last lines fit in the room the limit held back.
    int truncated = writer.truncated;
    writer.truncated = 0;
    writer.limit = ABOUT_HTML_LIMIT;
    if (truncated)
        write_text(&writer, "<p class=note><b>This page stopped at its size limit (4 MB of HTML).</b></p>");
    write_format(&writer, "<p class=note>Made in %lld ms, ", (long long)(browser_now(browser) - started));
    write_size(&writer, writer.length);
    write_text(&writer, " of HTML.</p></body></html>");
    *length = writer.length;
    return writer.bytes;
}
