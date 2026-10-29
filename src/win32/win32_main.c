// The Win32 skin's window (#68): WinMain, the message loop, input, and painting. Everything on
// screen -- the page and the browser chrome around it -- is drawn by raster.c into one DIB
// section and blitted; the chrome is a display list this file builds (layout.h's format), so
// one painter and one glyph source draw both. No native controls: the URL bar, tabs, buttons
// and the console are rectangles and text in that list, with hit regions kept beside it.
#include "win32_skin.h"

#include "error_log.h"
#include "win32_bindings.h"
#include "panels.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Chrome geometry, CSS px.
#define TAB_STRIP_HEIGHT 34.0f
#define TOOLBAR_HEIGHT 40.0f
#define CHROME_HEIGHT (TAB_STRIP_HEIGHT + TOOLBAR_HEIGHT)
#define TAB_WIDTH 200.0f
#define BUTTON_WIDTH 36.0f
#define CHROME_TEXT 13.0f
#define CONSOLE_TEXT 12.0f
#define CONSOLE_LINE 16.0f
#define SCROLL_LINE 48.0f

#define PALETTE_ROW 30.0f
#define PALETTE_ROWS_SHOWN 12

typedef struct Hit {
    int kind;
    float x;
    float y;
    float width;
    float height;
    uint32_t value;  // tab id, option index
} Hit;

// The UI thread's state beyond App's: the hit regions of the chrome as last drawn.
static Hit hits[SKIN_TABS * 2 + 32 + PALETTE_ROWS_SHOWN];
static uint32_t hit_count;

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

// ---- the chrome's display list -----------------------------------------------------------------

static int list_reserve(App *app, size_t more)
{
    if (app->chrome_list_length + more <= app->chrome_list_capacity)
        return 1;
    size_t capacity = app->chrome_list_capacity ? app->chrome_list_capacity * 2 : 65536;
    while (capacity < app->chrome_list_length + more)
        capacity *= 2;
    char *grown = realloc(app->chrome_list, capacity);
    if (!grown)
        return 0;
    app->chrome_list = grown;
    app->chrome_list_capacity = capacity;
    return 1;
}

static void list_word(App *app, uint32_t value)
{
    memcpy(app->chrome_list + app->chrome_list_length, &value, 4);
    app->chrome_list_length += 4;
}

static void list_float(App *app, float value)
{
    memcpy(app->chrome_list + app->chrome_list_length, &value, 4);
    app->chrome_list_length += 4;
}

static void list_begin(App *app)
{
    app->chrome_list_length = 0;
    if (!list_reserve(app, 16))
        return;
    list_word(app, DISPLAY_LIST_MAGIC);
    list_word(app, 0);
    list_float(app, 0);
    list_float(app, 0);
}

static void list_count(App *app)
{
    uint32_t count;
    memcpy(&count, app->chrome_list + 4, 4);
    count++;
    memcpy(app->chrome_list + 4, &count, 4);
}

static void list_rect(App *app, float x, float y, float width, float height, uint32_t color, uint32_t flags)
{
    if (!list_reserve(app, 28))
        return;
    list_word(app, DISPLAY_RECT);
    list_float(app, x);
    list_float(app, y);
    list_float(app, width);
    list_float(app, height);
    list_word(app, color);
    list_word(app, flags);
    list_count(app);
}

static void list_text(App *app, float x, float baseline, float size, uint32_t flags, uint32_t color, const char *text, size_t length)
{
    size_t padded = (length + 3) & ~(size_t)3;
    if (length == 0 || !list_reserve(app, 28 + padded))
        return;
    list_word(app, DISPLAY_TEXT);
    list_float(app, x);
    list_float(app, baseline);
    list_float(app, size);
    list_word(app, flags);
    list_word(app, color);
    list_word(app, (uint32_t)length);
    memcpy(app->chrome_list + app->chrome_list_length, text, length);
    memset(app->chrome_list + app->chrome_list_length + length, 0, padded - length);
    app->chrome_list_length += padded;
    list_count(app);
}

static void list_clip(App *app, float x, float y, float width, float height)
{
    if (!list_reserve(app, 20))
        return;
    list_word(app, DISPLAY_CLIP_PUSH);
    list_float(app, x);
    list_float(app, y);
    list_float(app, width);
    list_float(app, height);
    list_count(app);
}

static void list_unclip(App *app)
{
    if (!list_reserve(app, 8))
        return;
    list_word(app, DISPLAY_CLIP_POP);
    list_word(app, 0);
    list_count(app);
}

static void add_hit(int kind, float x, float y, float width, float height, uint32_t value)
{
    if (hit_count == sizeof hits / sizeof hits[0])
        return;
    Hit *hit = &hits[hit_count++];
    hit->kind = kind;
    hit->x = x;
    hit->y = y;
    hit->width = width;
    hit->height = height;
    hit->value = value;
}

static const Hit *hit_at(float x, float y)
{
    // Last added wins: overlays are added after what they cover.
    for (uint32_t index = hit_count; index > 0; index--) {
        const Hit *hit = &hits[index - 1];
        if (x >= hit->x && x < hit->x + hit->width && y >= hit->y && y < hit->y + hit->height)
            return hit;
    }
    return NULL;
}

static float text_width(App *app, int face, float size, const char *text, size_t length)
{
    return layout_measure_text(&app->metrics, face, size, text, length);
}

// The longest prefix of text (whole code points) no wider than width.
static size_t fitting_prefix(App *app, int face, float size, const char *text, size_t length, float width)
{
    if (text_width(app, face, size, text, length) <= width)
        return length;
    size_t fitting = 0;
    size_t at = 0;
    while (at < length) {
        size_t next = at + 1;
        while (next < length && ((unsigned char)text[next] & 0xC0) == 0x80)
            next++;
        if (text_width(app, face, size, text, next) > width)
            break;
        fitting = next;
        at = next;
    }
    return fitting;
}

// ---- line editors ---------------------------------------------------------------------------------

static void editor_set(LineEditor *editor, const char *text, size_t length)
{
    if (length >= sizeof editor->text)
        length = sizeof editor->text - 1;
    memcpy(editor->text, text, length);
    editor->text[length] = 0;
    editor->length = length;
    editor->caret = length;
    editor->select_all = 0;
}

static void editor_insert(LineEditor *editor, const char *text, size_t length)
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

static size_t previous_code_point(const LineEditor *editor, size_t at)
{
    if (at == 0)
        return 0;
    at--;
    while (at > 0 && ((unsigned char)editor->text[at] & 0xC0) == 0x80)
        at--;
    return at;
}

static size_t next_code_point(const LineEditor *editor, size_t at)
{
    if (at >= editor->length)
        return editor->length;
    at++;
    while (at < editor->length && ((unsigned char)editor->text[at] & 0xC0) == 0x80)
        at++;
    return at;
}

static void editor_erase(LineEditor *editor, size_t from, size_t to)
{
    memmove(editor->text + from, editor->text + to, editor->length - to);
    editor->length -= to - from;
    editor->text[editor->length] = 0;
    editor->caret = from;
}

// A key that edits; 1 when it was one.
static int editor_key(LineEditor *editor, WPARAM key, int control)
{
    if (control && key == 'A') {
        editor->select_all = 1;
        editor->caret = editor->length;
        return 1;
    }
    switch (key) {
    case VK_BACK:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret > 0)
            editor_erase(editor, previous_code_point(editor, editor->caret), editor->caret);
        editor->select_all = 0;
        return 1;
    case VK_DELETE:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret < editor->length)
            editor_erase(editor, editor->caret, next_code_point(editor, editor->caret));
        editor->select_all = 0;
        return 1;
    case VK_LEFT:
        editor->caret = editor->select_all ? 0 : previous_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case VK_RIGHT:
        editor->caret = editor->select_all ? editor->length : next_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case VK_HOME:
        editor->caret = 0;
        editor->select_all = 0;
        return 1;
    case VK_END:
        editor->caret = editor->length;
        editor->select_all = 0;
        return 1;
    default:
        return 0;
    }
}

static void clipboard_paste(App *app, LineEditor *editor)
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
            editor_insert(editor, utf8, length);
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

static float console_height(App *app)
{
    if (!app->console_open)
        return 0;
    float height = (float)app->height / app->density * 0.4f;
    return height < 140 ? 140 : height;
}

// The panel area (#104): below the chrome, above the console, the window's width. The page
// fills it until the core lays panels out beside it (page_rect, from Platform.panels).
static float area_height(App *app)
{
    float height = (float)app->height / app->density - CHROME_HEIGHT - console_height(app);
    return height > 0 ? height : 0;
}

static int has_page_rect(App *app)
{
    return app->page_rect[2] > 0 && app->page_rect[3] > 0;
}

static float page_left(App *app)
{
    return has_page_rect(app) ? app->page_rect[0] : 0;
}

static float page_top(App *app)
{
    return CHROME_HEIGHT + (has_page_rect(app) ? app->page_rect[1] : 0);
}

static float page_width(App *app)
{
    return has_page_rect(app) ? app->page_rect[2] : view_width(app);
}

static float page_height(App *app)
{
    if (!has_page_rect(app))
        return area_height(app);
    // The area may have shrunk (the console opened) before the core laid the panels out again.
    float bottom = app->page_rect[1] + app->page_rect[3];
    float height = bottom > area_height(app) ? area_height(app) - app->page_rect[1] : app->page_rect[3];
    return height > 0 ? height : 0;
}

// The panel under (x, y) in CSS px of the window, and the point in its own coordinates.
static int panel_at(App *app, float x, float y, uint32_t *panel, float *panel_x, float *panel_y, float *panel_width)
{
    int found = 0;
    float area_y = y - CHROME_HEIGHT;
    if (area_y < 0 || area_y >= area_height(app))
        return 0;
    AcquireSRWLockShared(&app->lock);
    for (uint32_t index = 0; index < app->shown_panel_count && !found; index++) {
        const ShownPanel *shown = &app->shown_panels[index];
        if (x >= shown->x && x < shown->x + shown->width && area_y >= shown->y && area_y < shown->y + shown->height) {
            *panel = shown->id;
            *panel_x = x - shown->x;
            *panel_y = area_y - shown->y;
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
    float area[2] = {view_width(app), area_height(app)};
    if (area[0] != app->posted_area[0] || area[1] != app->posted_area[1]) {
        app->posted_area[0] = area[0];
        app->posted_area[1] = area[1];
        post(app, browser_post_panel_area(app->browser, area[0], area[1]));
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

static void build_chrome(App *app)
{
    const ShownChrome *chrome = &app->chrome;
    float width = view_width(app);
    hit_count = 0;
    list_begin(app);
    // Tab strip.
    list_rect(app, 0, 0, width, TAB_STRIP_HEIGHT, 0xFFDEE1E6u, RECT_FILL);
    float tab_width = TAB_WIDTH;
    if (chrome->tab_count > 0 && tab_width * (float)chrome->tab_count > width - 48)
        tab_width = (width - 48) / (float)chrome->tab_count;
    if (tab_width < 48)
        tab_width = 48;
    for (uint32_t index = 0; index < chrome->tab_count; index++) {
        float x = 8 + tab_width * (float)index;
        if (x + tab_width > width - 40)
            break;
        int active = index == chrome->active;
        list_rect(app, x, 6, tab_width - 2, TAB_STRIP_HEIGHT - 6, active ? 0xFFFFFFFFu : 0xFFD0D3D9u, RECT_ROUND | (16u << 8));
        const char *label = chrome->tab_labels[index];
        size_t length = strlen(label);
        float room = tab_width - 40;
        size_t shown = fitting_prefix(app, FONT_FACE_REGULAR, CHROME_TEXT, label, length, room > 0 ? room : 0);
        list_clip(app, x + 10, 6, room > 0 ? room : 0, TAB_STRIP_HEIGHT - 6);
        list_text(app, x + 10, 25, CHROME_TEXT, 0, 0xFF202124u, label, shown);
        list_unclip(app);
        list_text(app, x + tab_width - 24, 25, CHROME_TEXT, 0, 0xFF5F6368u, "\xC3\x97", 2);  // ×
        add_hit(HIT_TAB, x, 6, tab_width - 28, TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
        add_hit(HIT_TAB_CLOSE, x + tab_width - 28, 6, 26, TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
    }
    float plus_x = 8 + tab_width * (float)chrome->tab_count;
    if (plus_x > width - 40)
        plus_x = width - 40;
    list_text(app, plus_x + 10, 25, 18, 0, 0xFF5F6368u, "+", 1);
    add_hit(HIT_NEW_TAB, plus_x, 4, 32, TAB_STRIP_HEIGHT - 4, 0);
    // Toolbar.
    float top = TAB_STRIP_HEIGHT;
    list_rect(app, 0, top, width, TOOLBAR_HEIGHT, 0xFFFFFFFFu, RECT_FILL);
    list_rect(app, 0, top + TOOLBAR_HEIGHT - 1, width, 1, 0xFFDADCE0u, RECT_FILL);
    uint32_t enabled = 0xFF3C4043u;
    uint32_t disabled = 0xFFBDC1C6u;
    list_text(app, 12, top + 27, 20, 0, chrome->can_go_back ? enabled : disabled, "\xE2\x86\x90", 3);       // ←
    list_text(app, 12 + BUTTON_WIDTH, top + 27, 20, 0, chrome->can_go_forward ? enabled : disabled, "\xE2\x86\x92", 3);  // →
    // While a page loads, the reload button is the stop button, as in other browsers.
    if (chrome->loading)
        list_text(app, 12 + BUTTON_WIDTH * 2, top + 27, 20, 0, enabled, "\xC3\x97", 2);  // ×
    else
        list_text(app, 12 + BUTTON_WIDTH * 2, top + 27, 18, 0, enabled, "\xE2\x86\xBB", 3);  // ↻
    add_hit(HIT_BACK, 4, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    add_hit(HIT_FORWARD, 4 + BUTTON_WIDTH, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    add_hit(chrome->loading ? HIT_STOP : HIT_RELOAD, 4 + BUTTON_WIDTH * 2, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    float url_x = 8 + BUTTON_WIDTH * 3 + 8;
    float url_width = width - url_x - 8 - BUTTON_WIDTH;
    if (url_width < 40)
        url_width = 40;
    app->url_x = url_x;
    app->url_width = url_width;
    int url_focused = app->focus == FOCUS_URL;
    list_rect(app, url_x, top + 6, url_width, TOOLBAR_HEIGHT - 12, url_focused ? 0xFFFFFFFFu : 0xFFF1F3F4u, RECT_ROUND | (56u << 8));
    if (url_focused)
        list_rect(app, url_x, top + 6, url_width, TOOLBAR_HEIGHT - 12, 0xFF1A73E8u, RECT_OUTLINE | RECT_ROUND | (56u << 8));
    const char *url_text = url_focused ? app->url_editor.text : chrome->url;
    size_t url_length = url_focused ? app->url_editor.length : strlen(chrome->url);
    float text_x = url_x + 14;
    float text_room = url_width - 28;
    // A long URL being edited scrolls so the caret stays in view.
    float caret_offset = url_focused ? text_width(app, FONT_FACE_REGULAR, CHROME_TEXT, url_text, app->url_editor.caret) : 0;
    float shift = caret_offset > text_room ? caret_offset - text_room : 0;
    list_clip(app, text_x, top + 6, text_room > 0 ? text_room : 0, TOOLBAR_HEIGHT - 12);
    if (url_focused && app->url_editor.select_all && url_length > 0)
        list_rect(app, text_x - shift, top + 11, text_width(app, FONT_FACE_REGULAR, CHROME_TEXT, url_text, url_length), TOOLBAR_HEIGHT - 22,
                  0xFFC8DCF8u, RECT_FILL);
    list_text(app, text_x - shift, top + 25, CHROME_TEXT, 0, 0xFF202124u, url_text, url_length);
    if (url_focused && !app->url_editor.select_all)
        list_rect(app, text_x - shift + caret_offset, top + 12, 1, TOOLBAR_HEIGHT - 24, 0xFF202124u, RECT_FILL);
    list_unclip(app);
    add_hit(HIT_URL, url_x, top + 6, url_width, TOOLBAR_HEIGHT - 12, 0);
    list_text(app, width - BUTTON_WIDTH + 6, top + 26, 15, TEXT_MONOSPACE, app->console_open ? 0xFF1A73E8u : enabled, ">_", 2);
    add_hit(HIT_CONSOLE_TOGGLE, width - BUTTON_WIDTH, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    if (chrome->progress > 0 && chrome->progress < 1)
        list_rect(app, 0, top + TOOLBAR_HEIGHT - 2, width * chrome->progress, 2, 0xFF1A73E8u, RECT_FILL);
}

static void build_console(App *app, float top)
{
    float width = view_width(app);
    float height = console_height(app);
    list_rect(app, 0, top, width, height, 0xFFFFFFFFu, RECT_FILL);
    list_rect(app, 0, top, width, 1, 0xFFDADCE0u, RECT_FILL);
    float input_top = top + height - CONSOLE_LINE - 8;
    // The console's last lines that fit above the input line, newest at the bottom.
    float y = input_top - 4;
    const char *text = app->console ? app->console : "";
    size_t end = app->console_length;
    list_clip(app, 0, top + 1, width, height - CONSOLE_LINE - 10);
    while (end > 0 && y > top + 4) {
        size_t start = end;
        while (start > 0 && text[start - 1] != '\n')
            start--;
        size_t line_length = end - start;
        if (line_length > 0 || start > 0) {
            int error = line_length >= 5 && (memcmp(text + start, "Uncau", 5) == 0 || memcmp(text + start, "Error", 5) == 0);
            list_text(app, 8, y, CONSOLE_TEXT, TEXT_MONOSPACE, error ? 0xFFD93025u : 0xFF202124u, text + start, line_length);
            y -= CONSOLE_LINE;
        }
        end = start > 0 ? start - 1 : 0;
    }
    list_unclip(app);
    list_rect(app, 0, input_top - 2, width, 1, 0xFFE8EAEDu, RECT_FILL);
    list_text(app, 8, input_top + 12, CONSOLE_TEXT, TEXT_MONOSPACE, 0xFF1A73E8u, ">", 1);
    list_text(app, 22, input_top + 12, CONSOLE_TEXT, TEXT_MONOSPACE, 0xFF202124u, app->console_editor.text, app->console_editor.length);
    if (app->focus == FOCUS_CONSOLE)
        list_rect(app, 22 + text_width(app, FONT_FACE_MONOSPACE, CONSOLE_TEXT, app->console_editor.text, app->console_editor.caret), input_top,
                  1, CONSOLE_LINE, 0xFF202124u, RECT_FILL);
    add_hit(HIT_CONSOLE_INPUT, 0, input_top - 2, width, CONSOLE_LINE + 10, 0);
}

// A <select>'s options as a list over the page.
static void build_select(App *app)
{
    const ShownSelect *select = &app->select;
    float width = view_width(app);
    float height = (float)app->height / app->density;
    add_hit(HIT_SELECT_BACKDROP, 0, 0, width, height, 0);
    list_rect(app, 0, 0, width, height, 0x40000000u, RECT_FILL);
    float box_width = width < 360 ? width - 20 : 340;
    float row = 30;
    float box_height = row * (float)select->count + 8;
    if (box_height > height - 40)
        box_height = height - 40;
    float x = (width - box_width) / 2;
    float y = (height - box_height) / 2;
    list_rect(app, x, y, box_width, box_height, 0xFFFFFFFFu, RECT_ROUND | (24u << 8));
    list_clip(app, x, y + 4, box_width, box_height - 8);
    for (uint32_t index = 0; index < select->count; index++) {
        float top = y + 4 + row * (float)index;
        if (top + row > y + box_height)
            break;
        if ((int32_t)index == select->selected)
            list_rect(app, x, top, box_width, row, 0xFFE8F0FEu, RECT_FILL);
        const char *label = select->labels[index] ? select->labels[index] : "";
        list_text(app, x + 14, top + 20, CHROME_TEXT, 0, select->disabled[index] ? 0xFFBDC1C6u : 0xFF202124u, label, strlen(label));
        add_hit(HIT_OPTION, x, top, box_width, row, index);
    }
    list_unclip(app);
}

// The URL field as a palette (#85): what browser_palette lists for its text, hung under the
// field. The core ranks; this only draws the first rows and keeps which one is highlighted.
static void build_palette(App *app, const BrowserPalette *palette)
{
    float x = app->url_x;
    float top = TAB_STRIP_HEIGHT + TOOLBAR_HEIGHT - 4;
    float width = app->url_width;
    uint32_t rows = palette->count < PALETTE_ROWS_SHOWN ? palette->count : PALETTE_ROWS_SHOWN;
    float height = PALETTE_ROW * (float)(rows > 0 ? rows : 1) + 8;
    list_rect(app, x, top, width, height, 0xFFFFFFFFu, RECT_ROUND | (16u << 8));
    list_rect(app, x, top, width, height, 0xFFDADCE0u, RECT_OUTLINE | RECT_ROUND | (16u << 8));
    if (rows == 0) {
        const char *empty = palette->mode == PALETTE_PAGES ? "No about: page by that name; Enter goes to the address" : "No command matches";
        list_text(app, x + 14, top + 24, CHROME_TEXT, 0, 0xFF5F6368u, empty, strlen(empty));
        return;
    }
    list_clip(app, x, top + 4, width, height - 8);
    for (uint32_t index = 0; index < rows; index++) {
        const BrowserPaletteEntry *entry = &palette->entries[index];
        const BrowserCommand *command = &browser_commands[entry->command];
        float row_top = top + 4 + PALETTE_ROW * (float)index;
        if (index == app->palette_selected)
            list_rect(app, x, row_top, width, PALETTE_ROW, 0xFFE8F0FEu, RECT_FILL);
        size_t label_length = strlen(entry->label);
        list_text(app, x + 14, row_top + 20, CHROME_TEXT, 0, 0xFF202124u, entry->label, label_length);
        float description_x = x + 28 + text_width(app, FONT_FACE_REGULAR, CHROME_TEXT, entry->label, label_length);
        if (description_x < x + 170)
            description_x = x + 170;
        list_text(app, description_x, row_top + 20, 12, 0, 0xFF5F6368u, command->description, strlen(command->description));
        add_hit(HIT_PALETTE_ENTRY, x, row_top, width, PALETTE_ROW, index);
    }
    list_unclip(app);
}

static void paint_selection(App *app, int32_t top, int32_t bottom);

static void paint(App *app)
{
    if (!app->pixels)
        return;
    AcquireSRWLockShared(&app->lock);
    ShownTab *shown = active_shown(app);
    int32_t chrome_pixels = (int32_t)(CHROME_HEIGHT * app->density + 0.5f);
    int32_t console_pixels = (int32_t)(console_height(app) * app->density + 0.5f);
    // Without panels the page takes the whole area in whole device pixels, exactly as before #104.
    int32_t page_left_pixels = 0;
    int32_t page_top_pixels = chrome_pixels;
    int32_t page_width_pixels = app->width;
    int32_t page_pixels = app->height - chrome_pixels - console_pixels;
    if (has_page_rect(app)) {
        page_left_pixels = (int32_t)(page_left(app) * app->density + 0.5f);
        page_top_pixels = (int32_t)(page_top(app) * app->density + 0.5f);
        page_width_pixels = (int32_t)(page_width(app) * app->density + 0.5f);
        page_pixels = (int32_t)(page_height(app) * app->density + 0.5f);
    }
    if (shown && shown->list) {
        draw_list(app, shown->list, shown->length, page_left_pixels, page_top_pixels, page_width_pixels, page_pixels, app->scroll_x, app->scroll_y, shown,
                  0xFFFFFFFFu);
        paint_selection(app, page_top_pixels, page_top_pixels + page_pixels);
    } else
        draw_list(app, NULL, 0, page_left_pixels, page_top_pixels, page_width_pixels, page_pixels, 0, 0, NULL, 0xFFFFFFFFu);
    // The panels after the page: a selection highlight that runs past the page's right edge is
    // covered by the panel beside it.
    for (uint32_t index = 0; index < app->shown_panel_count; index++) {
        const ShownPanel *panel = &app->shown_panels[index];
        int32_t left = (int32_t)(panel->x * app->density + 0.5f);
        int32_t top = chrome_pixels + (int32_t)(panel->y * app->density + 0.5f);
        int32_t right = (int32_t)((panel->x + panel->width) * app->density + 0.5f);
        int32_t bottom = chrome_pixels + (int32_t)((panel->y + panel->height) * app->density + 0.5f);
        if (bottom > app->height - console_pixels)
            bottom = app->height - console_pixels;
        draw_list(app, panel->list, panel->length, left, top, right - left, bottom - top, 0, 0, NULL, 0xFFFFFFFFu);
    }
    build_chrome(app);
    if (app->chrome.status[0]) {
        float width = text_width(app, FONT_FACE_REGULAR, 12, app->chrome.status, strlen(app->chrome.status)) + 16;
        float top = page_top(app) + page_height(app) - 22;
        list_rect(app, page_left(app), top, width, 22, 0xFFF1F3F4u, RECT_FILL);
        list_text(app, page_left(app) + 8, top + 15, 12, 0, 0xFF3C4043u, app->chrome.status, strlen(app->chrome.status));
    }
    if (app->console_open)
        build_console(app, CHROME_HEIGHT + area_height(app));
    if (app->select.active)
        build_select(app);
    if (app->focus == FOCUS_URL) {
        BrowserPalette palette;
        browser_palette(app->url_editor.text, app->url_editor.length, &palette);
        if (palette.mode != PALETTE_ADDRESS)
            build_palette(app, &palette);
    }
    draw_list(app, app->chrome_list, app->chrome_list_length, 0, 0, app->width, app->height, 0, 0, NULL, 0);
    ReleaseSRWLockShared(&app->lock);
}

// ---- input ------------------------------------------------------------------------------------------

static void focus_url(App *app)
{
    AcquireSRWLockShared(&app->lock);
    editor_set(&app->url_editor, app->chrome.url, strlen(app->chrome.url));
    ReleaseSRWLockShared(&app->lock);
    app->url_editor.select_all = 1;
    app->focus = FOCUS_URL;
    InvalidateRect(app->window, NULL, FALSE);
}

static void leave_field(App *app)
{
    if (app->focus == FOCUS_FIELD && app->browser)
        post(app, browser_post_blur(app->browser));
    app->focus = FOCUS_PAGE;
}

// The field editor's text, as the core wants it: UTF-16 and a caret in units.
static void send_field_edit(App *app)
{
    wchar_t *wide = utf8_to_wide(app->field_editor.text, app->field_editor.length);
    wchar_t *before_caret = utf8_to_wide(app->field_editor.text, app->field_editor.caret);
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
    LineEditor *editor = &app->url_editor;
    BrowserPalette palette;
    browser_palette(editor->text, editor->length, &palette);
    uint32_t chosen = entry >= 0 ? (uint32_t)entry : app->palette_selected;
    if (palette.mode != PALETTE_ADDRESS && chosen < palette.count) {
        const BrowserCommand *command = &browser_commands[palette.entries[chosen].command];
        size_t length = command->argument == COMMAND_ARGUMENT_NONE ? 0 : palette.argument_length;
        app->focus = FOCUS_PAGE;
        post_command(app, command->name, palette.argument, length);
        return;
    }
    if (palette.mode == PALETTE_COMMANDS)
        return;  // nothing matches: the field stays open to fix the word
    app->focus = FOCUS_PAGE;
    if (editor->length > 0)
        post_command(app, WIN32_COMMAND_NAVIGATE, editor->text, editor->length);
}

static void toggle_console(App *app)
{
    app->console_open = !app->console_open;
    post(app, browser_post_console_open(app->browser, app->console_open));
    if (app->console_open) {
        leave_field(app);
        app->focus = FOCUS_CONSOLE;
    } else if (app->focus == FOCUS_CONSOLE) {
        app->focus = FOCUS_PAGE;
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
            editor_set(&app->url_editor, command->argument, command->length);
        else
            editor_set(&app->url_editor, ">", 1);
        app->url_editor.select_all = 0;
        app->palette_selected = 0;
        app->focus = FOCUS_URL;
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
    const Hit *hit = hit_at(x, y);
    if (app->select.active) {
        if (hit && hit->kind == HIT_OPTION) {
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
        if (hit->kind == HIT_PALETTE_ENTRY) {
            run_url_field(app, (int32_t)hit->value);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (hit->kind != HIT_URL && app->focus == FOCUS_URL)
            app->focus = FOCUS_PAGE;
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
        if (hit->kind == HIT_URL && app->focus != FOCUS_URL) {
            // As Ctrl+L does: the page's field is blurred first, or its caret stays drawn (the core
            // still has it focused) beside the URL field's, and two carets show (#102).
            leave_field(app);
            focus_url(app);
        }
        if (hit->kind == HIT_CONSOLE_INPUT) {
            leave_field(app);
            app->focus = FOCUS_CONSOLE;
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
        post(app, browser_post_panel_input(app->browser, panel, close ? 3 : 1, panel_x, panel_y, 0));
        return;
    }
    if (!on_page(app, x, y))
        return;
    if (app->focus == FOCUS_URL || app->focus == FOCUS_CONSOLE)
        app->focus = FOCUS_PAGE;
    float page_x = x - page_left(app) + app->scroll_x;
    float page_y = y - page_top(app) + app->scroll_y;
    char href[4096];
    AcquireSRWLockShared(&app->lock);
    int has_link = link_at(active_shown(app), page_x, page_y, 2, href, sizeof href);
    ReleaseSRWLockShared(&app->lock);
    post(app, browser_post_tap(app->browser, page_x, page_y, has_link ? href : NULL));
    InvalidateRect(app->window, NULL, FALSE);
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
    LineEditor *editor = app->focus == FOCUS_URL ? &app->url_editor : app->focus == FOCUS_CONSOLE ? &app->console_editor
                                                                    : app->focus == FOCUS_FIELD ? &app->field_editor
                                                                                                : NULL;
    if (editor) {
        if (control && key == 'V') {
            clipboard_paste(app, editor);
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (control && key == 'C') {
            clipboard_copy(app, editor->text, editor->length);
            return;
        }
        if (key == VK_ESCAPE) {
            if (app->focus == FOCUS_FIELD)
                leave_field(app);
            app->focus = FOCUS_PAGE;
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (key == VK_TAB && app->focus == FOCUS_FIELD) {
            leave_field(app);
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (app->focus == FOCUS_URL && (key == VK_DOWN || key == VK_UP)) {
            // The palette's highlighted row (the core keeps no state for it: it is only what
            // Enter will take).
            BrowserPalette palette;
            browser_palette(editor->text, editor->length, &palette);
            uint32_t shown = palette.count < PALETTE_ROWS_SHOWN ? palette.count : PALETTE_ROWS_SHOWN;
            if (shown > 0)
                app->palette_selected = (app->palette_selected + (key == VK_DOWN ? 1 : shown - 1)) % shown;
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (key == VK_RETURN) {
            if (app->focus == FOCUS_URL) {
                run_url_field(app, -1);
            } else if (app->focus == FOCUS_CONSOLE) {
                if (editor->length > 0)
                    post(app, browser_post_console_line(app->browser, editor->text, editor->length));
                editor_set(editor, "", 0);
            } else if (app->field.hint == FIELD_HINT_TEXTAREA && !control) {
                editor_insert(editor, "\n", 1);
                send_field_edit(app);
            } else {
                post(app, browser_post_enter(app->browser));
            }
            InvalidateRect(app->window, NULL, FALSE);
            return;
        }
        if (editor_key(editor, key, control)) {
            // An edit, or only the caret moving: the core keeps both.
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
            if (app->focus == FOCUS_URL)
                app->palette_selected = 0;
            InvalidateRect(app->window, NULL, FALSE);
        }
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
    LineEditor *editor = app->focus == FOCUS_URL ? &app->url_editor : app->focus == FOCUS_CONSOLE ? &app->console_editor
                                                                    : app->focus == FOCUS_FIELD ? &app->field_editor
                                                                                                : NULL;
    if (!editor)
        return;  // the page has no key events from the skin yet: typing there does nothing
    editor_insert(editor, utf8, (size_t)length);
    if (app->focus == FOCUS_FIELD)
        send_field_edit(app);
    if (app->focus == FOCUS_URL)
        app->palette_selected = 0;
    InvalidateRect(app->window, NULL, FALSE);
}

// What the core changed since the last look: scroll instructions and the focused field.
static void on_show(App *app)
{
    AcquireSRWLockExclusive(&app->lock);
    // #104: the page moved or changed size beside panels: the core lays it out for its new rect.
    int page_moved = memcmp(app->page_rect, app->shown_page, sizeof app->page_rect) != 0;
    if (page_moved)
        memcpy(app->page_rect, app->shown_page, sizeof app->page_rect);
    ShownTab *shown = active_shown(app);
    float scroll_x = app->scroll_x;
    float scroll_y = app->scroll_y;
    int scroll_changed = 0;
    if (shown && shown->tab != app->scrolled_tab) {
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
            editor_set(&app->field_editor, field->value ? field->value : "", field->value_length);
            // The caret arrives in UTF-16 units: walk the UTF-8 text to it.
            size_t at = 0;
            int32_t units = 0;
            while (at < app->field_editor.length && units < field->caret) {
                unsigned char lead = (unsigned char)app->field_editor.text[at];
                size_t step = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
                units += step == 4 ? 2 : 1;
                at += step;
            }
            app->field_editor.caret = at < app->field_editor.length ? at : app->field_editor.length;
            app->focus = FOCUS_FIELD;
        } else if (app->focus == FOCUS_FIELD) {
            app->focus = FOCUS_PAGE;
        }
    }
    // The window's title follows the page's (the taskbar shows it).
    wchar_t *title = app->chrome.title[0] ? utf8_to_wide(app->chrome.title, strlen(app->chrome.title)) : NULL;
    ReleaseSRWLockExclusive(&app->lock);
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
        // On the page (not the chrome, the console or a popup): a selection starts.
        float x = (float)(short)LOWORD(long_parameter) / app->density;
        float y = (float)(short)HIWORD(long_parameter) / app->density;
        if (!app->select.active && !hit_at(x, y) && on_page(app, x, y))
            selection_press(app, x, y, (wide & MK_SHIFT) != 0);
        return 0;
    }
    case WM_LBUTTONUP: {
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
            SetCursor(LoadCursorW(NULL, app->hovering_link ? IDC_HAND : IDC_ARROW));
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
    (void)command_line;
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
