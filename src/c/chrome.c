// The desktop chrome as one display list (#105). chrome.h has the why; this is the code both
// desktop skins carried before, moved here without changing a coordinate or a colour: the
// before/after screenshots (tests/chrome-screens.sh) compare byte for byte.
#include "chrome.h"

#include "browser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the display list -------------------------------------------------------------------------

static int list_reserve(ChromeView *view, size_t more)
{
    if (view->list_length + more <= view->list_capacity)
        return 1;
    size_t capacity = view->list_capacity ? view->list_capacity * 2 : 65536;
    while (capacity < view->list_length + more)
        capacity *= 2;
    char *grown = realloc(view->list, capacity);
    if (!grown)
        return 0;
    view->list = grown;
    view->list_capacity = capacity;
    return 1;
}

static void list_word(ChromeView *view, uint32_t value)
{
    memcpy(view->list + view->list_length, &value, 4);
    view->list_length += 4;
}

static void list_float(ChromeView *view, float value)
{
    memcpy(view->list + view->list_length, &value, 4);
    view->list_length += 4;
}

static void list_count(ChromeView *view)
{
    uint32_t count;
    memcpy(&count, view->list + 4, 4);
    count++;
    memcpy(view->list + 4, &count, 4);
}

static void list_rect(ChromeView *view, float x, float y, float width, float height, uint32_t color, uint32_t flags)
{
    if (!list_reserve(view, 28))
        return;
    list_word(view, DISPLAY_RECT);
    list_float(view, x);
    list_float(view, y);
    list_float(view, width);
    list_float(view, height);
    list_word(view, color);
    list_word(view, flags);
    list_count(view);
}

static void list_text(ChromeView *view, float x, float baseline, float size, uint32_t flags, uint32_t color, const char *text, size_t length)
{
    size_t padded = (length + 3) & ~(size_t)3;
    if (length == 0 || !list_reserve(view, 28 + padded))
        return;
    list_word(view, DISPLAY_TEXT);
    list_float(view, x);
    list_float(view, baseline);
    list_float(view, size);
    list_word(view, flags);
    list_word(view, color);
    list_word(view, (uint32_t)length);
    memcpy(view->list + view->list_length, text, length);
    memset(view->list + view->list_length + length, 0, padded - length);
    view->list_length += padded;
    list_count(view);
}

static void list_clip(ChromeView *view, float x, float y, float width, float height)
{
    if (!list_reserve(view, 20))
        return;
    list_word(view, DISPLAY_CLIP_PUSH);
    list_float(view, x);
    list_float(view, y);
    list_float(view, width);
    list_float(view, height);
    list_count(view);
}

static void list_unclip(ChromeView *view)
{
    if (!list_reserve(view, 8))
        return;
    list_word(view, DISPLAY_CLIP_POP);
    list_word(view, 0);
    list_count(view);
}

static void add_hit(ChromeView *view, int kind, float x, float y, float width, float height, uint32_t value)
{
    if (view->hit_count == CHROME_HITS)
        return;
    ChromeHit *hit = &view->hits[view->hit_count++];
    hit->kind = kind;
    hit->x = x;
    hit->y = y;
    hit->width = width;
    hit->height = height;
    hit->value = value;
}

const ChromeHit *chrome_hit_at(const ChromeView *view, float x, float y)
{
    // Last added wins: overlays are added after what they cover.
    for (uint32_t index = view->hit_count; index > 0; index--) {
        const ChromeHit *hit = &view->hits[index - 1];
        if (x >= hit->x && x < hit->x + hit->width && y >= hit->y && y < hit->y + hit->height)
            return hit;
    }
    return NULL;
}

void chrome_view_free(ChromeView *view)
{
    free(view->list);
    view->list = NULL;
    view->list_length = 0;
    view->list_capacity = 0;
}

// The longest prefix of text (whole code points) no wider than width.
static size_t fitting_prefix(const FontMetrics *metrics, int face, float size, const char *text, size_t length, float width)
{
    if (layout_measure_text(metrics, face, size, text, length) <= width)
        return length;
    size_t fitting = 0;
    size_t at = 0;
    while (at < length) {
        size_t next = at + 1;
        while (next < length && ((unsigned char)text[next] & 0xC0) == 0x80)
            next++;
        if (layout_measure_text(metrics, face, size, text, next) > width)
            break;
        fitting = next;
        at = next;
    }
    return fitting;
}

// ---- line editors -----------------------------------------------------------------------------

void chrome_editor_set(ChromeLineEditor *editor, const char *text, size_t length)
{
    if (length >= sizeof editor->text)
        length = sizeof editor->text - 1;
    memcpy(editor->text, text, length);
    editor->text[length] = 0;
    editor->length = length;
    editor->caret = length;
    editor->select_all = 0;
    editor->selection_start = length;
    editor->selection_end = length;
    editor->composition_start = 0;
    editor->composition_end = 0;
}

// A byte offset clamped to the text and moved back onto a code point's first byte: the platform
// field counts in UTF-16 units and the skin converts, so a stale offset must not split a character.
static size_t code_point_start(const ChromeLineEditor *editor, size_t at)
{
    if (at > editor->length)
        at = editor->length;
    while (at > 0 && at < editor->length && ((unsigned char)editor->text[at] & 0xC0) == 0x80)
        at--;
    return at;
}

void chrome_editor_mirror(ChromeLineEditor *editor, const char *text, size_t length, size_t selection_start, size_t selection_end,
                          size_t composition_start, size_t composition_end)
{
    chrome_editor_set(editor, text, length);
    size_t start = code_point_start(editor, selection_start);
    size_t end = code_point_start(editor, selection_end);
    editor->selection_start = start < end ? start : end;
    editor->selection_end = start < end ? end : start;
    editor->caret = end;
    editor->select_all = editor->length > 0 && editor->selection_start == 0 && editor->selection_end == editor->length;
    size_t composing_start = code_point_start(editor, composition_start);
    size_t composing_end = code_point_start(editor, composition_end);
    editor->composition_start = composing_start < composing_end ? composing_start : composing_end;
    editor->composition_end = composing_start < composing_end ? composing_end : composing_start;
}

void chrome_editor_insert(ChromeLineEditor *editor, const char *text, size_t length)
{
    if (editor->select_all) {
        editor->length = 0;
        editor->caret = 0;
        editor->select_all = 0;
    }
    if (editor->length + length >= sizeof editor->text)
        return;
    memmove(editor->text + editor->caret + length, editor->text + editor->caret, editor->length - editor->caret);
    memcpy(editor->text + editor->caret, text, length);
    editor->length += length;
    editor->caret += length;
    editor->text[editor->length] = 0;
}

static size_t previous_code_point(const ChromeLineEditor *editor, size_t at)
{
    if (at == 0)
        return 0;
    at--;
    while (at > 0 && ((unsigned char)editor->text[at] & 0xC0) == 0x80)
        at--;
    return at;
}

static size_t next_code_point(const ChromeLineEditor *editor, size_t at)
{
    if (at >= editor->length)
        return editor->length;
    at++;
    while (at < editor->length && ((unsigned char)editor->text[at] & 0xC0) == 0x80)
        at++;
    return at;
}

static void editor_erase(ChromeLineEditor *editor, size_t from, size_t to)
{
    memmove(editor->text + from, editor->text + to, editor->length - to);
    editor->length -= to - from;
    editor->text[editor->length] = 0;
    editor->caret = from;
}

int chrome_editor_key(ChromeLineEditor *editor, ChromeEditKey key)
{
    switch (key) {
    case CHROME_EDIT_SELECT_ALL:
        editor->select_all = 1;
        editor->caret = editor->length;
        return 1;
    case CHROME_EDIT_BACKSPACE:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret > 0)
            editor_erase(editor, previous_code_point(editor, editor->caret), editor->caret);
        editor->select_all = 0;
        return 1;
    case CHROME_EDIT_DELETE:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret < editor->length)
            editor_erase(editor, editor->caret, next_code_point(editor, editor->caret));
        editor->select_all = 0;
        return 1;
    case CHROME_EDIT_LEFT:
        editor->caret = editor->select_all ? 0 : previous_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case CHROME_EDIT_RIGHT:
        editor->caret = editor->select_all ? editor->length : next_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case CHROME_EDIT_HOME:
        editor->caret = 0;
        editor->select_all = 0;
        return 1;
    case CHROME_EDIT_END:
        editor->caret = editor->length;
        editor->select_all = 0;
        return 1;
    default:
        return 0;
    }
}

ChromeLineEditor *chrome_focused_editor(ChromeView *view)
{
    switch (view->focus) {
    case CHROME_FOCUS_URL:
        return &view->url_editor;
    case CHROME_FOCUS_CONSOLE:
        return &view->console_editor;
    case CHROME_FOCUS_FIELD:
        return &view->field_editor;
    default:
        return NULL;
    }
}

// ---- geometry ---------------------------------------------------------------------------------

void chrome_default_layout(float width, float height, int console_open, ChromeLayout *layout)
{
    // The order of the operations is panels.c place()'s for the shipped lines: the console's
    // share first (0.4 of the window, floored at 140), the column is what is left, and the page
    // is the column minus the two fixed bars. Equal floats, so equal pixels.
    // #106's fields: no ids, no other page, no seam (the arrays are read only up to the counts;
    // not a memset of the ~1.1 KB, which a skin pays per paint until the core answers).
    layout->page_id = 0;
    layout->toolbar_id = 0;
    layout->console_id = 0;
    layout->focus = 0;
    layout->other_count = 0;
    layout->seam_count = 0;
    float console = 0;
    if (console_open) {
        console = 0.4f / (0.6f + 0.4f) * height;
        if (console < 140)
            console = 140 < height ? 140 : height;
    }
    float column = height - console;
    if (column < 0)
        column = 0;
    float tabs = CHROME_TAB_STRIP_HEIGHT < column ? CHROME_TAB_STRIP_HEIGHT : column;
    float toolbar = CHROME_TOOLBAR_HEIGHT < column - tabs ? CHROME_TOOLBAR_HEIGHT : column - tabs;
    float page = column - tabs - toolbar;
    layout->tabs = (ChromeRect){0, 0, width, tabs};
    layout->toolbar = (ChromeRect){0, tabs, width, toolbar};
    layout->page = (ChromeRect){0, tabs + toolbar, width, page > 0 ? page : 0};
    layout->console = (ChromeRect){0, column, width, console};
}

void chrome_phone_layout(float width, float height, int area_flags, ChromeLayout *layout)
{
    // panels.c place() over config_shipped_phone, step for step: the fixed bars first (the tab
    // strip only while shown), then the shares of what is left: the console's 0.4 of (0.6 + 0.4),
    // floored at 140 px, and the page the rest as a subtraction. Then top to bottom in file order:
    // page, console, tab strip, toolbar.
    layout->page_id = 0;
    layout->toolbar_id = 0;
    layout->console_id = 0;
    layout->focus = 0;
    layout->other_count = 0;
    layout->seam_count = 0;
    float left = height;
    float tabs = 0;
    if (!(area_flags & PANEL_AREA_NO_TABS)) {
        tabs = 40 < left ? 40 : left;
        left -= tabs;
    }
    float toolbar = CHROME_PHONE_TOOLBAR_HEIGHT < left ? CHROME_PHONE_TOOLBAR_HEIGHT : left;
    left -= toolbar;
    float console = 0;
    if (area_flags & PANEL_AREA_CONSOLE) {
        console = 0.4f / (0.6f + 0.4f) * left;
        if (console < 140)
            console = 140 < left ? 140 : left;
    }
    float page = left - console;
    if (page < 0)
        page = 0;
    layout->page = (ChromeRect){0, 0, width, page};
    layout->console = (ChromeRect){0, page, width, console};
    layout->tabs = (ChromeRect){0, page + console, width, tabs};
    layout->toolbar = (ChromeRect){0, page + console + tabs, width, toolbar};
}

void chrome_layout_from_panels(ChromeLayout *layout, const PlatformPanels *panels)
{
    memset(layout, 0, sizeof *layout);
    layout->page = (ChromeRect){panels->page_x, panels->page_y, panels->page_width, panels->page_height};
    layout->tabs = (ChromeRect){panels->tabs.x, panels->tabs.y, panels->tabs.width, panels->tabs.height};
    layout->toolbar = (ChromeRect){panels->toolbar.x, panels->toolbar.y, panels->toolbar.width, panels->toolbar.height};
    layout->console = (ChromeRect){panels->console.x, panels->console.y, panels->console.width, panels->console.height};
    layout->page_id = panels->page_id;
    layout->toolbar_id = panels->toolbar_id;
    layout->console_id = panels->console_id;
    layout->focus = panels->focus;
    for (uint32_t index = 0; index < panels->other_count && layout->other_count < CHROME_OTHER_PAGES; index++) {
        const PlatformPage *page = &panels->others[index];
        ChromeOtherPage *other = &layout->others[layout->other_count++];
        other->page = (ChromeRect){page->page.x, page->page.y, page->page.width, page->page.height};
        other->toolbar = (ChromeRect){page->toolbar.x, page->toolbar.y, page->toolbar.width, page->toolbar.height};
        other->page_id = page->page_id;
        other->tab = page->tab;
    }
    for (uint32_t index = 0; index < panels->seam_count && layout->seam_count < CHROME_SEAMS; index++) {
        const PlatformSeam *seam = &panels->seams[index];
        ChromeSeam *copy = &layout->seams[layout->seam_count++];
        copy->band = (ChromeRect){seam->x, seam->y, seam->width, seam->height};
        copy->split = seam->split;
        copy->before = seam->before;
        copy->vertical = seam->vertical;
    }
}

int chrome_apply_focus(ChromeView *view, const ChromeLayout *layout, const ChromeShown *shown)
{
    if (layout->focus == view->core_focus)
        return 0;
    // The first answer only says where the core starts (the page): the skin's own focus (the URL
    // field of a new empty tab) stands.
    int first = view->core_focus == 0;
    view->core_focus = layout->focus;
    if (layout->focus == 0 || first)
        return 0;
    if (layout->focus == layout->toolbar_id) {
        chrome_editor_set(&view->url_editor, shown->url, strlen(shown->url));
        view->url_editor.select_all = 1;
        view->palette_selected = 0;
        view->focus = CHROME_FOCUS_URL;
    } else if (layout->focus == layout->console_id) {
        view->focus = CHROME_FOCUS_CONSOLE;
    } else if (layout->focus == layout->page_id) {
        view->focus = CHROME_FOCUS_PAGE;
    } else {
        int page = 0;
        for (uint32_t index = 0; index < layout->other_count; index++)
            page |= layout->others[index].page_id == layout->focus;
        view->focus = page ? CHROME_FOCUS_PAGE : CHROME_FOCUS_PANEL;
        view->focused_panel = page ? 0 : layout->focus;
    }
    return 1;
}

// ---- the palette ------------------------------------------------------------------------------

void chrome_palette_move(ChromeView *view, int down)
{
    BrowserPalette palette;
    browser_palette(view->url_editor.text, view->url_editor.length, &palette);
    uint32_t shown = palette.count < CHROME_PALETTE_ROWS_SHOWN ? palette.count : CHROME_PALETTE_ROWS_SHOWN;
    if (shown > 0)
        view->palette_selected = (view->palette_selected + (down ? 1 : shown - 1)) % shown;
}

int chrome_url_enter(ChromeView *view, int32_t entry, const char **name, const char **argument, size_t *argument_length)
{
    ChromeLineEditor *editor = &view->url_editor;
    BrowserPalette palette;
    browser_palette(editor->text, editor->length, &palette);
    uint32_t chosen = entry >= 0 ? (uint32_t)entry : view->palette_selected;
    if (palette.mode != PALETTE_ADDRESS && chosen < palette.count) {
        const BrowserCommand *command = &browser_commands[palette.entries[chosen].command];
        view->focus = CHROME_FOCUS_PAGE;
        *name = command->name;
        *argument = palette.argument;
        *argument_length = command->argument == COMMAND_ARGUMENT_NONE ? 0 : palette.argument_length;
        return 1;
    }
    if (palette.mode == PALETTE_COMMANDS)
        return 0;  // nothing matches: the field stays open to fix the word
    view->focus = CHROME_FOCUS_PAGE;
    if (editor->length == 0)
        return 0;
    *name = "navigate";
    *argument = editor->text;
    *argument_length = editor->length;
    return 1;
}

// ---- building ---------------------------------------------------------------------------------

// #106: the tab strip moved to a side of the window (taller than wide): one row per tab, the
// new-tab button under the last.
static void build_tab_list(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, ChromeRect rect)
{
    const ChromeShown *chrome = frame->shown;
    list_rect(view, rect.x, rect.y, rect.width, rect.height, 0xFFDEE1E6u, RECT_FILL);
    list_rect(view, rect.x + rect.width - 1, rect.y, 1, rect.height, 0xFFDADCE0u, RECT_FILL);
    float row = CHROME_TAB_STRIP_HEIGHT - 4;
    float left = rect.x + 6;
    float width = rect.width - 12;
    uint32_t index = 0;
    for (; index < chrome->tab_count; index++) {
        float top = rect.y + 6 + row * (float)index;
        if (top + row * 2 > rect.y + rect.height)
            break;
        int active = index == chrome->active;
        list_rect(view, left, top, width, row - 4, active ? 0xFFFFFFFFu : 0xFFD0D3D9u, RECT_ROUND | (16u << 8));
        const char *label = chrome->tab_labels[index];
        size_t length = strlen(label);
        float room = width - 40;
        size_t shown = fitting_prefix(metrics, FONT_FACE_REGULAR, CHROME_TEXT, label, length, room > 0 ? room : 0);
        list_clip(view, left + 10, top, room > 0 ? room : 0, row - 4);
        list_text(view, left + 10, top + 18, CHROME_TEXT, 0, 0xFF202124u, label, shown);
        list_unclip(view);
        list_text(view, left + width - 22, top + 18, CHROME_TEXT, 0, 0xFF5F6368u, "\xC3\x97", 2);  // ×
        add_hit(view, CHROME_HIT_TAB, left, top, width - 28, row - 4, chrome->tab_ids[index]);
        add_hit(view, CHROME_HIT_TAB_CLOSE, left + width - 28, top, 28, row - 4, chrome->tab_ids[index]);
    }
    float plus_top = rect.y + 6 + row * (float)index;
    list_text(view, left + 10, plus_top + 19, 18, 0, 0xFF5F6368u, "+", 1);
    add_hit(view, CHROME_HIT_NEW_TAB, left, plus_top, width, row - 4, 0);
}

// The tab strip in its rect. Its contents keep their fixed sizes; a taller rect is more strip.
static void build_tabs(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, ChromeRect rect)
{
    if (rect.height > rect.width && rect.height > CHROME_TAB_STRIP_HEIGHT * 2) {
        build_tab_list(view, frame, metrics, rect);
        return;
    }
    const ChromeShown *chrome = frame->shown;
    float left = rect.x;
    float top = rect.y;
    float width = rect.width;
    list_rect(view, left, top, width, rect.height, 0xFFDEE1E6u, RECT_FILL);
    float tab_width = CHROME_TAB_WIDTH;
    if (chrome->tab_count > 0 && tab_width * (float)chrome->tab_count > width - 48)
        tab_width = (width - 48) / (float)chrome->tab_count;
    if (tab_width < 48)
        tab_width = 48;
    for (uint32_t index = 0; index < chrome->tab_count; index++) {
        float x = 8 + tab_width * (float)index;
        if (x + tab_width > width - 40)
            break;
        x += left;
        int active = index == chrome->active;
        list_rect(view, x, top + 6, tab_width - 2, CHROME_TAB_STRIP_HEIGHT - 6, active ? 0xFFFFFFFFu : 0xFFD0D3D9u, RECT_ROUND | (16u << 8));
        const char *label = chrome->tab_labels[index];
        size_t length = strlen(label);
        float room = tab_width - 40;
        size_t shown = fitting_prefix(metrics, FONT_FACE_REGULAR, CHROME_TEXT, label, length, room > 0 ? room : 0);
        list_clip(view, x + 10, top + 6, room > 0 ? room : 0, CHROME_TAB_STRIP_HEIGHT - 6);
        list_text(view, x + 10, top + 25, CHROME_TEXT, 0, 0xFF202124u, label, shown);
        list_unclip(view);
        list_text(view, x + tab_width - 24, top + 25, CHROME_TEXT, 0, 0xFF5F6368u, "\xC3\x97", 2);  // ×
        add_hit(view, CHROME_HIT_TAB, x, top + 6, tab_width - 28, CHROME_TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
        add_hit(view, CHROME_HIT_TAB_CLOSE, x + tab_width - 28, top + 6, 26, CHROME_TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
    }
    float plus_x = 8 + tab_width * (float)chrome->tab_count;
    if (plus_x > width - 40)
        plus_x = width - 40;
    plus_x += left;
    list_text(view, plus_x + 10, top + 25, 18, 0, 0xFF5F6368u, "+", 1);
    add_hit(view, CHROME_HIT_NEW_TAB, plus_x, top + 4, 32, CHROME_TAB_STRIP_HEIGHT - 4, 0);
}

// The toolbar in its rect: back, forward, reload or stop, the URL field, the console button.
static void build_toolbar(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, ChromeRect rect)
{
    const ChromeShown *chrome = frame->shown;
    float left = rect.x;
    float top = rect.y;
    float width = rect.width;
    list_rect(view, left, top, width, rect.height, 0xFFFFFFFFu, RECT_FILL);
    list_rect(view, left, top + CHROME_TOOLBAR_HEIGHT - 1, width, 1, 0xFFDADCE0u, RECT_FILL);
    uint32_t enabled = 0xFF3C4043u;
    uint32_t disabled = 0xFFBDC1C6u;
    list_text(view, left + 12, top + 27, 20, 0, chrome->can_go_back ? enabled : disabled, "\xE2\x86\x90", 3);                             // ←
    list_text(view, left + 12 + CHROME_BUTTON_WIDTH, top + 27, 20, 0, chrome->can_go_forward ? enabled : disabled, "\xE2\x86\x92", 3);  // →
    // While a page loads, the reload button is the stop button, as in other browsers.
    if (chrome->loading)
        list_text(view, left + 12 + CHROME_BUTTON_WIDTH * 2, top + 27, 20, 0, enabled, "\xC3\x97", 2);  // ×
    else
        list_text(view, left + 12 + CHROME_BUTTON_WIDTH * 2, top + 27, 18, 0, enabled, "\xE2\x86\xBB", 3);  // ↻
    add_hit(view, CHROME_HIT_BACK, left + 4, top, CHROME_BUTTON_WIDTH, CHROME_TOOLBAR_HEIGHT, 0);
    add_hit(view, CHROME_HIT_FORWARD, left + 4 + CHROME_BUTTON_WIDTH, top, CHROME_BUTTON_WIDTH, CHROME_TOOLBAR_HEIGHT, 0);
    add_hit(view, chrome->loading ? CHROME_HIT_STOP : CHROME_HIT_RELOAD, left + 4 + CHROME_BUTTON_WIDTH * 2, top, CHROME_BUTTON_WIDTH, CHROME_TOOLBAR_HEIGHT,
            0);
    float url_x = 8 + CHROME_BUTTON_WIDTH * 3 + 8;
    float url_width = width - url_x - 8 - CHROME_BUTTON_WIDTH;
    if (url_width < 40)
        url_width = 40;
    url_x += left;
    view->url_x = url_x;
    view->url_y = top;
    view->url_width = url_width;
    int url_focused = view->focus == CHROME_FOCUS_URL;
    list_rect(view, url_x, top + 6, url_width, CHROME_TOOLBAR_HEIGHT - 12, url_focused ? 0xFFFFFFFFu : 0xFFF1F3F4u, RECT_ROUND | (56u << 8));
    if (url_focused)
        list_rect(view, url_x, top + 6, url_width, CHROME_TOOLBAR_HEIGHT - 12, 0xFF1A73E8u, RECT_OUTLINE | RECT_ROUND | (56u << 8));
    const char *url_text = url_focused ? view->url_editor.text : chrome->url;
    size_t url_length = url_focused ? view->url_editor.length : strlen(chrome->url);
    float text_x = url_x + 14;
    float text_room = url_width - 28;
    // A long URL being edited scrolls so the caret stays in view.
    float caret_offset = url_focused ? layout_measure_text(metrics, FONT_FACE_REGULAR, CHROME_TEXT, url_text, view->url_editor.caret) : 0;
    float shift = caret_offset > text_room ? caret_offset - text_room : 0;
    list_clip(view, text_x, top + 6, text_room > 0 ? text_room : 0, CHROME_TOOLBAR_HEIGHT - 12);
    if (url_focused && view->url_editor.select_all && url_length > 0)
        list_rect(view, text_x - shift, top + 11, layout_measure_text(metrics, FONT_FACE_REGULAR, CHROME_TEXT, url_text, url_length), CHROME_TOOLBAR_HEIGHT - 22,
                  0xFFC8DCF8u, RECT_FILL);
    list_text(view, text_x - shift, top + 25, CHROME_TEXT, 0, 0xFF202124u, url_text, url_length);
    if (url_focused && !view->url_editor.select_all)
        list_rect(view, text_x - shift + caret_offset, top + 12, 1, CHROME_TOOLBAR_HEIGHT - 24, 0xFF202124u, RECT_FILL);
    list_unclip(view);
    add_hit(view, CHROME_HIT_URL, url_x, top + 6, url_width, CHROME_TOOLBAR_HEIGHT - 12, 0);
    list_text(view, left + width - CHROME_BUTTON_WIDTH + 6, top + 26, 15, TEXT_MONOSPACE, view->console_open ? 0xFF1A73E8u : enabled, ">_", 2);
    add_hit(view, CHROME_HIT_CONSOLE_TOGGLE, left + width - CHROME_BUTTON_WIDTH, top, CHROME_BUTTON_WIDTH, CHROME_TOOLBAR_HEIGHT, 0);
    if (chrome->progress > 0 && chrome->progress < 1)
        list_rect(view, left, top + CHROME_TOOLBAR_HEIGHT - 2, width * chrome->progress, 2, 0xFF1A73E8u, RECT_FILL);
}

// #107: the phone's bottom bar, as the native one (MainActivity.buildLayout) laid it out: back
// (enabled while the tab has history either way; a long press goes forward), the URL field (the
// title at rest, the address while edited), the tab count (shows the strip) and the console
// button, 52 px each, the bar's height whatever the layout gave it. The load bar is 3 px on its top
// edge, where the native one sat above it.
static void build_phone_toolbar(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, ChromeRect rect)
{
    const ChromeShown *chrome = frame->shown;
    float left = rect.x;
    float top = rect.y;
    float width = rect.width;
    float height = rect.height;
    float middle = top + height / 2;
    float button = CHROME_PHONE_BUTTON_WIDTH;
    uint32_t enabled = 0xFF3C4043u;
    uint32_t disabled = 0xFFBDC1C6u;
    list_rect(view, left, top, width, height, 0xFFF2F2F5u, RECT_FILL);
    list_rect(view, left, top, width, 1, 0xFFDADCE0u, RECT_FILL);
    int history = chrome->can_go_back || chrome->can_go_forward;
    list_text(view, left + 16, middle + 7, 20, 0, history ? enabled : disabled, "\xE2\x86\x90", 3);  // ←
    add_hit(view, CHROME_HIT_BACK, left + 2, top, button, height, 0);
    float url_x = left + 2 + button + 2;
    float url_width = width - (2 + button + 2) - (button * 2 + 2 + 2);
    if (url_width < 40)
        url_width = 40;
    // The palette hangs from the whole bar on a phone: the field alone is too narrow for a row's
    // label and description.
    view->url_x = left + 4;
    view->url_y = top;
    view->url_width = width - 8;
    int url_focused = view->focus == CHROME_FOCUS_URL;
    float field_top = top + 6;
    float field_height = height - 12;
    list_rect(view, url_x, field_top, url_width, field_height, url_focused ? 0xFFFFFFFFu : 0xFFE8E8ECu, RECT_ROUND | (56u << 8));
    if (url_focused)
        list_rect(view, url_x, field_top, url_width, field_height, 0xFF1A73E8u, RECT_OUTLINE | RECT_ROUND | (56u << 8));
    const ChromeLineEditor *editor = &view->url_editor;
    const char *text = editor->text;
    size_t length = editor->length;
    if (!url_focused) {
        text = chrome->loading || !chrome->title[0] ? chrome->url : chrome->title;
        length = strlen(text);
    }
    float size = 15;
    float baseline = middle + 5;
    float text_x = url_x + 12;
    float text_room = url_width - 24;
    float caret_offset = url_focused ? layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, editor->caret) : 0;
    float shift = caret_offset > text_room ? caret_offset - text_room : 0;
    list_clip(view, text_x, field_top, text_room > 0 ? text_room : 0, field_height);
    if (length == 0) {
        const char *hint = "Search or type a URL";
        list_text(view, text_x, baseline, size, 0, 0xFF80868Bu, hint, strlen(hint));
    }
    if (url_focused && editor->selection_end > editor->selection_start) {
        float from = layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, editor->selection_start);
        float to = layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, editor->selection_end);
        list_rect(view, text_x - shift + from, middle - 10, to - from, 20, 0xFFC8DCF8u, RECT_FILL);
    } else if (url_focused && editor->select_all && length > 0) {
        list_rect(view, text_x - shift, middle - 10, layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, length), 20, 0xFFC8DCF8u, RECT_FILL);
    }
    list_text(view, text_x - shift, baseline, size, 0, 0xFF202124u, text, length);
    // The IME's composing word is underlined, as a platform text field shows it.
    if (url_focused && editor->composition_end > editor->composition_start) {
        float from = layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, editor->composition_start);
        float to = layout_measure_text(metrics, FONT_FACE_REGULAR, size, text, editor->composition_end);
        list_rect(view, text_x - shift + from, baseline + 3, to - from, 1, 0xFF202124u, RECT_FILL);
    }
    int selecting = editor->selection_end > editor->selection_start || editor->select_all;
    if (url_focused && !selecting)
        list_rect(view, text_x - shift + caret_offset, middle - 10, 1, 20, 0xFF1A73E8u, RECT_FILL);
    list_unclip(view);
    add_hit(view, CHROME_HIT_URL, url_x, top, url_width, height, 0);
    float tabs_x = url_x + url_width + 2;
    list_rect(view, tabs_x + 15, middle - 11, 22, 22, view->tabs_shown ? 0xFF1A73E8u : enabled, RECT_OUTLINE | RECT_ROUND | (16u << 8));
    char count[12];
    int count_length = snprintf(count, sizeof count, "%u", chrome->tab_count);
    if (count_length > 0) {
        float count_width = layout_measure_text(metrics, FONT_FACE_REGULAR, 13, count, (size_t)count_length);
        list_text(view, tabs_x + 26 - count_width / 2, middle + 5, 13, 0, view->tabs_shown ? 0xFF1A73E8u : enabled, count, (size_t)count_length);
    }
    add_hit(view, CHROME_HIT_TABS_TOGGLE, tabs_x, top, button, height, 0);
    float console_x = tabs_x + button;
    list_text(view, console_x + 14, middle + 5, 15, TEXT_MONOSPACE, view->console_open ? 0xFF1A73E8u : enabled, ">_", 2);
    add_hit(view, CHROME_HIT_CONSOLE_TOGGLE, console_x, top, button, height, 0);
    if (chrome->progress > 0 && chrome->progress < 1)
        list_rect(view, left, top, width * chrome->progress, 3, 0xFF1A73E8u, RECT_FILL);
}

// #106: the toolbar of a page that is not live: its tab's address, the buttons dimmed (they act
// on the live tab), and one hit over all of it that makes its page live.
static void build_other_toolbar(ChromeView *view, const ChromeFrame *frame, ChromeRect rect, const ChromeOtherPage *other)
{
    const ChromeShown *chrome = frame->shown;
    const char *url = "";
    for (uint32_t index = 0; index < chrome->tab_count; index++) {
        if (chrome->tab_ids[index] == other->tab)
            url = chrome->tab_urls[index];
    }
    float left = rect.x;
    float top = rect.y;
    float width = rect.width;
    uint32_t dimmed = 0xFFBDC1C6u;
    list_rect(view, left, top, width, rect.height, 0xFFFFFFFFu, RECT_FILL);
    list_rect(view, left, top + CHROME_TOOLBAR_HEIGHT - 1, width, 1, 0xFFDADCE0u, RECT_FILL);
    list_text(view, left + 12, top + 27, 20, 0, dimmed, "\xE2\x86\x90", 3);                        // ←
    list_text(view, left + 12 + CHROME_BUTTON_WIDTH, top + 27, 20, 0, dimmed, "\xE2\x86\x92", 3);  // →
    list_text(view, left + 12 + CHROME_BUTTON_WIDTH * 2, top + 27, 18, 0, dimmed, "\xE2\x86\xBB", 3);  // ↻
    float url_x = left + 8 + CHROME_BUTTON_WIDTH * 3 + 8;
    float url_width = width - (8 + CHROME_BUTTON_WIDTH * 3 + 8) - 8;
    if (url_width < 40)
        url_width = 40;
    list_rect(view, url_x, top + 6, url_width, CHROME_TOOLBAR_HEIGHT - 12, 0xFFF1F3F4u, RECT_ROUND | (56u << 8));
    float text_room = url_width - 28;
    size_t length = strlen(url);
    list_clip(view, url_x + 14, top + 6, text_room > 0 ? text_room : 0, CHROME_TOOLBAR_HEIGHT - 12);
    list_text(view, url_x + 14, top + 25, CHROME_TEXT, 0, 0xFF5F6368u, url, length);
    list_unclip(view);
    add_hit(view, CHROME_HIT_OTHER_PAGE, left, top, width, rect.height, other->page_id);
}

static void build_console(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, ChromeRect rect)
{
    float left = rect.x;
    float top = rect.y;
    float width = rect.width;
    float height = rect.height;
    list_rect(view, left, top, width, height, 0xFFFFFFFFu, RECT_FILL);
    list_rect(view, left, top, width, 1, 0xFFDADCE0u, RECT_FILL);
    float input_top = top + height - CHROME_CONSOLE_LINE - 8;
    // The console's last lines that fit above the input line, newest at the bottom.
    float y = input_top - 4;
    const char *text = frame->console ? frame->console : "";
    size_t end = frame->console ? frame->console_length : 0;
    list_clip(view, left, top + 1, width, height - CHROME_CONSOLE_LINE - 10);
    while (end > 0 && y > top + 4) {
        size_t start = end;
        while (start > 0 && text[start - 1] != '\n')
            start--;
        size_t line_length = end - start;
        if (line_length > 0 || start > 0) {
            int error = line_length >= 5 && (memcmp(text + start, "Uncau", 5) == 0 || memcmp(text + start, "Error", 5) == 0);
            list_text(view, left + 8, y, CHROME_CONSOLE_TEXT, TEXT_MONOSPACE, error ? 0xFFD93025u : 0xFF202124u, text + start, line_length);
            y -= CHROME_CONSOLE_LINE;
        }
        end = start > 0 ? start - 1 : 0;
    }
    list_unclip(view);
    list_rect(view, left, input_top - 2, width, 1, 0xFFE8EAEDu, RECT_FILL);
    list_text(view, left + 8, input_top + 12, CHROME_CONSOLE_TEXT, TEXT_MONOSPACE, 0xFF1A73E8u, ">", 1);
    list_text(view, left + 22, input_top + 12, CHROME_CONSOLE_TEXT, TEXT_MONOSPACE, 0xFF202124u, view->console_editor.text, view->console_editor.length);
    if (view->focus == CHROME_FOCUS_CONSOLE)
        list_rect(view,
                  left + 22 + layout_measure_text(metrics, FONT_FACE_MONOSPACE, CHROME_CONSOLE_TEXT, view->console_editor.text, view->console_editor.caret),
                  input_top, 1, CHROME_CONSOLE_LINE, 0xFF202124u, RECT_FILL);
    add_hit(view, CHROME_HIT_CONSOLE_INPUT, left, input_top - 2, width, CHROME_CONSOLE_LINE + 10, 0);
}

// A <select>'s options as a list over the page.
static void build_select(ChromeView *view, const ChromeFrame *frame)
{
    const ChromeSelect *select = frame->select;
    float width = frame->width;
    float height = frame->height;
    add_hit(view, CHROME_HIT_SELECT_BACKDROP, 0, 0, width, height, 0);
    list_rect(view, 0, 0, width, height, 0x40000000u, RECT_FILL);
    float box_width = width < 360 ? width - 20 : 340;
    float row = 30;
    float box_height = row * (float)select->count + 8;
    if (box_height > height - 40)
        box_height = height - 40;
    float x = (width - box_width) / 2;
    float y = (height - box_height) / 2;
    list_rect(view, x, y, box_width, box_height, 0xFFFFFFFFu, RECT_ROUND | (24u << 8));
    list_clip(view, x, y + 4, box_width, box_height - 8);
    for (uint32_t index = 0; index < select->count; index++) {
        float top = y + 4 + row * (float)index;
        if (top + row > y + box_height)
            break;
        if ((int32_t)index == select->selected)
            list_rect(view, x, top, box_width, row, 0xFFE8F0FEu, RECT_FILL);
        const char *label = select->labels[index] ? select->labels[index] : "";
        list_text(view, x + 14, top + 20, CHROME_TEXT, 0, select->disabled[index] ? 0xFFBDC1C6u : 0xFF202124u, label, strlen(label));
        add_hit(view, CHROME_HIT_OPTION, x, top, box_width, row, index);
    }
    list_unclip(view);
}

// The URL field as a palette (#85): what browser_palette lists for its text, hung under the
// field. The core ranks; this only draws the first rows and keeps which one is highlighted.
static void build_palette(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics, const BrowserPalette *palette)
{
    float x = view->url_x;
    float top = view->url_y + CHROME_TOOLBAR_HEIGHT - 4;
    float width = view->url_width;
    uint32_t rows = palette->count < CHROME_PALETTE_ROWS_SHOWN ? palette->count : CHROME_PALETTE_ROWS_SHOWN;
    float height = CHROME_PALETTE_ROW * (float)(rows > 0 ? rows : 1) + 8;
    // A toolbar the layout put at the bottom of the window: the list opens upward instead of off
    // the screen. The default toolbar is at the top, where there is always room below.
    if (top + height > frame->height && view->url_y + 4 - height >= 0)
        top = view->url_y + 4 - height;
    list_rect(view, x, top, width, height, 0xFFFFFFFFu, RECT_ROUND | (16u << 8));
    list_rect(view, x, top, width, height, 0xFFDADCE0u, RECT_OUTLINE | RECT_ROUND | (16u << 8));
    if (rows == 0) {
        const char *empty = palette->mode == PALETTE_PAGES ? "No about: page by that name; Enter goes to the address" : "No command matches";
        list_text(view, x + 14, top + 24, CHROME_TEXT, 0, 0xFF5F6368u, empty, strlen(empty));
        return;
    }
    list_clip(view, x, top + 4, width, height - 8);
    for (uint32_t index = 0; index < rows; index++) {
        const BrowserPaletteEntry *entry = &palette->entries[index];
        const BrowserCommand *command = &browser_commands[entry->command];
        float row_top = top + 4 + CHROME_PALETTE_ROW * (float)index;
        if (index == view->palette_selected)
            list_rect(view, x, row_top, width, CHROME_PALETTE_ROW, 0xFFE8F0FEu, RECT_FILL);
        size_t label_length = strlen(entry->label);
        list_text(view, x + 14, row_top + 20, CHROME_TEXT, 0, 0xFF202124u, entry->label, label_length);
        float description_x = x + 28 + layout_measure_text(metrics, FONT_FACE_REGULAR, CHROME_TEXT, entry->label, label_length);
        if (description_x < x + 170)
            description_x = x + 170;
        list_text(view, description_x, row_top + 20, 12, 0, 0xFF5F6368u, command->description, strlen(command->description));
        add_hit(view, CHROME_HIT_PALETTE_ENTRY, x, row_top, width, CHROME_PALETTE_ROW, index);
    }
    list_unclip(view);
}

void chrome_build(ChromeView *view, const ChromeFrame *frame, const FontMetrics *metrics)
{
    view->hit_count = 0;
    view->list_length = 0;
    if (!list_reserve(view, 16))
        return;
    list_word(view, DISPLAY_LIST_MAGIC);
    list_word(view, 0);
    list_float(view, 0);
    list_float(view, 0);
    const ChromeLayout *layout = frame->layout;
    if (layout->tabs.width > 0 && layout->tabs.height > 0)
        build_tabs(view, frame, metrics, layout->tabs);
    if (layout->toolbar.width > 0 && layout->toolbar.height > 0 && frame->phone)
        build_phone_toolbar(view, frame, metrics, layout->toolbar);
    else if (layout->toolbar.width > 0 && layout->toolbar.height > 0)
        build_toolbar(view, frame, metrics, layout->toolbar);
    const char *status = frame->shown->status;
    if (status[0]) {
        size_t length = strlen(status);
        float width = layout_measure_text(metrics, FONT_FACE_REGULAR, 12, status, length) + 16;
        float top = layout->page.y + layout->page.height - 22;
        list_rect(view, layout->page.x, top, width, 22, 0xFFF1F3F4u, RECT_FILL);
        list_text(view, layout->page.x + 8, top + 15, 12, 0, 0xFF3C4043u, status, length);
    }
    if (view->console_open && layout->console.width > 0 && layout->console.height > 0)
        build_console(view, frame, metrics, layout->console);
    // #106: the pages that are not live. The skin drew their tabs' last frames already; here are
    // their toolbars, a rule that parts two pages, a note on a page with no tab yet, and the hit
    // that makes one live.
    for (uint32_t index = 0; index < layout->other_count; index++) {
        const ChromeOtherPage *other = &layout->others[index];
        if (other->toolbar.width > 0 && other->toolbar.height > 0)
            build_other_toolbar(view, frame, other->toolbar, other);
        if (other->page.width <= 0 || other->page.height <= 0)
            continue;
        if (!other->tab) {
            const char *note = "No tab here yet: click to open one";
            list_text(view, other->page.x + 16, other->page.y + 28, CHROME_TEXT, 0, 0xFF5F6368u, note, strlen(note));
        }
        add_hit(view, CHROME_HIT_OTHER_PAGE, other->page.x, other->page.y, other->page.width, other->page.height, other->page_id);
    }
    if (layout->other_count > 0) {
        const ChromeRect *pages[1 + CHROME_OTHER_PAGES];
        uint32_t page_count = 0;
        pages[page_count++] = &layout->page;
        for (uint32_t index = 0; index < layout->other_count; index++)
            pages[page_count++] = &layout->others[index].page;
        for (uint32_t index = 0; index < page_count; index++) {
            if (pages[index]->x > 0)
                list_rect(view, pages[index]->x, pages[index]->y, 1, pages[index]->height, 0xFFDADCE0u, RECT_FILL);
        }
    }
    // The seams are invisible bands over the edges (the skin shows a resize cursor over them).
    // Added after the pieces they border, before the overlays that cover everything.
    for (uint32_t index = 0; index < layout->seam_count; index++) {
        const ChromeSeam *seam = &layout->seams[index];
        add_hit(view, CHROME_HIT_SEAM, seam->band.x, seam->band.y, seam->band.width, seam->band.height, index);
    }
    if (frame->select->active)
        build_select(view, frame);
    // The palette hangs under the URL field, so it needs the field on screen.
    if (view->focus == CHROME_FOCUS_URL && layout->toolbar.width > 0 && layout->toolbar.height > 0) {
        BrowserPalette palette;
        browser_palette(view->url_editor.text, view->url_editor.length, &palette);
        if (palette.mode != PALETTE_ADDRESS)
            build_palette(view, frame, metrics, &palette);
    }
}
