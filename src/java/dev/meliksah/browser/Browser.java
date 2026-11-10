package dev.meliksah.browser;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

// The Java half of the platform interface (src/c/platform.h) for the browser core in C (#67):
// the core thread, HTTP exchanges over HttpURLConnection (the NDK has no public TLS), text in
// charsets the core leaves to the platform, and a Skin that draws what the core presents.
// Everything about pages -- tabs, history, loads, redirects, cookies, the session file, the
// page store -- is the core's; this class only carries bytes between it and the platform.
//
// Plain JDK (no android.*), so the host JVM runs exactly this code in tests and tools; the
// Android parts (views, ImageDecoder, the share sheet) live in the Skin MainActivity provides.
//
// Threads:
//   core      one thread, owned here: every call into the core (run, the queries) and every
//             Skin callback except decodeImage happens on it. 16 MB stack: QuickJS recurses on
//             the native stack for deep expressions.
//   network   HTTP exchanges, one per request, threads come and go with use; a request's
//             answer goes back into the core's inbox from here.
//   any       post* may be called from any thread (the UI thread mostly).
final class Browser {
    static {
        // The JDK's HttpURLConnection silently drops Sec-* request headers unless this is set
        // before its first use; Android's does not filter them. Set here so the host tools
        // send what the phone sends.
        System.setProperty("sun.net.http.allowRestrictedHeaders", "true");
    }

    // What a skin shows, and the platform services only it can give. Core thread unless noted.
    interface Skin {
        // scrollY/scrollX: Integer.MIN_VALUE keeps the scroll position; else CSS px to show from.
        void present(int tab, DisplayList list, float layoutWidth, float pageWidth, int scrollY, int scrollX);

        void chrome(Chrome chrome);

        void console(int tab, String text);

        // null: no text field has focus.
        void field(Field field);

        void select(Select select);

        void download(int tab, String name, String type, byte[] bytes);

        // rgba premultiplied (pixels decoded in C), or null and the handle of a decodeImage result.
        void imageReady(int tab, int index, byte[] rgba, int width, int height, long handle);

        // indices null: every image of the tab's page.
        void imagesDropped(int tab, int[] indices);

        // At the next display refresh call Browser.frame once.
        void requestFrame();

        // Decode worker thread (a C thread). WebP/AVIF: a handle for imageReady, sizes = pixel
        // width, height, natural width, height; 0 when the platform cannot read it either.
        long decodeImage(byte[] bytes, int maximumWidth, int maximumHeight, int[] sizes);

        void imageDiscard(long handle);

        // A command row only the skin can carry out (Commands.URL_FOCUS, PALETTE_OPEN,
        // CONSOLE_TOGGLE, LOG_EXPORT; #85). Tools have no URL field or panels: they ignore it.
        default void command(String name, String argument) {
        }

        // #107: the core laid the page and the chrome out again (android.chrome core). Core thread.
        default void panels() {
        }

        // Media (#91; the phone's decoders are media_android.c). A <video>'s surface: something
        // a decoder can render into (an android.view.Surface over a SurfaceTexture the skin
        // keeps and shows), or null when the skin has none (then frames come as videoPixels).
        default Object videoSurface(int surface) {
            return null;
        }

        // A picture of width x height was rendered into the surface's texture. True when a view
        // shows that texture now; with false the decoder keeps at most one picture waiting.
        default boolean videoShown(int surface, int width, int height) {
            return false;
        }

        // The surface is gone: drop its view and release what videoSurface made.
        default void videoGone(int surface) {
        }

        // A picture as RGBA pixels (the fallback when there is no surface), valid during the call.
        default void videoPixels(int surface, ByteBuffer rgba, int width, int height) {
        }

        // Advances in em of code points past the font table (#94; platform.h measure_advances):
        // each measured alone in face 0..3 (regular, bold, monospace, monospace bold) with the
        // font the skin draws it with. false: this skin cannot (tools without fonts), and layout
        // keeps its estimates. One call per text run's new code points; never marks.
        default boolean measureAdvances(int face, int[] codePoints, float[] advances) {
            return false;
        }
    }

    // The command names this skin posts and carries out (src/c/browser_commands.c has the rows,
    // #85). The skin names a command only through these: the host test reads this class and
    // checks every name is a row, so a renamed command fails a test, not a button.
    static final class Commands {
        static final String NAVIGATE = "navigate";
        static final String BACK = "back";
        static final String FORWARD = "forward";
        static final String RELOAD = "reload";
        static final String STOP = "stop";
        static final String TAB_NEW = "tab.new";
        static final String TAB_CLOSE = "tab.close";
        static final String TAB_SWITCH = "tab.switch";
        static final String TAB_REOPEN = "tab.reopen";
        static final String FIND = "find";
        static final String COOKIES_CLEAR = "cookies.clear";
        static final String CACHE_CLEAR = "cache.clear";
        static final String SEARCH_ENGINE = "search.engine";
        static final String URL_FOCUS = "url.focus";
        static final String PALETTE_OPEN = "palette.open";
        static final String CONSOLE_TOGGLE = "console.toggle";
        static final String LOG_EXPORT = "log.export";
        static final String SITE_JAVASCRIPT = "site.javascript";
        static final String SITE_IMAGES = "site.images";
        static final String SITE_UA = "site.ua";
        static final String CONFIG_SET = "config.set";
    }

    // What the URL field lists for its text (browser.h browser_palette): mode 0 an address
    // (nothing listed), 1 commands ('>'), 2 about: pages. Enter or a tap posts names[i] with
    // argument (or "" when argumentKinds[i] is 0, no argument).
    static final class Palette {
        static final int ADDRESS = 0;
        static final int COMMANDS = 1;
        static final int PAGES = 2;
        int mode;
        String argument;
        String[] names;
        String[] labels;
        String[] descriptions;
        int[] argumentKinds;
    }

    // Any thread (the UI thread, on each edit of the URL field): no core state is read.
    static Palette palette(String typed) {
        Palette palette = new Palette();
        byte[] packed = palette(utf8(typed));
        if (packed == null) {
            palette.argument = "";
            palette.names = palette.labels = palette.descriptions = new String[0];
            palette.argumentKinds = new int[0];
            return palette;
        }
        ByteBuffer buffer = ByteBuffer.wrap(packed);
        palette.mode = buffer.getInt();
        int count = buffer.getInt();
        palette.argument = readText(buffer);
        palette.names = new String[count];
        palette.labels = new String[count];
        palette.descriptions = new String[count];
        palette.argumentKinds = new int[count];
        for (int index = 0; index < count; index++) {
            palette.names[index] = readText(buffer);
            palette.labels[index] = readText(buffer);
            palette.descriptions[index] = readText(buffer);
            palette.argumentKinds[index] = buffer.getInt();
        }
        return palette;
    }

    static final class Chrome {
        int[] tabIds;
        String[] tabLabels;
        int active;
        String url;
        String title;
        String status;
        float progress;
        boolean loading;
        boolean canGoBack;
        boolean canGoForward;
        int searchEngine;
        String searchTemplate;
        // #107: android.chrome is core: the skin draws the core's chrome (chromeBuild) instead of
        // its own views.
        boolean chromePanels;
    }

    // #107: what a touch, Enter, back or a skin command on the core-drawn chrome asks the skin to
    // do (chrome_phone.h ChromeAction; jni_browser.c packs it).
    static final class ChromeAction {
        static final int NONE = 0;
        static final int REDRAW = 1;
        static final int COMMAND = 2;
        static final int EDIT = 3;
        static final int AREA = 4;
        static final int PANEL = 5;
        static final int CONSOLE_LINE = 6;
        static final int BACKGROUND = 7;
        static final int SEARCH_ENGINES = 8;

        int kind;
        int keyboard;  // 1 show the soft keyboard, -1 hide it, 0 leave it
        int panel;
        int panelKind;
        float x;
        float y;
        int delta;
        String command = "";
        String argument = "";

        static ChromeAction parse(byte[] packed) {
            ChromeAction action = new ChromeAction();
            if (packed == null) {
                return action;
            }
            ByteBuffer buffer = ByteBuffer.wrap(packed);
            action.kind = buffer.getInt();
            action.keyboard = buffer.getInt();
            action.panel = buffer.getInt();
            action.panelKind = buffer.getInt();
            action.x = buffer.getFloat();
            action.y = buffer.getFloat();
            action.delta = buffer.getInt();
            action.command = readText(buffer);
            action.argument = readText(buffer);
            return action;
        }
    }

    // The touch kinds chromeTouch takes (chrome_phone.h ChromeTouchKind).
    static final int TOUCH_TAP = 1;
    static final int TOUCH_LONG_PRESS = 2;
    static final int TOUCH_SWIPE = 3;
    static final int TOUCH_DRAG = 4;

    // browser_post_panel_area's flags (browser.h PANEL_AREA_*).
    static final int PANEL_AREA_CONSOLE = 1;
    static final int PANEL_AREA_NO_TABS = 2;

    static final class Field {
        int tab;
        int hint;
        String value;
        int caret;
        int maximumLength;
        float[] box = new float[4];
    }

    static final class Select {
        int tab;
        int select;
        int selected;
        String[] labels;
        boolean[] disabled;
    }

    // FIELD_HINT_* (browser.h), in order.
    static final int FIELD_HINT_TEXT = 0;
    static final int FIELD_HINT_SEARCH = 1;
    static final int FIELD_HINT_EMAIL = 2;
    static final int FIELD_HINT_URL = 3;
    static final int FIELD_HINT_TEL = 4;
    static final int FIELD_HINT_NUMBER = 5;
    static final int FIELD_HINT_PASSWORD = 6;
    static final int FIELD_HINT_TEXTAREA = 7;

    // SEARCH_* (url.h).
    static final int SEARCH_GOOGLE = 0;
    static final int SEARCH_DUCKDUCKGO = 1;
    static final int SEARCH_CUSTOM = 2;
    static final String[] SEARCH_ENGINE_NAMES = {"Google", "DuckDuckGo", "custom engine"};

    // The prelude's lazily loaded parts (browser.h browser_prelude_modules), read by the skin.
    static final String[] PRELUDE_MODULES = {"url", "observers", "net", "intl", "messaging", "canvas", "traversal", "eventtarget", "stylesheets",
        "customelements", "blob", "selection", "forms", "streams", "worker", "workerscope", "media", "webcrypto", "webapis"};

    // ---- request identity the skin decides once per process ------------------------------------

    // Chrome's stable major in 2026-10, counted from the 4-week release train (not looked up:
    // no network check here). It goes stale: sites gate features on it, and a Chrome too old
    // for them is what a stale number looks like. Sites (Google first) treat an unknown UA as a
    // bot: "dev.meliksah.browser/0.5" got the owner the unusual-traffic CAPTCHA page (m7.1).
    static final int CHROME_MAJOR = 153;

    static String chromeUserAgent(String release, String model) {
        String cleanModel = model == null || model.isEmpty() ? "K" : model.replace(';', ' ').replace(')', ' ').trim();
        return "Mozilla/5.0 (Linux; Android " + release + "; " + cleanModel + ") AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" + CHROME_MAJOR
                + ".0.0.0 Mobile Safari/537.36";
    }

    // Ours (#86): the platform the way Firefox names it, Mobile for the sites that ask, and our own
    // product token instead of a borrowed engine's. Sites the config marks ua = chrome get
    // chromeUserAgent instead.
    static String honestUserAgent(String release, String version) {
        return "Mozilla/5.0 (Android " + release + "; Mobile) Browser/" + version;
    }

    // From the device's locale list, the same list navigator.languages gives:
    // "tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7".
    static String acceptLanguageFrom(java.util.List<String> tags) {
        StringBuilder header = new StringBuilder();
        int quality = 10;
        for (String tag : tags) {
            if (tag == null || tag.isEmpty() || tag.indexOf(',') >= 0 || tag.indexOf(';') >= 0) {
                continue;
            }
            if (header.length() > 0) {
                header.append(',');
            }
            header.append(tag);
            if (quality < 10) {
                header.append(";q=0.").append(quality);
            }
            if (quality > 1) {
                quality--;
            }
        }
        return header.length() > 0 ? header.toString() : "en-US,en;q=0.9";
    }

    // A usable custom search template (url.h url_is_search_template's rule, for the dialog's
    // own check before it posts): an http(s) URL with %s where the query goes.
    static boolean isSearchTemplate(String template) {
        if (template == null || !template.contains("%s") || template.length() > 2048) {
            return false;
        }
        String lower = template.trim().toLowerCase(java.util.Locale.ROOT);
        return lower.startsWith("https://") || lower.startsWith("http://");
    }

    // Every JNI transition this object makes or takes, both ways (the #67 measurement).
    final AtomicLong transitions = new AtomicLong();

    private final Skin skin;
    private long handle;
    private final ScheduledExecutorService core = Executors.newSingleThreadScheduledExecutor(runnable -> {
        Thread thread = new Thread(null, runnable, "core", 16L * 1024 * 1024);
        thread.setDaemon(true);
        return thread;
    });
    private final ExecutorService network = Executors.newCachedThreadPool(runnable -> {
        Thread thread = new Thread(runnable, "fetch");
        thread.setDaemon(true);
        return thread;
    });
    private final AtomicBoolean runQueued = new AtomicBoolean();
    // Set by close(): network threads stop posting into a core that is going away.
    private volatile boolean closing;
    // Core thread only: the pending timer run and when it is due (ms, nanoTime clock).
    private ScheduledFuture<?> timer;
    private long timerDue;
    // One record per request in flight. Every request gets exactly one answer, cancelled ones too
    // (platform.h): the core keeps the request's slot until it comes. The exchange thread and a
    // cancel race to give it; answered decides, and the loser posts nothing. A cancel answers at
    // once instead of waiting for the thread: OpenJDK's HttpURLConnection cannot stop a read
    // blocked on a silent stream from another thread (disconnect() waits for the reader's lock;
    // seen in a thread dump, #81), so waiting would hold the slot for the 300 s stream timeout.
    // A cancel that comes after the answer finds no record: a remembered id would hit the next
    // request that gets it (a slot's id comes back after 65536 hops).
    private static final class Exchange {
        final boolean stream;
        final AtomicBoolean answered = new AtomicBoolean();
        volatile boolean cancelled;
        volatile HttpURLConnection connection;

        Exchange(boolean stream) {
            this.stream = stream;
        }
    }

    private final ConcurrentHashMap<Integer, Exchange> running = new ConcurrentHashMap<>();
    private static final String CANCELLED = "IOException: Canceled";
    // Host tools only: a saved-fixture network (URL -> bytes, null for 404) answering instead of
    // HttpURLConnection, so a bench measures the same bytes on every run. Never set in the app.
    static volatile java.util.function.Function<String, byte[]> fixtureNetwork;
    // Host tools only: hears every answer read whole (URL, status, body), to save fixtures.
    static volatile Recorder recorder;

    interface Recorder {
        void answered(String url, int status, byte[] body, int length);

        // Every request as it starts (stream or whole): a probe's request log.
        default void started(String method, String url, boolean stream) {
        }
    }

    static final class Config {
        String filesDirectory;
        String cacheDirectory;
        long scriptCacheBytes = 64L << 20;
        float[] fontMetrics;
        String userAgent;
        // What ua = honest sites are told (#86); null: userAgent for every site.
        String honestUserAgent;
        String acceptLanguage;
        String environmentJson = "{}";
        byte[] prelude;
        String[] moduleNames = new String[0];
        byte[][] moduleSources = new byte[0][];
        boolean restoreSession = true;
        float width = 412;
        float height = 780;
        float density = 1;
        // Host tools only (WPT): every laid-out image loads, whatever the viewport.
        boolean loadAllImages;
        // Host tools only (#89): media decodes through the core's codec-free fake (media_fake.c),
        // and plays unmuted without a gesture (WPT's media tests do). The app sets neither: the
        // phone has no decoder yet, and keeps the autoplay policy.
        boolean fakeMedia;
        boolean autoplayAllowed;
    }

    // Starts the core on its thread and waits for it. Throws when the core could not start.
    Browser(Skin skin, Config config) {
        // Loaded here rather than in a static block: the static helpers below (user agent,
        // templates) are used by code that runs without the native library (host unit tests).
        System.loadLibrary("browser");
        this.skin = skin;
        long made;
        try {
            made = core.submit(() -> {
                transitions.incrementAndGet();
                return create(this, config.filesDirectory, config.cacheDirectory, config.scriptCacheBytes, config.fontMetrics, config.userAgent,
                        config.honestUserAgent, config.acceptLanguage, config.environmentJson.getBytes(StandardCharsets.UTF_8), config.prelude, config.moduleNames,
                        config.moduleSources, config.restoreSession, config.width, config.height, config.density,
                        (config.loadAllImages ? 1 : 0) | (config.fakeMedia ? 2 : 0) | (config.autoplayAllowed ? 4 : 0));
            }).get();
        } catch (InterruptedException | java.util.concurrent.ExecutionException failure) {
            throw new IllegalStateException(failure);
        }
        if (made == 0) {
            throw new IllegalStateException("the browser core did not start");
        }
        handle = made;
        wake();
    }

    // Writes the session and cookies, then frees the core. The object is dead afterwards.
    void close() {
        closing = true;
        // A socket thread must not post into a core that is about to be freed: abort() waits for a step
        // in progress and makes every later one a no-op.
        for (WebSocketLink link : sockets.values()) {
            link.abort();
        }
        socketThreads.shutdownNow();
        synchronized (sockets) {
            if (closeTimer != null) {
                closeTimer.shutdownNow();
            }
        }
        network.shutdownNow();
        try {
            socketThreads.awaitTermination(1, TimeUnit.SECONDS);
            network.awaitTermination(2, TimeUnit.SECONDS);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        try {
            core.submit(() -> {
                transitions.incrementAndGet();
                destroy(handle);
                handle = 0;
            }).get();
        } catch (InterruptedException | java.util.concurrent.ExecutionException ignored) {
            // the process is going anyway
        }
        core.shutdownNow();
    }

    // ---- the core thread --------------------------------------------------------------------

    void wake() {
        if (runQueued.compareAndSet(false, true)) {
            core.execute(this::runOnce);
        }
    }

    private void runOnce() {
        runQueued.set(false);
        if (handle == 0) {
            return;
        }
        transitions.incrementAndGet();
        long delay = run(handle);
        if (delay == 0) {
            wake();
        } else if (delay > 0) {
            long due = System.nanoTime() / 1000000 + delay;
            if (timer != null && !timer.isDone() && timerDue <= due) {
                return;
            }
            if (timer != null) {
                timer.cancel(false);
            }
            timerDue = due;
            timer = core.schedule(this::runOnce, delay, TimeUnit.MILLISECONDS);
        }
    }

    // Runs task on the core thread with the core's handle and waits for its result (tools).
    <T> T onCore(java.util.function.LongFunction<T> task) {
        try {
            return core.submit(() -> task.apply(handle)).get();
        } catch (InterruptedException | java.util.concurrent.ExecutionException failure) {
            throw new IllegalStateException(failure);
        }
    }

    // ---- input, from any thread ---------------------------------------------------------------

    private static byte[] utf8(String text) {
        return text == null ? null : text.getBytes(StandardCharsets.UTF_8);
    }

    private void posted(boolean wasEmpty) {
        transitions.incrementAndGet();
        if (wasEmpty) {
            wake();
        }
    }

    void frame(double timeMs) {
        posted(postFrame(handle, timeMs));
    }

    void viewport(float width, float height, float scrollX, float scrollY, float density) {
        posted(postViewport(handle, width, height, scrollX, scrollY, density));
    }

    void tap(float x, float y, String nearbyHref) {
        posted(postTap(handle, x, y, utf8(nearbyHref)));
    }

    void navigate(String url) {
        posted(postNavigate(handle, utf8(url)));
    }

    // A user action by name (Commands; #85). argument: "" or null for none.
    void command(String name, String argument) {
        posted(postCommand(handle, utf8(name), utf8(argument == null ? "" : argument)));
    }

    // Tools' shorthands (HostSkin, Screenshot, tests), through the same commands.
    void openTab() {
        command(Commands.TAB_NEW, "");
    }

    void closeTab(int tab) {
        command(Commands.TAB_CLOSE, Integer.toString(tab));
    }

    void enter() {
        posted(postSimple(handle, 6, 0));
    }

    void blur() {
        posted(postSimple(handle, 7, 0));
    }

    void consoleOpen(boolean open) {
        posted(postSimple(handle, 8, open ? 1 : 0));
    }

    void pause() {
        posted(postSimple(handle, 10, 0));
    }

    void edit(String text, int caret, int compositionStart, int compositionEnd) {
        posted(postEdit(handle, text, caret, compositionStart, compositionEnd));
    }

    void chooseOption(int select, int index) {
        posted(postChooseOption(handle, select, index));
    }

    void consoleLine(String text) {
        posted(postConsoleLine(handle, utf8(text)));
    }

    // #107: the window the core lays the phone's chrome and the page out in (CSS px), with
    // PANEL_AREA_* flags. A 0 x 0 area hands the page the whole view again (android.chrome native).
    void panelArea(float width, float height, int flags) {
        posted(postPanelArea(handle, width, height, flags));
    }

    // A click (1), wheel (2), close (3) or focus (4) in panel (browser_post_panel_input).
    void panelInput(int panel, int kind, float x, float y, int delta) {
        posted(postPanelInput(handle, panel, kind, x, y, delta));
    }

    // ---- core-thread queries for tools (they hop to the core thread themselves) ----------------

    static final class Result {
        final boolean isException;
        final String text;

        Result(boolean isException, String text) {
            this.isException = isException;
            this.text = text;
        }
    }

    Result evaluate(int tab, String source, String name) {
        byte[] packed = onCore(core -> {
            transitions.incrementAndGet();
            return evaluate(core, tab, utf8(source), name);
        });
        if (packed == null || packed.length == 0) {
            return new Result(true, "");
        }
        return new Result(packed[0] != 0, new String(packed, 1, packed.length - 1, StandardCharsets.UTF_8));
    }

    int activeTab() {
        return onCore(core -> {
            transitions.incrementAndGet();
            return activeTab(core);
        });
    }

    boolean loading(int tab) {
        return onCore(core -> {
            transitions.incrementAndGet();
            return tabLoading(core, tab);
        });
    }

    // BROWSER_BUSY_* bits (browser.h): 1 load, 2 images, 4 fetch()/XHR, 8 frames, 16 a layout
    // waiting for the next frame; 0 when quiet.
    static final int BUSY_LOAD = 1;
    static final int BUSY_IMAGES = 2;
    static final int BUSY_REQUESTS = 4;
    static final int BUSY_FRAMES = 8;
    static final int BUSY_LAYOUT = 16;

    int busy(int tab) {
        return onCore(core -> {
            transitions.incrementAndGet();
            return tabBusy(core, tab);
        });
    }

    byte[] layout(int tab, float width) {
        return onCore(core -> {
            transitions.incrementAndGet();
            return layout(core, tab, width);
        });
    }

    private String text(int what, int tab) {
        byte[] bytes = onCore(core -> {
            transitions.incrementAndGet();
            return text(core, what, tab);
        });
        return bytes == null ? "" : new String(bytes, StandardCharsets.UTF_8);
    }

    String console(int tab) {
        return text(0, tab);
    }

    String url(int tab) {
        return text(1, tab);
    }

    String title(int tab) {
        return text(2, tab);
    }

    // "YYYY-MM-DD HH:MM:SS url" lines, oldest first, custom searches redacted (the error export).
    java.util.List<String> recentNavigations() {
        java.util.List<String> lines = new java.util.ArrayList<>();
        for (String line : text(3, 0).split("\n")) {
            if (!line.isEmpty()) {
                lines.add(line);
            }
        }
        return lines;
    }

    // posts, runs, platform calls, fetches, presents, chromes, fetch slots made, fetch slots in use
    // (browser.h BrowserCounters).
    long[] counters() {
        return onCore(core -> {
            transitions.incrementAndGet();
            return counters(core);
        });
    }

    // ---- the platform, called by the core ---------------------------------------------------------

    void fetchStart(int id, String method, String url, byte[] headers, byte[] body, int maximumBytes, int timeoutMs, boolean stream) {
        transitions.incrementAndGet();
        Recorder listening = recorder;
        if (listening != null) {
            listening.started(method, url, stream);
        }
        Exchange state = new Exchange(stream);
        running.put(id, state);
        network.execute(() -> exchange(id, state, method, url, headers, body, maximumBytes, timeoutMs));
    }

    // Answers the request now (the post goes through the inbox like any other) and asks the
    // exchange to stop. Whatever its thread posts afterwards carries an id the core has ended:
    // dropped by number.
    void fetchCancel(int id) {
        transitions.incrementAndGet();
        Exchange state = running.remove(id);
        if (state == null) {
            return;  // already answered
        }
        state.cancelled = true;
        finish(id, state, 0, null, null, 0, CANCELLED);
        HttpURLConnection connection = state.connection;
        if (connection != null) {
            // Stops the transfer where the implementation can (Android's closes the socket; not
            // checked on a device). OpenJDK's waits for the reader instead, hence a pool thread.
            network.execute(connection::disconnect);
        }
    }

    // ---- WebSocket (#196) ---------------------------------------------------------------------------
    //
    // The platform half of a socket is this thread; the protocol is src/c/websocket.c, the code Linux and
    // the host tests run, reached through four natives (wsNew, wsStep, wsTake, wsFree) that only move
    // bytes and inputs. Per connection: a reader thread that connects, does TLS, reads and feeds, and a
    // writer thread that applies the page's send/close and writes what the state machine queued, so a
    // slow peer never blocks the core thread. Answers (open, message, close, error) are posted by the
    // natives into the same inbox fetch uses. Only the core's WebSocket policy (origin, mixed content,
    // ports, cookies) lives above this.
    //
    // This has run on the host JVM only (tests/WebSocketTest.java); the TLS stack there is the JDK's,
    // on the phone it is Conscrypt's.

    static final int WS_FEED = 0;
    static final int WS_TEXT = 1;
    static final int WS_BINARY = 2;
    static final int WS_CLOSE = 3;
    static final int WS_ENDED = 4;
    // A writer wake-up with no input: the reader queued bytes (a pong, a close echo) behind a step.
    static final int WS_FLUSH = 5;
    // wsStep's answer: bit 0 finished, bit 1 wake the core, bits 4.. the phase (websocket.h).
    static final int WS_FINISHED = 1;
    static final int WS_WAKE = 2;
    static final int WS_PHASE_SHIFT = 4;
    static final int WS_PHASE_HANDSHAKE = 0;
    static final int WS_CONNECT_TIMEOUT_MS = 30000;
    // A Close the peer never answers is cut after this, and the page sees error + 1006 (as on Linux).
    static final int WS_CLOSE_WAIT_MS = 5000;

    private final ConcurrentHashMap<Integer, WebSocketLink> sockets = new ConcurrentHashMap<>();
    private final ExecutorService socketThreads = Executors.newCachedThreadPool(runnable -> {
        Thread thread = new Thread(runnable, "websocket");
        thread.setDaemon(true);
        return thread;
    });
    // Closes sockets whose Close was never answered. Made on first use, under sockets' monitor.
    private ScheduledExecutorService closeTimer;

    private ScheduledExecutorService closeTimer() {
        synchronized (sockets) {
            if (closeTimer == null) {
                closeTimer = Executors.newSingleThreadScheduledExecutor(runnable -> {
                    Thread thread = new Thread(runnable, "websocket-close");
                    thread.setDaemon(true);
                    return thread;
                });
            }
            return closeTimer;
        }
    }

    void wsOpen(int id, String url, String protocols, byte[] headers, int maximumMessageBytes) {
        transitions.incrementAndGet();
        WebSocketLink link = new WebSocketLink(id, url, protocols, headers, maximumMessageBytes);
        sockets.put(id, link);
        try {
            socketThreads.execute(link::run);
        } catch (RejectedExecutionException closingDown) {
            sockets.remove(id, link);  // the process is stopping: the core frees its entries itself
        }
    }

    void wsSend(int id, boolean binary, byte[] bytes) {
        transitions.incrementAndGet();
        WebSocketLink link = sockets.get(id);
        if (link != null) {
            link.enqueue(binary ? WS_BINARY : WS_TEXT, 0, bytes);
        }
    }

    void wsClose(int id, int code, byte[] reason) {
        transitions.incrementAndGet();
        WebSocketLink link = sockets.get(id);
        if (link != null) {
            link.close(code, reason);
        }
    }

    private final class WebSocketLink {
        final int id;
        final String protocols;
        final byte[] headers;
        final int maximumMessageBytes;
        final boolean secure;
        final String hostHeader;
        final String target;
        final String host;
        final int port;
        // Guards the native connection (every wsStep/wsTake/wsFree), the command queue and the flags below.
        final Object lock = new Object();
        long nativeSocket;
        boolean aborted;
        boolean stopWriter;
        final ArrayDeque<Object[]> commands = new ArrayDeque<>();
        final CountDownLatch writerDone = new CountDownLatch(1);
        boolean writerStarted;
        java.util.concurrent.Future<?> closeCut;
        // The socket the threads use. Closing the plain one unblocks any read, write or connect on it
        // from another thread, and unlike SSLSocket.close it cannot wait behind a blocked write.
        volatile Socket plain;
        volatile java.io.OutputStream output;
        volatile boolean connected;
        volatile boolean cancelled;

        WebSocketLink(int id, String url, String protocols, byte[] headers, int maximumMessageBytes) {
            this.id = id;
            this.protocols = protocols;
            this.headers = headers;
            this.maximumMessageBytes = maximumMessageBytes;
            // url is ws:// or wss://, absolute, in request form (platform.h). Host header: the authority as written.
            secure = url.startsWith("wss://");
            String rest = url.substring(secure ? 6 : 5);
            int end = 0;
            while (end < rest.length() && "/?#".indexOf(rest.charAt(end)) < 0) {
                end++;
            }
            hostHeader = rest.substring(0, end);
            String tail = rest.substring(end);
            int fragment = tail.indexOf('#');
            if (fragment >= 0) {
                tail = tail.substring(0, fragment);
            }
            target = tail.isEmpty() ? "/" : tail.charAt(0) == '?' ? "/" + tail : tail;
            String name = hostHeader;
            String portText = null;
            if (name.startsWith("[")) {
                int close = name.indexOf(']');
                portText = close >= 0 && close + 1 < name.length() && name.charAt(close + 1) == ':' ? name.substring(close + 2) : null;
                name = close >= 0 ? name.substring(1, close) : name;
            } else {
                int colon = name.lastIndexOf(':');
                if (colon >= 0) {
                    portText = name.substring(colon + 1);
                    name = name.substring(0, colon);
                }
            }
            int parsedPort = secure ? 443 : 80;
            if (portText != null && !portText.isEmpty()) {
                try {
                    parsedPort = Integer.parseInt(portText);
                } catch (NumberFormatException ignored) {
                    parsedPort = -1;
                }
            }
            host = name;
            port = parsedPort;
        }

        // Core thread (and the writer for its own FLUSH): queue an input for the writer.
        void enqueue(int kind, int code, byte[] bytes) {
            synchronized (lock) {
                if (aborted || stopWriter) {
                    return;
                }
                commands.add(new Object[] {kind, code, bytes});
                lock.notifyAll();
            }
        }

        // The page's close(). While connecting it abandons the connection (the standard fails it, and
        // the reader answers error + 1006); once connected the Close frame goes out through the writer.
        void close(int code, byte[] reason) {
            if (!connected) {
                cancelled = true;
                closePlain();
            }
            enqueue(WS_CLOSE, code, reason);
        }

        // Browser.close(): no more natives, nothing more posted. Waits for a step in progress.
        void abort() {
            synchronized (lock) {
                aborted = true;
                stopWriter = true;
                lock.notifyAll();
            }
            closePlain();
        }

        void closePlain() {
            Socket socket = plain;
            if (socket != null) {
                try {
                    socket.close();
                } catch (IOException ignored) {
                    // nothing to do for a socket that will not close
                }
            }
        }

        // One input to the state machine, under the lock. -1: aborted, nothing was done.
        private int step(int kind, int code, byte[] bytes) {
            if (aborted || nativeSocket == 0) {
                return -1;
            }
            transitions.incrementAndGet();
            int flags = wsStep(nativeSocket, kind, code, bytes);
            if ((flags & WS_WAKE) != 0) {
                wake();
            }
            return flags;
        }

        private Socket connect() throws IOException {
            Socket raw = new Socket();
            plain = raw;
            if (cancelled) {
                throw new IOException("closed while connecting");
            }
            if (port < 1 || port > 65535) {
                throw new IOException("bad port");
            }
            long deadline = System.nanoTime() + WS_CONNECT_TIMEOUT_MS * 1000000L;
            IOException last = null;
            boolean connectedTcp = false;
            for (InetAddress address : InetAddress.getAllByName(host)) {
                long left = (deadline - System.nanoTime()) / 1000000L;
                if (left <= 0 || cancelled) {
                    break;
                }
                try {
                    raw.connect(new InetSocketAddress(address, port), (int) Math.min(left, 10000));
                    connectedTcp = true;
                    break;
                } catch (IOException failure) {
                    last = failure;
                    if (cancelled) {
                        break;
                    }
                    // A socket that failed to connect cannot be reused for the next address.
                    raw.close();
                    raw = new Socket();
                    plain = raw;
                }
            }
            if (!connectedTcp) {
                throw last != null ? last : new IOException("could not connect");
            }
            raw.setTcpNoDelay(true);
            raw.setSoTimeout(WS_CONNECT_TIMEOUT_MS);
            if (!secure) {
                return raw;
            }
            // System trust, SNI, and the name check in the handshake: the platform's trust manager compares
            // the certificate to `host` when the endpoint identification algorithm is HTTPS (on Android that
            // is HttpsURLConnection's default verifier, called from Conscrypt's trust manager). Nothing here
            // turns verification down; a certificate that fails ends the connection like a refused one.
            javax.net.ssl.SSLSocket tls = (javax.net.ssl.SSLSocket) ((javax.net.ssl.SSLSocketFactory) javax.net.ssl.SSLSocketFactory.getDefault())
                    .createSocket(raw, host, port, true);
            javax.net.ssl.SSLParameters parameters = tls.getSSLParameters();
            parameters.setEndpointIdentificationAlgorithm("HTTPS");
            if (!host.contains(":") && !host.matches("[0-9.]+")) {
                parameters.setServerNames(java.util.Collections.singletonList(new javax.net.ssl.SNIHostName(host)));
            }
            tls.setSSLParameters(parameters);
            tls.startHandshake();
            return tls;
        }

        // Takes what the state machine queued and writes it. The caller is the only writer at that moment.
        private void writeOutput(byte[] bytes) throws IOException {
            if (bytes != null) {
                output.write(bytes);
                output.flush();
            }
        }

        void run() {
            try {
                synchronized (lock) {
                    if (aborted) {
                        return;
                    }
                    transitions.incrementAndGet();
                    nativeSocket = wsNew(handle, id, utf8(hostHeader), utf8(target), utf8(protocols), headers, maximumMessageBytes);
                    if (nativeSocket == 0) {
                        wake();  // wsNew posted the failure itself
                        return;
                    }
                }
                try {
                    Socket socket = connect();
                    InputStream input = socket.getInputStream();
                    output = socket.getOutputStream();
                    if (cancelled) {
                        throw new IOException("closed while connecting");
                    }
                    connected = true;
                    byte[] request;
                    synchronized (lock) {
                        request = aborted ? null : wsTake(nativeSocket);
                    }
                    writeOutput(request);
                    synchronized (lock) {
                        writerStarted = true;
                    }
                    socketThreads.execute(this::writerLoop);
                    readLoop(socket, input);
                } catch (IOException | RuntimeException failure) {
                    synchronized (lock) {
                        step(WS_ENDED, 0, null);
                    }
                }
            } finally {
                finish();
            }
        }

        private void readLoop(Socket socket, InputStream input) throws IOException {
            byte[] buffer = new byte[16384];
            boolean handshakeOver = false;
            for (;;) {
                int count = input.read(buffer);
                if (count < 0) {
                    synchronized (lock) {
                        step(WS_ENDED, 0, null);
                    }
                    return;
                }
                int flags;
                synchronized (lock) {
                    flags = step(WS_FEED, 0, java.util.Arrays.copyOf(buffer, count));
                }
                if (flags < 0 || (flags & WS_FINISHED) != 0) {
                    enqueue(WS_FLUSH, 0, null);
                    return;
                }
                if (!handshakeOver && (flags >> WS_PHASE_SHIFT) != WS_PHASE_HANDSHAKE) {
                    handshakeOver = true;
                    socket.setSoTimeout(0);  // the 30 s was for the upgrade answer; an open socket may be quiet
                }
                enqueue(WS_FLUSH, 0, null);
            }
        }

        private void writerLoop() {
            try {
                for (;;) {
                    Object[] command;
                    synchronized (lock) {
                        while (commands.isEmpty() && !stopWriter) {
                            lock.wait();
                        }
                        if (commands.isEmpty()) {
                            return;
                        }
                        command = commands.poll();
                    }
                    int kind = (Integer) command[0];
                    byte[] bytes;
                    int flags = 0;
                    synchronized (lock) {
                        if (kind != WS_FLUSH) {
                            flags = step(kind, (Integer) command[1], (byte[]) command[2]);
                        }
                        if (aborted || nativeSocket == 0) {
                            return;
                        }
                        bytes = wsTake(nativeSocket);
                        if (kind == WS_CLOSE && (flags & WS_FINISHED) == 0 && closeCut == null) {
                            closeCut = closeTimer().schedule(this::closePlain, WS_CLOSE_WAIT_MS, TimeUnit.MILLISECONDS);
                        }
                    }
                    writeOutput(bytes);
                    if ((flags & WS_FINISHED) != 0) {
                        closePlain();  // failed before it opened; the reader ends and cleans up
                    }
                }
            } catch (IOException failure) {
                closePlain();  // the reader sees the socket go and ends the connection (error + 1006)
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            } catch (RejectedExecutionException closingDown) {
                // the close timer is gone: the process is stopping
            } finally {
                writerDone.countDown();
            }
        }

        // The reader's last act. A Close echo may still be queued: give the writer half a second.
        private void finish() {
            boolean started;
            synchronized (lock) {
                stopWriter = true;
                lock.notifyAll();
                started = writerStarted;
            }
            if (started) {
                try {
                    writerDone.await(500, TimeUnit.MILLISECONDS);
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                }
            }
            synchronized (lock) {
                if (closeCut != null) {
                    closeCut.cancel(false);
                }
            }
            closePlain();
            synchronized (lock) {
                if (nativeSocket != 0) {
                    wsFree(nativeSocket);
                    nativeSocket = 0;
                }
            }
            sockets.remove(id, this);
        }
    }

    // From the core's own C threads (decode worker).
    void wakeFromCore() {
        transitions.incrementAndGet();
        wake();
    }

    void requestFrame() {
        transitions.incrementAndGet();
        skin.requestFrame();
    }

    void present(int tab, byte[] list, float layoutWidth, float pageWidth, int scrollY, int scrollX) {
        transitions.incrementAndGet();
        DisplayList parsed;
        try {
            parsed = DisplayList.parse(list);
        } catch (IllegalArgumentException malformed) {
            // A bug on one side of the seam shows as a blank page rather than a crash.
            parsed = DisplayList.EMPTY;
        }
        skin.present(tab, parsed, layoutWidth, pageWidth, scrollY, scrollX);
    }

    void chrome(byte[] packed) {
        transitions.incrementAndGet();
        ByteBuffer buffer = ByteBuffer.wrap(packed);
        Chrome chrome = new Chrome();
        int count = buffer.getInt();
        chrome.tabIds = new int[count];
        chrome.tabLabels = new String[count];
        for (int index = 0; index < count; index++) {
            chrome.tabIds[index] = buffer.getInt();
            chrome.tabLabels[index] = readText(buffer);
        }
        chrome.active = buffer.getInt();
        chrome.url = readText(buffer);
        chrome.title = readText(buffer);
        chrome.status = readText(buffer);
        chrome.progress = buffer.getFloat();
        chrome.loading = buffer.get() != 0;
        chrome.canGoBack = buffer.get() != 0;
        chrome.canGoForward = buffer.get() != 0;
        chrome.searchEngine = buffer.getInt();
        chrome.searchTemplate = readText(buffer);
        chrome.chromePanels = buffer.hasRemaining() && buffer.get() != 0;
        skin.chrome(chrome);
    }

    private static String readText(ByteBuffer buffer) {
        int length = buffer.getInt();
        String text = new String(buffer.array(), buffer.position(), length, StandardCharsets.UTF_8);
        buffer.position(buffer.position() + length);
        return text;
    }

    void console(int tab, byte[] text) {
        transitions.incrementAndGet();
        skin.console(tab, new String(text, StandardCharsets.UTF_8));
    }

    void field(byte[] packed) {
        transitions.incrementAndGet();
        if (packed == null) {
            skin.field(null);
            return;
        }
        ByteBuffer buffer = ByteBuffer.wrap(packed);
        Field field = new Field();
        field.tab = buffer.getInt();
        field.hint = buffer.get();
        field.caret = buffer.getInt();
        field.maximumLength = buffer.getInt();
        for (int index = 0; index < 4; index++) {
            field.box[index] = buffer.getFloat();
        }
        field.value = new String(packed, buffer.position(), packed.length - buffer.position(), StandardCharsets.UTF_8);
        skin.field(field);
    }

    void select(byte[] packed) {
        transitions.incrementAndGet();
        ByteBuffer buffer = ByteBuffer.wrap(packed);
        Select select = new Select();
        select.tab = buffer.getInt();
        select.select = buffer.getInt();
        select.selected = buffer.getInt();
        int count = buffer.getInt();
        select.labels = new String[count];
        select.disabled = new boolean[count];
        for (int index = 0; index < count; index++) {
            select.disabled[index] = buffer.get() != 0;
            select.labels[index] = readText(buffer);
        }
        skin.select(select);
    }

    // #107: the core placed the page and the chrome again (Platform.panels); jni_browser.c kept
    // the rects and lists for chromeBuild. Core thread.
    void panels() {
        transitions.incrementAndGet();
        skin.panels();
    }

    void skinCommand(byte[] name, byte[] argument) {
        transitions.incrementAndGet();
        skin.command(new String(name, StandardCharsets.UTF_8), new String(argument, StandardCharsets.UTF_8));
    }

    void download(int tab, byte[] name, byte[] type, byte[] bytes) {
        transitions.incrementAndGet();
        skin.download(tab, new String(name, StandardCharsets.UTF_8), new String(type, StandardCharsets.UTF_8), bytes);
    }

    void imageReady(int tab, int index, byte[] rgba, int width, int height, long handle) {
        transitions.incrementAndGet();
        skin.imageReady(tab, index, rgba, width, height, handle);
    }

    void imagesDropped(int tab, int[] indices) {
        transitions.incrementAndGet();
        skin.imagesDropped(tab, indices);
    }

    long decodeImage(byte[] bytes, int maximumWidth, int maximumHeight, int[] sizes) {
        transitions.incrementAndGet();
        return skin.decodeImage(bytes, maximumWidth, maximumHeight, sizes);
    }

    void imageDiscard(long handle) {
        transitions.incrementAndGet();
        skin.imageDiscard(handle);
    }

    // Media (#91): media_android.c's calls, from the core's media thread (#108) or the core thread,
    // one at a time. Plain Object so this class stays plain JDK.
    Object videoSurface(int surface) {
        transitions.incrementAndGet();
        return skin.videoSurface(surface);
    }

    boolean videoShown(int surface, int width, int height) {
        transitions.incrementAndGet();
        return skin.videoShown(surface, width, height);
    }

    void videoGone(int surface) {
        transitions.incrementAndGet();
        skin.videoGone(surface);
    }

    void videoPixels(int surface, ByteBuffer rgba, int width, int height) {
        transitions.incrementAndGet();
        skin.videoPixels(surface, rgba, width, height);
    }

    boolean measureAdvances(int face, int[] codePoints, float[] advances) {
        transitions.incrementAndGet();
        return skin.measureAdvances(face, codePoints, advances);
    }

    // Charsets the core leaves to the platform (Shift_JIS, GBK, Big5, ...): Java has them all.
    byte[] decodeText(String label, byte[] bytes) {
        transitions.incrementAndGet();
        try {
            return new String(bytes, Charset.forName(label)).getBytes(StandardCharsets.UTF_8);
        } catch (RuntimeException unknown) {
            return null;
        }
    }

    // ---- one HTTP exchange (a network thread) -------------------------------------------------------

    // Header lines as the server sent them: Java reads header bytes as ISO-8859-1 chars, so
    // writing them back as ISO-8859-1 gives the core the server's bytes (a UTF-8 Location stays
    // UTF-8).
    private static byte[] headerLines(HttpURLConnection connection) {
        StringBuilder lines = new StringBuilder();
        for (java.util.Map.Entry<String, java.util.List<String>> field : connection.getHeaderFields().entrySet()) {
            if (field.getKey() == null) {
                continue;  // the status line
            }
            for (String value : field.getValue()) {
                lines.append(field.getKey()).append(": ").append(value).append('\n');
            }
        }
        return lines.toString().getBytes(StandardCharsets.ISO_8859_1);
    }

    // The request's one answer: an end for a stream, a complete otherwise (error set: no
    // answer from the server). The exchange and a cancel may both get here; the first posts.
    // Nothing is posted while closing: the core frees every slot itself.
    private void finish(int id, Exchange state, int status, byte[] headers, byte[] body, int length, String error) {
        if (closing || !state.answered.compareAndSet(false, true)) {
            return;
        }
        byte[] errorBytes = utf8(error);
        transitions.incrementAndGet();
        boolean wasEmpty = state.stream ? postFetchEnd(handle, id, errorBytes) : postFetchComplete(handle, id, status, headers, body, length, errorBytes);
        if (wasEmpty) {
            wake();
        }
    }

    private void exchange(int id, Exchange state, String method, String url, byte[] headers, byte[] body, int maximumBytes, int timeoutMs) {
        HttpURLConnection connection = null;
        boolean reusable = false;
        try {
            if (state.cancelled) {
                return;  // cancelled before this thread got to it: fetchCancel answered
            }
            java.util.function.Function<String, byte[]> fixtures = fixtureNetwork;
            if (fixtures != null) {
                byte[] answer = fixtures.apply(url);
                // Whole, even for a stream request (platform.h allows it).
                if (!closing && state.answered.compareAndSet(false, true)) {
                    transitions.incrementAndGet();
                    boolean wasEmpty = answer != null ? postFetchComplete(handle, id, 200, new byte[0], answer, answer.length, null)
                            : postFetchComplete(handle, id, 404, new byte[0], new byte[0], 0, null);
                    if (wasEmpty) {
                        wake();
                    }
                }
                return;
            }
            connection = (HttpURLConnection) new URL(url).openConnection();
            state.connection = connection;
            if (state.cancelled) {
                return;  // fetchCancel answered, maybe before there was a connection to close
            }
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(timeoutMs);
            connection.setReadTimeout(timeoutMs);
            String lines = new String(headers, StandardCharsets.UTF_8);
            for (String line : lines.split("\n")) {
                int colon = line.indexOf(':');
                if (colon > 0) {
                    connection.setRequestProperty(line.substring(0, colon).trim(), line.substring(colon + 1).trim());
                }
            }
            if (!method.equals("GET")) {
                connection.setRequestMethod(method);
            }
            if (body != null) {
                connection.setDoOutput(true);
                connection.setFixedLengthStreamingMode(body.length);
                try (java.io.OutputStream output = connection.getOutputStream()) {
                    output.write(body);
                }
            }
            int status = connection.getResponseCode();
            byte[] answerHeaders = headerLines(connection);
            InputStream input = status >= 400 ? connection.getErrorStream() : connection.getInputStream();
            if (state.stream) {
                transitions.incrementAndGet();
                if (postFetchHead(handle, id, status, answerHeaders)) {
                    wake();
                }
                if (input != null) {
                    try (InputStream reading = input) {
                        byte[] chunk = new byte[8192];
                        int count;
                        while (!state.cancelled && (count = reading.read(chunk)) >= 0) {
                            if (count > 0) {
                                transitions.incrementAndGet();
                                if (postFetchBody(handle, id, chunk, count)) {
                                    wake();
                                }
                            }
                        }
                    }
                }
                finish(id, state, 0, null, null, 0, null);
                return;  // a stream is not reused
            }
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            if (input != null) {
                try (InputStream reading = input) {
                    byte[] chunk = new byte[16384];
                    while (output.size() < maximumBytes) {
                        int count = reading.read(chunk);
                        if (count < 0) {
                            break;
                        }
                        output.write(chunk, 0, count);
                    }
                }
            }
            int length = Math.min(output.size(), maximumBytes);
            // Read to the end and closed, the socket goes back to the platform's pool and the
            // next request to this host skips the TCP and TLS handshakes (several round trips
            // each on a phone). disconnect() would close it.
            reusable = output.size() < maximumBytes;
            Recorder listening = recorder;
            if (listening != null) {
                listening.answered(url, status, output.toByteArray(), length);
            }
            finish(id, state, status, answerHeaders, output.toByteArray(), length, null);
        } catch (IOException | RuntimeException failure) {
            finish(id, state, 0, null, null, 0, failure.getClass().getSimpleName() + ": " + failure.getMessage());
        } finally {
            running.remove(id, state);
            if (connection != null && !reusable) {
                connection.disconnect();
            }
        }
    }

    // ---- natives (src/c/jni_browser.c) ---------------------------------------------------------------

    private static native long create(Browser self, String filesDirectory, String cacheDirectory, long scriptCacheBytes, float[] fontMetrics,
            String userAgent, String honestUserAgent, String acceptLanguage, byte[] environmentJson, byte[] prelude, String[] moduleNames, byte[][] moduleSources,
            boolean restoreSession, float width, float height, float density, int toolFlags);

    private static native void destroy(long handle);

    private static native long run(long handle);

    private static native long wsNew(long handle, int id, byte[] hostHeader, byte[] target, byte[] protocols, byte[] headers, int maximumMessageBytes);

    private static native int wsStep(long socket, int kind, int code, byte[] bytes);

    private static native byte[] wsTake(long socket);

    private static native void wsFree(long socket);

    private static native boolean postFetchComplete(long handle, int id, int status, byte[] headers, byte[] body, int bodyLength, byte[] error);

    private static native boolean postFetchHead(long handle, int id, int status, byte[] headers);

    private static native boolean postFetchBody(long handle, int id, byte[] bytes, int length);

    private static native boolean postFetchEnd(long handle, int id, byte[] error);

    private static native boolean postFrame(long handle, double timeMs);

    private static native boolean postViewport(long handle, float width, float height, float scrollX, float scrollY, float density);

    private static native boolean postPanelArea(long handle, float width, float height, int flags);

    private static native boolean postPanelInput(long handle, int panel, int kind, float x, float y, int delta);

    private static native boolean postTap(long handle, float x, float y, byte[] nearbyHref);

    private static native boolean postNavigate(long handle, byte[] url);

    private static native boolean postConsoleLine(long handle, byte[] text);

    // 6 enter, 7 blur, 8 console open (argument 1/0), 10 pause. (0-5 and 9 were user actions:
    // postCommand since #85.)
    private static native boolean postSimple(long handle, int what, int argument);

    private static native boolean postCommand(long handle, byte[] name, byte[] argument);

    private static native byte[] palette(byte[] typed);

    private static native boolean postEdit(long handle, String text, int caret, int compositionStart, int compositionEnd);

    private static native boolean postChooseOption(long handle, int select, int index);

    private static native int activeTab(long handle);

    private static native boolean tabLoading(long handle, int tab);

    private static native int tabBusy(long handle, int tab);

    private static native byte[] evaluate(long handle, int tab, byte[] source, String name);

    private static native byte[] layout(long handle, int tab, float width);

    // 0 console, 1 URL, 2 title, 3 recent navigations.
    private static native byte[] text(long handle, int what, int tab);

    private static native long[] counters(long handle);

    // ---- #107: the phone's core-drawn chrome (UI thread; jni_browser.c, chrome_phone.h) ----------------

    // The chrome's display list for a window of width x height CSS px; keyboard[0] gets 1 when the
    // core moved the keyboard into the URL field or the console, -1 when out of one.
    static native byte[] chromeBuild(float width, float height, int[] keyboard);

    // The page's rect in the window, CSS px: x, y, width, height.
    static native float[] chromePage();

    // The panels' rects and lists (null: none): i32 count, per panel i32 id, 4 x f32 rect, i32
    // length, the list.
    static native byte[] chromePanels();

    static native int chromeAreaFlags();

    // Who a finger that went down at (x, y) CSS px belongs to: 0 the page, 1 the chrome, 2 a panel.
    static native int chromeOwner(float x, float y);

    static native byte[] chromeTouch(int kind, float x, float y, float dx, float dy);

    // 1 when an editor gave up the keyboard to the page.
    static native int chromePageTapped();

    // The skin's text field's UTF-8 text, selection and composing region (byte offsets).
    static native void chromeMirror(byte[] text, int selectionStart, int selectionEnd, int compositionStart, int compositionEnd);

    // The focused editor (i32 which: 1 URL field, 2 console input; i32 selection start, end in
    // bytes; then UTF-8 text) or null.
    static native byte[] chromeEditor();

    static native byte[] chromeEnter();

    static native byte[] chromeBack();

    static native byte[] chromeSkinCommand(byte[] name, byte[] argument);
}
