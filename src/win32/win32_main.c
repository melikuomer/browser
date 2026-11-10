// The Win32 skin's window (#68): WinMain, the message loop, input, and painting. Everything on
// screen -- the page and the browser chrome around it -- is drawn by raster.c into one DIB
// section and blitted; the chrome is a display list the core builds (src/c/chrome.c, #105:
// layout.h's format), so one painter and one glyph source draw both. No native controls: the
// URL bar, tabs, buttons and the console are rectangles and text in that list, with hit
// regions kept beside it.
#include "win32_skin.h"

#include "chrome.h"
#include "error_log.h"
#include "win32_bindings.h"
#include "panels.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The chrome's geometry, look and editing are the core's (src/c/chrome.c, #105); a page scroll
// step is the skin's.
#define SCROLL_LINE 48.0f

static App app_storage;

// ---- UTF-8 / UTF-16 --------------------------------------------------------------------------------

wchar_t *utf8_to_wide(const char *text, size_t length)
{
    int units = length ? MultiByteToWideChar(CP_UTF8, 0, text, (int)length, NULL, 0) : 0;
    wchar_t *wide = malloc(((size_t)units + 1) * sizeof *wide);
    if (!wide)
        return NULL;
    if (units)
        MultiByteToWideChar(CP_UTF8, 0, text, (int)length, wide, units);
    wide[units] = 0;
    return wide;
}

char *wide_to_utf8(const wchar_t *text, size_t units, size_t *length)
{
    int bytes = units ? WideCharToMultiByte(CP_UTF8, 0, text, (int)units, NULL, 0, NULL, NULL) : 0;
    char *utf8 = malloc((size_t)bytes + 1);
    if (!utf8)
        return NULL;
    if (bytes)
        WideCharToMultiByte(CP_UTF8, 0, text, (int)units, utf8, bytes, NULL, NULL);
    utf8[bytes] = 0;
    if (length)
        *length = (size_t)bytes;
    return utf8;
}

static void clipboard_paste(App *app, ChromeLineEditor *editor)
{
    if (!OpenClipboard(app->window))
        return;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *wide = data ? GlobalLock(data) : NULL;
    if (wide) {
        size_t length = 0;
        char *utf8 = wide_to_utf8(wide, wcslen(wide), &length);
        if (utf8) {
            // One line: a pasted newline would end the URL or the field's value.
            for (size_t index = 0; index < length; index++) {
                if (utf8[index] == '\r' || utf8[index] == '\n')
                    utf8[index] = ' ';
            }
            chrome_editor_insert(editor, utf8, length);
            free(utf8);
        }
        GlobalUnlock(data);
    }
    CloseClipboard();
}

static void clipboard_copy(App *app, const char *text, size_t length)
{
    wchar_t *wide = utf8_to_wide(text, length);
    if (!wide || !OpenClipboard(app->window)) {
        free(wide);
        return;
    }
    size_t units = wcslen(wide) + 1;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, units * sizeof(wchar_t));
    void *target = memory ? GlobalLock(memory) : NULL;
    if (target) {
        memcpy(target, wide, units * sizeof(wchar_t));
        GlobalUnlock(memory);
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, memory))
            GlobalFree(memory);
    } else if (memory) {
        GlobalFree(memory);
    }
    CloseClipboard();
    free(wide);
}

// ---- geometry ---------------------------------------------------------------------------------------

static float view_width(App *app)
{
    return (float)app->width / app->density;
}

static float window_height(App *app)
{
    return (float)app->height / app->density;
}

// The page's and the chrome's rects, CSS px of the window: the core's answer, or before the
// first one the same arithmetic the shipped layout lines make (chrome_default_layout).
static const ChromeLayout *layout_of(App *app)
{
    if (!app->laid_out)
        chrome_default_layout(view_width(app), window_height(app), app->view.console_open, &app->layout);
    return &app->layout;
}

static float page_left(App *app)
{
    return layout_of(app)->page.x;
}

static float page_top(App *app)
{
    return layout_of(app)->page.y;
}

static float page_width(App *app)
{
    return layout_of(app)->page.width;
}

static float page_height(App *app)
{
    return layout_of(app)->page.height;
}

// The panel under (x, y) in CSS px of the window, and the point in its own coordinates.
static int panel_at(App *app, float x, float y, uint32_t *panel, float *panel_x, float *panel_y, float *panel_width)
{
    int found = 0;
    AcquireSRWLockShared(&app->lock);
    for (uint32_t index = 0; index < app->shown_panel_count && !found; index++) {
        const ShownPanel *shown = &app->shown_panels[index];
        if (x >= shown->x && x < shown->x + shown->width && y >= shown->y && y < shown->y + shown->height) {
            *panel = shown->id;
            *panel_x = x - shown->x;
            *panel_y = y - shown->y;
            *panel_width = shown->width;
            found = 1;
        }
    }
    ReleaseSRWLockShared(&app->lock);
    return found;
}

// 1 when (x, y) in CSS px of the window is on the page itself (not a panel, the chrome or the console).
static int on_page(App *app, float x, float y)
{
    return x >= page_left(app) && x < page_left(app) + page_width(app) && y >= page_top(app) && y < page_top(app) + page_height(app);
}

static ShownTab *active_shown(App *app)
{
    if (app->chrome.tab_count == 0 || app->chrome.active >= app->chrome.tab_count)
        return NULL;
    uint32_t tab = app->chrome.tab_ids[app->chrome.active];
    for (uint32_t index = 0; index < app->tab_count; index++) {
        if (app->tabs[index].tab == tab)
            return &app->tabs[index];
    }
    return NULL;
}

static float content_height(const ShownTab *shown)
{
    float height = 0;
    if (shown && shown->list && shown->length >= 16)
        memcpy(&height, shown->list + 12, 4);
    return height == height ? height : 0;
}

static float content_width(const ShownTab *shown)
{
    float width = 0;
    if (shown && shown->list && shown->length >= 16)
        memcpy(&width, shown->list + 8, 4);
    return width == width ? width : 0;
}

static void post(App *app, int empty)
{
    if (empty)
        platform_wake(app);
}

static void send_viewport(App *app)
{
    if (!app->browser || app->width <= 0)
        return;
    // The area first: when it changes, the core lays the panels out again and the page rect it
    // sends back posts the page's size here once more.
    float area[3] = {view_width(app), window_height(app), app->view.console_open ? 1.0f : 0.0f};
    if (memcmp(area, app->posted_area, sizeof area) != 0) {
        memcpy(app->posted_area, area, sizeof area);
        post(app, browser_post_panel_area(app->browser, area[0], area[1], app->view.console_open));
    }
    post(app, browser_post_viewport(app->browser, page_width(app), page_height(app), app->scroll_x, app->scroll_y, app->density));
}

// Clamps the scroll to the page and tells the core when it moved.
static void scroll_to(App *app, float x, float y)
{
    AcquireSRWLockShared(&app->lock);
    ShownTab *shown = active_shown(app);
    float maximum_y = content_height(shown) - page_height(app);
    float maximum_x = content_width(shown) - page_width(app);
    ReleaseSRWLockShared(&app->lock);
    if (y > maximum_y)
        y = maximum_y;
    if (y < 0)
        y = 0;
    if (x > maximum_x)
        x = maximum_x;
    if (x < 0)
        x = 0;
    if (x == app->scroll_x && y == app->scroll_y)
        return;
    app->scroll_x = x;
    app->scroll_y = y;
    send_viewport(app);
    InvalidateRect(app->window, NULL, FALSE);
}

// The link the display list has under a page point (CSS px), within slop; NULL if none.
// Copies the href into out.
static int link_at(const ShownTab *shown, float x, float y, float slop, char *out, size_t capacity)
{
    if (!shown || !shown->list || shown->length < 16)
        return 0;
    const char *at = shown->list + 16;
    const char *end = shown->list + shown->length;
    int found = 0;
    while (at + 4 <= end) {
        uint32_t kind;
        memcpy(&kind, at, 4);
        size_t size = 0;
        switch (kind) {
        case DISPLAY_TEXT: {
            if (at + 28 > end)
                return found;
            uint32_t length;
            memcpy(&length, at + 24, 4);
            size = 28 + ((length + 3) & ~3u);
            break;
        }
        case DISPLAY_RECT:
            size = 28;
            break;
        case DISPLAY_LINK: {
            if (at + 24 > end)
                return found;
            float box[4];
            uint32_t length;
            memcpy(box, at + 4, 16);
            memcpy(&length, at + 20, 4);
            size = 24 + ((length + 3) & ~3u);
            if (at + size <= end && x >= box[0] - slop && x <= box[0] + box[2] + slop && y >= box[1] - slop && y <= box[1] + box[3] + slop &&
                length < capacity) {
                memcpy(out, at + 24, length);
                out[length] = 0;
                found = 1;  // later links paint over earlier ones: keep looking
            }
            break;
        }
        case DISPLAY_IMAGE:
            size = 28;
            break;
        case DISPLAY_CLIP_PUSH:
            size = 20;
            break;
        case DISPLAY_CLIP_POP:
        case DISPLAY_LAYER:
            size = 8;
            break;
        case DISPLAY_PATTERN:
            size = 48;
            break;
        case DISPLAY_PATH: {
            if (at + 32 > end)
                return found;
            uint32_t floats;
            memcpy(&floats, at + 28, 4);
            size = 32 + (size_t)floats * 4;
            break;
        }
        case DISPLAY_BORDER:
            size = 88;
            break;
        case DISPLAY_VIDEO:
            size = 36;
            break;
        default:
            if (kind == 11 || kind == 12) {  // OPACITY, OPACITY_END
                size = 8;
                break;
            }
            return found;
        }
        if (size == 0 || at + size > end)
            return found;
        at += size;
    }
    return found;
}

// ---- painting ---------------------------------------------------------------------------------------

// raster.h has one callback context for glyphs, images and video: the App for glyphs and video
// frames, the tab whose images these are for images.
typedef struct PaintContext {
    App *app;
    const ShownTab *tab;
} PaintContext;

static int glyph_callback(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph)
{
    const PaintContext *paint = context;
    return text_glyph(paint->app, code_point, text_flags, size, subpixel, glyph);
}

static int image_callback(void *context, uint32_t index, uint32_t generation, RasterImage *image)
{
    (void)generation;
    const ShownTab *shown = ((const PaintContext *)context)->tab;
    if (!shown || index >= shown->image_count || !shown->images[index].pixels)
        return 0;
    image->pixels = shown->images[index].pixels;
    image->width = shown->images[index].width;
    image->height = shown->images[index].height;
    image->stride = shown->images[index].width * 4;
    return 1;
}

// Called under the read lock (paint holds it), as the shown copies are.
static int video_callback(void *context, uint32_t surface, RasterImage *image)
{
    const App *app = ((const PaintContext *)context)->app;
    for (uint32_t index = 0; index < app->video_count; index++) {
        const ShownVideo *video = &app->videos[index];
        if (video->surface != surface || !video->pixels)
            continue;
        image->pixels = video->pixels;
        image->width = (int32_t)video->width;
        image->height = (int32_t)video->height;
        image->stride = (int32_t)video->width * 4;
        image->bgra = 1;
        return 1;
    }
    return 0;
}

static void draw_list(App *app, const char *list, size_t length, int32_t left, int32_t top, int32_t width, int32_t height, float scroll_x, float scroll_y,
                      const ShownTab *images, uint32_t background)
{
    if (height <= 0 || top >= app->height || width <= 0 || left >= app->width)
        return;
    if (top + height > app->height)
        height = app->height - top;
    if (left < 0)
        left = 0;
    if (left + width > app->width)
        width = app->width - left;
    RasterTarget target;
    target.pixels = app->pixels + (size_t)top * app->width + (size_t)left;
    target.width = width;
    target.height = height;
    target.stride = app->width;
    RasterView view;
    view.scale = app->density;
    view.scroll_x = scroll_x;
    view.scroll_y = scroll_y;
    view.background = background;
    PaintContext paint;
    paint.app = app;
    paint.tab = images;
    RasterPlatform platform;
    platform.glyph = glyph_callback;
    platform.image = image_callback;
    platform.video = video_callback;
    platform.context = &paint;
    RasterStats stats;
    arena_reset(app->frame);
    raster_draw(&target, &view, &platform, list, length, app->frame, &stats);
}

static void paint_selection(App *app, int32_t top, int32_t bottom);

static void paint(App *app)
{
    if (!app->pixels)
        return;
    AcquireSRWLockShared(&app->lock);
    ShownTab *shown = active_shown(app);
    // Edges rounded to device pixels one by one, so a panel and the page beside it meet without
    // a gap or an overlap.
    const ChromeLayout *layout = layout_of(app);
    int32_t page_left_pixels = (int32_t)(layout->page.x * app->density + 0.5f);
    int32_t page_top_pixels = (int32_t)(layout->page.y * app->density + 0.5f);
    int32_t page_width_pixels = (int32_t)((layout->page.x + layout->page.width) * app->density + 0.5f) - page_left_pixels;
    int32_t page_pixels = (int32_t)((layout->page.y + layout->page.height) * app->density + 0.5f) - page_top_pixels;
    if (shown && shown->list) {
        draw_list(app, shown->list, shown->length, page_left_pixels, page_top_pixels, page_width_pixels, page_pixels, app->scroll_x, app->scroll_y, shown,
                  0xFFFFFFFFu);
        paint_selection(app, page_top_pixels, page_top_pixels + page_pixels);
    } else
        draw_list(app, NULL, 0, page_left_pixels, page_top_pixels, page_width_pixels, page_pixels, 0, 0, NULL, 0xFFFFFFFFu);
    // #106: the pages that are not live show their tabs' last frames where they were scrolled.
    for (uint32_t index = 0; index < layout->other_count; index++) {
        const ChromeOtherPage *other = &layout->others[index];
        ShownTab *tab = NULL;
        for (uint32_t at = 0; at < app->tab_count && other->tab; at++) {
            if (app->tabs[at].tab == other->tab)
                tab = &app->tabs[at];
        }
        int32_t left = (int32_t)(other->page.x * app->density + 0.5f);
        int32_t top = (int32_t)(other->page.y * app->density + 0.5f);
        int32_t right = (int32_t)((other->page.x + other->page.width) * app->density + 0.5f);
        int32_t bottom = (int32_t)((other->page.y + other->page.height) * app->density + 0.5f);
        draw_list(app, tab ? tab->list : NULL, tab ? tab->length : 0, left, top, right - left, bottom - top, tab ? tab->kept_scroll_x : 0,
                  tab ? tab->kept_scroll_y : 0, tab, 0xFFFFFFFFu);
    }
    // The panels after the page: a selection highlight that runs past the page's right edge is
    // covered by the panel beside it.
    for (uint32_t index = 0; index < app->shown_panel_count; index++) {
        const ShownPanel *panel = &app->shown_panels[index];
        int32_t left = (int32_t)(panel->x * app->density + 0.5f);
        int32_t top = (int32_t)(panel->y * app->density + 0.5f);
        int32_t right = (int32_t)((panel->x + panel->width) * app->density + 0.5f);
        int32_t bottom = (int32_t)((panel->y + panel->height) * app->density + 0.5f);
        draw_list(app, panel->list, panel->length, left, top, right - left, bottom - top, 0, 0, NULL, 0xFFFFFFFFu);
    }
    ChromeFrame frame = {
        .width = view_width(app),
        .height = window_height(app),
        .shown = &app->chrome,
        .select = &app->select,
        .console = app->console,
        .console_length = app->console_length,
        .layout = layout,
    };
    chrome_build(&app->view, &frame, &app->metrics);
    draw_list(app, app->view.list, app->view.list_length, 0, 0, app->width, app->height, 0, 0, NULL, 0);
    ReleaseSRWLockShared(&app->lock);
}

// ---- input ------------------------------------------------------------------------------------------

static void focus_url(App *app)
{
    AcquireSRWLockShared(&app->lock);
    chrome_editor_set(&app->view.url_editor, app->chrome.url, strlen(app->chrome.url));
    ReleaseSRWLockShared(&app->lock);
    app->view.url_editor.select_all = 1;
    app->view.focus = CHROME_FOCUS_URL;
    InvalidateRect(app->window, NULL, FALSE);
}

static void leave_field(App *app)
{
    if (app->view.focus == CHROME_FOCUS_FIELD && app->browser)
        post(app, browser_post_blur(app->browser));
    app->view.focus = CHROME_FOCUS_PAGE;
}

// The field editor's text, as the core wants it: UTF-16 and a caret in units.
static void send_field_edit(App *app)
{
    wchar_t *wide = utf8_to_wide(app->view.field_editor.text, app->view.field_editor.length);
    wchar_t *before_caret = utf8_to_wide(app->view.field_editor.text, app->view.field_editor.caret);
    if (wide && before_caret && app->browser)
        post(app, browser_post_edit(app->browser, (const uint16_t *)wide, wcslen(wide), (int32_t)wcslen(before_caret), -1, -1));
    free(wide);
    free(before_caret);
}

// Every user action leaves the skin here, by name (#85): keys and buttons through the
// tables in win32_bindings.h, the URL field through the palette.
static void post_command(App *app, const char *name, const char *argument, size_t length)
{
    if (app->browser)
        post(app, browser_post_command(app->browser, name, argument, length));
}

// Enter in the URL field, or a click on a palette row (entry: its index; -1: Enter, which
// takes the highlighted row when there is one).
static void run_url_field(App *app, int32_t entry)
{
    const char *name = NULL;
    const char *argument = NULL;
    size_t length = 0;
    if (chrome_url_enter(&app->view, entry, &name, &argument, &length))
        post_command(app, name, argument, length);
}

static void toggle_console(App *app)
{
    app->view.console_open = !app->view.console_open;
    post(app, browser_post_console_open(app->browser, app->view.console_open));
    if (app->view.console_open) {
        leave_field(app);
        app->view.focus = CHROME_FOCUS_CONSOLE;
    } else if (app->view.focus == CHROME_FOCUS_CONSOLE) {
        app->view.focus = CHROME_FOCUS_PAGE;
    }
    send_viewport(app);
}

// A row the core handed back for this skin (platform_command): the UI thread's part.
static void run_skin_command(App *app, const SkinCommand *command)
{
    if (strcmp(command->name, WIN32_SKIN_URL_FOCUS) == 0) {
        leave_field(app);
        focus_url(app);
    } else if (strcmp(command->name, WIN32_SKIN_PALETTE_OPEN) == 0) {
        leave_field(app);
        if (command->length > 0)
            chrome_editor_set(&app->view.url_editor, command->argument, command->length);
        else
            chrome_editor_set(&app->view.url_editor, ">", 1);
        app->view.url_editor.select_all = 0;
        app->view.palette_selected = 0;
        app->view.focus = CHROME_FOCUS_URL;
    } else if (strcmp(command->name, WIN32_SKIN_CONSOLE_TOGGLE) == 0) {
        toggle_console(app);
    } else if (strcmp(command->name, WIN32_SKIN_CLIPBOARD_WRITE) == 0) {
        clipboard_copy(app, command->argument, command->length);
    }
    InvalidateRect(app->window, NULL, FALSE);
}

// ---- text selection (#133) -----------------------------------------------------------------------

// What raster.c pens with: the glyph source's advance, back in CSS px.
static float selection_advance(void *context, uint32_t code_point, uint32_t text_flags, float size)
{
    App *app = context;
    RasterGlyph glyph;
    glyph.advance = 0;
    text_glyph(app, code_point, text_flags, size * app->density, 0, &glyph);
    return glyph.advance / app->density;
}

// The selection's list, or NULL when it belongs to another tab or its text went away (a new
// page, a re-layout that moved it). Called under the shared lock.
static const ShownTab *selection_list(App *app)
{
    ShownTab *shown = active_shown(app);
    if (!app->page_selection.active || !shown || !shown->list || shown->tab != app->selection_tab)
        return NULL;
    if (!text_selection_holds(shown->list, shown->length, &app->page_selection)) {
        app->page_selection.active = 0;
        return NULL;
    }
    return shown;
}

// The left button went down on the page at client CSS px (x, y). Double and triple clicks by
// the system's double-click time and rectangle.
static void selection_press(App *app, float x, float y, int shift)
{
    DWORD time = (DWORD)GetMessageTime();
    float slop_x = (float)GetSystemMetrics(SM_CXDOUBLECLK) / 2 / app->density;
    float slop_y = (float)GetSystemMetrics(SM_CYDOUBLECLK) / 2 / app->density;
    int again = time - app->last_press_time <= GetDoubleClickTime() && fabsf(x - app->last_press_x) <= slop_x &&
                fabsf(y - app->last_press_y) <= slop_y;
    app->click_count = again && app->click_count < 3 ? app->click_count + 1 : 1;
    app->last_press_time = time;
    app->last_press_x = x;
    app->last_press_y = y;
    app->selecting = 1;
    app->selection_dragged = 0;
    SetCapture(app->window);  // the drag goes on outside the window
    TextMeasure measure = {selection_advance, app};
    AcquireSRWLockShared(&app->lock);
    ShownTab *shown = active_shown(app);
    TextPoint point;
    if (shown && shown->list &&
        text_point_at(shown->list, shown->length, &measure, x - page_left(app) + app->scroll_x, y - page_top(app) + app->scroll_y, app->scroll_x, app->scroll_y, &point)) {
        if (shift && app->click_count == 1 && selection_list(app))
            text_select_extend(shown->list, shown->length, point, &app->page_selection);
        else
            text_select_unit(shown->list, shown->length, point, app->click_count, &app->page_selection);
        app->selection_tab = shown->tab;
        if (shift || app->click_count > 1)
            app->selection_dragged = 1;  // a word, a paragraph or an extension is no click
    } else {
        app->page_selection.active = 0;
    }
    ReleaseSRWLockShared(&app->lock);
    InvalidateRect(app->window, NULL, FALSE);
}

static void selection_drag(App *app, float x, float y)
{
    float dx = x - app->last_press_x;
    float dy = y - app->last_press_y;
    if (!app->selection_dragged && dx * dx + dy * dy < 16)
        return;  // a click's jitter
    app->selection_dragged = 1;
    TextMeasure measure = {selection_advance, app};
    AcquireSRWLockShared(&app->lock);
    const ShownTab *shown = selection_list(app);
    TextPoint point;
    if (shown &&
        text_point_at(shown->list, shown->length, &measure, x - page_left(app) + app->scroll_x, y - page_top(app) + app->scroll_y, app->scroll_x, app->scroll_y, &point))
        text_select_extend(shown->list, shown->length, point, &app->page_selection);
    ReleaseSRWLockShared(&app->lock);
    InvalidateRect(app->window, NULL, FALSE);
}

// The selected text, malloc'd and terminated, or NULL when nothing is selected.
static char *selection_text(App *app, size_t *length)
{
    TextMeasure measure = {selection_advance, app};
    AcquireSRWLockShared(&app->lock);
    const ShownTab *shown = selection_list(app);
    *length = shown ? text_selection_text(shown->list, shown->length, &measure, &app->page_selection, NULL, 0) : 0;
    char *text = *length ? malloc(*length + 1) : NULL;
    if (text) {
        text_selection_text(shown->list, shown->length, &measure, &app->page_selection, text, *length);
        text[*length] = 0;
    }
    ReleaseSRWLockShared(&app->lock);
    return text;
}

static void selection_copy(App *app)
{
    size_t length;
    char *text = selection_text(app, &length);
    if (!text)
        return;
    clipboard_copy(app, text, length);
    free(text);
}

static void selection_select_all(App *app)
{
    AcquireSRWLockShared(&app->lock);
    ShownTab *shown = active_shown(app);
    if (shown && shown->list) {
        text_select_all(shown->list, shown->length, &app->page_selection);
        app->selection_tab = shown->tab;
    }
    ReleaseSRWLockShared(&app->lock);
    InvalidateRect(app->window, NULL, FALSE);
}

// The page's context menu: Copy (greyed with nothing selected) and Select all, at the pointer.
static void selection_menu(App *app, int client_x, int client_y)
{
    enum { MENU_COPY = 1, MENU_SELECT_ALL = 2 };
    size_t length;
    char *text = selection_text(app, &length);
    free(text);
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING | (length ? 0 : MF_GRAYED), MENU_COPY, L"Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, MENU_SELECT_ALL, L"Select all\tCtrl+A");
    POINT at = {client_x, client_y};
    ClientToScreen(app->window, &at);
    int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, app->window, NULL);
    DestroyMenu(menu);
    if (chosen == MENU_COPY)
        selection_copy(app);
    else if (chosen == MENU_SELECT_ALL)
        selection_select_all(app);
}

// The highlight over the page just drawn (rows top..bottom of the client area). Under the
// shared lock.
static void paint_selection(App *app, int32_t top, int32_t bottom)
{
    const ShownTab *shown = selection_list(app);
    if (!shown)
        return;
    static float boxes[4 * 4096];  // UI thread only; a longer selection highlights its first 4096 runs
    TextMeasure measure = {selection_advance, app};
    uint32_t count = text_selection_boxes(shown->list, shown->length, &measure, &app->page_selection, app->scroll_x, app->scroll_y, boxes, 4096);
    if (count > 4096)
        count = 4096;
    // Beside panels the page starts page_left px in: a scroll that much smaller puts it there.
    text_paint_boxes(app->pixels, app->width, bottom, app->width, app->density, app->scroll_x - page_left(app), app->scroll_y, top, boxes, count,
                     0x663390FFu);
}

static void on_click(App *app, float x, float y)
{
    const ChromeHit *hit = chrome_hit_at(&app->view, x, y);
    if (app->select.active) {
        if (hit && hit->kind == CHROME_HIT_OPTION) {
            AcquireSRWLockShared(&app->lock);
            int disabled = hit->value < app->select.count && app->select.disabled[hit->value];
            uint32_t select = app->select.select;
            ReleaseSRWLockShared(&app->lock);
            if (disabled)
                return;
            post(app, browser_post_choose_option(app->browser, select, (int32_t)hit->value));
        }
        AcquireSRWLockExclusive(&app->lock);
        app->select.active = 0;
        ReleaseSRWLockExclusive(&app->lock);
        InvalidateRect(app->window, NULL, FALSE);
        return;
    }
    if (hit) {
        if (hit->kind == CHROME_HIT_PALETTE_ENTRY) {
            run_url_field(app, (int32_t)hit->value);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (hit->kind == CHROME_HIT_OTHER_PAGE) {
            // A page that is not live: its tab becomes the active one (the core answers with the
            // layout that makes it live).
            leave_field(app);
            app->view.focus = CHROME_FOCUS_PAGE;
            post(app, browser_post_panel_input(app->browser, hit->value, 4, 0, 0, 0));
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (hit->kind == CHROME_HIT_SEAM)
            return;  // the press started a drag; its release is not a click
        if (hit->kind != CHROME_HIT_URL && app->view.focus == CHROME_FOCUS_URL)
            app->view.focus = CHROME_FOCUS_PAGE;
        for (size_t index = 0; index < sizeof button_bindings / sizeof button_bindings[0]; index++) {
            if (button_bindings[index].hit != hit->kind)
                continue;
            const char *name = button_bindings[index].command;
            int32_t row = browser_command_find(name, strlen(name));
            char argument[16] = "";
            if (row >= 0 && browser_commands[row].argument == COMMAND_ARGUMENT_TAB)
                snprintf(argument, sizeof argument, "%u", hit->value);
            post_command(app, name, argument, strlen(argument));
        }
        if (hit->kind == CHROME_HIT_URL && app->view.focus != CHROME_FOCUS_URL) {
            // As Ctrl+L does: the page's field is blurred first, or its caret stays drawn (the core
            // still has it focused) beside the URL field's, and two carets show (#102).
            leave_field(app);
            focus_url(app);
        }
        if (hit->kind == CHROME_HIT_CONSOLE_INPUT) {
            leave_field(app);
            app->view.focus = CHROME_FOCUS_CONSOLE;
            if (layout_of(app)->console_id)
                post(app, browser_post_panel_input(app->browser, layout_of(app)->console_id, 4, 0, 0, 0));
        }
        InvalidateRect(app->window, NULL, FALSE);
        return;
    }
    // A panel's: the core finds the row; the header's close mark closes it.
    uint32_t panel = 0;
    float panel_x = 0;
    float panel_y = 0;
    float panel_width = 0;
    if (panel_at(app, x, y, &panel, &panel_x, &panel_y, &panel_width)) {
        int close = panel_y < PANEL_HEADER_HEIGHT && panel_x >= panel_width - 22;
        if (!close) {
            // The keyboard goes with the click (the core marks the view focused too).
            if (app->view.focus == CHROME_FOCUS_FIELD)
                leave_field(app);
            app->view.focus = CHROME_FOCUS_PANEL;
            app->view.focused_panel = panel;
        }
        post(app, browser_post_panel_input(app->browser, panel, close ? 3 : 1, panel_x, panel_y, 0));
        InvalidateRect(app->window, NULL, FALSE);
        return;
    }
    if (!on_page(app, x, y))
        return;
    if (app->view.focus == CHROME_FOCUS_URL || app->view.focus == CHROME_FOCUS_CONSOLE || app->view.focus == CHROME_FOCUS_PANEL)
        app->view.focus = CHROME_FOCUS_PAGE;
    if (layout_of(app)->focus != layout_of(app)->page_id && layout_of(app)->page_id)
        post(app, browser_post_panel_input(app->browser, layout_of(app)->page_id, 4, 0, 0, 0));
    float page_x = x - page_left(app) + app->scroll_x;
    float page_y = y - page_top(app) + app->scroll_y;
    char href[4096];
    AcquireSRWLockShared(&app->lock);
    int has_link = link_at(active_shown(app), page_x, page_y, 2, href, sizeof href);
    ReleaseSRWLockShared(&app->lock);
    post(app, browser_post_tap(app->browser, page_x, page_y, has_link ? href : NULL));
    InvalidateRect(app->window, NULL, FALSE);
}

// Windows' editing keys as the chrome's.
static ChromeEditKey edit_key(WPARAM key, int control)
{
    if (control && key == 'A')
        return CHROME_EDIT_SELECT_ALL;
    switch (key) {
    case VK_BACK:
        return CHROME_EDIT_BACKSPACE;
    case VK_DELETE:
        return CHROME_EDIT_DELETE;
    case VK_LEFT:
        return CHROME_EDIT_LEFT;
    case VK_RIGHT:
        return CHROME_EDIT_RIGHT;
    case VK_HOME:
        return CHROME_EDIT_HOME;
    case VK_END:
        return CHROME_EDIT_END;
    default:
        return CHROME_EDIT_NONE;
    }
}

static void on_key(App *app, WPARAM key)
{
    int control = GetKeyState(VK_CONTROL) < 0;
    int alt = GetKeyState(VK_MENU) < 0;
    int shift = GetKeyState(VK_SHIFT) < 0;
    // Browser-wide keys first: the binding table, exact modifiers (Ctrl+T is not Ctrl+Shift+T).
    uint32_t modifiers = (control ? BINDING_CONTROL : 0) | (shift ? BINDING_SHIFT : 0) | (alt ? BINDING_ALT : 0);
    for (size_t index = 0; index < sizeof key_bindings / sizeof key_bindings[0]; index++) {
        if (key_bindings[index].key == key && key_bindings[index].modifiers == modifiers) {
            post_command(app, key_bindings[index].command, "", 0);
            return;
        }
    }
    if (app->select.active && key == VK_ESCAPE) {
        AcquireSRWLockExclusive(&app->lock);
        app->select.active = 0;
        ReleaseSRWLockExclusive(&app->lock);
        InvalidateRect(app->window, NULL, FALSE);
        return;
    }
    ChromeLineEditor *editor = chrome_focused_editor(&app->view);
    if (editor) {
        if (control && key == 'V') {
            clipboard_paste(app, editor);
            if (app->view.focus == CHROME_FOCUS_FIELD)
                send_field_edit(app);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (control && key == 'C') {
            clipboard_copy(app, editor->text, editor->length);
            return;
        }
        if (key == VK_ESCAPE) {
            if (app->view.focus == CHROME_FOCUS_FIELD)
                leave_field(app);
            app->view.focus = CHROME_FOCUS_PAGE;
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (key == VK_TAB && app->view.focus == CHROME_FOCUS_FIELD) {
            leave_field(app);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (app->view.focus == CHROME_FOCUS_URL && (key == VK_DOWN || key == VK_UP)) {
            // The palette's highlighted row (the core keeps no state for it: it is only what
            // Enter will take).
            chrome_palette_move(&app->view, key == VK_DOWN);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (key == VK_RETURN) {
            if (app->view.focus == CHROME_FOCUS_URL) {
                run_url_field(app, -1);
            } else if (app->view.focus == CHROME_FOCUS_CONSOLE) {
                if (editor->length > 0)
                    post(app, browser_post_console_line(app->browser, editor->text, editor->length));
                chrome_editor_set(editor, "", 0);
            } else if (app->field.hint == FIELD_HINT_TEXTAREA && !control) {
                chrome_editor_insert(editor, "\n", 1);
                send_field_edit(app);
            } else {
                post(app, browser_post_enter(app->browser));
            }
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (chrome_editor_key(editor, edit_key(key, control))) {
            // An edit, or only the caret moving: the core keeps both.
            if (app->view.focus == CHROME_FOCUS_FIELD)
                send_field_edit(app);
            if (app->view.focus == CHROME_FOCUS_URL)
                app->view.palette_selected = 0;
            InvalidateRect(app->window, NULL, FALSE);
        }
        return;
    }
    // #106: a view has the keyboard: the keys that scroll a page scroll its rows.
    if (app->view.focus == CHROME_FOCUS_PANEL) {
        int32_t rows = 0;
        float height = 0;
        AcquireSRWLockShared(&app->lock);
        for (uint32_t index = 0; index < app->shown_panel_count; index++) {
            if (app->shown_panels[index].id == app->view.focused_panel)
                height = app->shown_panels[index].height;
        }
        ReleaseSRWLockShared(&app->lock);
        int32_t screen = height > PANEL_HEADER_HEIGHT + PANEL_ROW_HEIGHT ? (int32_t)((height - PANEL_HEADER_HEIGHT) / PANEL_ROW_HEIGHT) - 1 : 1;
        switch (key) {
        case VK_DOWN:
            rows = 1;
            break;
        case VK_UP:
            rows = -1;
            break;
        case VK_NEXT:
        case VK_SPACE:
            rows = screen;
            break;
        case VK_PRIOR:
            rows = -screen;
            break;
        case VK_HOME:
            rows = -1000000;
            break;
        case VK_END:
            rows = 1000000;
            break;
        case VK_ESCAPE:
            app->view.focus = CHROME_FOCUS_PAGE;
            if (layout_of(app)->page_id)
                post(app, browser_post_panel_input(app->browser, layout_of(app)->page_id, 4, 0, 0, 0));
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (rows)
            post(app, browser_post_panel_input(app->browser, app->view.focused_panel, 2, 0, 0, rows));
        return;
    }
    // The page has the keyboard: its selection, then scrolling.
    if (control && key == 'C') {
        selection_copy(app);
        return;
    }
    if (control && key == 'A') {
        selection_select_all(app);
        return;
    }
    float line = SCROLL_LINE;
    float screen = page_height(app) - SCROLL_LINE;
    switch (key) {
    case VK_DOWN:
        scroll_to(app, app->scroll_x, app->scroll_y + line);
        break;
    case VK_UP:
        scroll_to(app, app->scroll_x, app->scroll_y - line);
        break;
    case VK_RIGHT:
        scroll_to(app, app->scroll_x + line, app->scroll_y);
        break;
    case VK_LEFT:
        scroll_to(app, app->scroll_x - line, app->scroll_y);
        break;
    case VK_NEXT:
    case VK_SPACE:
        scroll_to(app, app->scroll_x, app->scroll_y + (shift && key == VK_SPACE ? -screen : screen));
        break;
    case VK_PRIOR:
        scroll_to(app, app->scroll_x, app->scroll_y - screen);
        break;
    case VK_HOME:
        scroll_to(app, app->scroll_x, 0);
        break;
    case VK_END:
        scroll_to(app, app->scroll_x, 1e9f);
        break;
    }
}

// Typed characters (WM_CHAR): UTF-16 units, a surrogate pair in two messages.
static void on_character(App *app, wchar_t unit)
{
    static wchar_t high_surrogate;
    if (unit < 32 || unit == 127)
        return;  // control characters come through WM_KEYDOWN
    if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0)
        return;  // Ctrl+letter shortcuts; AltGr (Ctrl+Alt) still types
    if (unit >= 0xD800 && unit <= 0xDBFF) {
        high_surrogate = unit;
        return;
    }
    wchar_t pair[2];
    size_t units = 0;
    if (unit >= 0xDC00 && unit <= 0xDFFF) {
        if (!high_surrogate)
            return;
        pair[units++] = high_surrogate;
    }
    high_surrogate = 0;
    pair[units++] = unit;
    char utf8[8];
    int length = WideCharToMultiByte(CP_UTF8, 0, pair, (int)units, utf8, sizeof utf8, NULL, NULL);
    if (length <= 0)
        return;
    ChromeLineEditor *editor = chrome_focused_editor(&app->view);
    if (!editor)
        return;  // the page has no key events from the skin yet: typing there does nothing
    chrome_editor_insert(editor, utf8, (size_t)length);
    if (app->view.focus == CHROME_FOCUS_FIELD)
        send_field_edit(app);
    if (app->view.focus == CHROME_FOCUS_URL)
        app->view.palette_selected = 0;
    InvalidateRect(app->window, NULL, FALSE);
}

// What the core changed since the last look: scroll instructions and the focused field.
static void on_show(App *app)
{
    AcquireSRWLockExclusive(&app->lock);
    // #104/#105: the core placed the page and the chrome again (a panel, the console, a resize):
    // when the page's rect changed, the core lays it out for the new one.
    ChromeRect page_before = layout_of(app)->page;
    if (app->shown_laid_out) {
        app->laid_out = 1;
        app->layout = app->shown_layout;
    }
    int page_moved = memcmp(&page_before, &layout_of(app)->page, sizeof page_before) != 0;
    ShownTab *shown = active_shown(app);
    float scroll_x = app->scroll_x;
    float scroll_y = app->scroll_y;
    int scroll_changed = 0;
    if (shown && shown->tab != app->scrolled_tab) {
        // The tab that stops being live keeps where it was: a second page draws it there (#106).
        for (uint32_t index = 0; index < app->tab_count; index++) {
            if (app->tabs[index].tab == app->scrolled_tab) {
                app->tabs[index].kept_scroll_x = app->scroll_x;
                app->tabs[index].kept_scroll_y = app->scroll_y;
            }
        }
        app->scrolled_tab = shown->tab;
        scroll_x = 0;
        scroll_y = 0;
        scroll_changed = 1;
    }
    if (shown && shown->scroll_pending) {
        shown->scroll_pending = 0;
        scroll_y = shown->scroll_y != PLATFORM_KEEP_SCROLL ? (float)shown->scroll_y : scroll_y;
        scroll_x = shown->scroll_x != PLATFORM_KEEP_SCROLL ? (float)shown->scroll_x : 0;
        scroll_changed = 1;
    }
    ShownField *field = &app->field;
    int field_changed = field->serial != app->field_serial;
    if (field_changed) {
        app->field_serial = field->serial;
        if (field->active) {
            chrome_editor_set(&app->view.field_editor, field->value ? field->value : "", field->value_length);
            // The caret arrives in UTF-16 units: walk the UTF-8 text to it.
            size_t at = 0;
            int32_t units = 0;
            while (at < app->view.field_editor.length && units < field->caret) {
                unsigned char lead = (unsigned char)app->view.field_editor.text[at];
                size_t step = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
                units += step == 4 ? 2 : 1;
                at += step;
            }
            app->view.field_editor.caret = at < app->view.field_editor.length ? at : app->view.field_editor.length;
            app->view.focus = CHROME_FOCUS_FIELD;
        } else if (app->view.focus == CHROME_FOCUS_FIELD) {
            app->view.focus = CHROME_FOCUS_PAGE;
        }
    }
    // #106: the core moved the keyboard (panel.focus.*, a split): the view follows. A page field
    // the keyboard leaves is blurred, or its caret stays drawn beside the new one (#102).
    ChromeFocus focus_before = app->view.focus;
    int refocused = chrome_apply_focus(&app->view, layout_of(app), &app->chrome);
    // The window's title follows the page's (the taskbar shows it).
    wchar_t *title = app->chrome.title[0] ? utf8_to_wide(app->chrome.title, strlen(app->chrome.title)) : NULL;
    ReleaseSRWLockExclusive(&app->lock);
    if (refocused && focus_before == CHROME_FOCUS_FIELD && app->view.focus != CHROME_FOCUS_FIELD)
        leave_field(app);
    if (title) {
        size_t length = wcslen(title);
        wchar_t *shown_title = malloc((length + 16) * sizeof *shown_title);
        if (shown_title) {
            _snwprintf(shown_title, length + 16, L"%ls - Browser", title);
            shown_title[length + 15] = 0;
            SetWindowTextW(app->window, shown_title);
            free(shown_title);
        }
        free(title);
    }
    if (page_moved)
        send_viewport(app);
    if (scroll_changed) {
        app->scroll_x = -1;  // force scroll_to to see a change
        scroll_to(app, scroll_x, scroll_y);
    }
    InvalidateRect(app->window, NULL, FALSE);
}

// ---- the window ---------------------------------------------------------------------------------------

static void resize(App *app, int32_t width, int32_t height)
{
    if (width <= 0 || height <= 0)
        return;
    if (app->dib)
        DeleteObject(app->dib);
    BITMAPINFO info;
    memset(&info, 0, sizeof info);
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    app->dib = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    app->pixels = bits;
    app->width = app->dib ? width : 0;
    app->height = app->dib ? height : 0;
    send_viewport(app);
}

static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wide, LPARAM long_parameter)
{
    App *app = &app_storage;
    switch (message) {
    case WM_SIZE:
        resize(app, LOWORD(long_parameter), HIWORD(long_parameter));
        return 0;
    case WM_DPICHANGED: {
        app->density = HIWORD(wide) / 96.0f;
        const RECT *suggested = (const RECT *)long_parameter;
        SetWindowPos(window, NULL, suggested->left, suggested->top, suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        send_viewport(app);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT painting;
        HDC dc = BeginPaint(window, &painting);
        paint(app);
        if (app->dib) {
            HDC source = CreateCompatibleDC(dc);
            HGDIOBJ previous = SelectObject(source, app->dib);
            BitBlt(dc, 0, 0, app->width, app->height, source, 0, 0, SRCCOPY);
            SelectObject(source, previous);
            DeleteDC(source);
        }
        EndPaint(window, &painting);
        return 0;
    }
    case MESSAGE_SHOW:
        on_show(app);
        return 0;
    case MESSAGE_COMMAND: {
        SkinCommand *command = (SkinCommand *)long_parameter;
        run_skin_command(app, command);
        free(command);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        float notches = (float)GET_WHEEL_DELTA_WPARAM(wide) / WHEEL_DELTA;
        // The wheel's point is in screen coordinates: over a panel it scrolls the panel's rows,
        // three a notch as the page scrolls three lines.
        POINT point = {(short)LOWORD(long_parameter), (short)HIWORD(long_parameter)};
        ScreenToClient(window, &point);
        uint32_t wheel_panel = 0;
        float wheel_x = 0;
        float wheel_y = 0;
        float wheel_width = 0;
        if (panel_at(app, (float)point.x / app->density, (float)point.y / app->density, &wheel_panel, &wheel_x, &wheel_y, &wheel_width)) {
            post(app, browser_post_panel_input(app->browser, wheel_panel, 2, wheel_x, wheel_y, notches > 0 ? -3 : 3));
            return 0;
        }
        if (GetKeyState(VK_SHIFT) < 0)
            scroll_to(app, app->scroll_x - notches * SCROLL_LINE * 3, app->scroll_y);
        else
            scroll_to(app, app->scroll_x, app->scroll_y - notches * SCROLL_LINE * 3);
        return 0;
    }
    case WM_MOUSEHWHEEL: {
        float notches = (float)GET_WHEEL_DELTA_WPARAM(wide) / WHEEL_DELTA;
        scroll_to(app, app->scroll_x + notches * SCROLL_LINE * 3, app->scroll_y);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        // On the page (not the chrome, the console or a popup): a selection starts. On a seam
        // (#106): a drag of it, captured so it goes on outside the window.
        float x = (float)(short)LOWORD(long_parameter) / app->density;
        float y = (float)(short)HIWORD(long_parameter) / app->density;
        const ChromeHit *hit = app->select.active ? NULL : chrome_hit_at(&app->view, x, y);
        if (hit && hit->kind == CHROME_HIT_SEAM && hit->value < layout_of(app)->seam_count) {
            app->dragging = 1;
            app->drag_split = layout_of(app)->seams[hit->value].split;
            app->drag_before = layout_of(app)->seams[hit->value].before;
            SetCapture(window);
            return 0;
        }
        if (!app->select.active && !hit && on_page(app, x, y))
            selection_press(app, x, y, (wide & MK_SHIFT) != 0);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (app->dragging) {
            // The drag's end: the core saves the layout once, here.
            app->dragging = 0;
            if (GetCapture() == window)
                ReleaseCapture();
            post(app, browser_post_panel_input(app->browser, app->drag_split, 6, (float)(short)LOWORD(long_parameter) / app->density,
                                               (float)(short)HIWORD(long_parameter) / app->density, (int32_t)app->drag_before));
            return 0;
        }
        // A drag, a double or triple click and a shift-click select; only a plain click reaches
        // the page (links, fields). Its press left a collapsed selection there (no highlight,
        // nothing to copy) that a shift-click extends from.
        int selected = app->selecting && app->selection_dragged;
        app->selecting = 0;
        if (GetCapture() == window)
            ReleaseCapture();
        if (!selected)
            on_click(app, (float)(short)LOWORD(long_parameter) / app->density, (float)(short)HIWORD(long_parameter) / app->density);
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        app->selecting = 0;
        app->dragging = 0;
        return 0;
    case WM_RBUTTONUP: {
        float x = (float)(short)LOWORD(long_parameter) / app->density;
        float y = (float)(short)HIWORD(long_parameter) / app->density;
        if (on_page(app, x, y))
            selection_menu(app, (short)LOWORD(long_parameter), (short)HIWORD(long_parameter));
        return 0;
    }
    case WM_MOUSEMOVE: {
        float x = (float)(short)LOWORD(long_parameter) / app->density;
        float y = (float)(short)HIWORD(long_parameter) / app->density;
        if (app->selecting && (wide & MK_LBUTTON))
            selection_drag(app, x, y);
        if (app->dragging)
            post(app, browser_post_panel_input(app->browser, app->drag_split, 5, x, y, (int32_t)app->drag_before));
        // #106: over a seam (or dragging one), the resize cursor for its direction.
        const ChromeHit *seam_hit = chrome_hit_at(&app->view, x, y);
        app->hovering_seam = 0;
        for (uint32_t index = 0; index < layout_of(app)->seam_count; index++) {
            const ChromeSeam *seam = &layout_of(app)->seams[index];
            int this_one = app->dragging ? seam->split == app->drag_split && seam->before == app->drag_before
                                         : seam_hit && seam_hit->kind == CHROME_HIT_SEAM && seam_hit->value == index;
            if (this_one)
                app->hovering_seam = seam->vertical ? 2 : 1;
        }
        char href[4096];
        int over = 0;
        if (on_page(app, x, y)) {
            AcquireSRWLockShared(&app->lock);
            over = link_at(active_shown(app), x - page_left(app) + app->scroll_x, y - page_top(app) + app->scroll_y, 0, href, sizeof href);
            ReleaseSRWLockShared(&app->lock);
        }
        app->hovering_link = over;
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(long_parameter) == HTCLIENT) {
            SetCursor(LoadCursorW(NULL, app->hovering_seam == 2 ? IDC_SIZEWE : app->hovering_seam == 1 ? IDC_SIZENS : app->hovering_link ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (message == WM_SYSKEYDOWN && wide != VK_LEFT && wide != VK_RIGHT)
            break;  // Alt+F4 and the system menu stay Windows'
        on_key(app, wide);
        return 0;
    case WM_CHAR:
        on_character(app, (wchar_t)wide);
        return 0;
    case WM_ACTIVATEAPP:
        if (!wide && app->browser)
            post(app, browser_post_pause(app->browser));  // writes the session, as Android's onPause
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wide, long_parameter);
}

// Native crashes leave a crash file next to the session, as on Android (error_log.c).
static LONG WINAPI on_crash(EXCEPTION_POINTERS *exception)
{
    char reason[96];
    snprintf(reason, sizeof reason, "native crash: exception 0x%08lx at %p", (unsigned long)exception->ExceptionRecord->ExceptionCode,
             exception->ExceptionRecord->ExceptionAddress);
    error_log_write_crash_file(reason, strlen(reason));
    return EXCEPTION_CONTINUE_SEARCH;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    (void)previous;
    App *app = &app_storage;
    app->instance = instance;
    // Per-monitor DPI (Windows 10 1703 and later); older systems scale the window as a bitmap.
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    typedef BOOL(WINAPI * SetContext)(HANDLE);
    SetContext set_context = user32 ? (SetContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
    if (set_context)
        set_context((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */);
    HDC screen = GetDC(NULL);
    app->density = (float)GetDeviceCaps(screen, LOGPIXELSX) / 96.0f;
    ReleaseDC(NULL, screen);
    if (app->density < 1)
        app->density = 1;
    app->frame = arena_create(4 << 20);
    text_measure_metrics(app);
    WNDCLASSEXW window_class;
    memset(&window_class, 0, sizeof window_class);
    window_class.cbSize = sizeof window_class;
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = window_procedure;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    window_class.lpszClassName = L"BrowserWindow";
    RegisterClassExW(&window_class);
    app->window = CreateWindowExW(0, L"BrowserWindow", L"Browser", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                  (int)(1100 * app->density), (int)(800 * app->density), NULL, NULL, instance, NULL);
    if (!app->window)
        return 1;
    RECT client;
    GetClientRect(app->window, &client);
    resize(app, client.right - client.left, client.bottom - client.top);
    if (platform_start(app) != 0) {
        MessageBoxW(app->window, L"The browser core did not start.", L"Browser", MB_ICONERROR);
        return 1;
    }
    {
        char crash_directory[sizeof app->files_directory];
        snprintf(crash_directory, sizeof crash_directory, "%s", app->files_directory);
        error_log_install_crash_handler(crash_directory);
        SetUnhandledExceptionFilter(on_crash);
    }
    send_viewport(app);
    // A URL on the command line opens in the active tab, as the Linux skin's does (#193: how a test
    // under Wine names its page, since typing into the URL field through synthetic keys does not work there).
    // The first word only, quotes ignored; the core refuses what is not a navigable address.
    {
        const char *start = command_line ? command_line : "";
        while (*start == ' ' || *start == '"')
            start++;
        size_t length = 0;
        while (start[length] && start[length] != ' ' && start[length] != '"')
            length++;
        if (length > 0 && app->browser && browser_post_navigate(app->browser, start, length))
            platform_wake(app);
    }
    ShowWindow(app->window, show);
    UpdateWindow(app->window);
    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    platform_stop(app);
    text_release(app);
    return 0;
}
