// The only JNI in the app: dev.meliksah.browser.JsEngine's natives (thin wrappers over
// js_seam.c) and dev.meliksah.browser.Dom's (html_parse, the page queries, layout). Text crosses as UTF-8 byte arrays, not jstring: JNI's "UTF" is modified
// UTF-8 (no 4-byte sequences, encoded NULs), and emoji in a page script would come out
// mangled. Java does the String <-> UTF-8 conversion on its side.
//
// Handles are the C pointers as jlong. Java owns their lifetime (Tab.close on the JS
// thread) and never uses a handle after destroying it. A tab handle owns its page and
// that page's document: Java hands a parsed document over in tabNavigate and never
// touches that document handle again.
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cookie.h"
#include "dom.h"
#include "error_log.h"
#include "image.h"
#include "js_seam.h"
#include "layout.h"
#include "style.h"
#include "timing.h"

// Process lifetime, written once by Dom.setFontMetrics on the JS thread before the first
// layout and only read after that, on the same thread.
static FontMetrics font_metrics;
static int font_metrics_ready;

// Layout before the shell measured its fonts: half an em per character is close enough
// for proportional Latin text, and far better than zero-width glyphs.
static const FontMetrics *ready_font_metrics(void)
{
    if (!font_metrics_ready) {
        for (int face = 0; face < FONT_FACE_COUNT; face++) {
            for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
                font_metrics.advance[face][code_point] = 0.5f;
            font_metrics.fallback_advance[face] = 0.5f;
        }
        font_metrics.wide_advance = 1.0f;
        font_metrics_ready = 1;
    }
    return &font_metrics;
}

// Frame lifetime contents, process lifetime holder: layout and hit testing allocate here,
// the list is copied into a Java array, and the arena is reset. Once warm, a frame costs no
// malloc at all. JS thread only, like everything that lays out.
static Arena *frame_arena;

static Arena *frame(void)
{
    if (!frame_arena)
        frame_arena = arena_create(256 * 1024);
    return frame_arena;
}

static jbyteArray new_byte_array(JNIEnv *env, const char *bytes, size_t length)
{
    if (!bytes || length > 0x7FFFFFFF)
        return NULL;
    jbyteArray output = (*env)->NewByteArray(env, (jsize)length);
    if (output)
        (*env)->SetByteArrayRegion(env, output, 0, (jsize)length, (const jbyte *)bytes);
    return output;
}

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_JsEngine_processCreate(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    return (jlong)(intptr_t)js_process_create();
}

// ---- images (milestone 6): the shell's side of the page image table (image.h) ----------
//
// Threads: imageRequests / imageInstall* / imagePixels / imageBroken / imageEvicted on the
// JS thread (they touch the page); imageDecode and imageDecodedFree on network threads.

// One request per entry: "index maxWidth maxHeight url" (url raw, unresolved); entry 0 is
// the page serial the requests belong to. null when there is nothing to fetch.
JNIEXPORT jobjectArray JNICALL Java_dev_meliksah_browser_JsEngine_imageRequests(JNIEnv *env, jclass type, jlong tab, jfloat width,
                                                                                 jfloat top, jfloat bottom, jfloat density)
{
    (void)type;
    JsTab *js_tab = (JsTab *)(intptr_t)tab;
    Document *document = (Document *)js_tab_document(js_tab);
    if (!document)
        return NULL;
    image_set_device_pixel_ratio(document, density > 0 ? density : 1);
    ImageRequest requests[32];
    uint32_t count = js_tab_image_requests(js_tab, ready_font_metrics(), frame(), width, top, bottom, requests, 32);
    arena_reset(frame());
    if (count == 0)
        return NULL;
    jclass string_class = (*env)->FindClass(env, "java/lang/String");
    jobjectArray output = (*env)->NewObjectArray(env, (jsize)count + 1, string_class, NULL);
    if (!output)
        return NULL;
    char line[4200];
    snprintf(line, sizeof line, "%u", js_tab_page_serial(js_tab));
    jstring serial = (*env)->NewStringUTF(env, line);
    (*env)->SetObjectArrayElement(env, output, 0, serial);
    (*env)->DeleteLocalRef(env, serial);
    for (uint32_t index = 0; index < count; index++) {
        uint32_t length = requests[index].source_length < 4000 ? requests[index].source_length : 4000;
        int prefix = snprintf(line, sizeof line, "%u %u %u ", requests[index].index, requests[index].max_width, requests[index].max_height);
        memcpy(line + prefix, document->strings + requests[index].source_offset, length);
        line[prefix + (int)length] = 0;
        jstring entry = (*env)->NewStringUTF(env, line);
        (*env)->SetObjectArrayElement(env, output, (jsize)index + 1, entry);
        (*env)->DeleteLocalRef(env, entry);
    }
    return output;
}

// A DecodedImage* (malloc'd) for imageInstall; 0 when the bytes are broken or too large, -1
// when only the platform decoder can read them (WebP, AVIF, anything stb does not take).
JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_JsEngine_imageDecode(JNIEnv *env, jclass type, jbyteArray bytes, jint max_width,
                                                                        jint max_height)
{
    (void)type;
    if (!bytes)
        return 0;
    jsize length = (*env)->GetArrayLength(env, bytes);
    jbyte *data = (*env)->GetByteArrayElements(env, bytes, NULL);
    if (!data)
        return 0;
    jlong result = 0;
    if (image_needs_platform_decoder((const uint8_t *)data, (size_t)length)) {
        result = -1;
    } else {
        DecodedImage *decoded = malloc(sizeof *decoded);
        if (decoded) {
            ImageDecodeStatus status = image_decode((const uint8_t *)data, (size_t)length, (uint32_t)max_width, (uint32_t)max_height, decoded);
            if (status == IMAGE_DECODE_OK) {
                result = (jlong)(intptr_t)decoded;
            } else {
                free(decoded);
                result = status == IMAGE_DECODE_UNSUPPORTED ? -1 : 0;
            }
        }
    }
    (*env)->ReleaseByteArrayElements(env, bytes, data, JNI_ABORT);
    return result;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_imageDecodedFree(JNIEnv *env, jclass type, jlong decoded)
{
    (void)env;
    (void)type;
    DecodedImage *image = (DecodedImage *)(intptr_t)decoded;
    if (!image)
        return;
    image_decoded_free(image);
    free(image);
}

// Takes the decode in every case (installed, or freed when the page moved on).
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_imageInstall(JNIEnv *env, jclass type, jlong tab, jint serial, jint index,
                                                                            jlong decoded)
{
    (void)env;
    (void)type;
    DecodedImage *image = (DecodedImage *)(intptr_t)decoded;
    if (!image)
        return JNI_FALSE;
    int installed = js_tab_image_install((JsTab *)(intptr_t)tab, (uint32_t)serial, (uint32_t)index, image);
    free(image);  // the struct; its pixels now belong to the page (or were freed)
    return installed ? JNI_TRUE : JNI_FALSE;
}

// The installed pixels (premultiplied RGBA, Bitmap.copyPixelsFromBuffer's layout) and
// size[0..2] = width, height, generation; C drops its copy (image_uploaded). null when the
// image holds no pixels in C.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_imagePixels(JNIEnv *env, jclass type, jlong tab, jint index,
                                                                             jintArray size)
{
    (void)type;
    Document *document = (Document *)js_tab_document((JsTab *)(intptr_t)tab);
    if (!document || index < 0 || (uint32_t)index >= document->image_count)
        return NULL;
    PageImage *image = &document->images[index];
    if (image->state != IMAGE_DECODED || !image->pixels)
        return NULL;
    size_t length = (size_t)image->pixel_width * image->pixel_height * 4;
    jbyteArray output = (*env)->NewByteArray(env, (jsize)length);
    if (!output)
        return NULL;
    (*env)->SetByteArrayRegion(env, output, 0, (jsize)length, (const jbyte *)image->pixels);
    jint values[3] = {(jint)image->pixel_width, (jint)image->pixel_height, (jint)image->generation};
    (*env)->SetIntArrayRegion(env, size, 0, 3, values);
    image_uploaded(document, (uint32_t)index);
    return output;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_imageInstallPlatform(JNIEnv *env, jclass type, jlong tab, jint serial,
                                                                                    jint index, jint pixel_width, jint pixel_height,
                                                                                    jint natural_width, jint natural_height)
{
    (void)env;
    (void)type;
    return js_tab_image_install_platform((JsTab *)(intptr_t)tab, (uint32_t)serial, (uint32_t)index, (uint32_t)pixel_width,
                                         (uint32_t)pixel_height, (uint32_t)natural_width, (uint32_t)natural_height)
               ? JNI_TRUE
               : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_imageBroken(JNIEnv *env, jclass type, jlong tab, jint serial, jint index)
{
    (void)env;
    (void)type;
    js_tab_image_broken((JsTab *)(intptr_t)tab, (uint32_t)serial, (uint32_t)index);
}

// Indices whose bitmaps the shell should drop (the decoded-bytes cap), or null.
JNIEXPORT jintArray JNICALL Java_dev_meliksah_browser_JsEngine_imageEvicted(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    Document *document = (Document *)js_tab_document((JsTab *)(intptr_t)tab);
    if (!document)
        return NULL;
    uint32_t evicted[256];
    uint32_t count = image_take_evicted(document, evicted, 256);
    if (count == 0)
        return NULL;
    jintArray output = (*env)->NewIntArray(env, (jsize)count);
    if (output)
        (*env)->SetIntArrayRegion(env, output, 0, (jsize)count, (const jint *)evicted);
    return output;
}

// ---- cookies: the network threads' side of the process jar (cookie.h) ----------------------

JNIEXPORT jstring JNICALL Java_dev_meliksah_browser_JsEngine_cookieHeader(JNIEnv *env, jclass type, jlong process, jstring url,
                                                                            jstring site_url, jint flags)
{
    (void)type;
    CookieJar *jar = js_process_cookies((JsProcess *)(intptr_t)process);
    if (!jar || !url)
        return NULL;
    const char *url_text = (*env)->GetStringUTFChars(env, url, NULL);
    const char *site_text = site_url ? (*env)->GetStringUTFChars(env, site_url, NULL) : NULL;
    char header[8192];
    size_t length = url_text ? cookie_header(jar, url_text, site_text, flags, js_wall_clock_ms(), header, sizeof header) : 0;
    if (url_text)
        (*env)->ReleaseStringUTFChars(env, url, url_text);
    if (site_text)
        (*env)->ReleaseStringUTFChars(env, site_url, site_text);
    // Cut headers would send a broken last cookie: none at all is the honest failure.
    if (length == 0 || length >= sizeof header)
        return NULL;
    return (*env)->NewStringUTF(env, header);
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_cookieStore(JNIEnv *env, jclass type, jlong process, jstring url,
                                                                           jstring site_url, jstring set_cookie)
{
    (void)type;
    CookieJar *jar = js_process_cookies((JsProcess *)(intptr_t)process);
    if (!jar || !url || !set_cookie)
        return JNI_FALSE;
    const char *url_text = (*env)->GetStringUTFChars(env, url, NULL);
    const char *site_text = site_url ? (*env)->GetStringUTFChars(env, site_url, NULL) : NULL;
    const char *header = (*env)->GetStringUTFChars(env, set_cookie, NULL);
    int stored = url_text && header && cookie_store(jar, url_text, site_text, header, strlen(header), 0, js_wall_clock_ms());
    if (url_text)
        (*env)->ReleaseStringUTFChars(env, url, url_text);
    if (site_text)
        (*env)->ReleaseStringUTFChars(env, site_url, site_text);
    if (header)
        (*env)->ReleaseStringUTFChars(env, set_cookie, header);
    return stored ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_cookieSave(JNIEnv *env, jclass type, jlong process)
{
    (void)type;
    CookieJar *jar = js_process_cookies((JsProcess *)(intptr_t)process);
    if (!jar)
        return NULL;
    size_t length = 0;
    uint8_t *bytes = cookie_serialize(jar, js_wall_clock_ms(), &length);
    if (!bytes)
        return NULL;
    jbyteArray array = (*env)->NewByteArray(env, (jsize)length);
    if (array)
        (*env)->SetByteArrayRegion(env, array, 0, (jsize)length, (const jbyte *)bytes);
    free(bytes);
    return array;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_cookieLoad(JNIEnv *env, jclass type, jlong process, jbyteArray bytes)
{
    (void)type;
    CookieJar *jar = js_process_cookies((JsProcess *)(intptr_t)process);
    if (!jar || !bytes)
        return JNI_FALSE;
    jsize length = (*env)->GetArrayLength(env, bytes);
    jbyte *data = (*env)->GetByteArrayElements(env, bytes, NULL);
    if (!data)
        return JNI_FALSE;
    int status = cookie_deserialize(jar, (const uint8_t *)data, (size_t)length, js_wall_clock_ms());
    (*env)->ReleaseByteArrayElements(env, bytes, data, JNI_ABORT);
    return status == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_cookieClear(JNIEnv *env, jclass type, jlong process)
{
    (void)env;
    (void)type;
    CookieJar *jar = js_process_cookies((JsProcess *)(intptr_t)process);
    if (jar)
        cookie_jar_clear(jar);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_processDestroy(JNIEnv *env, jclass type, jlong process)
{
    (void)env;
    (void)type;
    js_process_destroy((JsProcess *)(intptr_t)process);
}

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_JsEngine_tabCreate(JNIEnv *env, jclass type, jlong process)
{
    (void)env;
    (void)type;
    return (jlong)(intptr_t)js_tab_create((JsProcess *)(intptr_t)process);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabDestroy(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    js_tab_destroy((JsTab *)(intptr_t)tab);
}

// Returns [exception flag byte (0/1)] + UTF-8 text, or null if allocation failed.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabEvaluate(JNIEnv *env, jclass type, jlong tab,
                                                                          jbyteArray source, jstring name)
{
    (void)type;
    jsize source_length = (*env)->GetArrayLength(env, source);
    jbyte *source_bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!source_bytes)
        return NULL;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    if (!name_chars) {
        (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
        return NULL;
    }
    JsResult result = js_tab_evaluate((JsTab *)(intptr_t)tab, (const char *)source_bytes, (size_t)source_length, name_chars);
    (*env)->ReleaseStringUTFChars(env, name, name_chars);
    (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
    if (!result.text)
        return NULL;

    jbyteArray output = (*env)->NewByteArray(env, (jsize)(result.length + 1));
    if (output) {
        jbyte flag = (jbyte)(result.is_exception ? 1 : 0);
        (*env)->SetByteArrayRegion(env, output, 0, 1, &flag);
        (*env)->SetByteArrayRegion(env, output, 1, (jsize)result.length, (const jbyte *)result.text);
    }
    js_result_free(&result);
    return output;
}

// UTF-8 console output since the last call, or null when there is none. Copied straight
// out of the tab's buffer, which is then emptied (and kept).
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabTakeConsole(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    size_t length = 0;
    const char *console = js_tab_console((JsTab *)(intptr_t)tab, &length);
    if (!console)
        return NULL;
    jbyteArray output = new_byte_array(env, console, length);
    js_tab_clear_console((JsTab *)(intptr_t)tab);
    return output;
}

// Takes ownership of document (0 means a blank page); the old page dies first.
JNIEXPORT jint JNICALL Java_dev_meliksah_browser_JsEngine_tabNavigate(JNIEnv *env, jclass type, jlong tab, jlong document, jstring url)
{
    (void)type;
    const char *url_chars = (*env)->GetStringUTFChars(env, url, NULL);
    int status = js_tab_navigate((JsTab *)(intptr_t)tab, (Document *)(intptr_t)document, url_chars ? url_chars : "");
    if (url_chars)
        (*env)->ReleaseStringUTFChars(env, url, url_chars);
    return status;
}

// Returns true when the script threw (the error is already in the console).
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabRunScript(JNIEnv *env, jclass type, jlong tab, jbyteArray source,
                                                                         jstring name)
{
    (void)type;
    jsize source_length = (*env)->GetArrayLength(env, source);
    jbyte *source_bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!source_bytes)
        return JNI_TRUE;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    int threw = 1;
    if (name_chars) {
        threw = js_tab_run_script((JsTab *)(intptr_t)tab, (const char *)source_bytes, (size_t)source_length, name_chars);
        (*env)->ReleaseStringUTFChars(env, name, name_chars);
    }
    (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
    return threw ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabNote(JNIEnv *env, jclass type, jlong tab, jbyteArray text)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, text);
    jbyte *bytes = (*env)->GetByteArrayElements(env, text, NULL);
    if (!bytes)
        return;
    js_tab_note((JsTab *)(intptr_t)tab, (const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, text, bytes, JNI_ABORT);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabDispatchLoaded(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    js_tab_dispatch_loaded((JsTab *)(intptr_t)tab);
}

// Frames (milestone 8): frame is the JsFrameNavigation.frame the request carried.
JNIEXPORT jint JNICALL Java_dev_meliksah_browser_JsEngine_tabFrameNavigate(JNIEnv *env, jclass type, jlong tab, jlong frame, jlong document,
                                                                         jstring url)
{
    (void)type;
    const char *url_chars = (*env)->GetStringUTFChars(env, url, NULL);
    int status = js_tab_frame_navigate((JsTab *)(intptr_t)tab, (uint64_t)frame, (Document *)(intptr_t)document, url_chars ? url_chars : "");
    if (url_chars)
        (*env)->ReleaseStringUTFChars(env, url, url_chars);
    return status;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabFrameRunScript(JNIEnv *env, jclass type, jlong tab, jlong frame,
                                                                              jbyteArray source, jstring name)
{
    (void)type;
    jsize source_length = (*env)->GetArrayLength(env, source);
    jbyte *source_bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!source_bytes)
        return JNI_TRUE;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    int threw = 1;
    if (name_chars) {
        threw = js_tab_frame_run_script((JsTab *)(intptr_t)tab, (uint64_t)frame, (const char *)source_bytes, (size_t)source_length, name_chars);
        (*env)->ReleaseStringUTFChars(env, name, name_chars);
    }
    (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
    return threw ? JNI_TRUE : JNI_FALSE;
}

// ---- ES modules (milestone 8) ------------------------------------------------------------
//
// The module loader calls back into Java for each import: JsEngine.loadModule(String) ->
// byte[] or null. It runs inside whichever native call compiles the importing module (a
// script, a timer's dynamic import()), always on the JS thread, which is a Java thread, so
// GetEnv finds its JNIEnv. Process lifetime: the VM, class and method are looked up once.
static JavaVM *module_vm;
static jclass module_engine_class;
static jmethodID module_load_method;

static char *jni_module_fetch(void *opaque, const char *url, size_t *length)
{
    (void)opaque;
    JNIEnv *env = NULL;
    if ((*module_vm)->GetEnv(module_vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env)
        return NULL;
    // Module URLs come out of the normalizer: ASCII unless a page wrote raw non-ASCII into
    // an import, where modified UTF-8 and UTF-8 differ only for NUL and 4-byte sequences.
    jstring url_string = (*env)->NewStringUTF(env, url);
    if (!url_string) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    jbyteArray bytes = (*env)->CallStaticObjectMethod(env, module_engine_class, module_load_method, url_string);
    (*env)->DeleteLocalRef(env, url_string);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    if (!bytes)
        return NULL;
    jsize size = (*env)->GetArrayLength(env, bytes);
    char *source = malloc((size_t)size + 1);
    if (source) {
        (*env)->GetByteArrayRegion(env, bytes, 0, size, (jbyte *)source);
        source[size] = 0;
        *length = (size_t)size;
    }
    (*env)->DeleteLocalRef(env, bytes);
    return source;
}

// Synchronous XMLHttpRequest: JsEngine.syncFetch(byte[] request) -> byte[] answer (formats in
// js_seam.h JsSyncFetch), on the JS thread like the module loader.
static jmethodID sync_fetch_method;

static char *jni_sync_fetch(void *opaque, const char *request, size_t request_length, size_t *answer_length)
{
    (void)opaque;
    JNIEnv *env = NULL;
    if (!sync_fetch_method || (*module_vm)->GetEnv(module_vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env)
        return NULL;
    jbyteArray bytes = (*env)->NewByteArray(env, (jsize)request_length);
    if (!bytes) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)request_length, (const jbyte *)request);
    jbyteArray answer = (*env)->CallStaticObjectMethod(env, module_engine_class, sync_fetch_method, bytes);
    (*env)->DeleteLocalRef(env, bytes);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    if (!answer)
        return NULL;
    jsize size = (*env)->GetArrayLength(env, answer);
    char *copy = malloc((size_t)size + 1);
    if (copy) {
        (*env)->GetByteArrayRegion(env, answer, 0, size, (jbyte *)copy);
        *answer_length = (size_t)size;
    }
    (*env)->DeleteLocalRef(env, answer);
    return copy;
}

// The engine build the bytecode cache's files must come from (script_cache.h). scripts/build.sh
// and the host measurement scripts define it as a hash of the engine's C sources and flags. A
// build without it falls back to "unversioned", which only tells QuickJS releases apart by
// nothing at all: such a build must not be pointed at a cache directory another build wrote.
#ifndef BROWSER_ENGINE_ID
#define BROWSER_ENGINE_ID "unversioned"
#endif

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_processSetScriptCache(JNIEnv *env, jclass type, jlong process, jstring directory,
                                                                                    jlong capacity_bytes)
{
    (void)type;
    const char *path = (*env)->GetStringUTFChars(env, directory, NULL);
    if (!path)
        return JNI_FALSE;
    int status = js_process_set_script_cache((JsProcess *)(intptr_t)process, path, BROWSER_ENGINE_ID, (uint64_t)capacity_bytes);
    (*env)->ReleaseStringUTFChars(env, directory, path);
    return status == 0 ? JNI_TRUE : JNI_FALSE;
}

// hits, misses, rejected corrupt, rejected engine, writes, evictions, bytes on disk, writes
// dropped (queue full), writes queued now.
JNIEXPORT jlongArray JNICALL Java_dev_meliksah_browser_JsEngine_processScriptCacheStats(JNIEnv *env, jclass type, jlong process)
{
    (void)type;
    ScriptCacheStats stats;
    js_process_script_cache_stats((JsProcess *)(intptr_t)process, &stats);
    jlong values[9] = {(jlong)stats.hits,      (jlong)stats.misses, (jlong)stats.rejected_corrupt, (jlong)stats.rejected_engine, (jlong)stats.writes,
                       (jlong)stats.evictions, (jlong)stats.bytes,  (jlong)stats.dropped,          (jlong)stats.queued};
    jlongArray array = (*env)->NewLongArray(env, 9);
    if (array)
        (*env)->SetLongArrayRegion(env, array, 0, 9, values);
    return array;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_processSetModuleLoader(JNIEnv *env, jclass type, jlong process)
{
    if (!module_vm) {
        if ((*env)->GetJavaVM(env, &module_vm) != 0)
            return JNI_FALSE;
        module_engine_class = (*env)->NewGlobalRef(env, type);
        module_load_method = (*env)->GetStaticMethodID(env, type, "loadModule", "(Ljava/lang/String;)[B");
        if (!module_engine_class || !module_load_method) {
            (*env)->ExceptionClear(env);
            module_vm = NULL;
            return JNI_FALSE;
        }
    }
    js_process_set_module_fetch((JsProcess *)(intptr_t)process, jni_module_fetch, NULL);
    if (!sync_fetch_method) {
        sync_fetch_method = (*env)->GetStaticMethodID(env, module_engine_class, "syncFetch", "([B)[B");
        if (!sync_fetch_method)
            (*env)->ExceptionClear(env);
    }
    if (sync_fetch_method)
        js_process_set_sync_fetch((JsProcess *)(intptr_t)process, jni_sync_fetch, NULL);
    return JNI_TRUE;
}

// Returns true when the module (or its import graph) failed; the error is in the console.
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabRunModule(JNIEnv *env, jclass type, jlong tab, jbyteArray source, jstring name)
{
    (void)type;
    jsize source_length = (*env)->GetArrayLength(env, source);
    jbyte *source_bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!source_bytes)
        return JNI_TRUE;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    int failed = 1;
    if (name_chars) {
        failed = js_tab_run_module((JsTab *)(intptr_t)tab, (const char *)source_bytes, (size_t)source_length, name_chars);
        (*env)->ReleaseStringUTFChars(env, name, name_chars);
    }
    (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
    return failed ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabFrameRunModule(JNIEnv *env, jclass type, jlong tab, jlong frame,
                                                                              jbyteArray source, jstring name)
{
    (void)type;
    jsize source_length = (*env)->GetArrayLength(env, source);
    jbyte *source_bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!source_bytes)
        return JNI_TRUE;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    int failed = 1;
    if (name_chars) {
        failed = js_tab_frame_run_module((JsTab *)(intptr_t)tab, (uint64_t)frame, (const char *)source_bytes, (size_t)source_length, name_chars);
        (*env)->ReleaseStringUTFChars(env, name, name_chars);
    }
    (*env)->ReleaseByteArrayElements(env, source, source_bytes, JNI_ABORT);
    return failed ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabFrameDispatchLoaded(JNIEnv *env, jclass type, jlong tab, jlong frame)
{
    (void)env;
    (void)type;
    js_tab_frame_dispatch_loaded((JsTab *)(intptr_t)tab, (uint64_t)frame);
}

// A tap at CSS px (x, y) on the page laid out at width. Returns [outcome byte] + href:
// 0 the tap hit nothing, 1 it hit an element and nothing is to be followed (no link, or
// a listener prevented the default), 2 follow the href bytes that come after.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabClick(JNIEnv *env, jclass type, jlong tab, jfloat width, jfloat x,
                                                                       jfloat y)
{
    (void)type;
    uint32_t hit;
    size_t length;
    char *href = js_tab_click((JsTab *)(intptr_t)tab, ready_font_metrics(), frame(), width, x, y, &hit, &length);
    arena_reset(frame());
    jbyte outcome = (jbyte)(href ? 2 : (hit == NODE_NONE ? 0 : 1));
    jbyteArray output = (*env)->NewByteArray(env, (jsize)(1 + (href ? length : 0)));
    if (output) {
        (*env)->SetByteArrayRegion(env, output, 0, 1, &outcome);
        if (href)
            (*env)->SetByteArrayRegion(env, output, 1, (jsize)length, (const jbyte *)href);
    }
    if (href)
        document_release(js_tab_document((JsTab *)(intptr_t)tab), href);
    return output;
}

// Runs due timers; returns ms until the next one, or -1 when none are pending.
JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_JsEngine_tabRunTimers(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    return (jlong)js_tab_run_timers((JsTab *)(intptr_t)tab);
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabTakeDirty(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    return js_tab_take_dirty((JsTab *)(intptr_t)tab) ? JNI_TRUE : JNI_FALSE;
}

// The tab's current document laid out at width (display list format in layout.h).
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabLayout(JNIEnv *env, jclass type, jlong tab, jfloat width)
{
    (void)type;
    const Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document)
        return NULL;
    size_t length;
    js_tab_set_layout((JsTab *)(intptr_t)tab, ready_font_metrics(), width);
    char *list = layout_document(document, ready_font_metrics(), width, frame(), &length);
    jbyteArray output = new_byte_array(env, list, length);
    arena_reset(frame());
    return output;
}

// The current document's title (script may have changed it), or null when it has none.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabTitle(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    const Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document)
        return NULL;
    size_t length;
    char *title = document_title(document, &length);
    jbyteArray output = new_byte_array(env, title, length);
    document_release(document, title);
    return output;
}

// ---- Dom ------------------------------------------------------------------------------
//
// Document handles are Document* as jlong. Dom.parse may run on any thread (the network
// thread does it); from adoption on, the tab's document belongs to the JS thread, which is
// the only thread that lays it out or destroys it (MainActivity documents the hand-off).

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_Dom_parse(JNIEnv *env, jclass type, jbyteArray html, jboolean xhtml)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, html);
    jbyte *bytes = (*env)->GetByteArrayElements(env, html, NULL);
    if (!bytes)
        return 0;
    Document *document = xhtml ? xhtml_parse((const char *)bytes, (size_t)length) : html_parse((const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, html, bytes, JNI_ABORT);
    return (jlong)(intptr_t)document;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_Dom_destroy(JNIEnv *env, jclass type, jlong document)
{
    (void)env;
    (void)type;
    document_destroy((Document *)(intptr_t)document);
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Dom_title(JNIEnv *env, jclass type, jlong document)
{
    (void)type;
    if (!document)
        return NULL;
    size_t length;
    char *title = document_title((const Document *)(intptr_t)document, &length);
    jbyteArray output = new_byte_array(env, title, length);
    document_release((const Document *)(intptr_t)document, title);
    return output;
}

JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Dom_baseHref(JNIEnv *env, jclass type, jlong document)
{
    (void)type;
    if (!document)
        return NULL;
    size_t length;
    char *href = document_base_href((const Document *)(intptr_t)document, &length);
    jbyteArray output = new_byte_array(env, href, length);
    document_release((const Document *)(intptr_t)document, href);
    return output;
}

// The layout width <meta name=viewport> asks for, 0 for the device width (dom.c).
JNIEXPORT jfloat JNICALL Java_dev_meliksah_browser_Dom_viewportWidth(JNIEnv *env, jclass type, jlong document)
{
    (void)env;
    (void)type;
    if (!document)
        return 0;
    return document_viewport_width((const Document *)(intptr_t)document);
}

// Every classic script in run order, packed as document_scripts describes (dom.h).
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Dom_scripts(JNIEnv *env, jclass type, jlong document)
{
    (void)type;
    if (!document)
        return NULL;
    size_t length;
    char *scripts = document_scripts((const Document *)(intptr_t)document, &length);
    jbyteArray output = new_byte_array(env, scripts, length);
    document_release((const Document *)(intptr_t)document, scripts);
    return output;
}

// advances: FONT_FACE_COUNT x FONT_TABLE_SIZE table, then FONT_FACE_COUNT fallbacks, then
// the wide advance. Anything shorter is ignored (layout keeps its built-in guess).
JNIEXPORT void JNICALL Java_dev_meliksah_browser_Dom_setFontMetrics(JNIEnv *env, jclass type, jfloatArray advances)
{
    (void)type;
    jsize expected = FONT_FACE_COUNT * FONT_TABLE_SIZE + FONT_FACE_COUNT + 1;
    if ((*env)->GetArrayLength(env, advances) < expected)
        return;
    jfloat *values = (*env)->GetFloatArrayElements(env, advances, NULL);
    if (!values)
        return;
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            font_metrics.advance[face][code_point] = values[face * FONT_TABLE_SIZE + code_point];
        font_metrics.fallback_advance[face] = values[FONT_FACE_COUNT * FONT_TABLE_SIZE + face];
    }
    font_metrics.wide_advance = values[FONT_FACE_COUNT * FONT_TABLE_SIZE + FONT_FACE_COUNT];
    (*env)->ReleaseFloatArrayElements(env, advances, values, JNI_ABORT);
    font_metrics_ready = 1;
}

// One call per frame: the whole display list as one byte array (format in layout.h).
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Dom_layout(JNIEnv *env, jclass type, jlong document, jfloat width)
{
    (void)type;
    // Java never passes 0 (it checks first), but a null here would be a crash, not an error.
    if (!document)
        return NULL;
    size_t length;
    char *list = layout_document((const Document *)(intptr_t)document, ready_font_metrics(), width, frame(), &length);
    jbyteArray output = new_byte_array(env, list, length);
    arena_reset(frame());
    return output;
}

// ---- forms (milestone 5) ----------------------------------------------------------------
//
// Packed records are big-endian (Java's ByteBuffer default). Node indexes cross as int,
// NODE_NONE as -1.

static void put_be32(char *output, uint32_t value)
{
    output[0] = (char)(value >> 24);
    output[1] = (char)(value >> 16);
    output[2] = (char)(value >> 8);
    output[3] = (char)value;
}

static jint node_to_java(uint32_t node)
{
    return node == NODE_NONE ? -1 : (jint)node;
}

// {focused, focused kind, focus generation, open select (taken), has submission}
JNIEXPORT jintArray JNICALL Java_dev_meliksah_browser_JsEngine_tabFormState(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    JsFormState state;
    js_tab_form_state((JsTab *)(intptr_t)tab, &state);
    jint values[5] = {node_to_java(state.focused), state.focused_kind, (jint)state.focus_generation, node_to_java(state.open_select),
                      state.has_submission};
    jintArray output = (*env)->NewIntArray(env, 5);
    if (output)
        (*env)->SetIntArrayRegion(env, output, 0, 5, values);
    return output;
}

// u8 is_post, i32 action length, action bytes, then the encoded entries to the end. null
// when nothing is pending. The page's buffers go back before returning: the next
// navigation would free them anyway, and Java has its own copy.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabTakeSubmission(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    JsTab *js_tab = (JsTab *)(intptr_t)tab;
    FormSubmission submission;
    if (!js_tab_take_submission(js_tab, &submission))
        return NULL;
    size_t total = 5 + submission.action_length + submission.encoded_length;
    jbyteArray output = NULL;
    char *packed = total < 0x7FFFFFFF ? malloc(total) : NULL;
    if (packed) {
        packed[0] = (char)submission.is_post;
        put_be32(packed + 1, (uint32_t)submission.action_length);
        memcpy(packed + 5, submission.action, submission.action_length);
        memcpy(packed + 5 + submission.action_length, submission.encoded, submission.encoded_length);
        output = new_byte_array(env, packed, total);
        free(packed);
    }
    Document *document = js_tab_document(js_tab);
    document_release(document, submission.action);
    document_release(document, submission.encoded);
    return output;
}

// The text field's input-type hint for the keyboard: text, search, email, url, tel,
// number, password, textarea (FIELD_HINT_* in JsEngine.java, same order).
static int field_hint(const Document *document, uint32_t node, FormKind kind)
{
    if (kind == FORM_KIND_PASSWORD)
        return 6;
    if (kind == FORM_KIND_TEXTAREA)
        return 7;
    static const char *const types[] = {"search", "email", "url", "tel", "number"};
    size_t length;
    const char *value = document_attribute(document, node, "type", &length);
    for (int index = 0; value && index < 5; index++) {
        size_t type_length = strlen(types[index]);
        if (length != type_length)
            continue;
        size_t position = 0;
        while (position < length && (value[position] | 0x20) == types[index][position])
            position++;
        if (position == length)
            return index + 1;
    }
    return 0;
}

// u8 kind, u8 hint, i32 caret (UTF-16 units), i32 maxlength (-1 none), value UTF-8 to the
// end; null when no text field has focus.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabFocusedField(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document || document->focused == NODE_NONE)
        return NULL;
    uint32_t node = document->focused;
    FormKind kind = form_kind(document, node);
    if (!form_kind_is_text(kind))
        return NULL;
    size_t length;
    const char *value = form_value(document, node, &length);
    FormControl *control = form_control(document, node);
    uint32_t caret = control ? control->caret : (uint32_t)length;
    if (caret > length)
        caret = (uint32_t)length;
    size_t maximum_length;
    const char *maximum = document_attribute(document, node, "maxlength", &maximum_length);
    int32_t limit = -1;
    if (maximum && maximum_length > 0 && maximum_length < 9) {
        limit = 0;
        for (size_t index = 0; index < maximum_length && limit >= 0; index++)
            limit = maximum[index] >= '0' && maximum[index] <= '9' ? limit * 10 + (maximum[index] - '0') : -1;
    }
    size_t total = 10 + length;
    char *packed = total < 0x7FFFFFFF ? malloc(total) : NULL;
    if (!packed)
        return NULL;
    packed[0] = (char)kind;
    packed[1] = (char)field_hint(document, node, kind);
    put_be32(packed + 2, (uint32_t)form_utf16_length(value, caret));
    put_be32(packed + 6, (uint32_t)limit);
    memcpy(packed + 10, value, length);
    jbyteArray output = new_byte_array(env, packed, total);
    free(packed);
    return output;
}

// The shell's text field changed. jstring is UTF-16 already, which is what the mirror
// takes (GetStringChars, not the modified-UTF-8 call). Returns whether the value changed.
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabEdit(JNIEnv *env, jclass type, jlong tab, jstring text, jint caret,
                                                                    jint composition_start, jint composition_end)
{
    (void)type;
    jsize units = (*env)->GetStringLength(env, text);
    const jchar *chars = (*env)->GetStringChars(env, text, NULL);
    if (!chars)
        return JNI_FALSE;
    uint32_t start = composition_start < 0 ? (uint32_t)caret : (uint32_t)composition_start;
    uint32_t end = composition_end < 0 ? (uint32_t)caret : (uint32_t)composition_end;
    int changed = js_tab_edit((JsTab *)(intptr_t)tab, (const uint16_t *)chars, (size_t)units, caret < 0 ? 0 : (uint32_t)caret, start, end);
    (*env)->ReleaseStringChars(env, text, chars);
    return changed ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabEnter(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    js_tab_enter((JsTab *)(intptr_t)tab);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabBlur(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    js_tab_blur((JsTab *)(intptr_t)tab);
}

// i32 selected index, i32 count, then per option: u8 disabled, i32 label length, label.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabSelectOptions(JNIEnv *env, jclass type, jlong tab, jint select)
{
    (void)type;
    Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document || select < 0 || form_kind(document, (uint32_t)select) != FORM_KIND_SELECT)
        return NULL;
    uint32_t count = form_select_option_count(document, (uint32_t)select);
    size_t capacity = 8 + (size_t)count * 5 + 256;
    size_t length = 8;
    char *packed = malloc(capacity);
    if (!packed)
        return NULL;
    put_be32(packed, (uint32_t)form_select_index(document, (uint32_t)select));
    put_be32(packed + 4, count);
    for (uint32_t index = 0; index < count; index++) {
        uint32_t option = form_select_option(document, (uint32_t)select, (int32_t)index);
        size_t label_length;
        char *label = form_option_label(document, option, &label_length);
        if (length + 5 + label_length > capacity) {
            size_t grown_capacity = (length + 5 + label_length) * 2;
            char *grown = realloc(packed, grown_capacity);
            if (!grown) {
                document_release(document, label);
                free(packed);
                return NULL;
            }
            packed = grown;
            capacity = grown_capacity;
        }
        packed[length] = (char)form_disabled(document, option);
        put_be32(packed + length + 1, (uint32_t)label_length);
        if (label_length)
            memcpy(packed + length + 5, label, label_length);
        length += 5 + label_length;
        if (label)
            document_release(document, label);
    }
    jbyteArray output = new_byte_array(env, packed, length);
    free(packed);
    return output;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabChooseOption(JNIEnv *env, jclass type, jlong tab, jint select, jint index)
{
    (void)env;
    (void)type;
    if (select >= 0)
        js_tab_choose_option((JsTab *)(intptr_t)tab, (uint32_t)select, index);
}

// The focused element's box at width (CSS px: x, y, width, height), null when nothing has
// focus or it draws nothing.
JNIEXPORT jfloatArray JNICALL Java_dev_meliksah_browser_JsEngine_tabFocusBox(JNIEnv *env, jclass type, jlong tab, jfloat width)
{
    (void)type;
    const Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document || document->focused == NODE_NONE)
        return NULL;
    float box[4];
    int found = layout_find_box(document, ready_font_metrics(), width, frame(), document->focused, box);
    arena_reset(frame());
    if (!found)
        return NULL;
    jfloatArray output = (*env)->NewFloatArray(env, 4);
    if (output)
        (*env)->SetFloatArrayRegion(env, output, 0, 4, box);
    return output;
}

// ---- web globals (milestone 5.1) ---------------------------------------------------------

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_processSetPrelude(JNIEnv *env, jclass type, jlong process, jbyteArray source)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, source);
    jbyte *bytes = (*env)->GetByteArrayElements(env, source, NULL);
    if (!bytes)
        return JNI_FALSE;
    int status = js_process_set_prelude((JsProcess *)(intptr_t)process, (const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, source, bytes, JNI_ABORT);
    return status == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_processAddModule(JNIEnv *env, jclass type, jlong process, jstring name,
                                                                              jbyteArray source)
{
    (void)type;
    const char *name_chars = (*env)->GetStringUTFChars(env, name, NULL);
    if (!name_chars)
        return JNI_FALSE;
    jsize length = (*env)->GetArrayLength(env, source);
    jbyte *bytes = (*env)->GetByteArrayElements(env, source, NULL);
    int status = -1;
    if (bytes) {
        status = js_process_add_module((JsProcess *)(intptr_t)process, name_chars, (const char *)bytes, (size_t)length);
        (*env)->ReleaseByteArrayElements(env, source, bytes, JNI_ABORT);
    }
    (*env)->ReleaseStringUTFChars(env, name, name_chars);
    return status == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_processSetEnvironment(JNIEnv *env, jclass type, jlong process, jbyteArray json)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, json);
    jbyte *bytes = (*env)->GetByteArrayElements(env, json, NULL);
    if (!bytes)
        return;
    js_process_set_environment((JsProcess *)(intptr_t)process, (const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, json, bytes, JNI_ABORT);
}

// Big-endian: i32 navigate length (-1 none) + bytes, u8 replace, u8 reload, i32 history url
// length (-1 none) + bytes, u8 history replace, u8 has delta, i32 delta, u8 has scroll,
// f32 x, f32 y, u8 wants frame, i32 frame load count, then per load i64 frame + i32 url
// length + bytes. null when nothing was asked.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabTakeRequests(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    JsPageRequests requests;
    if (!js_tab_take_requests((JsTab *)(intptr_t)tab, &requests))
        return NULL;
    size_t navigate_length = requests.navigate_url ? requests.navigate_url_length : 0;
    size_t history_length = requests.history_url ? requests.history_url_length : 0;
    size_t total = 4 + navigate_length + 2 + 4 + history_length + 1 + 1 + 4 + 1 + 8 + 1 + 4;
    for (uint32_t index = 0; index < requests.frame_navigation_count; index++)
        total += 8 + 4 + requests.frame_navigations[index].url_length;
    // Then: u8 has_download; if set, u32 + name, u32 + type, u32 + bytes.
    total += 1;
    if (requests.has_download)
        total += 12 + requests.download_name_length + requests.download_type_length + requests.download_length;
    char *packed = malloc(total);
    jbyteArray output = NULL;
    if (packed) {
        size_t at = 0;
        put_be32(packed + at, requests.navigate_url ? (uint32_t)navigate_length : UINT32_MAX);
        at += 4;
        if (navigate_length)
            memcpy(packed + at, requests.navigate_url, navigate_length);
        at += navigate_length;
        packed[at++] = (char)requests.navigate_replace;
        packed[at++] = (char)requests.reload;
        put_be32(packed + at, requests.history_url ? (uint32_t)history_length : UINT32_MAX);
        at += 4;
        if (history_length)
            memcpy(packed + at, requests.history_url, history_length);
        at += history_length;
        packed[at++] = (char)requests.history_replace;
        packed[at++] = (char)requests.has_history_delta;
        put_be32(packed + at, (uint32_t)requests.history_delta);
        at += 4;
        packed[at++] = (char)requests.has_scroll;
        uint32_t bits;
        memcpy(&bits, &requests.scroll_x, 4);
        put_be32(packed + at, bits);
        at += 4;
        memcpy(&bits, &requests.scroll_y, 4);
        put_be32(packed + at, bits);
        at += 4;
        packed[at++] = (char)requests.wants_frame;
        put_be32(packed + at, requests.frame_navigation_count);
        at += 4;
        for (uint32_t index = 0; index < requests.frame_navigation_count; index++) {
            const JsFrameNavigation *navigation = &requests.frame_navigations[index];
            put_be32(packed + at, (uint32_t)(navigation->frame >> 32));
            put_be32(packed + at + 4, (uint32_t)navigation->frame);
            put_be32(packed + at + 8, (uint32_t)navigation->url_length);
            at += 12;
            memcpy(packed + at, navigation->url, navigation->url_length);
            at += navigation->url_length;
        }
        packed[at++] = (char)requests.has_download;
        if (requests.has_download) {
            const char *parts[3] = {requests.download_name, requests.download_type, requests.download_bytes};
            size_t lengths[3] = {requests.download_name_length, requests.download_type_length, requests.download_length};
            for (int part = 0; part < 3; part++) {
                put_be32(packed + at, (uint32_t)lengths[part]);
                at += 4;
                memcpy(packed + at, parts[part], lengths[part]);
                at += lengths[part];
            }
        }
        output = new_byte_array(env, packed, at);
        free(packed);
    }
    js_page_requests_free(&requests);
    return output;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabSetViewport(JNIEnv *env, jclass type, jlong tab, jfloat width, jfloat height,
                                                                       jfloat scroll_x, jfloat scroll_y)
{
    (void)env;
    (void)type;
    js_tab_set_viewport((JsTab *)(intptr_t)tab, width, height, scroll_x, scroll_y);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabSetHistoryLength(JNIEnv *env, jclass type, jlong tab, jint length)
{
    (void)env;
    (void)type;
    js_tab_set_history_length((JsTab *)(intptr_t)tab, length);
}

// One frame of requestAnimationFrame / IntersectionObserver. Returns whether another frame
// is wanted.
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_tabRunFrame(JNIEnv *env, jclass type, jlong tab, jfloat width, jdouble timestamp)
{
    (void)env;
    (void)type;
    int more = js_tab_run_frame((JsTab *)(intptr_t)tab, ready_font_metrics(), frame(), width, timestamp);
    arena_reset(frame());
    return more ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabSetCurrentScript(JNIEnv *env, jclass type, jlong tab, jint ordinal)
{
    (void)env;
    (void)type;
    js_tab_set_current_script((JsTab *)(intptr_t)tab, ordinal);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabScriptEvent(JNIEnv *env, jclass type, jlong tab, jint ordinal, jboolean failed)
{
    (void)env;
    (void)type;
    js_tab_script_event((JsTab *)(intptr_t)tab, ordinal, failed);
}

// ---- error log (milestone 5.2) -------------------------------------------------------------

static void error_log_add_java(JNIEnv *env, jint kind, jint tab, jbyteArray url, jbyteArray message, jbyteArray source)
{
    jbyteArray arrays[3] = {url, message, source};
    jbyte *bytes[3] = {NULL, NULL, NULL};
    jsize lengths[3] = {0, 0, 0};
    for (int index = 0; index < 3; index++) {
        if (!arrays[index])
            continue;
        lengths[index] = (*env)->GetArrayLength(env, arrays[index]);
        bytes[index] = (*env)->GetByteArrayElements(env, arrays[index], NULL);
        if (!bytes[index])
            lengths[index] = 0;
    }
    error_log_add((ErrorKind)kind, (uint32_t)tab, (const char *)bytes[0], (size_t)lengths[0], (const char *)bytes[1], (size_t)lengths[1],
                  (const char *)bytes[2], (size_t)lengths[2]);
    for (int index = 0; index < 3; index++) {
        if (bytes[index])
            (*env)->ReleaseByteArrayElements(env, arrays[index], bytes[index], JNI_ABORT);
    }
}

// Any thread (network threads log failures here). Strings as UTF-8 bytes.
JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_errorLogAdd(JNIEnv *env, jclass type, jint kind, jint tab, jbyteArray url,
                                                                     jbyteArray message, jbyteArray source)
{
    (void)type;
    error_log_add_java(env, kind, tab, url, message, source);
}

// The ring as text (error_log_format), oldest first.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_errorLogText(JNIEnv *env, jclass type)
{
    (void)type;
    size_t needed = error_log_format(NULL, 0);
    char *text = malloc(needed + 1);
    if (!text)
        return NULL;
    size_t length = error_log_format(text, needed + 1);
    jbyteArray output = new_byte_array(env, text, length < needed + 1 ? length : needed);
    free(text);
    return output;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_errorLogInstallCrashHandler(JNIEnv *env, jclass type, jbyteArray directory)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, directory);
    char path[512];
    if (length <= 0 || (size_t)length >= sizeof path)
        return JNI_FALSE;
    (*env)->GetByteArrayRegion(env, directory, 0, length, (jbyte *)path);
    path[length] = 0;
    return error_log_install_crash_handler(path) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_errorLogWriteCrash(JNIEnv *env, jclass type, jbyteArray reason)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, reason);
    jbyte *bytes = (*env)->GetByteArrayElements(env, reason, NULL);
    if (!bytes)
        return JNI_FALSE;
    int status = error_log_write_crash_file((const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, reason, bytes, JNI_ABORT);
    return status == 0 ? JNI_TRUE : JNI_FALSE;
}

// ---- CSS (milestone 7) ------------------------------------------------------------------------

// <link rel=stylesheet> hrefs of a freshly parsed document (style_link_hrefs' packing).
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_Dom_stylesheets(JNIEnv *env, jclass type, jlong document)
{
    (void)type;
    if (!document)
        return NULL;
    size_t length;
    char *packed = style_link_hrefs((Document *)(intptr_t)document, &length);
    jbyteArray output = new_byte_array(env, packed, length);
    if (packed)
        document_release((const Document *)(intptr_t)document, packed);
    return output;
}

// The same for a document no tab owns yet (a frame, parsed on the network thread).
JNIEXPORT void JNICALL Java_dev_meliksah_browser_Dom_setLinkSheet(JNIEnv *env, jclass type, jlong document, jint ordinal, jbyteArray text)
{
    (void)type;
    if (!document || ordinal < 0)
        return;
    jsize length = (*env)->GetArrayLength(env, text);
    jbyte *bytes = (*env)->GetByteArrayElements(env, text, NULL);
    if (!bytes)
        return;
    style_set_link_sheet((Document *)(intptr_t)document, (uint32_t)ordinal, (const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, text, bytes, JNI_ABORT);
}

// The fetched text of link number ordinal, for the tab's current page.
JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabSetLinkSheet(JNIEnv *env, jclass type, jlong tab, jint ordinal, jbyteArray text)
{
    (void)type;
    Document *document = js_tab_document((JsTab *)(intptr_t)tab);
    if (!document || ordinal < 0)
        return;
    jsize length = (*env)->GetArrayLength(env, text);
    jbyte *bytes = (*env)->GetByteArrayElements(env, text, NULL);
    if (!bytes)
        return;
    style_set_link_sheet(document, (uint32_t)ordinal, (const char *)bytes, (size_t)length);
    (*env)->ReleaseByteArrayElements(env, text, bytes, JNI_ABORT);
}

// The viewport height (CSS px) and pixel ratio media queries and vh see.
JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_setLayoutViewport(JNIEnv *env, jclass type, jfloat height, jfloat pixel_ratio)
{
    (void)env;
    (void)type;
    layout_set_viewport(height, pixel_ratio);
}

// fetch()/XMLHttpRequest (m7.3): the page's queued requests (js_seam.h js_tab_take_net_requests
// format, little-endian), null when none; and the answer to one of them.
JNIEXPORT jbyteArray JNICALL Java_dev_meliksah_browser_JsEngine_tabTakeNet(JNIEnv *env, jclass type, jlong tab)
{
    (void)type;
    size_t length = 0;
    char *packed = js_tab_take_net_requests((JsTab *)(intptr_t)tab, &length);
    if (!packed)
        return NULL;
    jbyteArray output = new_byte_array(env, packed, length);
    free(packed);
    return output;
}

JNIEXPORT jint JNICALL Java_dev_meliksah_browser_JsEngine_tabPageSerial(JNIEnv *env, jclass type, jlong tab)
{
    (void)env;
    (void)type;
    return (jint)js_tab_page_serial((JsTab *)(intptr_t)tab);
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabNetDone(JNIEnv *env, jclass type, jlong tab, jint serial, jint id, jint status,
                                                                     jbyteArray url, jbyteArray headers, jbyteArray body, jbyteArray error)
{
    (void)type;
    jbyteArray arrays[4] = {url, headers, body, error};
    jbyte *bytes[4] = {NULL, NULL, NULL, NULL};
    jsize lengths[4] = {0, 0, 0, 0};
    for (int index = 0; index < 4; index++) {
        if (arrays[index]) {
            bytes[index] = (*env)->GetByteArrayElements(env, arrays[index], NULL);
            lengths[index] = (*env)->GetArrayLength(env, arrays[index]);
        }
    }
    js_tab_net_done((JsTab *)(intptr_t)tab, (uint32_t)serial, (uint32_t)id, (int)status, (const char *)bytes[0], (size_t)lengths[0],
                    (const char *)bytes[1], (size_t)lengths[1], (const char *)bytes[2], (size_t)lengths[2], error ? (const char *)bytes[3] : NULL,
                    (size_t)lengths[3]);
    for (int index = 0; index < 4; index++) {
        if (bytes[index])
            (*env)->ReleaseByteArrayElements(env, arrays[index], bytes[index], JNI_ABORT);
    }
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabNetChunk(JNIEnv *env, jclass type, jlong tab, jint serial, jint id, jint status,
                                                                      jbyteArray url, jbyteArray headers, jbyteArray body)
{
    (void)type;
    jbyteArray arrays[3] = {url, headers, body};
    jbyte *bytes[3] = {NULL, NULL, NULL};
    jsize lengths[3] = {0, 0, 0};
    for (int index = 0; index < 3; index++) {
        if (arrays[index]) {
            bytes[index] = (*env)->GetByteArrayElements(env, arrays[index], NULL);
            lengths[index] = (*env)->GetArrayLength(env, arrays[index]);
        }
    }
    js_tab_net_chunk((JsTab *)(intptr_t)tab, (uint32_t)serial, (uint32_t)id, (int)status, (const char *)bytes[0], (size_t)lengths[0],
                     (const char *)bytes[1], (size_t)lengths[1], (const char *)bytes[2], (size_t)lengths[2]);
    for (int index = 0; index < 3; index++) {
        if (bytes[index])
            (*env)->ReleaseByteArrayElements(env, arrays[index], bytes[index], JNI_ABORT);
    }
}

JNIEXPORT void JNICALL Java_dev_meliksah_browser_JsEngine_tabSetNavigationTiming(JNIEnv *env, jclass type, jlong tab, jlong fetch_start,
                                                                                 jlong response_start, jlong response_end)
{
    (void)env;
    (void)type;
    js_tab_set_navigation_timing((JsTab *)(intptr_t)tab, (int64_t)fetch_start, (int64_t)response_start, (int64_t)response_end);
}

// ---- build variants (m12, queue item #51 c) --------------------------------------------------
// scripts/build.sh --variant timing | pgo-gen. Both are debug-only builds for one owner run:
// the timing build appends the split to the exported error log, the pgo-gen build writes its
// clang profile next to it. BROWSER_SOURCE_ID names the sources a profile came from, so a
// profile from another build is refused when it is used (build.sh --pgo-use).
#ifndef BROWSER_VARIANT
#define BROWSER_VARIANT ""
#endif
#ifndef BROWSER_SOURCE_ID
#define BROWSER_SOURCE_ID ""
#endif

JNIEXPORT jstring JNICALL Java_dev_meliksah_browser_JsEngine_buildVariant(JNIEnv *env, jclass type)
{
    (void)type;
    return (*env)->NewStringUTF(env, BROWSER_VARIANT);
}

JNIEXPORT jstring JNICALL Java_dev_meliksah_browser_JsEngine_sourceId(JNIEnv *env, jclass type)
{
    (void)type;
    return (*env)->NewStringUTF(env, BROWSER_SOURCE_ID);
}

JNIEXPORT jstring JNICALL Java_dev_meliksah_browser_JsEngine_timingReport(JNIEnv *env, jclass type)
{
    (void)type;
#ifdef BROWSER_TIMING
    char text[2048];
    timing_report(text, sizeof text);
    return (*env)->NewStringUTF(env, text);
#else
    return (*env)->NewStringUTF(env, "");
#endif
}

#ifdef BROWSER_PGO_GEN
// The clang profile runtime (the NDK links it for -fprofile-instr-generate).
void __llvm_profile_set_filename(const char *name);
int __llvm_profile_write_file(void);
#endif

// Writes the profile counters gathered so far to path (an app does not exit cleanly, so the
// runtime's own at-exit write cannot be relied on). JNI_FALSE outside the pgo-gen build.
JNIEXPORT jboolean JNICALL Java_dev_meliksah_browser_JsEngine_writeProfile(JNIEnv *env, jclass type, jstring path)
{
    (void)type;
#ifdef BROWSER_PGO_GEN
    const char *name = (*env)->GetStringUTFChars(env, path, NULL);
    if (!name)
        return JNI_FALSE;
    __llvm_profile_set_filename(name);
    int failed = __llvm_profile_write_file();
    (*env)->ReleaseStringUTFChars(env, path, name);
    return failed == 0 ? JNI_TRUE : JNI_FALSE;
#else
    (void)env;
    (void)path;
    return JNI_FALSE;
#endif
}
