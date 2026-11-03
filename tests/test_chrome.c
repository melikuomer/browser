// The desktop chrome in the core (#105): the line editors, the URL field's Enter and palette, and
// the list and hits chrome_build makes. Pixels are checked elsewhere (tests/chrome-screens.sh
// compares the Linux skin's screens before and after); this checks the decisions.
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "browser.h"
#include "check.h"
#include "chrome.h"
#include "chrome_phone.h"
#include "config.h"
#include "layout.h"
#include "panels.h"

static FontMetrics metrics;

static ChromeView view;
static ChromeShown shown;
static ChromeSelect select_shown;

static ChromeLayout layout;

// The default layout for the window as the view has the console now.
static ChromeFrame frame_for(float width, float height)
{
    chrome_default_layout(width, height, view.console_open, &layout);
    ChromeFrame frame = {
        .width = width,
        .height = height,
        .shown = &shown,
        .select = &select_shown,
        .console = NULL,
        .console_length = 0,
        .layout = &layout,
    };
    return frame;
}

static void reset(uint32_t tabs)
{
    chrome_view_free(&view);
    memset(&view, 0, sizeof view);
    memset(&shown, 0, sizeof shown);
    memset(&select_shown, 0, sizeof select_shown);
    shown.tab_count = tabs;
    for (uint32_t index = 0; index < tabs; index++) {
        shown.tab_ids[index] = 100 + index;
        snprintf(shown.tab_labels[index], sizeof shown.tab_labels[index], "Tab %u", index);
    }
    strcpy(shown.url, "https://example.com/");
}

static uint32_t hits_of_kind(int kind)
{
    uint32_t count = 0;
    for (uint32_t index = 0; index < view.hit_count; index++)
        count += view.hits[index].kind == kind;
    return count;
}

// Walks the list as raster.c would: every command's size, to the end. 1 when the header's count
// matches the commands found and the walk ends exactly at list_length.
static int list_well_formed_bytes(const char *list, size_t list_length)
{
    if (list_length < 16)
        return 0;
    uint32_t magic;
    uint32_t count;
    memcpy(&magic, list, 4);
    memcpy(&count, list + 4, 4);
    if (magic != DISPLAY_LIST_MAGIC)
        return 0;
    size_t at = 16;
    uint32_t found = 0;
    while (at < list_length) {
        uint32_t command;
        memcpy(&command, list + at, 4);
        if (command == DISPLAY_RECT) {
            at += 28;
        } else if (command == DISPLAY_TEXT) {
            uint32_t length;
            memcpy(&length, list + at + 24, 4);
            at += 28 + ((length + 3) & ~3u);
        } else if (command == DISPLAY_CLIP_PUSH) {
            at += 20;
        } else if (command == DISPLAY_CLIP_POP) {
            at += 8;
        } else {
            return 0;
        }
        found++;
    }
    return at == list_length && found == count;
}

static int list_well_formed(void)
{
    return list_well_formed_bytes(view.list, view.list_length);
}

static void test_editor(void)
{
    ChromeLineEditor editor;
    chrome_editor_set(&editor, "ab", 2);
    chrome_editor_insert(&editor, "\xC3\xA9", 2);  // é
    check(editor.length == 4 && editor.caret == 4, "editor_insert_appends", editor.text);
    chrome_editor_key(&editor, CHROME_EDIT_BACKSPACE);
    check(editor.length == 2 && strcmp(editor.text, "ab") == 0, "editor_backspace_whole_code_point", editor.text);
    chrome_editor_insert(&editor, "\xC3\xA9", 2);
    chrome_editor_key(&editor, CHROME_EDIT_LEFT);
    check(editor.caret == 2, "editor_left_whole_code_point", NULL);
    chrome_editor_key(&editor, CHROME_EDIT_HOME);
    chrome_editor_key(&editor, CHROME_EDIT_DELETE);
    check(strcmp(editor.text, "b\xC3\xA9") == 0 && editor.caret == 0, "editor_delete_at_home", editor.text);
    chrome_editor_key(&editor, CHROME_EDIT_END);
    check(editor.caret == editor.length, "editor_end", NULL);
    chrome_editor_key(&editor, CHROME_EDIT_SELECT_ALL);
    chrome_editor_insert(&editor, "x", 1);
    check(strcmp(editor.text, "x") == 0 && !editor.select_all, "editor_select_all_then_type_replaces", editor.text);
    check(chrome_editor_key(&editor, CHROME_EDIT_NONE) == 0, "editor_other_key_is_not_an_edit", NULL);
    // The text buffer is full: the insert is refused whole, never cut in the middle of a code point.
    char big[sizeof editor.text];
    memset(big, 'a', sizeof big);
    chrome_editor_set(&editor, big, sizeof big);
    check(editor.length == sizeof editor.text - 1, "editor_set_truncates_to_buffer", NULL);
    chrome_editor_insert(&editor, "\xC3\xA9", 2);
    check(editor.length == sizeof editor.text - 1, "editor_insert_refused_when_full", NULL);
}

static void test_url_enter(void)
{
    const char *name = NULL;
    const char *argument = NULL;
    size_t length = 0;
    reset(1);
    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, "example.org", 11);
    int posted = chrome_url_enter(&view, -1, &name, &argument, &length);
    check(posted && strcmp(name, "navigate") == 0 && length == 11 && memcmp(argument, "example.org", 11) == 0, "url_enter_address_navigates", name);
    check(view.focus == CHROME_FOCUS_PAGE, "url_enter_address_leaves_field", NULL);
    check(browser_command_find(name, strlen(name)) >= 0, "url_enter_navigate_is_a_command", name);

    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, ">reload", 7);
    posted = chrome_url_enter(&view, -1, &name, &argument, &length);
    check(posted && strcmp(name, "reload") == 0 && length == 0, "url_enter_command_runs_highlighted_row", name);

    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, ">qqqqzzzz", 9);
    posted = chrome_url_enter(&view, -1, &name, &argument, &length);
    check(!posted && view.focus == CHROME_FOCUS_URL, "url_enter_no_match_keeps_field_open", NULL);

    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, "", 0);
    posted = chrome_url_enter(&view, -1, &name, &argument, &length);
    check(!posted && view.focus == CHROME_FOCUS_PAGE, "url_enter_empty_posts_nothing", NULL);
}

static void test_palette_move(void)
{
    reset(1);
    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, ">", 1);
    BrowserPalette palette;
    browser_palette(">", 1, &palette);
    uint32_t shown_rows = palette.count < CHROME_PALETTE_ROWS_SHOWN ? palette.count : CHROME_PALETTE_ROWS_SHOWN;
    chrome_palette_move(&view, 1);
    check(view.palette_selected == 1, "palette_down_moves_one", NULL);
    chrome_palette_move(&view, 0);
    chrome_palette_move(&view, 0);
    check(shown_rows > 1 && view.palette_selected == shown_rows - 1, "palette_up_wraps_to_last_shown", NULL);
    // Clicking a row takes that row, whatever is highlighted.
    const char *name = NULL;
    const char *argument = NULL;
    size_t length = 0;
    int posted = chrome_url_enter(&view, 0, &name, &argument, &length);
    const BrowserCommand *first = &browser_commands[palette.entries[0].command];
    check(posted && strcmp(name, first->name) == 0, "palette_click_takes_its_row", name);
}

static void test_build(void)
{
    reset(3);
    ChromeFrame frame = frame_for(1280, 800);
    chrome_build(&view, &frame, &metrics);
    check(list_well_formed(), "build_list_well_formed", NULL);
    check(hits_of_kind(CHROME_HIT_TAB) == 3 && hits_of_kind(CHROME_HIT_TAB_CLOSE) == 3, "build_one_hit_per_tab_and_close", NULL);
    const ChromeHit *hit = chrome_hit_at(&view, 8 + 200 + 50, 20);
    check(hit && hit->kind == CHROME_HIT_TAB && hit->value == 101, "build_second_tab_hit_carries_its_id", NULL);
    hit = chrome_hit_at(&view, view.url_x + 20, CHROME_TAB_STRIP_HEIGHT + 20);
    check(hit && hit->kind == CHROME_HIT_URL, "build_url_field_hit", NULL);
    // #105: the pieces go where the layout puts them. The toolbar at the bottom, the tab strip
    // left out: the URL field's hit moves with it and no tab is drawn or hit.
    ChromeLayout moved = layout;
    moved.tabs = (ChromeRect){0, 0, 0, 0};
    moved.page = (ChromeRect){0, 0, 1280, 760};
    moved.toolbar = (ChromeRect){0, 760, 1280, 40};
    frame.layout = &moved;
    chrome_build(&view, &frame, &metrics);
    hit = chrome_hit_at(&view, view.url_x + 20, 760 + 20);
    check(hit && hit->kind == CHROME_HIT_URL && hits_of_kind(CHROME_HIT_TAB) == 0 && hits_of_kind(CHROME_HIT_NEW_TAB) == 0 && list_well_formed(),
          "build_pieces_follow_the_layout", NULL);
    hit = chrome_hit_at(&view, 4 + 5, 760 + 5);
    check(hit && hit->kind == CHROME_HIT_BACK, "build_toolbar_buttons_follow_the_layout", NULL);
    frame.layout = &layout;
    check(hits_of_kind(CHROME_HIT_RELOAD) == 1 && hits_of_kind(CHROME_HIT_STOP) == 0, "build_reload_when_idle", NULL);
    shown.loading = 1;
    chrome_build(&view, &frame, &metrics);
    check(hits_of_kind(CHROME_HIT_STOP) == 1 && hits_of_kind(CHROME_HIT_RELOAD) == 0, "build_stop_while_loading", NULL);
    check(hits_of_kind(CHROME_HIT_CONSOLE_INPUT) == 0, "build_no_console_when_closed", NULL);

    view.console_open = 1;
    ChromeLayout sized;
    chrome_default_layout(1280, 800, 1, &sized);
    check(sized.console.height == 320 && sized.console.y == 480 && sized.page.y == CHROME_HEIGHT && sized.page.height == 800 - CHROME_HEIGHT - 320,
          "console_takes_four_tenths", NULL);
    chrome_default_layout(1280, 200, 1, &sized);
    check(sized.console.height == 140 && sized.page.height == 0, "console_at_least_140_page_never_negative", NULL);
    frame = frame_for(1280, 800);
    const char *lines = "hello\nError: boom";
    frame.console = lines;
    frame.console_length = strlen(lines);
    chrome_build(&view, &frame, &metrics);
    check(list_well_formed() && hits_of_kind(CHROME_HIT_CONSOLE_INPUT) == 1, "build_console_when_open", NULL);
    hit = chrome_hit_at(&view, 100, 800 - 10);
    check(hit && hit->kind == CHROME_HIT_CONSOLE_INPUT, "build_console_input_at_bottom", NULL);

    // An open select covers everything: its backdrop is the last region under the tab strip.
    char *labels[2] = {"one", "two"};
    uint8_t disabled[2] = {0, 1};
    select_shown.active = 1;
    select_shown.labels = labels;
    select_shown.disabled = disabled;
    select_shown.count = 2;
    select_shown.selected = 0;
    chrome_build(&view, &frame, &metrics);
    hit = chrome_hit_at(&view, 20, 20);
    check(hit && hit->kind == CHROME_HIT_SELECT_BACKDROP, "build_select_backdrop_covers_chrome", NULL);
    check(hits_of_kind(CHROME_HIT_OPTION) == 2, "build_select_one_hit_per_option", NULL);
    // Two 30 px rows in a box centred on the window: (800 - 68) / 2 + 4 = 370, so row 1 is 400..430.
    hit = chrome_hit_at(&view, 640, 415);
    check(hit && hit->kind == CHROME_HIT_OPTION && hit->value == 1, "build_select_second_option_hit", NULL);

    // The palette hangs under the URL field only when the field lists entries.
    reset(1);
    view.focus = CHROME_FOCUS_URL;
    chrome_editor_set(&view.url_editor, "example.org", 11);
    frame = frame_for(1280, 800);
    chrome_build(&view, &frame, &metrics);
    check(hits_of_kind(CHROME_HIT_PALETTE_ENTRY) == 0, "build_no_palette_for_an_address", NULL);
    chrome_editor_set(&view.url_editor, ">", 1);
    chrome_build(&view, &frame, &metrics);
    check(hits_of_kind(CHROME_HIT_PALETTE_ENTRY) == CHROME_PALETTE_ROWS_SHOWN, "build_palette_rows_capped", NULL);
    // #105: with the toolbar at the bottom of the window the palette opens upward, on screen.
    ChromeLayout bottom = layout;
    bottom.tabs = (ChromeRect){0, 0, 1280, 34};
    bottom.page = (ChromeRect){0, 34, 1280, 726};
    bottom.toolbar = (ChromeRect){0, 760, 1280, 40};
    frame.layout = &bottom;
    chrome_build(&view, &frame, &metrics);
    int on_screen = hits_of_kind(CHROME_HIT_PALETTE_ENTRY) == CHROME_PALETTE_ROWS_SHOWN;
    for (uint32_t index = 0; index < view.hit_count; index++) {
        const ChromeHit *each = &view.hits[index];
        if (each->kind == CHROME_HIT_PALETTE_ENTRY && (each->y < 0 || each->y + each->height > 760))
            on_screen = 0;
    }
    check(on_screen, "palette_opens_upward_over_a_bottom_toolbar", NULL);
    frame.layout = &layout;

    // Many tabs in a narrow window: no tab region runs into the new-tab and console corner.
    reset(CHROME_TABS);
    frame = frame_for(412, 800);
    chrome_build(&view, &frame, &metrics);
    int inside = 1;
    for (uint32_t index = 0; index < view.hit_count; index++) {
        const ChromeHit *each = &view.hits[index];
        if (each->kind == CHROME_HIT_TAB_CLOSE && each->x + each->width > 412 - 40 + 1)
            inside = 0;
    }
    check(inside && hits_of_kind(CHROME_HIT_TAB) > 0 && hits_of_kind(CHROME_HIT_TAB) < CHROME_TABS, "build_tabs_stop_before_the_corner", NULL);
    check(view.hit_count <= CHROME_HITS && list_well_formed(), "build_all_tabs_fit_the_hit_table", NULL);
}

// chrome_default_layout (the skin's stand-in before the core answers) and the shipped layout
// lines (what the core answers with) must place everything at the same floats, or the first
// paint and the second differ by a pixel row. Every size, console open and closed.
static void test_default_is_shipped(void)
{
    char error[300];
    ConfigTree *config = config_tree_parse(config_shipped, strlen(config_shipped), NULL, 0, 1, error, sizeof error);
    check(config != NULL, "shipped_config_parses", error);
    if (!config)
        return;
    Arena *arena = arena_create(64 * 1024);
    float sizes[][2] = {{1280, 800}, {1024, 700}, {640, 480}, {412, 800}, {300, 200}, {1000, 123.5f}, {999, 333.3f}, {1366, 657.6f}, {50, 20}};
    uint32_t equal = 0;
    uint32_t total = 0;
    char first_difference[300] = "";
    for (uint32_t size = 0; size < sizeof sizes / sizeof sizes[0]; size++) {
        for (int console_open = 0; console_open <= 1; console_open++) {
            arena_reset(arena);
            PanelTree tree;
            panel_tree_from_config(config, arena, sizes[size][0], sizes[size][1], console_open, &tree);
            ChromeLayout expected;
            chrome_default_layout(sizes[size][0], sizes[size][1], console_open, &expected);
            ChromeLayout got;
            memset(&got, 0, sizeof got);
            int32_t pieces[4] = {tree.page, tree.tabs, tree.toolbar, tree.console};
            ChromeRect *rects[4] = {&got.page, &got.tabs, &got.toolbar, &got.console};
            for (uint32_t piece = 0; piece < 4; piece++) {
                if (pieces[piece] >= 0)
                    *rects[piece] = (ChromeRect){tree.nodes[pieces[piece]].x, tree.nodes[pieces[piece]].y, tree.nodes[pieces[piece]].width,
                                                 tree.nodes[pieces[piece]].height};
            }
            total++;
            if (tree.root >= 0 && !tree.fallback && memcmp(&got, &expected, sizeof got) == 0)
                equal++;
            else if (!first_difference[0])
                snprintf(first_difference, sizeof first_difference, "%gx%g console %d: page %g,%g %gx%g vs %g,%g %gx%g; console %g,%g vs %g,%g",
                         (double)sizes[size][0], (double)sizes[size][1], console_open, (double)got.page.x, (double)got.page.y, (double)got.page.width,
                         (double)got.page.height, (double)expected.page.x, (double)expected.page.y, (double)expected.page.width,
                         (double)expected.page.height, (double)got.console.y, (double)got.console.height, (double)expected.console.y,
                         (double)expected.console.height);
        }
    }
    snprintf(error, sizeof error, "%u of %u equal; %.240s", equal, total, first_difference);
    check(equal == total, "default_layout_is_the_shipped_layout", error);
    arena_destroy(arena);
    config_tree_release(config);
}

// #106: what the layout edits put in front of the chrome: a tab list down a side, the toolbar of
// a page that is not live, the seams, and the core's focus.
static void test_panels_pieces(void)
{
    reset(3);
    strcpy(shown.tab_urls[2], "https://second.example/");
    ChromeFrame frame = frame_for(1000, 700);
    ChromeLayout edited;
    memset(&edited, 0, sizeof edited);
    edited.tabs = (ChromeRect){0, 0, 200, 700};
    edited.toolbar = (ChromeRect){700, 0, 300, 40};
    edited.page = (ChromeRect){700, 40, 300, 660};
    edited.page_id = 12;
    edited.toolbar_id = 11;
    edited.console_id = 6;
    edited.other_count = 1;
    edited.others[0] = (ChromeOtherPage){{200, 40, 500, 660}, {200, 0, 500, 40}, 5, 102};
    edited.seam_count = 1;
    edited.seams[0] = (ChromeSeam){{697, 0, 6, 700}, 9, 8, 1};
    frame.layout = &edited;
    chrome_build(&view, &frame, &metrics);
    check(list_well_formed(), "pieces_list_well_formed", NULL);
    // The tab list: one row per tab down the side, each hit carrying its id.
    const ChromeHit *hit = chrome_hit_at(&view, 50, 6 + 30 + 10);
    check(hit && hit->kind == CHROME_HIT_TAB && hit->value == 101 && hits_of_kind(CHROME_HIT_TAB) == 3, "tab_list_rows_down_the_side", NULL);
    hit = chrome_hit_at(&view, 50, 6 + 30 * 3 + 10);
    check(hit && hit->kind == CHROME_HIT_NEW_TAB, "tab_list_new_tab_under_the_last", NULL);
    // The other page and its toolbar: one hit each, carrying the page's id; its address drawn.
    hit = chrome_hit_at(&view, 400, 20);
    const ChromeHit *page_hit = chrome_hit_at(&view, 400, 300);
    check(hit && hit->kind == CHROME_HIT_OTHER_PAGE && hit->value == 5 && page_hit && page_hit->kind == CHROME_HIT_OTHER_PAGE && page_hit->value == 5,
          "other_page_and_toolbar_hit", NULL);
    check(memmem(view.list, view.list_length, "https://second.example/", 23) != NULL, "other_toolbar_shows_its_tab_address", NULL);
    hit = chrome_hit_at(&view, view.url_x + 20, 20);
    check(hit && hit->kind == CHROME_HIT_URL && view.url_x > 700, "live_toolbar_is_the_live_page_one", NULL);
    // The seam wins over what it borders.
    hit = chrome_hit_at(&view, 699, 300);
    check(hit && hit->kind == CHROME_HIT_SEAM && hit->value == 0, "seam_hit", NULL);
    // The core's focus: the first answer leaves the skin's own focus, a change moves it.
    view.focus = CHROME_FOCUS_URL;
    edited.focus = 12;
    check(chrome_apply_focus(&view, &edited, &shown) == 0 && view.focus == CHROME_FOCUS_URL, "first_core_focus_is_not_applied", NULL);
    edited.focus = 40;
    check(chrome_apply_focus(&view, &edited, &shown) == 1 && view.focus == CHROME_FOCUS_PANEL && view.focused_panel == 40, "core_focus_into_a_view", NULL);
    edited.focus = 11;
    check(chrome_apply_focus(&view, &edited, &shown) == 1 && view.focus == CHROME_FOCUS_URL && view.url_editor.select_all &&
              strcmp(view.url_editor.text, shown.url) == 0,
          "core_focus_into_the_toolbar", view.url_editor.text);
    edited.focus = 5;
    check(chrome_apply_focus(&view, &edited, &shown) == 1 && view.focus == CHROME_FOCUS_PAGE, "core_focus_into_another_page", NULL);
    check(chrome_apply_focus(&view, &edited, &shown) == 0, "same_core_focus_applied_once", NULL);
    // The same layout through the platform message the core sends.
    PlatformPage page = {{200, 40, 500, 660}, {200, 0, 500, 40}, 5, 4, 102};
    PlatformSeam seam = {9, 8, 1, 697, 0, 6, 700};
    PlatformPanels panels;
    memset(&panels, 0, sizeof panels);
    panels.laid_out = 1;
    panels.page_x = 700;
    panels.page_y = 40;
    panels.page_width = 300;
    panels.page_height = 660;
    panels.page_id = 12;
    panels.focus = 5;
    panels.other_count = 1;
    panels.others = &page;
    panels.seam_count = 1;
    panels.seams = &seam;
    ChromeLayout copied;
    chrome_layout_from_panels(&copied, &panels);
    check(copied.page.x == 700 && copied.page_id == 12 && copied.focus == 5 && copied.other_count == 1 && copied.others[0].tab == 102 &&
              copied.others[0].toolbar.width == 500 && copied.seam_count == 1 && copied.seams[0].vertical && copied.seams[0].band.x == 697,
          "layout_from_panels_copies_all", NULL);
}


// ---- #107: the phone's chrome drawn by the core --------------------------------------------------------

// chrome_phone_layout and config_shipped_phone place the pieces at the same floats, for every
// room the skin can post (console open or closed, tab strip shown or hidden).
static void test_phone_layout_is_shipped(void)
{
    char error[300];
    ConfigTree *config = config_tree_parse(config_shipped_phone, strlen(config_shipped_phone), NULL, 0, 1, error, sizeof error);
    check(config != NULL, "phone_shipped_config_parses", error);
    if (!config)
        return;
    Arena *arena = arena_create(64 * 1024);
    float sizes[][2] = {{412, 800}, {412, 380}, {360, 640}, {800, 360}, {412, 915.4f}, {393, 787.3f}, {300, 200}, {412, 120}, {50, 20}};
    uint32_t equal = 0;
    uint32_t total = 0;
    char first_difference[300] = "";
    for (uint32_t size = 0; size < sizeof sizes / sizeof sizes[0]; size++) {
        for (int flags = 0; flags <= 3; flags++) {
            arena_reset(arena);
            PanelTree tree;
            panel_tree_from_config(config, arena, sizes[size][0], sizes[size][1], flags, &tree);
            ChromeLayout expected;
            memset(&expected, 0, sizeof expected);
            chrome_phone_layout(sizes[size][0], sizes[size][1], flags, &expected);
            ChromeLayout got;
            memset(&got, 0, sizeof got);
            int32_t pieces[4] = {tree.page, tree.tabs, tree.toolbar, tree.console};
            ChromeRect *rects[4] = {&got.page, &got.tabs, &got.toolbar, &got.console};
            for (uint32_t piece = 0; piece < 4; piece++) {
                if (pieces[piece] >= 0)
                    *rects[piece] = (ChromeRect){tree.nodes[pieces[piece]].x, tree.nodes[pieces[piece]].y, tree.nodes[pieces[piece]].width,
                                                 tree.nodes[pieces[piece]].height};
            }
            total++;
            if (tree.root >= 0 && !tree.fallback && memcmp(&got, &expected, sizeof got) == 0)
                equal++;
            else if (!first_difference[0])
                snprintf(first_difference, sizeof first_difference,
                         "%gx%g flags %d: page %g+%g vs %g+%g; console %g+%g vs %g+%g; tabs %g+%g vs %g+%g; toolbar %g+%g vs %g+%g",
                         (double)sizes[size][0], (double)sizes[size][1], flags, (double)got.page.y, (double)got.page.height,
                         (double)expected.page.y, (double)expected.page.height, (double)got.console.y, (double)got.console.height,
                         (double)expected.console.y, (double)expected.console.height, (double)got.tabs.y, (double)got.tabs.height,
                         (double)expected.tabs.y, (double)expected.tabs.height, (double)got.toolbar.y, (double)got.toolbar.height,
                         (double)expected.toolbar.y, (double)expected.toolbar.height);
        }
    }
    snprintf(error, sizeof error, "%u of %u equal; %.240s", equal, total, first_difference);
    check(equal == total, "phone_layout_is_the_phone_shipped_layout", error);
    // What the owner will see by default: the bar at the bottom edge, 48 px, the page above it.
    ChromeLayout phone;
    memset(&phone, 0, sizeof phone);
    chrome_phone_layout(412, 800, PANEL_AREA_NO_TABS, &phone);
    check(phone.toolbar.y == 752 && phone.toolbar.height == 48 && phone.page.y == 0 && phone.page.height == 752 && phone.tabs.height == 0 &&
              phone.console.height == 0,
          "phone_layout_bar_at_the_bottom", NULL);
    chrome_phone_layout(412, 800, PANEL_AREA_CONSOLE, &phone);
    check(phone.tabs.height == 40 && phone.tabs.y + 40 == phone.toolbar.y && phone.console.y + phone.console.height == phone.tabs.y &&
              phone.console.height >= 140,
          "phone_layout_strip_and_console_above_the_bar", NULL);
    arena_destroy(arena);
    config_tree_release(config);
}

static ChromePhone phone;

static void phone_reset(uint32_t tabs)
{
    chrome_phone_free(&phone);
    memset(&phone, 0, sizeof phone);
    phone.shown.tab_count = tabs;
    for (uint32_t index = 0; index < tabs; index++) {
        phone.shown.tab_ids[index] = 100 + index;
        snprintf(phone.shown.tab_labels[index], sizeof phone.shown.tab_labels[index], "Tab %u", index);
    }
    strcpy(phone.shown.url, "https://example.com/");
    strcpy(phone.shown.title, "Example Domain");
    chrome_phone_build(&phone, 412, 800, &metrics);
}

static const ChromeHit *phone_hit(int kind)
{
    for (uint32_t index = 0; index < phone.view.hit_count; index++) {
        if (phone.view.hits[index].kind == kind)
            return &phone.view.hits[index];
    }
    return NULL;
}

static ChromeAction touch_at(ChromeTouchKind kind, float x, float y, float dx, float dy)
{
    ChromeTouch touch = {kind, x, y, dx, dy};
    ChromeAction action;
    chrome_phone_touch(&phone, &touch, &action);
    return action;
}

static ChromeAction tap_hit(int kind)
{
    const ChromeHit *hit = phone_hit(kind);
    if (!hit) {
        ChromeAction none;
        memset(&none, 0, sizeof none);
        return none;
    }
    return touch_at(CHROME_TOUCH_TAP, hit->x + hit->width / 2, hit->y + hit->height / 2, 0, 0);
}

static int is_command(const ChromeAction *action, const char *name, const char *argument)
{
    return action->kind == CHROME_ACTION_COMMAND && strcmp(action->command, name) == 0 && action->argument_length == strlen(argument) &&
           memcmp(action->argument, argument, action->argument_length) == 0;
}

// Whether the list holds a text item with exactly this text.
static int list_has_text(const char *list, size_t list_length, const char *text)
{
    size_t at = 16;
    size_t length = strlen(text);
    while (at + 8 <= list_length) {
        uint32_t command;
        memcpy(&command, list + at, 4);
        if (command == DISPLAY_RECT) {
            at += 28;
        } else if (command == DISPLAY_TEXT) {
            uint32_t text_length;
            memcpy(&text_length, list + at + 24, 4);
            if (text_length == length && memcmp(list + at + 28, text, length) == 0)
                return 1;
            at += 28 + ((text_length + 3) & ~3u);
        } else if (command == DISPLAY_CLIP_PUSH) {
            at += 20;
        } else {
            at += 8;
        }
    }
    return 0;
}

static void test_phone_toolbar(void)
{
    phone_reset(3);
    ChromeRect toolbar = {0, 752, 412, 48};
    const ChromeHit *back = phone_hit(CHROME_HIT_BACK);
    const ChromeHit *url = phone_hit(CHROME_HIT_URL);
    const ChromeHit *tabs = phone_hit(CHROME_HIT_TABS_TOGGLE);
    const ChromeHit *console = phone_hit(CHROME_HIT_CONSOLE_TOGGLE);
    int all = back && url && tabs && console;
    check(all, "phone_toolbar_has_back_url_tabs_console", NULL);
    if (!all)
        return;
    check(back->y == toolbar.y && back->height == toolbar.height && back->width == CHROME_PHONE_BUTTON_WIDTH && back->x < url->x &&
              url->x + url->width <= tabs->x && tabs->x + tabs->width <= console->x && console->x + console->width <= 412,
          "phone_toolbar_order_left_to_right_at_the_bottom", NULL);
    check(!phone_hit(CHROME_HIT_FORWARD) && !phone_hit(CHROME_HIT_RELOAD) && !phone_hit(CHROME_HIT_TAB),
          "phone_toolbar_no_forward_reload_or_strip_until_shown", NULL);
    check(list_has_text(phone.view.list, phone.view.list_length, "Example Domain") && list_has_text(phone.view.list, phone.view.list_length, "3"),
          "phone_toolbar_shows_title_and_tab_count", NULL);
    phone.shown.loading = 1;
    chrome_phone_build(&phone, 412, 800, &metrics);
    check(list_has_text(phone.view.list, phone.view.list_length, "https://example.com/"), "phone_toolbar_shows_url_while_loading", NULL);
    phone.shown.loading = 0;
    check(list_well_formed_bytes(phone.view.list, phone.view.list_length), "phone_toolbar_list_well_formed", NULL);
}

static void test_phone_touch(void)
{
    phone_reset(3);
    ChromeAction action = tap_hit(CHROME_HIT_BACK);
    check(action.kind == CHROME_ACTION_BACKGROUND, "phone_back_without_history_backgrounds", NULL);
    phone.shown.can_go_back = 1;
    action = tap_hit(CHROME_HIT_BACK);
    check(is_command(&action, "back", ""), "phone_back_tap_goes_back", NULL);
    const ChromeHit *back = phone_hit(CHROME_HIT_BACK);
    action = touch_at(CHROME_TOUCH_LONG_PRESS, back->x + 4, back->y + 4, 0, 0);
    check(is_command(&action, "forward", ""), "phone_back_long_press_goes_forward", NULL);
    const ChromeHit *url = phone_hit(CHROME_HIT_URL);
    action = touch_at(CHROME_TOUCH_LONG_PRESS, url->x + 20, url->y + 4, 0, 0);
    check(action.kind == CHROME_ACTION_SEARCH_ENGINES, "phone_url_long_press_search_engines", NULL);
    action = tap_hit(CHROME_HIT_CONSOLE_TOGGLE);
    check(is_command(&action, "console.toggle", ""), "phone_console_button_posts_the_command", NULL);

    // Swipes from the bar: left is the next tab, right the previous, no wrap; up opens the field.
    phone.shown.active = 1;
    float y = 752 + 24;
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, -80, 10);
    check(is_command(&action, "tab.switch", "102"), "phone_swipe_left_next_tab", NULL);
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, 80, -10);
    check(is_command(&action, "tab.switch", "100"), "phone_swipe_right_previous_tab", NULL);
    phone.shown.active = 2;
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, -80, 0);
    check(action.kind == CHROME_ACTION_NONE, "phone_swipe_left_on_the_last_tab_nothing", NULL);
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, -30, 0);
    check(action.kind == CHROME_ACTION_NONE, "phone_swipe_under_48_px_nothing", NULL);
    action = touch_at(CHROME_TOUCH_SWIPE, 200, 300, -80, 0);
    check(action.kind == CHROME_ACTION_NONE, "phone_swipe_off_the_bar_nothing", NULL);
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, 20, -60);
    check(action.kind == CHROME_ACTION_EDIT && action.keyboard == 1 && phone.view.focus == CHROME_FOCUS_URL &&
              strcmp(phone.view.url_editor.text, "https://example.com/") == 0 && phone.view.url_editor.select_all,
          "phone_swipe_up_opens_the_url_field", NULL);
    action = touch_at(CHROME_TOUCH_SWIPE, 200, y, 80, 0);
    check(action.kind == CHROME_ACTION_NONE, "phone_no_swipes_while_the_field_is_edited", NULL);
    check(chrome_phone_page_tapped(&phone) == 1 && phone.view.focus == CHROME_FOCUS_PAGE, "phone_page_tap_leaves_the_field", NULL);
    check(chrome_phone_page_tapped(&phone) == 0, "phone_page_tap_without_editor_keeps_the_keyboard", NULL);

    // The tabs button shows the strip: the room changes and the strip's hits come after the core
    // (or the shipped arithmetic) gives it a rect.
    action = tap_hit(CHROME_HIT_TABS_TOGGLE);
    check(action.kind == CHROME_ACTION_AREA && !(chrome_phone_area_flags(&phone) & PANEL_AREA_NO_TABS), "phone_tabs_button_shows_the_strip", NULL);
    chrome_phone_build(&phone, 412, 800, &metrics);
    check(phone_hit(CHROME_HIT_TAB) != NULL && phone_hit(CHROME_HIT_NEW_TAB) != NULL, "phone_strip_drawn_when_shown", NULL);
    action = tap_hit(CHROME_HIT_TAB);
    check(is_command(&action, "tab.switch", "100"), "phone_strip_tab_switches", NULL);
    action = tap_hit(CHROME_HIT_NEW_TAB);
    check(is_command(&action, "tab.new", ""), "phone_strip_new_tab", NULL);

    check(chrome_phone_owner(&phone, 200, 100) == 0 && chrome_phone_owner(&phone, 200, 790) == 1, "phone_owner_page_and_bar", NULL);
    ChromeRect page = chrome_phone_page(&phone);
    check(page.y == 0 && page.height == 800 - 48 - 40, "phone_page_rect_above_strip_and_bar", NULL);
}

static void test_phone_keyboard(void)
{
    phone_reset(1);
    ChromeAction action = tap_hit(CHROME_HIT_URL);
    check(action.kind == CHROME_ACTION_EDIT && action.keyboard == 1 && chrome_phone_editor(&phone) == &phone.view.url_editor,
          "phone_url_tap_takes_the_keyboard", NULL);
    // The IME composes "exa" inside "exa|": underlined, caret at the end.
    chrome_phone_mirror(&phone, "exa", 3, 3, 3, 0, 3);
    chrome_phone_build(&phone, 412, 800, &metrics);
    const ChromeLineEditor *editor = &phone.view.url_editor;
    check(editor->length == 3 && editor->caret == 3 && editor->composition_start == 0 && editor->composition_end == 3 && !editor->select_all,
          "phone_mirror_text_caret_composition", NULL);
    check(list_has_text(phone.view.list, phone.view.list_length, "exa"), "phone_mirror_text_drawn", NULL);
    // A selection inside the text; offsets past the end or inside a code point are clamped.
    chrome_phone_mirror(&phone, "a\xC3\xA9z", 4, 1, 99, 2, 2);
    check(editor->selection_start == 1 && editor->selection_end == 4 && editor->caret == 4 && editor->composition_end == editor->composition_start,
          "phone_mirror_offsets_clamped", NULL);
    chrome_phone_mirror(&phone, "a\xC3\xA9z", 4, 0, 4, 0, 0);
    check(editor->select_all, "phone_mirror_whole_selection_is_select_all", NULL);
    chrome_phone_mirror(&phone, "example.org", 11, 11, 11, 0, 0);
    chrome_phone_enter(&phone, &action);
    check(is_command(&action, "navigate", "example.org") && action.keyboard == -1 && phone.view.focus == CHROME_FOCUS_PAGE,
          "phone_enter_navigates", NULL);

    // The palette: ">" lists commands above the bar (it opens upward at the window's bottom).
    ChromeAction skin;
    chrome_phone_skin_command(&phone, "palette.open", "", 0, &skin);
    check(skin.kind == CHROME_ACTION_EDIT && strcmp(phone.view.url_editor.text, ">") == 0, "phone_palette_open_command", NULL);
    chrome_phone_mirror(&phone, ">tab.new", 8, 8, 8, 0, 0);
    chrome_phone_build(&phone, 412, 800, &metrics);
    const ChromeHit *entry = phone_hit(CHROME_HIT_PALETTE_ENTRY);
    check(entry != NULL && entry->y + entry->height <= 752, "phone_palette_above_the_bar", NULL);
    action = tap_hit(CHROME_HIT_PALETTE_ENTRY);
    check(action.kind == CHROME_ACTION_COMMAND && strcmp(action.command, "tab.new") == 0 && action.keyboard == -1, "phone_palette_row_tap_runs_it",
          NULL);

    // The console: toggled by the core's command, its input takes the keyboard, Enter sends.
    chrome_phone_skin_command(&phone, "console.toggle", "", 0, &skin);
    check(skin.kind == CHROME_ACTION_AREA && phone.view.console_open && (chrome_phone_area_flags(&phone) & PANEL_AREA_CONSOLE),
          "phone_console_toggle_opens", NULL);
    chrome_phone_build(&phone, 412, 800, &metrics);
    action = tap_hit(CHROME_HIT_CONSOLE_INPUT);
    check(action.kind == CHROME_ACTION_EDIT && chrome_phone_editor(&phone) == &phone.view.console_editor, "phone_console_input_takes_the_keyboard",
          NULL);
    chrome_phone_mirror(&phone, "1+1", 3, 3, 3, 0, 0);
    chrome_phone_enter(&phone, &action);
    check(action.kind == CHROME_ACTION_CONSOLE_LINE && action.argument_length == 3 && memcmp(action.argument, "1+1", 3) == 0 &&
              phone.view.console_editor.length == 0,
          "phone_console_enter_sends_the_line", NULL);
    chrome_phone_back(&phone, &action);
    check(action.kind == CHROME_ACTION_REDRAW && action.keyboard == -1 && phone.view.focus == CHROME_FOCUS_PAGE, "phone_back_leaves_the_editor", NULL);
    phone.shown.can_go_back = 1;
    chrome_phone_back(&phone, &action);
    check(is_command(&action, "back", ""), "phone_back_key_goes_back", NULL);
    chrome_phone_skin_command(&phone, "console.toggle", "", 0, &skin);
    check(!phone.view.console_open, "phone_console_toggle_closes", NULL);
    chrome_phone_free(&phone);
}

int main(void)
{
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.5f;
        metrics.fallback_advance[face] = 0.5f;
    }
    metrics.wide_advance = 1.0f;
    test_editor();
    test_url_enter();
    test_palette_move();
    test_build();
    test_default_is_shipped();
    test_panels_pieces();
    test_phone_layout_is_shipped();
    test_phone_toolbar();
    test_phone_touch();
    test_phone_keyboard();
    chrome_view_free(&view);
    return check_summary("chrome");
}
