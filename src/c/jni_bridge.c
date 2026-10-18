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
#include <stdlib.h>

#include "dom.h"
#include "js_seam.h"
#include "layout.h"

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

JNIEXPORT jlong JNICALL Java_dev_meliksah_browser_Dom_parse(JNIEnv *env, jclass type, jbyteArray html)
{
    (void)type;
    jsize length = (*env)->GetArrayLength(env, html);
    jbyte *bytes = (*env)->GetByteArrayElements(env, html, NULL);
    if (!bytes)
        return 0;
    Document *document = html_parse((const char *)bytes, (size_t)length);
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
