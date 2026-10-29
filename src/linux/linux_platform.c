// The platform half of the Linux skin (#90): the core thread, platform.h's callbacks, paths and
// identity. Everything here except platform_wake/platform_tell_ui runs on the core thread (or
// before it starts), and platform_video_frame, which the core's media thread calls (#108); what
// the core shows is copied into App's shared fields under app->lock and the UI thread is told
// through its pipe. HTTP is linux_http.c, media linux_media.c.
#include "browser.h"
#include "download.h"
#include "error_log.h"
#include "linux_bindings.h"

#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "linux_skin.h"

// Which engine build wrote a bytecode cache entry (script_cache.h): scripts/build-linux.sh
// passes a hash of the sources, as the Android and Windows builds do.
#ifndef BROWSER_ENGINE_ID
#define BROWSER_ENGINE_ID "unversioned"
#endif
#ifndef BROWSER_LABEL
#define BROWSER_LABEL "dev"
#endif

// The prelude and its modules, embedded by scripts/build-linux.sh (out/linux/embedded_js.c):
// one binary, nothing beside it.
typedef struct EmbeddedFile {
    const char *name;
    const char *bytes;
    size_t length;
} EmbeddedFile;
extern const EmbeddedFile embedded_js[];
extern const size_t embedded_js_count;

static const EmbeddedFile *embedded(const char *name)
{
    for (size_t index = 0; index < embedded_js_count; index++) {
        if (strcmp(embedded_js[index].name, name) == 0)
            return &embedded_js[index];
    }
    return NULL;
}

// ---- clocks and wakeups -----------------------------------------------------------------------

int64_t platform_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int64_t platform_monotonic(void *context)
{
    (void)context;
    return platform_now_ms();
}

static int64_t platform_wall(void *context)
{
    (void)context;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void platform_wake(App *app)
{
    pthread_mutex_lock(&app->core_lock);
    app->wake_pending = 1;
    pthread_cond_signal(&app->core_wake);
    pthread_mutex_unlock(&app->core_lock);
}

static void platform_wake_callback(void *context)
{
    platform_wake(context);
}

// The pipe is non-blocking: a full pipe already holds a byte the UI thread has not read, which
// is all a wakeup needs.
void platform_tell_ui(App *app)
{
    char byte = 's';
    ssize_t written = write(app->ui_pipe[1], &byte, 1);
    (void)written;
}

static void platform_request_frame(void *context)
{
    App *app = context;
    app->frame_requested = 1;
}

// ---- what the core shows (core thread, under the lock) ------------------------------------------

static ShownTab *shown_tab(App *app, uint32_t tab, int create)
{
    for (uint32_t index = 0; index < app->tab_count; index++) {
        if (app->tabs[index].tab == tab)
            return &app->tabs[index];
    }
    if (!create || app->tab_count == SKIN_TABS)
        return NULL;
    ShownTab *shown = &app->tabs[app->tab_count++];
    memset(shown, 0, sizeof *shown);
    shown->tab = tab;
    shown->scroll_y = PLATFORM_KEEP_SCROLL;
    shown->scroll_x = PLATFORM_KEEP_SCROLL;
    return shown;
}

static void drop_images(ShownTab *shown)
{
    for (uint32_t index = 0; index < shown->image_count; index++)
        free(shown->images[index].pixels);
    free(shown->images);
    shown->images = NULL;
    shown->image_count = 0;
}

static void platform_present(void *context, const PlatformFrame *frame)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    ShownTab *shown = shown_tab(app, frame->tab, 1);
    if (shown) {
        if (frame->length > shown->capacity) {
            char *grown = realloc(shown->list, frame->length);
            if (grown) {
                shown->list = grown;
                shown->capacity = frame->length;
            }
        }
        if (frame->length <= shown->capacity) {
            memcpy(shown->list, frame->display_list, frame->length);
            shown->length = frame->length;
        }
        shown->layout_width = frame->layout_width;
        if (frame->scroll_y != PLATFORM_KEEP_SCROLL) {
            shown->scroll_y = frame->scroll_y;
            shown->scroll_x = frame->scroll_x;
            shown->scroll_pending = 1;
        }
    }
    pthread_rwlock_unlock(&app->lock);
    if (app->trace) {
        uint32_t items = 0;
        float height = 0;
        if (frame->length >= 16) {
            memcpy(&items, frame->display_list + 4, 4);
            memcpy(&height, frame->display_list + 12, 4);
        }
        fprintf(stderr, "present tab=%u bytes=%zu items=%u height=%.0f\n", frame->tab, frame->length, items, (double)height);
    }
    platform_tell_ui(app);
}

static void copy_text(char *destination, size_t capacity, const char *text)
{
    size_t length = text ? strlen(text) : 0;
    if (length >= capacity)
        length = capacity - 1;
    memcpy(destination, text ? text : "", length);
    destination[length] = 0;
}

static void platform_chrome(void *context, const PlatformChrome *chrome)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    ChromeShown *shown = &app->chrome;
    shown->tab_count = chrome->tab_count < SKIN_TABS ? chrome->tab_count : SKIN_TABS;
    for (uint32_t index = 0; index < shown->tab_count; index++) {
        shown->tab_ids[index] = chrome->tabs[index].id;
        copy_text(shown->tab_labels[index], sizeof shown->tab_labels[index], chrome->tabs[index].label);
    }
    shown->active = chrome->active;
    copy_text(shown->url, sizeof shown->url, chrome->url);
    copy_text(shown->title, sizeof shown->title, chrome->title);
    copy_text(shown->status, sizeof shown->status, chrome->status);
    shown->progress = chrome->progress;
    shown->loading = chrome->loading;
    shown->can_go_back = chrome->can_go_back;
    shown->can_go_forward = chrome->can_go_forward;
    // A closed tab's copies go with it.
    for (uint32_t index = 0; index < app->tab_count;) {
        int open = 0;
        for (uint32_t tab = 0; tab < shown->tab_count; tab++)
            open |= shown->tab_ids[tab] == app->tabs[index].tab;
        if (open) {
            index++;
            continue;
        }
        drop_images(&app->tabs[index]);
        free(app->tabs[index].list);
        app->tabs[index] = app->tabs[--app->tab_count];
    }
    pthread_rwlock_unlock(&app->lock);
    if (app->trace) {
        // One line a script can wait on: the tab labels joined by '|', then the active tab's URL
        // and title last, so a grep for "url=X" sees the whole state of that moment.
        char labels[1024];
        size_t used = 0;
        labels[0] = 0;
        for (uint32_t index = 0; index < chrome->tab_count && used + 2 < sizeof labels; index++) {
            int written = snprintf(labels + used, sizeof labels - used, "%s%s", index ? "|" : "", chrome->tabs[index].label);
            if (written < 0)
                break;
            used += (size_t)written;
            if (used >= sizeof labels)
                used = sizeof labels - 1;
        }
        fprintf(stderr, "chrome tabs=%u active=%u loading=%d progress=%.2f back=%d forward=%d labels=%s url=%s title=%s\n", chrome->tab_count,
                chrome->active, chrome->loading, (double)chrome->progress, chrome->can_go_back, chrome->can_go_forward, labels,
                chrome->url ? chrome->url : "", chrome->title ? chrome->title : "");
    }
    platform_tell_ui(app);
}

// #104: the page's rect and the panels' lists, copied for the UI thread.
static void platform_panels(void *context, const PlatformPanels *panels)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    app->shown_laid_out = panels->laid_out;
    app->shown_layout.page = (ChromeRect){panels->page_x, panels->page_y, panels->page_width, panels->page_height};
    app->shown_layout.tabs = (ChromeRect){panels->tabs.x, panels->tabs.y, panels->tabs.width, panels->tabs.height};
    app->shown_layout.toolbar = (ChromeRect){panels->toolbar.x, panels->toolbar.y, panels->toolbar.width, panels->toolbar.height};
    app->shown_layout.console = (ChromeRect){panels->console.x, panels->console.y, panels->console.width, panels->console.height};
    for (uint32_t index = 0; index < app->shown_panel_count; index++) {
        free(app->shown_panels[index].list);
        app->shown_panels[index].list = NULL;
    }
    app->shown_panel_count = 0;
    for (uint32_t index = 0; index < panels->count && index < SKIN_PANELS; index++) {
        const PlatformPanel *panel = &panels->panels[index];
        ShownPanel *shown = &app->shown_panels[app->shown_panel_count];
        shown->list = malloc(panel->length ? panel->length : 1);
        if (!shown->list)
            break;
        memcpy(shown->list, panel->display_list, panel->length);
        shown->length = panel->length;
        shown->id = panel->id;
        shown->x = panel->x;
        shown->y = panel->y;
        shown->width = panel->width;
        shown->height = panel->height;
        app->shown_panel_count++;
    }
    pthread_rwlock_unlock(&app->lock);
    if (app->trace)
        fprintf(stderr, "panels count=%u page=%.0f,%.0f,%.0fx%.0f\n", panels->count, (double)panels->page_x, (double)panels->page_y,
                (double)panels->page_width, (double)panels->page_height);
    platform_tell_ui(app);
}

static void platform_console(void *context, uint32_t tab, const char *text, size_t length)
{
    (void)tab;
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    char *copy = realloc(app->console, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
        app->console = copy;
        app->console_length = length;
    }
    pthread_rwlock_unlock(&app->lock);
    if (app->console_file) {
        // Rewritten whole each time (the core sends the whole text): a reader always sees one version.
        char temporary[1100];
        snprintf(temporary, sizeof temporary, "%s.tmp", app->console_file);
        FILE *file = fopen(temporary, "wb");
        if (file) {
            fwrite(text, 1, length, file);
            fclose(file);
            rename(temporary, app->console_file);
        }
    }
    platform_tell_ui(app);
}

static void platform_field(void *context, const PlatformField *field)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    ShownField *shown = &app->field;
    shown->serial++;
    shown->active = field != NULL;
    if (field) {
        char *copy = realloc(shown->value, field->value_length + 1);
        if (copy) {
            memcpy(copy, field->value, field->value_length);
            copy[field->value_length] = 0;
            shown->value = copy;
            shown->value_length = field->value_length;
        }
        shown->tab = field->tab;
        shown->hint = field->hint;
        shown->caret = field->caret;
        shown->maximum_length = field->maximum_length;
        memcpy(shown->box, field->box, sizeof shown->box);
    }
    pthread_rwlock_unlock(&app->lock);
    platform_tell_ui(app);
}

static void free_select(ChromeSelect *shown)
{
    for (uint32_t index = 0; index < shown->count; index++)
        free(shown->labels[index]);
    free(shown->labels);
    free(shown->disabled);
    shown->labels = NULL;
    shown->disabled = NULL;
    shown->count = 0;
}

static void platform_select(void *context, const PlatformSelect *select)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    ChromeSelect *shown = &app->select;
    free_select(shown);
    shown->labels = calloc(select->count ? select->count : 1, sizeof *shown->labels);
    shown->disabled = calloc(select->count ? select->count : 1, 1);
    shown->count = shown->labels && shown->disabled ? select->count : 0;
    for (uint32_t index = 0; index < shown->count; index++) {
        shown->labels[index] = strdup(select->labels[index] ? select->labels[index] : "");
        shown->disabled[index] = select->disabled ? select->disabled[index] : 0;
    }
    shown->select = select->select;
    shown->selected = select->selected;
    shown->active = 1;
    pthread_rwlock_unlock(&app->lock);
    platform_tell_ui(app);
}

// mkdir -p for paths the skin builds itself (XDG directories). 0 when the directory exists.
static int make_directories(const char *path)
{
    char partial[4096];
    size_t length = strlen(path);
    if (length == 0 || length >= sizeof partial)
        return -1;
    memcpy(partial, path, length + 1);
    for (size_t at = 1; at < length; at++) {
        if (partial[at] != '/')
            continue;
        partial[at] = 0;
        mkdir(partial, 0700);
        partial[at] = '/';
    }
    if (mkdir(partial, 0700) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

// Downloads (#134) go to the download directory under the core's name, or the first free
// "name (n).ext" (download_numbered_name): O_EXCL, so an existing file is never written over.
// The core has made the name safe already; a '/' is still turned into '_' here, so no name can
// leave the directory whatever the core sends. Returns the descriptor, -1 when none could be made.
static int create_download_file(App *app, const char *name, char *path, size_t capacity)
{
    if (make_directories(app->download_directory) != 0)
        return -1;
    char clean[256];
    copy_text(clean, sizeof clean, name && *name ? name : "download");
    for (char *character = clean; *character; character++) {
        if (*character == '/' || (unsigned char)*character < 32)
            *character = '_';
    }
    if (clean[0] == '.')
        clean[0] = '_';
    for (uint32_t number = 0; number < 1000; number++) {
        char candidate[300];
        download_numbered_name(clean, number, candidate, sizeof candidate);
        snprintf(path, capacity, "%s/%s", app->download_directory, candidate);
        int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (descriptor >= 0)
            return descriptor;
        if (errno != EEXIST)
            return -1;
    }
    return -1;
}

static int write_all(int descriptor, const uint8_t *bytes, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t count = write(descriptor, bytes + done, length - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        done += (size_t)count;
    }
    return 0;
}

// A whole download at once (the log export; the core sends page downloads through the calls below).
static void platform_download(void *context, uint32_t tab, const char *name, const char *type, const uint8_t *bytes, size_t length)
{
    (void)tab;
    (void)type;
    App *app = context;
    char path[4096 + 300];
    int descriptor = create_download_file(app, name, path, sizeof path);
    if (descriptor < 0)
        return;
    int failed = write_all(descriptor, bytes, length);
    close(descriptor);
    if (app->trace)
        fprintf(stderr, "download %s bytes=%zu%s\n", path, length, failed ? " (write failed)" : "");
}

typedef struct LinuxDownload {
    int descriptor;
    uint64_t written;
    char path[4096 + 300];
} LinuxDownload;

static uint64_t platform_download_open(void *context, uint32_t tab, const char *name, const char *type, char *path, size_t capacity)
{
    (void)tab;
    (void)type;
    App *app = context;
    LinuxDownload *download = calloc(1, sizeof *download);
    if (!download)
        return 0;
    download->descriptor = create_download_file(app, name, download->path, sizeof download->path);
    if (download->descriptor < 0) {
        free(download);
        return 0;
    }
    copy_text(path, capacity, download->path);
    if (app->trace)
        fprintf(stderr, "download open %s\n", download->path);
    return (uint64_t)(uintptr_t)download;
}

static int platform_download_write(void *context, uint64_t handle, const uint8_t *bytes, size_t length)
{
    (void)context;
    LinuxDownload *download = (LinuxDownload *)(uintptr_t)handle;
    if (write_all(download->descriptor, bytes, length) != 0)
        return -1;
    download->written += length;
    return 0;
}

static void platform_download_close(void *context, uint64_t handle, int failed)
{
    App *app = context;
    LinuxDownload *download = (LinuxDownload *)(uintptr_t)handle;
    close(download->descriptor);
    if (failed)
        unlink(download->path);
    if (app->trace)
        fprintf(stderr, "download %s %s bytes=%llu\n", failed ? "failed" : "done", download->path, (unsigned long long)download->written);
    free(download);
}

// The folder in the desktop's file manager (xdg-open), detached: the core thread does not wait.
static void platform_download_reveal(void *context, const char *path)
{
    App *app = context;
    char folder[4096 + 300];
    copy_text(folder, sizeof folder, path);
    char *slash = strrchr(folder, '/');
    if (slash && slash != folder)
        *slash = 0;
    if (app->trace)
        fprintf(stderr, "download reveal %s\n", folder);
    pid_t child = fork();
    if (child == 0) {
        // A grandchild runs xdg-open, so nobody has to reap it.
        if (fork() == 0) {
            execlp("xdg-open", "xdg-open", folder, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (child > 0)
        waitpid(child, NULL, 0);
}

// log.export is done here, where the core's report (the argument) already is: it goes to the
// download directory like a page's download. The others are the UI thread's.
static void platform_command(void *context, const char *name, const char *argument, size_t length)
{
    App *app = context;
    if (strcmp(name, LINUX_SKIN_LOG_EXPORT) == 0) {
        time_t now = time(NULL);
        struct tm local;
        localtime_r(&now, &local);
        char file_name[64];
        strftime(file_name, sizeof file_name, "error-log-%Y%m%d-%H%M%S.txt", &local);
        platform_download(context, 0, file_name, "text/plain", (const uint8_t *)argument, length);
        return;
    }
    size_t name_length = strlen(name);
    if (name_length >= sizeof ((SkinCommand *)0)->name)
        return;
    SkinCommand *command = malloc(sizeof *command + length + 1);
    if (!command)
        return;
    command->next = NULL;
    memcpy(command->name, name, name_length + 1);
    command->length = length;
    memcpy(command->argument, argument, length);
    command->argument[length] = 0;
    pthread_rwlock_wrlock(&app->lock);
    SkinCommand **link = &app->commands;
    while (*link)
        link = &(*link)->next;
    *link = command;
    pthread_rwlock_unlock(&app->lock);
    if (app->trace)
        fprintf(stderr, "command %s %.*s\n", name, (int)(length < 200 ? length : 200), argument);
    platform_tell_ui(app);
}

// rgba: image.c's pixels, copied. handle: pixels media_decode_image made (malloc'd RGBA
// premultiplied); the shown tab takes them over, as image_discard would have freed them.
static void platform_image_ready(void *context, uint32_t tab, uint32_t index, const uint8_t *rgba, uint32_t width, uint32_t height,
                                 uint64_t handle)
{
    App *app = context;
    if (width == 0 || height == 0 || (!rgba && !handle))
        return;
    uint8_t *pixels = (uint8_t *)(uintptr_t)handle;
    if (rgba) {
        size_t bytes = (size_t)width * height * 4;
        pixels = malloc(bytes);
        if (!pixels)
            return;
        memcpy(pixels, rgba, bytes);
    }
    pthread_rwlock_wrlock(&app->lock);
    ShownTab *shown = shown_tab(app, tab, 1);
    if (shown && index >= shown->image_count) {
        uint32_t count = index + 1;
        ShownImage *grown = realloc(shown->images, count * sizeof *grown);
        if (grown) {
            memset(grown + shown->image_count, 0, (count - shown->image_count) * sizeof *grown);
            shown->images = grown;
            shown->image_count = count;
        }
    }
    if (shown && index < shown->image_count) {
        free(shown->images[index].pixels);
        shown->images[index].pixels = pixels;
        shown->images[index].width = (int32_t)width;
        shown->images[index].height = (int32_t)height;
        pixels = NULL;
    }
    pthread_rwlock_unlock(&app->lock);
    free(pixels);
    platform_tell_ui(app);
}

static void platform_images_dropped(void *context, uint32_t tab, const uint32_t *indices, uint32_t count)
{
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    ShownTab *shown = shown_tab(app, tab, 0);
    if (shown && !indices) {
        drop_images(shown);
    } else if (shown) {
        for (uint32_t at = 0; at < count; at++) {
            if (indices[at] < shown->image_count) {
                free(shown->images[indices[at]].pixels);
                shown->images[indices[at]].pixels = NULL;
            }
        }
    }
    pthread_rwlock_unlock(&app->lock);
}

// The newest frame of a <video> surface: kept per surface (one buffer each, reused while the
// size holds) for the UI thread's raster video callback.
static void platform_video_frame(void *context, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                                 uint64_t handle)
{
    (void)handle;  // libavcodec's frames come as pixels; no surface handles on this skin
    App *app = context;
    pthread_rwlock_wrlock(&app->lock);
    uint32_t found = app->video_count;
    for (uint32_t index = 0; index < app->video_count; index++) {
        if (app->videos[index].surface == surface)
            found = index;
    }
    if (!bgra || width == 0 || height == 0) {
        if (found < app->video_count) {
            free(app->videos[found].pixels);
            app->videos[found] = app->videos[--app->video_count];
        }
        pthread_rwlock_unlock(&app->lock);
        platform_tell_ui(app);
        return;
    }
    if (found == app->video_count) {
        if (app->video_count == SKIN_VIDEOS) {
            // More live surfaces than slots: the oldest stops being drawn (its box goes black).
            free(app->videos[0].pixels);
            memmove(app->videos, app->videos + 1, (SKIN_VIDEOS - 1) * sizeof app->videos[0]);
            app->video_count--;
            found = app->video_count;
        }
        memset(&app->videos[found], 0, sizeof app->videos[found]);
        app->videos[found].surface = surface;
        app->video_count++;
    }
    ShownVideo *video = &app->videos[found];
    if (app->trace && (video->width != width || video->height != height))
        fprintf(stderr, "video surface=%u %ux%u\n", surface, width, height);
    size_t bytes = (size_t)width * height * 4;
    if (bytes > video->capacity) {
        uint8_t *grown = realloc(video->pixels, bytes);
        if (!grown) {
            pthread_rwlock_unlock(&app->lock);
            return;
        }
        video->pixels = grown;
        video->capacity = bytes;
    }
    for (uint32_t row = 0; row < height; row++)
        memcpy(video->pixels + (size_t)row * width * 4, bgra + (size_t)row * stride, (size_t)width * 4);
    video->width = width;
    video->height = height;
    pthread_rwlock_unlock(&app->lock);
    platform_tell_ui(app);
}

// Legacy multi-byte charsets through glibc's iconv (text_decode.h sends only these).
static int platform_decode_text(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length)
{
    (void)context;
    iconv_t converter = iconv_open("UTF-8", label);
    if (converter == (iconv_t)-1)
        return -1;
    size_t capacity = length * 4 + 16;
    char *output = malloc(capacity);
    if (!output) {
        iconv_close(converter);
        return -1;
    }
    char *in = (char *)bytes;
    size_t in_left = length;
    char *out = output;
    size_t out_left = capacity - 1;
    while (in_left > 0) {
        if (iconv(converter, &in, &in_left, &out, &out_left) == (size_t)-1) {
            if (errno == EILSEQ || errno == EINVAL) {
                // One undecodable byte becomes U+FFFD, as Java's decoder replaces it on Android.
                if (out_left < 3)
                    break;
                memcpy(out, "\xEF\xBF\xBD", 3);
                out += 3;
                out_left -= 3;
                in++;
                in_left--;
                continue;
            }
            break;
        }
    }
    iconv_close(converter);
    *out = 0;
    *utf8 = output;
    *utf8_length = (size_t)(out - output);
    return 0;
}

// ---- the core thread -------------------------------------------------------------------------------

static Platform platform_interface(App *app)
{
    Platform platform;
    memset(&platform, 0, sizeof platform);
    platform.context = app;
    platform.fetch_start = http_fetch_start;
    platform.fetch_cancel = http_fetch_cancel;
    platform.wake = platform_wake_callback;
    platform.request_frame = platform_request_frame;
    platform.monotonic_ms = platform_monotonic;
    platform.wall_ms = platform_wall;
    platform.present = platform_present;
    platform.panels = platform_panels;
    platform.chrome = platform_chrome;
    platform.console = platform_console;
    platform.field = platform_field;
    platform.select = platform_select;
    platform.download = platform_download;
    platform.download_open = platform_download_open;
    platform.download_write = platform_download_write;
    platform.download_close = platform_download_close;
    platform.download_reveal = platform_download_reveal;
    platform.command = platform_command;
    platform.image_ready = platform_image_ready;
    platform.images_dropped = platform_images_dropped;
    platform.decode_text = platform_decode_text;
    platform.measure_advances = text_measure_advances;
    platform.video_frame = platform_video_frame;
    media_install(app, &platform);
    return platform;
}

// Sleeps until a post or a wake, or wait_ms (-1: no deadline). Spurious returns are harmless:
// browser_run answers with the next deadline either way.
static void core_wait(App *app, int64_t wait_ms)
{
    pthread_mutex_lock(&app->core_lock);
    if (!app->wake_pending && !atomic_load(&app->quitting)) {
        if (wait_ms < 0) {
            pthread_cond_wait(&app->core_wake, &app->core_lock);
        } else if (wait_ms > 0) {
            struct timespec until;
            clock_gettime(CLOCK_MONOTONIC, &until);
            until.tv_sec += (time_t)(wait_ms / 1000);
            until.tv_nsec += (long)(wait_ms % 1000) * 1000000;
            if (until.tv_nsec >= 1000000000) {
                until.tv_sec++;
                until.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&app->core_wake, &app->core_lock, &until);
        }
    }
    app->wake_pending = 0;
    pthread_mutex_unlock(&app->core_lock);
}

static void *core_main(void *argument)
{
    App *app = argument;
    BrowserModule modules[BROWSER_PRELUDE_MODULE_COUNT];
    uint32_t module_count = 0;
    for (uint32_t index = 0; index < BROWSER_PRELUDE_MODULE_COUNT; index++) {
        const EmbeddedFile *file = embedded(browser_prelude_modules[index]);
        if (!file)
            continue;
        modules[module_count].name = file->name;
        modules[module_count].source = file->bytes;
        modules[module_count].length = file->length;
        module_count++;
    }
    const EmbeddedFile *prelude = embedded("prelude");
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = platform_interface(app);
    config.files_directory = app->files_directory;
    config.cache_directory = app->cache_directory;
    config.script_cache_bytes = 64ull * 1024 * 1024;
    config.engine_id = BROWSER_ENGINE_ID;
    config.font_metrics = &app->metrics;
    config.user_agent = app->user_agent;
    config.honest_user_agent = app->honest_user_agent;
    config.build_label = BROWSER_LABEL;
    config.build_platform = "Linux x86_64";
    config.accept_language = app->accept_language;
    config.environment_json = app->environment;
    config.environment_length = strlen(app->environment);
    config.prelude = prelude ? prelude->bytes : NULL;
    config.prelude_length = prelude ? prelude->length : 0;
    config.modules = modules;
    config.module_count = module_count;
    config.restore_session = 1;
    // URLs on the command line open as tabs of their own (after the restored ones), so no empty
    // tab is made for them to replace.
    config.open_tab = app->open_url_count == 0;
    config.viewport_width = app->width > 0 ? (float)app->width / app->density : 1024;
    config.viewport_height = app->height > 0 ? (float)app->height / app->density : 768;
    config.device_pixel_ratio = app->density;
    Browser *browser = browser_create(&config);
    pthread_mutex_lock(&app->core_lock);
    app->browser = browser;
    app->core_ready = 1;
    pthread_cond_broadcast(&app->core_wake);
    pthread_mutex_unlock(&app->core_lock);
    if (!browser)
        return NULL;
    for (int index = 0; index < app->open_url_count; index++)
        browser_post_command(browser, LINUX_COMMAND_OPEN, app->open_urls[index], strlen(app->open_urls[index]));
    int64_t deadline = 0;
    while (!atomic_load(&app->quitting)) {
        int64_t now = platform_now_ms();
        int64_t wait = deadline;
        if (app->frame_requested) {
            // Frames at most every 16 ms: requestAnimationFrame, layout after DOM changes.
            int64_t frame_in = app->last_frame_ms + 16 - now;
            if (frame_in < 0)
                frame_in = 0;
            if (wait < 0 || frame_in < wait)
                wait = frame_in;
        }
        core_wait(app, wait);
        if (atomic_load(&app->quitting))
            break;
        now = platform_now_ms();
        if (app->frame_requested && now >= app->last_frame_ms + 16) {
            app->frame_requested = 0;
            app->last_frame_ms = now;
            browser_post_frame(browser, (double)now);
        }
        deadline = browser_run(browser);
    }
    // Exchange threads post into the core: stop them and let them finish before it goes.
    http_stop(app);
    browser_destroy(browser);
    media_stop(app);
    return NULL;
}

// $XDG_*_HOME/browser, or the spec's defaults under $HOME.
static int xdg_directory(char *output, size_t capacity, const char *variable, const char *fallback, const char *leaf)
{
    const char *base = getenv(variable);
    const char *home = getenv("HOME");
    int written;
    if (base && base[0] == '/')
        written = snprintf(output, capacity, "%s/%s", base, leaf);
    else if (home && home[0])
        written = snprintf(output, capacity, "%s/%s/%s", home, fallback, leaf);
    else
        return -1;
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

// XDG_DOWNLOAD_DIR from user-dirs.dirs ("$HOME/Downloads" style), else ~/Downloads.
static void download_directory(App *app)
{
    const char *home = getenv("HOME");
    snprintf(app->download_directory, sizeof app->download_directory, "%s/Downloads", home ? home : "/tmp");
    char path[4096];
    if (xdg_directory(path, sizeof path, "XDG_CONFIG_HOME", ".config", "user-dirs.dirs") != 0)
        return;
    FILE *file = fopen(path, "re");
    if (!file)
        return;
    char line[4096];
    while (fgets(line, sizeof line, file)) {
        if (strncmp(line, "XDG_DOWNLOAD_DIR=\"", 18) != 0)
            continue;
        char *value = line + 18;
        char *end = strchr(value, '"');
        if (!end)
            break;
        *end = 0;
        if (strncmp(value, "$HOME", 5) == 0 && home)
            snprintf(app->download_directory, sizeof app->download_directory, "%s%s", home, value + 5);
        else if (value[0] == '/')
            snprintf(app->download_directory, sizeof app->download_directory, "%s", value);
        break;
    }
    fclose(file);
}

// Accept-Language and navigator.languages from the locale (LANGUAGE's first entry, else LC_ALL,
// LC_MESSAGES, LANG): "tr_TR.UTF-8" -> "tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7". C/POSIX: en-US.
static void languages(App *app, char *json, size_t json_capacity)
{
    const char *names[] = {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"};
    char locale[64] = "";
    for (size_t index = 0; index < sizeof names / sizeof names[0] && !locale[0]; index++) {
        const char *value = getenv(names[index]);
        if (value && value[0])
            snprintf(locale, sizeof locale, "%.*s", (int)strcspn(value, ":.@"), value);
    }
    char language[16] = "";
    char region[16] = "";
    size_t language_length = strcspn(locale, "_-");
    int plain = language_length >= 2 && language_length <= 3;
    for (size_t index = 0; plain && index < language_length; index++)
        plain = locale[index] >= 'a' && locale[index] <= 'z';
    if (plain) {
        memcpy(language, locale, language_length);
        language[language_length] = 0;
        const char *rest = locale + language_length;
        if (*rest && strlen(rest + 1) == 2)
            snprintf(region, sizeof region, "%s", rest + 1);
    }
    if (!language[0] || strcmp(language, "en") == 0) {
        snprintf(app->accept_language, sizeof app->accept_language, "en-US,en;q=0.9");
        snprintf(json, json_capacity, "[\"en-US\",\"en\"]");
        if (strcmp(language, "en") == 0 && region[0] && strcmp(region, "US") != 0) {
            snprintf(app->accept_language, sizeof app->accept_language, "en-%s,en;q=0.9,en-US;q=0.8", region);
            snprintf(json, json_capacity, "[\"en-%s\",\"en\",\"en-US\"]", region);
        }
        return;
    }
    if (region[0]) {
        snprintf(app->accept_language, sizeof app->accept_language, "%s-%s,%s;q=0.9,en-US;q=0.8,en;q=0.7", language, region, language);
        snprintf(json, json_capacity, "[\"%s-%s\",\"%s\",\"en-US\",\"en\"]", language, region, language);
    } else {
        snprintf(app->accept_language, sizeof app->accept_language, "%s,en-US;q=0.9,en;q=0.8", language);
        snprintf(json, json_capacity, "[\"%s\",\"en-US\",\"en\"]", language);
    }
}

int platform_start(App *app)
{
    pthread_rwlock_init(&app->lock, NULL);
    pthread_mutex_init(&app->core_lock, NULL);
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    pthread_cond_init(&app->core_wake, &attributes);
    pthread_condattr_destroy(&attributes);
    if (xdg_directory(app->files_directory, sizeof app->files_directory, "XDG_DATA_HOME", ".local/share", "browser") != 0 ||
        xdg_directory(app->cache_directory, sizeof app->cache_directory, "XDG_CACHE_HOME", ".cache", "browser") != 0)
        return -1;
    if (make_directories(app->files_directory) != 0 || make_directories(app->cache_directory) != 0)
        return -1;
    download_directory(app);
    // Chrome's desktop UA on Linux (Browser.java's CHROME_MAJOR: sites gate features on it), for
    // sites the config says to tell it to (ua = chrome); the rest hear ours (#86).
    snprintf(app->user_agent, sizeof app->user_agent,
             "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Safari/537.36");
    snprintf(app->honest_user_agent, sizeof app->honest_user_agent, "Mozilla/5.0 (X11; Linux x86_64) Browser/%s", BROWSER_LABEL);
    char language_json[160];
    languages(app, language_json, sizeof language_json);
    long processors = sysconf(_SC_NPROCESSORS_ONLN);
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    unsigned gigabytes = pages > 0 && page_size > 0 ? (unsigned)(((uint64_t)pages * (uint64_t)page_size) >> 30) : 1;
    snprintf(app->environment, sizeof app->environment,
             "{\"userAgent\":\"%s\",\"languages\":%s,\"platform\":\"Linux x86_64\",\"vendor\":\"Google Inc.\","
             "\"hardwareConcurrency\":%ld,\"deviceMemory\":%u,\"maxTouchPoints\":0,\"screenWidth\":%d,\"screenHeight\":%d,"
             "\"devicePixelRatio\":%.3f}",
             app->user_agent, language_json, processors > 0 ? processors : 1, gigabytes >= 8 ? 8 : gigabytes >= 4 ? 4 : gigabytes >= 2 ? 2 : 1,
             (int)((float)app->screen_width / app->density), (int)((float)app->screen_height / app->density), (double)app->density);
    if (http_start(app) != 0)
        return -1;
    media_start(app);
    // The core runs QuickJS and the parsers: Android gives its core thread 16 MB of stack too.
    pthread_attr_t thread_attributes;
    pthread_attr_init(&thread_attributes);
    pthread_attr_setstacksize(&thread_attributes, 16u << 20);
    int started = pthread_create(&app->core_thread, &thread_attributes, core_main, app);
    pthread_attr_destroy(&thread_attributes);
    if (started != 0)
        return -1;
    app->core_thread_started = 1;
    pthread_mutex_lock(&app->core_lock);
    while (!app->core_ready)
        pthread_cond_wait(&app->core_wake, &app->core_lock);
    pthread_mutex_unlock(&app->core_lock);
    if (app->trace)
        fprintf(stderr, "ready files=%s cache=%s core=%s\n", app->files_directory, app->cache_directory, app->browser ? "up" : "failed");
    return app->browser ? 0 : -1;
}

void platform_stop(App *app)
{
    if (!app->core_thread_started)
        return;
    if (app->browser && browser_post_pause(app->browser))
        platform_wake(app);
    atomic_store(&app->quitting, 1);
    platform_wake(app);
    // browser_destroy writes the session and cookies: give it time, not forever. A core that
    // does not stop in 10 s is left to the process exit (the session was written by the pause).
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 10;
    if (pthread_timedjoin_np(app->core_thread, NULL, &until) != 0) {
        // Still running (a script that never yields): it may still write the shared copies, so
        // they are left to the process exit rather than freed under it.
        if (app->trace)
            fprintf(stderr, "stop: the core thread did not end within 10 s\n");
        return;
    }
    app->core_thread_started = 0;
    // The copies the core showed (the core is gone: no lock needed).
    for (uint32_t index = 0; index < app->tab_count; index++) {
        drop_images(&app->tabs[index]);
        free(app->tabs[index].list);
    }
    app->tab_count = 0;
    for (uint32_t index = 0; index < app->video_count; index++)
        free(app->videos[index].pixels);
    app->video_count = 0;
    for (uint32_t index = 0; index < app->shown_panel_count; index++)
        free(app->shown_panels[index].list);
    app->shown_panel_count = 0;
    free(app->console);
    app->console = NULL;
    free(app->field.value);
    app->field.value = NULL;
    free_select(&app->select);
    while (app->commands) {
        SkinCommand *next = app->commands->next;
        free(app->commands);
        app->commands = next;
    }
}
