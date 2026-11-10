// The platform half of the Win32 skin (#68): the core thread, platform.h's callbacks, and HTTP
// over WinHTTP. Everything here except the fetch threads runs on the core thread; what the core
// shows is copied into App's shared fields under app->lock and the window is told to repaint.
#include "win32_skin.h"
#include "win32_bindings.h"
#include "download.h"
#include "content_encoding.h"
#include "websocket.h"

#include <shellapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Which engine build wrote a bytecode cache entry (script_cache.h): scripts/build-windows.sh
// passes a hash of the sources, as scripts/build.sh does for Android.
#ifndef BROWSER_ENGINE_ID
#define BROWSER_ENGINE_ID "unversioned"
#endif
#ifndef BROWSER_LABEL
#define BROWSER_LABEL "dev"
#endif

// The prelude and its modules, embedded by scripts/build-windows.sh (out/windows/embedded_js.c):
// one exe, nothing beside it.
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

// ---- clocks ----------------------------------------------------------------------------------

int64_t platform_now_ms(void)
{
    static LARGE_INTEGER frequency;
    if (frequency.QuadPart == 0)
        QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (int64_t)(counter.QuadPart * 1000 / frequency.QuadPart);
}

static int64_t platform_monotonic(void *context)
{
    (void)context;
    return platform_now_ms();
}

static int64_t platform_wall(void *context)
{
    (void)context;
    FILETIME time;
    GetSystemTimePreciseAsFileTime(&time);
    uint64_t ticks = ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
    // 100 ns ticks since 1601 -> ms since 1970.
    return (int64_t)(ticks / 10000) - 11644473600000LL;
}

void platform_wake(App *app)
{
    SetEvent(app->wake);
}

static void platform_wake_callback(void *context)
{
    platform_wake(context);
}

static void platform_request_frame(void *context)
{
    App *app = context;
    app->frame_requested = 1;
}

static void tell_window(App *app)
{
    if (app->window)
        PostMessageW(app->window, MESSAGE_SHOW, 0, 0);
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
    AcquireSRWLockExclusive(&app->lock);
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
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

static void copy_text(char *destination, size_t capacity, const char *text)
{
    size_t length = text ? strlen(text) : 0;
    if (length >= capacity)
        length = capacity - 1;
    memcpy(destination, text ? text : "", length);
    destination[length] = 0;
}

// #104: the page's rect and the panels' lists, copied for the UI thread.
static void platform_panels(void *context, const PlatformPanels *panels)
{
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
    app->shown_laid_out = panels->laid_out;
    chrome_layout_from_panels(&app->shown_layout, panels);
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
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

static void platform_chrome(void *context, const PlatformChrome *chrome)
{
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
    ChromeShown *shown = &app->chrome;
    shown->tab_count = chrome->tab_count < SKIN_TABS ? chrome->tab_count : SKIN_TABS;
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
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

static void platform_console(void *context, uint32_t tab, const char *text, size_t length)
{
    (void)tab;
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
    char *copy = realloc(app->console, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
        app->console = copy;
        app->console_length = length;
    }
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

static void platform_field(void *context, const PlatformField *field)
{
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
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
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

static void platform_select(void *context, const PlatformSelect *select)
{
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
    ChromeSelect *shown = &app->select;
    for (uint32_t index = 0; index < shown->count; index++)
        free(shown->labels[index]);
    free(shown->labels);
    free(shown->disabled);
    shown->labels = calloc(select->count ? select->count : 1, sizeof *shown->labels);
    shown->disabled = calloc(select->count ? select->count : 1, 1);
    shown->count = shown->labels && shown->disabled ? select->count : 0;
    for (uint32_t index = 0; index < shown->count; index++) {
        size_t length = strlen(select->labels[index]);
        shown->labels[index] = malloc(length + 1);
        if (shown->labels[index])
            memcpy(shown->labels[index], select->labels[index], length + 1);
        shown->disabled[index] = select->disabled ? select->disabled[index] : 0;
    }
    shown->select = select->select;
    shown->selected = select->selected;
    shown->active = 1;
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

// Downloads (#134) go to the user's Downloads folder under the core's name, or the first free
// "name (n).ext" (download_numbered_name): CREATE_NEW, so an existing file is never written over.
// Separators and reserved characters are replaced here again, whatever the core sends. Returns
// the file, INVALID_HANDLE_VALUE when none could be made; path gets its full name.
static HANDLE create_download_file(const char *name, wchar_t *path, size_t path_capacity)
{
    wchar_t folder[MAX_PATH];
    DWORD folder_length = GetEnvironmentVariableW(L"USERPROFILE", folder, MAX_PATH);
    if (folder_length == 0 || folder_length >= MAX_PATH - 16)
        return INVALID_HANDLE_VALUE;
    wcscat(folder, L"\\Downloads");
    CreateDirectoryW(folder, NULL);
    const char *base = name && *name ? name : "download";
    for (uint32_t number = 0; number < 1000; number++) {
        char candidate[300];
        download_numbered_name(base, number, candidate, sizeof candidate);
        wchar_t *wide_name = utf8_to_wide(candidate, strlen(candidate));
        if (!wide_name)
            return INVALID_HANDLE_VALUE;
        for (wchar_t *character = wide_name; *character; character++) {
            if (wcschr(L"\\/:*?\"<>|", *character) || *character < 32)
                *character = L'_';
        }
        _snwprintf(path, path_capacity, L"%ls\\%ls", folder, wide_name);
        path[path_capacity - 1] = 0;
        free(wide_name);
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE)
            return file;
        if (GetLastError() != ERROR_FILE_EXISTS)
            return INVALID_HANDLE_VALUE;
    }
    return INVALID_HANDLE_VALUE;
}

static int write_all(HANDLE file, const uint8_t *bytes, size_t length)
{
    while (length > 0) {
        DWORD chunk = length > (1u << 30) ? (1u << 30) : (DWORD)length;
        DWORD written = 0;
        if (!WriteFile(file, bytes, chunk, &written, NULL) || written == 0)
            return -1;
        bytes += written;
        length -= written;
    }
    return 0;
}

// A whole download at once (the log export; the core sends page downloads through the calls below).
static void platform_download(void *context, uint32_t tab, const char *name, const char *type, const uint8_t *bytes, size_t length)
{
    (void)tab;
    (void)type;
    (void)context;
    wchar_t path[MAX_PATH * 2];
    HANDLE file = create_download_file(name, path, MAX_PATH * 2);
    if (file == INVALID_HANDLE_VALUE)
        return;
    write_all(file, bytes, length);
    CloseHandle(file);
}

typedef struct Win32Download {
    HANDLE file;
    wchar_t path[MAX_PATH * 2];
} Win32Download;

static uint64_t platform_download_open(void *context, uint32_t tab, const char *name, const char *type, char *path, size_t capacity)
{
    (void)context;
    (void)tab;
    (void)type;
    Win32Download *download = calloc(1, sizeof *download);
    if (!download)
        return 0;
    download->file = create_download_file(name, download->path, MAX_PATH * 2);
    if (download->file == INVALID_HANDLE_VALUE) {
        free(download);
        return 0;
    }
    if (capacity > 0 && WideCharToMultiByte(CP_UTF8, 0, download->path, -1, path, (int)capacity, NULL, NULL) == 0)
        path[0] = 0;
    return (uint64_t)(uintptr_t)download;
}

static int platform_download_write(void *context, uint64_t handle, const uint8_t *bytes, size_t length)
{
    (void)context;
    Win32Download *download = (Win32Download *)(uintptr_t)handle;
    return write_all(download->file, bytes, length);
}

static void platform_download_close(void *context, uint64_t handle, int failed)
{
    (void)context;
    Win32Download *download = (Win32Download *)(uintptr_t)handle;
    CloseHandle(download->file);
    if (failed)
        DeleteFileW(download->path);
    free(download);
}

// Explorer with the file selected (explorer.exe /select,"path").
static void platform_download_reveal(void *context, const char *path)
{
    (void)context;
    wchar_t *wide = utf8_to_wide(path, strlen(path));
    if (!wide)
        return;
    size_t length = wcslen(wide) + 16;
    wchar_t *arguments = malloc(length * sizeof *arguments);
    if (arguments) {
        _snwprintf(arguments, length, L"/select,\"%ls\"", wide);
        arguments[length - 1] = 0;
        ShellExecuteW(NULL, L"open", L"explorer.exe", arguments, NULL, SW_SHOWNORMAL);
        free(arguments);
    }
    free(wide);
}

// The core thread. log.export is done here, where the core's report (the argument) already
// is: it goes to Downloads like a page's download. The others are the UI thread's.
static void platform_command(void *context, const char *name, const char *argument, size_t length)
{
    App *app = context;
    if (strcmp(name, WIN32_SKIN_LOG_EXPORT) == 0) {
        SYSTEMTIME now;
        GetLocalTime(&now);
        char file_name[64];
        snprintf(file_name, sizeof file_name, "error-log-%04u%02u%02u-%02u%02u%02u.txt", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                 now.wSecond);
        platform_download(context, 0, file_name, "text/plain", (const uint8_t *)argument, length);
        return;
    }
    size_t name_length = strlen(name);
    if (name_length >= sizeof ((SkinCommand *)0)->name || !app->window)
        return;
    SkinCommand *command = malloc(sizeof *command + length + 1);
    if (!command)
        return;
    memcpy(command->name, name, name_length + 1);
    command->length = length;
    memcpy(command->argument, argument, length);
    command->argument[length] = 0;
    if (!PostMessageW(app->window, MESSAGE_COMMAND, 0, (LPARAM)command))
        free(command);
}

static void platform_image_ready(void *context, uint32_t tab, uint32_t index, const uint8_t *rgba, uint32_t width, uint32_t height,
                                 uint64_t handle)
{
    (void)handle;  // no platform decoder on this skin, so every image arrives as pixels
    App *app = context;
    if (!rgba || width == 0 || height == 0)
        return;
    size_t bytes = (size_t)width * height * 4;
    uint8_t *pixels = malloc(bytes);
    if (!pixels)
        return;
    memcpy(pixels, rgba, bytes);
    AcquireSRWLockExclusive(&app->lock);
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
    ReleaseSRWLockExclusive(&app->lock);
    free(pixels);
    tell_window(app);
}

static void platform_images_dropped(void *context, uint32_t tab, const uint32_t *indices, uint32_t count)
{
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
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
    ReleaseSRWLockExclusive(&app->lock);
}

// Legacy multi-byte charsets through Windows' own code pages (text_decode.h sends only these).
static int platform_decode_text(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length)
{
    (void)context;
    static const struct {
        const char *label;
        UINT code_page;
    } pages[] = {
        {"shift_jis", 932}, {"sjis", 932}, {"ms_kanji", 932}, {"windows-31j", 932}, {"x-sjis", 932}, {"csshiftjis", 932},
        {"euc-jp", 20932}, {"x-euc-jp", 20932}, {"cseucpkdfmtjapanese", 20932}, {"iso-2022-jp", 50220}, {"csiso2022jp", 50220},
        {"gbk", 936}, {"gb2312", 936}, {"x-gbk", 936}, {"chinese", 936}, {"csgb2312", 936}, {"iso-ir-58", 936}, {"gb_2312-80", 936},
        {"gb18030", 54936}, {"big5", 950}, {"big5-hkscs", 950}, {"cn-big5", 950}, {"csbig5", 950}, {"x-x-big5", 950},
        {"euc-kr", 949}, {"ks_c_5601-1987", 949}, {"windows-949", 949}, {"cseuckr", 949}, {"korean", 949}, {"ksc5601", 949},
    };
    UINT code_page = 0;
    for (size_t index = 0; index < sizeof pages / sizeof pages[0]; index++) {
        if (_stricmp(label, pages[index].label) == 0)
            code_page = pages[index].code_page;
    }
    if (code_page == 0 || length > 0x7FFFFFFF)
        return -1;
    int units = MultiByteToWideChar(code_page, 0, (const char *)bytes, (int)length, NULL, 0);
    if (units <= 0 && length > 0)
        return -1;
    wchar_t *wide = malloc(((size_t)units + 1) * sizeof *wide);
    if (!wide)
        return -1;
    MultiByteToWideChar(code_page, 0, (const char *)bytes, (int)length, wide, units);
    *utf8 = wide_to_utf8(wide, (size_t)units, utf8_length);
    free(wide);
    return *utf8 ? 0 : -1;
}

// ---- HTTP over WinHTTP ------------------------------------------------------------------------------

static void forget_job(App *app, FetchJob *job)
{
    EnterCriticalSection(&app->jobs_lock);
    for (FetchJob **link = &app->jobs; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    LeaveCriticalSection(&app->jobs_lock);
}

static void close_request(FetchJob *job)
{
    HINTERNET request = InterlockedExchangePointer((void *volatile *)&job->request, NULL);
    if (request)
        WinHttpCloseHandle(request);
}

// The error text the core shows (and pages see as fetch's message), in the words Java's
// exceptions use on Android, so error pages read the same on both skins.
static const char *fetch_error(DWORD code, char *buffer, size_t capacity)
{
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT:
        return "SocketTimeoutException: Read timed out";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return "UnknownHostException: Unable to resolve host";
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return "ConnectException: Failed to connect";
    case ERROR_WINHTTP_SECURE_FAILURE:
        return "SSLHandshakeException: The certificate or the TLS handshake failed";
    case ERROR_WINHTTP_OPERATION_CANCELLED:
        return "IOException: Canceled";
    default:
        snprintf(buffer, capacity, "IOException: WinHTTP error %lu", (unsigned long)code);
        return buffer;
    }
}

// The answer's header lines as the core wants them: "Name: value\n", no status line. WinHTTP
// hands them widened; each header byte came through as one unit below 256.
static char *answer_headers(HINTERNET request, size_t *length)
{
    *length = 0;
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0)
        return NULL;
    wchar_t *wide = malloc(size + sizeof(wchar_t));
    char *lines = malloc(size / sizeof(wchar_t) + 1);
    if (!wide || !lines || !WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, wide, &size,
                                               WINHTTP_NO_HEADER_INDEX)) {
        free(wide);
        free(lines);
        return NULL;
    }
    size_t units = size / sizeof(wchar_t);
    size_t at = 0;
    // Past the status line.
    while (at < units && wide[at] != L'\n')
        at++;
    at++;
    size_t written = 0;
    for (; at < units; at++) {
        wchar_t unit = wide[at];
        if (unit == L'\r' || unit == 0)
            continue;
        lines[written++] = unit < 256 ? (char)unit : '?';
    }
    // A blank line ends the block: drop trailing newlines.
    while (written > 0 && lines[written - 1] == '\n')
        written--;
    if (written > 0)
        lines[written++] = '\n';
    lines[written] = 0;
    free(wide);
    *length = written;
    return lines;
}

static DWORD WINAPI fetch_main(void *argument)
{
    FetchJob *job = argument;
    App *app = job->app;
    Browser *browser = app->browser;
    char error_buffer[96];
    const char *error = NULL;
    uint8_t *body = NULL;
    size_t body_length = 0;
    char *headers = NULL;
    size_t headers_length = 0;
    DWORD status = 0;
    int head_posted = 0;
    int inflate_ourselves = 0;
    HINTERNET connection = NULL;

    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof parts);
    parts.dwStructSize = sizeof parts;
    wchar_t host[256];
    wchar_t path[8192];
    wchar_t extra[8192];
    parts.lpszHostName = host;
    parts.dwHostNameLength = sizeof host / sizeof host[0];
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = sizeof path / sizeof path[0];
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = sizeof extra / sizeof extra[0];
    if (!WinHttpCrackUrl(job->url, 0, 0, &parts)) {
        error = "MalformedURLException: the URL does not parse";
        goto done;
    }
    // The path and query go out as they are; a fragment never does.
    wchar_t *fragment = wcschr(extra, L'#');
    if (fragment)
        *fragment = 0;
    size_t path_length = wcslen(path);
    size_t extra_length = wcslen(extra);
    if (path_length + extra_length + 2 > sizeof path / sizeof path[0]) {
        error = "MalformedURLException: the URL is too long";
        goto done;
    }
    memcpy(path + path_length, extra, (extra_length + 1) * sizeof(wchar_t));
    if (path[0] == 0)
        wcscpy(path, L"/");
    connection = WinHttpConnect(app->session, host, parts.nPort, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, job->method, path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                         parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                    : NULL;
    if (!request) {
        error = fetch_error(GetLastError(), error_buffer, sizeof error_buffer);
        goto done;
    }
    job->request = request;
    if (job->cancelled) {
        close_request(job);
        error = "IOException: Canceled";
        goto done;
    }
    // Redirects and cookies are the core's policy (platform.h): WinHTTP does neither.
    DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof features);
    // Transparent gzip/deflate, as HttpURLConnection does on Android (Windows 8.1 and later).
    // Older ones, and wine (10.0 answers ERROR_WINHTTP_INVALID_OPTION), refuse the option. That
    // is not harmless: the server does not only compress when asked (s-cdn.anthropic.com sends
    // gzip to a request with no Accept-Encoding), so a refused option means gzip bytes under a
    // Content-Encoding line, which claude.ai/login then ran as script (#187). Buffered answers
    // are inflated below; a streamed one (EventSource, fetch body) still arrives as sent.
    DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
    inflate_ourselves = !WinHttpSetOption(request, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof decompression);
    int timeout = (int)job->timeout_ms;
    WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout);
    if (!WinHttpSendRequest(request, job->headers, (DWORD)-1L, job->body ? job->body : WINHTTP_NO_REQUEST_DATA, (DWORD)job->body_length,
                            (DWORD)job->body_length, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        error = job->cancelled ? "IOException: Canceled" : fetch_error(GetLastError(), error_buffer, sizeof error_buffer);
        goto done;
    }
    DWORD status_size = sizeof status;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    headers = answer_headers(request, &headers_length);
    if (job->stream) {
        if (browser_post_fetch_head(browser, job->id, (int)status, headers ? headers : "", headers_length))
            platform_wake(app);
        head_posted = 1;
    }
    size_t capacity = 0;
    uint8_t piece[16384];
    for (;;) {
        if (job->cancelled) {
            error = "IOException: Canceled";
            break;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            error = job->cancelled ? "IOException: Canceled" : fetch_error(GetLastError(), error_buffer, sizeof error_buffer);
            break;
        }
        if (available == 0)
            break;
        if (available > sizeof piece)
            available = sizeof piece;
        DWORD read = 0;
        if (!WinHttpReadData(request, piece, available, &read)) {
            error = job->cancelled ? "IOException: Canceled" : fetch_error(GetLastError(), error_buffer, sizeof error_buffer);
            break;
        }
        if (read == 0)
            break;
        if (job->stream) {
            if (browser_post_fetch_body(browser, job->id, piece, read))
                platform_wake(app);
            continue;
        }
        size_t keep = read;
        if (body_length + keep > job->maximum_body_bytes)
            keep = job->maximum_body_bytes - body_length;
        if (body_length + keep > capacity) {
            size_t grown_capacity = capacity ? capacity * 2 : 65536;
            while (grown_capacity < body_length + keep)
                grown_capacity *= 2;
            uint8_t *grown = realloc(body, grown_capacity);
            if (!grown) {
                error = "IOException: out of memory";
                break;
            }
            body = grown;
            capacity = grown_capacity;
        }
        memcpy(body + body_length, piece, keep);
        body_length += keep;
        // A longer answer is cut, as platform.h allows (its connection is not reused).
        if (body_length >= job->maximum_body_bytes)
            break;
    }
done:
    close_request(job);
    if (connection)
        WinHttpCloseHandle(connection);
    if (inflate_ourselves && !error && !job->stream && headers && body)
        content_encoding_undo(headers, &headers_length, &body, &body_length);
    // Every request ends with exactly one complete or end, cancelled ones too: the core keeps
    // a cancelled request's slot until its platform says it is over.
    int empty;
    if (job->stream && head_posted)
        empty = browser_post_fetch_end(browser, job->id, error);
    else if (job->stream)
        empty = browser_post_fetch_end(browser, job->id, error ? error : "IOException: no answer");
    else
        empty = browser_post_fetch_complete(browser, job->id, error ? 0 : (int)status, error ? NULL : headers, error ? 0 : headers_length,
                                            error ? NULL : body, error ? 0 : body_length, error);
    if (empty)
        platform_wake(app);
    forget_job(app, job);
    free(headers);
    free(body);
    free(job->method);
    free(job->url);
    free(job->headers);
    free(job->body);
    free(job);
    return 0;
}

// "Name: value\n" lines -> "Name: value\r\n", widened.
static wchar_t *request_headers(const char *lines, size_t length)
{
    size_t newlines = 0;
    for (size_t index = 0; index < length; index++)
        newlines += lines[index] == '\n';
    char *crlf = malloc(length + newlines + 1);
    if (!crlf)
        return NULL;
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {
        if (lines[index] == '\n')
            crlf[written++] = '\r';
        crlf[written++] = lines[index];
    }
    crlf[written] = 0;
    wchar_t *wide = utf8_to_wide(crlf, written);
    free(crlf);
    return wide;
}

static void platform_fetch_start(void *context, const PlatformRequest *request)
{
    App *app = context;
    FetchJob *job = calloc(1, sizeof *job);
    if (job) {
        job->app = app;
        job->id = request->id;
        job->method = utf8_to_wide(request->method, strlen(request->method));
        job->url = utf8_to_wide(request->url, strlen(request->url));
        job->headers = request_headers(request->headers, request->headers_length);
        job->maximum_body_bytes = request->maximum_body_bytes;
        job->timeout_ms = request->timeout_ms;
        job->stream = request->stream;
        if (request->body) {
            job->body = malloc(request->body_length ? request->body_length : 1);
            if (job->body)
                memcpy(job->body, request->body, request->body_length);
            job->body_length = request->body_length;
        }
    }
    if (!job || !job->method || !job->url || !job->headers || (request->body && !job->body)) {
        if (job) {
            free(job->method);
            free(job->url);
            free(job->headers);
            free(job->body);
            free(job);
        }
        if (request->stream)
            browser_post_fetch_end(app->browser, request->id, "IOException: out of memory");
        else
            browser_post_fetch_complete(app->browser, request->id, 0, NULL, 0, NULL, 0, "IOException: out of memory");
        return;
    }
    EnterCriticalSection(&app->jobs_lock);
    job->next = app->jobs;
    app->jobs = job;
    LeaveCriticalSection(&app->jobs_lock);
    // A small stack: the thread only moves bytes.
    HANDLE thread = CreateThread(NULL, 256 * 1024, fetch_main, job, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (thread) {
        CloseHandle(thread);
        return;
    }
    forget_job(app, job);
    free(job->method);
    free(job->url);
    free(job->headers);
    free(job->body);
    free(job);
    if (request->stream)
        browser_post_fetch_end(app->browser, request->id, "IOException: no thread");
    else
        browser_post_fetch_complete(app->browser, request->id, 0, NULL, 0, NULL, 0, "IOException: no thread");
}

static void platform_fetch_cancel(void *context, uint32_t id)
{
    App *app = context;
    EnterCriticalSection(&app->jobs_lock);
    for (FetchJob *job = app->jobs; job; job = job->next) {
        if (job->id == id) {
            job->cancelled = 1;
            // Closing the handle makes a WinHTTP call blocked on it in the fetch thread return.
            close_request(job);
        }
    }
    LeaveCriticalSection(&app->jobs_lock);
}

// ---- WebSocket over WinHTTP's WebSocket API (#193) -----------------------------------------------------
// WinHTTP checks the upgrade answer's Sec-WebSocket-Accept, frames, masks and pings for us. What it does
// not do is held here: the answer must be a 101 that chose an offered subprotocol and no extension,
// text messages are validated as UTF-8 (1007), a message over the cap fails the connection (1009), and
// a Close the peer never answers is cut after 5 s. Events leave exactly as on the other skins: open,
// messages, then one closed, preceded by error when the close was not clean.
//
// Threads: one per socket, blocked in WinHttpWebSocketReceive. The core thread sends and closes
// directly (platform_ws_send, _close) under the job's lock; a send may block if the network does.
// Close uses WinHttpWebSocketShutdown, which sends the Close frame and returns, so the receive thread
// is the one to see the peer's answer.

#define WS_CLOSE_WAIT_MS 5000

static void ws_wake_if(App *app, int empty)
{
    if (empty)
        platform_wake(app);
}

static void ws_post_failure(App *app, uint32_t id)
{
    if (InterlockedCompareExchange(&app->quitting, 0, 0))
        return;
    ws_wake_if(app, browser_post_ws_error(app->browser, id));
    ws_wake_if(app, browser_post_ws_closed(app->browser, id, 1006, "", 0, 0));
}

static void ws_swap_close(HINTERNET volatile *handle)
{
    HINTERNET old = InterlockedExchangePointer((void *volatile *)handle, NULL);
    if (old)
        WinHttpCloseHandle(old);
}

// The close timer: the peer did not answer our Close. Closing the handle fails the thread's receive.
static VOID CALLBACK ws_close_timeout(PVOID argument, BOOLEAN fired)
{
    (void)fired;
    WebSocketJob *job = argument;
    EnterCriticalSection(&job->lock);
    job->timed_out = 1;
    ws_swap_close(&job->websocket);
    LeaveCriticalSection(&job->lock);
}

static const char *ws_header_value(const char *headers, size_t length, const char *name, size_t *value_length)
{
    size_t name_length = strlen(name);
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && headers[end] != '\n')
            end++;
        if (end - start > name_length && _strnicmp(headers + start, name, name_length) == 0 && headers[start + name_length] == ':') {
            size_t at = start + name_length + 1;
            while (at < end && headers[at] == ' ')
                at++;
            size_t stop = end;
            while (stop > at && (headers[stop - 1] == '\r' || headers[stop - 1] == ' '))
                stop--;
            *value_length = stop - at;
            return headers + at;
        }
        start = end + 1;
    }
    return NULL;
}

static int ws_protocol_offered(const char *offered, const char *value, size_t length)
{
    if (!offered || length == 0)
        return 0;
    size_t at = 0;
    size_t offered_length = strlen(offered);
    while (at < offered_length) {
        while (at < offered_length && (offered[at] == ' ' || offered[at] == ','))
            at++;
        size_t end = at;
        while (end < offered_length && offered[end] != ',')
            end++;
        size_t stop = end;
        while (stop > at && offered[stop - 1] == ' ')
            stop--;
        if (stop - at == length && memcmp(offered + at, value, length) == 0)
            return 1;
        at = end;
    }
    return 0;
}

static DWORD WINAPI websocket_main(void *argument)
{
    WebSocketJob *job = argument;
    App *app = job->app;
    Browser *browser = app->browser;
    int opened = 0;
    int clean = 0;
    uint16_t close_code = 1006;
    char close_reason[WINHTTP_WEB_SOCKET_MAX_CLOSE_REASON_LENGTH + 1];
    DWORD close_reason_length = 0;
    HINTERNET connection = NULL;
    HINTERNET request = NULL;
    HINTERNET websocket = NULL;
    uint8_t *message = NULL;
    size_t message_length = 0;
    size_t message_capacity = 0;
    char *headers = NULL;
    size_t headers_length = 0;
    int fail_status = 0;
    close_reason[0] = 0;

    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof parts);
    parts.dwStructSize = sizeof parts;
    wchar_t host[256];
    wchar_t path[8192];
    wchar_t extra[8192];
    parts.lpszHostName = host;
    parts.dwHostNameLength = sizeof host / sizeof host[0];
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = sizeof path / sizeof path[0];
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = sizeof extra / sizeof extra[0];
    if (!WinHttpCrackUrl(job->url, 0, 0, &parts))
        goto done;
    wchar_t *fragment = wcschr(extra, L'#');
    if (fragment)
        *fragment = 0;
    size_t path_length = wcslen(path);
    size_t extra_length = wcslen(extra);
    if (path_length + extra_length + 2 > sizeof path / sizeof path[0])
        goto done;
    memcpy(path + path_length, extra, (extra_length + 1) * sizeof(wchar_t));
    if (path[0] == 0)
        wcscpy(path, L"/");
    connection = WinHttpConnect(app->session, host, parts.nPort, 0);
    request = connection ? WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                         : NULL;
    if (!request)
        goto done;
    EnterCriticalSection(&job->lock);
    job->request = request;
    int cancelled_early = job->cancelled;
    LeaveCriticalSection(&job->lock);
    if (cancelled_early)
        goto done;
    WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof features);
    WinHttpSetTimeouts(request, 30000, 30000, 30000, 30000);
    if (!WinHttpSendRequest(request, job->headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request, NULL))
        goto done;
    DWORD status = 0;
    DWORD status_size = sizeof status;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status != 101)
        goto done;
    headers = answer_headers(request, &headers_length);
    size_t protocol_length = 0;
    const char *protocol = headers ? ws_header_value(headers, headers_length, "sec-websocket-protocol", &protocol_length) : NULL;
    size_t extensions_length = 0;
    const char *extensions = headers ? ws_header_value(headers, headers_length, "sec-websocket-extensions", &extensions_length) : NULL;
    if ((protocol && !ws_protocol_offered(job->protocols, protocol, protocol_length)) || (extensions && extensions_length > 0))
        goto done;
    websocket = WinHttpWebSocketCompleteUpgrade(request, 0);
    if (!websocket)
        goto done;
    EnterCriticalSection(&job->lock);
    job->request = NULL;
    job->websocket = websocket;
    LeaveCriticalSection(&job->lock);
    WinHttpCloseHandle(request);
    request = NULL;
    opened = 1;
    if (!InterlockedCompareExchange(&app->quitting, 0, 0))
        ws_wake_if(app, browser_post_ws_open(browser, job->id, protocol ? protocol : "", protocol ? protocol_length : 0, headers ? headers : "", headers_length));
    for (;;) {
        uint8_t chunk[65536];
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
        DWORD result = WinHttpWebSocketReceive(websocket, chunk, sizeof chunk, &read, &type);
        if (result != ERROR_SUCCESS)
            break;
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            USHORT code = 0;
            if (WinHttpWebSocketQueryCloseStatus(websocket, &code, close_reason, WINHTTP_WEB_SOCKET_MAX_CLOSE_REASON_LENGTH, &close_reason_length) !=
                ERROR_SUCCESS) {
                code = 0;
                close_reason_length = 0;
            }
            close_code = code ? code : 1005;
            clean = 1;
            // Answer a Close we did not start (a no-op error when we did: that Close is already out).
            EnterCriticalSection(&job->lock);
            if (!job->closing && job->websocket)
                WinHttpWebSocketShutdown(job->websocket, code ? code : WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
            LeaveCriticalSection(&job->lock);
            break;
        }
        if (message_length + read > job->maximum_message_bytes) {
            fail_status = 1009;
            break;
        }
        if (message_length + read > message_capacity) {
            size_t capacity = message_capacity ? message_capacity * 2 : 65536;
            while (capacity < message_length + read)
                capacity *= 2;
            uint8_t *grown = realloc(message, capacity);
            if (!grown) {
                fail_status = 1009;
                break;
            }
            message = grown;
            message_capacity = capacity;
        }
        memcpy(message + message_length, chunk, read);
        message_length += read;
        if (type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE)
            continue;
        int binary = type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
        if (!binary && !websocket_utf8_valid(message, message_length)) {
            fail_status = 1007;
            break;
        }
        if (!InterlockedCompareExchange(&app->quitting, 0, 0))
            ws_wake_if(app, browser_post_ws_message(browser, job->id, binary, message, message_length));
        message_length = 0;
    }
    if (fail_status) {
        EnterCriticalSection(&job->lock);
        if (job->websocket)
            WinHttpWebSocketShutdown(job->websocket, (USHORT)fail_status, NULL, 0);
        LeaveCriticalSection(&job->lock);
    }
done:
    (void)opened;
    if (!InterlockedCompareExchange(&app->quitting, 0, 0)) {
        if (!clean)
            ws_wake_if(app, browser_post_ws_error(browser, job->id));
        ws_wake_if(app, browser_post_ws_closed(browser, job->id, clean ? close_code : 1006, clean ? close_reason : "", clean ? close_reason_length : 0, clean));
    }
    if (job->timer)
        DeleteTimerQueueTimer(NULL, job->timer, INVALID_HANDLE_VALUE);
    EnterCriticalSection(&job->lock);
    ws_swap_close(&job->request);
    ws_swap_close(&job->websocket);
    LeaveCriticalSection(&job->lock);
    if (request)
        WinHttpCloseHandle(request);
    if (connection)
        WinHttpCloseHandle(connection);
    EnterCriticalSection(&app->jobs_lock);
    for (WebSocketJob **link = &app->sockets; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    LeaveCriticalSection(&app->jobs_lock);
    // A sender that found the job before it left the list holds its lock: wait that out.
    EnterCriticalSection(&job->lock);
    LeaveCriticalSection(&job->lock);
    DeleteCriticalSection(&job->lock);
    free(headers);
    free(message);
    free(job->url);
    free(job->headers);
    free(job->protocols);
    free(job);
    return 0;
}

static void platform_ws_open(void *context, const PlatformWebSocket *socket)
{
    App *app = context;
    WebSocketJob *job = calloc(1, sizeof *job);
    int secure = strncmp(socket->url, "wss://", 6) == 0;
    if (job) {
        job->app = app;
        job->id = socket->id;
        job->maximum_message_bytes = socket->maximum_message_bytes;
        // WinHTTP knows http and https; the upgrade makes it a WebSocket.
        size_t url_length = strlen(socket->url);
        char *http_form = malloc(url_length + 8);
        if (http_form) {
            snprintf(http_form, url_length + 8, "%s%s", secure ? "https://" : "http://", socket->url + (secure ? 6 : 5));
            job->url = utf8_to_wide(http_form, strlen(http_form));
            free(http_form);
        }
        job->protocols = _strdup(socket->protocols ? socket->protocols : "");
        // The offered subprotocols are a header like the rest; WinHTTP adds the key, version and upgrade.
        size_t lines_length = socket->headers_length + strlen(job->protocols) + 40;
        char *lines = malloc(lines_length);
        if (lines) {
            memcpy(lines, socket->headers, socket->headers_length);
            lines[socket->headers_length] = 0;
            if (job->protocols[0])
                snprintf(lines + socket->headers_length, lines_length - socket->headers_length, "Sec-WebSocket-Protocol: %s\n", job->protocols);
            job->headers = request_headers(lines, strlen(lines));
            free(lines);
        }
        InitializeCriticalSection(&job->lock);
    }
    if (!job || !job->url || !job->headers || !job->protocols) {
        if (job) {
            DeleteCriticalSection(&job->lock);
            free(job->url);
            free(job->headers);
            free(job->protocols);
            free(job);
        }
        ws_post_failure(app, socket->id);
        return;
    }
    EnterCriticalSection(&app->jobs_lock);
    job->next = app->sockets;
    app->sockets = job;
    LeaveCriticalSection(&app->jobs_lock);
    HANDLE thread = CreateThread(NULL, 256 * 1024, websocket_main, job, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (thread) {
        CloseHandle(thread);
        return;
    }
    EnterCriticalSection(&app->jobs_lock);
    for (WebSocketJob **link = &app->sockets; *link; link = &(*link)->next) {
        if (*link == job) {
            *link = job->next;
            break;
        }
    }
    LeaveCriticalSection(&app->jobs_lock);
    DeleteCriticalSection(&job->lock);
    free(job->url);
    free(job->headers);
    free(job->protocols);
    free(job);
    ws_post_failure(app, socket->id);
}

// Finds the job and returns with its lock held (the list lock released), or NULL.
static WebSocketJob *ws_find_locked(App *app, uint32_t id)
{
    EnterCriticalSection(&app->jobs_lock);
    for (WebSocketJob *job = app->sockets; job; job = job->next) {
        if (job->id != id)
            continue;
        EnterCriticalSection(&job->lock);
        LeaveCriticalSection(&app->jobs_lock);
        return job;
    }
    LeaveCriticalSection(&app->jobs_lock);
    return NULL;
}

static void platform_ws_send(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    WebSocketJob *job = ws_find_locked(context, id);
    if (!job)
        return;
    if (job->websocket && !job->closing) {
        static const uint8_t nothing = 0;
        WinHttpWebSocketSend(job->websocket, binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                             length ? (void *)bytes : (void *)&nothing, (DWORD)length);
    }
    LeaveCriticalSection(&job->lock);
}

static void platform_ws_close(void *context, uint32_t id, int code, const char *reason, size_t reason_length)
{
    WebSocketJob *job = ws_find_locked(context, id);
    if (!job)
        return;
    if (job->websocket) {
        if (!job->closing) {
            job->closing = 1;
            // WinHTTP cannot send a Close with no code; 1000 is what a page that gave none means.
            WinHttpWebSocketShutdown(job->websocket, (USHORT)(code ? code : WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS), (void *)reason, (DWORD)reason_length);
            CreateTimerQueueTimer(&job->timer, NULL, ws_close_timeout, job, WS_CLOSE_WAIT_MS, 0, WT_EXECUTEONLYONCE);
        }
    } else {
        // Still connecting: abandon it. The thread's call fails and it posts the error and the 1006 close.
        InterlockedExchange(&job->cancelled, 1);
        ws_swap_close(&job->request);
    }
    LeaveCriticalSection(&job->lock);
}

// Process end: every socket's handles close, so the threads' calls fail and they leave (posting
// nothing: App.quitting is set).
static void ws_stop_all(App *app)
{
    EnterCriticalSection(&app->jobs_lock);
    for (WebSocketJob *job = app->sockets; job; job = job->next) {
        EnterCriticalSection(&job->lock);
        InterlockedExchange(&job->cancelled, 1);
        ws_swap_close(&job->request);
        ws_swap_close(&job->websocket);
        LeaveCriticalSection(&job->lock);
    }
    LeaveCriticalSection(&app->jobs_lock);
}

// ---- media (#101): win32_media.c does the work; these only pick the App's WindowsMedia ---------

static int platform_media_supports(void *context, const char *codec)
{
    return win32_media_supports(&((App *)context)->media, codec);
}

static uint64_t platform_decoder_open(void *context, const PlatformMediaConfig *config)
{
    return win32_media_decoder_open(&((App *)context)->media, config);
}

static int platform_decoder_feed(void *context, uint64_t decoder, const PlatformMediaSample *sample)
{
    return win32_media_decoder_feed(&((App *)context)->media, decoder, sample);
}

static int platform_decoder_output(void *context, uint64_t decoder, PlatformMediaOutput *output)
{
    return win32_media_decoder_output(&((App *)context)->media, decoder, output);
}

static void platform_decoder_flush(void *context, uint64_t decoder)
{
    win32_media_decoder_flush(&((App *)context)->media, decoder);
}

static void platform_decoder_close(void *context, uint64_t decoder)
{
    win32_media_decoder_close(&((App *)context)->media, decoder);
}

static uint64_t platform_audio_open(void *context, uint32_t sample_rate, uint32_t channels)
{
    return win32_media_audio_open(&((App *)context)->media, sample_rate, channels);
}

static uint32_t platform_audio_write(void *context, uint64_t sink, const float *pcm, uint32_t frames)
{
    return win32_media_audio_write(&((App *)context)->media, sink, pcm, frames);
}

static int64_t platform_audio_position(void *context, uint64_t sink)
{
    return win32_media_audio_position(&((App *)context)->media, sink);
}

static void platform_audio_pause(void *context, uint64_t sink, int paused)
{
    win32_media_audio_pause(&((App *)context)->media, sink, paused);
}

static void platform_audio_flush(void *context, uint64_t sink)
{
    win32_media_audio_flush(&((App *)context)->media, sink);
}

// The sink applies the volume as frames leave its 4 s ring (platform.h audio_volume, #99), so a
// mute is heard within a device period instead of after everything queued.
static void platform_audio_volume(void *context, uint64_t sink, float gain)
{
    win32_media_audio_volume(&((App *)context)->media, sink, gain);
}

static void platform_audio_close(void *context, uint64_t sink)
{
    win32_media_audio_close(&((App *)context)->media, sink);
}

// #108: the core's media thread opens decoders and writes the sinks; COM (multithreaded) on it
// before its first media call. The core thread got COM when canPlayType first asked.
static void platform_media_thread_begin(void *context)
{
    win32_media_thread_begin(&((App *)context)->media);
}

static void platform_media_status(void *context, char *text, size_t capacity)
{
    win32_media_status(&((App *)context)->media, text, capacity);
}

// The newest frame of a <video> surface: kept per surface (one buffer each, reused while the
// size holds) for the UI thread's raster video callback, as on Linux.
static void platform_video_frame(void *context, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                                 uint64_t handle)
{
    (void)handle;  // Media Foundation's pictures come as pixels here: no surface handles on this skin
    App *app = context;
    AcquireSRWLockExclusive(&app->lock);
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
        ReleaseSRWLockExclusive(&app->lock);
        tell_window(app);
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
    size_t bytes = (size_t)width * height * 4;
    if (bytes > video->capacity) {
        uint8_t *grown = realloc(video->pixels, bytes);
        if (!grown) {
            ReleaseSRWLockExclusive(&app->lock);
            return;
        }
        video->pixels = grown;
        video->capacity = bytes;
    }
    for (uint32_t row = 0; row < height; row++)
        memcpy(video->pixels + (size_t)row * width * 4, bgra + (size_t)row * stride, (size_t)width * 4);
    video->width = width;
    video->height = height;
    ReleaseSRWLockExclusive(&app->lock);
    tell_window(app);
}

// ---- the core thread -----------------------------------------------------------------------------------

static Platform platform_interface(App *app)
{
    Platform platform;
    memset(&platform, 0, sizeof platform);
    platform.context = app;
    platform.fetch_start = platform_fetch_start;
    platform.fetch_cancel = platform_fetch_cancel;
    platform.ws_open = platform_ws_open;
    platform.ws_send = platform_ws_send;
    platform.ws_close = platform_ws_close;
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
    // decode_image stays NULL: no WebP or AVIF decoder on this skin yet (those images stay
    // broken); image_discard goes with it.
    platform.decode_text = platform_decode_text;
    platform.measure_advances = text_measure_advances;
    platform.media_supports = platform_media_supports;
    platform.decoder_open = platform_decoder_open;
    platform.decoder_feed = platform_decoder_feed;
    platform.decoder_output = platform_decoder_output;
    platform.decoder_flush = platform_decoder_flush;
    platform.decoder_close = platform_decoder_close;
    platform.audio_open = platform_audio_open;
    platform.audio_write = platform_audio_write;
    platform.audio_position = platform_audio_position;
    platform.audio_pause = platform_audio_pause;
    platform.audio_flush = platform_audio_flush;
    platform.audio_volume = platform_audio_volume;
    platform.audio_close = platform_audio_close;
    platform.video_frame = platform_video_frame;
    platform.media_status = platform_media_status;
    // #108: media ticks on the core's media thread: page script on the core thread does not stop
    // the pictures. COM is initialised on that thread when it starts (decoders open there).
    platform.media_threaded = 1;
    platform.media_thread_begin = platform_media_thread_begin;
    return platform;
}

static DWORD WINAPI core_main(void *argument)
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
    config.build_platform = "Windows x86_64";
    config.accept_language = "en-US,en;q=0.9";
    config.environment_json = app->environment;
    config.environment_length = strlen(app->environment);
    config.prelude = prelude ? prelude->bytes : NULL;
    config.prelude_length = prelude ? prelude->length : 0;
    config.modules = modules;
    config.module_count = module_count;
    config.restore_session = 1;
    config.open_tab = 1;
    config.viewport_width = app->width > 0 ? (float)app->width / app->density : 1024;
    config.viewport_height = app->height > 0 ? (float)app->height / app->density : 768;
    config.device_pixel_ratio = app->density;
    app->browser = browser_create(&config);
    SetEvent(app->core_ready);
    if (!app->browser)
        return 1;
    int64_t deadline = 0;
    while (!app->quitting) {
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
        WaitForSingleObject(app->wake, wait < 0 ? INFINITE : (DWORD)wait);
        if (app->quitting)
            break;
        now = platform_now_ms();
        if (app->frame_requested && now >= app->last_frame_ms + 16) {
            app->frame_requested = 0;
            app->last_frame_ms = now;
            browser_post_frame(app->browser, (double)now);
        }
        deadline = browser_run(app->browser);
    }
    // Fetch threads post into the core: stop them and let them finish before it goes. Each
    // ends within one WinHTTP call of its handle closing.
    EnterCriticalSection(&app->jobs_lock);
    for (FetchJob *job = app->jobs; job; job = job->next) {
        job->cancelled = 1;
        close_request(job);
    }
    LeaveCriticalSection(&app->jobs_lock);
    for (int waited = 0; waited < 300; waited++) {
        EnterCriticalSection(&app->jobs_lock);
        int running = app->jobs != NULL;
        LeaveCriticalSection(&app->jobs_lock);
        if (!running)
            break;
        Sleep(10);
    }
    browser_destroy(app->browser);
    // The pages' players closed their decoders and sinks with the pages; anything left (and
    // Media Foundation itself) goes here, on the thread that used them.
    win32_media_free(&app->media);
    text_release_core_measurer(app);
    return 0;
}

// %LOCALAPPDATA%\Browser (session, cookies, stored pages) and its cache\ (bytecode), in the
// code page the C library's narrow file calls use (UTF-8 under this exe's manifest).
static int app_directories(App *app)
{
    wchar_t base[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (length == 0 || length >= MAX_PATH - 32)
        return -1;
    wcscat(base, L"\\Browser");
    CreateDirectoryW(base, NULL);
    if (!WideCharToMultiByte(CP_ACP, 0, base, -1, app->files_directory, sizeof app->files_directory, NULL, NULL))
        return -1;
    snprintf(app->cache_directory, sizeof app->cache_directory, "%s\\cache", app->files_directory);
    return 0;
}

int platform_start(App *app)
{
    InitializeSRWLock(&app->lock);
    InitializeCriticalSection(&app->jobs_lock);
    if (app_directories(app) != 0)
        return -1;
    // Chrome's desktop UA on Windows (Browser.java's CHROME_MAJOR: sites gate features on it),
    // for sites the config says to tell it to (ua = chrome); the rest hear ours (#86).
    snprintf(app->user_agent, sizeof app->user_agent,
             "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Safari/537.36");
    snprintf(app->honest_user_agent, sizeof app->honest_user_agent, "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Browser/%s", BROWSER_LABEL);
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    MEMORYSTATUSEX memory;
    memory.dwLength = sizeof memory;
    GlobalMemoryStatusEx(&memory);
    unsigned gigabytes = (unsigned)(memory.ullTotalPhys >> 30);
    int screen_width = GetSystemMetrics(SM_CXSCREEN);
    int screen_height = GetSystemMetrics(SM_CYSCREEN);
    snprintf(app->environment, sizeof app->environment,
             "{\"userAgent\":\"%s\",\"languages\":[\"en-US\",\"en\"],\"platform\":\"Win32\",\"vendor\":\"Google Inc.\","
             "\"hardwareConcurrency\":%lu,\"deviceMemory\":%u,\"maxTouchPoints\":0,\"screenWidth\":%d,\"screenHeight\":%d,"
             "\"devicePixelRatio\":%.3f}",
             app->user_agent, (unsigned long)system.dwNumberOfProcessors, gigabytes >= 8 ? 8 : gigabytes >= 4 ? 4 : gigabytes >= 2 ? 2 : 1,
             (int)(screen_width / app->density), (int)(screen_height / app->density), app->density);
    // The session's agent string is the core's User-Agent too: WinHTTP sends the session's when
    // a request carries none, and the core's request lines always do.
    wchar_t *agent = utf8_to_wide(app->user_agent, strlen(app->user_agent));
    app->session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!app->session)  // before Windows 8.1: no automatic proxy
        app->session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    free(agent);
    if (!app->session)
        return -1;
    // HTTP/2 where the system's WinHTTP has it (Windows 10 1607 and later); refused quietly before.
    DWORD protocol = 0x1 /* WINHTTP_PROTOCOL_FLAG_HTTP2 */;
    WinHttpSetOption(app->session, 133 /* WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL */, &protocol, sizeof protocol);
    // IPv6 fast fallback (Happy Eyeballs): WinHTTP connects for us, so this option is the only way
    // to have IPv4 tried while a slow IPv6 attempt is still out (#149; the Linux skin races the
    // addresses itself, linux_http.c). Session handles only, newer Windows 10 and later; a system
    // that does not know it refuses it and keeps its old behaviour. Not verified on Windows: the
    // windows_compile suite only proves it builds.
    BOOL fast_fallback = TRUE;
    WinHttpSetOption(app->session, 140 /* WINHTTP_OPTION_IPV6_FAST_FALLBACK */, &fast_fallback, sizeof fast_fallback);
    // TLS 1.2 and 1.3 where the system has them.
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000 /* WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 */;
    if (!WinHttpSetOption(app->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(app->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    // Media Foundation is looked up at the first media question, not here (win32_media.h).
    WindowsMediaApi media_api = win32_media_windows_api();
    win32_media_init(&app->media, &media_api);
    app->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    app->core_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    // The core runs QuickJS and the parsers: Android gives its core thread 16 MB of stack too.
    app->core_thread = CreateThread(NULL, 16 * 1024 * 1024, core_main, app, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!app->wake || !app->core_ready || !app->core_thread)
        return -1;
    WaitForSingleObject(app->core_ready, INFINITE);
    return app->browser ? 0 : -1;
}

void platform_stop(App *app)
{
    if (app->browser && browser_post_pause(app->browser))
        platform_wake(app);
    InterlockedExchange(&app->quitting, 1);
    platform_wake(app);
    // browser_destroy writes the session and cookies: give it time, not forever.
    WaitForSingleObject(app->core_thread, 10000);
    // Fetch threads still running hold the session: closing it fails their calls.
    ws_stop_all(app);
    WinHttpCloseHandle(app->session);
    for (uint32_t index = 0; index < app->video_count; index++)
        free(app->videos[index].pixels);
    app->video_count = 0;
}
