package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;

// The process-wide native services the skin uses outside the browser core (src/c/jni_bridge.c):
// the error log ring (milestone 5.2: any thread, never allocates on the C side), the crash
// handlers, and what a measurement build is. Everything about pages goes through Browser.java
// (#67: the orchestration that used to be reached through this class lives in the C core).
final class JsEngine {
    static {
        System.loadLibrary("browser");
    }

    private JsEngine() {
    }

    // ErrorKind in src/c/error_log.h.
    static final int ERROR_NETWORK = 4;
    static final int ERROR_HTTP_STATUS = 5;
    static final int ERROR_JAVA_CRASH = 8;

    // Build variants (scripts/build.sh --variant): "" for the app, "timing" or "pgo-gen" for the
    // debug-only measurement builds; sourceId names the sources of a pgo-gen build.
    static native String buildVariant();
    static native String sourceId();
    static native String timingReport();
    static native boolean writeProfile(String path);

    private static native void errorLogAdd(int kind, int tab, byte[] url, byte[] message, byte[] source);
    private static native byte[] errorLogText();
    private static native boolean errorLogInstallCrashHandler(byte[] directory);
    private static native boolean errorLogWriteCrash(byte[] reason);

    // Any thread. Never allocates on the C side; the UTF-8 conversion here does.
    static void logError(int kind, int tab, String url, String message, String source) {
        errorLogAdd(kind, tab, utf8(url), utf8(message), utf8(source));
    }

    static String errorLog() {
        byte[] raw = errorLogText();
        return raw == null ? "" : new String(raw, StandardCharsets.UTF_8);
    }

    static boolean installCrashHandler(String directory) {
        return errorLogInstallCrashHandler(utf8(directory));
    }

    static boolean writeCrashFile(String reason) {
        return errorLogWriteCrash(utf8(reason));
    }

    private static byte[] utf8(String text) {
        return text == null ? null : text.getBytes(StandardCharsets.UTF_8);
    }
}
