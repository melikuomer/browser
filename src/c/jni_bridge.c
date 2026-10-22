// JsEngine's natives (dev.meliksah.browser.JsEngine): the process-wide services the Android
// skin uses outside the browser core -- the error log ring, the crash handlers -- and what a
// measurement build is. Everything about pages goes through jni_browser.c (#67); the m18
// version of this file, which drove the page from Java, is snapshots/c67/jni_bridge-m18.c.
//
// Text crosses as UTF-8 byte arrays, not jstring: JNI's "UTF" is modified UTF-8 (no 4-byte
// sequences, encoded NULs).
#include <jni.h>
#include <stdlib.h>
#include <string.h>

#include "error_log.h"
#include "timing.h"

static jbyteArray new_byte_array(JNIEnv *env, const char *bytes, size_t length)
{
    if (!bytes || length > 0x7FFFFFFF)
        return NULL;
    jbyteArray output = (*env)->NewByteArray(env, (jsize)length);
    if (output)
        (*env)->SetByteArrayRegion(env, output, 0, (jsize)length, (const jbyte *)bytes);
    return output;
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
