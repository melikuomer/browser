// The Android skin's half of the browser core (#67): dev.meliksah.browser.Browser's natives
// (browser.h, one call each) and the Platform functions that call back into that Browser
// object. Every crossing here is one JNI transition; browser.h's counters count them.
//
// Threads: Browser.java owns the core thread (a Java thread), so the Platform functions the
// core calls there find their JNIEnv with GetEnv. The two exceptions run on C threads the core
// started: wake (from the decode worker) and decode_image (on it). Those attach to the VM on
// first use as daemons and detach when the thread ends (a pthread key's destructor), which is
// what the VM requires of a native thread that called into Java.
//
// Text crosses as UTF-8 byte arrays, as in jni_bridge.c: JNI's "UTF" is modified UTF-8.
#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser.h"
#include "chrome_phone.h"
#include "error_log.h"
#include "media_fake.h"
#include "websocket.h"
#ifdef __ANDROID__
#include "media_android.h"
#endif

#ifndef BROWSER_ENGINE_ID
#define BROWSER_ENGINE_ID "unversioned"
#endif

typedef struct JavaSkin {
    JavaVM *vm;
    jobject self;  // the Browser object, a global reference
    // Tools only (#89): the codec-free decoder (WPT on the JVM, BrowserTest).
    MediaFake media;
#ifdef __ANDROID__
    // The phone (#91): MediaCodec, AAudio and the skin's video surfaces (media_android.h).
    AndroidMedia android_media;
#endif
    jmethodID fetch_start;
    jmethodID fetch_cancel;
    jmethodID ws_open;
    jmethodID ws_send;
    jmethodID ws_close;
    jmethodID wake;
    jmethodID request_frame;
    jmethodID present;
    jmethodID chrome;
    jmethodID console;
    jmethodID field;
    jmethodID select;
    jmethodID download;
    jmethodID skin_command;
    jmethodID image_ready;
    jmethodID images_dropped;
    jmethodID decode_image;
    jmethodID image_discard;
    jmethodID decode_text;
    jmethodID measure_advances;
    jmethodID panels;
} JavaSkin;

// #107: the phone's core-drawn chrome (android.chrome core), chrome_phone.h. Process lifetime, as
// the core is: the core thread writes what the core showed, the UI thread's natives below
// (Browser.chrome*) do the rest, all under lock. The metrics are the ones the core lays pages out
// with, copied once at create, so the chrome measures text as the page does.
static struct {
    pthread_mutex_t lock;
    ChromePhone phone;
    FontMetrics metrics;
} phone_chrome = {.lock = PTHREAD_MUTEX_INITIALIZER};

static pthread_key_t attached_key;
static pthread_once_t attached_once = PTHREAD_ONCE_INIT;

static void detach_thread(void *vm)
{
    (*(JavaVM *)vm)->DetachCurrentThread((JavaVM *)vm);
}

static void make_attached_key(void)
{
    pthread_key_create(&attached_key, detach_thread);
}

// The JNIEnv of this thread, attaching a C thread on its first call into Java.
static JNIEnv *environment(JavaSkin *skin)
{
    JNIEnv *env = NULL;
    if ((*skin->vm)->GetEnv(skin->vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK)
        return env;
    pthread_once(&attached_once, make_attached_key);
    // The NDK's jni.h takes JNIEnv **, the JDK's void **: same pointer, different spelling.
#ifdef __ANDROID__
    if ((*skin->vm)->AttachCurrentThreadAsDaemon(skin->vm, &env, NULL) != JNI_OK)
        return NULL;
#else
    if ((*skin->vm)->AttachCurrentThreadAsDaemon(skin->vm, (void **)&env, NULL) != JNI_OK)
        return NULL;
#endif
    pthread_setspecific(attached_key, skin->vm);
    return env;
}

static jbyteArray bytes_of(JNIEnv *env, const void *bytes, size_t length)
{
    if (length > 0x7FFFFFFF)
        return NULL;
    jbyteArray array = (*env)->NewByteArray(env, (jsize)length);
    if (array && length)
        (*env)->SetByteArrayRegion(env, array, 0, (jsize)length, (const jbyte *)bytes);
    return array;
}

static void clear_exception(JNIEnv *env)
{
    if ((*env)->ExceptionCheck(env))
        (*env)->ExceptionClear(env);
}

// ---- the Platform, in Java -----------------------------------------------------------------------

static void skin_fetch_start(void *context, const PlatformRequest *request)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jstring method = (*env)->NewStringUTF(env, request->method);
    jstring url = (*env)->NewStringUTF(env, request->url);  // request form: ASCII
    jbyteArray headers = bytes_of(env, request->headers, request->headers_length);
    jbyteArray body = request->body ? bytes_of(env, request->body, request->body_length) : NULL;
    (*env)->CallVoidMethod(env, skin->self, skin->fetch_start, (jint)request->id, method, url, headers, body, (jint)request->maximum_body_bytes,
                           (jint)request->timeout_ms, (jboolean)(request->stream != 0));
    clear_exception(env);
    (*env)->DeleteLocalRef(env, method);
    (*env)->DeleteLocalRef(env, url);
    (*env)->DeleteLocalRef(env, headers);
    if (body)
        (*env)->DeleteLocalRef(env, body);
}

static void skin_fetch_cancel(void *context, uint32_t id)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    (*env)->CallVoidMethod(env, skin->self, skin->fetch_cancel, (jint)id);
    clear_exception(env);
}

// ---- WebSocket (#196) ----------------------------------------------------------------------------
// The platform half is Java's: Browser.java runs one socket thread per connection (TCP, TLS with SNI
// and the name check) and moves bytes. Framing, the handshake, masking, UTF-8 and the close handshake
// are src/c/websocket.c, the same code Linux and the host tests run; the answers reach the core
// through the same browser_post_ws_* calls. Nothing here sees a socket.

static void skin_ws_open(void *context, const PlatformWebSocket *socket)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jstring url = (*env)->NewStringUTF(env, socket->url);  // request form: ASCII
    jstring protocols = (*env)->NewStringUTF(env, socket->protocols);
    jbyteArray headers = bytes_of(env, socket->headers, socket->headers_length);
    (*env)->CallVoidMethod(env, skin->self, skin->ws_open, (jint)socket->id, url, protocols, headers, (jint)socket->maximum_message_bytes);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, url);
    (*env)->DeleteLocalRef(env, protocols);
    (*env)->DeleteLocalRef(env, headers);
}

static void skin_ws_send(void *context, uint32_t id, int binary, const uint8_t *bytes, size_t length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray message = bytes_of(env, bytes, length);
    (*env)->CallVoidMethod(env, skin->self, skin->ws_send, (jint)id, (jboolean)(binary != 0), message);
    clear_exception(env);
    if (message)
        (*env)->DeleteLocalRef(env, message);
}

static void skin_ws_close(void *context, uint32_t id, int code, const char *reason, size_t reason_length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray text = bytes_of(env, reason, reason_length);
    (*env)->CallVoidMethod(env, skin->self, skin->ws_close, (jint)id, (jint)code, text);
    clear_exception(env);
    if (text)
        (*env)->DeleteLocalRef(env, text);
}

static void skin_wake(void *context)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    (*env)->CallVoidMethod(env, skin->self, skin->wake);
    clear_exception(env);
}

static void skin_request_frame(void *context)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    (*env)->CallVoidMethod(env, skin->self, skin->request_frame);
    clear_exception(env);
}

static void skin_present(void *context, const PlatformFrame *frame)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray list = bytes_of(env, frame->display_list, frame->length);
    if (!list) {
        clear_exception(env);
        return;
    }
    (*env)->CallVoidMethod(env, skin->self, skin->present, (jint)frame->tab, list, (jfloat)frame->layout_width, (jfloat)frame->page_width,
                           (jint)frame->scroll_y, (jint)frame->scroll_x);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, list);
}

static void put_be32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 24);
    at[1] = (uint8_t)(value >> 16);
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)value;
}

static size_t put_text(uint8_t *at, const char *text)
{
    size_t length = text ? strlen(text) : 0;
    put_be32(at, (uint32_t)length);
    if (length)
        memcpy(at + 4, text, length);
    return 4 + length;
}

// Big-endian: i32 tab count, then per tab i32 id + text label; i32 active, then texts url,
// title, status; f32 progress; u8 loading, back, forward; i32 search engine; text template.
static void skin_chrome(void *context, const PlatformChrome *chrome)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    size_t size = 4 + 4 + 4 + 16 + 4 + 3 + 4 + 4 + 1;
    for (uint32_t index = 0; index < chrome->tab_count; index++)
        size += 8 + strlen(chrome->tabs[index].label);
    size += strlen(chrome->url) + strlen(chrome->title) + strlen(chrome->status) + strlen(chrome->search_template);
    uint8_t *packed = malloc(size);
    if (!packed)
        return;
    size_t at = 0;
    put_be32(packed + at, chrome->tab_count);
    at += 4;
    for (uint32_t index = 0; index < chrome->tab_count; index++) {
        put_be32(packed + at, chrome->tabs[index].id);
        at += 4;
        at += put_text(packed + at, chrome->tabs[index].label);
    }
    put_be32(packed + at, chrome->active);
    at += 4;
    at += put_text(packed + at, chrome->url);
    at += put_text(packed + at, chrome->title);
    at += put_text(packed + at, chrome->status);
    uint32_t bits;
    memcpy(&bits, &chrome->progress, 4);
    put_be32(packed + at, bits);
    at += 4;
    packed[at++] = (uint8_t)chrome->loading;
    packed[at++] = (uint8_t)chrome->can_go_back;
    packed[at++] = (uint8_t)chrome->can_go_forward;
    put_be32(packed + at, (uint32_t)chrome->search_engine);
    at += 4;
    at += put_text(packed + at, chrome->search_template);
    packed[at++] = (uint8_t)chrome->chrome_panels;
    jbyteArray array = bytes_of(env, packed, at);
    free(packed);
    if (!array) {
        clear_exception(env);
        return;
    }
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_shown(&phone_chrome.phone, chrome);
    pthread_mutex_unlock(&phone_chrome.lock);
    (*env)->CallVoidMethod(env, skin->self, skin->chrome, array);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, array);
}

// #107: where the core put the page and the chrome's pieces, and the panels' lists. Kept for the
// UI thread's chromeBuild; Java only hears that something moved.
static void skin_panels(void *context, const PlatformPanels *panels)
{
    JavaSkin *skin = context;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_panels(&phone_chrome.phone, panels);
    pthread_mutex_unlock(&phone_chrome.lock);
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    (*env)->CallVoidMethod(env, skin->self, skin->panels);
    clear_exception(env);
}

static void skin_console(void *context, uint32_t tab, const char *text, size_t length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_console(&phone_chrome.phone, text, length);
    pthread_mutex_unlock(&phone_chrome.lock);
    jbyteArray array = bytes_of(env, text, length);
    if (!array) {
        clear_exception(env);
        return;
    }
    (*env)->CallVoidMethod(env, skin->self, skin->console, (jint)tab, array);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, array);
}

// Big-endian: i32 tab, u8 hint, i32 caret, i32 maximum length, 4 x f32 box, then the value.
static void skin_field(void *context, const PlatformField *field)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray array = NULL;
    if (field) {
        size_t size = 29 + field->value_length;
        uint8_t *packed = malloc(size);
        if (!packed)
            return;
        put_be32(packed, field->tab);
        packed[4] = (uint8_t)field->hint;
        put_be32(packed + 5, (uint32_t)field->caret);
        put_be32(packed + 9, (uint32_t)field->maximum_length);
        for (int index = 0; index < 4; index++) {
            uint32_t bits;
            memcpy(&bits, &field->box[index], 4);
            put_be32(packed + 13 + index * 4, bits);
        }
        if (field->value_length)
            memcpy(packed + 29, field->value, field->value_length);
        array = bytes_of(env, packed, size);
        free(packed);
    }
    (*env)->CallVoidMethod(env, skin->self, skin->field, array);
    clear_exception(env);
    if (array)
        (*env)->DeleteLocalRef(env, array);
}

// Big-endian: i32 tab, i32 select, i32 selected, i32 count, then per option u8 disabled + text.
static void skin_select(void *context, const PlatformSelect *select)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    size_t size = 16;
    for (uint32_t index = 0; index < select->count; index++)
        size += 5 + strlen(select->labels[index]);
    uint8_t *packed = malloc(size);
    if (!packed)
        return;
    put_be32(packed, select->tab);
    put_be32(packed + 4, select->select);
    put_be32(packed + 8, (uint32_t)select->selected);
    put_be32(packed + 12, select->count);
    size_t at = 16;
    for (uint32_t index = 0; index < select->count; index++) {
        packed[at++] = select->disabled[index];
        at += put_text(packed + at, select->labels[index]);
    }
    jbyteArray array = bytes_of(env, packed, at);
    free(packed);
    (*env)->CallVoidMethod(env, skin->self, skin->select, array);
    clear_exception(env);
    if (array)
        (*env)->DeleteLocalRef(env, array);
}

static void skin_download(void *context, uint32_t tab, const char *name, const char *type, const uint8_t *bytes, size_t length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray name_array = bytes_of(env, name, strlen(name));
    jbyteArray type_array = bytes_of(env, type, strlen(type));
    jbyteArray content = bytes_of(env, bytes, length);
    (*env)->CallVoidMethod(env, skin->self, skin->download, (jint)tab, name_array, type_array, content);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, name_array);
    (*env)->DeleteLocalRef(env, type_array);
    if (content)
        (*env)->DeleteLocalRef(env, content);
}

static void skin_command(void *context, const char *name, const char *argument, size_t length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray name_array = bytes_of(env, name, strlen(name));
    jbyteArray argument_array = bytes_of(env, argument, length);
    (*env)->CallVoidMethod(env, skin->self, skin->skin_command, name_array, argument_array);
    clear_exception(env);
    if (name_array)
        (*env)->DeleteLocalRef(env, name_array);
    if (argument_array)
        (*env)->DeleteLocalRef(env, argument_array);
}

static void skin_image_ready(void *context, uint32_t tab, uint32_t index, const uint8_t *rgba, uint32_t width, uint32_t height, uint64_t handle)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jbyteArray pixels = rgba ? bytes_of(env, rgba, (size_t)width * height * 4) : NULL;
    (*env)->CallVoidMethod(env, skin->self, skin->image_ready, (jint)tab, (jint)index, pixels, (jint)width, (jint)height, (jlong)handle);
    clear_exception(env);
    if (pixels)
        (*env)->DeleteLocalRef(env, pixels);
}

static void skin_images_dropped(void *context, uint32_t tab, const uint32_t *indices, uint32_t count)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    jintArray array = NULL;
    if (indices) {
        array = (*env)->NewIntArray(env, (jsize)count);
        if (array)
            (*env)->SetIntArrayRegion(env, array, 0, (jsize)count, (const jint *)indices);
    }
    (*env)->CallVoidMethod(env, skin->self, skin->images_dropped, (jint)tab, array);
    clear_exception(env);
    if (array)
        (*env)->DeleteLocalRef(env, array);
}

// Decode worker thread: WebP/AVIF through the skin (Android's ImageDecoder).
static int skin_decode_image(void *context, const uint8_t *bytes, size_t length, uint32_t maximum_width, uint32_t maximum_height,
                             PlatformImage *image)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return -1;
    jbyteArray array = bytes_of(env, bytes, length);
    jintArray sizes = (*env)->NewIntArray(env, 4);
    if (!array || !sizes) {
        clear_exception(env);
        return -1;
    }
    jlong handle = (*env)->CallLongMethod(env, skin->self, skin->decode_image, array, (jint)maximum_width, (jint)maximum_height, sizes);
    clear_exception(env);
    jint values[4] = {0, 0, 0, 0};
    (*env)->GetIntArrayRegion(env, sizes, 0, 4, values);
    (*env)->DeleteLocalRef(env, array);
    (*env)->DeleteLocalRef(env, sizes);
    if (handle == 0)
        return -1;
    image->pixel_width = (uint32_t)values[0];
    image->pixel_height = (uint32_t)values[1];
    image->natural_width = (uint32_t)values[2];
    image->natural_height = (uint32_t)values[3];
    image->handle = (uint64_t)handle;
    return 0;
}

static void skin_image_discard(void *context, uint64_t handle)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return;
    (*env)->CallVoidMethod(env, skin->self, skin->image_discard, (jlong)handle);
    clear_exception(env);
}

static int skin_decode_text(void *context, const char *label, const uint8_t *bytes, size_t length, char **utf8, size_t *utf8_length)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env)
        return -1;
    jstring name = (*env)->NewStringUTF(env, label);
    jbyteArray array = bytes_of(env, bytes, length);
    jbyteArray decoded = name && array ? (*env)->CallObjectMethod(env, skin->self, skin->decode_text, name, array) : NULL;
    clear_exception(env);
    if (name)
        (*env)->DeleteLocalRef(env, name);
    if (array)
        (*env)->DeleteLocalRef(env, array);
    if (!decoded)
        return -1;
    jsize size = (*env)->GetArrayLength(env, decoded);
    char *copy = malloc((size_t)size + 1);
    if (copy) {
        (*env)->GetByteArrayRegion(env, decoded, 0, size, (jbyte *)copy);
        copy[size] = 0;
    }
    (*env)->DeleteLocalRef(env, decoded);
    if (!copy)
        return -1;
    *utf8 = copy;
    *utf8_length = (size_t)size;
    return 0;
}

// Core thread (#94): one crossing per batch; Paint.getTextWidths on the Java side.
static void skin_measure_advances(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances)
{
    JavaSkin *skin = context;
    JNIEnv *env = environment(skin);
    if (!env || count > 0x7FFFFFFF)
        return;
    jintArray points = (*env)->NewIntArray(env, (jsize)count);
    jfloatArray widths = (*env)->NewFloatArray(env, (jsize)count);
    if (points && widths) {
        (*env)->SetIntArrayRegion(env, points, 0, (jsize)count, (const jint *)code_points);
        jboolean measured = (*env)->CallBooleanMethod(env, skin->self, skin->measure_advances, (jint)face, points, widths);
        if ((*env)->ExceptionCheck(env))
            measured = JNI_FALSE;
        clear_exception(env);
        // Not measured: advances keep what the core put there (negative: its estimates).
        if (measured)
            (*env)->GetFloatArrayRegion(env, widths, 0, (jsize)count, advances);
    }
    clear_exception(env);
    if (points)
        (*env)->DeleteLocalRef(env, points);
    if (widths)
        (*env)->DeleteLocalRef(env, widths);
}

// ---- tools only: media_fake.c (#89) ---------------------------------------------------------------------

static int64_t fake_clock(void *opaque)
{
    (void)opaque;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int skin_media_supports(void *context, const char *codec)
{
    return media_fake_supports(&((JavaSkin *)context)->media, codec);
}

static uint64_t skin_decoder_open(void *context, const PlatformMediaConfig *config)
{
    return media_fake_decoder_open(&((JavaSkin *)context)->media, config);
}

static int skin_decoder_feed(void *context, uint64_t decoder, const PlatformMediaSample *sample)
{
    return media_fake_decoder_feed(&((JavaSkin *)context)->media, decoder, sample);
}

static int skin_decoder_output(void *context, uint64_t decoder, PlatformMediaOutput *output)
{
    return media_fake_decoder_output(&((JavaSkin *)context)->media, decoder, output);
}

static void skin_decoder_flush(void *context, uint64_t decoder)
{
    media_fake_decoder_flush(&((JavaSkin *)context)->media, decoder);
}

static void skin_decoder_close(void *context, uint64_t decoder)
{
    media_fake_decoder_close(&((JavaSkin *)context)->media, decoder);
}

static uint64_t skin_audio_open(void *context, uint32_t sample_rate, uint32_t channels)
{
    return media_fake_audio_open(&((JavaSkin *)context)->media, sample_rate, channels);
}

static uint32_t skin_audio_write(void *context, uint64_t sink, const float *pcm, uint32_t frames)
{
    return media_fake_audio_write(&((JavaSkin *)context)->media, sink, pcm, frames);
}

static int64_t skin_audio_position(void *context, uint64_t sink)
{
    return media_fake_audio_position(&((JavaSkin *)context)->media, sink);
}

static void skin_audio_pause(void *context, uint64_t sink, int paused)
{
    media_fake_audio_pause(&((JavaSkin *)context)->media, sink, paused);
}

static void skin_audio_flush(void *context, uint64_t sink)
{
    media_fake_audio_flush(&((JavaSkin *)context)->media, sink);
}

static void skin_audio_close(void *context, uint64_t sink)
{
    media_fake_audio_close(&((JavaSkin *)context)->media, sink);
}

static void skin_media_status(void *context, char *text, size_t capacity)
{
    media_fake_status(&((JavaSkin *)context)->media, text, capacity);
}

// ---- the phone's decoders (#91): media_android.c -------------------------------------------------------
#ifdef __ANDROID__

static int phone_media_supports(void *context, const char *codec)
{
    return android_media_supports(&((JavaSkin *)context)->android_media, codec);
}

static uint64_t phone_decoder_open(void *context, const PlatformMediaConfig *config)
{
    return android_media_decoder_open(&((JavaSkin *)context)->android_media, config);
}

static int phone_decoder_feed(void *context, uint64_t decoder, const PlatformMediaSample *sample)
{
    return android_media_decoder_feed(&((JavaSkin *)context)->android_media, decoder, sample);
}

static int phone_decoder_output(void *context, uint64_t decoder, PlatformMediaOutput *output)
{
    return android_media_decoder_output(&((JavaSkin *)context)->android_media, decoder, output);
}

static void phone_decoder_flush(void *context, uint64_t decoder)
{
    android_media_decoder_flush(&((JavaSkin *)context)->android_media, decoder);
}

static void phone_decoder_close(void *context, uint64_t decoder)
{
    android_media_decoder_close(&((JavaSkin *)context)->android_media, decoder);
}

static uint64_t phone_audio_open(void *context, uint32_t sample_rate, uint32_t channels)
{
    return android_media_audio_open(&((JavaSkin *)context)->android_media, sample_rate, channels);
}

static uint32_t phone_audio_write(void *context, uint64_t sink, const float *pcm, uint32_t frames)
{
    return android_media_audio_write(&((JavaSkin *)context)->android_media, sink, pcm, frames);
}

static int64_t phone_audio_position(void *context, uint64_t sink)
{
    return android_media_audio_position(&((JavaSkin *)context)->android_media, sink);
}

static void phone_audio_pause(void *context, uint64_t sink, int paused)
{
    android_media_audio_pause(&((JavaSkin *)context)->android_media, sink, paused);
}

static void phone_audio_flush(void *context, uint64_t sink)
{
    android_media_audio_flush(&((JavaSkin *)context)->android_media, sink);
}

static void phone_audio_volume(void *context, uint64_t sink, float gain)
{
    android_media_audio_volume(&((JavaSkin *)context)->android_media, sink, gain);
}

static void phone_audio_close(void *context, uint64_t sink)
{
    android_media_audio_close(&((JavaSkin *)context)->android_media, sink);
}

static void phone_video_frame(void *context, uint32_t surface, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t stride,
                              uint64_t handle)
{
    android_media_video_frame(&((JavaSkin *)context)->android_media, surface, bgra, width, height, stride, handle);
}

// #108: the core's media thread calls the decoders, the AAudio sink and the skin's video calls;
// attached here at its start, detached by the thread key's destructor when it ends.
static void phone_media_thread_begin(void *context)
{
    environment((JavaSkin *)context);
}

static void phone_media_status(void *context, char *text, size_t capacity)
{
    android_media_status(&((JavaSkin *)context)->android_media, text, capacity);
}

#endif

// ---- natives --------------------------------------------------------------------------------------------

typedef struct JavaBrowser {
    Browser *browser;
    JavaSkin skin;
} JavaBrowser;

static Browser *core(jlong handle)
{
    return handle ? ((JavaBrowser *)(intptr_t)handle)->browser : NULL;
}

static char *copy_utf(JNIEnv *env, jstring text)
{
    if (!text)
        return NULL;
    const char *chars = (*env)->GetStringUTFChars(env, text, NULL);
    if (!chars)
        return NULL;
    char *copy = strdup(chars);
    (*env)->ReleaseStringUTFChars(env, text, chars);
    return copy;
}

static char *copy_bytes(JNIEnv *env, jbyteArray array, size_t *length)
{
    *length = 0;
    if (!array)
        return NULL;
    jsize size = (*env)->GetArrayLength(env, array);
    char *copy = malloc((size_t)size + 1);
    if (!copy)
        return NULL;
    (*env)->GetByteArrayRegion(env, array, 0, size, (jbyte *)copy);
    copy[size] = 0;
    *length = (size_t)size;
    return copy;
}

#define METHOD(field, name, signature)                                                     \
    do {                                                                                   \
        skin->field = (*env)->GetMethodID(env, type, name, signature);                    \
        if (!skin->field) {                                                                \
            clear_exception(env);                                                          \
            return -1;                                                                     \
        }                                                                                  \
    } while (0)

static int find_methods(JNIEnv *env, jclass type, JavaSkin *skin)
{
    METHOD(fetch_start, "fetchStart", "(ILjava/lang/String;Ljava/lang/String;[B[BIIZ)V");
    METHOD(fetch_cancel, "fetchCancel", "(I)V");
    METHOD(ws_open, "wsOpen", "(ILjava/lang/String;Ljava/lang/String;[BI)V");
    METHOD(ws_send, "wsSend", "(IZ[B)V");
    METHOD(ws_close, "wsClose", "(II[B)V");
    METHOD(wake, "wakeFromCore", "()V");
    METHOD(request_frame, "requestFrame", "()V");
    METHOD(present, "present", "(I[BFFII)V");
    METHOD(chrome, "chrome", "([B)V");
    METHOD(console, "console", "(I[B)V");
    METHOD(field, "field", "([B)V");
    METHOD(select, "select", "([B)V");
    METHOD(download, "download", "(I[B[B[B)V");
    METHOD(skin_command, "skinCommand", "([B[B)V");
    METHOD(image_ready, "imageReady", "(II[BIIJ)V");
    METHOD(images_dropped, "imagesDropped", "(I[I)V");
    METHOD(decode_image, "decodeImage", "([BII[I)J");
    METHOD(image_discard, "imageDiscard", "(J)V");
    METHOD(decode_text, "decodeText", "(Ljava/lang/String;[B)[B");
    METHOD(measure_advances, "measureAdvances", "(I[I[F)Z");
    METHOD(panels, "panels", "()V");
    return 0;
}

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_Browser_create(JNIEnv *env, jclass type, jobject self, jstring files_directory,
                                                                 jstring cache_directory, jlong script_cache_bytes, jfloatArray font_metrics,
                                                                 jstring user_agent, jstring honest_user_agent, jstring accept_language,
                                                                 jbyteArray environment_json,
                                                                 jbyteArray prelude, jobjectArray module_names, jobjectArray module_sources,
                                                                 jboolean restore_session, jfloat width, jfloat height, jfloat density,
                                                                 jint tool_flags)
{
    JavaBrowser *java = calloc(1, sizeof *java);
    if (!java)
        return 0;
    JavaSkin *skin = &java->skin;
    jclass object_class = (*env)->GetObjectClass(env, self);
    if ((*env)->GetJavaVM(env, &skin->vm) != 0 || find_methods(env, object_class, skin) != 0) {
        free(java);
        return 0;
    }
    (void)type;
    skin->self = (*env)->NewGlobalRef(env, self);
    FontMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    int have_metrics = 0;
    jsize expected = FONT_FACE_COUNT * FONT_TABLE_SIZE + FONT_FACE_COUNT + 1;
    if (font_metrics && (*env)->GetArrayLength(env, font_metrics) >= expected) {
        jfloat *values = (*env)->GetFloatArrayElements(env, font_metrics, NULL);
        if (values) {
            for (int face = 0; face < FONT_FACE_COUNT; face++) {
                for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
                    metrics.advance[face][code_point] = values[face * FONT_TABLE_SIZE + code_point];
                metrics.fallback_advance[face] = values[FONT_FACE_COUNT * FONT_TABLE_SIZE + face];
            }
            metrics.wide_advance = values[FONT_FACE_COUNT * FONT_TABLE_SIZE + FONT_FACE_COUNT];
            (*env)->ReleaseFloatArrayElements(env, font_metrics, values, JNI_ABORT);
            have_metrics = 1;
            pthread_mutex_lock(&phone_chrome.lock);
            phone_chrome.metrics = metrics;
            pthread_mutex_unlock(&phone_chrome.lock);
        }
    }
    char *files = copy_utf(env, files_directory);
    char *cache = copy_utf(env, cache_directory);
    char *agent = copy_utf(env, user_agent);
    char *honest_agent = honest_user_agent ? copy_utf(env, honest_user_agent) : NULL;
    char *language = copy_utf(env, accept_language);
    size_t environment_length = 0;
    char *environment_text = copy_bytes(env, environment_json, &environment_length);
    size_t prelude_length = 0;
    char *prelude_text = copy_bytes(env, prelude, &prelude_length);
    jsize module_count = module_names ? (*env)->GetArrayLength(env, module_names) : 0;
    BrowserModule *modules = calloc((size_t)(module_count > 0 ? module_count : 1), sizeof *modules);
    for (jsize index = 0; modules && index < module_count; index++) {
        jstring name = (*env)->GetObjectArrayElement(env, module_names, index);
        jbyteArray source = (*env)->GetObjectArrayElement(env, module_sources, index);
        modules[index].name = copy_utf(env, name);
        modules[index].source = copy_bytes(env, source, &modules[index].length);
        (*env)->DeleteLocalRef(env, name);
        (*env)->DeleteLocalRef(env, source);
    }
    Platform platform;
    memset(&platform, 0, sizeof platform);
    platform.context = skin;
    platform.fetch_start = skin_fetch_start;
    platform.fetch_cancel = skin_fetch_cancel;
    platform.ws_open = skin_ws_open;
    platform.ws_send = skin_ws_send;
    platform.ws_close = skin_ws_close;
    platform.wake = skin_wake;
    platform.request_frame = skin_request_frame;
    platform.present = skin_present;
    platform.chrome = skin_chrome;
    platform.panels = skin_panels;
    platform.console = skin_console;
    platform.field = skin_field;
    platform.select = skin_select;
    platform.download = skin_download;
    platform.command = skin_command;
    platform.image_ready = skin_image_ready;
    platform.images_dropped = skin_images_dropped;
    platform.decode_image = skin_decode_image;
    platform.image_discard = skin_image_discard;
    platform.decode_text = skin_decode_text;
    platform.measure_advances = skin_measure_advances;
    if (tool_flags & 2) {
        media_fake_init(&skin->media, fake_clock, NULL);
        platform.media_supports = skin_media_supports;
        platform.decoder_open = skin_decoder_open;
        platform.decoder_feed = skin_decoder_feed;
        platform.decoder_output = skin_decoder_output;
        platform.decoder_flush = skin_decoder_flush;
        platform.decoder_close = skin_decoder_close;
        platform.audio_open = skin_audio_open;
        platform.audio_write = skin_audio_write;
        platform.audio_position = skin_audio_position;
        platform.audio_pause = skin_audio_pause;
        platform.audio_flush = skin_audio_flush;
        platform.audio_close = skin_audio_close;
        platform.media_status = skin_media_status;
    } else {
#ifdef __ANDROID__
        android_media_init(&skin->android_media, env, skin->vm, skin->self);
        platform.media_supports = phone_media_supports;
        platform.decoder_open = phone_decoder_open;
        platform.decoder_feed = phone_decoder_feed;
        platform.decoder_output = phone_decoder_output;
        platform.decoder_flush = phone_decoder_flush;
        platform.decoder_close = phone_decoder_close;
        platform.audio_open = phone_audio_open;
        platform.audio_write = phone_audio_write;
        platform.audio_position = phone_audio_position;
        platform.audio_pause = phone_audio_pause;
        platform.audio_flush = phone_audio_flush;
        platform.audio_volume = phone_audio_volume;
        platform.audio_close = phone_audio_close;
        platform.video_frame = phone_video_frame;
        platform.media_status = phone_media_status;
        // Page script holding the core thread no longer stops the pictures (#108).
        platform.media_threaded = 1;
        platform.media_thread_begin = phone_media_thread_begin;
#endif
    }
    BrowserConfig config;
    memset(&config, 0, sizeof config);
    config.platform = platform;
    config.files_directory = files;
    config.cache_directory = cache;
    config.script_cache_bytes = (uint64_t)script_cache_bytes;
    config.engine_id = BROWSER_ENGINE_ID;
    config.font_metrics = have_metrics ? &metrics : NULL;
    config.user_agent = agent;
    config.honest_user_agent = honest_agent;
    config.build_platform = "Android";
    config.accept_language = language;
    config.environment_json = environment_text;
    config.environment_length = environment_length;
    config.prelude = prelude_text;
    config.prelude_length = prelude_length;
    config.modules = modules;
    config.module_count = modules ? (uint32_t)module_count : 0;
    config.restore_session = restore_session;
    config.open_tab = 1;
    config.viewport_width = width;
    config.viewport_height = height;
    config.device_pixel_ratio = density;
    config.load_all_images = (tool_flags & 1) != 0;
    config.autoplay_allowed = (tool_flags & 4) != 0;
    // #107: this is the phone's skin: its shipped layout has the toolbar at the bottom (drawn by the
    // core only when android.chrome is core; until a skin posts an area nothing is laid out).
    config.phone_layout = 1;
    java->browser = browser_create(&config);
    free(files);
    free(cache);
    free(agent);
    free(honest_agent);
    free(language);
    free(environment_text);
    free(prelude_text);
    for (jsize index = 0; modules && index < module_count; index++) {
        free((char *)modules[index].name);
        free((char *)modules[index].source);
    }
    free(modules);
    if (!java->browser) {
        (*env)->DeleteGlobalRef(env, skin->self);
        free(java);
        return 0;
    }
    return (jlong)(intptr_t)java;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_Browser_destroy(JNIEnv *env, jclass type, jlong handle)
{
    (void)type;
    JavaBrowser *java = (JavaBrowser *)(intptr_t)handle;
    if (!java)
        return;
    browser_destroy(java->browser);
    media_fake_free(&java->skin.media);
#ifdef __ANDROID__
    android_media_free(&java->skin.android_media);
#endif
    (*env)->DeleteGlobalRef(env, java->skin.self);
    free(java);
}

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_Browser_run(JNIEnv *env, jclass type, jlong handle)
{
    (void)env;
    (void)type;
    Browser *browser = core(handle);
    return browser ? (jlong)browser_run(browser) : -1;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postFetchComplete(JNIEnv *env, jclass type, jlong handle, jint id, jint status,
                                                                                 jbyteArray headers, jbyteArray body, jint body_length,
                                                                                 jbyteArray error)
{
    (void)type;
    Browser *browser = core(handle);
    if (!browser)
        return JNI_FALSE;
    // Everything that is a JNI call happens before the critical section: no JNI inside it.
    size_t error_length = 0;
    char *error_text = copy_bytes(env, error, &error_length);
    jbyte *header_bytes = headers ? (*env)->GetByteArrayElements(env, headers, NULL) : NULL;
    jsize header_length = headers ? (*env)->GetArrayLength(env, headers) : 0;
    jbyte *body_bytes = body ? (*env)->GetPrimitiveArrayCritical(env, body, NULL) : NULL;
    int was_empty = browser_post_fetch_complete(browser, (uint32_t)id, status, (const char *)header_bytes, (size_t)header_length,
                                                (const uint8_t *)body_bytes, body_bytes ? (size_t)body_length : 0, error_text);
    if (body_bytes)
        (*env)->ReleasePrimitiveArrayCritical(env, body, body_bytes, JNI_ABORT);
    if (header_bytes)
        (*env)->ReleaseByteArrayElements(env, headers, header_bytes, JNI_ABORT);
    free(error_text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postFetchHead(JNIEnv *env, jclass type, jlong handle, jint id, jint status,
                                                                             jbyteArray headers)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    size_t length = 0;
    char *text = copy_bytes(env, headers, &length);
    int was_empty = browser_post_fetch_head(core(handle), (uint32_t)id, status, text, length);
    free(text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postFetchBody(JNIEnv *env, jclass type, jlong handle, jint id, jbyteArray bytes,
                                                                             jint length)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    jbyte *data = (*env)->GetPrimitiveArrayCritical(env, bytes, NULL);
    if (!data)
        return JNI_FALSE;
    int was_empty = browser_post_fetch_body(core(handle), (uint32_t)id, (const uint8_t *)data, (size_t)length);
    (*env)->ReleasePrimitiveArrayCritical(env, bytes, data, JNI_ABORT);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postFetchEnd(JNIEnv *env, jclass type, jlong handle, jint id, jbyteArray error)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    size_t length = 0;
    char *text = copy_bytes(env, error, &length);
    int was_empty = browser_post_fetch_end(core(handle), (uint32_t)id, text);
    free(text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

// ---- WebSocket natives (#196) -------------------------------------------------------------------
// One JavaWebSocket per connection, created by Browser.wsNew and freed by wsFree. The Java socket thread
// owns it and serializes every call (its monitor), so nothing here locks. The sink posts into the core
// from whichever thread made the call and remembers whether the core's inbox was empty, which is the
// caller's cue to wake it; no JNI call happens inside the sink.

typedef struct JavaWebSocket {
    WebSocketConnection connection;
    Browser *browser;
    uint32_t id;
    int wake;
} JavaWebSocket;

enum {
    JAVA_WS_FEED = 0,
    JAVA_WS_TEXT,
    JAVA_WS_BINARY,
    JAVA_WS_CLOSE,
    JAVA_WS_ENDED,
};

// What wsStep returns: bit 0 the connection is finished (CLOSED was posted), bit 1 the core must be
// woken, bits 4 and up the phase (WEBSOCKET_PHASE_*), so the thread knows when the handshake is over.
enum {
    JAVA_WS_FINISHED = 1,
    JAVA_WS_WAKE = 2,
    JAVA_WS_PHASE_SHIFT = 4,
};

static void java_ws_sink(void *context, const WebSocketEvent *event)
{
    JavaWebSocket *socket = context;
    int was_empty = 0;
    switch (event->kind) {
    case WEBSOCKET_EVENT_OPEN:
        was_empty = browser_post_ws_open(socket->browser, socket->id, event->protocol, event->protocol_length, event->headers, event->headers_length);
        break;
    case WEBSOCKET_EVENT_MESSAGE:
        was_empty = browser_post_ws_message(socket->browser, socket->id, event->binary, event->bytes, event->length);
        break;
    case WEBSOCKET_EVENT_ERROR:
        was_empty = browser_post_ws_error(socket->browser, socket->id);
        break;
    case WEBSOCKET_EVENT_CLOSED:
        // Exactly one, whatever ended the connection (websocket.c guarantees it): the core frees the entry on it.
        was_empty = browser_post_ws_closed(socket->browser, socket->id, event->code, event->reason, event->reason_length, event->clean);
        break;
    }
    if (was_empty)
        socket->wake = 1;
}

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_Browser_wsNew(JNIEnv *env, jclass type, jlong handle, jint id, jbyteArray host_header, jbyteArray target,
                                                                jbyteArray protocols, jbyteArray headers, jint maximum_message_bytes)
{
    (void)type;
    Browser *browser = core(handle);
    if (!browser)
        return 0;
    size_t host_length = 0;
    size_t target_length = 0;
    size_t protocols_length = 0;
    size_t headers_length = 0;
    char *host_text = copy_bytes(env, host_header, &host_length);
    char *target_text = copy_bytes(env, target, &target_length);
    char *protocols_text = copy_bytes(env, protocols, &protocols_length);
    char *headers_text = copy_bytes(env, headers, &headers_length);
    JavaWebSocket *socket = calloc(1, sizeof *socket);
    if (socket && host_text && target_text) {
        socket->browser = browser;
        socket->id = (uint32_t)id;
        websocket_init(&socket->connection, (size_t)maximum_message_bytes);
        if (websocket_request(&socket->connection, host_text, target_text, protocols_text, headers_text ? headers_text : "", headers_length) != 0) {
            // Out of memory building the request: the page sees a failed connection, not silence.
            websocket_transport_ended(&socket->connection, java_ws_sink, socket);
        }
    } else {
        // Nothing to hand back to the thread, so the failure is posted here; the caller wakes the core
        // when it sees a zero.
        free(socket);
        socket = NULL;
        browser_post_ws_error(browser, (uint32_t)id);
        browser_post_ws_closed(browser, (uint32_t)id, 1006, "", 0, 0);
    }
    free(host_text);
    free(target_text);
    free(protocols_text);
    free(headers_text);
    return (jlong)(intptr_t)socket;
}

// One input to the state machine; see JAVA_WS_*. TEXT and BINARY carry a message, CLOSE a code (0: none)
// and reason, FEED the bytes the socket delivered, ENDED says the transport is gone.
JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_wsStep(JNIEnv *env, jclass type, jlong handle, jint kind, jint code, jbyteArray bytes)
{
    (void)type;
    JavaWebSocket *socket = (JavaWebSocket *)(intptr_t)handle;
    if (!socket)
        return JAVA_WS_FINISHED;
    size_t length = 0;
    char *data = copy_bytes(env, bytes, &length);
    socket->wake = 0;
    WebSocketConnection *connection = &socket->connection;
    switch (kind) {
    case JAVA_WS_FEED:
        websocket_feed(connection, (const uint8_t *)data, length, java_ws_sink, socket);
        break;
    case JAVA_WS_TEXT:
    case JAVA_WS_BINARY:
        websocket_send(connection, kind == JAVA_WS_BINARY, (const uint8_t *)data, length);
        break;
    case JAVA_WS_CLOSE:
        if (connection->phase == WEBSOCKET_PHASE_HANDSHAKE) {
            // close() before the upgrade was answered: the standard fails the connection.
            websocket_transport_ended(connection, java_ws_sink, socket);
        } else {
            websocket_close(connection, code, data, length);
        }
        break;
    case JAVA_WS_ENDED:
        websocket_transport_ended(connection, java_ws_sink, socket);
        break;
    }
    free(data);
    int flags = connection->phase << JAVA_WS_PHASE_SHIFT;
    if (connection->phase == WEBSOCKET_PHASE_FINISHED)
        flags |= JAVA_WS_FINISHED;
    if (socket->wake)
        flags |= JAVA_WS_WAKE;
    return flags;
}

// The bytes the thread must write, or null. They are handed over: the thread writes them or the
// connection is dead.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_wsTake(JNIEnv *env, jclass type, jlong handle)
{
    (void)type;
    JavaWebSocket *socket = (JavaWebSocket *)(intptr_t)handle;
    if (!socket)
        return NULL;
    size_t length = 0;
    const uint8_t *output = websocket_output(&socket->connection, &length);
    if (length == 0)
        return NULL;
    jbyteArray array = bytes_of(env, output, length);
    websocket_output_taken(&socket->connection, length);
    return array;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_Browser_wsFree(JNIEnv *env, jclass type, jlong handle)
{
    (void)env;
    (void)type;
    JavaWebSocket *socket = (JavaWebSocket *)(intptr_t)handle;
    if (!socket)
        return;
    websocket_free(&socket->connection);
    free(socket);
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postFrame(JNIEnv *env, jclass type, jlong handle, jdouble time_ms)
{
    (void)env;
    (void)type;
    return core(handle) && browser_post_frame(core(handle), time_ms) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postViewport(JNIEnv *env, jclass type, jlong handle, jfloat width, jfloat height,
                                                                            jfloat scroll_x, jfloat scroll_y, jfloat density)
{
    (void)env;
    (void)type;
    return core(handle) && browser_post_viewport(core(handle), width, height, scroll_x, scroll_y, density) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postPanelArea(JNIEnv *env, jclass type, jlong handle, jfloat width, jfloat height,
                                                                             jint flags)
{
    (void)env;
    (void)type;
    return core(handle) && browser_post_panel_area(core(handle), width, height, flags) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postPanelInput(JNIEnv *env, jclass type, jlong handle, jint panel, jint kind, jfloat x,
                                                                              jfloat y, jint delta)
{
    (void)env;
    (void)type;
    return core(handle) && browser_post_panel_input(core(handle), (uint32_t)panel, kind, x, y, delta) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postTap(JNIEnv *env, jclass type, jlong handle, jfloat x, jfloat y, jbyteArray href)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    size_t length = 0;
    char *text = copy_bytes(env, href, &length);
    int was_empty = browser_post_tap(core(handle), x, y, text);
    free(text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

typedef int TextPost(Browser *browser, const char *text, size_t length);

static jboolean post_bytes(JNIEnv *env, jlong handle, jbyteArray bytes, TextPost *post)
{
    size_t length = 0;
    if (!core(handle))
        return JNI_FALSE;
    char *text = copy_bytes(env, bytes, &length);
    if (!text)
        return JNI_FALSE;
    int was_empty = post(core(handle), text, length);
    free(text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postNavigate(JNIEnv *env, jclass type, jlong handle, jbyteArray url)
{
    (void)type;
    return post_bytes(env, handle, url, browser_post_navigate);
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postConsoleLine(JNIEnv *env, jclass type, jlong handle, jbyteArray text)
{
    (void)type;
    return post_bytes(env, handle, text, browser_post_console_line);
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postSimple(JNIEnv *env, jclass type, jlong handle, jint what, jint argument)
{
    (void)env;
    (void)type;
    Browser *browser = core(handle);
    int was_empty = 0;
    if (!browser)
        return JNI_FALSE;
    // 0-5 and 9 were user actions; they are commands now (#85).
    switch (what) {
    case 6:
        was_empty = browser_post_enter(browser);
        break;
    case 7:
        was_empty = browser_post_blur(browser);
        break;
    case 8:
        was_empty = browser_post_console_open(browser, argument);
        break;
    case 10:
        was_empty = browser_post_pause(browser);
        break;
    default:
        break;
    }
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postEdit(JNIEnv *env, jclass type, jlong handle, jstring text, jint caret,
                                                                        jint composition_start, jint composition_end)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    jsize units = (*env)->GetStringLength(env, text);
    const jchar *chars = (*env)->GetStringChars(env, text, NULL);
    if (!chars)
        return JNI_FALSE;
    int was_empty = browser_post_edit(core(handle), (const uint16_t *)chars, (size_t)units, caret, composition_start, composition_end);
    (*env)->ReleaseStringChars(env, text, chars);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postChooseOption(JNIEnv *env, jclass type, jlong handle, jint select, jint index)
{
    (void)env;
    (void)type;
    return core(handle) && browser_post_choose_option(core(handle), (uint32_t)select, index) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_postCommand(JNIEnv *env, jclass type, jlong handle, jbyteArray name,
                                                                           jbyteArray argument)
{
    (void)type;
    if (!core(handle))
        return JNI_FALSE;
    size_t name_length = 0;
    size_t argument_length = 0;
    char *name_text = copy_bytes(env, name, &name_length);
    char *argument_text = argument ? copy_bytes(env, argument, &argument_length) : NULL;
    int was_empty = name_text ? browser_post_command(core(handle), name_text, argument_text ? argument_text : "", argument_length) : 0;
    free(name_text);
    free(argument_text);
    return was_empty ? JNI_TRUE : JNI_FALSE;
}

// The URL field's palette (browser.h browser_palette), any thread. Big-endian: i32 mode, i32
// count, text argument, then per entry texts name, label, description and i32 argument kind.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_palette(JNIEnv *env, jclass type, jbyteArray typed)
{
    (void)type;
    size_t length = 0;
    char *text = copy_bytes(env, typed, &length);
    if (!text)
        return NULL;
    BrowserPalette palette;
    browser_palette(text, length, &palette);
    size_t size = 12 + palette.argument_length;
    for (uint32_t index = 0; index < palette.count; index++) {
        const BrowserCommand *command = &browser_commands[palette.entries[index].command];
        size += 16 + strlen(command->name) + strlen(palette.entries[index].label) + strlen(command->description);
    }
    uint8_t *packed = malloc(size);
    if (!packed) {
        free(text);
        return NULL;
    }
    put_be32(packed, (uint32_t)palette.mode);
    put_be32(packed + 4, palette.count);
    put_be32(packed + 8, (uint32_t)palette.argument_length);
    memcpy(packed + 12, palette.argument, palette.argument_length);
    size_t at = 12 + palette.argument_length;
    for (uint32_t index = 0; index < palette.count; index++) {
        const BrowserCommand *command = &browser_commands[palette.entries[index].command];
        at += put_text(packed + at, command->name);
        at += put_text(packed + at, palette.entries[index].label);
        at += put_text(packed + at, command->description);
        put_be32(packed + at, (uint32_t)command->argument);
        at += 4;
    }
    free(text);
    jbyteArray array = bytes_of(env, packed, at);
    free(packed);
    return array;
}

// ---- core-thread queries (tools and the export) -------------------------------------------------------

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_activeTab(JNIEnv *env, jclass type, jlong handle)
{
    (void)env;
    (void)type;
    return (jint)browser_active_tab(core(handle));
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_Browser_tabLoading(JNIEnv *env, jclass type, jlong handle, jint tab)
{
    (void)env;
    (void)type;
    return browser_tab_loading(core(handle), (uint32_t)tab) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_tabBusy(JNIEnv *env, jclass type, jlong handle, jint tab)
{
    (void)env;
    (void)type;
    return (jint)browser_tab_busy(core(handle), (uint32_t)tab);
}

// [u8 is_exception] + UTF-8 text.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_evaluate(JNIEnv *env, jclass type, jlong handle, jint tab, jbyteArray source,
                                                                          jstring name)
{
    (void)type;
    size_t length = 0;
    char *text = copy_bytes(env, source, &length);
    char *label = copy_utf(env, name);
    JsResult result = browser_evaluate(core(handle), (uint32_t)tab, text ? text : "", length, label ? label : "<eval>");
    free(text);
    free(label);
    size_t total = 1 + result.length;
    uint8_t *packed = malloc(total);
    jbyteArray output = NULL;
    if (packed) {
        packed[0] = (uint8_t)(result.is_exception != 0);
        if (result.length)
            memcpy(packed + 1, result.text, result.length);
        output = bytes_of(env, packed, total);
        free(packed);
    }
    js_result_free(&result);
    return output;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_layout(JNIEnv *env, jclass type, jlong handle, jint tab, jfloat width)
{
    (void)type;
    size_t length = 0;
    const char *list = browser_layout(core(handle), (uint32_t)tab, width, &length);
    return list ? bytes_of(env, list, length) : NULL;
}

// 0 console, 1 URL, 2 title, 3 recent navigations.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_text(JNIEnv *env, jclass type, jlong handle, jint what, jint tab)
{
    (void)type;
    Browser *browser = core(handle);
    if (what == 0) {
        size_t length = 0;
        const char *console = browser_tab_console(browser, (uint32_t)tab, &length);
        return bytes_of(env, console, length);
    }
    if (what == 1) {
        const char *url = browser_tab_url(browser, (uint32_t)tab);
        return bytes_of(env, url, strlen(url));
    }
    if (what == 2) {
        const char *title = browser_tab_title(browser, (uint32_t)tab);
        return bytes_of(env, title, strlen(title));
    }
    char recent[8192];
    size_t length = browser_recent_navigations(browser, recent, sizeof recent);
    return bytes_of(env, recent, length);
}

JNIEXPORT jlongArray JNICALL Java_dev_meliksah_browser_Browser_counters(JNIEnv *env, jclass type, jlong handle)
{
    (void)type;
    BrowserCounters counters;
    browser_counters(core(handle), &counters);
    jlong values[8] = {(jlong)counters.posts,    (jlong)counters.runs,    (jlong)counters.platform_calls, (jlong)counters.fetches,
                       (jlong)counters.presents, (jlong)counters.chromes, (jlong)counters.fetch_slots,    (jlong)counters.fetch_slots_in_use};
    jlongArray array = (*env)->NewLongArray(env, 8);
    if (array)
        (*env)->SetLongArrayRegion(env, array, 0, 8, values);
    return array;
}

// ---- #107: the phone's core-drawn chrome, for MainActivity on the UI thread -------------------------------
//
// Every call takes phone_chrome.lock: the core thread writes the shown state under it. An action
// crosses as big-endian i32 kind, keyboard, panel, panel kind, f32 x, y, i32 delta, then the texts
// command and argument (u32 length + UTF-8), Browser.ChromeAction's parse.

static jbyteArray action_bytes(JNIEnv *env, const ChromeAction *action)
{
    const char *command = action->command ? action->command : "";
    size_t command_length = strlen(command);
    size_t argument_length = action->argument ? action->argument_length : 0;
    size_t size = 7 * 4 + 4 + command_length + 4 + argument_length;
    uint8_t *packed = malloc(size);
    if (!packed)
        return NULL;
    uint32_t bits;
    put_be32(packed, (uint32_t)action->kind);
    put_be32(packed + 4, (uint32_t)action->keyboard);
    put_be32(packed + 8, action->panel);
    put_be32(packed + 12, (uint32_t)action->panel_kind);
    memcpy(&bits, &action->x, 4);
    put_be32(packed + 16, bits);
    memcpy(&bits, &action->y, 4);
    put_be32(packed + 20, bits);
    put_be32(packed + 24, (uint32_t)action->delta);
    size_t at = 28;
    put_be32(packed + at, (uint32_t)command_length);
    memcpy(packed + at + 4, command, command_length);
    at += 4 + command_length;
    put_be32(packed + at, (uint32_t)argument_length);
    if (argument_length)
        memcpy(packed + at + 4, action->argument, argument_length);
    at += 4 + argument_length;
    jbyteArray array = bytes_of(env, packed, at);
    free(packed);
    return array;
}

// Rebuilds the chrome for a window of width x height CSS px; returns its display list (layout.h's
// format, DisplayList.parse) and puts chrome_phone_build's keyboard answer in result[0].
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeBuild(JNIEnv *env, jclass type, jfloat width, jfloat height, jintArray result)
{
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    // A core created without the skin's measurements (host tools): half an em per character, as
    // the core itself assumes then.
    if (phone_chrome.metrics.advance[FONT_FACE_REGULAR]['n'] == 0) {
        for (int face = 0; face < FONT_FACE_COUNT; face++) {
            for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
                phone_chrome.metrics.advance[face][code_point] = 0.5f;
            phone_chrome.metrics.fallback_advance[face] = 0.5f;
        }
        phone_chrome.metrics.wide_advance = 1.0f;
    }
    int keyboard = chrome_phone_build(&phone_chrome.phone, width, height, &phone_chrome.metrics);
    jbyteArray array = bytes_of(env, phone_chrome.phone.view.list, phone_chrome.phone.view.list_length);
    pthread_mutex_unlock(&phone_chrome.lock);
    if (result && (*env)->GetArrayLength(env, result) > 0) {
        jint value = keyboard;
        (*env)->SetIntArrayRegion(env, result, 0, 1, &value);
    }
    return array;
}

// The page's rect, CSS px: x, y, width, height.
JNIEXPORT jfloatArray JNICALL Java_dev_meliksah_browser_Browser_chromePage(JNIEnv *env, jclass type)
{
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    ChromeRect page = chrome_phone_page(&phone_chrome.phone);
    pthread_mutex_unlock(&phone_chrome.lock);
    jfloat values[4] = {page.x, page.y, page.width, page.height};
    jfloatArray array = (*env)->NewFloatArray(env, 4);
    if (array)
        (*env)->SetFloatArrayRegion(env, array, 0, 4, values);
    return array;
}

// The panels' rects and lists: i32 count, then per panel i32 id, f32 x, y, width, height, i32
// length and the list's bytes. NULL with none.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromePanels(JNIEnv *env, jclass type)
{
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    const ChromePhone *phone = &phone_chrome.phone;
    jbyteArray array = NULL;
    size_t size = 4;
    for (uint32_t index = 0; index < phone->panel_count; index++)
        size += 6 * 4 + phone->panels[index].length;
    uint8_t *packed = phone->panel_count ? malloc(size) : NULL;
    if (packed) {
        put_be32(packed, phone->panel_count);
        size_t at = 4;
        for (uint32_t index = 0; index < phone->panel_count; index++) {
            const ChromePhonePanel *panel = &phone->panels[index];
            float rect[4] = {panel->rect.x, panel->rect.y, panel->rect.width, panel->rect.height};
            put_be32(packed + at, panel->id);
            at += 4;
            for (int side = 0; side < 4; side++) {
                uint32_t bits;
                memcpy(&bits, &rect[side], 4);
                put_be32(packed + at, bits);
                at += 4;
            }
            put_be32(packed + at, (uint32_t)panel->length);
            at += 4;
            memcpy(packed + at, panel->list, panel->length);
            at += panel->length;
        }
        array = bytes_of(env, packed, at);
        free(packed);
    }
    pthread_mutex_unlock(&phone_chrome.lock);
    return array;
}

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_chromeAreaFlags(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    int flags = chrome_phone_area_flags(&phone_chrome.phone);
    pthread_mutex_unlock(&phone_chrome.lock);
    return flags;
}

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_chromeOwner(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env;
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    int owner = chrome_phone_owner(&phone_chrome.phone, x, y);
    pthread_mutex_unlock(&phone_chrome.lock);
    return owner;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeTouch(JNIEnv *env, jclass type, jint kind, jfloat x, jfloat y, jfloat dx, jfloat dy)
{
    (void)type;
    ChromeTouch touch = {(ChromeTouchKind)kind, x, y, dx, dy};
    ChromeAction action;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_touch(&phone_chrome.phone, &touch, &action);
    jbyteArray array = action_bytes(env, &action);
    pthread_mutex_unlock(&phone_chrome.lock);
    return array;
}

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_Browser_chromePageTapped(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    pthread_mutex_lock(&phone_chrome.lock);
    int left = chrome_phone_page_tapped(&phone_chrome.phone);
    pthread_mutex_unlock(&phone_chrome.lock);
    return left;
}

// The skin's text field (the IME's) changed: its UTF-8 text and byte offsets.
JNIEXPORT void JNICALL Java_dev_meliksah_browser_Browser_chromeMirror(JNIEnv *env, jclass type, jbyteArray text, jint selection_start,
                                                                     jint selection_end, jint composition_start, jint composition_end)
{
    (void)type;
    size_t length = 0;
    char *bytes = copy_bytes(env, text, &length);
    if (!bytes)
        return;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_mirror(&phone_chrome.phone, bytes, length, selection_start < 0 ? 0 : (size_t)selection_start,
                        selection_end < 0 ? 0 : (size_t)selection_end, composition_start < 0 ? 0 : (size_t)composition_start,
                        composition_end < 0 ? 0 : (size_t)composition_end);
    pthread_mutex_unlock(&phone_chrome.lock);
    free(bytes);
}

// The focused editor for the skin's text field to load: i32 which (1 the URL field, 2 the
// console input), i32 selection start, end (bytes), then the UTF-8 text. NULL when no editor has
// the keyboard.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeEditor(JNIEnv *env, jclass type)
{
    (void)type;
    jbyteArray array = NULL;
    pthread_mutex_lock(&phone_chrome.lock);
    const ChromeLineEditor *editor = chrome_phone_editor(&phone_chrome.phone);
    uint8_t *packed = editor ? malloc(12 + editor->length) : NULL;
    if (packed) {
        size_t start = editor->select_all ? 0 : editor->selection_start;
        size_t end = editor->select_all ? editor->length : editor->selection_end;
        if (end <= start) {
            start = editor->caret;
            end = editor->caret;
        }
        put_be32(packed, editor == &phone_chrome.phone.view.url_editor ? 1 : 2);
        put_be32(packed + 4, (uint32_t)start);
        put_be32(packed + 8, (uint32_t)end);
        memcpy(packed + 12, editor->text, editor->length);
        array = bytes_of(env, packed, 12 + editor->length);
        free(packed);
    }
    pthread_mutex_unlock(&phone_chrome.lock);
    return array;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeEnter(JNIEnv *env, jclass type)
{
    (void)type;
    ChromeAction action;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_enter(&phone_chrome.phone, &action);
    jbyteArray array = action_bytes(env, &action);
    pthread_mutex_unlock(&phone_chrome.lock);
    return array;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeBack(JNIEnv *env, jclass type)
{
    (void)type;
    ChromeAction action;
    pthread_mutex_lock(&phone_chrome.lock);
    chrome_phone_back(&phone_chrome.phone, &action);
    jbyteArray array = action_bytes(env, &action);
    pthread_mutex_unlock(&phone_chrome.lock);
    return array;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Browser_chromeSkinCommand(JNIEnv *env, jclass type, jbyteArray name, jbyteArray argument)
{
    (void)type;
    size_t name_length = 0;
    size_t argument_length = 0;
    char *name_bytes = copy_bytes(env, name, &name_length);
    char *argument_bytes = copy_bytes(env, argument, &argument_length);
    ChromeAction action;
    memset(&action, 0, sizeof action);
    jbyteArray array = NULL;
    pthread_mutex_lock(&phone_chrome.lock);
    if (name_bytes)
        chrome_phone_skin_command(&phone_chrome.phone, name_bytes, argument_bytes ? argument_bytes : "", argument_bytes ? argument_length : 0,
                                  &action);
    array = action_bytes(env, &action);
    pthread_mutex_unlock(&phone_chrome.lock);
    free(name_bytes);
    free(argument_bytes);
    return array;
}
