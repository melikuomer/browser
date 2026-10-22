package dev.meliksah.browser;

import java.util.List;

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
    // The process cookie jar (src/c/cookie.c). flags: COOKIE_* below. site null = a
    // top-level navigation (the URL is its own site). Header null = no cookies.
    static native String cookieHeader(long process, String url, String siteUrl, int flags);
    static native boolean cookieStore(long process, String url, String siteUrl, String setCookie);
    static native byte[] cookieSave(long process);
    static native boolean cookieLoad(long process, byte[] bytes);
    static native void cookieClear(long process);
    // Images (milestone 6, src/c/image.h through jni_bridge.c). JS thread except
    // imageDecode / imageDecodedFree (network threads).
    static native String[] imageRequests(long tab, float width, float top, float bottom, float density);
    static native long imageDecode(byte[] bytes, int maxWidth, int maxHeight);
    static native void imageDecodedFree(long decoded);
    static native boolean imageInstall(long tab, int serial, int index, long decoded);
    static native byte[] imagePixels(long tab, int index, int[] size);
    static native boolean imageInstallPlatform(long tab, int serial, int index, int pixelWidth, int pixelHeight, int naturalWidth,
            int naturalHeight);
    static native void imageBroken(long tab, int serial, int index);
    static native int[] imageEvicted(long tab);
    static final int COOKIE_CROSS_SITE_INITIATOR = 2;
    static final int COOKIE_UNSAFE_METHOD = 4;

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

    // ---- forms (milestone 5) ---------------------------------------------------------

    private static native int[] tabFormState(long tab);
    private static native byte[] tabTakeSubmission(long tab);
    private static native byte[] tabFocusedField(long tab);
    static native boolean tabEdit(long tab, String text, int caret, int compositionStart, int compositionEnd);
    static native void tabEnter(long tab);
    static native void tabBlur(long tab);
    private static native byte[] tabSelectOptions(long tab, int select);
    static native void tabChooseOption(long tab, int select, int index);
    static native float[] tabFocusBox(long tab, float width);

    // Matches FormKind in src/c/form.h (only the values the shell looks at).
    static final int KIND_TEXT = 1;
    static final int KIND_PASSWORD = 2;
    static final int KIND_TEXTAREA = 10;

    // Keyboard hints for the focused field, in jni_bridge.c field_hint order.
    static final int FIELD_HINT_TEXT = 0;
    static final int FIELD_HINT_SEARCH = 1;
    static final int FIELD_HINT_EMAIL = 2;
    static final int FIELD_HINT_URL = 3;
    static final int FIELD_HINT_TEL = 4;
    static final int FIELD_HINT_NUMBER = 5;
    static final int FIELD_HINT_PASSWORD = 6;
    static final int FIELD_HINT_TEXTAREA = 7;

    static final class FormState {
        final int focused;          // node, -1 for none
        final int focusedKind;
        final int focusGeneration;
        final int openSelect;       // node, -1 for none (taken: the next poll reads -1)
        final boolean hasSubmission;

        FormState(int[] raw) {
            focused = raw[0];
            focusedKind = raw[1];
            focusGeneration = raw[2];
            openSelect = raw[3];
            hasSubmission = raw[4] != 0;
        }
    }

    static FormState formState(long tab) {
        int[] raw = tabFormState(tab);
        return raw == null ? new FormState(new int[] {-1, 0, 0, -1, 0}) : new FormState(raw);
    }

    static final class Submission {
        final boolean isPost;
        final String action;   // raw attribute, unresolved
        final String encoded;  // urlencoded entries (ASCII)

        Submission(boolean isPost, String action, String encoded) {
            this.isPost = isPost;
            this.action = action;
            this.encoded = encoded;
        }
    }

    static Submission takeSubmission(long tab) {
        byte[] raw = tabTakeSubmission(tab);
        if (raw == null || raw.length < 5) {
            return null;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(raw);
        boolean isPost = buffer.get() != 0;
        int actionLength = buffer.getInt();
        String action = new String(raw, 5, actionLength, StandardCharsets.UTF_8);
        String encoded = new String(raw, 5 + actionLength, raw.length - 5 - actionLength, StandardCharsets.US_ASCII);
        return new Submission(isPost, action, encoded);
    }

    static final class Field {
        final int kind;
        final int hint;       // FIELD_HINT_*
        final int caret;      // UTF-16 units
        final int maxLength;  // -1 for none
        final String value;

        Field(int kind, int hint, int caret, int maxLength, String value) {
            this.kind = kind;
            this.hint = hint;
            this.caret = caret;
            this.maxLength = maxLength;
            this.value = value;
        }
    }

    static Field focusedField(long tab) {
        byte[] raw = tabFocusedField(tab);
        if (raw == null || raw.length < 10) {
            return null;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(raw);
        int kind = buffer.get();
        int hint = buffer.get();
        int caret = buffer.getInt();
        int maxLength = buffer.getInt();
        return new Field(kind, hint, caret, maxLength, new String(raw, 10, raw.length - 10, StandardCharsets.UTF_8));
    }

    static final class Options {
        final int selected;
        final String[] labels;
        final boolean[] disabled;

        Options(int selected, String[] labels, boolean[] disabled) {
            this.selected = selected;
            this.labels = labels;
            this.disabled = disabled;
        }
    }

    static Options selectOptions(long tab, int select) {
        byte[] raw = tabSelectOptions(tab, select);
        if (raw == null || raw.length < 8) {
            return null;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(raw);
        int selected = buffer.getInt();
        int count = buffer.getInt();
        String[] labels = new String[count];
        boolean[] disabled = new boolean[count];
        for (int index = 0; index < count; index++) {
            disabled[index] = buffer.get() != 0;
            int length = buffer.getInt();
            labels[index] = new String(raw, buffer.position(), length, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + length);
        }
        return new Options(selected, labels, disabled);
    }

    // ---- web globals (milestone 5.1) ---------------------------------------------------

    static native boolean processSetPrelude(long process, byte[] source);
    static native boolean processAddModule(long process, String name, byte[] source);

    // The prelude and the parts pages read on first use: what every caller loads.
    static final String[] PRELUDE_MODULES = {"url", "observers", "net", "intl", "messaging", "canvas", "traversal", "eventtarget", "stylesheets", "customelements", "blob", "selection", "forms"};

    // fetch()/XMLHttpRequest (m7.3): the page's queued requests and the answers to them.
    static native byte[] tabTakeNet(long tab);
    static native int tabPageSerial(long tab);
    static native void tabSetNavigationTiming(long tab, long fetchStart, long responseStart, long responseEnd);
    static native void tabNetDone(long tab, int serial, int id, int status, byte[] url, byte[] headers, byte[] body, byte[] error);
    // A piece of a streamed answer (EventSource); tabNetDone ends the stream.
    static native void tabNetChunk(long tab, int serial, int id, int status, byte[] url, byte[] headers, byte[] body);

    static final class NetRequest {
        int id;
        boolean credentials;
        boolean stream;  // answer in pieces as they arrive (tabNetChunk), then tabNetDone
        boolean cancel;  // not a request: stop the stream with this id
        String method;
        String url;
        String headers;  // "name: value\n" lines
        byte[] body;     // null for none
    }

    // tabTakeNet's packing: u32 count, then per request u32 id, u32 flags (bit 0 credentials,
    // bit 1 stream, bit 2 cancel) and four
    // u32-length-prefixed byte strings (method, url, headers, body). Little-endian.
    static List<NetRequest> unpackNet(byte[] packed) {
        List<NetRequest> requests = new java.util.ArrayList<>();
        if (packed == null || packed.length < 4) {
            return requests;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(packed).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        int count = buffer.getInt();
        for (int index = 0; index < count && buffer.remaining() >= 8; index++) {
            NetRequest request = new NetRequest();
            request.id = buffer.getInt();
            int flags = buffer.getInt();
            request.credentials = (flags & 1) != 0;
            request.stream = (flags & 2) != 0;
            request.cancel = (flags & 4) != 0;
            byte[][] fields = new byte[4][];
            for (int field = 0; field < 4; field++) {
                int length = buffer.getInt();
                if (length < 0 || length > buffer.remaining()) {
                    return requests;
                }
                fields[field] = new byte[length];
                buffer.get(fields[field]);
            }
            request.method = new String(fields[0], java.nio.charset.StandardCharsets.UTF_8);
            request.url = new String(fields[1], java.nio.charset.StandardCharsets.UTF_8);
            request.headers = new String(fields[2], java.nio.charset.StandardCharsets.UTF_8);
            request.body = fields[3].length > 0 ? fields[3] : null;
            requests.add(request);
        }
        return requests;
    }
    private static native void processSetEnvironment(long process, byte[] json);
    private static native byte[] tabTakeRequests(long tab);
    static native void tabSetViewport(long tab, float width, float height, float scrollX, float scrollY);
    static native void tabSetHistoryLength(long tab, int length);
    static native boolean tabRunFrame(long tab, float width, double timestamp);
    static native void tabSetCurrentScript(long tab, int ordinal);
    // A parsed external script's load (it ran) or error (not fetched) event (m10).
    static native void tabScriptEvent(long tab, int ordinal, boolean failed);

    static void setEnvironment(long process, String json) {
        processSetEnvironment(process, json.getBytes(StandardCharsets.UTF_8));
    }

    // What page script asked of the shell (JsPageRequests in js_seam.h).
    static final class Requests {
        String navigateUrl;
        boolean navigateReplace;
        boolean reload;
        String historyUrl;
        boolean historyReplace;
        boolean hasHistoryDelta;
        int historyDelta;
        boolean hasScroll;
        float scrollX;
        float scrollY;
        boolean wantsFrame;
        // <iframe> loads: frame handles (opaque, back to tabFrameNavigate) and absolute URLs.
        long[] frameLoads = new long[0];
        String[] frameLoadUrls = new String[0];
        // <a download href=blob:...> (m8.3): a file to save and share; null when none.
        String downloadName;
        String downloadType;
        byte[] downloadBytes;
    }

    // Frames (milestone 8): the shell fetches and parses a frame load like a page, then hands
    // the document to the frame, runs its scripts there and fires its load events.
    static native int tabFrameNavigate(long tab, long frame, long document, String url);
    private static native boolean tabFrameRunScript(long tab, long frame, byte[] source, String name);
    static native void tabFrameDispatchLoaded(long tab, long frame);

    static boolean frameRunScript(long tab, long frame, String source, String name) {
        return tabFrameRunScript(tab, frame, source.getBytes(StandardCharsets.UTF_8), name);
    }

    // ES modules (milestone 8): a <script type=module> runs through these; its imports are
    // fetched by C calling loadModule below, synchronously, on the JS thread.
    private static native boolean tabRunModule(long tab, byte[] source, String name);
    private static native boolean tabFrameRunModule(long tab, long frame, byte[] source, String name);
    // Points the process's module loader at loadModule. False when JNI could not find it.
    static native boolean processSetModuleLoader(long process);
    // External scripts and modules compile through a per-URL bytecode cache in directory, at
    // most capacityBytes on disk (src/c/script_cache.h). False when the directory cannot be
    // used; scripts then compile on every visit.
    static native boolean processSetScriptCache(long process, String directory, long capacityBytes);
    // The cache's counters: hits, misses, rejected corrupt, rejected engine, writes,
    // evictions, bytes on disk, writes dropped (writer queue full), writes queued now.
    static native long[] processScriptCacheStats(long process);

    static boolean runModule(long tab, String source, String name) {
        return tabRunModule(tab, source.getBytes(StandardCharsets.UTF_8), name);
    }

    static boolean frameRunModule(long tab, long frame, String source, String name) {
        return tabFrameRunModule(tab, frame, source.getBytes(StandardCharsets.UTF_8), name);
    }

    // Where imports come from. The app's network by default; tests and SiteProbe swap it.
    // Blocking on the JS thread is the cost of the simple design: the import graph is
    // fetched one file at a time as it compiles (see js_seam.c, "ES modules").
    static volatile PageScripts.Loader moduleLoader = Page::fetchScript;

    // Called from C (jni_bridge.c jni_module_fetch) with an absolute URL. null tells C the
    // load failed; it throws the TypeError the page sees.
    static byte[] loadModule(String url) {
        try {
            return moduleLoader.load(url).getBytes(StandardCharsets.UTF_8);
        } catch (java.io.IOException | RuntimeException failure) {
            return null;
        }
    }

    // Called from C (jni_bridge.c jni_sync_fetch) for a synchronous XMLHttpRequest, on the JS
    // thread: the request blocks it, as the module loader does. Formats in js_seam.h
    // JsSyncFetch (little-endian lengths). null: the request could not be made.
    static byte[] syncFetch(byte[] request) {
        try {
            java.nio.ByteBuffer in = java.nio.ByteBuffer.wrap(request).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            String[] text = new String[3];
            for (int index = 0; index < 3; index++) {
                int length = in.getInt();
                text[index] = new String(request, in.position(), length, StandardCharsets.UTF_8);
                in.position(in.position() + length);
            }
            int bodyLength = in.getInt();
            byte[] body = null;
            if (bodyLength != -1) {
                body = java.util.Arrays.copyOfRange(request, in.position(), in.position() + bodyLength);
                in.position(in.position() + bodyLength);
            }
            boolean credentials = in.get() != 0;
            byte[] url;
            byte[] headers;
            byte[] answerBody;
            int status;
            try {
                Page answer = Page.fetchForScript(text[0], text[1], text[2], body, text[1], credentials);
                status = Math.max(answer.status, 1);
                url = answer.finalUrl.getBytes(StandardCharsets.UTF_8);
                headers = answer.responseHeaders.getBytes(StandardCharsets.UTF_8);
                answerBody = answer.scriptBody != null ? answer.scriptBody : new byte[0];
            } catch (java.io.IOException failure) {
                status = 0;
                url = new byte[0];
                headers = new byte[0];
                answerBody = new byte[0];
            }
            java.nio.ByteBuffer out = java.nio.ByteBuffer.allocate(16 + url.length + headers.length + answerBody.length).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            out.putInt(status).putInt(url.length).put(url).putInt(headers.length).put(headers).putInt(answerBody.length).put(answerBody);
            return out.array();
        } catch (RuntimeException malformed) {
            return null;
        }
    }

    static Requests takeRequests(long tab) {
        byte[] raw = tabTakeRequests(tab);
        if (raw == null) {
            return null;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(raw);
        Requests requests = new Requests();
        int navigateLength = buffer.getInt();
        if (navigateLength >= 0) {
            requests.navigateUrl = new String(raw, buffer.position(), navigateLength, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + navigateLength);
        }
        requests.navigateReplace = buffer.get() != 0;
        requests.reload = buffer.get() != 0;
        int historyLength = buffer.getInt();
        if (historyLength >= 0) {
            requests.historyUrl = new String(raw, buffer.position(), historyLength, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + historyLength);
        }
        requests.historyReplace = buffer.get() != 0;
        requests.hasHistoryDelta = buffer.get() != 0;
        requests.historyDelta = buffer.getInt();
        requests.hasScroll = buffer.get() != 0;
        requests.scrollX = buffer.getFloat();
        requests.scrollY = buffer.getFloat();
        requests.wantsFrame = buffer.get() != 0;
        int frameLoads = buffer.getInt();
        requests.frameLoads = new long[frameLoads];
        requests.frameLoadUrls = new String[frameLoads];
        for (int index = 0; index < frameLoads; index++) {
            requests.frameLoads[index] = buffer.getLong();
            int length = buffer.getInt();
            requests.frameLoadUrls[index] = new String(raw, buffer.position(), length, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + length);
        }
        if (buffer.hasRemaining() && buffer.get() != 0) {
            int nameLength = buffer.getInt();
            requests.downloadName = new String(raw, buffer.position(), nameLength, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + nameLength);
            int typeLength = buffer.getInt();
            requests.downloadType = new String(raw, buffer.position(), typeLength, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + typeLength);
            int byteLength = buffer.getInt();
            requests.downloadBytes = java.util.Arrays.copyOfRange(raw, buffer.position(), buffer.position() + byteLength);
            buffer.position(buffer.position() + byteLength);
        }
        return requests;
    }

    // ---- error log (milestone 5.2) ------------------------------------------------------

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

    // ---- CSS (milestone 7) ----------------------------------------------------------------

    static native void tabSetLinkSheet(long tab, int ordinal, byte[] text);
    static native void setLayoutViewport(float height, float pixelRatio);
}
