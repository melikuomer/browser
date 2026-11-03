// The phone's core-drawn chrome (#107). chrome_phone.h has the why.
#include "chrome_phone.h"

#include "browser.h"
#include "panels.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_text(char *destination, size_t capacity, const char *text)
{
    size_t length = text ? strlen(text) : 0;
    if (length >= capacity)
        length = capacity - 1;
    memcpy(destination, text ? text : "", length);
    destination[length] = 0;
}

// ---- the core thread's copies -------------------------------------------------------------------------

void chrome_phone_shown(ChromePhone *phone, const PlatformChrome *chrome)
{
    ChromeShown *shown = &phone->shown;
    shown->tab_count = chrome->tab_count < CHROME_TABS ? chrome->tab_count : CHROME_TABS;
    for (uint32_t index = 0; index < shown->tab_count; index++) {
        shown->tab_ids[index] = chrome->tabs[index].id;
        copy_text(shown->tab_labels[index], sizeof shown->tab_labels[index], chrome->tabs[index].label);
        copy_text(shown->tab_urls[index], sizeof shown->tab_urls[index], chrome->tabs[index].url);
    }
    shown->active = chrome->active;
    copy_text(shown->url, sizeof shown->url, chrome->url);
    copy_text(shown->title, sizeof shown->title, chrome->title);
    copy_text(shown->status, sizeof shown->status, chrome->status);
    shown->progress = chrome->progress;
    shown->loading = chrome->loading;
    shown->can_go_back = chrome->can_go_back;
    shown->can_go_forward = chrome->can_go_forward;
}

static void drop_panels(ChromePhone *phone)
{
    for (uint32_t index = 0; index < phone->panel_count; index++) {
        free(phone->panels[index].list);
        phone->panels[index].list = NULL;
    }
    phone->panel_count = 0;
}

void chrome_phone_panels(ChromePhone *phone, const PlatformPanels *panels)
{
    phone->laid_out = panels->laid_out;
    chrome_layout_from_panels(&phone->layout, panels);
    drop_panels(phone);
    for (uint32_t index = 0; index < panels->count && phone->panel_count < CHROME_PHONE_PANELS; index++) {
        const PlatformPanel *panel = &panels->panels[index];
        ChromePhonePanel *copy = &phone->panels[phone->panel_count];
        copy->list = malloc(panel->length ? panel->length : 1);
        if (!copy->list)
            break;
        memcpy(copy->list, panel->display_list, panel->length);
        copy->length = panel->length;
        copy->id = panel->id;
        copy->rect = (ChromeRect){panel->x, panel->y, panel->width, panel->height};
        phone->panel_count++;
    }
}

void chrome_phone_console(ChromePhone *phone, const char *text, size_t length)
{
    char *copy = malloc(length + 1);
    if (!copy)
        return;
    memcpy(copy, text, length);
    copy[length] = 0;
    free(phone->console);
    phone->console = copy;
    phone->console_length = length;
}

void chrome_phone_free(ChromePhone *phone)
{
    drop_panels(phone);
    free(phone->console);
    phone->console = NULL;
    phone->console_length = 0;
    chrome_view_free(&phone->view);
}

// ---- geometry ------------------------------------------------------------------------------------------

int chrome_phone_area_flags(const ChromePhone *phone)
{
    int flags = 0;
    if (phone->view.console_open)
        flags |= PANEL_AREA_CONSOLE;
    if (!phone->view.tabs_shown)
        flags |= PANEL_AREA_NO_TABS;
    return flags;
}

// The core's answer once it came; the shipped arithmetic before it (the first frames). After a
// toggle the old answer stands until the new one arrives, a frame or so later: the core sends
// Platform.panels only when a rect changed, so forgetting the answer could wait forever.
static const ChromeLayout *current_layout(ChromePhone *phone, ChromeLayout *scratch)
{
    if (phone->laid_out)
        return &phone->layout;
    chrome_phone_layout(phone->width, phone->height, chrome_phone_area_flags(phone), scratch);
    return scratch;
}

static int contains(ChromeRect rect, float x, float y)
{
    return rect.width > 0 && rect.height > 0 && x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
}

ChromeRect chrome_phone_page(const ChromePhone *phone)
{
    if (phone->laid_out)
        return phone->layout.page;
    ChromeLayout layout;
    chrome_phone_layout(phone->width, phone->height, chrome_phone_area_flags(phone), &layout);
    return layout.page;
}

int chrome_phone_build(ChromePhone *phone, float width, float height, const FontMetrics *metrics)
{
    phone->width = width;
    phone->height = height;
    ChromeLayout scratch;
    const ChromeLayout *layout = current_layout(phone, &scratch);
    ChromeFocus before = phone->view.focus;
    chrome_apply_focus(&phone->view, layout, &phone->shown);
    ChromeSelect no_select;
    memset(&no_select, 0, sizeof no_select);
    ChromeFrame frame;
    memset(&frame, 0, sizeof frame);
    frame.width = width;
    frame.height = height;
    frame.shown = &phone->shown;
    frame.select = &no_select;  // the phone keeps its platform dialog for <select>
    frame.console = phone->console;
    frame.console_length = phone->console_length;
    frame.layout = layout;
    frame.phone = 1;
    chrome_build(&phone->view, &frame, metrics);
    int editing_before = before == CHROME_FOCUS_URL || before == CHROME_FOCUS_CONSOLE;
    int editing_now = phone->view.focus == CHROME_FOCUS_URL || phone->view.focus == CHROME_FOCUS_CONSOLE;
    if (editing_now && phone->view.focus != before)
        return 1;
    if (editing_before && !editing_now)
        return -1;
    return 0;
}

static const ChromePhonePanel *panel_at(const ChromePhone *phone, float x, float y)
{
    for (uint32_t index = 0; index < phone->panel_count; index++) {
        if (contains(phone->panels[index].rect, x, y))
            return &phone->panels[index];
    }
    return NULL;
}

// A hit that is not a seam (a seam's band is 3 px into the page on each side: on a phone a finger
// there means the page, not a resize nobody can aim at).
static const ChromeHit *hit_at(const ChromePhone *phone, float x, float y)
{
    const ChromeHit *hit = chrome_hit_at(&phone->view, x, y);
    return hit && hit->kind != CHROME_HIT_SEAM ? hit : NULL;
}

int chrome_phone_owner(const ChromePhone *phone, float x, float y)
{
    if (hit_at(phone, x, y))
        return 1;
    if (panel_at(phone, x, y))
        return 2;
    if (contains(chrome_phone_page(phone), x, y))
        return 0;
    return 1;  // the bars' background: swipes start there too
}

// ---- actions -------------------------------------------------------------------------------------------

static void command(ChromeAction *action, const char *name)
{
    action->kind = CHROME_ACTION_COMMAND;
    action->command = name;
    action->argument = "";
    action->argument_length = 0;
}

static void command_tab(ChromePhone *phone, ChromeAction *action, const char *name, uint32_t tab)
{
    command(action, name);
    int length = snprintf(phone->tab_text, sizeof phone->tab_text, "%u", tab);
    action->argument = phone->tab_text;
    action->argument_length = length > 0 ? (size_t)length : 0;
}

static int editing(const ChromePhone *phone)
{
    return phone->view.focus == CHROME_FOCUS_URL || phone->view.focus == CHROME_FOCUS_CONSOLE;
}

static void focus_url(ChromePhone *phone, const char *text, size_t length, int select_all, ChromeAction *action)
{
    ChromeView *view = &phone->view;
    chrome_editor_set(&view->url_editor, text, length);
    view->url_editor.select_all = select_all;
    if (select_all) {
        view->url_editor.selection_start = 0;
        view->url_editor.selection_end = length;
    }
    view->palette_selected = 0;
    view->focus = CHROME_FOCUS_URL;
    action->kind = CHROME_ACTION_EDIT;
    action->keyboard = 1;
}

// The keyboard leaves an editor for the page. 1 when one had it.
static int leave_editor(ChromePhone *phone)
{
    if (!editing(phone))
        return 0;
    phone->view.focus = CHROME_FOCUS_PAGE;
    return 1;
}

static void tap(ChromePhone *phone, float x, float y, ChromeAction *action)
{
    ChromeView *view = &phone->view;
    const ChromeHit *hit = hit_at(phone, x, y);
    // A tap anywhere but the field being edited (and its palette) ends the editing, as tapping
    // outside a platform text field does; what the tap hit still happens.
    int stays = hit && ((hit->kind == CHROME_HIT_URL && view->focus == CHROME_FOCUS_URL) || hit->kind == CHROME_HIT_PALETTE_ENTRY ||
                        (hit->kind == CHROME_HIT_CONSOLE_INPUT && view->focus == CHROME_FOCUS_CONSOLE));
    if (!stays && leave_editor(phone)) {
        action->kind = CHROME_ACTION_REDRAW;
        action->keyboard = -1;
    }
    if (!hit) {
        const ChromePhonePanel *panel = panel_at(phone, x, y);
        if (!panel)
            return;
        float panel_x = x - panel->rect.x;
        float panel_y = y - panel->rect.y;
        // The close mark sits at the header's right end (table.c); a finger gets a little more of it.
        int close = panel_y < PANEL_HEADER_HEIGHT && panel_x >= panel->rect.width - 28;
        if (!close)
            view->focused_panel = panel->id;
        action->kind = CHROME_ACTION_PANEL;
        action->panel = panel->id;
        action->panel_kind = close ? 3 : 1;
        action->x = panel_x;
        action->y = panel_y;
        return;
    }
    switch (hit->kind) {
    case CHROME_HIT_BACK:
        if (phone->shown.can_go_back)
            command(action, "back");
        else
            action->kind = CHROME_ACTION_BACKGROUND;
        return;
    case CHROME_HIT_URL:
        if (view->focus != CHROME_FOCUS_URL)
            focus_url(phone, phone->shown.url, strlen(phone->shown.url), 1, action);
        else
            action->keyboard = 1;  // already editing: the keyboard may have been put away
        return;
    case CHROME_HIT_TABS_TOGGLE:
        view->tabs_shown = !view->tabs_shown;
        action->kind = CHROME_ACTION_AREA;
        return;
    case CHROME_HIT_CONSOLE_TOGGLE:
        command(action, "console.toggle");
        return;
    case CHROME_HIT_CONSOLE_INPUT:
        view->focus = CHROME_FOCUS_CONSOLE;
        action->kind = CHROME_ACTION_EDIT;
        action->keyboard = 1;
        return;
    case CHROME_HIT_TAB:
        command_tab(phone, action, "tab.switch", hit->value);
        return;
    case CHROME_HIT_TAB_CLOSE:
        command_tab(phone, action, "tab.close", hit->value);
        return;
    case CHROME_HIT_NEW_TAB:
        command(action, "tab.new");
        return;
    case CHROME_HIT_PALETTE_ENTRY: {
        const char *name = NULL;
        const char *argument = NULL;
        size_t length = 0;
        if (chrome_url_enter(view, (int32_t)hit->value, &name, &argument, &length)) {
            command(action, name);
            action->argument = argument;
            action->argument_length = length;
            action->keyboard = -1;
        }
        return;
    }
    case CHROME_HIT_OTHER_PAGE:
        action->kind = CHROME_ACTION_PANEL;
        action->panel = hit->value;
        action->panel_kind = 4;
        return;
    default:
        return;
    }
}

static void long_press(ChromePhone *phone, float x, float y, ChromeAction *action)
{
    const ChromeHit *hit = hit_at(phone, x, y);
    if (!hit)
        return;
    if (hit->kind == CHROME_HIT_BACK)
        command(action, "forward");
    else if (hit->kind == CHROME_HIT_URL && phone->view.focus != CHROME_FOCUS_URL)
        action->kind = CHROME_ACTION_SEARCH_ENGINES;
}

// The native BottomBar's swipes, from anywhere on the toolbar: up opens the URL field, left and
// right go to the next and the previous tab (no wrap at the ends). Off while the field is being
// edited: a drag there selects text.
static void swipe(ChromePhone *phone, const ChromeTouch *touch, ChromeAction *action)
{
    ChromeLayout scratch;
    const ChromeLayout *layout = current_layout(phone, &scratch);
    if (!contains(layout->toolbar, touch->x, touch->y) || phone->view.focus == CHROME_FOCUS_URL)
        return;
    float across = fabsf(touch->dx);
    if (-touch->dy > CHROME_PHONE_SWIPE && -touch->dy > across) {
        focus_url(phone, phone->shown.url, strlen(phone->shown.url), 1, action);
        return;
    }
    if (across > CHROME_PHONE_SWIPE && across > fabsf(touch->dy)) {
        int64_t next = (int64_t)phone->shown.active + (touch->dx < 0 ? 1 : -1);
        if (next >= 0 && next < (int64_t)phone->shown.tab_count)
            command_tab(phone, action, "tab.switch", phone->shown.tab_ids[next]);
    }
}

// A finger dragging in a panel scrolls its rows: up moves the rows up (later rows), as a wheel
// turned down. Whole rows only; the rest waits for the next move.
static void drag(ChromePhone *phone, const ChromeTouch *touch, ChromeAction *action)
{
    const ChromePhonePanel *panel = panel_at(phone, touch->x, touch->y);
    if (!panel)
        return;
    phone->drag_rows += -touch->dy / PANEL_ROW_HEIGHT;
    int32_t rows = (int32_t)phone->drag_rows;
    if (rows == 0)
        return;
    phone->drag_rows -= (float)rows;
    action->kind = CHROME_ACTION_PANEL;
    action->panel = panel->id;
    action->panel_kind = 2;
    action->x = touch->x - panel->rect.x;
    action->y = touch->y - panel->rect.y;
    action->delta = rows;
}

void chrome_phone_touch(ChromePhone *phone, const ChromeTouch *touch, ChromeAction *action)
{
    memset(action, 0, sizeof *action);
    switch (touch->kind) {
    case CHROME_TOUCH_TAP:
        tap(phone, touch->x, touch->y, action);
        return;
    case CHROME_TOUCH_LONG_PRESS:
        long_press(phone, touch->x, touch->y, action);
        return;
    case CHROME_TOUCH_SWIPE:
        phone->drag_rows = 0;
        swipe(phone, touch, action);
        return;
    case CHROME_TOUCH_DRAG:
        drag(phone, touch, action);
        return;
    default:
        return;
    }
}

int chrome_phone_page_tapped(ChromePhone *phone)
{
    return leave_editor(phone);
}

// ---- the keyboard --------------------------------------------------------------------------------------

void chrome_phone_mirror(ChromePhone *phone, const char *text, size_t length, size_t selection_start, size_t selection_end,
                         size_t composition_start, size_t composition_end)
{
    ChromeLineEditor *editor = chrome_focused_editor(&phone->view);
    if (!editor || phone->view.focus == CHROME_FOCUS_FIELD)
        return;  // a page field's text goes to the core (browser_post_edit), never here
    int changed = editor->length != length || memcmp(editor->text, text, length < editor->length ? length : editor->length) != 0;
    chrome_editor_mirror(editor, text, length, selection_start, selection_end, composition_start, composition_end);
    // What Enter takes is the first row again once the words change, as the native palette did.
    if (changed && phone->view.focus == CHROME_FOCUS_URL)
        phone->view.palette_selected = 0;
}

const ChromeLineEditor *chrome_phone_editor(const ChromePhone *phone)
{
    if (phone->view.focus == CHROME_FOCUS_URL)
        return &phone->view.url_editor;
    if (phone->view.focus == CHROME_FOCUS_CONSOLE)
        return &phone->view.console_editor;
    return NULL;
}

void chrome_phone_enter(ChromePhone *phone, ChromeAction *action)
{
    memset(action, 0, sizeof *action);
    ChromeView *view = &phone->view;
    if (view->focus == CHROME_FOCUS_CONSOLE) {
        ChromeLineEditor *editor = &view->console_editor;
        int blank = 1;
        for (size_t index = 0; index < editor->length; index++)
            blank &= editor->text[index] == ' ' || editor->text[index] == '\t';
        if (blank)
            return;
        // The line goes out of a copy: the editor is emptied for the next one at once.
        memcpy(phone->console_line, editor->text, editor->length);
        action->kind = CHROME_ACTION_CONSOLE_LINE;
        action->argument = phone->console_line;
        action->argument_length = editor->length;
        chrome_editor_set(editor, "", 0);
        return;
    }
    if (view->focus != CHROME_FOCUS_URL)
        return;
    const char *name = NULL;
    const char *argument = NULL;
    size_t length = 0;
    if (chrome_url_enter(view, -1, &name, &argument, &length)) {
        command(action, name);
        action->argument = argument;
        action->argument_length = length;
        action->keyboard = -1;
        return;
    }
    // Nothing posted: an empty field closed (focus left it), or no command matched (it stays open).
    if (view->focus != CHROME_FOCUS_URL) {
        action->kind = CHROME_ACTION_REDRAW;
        action->keyboard = -1;
    }
}

void chrome_phone_back(ChromePhone *phone, ChromeAction *action)
{
    memset(action, 0, sizeof *action);
    if (leave_editor(phone)) {
        action->kind = CHROME_ACTION_REDRAW;
        action->keyboard = -1;
        return;
    }
    if (phone->shown.can_go_back)
        command(action, "back");
    else
        action->kind = CHROME_ACTION_BACKGROUND;
}

void chrome_phone_skin_command(ChromePhone *phone, const char *name, const char *argument, size_t length, ChromeAction *action)
{
    memset(action, 0, sizeof *action);
    if (strcmp(name, "url.focus") == 0) {
        focus_url(phone, phone->shown.url, strlen(phone->shown.url), 1, action);
    } else if (strcmp(name, "palette.open") == 0) {
        if (length == 0)
            focus_url(phone, ">", 1, 0, action);
        else
            focus_url(phone, argument, length, 0, action);
    } else if (strcmp(name, "console.toggle") == 0) {
        phone->view.console_open = !phone->view.console_open;
        if (!phone->view.console_open && phone->view.focus == CHROME_FOCUS_CONSOLE) {
            phone->view.focus = CHROME_FOCUS_PAGE;
            action->keyboard = -1;
        }
        action->kind = CHROME_ACTION_AREA;
    }
}
