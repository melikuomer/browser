// Panels (#104): the rows each source writes, the table's window, the panel tree derived from
// config (and its nil cases), and panels end to end on the host platform: panel.add and
// panel.close, a closed tab's "gone" row, input, and the refresh that must never touch the page.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "browser.h"
#include "browser_internal.h"
#include "check.h"
#include "error_log.h"
#include "host_platform.h"
#include "layout.h"
#include "panels.h"

static const char *fixtures;
static char *prelude;
static size_t prelude_length;
static BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
static uint32_t module_count;

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    if (bytes) {
        bytes[size] = 0;
        *length = (size_t)size;
    }
    return bytes;
}

// #107: the next start() is the phone's (BrowserConfig.phone_layout).
static int start_phone;

static Browser *start(HostPlatform *host, const char *files_directory, int panels)
{
    host_platform_init(host, 1);
    host->panels_enabled = panels;
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = host_platform_interface(host);
    config.files_directory = files_directory;
    config.engine_id = "test-panels";
    config.user_agent = "Mozilla/5.0 (Linux; Android 16; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
    config.accept_language = "en-US,en;q=0.9";
    config.prelude = prelude;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = module_count;
    config.open_tab = 1;
    config.viewport_width = 412;
    config.viewport_height = 780;
    config.device_pixel_ratio = 1;
    config.phone_layout = start_phone;
    Browser *browser = browser_create(&config);
    host->browser = browser;
    char map[1024];
    const char *maps[] = {"hackernews", "example"};
    for (int index = 0; index < 2; index++) {
        snprintf(map, sizeof map, "%s/loads/%s.map", fixtures, maps[index]);
        host_platform_load_map(host, map, fixtures);
    }
    return browser;
}

static void stop(HostPlatform *host)
{
    browser_destroy(host->browser);
    host_platform_destroy(host);
}

static void typed(HostPlatform *host, const char *text)
{
    browser_post_command(host->browser, "navigate", text, strlen(text));
    host_run_until_loaded(host, 10000);
}

static void command(HostPlatform *host, const char *name, const char *argument)
{
    browser_post_command(host->browser, name, argument, strlen(argument));
    host_run_for(host, 50);
}

// Every row of source for tab, as an about: page asks (every child wanted), into arena.
static void all_rows(Browser *browser, const char *source, uint32_t tab, Arena *arena, RowSink *sink)
{
    arena_reset(arena);
    panels_rows(browser, source_find(source, strlen(source)), tab, NODE_NONE, "", NULL, arena, 0, 20000, sink);
}

static const Row *find_row(const RowSink *sink, const char *name)
{
    for (uint32_t index = 0; index < sink->count; index++) {
        if (strcmp(sink->rows[index].name, name) == 0)
            return &sink->rows[index];
    }
    return NULL;
}

static const Row *find_row_prefix(const RowSink *sink, const char *prefix)
{
    for (uint32_t index = 0; index < sink->count; index++) {
        if (strncmp(sink->rows[index].name, prefix, strlen(prefix)) == 0)
            return &sink->rows[index];
    }
    return NULL;
}

// The text items of a display list, joined with newlines.
static void list_texts(const char *list, size_t length, char *output, size_t capacity)
{
    size_t used = 0;
    output[0] = 0;
    if (!list || length < 16)
        return;
    uint32_t count;
    memcpy(&count, list + 4, 4);
    size_t at = 16;
    for (uint32_t index = 0; index < count && at + 8 <= length; index++) {
        uint32_t kind;
        memcpy(&kind, list + at, 4);
        size_t size = 0;
        uint32_t bytes = 0;
        if (kind == DISPLAY_TEXT) {
            memcpy(&bytes, list + at + 24, 4);
            size = 28 + ((bytes + 3u) & ~3u);
            if (used + bytes + 2 < capacity) {
                memcpy(output + used, list + at + 28, bytes);
                used += bytes;
                output[used++] = '\n';
                output[used] = 0;
            }
        } else if (kind == DISPLAY_RECT) {
            size = 28;
        } else if (kind == DISPLAY_CLIP_PUSH) {
            size = 20;
        } else if (kind == DISPLAY_CLIP_POP) {
            size = 8;
        } else {
            break;  // the table writes nothing else
        }
        at += size;
    }
}

static const HostPanel *host_panel_with(const HostPlatform *host, const char *text)
{
    static char texts[65536];
    for (uint32_t index = 0; index < host->panel_count; index++) {
        list_texts(host->panels[index].list, host->panels[index].length, texts, sizeof texts);
        if (strstr(texts, text))
            return &host->panels[index];
    }
    return NULL;
}

// ---- rows per source --------------------------------------------------------------------------------

static void source_cases(void)
{
    HostPlatform host;
    Browser *browser = start(&host, NULL, 0);
    typed(&host, "news.ycombinator.com");
    uint32_t inspected = browser_active_tab(browser);
    const char *probe = "console.error('panels-log-probe'); document.getElementsByTagName('*').length";
    JsResult result = browser_evaluate(browser, inspected, probe, strlen(probe), "<t>");
    long elements = result.text ? atol(result.text) : -1;
    js_result_free(&result);
    Arena *arena = arena_create(1 << 20);
    RowSink sink;
    char detail[512];

    // Every source writes rows for a tab that shows a page, and none is a gone row.
    for (uint32_t index = 0; index < source_count; index++) {
        all_rows(browser, source_table[index].name, inspected, arena, &sink);
        int gone = sink.count > 0 && sink.rows[0].kind == ROW_GONE;
        snprintf(detail, sizeof detail, "%s: %u rows of %u, first '%s'", source_table[index].name, sink.count, sink.total,
                 sink.count ? sink.rows[0].name : "");
        char name[96];
        snprintf(name, sizeof name, "rows_%s", source_table[index].name);
        check(sink.total > 0 && sink.count == sink.total && !gone && !sink.out_of_memory, name, detail);
    }

    all_rows(browser, "tab.dom", inspected, arena, &sink);
    const Row *row = find_row(&sink, "elements");
    snprintf(detail, sizeof detail, "row says %s, the page has %ld", row ? row->value : "(none)", elements);
    check(row && atol(row->value) == elements && elements > 100, "dom_counts_match_the_page", detail);
    row = find_row_prefix(&sink, "<body");
    check(row && (row->flags & ROW_HAS_CHILDREN) && strstr(row->value, "block") && row->link && strstr(row->link, "about:dom?tab="), "dom_body_row",
          row ? row->value : "(no <body> row)");

    all_rows(browser, "tab.log", inspected, arena, &sink);
    int logged = 0;
    for (uint32_t index = 0; index < sink.count; index++)
        logged |= strstr(sink.rows[index].value, "panels-log-probe") != NULL && (sink.rows[index].flags & ROW_MINE);
    check(logged, "log_row_for_the_probe_is_mine", NULL);

    all_rows(browser, "tab.media", inspected, arena, &sink);
    check(find_row(&sink, "The page has no media element.") != NULL, "media_none_said", NULL);

    all_rows(browser, "sources", inspected, arena, &sink);
    int every = 1;
    for (uint32_t index = 0; index < source_count; index++)
        every &= find_row(&sink, source_table[index].name) != NULL;
    check(every, "sources_lists_every_source", NULL);

    all_rows(browser, "config", inspected, arena, &sink);
    row = find_row(&sink, "javascript");
    check(row && strcmp(row->value, "on") == 0 && (row->flags & ROW_HAS_CHILDREN), "config_key_row", row ? row->value : "(none)");
    int edits = 0;
    for (uint32_t index = 0; index < sink.count; index++)
        edits += sink.rows[index].kind == ROW_EDIT && sink.rows[index].edit != NULL;
    check(edits >= CONFIG_KEY_COUNT, "config_edit_rows_carry_slots", NULL);
    // #106 (the owner's brief: the layout "shows in about:config"): not a settings key with edit
    // forms, its own group of the lines in effect, the panel.* commands being how it is edited.
    row = find_row(&sink, "layout");
    check(row && strncmp(row->value, "the default", 11) == 0 && row->edit == NULL, "config_shows_the_layout_group", row ? row->value : "(none)");

    // The gone rules: a tab id that names nothing, and the nil source.
    all_rows(browser, "tab.dom", 999, arena, &sink);
    check(sink.count == 1 && sink.rows[0].kind == ROW_GONE && strstr(sink.rows[0].name, "no tab 999"), "gone_tab_one_row",
          sink.count ? sink.rows[0].name : "(none)");
    arena_reset(arena);
    panels_rows(browser, -1, inspected, NODE_NONE, "", NULL, arena, 0, 100, &sink);
    check(sink.count == 1 && sink.rows[0].kind == ROW_GONE, "nil_source_one_row", NULL);
    all_rows(browser, "browser.tabs", 999, arena, &sink);
    check(sink.count >= 1 && sink.rows[0].kind != ROW_GONE, "browser_source_needs_no_tab", NULL);

    // ---- the window ----
    all_rows(browser, "tab.dom", inspected, arena, &sink);
    uint32_t total = sink.total;
    char *names = malloc(64 * 20);
    for (uint32_t index = 0; index < 20; index++)
        snprintf(names + index * 64, 64, "%s", sink.rows[100 + index].name);
    size_t full_bytes = arena->pushed_bytes;
    arena_reset(arena);
    panels_rows(browser, source_find("tab.dom", 7), inspected, NODE_NONE, "", NULL, arena, 100, 20, &sink);
    size_t window_bytes = arena->pushed_bytes;
    int same = sink.count == 20 && sink.total == total && sink.rows[0].index == 100;
    for (uint32_t index = 0; same && index < 20; index++)
        same = strcmp(sink.rows[index].name, names + index * 64) == 0;
    snprintf(detail, sizeof detail, "count %u total %u (of %u), first index %u", sink.count, sink.total, total, sink.count ? sink.rows[0].index : 0);
    check(same, "window_rows_match_the_whole_walk", detail);
    snprintf(detail, sizeof detail, "20-row window %zu B, the whole walk %zu B", window_bytes, full_bytes);
    check(window_bytes * 10 < full_bytes, "window_formats_only_its_rows", detail);
    free(names);

    // Collapsed rows are not part of a panel's walk; a toggle opens one, keyed so it survives.
    PanelState state;
    memset(&state, 0, sizeof state);
    state.panel = 1;
    arena_reset(arena);
    row_sink_begin(&sink, arena, 0, 4000, &state, 0);
    SourceContext context;
    memset(&context, 0, sizeof context);
    context.browser = browser;
    context.tab_id = inspected;
    context.tab = browser_find_tab(browser, inspected);
    context.node = NODE_NONE;
    context.filter = "";
    context.scratch = arena;
    source_rows(source_find("tab.dom", 7), &sink, &context);
    uint32_t collapsed_total = sink.total;
    const Row *closed = NULL;
    for (uint32_t index = 0; index < sink.count && !closed; index++) {
        if ((sink.rows[index].flags & ROW_HAS_CHILDREN) && !(sink.rows[index].flags & ROW_EXPANDED))
            closed = &sink.rows[index];
    }
    snprintf(detail, sizeof detail, "panel walk %u rows, page walk %u", collapsed_total, total);
    check(closed && collapsed_total < total, "collapsed_children_not_walked", detail);
    if (closed) {
        uint64_t key = closed->key;
        panel_state_toggle(&state, key);
        arena_reset(arena);
        row_sink_begin(&sink, arena, 0, 4000, &state, 0);
        source_rows(source_find("tab.dom", 7), &sink, &context);
        const Row *again = NULL;
        for (uint32_t index = 0; index < sink.count; index++) {
            if (sink.rows[index].key == key)
                again = &sink.rows[index];
        }
        check(again && (again->flags & ROW_EXPANDED) && sink.total > collapsed_total, "toggle_opens_by_key", NULL);
        panel_state_toggle(&state, key);
        check(state.toggled_count == 0, "toggle_twice_forgets", NULL);
    }
    arena_destroy(arena);
    stop(&host);
}

// ---- the tree from config ---------------------------------------------------------------------------

static ConfigTree *tree_of(const char *text, char *error, size_t capacity)
{
    return config_tree_parse(NULL, 0, text, strlen(text), 1, error, capacity);
}

static int32_t node_index_for_test(const PanelTree *tree, uint32_t id)
{
    for (uint32_t index = 0; index < tree->count; index++) {
        if (tree->nodes[index].id == id)
            return (int32_t)index;
    }
    return -1;
}

static void tree_cases(void)
{
    char error[300];
    char detail[300];
    Arena *arena = arena_create(64 * 1024);
    PanelTree tree;

    // #105: every usable layout places a toolbar (the URL field); here it tops the views' column.
    ConfigTree *config = tree_of("config 1\npanel 1 layout 0 split-x 1\npanel 2 layout 1 page 0.7\npanel 3 layout 1 split-y 0.3\n"
                                 "panel 6 layout 3 toolbar 40px\npanel 4 layout 3 view 0.5 tab.media active\npanel 5 layout 3 view 0.5 browser.memory 7\n",
                                 error, sizeof error);
    check(config != NULL, "layout_lines_parse", error);
    if (config) {
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        const PanelNode *page = tree.page >= 0 ? &tree.nodes[tree.page] : NULL;
        snprintf(detail, sizeof detail, "page %.0f,%.0f %.0fx%.0f", page ? page->x : -1, page ? page->y : -1, page ? page->width : -1,
                 page ? page->height : -1);
        check(tree.root >= 0 && page && page->x == 0 && page->width == 700 && page->height == 600, "page_rect_from_fractions", detail);
        const PanelNode *media = &tree.nodes[4];
        const PanelNode *memory = &tree.nodes[5];
        snprintf(detail, sizeof detail, "media %.0f,%.0f %.0fx%.0f src %d tab %u; memory %.0f,%.0f tab %u", media->x, media->y, media->width,
                 media->height, media->source, media->tab, memory->x, memory->y, memory->tab);
        check(media->x == 700 && media->y == 40 && media->width == 300 && media->height == 280 && memory->y == 320 && media->tab == 0 &&
                  memory->tab == 7 && media->source == source_find("tab.media", 9),
              "views_split_the_column", detail);
        size_t length = 0;
        char *text = config_tree_text(config, &length);
        check(text && strstr(text, "panel 4 layout 3 view 0.5 tab.media active\n") && strstr(text, "panel 1 layout 0 split-x 1\n"),
              "layout_lines_written_back", text);
        free(text);
        config_tree_release(config);
    }

    // Nil cases: what does not fit is left out; the page is never lost.
    config = tree_of("config 1\npanel 1 layout 0 split-x 1\npanel 2 layout 1 page 0.5\npanel 3 layout 9 view 0.5 tab.log\n"
                     "panel 4 layout 1 view 0.5 no.such.source\npanel 5 layout 2 view 0.5 tab.log\npanel 6 layout 1 toolbar 40px\n",
                     error, sizeof error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        check(tree.nodes[2].width == 0 && !tree.nodes[2].placed, "missing_parent_left_out", NULL);
        check(tree.nodes[3].width > 0 && tree.nodes[3].source == -1, "unknown_source_is_nil_not_dropped", NULL);
        check(tree.nodes[4].width == 0 && !tree.nodes[4].placed, "child_of_a_leaf_left_out", NULL);
        check(tree.page >= 0 && tree.nodes[tree.page].width == 480, "fractions_fill_after_nil", NULL);
        config_tree_release(config);
    }
    config = tree_of("config 1\npanel 1 layout 0 split-y 1\npanel 2 layout 1 view 1 tab.log\n", error, sizeof error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        check(tree.root < 0 && tree.page < 0, "no_page_falls_back_to_default", NULL);
        config_tree_release(config);
    }
    config = tree_of("config 1\nglobal images off\n", error, sizeof error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        check(tree.root < 0 && tree.count == 0, "no_layout_is_default", NULL);
        config_tree_release(config);
    }
    config = tree_of("config 1\npanel 1 layout 0 split-x 1\npanel 2 layout 1 page 1\n", error, sizeof error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        check(tree.root < 0 && tree.toolbar < 0, "no_toolbar_falls_back_to_default", NULL);
        config_tree_release(config);
    }

    // #105: sizes. Fixed px first, then the shares divide the rest; a share under its floor gets
    // the floor; a closed console gives its extent to its siblings.
    config = tree_of("config 1\npanel 1 layout 0 split-y 1\npanel 2 layout 1 toolbar 40px\npanel 3 layout 1 page 1\n"
                     "panel 4 layout 1 console 0.4,140px\n",
                     error, sizeof error);
    check(config != NULL, "size_forms_parse", error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 1, &tree);
        const PanelNode *page = &tree.nodes[2];
        const PanelNode *console = &tree.nodes[3];
        snprintf(detail, sizeof detail, "toolbar %.1f; page %.1f,%.1f; console %.1f,%.1f", tree.nodes[1].height, page->y, page->height, console->y,
                 console->height);
        check(tree.nodes[1].height == 40 && page->y == 40 && page->height == 400 && console->y == 440 && console->height == 160,
              "px_first_then_shares", detail);
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 300, 1, &tree);
        snprintf(detail, sizeof detail, "page %.1f; console %.1f,%.1f", tree.nodes[2].height, tree.nodes[3].y, tree.nodes[3].height);
        check(tree.nodes[2].height == 120 && tree.nodes[3].height == 140 && tree.nodes[3].y == 160, "share_floor_holds", detail);
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 300, 0, &tree);
        snprintf(detail, sizeof detail, "page %.1f; console %.1f", tree.nodes[2].height, tree.nodes[3].height);
        check(tree.nodes[2].height == 260 && tree.nodes[3].height == 0 && tree.console == 3, "closed_console_gives_its_extent", detail);
        size_t length = 0;
        char *text = config_tree_text(config, &length);
        check(text && strstr(text, "panel 2 layout 1 toolbar 40px\n") && strstr(text, "panel 4 layout 1 console 0.4,140px\n"), "sizes_written_back",
              text);
        free(text);
        char size[48];
        panel_size_text(&tree.nodes[3], size, sizeof size);
        check(strcmp(size, "0.4,140px") == 0, "size_text_round_trips", size);
        config_tree_release(config);
    }

    // #105: the shipped layout under the user's lines. A user line replaces the shipped line with
    // its id in that line's place (a taller tab strip stays on top); a layout that loses the
    // toolbar or the page falls back to the shipped one; a second toolbar stays empty.
    const char *users[] = {"config 1\npanel 3 layout 2 tabs 50px\n", "config 1\npanel 4 layout 99 toolbar 40px\n",
                           "config 1\npanel 7 layout 2 toolbar 40px\n"};
    for (uint32_t which = 0; which < 3; which++) {
        config = config_tree_parse(config_shipped, strlen(config_shipped), users[which], strlen(users[which]), 1, error, sizeof error);
        if (!config) {
            check(0, "shipped_with_user_parses", error);
            continue;
        }
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        const PanelNode *tabs = tree.tabs >= 0 ? &tree.nodes[tree.tabs] : NULL;
        const PanelNode *toolbar = tree.toolbar >= 0 ? &tree.nodes[tree.toolbar] : NULL;
        const PanelNode *page = tree.page >= 0 ? &tree.nodes[tree.page] : NULL;
        snprintf(detail, sizeof detail, "fallback %u; tabs %.0f+%.0f toolbar id %u %.0f+%.0f page %.0f+%.0f", tree.fallback, tabs ? tabs->y : -1,
                 tabs ? tabs->height : -1, toolbar ? toolbar->id : 0, toolbar ? toolbar->y : -1, toolbar ? toolbar->height : -1, page ? page->y : -1,
                 page ? page->height : -1);
        if (which == 0)
            check(!tree.fallback && tabs && tabs->y == 0 && tabs->height == 50 && toolbar && toolbar->y == 50 && page && page->y == 90,
                  "user_line_replaces_shipped_in_place", detail);
        else if (which == 1)
            check(tree.fallback && toolbar && toolbar->y == 34 && page && page->y == 74, "lost_toolbar_falls_back_to_shipped", detail);
        else {
            int32_t second = node_index_for_test(&tree, 7);
            check(!tree.fallback && toolbar && toolbar->id == 4 && second >= 0 && tree.nodes[second].height == 0 && page && page->height == 600 - 74,
                  "second_toolbar_stays_empty", detail);
        }
        config_tree_release(config);
    }

    // #106: a stack shows the child its line names (else its first) in its whole rect; the
    // others are placed with no room. A stack holding something else than views leaves it out.
    config = tree_of("config 1\npanel 1 layout 0 split-y 1\npanel 2 layout 1 toolbar 40px\npanel 3 layout 1 split-x 1\npanel 4 layout 3 page 0.5\n"
                     "panel 5 layout 3 stack 0.5 7\npanel 6 layout 5 view 1 tab.log\npanel 7 layout 5 view 1 tab.media\npanel 8 layout 5 page 1\n",
                     error, sizeof error);
    check(config != NULL, "stack_line_parses", error);
    if (config) {
        arena_reset(arena);
        panel_tree_from_config(config, arena, 1000, 600, 0, &tree);
        const PanelNode *log_view = &tree.nodes[node_index_for_test(&tree, 6)];
        const PanelNode *media = &tree.nodes[node_index_for_test(&tree, 7)];
        const PanelNode *page = &tree.nodes[node_index_for_test(&tree, 8)];
        snprintf(detail, sizeof detail, "log %.0fx%.0f stacked %u; media %.0f,%.0f %.0fx%.0f; page in stack placed %u; problems: %s", log_view->width,
                 log_view->height, log_view->stacked, media->x, media->y, media->width, media->height, page->placed, tree.problems);
        check(log_view->stacked && log_view->width == 0 && media->x == 500 && media->y == 40 && media->width == 500 && media->height == 560 &&
                  !page->placed && strstr(tree.problems, "panel 8: a stack holds views, not a page"),
              "stack_shows_one_child", detail);
        config_tree_release(config);
    }

    // Shape errors fail the read with the line number, as every other line does.
    const char *bad[] = {"config 1\npanel 1 layout 0 grid 1\n", "config 1\npanel 1 layout 0 view 2 tab.log\n",
                         "config 1\npanel 1 layout 0 page 0.5 tab.log\n", "config 1\npanel 0 layout 0 page 1\n",
                         "config 1\npanel 1 images off\n", "config 1\nsite example.com layout 0 page 1\n",
                         "config 1\npanel 1 layout 0 view 0.5 Tab.Log\n", "config 1\npanel 1 layout 0 view 0.5 tab.log 3 4\n",
                         "config 1\npanel 1 layout 0 page 40pt\n", "config 1\npanel 1 layout 0 page 0.4,140\n",
                         "config 1\npanel 1 layout 0 page 0px\n", "config 1\npanel 1 layout 0 page ,140px\n",
                         "config 1\npanel 1 layout 0 toolbar 40 px\n", "config 1\npanel 1 layout 0 console 1.5,140px\n",
                         "config 1\npanel 1 layout 0 tab 40px\n", "config 1\npanel 1 layout 0 stack 0.5 x\n",
                         "config 1\npanel 1 layout 0 stack 0.5 3 4\n", "config 1\npanel 1 layout 0 stack 0.5 tab.log\n"};
    for (size_t index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        error[0] = 0;
        config = tree_of(bad[index], error, sizeof error);
        char name[48];
        snprintf(name, sizeof name, "bad_layout_line_%zu_refused", index);
        check(config == NULL && strstr(error, "line 2"), name, error[0] ? error : bad[index]);
        if (config)
            config_tree_release(config);
    }
    arena_destroy(arena);
}

// ---- panels end to end --------------------------------------------------------------------------------

static void panel_cases(void)
{
    char directory[] = "/tmp/test-panels-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "panels_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 1000, 700, 0);
    typed(&host, "news.ycombinator.com");
    host_run_for(&host, 600);
    char detail[512];
    // #105: the area is the window, and the shipped layout places the chrome in it: one call for
    // the area, none for the load (a load changes the chrome's contents, never its rects).
    snprintf(detail, sizeof detail, "panels calls %llu; page %.0f,%.0f %.0fx%.0f; toolbar %.0f,%.0f %.0fx%.0f; tabs %.0fx%.0f",
             (unsigned long long)host.counters.panel_calls, host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3],
             host.toolbar_rect[0], host.toolbar_rect[1], host.toolbar_rect[2], host.toolbar_rect[3], host.tabs_rect[2], host.tabs_rect[3]);
    check(host.counters.panel_calls == 1 && host.panel_count == 0 && host.page_rect[1] == 74 && host.page_rect[2] == 1000 && host.page_rect[3] == 626 &&
              host.toolbar_rect[1] == 34 && host.toolbar_rect[3] == 40 && host.tabs_rect[2] == 1000 && host.tabs_rect[3] == 34,
          "default_layout_is_the_chrome", detail);
    uint64_t refreshes_before = browser->panel_refreshes;
    host_run_for(&host, 2000);
    check(browser->panel_refreshes == refreshes_before && host.counters.panel_calls == 1, "default_layout_does_not_refresh", NULL);
    browser_post_panel_area(browser, 1000, 700, 1);
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "page %.0f,%.0f %.0fx%.0f; console %.0f,%.0f %.0fx%.0f", host.page_rect[0], host.page_rect[1], host.page_rect[2],
             host.page_rect[3], host.console_rect[0], host.console_rect[1], host.console_rect[2], host.console_rect[3]);
    check(host.console_rect[1] == 420 && host.console_rect[3] == 280 && host.page_rect[3] == 346, "console_open_moves_the_page", detail);
    browser_post_panel_area(browser, 1000, 700, 0);
    host_run_for(&host, 50);
    check(host.console_rect[3] == 0 && host.page_rect[3] == 626, "console_closed_gives_it_back", NULL);

    command(&host, "panel.add", "tab.media");
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "count %u, page %.0f,%.0f %.0fx%.0f", host.panel_count, host.page_rect[0], host.page_rect[1], host.page_rect[2],
             host.page_rect[3]);
    check(host.panel_count == 1 && host.page_rect[2] == 680 && host.page_rect[3] == 626 && host.panels[0].x == 680 && host.panels[0].y == 74,
          "panel_add_beside_page", detail);
    check(host_panel_with(&host, "The page has no media element.") != NULL && host_panel_with(&host, "tab.media") != NULL,
          "panel_shows_the_source_rows", NULL);

    command(&host, "panel.add", "browser.tabs");
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "count %u: %.0f,%.0f %.0fx%.0f / %.0f,%.0f %.0fx%.0f", host.panel_count, host.panels[0].x, host.panels[0].y,
             host.panels[0].width, host.panels[0].height, host.panels[1].x, host.panels[1].y, host.panels[1].width, host.panels[1].height);
    check(host.panel_count == 2 && host.panels[0].height == 313 && host.panels[1].y == 74 + 313 && host.page_rect[2] == 680,
          "second_panel_splits_column", detail);

    // The file holds the layout, one line per node.
    file_writer_flush(&browser->writer);
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    size_t length = 0;
    char *file = read_file(path, &length);
    check(file && strstr(file, "split-x") && strstr(file, "view 0.5 tab.media active") && strstr(file, "view 0.5 browser.tabs active"),
          "layout_written_to_config_txt", file ? file : "(no file)");
    free(file);

    // A refresh never touches the page: no layout pass, no present, and an unchanged panel is
    // not sent again.
    uint64_t passes = layout_pass_count();
    uint64_t presents = host.counters.presents;
    uint64_t calls = host.counters.panel_calls;
    uint64_t refreshes = browser->panel_refreshes;
    host_run_for(&host, 3000);
    snprintf(detail, sizeof detail, "refreshes %llu, layout passes +%llu, presents +%llu, panel calls +%llu",
             (unsigned long long)(browser->panel_refreshes - refreshes), (unsigned long long)(layout_pass_count() - passes),
             (unsigned long long)(host.counters.presents - presents), (unsigned long long)(host.counters.panel_calls - calls));
    check(browser->panel_refreshes - refreshes >= 8 && layout_pass_count() == passes && host.counters.presents == presents,
          "refresh_never_relayouts_the_page", detail);
    check(host.counters.panel_calls == calls, "unchanged_panels_not_resent", detail);

    // Input: a wheel scrolls a panel's rows; a click on a row with children opens it.
    const HostPanel *tabs = host_panel_with(&host, "browser.tabs");
    uint32_t tabs_id = tabs ? tabs->id : 0;
    uint32_t before_total = tabs ? tabs->total_rows : 0;
    browser_post_panel_input(browser, tabs_id, 1, 30, PANEL_HEADER_HEIGHT + 5, 0);
    host_run_for(&host, 50);
    tabs = host_panel_with(&host, "browser.tabs");
    snprintf(detail, sizeof detail, "rows %u -> %u", before_total, tabs ? tabs->total_rows : 0);
    check(tabs && tabs->total_rows > before_total, "click_opens_a_row", detail);
    browser_post_panel_input(browser, tabs_id, 2, 30, 60, 2);
    host_run_for(&host, 50);
    tabs = host_panel_with(&host, "browser.tabs");
    check(tabs && tabs->first_row == 2, "wheel_scrolls_rows", tabs ? NULL : "(no panel)");

    // A panel holds a tab id, never a pointer: when its tab closes it says so.
    command(&host, "tab.new", "example.com");
    host_run_until_loaded(&host, 10000);
    uint32_t second = browser_active_tab(browser);
    char argument[32];
    snprintf(argument, sizeof argument, "tab.timing %u", second);
    command(&host, "panel.add", argument);
    snprintf(argument, sizeof argument, "%u", second);
    command(&host, "tab.close", argument);
    host_run_for(&host, 300);
    char gone[64];
    snprintf(gone, sizeof gone, "no tab %u", second);
    check(host.panel_count == 3 && host_panel_with(&host, gone) != NULL, "closed_tab_shows_gone_row", gone);

    // The header's close mark, then panel.close, then the last one: the default view returns.
    const HostPanel *media = host_panel_with(&host, "tab.media");
    browser_post_panel_input(browser, media ? media->id : 0, 3, 0, 0, 0);
    host_run_for(&host, 50);
    check(host.panel_count == 2 && host_panel_with(&host, "tab.media") == NULL, "close_mark_closes", NULL);
    command(&host, "panel.close", "");
    host_run_for(&host, 50);
    check(host.panel_count == 1, "panel_close_newest", NULL);
    command(&host, "panel.close", "");
    host_run_for(&host, 50);
    check(host.panel_count == 0 && host.page_rect[0] == 0 && host.page_rect[1] == 74 && host.page_rect[2] == 1000 && host.page_rect[3] == 626,
          "last_close_restores_default", NULL);
    file_writer_flush(&browser->writer);
    file = read_file(path, &length);
    check(file && !strstr(file, "panel "), "no_layout_lines_left", file ? file : "(no file)");
    free(file);
    calls = host.counters.panel_calls;
    host_run_for(&host, 1000);
    check(host.counters.panel_calls == calls, "default_again_sends_nothing", NULL);

    // Mistakes are said in the console, as other commands say them.
    command(&host, "panel.add", "no.such.source");
    command(&host, "panel.close", "77");
    size_t console_length = 0;
    const char *console = browser_tab_console(browser, browser_active_tab(browser), &console_length);
    check(console && strstr(console, "no source 'no.such.source'") && strstr(console, "[panel.close] no such panel"), "panel_mistakes_said",
          console);

    // The layout survives a restart (a view of the active tab: tab ids are not stable).
    command(&host, "panel.add", "browser.memory");
    stop(&host);
    browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 800, 600, 0);
    host_run_for(&host, 300);
    check(host.panel_count == 1 && host_panel_with(&host, "browser.memory") != NULL, "layout_restored_from_config", NULL);
    stop(&host);
    char remove_command[1100];
    snprintf(remove_command, sizeof remove_command, "rm -rf '%s'", directory);
    if (system(remove_command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// ---- #106: editing the layout --------------------------------------------------------------------------

static char *config_file(Browser *browser, const char *directory)
{
    file_writer_flush(&browser->writer);
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    size_t length = 0;
    return read_file(path, &length);
}

static const char *console_text(Browser *browser)
{
    size_t length = 0;
    const char *console = browser_tab_console(browser, browser_active_tab(browser), &length);
    return console ? console : "";
}

static void edit_cases(void)
{
    char directory[] = "/tmp/test-panels-edit-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "edit_directory", NULL);
        return;
    }
    HostPlatform host;
    Browser *browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 1000, 700, 0);
    typed(&host, "example.com");
    host_run_for(&host, 300);
    char detail[600];
    uint32_t page = host.page_id;
    check(page != 0 && host.focus == page && host.toolbar_id != 0 && host.tabs_id != 0, "ids_and_focus_sent", NULL);
    // The default layout's one seam: none while the console is closed (the column's bars do not drag).
    check(host.seam_count == 0, "default_has_no_seam_while_console_closed", NULL);

    // Split the page (focused) with a view: the page keeps its column's toolbar above it.
    command(&host, "panel.split.right", "tab.log");
    snprintf(detail, sizeof detail, "count %u page %.0f,%.0f %.0fx%.0f view %.0f,%.0f %.0fx%.0f focus %u seams %u", host.panel_count, host.page_rect[0],
             host.page_rect[1], host.page_rect[2], host.page_rect[3], host.panel_count ? host.panels[0].x : -1, host.panel_count ? host.panels[0].y : -1,
             host.panel_count ? host.panels[0].width : -1, host.panel_count ? host.panels[0].height : -1, host.focus, host.seam_count);
    check(host.panel_count == 1 && host.page_rect[2] == 500 && host.panels[0].x == 500 && host.panels[0].width == 500 && host.panels[0].y == 74,
          "split_right_halves_the_page", detail);
    uint32_t log_view = host.panel_count ? host.panels[0].id : 0;
    check(host.focus == log_view, "split_focuses_the_new_half", detail);
    check(host.seam_count == 1 && host.seams[0].vertical && host.seams[0].x == 497, "split_makes_a_seam", detail);

    // Keyboard focus moves by geometry.
    command(&host, "panel.focus.left", "");
    check(host.focus == page, "focus_left_reaches_the_page", NULL);
    command(&host, "panel.focus.up", "");
    check(host.focus == host.toolbar_id, "focus_up_reaches_the_toolbar", NULL);
    command(&host, "panel.focus.up", "");
    check(host.focus == host.toolbar_id, "focus_stops_at_the_edge", NULL);
    command(&host, "panel.focus.down", "");
    command(&host, "panel.focus.right", "");
    check(host.focus == log_view, "focus_right_reaches_the_view", NULL);

    // Split the view down: same source, a column of two.
    command(&host, "panel.split.down", "");
    snprintf(detail, sizeof detail, "count %u: %.0f,%.0f %.0fx%.0f / %.0f,%.0f %.0fx%.0f", host.panel_count, host.panels[0].x, host.panels[0].y,
             host.panels[0].width, host.panels[0].height, host.panels[1].x, host.panels[1].y, host.panels[1].width, host.panels[1].height);
    check(host.panel_count == 2 && host.panels[0].height == 313 && host.panels[1].y == 74 + 313 && host.panels[1].x == 500, "split_down_halves_the_view",
          detail);
    uint32_t second_view = host.focus;

    // Into the first view as a stacked tab: one panel, both titles in its header.
    char argument[64];
    snprintf(argument, sizeof argument, "%u", log_view);
    command(&host, "panel.move.into", argument);
    char first_title[32];
    char second_title[32];
    snprintf(first_title, sizeof first_title, "%u tab.log", log_view);
    snprintf(second_title, sizeof second_title, "%u tab.log", second_view);
    snprintf(detail, sizeof detail, "count %u, %.0fx%.0f, id %u", host.panel_count, host.panel_count ? host.panels[0].width : -1,
             host.panel_count ? host.panels[0].height : -1, host.panel_count ? host.panels[0].id : 0);
    check(host.panel_count == 1 && host_panel_with(&host, first_title) && host_panel_with(&host, second_title) && host.panels[0].height == 626 &&
              host.panels[0].id == second_view,
          "move_into_stacks_tabs", detail);
    char *file = config_file(browser, directory);
    check(file && strstr(file, " stack ") && strstr(file, "tab.log"), "stack_written_to_config_txt", file);
    free(file);
    // A click on the first cell of the header shows that tab.
    browser_post_panel_input(browser, second_view, 1, 10, 5, 0);
    host_run_for(&host, 50);
    check(host.panel_count == 1 && host.panels[0].id == log_view, "header_click_shows_that_tab", NULL);
    // Closing a stacked tab leaves the other as a plain view.
    snprintf(argument, sizeof argument, "%u", log_view);
    command(&host, "panel.close", argument);
    snprintf(detail, sizeof detail, "count %u id %u height %.0f", host.panel_count, host.panel_count ? host.panels[0].id : 0,
             host.panel_count ? host.panels[0].height : -1);
    check(host.panel_count == 1 && host.panels[0].id == second_view && host.panels[0].height == 626, "closing_a_stacked_tab_unstacks", detail);

    // A drag on the seam: the config is written once, when it ends; the shares then follow the window.
    char *before_drag = config_file(browser, directory);
    browser_post_panel_input(browser, host.seams[0].split, 5, 700, 300, (int32_t)host.seams[0].before);
    host_run_for(&host, 50);
    char *during = config_file(browser, directory);
    check(host.page_rect[2] == 700 && host.panels[0].x == 700, "drag_moves_the_seam", NULL);
    check(before_drag && during && strcmp(before_drag, during) == 0, "drag_not_saved_until_it_ends", during);
    browser_post_panel_input(browser, host.seams[0].split, 6, 700, 300, (int32_t)host.seams[0].before);
    host_run_for(&host, 50);
    char *after = config_file(browser, directory);
    check(after && strstr(after, "page 0.7") && strstr(after, "view 0.3"), "drag_end_saves", after);
    free(before_drag);
    free(during);
    free(after);
    browser_post_panel_area(browser, 2000, 700, 0);
    host_run_for(&host, 50);
    check(host.page_rect[2] == 1400 && host.panels[0].x == 1400, "window_resize_keeps_fractions", NULL);
    browser_post_panel_area(browser, 1000, 700, 0);
    host_run_for(&host, 50);
    // Minimum sizes: a drag past the edge stops PANEL_MINIMUM_SIZE short of it.
    browser_post_panel_input(browser, host.seams[0].split, 6, 5, 300, (int32_t)host.seams[0].before);
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "page %.1f", host.page_rect[2]);
    check(host.page_rect[2] >= PANEL_MINIMUM_SIZE - 0.5f && host.page_rect[2] <= PANEL_MINIMUM_SIZE + 0.5f, "drag_keeps_the_minimum", detail);
    command(&host, "panel.focus.left", "");
    command(&host, "panel.split.right", "tab.log");
    check(strstr(console_text(browser), "a split needs 96") != NULL, "too_small_to_split_said", console_text(browser));

    // What does not close, and says so.
    snprintf(argument, sizeof argument, "%u", page);
    command(&host, "panel.close", argument);
    check(strstr(console_text(browser), "is the only page") != NULL, "last_page_does_not_close", console_text(browser));
    snprintf(argument, sizeof argument, "%u", host.toolbar_id);
    command(&host, "panel.close", argument);
    check(strstr(console_text(browser), "does not close") != NULL, "toolbar_does_not_close", console_text(browser));
    snprintf(argument, sizeof argument, "%u", host.toolbar_id);
    command(&host, "panel.move.left", argument);
    check(strstr(console_text(browser), "not beside") != NULL, "toolbar_not_beside", console_text(browser));

    // Closing the last view: the default layout, and no layout line left in config.txt.
    snprintf(argument, sizeof argument, "%u", second_view);
    command(&host, "panel.close", argument);
    file = config_file(browser, directory);
    check(host.panel_count == 0 && host.page_rect[2] == 1000 && host.page_rect[1] == 74 && file && !strstr(file, "panel "),
          "closing_the_last_view_restores_the_default", file);
    free(file);

    // Moves: the tab strip to the left (a vertical list), the toolbar to the bottom, the console to the right.
    snprintf(argument, sizeof argument, "%u", host.tabs_id);
    command(&host, "panel.move.left", argument);
    snprintf(detail, sizeof detail, "tabs %.0f,%.0f %.0fx%.0f page %.0f,%.0f %.0fx%.0f", host.tabs_rect[0], host.tabs_rect[1], host.tabs_rect[2],
             host.tabs_rect[3], host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3]);
    check(host.tabs_rect[0] == 0 && host.tabs_rect[2] == 200 && host.tabs_rect[3] == 700 && host.page_rect[0] == 200 && host.page_rect[1] == 40,
          "tabs_to_the_left", detail);
    snprintf(argument, sizeof argument, "%u", host.toolbar_id);
    command(&host, "panel.move.down", argument);
    snprintf(detail, sizeof detail, "toolbar %.0f,%.0f %.0fx%.0f page %.0f,%.0f %.0fx%.0f", host.toolbar_rect[0], host.toolbar_rect[1],
             host.toolbar_rect[2], host.toolbar_rect[3], host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3]);
    check(host.toolbar_rect[1] == 660 && host.toolbar_rect[3] == 40 && host.page_rect[1] == 0 && host.page_rect[3] == 660, "toolbar_to_the_bottom",
          detail);
    browser_post_panel_area(browser, 1000, 700, 1);
    host_run_for(&host, 50);
    snprintf(argument, sizeof argument, "%u", host.console_id);
    command(&host, "panel.move.right", argument);
    snprintf(detail, sizeof detail, "console %.0f,%.0f %.0fx%.0f page %.0f,%.0f %.0fx%.0f", host.console_rect[0], host.console_rect[1],
             host.console_rect[2], host.console_rect[3], host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3]);
    check(host.console_rect[0] == 650 && host.console_rect[2] == 350 && host.console_rect[3] == 700 && host.page_rect[2] == 450,
          "console_to_the_right", detail);
    file = config_file(browser, directory);
    check(file && strstr(file, "tabs 200px") && strstr(file, "console 0.35,240px"), "moves_written_to_config_txt", file);
    free(file);

    // about:config shows the layout in effect, line by line, and whose it is.
    Arena *arena = arena_create(256 * 1024);
    RowSink sink;
    all_rows(browser, "config", 0, arena, &sink);
    const Row *layout_row = find_row(&sink, "layout");
    snprintf(detail, sizeof detail, "%s", layout_row ? layout_row->value : "(no layout row)");
    check(layout_row && strstr(layout_row->value, "yours") && find_row_prefix(&sink, "panel ") != NULL, "about_config_shows_the_layout", detail);

    // The layout survives a restart (tab ids do not, and no line names one).
    stop(&host);
    browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 1000, 700, 1);
    host_run_for(&host, 300);
    check(host.tabs_rect[2] == 200 && host.toolbar_rect[1] == 660 && host.console_rect[0] == 650, "edited_layout_restored", NULL);
    command(&host, "panel.reset", "");
    file = config_file(browser, directory);
    check(host.tabs_rect[2] == 1000 && host.toolbar_rect[1] == 34 && host.page_rect[1] == 74 && file && !strstr(file, "panel "),
          "reset_restores_the_default", file);
    free(file);

    // Two pages side by side, each with its own URL field: the split page's toolbar goes with it.
    browser_post_panel_area(browser, 1000, 700, 0);
    typed(&host, "example.com");
    uint32_t first_tab = browser_active_tab(browser);
    uint32_t first_page = host.page_id;
    command(&host, "panel.split.right", "page");
    host_run_until_loaded(&host, 10000);
    host_run_for(&host, 300);
    uint32_t second_tab = browser_active_tab(browser);
    snprintf(detail, sizeof detail,
             "tabs %u/%u; live page %u %.0f,%.0f %.0fx%.0f toolbar %.0f,%.0f %.0fx%.0f; others %u: page %u tab %u %.0f,%.0f %.0fx%.0f toolbar %.0f,%.0f "
             "%.0fx%.0f",
             first_tab, second_tab, host.page_id, host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3], host.toolbar_rect[0],
             host.toolbar_rect[1], host.toolbar_rect[2], host.toolbar_rect[3], host.other_count, host.others[0].page_id, host.others[0].tab,
             host.others[0].page.x, host.others[0].page.y, host.others[0].page.width, host.others[0].page.height, host.others[0].toolbar.x,
             host.others[0].toolbar.y, host.others[0].toolbar.width, host.others[0].toolbar.height);
    check(second_tab != first_tab && host.page_id != first_page && host.page_rect[0] == 500 && host.page_rect[2] == 500 && host.toolbar_rect[0] == 500 &&
              host.toolbar_rect[1] == 34 && host.toolbar_rect[2] == 500 && host.other_count == 1 && host.others[0].page_id == first_page &&
              host.others[0].tab == first_tab && host.others[0].page.width == 500 && host.others[0].toolbar.width == 500 &&
              host.others[0].toolbar.x == 0,
          "split_page_makes_a_second_page", detail);
    check(strstr(host.url, "example.com") != NULL, "second_page_opens_the_same_address", host.url);
    // A click into the other page makes its tab the active one.
    browser_post_panel_input(browser, first_page, 4, 0, 0, 0);
    host_run_for(&host, 300);
    snprintf(detail, sizeof detail, "active %u live %u (first %u)", browser_active_tab(browser), host.page_id, first_page);
    check(browser_active_tab(browser) == first_tab && host.page_id == first_page && host.page_rect[0] == 0 && host.other_count == 1 &&
              host.others[0].tab == second_tab,
          "focusing_a_page_makes_it_live", detail);
    // The tab strip's switch to the other page's tab moves the live page there too.
    snprintf(argument, sizeof argument, "%u", second_tab);
    command(&host, "tab.switch", argument);
    host_run_for(&host, 300);
    check(host.page_rect[0] == 500 && host.others[0].tab == first_tab, "tab_switch_follows_its_page", NULL);
    // Closing the second page gives the shipped layout back exactly: no layout lines.
    snprintf(argument, sizeof argument, "%u", host.page_id);
    command(&host, "panel.close", argument);
    file = config_file(browser, directory);
    check(host.other_count == 0 && host.page_rect[0] == 0 && host.page_rect[2] == 1000 && host.toolbar_rect[2] == 1000 && file && !strstr(file, "panel "),
          "closing_the_second_page_restores_the_default", file);
    free(file);
    arena_destroy(arena);
    stop(&host);

    // A hand-edited layout with errors: the shipped layout is used and about:log says why.
    char path[1200];
    snprintf(path, sizeof path, "%s/config.txt", directory);
    FILE *hand = fopen(path, "w");
    if (hand) {
        fputs("config 1\npanel 1 layout 0 split-x 1\npanel 2 layout 7 view 0.5 tab.log\npanel 7 layout 2 split-y 0.5\n"
              "panel 8 layout 1 view 0.5 no.such.source\npanel 9 layout 8 page 1\n",
              hand);
        fclose(hand);
    }
    error_log_clear();
    browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 1000, 700, 0);
    host_run_for(&host, 300);
    static char log[16384];
    error_log_format(log, sizeof log);
    snprintf(detail, sizeof detail, "page %.0f,%.0f %.0fx%.0f", host.page_rect[0], host.page_rect[1], host.page_rect[2], host.page_rect[3]);
    check(host.page_rect[1] == 74 && host.page_rect[2] == 1000 && host.panel_count == 0, "bad_hand_edit_uses_the_default", detail);
    check(strstr(log, "the shipped layout is used") && strstr(log, "panel 2: not reached from the root") && strstr(log, "no source 'no.such.source'") &&
              strstr(log, "panel 9: its parent 8 is a view"),
          "bad_hand_edit_in_about_log", log);
    uint32_t entries = error_log_count();
    host_run_for(&host, 2000);
    check(error_log_count() == entries, "reported_once_per_generation", NULL);
    stop(&host);

    // A layout naming a source that no longer exists: the panel says so, the rest works.
    hand = fopen(path, "w");
    if (hand) {
        fputs("config 1\npanel 1 layout 0 split-y 1\npanel 2 layout 1 toolbar 40px\npanel 3 layout 1 split-x 1\npanel 4 layout 3 page 0.6\n"
              "panel 5 layout 3 view 0.4 tab.gone-in-a-later-build\n",
              hand);
        fclose(hand);
    }
    error_log_clear();
    browser = start(&host, directory, 1);
    browser_post_panel_area(browser, 1000, 700, 0);
    host_run_for(&host, 300);
    error_log_format(log, sizeof log);
    check(host.panel_count == 1 && host.page_rect[2] == 600 && host_panel_with(&host, "tab.gone-in-a-later-build") != NULL,
          "unknown_source_panel_still_placed", NULL);
    check(strstr(log, "no source 'tab.gone-in-a-later-build'") != NULL, "unknown_source_in_about_log", log);
    stop(&host);
    char remove_command[1100];
    snprintf(remove_command, sizeof remove_command, "rm -rf '%s'", directory);
    if (system(remove_command) != 0)
        printf("  (could not remove %s)\n", directory);
}

// #107: the phone's shipped layout through the core: the bar at the bottom, the tab strip taking
// room only while shown, the console above them, a view beside the page, and back.
static void phone_cases(void)
{
    char directory[] = "/tmp/test-panels-phone-XXXXXX";
    if (!mkdtemp(directory)) {
        check(0, "phone_directory", NULL);
        return;
    }
    HostPlatform host;
    start_phone = 1;
    Browser *browser = start(&host, directory, 1);
    start_phone = 0;
    browser_post_panel_area(browser, 412, 800, PANEL_AREA_NO_TABS);
    typed(&host, "example.com");
    char detail[512];
    snprintf(detail, sizeof detail, "page %.0f,%.0f %.0fx%.0f; toolbar %.0f,%.0f %.0fx%.0f; tabs %.0fx%.0f; console %.0fx%.0f", host.page_rect[0],
             host.page_rect[1], host.page_rect[2], host.page_rect[3], host.toolbar_rect[0], host.toolbar_rect[1], host.toolbar_rect[2],
             host.toolbar_rect[3], host.tabs_rect[2], host.tabs_rect[3], host.console_rect[2], host.console_rect[3]);
    check(host.page_rect[1] == 0 && host.page_rect[3] == 752 && host.toolbar_rect[1] == 752 && host.toolbar_rect[3] == 48 && host.tabs_rect[3] == 0 &&
              host.console_rect[3] == 0,
          "phone_layout_bar_at_the_bottom", detail);
    browser_post_panel_area(browser, 412, 800, 0);
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "page %.0fx%.0f; tabs %.0f,%.0f %.0fx%.0f; toolbar y %.0f", host.page_rect[2], host.page_rect[3], host.tabs_rect[0],
             host.tabs_rect[1], host.tabs_rect[2], host.tabs_rect[3], host.toolbar_rect[1]);
    check(host.page_rect[3] == 712 && host.tabs_rect[1] == 712 && host.tabs_rect[3] == 40 && host.toolbar_rect[1] == 752, "phone_tab_strip_above_the_bar",
          detail);
    browser_post_panel_area(browser, 412, 800, PANEL_AREA_CONSOLE | PANEL_AREA_NO_TABS);
    host_run_for(&host, 50);
    snprintf(detail, sizeof detail, "page %.0f; console %.0f,%.0f; toolbar %.0f", host.page_rect[3], host.console_rect[1], host.console_rect[3],
             host.toolbar_rect[1]);
    check(host.console_rect[3] > 140 && host.console_rect[1] + host.console_rect[3] == 752 && host.page_rect[3] == host.console_rect[1],
          "phone_console_above_the_bar", detail);
    browser_post_panel_area(browser, 412, 800, PANEL_AREA_NO_TABS);
    command(&host, "panel.add", "browser.tabs");
    host_run_for(&host, 300);
    snprintf(detail, sizeof detail, "panels %u; page %.0fx%.0f; toolbar y %.0f", host.panel_count, host.page_rect[2], host.page_rect[3], host.toolbar_rect[1]);
    check(host.panel_count == 1 && host.page_rect[2] < 412 && host.toolbar_rect[1] == 752, "phone_view_beside_the_page_bar_stays", detail);
    command(&host, "panel.reset", "");
    host_run_for(&host, 300);
    snprintf(detail, sizeof detail, "panels %u; page %.0fx%.0f", host.panel_count, host.page_rect[2], host.page_rect[3]);
    check(host.panel_count == 0 && host.page_rect[2] == 412 && host.page_rect[3] == 752, "phone_reset_gives_the_page_back", detail);
    stop(&host);
    char remove_command[1100];
    snprintf(remove_command, sizeof remove_command, "rm -rf '%s'", directory);
    if (system(remove_command) != 0)
        printf("  (could not remove %s)\n", directory);
}

int main(int argument_count, char **arguments)
{
    fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";
    const char *prelude_path = argument_count > 2 ? arguments[2] : "src/js/prelude.js";
    prelude = read_file(prelude_path, &prelude_length);
    if (!prelude)
        printf("  (no prelude at %s: pages run without web globals)\n", prelude_path);
    char directory[1024];
    snprintf(directory, sizeof directory, "%.*s", (int)(strrchr(prelude_path, '/') ? strrchr(prelude_path, '/') - prelude_path : 1),
             strrchr(prelude_path, '/') ? prelude_path : ".");
    for (uint32_t index = 0; index < BROWSER_PRELUDE_MODULE_COUNT; index++) {
        char path[1100];
        snprintf(path, sizeof path, "%s/%s.js", directory, browser_prelude_modules[index]);
        size_t length = 0;
        char *source = read_file(path, &length);
        if (!source)
            continue;
        modules[module_count].name = browser_prelude_modules[index];
        modules[module_count].source = source;
        modules[module_count].length = length;
        module_count++;
    }
    source_cases();
    tree_cases();
    panel_cases();
    edit_cases();
    phone_cases();
    free(prelude);
    for (uint32_t index = 0; index < module_count; index++)
        free((char *)modules[index].source);
    return check_summary("panels");
}
