package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;

// Java face of src/c/jni_bridge.c. Every method here must be called on the one JS thread
// (MainActivity.jsThread): a QuickJS runtime and all its contexts are single-threaded.
//
// A tab handle owns the tab's console and its current page (context + DOM). tabNavigate
// takes a parsed document handle over; after that call Java never uses that document
// handle again, the tab frees it with the page.
final class JsEngine {
    static {
        System.loadLibrary("browser");
    }

    private JsEngine() {
    }

    static native long processCreate();

    static native void processDestroy(long process);

    static native long tabCreate(long process);

    static native void tabDestroy(long tab);

    // document 0 is a blank page. Returns 0, or -1 when the new context could not be made.
    static native int tabNavigate(long tab, long document, String url);

    private static native byte[] tabEvaluate(long tab, byte[] source, String name);

    private static native boolean tabRunScript(long tab, byte[] source, String name);

    private static native void tabNote(long tab, byte[] text);

    static native void tabDispatchLoaded(long tab);

    private static native byte[] tabClick(long tab, float width, float x, float y);

    // Runs due timers; ms until the next one, or -1 when none are pending.
    static native long tabRunTimers(long tab);

    // True when script changed the DOM since the last call.
    static native boolean tabTakeDirty(long tab);

    // The tab's document laid out at width CSS px (format in layout.h), or null.
    static native byte[] tabLayout(long tab, float width);

    private static native byte[] tabTitle(long tab);

    private static native byte[] tabTakeConsole(long tab);

    static final class Result {
        final String text;
        final boolean isException;

        Result(String text, boolean isException) {
            this.text = text;
            this.isException = isException;
        }
    }

    static Result evaluate(long tab, String source, String name) {
        byte[] raw = tabEvaluate(tab, source.getBytes(StandardCharsets.UTF_8), name);
        if (raw == null || raw.length == 0) {
            return new Result("out of memory", true);
        }
        String text = new String(raw, 1, raw.length - 1, StandardCharsets.UTF_8);
        return new Result(text, raw[0] != 0);
    }

    // A page script; an uncaught error goes to the tab console with its file:line. True
    // when it threw.
    static boolean runScript(long tab, String source, String name) {
        return tabRunScript(tab, source.getBytes(StandardCharsets.UTF_8), name);
    }

    // A shell line in the tab console, in sequence with what scripts log.
    static void note(long tab, String text) {
        tabNote(tab, text.getBytes(StandardCharsets.UTF_8));
    }

    static final int CLICK_HIT_NOTHING = 0;
    static final int CLICK_HANDLED = 1;
    static final int CLICK_FOLLOW = 2;

    static final class Click {
        final int outcome;  // CLICK_*
        final String href;  // raw, unresolved; only for CLICK_FOLLOW

        Click(int outcome, String href) {
            this.outcome = outcome;
            this.href = href;
        }
    }

    // A tap at CSS px (x, y): hit test, click listeners, and the link default action.
    static Click click(long tab, float width, float x, float y) {
        byte[] raw = tabClick(tab, width, x, y);
        if (raw == null || raw.length == 0) {
            return new Click(CLICK_HANDLED, null);
        }
        String href = raw[0] == CLICK_FOLLOW ? new String(raw, 1, raw.length - 1, StandardCharsets.UTF_8) : null;
        return new Click(raw[0], href);
    }

    // The current document's title as script left it, "" when there is none.
    static String title(long tab) {
        byte[] raw = tabTitle(tab);
        return raw == null ? "" : new String(raw, StandardCharsets.UTF_8);
    }

    // Console lines logged since the last call, or "" when none.
    static String takeConsole(long tab) {
        byte[] raw = tabTakeConsole(tab);
        if (raw == null) {
            return "";
        }
        return new String(raw, StandardCharsets.UTF_8);
    }
}
