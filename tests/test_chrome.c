// The desktop chrome in the core (#105): the line editors, the URL field's Enter and palette, and
// the list and hits chrome_build makes. Pixels are checked elsewhere (tests/chrome-screens.sh
// compares the Linux skin's screens before and after); this checks the decisions.
#include <stdlib.h>
#include <string.h>

#include "browser.h"
#include "check.h"
#include "chrome.h"
#include "layout.h"

static FontMetrics metrics;

static ChromeView view;
static ChromeShown shown;
static ChromeSelect select_shown;

static ChromeFrame frame_for(float width, float height)
{
    ChromeFrame frame = {
        .width = width,
        .height = height,
        .shown = &shown,
        .select = &select_shown,
        .console = NULL,
        .console_length = 0,
        .page_left = 0,
        .page_top = CHROME_HEIGHT,
        .page_height = height - CHROME_HEIGHT,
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
static int list_well_formed(void)
{
    if (view.list_length < 16)
        return 0;
    uint32_t magic;
    uint32_t count;
    memcpy(&magic, view.list, 4);
    memcpy(&count, view.list + 4, 4);
    if (magic != DISPLAY_LIST_MAGIC)
        return 0;
    size_t at = 16;
    uint32_t found = 0;
    while (at < view.list_length) {
        uint32_t command;
        memcpy(&command, view.list + at, 4);
        if (command == DISPLAY_RECT) {
            at += 28;
        } else if (command == DISPLAY_TEXT) {
            uint32_t length;
            memcpy(&length, view.list + at + 24, 4);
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
    return at == view.list_length && found == count;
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
    check(hits_of_kind(CHROME_HIT_RELOAD) == 1 && hits_of_kind(CHROME_HIT_STOP) == 0, "build_reload_when_idle", NULL);
    shown.loading = 1;
    chrome_build(&view, &frame, &metrics);
    check(hits_of_kind(CHROME_HIT_STOP) == 1 && hits_of_kind(CHROME_HIT_RELOAD) == 0, "build_stop_while_loading", NULL);
    check(hits_of_kind(CHROME_HIT_CONSOLE_INPUT) == 0, "build_no_console_when_closed", NULL);

    view.console_open = 1;
    check(chrome_console_height(&view, 800) == 320 && chrome_area_height(&view, 800) == 800 - CHROME_HEIGHT - 320, "console_takes_four_tenths", NULL);
    check(chrome_console_height(&view, 200) == 140 && chrome_area_height(&view, 200) == 0, "console_at_least_140_area_never_negative", NULL);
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
    chrome_view_free(&view);
    return check_summary("chrome");
}
