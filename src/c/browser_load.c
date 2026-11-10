// Page loads (#67, moved from MainActivity.navigate/showPage/adoptPage/runPendingScripts,
// Page.load/fetchStylesheets, PageScripts and Dom.loadFrame): a navigation's history step,
// the document fetch, parse, linked sheets and external scripts in parallel, the first paint
// once the sheets are in, scripts when they arrive, the page store, stored copies first for
// back/forward/restore, error pages, and <iframe> loads. See browser_internal.h for who owns
// what.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "browser_internal.h"
#include "os.h"
#include "error_log.h"
#include "style.h"
#include "text_decode.h"
#include "url.h"

// What Chrome sends for a document (minus signed exchanges, which this browser cannot read).
// image/avif and image/webp only when the platform decodes them (decode_image; image.c routes
// exactly those two there): servers pick image URLs by this header, and myanimelist.net sent
// the Windows skin, which has no decoder, .webp covers it could not draw (#155).
static const char *accept_document(const Browser *browser)
{
    return browser->platform.decode_image ? "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8"
                                          : "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
}

static char *load_copy(PageLoad *load, const char *text, size_t length)
{
    char *copy = arena_push(load->arena, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
    }
    return copy;
}

static PageLoad *load_create(Browser *browser, BrowserTab *tab, int kind, const char *url)
{
    Arena *arena = arena_create(64 * 1024);
    if (!arena)
        return NULL;
    PageLoad *load = arena_push(arena, sizeof *load);
    if (!load) {
        arena_destroy(arena);
        return NULL;
    }
    memset(load, 0, sizeof *load);
    load->arena = arena;
    load->config = browser->config;
    if (load->config)
        config_tree_hold(load->config);
    load->tab = tab->id;
    load->generation = tab->load_generation;
    load->kind = (uint8_t)kind;
    load->url = load_copy(load, url, strlen(url));
    load->final_url = load->url;
    load->base_url = load->url;
    load->title = "";
    load->scroll_y = PLATFORM_KEEP_SCROLL;
    return load;
}

void load_destroy(PageLoad *load)
{
    if (!load)
        return;
    config_tree_release(load->config);
    if (load->document)
        document_destroy(load->document);
    arena_destroy(load->arena);
}

static void tab_progress(Browser *browser, BrowserTab *tab, uint32_t generation, float progress)
{
    if (generation != tab->load_generation || progress <= tab->progress)
        return;
    tab->progress = progress;
    browser_mark_chrome(browser);
}

static void note(BrowserTab *tab, const char *text)
{
    if (tab->js)
        js_tab_note(tab->js, text, strlen(text));
}

// Stop: the load and its requests end, and when the tab still showed the page before it, the
// history goes back to that page's entry (the URL bar with it). The stop command, and a
// navigation whose answer turned out to be a download (#134).
void load_stop(Browser *browser, BrowserTab *tab)
{
    if (!tab->loading && !tab->load && !tab->frame_loads)
        return;
    int shown_nothing = tab->loading;
    load_cancel_all(browser, tab);
    tab->loading = 0;
    tab->progress = 0;
    if (shown_nothing && tab->stop_index >= 0 && (uint32_t)tab->stop_index < tab->history_count) {
        tab->history_index = tab->stop_index;
        if (tab->stop_pushed)
            tab_history_trim_forward(tab);
        HistoryEntry *entry = tab_current(tab);
        const char *title = entry && entry->title ? entry->title : "";
        tab_set_text(tab, &tab->title, title, strlen(title));
        browser_mark_session(browser);
    }
    browser_mark_chrome(browser);
}

void load_cancel_all(Browser *browser, BrowserTab *tab)
{
    int mask = fetch_owner_mask(OWNER_DOCUMENT) | fetch_owner_mask(OWNER_SHEET) | fetch_owner_mask(OWNER_SCRIPT)
               | fetch_owner_mask(OWNER_FRAME_DOCUMENT) | fetch_owner_mask(OWNER_FRAME_SHEET) | fetch_owner_mask(OWNER_FRAME_SCRIPT);
    fetch_orphan(browser, tab->id, UINT32_MAX, mask);
    load_destroy(tab->load);
    tab->load = NULL;
    while (tab->frame_loads) {
        PageLoad *next = tab->frame_loads->next;
        load_destroy(tab->frame_loads);
        tab->frame_loads = next;
    }
}

// ---- parsing ------------------------------------------------------------------------------------------

static uint32_t read_le32(const char *at)
{
    return (uint32_t)(uint8_t)at[0] | ((uint32_t)(uint8_t)at[1] << 8) | ((uint32_t)(uint8_t)at[2] << 16) | ((uint32_t)(uint8_t)at[3] << 24);
}

// Parses load->html and copies out what the load needs before anyone else sees the document:
// title, base URL, viewport width, the script list and the linked sheets.
static int is_frame(PageLoad *load);

static int parse(Browser *browser, PageLoad *load)
{
    // JavaScript off for this page's site (#86): parsed with the scripting flag off (noscript
    // is content), and its scripts are never requested, compiled or run. Frames follow the
    // tab's page (they share its JavaScript runtime).
    PageDecision decision;
    browser_decide_page(browser, load->config, load->tab, load->final_url, &decision);
    int scripting = decision.javascript || is_frame(load);
    if (!scripting)
        load->document = html_parse_without_scripting(load->html, load->html_length, load->xhtml);
    else
        load->document = load->xhtml ? xhtml_parse(load->html, load->html_length) : html_parse(load->html, load->html_length);
    if (!load->document)
        return -1;
    Document *document = load->document;
    size_t length = 0;
    char *title = document_title(document, &length);
    load->title = title ? load_copy(load, title, length) : "";
    if (title)
        document_release(document, title);
    char *base = document_base_href(document, &length);
    if (base) {
        char *resolved = url_resolve(load->arena, load->final_url, base, length);
        if (resolved)
            load->base_url = resolved;
        document_release(document, base);
    }
    load->viewport_width = document_viewport_width(document);
    if (!scripting)
        return 0;
    char *scripts = document_scripts(document, &length);
    if (scripts && length >= 4) {
        uint32_t count = read_le32(scripts);
        load->scripts = arena_push(load->arena, (count ? count : 1) * sizeof *load->scripts);
        size_t at = 4;
        for (uint32_t index = 0; load->scripts && index < count && at + 6 <= length; index++) {
            LoadScript *script = &load->scripts[load->script_count];
            memset(script, 0, sizeof *script);
            script->external = scripts[at] != 0;
            script->deferred = (scripts[at + 1] & 1) != 0;
            script->module = (scripts[at + 1] & 2) != 0;
            uint32_t text_length = read_le32(scripts + at + 2);
            at += 6;
            if (text_length > length - at)
                break;
            script->text = load_copy(load, scripts + at, text_length);
            script->text_length = text_length;
            at += text_length;
            load->script_count++;
        }
    }
    if (scripts)
        document_release(document, scripts);
    char *links = style_link_hrefs(document, &length);
    if (links && length >= 4) {
        uint32_t count = read_le32(links);
        load->sheets = arena_push(load->arena, (count ? count : 1) * sizeof *load->sheets);
        size_t at = 4;
        for (uint32_t index = 0; load->sheets && index < count && at + 4 <= length; index++) {
            uint32_t href_length = read_le32(links + at);
            at += 4;
            if (href_length > length - at)
                break;
            LoadSheet *sheet = &load->sheets[load->sheet_count];
            memset(sheet, 0, sizeof *sheet);
            sheet->href = load_copy(load, links + at, href_length);
            at += href_length;
            load->sheet_count++;
        }
    }
    if (links)
        document_release(document, links);
    return 0;
}

// ---- subresources --------------------------------------------------------------------------------------

static int is_frame(PageLoad *load)
{
    return load->kind == LOAD_FRAME;
}

static void start_sheets(Browser *browser, PageLoad *load)
{
    while (load->next_sheet < load->sheet_count && load->sheets_in_flight < FETCH_PARALLELISM) {
        uint32_t ordinal = load->next_sheet++;
        LoadSheet *sheet = &load->sheets[ordinal];
        if (!sheet->fetch)
            continue;
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = is_frame(load) ? OWNER_FRAME_SHEET : OWNER_SHEET;
        spec.destination = DESTINATION_STYLE;
        spec.send_cookies = 1;
        spec.tab = load->tab;
        spec.generation = load->generation;
        spec.index = ordinal;
        spec.frame = load->frame;
        spec.version = load->frame_serial;
        spec.url = sheet->url;
        spec.site = load->final_url;
        spec.accept = "text/css,*/*;q=0.1";
        if (fetch_start(browser, &spec) == 0) {
            sheet->failure = load_copy(load, "out of memory", 13);
            sheet->pending = 0;
            load->sheets_pending--;
            continue;
        }
        load->sheets_in_flight++;
    }
}

static void start_scripts(Browser *browser, PageLoad *load)
{
    while (load->next_script < load->script_count && load->scripts_in_flight < FETCH_PARALLELISM) {
        uint32_t ordinal = load->next_script++;
        LoadScript *script = &load->scripts[ordinal];
        if (!script->pending)
            continue;
        FetchSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.owner = is_frame(load) ? OWNER_FRAME_SCRIPT : OWNER_SCRIPT;
        spec.destination = DESTINATION_SCRIPT;
        spec.send_cookies = 1;
        spec.tab = load->tab;
        spec.generation = load->generation;
        spec.index = ordinal;
        spec.frame = load->frame;
        spec.version = load->frame_serial;
        spec.url = script->name;
        // A frame's scripts went through Page.fetchScript(url) with no site in m18.
        spec.site = is_frame(load) ? NULL : load->final_url;
        spec.accept = "*/*";
        if (fetch_start(browser, &spec) == 0) {
            script->failure = load_copy(load, "out of memory", 13);
            script->pending = 0;
            load->scripts_pending--;
            continue;
        }
        load->scripts_in_flight++;
    }
}

// PageScripts.fetch's naming and the sheets' dedup, then the fetches.
static void prepare_subresources(Browser *browser, PageLoad *load)
{
    char *base_without_fragment = load_copy(load, load->base_url, strcspn(load->base_url, "#"));
    for (uint32_t ordinal = 0; ordinal < load->script_count; ordinal++) {
        LoadScript *script = &load->scripts[ordinal];
        if (!script->external) {
            load->inline_count++;
            char name[2200];
            if (script->module)
                snprintf(name, sizeof name, "%s#inline-module-%u", base_without_fragment, load->inline_count);
            else
                snprintf(name, sizeof name, "%s inline script %u", load->final_url, load->inline_count);
            script->name = load_copy(load, name, strlen(name));
            script->source = script->text;
            script->source_length = script->text_length;
            continue;
        }
        char *url = url_resolve(load->arena, load->base_url, script->text, script->text_length);
        script->name = url ? url : load_copy(load, script->text, script->text_length);
        if (!url) {
            // A data: script is its own source.
            size_t length = 0;
            uint8_t *bytes = url_data_bytes(load->arena, script->text, script->text_length, &length, NULL);
            if (bytes) {
                script->source = (const char *)bytes;
                script->source_length = length;
            } else {
                script->failure = "not an http(s) URL";
            }
            continue;
        }
        script->pending = 1;
        load->scripts_pending++;
    }
    for (uint32_t ordinal = 0; ordinal < load->sheet_count; ordinal++) {
        LoadSheet *sheet = &load->sheets[ordinal];
        sheet->url = url_resolve(load->arena, load->base_url, sheet->href, strlen(sheet->href));
        if (!sheet->url)
            continue;
        // Each distinct URL is fetched once (its first position) and handed over at its last
        // position: the same cascade (every rule of the earlier copy is beaten by the same
        // rule in the later one), without parsing github.com's 3.4 MB of repeats.
        sheet->fetch = 1;
        sheet->handed = 1;
        sheet->source = ordinal;
        for (uint32_t earlier = 0; earlier < ordinal; earlier++) {
            LoadSheet *other = &load->sheets[earlier];
            if (other->url && strcmp(other->url, sheet->url) == 0) {
                sheet->fetch = 0;
                sheet->source = other->source;
                other->handed = 0;
            }
        }
        if (sheet->fetch) {
            sheet->pending = 1;
            load->sheets_pending++;
        }
    }
    start_scripts(browser, load);
    start_sheets(browser, load);
}

// ---- showing and running ------------------------------------------------------------------------------

static void run_scripts(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    (void)browser;
    JsTab *js = tab->js;
    for (uint32_t ordinal = 0; ordinal < load->script_count; ordinal++) {
        LoadScript *script = &load->scripts[ordinal];
        if (!script->source) {
            char line[2400];
            snprintf(line, sizeof line, "[script not loaded: %s: %s]", script->name, script->failure ? script->failure : "");
            note(tab, line);
            if (script->external && !script->module)
                js_tab_script_event(js, (int32_t)ordinal, 1);
            continue;
        }
        if (script->module) {
            // document.currentScript stays null inside modules.
            js_tab_run_module(js, script->source, script->source_length, script->name);
            continue;
        }
        js_tab_set_current_script(js, (int32_t)ordinal);
        js_tab_run_script(js, script->source, script->source_length, script->name);
        if (script->external)
            js_tab_script_event(js, (int32_t)ordinal, 0);
    }
    js_tab_dispatch_loaded(js);
}

static void start_network(Browser *browser, BrowserTab *tab, const char *url, int shown_stored, int32_t scroll_y, const uint8_t *post_body,
                          size_t post_length);

static void format_saved_status(Browser *browser, BrowserTab *tab, int64_t fetched_at)
{
    (void)browser;
    time_t seconds = (time_t)(fetched_at / 1000);
    struct tm local;
    os_local_time(seconds, &local);
    char text[96];
    snprintf(text, sizeof text, "Saved copy from %02d:%02d \xC2\xB7 updating\xE2\x80\xA6", local.tm_hour, local.tm_min);
    tab_set_text(tab, &tab->status, text, strlen(text));
}

// showPage + adoptPage: the tab takes the document (its previous page dies in the same call),
// the sheets join the cascade, the first paint goes out.
static void show(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    HistoryEntry *entry = tab_current(tab);
    if (entry) {
        tab_set_text(tab, &entry->url, load->final_url, strlen(load->final_url));
        tab_set_text(tab, &entry->title, load->title, strlen(load->title));
    }
    tab_set_text(tab, &tab->title, load->title, strlen(load->title));
    tab_set_text(tab, &tab->base_url, load->base_url, strlen(load->base_url));
    tab->loading = 0;
    tab->shown_started_ms = tab->navigation_started_ms;
    tab->shown_paint_ms = 0;
    tab->shown_done_ms = 0;
    tab->page_width = load->viewport_width;
    if (load->kind == LOAD_STORED)
        format_saved_status(browser, tab, load->fetched_at);
    else
        tab_set_text(tab, &tab->status, "", 0);
    browser_mark_session(browser);
    if (load->status >= 400) {
        char line[2300];
        snprintf(line, sizeof line, "[HTTP %d for %s]\n", load->status, load->final_url);
        tab_console_append(tab, line, strlen(line));
    }
    tab_reset_images(browser, tab);
    JsTab *js = tab->js;
    js_tab_set_navigation_timing(js, load->fetch_started, load->response_started, load->response_ended);
    js_tab_set_server_timing(js, load->server_timing ? load->server_timing : "", load->server_timing ? strlen(load->server_timing) : 0);
    // The tab takes the load's config generation with the page (#86): what the page was made
    // with is what its later requests and images go by.
    PageDecision decision;
    browser_decide_page(browser, load->config, tab->id, load->final_url, &decision);
    if (load->config)
        config_tree_hold(load->config);
    config_tree_release(tab->config);
    tab->config = load->config;
    tab->images_enabled = decision.images;
    tab->user_agent = decision.user_agent;
    JsPageFeatures features = {decision.javascript, decision.workers, decision.script_cache, decision.environment, decision.offscreen_video_pause};
    js_tab_set_page_features(js, &features);
    Document *document = load->document;
    load->document = NULL;
    // The old page's WebSockets go with it (#193): closed 1001, and nothing they say reaches the new page.
    ws_tab_page_gone(browser, tab->id);
    js_tab_navigate(js, document, load->final_url);
    // Whatever the tab showed before is gone: only an about:config page made by start_about
    // may edit settings, and only while it is the page shown (#103).
    tab->about_config_page = load->about_config ? js_tab_page_serial(js) : 0;
    tab->focus_generation = -1;
    js_tab_set_history_length(js, (int)tab->history_count);
    // Scripts read innerWidth/innerHeight before the first layout; scroll starts at 0.
    js_tab_set_viewport(js, browser_layout_width(browser, tab), browser_layout_height(browser, tab), 0, 0);
    // Linked sheets join the cascade in document order before any script runs, so
    // getComputedStyle and offset* see the page as styled.
    Document *shown = js_tab_document(js);
    for (uint32_t ordinal = 0; shown && ordinal < load->sheet_count; ordinal++) {
        LoadSheet *sheet = &load->sheets[ordinal];
        LoadSheet *fetched = &load->sheets[sheet->source];
        if (sheet->url && sheet->handed && fetched->text)
            style_set_link_sheet(shown, ordinal, fetched->text, fetched->length);
    }
    for (uint32_t ordinal = 0; ordinal < load->sheet_count; ordinal++) {
        if (load->sheets[ordinal].failure) {
            char line[2400];
            snprintf(line, sizeof line, "[stylesheet not loaded: %s]", load->sheets[ordinal].failure);
            note(tab, line);
        }
    }
    int run_now = load->error == NULL && !load->progressive;
    if (run_now)
        run_scripts(browser, tab, load);
    load->phase = PHASE_SHOWN;
    browser_present(browser, tab, load->scroll_y);
    tab->shown_paint_ms = browser_now(browser);
    tab_after_script(browser, tab);
    if (load->error || !load->progressive) {
        tab_progress(browser, tab, load->generation, 1.0f);
        load->phase = PHASE_DONE;
        tab->shown_done_ms = browser_now(browser);
    } else {
        tab_progress(browser, tab, load->generation, 0.8f);
        tab->scripts_pending = 1;
    }
}

// The scripts of a page shown before they arrived.
static void run_pending_scripts(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    tab->scripts_pending = 0;
    tab_progress(browser, tab, load->generation, 0.9f);
    run_scripts(browser, tab, load);
    browser_present(browser, tab, PLATFORM_KEEP_SCROLL);
    tab_after_script(browser, tab);
    tab_progress(browser, tab, load->generation, 1.0f);
    load->phase = PHASE_DONE;
    tab->shown_done_ms = browser_now(browser);
}

static void finish_if_done(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    if (tab->load != load || load->phase != PHASE_DONE)
        return;
    tab->load = NULL;
    int stored = load->kind == LOAD_STORED;
    char *url = NULL;
    if (stored) {
        HistoryEntry *entry = tab_current(tab);
        // The network's copy replaces the stored one; the user keeps where they scrolled to.
        url = entry && entry->url ? strdup(entry->url) : NULL;
    }
    load_destroy(load);
    if (url) {
        start_network(browser, tab, url, 1, PLATFORM_KEEP_SCROLL, NULL, 0);
        free(url);
    }
}

static void advance(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    if (load->phase == PHASE_SUBRESOURCES) {
        int ready = load->sheets_pending == 0 && (load->progressive || load->scripts_pending == 0);
        if (ready)
            show(browser, tab, load);
    }
    if (load->phase == PHASE_SHOWN && load->scripts_pending == 0)
        run_pending_scripts(browser, tab, load);
    finish_if_done(browser, tab, load);
}

// ---- frames ----------------------------------------------------------------------------------------------

static void frame_advance(Browser *browser, BrowserTab *tab, PageLoad *load)
{
    if (load->phase != PHASE_SUBRESOURCES || load->sheets_pending > 0 || load->scripts_pending > 0)
        return;
    // Sheets go to the document nobody owns yet, in order; then the frame takes it.
    for (uint32_t ordinal = 0; load->document && ordinal < load->sheet_count; ordinal++) {
        LoadSheet *sheet = &load->sheets[ordinal];
        LoadSheet *fetched = &load->sheets[sheet->source];
        if (sheet->url && sheet->handed && fetched->text)
            style_set_link_sheet(load->document, ordinal, fetched->text, fetched->length);
    }
    Document *document = load->document;
    load->document = NULL;
    load->phase = PHASE_DONE;
    if (document && tab->js && js_tab_frame_navigate(tab->js, load->frame, document, load->final_url) == 0) {
        for (uint32_t ordinal = 0; ordinal < load->script_count; ordinal++) {
            LoadScript *script = &load->scripts[ordinal];
            if (!script->source) {
                char line[2400];
                snprintf(line, sizeof line, "[frame script not loaded: %s: %s]", script->name, script->failure ? script->failure : "");
                note(tab, line);
                continue;
            }
            if (script->module)
                js_tab_frame_run_module(tab->js, load->frame, script->source, script->source_length, script->name);
            else
                js_tab_frame_run_script(tab->js, load->frame, script->source, script->source_length, script->name);
        }
        js_tab_frame_dispatch_loaded(tab->js, load->frame);
    }
    tab_after_script(browser, tab);
    PageLoad **link = &tab->frame_loads;
    while (*link && *link != load)
        link = &(*link)->next;
    if (*link)
        *link = load->next;
    load_destroy(load);
}

void load_frame(Browser *browser, BrowserTab *tab, uint64_t frame, const char *url, size_t length)
{
    char *copy = arena_push(browser->scratch, length + 1);
    if (!copy)
        return;
    memcpy(copy, url, length);
    copy[length] = 0;
    // A newer navigation of the same frame replaces a load still in flight, as the main
    // document's does: its answers then find no load and are dropped (#124: YouTube's iframe
    // API sets the embed's src a second time, with &playsinline=1, before the first answers).
    PageLoad **link = &tab->frame_loads;
    while (*link) {
        PageLoad *older = *link;
        if (older->frame == frame) {
            *link = older->next;
            load_destroy(older);
        } else {
            link = &older->next;
        }
    }
    PageLoad *load = load_create(browser, tab, LOAD_FRAME, copy);
    if (!load)
        return;
    load->frame = frame;
    load->frame_serial = ++tab->frame_load_serial;
    load->next = tab->frame_loads;
    tab->frame_loads = load;
    FetchSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.owner = OWNER_FRAME_DOCUMENT;
    spec.destination = DESTINATION_DOCUMENT;
    spec.send_cookies = 1;
    spec.tab = tab->id;
    spec.generation = load->generation;
    spec.frame = frame;
    spec.version = load->frame_serial;
    spec.url = load->url;
    spec.accept = accept_document(browser);
    if (fetch_start(browser, &spec) == 0) {
        tab->frame_loads = load->next;
        load_destroy(load);
    }
}

static PageLoad *frame_load_of(BrowserTab *tab, uint64_t frame, uint32_t generation, uint32_t serial)
{
    for (PageLoad *load = tab->frame_loads; load; load = load->next) {
        if (load->frame == frame && load->generation == generation && load->frame_serial == serial)
            return load;
    }
    return NULL;
}

// ---- the document's answer ---------------------------------------------------------------------------------

static char *message_html(PageLoad *load, const char *heading, const char *detail, size_t *length)
{
    Arena *arena = load->arena;
    char *heading_text = html_escape(arena, heading, strlen(heading));
    char *detail_text = html_escape(arena, detail, strlen(detail));
    if (!heading_text || !detail_text)
        return NULL;
    size_t breaks = 0;
    for (const char *at = detail_text; *at; at++)
        breaks += *at == '\n';
    size_t capacity = 64 + 2 * strlen(heading_text) + strlen(detail_text) + breaks * 4;
    char *html = arena_push(arena, capacity);
    if (!html)
        return NULL;
    size_t written = (size_t)snprintf(html, capacity, "<!doctype html><title>%s</title><h2>%s</h2><p>", heading_text, heading_text);
    for (const char *at = detail_text; *at; at++) {
        if (*at == '\n') {
            memcpy(html + written, "<br>", 4);
            written += 4;
        } else {
            html[written++] = *at;
        }
    }
    memcpy(html + written, "</p>", 5);
    written += 4;
    *length = written;
    return html;
}

// The body as UTF-8: the Content-Type charset, else (HTML) the <meta> sniff, else UTF-8.
static void decode_body(Browser *browser, PageLoad *load, const FetchAnswer *answer, int sniff_meta, const char **text, size_t *length)
{
    TextCharset charset;
    size_t type_length = 0;
    const char *type = fetch_header_value(answer->headers, answer->headers_length, "content-type", &type_length);
    int found = type && text_charset_from_content_type(type, type_length, &charset) == 0;
    if (!found && sniff_meta)
        text_charset_from_meta(answer->body, answer->body_length, &charset);
    else if (!found)
        text_charset_from_label("utf-8", 5, &charset);
    *text = text_decode(load->arena, &charset, answer->body ? answer->body : (const uint8_t *)"", answer->body_length, 0, length,
                        browser->platform.decode_text, browser->platform.context);
    if (!*text) {
        *text = "";
        *length = 0;
    }
}

static int is_xhtml(const FetchAnswer *answer)
{
    size_t length = 0;
    const char *type = fetch_header_value(answer->headers, answer->headers_length, "content-type", &length);
    return type && length >= 21 && strncasecmp(type, "application/xhtml+xml", 21) == 0;
}

static int blank(const char *text, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        if ((unsigned char)text[index] > 0x20)
            return 0;
    }
    return 1;
}

static void document_answer(Browser *browser, BrowserTab *tab, PageLoad *load, const FetchAnswer *answer)
{
    load->fetch_started = answer->started_ms;
    load->response_started = answer->response_ms;
    load->response_ended = answer->ended_ms;
    load->status = answer->status;
    load->final_url = load_copy(load, answer->final_url, strlen(answer->final_url));
    load->base_url = load->final_url;
    // Every Server-Timing line, in order, joined into one list value (RFC 9110 5.3). The answer's
    // header block is only valid during this call, hence the copy; js_tab_set_server_timing keeps
    // 1023 bytes, so a longer list is cut here too.
    {
        char joined[1024];
        size_t joined_length = 0;
        const char *line = answer->headers;
        const char *headers_end = answer->headers ? answer->headers + answer->headers_length : NULL;
        while (line && line < headers_end) {
            const char *line_end = memchr(line, '\n', (size_t)(headers_end - line));
            size_t line_length = line_end ? (size_t)(line_end - line) : (size_t)(headers_end - line);
            if (line_length > 14 && strncasecmp(line, "server-timing:", 14) == 0) {
                const char *value = line + 14;
                size_t value_length = line_length - 14;
                while (value_length > 0 && (*value == ' ' || *value == '\t')) {
                    value++;
                    value_length--;
                }
                while (value_length > 0 && (value[value_length - 1] == '\r' || value[value_length - 1] == ' '))
                    value_length--;
                size_t separator_length = joined_length ? 2 : 0;
                if (value_length > 0 && joined_length + separator_length + value_length < sizeof joined) {
                    memcpy(joined + joined_length, ", ", separator_length);
                    memcpy(joined + joined_length + separator_length, value, value_length);
                    joined_length += separator_length + value_length;
                }
            }
            line = line_end ? line_end + 1 : headers_end;
        }
        load->server_timing = joined_length ? load_copy(load, joined, joined_length) : NULL;
    }
    tab_progress(browser, tab, load->generation, 0.25f);
    // Error log entries carry the tab's id; C's own entries (JS errors) do the same.
    if (answer->error) {
        error_log_add(ERROR_NETWORK, tab->id, load->url, strlen(load->url), answer->error, strlen(answer->error), NULL, 0);
    } else if (answer->status >= 400) {
        char message[32];
        snprintf(message, sizeof message, "HTTP %d", answer->status);
        error_log_add(ERROR_HTTP_STATUS, tab->id, load->final_url, strlen(load->final_url), message, strlen(message), NULL, 0);
    }
    if (load->shown_stored && (answer->error || answer->status >= 400)) {
        // Keep the stored copy on screen and say why it is not fresh.
        char reason[600];
        if (answer->error)
            snprintf(reason, sizeof reason, "%s", answer->error);
        else
            snprintf(reason, sizeof reason, "HTTP %d", answer->status);
        const char *old = tab->status ? tab->status : "";
        const char *updating = strstr(old, "updating\xE2\x80\xA6");
        if (updating) {
            char text[800];
            snprintf(text, sizeof text, "%.*scould not update: %s", (int)(updating - old), old, reason);
            tab_set_text(tab, &tab->status, text, strlen(text));
        }
        browser_mark_chrome(browser);
        tab->load = NULL;
        load_destroy(load);
        return;
    }
    if (answer->error) {
        char detail[2400];
        snprintf(detail, sizeof detail, "%s\n%s", load->url, answer->error);
        load->html = message_html(load, "Could not load this page", detail, &load->html_length);
        load->error = load_copy(load, answer->error, strlen(answer->error));
        load->final_url = load->url;
        load->base_url = load->url;
    } else {
        const char *text = NULL;
        size_t length = 0;
        decode_body(browser, load, answer, 1, &text, &length);
        if (answer->status >= 400 && blank(text, length)) {
            char heading[32];
            snprintf(heading, sizeof heading, "HTTP %d", answer->status);
            load->html = message_html(load, heading, load->final_url, &load->html_length);
        } else {
            load->html = text;
            load->html_length = length;
            load->xhtml = (uint8_t)is_xhtml(answer);
            // A POST's answer is not what a GET of the same URL returns: never stored.
            load->store = answer->status < 400 && !load->post_body;
        }
    }
    if (!load->html || parse(browser, load) != 0) {
        tab->load = NULL;
        load_destroy(load);
        return;
    }
    if (load->store && browser->store_ready && browser->writer_started) {
        StoredPage page = {load->final_url, (uint32_t)strlen(load->final_url), load->final_url, (uint32_t)strlen(load->final_url),
                           load->title, (uint32_t)strlen(load->title), load->html, (uint32_t)load->html_length, browser_wall(browser)};
        // Encoded here, written by the writer thread: the fsync is off the path to first paint
        // (m18 paid it there, up to 19.5 ms on google-signin: PROGRESS.md "#67").
        page_store_save(&browser->store, &browser->writer, &page);
    }
    load->phase = PHASE_SUBRESOURCES;
    if (!load->error) {
        tab_progress(browser, tab, load->generation, 0.3f);
        prepare_subresources(browser, load);
    }
    advance(browser, tab, load);
}

static void frame_document_answer(Browser *browser, BrowserTab *tab, PageLoad *load, const FetchAnswer *answer)
{
    (void)tab;
    load->final_url = load_copy(load, answer->final_url, strlen(answer->final_url));
    load->base_url = load->final_url;
    const char *text = "";
    size_t length = 0;
    if (!answer->error)
        decode_body(browser, load, answer, 1, &text, &length);
    load->html = text;
    load->html_length = length;
    load->xhtml = (uint8_t)(!answer->error && is_xhtml(answer));
    if (parse(browser, load) != 0) {
        load->phase = PHASE_SUBRESOURCES;
        frame_advance(browser, tab, load);
        return;
    }
    load->phase = PHASE_SUBRESOURCES;
    prepare_subresources(browser, load);
    frame_advance(browser, tab, load);
}

static void sheet_answer(Browser *browser, BrowserTab *tab, PageLoad *load, uint32_t ordinal, const FetchAnswer *answer)
{
    if (ordinal >= load->sheet_count)
        return;
    LoadSheet *sheet = &load->sheets[ordinal];
    if (!sheet->pending)
        return;
    sheet->pending = 0;
    load->sheets_pending--;
    load->sheets_in_flight--;
    char line[2400];
    if (answer->error) {
        // Page.fetchStylesheets noted getMessage() only: no class name.
        const char *message = strstr(answer->error, ": ");
        snprintf(line, sizeof line, "%s: %s", sheet->href, message ? message + 2 : answer->error);
        sheet->failure = load_copy(load, line, strlen(line));
    } else if (answer->status >= 400) {
        snprintf(line, sizeof line, "%s: HTTP %d", sheet->href, answer->status);
        sheet->failure = load_copy(load, line, strlen(line));
    } else {
        // As received: the CSS parser reads UTF-8, and m18 handed the bytes over undecoded too.
        sheet->text = load_copy(load, (const char *)answer->body, answer->body_length);
        sheet->length = answer->body_length;
    }
    if (!is_frame(load)) {
        uint32_t fetches = 0;
        uint32_t done = 0;
        for (uint32_t index = 0; index < load->sheet_count; index++) {
            fetches += load->sheets[index].fetch;
            done += load->sheets[index].fetch && !load->sheets[index].pending;
        }
        float total = fetches > 0 ? (float)fetches : 1.0f;
        float fraction = done / total;
        tab_progress(browser, tab, load->generation, 0.3f + 0.45f * (fraction < 1 ? fraction : 1));
    }
    start_sheets(browser, load);
}

// Fetch's "should response to request be blocked due to MIME type?" and "... due to nosniff?"
// for a script destination: NULL to run it, else why not. A server's answer is untrusted
// input, hence the name of its own (#113 (7): doubleclick's output=html ad documents, sent
// with nosniff, ran as script and threw "unexpected token '<'"). Without nosniff an HTML or
// text/plain answer still runs, as the standard says; browsers' ORB, which also stops
// cross-origin HTML, is not modelled.
static const char *script_blocked_by_type(const FetchAnswer *answer)
{
    static const char *const javascript[] = {
        "application/ecmascript", "application/javascript", "application/x-ecmascript", "application/x-javascript", "text/ecmascript",
        "text/javascript", "text/javascript1.0", "text/javascript1.1", "text/javascript1.2", "text/javascript1.3", "text/javascript1.4",
        "text/javascript1.5", "text/jscript", "text/livescript", "text/x-ecmascript", "text/x-javascript",
    };
    size_t type_length = 0;
    const char *type = fetch_header_value(answer->headers, answer->headers_length, "content-type", &type_length);
    size_t essence = 0;
    while (type && essence < type_length && type[essence] != ';')
        essence++;
    while (essence > 0 && (type[essence - 1] == ' ' || type[essence - 1] == '\t'))
        essence--;
    if (type && ((essence > 6 && strncasecmp(type, "audio/", 6) == 0) || (essence > 6 && strncasecmp(type, "image/", 6) == 0) ||
                 (essence > 6 && strncasecmp(type, "video/", 6) == 0) || (essence == 8 && strncasecmp(type, "text/csv", 8) == 0)))
        return "blocked: a script cannot be of this MIME type";
    // nosniff: the first comma-separated value of the header, whitespace trimmed.
    size_t options_length = 0;
    const char *options = fetch_header_value(answer->headers, answer->headers_length, "x-content-type-options", &options_length);
    size_t first = 0;
    while (options && first < options_length && options[first] != ',')
        first++;
    while (first > 0 && (options[first - 1] == ' ' || options[first - 1] == '\t'))
        first--;
    if (!options || first != 7 || strncasecmp(options, "nosniff", 7) != 0)
        return NULL;
    for (size_t index = 0; type && index < sizeof javascript / sizeof javascript[0]; index++) {
        if (strlen(javascript[index]) == essence && strncasecmp(type, javascript[index], essence) == 0)
            return NULL;
    }
    return "blocked: X-Content-Type-Options nosniff and not a JavaScript MIME type";
}

static void script_answer(Browser *browser, PageLoad *load, uint32_t ordinal, const FetchAnswer *answer)
{
    if (ordinal >= load->script_count)
        return;
    LoadScript *script = &load->scripts[ordinal];
    if (!script->pending)
        return;
    script->pending = 0;
    load->scripts_pending--;
    load->scripts_in_flight--;
    char line[600];
    const char *blocked = NULL;
    if (answer->error) {
        script->failure = load_copy(load, answer->error, strlen(answer->error));
    } else if (answer->status >= 400) {
        snprintf(line, sizeof line, "IOException: HTTP %d", answer->status);
        script->failure = load_copy(load, line, strlen(line));
    } else if ((blocked = script_blocked_by_type(answer)) != NULL) {
        script->failure = load_copy(load, blocked, strlen(blocked));
    } else {
        const char *text = NULL;
        size_t length = 0;
        decode_body(browser, load, answer, 0, &text, &length);
        script->source = text;
        script->source_length = length;
    }
    start_scripts(browser, load);
}

void load_answer(Browser *browser, FetchSlot *slot, const FetchAnswer *answer)
{
    BrowserTab *tab = browser_find_tab(browser, slot->tab);
    if (!tab || slot->generation != tab->load_generation)
        return;
    if (slot->owner == OWNER_FRAME_DOCUMENT || slot->owner == OWNER_FRAME_SHEET || slot->owner == OWNER_FRAME_SCRIPT) {
        PageLoad *load = frame_load_of(tab, slot->frame, slot->generation, slot->version);
        if (!load)
            return;
        if (slot->owner == OWNER_FRAME_DOCUMENT) {
            frame_document_answer(browser, tab, load, answer);
            return;
        }
        if (slot->owner == OWNER_FRAME_SHEET)
            sheet_answer(browser, tab, load, slot->index, answer);
        else
            script_answer(browser, load, slot->index, answer);
        frame_advance(browser, tab, load);
        return;
    }
    PageLoad *load = tab->load;
    if (!load || load->generation != slot->generation)
        return;
    if (slot->owner == OWNER_DOCUMENT) {
        if (load->phase == PHASE_DOCUMENT)
            document_answer(browser, tab, load, answer);
        return;
    }
    if (slot->owner == OWNER_SHEET)
        sheet_answer(browser, tab, load, slot->index, answer);
    else
        script_answer(browser, load, slot->index, answer);
    advance(browser, tab, load);
}

// ---- navigation ------------------------------------------------------------------------------------------------

static void start_network(Browser *browser, BrowserTab *tab, const char *url, int shown_stored, int32_t scroll_y, const uint8_t *post_body,
                          size_t post_length)
{
    PageLoad *load = load_create(browser, tab, LOAD_NETWORK, url);
    if (!load)
        return;
    load->shown_stored = (uint8_t)shown_stored;
    // Progressive first paint for a fresh navigation: shown once its HTML and sheets are in
    // (render-blocking, as in every browser), scripts run when they arrive. A load replacing
    // a stored copy waits for everything instead (the copy is on screen meanwhile).
    load->progressive = (uint8_t)!shown_stored;
    load->scroll_y = scroll_y;
    if (post_body) {
        uint8_t *copy = arena_push(load->arena, post_length + 1);
        if (copy)
            memcpy(copy, post_body, post_length);
        load->post_body = copy;
        load->post_body_length = post_length;
    }
    tab->load = load;
    FetchSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.owner = OWNER_DOCUMENT;
    spec.destination = DESTINATION_DOCUMENT;
    spec.send_cookies = 1;
    spec.stream = 1;  // #134: a download is known at the head and goes to a file from there
    spec.tab = tab->id;
    spec.generation = load->generation;
    spec.url = load->url;
    spec.accept = accept_document(browser);
    spec.body = load->post_body;
    spec.body_length = load->post_body_length;
    if (fetch_start(browser, &spec) == 0) {
        tab->load = NULL;
        load_destroy(load);
    }
}

// An about: page (#84): generated from the core's own state, no request, no platform call.
// A navigation like any other (history, session, the URL bar), never put in the page store.
static void start_about(Browser *browser, BrowserTab *tab, const char *url, int32_t scroll_y)
{
    PageLoad *load = load_create(browser, tab, LOAD_NETWORK, url);
    if (!load)
        return;
    load->scroll_y = scroll_y;
    load->status = 200;
    char *resolved = NULL;
    load->html = about_page(browser, tab, load->arena, url, &load->html_length, &resolved);
    if (resolved) {
        load->final_url = resolved;
        load->base_url = resolved;
    }
    // The one place an about:config page is made: show() hands its forms the settings.
    load->about_config = (uint8_t)about_is_config(load->final_url);
    tab->load = load;
    if (!load->html || parse(browser, load) != 0) {
        tab->load = NULL;
        load_destroy(load);
        return;
    }
    load->phase = PHASE_SUBRESOURCES;
    prepare_subresources(browser, load);
    advance(browser, tab, load);
}

void load_navigate(Browser *browser, BrowserTab *tab, const char *url, int kind, const uint8_t *post_body, size_t post_length)
{
    if (tab == browser_active(browser) && tab_current(tab) && tab->loaded && !tab->loading)
        tab_current(tab)->scroll_y = (int32_t)(browser->scroll_y + 0.5f);
    if (!tab->loading) {
        tab->stop_index = tab->history_index;
        tab->stop_pushed = 0;
    }
    if (kind == NAVIGATE_NEW) {
        tab_history_trim_forward(tab);
        HistoryEntry *current = tab_current(tab);
        if (!current || strcmp(current->url, url) != 0) {
            tab_history_push(tab, url, strlen(url), "", 0);
            tab->stop_pushed = 1;
        } else
            current->scroll_y = 0;  // the same URL again is a reload from the top
    } else if (kind == NAVIGATE_BACK) {
        tab->history_index--;
    } else if (kind == NAVIGATE_FORWARD) {
        tab->history_index++;
    } else if (kind == NAVIGATE_REPLACE) {
        HistoryEntry *current = tab_current(tab);
        if (!current) {
            tab_history_push(tab, url, strlen(url), "", 0);
        } else {
            char *copy = strdup(url);
            if (copy) {
                tab_set_text(tab, &current->url, copy, strlen(copy));
                free(copy);
            }
            tab_set_text(tab, &current->title, "", 0);
            current->scroll_y = 0;
        }
    }
    HistoryEntry *entry = tab_current(tab);
    if (!entry || !entry->url)
        return;
    // The entry's URL survives the cancellations below (it is in the tab arena).
    char *target = strdup(entry->url);
    if (!target)
        return;
    browser_record_navigation(browser, target);
    int32_t scroll_y = entry->scroll_y;
    int stored_first = kind == NAVIGATE_BACK || kind == NAVIGATE_FORWARD || kind == NAVIGATE_RESTORE;
    tab_set_text(tab, &tab->title, entry->title ? entry->title : "", entry->title ? strlen(entry->title) : 0);
    tab->loading = 1;
    tab->loaded = 1;
    tab_set_text(tab, &tab->status, "", 0);
    load_cancel_all(browser, tab);
    tab->load_generation++;
    tab->progress = 0.05f;
    tab->scripts_pending = 0;
    tab->navigation_started_ms = browser_now(browser);
    browser_mark_session(browser);
    if (url_is_about(target, strlen(target))) {
        start_about(browser, tab, target, scroll_y);
        free(target);
        return;
    }
    if (stored_first && browser->store_ready) {
        PageLoad *load = load_create(browser, tab, LOAD_STORED, target);
        StoredPage stored;
        if (load && page_store_load(&browser->store, load->arena, target, &stored) == 0) {
            load->final_url = (char *)stored.final_url;
            load->base_url = load->final_url;
            load->html = stored.html;
            load->html_length = stored.html_length;
            load->status = 200;
            load->fetched_at = stored.fetched_at;
            load->scroll_y = scroll_y;
            tab->load = load;
            if (parse(browser, load) == 0) {
                load->phase = PHASE_SUBRESOURCES;
                prepare_subresources(browser, load);
                advance(browser, tab, load);
                free(target);
                return;
            }
            tab->load = NULL;
        }
        load_destroy(load);
    }
    start_network(browser, tab, target, 0, scroll_y, post_body, post_length);
    free(target);
}
