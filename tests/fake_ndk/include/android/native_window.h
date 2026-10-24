// The slice of the NDK's native_window.h that media_android.c uses (#91); see NdkMediaFormat.h.
#ifndef FAKE_NDK_NATIVE_WINDOW_H
#define FAKE_NDK_NATIVE_WINDOW_H

typedef struct ANativeWindow ANativeWindow;

void ANativeWindow_release(ANativeWindow *window);

#endif
