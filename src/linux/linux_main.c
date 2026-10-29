// The Linux skin's window (#90): main, the X11 event loop, input, clipboard, and painting.
// Everything on screen -- the page and the browser chrome around it -- is drawn by raster.c
// into one BGRA buffer and handed to the X server (shared memory when the server is local);
// the chrome is a display list this file builds (layout.h's format), so one painter and one
// glyph source draw both. No toolkit and no native widgets: the URL bar, tabs, buttons and the
// console are rectangles and text in that list, with hit regions kept beside it. The chrome's
// look, keys and behaviour are the Win32 skin's (src/win32/win32_main.c), on X11's terms.
//
//   browser [--trace] [--size WIDTHxHEIGHT] [URL...]
//
// --trace prints what the core shows and what is painted as lines on stderr (chrome, present,
// paint, http, command): scripts/run-linux-xvfb.sh and the linux_smoke suite wait on them.
// URLs open as new tabs after whatever the session restores.
#include "browser.h"
#include "error_log.h"
#include "layout.h"
#include "linux_bindings.h"
#include "panels.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>

#include "linux_skin.h"

#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>

// Chrome geometry, CSS px (the Win32 skin's).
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

#ifndef BROWSER_LABEL
#define BROWSER_LABEL "dev"
#endif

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

// Static, never freed: threads that outlive a bounded wait at exit (a fetch stuck in DNS) still
// point at it.
static App app_storage;

// ---- UTF-8 -> UTF-16 (the core's field edits are UTF-16) ------------------------------------------

// Units written (or, with output NULL, needed). Malformed bytes become U+FFFD.
static size_t utf8_to_utf16(const char *text, size_t length, uint16_t *output, size_t capacity)
{
    size_t units = 0;
    size_t at = 0;
    while (at < length) {
        unsigned char lead = (unsigned char)text[at];
        uint32_t code_point = 0xFFFD;
        size_t size = 1;
        if (lead < 0x80) {
            code_point = lead;
        } else if (lead >= 0xC2 && lead < 0xE0 && at + 1 < length) {
            code_point = ((uint32_t)(lead & 0x1F) << 6) | (text[at + 1] & 0x3F);
            size = 2;
        } else if (lead >= 0xE0 && lead < 0xF0 && at + 2 < length) {
            code_point = ((uint32_t)(lead & 0x0F) << 12) | ((uint32_t)(text[at + 1] & 0x3F) << 6) | (text[at + 2] & 0x3F);
            size = 3;
        } else if (lead >= 0xF0 && lead < 0xF5 && at + 3 < length) {
            code_point = ((uint32_t)(lead & 0x07) << 18) | ((uint32_t)(text[at + 1] & 0x3F) << 12) | ((uint32_t)(text[at + 2] & 0x3F) << 6) |
                         (text[at + 3] & 0x3F);
            size = 4;
        }
        at += size;
        if (code_point >= 0x10000) {
            if (output && units + 2 <= capacity) {
                output[units] = (uint16_t)(0xD800 + ((code_point - 0x10000) >> 10));
                output[units + 1] = (uint16_t)(0xDC00 + ((code_point - 0x10000) & 0x3FF));
            }
            units += 2;
        } else {
            if (output && units < capacity)
                output[units] = (uint16_t)code_point;
            units++;
        }
    }
    return units;
}

static size_t utf8_encode(uint32_t code_point, char *output)
{
    if (code_point < 0x80) {
        output[0] = (char)code_point;
        return 1;
    }
    if (code_point < 0x800) {
        output[0] = (char)(0xC0 | (code_point >> 6));
        output[1] = (char)(0x80 | (code_point & 0x3F));
        return 2;
    }
    if (code_point < 0x10000) {
        output[0] = (char)(0xE0 | (code_point >> 12));
        output[1] = (char)(0x80 | ((code_point >> 6) & 0x3F));
        output[2] = (char)(0x80 | (code_point & 0x3F));
        return 3;
    }
    output[0] = (char)(0xF0 | (code_point >> 18));
    output[1] = (char)(0x80 | ((code_point >> 12) & 0x3F));
    output[2] = (char)(0x80 | ((code_point >> 6) & 0x3F));
    output[3] = (char)(0x80 | (code_point & 0x3F));
    return 4;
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
static int editor_key(LineEditor *editor, KeySym key, int control)
{
    if (control && key == XK_a) {
        editor->select_all = 1;
        editor->caret = editor->length;
        return 1;
    }
    switch (key) {
    case XK_BackSpace:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret > 0)
            editor_erase(editor, previous_code_point(editor, editor->caret), editor->caret);
        editor->select_all = 0;
        return 1;
    case XK_Delete:
    case XK_KP_Delete:
        if (editor->select_all)
            editor_erase(editor, 0, editor->length);
        else if (editor->caret < editor->length)
            editor_erase(editor, editor->caret, next_code_point(editor, editor->caret));
        editor->select_all = 0;
        return 1;
    case XK_Left:
    case XK_KP_Left:
        editor->caret = editor->select_all ? 0 : previous_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case XK_Right:
    case XK_KP_Right:
        editor->caret = editor->select_all ? editor->length : next_code_point(editor, editor->caret);
        editor->select_all = 0;
        return 1;
    case XK_Home:
    case XK_KP_Home:
        editor->caret = 0;
        editor->select_all = 0;
        return 1;
    case XK_End:
    case XK_KP_End:
        editor->caret = editor->length;
        editor->select_all = 0;
        return 1;
    default:
        return 0;
    }
}

static LineEditor *focused_editor(App *app)
{
    switch (app->focus) {
    case FOCUS_URL:
        return &app->url_editor;
    case FOCUS_CONSOLE:
        return &app->console_editor;
    case FOCUS_FIELD:
        return &app->field_editor;
    default:
        return NULL;
    }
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
static int panel_at(App *app, float x, float y, uint32_t *panel, float *panel_x, float *panel_y)
{
    int found = 0;
    float area_y = y - CHROME_HEIGHT;
    if (area_y < 0 || area_y >= area_height(app))
        return 0;
    pthread_rwlock_rdlock(&app->lock);
    for (uint32_t index = 0; index < app->shown_panel_count && !found; index++) {
        const ShownPanel *shown = &app->shown_panels[index];
        if (x >= shown->x && x < shown->x + shown->width && area_y >= shown->y && area_y < shown->y + shown->height) {
            *panel = shown->id;
            *panel_x = x - shown->x;
            *panel_y = area_y - shown->y;
            found = 1;
        }
    }
    pthread_rwlock_unlock(&app->lock);
    return found;
}

// A panel's width (its close mark sits at the right of its header).
static float panel_right(App *app, uint32_t panel)
{
    float width = 0;
    pthread_rwlock_rdlock(&app->lock);
    for (uint32_t index = 0; index < app->shown_panel_count; index++) {
        if (app->shown_panels[index].id == panel)
            width = app->shown_panels[index].width;
    }
    pthread_rwlock_unlock(&app->lock);
    return width;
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
    pthread_rwlock_rdlock(&app->lock);
    ShownTab *shown = active_shown(app);
    float maximum_y = content_height(shown) - page_height(app);
    float maximum_x = content_width(shown) - page_width(app);
    pthread_rwlock_unlock(&app->lock);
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
    app->dirty = 1;
}

// The link the display list has under a page point (CSS px), within slop. Copies the href into
// out; 0 when there is none.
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
    image->bgra = 0;
    return 1;
}

// Called under the read lock (paint holds it), as the shown copies are.
static int video_callback(void *context, uint32_t surface, RasterImage *image)
{
    App *app = ((const PaintContext *)context)->app;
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
    target.pixels = app->pixels + (size_t)top * app->stride + (size_t)left;
    target.width = width;
    target.height = height;
    target.stride = app->stride;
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
        add_hit(LINUX_HIT_TAB, x, 6, tab_width - 28, TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
        add_hit(LINUX_HIT_TAB_CLOSE, x + tab_width - 28, 6, 26, TAB_STRIP_HEIGHT - 6, chrome->tab_ids[index]);
    }
    float plus_x = 8 + tab_width * (float)chrome->tab_count;
    if (plus_x > width - 40)
        plus_x = width - 40;
    list_text(app, plus_x + 10, 25, 18, 0, 0xFF5F6368u, "+", 1);
    add_hit(LINUX_HIT_NEW_TAB, plus_x, 4, 32, TAB_STRIP_HEIGHT - 4, 0);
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
    add_hit(LINUX_HIT_BACK, 4, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    add_hit(LINUX_HIT_FORWARD, 4 + BUTTON_WIDTH, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
    add_hit(chrome->loading ? LINUX_HIT_STOP : LINUX_HIT_RELOAD, 4 + BUTTON_WIDTH * 2, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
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
    add_hit(LINUX_HIT_URL, url_x, top + 6, url_width, TOOLBAR_HEIGHT - 12, 0);
    list_text(app, width - BUTTON_WIDTH + 6, top + 26, 15, TEXT_MONOSPACE, app->console_open ? 0xFF1A73E8u : enabled, ">_", 2);
    add_hit(LINUX_HIT_CONSOLE_TOGGLE, width - BUTTON_WIDTH, top, BUTTON_WIDTH, TOOLBAR_HEIGHT, 0);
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
    add_hit(LINUX_HIT_CONSOLE_INPUT, 0, input_top - 2, width, CONSOLE_LINE + 10, 0);
}

// A <select>'s options as a list over the page.
static void build_select(App *app)
{
    const ShownSelect *select = &app->select;
    float width = view_width(app);
    float height = (float)app->height / app->density;
    add_hit(LINUX_HIT_SELECT_BACKDROP, 0, 0, width, height, 0);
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
        add_hit(LINUX_HIT_OPTION, x, top, box_width, row, index);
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
        add_hit(LINUX_HIT_PALETTE_ENTRY, x, row_top, width, PALETTE_ROW, index);
    }
    list_unclip(app);
}

static void paint_selection(App *app, int32_t top, int32_t bottom);

static void paint(App *app)
{
    if (!app->pixels)
        return;
    pthread_rwlock_rdlock(&app->lock);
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
    uint32_t tab = shown ? shown->tab : 0;
    pthread_rwlock_unlock(&app->lock);
    app->paints++;
    if (app->trace)
        fprintf(stderr, "paint %llu %dx%d tab=%u scroll=%.0f,%.0f\n", (unsigned long long)app->paints, app->width, app->height, tab,
                (double)app->scroll_x, (double)app->scroll_y);
}

// ---- the window's pixels ---------------------------------------------------------------------------

static int shm_failed;

static int shm_error(Display *display, XErrorEvent *event)
{
    (void)display;
    (void)event;
    shm_failed = 1;
    return 0;
}

static void image_destroy(App *app)
{
    if (!app->image)
        return;
    if (app->shm_attached) {
        XShmDetach(app->display, &app->shm);
        XSync(app->display, False);
        shmdt(app->shm.shmaddr);
        app->image->data = NULL;
        app->shm_attached = 0;
    }
    XDestroyImage(app->image);  // frees a plain image's malloc'd pixels too
    app->image = NULL;
    app->pixels = NULL;
}

// The window's pixels: a shared-memory image when the server is on this machine (no copy
// through the socket), else a plain one sent with XPutImage. 0 on success.
static int image_create(App *app, int32_t width, int32_t height)
{
    static int shm_usable = -1;
    image_destroy(app);
    if (shm_usable < 0)
        shm_usable = XShmQueryExtension(app->display) ? 1 : 0;
    if (shm_usable) {
        XImage *image = XShmCreateImage(app->display, app->visual, (unsigned)app->depth, ZPixmap, NULL, &app->shm, (unsigned)width, (unsigned)height);
        if (image) {
            app->shm.shmid = shmget(IPC_PRIVATE, (size_t)image->bytes_per_line * (size_t)image->height, IPC_CREAT | 0600);
            void *memory = app->shm.shmid >= 0 ? shmat(app->shm.shmid, NULL, 0) : (void *)-1;
            if (memory != (void *)-1) {
                app->shm.shmaddr = memory;
                image->data = memory;
                app->shm.readOnly = False;
                // A remote server refuses the attach with an X error, not a return value.
                shm_failed = 0;
                XErrorHandler previous = XSetErrorHandler(shm_error);
                XShmAttach(app->display, &app->shm);
                XSync(app->display, False);
                XSetErrorHandler(previous);
                // Removed now, freed when both sides detach (no segment leaks if we crash).
                shmctl(app->shm.shmid, IPC_RMID, NULL);
                if (!shm_failed) {
                    if (app->trace)
                        fprintf(stderr, "image %dx%d shared memory\n", width, height);
                    app->image = image;
                    app->shm_attached = 1;
                    app->pixels = (uint32_t *)(void *)image->data;
                    app->stride = image->bytes_per_line / 4;
                    app->width = width;
                    app->height = height;
                    return 0;
                }
                shmdt(memory);
            } else if (app->shm.shmid >= 0) {
                shmctl(app->shm.shmid, IPC_RMID, NULL);
            }
            image->data = NULL;
            XDestroyImage(image);
        }
        shm_usable = 0;
    }
    char *pixels = calloc((size_t)width * (size_t)height, 4);
    if (!pixels)
        return -1;
    XImage *image = XCreateImage(app->display, app->visual, (unsigned)app->depth, ZPixmap, 0, pixels, (unsigned)width, (unsigned)height, 32, width * 4);
    if (!image) {
        free(pixels);
        return -1;
    }
    if (app->trace)
        fprintf(stderr, "image %dx%d XPutImage (no MIT-SHM)\n", width, height);
    app->image = image;
    app->pixels = (uint32_t *)(void *)pixels;
    app->stride = width;
    app->width = width;
    app->height = height;
    return 0;
}

static void image_show(App *app)
{
    if (!app->image)
        return;
    if (app->shm_attached) {
        XShmPutImage(app->display, app->window, app->gc, app->image, 0, 0, 0, 0, (unsigned)app->width, (unsigned)app->height, False);
        // The server reads the segment after the request: wait, or the next paint writes into
        // pixels it is still copying.
        XSync(app->display, False);
    } else {
        XPutImage(app->display, app->window, app->gc, app->image, 0, 0, 0, 0, (unsigned)app->width, (unsigned)app->height);
        XFlush(app->display);
    }
}

static void resize(App *app, int32_t width, int32_t height)
{
    if (width <= 0 || height <= 0 || (width == app->width && height == app->height && app->image))
        return;
    if (image_create(app, width, height) != 0) {
        app->width = 0;
        app->height = 0;
        return;
    }
    send_viewport(app);
    app->dirty = 1;
}

// ---- the clipboard (X selections) -------------------------------------------------------------------

// Ctrl+C: this window owns CLIPBOARD and answers SelectionRequests with the text from now on.
static void clipboard_copy(App *app, const char *text, size_t length, Time time)
{
    char *copy = malloc(length + 1);
    if (!copy)
        return;
    memcpy(copy, text, length);
    copy[length] = 0;
    free(app->clipboard);
    app->clipboard = copy;
    app->clipboard_length = length;
    XSetSelectionOwner(app->display, app->atom_clipboard, app->window, time);
}

static void insert_pasted(App *app, char *text, size_t length)
{
    LineEditor *editor = focused_editor(app);
    if (!editor)
        return;
    // One line: a pasted newline would end the URL or the field's value.
    for (size_t index = 0; index < length; index++) {
        if (text[index] == '\r' || text[index] == '\n' || text[index] == '\t')
            text[index] = ' ';
    }
    editor_insert(editor, text, length);
    app->dirty = 1;
}

static void send_field_edit(App *app);

// Ctrl+V: our own text at once; another client's arrives later as a SelectionNotify, for the
// editor that had focus when it was asked for.
static void clipboard_paste(App *app, Time time)
{
    if (XGetSelectionOwner(app->display, app->atom_clipboard) == app->window) {
        if (app->clipboard) {
            char *copy = strdup(app->clipboard);
            if (copy) {
                insert_pasted(app, copy, app->clipboard_length);
                free(copy);
            }
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
        }
        return;
    }
    app->paste_pending = 1;
    app->paste_focus = app->focus;
    app->paste_tried_string = 0;
    XConvertSelection(app->display, app->atom_clipboard, app->atom_utf8_string, app->atom_paste, app->window, time);
}

static void on_selection_notify(App *app, XSelectionEvent *event)
{
    if (!app->paste_pending || event->selection != app->atom_clipboard)
        return;
    if (event->property == None) {
        // UTF8_STRING refused: older clients only offer STRING (Latin-1).
        if (!app->paste_tried_string) {
            app->paste_tried_string = 1;
            XConvertSelection(app->display, app->atom_clipboard, XA_STRING, app->atom_paste, app->window, event->time);
            return;
        }
        app->paste_pending = 0;
        return;
    }
    app->paste_pending = 0;
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long left = 0;
    unsigned char *data = NULL;
    // Up to 1 MB of text; INCR transfers (larger pastes) are not followed.
    if (XGetWindowProperty(app->display, app->window, app->atom_paste, 0, 1 << 18, True, AnyPropertyType, &type, &format, &count, &left, &data) !=
            Success ||
        !data)
        return;
    if (format == 8 && type != app->atom_incr && app->focus == app->paste_focus) {
        char *text = NULL;
        size_t length = 0;
        if (type == XA_STRING) {
            text = malloc(count * 2 + 1);
            for (unsigned long index = 0; text && index < count; index++)
                length += utf8_encode(data[index], text + length);
        } else {
            text = malloc(count + 1);
            if (text) {
                memcpy(text, data, count);
                length = count;
            }
        }
        if (text) {
            insert_pasted(app, text, length);
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
            free(text);
        }
    }
    XFree(data);
}

// Another client wants what we copied: TARGETS, UTF8_STRING or STRING.
static void on_selection_request(App *app, XSelectionRequestEvent *request)
{
    XSelectionEvent reply;
    memset(&reply, 0, sizeof reply);
    reply.type = SelectionNotify;
    reply.display = request->display;
    reply.requestor = request->requestor;
    reply.selection = request->selection;
    reply.target = request->target;
    reply.time = request->time;
    reply.property = None;
    Atom property = request->property != None ? request->property : request->target;
    if (request->selection == app->atom_clipboard && app->clipboard) {
        if (request->target == app->atom_targets) {
            Atom targets[3] = {app->atom_targets, app->atom_utf8_string, XA_STRING};
            XChangeProperty(app->display, request->requestor, property, XA_ATOM, 32, PropModeReplace, (unsigned char *)targets, 3);
            reply.property = property;
        } else if (request->target == app->atom_utf8_string || request->target == XA_STRING) {
            // STRING is Latin-1 by the ICCCM; past Latin-1 it gets '?'.
            unsigned char *bytes = (unsigned char *)app->clipboard;
            size_t length = app->clipboard_length;
            unsigned char *latin = NULL;
            if (request->target == XA_STRING) {
                latin = malloc(length + 1);
                size_t written = 0;
                for (size_t at = 0; latin && at < length;) {
                    unsigned char lead = bytes[at];
                    uint32_t code_point = lead;
                    size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
                    if (size == 2 && at + 1 < length)
                        code_point = ((uint32_t)(lead & 0x1F) << 6) | (bytes[at + 1] & 0x3F);
                    else if (size > 2)
                        code_point = '?';
                    latin[written++] = (unsigned char)(code_point < 256 ? code_point : '?');
                    at += size;
                }
                bytes = latin;
                length = written;
            }
            if (bytes) {
                XChangeProperty(app->display, request->requestor, property, request->target, 8, PropModeReplace, bytes, (int)length);
                reply.property = property;
            }
            free(latin);
        }
    }
    XSendEvent(app->display, request->requestor, False, 0, (XEvent *)&reply);
}

// ---- input ------------------------------------------------------------------------------------------

static void focus_url(App *app)
{
    pthread_rwlock_rdlock(&app->lock);
    editor_set(&app->url_editor, app->chrome.url, strlen(app->chrome.url));
    pthread_rwlock_unlock(&app->lock);
    app->url_editor.select_all = 1;
    app->focus = FOCUS_URL;
    app->dirty = 1;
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
    size_t units = utf8_to_utf16(app->field_editor.text, app->field_editor.length, NULL, 0);
    uint16_t *text = malloc((units + 1) * sizeof *text);
    if (!text)
        return;
    utf8_to_utf16(app->field_editor.text, app->field_editor.length, text, units);
    size_t caret = utf8_to_utf16(app->field_editor.text, app->field_editor.caret, NULL, 0);
    if (app->browser)
        post(app, browser_post_edit(app->browser, text, units, (int32_t)caret, -1, -1));
    free(text);
}

// Every user action leaves the skin here, by name (#85): keys and buttons through the tables
// in linux_bindings.h, the URL field through the palette.
static void post_command(App *app, const char *name, const char *argument, size_t length)
{
    if (app->browser)
        post(app, browser_post_command(app->browser, name, argument, length));
}

// Enter in the URL field, or a click on a palette row (entry: its index; -1: Enter, which takes
// the highlighted row when there is one).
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
        post_command(app, LINUX_COMMAND_NAVIGATE, editor->text, editor->length);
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
    if (strcmp(command->name, LINUX_SKIN_URL_FOCUS) == 0) {
        leave_field(app);
        focus_url(app);
    } else if (strcmp(command->name, LINUX_SKIN_PALETTE_OPEN) == 0) {
        leave_field(app);
        if (command->length > 0)
            editor_set(&app->url_editor, command->argument, command->length);
        else
            editor_set(&app->url_editor, ">", 1);
        app->url_editor.select_all = 0;
        app->palette_selected = 0;
        app->focus = FOCUS_URL;
    } else if (strcmp(command->name, LINUX_SKIN_CONSOLE_TOGGLE) == 0) {
        toggle_console(app);
    } else if (strcmp(command->name, LINUX_SKIN_CLIPBOARD_WRITE) == 0) {
        // No event to take a time from (the page asked): CurrentTime, which ICCCM frowns on and
        // every server accepts.
        clipboard_copy(app, command->argument, command->length, CurrentTime);
    }
    app->dirty = 1;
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

// The selection's runs, or NULL when it belongs to another tab or its text went away (a new
// page, a re-layout that moved it). Called under the read lock.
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

// Button 1 went down on the page at window CSS px (x, y).
static void selection_press(App *app, float x, float y, Time time, int shift)
{
    float dx = x - app->last_press_x;
    float dy = y - app->last_press_y;
    // Synthetic events (tests/linux_input.c click) carry CurrentTime (0): never a double click.
    int again = time != CurrentTime && time >= app->last_press_time && time - app->last_press_time < 400 && dx * dx + dy * dy < 16;
    app->click_count = again && app->click_count < 3 ? app->click_count + 1 : 1;
    app->last_press_time = time;
    app->last_press_x = x;
    app->last_press_y = y;
    app->selecting = 1;
    app->selection_dragged = 0;
    TextMeasure measure = {selection_advance, app};
    pthread_rwlock_rdlock(&app->lock);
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
    pthread_rwlock_unlock(&app->lock);
    app->dirty = 1;
}

static void selection_drag(App *app, float x, float y)
{
    float dx = x - app->last_press_x;
    float dy = y - app->last_press_y;
    if (!app->selection_dragged && dx * dx + dy * dy < 16)
        return;  // a click's jitter
    app->selection_dragged = 1;
    TextMeasure measure = {selection_advance, app};
    pthread_rwlock_rdlock(&app->lock);
    const ShownTab *shown = selection_list(app);
    TextPoint point;
    if (shown &&
        text_point_at(shown->list, shown->length, &measure, x - page_left(app) + app->scroll_x, y - page_top(app) + app->scroll_y, app->scroll_x, app->scroll_y, &point))
        text_select_extend(shown->list, shown->length, point, &app->page_selection);
    pthread_rwlock_unlock(&app->lock);
    app->dirty = 1;
}

// Ctrl+C on the page: the selected text to CLIPBOARD. 1 when there was some.
static int selection_copy(App *app, Time time)
{
    TextMeasure measure = {selection_advance, app};
    pthread_rwlock_rdlock(&app->lock);
    const ShownTab *shown = selection_list(app);
    size_t length = shown ? text_selection_text(shown->list, shown->length, &measure, &app->page_selection, NULL, 0) : 0;
    char *text = length ? malloc(length + 1) : NULL;
    if (text) {
        text_selection_text(shown->list, shown->length, &measure, &app->page_selection, text, length);
        text[length] = 0;
    }
    pthread_rwlock_unlock(&app->lock);
    if (!text)
        return 0;
    clipboard_copy(app, text, length, time);
    free(text);
    return 1;
}

static void selection_select_all(App *app)
{
    pthread_rwlock_rdlock(&app->lock);
    ShownTab *shown = active_shown(app);
    if (shown && shown->list) {
        text_select_all(shown->list, shown->length, &app->page_selection);
        app->selection_tab = shown->tab;
    }
    pthread_rwlock_unlock(&app->lock);
    app->dirty = 1;
}

// The highlight over the page just drawn (rows top..bottom of the window). Under the read lock.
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
    text_paint_boxes(app->pixels, app->width, bottom, app->stride, app->density, app->scroll_x - page_left(app), app->scroll_y, top, boxes, count,
                     0x663390FFu);
}

static void on_click(App *app, float x, float y)
{
    const Hit *hit = hit_at(x, y);
    if (app->select.active) {
        if (hit && hit->kind == LINUX_HIT_OPTION) {
            pthread_rwlock_rdlock(&app->lock);
            int disabled = hit->value < app->select.count && app->select.disabled[hit->value];
            uint32_t select = app->select.select;
            pthread_rwlock_unlock(&app->lock);
            if (disabled)
                return;
            post(app, browser_post_choose_option(app->browser, select, (int32_t)hit->value));
        }
        pthread_rwlock_wrlock(&app->lock);
        app->select.active = 0;
        pthread_rwlock_unlock(&app->lock);
        app->dirty = 1;
        return;
    }
    if (hit) {
        if (hit->kind == LINUX_HIT_PALETTE_ENTRY) {
            run_url_field(app, (int32_t)hit->value);
            app->dirty = 1;
            return;
        }
        if (hit->kind != LINUX_HIT_URL && app->focus == FOCUS_URL)
            app->focus = FOCUS_PAGE;
        for (size_t index = 0; index < sizeof linux_button_bindings / sizeof linux_button_bindings[0]; index++) {
            if (linux_button_bindings[index].hit != hit->kind)
                continue;
            const char *name = linux_button_bindings[index].command;
            int32_t row = browser_command_find(name, strlen(name));
            char argument[16] = "";
            if (row >= 0 && browser_commands[row].argument == COMMAND_ARGUMENT_TAB)
                snprintf(argument, sizeof argument, "%u", hit->value);
            post_command(app, name, argument, strlen(argument));
        }
        if (hit->kind == LINUX_HIT_URL && app->focus != FOCUS_URL) {
            // As Ctrl+L does: the page's field is blurred first, or its caret stays drawn (the core
            // still has it focused) beside the URL field's, and two carets show (#102).
            leave_field(app);
            focus_url(app);
        }
        if (hit->kind == LINUX_HIT_CONSOLE_INPUT) {
            leave_field(app);
            app->focus = FOCUS_CONSOLE;
        }
        app->dirty = 1;
        return;
    }
    // A panel's: the core finds the row; the header's close mark closes it.
    uint32_t panel = 0;
    float panel_x = 0;
    float panel_y = 0;
    if (panel_at(app, x, y, &panel, &panel_x, &panel_y)) {
        int close = panel_y < PANEL_HEADER_HEIGHT && panel_x >= panel_right(app, panel) - 22;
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
    pthread_rwlock_rdlock(&app->lock);
    int has_link = link_at(active_shown(app), page_x, page_y, 2, href, sizeof href);
    pthread_rwlock_unlock(&app->lock);
    post(app, browser_post_tap(app->browser, page_x, page_y, has_link ? href : NULL));
    app->dirty = 1;
}

// Text a key typed, as UTF-8 into text (at least 8 bytes): through the input method when there
// is one (compose sequences, IMEs that commit text), else from the keysym (Latin-1 keysyms are
// their code points; Unicode keysyms carry theirs). Returns its length; 0 for keys that type
// nothing. An IME commit longer than the buffer is dropped (XBufferOverflow).
static size_t typed_text(App *app, XKeyEvent *event, char *text, size_t capacity, KeySym *keysym)
{
    if (app->input_context) {
        Status status = 0;
        int length = Xutf8LookupString(app->input_context, event, text, (int)capacity - 1, keysym, &status);
        if (status == XLookupChars || status == XLookupBoth)
            return length > 0 ? (size_t)length : 0;
        return 0;
    }
    char latin[32];
    XLookupString(event, latin, sizeof latin, keysym, NULL);
    uint32_t code_point = 0;
    if ((*keysym >= 0x20 && *keysym <= 0x7E) || (*keysym >= 0xA0 && *keysym <= 0xFF))
        code_point = (uint32_t)*keysym;
    else if ((*keysym & 0xFF000000u) == 0x01000000u)
        code_point = (uint32_t)(*keysym & 0x00FFFFFFu);
    if (code_point == 0 || code_point > 0x10FFFF)
        return 0;
    return utf8_encode(code_point, text);
}

static void on_key(App *app, XKeyEvent *event)
{
    char text[256];
    KeySym composed = NoSymbol;
    size_t text_length = typed_text(app, event, text, sizeof text, &composed);
    KeySym key = XLookupKeysym(event, 0);
    int control = (event->state & ControlMask) != 0;
    int alt = (event->state & Mod1Mask) != 0;
    int shift = (event->state & ShiftMask) != 0;
    // Browser-wide keys first: the binding table, exact modifiers (Ctrl+T is not Ctrl+Shift+T).
    uint32_t modifiers = (control ? LINUX_BINDING_CONTROL : 0) | (shift ? LINUX_BINDING_SHIFT : 0) | (alt ? LINUX_BINDING_ALT : 0);
    for (size_t index = 0; index < sizeof linux_key_bindings / sizeof linux_key_bindings[0]; index++) {
        if (linux_key_bindings[index].keysym == key && linux_key_bindings[index].modifiers == modifiers) {
            post_command(app, linux_key_bindings[index].command, "", 0);
            return;
        }
    }
    if (app->select.active && key == XK_Escape) {
        pthread_rwlock_wrlock(&app->lock);
        app->select.active = 0;
        pthread_rwlock_unlock(&app->lock);
        app->dirty = 1;
        return;
    }
    LineEditor *editor = focused_editor(app);
    if (editor) {
        if (control && key == XK_v) {
            clipboard_paste(app, event->time);
            app->dirty = 1;
            return;
        }
        if (control && key == XK_c) {
            clipboard_copy(app, editor->text, editor->length, event->time);
            return;
        }
        if (key == XK_Escape) {
            if (app->focus == FOCUS_FIELD)
                leave_field(app);
            app->focus = FOCUS_PAGE;
            app->dirty = 1;
            return;
        }
        if (key == XK_Tab && app->focus == FOCUS_FIELD) {
            leave_field(app);
            app->dirty = 1;
            return;
        }
        if (app->focus == FOCUS_URL && (key == XK_Down || key == XK_Up)) {
            // The palette's highlighted row (the core keeps no state for it: it is only what
            // Enter will take).
            BrowserPalette palette;
            browser_palette(editor->text, editor->length, &palette);
            uint32_t shown = palette.count < PALETTE_ROWS_SHOWN ? palette.count : PALETTE_ROWS_SHOWN;
            if (shown > 0)
                app->palette_selected = (app->palette_selected + (key == XK_Down ? 1 : shown - 1)) % shown;
            app->dirty = 1;
            return;
        }
        if (key == XK_Return || key == XK_KP_Enter) {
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
            app->dirty = 1;
            return;
        }
        if (editor_key(editor, key, control)) {
            // An edit, or only the caret moving: the core keeps both.
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
            if (app->focus == FOCUS_URL)
                app->palette_selected = 0;
            app->dirty = 1;
            return;
        }
        // Typed text; Ctrl and Alt chords are shortcuts, not text (AltGr is Mod5 on X11, so
        // it still types).
        if (text_length > 0 && !control && !alt && (unsigned char)text[0] >= 0x20 && text[0] != 0x7F) {
            editor_insert(editor, text, text_length);
            if (app->focus == FOCUS_FIELD)
                send_field_edit(app);
            if (app->focus == FOCUS_URL)
                app->palette_selected = 0;
            app->dirty = 1;
        }
        return;
    }
    // The page has the keyboard: its selection, then scrolling (pages get no key events from the
    // skin yet).
    if (control && key == XK_c) {
        selection_copy(app, event->time);
        return;
    }
    if (control && key == XK_a) {
        selection_select_all(app);
        return;
    }
    float line = SCROLL_LINE;
    float screen = page_height(app) - SCROLL_LINE;
    switch (key) {
    case XK_Down:
        scroll_to(app, app->scroll_x, app->scroll_y + line);
        break;
    case XK_Up:
        scroll_to(app, app->scroll_x, app->scroll_y - line);
        break;
    case XK_Right:
        scroll_to(app, app->scroll_x + line, app->scroll_y);
        break;
    case XK_Left:
        scroll_to(app, app->scroll_x - line, app->scroll_y);
        break;
    case XK_Page_Down:
    case XK_space:
        scroll_to(app, app->scroll_x, app->scroll_y + (shift && key == XK_space ? -screen : screen));
        break;
    case XK_Page_Up:
        scroll_to(app, app->scroll_x, app->scroll_y - screen);
        break;
    case XK_Home:
        scroll_to(app, app->scroll_x, 0);
        break;
    case XK_End:
        scroll_to(app, app->scroll_x, 1e9f);
        break;
    }
}

static void set_title(App *app, const char *title)
{
    char shown[sizeof app->window_title];
    if (title[0])
        snprintf(shown, sizeof shown, "%.500s - Browser", title);
    else
        snprintf(shown, sizeof shown, "Browser");
    if (strcmp(shown, app->window_title) == 0)
        return;
    memcpy(app->window_title, shown, sizeof shown);
    XChangeProperty(app->display, app->window, app->atom_net_wm_name, app->atom_utf8_string, 8, PropModeReplace, (unsigned char *)shown,
                    (int)strlen(shown));
    XStoreName(app->display, app->window, shown);
}

// What the core changed since the last look: scroll instructions, the focused field, the
// title, and rows it handed back for the skin to carry out.
static void on_show(App *app)
{
    pthread_rwlock_wrlock(&app->lock);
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
    if (field->serial != app->field_serial) {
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
    char title[sizeof app->chrome.title];
    memcpy(title, app->chrome.title, sizeof title);
    SkinCommand *commands = app->commands;
    app->commands = NULL;
    pthread_rwlock_unlock(&app->lock);
    set_title(app, title);
    if (page_moved)
        send_viewport(app);
    if (scroll_changed) {
        app->scroll_x = -1;  // force scroll_to to see a change
        scroll_to(app, scroll_x, scroll_y);
    }
    while (commands) {
        SkinCommand *next = commands->next;
        run_skin_command(app, commands);
        free(commands);
        commands = next;
    }
    app->dirty = 1;
}

static void on_motion(App *app, int x, int y)
{
    float css_x = (float)x / app->density;
    float css_y = (float)y / app->density;
    char href[4096];
    int over = 0;
    if (on_page(app, css_x, css_y)) {
        pthread_rwlock_rdlock(&app->lock);
        over = link_at(active_shown(app), css_x - page_left(app) + app->scroll_x, css_y - page_top(app) + app->scroll_y, 0, href, sizeof href);
        pthread_rwlock_unlock(&app->lock);
    }
    if (over != app->hand_shown) {
        app->hand_shown = over;
        XDefineCursor(app->display, app->window, over ? app->hand_cursor : app->arrow_cursor);
    }
}

static void on_event(App *app, XEvent *event)
{
    switch (event->type) {
    case Expose:
        if (event->xexpose.count == 0)
            app->dirty = 1;
        break;
    case ConfigureNotify:
        resize(app, event->xconfigure.width, event->xconfigure.height);
        break;
    case KeyPress:
        on_key(app, &event->xkey);
        break;
    case ButtonPress: {
        // Wheel notches are buttons 4-7; Shift turns the vertical wheel sideways.
        float notch = SCROLL_LINE * 3;
        int shift = (event->xbutton.state & ShiftMask) != 0;
        uint32_t wheel_panel = 0;
        float wheel_x = 0;
        float wheel_y = 0;
        int button = (int)event->xbutton.button;
        if ((button == 4 || button == 5) &&
            panel_at(app, (float)event->xbutton.x / app->density, (float)event->xbutton.y / app->density, &wheel_panel, &wheel_x, &wheel_y)) {
            // Three rows a notch, as the page scrolls three lines.
            post(app, browser_post_panel_input(app->browser, wheel_panel, 2, wheel_x, wheel_y, button == 4 ? -3 : 3));
            break;
        }
        switch (event->xbutton.button) {
        case 4:
            if (shift)
                scroll_to(app, app->scroll_x - notch, app->scroll_y);
            else
                scroll_to(app, app->scroll_x, app->scroll_y - notch);
            break;
        case 5:
            if (shift)
                scroll_to(app, app->scroll_x + notch, app->scroll_y);
            else
                scroll_to(app, app->scroll_x, app->scroll_y + notch);
            break;
        case 6:
            scroll_to(app, app->scroll_x - notch, app->scroll_y);
            break;
        case 7:
            scroll_to(app, app->scroll_x + notch, app->scroll_y);
            break;
        case Button1: {
            // On the page (not the chrome, the console or a popup): a selection starts.
            float x = (float)event->xbutton.x / app->density;
            float y = (float)event->xbutton.y / app->density;
            if (!app->select.active && !hit_at(x, y) && on_page(app, x, y))
                selection_press(app, x, y, event->xbutton.time, shift);
            break;
        }
        }
        break;
    }
    case ButtonRelease:
        if (event->xbutton.button == Button1) {
            // A drag, a double or triple click and a shift-click select; only a plain click
            // reaches the page (links, fields). Its press left a collapsed selection there (no
            // highlight, nothing to copy) that a shift-click extends from.
            int selected = app->selecting && app->selection_dragged;
            app->selecting = 0;
            if (!selected)
                on_click(app, (float)event->xbutton.x / app->density, (float)event->xbutton.y / app->density);
            app->dirty = 1;
        }
        break;
    case MotionNotify:
        if (app->selecting)
            selection_drag(app, (float)event->xmotion.x / app->density, (float)event->xmotion.y / app->density);
        on_motion(app, event->xmotion.x, event->xmotion.y);
        break;
    case FocusIn:
        if (app->input_context)
            XSetICFocus(app->input_context);
        break;
    case FocusOut:
        if (app->input_context)
            XUnsetICFocus(app->input_context);
        // Leaving the window writes the session, as Android's onPause and Win32's deactivation do.
        if (app->browser)
            post(app, browser_post_pause(app->browser));
        break;
    case ClientMessage:
        if ((Atom)event->xclient.data.l[0] == app->atom_delete_window)
            app->quit = 1;
        break;
    case SelectionRequest:
        on_selection_request(app, &event->xselectionrequest);
        break;
    case SelectionClear:
        if (event->xselectionclear.selection == app->atom_clipboard) {
            free(app->clipboard);
            app->clipboard = NULL;
            app->clipboard_length = 0;
        }
        break;
    case SelectionNotify:
        on_selection_notify(app, &event->xselection);
        break;
    }
}

// ---- process ----------------------------------------------------------------------------------------

// SIGTERM and SIGINT end the loop like closing the window (session and cookies written): one
// byte into the pipe the loop polls, which is all a handler may safely do.
static void on_quit_signal(int signal_number)
{
    (void)signal_number;
    char byte = 'q';
    ssize_t written = write(app_storage.ui_pipe[1], &byte, 1);
    (void)written;
}

// Xft.dpi from the server's resources (what desktops set for scaling); 96 without one.
static float screen_density(Display *display)
{
    const char *resources = XResourceManagerString(display);
    const char *found = resources ? strstr(resources, "Xft.dpi:") : NULL;
    float dpi = found ? strtof(found + 8, NULL) : 96.0f;
    float density = dpi / 96.0f;
    return density >= 1.0f && density <= 4.0f ? density : 1.0f;
}

static int open_window(App *app, int32_t width, int32_t height)
{
    Display *display = app->display;
    app->screen = DefaultScreen(display);
    app->visual = DefaultVisual(display, app->screen);
    app->depth = DefaultDepth(display, app->screen);
    // raster.c writes 0xAARRGGBB words: a depth-24/32 TrueColor visual with these masks on a
    // little-endian machine takes them as they are.
    if (app->visual->class != TrueColor || (app->depth != 24 && app->depth != 32) || app->visual->red_mask != 0xFF0000 ||
        app->visual->green_mask != 0xFF00 || app->visual->blue_mask != 0xFF) {
        fprintf(stderr, "browser: the X screen needs a 24-bit TrueColor visual (has depth %d)\n", app->depth);
        return -1;
    }
    app->screen_width = DisplayWidth(display, app->screen);
    app->screen_height = DisplayHeight(display, app->screen);
    XSetWindowAttributes attributes;
    memset(&attributes, 0, sizeof attributes);
    attributes.background_pixel = WhitePixel(display, app->screen);
    attributes.bit_gravity = NorthWestGravity;
    app->window = XCreateWindow(display, RootWindow(display, app->screen), 0, 0, (unsigned)width, (unsigned)height, 0, app->depth, InputOutput,
                                app->visual, CWBackPixel | CWBitGravity, &attributes);
    if (!app->window)
        return -1;
    app->gc = XCreateGC(display, app->window, 0, NULL);
    app->atom_protocols = XInternAtom(display, "WM_PROTOCOLS", False);
    app->atom_delete_window = XInternAtom(display, "WM_DELETE_WINDOW", False);
    app->atom_clipboard = XInternAtom(display, "CLIPBOARD", False);
    app->atom_utf8_string = XInternAtom(display, "UTF8_STRING", False);
    app->atom_targets = XInternAtom(display, "TARGETS", False);
    app->atom_paste = XInternAtom(display, "BROWSER_PASTE", False);
    app->atom_net_wm_name = XInternAtom(display, "_NET_WM_NAME", False);
    app->atom_incr = XInternAtom(display, "INCR", False);
    XSetWMProtocols(display, app->window, &app->atom_delete_window, 1);
    XClassHint class_hint = {(char *)"browser", (char *)"Browser"};
    XSetClassHint(display, app->window, &class_hint);
    set_title(app, "");
    app->arrow_cursor = XCreateFontCursor(display, XC_left_ptr);
    app->hand_cursor = XCreateFontCursor(display, XC_hand2);
    XDefineCursor(display, app->window, app->arrow_cursor);
    long event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                      FocusChangeMask | PropertyChangeMask;
    // The input method (compose sequences, IMEs): committed text only, no preedit drawn inline,
    // as on Win32. Without one, keys type their keysym's character.
    XSetLocaleModifiers("");
    app->input_method = XOpenIM(display, NULL, NULL, NULL);
    if (app->input_method) {
        app->input_context = XCreateIC(app->input_method, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, app->window,
                                       XNFocusWindow, app->window, NULL);
        long filter = 0;
        if (app->input_context && !XGetICValues(app->input_context, XNFilterEvents, &filter, NULL))
            event_mask |= filter;
    }
    XSelectInput(display, app->window, event_mask);
    return image_create(app, width, height);
}

static void usage(void)
{
    printf("browser %s (Linux, X11)\n"
           "usage: browser [--trace] [--size WIDTHxHEIGHT] [--console-file FILE] [--control FIFO] [URL...]\n"
           "  --trace     chrome, presents, paints and HTTP exchanges as lines on stderr\n"
           "  --size      the window in device pixels (default 1100x800 CSS px at the screen's scale)\n"
           "  --console-file  tools: keep the active tab's console text in FILE\n"
           "  --control   tools: lines from FIFO run as console lines, \"> name argument\" as commands\n"
           "Files: $XDG_DATA_HOME/browser, $XDG_CACHE_HOME/browser; downloads to XDG_DOWNLOAD_DIR.\n",
           BROWSER_LABEL);
}

// --control (tools, #93): whole lines from the FIFO; "> name argument" is a command, the rest
// console lines. A partial line waits for its newline (one 64 KB buffer, oldest bytes dropped
// past it).
static void read_control(App *app)
{
    static char pending[65536];
    static size_t used;
    for (;;) {
        ssize_t count = read(app->control_fd, pending + used, sizeof pending - 1 - used);
        if (count <= 0)
            break;
        used += (size_t)count;
        char *start = pending;
        char *newline;
        while ((newline = memchr(start, '\n', used - (size_t)(start - pending))) != NULL) {
            *newline = 0;
            size_t length = (size_t)(newline - start);
            if (length >= 2 && start[0] == '>' && start[1] == ' ') {
                char *name = start + 2;
                char *space = strchr(name, ' ');
                const char *argument = space ? space + 1 : "";
                if (space)
                    *space = 0;
                post_command(app, name, argument, strlen(argument));
            } else if (length > 0 && app->browser) {
                post(app, browser_post_console_line(app->browser, start, length));
            }
            start = newline + 1;
        }
        used -= (size_t)(start - pending);
        memmove(pending, start, used);
        if (used == sizeof pending - 1)
            used = 0;
    }
}

int main(int argc, char **argv)
{
    App *app = &app_storage;
    int32_t width = 0;
    int32_t height = 0;
    app->open_urls = calloc((size_t)argc, sizeof *app->open_urls);
    for (int index = 1; index < argc; index++) {
        if (strcmp(argv[index], "--trace") == 0) {
            app->trace = 1;
        } else if (strcmp(argv[index], "--size") == 0 && index + 1 < argc) {
            if (sscanf(argv[++index], "%dx%d", &width, &height) != 2 || width < 64 || height < 64 || width > 16384 || height > 16384) {
                fprintf(stderr, "browser: --size wants WIDTHxHEIGHT\n");
                return 2;
            }
        } else if (strcmp(argv[index], "--console-file") == 0 && index + 1 < argc) {
            app->console_file = argv[++index];
        } else if (strcmp(argv[index], "--control") == 0 && index + 1 < argc) {
            app->control_path = argv[++index];
        } else if (strcmp(argv[index], "--help") == 0 || strcmp(argv[index], "-h") == 0 || strcmp(argv[index], "--version") == 0) {
            usage();
            return 0;
        } else if (argv[index][0] == '-') {
            fprintf(stderr, "browser: unknown option %s (--help)\n", argv[index]);
            return 2;
        } else if (app->open_urls) {
            app->open_urls[app->open_url_count++] = argv[index];
        }
    }
    // The user's locale for the input method and typed text; numbers and collation stay "C"
    // for the core (only LC_CTYPE is set).
    setlocale(LC_CTYPE, "");
    signal(SIGPIPE, SIG_IGN);
    app->display = XOpenDisplay(NULL);
    if (!app->display) {
        fprintf(stderr, "browser: cannot open the X display \"%s\" (run under X, or scripts/run-linux-xvfb.sh for Xvfb)\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "");
        return 1;
    }
    app->density = screen_density(app->display);
    if (width == 0) {
        width = (int32_t)(1100 * app->density);
        height = (int32_t)(800 * app->density);
    }
    app->frame = arena_create(4 << 20);
    if (!app->frame || text_start(app) != 0) {
        fprintf(stderr, "browser: no fonts (fontconfig found no sans-serif and monospace faces FreeType can open)\n");
        return 1;
    }
    if (pipe2(app->ui_pipe, O_NONBLOCK | O_CLOEXEC) != 0 || open_window(app, width, height) != 0) {
        fprintf(stderr, "browser: the window could not be made\n");
        return 1;
    }
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_quit_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    if (platform_start(app) != 0) {
        fprintf(stderr, "browser: the browser core did not start\n");
        return 1;
    }
    // Native crashes leave a crash file next to the session, as on Android (error_log.c).
    error_log_install_crash_handler(app->files_directory);
    send_viewport(app);
    if (app->console_file)
        post(app, browser_post_console_open(app->browser, 1));
    app->control_fd = -1;
    if (app->control_path) {
        // O_RDWR: the FIFO never reads end-of-file when a writer closes, so writers may come and go.
        app->control_fd = open(app->control_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (app->control_fd < 0)
            fprintf(stderr, "browser: --control %s cannot be opened\n", app->control_path);
    }
    XMapWindow(app->display, app->window);
    if (app->trace)
        fprintf(stderr, "window 0x%lx\n", (unsigned long)app->window);
    int connection = ConnectionNumber(app->display);
    while (!app->quit) {
        while (!app->quit && XPending(app->display) > 0) {
            XEvent event;
            XNextEvent(app->display, &event);
            if (XFilterEvent(&event, None))
                continue;
            on_event(app, &event);
        }
        char bytes[64];
        int look = 0;
        ssize_t count;
        while ((count = read(app->ui_pipe[0], bytes, sizeof bytes)) > 0) {
            for (ssize_t index = 0; index < count; index++) {
                if (bytes[index] == 'q')
                    app->quit = 1;
                else
                    look = 1;
            }
        }
        if (app->quit)
            break;
        if (look)
            on_show(app);
        if (app->dirty && app->image) {
            app->dirty = 0;
            paint(app);
            image_show(app);
        }
        // Painting's XSync may have queued events: handle them before sleeping.
        if (XQLength(app->display) > 0)
            continue;
        struct pollfd waiting[3] = {{connection, POLLIN, 0}, {app->ui_pipe[0], POLLIN, 0}, {app->control_fd, POLLIN, 0}};
        if (poll(waiting, app->control_fd >= 0 ? 3 : 2, -1) < 0 && errno != EINTR)
            break;
        if (app->control_fd >= 0 && (waiting[2].revents & POLLIN))
            read_control(app);
    }
    if (app->trace)
        fprintf(stderr, "quit\n");
    platform_stop(app);
    image_destroy(app);
    if (app->input_context)
        XDestroyIC(app->input_context);
    if (app->input_method)
        XCloseIM(app->input_method);
    XFreeGC(app->display, app->gc);
    XDestroyWindow(app->display, app->window);
    XCloseDisplay(app->display);
    text_release(app);
    arena_destroy(app->frame);
    free(app->chrome_list);
    free(app->clipboard);
    free(app->open_urls);
    if (app->trace)
        fprintf(stderr, "exit 0\n");
    return 0;
}
