// The slice of the NDK's native_window_jni.h that media_android.c uses (#91).
#ifndef FAKE_NDK_NATIVE_WINDOW_JNI_H
#define FAKE_NDK_NATIVE_WINDOW_JNI_H

#include <android/native_window.h>
#include <jni.h>

ANativeWindow *ANativeWindow_fromSurface(JNIEnv *env, jobject surface);

#endif
