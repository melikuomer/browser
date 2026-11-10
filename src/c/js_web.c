// Web globals, C side (milestone 5.1): the natives src/js/prelude.js is called with, the
// storage areas behind localStorage/sessionStorage, the prelude's bytecode, the requests a
// page makes of the shell (navigate, history, scroll, frames), the frame entry point and
// the MutationObserver hooks the DOM bindings call.
//
// Lifetimes: the prelude bytecode, the environment JSON and localStorage are process
// lifetime (freed in js_web_process_destroy); sessionStorage is the tab's; everything a
// page gets (its URL, hooks, requests) is in the page arena and dies with the page.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "error_log.h"
#include "image.h"
#include "web_api_names.h"
#include "js_page.h"
#include "media_player.h"
#include "os.h"
#include "layout.h"
#include "style.h"
#include "timing.h"
#include "webcrypto.h"

#define REQUEST_NAVIGATE 1
#define REQUEST_HISTORY_PUSH 2
#define REQUEST_HISTORY_REPLACE 3
#define REQUEST_HISTORY_GO 4
#define REQUEST_RELOAD 5
#define REQUEST_SCROLL 6
#define REQUEST_FRAME 7
#define REQUEST_OPEN 8
// How long a tap counts as transient activation. The spec leaves the duration to the user agent;
// a few seconds is the common choice, long enough for a listener that awaits one fetch first.
#define TRANSIENT_ACTIVATION_MS 5000

#define STORAGE_GET 0
#define STORAGE_SET 1
#define STORAGE_REMOVE 2
#define STORAGE_CLEAR 3
#define STORAGE_KEY 4
#define STORAGE_LENGTH 5
#define STORAGE_USAGE 6

// The spec's usual quota: 5 MB of keys and values per origin (counted in UTF-8 bytes here).
#define STORAGE_ORIGIN_QUOTA ((size_t)5 << 20)

const char js_default_environment[] =
    "{\"userAgent\":\"Mozilla/5.0 (Linux; Android) dev.meliksah.browser/0.5\",\"languages\":[\"en-US\",\"en\"],"
    "\"platform\":\"Linux armv8l\",\"vendor\":\"\",\"hardwareConcurrency\":4,\"deviceMemory\":4,\"maxTouchPoints\":5,"
    "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}";

// ---- process: prelude and environment ----------------------------------------------------

// Source to bytecode in a scratch runtime: bytecode does not belong to a runtime, so every
// page's own runtime can read it back (JS_ReadObject) without parsing the source again.
// Returns a malloc'd copy, or NULL (the error goes to stderr).
static uint8_t *compile_to_bytecode(const char *source, size_t length, const char *name, size_t *bytecode_length_out)
{
    JSRuntime *runtime = JS_NewRuntime();
    if (!runtime)
        return NULL;
    JSContext *context = JS_NewContext(runtime);
    if (!context) {
        JS_FreeRuntime(runtime);
        return NULL;
    }
    char *terminated = malloc(length + 1);
    uint8_t *result = NULL;
    if (terminated) {
        memcpy(terminated, source, length);
        terminated[length] = 0;
        JSValue compiled = JS_Eval(context, terminated, length, name, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        free(terminated);
        if (JS_IsException(compiled)) {
            JSValue exception = JS_GetException(context);
            const char *text = JS_ToCString(context, exception);
            fprintf(stderr, "%s does not compile: %s\n", name, text ? text : "?");
            JS_FreeCString(context, text);
            JS_FreeValue(context, exception);
        } else {
            size_t bytecode_length;
            // Source text stripped (Function.prototype.toString of prelude functions is not
            // something pages need): 127 KB -> 30 KB of bytecode and 130 KB less page arena per
            // page, measured. Debug info (line numbers) kept for stack traces: +26 us per page.
            uint8_t *bytecode = JS_WriteObject(context, &bytecode_length, compiled, JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_SOURCE);
            if (bytecode) {
                result = malloc(bytecode_length);
                if (result) {
                    memcpy(result, bytecode, bytecode_length);
                    *bytecode_length_out = bytecode_length;
                }
                js_free(context, bytecode);
            }
            JS_FreeValue(context, compiled);
        }
    }
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    return result;
}

int js_process_set_prelude(JsProcess *process, const char *source, size_t length)
{
    size_t bytecode_length = 0;
    uint8_t *bytecode = compile_to_bytecode(source, length, "prelude.js", &bytecode_length);
    if (!bytecode)
        return -1;
    free(process->prelude_bytecode);
    process->prelude_bytecode = bytecode;
    process->prelude_bytecode_length = bytecode_length;
    return 0;
}

int js_process_add_module(JsProcess *process, const char *name, const char *source, size_t length)
{
    size_t name_length = strlen(name);
    if (name_length == 0 || name_length >= sizeof process->module_names[0])
        return -1;
    char file_name[32];
    snprintf(file_name, sizeof file_name, "%s.js", name);
    size_t bytecode_length = 0;
    uint8_t *bytecode = compile_to_bytecode(source, length, file_name, &bytecode_length);
    if (!bytecode)
        return -1;
    int slot = 0;
    while (slot < process->module_count && strcmp(process->module_names[slot], name) != 0)
        slot++;
    if (slot == JS_MODULE_LIMIT) {
        free(bytecode);
        return -1;
    }
    if (slot == process->module_count)
        process->module_count++;
    free(process->module_bytecode[slot]);
    memcpy(process->module_names[slot], name, name_length + 1);
    process->module_bytecode[slot] = bytecode;
    process->module_bytecode_length[slot] = bytecode_length;
    return 0;
}

// native.module(name): the module's function, read from its bytecode into this page.
static void platform_prototype_add(JSContext *context, JSValueConst prototype);

// A prelude module's factory, called: its exports, the prototypes of the constructors among
// them recorded as platform interfaces (data properties only: an accessor export runs when a
// page asks for it, not here).
static void record_constructor(JSContext *context, JSValueConst value)
{
    if (!JS_IsConstructor(context, value))
        return;
    JSValue prototype = JS_GetPropertyStr(context, value, "prototype");
    platform_prototype_add(context, prototype);
    JS_FreeValue(context, prototype);
}

static JSValue module_factory_call(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic,
                                   JSValueConst *data)
{
    (void)magic;
    JSValue exports = JS_Call(context, data[0], this_value, argument_count, arguments);
    if (!JS_IsObject(exports))
        return exports;
    record_constructor(context, exports);
    JSPropertyEnum *properties;
    uint32_t count;
    if (JS_GetOwnPropertyNames(context, &properties, &count, exports, JS_GPN_STRING_MASK) != 0) {
        JS_FreeValue(context, JS_GetException(context));
        return exports;
    }
    for (uint32_t index = 0; index < count; index++) {
        JSPropertyDescriptor descriptor;
        if (JS_GetOwnProperty(context, &descriptor, exports, properties[index].atom) != 1)
            continue;
        record_constructor(context, descriptor.value);
        JS_FreeValue(context, descriptor.value);
        JS_FreeValue(context, descriptor.getter);
        JS_FreeValue(context, descriptor.setter);
    }
    JS_FreePropertyEnum(context, properties, count);
    return exports;
}

// Shared with a worker's global scope (#83): the process comes from the page, or the worker.
JSValue js_native_module(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    JsProcess *process = page ? page->tab->process : js_worker_process(context);
    if (!process || argument_count < 1)
        return JS_ThrowTypeError(context, "module: no page");
    const char *name = JS_ToCString(context, arguments[0]);
    if (!name)
        return JS_EXCEPTION;
    int slot = 0;
    while (slot < process->module_count && strcmp(process->module_names[slot], name) != 0)
        slot++;
    JSValue result;
    if (slot == process->module_count) {
        result = JS_ThrowReferenceError(context, "prelude module %s is not loaded", name);
    } else {
        JSValue function = JS_ReadObject(context, process->module_bytecode[slot], process->module_bytecode_length[slot], JS_READ_OBJ_BYTECODE);
        result = JS_IsException(function) ? function : JS_EvalFunction(context, function);
        if (!JS_IsException(result)) {
            JSValue factory = result;
            result = JS_NewCFunctionData(context, module_factory_call, 2, 0, 1, (JSValueConst *)&factory);
            JS_FreeValue(context, factory);
        }
    }
    JS_FreeCString(context, name);
    return result;
}

void js_process_set_websocket(JsProcess *process, int available)
{
    process->websocket = (uint8_t)(available != 0);
}

void js_process_set_environment(JsProcess *process, const char *json, size_t length)
{
    char *copy = malloc(length + 1);
    if (!copy)
        return;
    memcpy(copy, json, length);
    copy[length] = 0;
    free(process->environment);
    process->environment = copy;
}

static void storage_area_free(StorageArea *area)
{
    if (area->arena)
        arena_destroy(area->arena);
    memset(area, 0, sizeof *area);
}

void js_web_process_destroy(JsProcess *process)
{
    free(process->prelude_bytecode);
    for (int slot = 0; slot < process->module_count; slot++)
        free(process->module_bytecode[slot]);
    free(process->environment);
    storage_area_free(&process->local_storage);
}

void js_web_tab_destroy(JsTab *tab)
{
    storage_area_free(&tab->session_storage);
    if (tab->box_arena)
        arena_destroy(tab->box_arena);
}

// ---- cookies -------------------------------------------------------------------------------

int64_t js_wall_clock_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// native.cookie() reads document.cookie; native.cookie(text) is an assignment. The page's
// own URL is both the request and the site: a document is always same-site with itself.
static JsPage *page_of(JSContext *context);

// A copy of a JS string or ArrayBuffer/typed array's bytes in the page arena.
static char *argument_bytes(JsPage *page, JSContext *context, JSValueConst value, uint32_t *length)
{
    *length = 0;
    if (JS_IsNull(value) || JS_IsUndefined(value))
        return NULL;
    size_t size = 0;
    const uint8_t *bytes = NULL;
    const char *text = NULL;
    size_t offset = 0;
    size_t element_size = 0;
    JSValue buffer = JS_UNDEFINED;
    if (JS_IsString(value)) {
        text = JS_ToCStringLen(context, &size, value);
        if (!text)
            return NULL;
        bytes = (const uint8_t *)text;
    } else {
        bytes = JS_GetArrayBuffer(context, &size, value);
        if (!bytes) {
            JS_FreeValue(context, JS_GetException(context));
            buffer = JS_GetTypedArrayBuffer(context, value, &offset, &size, &element_size);
            if (JS_IsException(buffer)) {
                JS_FreeValue(context, JS_GetException(context));
                return NULL;
            }
            size_t whole;
            const uint8_t *base = JS_GetArrayBuffer(context, &whole, buffer);
            bytes = base ? base + offset : NULL;
        }
    }
    char *copy = NULL;
    if (bytes && size <= UINT32_MAX) {
        copy = arena_alloc(page->document->arena, size ? size : 1);
        if (copy) {
            memcpy(copy, bytes, size);
            *length = (uint32_t)size;
        }
    }
    if (text)
        JS_FreeCString(context, text);
    JS_FreeValue(context, buffer);
    return copy;
}

// native.net(method, url, headers, body, credentials) -> request id: queued for the shell,
// which fetches it through the same stack and cookie jar as page loads (MainActivity).
// The prelude has already checked the URL and the same-origin rules.
static JSValue native_net(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 5)
        return JS_ThrowTypeError(context, "net: bad arguments");
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    NetRequest *request = &page->net_requests[page->net_request_count];
    memset(request, 0, sizeof *request);
    request->method = argument_bytes(page, context, arguments[0], &request->method_length);
    request->url = argument_bytes(page, context, arguments[1], &request->url_length);
    request->headers = argument_bytes(page, context, arguments[2], &request->headers_length);
    request->body = argument_bytes(page, context, arguments[3], &request->body_length);
    // Flags: bit 0 credentials (a boolean from older callers reads as 1), bit 1 stream.
    int32_t flags = 0;
    if (JS_IsBool(arguments[4]))
        flags = JS_ToBool(context, arguments[4]);
    else if (JS_ToInt32(context, &flags, arguments[4]) != 0)
        return JS_EXCEPTION;
    request->credentials = (uint8_t)(flags & 1);
    request->stream = (uint8_t)((flags >> 1) & 1);
    // Bits 3 and 4 (#112): XMLHttpRequest, EventSource; neither: fetch().
    request->kind = (flags & 8) ? NET_REQUEST_XHR : (flags & 16) ? NET_REQUEST_EVENTSOURCE : NET_REQUEST_FETCH;
    if (!request->method || !request->url)
        return JS_ThrowTypeError(context, "net: method and url are required");
    // Who asked: the nearest script on the stack with a URL for a name (the prelude's own frames,
    // net.js among them, have none). The URL only: QuickJS names the script, not the line.
    for (int level = 0; level < 12 && !request->initiator; level++) {
        // Level 0 is this C function (no script): the loop goes on past levels without a name.
        JSAtom atom = JS_GetScriptOrModuleName(context, level);
        if (atom == JS_ATOM_NULL)
            continue;
        const char *name = JS_AtomToCString(context, atom);
        if (name && strstr(name, "://")) {
            size_t length = strlen(name);
            request->initiator = arena_alloc(page->document->arena, length + 1);
            if (request->initiator) {
                memcpy(request->initiator, name, length + 1);
                request->initiator_length = (uint32_t)length;
            }
        }
        JS_FreeCString(context, name);
        JS_FreeAtom(context, atom);
    }
    JsPage *top = page;
    while (top->parent)
        top = top->parent;
    request->id = ++top->next_net_id;
    page->net_request_count++;
    page->requests.wants_frame = 1;  // nudges the shell to look soon
    return JS_NewUint32(context, request->id);
}

// A request the core makes for a page (media files, #89): queued like a fetch() one, answered
// through js_tab_net_done / net_chunk where media_net_answer takes it.
uint32_t js_page_queue_request(JsPage *page, const char *method, const char *url, size_t url_length, int credentials, int stream)
{
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return 0;
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    Arena *arena = page->document->arena;
    size_t method_length = strlen(method);
    char *method_copy = arena_alloc(arena, method_length + 1);
    char *url_copy = arena_alloc(arena, url_length + 1);
    if (!method_copy || !url_copy)
        return 0;
    memcpy(method_copy, method, method_length + 1);
    memcpy(url_copy, url, url_length);
    url_copy[url_length] = 0;
    NetRequest *request = &page->net_requests[page->net_request_count];
    memset(request, 0, sizeof *request);
    request->method = method_copy;
    request->method_length = (uint32_t)method_length;
    request->url = url_copy;
    request->url_length = (uint32_t)url_length;
    request->credentials = (uint8_t)(credentials != 0);
    request->stream = (uint8_t)(stream != 0);
    request->kind = NET_REQUEST_MEDIA;
    JsPage *top = page;
    while (top->parent)
        top = top->parent;
    request->id = ++top->next_net_id;
    page->net_request_count++;
    page->requests.wants_frame = 1;
    return request->id;
}

void js_page_cancel_request(JsPage *page, uint32_t id)
{
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    char *method = arena_alloc(page->document->arena, 4);
    char *url = arena_alloc(page->document->arena, 1);
    if (!method || !url)
        return;
    memcpy(method, "GET", 4);
    url[0] = 0;
    NetRequest *request = &page->net_requests[page->net_request_count++];
    memset(request, 0, sizeof *request);
    request->id = id;
    request->cancel = 1;
    request->stream = 1;
    request->method = method;
    request->method_length = 3;
    request->url = url;
}

// native.mediaNatives(): the media element and MSE natives (media_player.c), made on first use.
static JSValue native_media_natives(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    return js_media_natives(context);
}

static void put_le32(char *output, uint32_t value)
{
    output[0] = (char)(value & 0xFF);
    output[1] = (char)((value >> 8) & 0xFF);
    output[2] = (char)((value >> 16) & 0xFF);
    output[3] = (char)((value >> 24) & 0xFF);
}

static uint32_t get_le32(const char *input)
{
    const unsigned char *bytes = (const unsigned char *)input;
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

// native.syncFetch(method, url, headerLines, body, credentials) -> [status, url, headers,
// ArrayBuffer] or null on a network error: synchronous XMLHttpRequest through the shell
// (js_seam.h JsSyncFetch). The JS thread waits; the wait counts against the script budget
// like a module import does.
static JSValue native_sync_fetch(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 5)
        return JS_ThrowTypeError(context, "syncFetch: bad arguments");
    JsProcess *process = page->tab->process;
    if (!process->sync_fetch)
        return JS_NULL;
    uint32_t lengths[4];
    char *parts[4];
    for (int index = 0; index < 4; index++)
        parts[index] = argument_bytes(page, context, arguments[index], &lengths[index]);
    int has_body = parts[3] != NULL;
    size_t total = 1;
    for (int index = 0; index < 4; index++)
        total += 4 + (parts[index] ? lengths[index] : 0);
    char *request = malloc(total);
    JSValue result = JS_NULL;
    if (request) {
        size_t at = 0;
        for (int index = 0; index < 4; index++) {
            uint32_t length = parts[index] ? lengths[index] : 0;
            put_le32(request + at, index == 3 && !has_body ? UINT32_MAX : length);
            at += 4;
            if (length)
                memcpy(request + at, parts[index], length);
            at += length;
        }
        request[at++] = (char)JS_ToBool(context, arguments[4]);
        size_t answer_length = 0;
        char *answer = process->sync_fetch(process->sync_fetch_opaque, request, at, &answer_length);
        free(request);
        if (answer && answer_length >= 16) {
            uint32_t status = get_le32(answer);
            size_t position = 4;
            JSValue fields[3];
            int ok = status != 0;
            for (int index = 0; index < 3; index++) {
                uint32_t length = position + 4 <= answer_length ? get_le32(answer + position) : 0;
                position += 4;
                if (position + length > answer_length)
                    length = 0, ok = 0;
                fields[index] = index < 2 ? JS_NewStringLen(context, answer + position, length)
                                          : JS_NewArrayBufferCopy(context, (const uint8_t *)answer + position, length);
                position += length;
            }
            if (ok) {
                result = JS_NewArray(context);
                JS_SetPropertyUint32(context, result, 0, JS_NewUint32(context, status));
                for (int index = 0; index < 3; index++)
                    JS_SetPropertyUint32(context, result, (uint32_t)index + 1, fields[index]);
            } else {
                for (int index = 0; index < 3; index++)
                    JS_FreeValue(context, fields[index]);
            }
        }
        free(answer);
    }
    for (int index = 0; index < 4; index++) {
        if (parts[index])
            arena_release(page->document->arena, parts[index]);
    }
    return result;
}

// native.decodeUtf8(arrayBuffer) -> string (invalid sequences become U+FFFD, as TextDecoder
// does by default; QuickJS has no TextDecoder).
JSValue js_native_decode_utf8(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_NewString(context, "");
    size_t size = 0;
    const uint8_t *bytes = JS_GetArrayBuffer(context, &size, arguments[0]);
    if (!bytes)
        return JS_NewString(context, "");
    // JS_NewStringLen takes UTF-8 and replaces what is not.
    return JS_NewStringLen(context, (const char *)bytes, size);
}

static int is_base64_space(unsigned char character)
{
    return character == '\t' || character == '\n' || character == '\f' || character == '\r' || character == ' ';
}

// native.atob(string) -> its forgiving-base64 decode (HTML) as a Latin-1 string, or undefined
// when it is not base64 (the caller throws InvalidCharacterError). In C because the script
// version paid an indexOf over the alphabet and a string concatenation per character:
// Cloudflare's Turnstile widget decodes its challenge program with atob, and that one call
// was 17 % of the widget's 12 s synchronous run, pushing it past the widget's own 10 s budget
// (#154, NOTES). Shared by windows and workers.
JSValue js_native_atob(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_UNDEFINED;
    size_t length = 0;
    const char *text = JS_ToCStringLen(context, &length, arguments[0]);
    if (!text)
        return JS_EXCEPTION;
    // Whitespace goes first; then, when what is left divides by 4, one or two trailing '='.
    // A character outside the alphabet is any byte JS_ToCStringLen did not give as ASCII
    // too, so no Latin-1 or wider character gets through.
    size_t significant = 0;
    for (size_t index = 0; index < length; index++) {
        if (!is_base64_space((unsigned char)text[index]))
            significant++;
    }
    size_t padding = 0;
    if (significant % 4 == 0) {
        for (size_t index = length; index > 0 && padding < 2; index--) {
            unsigned char character = (unsigned char)text[index - 1];
            if (is_base64_space(character))
                continue;
            if (character != '=')
                break;
            padding++;
        }
    }
    size_t keep = significant - padding;
    if (keep % 4 == 1) {
        JS_FreeCString(context, text);
        return JS_UNDEFINED;
    }
    // A byte >= 0x80 is written as two UTF-8 bytes; JS_NewStringLen turns each pair back
    // into one Latin-1 code unit, and the result stays an 8-bit string.
    char *output = malloc((keep / 4 + 1) * 6);
    if (!output) {
        JS_FreeCString(context, text);
        return JS_ThrowOutOfMemory(context);
    }
    size_t written = 0;
    size_t seen = 0;
    uint32_t buffer = 0;
    int bits = 0;
    for (size_t index = 0; index < length && seen < keep; index++) {
        unsigned char character = (unsigned char)text[index];
        if (is_base64_space(character))
            continue;
        int value = -1;
        if (character >= 'A' && character <= 'Z')
            value = character - 'A';
        else if (character >= 'a' && character <= 'z')
            value = character - 'a' + 26;
        else if (character >= '0' && character <= '9')
            value = character - '0' + 52;
        else if (character == '+')
            value = 62;
        else if (character == '/')
            value = 63;
        if (value < 0) {
            free(output);
            JS_FreeCString(context, text);
            return JS_UNDEFINED;
        }
        seen++;
        buffer = ((buffer << 6) | (uint32_t)value) & 0xFFFF;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            unsigned char byte = (unsigned char)(buffer >> bits);
            if (byte < 0x80) {
                output[written++] = (char)byte;
            } else {
                output[written++] = (char)(0xC0 | (byte >> 6));
                output[written++] = (char)(0x80 | (byte & 0x3F));
            }
        }
    }
    JS_FreeCString(context, text);
    JSValue result = JS_NewStringLen(context, output, written);
    free(output);
    return result;
}

static void put_bytes(char *output, size_t *at, const void *bytes, uint32_t length)
{
    memcpy(output + *at, &length, 4);
    *at += 4;
    if (length)
        memcpy(output + *at, bytes, length);
    *at += length;
}

static size_t net_requests_size(const JsPage *page)
{
    size_t total = 0;
    for (uint32_t index = 0; index < page->net_request_count; index++) {
        const NetRequest *request = &page->net_requests[index];
        total += 8 + 20 + (size_t)request->method_length + request->url_length + request->headers_length + request->body_length +
                 request->initiator_length;
    }
    for (uint32_t index = 0; index < page->frame_count; index++)
        total += net_requests_size(page->frames[index]);
    return total;
}

static uint32_t net_requests_count(const JsPage *page)
{
    uint32_t count = page->net_request_count;
    for (uint32_t index = 0; index < page->frame_count; index++)
        count += net_requests_count(page->frames[index]);
    return count;
}

// Packs page's requests and its frames', recording in top which realm asked for each.
static void pack_net_requests(JsPage *top, JsPage *page, char *packed, size_t *at)
{
    for (uint32_t index = 0; index < page->net_request_count; index++) {
        NetRequest *request = &page->net_requests[index];
        // u32 flags: bit 0 credentials, bit 1 stream, bit 2 cancel, bit 3 note (#112), bits 8-15 the
        // kind (#112); then method, url, headers, body and (#112) initiator (browser_tab.c poll_net).
        uint32_t credentials = (uint32_t)request->credentials | (uint32_t)request->stream << 1 | (uint32_t)request->cancel << 2 |
                               (uint32_t)request->note << 3 | (uint32_t)(request->worker_realm ? NET_REQUEST_WORKER : request->kind) << 8 |
                               (uint32_t)request->operation << 16;
        memcpy(packed + *at, &request->id, 4);
        memcpy(packed + *at + 4, &credentials, 4);
        *at += 8;
        put_bytes(packed, at, request->method, request->method_length);
        put_bytes(packed, at, request->url, request->url_length);
        put_bytes(packed, at, request->headers, request->headers_length);
        put_bytes(packed, at, request->body, request->body_length);
        put_bytes(packed, at, request->initiator, request->initiator_length);
        Arena *arena = page->document->arena;
        arena_release(arena, request->method);
        arena_release(arena, request->url);
        arena_release(arena, request->headers);
        arena_release(arena, request->body);
        arena_release(arena, request->initiator);
        if (request->note)
            continue;  // a note asked for nothing: no route
        if (request->kind == NET_REQUEST_WEBSOCKET && request->operation != NET_WS_OPEN)
            continue;  // a send or a close rides the route its open made
        if (page != top && request->cancel) {
            // The frame no longer wants this request: its route goes now. Adding one more for
            // the cancel (it has the same id) left two that one answer could not both remove,
            // and a cancelled request may get no answer at all (bug hunt m17 F22). (A worker's
            // cancel took its route when it was queued, js_worker.c.)
            for (uint32_t route = 0; route < top->net_route_count; route++) {
                if (top->net_routes[route].id != request->id)
                    continue;
                top->net_route_count--;
                top->net_routes[route] = top->net_routes[top->net_route_count];
                break;
            }
        } else if (page != top || request->worker_realm) {
            if (top->net_route_count == top->net_route_capacity) {
                uint32_t capacity = top->net_route_capacity ? top->net_route_capacity * 2 : 16;
                NetRoute *grown = arena_resize(top->document->arena, top->net_routes, (size_t)capacity * sizeof *grown);
                if (!grown)
                    continue;  // the answer will find no realm and be dropped
                top->net_routes = grown;
                top->net_route_capacity = capacity;
            }
            // A worker's request goes back to the worker, under the id it knows (#83).
            top->net_routes[top->net_route_count++] = request->worker_realm ? (NetRoute){request->id, request->worker_realm, request->worker_id}
                                                                            : (NetRoute){request->id, page->realm_id, request->id};
        }
    }
    page->net_request_count = 0;
    for (uint32_t index = 0; index < page->frame_count; index++)
        pack_net_requests(top, page->frames[index], packed, at);
}

char *js_tab_take_net_requests(JsTab *tab, size_t *length)
{
    *length = 0;
    JsPage *page = tab->page;
    if (!page)
        return NULL;
    uint32_t count = net_requests_count(page);
    if (count == 0)
        return NULL;
    char *packed = malloc(4 + net_requests_size(page));
    if (!packed)
        return NULL;
    memcpy(packed, &count, 4);
    size_t at = 4;
    pack_net_requests(page, page, packed, &at);
    *length = at;
    return packed;
}

static JsPage *realm_page(JsPage *page, uint32_t realm)
{
    if (page->realm_id == realm)
        return page;
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsPage *found = realm_page(page->frames[index], realm);
        if (found)
            return found;
    }
    return NULL;
}

// One answer (netDone) or one piece of a streamed one (netChunk, the route kept for the rest).
static void deliver_net(JsTab *tab, uint32_t serial, uint32_t id, int status, const char *url, size_t url_length, const char *headers,
                        size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length, int last)
{
    JsPage *page = tab->page;
    if (!page || serial != js_tab_page_serial(tab))
        return;
    // A frame's request: answered in that frame's realm, if the frame is still there; a
    // worker's: into the worker's mailbox, under its own id (#83).
    for (uint32_t index = 0; index < page->net_route_count; index++) {
        if (page->net_routes[index].id != id)
            continue;
        uint32_t realm = page->net_routes[index].realm;
        uint32_t local = page->net_routes[index].local;
        if (last)
            page->net_routes[index] = page->net_routes[--page->net_route_count];
        JsPage *target = realm_page(page, realm);
        if (!target) {
            js_worker_deliver_net(page, realm, local, status, url, url_length, headers, headers_length, body, body_length, error, error_length, last);
            return;
        }
        page = target;
        if (media_net_answer(page, id, status, headers, headers_length, body, body_length, error, last))
            return;
        if (!page->context)
            return;
        break;
    }
    // A media file of the top page (#89): the media core's, not script's (and it runs with
    // JavaScript off too).
    if (media_net_answer(page, id, status, headers, headers_length, body, body_length, error, last))
        return;
    if (JS_IsUndefined(page->hooks))
        return;
    JSContext *context = page->context;
    js_budget_begin(page, tab->process->time_budget_ms);
    JSValue hook = JS_GetPropertyStr(context, page->hooks, last ? "netDone" : "netChunk");
    JSValue arguments[6];
    arguments[0] = JS_NewUint32(context, id);
    arguments[1] = JS_NewInt32(context, status);
    arguments[2] = JS_NewStringLen(context, url ? url : "", url ? url_length : 0);
    arguments[3] = JS_NewStringLen(context, headers ? headers : "", headers ? headers_length : 0);
    arguments[4] = JS_NewArrayBufferCopy(context, (const uint8_t *)(body ? body : ""), body ? body_length : 0);
    arguments[5] = error ? JS_NewStringLen(context, error, error_length) : JS_NULL;
    JSValue result = JS_Call(context, hook, JS_UNDEFINED, 6, (JSValueConst *)arguments);
    if (JS_IsException(result))
        js_report_exception(page, "Uncaught ");
    JS_FreeValue(context, result);
    for (int index = 0; index < 6; index++)
        JS_FreeValue(context, arguments[index]);
    JS_FreeValue(context, hook);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

void js_tab_net_done(JsTab *tab, uint32_t serial, uint32_t id, int status, const char *url, size_t url_length, const char *headers,
                     size_t headers_length, const char *body, size_t body_length, const char *error, size_t error_length)
{
    deliver_net(tab, serial, id, status, url, url_length, headers, headers_length, body, body_length, error, error_length, 1);
}

void js_tab_net_chunk(JsTab *tab, uint32_t serial, uint32_t id, int status, const char *url, size_t url_length, const char *headers,
                      size_t headers_length, const char *body, size_t body_length)
{
    deliver_net(tab, serial, id, status, url, url_length, headers, headers_length, body, body_length, NULL, 0, 0);
}

// #193. A frame's socket is found by the route its open made; the route goes with the last event
// (closed). The page's own sockets have no route. A socket whose frame is gone gets nothing.
void js_tab_ws_event(JsTab *tab, uint32_t serial, uint32_t id, int kind, int number, int flag, const char *bytes, size_t length)
{
    JsPage *page = tab->page;
    if (!page || serial != js_tab_page_serial(tab))
        return;
    for (uint32_t index = 0; index < page->net_route_count; index++) {
        if (page->net_routes[index].id != id)
            continue;
        uint32_t realm = page->net_routes[index].realm;
        if (kind == WS_EVENT_CLOSED)
            page->net_routes[index] = page->net_routes[--page->net_route_count];
        JsPage *target = realm_page(page, realm);
        if (!target)
            return;
        page = target;
        break;
    }
    if (JS_IsUndefined(page->hooks) || !page->context)
        return;
    JSContext *context = page->context;
    js_budget_begin(page, tab->process->time_budget_ms);
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "wsEvent");
    JSValue arguments[5];
    arguments[0] = JS_NewUint32(context, id);
    arguments[1] = JS_NewInt32(context, kind);
    arguments[2] = JS_NewInt32(context, number);
    arguments[3] = JS_NewInt32(context, flag);
    arguments[4] = JS_NewArrayBufferCopy(context, (const uint8_t *)(bytes ? bytes : ""), bytes ? length : 0);
    JSValue result = JS_Call(context, hook, JS_UNDEFINED, 5, (JSValueConst *)arguments);
    if (JS_IsException(result))
        js_report_exception(page, "Uncaught ");
    JS_FreeValue(context, result);
    for (int index = 0; index < 5; index++)
        JS_FreeValue(context, arguments[index]);
    JS_FreeValue(context, hook);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

// ---- structured serialize and deserialize (HTML 2.7: #54 structuredClone, #83 postMessage) -------
// A value becomes bytes in its own realm (serialize) and a value again in any realm (deserialize).
// The same two functions serve structuredClone (both halves in one realm) and postMessage between a
// page and its workers, whose QuickJS runtimes share nothing. Covered: primitives but symbols,
// ordinary objects and arrays (own enumerable string keys; an object's prototype is not consulted),
// boxed primitives, BigInt, Date, RegExp, Map, Set, ArrayBuffer, typed arrays, DataView, Error,
// DOMException, cycles and shared references. Anything else -- functions, DOM nodes and other platform
// objects, symbols, proxies, promises, weak collections, detached buffers, SharedArrayBuffer -- is a
// DataCloneError. A sharp edge: the prelude's own interfaces (URL, Headers, Blob...) are ordinary JS
// objects to the engine; the realm's record of their prototypes (CloneRealm) is what refuses them.
//
// Two passes, as the standard has them: every getter the walk runs has run before anything is built.
// The walk reads [[MapData]], [[DateValue]], ... through the source realm's intrinsics and builds
// through the target realm's, both taken before any page or worker script ran (bug hunt m17 F19: it
// used the page's current globals, so Prototype.js's Array.from emptied every cloned Map).
//
// Transfer: ArrayBuffers only. Their bytes are copied into the record and the source is detached,
// which is all a page can observe of a move (one memcpy more than a real one). MessagePort and stream
// transfer are DataCloneErrors.
//
// The bytes never leave the process, so numbers are in the host's own byte order.
enum {
    CLONE_MAP, CLONE_MAP_FOR_EACH, CLONE_MAP_SET, CLONE_SET, CLONE_SET_FOR_EACH, CLONE_SET_ADD, CLONE_DATE_GET_TIME,
    CLONE_REGEXP, CLONE_REGEXP_SOURCE, CLONE_REGEXP_FLAGS, CLONE_DATA_VIEW, CLONE_DATA_VIEW_BUFFER, CLONE_DATA_VIEW_OFFSET,
    CLONE_DATA_VIEW_LENGTH, CLONE_ERROR, CLONE_EVAL_ERROR, CLONE_RANGE_ERROR, CLONE_REFERENCE_ERROR, CLONE_SYNTAX_ERROR,
    CLONE_TYPE_ERROR, CLONE_URI_ERROR, CLONE_NUMBER_VALUE, CLONE_STRING_VALUE, CLONE_BOOLEAN_VALUE, CLONE_BIGINT_VALUE,
    CLONE_BIGINT, CLONE_DOM_EXCEPTION, CLONE_DOM_EXCEPTION_NAME, CLONE_DOM_EXCEPTION_MESSAGE, CLONE_INTRINSICS_USED
};
_Static_assert(CLONE_INTRINSICS_USED <= CLONE_INTRINSIC_COUNT, "CloneRealm.intrinsics");

// Record tags. A REFERENCE names an object written earlier by its position among the objects
// written so far (cycles and shared references).
enum {
    SERIAL_UNDEFINED = 1, SERIAL_NULL, SERIAL_FALSE, SERIAL_TRUE, SERIAL_INT32, SERIAL_FLOAT64, SERIAL_BIGINT, SERIAL_STRING,
    SERIAL_REFERENCE, SERIAL_OBJECT, SERIAL_ARRAY, SERIAL_DATE, SERIAL_REGEXP, SERIAL_ARRAY_BUFFER, SERIAL_VIEW, SERIAL_MAP,
    SERIAL_SET, SERIAL_ERROR, SERIAL_BOXED_NUMBER, SERIAL_BOXED_STRING, SERIAL_BOXED_BOOLEAN, SERIAL_BOXED_BIGINT,
    SERIAL_DOM_EXCEPTION,
};

// A view's kind: a JSTypedArrayEnum, or this for a DataView.
#define SERIAL_DATA_VIEW 255
#define SERIAL_DEPTH_LIMIT 1000

static const struct {
    const char *name;
    int intrinsic;
} clone_error_names[] = {
    {"Error", CLONE_ERROR}, {"EvalError", CLONE_EVAL_ERROR}, {"RangeError", CLONE_RANGE_ERROR}, {"ReferenceError", CLONE_REFERENCE_ERROR},
    {"SyntaxError", CLONE_SYNTAX_ERROR}, {"TypeError", CLONE_TYPE_ERROR}, {"URIError", CLONE_URI_ERROR},
};

// object (a global constructor) or its prototype's member; getter: the accessor's get function.
// JS_UNDEFINED, with no exception left behind, when the realm lacks it: a frame's context has no
// DOMException (QuickJS-ng adds that global only to the first context of a runtime).
static JSValue clone_intrinsic(JSContext *context, const char *object, const char *member, int getter)
{
    JSValue global = JS_GetGlobalObject(context);
    JSValue holder = JS_GetPropertyStr(context, global, object);
    JS_FreeValue(context, global);
    if (!member)
        return holder;
    JSValue prototype = JS_IsObject(holder) ? JS_GetPropertyStr(context, holder, "prototype") : JS_UNDEFINED;
    JS_FreeValue(context, holder);
    if (!JS_IsObject(prototype)) {
        JS_FreeValue(context, prototype);
        return JS_UNDEFINED;
    }
    JSValue value = JS_UNDEFINED;
    if (!getter) {
        value = JS_GetPropertyStr(context, prototype, member);
    } else {
        JSAtom atom = JS_NewAtom(context, member);
        JSPropertyDescriptor descriptor;
        if (JS_GetOwnProperty(context, &descriptor, prototype, atom) == 1) {
            value = JS_DupValue(context, descriptor.getter);
            JS_FreeValue(context, descriptor.getter);
            JS_FreeValue(context, descriptor.setter);
            JS_FreeValue(context, descriptor.value);
        }
        JS_FreeAtom(context, atom);
    }
    JS_FreeValue(context, prototype);
    return value;
}

void js_clone_realm_init(CloneRealm *realm, JSContext *context, Arena *arena)
{
    static const struct {
        const char *object;
        const char *member;
        int getter;
    } sources[CLONE_INTRINSICS_USED] = {
        [CLONE_MAP] = {"Map", NULL, 0},
        [CLONE_MAP_FOR_EACH] = {"Map", "forEach", 0},
        [CLONE_MAP_SET] = {"Map", "set", 0},
        [CLONE_SET] = {"Set", NULL, 0},
        [CLONE_SET_FOR_EACH] = {"Set", "forEach", 0},
        [CLONE_SET_ADD] = {"Set", "add", 0},
        [CLONE_DATE_GET_TIME] = {"Date", "getTime", 0},
        [CLONE_REGEXP] = {"RegExp", NULL, 0},
        [CLONE_REGEXP_SOURCE] = {"RegExp", "source", 1},
        [CLONE_REGEXP_FLAGS] = {"RegExp", "flags", 1},
        [CLONE_DATA_VIEW] = {"DataView", NULL, 0},
        [CLONE_DATA_VIEW_BUFFER] = {"DataView", "buffer", 1},
        [CLONE_DATA_VIEW_OFFSET] = {"DataView", "byteOffset", 1},
        [CLONE_DATA_VIEW_LENGTH] = {"DataView", "byteLength", 1},
        [CLONE_ERROR] = {"Error", NULL, 0},
        [CLONE_EVAL_ERROR] = {"EvalError", NULL, 0},
        [CLONE_RANGE_ERROR] = {"RangeError", NULL, 0},
        [CLONE_REFERENCE_ERROR] = {"ReferenceError", NULL, 0},
        [CLONE_SYNTAX_ERROR] = {"SyntaxError", NULL, 0},
        [CLONE_TYPE_ERROR] = {"TypeError", NULL, 0},
        [CLONE_URI_ERROR] = {"URIError", NULL, 0},
        [CLONE_NUMBER_VALUE] = {"Number", "valueOf", 0},
        [CLONE_STRING_VALUE] = {"String", "valueOf", 0},
        [CLONE_BOOLEAN_VALUE] = {"Boolean", "valueOf", 0},
        [CLONE_BIGINT_VALUE] = {"BigInt", "valueOf", 0},
        [CLONE_BIGINT] = {"BigInt", NULL, 0},
        [CLONE_DOM_EXCEPTION] = {"DOMException", NULL, 0},
        [CLONE_DOM_EXCEPTION_NAME] = {"DOMException", "name", 1},
        [CLONE_DOM_EXCEPTION_MESSAGE] = {"DOMException", "message", 1},
    };
    memset(realm, 0, sizeof *realm);
    realm->arena = arena;
    for (int index = 0; index < CLONE_INTRINSIC_COUNT; index++)
        realm->intrinsics[index] = JS_UNDEFINED;
    for (int index = 0; index < CLONE_INTRINSICS_USED; index++) {
        JSValue value = clone_intrinsic(context, sources[index].object, sources[index].member, sources[index].getter);
        if (JS_IsException(value)) {
            JS_FreeValue(context, JS_GetException(context));
            value = JS_UNDEFINED;
        }
        realm->intrinsics[index] = value;
    }
}

void js_clone_realm_release(CloneRealm *realm, JSContext *context)
{
    for (int index = 0; index < CLONE_INTRINSIC_COUNT; index++) {
        JS_FreeValue(context, realm->intrinsics[index]);
        realm->intrinsics[index] = JS_UNDEFINED;
    }
    for (uint32_t index = 0; index < realm->platform_prototype_count; index++)
        JS_FreeValue(context, realm->platform_prototypes[index]);
    realm->platform_prototype_count = 0;
}

void js_clone_realm_add_prototype(CloneRealm *realm, JSContext *context, JSValueConst prototype)
{
    if (!realm || !realm->arena || !JS_IsObject(prototype))
        return;
    for (uint32_t index = 0; index < realm->platform_prototype_count; index++) {
        if (JS_VALUE_GET_PTR(realm->platform_prototypes[index]) == JS_VALUE_GET_PTR(prototype))
            return;
    }
    if (realm->platform_prototype_count == realm->platform_prototype_capacity) {
        uint32_t capacity = realm->platform_prototype_capacity ? realm->platform_prototype_capacity * 2 : 64;
        JSValue *grown = arena_resize(realm->arena, realm->platform_prototypes, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;  // that interface's instances clone as plain objects
        realm->platform_prototypes = grown;
        realm->platform_prototype_capacity = capacity;
    }
    realm->platform_prototypes[realm->platform_prototype_count++] = JS_DupValue(context, prototype);
}

// A page's context carries its JsPage; a worker's carries none and its runtime names the worker.
CloneRealm *js_clone_realm_of(JSContext *context)
{
    JsPage *page = JS_GetContextOpaque(context);
    if (page)
        return &page->clone;
    return js_worker_clone_realm(context);
}

static void platform_prototype_add(JSContext *context, JSValueConst prototype)
{
    js_clone_realm_add_prototype(js_clone_realm_of(context), context, prototype);
}

// native.evalScript(text, url): a script-inserted classic script, in global scope, named by url
// in errors and stack traces; what it throws is thrown. (0, eval) named every one "<input>",
// which is all the owner's Cloudflare challenge log said (#79).
JSValue js_native_eval_script(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 2)
        return JS_UNDEFINED;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[0]);
    const char *url = text ? JS_ToCString(context, arguments[1]) : NULL;
    if (!text || !url) {
        JS_FreeCString(context, text);
        return JS_EXCEPTION;
    }
    JSValue result = JS_Eval(context, text, length, url, JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(context, text);
    JS_FreeCString(context, url);
    return result;
}

// native.platformPrototype(prototype): the prelude records an interface it implements in JS.
JSValue js_native_platform_prototype(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count > 0)
        platform_prototype_add(context, arguments[0]);
    return JS_UNDEFINED;
}

// An instance of one of those interfaces: one of their prototypes is on its chain.
static int platform_instance(const CloneRealm *realm, JSContext *context, JSValueConst value)
{
    if (!realm || realm->platform_prototype_count == 0)
        return 0;
    JSValue prototype = JS_GetPrototype(context, value);
    int found = 0;
    for (int depth = 0; depth < 64 && JS_IsObject(prototype) && !found; depth++) {
        for (uint32_t index = 0; index < realm->platform_prototype_count && !found; index++)
            found = JS_VALUE_GET_PTR(realm->platform_prototypes[index]) == JS_VALUE_GET_PTR(prototype);
        JSValue next = JS_GetPrototype(context, prototype);
        JS_FreeValue(context, prototype);
        prototype = next;
    }
    JS_FreeValue(context, prototype);
    return found;
}

static JSValue clone_error(JSContext *context)
{
    return JS_ThrowDOMException(context, "DataCloneError", "The object could not be cloned.");
}

// Calls a taken intrinsic; DataCloneError when the realm had none to take.
static JSValue clone_call(JSContext *context, const CloneRealm *realm, int intrinsic, JSValueConst this_value, int argument_count,
                          JSValueConst *arguments)
{
    JSValue function = realm ? realm->intrinsics[intrinsic] : JS_UNDEFINED;
    if (!JS_IsFunction(context, function))
        return clone_error(context);
    return JS_Call(context, function, this_value, argument_count, arguments);
}

static JSValue clone_construct(JSContext *context, const CloneRealm *realm, int intrinsic, int argument_count, JSValueConst *arguments)
{
    JSValue constructor = realm ? realm->intrinsics[intrinsic] : JS_UNDEFINED;
    if (!JS_IsConstructor(context, constructor))
        return clone_error(context);
    return JS_CallConstructor(context, constructor, argument_count, arguments);
}

// The engine's class ids for ordinary, boxed and DOMException objects, read off one of each (they
// are internal to quickjs.c and may move between versions).
typedef struct CloneClasses {
    JSClassID object;
    JSClassID number;
    JSClassID string;
    JSClassID boolean;
    JSClassID bigint;
    JSClassID dom_exception;
} CloneClasses;

static void clone_classes(JSContext *context, const CloneRealm *realm, CloneClasses *classes)
{
    JSValue empty = JS_NewString(context, "");
    JSValue probes[5] = {JS_NewObject(context), JS_ToObject(context, JS_NewInt32(context, 0)), JS_ToObject(context, empty),
                         JS_ToObject(context, JS_FALSE), JS_ToObject(context, JS_NewBigInt64(context, 0))};
    JS_FreeValue(context, empty);
    classes->object = JS_GetClassID(probes[0]);
    classes->number = JS_GetClassID(probes[1]);
    classes->string = JS_GetClassID(probes[2]);
    classes->boolean = JS_GetClassID(probes[3]);
    classes->bigint = JS_GetClassID(probes[4]);
    for (int index = 0; index < 5; index++)
        JS_FreeValue(context, probes[index]);
    classes->dom_exception = JS_INVALID_CLASS_ID;
    if (realm && JS_IsConstructor(context, realm->intrinsics[CLONE_DOM_EXCEPTION])) {
        JSValue instance = JS_CallConstructor(context, realm->intrinsics[CLONE_DOM_EXCEPTION], 0, NULL);
        if (JS_IsException(instance))
            JS_FreeValue(context, JS_GetException(context));
        else
            classes->dom_exception = JS_GetClassID(instance);
        JS_FreeValue(context, instance);
    }
}

typedef struct CloneWriter {
    JSContext *context;
    const CloneRealm *realm;
    CloneClasses classes;
    uint8_t *bytes;        // malloc'd: the record outlives this heap when it goes to another thread
    size_t length;
    size_t capacity;
    int out_of_memory;
    // Objects written so far: address -> position. The sources are held until the walk ends: an
    // address is the key, and an object a getter drops mid-walk must not be freed and its address
    // handed to a new object, which would then be "found" as the dead one (bug hunt m17 F1).
    void **keys;
    uint32_t *positions;
    JSValue *sources;
    uint32_t table_capacity;  // power of two
    uint32_t count;
} CloneWriter;

static void put_bytes_raw(CloneWriter *writer, const void *bytes, size_t length)
{
    if (writer->out_of_memory)
        return;
    if (length > writer->capacity - writer->length) {
        size_t capacity = writer->capacity ? writer->capacity : 256;
        while (capacity - writer->length < length) {
            if (capacity > SIZE_MAX / 2) {
                writer->out_of_memory = 1;
                return;
            }
            capacity *= 2;
        }
        uint8_t *grown = realloc(writer->bytes, capacity);
        if (!grown) {
            writer->out_of_memory = 1;
            return;
        }
        writer->bytes = grown;
        writer->capacity = capacity;
    }
    if (length)
        memcpy(writer->bytes + writer->length, bytes, length);
    writer->length += length;
}

static void put_u8(CloneWriter *writer, uint8_t value)
{
    put_bytes_raw(writer, &value, 1);
}

static void put_u32(CloneWriter *writer, uint32_t value)
{
    put_bytes_raw(writer, &value, 4);
}

static void put_f64(CloneWriter *writer, double value)
{
    put_bytes_raw(writer, &value, 8);
}

// A string as WTF-8 (lone surrogates kept: QuickJS encodes them as three bytes and decodes them back).
static int put_string(CloneWriter *writer, JSValueConst value)
{
    size_t length = 0;
    const char *text = JS_ToCStringLen(writer->context, &length, value);
    if (!text)
        return -1;
    if (length > UINT32_MAX) {
        JS_FreeCString(writer->context, text);
        JS_ThrowRangeError(writer->context, "structured clone: string too long");
        return -1;
    }
    put_u32(writer, (uint32_t)length);
    put_bytes_raw(writer, text, length);
    JS_FreeCString(writer->context, text);
    return 0;
}

static uint32_t writer_slot(const CloneWriter *writer, void *key)
{
    uint32_t slot = (uint32_t)(((uintptr_t)key >> 4) * 2654435761u) & (writer->table_capacity - 1);
    while (writer->keys[slot] && writer->keys[slot] != key)
        slot = (slot + 1) & (writer->table_capacity - 1);
    return slot;
}

// The position of an object written before, or -1.
static int64_t writer_find(const CloneWriter *writer, JSValueConst value)
{
    if (!writer->table_capacity)
        return -1;
    uint32_t slot = writer_slot(writer, JS_VALUE_GET_PTR(value));
    return writer->keys[slot] ? (int64_t)writer->positions[slot] : -1;
}

// Gives value the next position. -1 when out of memory (an exception is pending).
static int writer_remember(CloneWriter *writer, JSValueConst value)
{
    JSContext *context = writer->context;
    if ((writer->count + 1) * 2 > writer->table_capacity) {
        uint32_t capacity = writer->table_capacity ? writer->table_capacity * 2 : 64;
        void **keys = js_mallocz(context, capacity * sizeof *keys);
        uint32_t *positions = js_malloc(context, capacity * sizeof *positions);
        JSValue *sources = js_malloc(context, capacity * sizeof *sources);
        if (!keys || !positions || !sources) {
            js_free(context, keys);
            js_free(context, positions);
            js_free(context, sources);
            return -1;
        }
        CloneWriter grown = *writer;
        grown.keys = keys;
        grown.positions = positions;
        grown.sources = sources;
        grown.table_capacity = capacity;
        for (uint32_t index = 0; index < writer->table_capacity; index++) {
            if (!writer->keys[index])
                continue;
            uint32_t slot = writer_slot(&grown, writer->keys[index]);
            grown.keys[slot] = writer->keys[index];
            grown.positions[slot] = writer->positions[index];
            grown.sources[slot] = writer->sources[index];
        }
        js_free(context, writer->keys);
        js_free(context, writer->positions);
        js_free(context, writer->sources);
        writer->keys = grown.keys;
        writer->positions = grown.positions;
        writer->sources = grown.sources;
        writer->table_capacity = grown.table_capacity;
    }
    void *key = JS_VALUE_GET_PTR(value);
    uint32_t slot = writer_slot(writer, key);
    writer->keys[slot] = key;
    writer->positions[slot] = writer->count++;
    writer->sources[slot] = JS_DupValue(context, value);
    return 0;
}

static void writer_free(CloneWriter *writer)
{
    for (uint32_t index = 0; index < writer->table_capacity; index++) {
        if (writer->keys[index])
            JS_FreeValue(writer->context, writer->sources[index]);
    }
    js_free(writer->context, writer->keys);
    js_free(writer->context, writer->positions);
    js_free(writer->context, writer->sources);
    writer->keys = NULL;
    writer->table_capacity = 0;
}

static int write_value(CloneWriter *writer, JSValueConst value, int depth);

// Own enumerable string-keyed properties, each still own when its turn comes: count, then pairs.
static int write_properties(CloneWriter *writer, JSValueConst source, int depth)
{
    JSContext *context = writer->context;
    JSPropertyEnum *properties;
    uint32_t count;
    if (JS_GetOwnPropertyNames(context, &properties, &count, source, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) != 0)
        return -1;
    size_t count_at = writer->length;
    put_u32(writer, 0);  // patched below: a getter may delete a key before its turn
    uint32_t written = 0;
    int failed = 0;
    for (uint32_t index = 0; index < count && !failed; index++) {
        int own = JS_GetOwnProperty(context, NULL, source, properties[index].atom);
        if (own < 0) {
            failed = 1;
            break;
        }
        if (own == 0)
            continue;
        JSValue property = JS_GetProperty(context, source, properties[index].atom);
        if (JS_IsException(property)) {
            failed = 1;
            break;
        }
        JSValue key = JS_AtomToString(context, properties[index].atom);
        failed = JS_IsException(key) || put_string(writer, key) != 0 || write_value(writer, property, depth + 1) != 0;
        JS_FreeValue(context, key);
        JS_FreeValue(context, property);
        written++;
    }
    JS_FreePropertyEnum(context, properties, count);
    if (failed)
        return -1;
    if (!writer->out_of_memory)
        memcpy(writer->bytes + count_at, &written, 4);
    return 0;
}

// Map/Set forEach's callback: (value, key) appended to the array in data[0], keys first.
static JSValue clone_collect_entry(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic,
                                   JSValueConst *data)
{
    (void)this_value;
    int64_t length = 0;
    if (JS_GetLength(context, data[0], &length) != 0)
        return JS_EXCEPTION;
    JSValue key = argument_count > 1 ? JS_DupValue(context, arguments[1]) : JS_UNDEFINED;
    JSValue value = argument_count > 0 ? JS_DupValue(context, arguments[0]) : JS_UNDEFINED;
    if (magic && JS_SetPropertyInt64(context, data[0], length++, key) < 0) {
        JS_FreeValue(context, value);
        return JS_EXCEPTION;
    }
    if (!magic)
        JS_FreeValue(context, key);
    if (JS_SetPropertyInt64(context, data[0], length, value) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static int write_number_or_string(CloneWriter *writer, JSValueConst primitive)
{
    if (JS_VALUE_GET_TAG(primitive) == JS_TAG_INT) {
        put_u8(writer, SERIAL_INT32);
        put_u32(writer, (uint32_t)JS_VALUE_GET_INT(primitive));
        return 0;
    }
    if (JS_IsNumber(primitive)) {
        double number = 0;
        JS_ToFloat64(writer->context, &number, primitive);  // a number already: no page code runs
        put_u8(writer, SERIAL_FLOAT64);
        put_f64(writer, number);
        return 0;
    }
    if (JS_IsBigInt(primitive)) {
        put_u8(writer, SERIAL_BIGINT);
        return put_string(writer, primitive);  // decimal digits, a leading '-' when negative
    }
    put_u8(writer, SERIAL_STRING);
    return put_string(writer, primitive);
}

static int write_value(CloneWriter *writer, JSValueConst value, int depth)
{
    JSContext *context = writer->context;
    const CloneRealm *realm = writer->realm;
    if (!JS_IsObject(value)) {
        if (JS_IsUndefined(value))
            put_u8(writer, SERIAL_UNDEFINED);
        else if (JS_IsNull(value))
            put_u8(writer, SERIAL_NULL);
        else if (JS_IsBool(value))
            put_u8(writer, JS_ToBool(context, value) ? SERIAL_TRUE : SERIAL_FALSE);
        else if (JS_IsNumber(value) || JS_IsBigInt(value) || JS_IsString(value))
            return write_number_or_string(writer, value);
        else {
            clone_error(context);  // symbols
            return -1;
        }
        return 0;
    }
    if (depth > SERIAL_DEPTH_LIMIT) {
        JS_ThrowRangeError(context, "structuredClone: too deep");
        return -1;
    }
    int64_t seen = writer_find(writer, value);
    if (seen >= 0) {
        put_u8(writer, SERIAL_REFERENCE);
        put_u32(writer, (uint32_t)seen);
        return 0;
    }
    if (JS_IsFunction(context, value) || JS_IsProxy(value) || JS_IsPromise(value) || JS_IsWeakMap(value) || JS_IsWeakSet(value) ||
        JS_IsWeakRef(value)) {
        clone_error(context);
        return -1;
    }
    JSClassID class_id = JS_GetClassID(value);
    if (JS_IsArray(value)) {
        // ArrayCreate(length): trailing holes are no own properties, the length keeps them
        // (bug hunt m17 F3). An array's length is its own data property: reading it runs no page code.
        int64_t length = 0;
        if (JS_GetLength(context, value, &length) != 0 || writer_remember(writer, value) != 0)
            return -1;
        put_u8(writer, SERIAL_ARRAY);
        put_f64(writer, (double)length);
        return write_properties(writer, value, depth);
    }
    if (JS_IsDate(value)) {
        JSValue time = clone_call(context, realm, CLONE_DATE_GET_TIME, value, 0, NULL);
        if (JS_IsException(time))
            return -1;
        double milliseconds = 0;
        JS_ToFloat64(context, &milliseconds, time);
        JS_FreeValue(context, time);
        if (writer_remember(writer, value) != 0)
            return -1;
        put_u8(writer, SERIAL_DATE);
        put_f64(writer, milliseconds);
        return 0;
    }
    if (JS_IsRegExp(value)) {
        JSValue source = clone_call(context, realm, CLONE_REGEXP_SOURCE, value, 0, NULL);
        JSValue flags = JS_IsException(source) ? JS_EXCEPTION : clone_call(context, realm, CLONE_REGEXP_FLAGS, value, 0, NULL);
        int failed = JS_IsException(flags) || writer_remember(writer, value) != 0;
        if (!failed) {
            put_u8(writer, SERIAL_REGEXP);
            failed = put_string(writer, source) != 0 || put_string(writer, flags) != 0;
        }
        JS_FreeValue(context, source);
        JS_FreeValue(context, flags);
        return failed ? -1 : 0;
    }
    if (JS_IsArrayBuffer(value)) {
        size_t size = 0;
        uint8_t *bytes = JS_GetArrayBuffer(context, &size, value);
        if (!bytes && JS_HasException(context)) {
            // Detached: QuickJS threw a TypeError and returned no bytes; the standard's answer
            // is a DataCloneError (bug hunt m17 F4). A zero-length buffer returns no exception.
            JS_FreeValue(context, JS_GetException(context));
            clone_error(context);
            return -1;
        }
        if (size > UINT32_MAX) {
            JS_ThrowRangeError(context, "structured clone: buffer too large");
            return -1;
        }
        if (writer_remember(writer, value) != 0)
            return -1;
        put_u8(writer, SERIAL_ARRAY_BUFFER);
        put_u32(writer, (uint32_t)size);
        put_bytes_raw(writer, bytes, size);
        return 0;
    }
    if (JS_GetTypedArrayType(value) >= 0 || JS_IsDataView(value)) {
        size_t offset = 0;
        size_t length = 0;
        size_t element_size = 1;
        JSValue buffer;
        int data_view = JS_IsDataView(value);
        if (data_view) {
            buffer = clone_call(context, realm, CLONE_DATA_VIEW_BUFFER, value, 0, NULL);
            if (JS_IsException(buffer))
                return -1;
            JSValue offset_value = clone_call(context, realm, CLONE_DATA_VIEW_OFFSET, value, 0, NULL);
            JSValue length_value = JS_IsException(offset_value) ? JS_EXCEPTION : clone_call(context, realm, CLONE_DATA_VIEW_LENGTH, value, 0, NULL);
            double numbers[2] = {0, 0};
            JS_ToFloat64(context, &numbers[0], offset_value);
            JS_ToFloat64(context, &numbers[1], length_value);
            JS_FreeValue(context, offset_value);
            JS_FreeValue(context, length_value);
            if (JS_IsException(length_value)) {
                JS_FreeValue(context, buffer);
                return -1;
            }
            offset = (size_t)numbers[0];
            length = (size_t)numbers[1];
        } else {
            buffer = JS_GetTypedArrayBuffer(context, value, &offset, &length, &element_size);
            if (JS_IsException(buffer))
                return -1;
        }
        if (writer_remember(writer, value) != 0) {
            JS_FreeValue(context, buffer);
            return -1;
        }
        put_u8(writer, SERIAL_VIEW);
        put_u8(writer, data_view ? SERIAL_DATA_VIEW : (uint8_t)JS_GetTypedArrayType(value));
        int failed = write_value(writer, buffer, depth + 1);
        JS_FreeValue(context, buffer);
        if (failed)
            return -1;
        put_f64(writer, (double)offset);
        put_f64(writer, (double)(length / (element_size ? element_size : 1)));
        return 0;
    }
    if (JS_IsMap(value) || JS_IsSet(value)) {
        int is_map = JS_IsMap(value);
        if (writer_remember(writer, value) != 0)
            return -1;
        // The entries first, through the realm's own forEach (which walks the collection's
        // data, no iterator a page could replace), then each one written.
        JSValue entries = JS_NewArray(context);
        JSValue collect = JS_NewCFunctionData(context, clone_collect_entry, 2, is_map, 1, (JSValueConst *)&entries);
        JSValue walked = JS_IsException(collect) ? JS_EXCEPTION : clone_call(context, realm, is_map ? CLONE_MAP_FOR_EACH : CLONE_SET_FOR_EACH, value, 1,
                                                                             (JSValueConst *)&collect);
        JS_FreeValue(context, collect);
        int64_t count = 0;
        int failed = JS_IsException(walked) || JS_GetLength(context, entries, &count) != 0;
        JS_FreeValue(context, walked);
        int step = is_map ? 2 : 1;
        if (!failed) {
            put_u8(writer, is_map ? SERIAL_MAP : SERIAL_SET);
            put_u32(writer, (uint32_t)(count / step));
        }
        int64_t elements = (count / step) * step;
        for (int64_t index = 0; index < elements && !failed; index++) {
            JSValue entry = JS_GetPropertyInt64(context, entries, index);
            failed = write_value(writer, entry, depth + 1) != 0;
            JS_FreeValue(context, entry);
        }
        JS_FreeValue(context, entries);
        return failed ? -1 : 0;
    }
    if (JS_IsError(value)) {
        // The standard's error names keep their constructor; anything else is an Error. The
        // message is an own data property's, as the standard reads it; the stack goes along
        // when it is a string (what the console shows of a worker's error).
        JSValue name = JS_GetPropertyStr(context, value, "name");
        if (JS_IsException(name))
            return -1;
        const char *text = JS_ToCString(context, name);
        JS_FreeValue(context, name);
        if (!text)
            return -1;
        uint8_t kind = 0;
        for (size_t index = 0; index < sizeof clone_error_names / sizeof clone_error_names[0]; index++) {
            if (strcmp(text, clone_error_names[index].name) == 0)
                kind = (uint8_t)index;
        }
        JS_FreeCString(context, text);
        JSAtom message_atom = JS_NewAtom(context, "message");
        JSPropertyDescriptor descriptor;
        int has = JS_GetOwnProperty(context, &descriptor, value, message_atom);
        JS_FreeAtom(context, message_atom);
        if (has < 0)
            return -1;
        JSValue message = JS_UNDEFINED;
        if (has == 1) {
            if (!(descriptor.flags & JS_PROP_GETSET))
                message = JS_DupValue(context, descriptor.value);
            JS_FreeValue(context, descriptor.value);
            JS_FreeValue(context, descriptor.getter);
            JS_FreeValue(context, descriptor.setter);
        }
        JSValue stack = JS_GetPropertyStr(context, value, "stack");
        if (JS_IsException(stack)) {
            JS_FreeValue(context, message);
            return -1;
        }
        int failed = writer_remember(writer, value) != 0;
        if (!failed) {
            put_u8(writer, SERIAL_ERROR);
            put_u8(writer, kind);
            put_u8(writer, has == 1 && !JS_IsUndefined(message));
            if (has == 1 && !JS_IsUndefined(message))
                failed = put_string(writer, message) != 0;
            put_u8(writer, JS_IsString(stack));
            if (!failed && JS_IsString(stack))
                failed = put_string(writer, stack) != 0;
        }
        JS_FreeValue(context, message);
        JS_FreeValue(context, stack);
        return failed ? -1 : 0;
    }
    if (class_id == writer->classes.number || class_id == writer->classes.string || class_id == writer->classes.boolean ||
        class_id == writer->classes.bigint) {
        // A boxed primitive stays boxed (new Number(5) clones to a Number object), its value
        // read through the realm's valueOf, which reads the internal slot (bug hunt m17 F2).
        int intrinsic = class_id == writer->classes.number   ? CLONE_NUMBER_VALUE
                        : class_id == writer->classes.string ? CLONE_STRING_VALUE
                        : class_id == writer->classes.bigint ? CLONE_BIGINT_VALUE
                                                             : CLONE_BOOLEAN_VALUE;
        JSValue primitive = clone_call(context, realm, intrinsic, value, 0, NULL);
        if (JS_IsException(primitive) || writer_remember(writer, value) != 0) {
            JS_FreeValue(context, primitive);
            return -1;
        }
        int failed = 0;
        if (intrinsic == CLONE_BOOLEAN_VALUE) {
            put_u8(writer, SERIAL_BOXED_BOOLEAN);
            put_u8(writer, (uint8_t)JS_ToBool(context, primitive));
        } else if (intrinsic == CLONE_NUMBER_VALUE) {
            double number = 0;
            JS_ToFloat64(context, &number, primitive);
            put_u8(writer, SERIAL_BOXED_NUMBER);
            put_f64(writer, number);
        } else {
            put_u8(writer, intrinsic == CLONE_STRING_VALUE ? SERIAL_BOXED_STRING : SERIAL_BOXED_BIGINT);
            failed = put_string(writer, primitive) != 0;
        }
        JS_FreeValue(context, primitive);
        return failed ? -1 : 0;
    }
    if (class_id == writer->classes.dom_exception && class_id != JS_INVALID_CLASS_ID) {
        // A DOMException is serializable (WebIDL): its name and message, read from its slots.
        JSValue name = clone_call(context, realm, CLONE_DOM_EXCEPTION_NAME, value, 0, NULL);
        JSValue message = JS_IsException(name) ? JS_EXCEPTION : clone_call(context, realm, CLONE_DOM_EXCEPTION_MESSAGE, value, 0, NULL);
        int failed = JS_IsException(message) || writer_remember(writer, value) != 0;
        if (!failed) {
            put_u8(writer, SERIAL_DOM_EXCEPTION);
            failed = put_string(writer, name) != 0 || put_string(writer, message) != 0;
        }
        JS_FreeValue(context, name);
        JS_FreeValue(context, message);
        return failed ? -1 : 0;
    }
    // An ordinary object, whatever its prototype (a class instance, Object.create(...)): the
    // clone is an Object with the own enumerable properties (bug hunt m17 F2: anything whose
    // prototype was not Object.prototype threw). Objects of any other class (DOM wrappers and
    // the engine's exotic objects, SharedArrayBuffer among them) are platform objects.
    if (class_id != writer->classes.object || platform_instance(realm, context, value)) {
        clone_error(context);
        return -1;
    }
    if (writer_remember(writer, value) != 0)
        return -1;
    put_u8(writer, SERIAL_OBJECT);
    return write_properties(writer, value, depth);
}

// The transfer list: ArrayBuffers, each once, none detached. -1 with a DataCloneError pending.
static int check_transfer(JSContext *context, JSValueConst transfer, JSValue **list, uint32_t *count)
{
    *list = NULL;
    *count = 0;
    if (JS_IsUndefined(transfer) || JS_IsNull(transfer))
        return 0;
    int64_t length = 0;
    if (JS_GetLength(context, transfer, &length) != 0)
        return -1;
    if (length < 0 || length > 65536) {
        JS_ThrowRangeError(context, "structured clone: transfer list too long");
        return -1;
    }
    if (length == 0)
        return 0;
    JSValue *items = js_mallocz(context, (size_t)length * sizeof *items);
    if (!items)
        return -1;
    for (int64_t index = 0; index < length; index++) {
        JSValue item = JS_GetPropertyInt64(context, transfer, index);
        items[index] = item;
        *count = (uint32_t)index + 1;
        int problem = 0;
        if (JS_IsException(item)) {
            *list = items;
            return -1;
        }
        if (!JS_IsArrayBuffer(item)) {
            problem = 1;
        } else {
            size_t size;
            if (!JS_GetArrayBuffer(context, &size, item) && JS_HasException(context)) {
                JS_FreeValue(context, JS_GetException(context));
                problem = 1;  // detached
            }
            for (int64_t before = 0; before < index && !problem; before++)
                problem = JS_VALUE_GET_PTR(items[before]) == JS_VALUE_GET_PTR(item);
        }
        if (problem) {
            *list = items;
            JS_ThrowDOMException(context, "DataCloneError", JS_IsArrayBuffer(item) ? "An ArrayBuffer is detached or listed twice for transfer."
                                                                                  : "Only ArrayBuffers can be transferred here.");
            return -1;
        }
    }
    *list = items;
    return 0;
}

uint8_t *js_clone_serialize(JSContext *context, const CloneRealm *realm, JSValueConst value, JSValueConst transfer, size_t *length)
{
    *length = 0;
    JSValue *transfers = NULL;
    uint32_t transfer_count = 0;
    int failed = check_transfer(context, transfer, &transfers, &transfer_count) != 0;
    CloneWriter writer;
    memset(&writer, 0, sizeof writer);
    writer.context = context;
    writer.realm = realm;
    if (!failed) {
        clone_classes(context, realm, &writer.classes);
        failed = write_value(&writer, value, 0) != 0;
        if (!failed && writer.out_of_memory) {
            JS_ThrowOutOfMemory(context);
            failed = 1;
        }
    }
    writer_free(&writer);
    if (!failed) {
        for (uint32_t index = 0; index < transfer_count; index++)
            JS_DetachArrayBuffer(context, transfers[index]);
    }
    for (uint32_t index = 0; index < transfer_count; index++)
        JS_FreeValue(context, transfers[index]);
    js_free(context, transfers);
    if (failed) {
        free(writer.bytes);
        return NULL;
    }
    if (!writer.bytes) {
        writer.bytes = malloc(1);
        if (!writer.bytes) {
            JS_ThrowOutOfMemory(context);
            return NULL;
        }
    }
    *length = writer.length;
    return writer.bytes;
}

typedef struct CloneReader {
    JSContext *context;
    const CloneRealm *realm;
    const uint8_t *at;
    const uint8_t *end;
    JSValue *objects;    // by position; each held until the read ends
    uint32_t count;
    uint32_t capacity;
} CloneReader;

static int take_bytes(CloneReader *reader, void *output, size_t length)
{
    if ((size_t)(reader->end - reader->at) < length)
        return -1;
    memcpy(output, reader->at, length);
    reader->at += length;
    return 0;
}

static JSValue malformed(JSContext *context)
{
    return JS_ThrowDOMException(context, "DataCloneError", "The serialized data is malformed.");
}

static JSValue take_string(CloneReader *reader)
{
    uint32_t length;
    if (take_bytes(reader, &length, 4) != 0 || (size_t)(reader->end - reader->at) < length)
        return malformed(reader->context);
    JSValue text = JS_NewStringLen(reader->context, (const char *)reader->at, length);
    reader->at += length;
    return text;
}

// Reserves the next position (cycles point at an object before it is complete).
static int64_t reader_reserve(CloneReader *reader)
{
    if (reader->count == reader->capacity) {
        uint32_t capacity = reader->capacity ? reader->capacity * 2 : 32;
        JSValue *grown = js_realloc(reader->context, reader->objects, capacity * sizeof *grown);
        if (!grown)
            return -1;
        reader->objects = grown;
        reader->capacity = capacity;
    }
    reader->objects[reader->count] = JS_UNDEFINED;
    return reader->count++;
}

static JSValue read_value(CloneReader *reader, int depth);

static int read_properties(CloneReader *reader, JSValueConst target, int depth)
{
    JSContext *context = reader->context;
    uint32_t count;
    if (take_bytes(reader, &count, 4) != 0) {
        malformed(context);
        return -1;
    }
    for (uint32_t index = 0; index < count; index++) {
        JSValue key = take_string(reader);
        if (JS_IsException(key))
            return -1;
        JSAtom atom = JS_ValueToAtom(context, key);
        JS_FreeValue(context, key);
        if (atom == JS_ATOM_NULL)
            return -1;
        JSValue property = read_value(reader, depth + 1);
        if (JS_IsException(property) || JS_DefinePropertyValue(context, target, atom, property, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(context, atom);
            return -1;
        }
        JS_FreeAtom(context, atom);
    }
    return 0;
}

static JSValue read_value(CloneReader *reader, int depth)
{
    JSContext *context = reader->context;
    const CloneRealm *realm = reader->realm;
    uint8_t tag;
    if (depth > SERIAL_DEPTH_LIMIT + 1 || take_bytes(reader, &tag, 1) != 0)
        return malformed(context);
    switch (tag) {
    case SERIAL_UNDEFINED:
        return JS_UNDEFINED;
    case SERIAL_NULL:
        return JS_NULL;
    case SERIAL_FALSE:
        return JS_FALSE;
    case SERIAL_TRUE:
        return JS_TRUE;
    case SERIAL_INT32: {
        uint32_t value;
        if (take_bytes(reader, &value, 4) != 0)
            return malformed(context);
        return JS_NewInt32(context, (int32_t)value);
    }
    case SERIAL_FLOAT64: {
        double value;
        if (take_bytes(reader, &value, 8) != 0)
            return malformed(context);
        return JS_NewFloat64(context, value);
    }
    case SERIAL_BIGINT: {
        JSValue digits = take_string(reader);
        if (JS_IsException(digits))
            return JS_EXCEPTION;
        JSValue value = clone_call(context, realm, CLONE_BIGINT, JS_UNDEFINED, 1, (JSValueConst *)&digits);
        JS_FreeValue(context, digits);
        return value;
    }
    case SERIAL_STRING:
        return take_string(reader);
    case SERIAL_REFERENCE: {
        uint32_t position;
        if (take_bytes(reader, &position, 4) != 0 || position >= reader->count || JS_IsUndefined(reader->objects[position]))
            return malformed(context);
        return JS_DupValue(context, reader->objects[position]);
    }
    default:
        break;
    }
    int64_t position = reader_reserve(reader);
    if (position < 0)
        return JS_ThrowOutOfMemory(context);
    JSValue made = JS_EXCEPTION;
    switch (tag) {
    case SERIAL_OBJECT:
    case SERIAL_ARRAY: {
        double length = 0;
        if (tag == SERIAL_ARRAY && take_bytes(reader, &length, 8) != 0)
            return malformed(context);
        made = tag == SERIAL_ARRAY ? JS_NewArray(context) : JS_NewObject(context);
        if (JS_IsException(made))
            return made;
        reader->objects[position] = JS_DupValue(context, made);
        if ((tag == SERIAL_ARRAY && JS_SetLength(context, made, (int64_t)length) < 0) || read_properties(reader, made, depth) != 0) {
            JS_FreeValue(context, made);
            return JS_EXCEPTION;
        }
        return made;
    }
    case SERIAL_MAP:
    case SERIAL_SET: {
        uint32_t count;
        if (take_bytes(reader, &count, 4) != 0)
            return malformed(context);
        int is_map = tag == SERIAL_MAP;
        made = clone_construct(context, realm, is_map ? CLONE_MAP : CLONE_SET, 0, NULL);
        if (JS_IsException(made))
            return made;
        reader->objects[position] = JS_DupValue(context, made);
        for (uint32_t index = 0; index < count; index++) {
            JSValue entry[2] = {JS_UNDEFINED, JS_UNDEFINED};
            int failed = 0;
            for (int part = 0; part < (is_map ? 2 : 1) && !failed; part++) {
                entry[part] = read_value(reader, depth + 1);
                failed = JS_IsException(entry[part]);
            }
            if (!failed) {
                JSValue result = clone_call(context, realm, is_map ? CLONE_MAP_SET : CLONE_SET_ADD, made, is_map ? 2 : 1, (JSValueConst *)entry);
                failed = JS_IsException(result);
                JS_FreeValue(context, result);
            }
            JS_FreeValue(context, entry[0]);
            JS_FreeValue(context, entry[1]);
            if (failed) {
                JS_FreeValue(context, made);
                return JS_EXCEPTION;
            }
        }
        return made;
    }
    case SERIAL_DATE: {
        double milliseconds;
        if (take_bytes(reader, &milliseconds, 8) != 0)
            return malformed(context);
        made = JS_NewDate(context, milliseconds);
        break;
    }
    case SERIAL_REGEXP: {
        JSValue parts[2];
        parts[0] = take_string(reader);
        parts[1] = JS_IsException(parts[0]) ? JS_EXCEPTION : take_string(reader);
        if (!JS_IsException(parts[1]))
            made = clone_construct(context, realm, CLONE_REGEXP, 2, (JSValueConst *)parts);
        JS_FreeValue(context, parts[0]);
        JS_FreeValue(context, parts[1]);
        break;
    }
    case SERIAL_ARRAY_BUFFER: {
        uint32_t size;
        if (take_bytes(reader, &size, 4) != 0 || (size_t)(reader->end - reader->at) < size)
            return malformed(context);
        made = JS_NewArrayBufferCopy(context, size ? reader->at : (const uint8_t *)"", size);
        reader->at += size;
        break;
    }
    case SERIAL_VIEW: {
        uint8_t kind;
        if (take_bytes(reader, &kind, 1) != 0)
            return malformed(context);
        JSValue buffer = read_value(reader, depth + 1);
        if (JS_IsException(buffer))
            return buffer;
        double numbers[2];
        if (take_bytes(reader, numbers, 16) != 0 || !JS_IsArrayBuffer(buffer)) {
            JS_FreeValue(context, buffer);
            return malformed(context);
        }
        JSValue arguments[3] = {buffer, JS_NewFloat64(context, numbers[0]), JS_NewFloat64(context, numbers[1])};
        if (kind == SERIAL_DATA_VIEW)
            made = clone_construct(context, realm, CLONE_DATA_VIEW, 3, (JSValueConst *)arguments);
        else
            made = JS_NewTypedArray(context, 3, (JSValueConst *)arguments, (JSTypedArrayEnum)kind);
        JS_FreeValue(context, buffer);
        break;
    }
    case SERIAL_ERROR: {
        uint8_t fields[2];
        if (take_bytes(reader, fields, 2) != 0 || fields[0] >= sizeof clone_error_names / sizeof clone_error_names[0])
            return malformed(context);
        JSValue message = fields[1] ? take_string(reader) : JS_UNDEFINED;
        uint8_t has_stack;
        if (JS_IsException(message) || take_bytes(reader, &has_stack, 1) != 0) {
            JS_FreeValue(context, message);
            return JS_IsException(message) ? message : malformed(context);
        }
        JSValue stack = has_stack ? take_string(reader) : JS_UNDEFINED;
        if (JS_IsException(stack)) {
            JS_FreeValue(context, message);
            return stack;
        }
        int intrinsic = clone_error_names[fields[0]].intrinsic;
        made = fields[1] ? clone_construct(context, realm, intrinsic, 1, (JSValueConst *)&message) : clone_construct(context, realm, intrinsic, 0, NULL);
        JS_FreeValue(context, message);
        if (!JS_IsException(made) && has_stack)
            JS_DefinePropertyValueStr(context, made, "stack", JS_DupValue(context, stack), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_FreeValue(context, stack);
        break;
    }
    case SERIAL_BOXED_NUMBER: {
        double number;
        if (take_bytes(reader, &number, 8) != 0)
            return malformed(context);
        made = JS_ToObject(context, JS_NewFloat64(context, number));
        break;
    }
    case SERIAL_BOXED_BOOLEAN: {
        uint8_t flag;
        if (take_bytes(reader, &flag, 1) != 0)
            return malformed(context);
        made = JS_ToObject(context, flag ? JS_TRUE : JS_FALSE);
        break;
    }
    case SERIAL_BOXED_STRING:
    case SERIAL_BOXED_BIGINT: {
        JSValue primitive = take_string(reader);
        if (JS_IsException(primitive))
            return primitive;
        if (tag == SERIAL_BOXED_BIGINT) {
            JSValue digits = primitive;
            primitive = clone_call(context, realm, CLONE_BIGINT, JS_UNDEFINED, 1, (JSValueConst *)&digits);
            JS_FreeValue(context, digits);
            if (JS_IsException(primitive))
                return primitive;
        }
        made = JS_ToObject(context, primitive);
        JS_FreeValue(context, primitive);
        break;
    }
    case SERIAL_DOM_EXCEPTION: {
        JSValue name = take_string(reader);
        JSValue message = JS_IsException(name) ? JS_EXCEPTION : take_string(reader);
        if (!JS_IsException(message)) {
            JSValue arguments[2] = {message, name};
            made = clone_construct(context, realm, CLONE_DOM_EXCEPTION, 2, (JSValueConst *)arguments);
        }
        JS_FreeValue(context, name);
        JS_FreeValue(context, message);
        break;
    }
    default:
        return malformed(context);
    }
    if (JS_IsException(made))
        return made;
    reader->objects[position] = JS_DupValue(context, made);
    return made;
}

JSValue js_clone_deserialize(JSContext *context, const CloneRealm *realm, const uint8_t *bytes, size_t length)
{
    CloneReader reader;
    memset(&reader, 0, sizeof reader);
    reader.context = context;
    reader.realm = realm;
    reader.at = bytes;
    reader.end = bytes + length;
    JSValue value = read_value(&reader, 0);
    if (!JS_IsException(value) && reader.at != reader.end) {
        JS_FreeValue(context, value);
        value = malformed(context);
    }
    for (uint32_t index = 0; index < reader.count; index++)
        JS_FreeValue(context, reader.objects[index]);
    js_free(context, reader.objects);
    return value;
}

// native.structuredClone(value, transfer): the prelude's structuredClone calls it; both halves in
// this realm.
JSValue js_native_structured_clone(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    CloneRealm *realm = js_clone_realm_of(context);
    size_t length = 0;
    uint8_t *bytes = js_clone_serialize(context, realm, argument_count > 0 ? arguments[0] : JS_UNDEFINED,
                                        argument_count > 1 ? arguments[1] : JS_UNDEFINED, &length);
    if (!bytes)
        return JS_EXCEPTION;
    JSValue result = js_clone_deserialize(context, realm, bytes, length);
    free(bytes);
    return result;
}

// native.ws(operation, id, text, more, bytes) (#193): the WebSocket interface's way to the core. OPEN
// (text: the ws(s) URL, more: the offered protocols joined by ", ") returns the socket's id; the
// others take it (TEXT, BINARY: bytes is the message; CLOSE: text is the code in decimal or "",
// more the reason). Queued like a request; browser_tab.c poll_net hands them to browser_ws.c.
static JSValue native_ws(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    int32_t operation;
    uint32_t id = 0;
    if (!page || argument_count < 5 || JS_ToInt32(context, &operation, arguments[0]) != 0 || JS_ToUint32(context, &id, arguments[1]) != 0)
        return JS_ThrowTypeError(context, "ws: bad arguments");
    if (operation < NET_WS_OPEN || operation > NET_WS_CLOSE)
        return JS_ThrowTypeError(context, "ws: bad operation");
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    NetRequest *request = &page->net_requests[page->net_request_count];
    memset(request, 0, sizeof *request);
    request->kind = NET_REQUEST_WEBSOCKET;
    request->operation = (uint8_t)operation;
    request->url = argument_bytes(page, context, arguments[2], &request->url_length);
    request->headers = argument_bytes(page, context, arguments[3], &request->headers_length);
    request->body = argument_bytes(page, context, arguments[4], &request->body_length);
    if (operation == NET_WS_OPEN) {
        JsPage *top = page;
        while (top->parent)
            top = top->parent;
        id = ++top->next_net_id;
    }
    request->id = id;
    page->net_request_count++;
    page->requests.wants_frame = 1;
    return JS_NewUint32(context, id);
}

// native.netCancel(id): the shell stops a streamed request (EventSource.close()).
static JSValue native_net_cancel(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    uint32_t id;
    if (!page || argument_count < 1 || JS_ToUint32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    NetRequest *request = &page->net_requests[page->net_request_count++];
    memset(request, 0, sizeof *request);
    request->id = id;
    request->cancel = 1;
    page->requests.wants_frame = 1;
    return JS_UNDEFINED;
}

// #112: script refused the answer to request id (CORS): a note for the network log, queued like a
// cancel and carrying nothing else.
static JSValue native_net_note(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    uint32_t id;
    if (!page || argument_count < 1 || JS_ToUint32(context, &id, arguments[0]) != 0)
        return JS_UNDEFINED;
    if (page->net_request_count == page->net_request_capacity) {
        uint32_t capacity = page->net_request_capacity ? page->net_request_capacity * 2 : 8;
        NetRequest *grown = arena_resize(page->document->arena, page->net_requests, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_UNDEFINED;
        page->net_requests = grown;
        page->net_request_capacity = capacity;
    }
    NetRequest *request = &page->net_requests[page->net_request_count++];
    memset(request, 0, sizeof *request);
    request->id = id;
    request->note = 1;
    page->requests.wants_frame = 1;
    return JS_UNDEFINED;
}

void js_tab_navigation_timing(JsTab *tab, int64_t times[3])
{
    memcpy(times, tab->navigation_timing, sizeof tab->navigation_timing);
}

void js_tab_set_navigation_timing(JsTab *tab, int64_t fetch_start, int64_t response_start, int64_t response_end)
{
    tab->navigation_timing[0] = fetch_start;
    tab->navigation_timing[1] = response_start;
    tab->navigation_timing[2] = response_end;
}

void js_tab_set_server_timing(JsTab *tab, const char *value, size_t length)
{
    if (length >= sizeof tab->navigation_server_timing)
        length = sizeof tab->navigation_server_timing - 1;
    if (length)
        memcpy(tab->navigation_server_timing, value, length);
    tab->navigation_server_timing_length = (uint32_t)length;
}

// native.serverTiming() -> the top page's Server-Timing header value, "" for none and for a
// frame (the tab's copy is the top document's; a frame's own headers are not kept).
static JSValue native_server_timing(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page || page->parent)
        return JS_NewStringLen(context, "", 0);
    return JS_NewStringLen(context, page->tab->navigation_server_timing, page->tab->navigation_server_timing_length);
}

// native.timing() -> [fetchStart, responseStart, responseEnd, page start] in wall clock ms
// (the first three 0 when the shell did not say).
static JSValue native_timing(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    JSValue array = JS_NewArray(context);
    if (!page || JS_IsException(array))
        return array;
    int64_t page_start = js_wall_clock_ms() - (js_process_now(page->tab->process) - page->start_ms);
    for (int index = 0; index < 3; index++)
        JS_SetPropertyUint32(context, array, (uint32_t)index, JS_NewFloat64(context, (double)page->tab->navigation_timing[index]));
    JS_SetPropertyUint32(context, array, 3, JS_NewFloat64(context, (double)page_start));
    return array;
}

// native.random(typedArray): fills its bytes from the platform's CSPRNG (arc4random_buf:
// bionic has it on every Android version, glibc since 2.36). crypto.getRandomValues checks
// the type and the 64 KB quota in the prelude.
JSValue js_native_random(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "a typed array is required");
    size_t offset;
    size_t length;
    size_t element_size;
    JSValue buffer = JS_GetTypedArrayBuffer(context, arguments[0], &offset, &length, &element_size);
    if (JS_IsException(buffer))
        return buffer;
    size_t size;
    uint8_t *bytes = JS_GetArrayBuffer(context, &size, buffer);
    JS_FreeValue(context, buffer);
    if (!bytes || offset > size || length > size - offset)
        return JS_ThrowTypeError(context, "detached buffer");
    os_random_bytes(bytes + offset, length);
    return JS_DupValue(context, arguments[0]);
}

// ---- crypto.subtle's natives (#148): src/js/webcrypto.js checks every argument and hands these
// Uint8Arrays it made itself; the arithmetic is src/c/webcrypto.c. Shared with workers.

// The bytes a Uint8Array (or any typed array) views, or NULL with a TypeError pending.
static const uint8_t *crypto_bytes(JSContext *context, JSValueConst value, size_t *length)
{
    size_t offset;
    size_t element_size;
    JSValue buffer = JS_GetTypedArrayBuffer(context, value, &offset, length, &element_size);
    if (JS_IsException(buffer))
        return NULL;
    size_t size;
    uint8_t *bytes = JS_GetArrayBuffer(context, &size, buffer);
    JS_FreeValue(context, buffer);
    if (!bytes || offset > size || *length > size - offset) {
        JS_ThrowTypeError(context, "detached buffer");
        return NULL;
    }
    return bytes + offset;
}

// native.cryptoDigest(hash index, bytes) -> ArrayBuffer
JSValue js_native_crypto_digest(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    uint32_t hash;
    size_t length;
    if (argument_count < 2 || JS_ToUint32(context, &hash, arguments[0]) != 0 || hash > WEBCRYPTO_SHA512)
        return JS_ThrowTypeError(context, "cryptoDigest: a hash index and bytes are required");
    const uint8_t *data = crypto_bytes(context, arguments[1], &length);
    if (!data)
        return JS_EXCEPTION;
    uint8_t out[WEBCRYPTO_HASH_MAXIMUM_BYTES];
    webcrypto_digest((WebCryptoHash)hash, data, length, out);
    return JS_NewArrayBufferCopy(context, out, webcrypto_hash_bytes((WebCryptoHash)hash));
}

// native.cryptoHmac(hash index, key bytes, data bytes) -> ArrayBuffer
JSValue js_native_crypto_hmac(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    uint32_t hash;
    size_t key_length;
    size_t length;
    if (argument_count < 3 || JS_ToUint32(context, &hash, arguments[0]) != 0 || hash > WEBCRYPTO_SHA512)
        return JS_ThrowTypeError(context, "cryptoHmac: a hash index, a key and bytes are required");
    const uint8_t *key = crypto_bytes(context, arguments[1], &key_length);
    if (!key)
        return JS_EXCEPTION;
    const uint8_t *data = crypto_bytes(context, arguments[2], &length);
    if (!data)
        return JS_EXCEPTION;
    uint8_t out[WEBCRYPTO_HASH_MAXIMUM_BYTES];
    webcrypto_hmac((WebCryptoHash)hash, key, key_length, data, length, out);
    return JS_NewArrayBufferCopy(context, out, webcrypto_hash_bytes((WebCryptoHash)hash));
}

// native.cryptoAesGcm(encrypting, key, iv, additional data, data, tag bytes) -> ArrayBuffer, or
// null when decryption's tag does not match (or the sizes are refused).
JSValue js_native_crypto_aes_gcm(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 6)
        return JS_ThrowTypeError(context, "cryptoAesGcm: six arguments are required");
    int encrypting = JS_ToBool(context, arguments[0]);
    uint32_t tag_length;
    if (JS_ToUint32(context, &tag_length, arguments[5]) != 0)
        return JS_EXCEPTION;
    size_t key_length;
    size_t iv_length;
    size_t additional_length;
    size_t length;
    const uint8_t *key = crypto_bytes(context, arguments[1], &key_length);
    if (!key)
        return JS_EXCEPTION;
    const uint8_t *iv = crypto_bytes(context, arguments[2], &iv_length);
    if (!iv)
        return JS_EXCEPTION;
    const uint8_t *additional = crypto_bytes(context, arguments[3], &additional_length);
    if (!additional)
        return JS_EXCEPTION;
    const uint8_t *data = crypto_bytes(context, arguments[4], &length);
    if (!data)
        return JS_EXCEPTION;
    if (!encrypting && length < tag_length)
        return JS_NULL;
    size_t out_length = encrypting ? length + tag_length : length - tag_length;
    uint8_t *out = js_malloc(context, out_length + 16);
    if (!out)
        return JS_EXCEPTION;
    int status = encrypting ? webcrypto_aes_gcm_encrypt(key, key_length, iv, iv_length, additional, additional_length, data, length, tag_length, out)
                            : webcrypto_aes_gcm_decrypt(key, key_length, iv, iv_length, additional, additional_length, data, length, tag_length, out);
    JSValue result = status == 0 ? JS_NewArrayBufferCopy(context, out, out_length) : JS_NULL;
    js_free(context, out);
    return result;
}

// native.cryptoP256(operation, a, b):
//   0: a = private scalar -> its public point (ArrayBuffer, 65 bytes), or null when a is not in [1, n-1]
//   1: a = public point   -> whether it is on the curve
//   2: a = private scalar, b = peer's public point -> the shared X (ArrayBuffer, 32 bytes) or null
JSValue js_native_crypto_p256(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    uint32_t operation;
    size_t a_length;
    if (argument_count < 2 || JS_ToUint32(context, &operation, arguments[0]) != 0)
        return JS_ThrowTypeError(context, "cryptoP256: an operation and bytes are required");
    const uint8_t *a = crypto_bytes(context, arguments[1], &a_length);
    if (!a)
        return JS_EXCEPTION;
    if (operation == 0) {
        uint8_t point[65];
        if (a_length != 32 || webcrypto_p256_public_key(a, point) != 0)
            return JS_NULL;
        return JS_NewArrayBufferCopy(context, point, sizeof point);
    }
    if (operation == 1)
        return JS_NewBool(context, a_length == 65 && webcrypto_p256_check_public(a) == 0);
    size_t b_length;
    if (operation != 2 || argument_count < 3)
        return JS_ThrowTypeError(context, "cryptoP256: unknown operation");
    const uint8_t *b = crypto_bytes(context, arguments[2], &b_length);
    if (!b)
        return JS_EXCEPTION;
    uint8_t shared[32];
    if (a_length != 32 || b_length != 65 || webcrypto_p256_ecdh(a, b, shared) != 0)
        return JS_NULL;
    return JS_NewArrayBufferCopy(context, shared, sizeof shared);
}

static JSValue native_cookie(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || !page->url || !page->tab->process->cookies_ready)
        return JS_NewString(context, "");
    CookieJar *jar = &page->tab->process->cookies;
    // url is page-arena text without a terminator.
    char url[4096];
    size_t url_length = page->url_length < sizeof url - 1 ? page->url_length : sizeof url - 1;
    memcpy(url, page->url, url_length);
    url[url_length] = 0;
    if (argument_count >= 1 && !JS_IsUndefined(arguments[0])) {
        size_t length;
        const char *text = JS_ToCStringLen(context, &length, arguments[0]);
        if (!text)
            return JS_EXCEPTION;
        cookie_store(jar, url, NULL, text, length, COOKIE_FROM_SCRIPT, js_wall_clock_ms());
        JS_FreeCString(context, text);
        return JS_UNDEFINED;
    }
    char header[8192];
    size_t length = cookie_header(jar, url, NULL, COOKIE_FROM_SCRIPT, js_wall_clock_ms(), header, sizeof header);
    return JS_NewStringLen(context, header, length < sizeof header ? length : sizeof header - 1);
}

// ---- storage -----------------------------------------------------------------------------

static int same(const char *bytes, uint32_t length, const char *other, size_t other_length)
{
    return length == other_length && memcmp(bytes, other, length) == 0;
}

static char *storage_copy(StorageArea *area, const char *bytes, size_t length)
{
    char *copy = arena_alloc(area->arena, length ? length : 1);
    if (copy && length)
        memcpy(copy, bytes, length);
    return copy;
}

static void storage_entry_release(StorageArea *area, StorageEntry *entry)
{
    arena_release(area->arena, entry->origin);
    arena_release(area->arena, entry->key);
    arena_release(area->arena, entry->value);
}

// Returns -1 with a QuotaExceededError thrown when the origin would pass its quota, -2 out
// of memory, 0 otherwise.
static int storage_set(StorageArea *area, const char *origin, size_t origin_length, const char *key, size_t key_length, const char *value,
                       size_t value_length)
{
    if (!area->arena) {
        area->arena = arena_create(16 * 1024);
        if (!area->arena)
            return -2;
    }
    size_t used = key_length + value_length;
    StorageEntry *existing = NULL;
    for (uint32_t index = 0; index < area->count; index++) {
        StorageEntry *entry = &area->entries[index];
        if (!same(entry->origin, entry->origin_length, origin, origin_length))
            continue;
        if (same(entry->key, entry->key_length, key, key_length))
            existing = entry;
        else
            used += entry->key_length + entry->value_length;
    }
    if (used > STORAGE_ORIGIN_QUOTA)
        return -1;
    char *value_copy = storage_copy(area, value, value_length);
    if (!value_copy)
        return -2;
    if (existing) {
        arena_release(area->arena, existing->value);
        existing->value = value_copy;
        existing->value_length = (uint32_t)value_length;
        return 0;
    }
    if (area->count == area->capacity) {
        uint32_t capacity = area->capacity ? area->capacity * 2 : 16;
        StorageEntry *grown = arena_resize(area->arena, area->entries, (size_t)capacity * sizeof *grown);
        if (!grown) {
            arena_release(area->arena, value_copy);
            return -2;
        }
        area->entries = grown;
        area->capacity = capacity;
    }
    StorageEntry *entry = &area->entries[area->count];
    entry->origin = storage_copy(area, origin, origin_length);
    entry->key = storage_copy(area, key, key_length);
    entry->value = value_copy;
    if (!entry->origin || !entry->key) {
        storage_entry_release(area, entry);
        return -2;
    }
    entry->origin_length = (uint32_t)origin_length;
    entry->key_length = (uint32_t)key_length;
    entry->value_length = (uint32_t)value_length;
    area->count++;
    return 0;
}

static void storage_remove_at(StorageArea *area, uint32_t index)
{
    storage_entry_release(area, &area->entries[index]);
    // Order is insertion order (what key(n) walks), so shift rather than swap.
    memmove(&area->entries[index], &area->entries[index + 1], (size_t)(area->count - index - 1) * sizeof area->entries[0]);
    area->count--;
}

static JSValue native_storage(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || argument_count < 5)
        return JS_UNDEFINED;
    int32_t which;
    int32_t operation;
    if (JS_ToInt32(context, &which, arguments[0]) || JS_ToInt32(context, &operation, arguments[1]))
        return JS_EXCEPTION;
    StorageArea *area = which == 0 ? &page->tab->process->local_storage : &page->tab->session_storage;
    size_t origin_length;
    size_t key_length;
    size_t value_length;
    const char *origin = JS_ToCStringLen(context, &origin_length, arguments[2]);
    const char *key = JS_ToCStringLen(context, &key_length, arguments[3]);
    const char *value = JS_ToCStringLen(context, &value_length, arguments[4]);
    JSValue result = JS_UNDEFINED;
    if (!origin || !key || !value) {
        result = JS_EXCEPTION;
        goto done;
    }
    switch (operation) {
    case STORAGE_GET:
        result = JS_NULL;
        for (uint32_t index = 0; index < area->count; index++) {
            StorageEntry *entry = &area->entries[index];
            if (same(entry->origin, entry->origin_length, origin, origin_length) && same(entry->key, entry->key_length, key, key_length)) {
                result = JS_NewStringLen(context, entry->value, entry->value_length);
                break;
            }
        }
        break;
    case STORAGE_SET: {
        int status = storage_set(area, origin, origin_length, key, key_length, value, value_length);
        if (status == -1) {
            JSValue error = JS_NewError(context);
            JS_DefinePropertyValueStr(context, error, "name", JS_NewString(context, "QuotaExceededError"), JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(context, error, "message", JS_NewString(context, "storage quota (5 MB per origin) exceeded"),
                                      JS_PROP_C_W_E);
            result = JS_Throw(context, error);
        } else if (status == -2) {
            result = JS_ThrowOutOfMemory(context);
        }
        break;
    }
    case STORAGE_REMOVE:
        for (uint32_t index = 0; index < area->count; index++) {
            StorageEntry *entry = &area->entries[index];
            if (same(entry->origin, entry->origin_length, origin, origin_length) && same(entry->key, entry->key_length, key, key_length)) {
                storage_remove_at(area, index);
                break;
            }
        }
        break;
    case STORAGE_CLEAR:
        for (uint32_t index = area->count; index-- > 0;) {
            StorageEntry *entry = &area->entries[index];
            if (same(entry->origin, entry->origin_length, origin, origin_length))
                storage_remove_at(area, index);
        }
        break;
    case STORAGE_KEY: {
        long wanted = strtol(key, NULL, 10);
        long seen = 0;
        result = JS_NULL;
        for (uint32_t index = 0; index < area->count; index++) {
            StorageEntry *entry = &area->entries[index];
            if (!same(entry->origin, entry->origin_length, origin, origin_length))
                continue;
            if (seen++ == wanted) {
                result = JS_NewStringLen(context, entry->key, entry->key_length);
                break;
            }
        }
        break;
    }
    case STORAGE_LENGTH: {
        uint32_t count = 0;
        for (uint32_t index = 0; index < area->count; index++)
            count += same(area->entries[index].origin, area->entries[index].origin_length, origin, origin_length);
        result = JS_NewUint32(context, count);
        break;
    }
    case STORAGE_USAGE: {
        // The same bytes storage_set weighs against STORAGE_ORIGIN_QUOTA: key plus value.
        double bytes = 0;
        for (uint32_t index = 0; index < area->count; index++) {
            const StorageEntry *entry = &area->entries[index];
            if (same(entry->origin, entry->origin_length, origin, origin_length))
                bytes += (double)entry->key_length + (double)entry->value_length;
        }
        result = JS_NewFloat64(context, bytes);
        break;
    }
    default:
        break;
    }
done:
    JS_FreeCString(context, origin);
    JS_FreeCString(context, key);
    JS_FreeCString(context, value);
    return result;
}

// ---- the other natives --------------------------------------------------------------------

static JsPage *page_of(JSContext *context)
{
    return JS_GetContextOpaque(context);
}

static JSValue native_url(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page || !page->url)
        return JS_NewString(context, "about:blank");
    return JS_NewStringLen(context, page->url, page->url_length);
}

static int set_page_url(JsPage *page, const char *url, size_t length)
{
    char *copy = arena_alloc(page->document->arena, length + 1);
    if (!copy)
        return -1;
    memcpy(copy, url, length);
    copy[length] = 0;
    if (page->url)
        arena_release(page->document->arena, page->url);
    page->url = copy;
    page->url_length = length;
    return 0;
}

static JSValue native_set_url(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    size_t length;
    const char *url = JS_ToCStringLen(context, &length, arguments[0]);
    if (!url)
        return JS_EXCEPTION;
    int status = set_page_url(page, url, length);
    JS_FreeCString(context, url);
    return status == 0 ? JS_UNDEFINED : JS_ThrowOutOfMemory(context);
}

// A request string kept in the page arena until the shell takes it (newest wins).
static int keep_request_string(JsPage *page, char **slot, size_t *slot_length, JSContext *context, JSValueConst value)
{
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, value);
    if (!text)
        return -1;
    char *copy = arena_alloc(page->document->arena, length + 1);
    if (copy) {
        memcpy(copy, text, length);
        copy[length] = 0;
        if (*slot)
            arena_release(page->document->arena, *slot);
        *slot = copy;
        *slot_length = length;
    }
    JS_FreeCString(context, text);
    return copy ? 0 : -1;
}

static JSValue native_request(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 4)
        return JS_UNDEFINED;
    int32_t kind;
    double first;
    double second;
    if (JS_ToInt32(context, &kind, arguments[0]) || JS_ToFloat64(context, &first, arguments[2]) ||
        JS_ToFloat64(context, &second, arguments[3]))
        return JS_EXCEPTION;
    JsPageRequests *requests = &page->requests;
    switch (kind) {
    case REQUEST_NAVIGATE:
        if (keep_request_string(page, &requests->navigate_url, &requests->navigate_url_length, context, arguments[1]) != 0)
            return JS_EXCEPTION;
        requests->navigate_replace = first != 0;
        break;
    case REQUEST_HISTORY_PUSH:
    case REQUEST_HISTORY_REPLACE: {
        // Several changes before the shell looks collapse into one: the newest URL, and a
        // push if any of them was one.
        int pending_push = requests->history_url && !requests->history_replace;
        if (keep_request_string(page, &requests->history_url, &requests->history_url_length, context, arguments[1]) != 0)
            return JS_EXCEPTION;
        requests->history_replace = kind == REQUEST_HISTORY_REPLACE && !pending_push;
        break;
    }
    case REQUEST_HISTORY_GO:
        requests->has_history_delta = 1;
        requests->history_delta += (int)first;
        break;
    case REQUEST_RELOAD:
        requests->reload = 1;
        break;
    case REQUEST_SCROLL:
        requests->has_scroll = 1;
        requests->scroll_x = (float)first;
        requests->scroll_y = (float)second;
        break;
    case REQUEST_FRAME:
        requests->wants_frame = 1;
        break;
    case REQUEST_OPEN: {
        // window.open's new tab: only with transient activation, which this consumes (HTML's
        // popup rule), so one tap opens at most one tab. Otherwise blocked; the console says so.
        int64_t now = js_monotonic_ms();
        int activated = page->activation_ms > 0 && now - page->activation_ms <= TRANSIENT_ACTIVATION_MS;
        if (!activated) {
            static const char blocked[] = "[popup blocked: window.open without a tap]\n";
            js_console_append(page->tab, blocked, sizeof blocked - 1);
            return JS_FALSE;
        }
        page->activation_ms = 0;
        if (keep_request_string(page, &requests->open_url, &requests->open_url_length, context, arguments[1]) != 0)
            return JS_EXCEPTION;
        return JS_TRUE;
    }
    default:
        break;
    }
    return JS_UNDEFINED;
}

// native.download(name, type, bytes): <a download> on a blob: URL (prelude). Copies kept
// in the page arena until the shell takes them (js_tab_take_requests).
static JSValue native_download(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 3)
        return JS_UNDEFINED;
    JsPageRequests *requests = &page->requests;
    if (keep_request_string(page, &requests->download_name, &requests->download_name_length, context, arguments[0]) != 0 ||
        keep_request_string(page, &requests->download_type, &requests->download_type_length, context, arguments[1]) != 0)
        return JS_EXCEPTION;
    size_t length = 0;
    uint8_t *bytes = JS_GetUint8Array(context, &length, arguments[2]);
    if (!bytes)
        return JS_EXCEPTION;
    char *copy = arena_alloc(page->document->arena, length + 1);
    if (!copy)
        return JS_ThrowOutOfMemory(context);
    memcpy(copy, bytes, length);
    copy[length] = 0;
    if (requests->download_bytes)
        arena_release(page->document->arena, requests->download_bytes);
    requests->download_bytes = copy;
    requests->download_length = length;
    requests->has_download = 1;
    return JS_UNDEFINED;
}

// native.clipboardWrite(text): execCommand('copy') and navigator.clipboard.writeText (#133).
// Kept in the page arena until the shell takes it; the newest text wins.
static JSValue native_clipboard_write(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    JsPageRequests *requests = &page->requests;
    if (keep_request_string(page, &requests->clipboard_text, &requests->clipboard_text_length, context, arguments[0]) != 0)
        return JS_EXCEPTION;
    requests->has_clipboard = 1;
    return JS_UNDEFINED;
}

// native.createDocument(kind, title): a document made by script (m10), as a new page in
// this realm (js_document_page_create). kind 0: empty (new Document(), createDocument);
// 1: createHTMLDocument (doctype, html, head, title when title is a string, body).
static JSValue native_create_document(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    int32_t kind = 0;
    if (!page || argument_count < 1 || JS_ToInt32(context, &kind, arguments[0]))
        return JS_EXCEPTION;
    Document *document;
    if (kind == 1) {
        document = html_parse("<!DOCTYPE html><html><head></head><body></body></html>", 54);
        if (document && argument_count > 1 && JS_IsString(arguments[1])) {
            size_t length;
            const char *title = JS_ToCStringLen(context, &length, arguments[1]);
            uint32_t head = document_find_first(document, TAG_HEAD);
            uint32_t element = document_add_node(document, NODE_ELEMENT, TAG_TITLE, NULL, 0);
            if (title && head != NODE_NONE && element != NODE_NONE) {
                document_append_child(document, head, element);
                if (length > 0)
                    document_append_child(document, element, document_add_node(document, NODE_TEXT, TAG_UNKNOWN, title, length));
            }
            JS_FreeCString(context, title);
        }
    } else {
        document = document_create();
    }
    if (!document)
        return JS_ThrowOutOfMemory(context);
    JsPage *made = js_document_page_create(page, document);
    if (!made)
        return JS_ThrowOutOfMemory(context);
    return js_dom_wrap(made, DOCUMENT_NODE_INDEX);
}

// native.cloneDocument(document, deep): a new script-made document with copies of the
// document's children (cloneNode on a document).
static JSValue native_clone_document(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 2)
        return JS_EXCEPTION;
    JsPage *source = js_dom_page_of_node(page, arguments[0]);
    if (!source)
        return JS_ThrowTypeError(context, "not a document");
    Document *document = document_create();
    if (!document)
        return JS_ThrowOutOfMemory(context);
    JsPage *made = js_document_page_create(page, document);
    if (!made)
        return JS_ThrowOutOfMemory(context);
    if (JS_ToBool(context, arguments[1])) {
        const Document *from = source->document;
        for (uint32_t child = from->nodes[DOCUMENT_NODE_INDEX].first_child; child != NODE_NONE; child = from->nodes[child].next_sibling) {
            uint32_t count;
            uint32_t copy = document_import_subtree(document, from, child, NULL, 0, &count);
            if (copy == NODE_NONE)
                return JS_ThrowOutOfMemory(context);
            document_append_child(document, DOCUMENT_NODE_INDEX, copy);
        }
    }
    document->quirks_mode = source->document->quirks_mode;
    return js_dom_wrap(made, DOCUMENT_NODE_INDEX);
}

// native.createDocumentType(name): a detached doctype node in this document.
static JSValue native_create_document_type(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_EXCEPTION;
    size_t length;
    const char *name = JS_ToCStringLen(context, &length, arguments[0]);
    if (!name)
        return JS_EXCEPTION;
    uint32_t node = document_add_node(page->document, NODE_DOCTYPE, TAG_UNKNOWN, name, length);
    JS_FreeCString(context, name);
    if (node == NODE_NONE)
        return JS_ThrowOutOfMemory(context);
    return js_dom_wrap(page, node);
}

static JSValue native_now(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page)
        return JS_NewFloat64(context, 0);
    return JS_NewFloat64(context, js_process_now_precise(page->tab->process) - (double)page->start_ms);
}

static JSValue native_viewport(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    JSValue array = JS_NewArray(context);
    for (uint32_t index = 0; index < 4 && !JS_IsException(array); index++)
    {
        // A frame's viewport is its iframe's box, never scrolled (scrolling="no" is all the
        // frames that matter here use).
        double value = 0;
        if (page && page->parent)
            value = index < 2 ? page->frame_size[index] : 0;
        else if (page)
            value = page->tab->viewport[index];
        JS_SetPropertyUint32(context, array, index, JS_NewFloat64(context, value));
    }
    return array;
}

static JSValue native_history_length(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    return JS_NewInt32(context, page && page->tab->history_length > 0 ? page->tab->history_length : 1);
}

static JSValue native_current_script(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page || page->current_script == NODE_NONE)
        return JS_NULL;
    return js_dom_wrap(page, page->current_script);
}

// native.treeGeneration(document): Document.layout_generation, which moves on every tree or
// attribute change in that document. The prelude's live collections (getElementsByClassName,
// getElementsByTagName) query again only when it has moved. NaN when the argument is not a
// live document: the caller then always queries.
static JSValue native_tree_generation(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    JsPage *owner = page && argument_count > 0 ? js_dom_page_of_node(page, arguments[0]) : NULL;
    if (!owner || !owner->document)
        return JS_NewFloat64(context, NAN);
    return JS_NewUint32(context, owner->document->layout_generation);
}

// The node behind a DOM wrapper, or NODE_NONE for anything else (no exception).
static uint32_t node_argument(JSContext *context, JsPage *page, JSValueConst value)
{
    (void)context;
    return js_dom_node_of(page, value);
}

// native.defineSheet(id, text): a constructed stylesheet's text for this page's style set.
static JSValue native_define_sheet(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    uint32_t id = 0;
    if (!page || argument_count < 2 || JS_ToUint32(context, &id, arguments[0]) < 0)
        return JS_UNDEFINED;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[1]);
    if (!text)
        return JS_EXCEPTION;
    style_define_sheet(page->document, id, text, length);
    JS_FreeCString(context, text);
    page->dirty = 1;
    return JS_UNDEFINED;
}

// native.adoptSheets(documentOrShadowRoot, [ids]): the sheets that tree scope adopts.
static JSValue native_adopt_sheets(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 2)
        return JS_UNDEFINED;
    uint32_t scope = node_argument(context, page, arguments[0]);
    if (scope == NODE_NONE)
        return JS_UNDEFINED;
    uint32_t ids[16];
    uint32_t count = 0;
    JSValue length_value = JS_GetPropertyStr(context, arguments[1], "length");
    uint32_t length = 0;
    JS_ToUint32(context, &length, length_value);
    JS_FreeValue(context, length_value);
    for (uint32_t index = 0; index < length && count < 16; index++) {
        JSValue item = JS_GetPropertyUint32(context, arguments[1], index);
        uint32_t id = 0;
        if (JS_ToUint32(context, &id, item) == 0 && id != 0)
            ids[count++] = id;
        JS_FreeValue(context, item);
    }
    style_adopt_sheets(page->document, scope, ids, count);
    page->dirty = 1;
    return JS_UNDEFINED;
}

// native.shadowRoot(host): the host's shadow root, closed ones too (custom element
// reactions walk into them); null when it has none.
static JSValue native_shadow_root(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_NULL;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return JS_NULL;
    return js_dom_wrap(page, document_shadow_root(page->document, node));
}

// A script-inserted <script> was connected (js_dom.c run_inserted_scripts): hooks.script
// Inserted decides whether and how it runs, and clears its pending flag through
// native.scriptStarted when it does.
void js_web_script_inserted(JsPage *page, uint32_t node)
{
    JSContext *context = page->context;
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "scriptInserted");
    if (JS_IsFunction(context, hook)) {
        JSValue element = js_dom_wrap(page, node);
        JSValue result = JS_Call(context, hook, JS_UNDEFINED, 1, (JSValueConst *)&element);
        if (JS_IsException(result))
            js_report_exception(page, "Uncaught ");
        JS_FreeValue(context, result);
        JS_FreeValue(context, element);
    }
    JS_FreeValue(context, hook);
}

// native.scriptStarted(script): its pending flag goes (it will not run again on a move).
static JSValue native_script_started(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node != NODE_NONE)
        page->document->nodes[node].flags &= (uint8_t)~NODE_FLAG_SCRIPT_PENDING;
    return JS_UNDEFINED;
}

// native.setElementSheet(link, cssText): a script-inserted stylesheet link's text arrived.
static JSValue native_set_element_sheet(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 2)
        return JS_UNDEFINED;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return JS_UNDEFINED;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[1]);
    if (!text)
        return JS_EXCEPTION;
    style_set_element_sheet(page->document, node, text, length);
    JS_FreeCString(context, text);
    page->dirty = 1;
    return JS_UNDEFINED;
}

// native.setCurrentScript(script or null): document.currentScript while the prelude runs
// a script-inserted classic script.
static JSValue native_set_current_script(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page)
        return JS_UNDEFINED;
    uint32_t node = argument_count > 0 && !JS_IsNull(arguments[0]) ? node_argument(context, page, arguments[0]) : NODE_NONE;
    page->current_script = node;
    return JS_UNDEFINED;
}

// native.requestImage(img): a detached image's src was set; load it (image.h).
static JSValue native_request_image(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return JS_UNDEFINED;
    float width = page->tab->layout_width > 0 ? page->tab->layout_width : page->tab->viewport[0];
    if (image_collect_detached(page->document, node, width))
        page->dirty = 1;  // the shell asks for images after a layout
    return JS_UNDEFINED;
}

// native.imageState(img): [complete, naturalWidth, naturalHeight, undecodable] for
// HTMLImageElement's getters and decode(); undecodable: loaded with its size, but its pixel
// data does not decode (decode() rejects). complete: no source, or the fetch has settled (decoded, shown, evicted after
// showing, or broken). An <img> not collected yet (detached, or before the first layout)
// with a source is still loading.
static JSValue native_image_state(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    JSValue state = JS_NewArray(context);
    if (!page || argument_count < 1 || JS_IsException(state))
        return state;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return state;
    const PageImage *image = image_for_node(page->document, node);
    int complete;
    uint32_t width = 0;
    uint32_t height = 0;
    int undecodable = 0;
    if (image) {
        undecodable = image->state == IMAGE_UNDECODABLE;
        complete = image->state != IMAGE_IDLE && image->state != IMAGE_LOADING;
        if (image->state != IMAGE_BROKEN) {
            width = image->natural_width;
            height = image->natural_height;
        }
    } else {
        size_t src_length = 0;
        size_t srcset_length = 0;
        const char *src = document_attribute(page->document, node, "src", &src_length);
        const char *srcset = document_attribute(page->document, node, "srcset", &srcset_length);
        complete = (!src || src_length == 0) && (!srcset || srcset_length == 0);
    }
    JS_SetPropertyUint32(context, state, 0, JS_NewBool(context, complete));
    JS_SetPropertyUint32(context, state, 1, JS_NewUint32(context, width));
    JS_SetPropertyUint32(context, state, 2, JS_NewUint32(context, height));
    JS_SetPropertyUint32(context, state, 3, JS_NewBool(context, undecodable));
    return state;
}

// native.shadowHosts(root): the shadow hosts in root's tree (not inside shadow trees under
// it), in no particular order. Custom element upgrades merge them into tree order to walk
// the shadow-including tree; a page has tens to hundreds of hosts, so the list is short.
static JSValue native_shadow_hosts(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    JSValue list = JS_NewArray(context);
    if (!page || argument_count < 1 || JS_IsException(list))
        return list;
    uint32_t root = node_argument(context, page, arguments[0]);
    if (root == NODE_NONE)
        return list;
    uint32_t found = 0;
    for (uint32_t index = 0; index < page->document->shadow_count; index++) {
        uint32_t host = page->document->shadow_hosts[index];
        if (host == root || !document_is_inclusive_ancestor(page->document, root, host))
            continue;
        JS_SetPropertyUint32(context, list, found, js_dom_wrap(page, host));
        found++;
    }
    return list;
}

static JSValue native_display(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_NewString(context, "");
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return JS_NewString(context, "");
    return JS_NewString(context, layout_display_name(page->document, node));
}

// native.computed(element, "font-size"): the computed value as getComputedStyle reports it,
// "" for properties we do not compute.
// native.tagPrototype(name, prototype): elements with that tag ("" = unknown tags) get it;
// "#svg" names the prototype of SVG-namespace elements.
// Only wrappers made afterwards see it; the prelude runs before any page script.
static JSValue native_tag_prototype(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || argument_count < 2 || !JS_IsObject(arguments[1]))
        return JS_UNDEFINED;
    size_t length;
    const char *name = JS_ToCStringLen(context, &length, arguments[0]);
    if (!name)
        return JS_EXCEPTION;
    if (strcmp(name, "#svg") == 0) {
        JS_FreeCString(context, name);
        JS_FreeValue(context, page->svg_prototype);
        page->svg_prototype = JS_DupValue(context, arguments[1]);
        return JS_UNDEFINED;
    }
    TagId tag = length ? tag_lookup(name, length) : TAG_UNKNOWN;
    if (length && tag != TAG_UNKNOWN)
        js_dom_install_reflected(context, arguments[1], name, length);
    JS_FreeCString(context, name);
    if (length && tag == TAG_UNKNOWN)
        return JS_UNDEFINED;  // a name the tree builder does not know: those are unknown elements anyway
    JS_FreeValue(context, page->tag_prototypes[tag]);
    page->tag_prototypes[tag] = JS_DupValue(context, arguments[1]);
    return JS_UNDEFINED;
}

// native.setTrustedScriptPrototype(prototype): the objects inheriting it are TrustedScript, which eval
// takes for the script's text (Trusted Types: eval accepts a TrustedScript where it takes a string).
// Cloudflare's widget makes its decoder with policy.createScript(source) and eval()s the result;
// without this eval handed the object back and the decoder never came to exist (#185).
static JSValue native_set_trusted_script_prototype(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (page && argument_count >= 1 && JS_IsObject(arguments[0]))
        page->trusted_script_prototype = JS_VALUE_GET_PTR(arguments[0]);
    return JS_UNDEFINED;
}

JSValue js_web_eval_object_hook(JSContext *context, JSValueConst object)
{
    JsPage *page = page_of(context);
    if (!page || !page->trusted_script_prototype)
        return JS_UNDEFINED;
    JSValue prototype = JS_GetPrototype(context, object);
    int matches = JS_IsObject(prototype) && JS_VALUE_GET_PTR(prototype) == page->trusted_script_prototype;
    JS_FreeValue(context, prototype);
    if (!matches)
        return JS_UNDEFINED;
    // toString is the wrapper's own, on its prototype: a page that replaced it gets what it asked for.
    return JS_ToString(context, object);
}

// native.markHTMLDDA(object): gives object the [[IsHTMLDDA]] slot (document.all only).
static JSValue native_mark_htmldda(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count >= 1 && JS_IsObject(arguments[0]))
        JS_SetIsHTMLDDA(context, arguments[0]);
    return JS_UNDEFINED;
}

// native.realmShared(): the tab's one object every realm reaches (the top page keeps it, so it lives
// as long as any frame can ask). Objects of one runtime work in each of its contexts.
static JSValue native_realm_shared(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page)
        return JS_UNDEFINED;
    while (page->parent)
        page = page->parent;
    if (JS_IsUndefined(page->realm_shared)) {
        page->realm_shared = JS_NewObject(page->context);
        if (JS_IsException(page->realm_shared)) {
            page->realm_shared = JS_UNDEFINED;
            return JS_EXCEPTION;
        }
    }
    return JS_DupValue(context, page->realm_shared);
}

// native.cssSupports(name, value): whether this engine keeps the declaration "name: value", the
// same rule a sheet's declarations go through (css.c parse_declarations): a property it knows
// (or a custom property) and a value css_value_valid accepts. Values are checked for a few
// properties only, so for the rest any non-empty value is kept, here as in sheets.
static JSValue native_css_supports(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 2)
        return JS_FALSE;
    size_t name_length;
    const char *name = JS_ToCStringLen(context, &name_length, arguments[0]);
    if (!name)
        return JS_EXCEPTION;
    size_t value_length;
    const char *value = JS_ToCStringLen(context, &value_length, arguments[1]);
    if (!value) {
        JS_FreeCString(context, name);
        return JS_EXCEPTION;
    }
    CssProperty property = css_property_lookup(name, name_length);
    int supported = property == CSS_CUSTOM || (property > CSS_CUSTOM && value_length > 0 && css_value_valid(property, value, value_length));
    JS_FreeCString(context, value);
    JS_FreeCString(context, name);
    return JS_NewBool(context, supported);
}

static JSValue native_computed(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 2)
        return JS_NewString(context, "");
    uint32_t node = js_dom_node_of(page, arguments[0]);
    if (node == NODE_NONE)
        return JS_NewString(context, "");
    size_t length;
    const char *name = JS_ToCStringLen(context, &length, arguments[1]);
    if (!name)
        return JS_EXCEPTION;
    CssProperty property = css_property_lookup(name, length);
    JS_FreeCString(context, name);
    float width = page->tab->layout_width > 0 ? page->tab->layout_width : page->tab->viewport[0];
    if (page->parent)
        width = page->frame_size[0];
    layout_compute_styles(page->document, width);
    const ComputedStyle *computed = style_of(page->document, node);
    char text[96];
    if (!computed || property <= CSS_CUSTOM || !style_value_text(computed, property, text, sizeof text))
        return JS_NewString(context, "");
    return JS_NewString(context, text);
}

// The layout a geometry question is answered against: inside a frame the shell's frame
// context, otherwise its last layout; an <iframe>'s document at the iframe's width. Each
// question is a full layout pass with output off (no geometry is cached): fine for a
// lazy-loader asking once per frame, slow for a script measuring a thousand elements in a
// loop. Returns 0 before the shell's first layout.
static int layout_context(JsPage *page, const FontMetrics **metrics, float *width, Arena **scratch)
{
    JsTab *tab = page->tab;
    *metrics = tab->frame_metrics ? tab->frame_metrics : tab->layout_metrics;
    *width = tab->frame_metrics ? tab->frame_width : tab->layout_width;
    if (page->parent)
        *width = page->frame_size[0];
    if (!*metrics)
        return 0;
    *scratch = tab->frame_metrics ? tab->frame_arena : tab->box_arena;
    if (!*scratch) {
        tab->box_arena = arena_create(64 * 1024);
        *scratch = tab->box_arena;
    }
    return *scratch != NULL;
}

// native.measureText(text, size px, face): canvas measureText with the shell's font table;
// before the shell has given one (host tests), half an em per character, as layout does.
static JSValue native_measure_text(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 3)
        return JS_NewFloat64(context, 0);
    double size = 0;
    int32_t face = 0;
    if (JS_ToFloat64(context, &size, arguments[1]) < 0 || JS_ToInt32(context, &face, arguments[2]) < 0)
        return JS_EXCEPTION;
    if (face < 0 || face >= FONT_FACE_COUNT)
        face = FONT_FACE_REGULAR;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[0]);
    if (!text)
        return JS_EXCEPTION;
    const FontMetrics *metrics = page->tab->frame_metrics ? page->tab->frame_metrics : page->tab->layout_metrics;
    double width = 0;
    if (metrics) {
        width = layout_measure_text(metrics, face, (float)size, text, length);
    } else {
        for (size_t index = 0; index < length; index++) {
            // One per code point: count every byte that does not continue a UTF-8 sequence.
            if (((unsigned char)text[index] & 0xC0) != 0x80)
                width += 0.5 * size;
        }
    }
    JS_FreeCString(context, text);
    return JS_NewFloat64(context, width);
}

// The layout box (page coordinates: x, y, width, height) of node, from one layout pass that
// answers every box until the layout changes. 0 when it has none (not laid out, display:none,
// made after the pass) or no layout is possible. Script's getBoundingClientRect and friends
// (native_box) and the media core's off-screen check (#127) share the pass.
int js_page_node_box(JsPage *page, uint32_t node, float box[4])
{
    const FontMetrics *metrics;
    float width;
    Arena *scratch;
    if (!page || !page->tab || !layout_context(page, &metrics, &width, &scratch))
        return 0;
    // One layout pass answers every box until something changes: scripts ask in loops.
    Document *document = page->document;
    if (!page->box_cache_valid || page->box_cache_generation != document->layout_generation || page->box_cache_width != width ||
        page->box_cache_metrics != metrics || page->box_cache_capacity < document->node_count) {
        if (page->box_cache_capacity < document->node_count) {
            uint32_t capacity = document->node_count + document->node_count / 4 + 64;
            float *boxes = arena_resize(document->arena, page->box_cache, (size_t)capacity * 4 * sizeof *boxes);
            uint8_t *found = boxes ? arena_resize(document->arena, page->box_cache_found, capacity) : NULL;
            if (boxes)
                page->box_cache = boxes;
            if (found)
                page->box_cache_found = found;
            if (!boxes || !found) {
                page->box_cache_valid = 0;
                return 0;
            }
            page->box_cache_capacity = capacity;
        }
        layout_all_boxes(document, metrics, width, scratch, page->box_cache, page->box_cache_found);
        arena_reset(scratch);
        page->box_cache_valid = 1;
        page->box_cache_nodes = document->node_count;
        page->box_cache_generation = document->layout_generation;
        page->box_cache_width = width;
        page->box_cache_metrics = metrics;
    }
    // A node made after the pass (createElement, never inserted: inserting would have
    // changed the generation) has no box.
    if (node >= page->box_cache_nodes || !page->box_cache_found[node])
        return 0;
    memcpy(box, page->box_cache + (size_t)node * 4, 4 * sizeof *box);
    return 1;
}

static JSValue native_box(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || !page->tab || argument_count < 1)
        return JS_NULL;
    uint32_t node = node_argument(context, page, arguments[0]);
    if (node == NODE_NONE)
        return JS_NULL;
    float box[4];
    if (!js_page_node_box(page, node, box))
        return JS_NULL;
    JSValue array = JS_NewArray(context);
    // Layout works in float; rounded to thousandths so scripts see 19.2, not 19.2000007.
    for (uint32_t index = 0; index < 4 && !JS_IsException(array); index++)
        JS_SetPropertyUint32(context, array, index, JS_NewFloat64(context, (double)lroundf(box[index] * 1000) / 1000));
    return array;
}

// document.elementFromPoint: the node a tap at page coordinates (x, y) would hit, null
// for none. One full layout per call, like native_box.
static JSValue native_hit_test(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    JsTab *tab = page ? page->tab : NULL;
    double x;
    double y;
    if (!tab || argument_count < 2 || JS_ToFloat64(context, &x, arguments[0]) || JS_ToFloat64(context, &y, arguments[1]))
        return JS_NULL;
    const FontMetrics *metrics;
    float width;
    Arena *scratch;
    if (!layout_context(page, &metrics, &width, &scratch))
        return JS_NULL;
    uint32_t node = layout_hit_test(page->document, metrics, width, scratch, (float)x, (float)y);
    arena_reset(scratch);
    if (node == NODE_NONE)
        return JS_NULL;
    return js_dom_wrap(page, node);
}

static JSValue native_observing(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    int32_t count = 0;
    if (page && argument_count > 0 && JS_ToInt32(context, &count, arguments[0]) == 0) {
        page->mutation_observer_count = count;
        page->observer_count = page->mutation_observer_count + page->custom_reactions;
    }
    return JS_UNDEFINED;
}

// native.customReactions(on): custom elements are defined, so the bindings report every
// mutation to hooks.mutation (custom-elements.js runs the reactions from it).
static JSValue native_custom_reactions(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (page && argument_count > 0) {
        page->custom_reactions = JS_ToBool(context, arguments[0]) ? 1 : 0;
        page->observer_count = page->mutation_observer_count + page->custom_reactions;
    }
    return JS_UNDEFINED;
}

static JSValue native_clear_console(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = page_of(context);
    if (!page)
        return JS_UNDEFINED;
    // The shell keeps its own copy of what it already took; a form-feed line tells it to
    // drop that too (MainActivity.appendConsole).
    js_tab_clear_console(page->tab);
    js_console_append(page->tab, "\f\n", 2);
    return JS_UNDEFINED;
}

static JSValue native_report_error(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = page_of(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    JS_Throw(context, JS_DupValue(context, arguments[0]));
    js_report_exception(page, "Uncaught ");
    return JS_UNDEFINED;
}

// ---- window.postMessage between realms (#87) ------------------------------------------------
// The prelude's postMessage calls these two directly, so the realm that called postMessage is the
// next bytecode function's after it (JS_GetIncumbentRealm skip 1): a frame posting to its parent,
// or the parent to a frame. HTML reports that realm's origin and window with the message.

static JsPage *incumbent_page(JSContext *context, JSContext **incumbent)
{
    *incumbent = JS_GetIncumbentRealm(context, 1);
    JsPage *page = JS_GetContextOpaque(*incumbent);
    if (!page) {
        *incumbent = context;
        page = JS_GetContextOpaque(context);
    }
    return page;
}

// native.incumbent() -> [the calling realm's window, its URL]
static JSValue native_incumbent(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JSContext *incumbent;
    JsPage *page = incumbent_page(context, &incumbent);
    JSValue array = JS_NewArray(context);
    JS_SetPropertyUint32(context, array, 0, JS_GetGlobalObject(incumbent));
    JS_SetPropertyUint32(context, array, 1, page && page->url ? JS_NewStringLen(context, page->url, page->url_length) : JS_NewString(context, "about:blank"));
    return array;
}

// native.windowClone(message, transfer): serialized in the calling realm (its intrinsics, its
// platform interfaces; a DataCloneError is the caller's), built in this one.
static JSValue native_window_clone(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JSContext *incumbent;
    JsPage *source = incumbent_page(context, &incumbent);
    JsPage *target = JS_GetContextOpaque(context);
    if (!source || !target)
        return JS_ThrowTypeError(context, "postMessage: page gone");
    size_t length = 0;
    uint8_t *bytes = js_clone_serialize(incumbent, &source->clone, argument_count > 0 ? arguments[0] : JS_UNDEFINED,
                                        argument_count > 1 ? arguments[1] : JS_UNDEFINED, &length);
    if (!bytes)
        return JS_EXCEPTION;
    JSValue value = js_clone_deserialize(context, &target->clone, bytes, length);
    free(bytes);
    return value;
}

// native.trustEvent(event): the prelude's window message event is the browser's.
static JSValue native_trust_event(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    if (argument_count < 1 || js_dom_mark_trusted(arguments[0]) != 0)
        return JS_ThrowTypeError(context, "trustEvent: not an Event");
    return JS_UNDEFINED;
}

// ---- install --------------------------------------------------------------------------------

void js_web_install(JsPage *page)
{
    JsProcess *process = page->tab->process;
    page->hooks = JS_UNDEFINED;
    js_clone_realm_init(&page->clone, page->context, page->document->arena);
    page->current_script = NODE_NONE;
    page->start_ms = js_process_now(process);
    if (!process->prelude_bytecode)
        return;
    JSContext *context = page->context;
    JSValue function = JS_ReadObject(context, process->prelude_bytecode, process->prelude_bytecode_length, JS_READ_OBJ_BYTECODE);
    JSValue factory = JS_IsException(function) ? function : JS_EvalFunction(context, function);
    if (JS_IsException(factory)) {
        js_report_exception(page, "[prelude failed] ");
        return;
    }
    JSValue native = JS_NewObject(context);
    const char *environment = page->environment ? page->environment : process->environment ? process->environment : js_default_environment;
    JS_SetPropertyStr(context, native, "environment", JS_NewString(context, environment));
    JS_SetPropertyStr(context, native, "webSocket", JS_NewBool(context, process->websocket));
    static const struct {
        const char *name;
        JSCFunction *function;
        int length;
    } functions[] = {
        {"url", native_url, 0},           {"setUrl", native_set_url, 1},
        {"request", native_request, 4},   {"now", native_now, 0}, {"download", native_download, 3}, {"clipboardWrite", native_clipboard_write, 1}, {"createDocument", native_create_document, 2},
        {"cloneDocument", native_clone_document, 2}, {"createDocumentType", native_create_document_type, 1},
        {"viewport", native_viewport, 0}, {"historyLength", native_history_length, 0},
        {"storage", native_storage, 5},   {"currentScript", native_current_script, 0},
        {"display", native_display, 1},   {"box", native_box, 1},
        {"observing", native_observing, 1}, {"clearConsole", native_clear_console, 0},
        {"reportError", native_report_error, 1}, {"module", js_native_module, 1},
        {"computed", native_computed, 2}, {"cookie", native_cookie, 1},
        {"tagPrototype", native_tag_prototype, 2}, {"cssSupports", native_css_supports, 2}, {"realmShared", native_realm_shared, 0}, {"markHTMLDDA", native_mark_htmldda, 1}, {"setTrustedScriptPrototype", native_set_trusted_script_prototype, 1}, {"random", js_native_random, 1},
        {"cryptoDigest", js_native_crypto_digest, 2}, {"cryptoHmac", js_native_crypto_hmac, 3}, {"cryptoAesGcm", js_native_crypto_aes_gcm, 6}, {"cryptoP256", js_native_crypto_p256, 3},
        {"net", native_net, 5},           {"ws", native_ws, 5},           {"netCancel", native_net_cancel, 1}, {"netNote", native_net_note, 1}, {"structuredClone", js_native_structured_clone, 2}, {"syncFetch", native_sync_fetch, 5},           {"decodeUtf8", js_native_decode_utf8, 1},
        {"atob", js_native_atob, 1}, {"timing", native_timing, 0}, {"serverTiming", native_server_timing, 0},
        {"hitTest", native_hit_test, 2},  {"measureText", native_measure_text, 3},
        {"customReactions", native_custom_reactions, 1}, {"shadowRoot", native_shadow_root, 1}, {"shadowHosts", native_shadow_hosts, 1},
        {"imageState", native_image_state, 1}, {"requestImage", native_request_image, 1}, {"treeGeneration", native_tree_generation, 1},
        {"scriptStarted", native_script_started, 1}, {"setCurrentScript", native_set_current_script, 1},
        {"setElementSheet", native_set_element_sheet, 2},
        {"defineSheet", native_define_sheet, 2}, {"adoptSheets", native_adopt_sheets, 2},
        {"platformPrototype", js_native_platform_prototype, 1}, {"evalScript", js_native_eval_script, 2},
        {"workerStart", js_native_worker_start, 5}, {"workerPost", js_native_worker_post, 3},
        {"workerTerminate", js_native_worker_terminate, 1},
        {"incumbent", native_incumbent, 0}, {"windowClone", native_window_clone, 2}, {"trustEvent", native_trust_event, 1},
        {"mediaNatives", native_media_natives, 0},
    };
    for (size_t index = 0; index < sizeof functions / sizeof functions[0]; index++) {
        TIMING_REGISTER_FUNCTION(functions[index].function);
        JS_SetPropertyStr(context, native, functions[index].name,
                          JS_NewCFunction(context, functions[index].function, functions[index].name, functions[index].length));
    }
    JSValue hooks = JS_Call(context, factory, JS_UNDEFINED, 1, (JSValueConst *)&native);
    JS_FreeValue(context, native);
    JS_FreeValue(context, factory);
    if (JS_IsException(hooks)) {
        js_report_exception(page, "[prelude failed] ");
        return;
    }
    page->hooks = hooks;
    if (!page->workers_allowed) {
        // Workers off for this site (#86): no Worker at all, so `'Worker' in window` is false
        // and feature checks are told the truth.
        JSValue global = JS_GetGlobalObject(context);
        JSAtom worker = JS_NewAtom(context, "Worker");
        JS_DeleteProperty(context, global, worker, 0);
        JS_FreeAtom(context, worker);
        JS_FreeValue(context, global);
    }
    // document.currentScript: an accessor on the document object reading the native.
    JSValue document = js_dom_wrap(page, DOCUMENT_NODE_INDEX);
    JSAtom atom = JS_NewAtom(context, "currentScript");
    TIMING_REGISTER_FUNCTION(native_current_script);
    JSValue get = JS_NewCFunction(context, native_current_script, "currentScript", 0);
    JS_DefinePropertyGetSet(context, document, atom, get, JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(context, atom);
    JS_FreeValue(context, document);
}

// ---- requests, viewport, frames, current script --------------------------------------------

static int page_frame_callbacks(JsPage *page, double timestamp);

static char *heap_copy(const char *bytes, size_t length)
{
    char *copy = malloc(length + 1);
    if (copy) {
        memcpy(copy, bytes, length);
        copy[length] = 0;
    }
    return copy;
}

// Frame loads and frame wishes from page and every frame under it (depth first). A frame's
// own navigations, history and scrolling are not passed on: frames here are loaded by
// their parent's src only.
static void take_frame_requests(JsPage *page, JsPageRequests *requests)
{
    for (uint32_t index = 0; index < page->frame_navigation_count; index++) {
        JsFrameNavigation *grown = realloc(requests->frame_navigations, (requests->frame_navigation_count + 1) * sizeof *grown);
        if (!grown)
            break;
        requests->frame_navigations = grown;
        JsFrameNavigation *navigation = &page->frame_navigations[index];
        char *url = heap_copy(navigation->url, navigation->url_length);
        if (!url)
            break;
        requests->frame_navigations[requests->frame_navigation_count++] = (JsFrameNavigation){ navigation->frame, url, navigation->url_length };
    }
    for (uint32_t index = 0; index < page->frame_navigation_count; index++)
        arena_release(page->document->arena, page->frame_navigations[index].url);
    page->frame_navigation_count = 0;
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsPage *frame = page->frames[index];
        if (!js_dom_frame_of(page, frame->frame_element))
            continue;
        requests->wants_frame |= frame->requests.wants_frame;
        frame->requests.wants_frame = 0;
        take_frame_requests(frame, requests);
    }
}

int js_tab_take_requests(JsTab *tab, JsPageRequests *requests)
{
    memset(requests, 0, sizeof *requests);
    JsPage *page = tab->page;
    if (!page)
        return 0;
    take_frame_requests(page, requests);
    JsPageRequests *pending = &page->requests;
    int any = pending->navigate_url || pending->open_url || pending->reload || pending->history_url || pending->has_history_delta || pending->has_scroll ||
              pending->wants_frame || pending->has_download || pending->has_clipboard;
    if (!any)
        return requests->frame_navigation_count > 0 || requests->wants_frame;
    JsFrameNavigation *frame_navigations = requests->frame_navigations;
    uint32_t frame_navigation_count = requests->frame_navigation_count;
    int frame_wants = requests->wants_frame;
    *requests = *pending;
    requests->frame_navigations = frame_navigations;
    requests->frame_navigation_count = frame_navigation_count;
    requests->wants_frame |= frame_wants;
    requests->navigate_url = pending->navigate_url ? heap_copy(pending->navigate_url, pending->navigate_url_length) : NULL;
    requests->open_url = pending->open_url ? heap_copy(pending->open_url, pending->open_url_length) : NULL;
    if (pending->open_url)
        arena_release(page->document->arena, pending->open_url);
    requests->history_url = pending->history_url ? heap_copy(pending->history_url, pending->history_url_length) : NULL;
    requests->download_name = pending->download_name ? heap_copy(pending->download_name, pending->download_name_length) : NULL;
    requests->download_type = pending->download_type ? heap_copy(pending->download_type, pending->download_type_length) : NULL;
    requests->download_bytes = pending->download_bytes ? heap_copy(pending->download_bytes, pending->download_length) : NULL;
    if (pending->download_name)
        arena_release(page->document->arena, pending->download_name);
    if (pending->download_type)
        arena_release(page->document->arena, pending->download_type);
    if (pending->download_bytes)
        arena_release(page->document->arena, pending->download_bytes);
    if (requests->has_download && (!requests->download_name || !requests->download_type || !requests->download_bytes))
        requests->has_download = 0;  // out of memory copying: dropped rather than half-sent
    requests->clipboard_text = pending->clipboard_text ? heap_copy(pending->clipboard_text, pending->clipboard_text_length) : NULL;
    if (pending->clipboard_text)
        arena_release(page->document->arena, pending->clipboard_text);
    if (requests->has_clipboard && !requests->clipboard_text)
        requests->has_clipboard = 0;
    if (pending->navigate_url)
        arena_release(page->document->arena, pending->navigate_url);
    if (pending->history_url)
        arena_release(page->document->arena, pending->history_url);
    memset(pending, 0, sizeof *pending);
    return 1;
}

void js_page_requests_free(JsPageRequests *requests)
{
    free(requests->navigate_url);
    free(requests->open_url);
    free(requests->history_url);
    free(requests->download_name);
    free(requests->download_type);
    free(requests->download_bytes);
    requests->navigate_url = NULL;
    requests->open_url = NULL;
    requests->history_url = NULL;
    requests->download_name = NULL;
    requests->download_type = NULL;
    requests->download_bytes = NULL;
    requests->has_download = 0;
    free(requests->clipboard_text);
    requests->clipboard_text = NULL;
    requests->has_clipboard = 0;
    for (uint32_t index = 0; index < requests->frame_navigation_count; index++)
        free(requests->frame_navigations[index].url);
    free(requests->frame_navigations);
    requests->frame_navigations = NULL;
    requests->frame_navigation_count = 0;
}

void js_tab_set_viewport(JsTab *tab, float width, float height, float scroll_x, float scroll_y)
{
    tab->viewport[0] = width;
    tab->viewport[1] = height;
    tab->viewport[2] = scroll_x;
    tab->viewport[3] = scroll_y;
}

void js_tab_set_history_length(JsTab *tab, int length)
{
    tab->history_length = length;
}

void js_tab_set_layout(JsTab *tab, const FontMetrics *metrics, float width)
{
    tab->layout_metrics = metrics;
    tab->layout_width = width;
    tab->layout_viewport_height = layout_viewport_height();
}

// One page's frame callbacks (hooks.frame), then its frames' (depth first).
static int page_run_frame(JsPage *page, double timestamp)
{
    int wants_more = 0;
    if (!JS_IsUndefined(page->hooks))
        wants_more = page_frame_callbacks(page, timestamp);
    for (uint32_t index = 0; index < page->frame_count; index++) {
        JsPage *child = page->frames[index];
        if (js_dom_frame_of(page, child->frame_element))
            wants_more |= page_run_frame(child, timestamp);
    }
    return wants_more;
}

int js_tab_run_frame(JsTab *tab, const FontMetrics *metrics, Arena *frame, float width, double timestamp)
{
    JsPage *page = tab->page;
    if (!page)
        return 0;
    tab->frame_metrics = metrics;
    tab->frame_arena = frame;
    tab->frame_width = width;
    int wants_more = page_run_frame(page, timestamp);
    tab->frame_metrics = NULL;
    tab->frame_arena = NULL;
    return wants_more;
}

static int page_frame_callbacks(JsPage *page, double timestamp)
{
    JsTab *tab = page->tab;
    JSContext *context = page->context;
    js_budget_begin(page, tab->process->time_budget_ms);
    JSValue frame_function = JS_GetPropertyStr(context, page->hooks, "frame");
    JSValue argument = JS_NewFloat64(context, timestamp);
    JSValue more = JS_Call(context, frame_function, JS_UNDEFINED, 1, (JSValueConst *)&argument);
    int wants_more = 0;
    if (JS_IsException(more))
        js_report_exception(page, "Uncaught ");
    else
        wants_more = JS_ToBool(context, more) > 0;
    JS_FreeValue(context, more);
    JS_FreeValue(context, frame_function);
    js_run_pending_jobs(page);
    js_budget_end(page);
    return wants_more;
}

void js_tab_set_current_script(JsTab *tab, int32_t ordinal)
{
    JsPage *page = tab->page;
    if (!page)
        return;
    if (!page->script_nodes_taken) {
        page->script_nodes_taken = 1;
        uint32_t count = document_script_nodes(page->document, NULL, 0);
        page->script_nodes = count ? arena_alloc(page->document->arena, count * sizeof(uint32_t)) : NULL;
        page->script_node_count = page->script_nodes ? document_script_nodes(page->document, page->script_nodes, count) : 0;
    }
    int known = ordinal >= 0 && (uint32_t)ordinal < page->script_node_count;
    page->current_script = known ? page->script_nodes[ordinal] : NODE_NONE;
}

void js_tab_script_event(JsTab *tab, int32_t ordinal, int failed)
{
    JsPage *page = tab->page;
    if (!page)
        return;
    js_tab_set_current_script(tab, ordinal);
    uint32_t node = page->current_script;
    page->current_script = NODE_NONE;
    if (node == NODE_NONE)
        return;
    js_budget_begin(page, tab->process->time_budget_ms);
    js_dom_dispatch(page, node, failed ? "error" : "load", 0, 0);
    js_run_pending_jobs(page);
    js_budget_end(page);
}

// ---- mutation hooks -------------------------------------------------------------------------

static JSValue node_array(JsPage *page, const uint32_t *nodes, uint32_t count)
{
    JSValue array = JS_NewArray(page->context);
    for (uint32_t index = 0; index < count && !JS_IsException(array); index++)
        JS_SetPropertyUint32(page->context, array, index, js_dom_wrap(page, nodes[index]));
    return array;
}

// Calls hooks.mutation(type, target, name, oldValue, added, removed, previous, next).
// Exceptions from it are reported, never propagated into the DOM call that triggered it.
static void call_mutation_hook(JsPage *page, const char *type, uint32_t target, JSValue name, JSValue old_value, JSValue added,
                               JSValue removed, uint32_t previous, uint32_t next)
{
    JSContext *context = page->context;
    JSValue arguments[8];
    arguments[0] = JS_NewString(context, type);
    arguments[1] = js_dom_wrap(page, target);
    arguments[2] = name;
    arguments[3] = old_value;
    arguments[4] = added;
    arguments[5] = removed;
    arguments[6] = js_dom_wrap(page, previous);
    arguments[7] = js_dom_wrap(page, next);
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "mutation");
    JSValue result = JS_Call(context, hook, JS_UNDEFINED, 8, (JSValueConst *)arguments);
    if (JS_IsException(result))
        js_report_exception(page, "Uncaught (in MutationObserver bookkeeping) ");
    JS_FreeValue(context, result);
    JS_FreeValue(context, hook);
    for (int index = 0; index < 8; index++)
        JS_FreeValue(context, arguments[index]);
}

void js_web_child_list(JsPage *page, uint32_t parent, const uint32_t *added, uint32_t added_count, const uint32_t *removed,
                       uint32_t removed_count, uint32_t previous, uint32_t next)
{
    if (page->observer_count <= 0 || JS_IsUndefined(page->hooks) || (added_count == 0 && removed_count == 0))
        return;
    call_mutation_hook(page, "childList", parent, JS_NULL, JS_NULL, node_array(page, added, added_count),
                       node_array(page, removed, removed_count), previous, next);
}

void js_web_attribute(JsPage *page, uint32_t target, const char *name, size_t name_length, const char *old_value, size_t old_length,
                      int had_old)
{
    if (page->observer_count <= 0 || JS_IsUndefined(page->hooks))
        return;
    JSContext *context = page->context;
    call_mutation_hook(page, "attributes", target, JS_NewStringLen(context, name, name_length),
                       had_old ? JS_NewStringLen(context, old_value, old_length) : JS_NULL, JS_NULL, JS_NULL, NODE_NONE, NODE_NONE);
}

void js_web_character_data(JsPage *page, uint32_t target, const char *old_value, size_t old_length)
{
    if (page->observer_count <= 0 || JS_IsUndefined(page->hooks))
        return;
    call_mutation_hook(page, "characterData", target, JS_NULL, JS_NewStringLen(page->context, old_value, old_length), JS_NULL, JS_NULL,
                       NODE_NONE, NODE_NONE);
}

// The names browsers' window globals have (src/c/web_api_names.h, generated from the specs'
// Web IDL by scripts/gen-web-api-names.py): only these are "missing web API" (#113 (5)); any
// other undefined name is the page's own (a function from a script that failed to load).
static int is_web_api_name(const char *name, size_t length)
{
    size_t low = 0;
    size_t high = sizeof web_api_names / sizeof web_api_names[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        const char *candidate = web_api_names[middle];
        size_t candidate_length = strlen(candidate);
        int order = memcmp(candidate, name, candidate_length < length ? candidate_length : length);
        if (order == 0)
            order = candidate_length < length ? -1 : candidate_length > length ? 1 : 0;
        if (order == 0)
            return 1;
        if (order < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return 0;
}

void js_web_note_missing_api(JsPage *page, JSValueConst exception)
{
    JSContext *context = page->context;
    if (!JS_IsError(exception))
        return;
    JSValue name_value = JS_GetPropertyStr(context, exception, "name");
    JSValue message_value = JS_GetPropertyStr(context, exception, "message");
    const char *name = JS_ToCString(context, name_value);
    const char *message = JS_ToCString(context, message_value);
    static const char suffix[] = " is not defined";
    if (name && message && strcmp(name, "ReferenceError") == 0) {
        size_t length = strlen(message);
        size_t suffix_length = sizeof suffix - 1;
        uint32_t hash = 2166136261u;
        for (size_t index = 0; index + suffix_length < length; index++)
            hash = (hash ^ (unsigned char)message[index]) * 16777619u;
        int seen = 0;
        for (uint32_t index = 0; index < page->missing_reported_count; index++)
            seen |= page->missing_reported[index] == hash;
        if (!seen && length > suffix_length && memcmp(message + length - suffix_length, suffix, suffix_length) == 0 &&
            is_web_api_name(message, length - suffix_length)) {
            if (page->missing_reported_count < MISSING_API_MEMORY)
                page->missing_reported[page->missing_reported_count++] = hash;
            js_console_append(page->tab, "missing web API: ", 17);
            js_console_append(page->tab, message, length - suffix_length);
            js_console_append(page->tab, "\n", 1);
            error_log_add(ERROR_MISSING_WEB_API, page->tab->id, page->url, page->url_length, message, length - suffix_length, NULL, 0);
        }
    }
    JS_FreeCString(context, name);
    JS_FreeCString(context, message);
    JS_FreeValue(context, name_value);
    JS_FreeValue(context, message_value);
}
