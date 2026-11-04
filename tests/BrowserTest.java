package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

// The Java half of the platform (Browser.java + src/c/jni_browser.c) on the host JVM (#67):
// the core thread, HttpURLConnection exchanges with redirects and cookies left to the core,
// presents and chrome reaching the skin, evaluate/console for tools, the JNI transition count.
// The page logic itself is tested in C (tests/test_browser.c); this is the seam.
public final class BrowserTest {
    private static int passed;
    private static int failed;

    private static void check(boolean condition, String name, Object detail) {
        if (condition) {
            passed++;
            System.out.println("PASS " + name);
        } else {
            failed++;
            System.out.println("FAIL " + name + ": " + detail);
        }
    }

    static final class RecordingSkin implements Browser.Skin {
        volatile int presents;
        volatile DisplayList last;
        volatile Browser.Chrome chrome;
        volatile String console = "";
        volatile int frames;
        volatile Browser browser;

        public void present(int tab, DisplayList list, float layoutWidth, float pageWidth, int scrollY, int scrollX) {
            presents++;
            last = list;
        }

        public void chrome(Browser.Chrome value) {
            chrome = value;
        }

        public void console(int tab, String text) {
            console = text;
        }

        public void field(Browser.Field field) {
        }

        public void select(Browser.Select select) {
        }

        public void download(int tab, String name, String type, byte[] bytes) {
        }

        final StringBuffer commands = new StringBuffer();
        volatile String lastArgument = "";

        @Override
        public void command(String name, String argument) {
            lastArgument = argument;
            commands.append(name).append(' ').append(argument.length() > 40 ? "(" + argument.length() + " chars)" : argument).append('\n');
        }

        public void imageReady(int tab, int index, byte[] rgba, int width, int height, long handle) {
        }

        public void imagesDropped(int tab, int[] indices) {
        }

        public void requestFrame() {
            frames++;
            Browser target = browser;
            if (target != null) {
                // No display here: the frame comes at once.
                new Thread(() -> target.frame(System.nanoTime() / 1e6)).start();
            }
        }

        public long decodeImage(byte[] bytes, int maximumWidth, int maximumHeight, int[] sizes) {
            return 0;
        }

        public void imageDiscard(long handle) {
        }

        volatile int panels;

        @Override
        public void panels() {
            panels++;
        }
    }

    static boolean waitFor(java.util.function.BooleanSupplier condition, long timeoutMs) throws InterruptedException {
        long until = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < until) {
            if (condition.getAsBoolean()) {
                return true;
            }
            Thread.sleep(10);
        }
        return condition.getAsBoolean();
    }

    // #107: the phone's core-drawn chrome through the natives MainActivity calls (jni_browser.c's
    // chrome* over chrome_phone.c), the core answering on this platform as on the phone.
    static void corePanels(Browser browser, RecordingSkin skin) throws InterruptedException {
        check(skin.chrome != null && !skin.chrome.chromePanels, "phone_chrome_native_by_default", null);
        browser.command(Browser.Commands.CONFIG_SET, "global android.chrome core");
        check(waitFor(() -> skin.chrome != null && skin.chrome.chromePanels, 3000), "phone_chrome_config_reaches_skin", null);
        int before = skin.panels;
        browser.panelArea(412, 800, Browser.chromeAreaFlags());
        check(waitFor(() -> skin.panels > before, 3000), "phone_panels_reach_skin", skin.panels);
        int[] keyboard = new int[1];
        DisplayList list = DisplayList.parse(Browser.chromeBuild(412, 800, keyboard));
        float[] page = Browser.chromePage();
        check(list.count > 0 && page[1] == 0 && page[3] == 800 - 48, "phone_chrome_built_page_above_bar",
                list.count + " items, page " + java.util.Arrays.toString(page));
        check(Browser.chromeOwner(200, 100) == 0 && Browser.chromeOwner(200, 790) == 1, "phone_chrome_owner", null);
        Browser.ChromeAction action = Browser.ChromeAction.parse(Browser.chromeTouch(Browser.TOUCH_TAP, 20, 776, 0, 0));
        check(action.kind == Browser.ChromeAction.COMMAND && action.command.equals(Browser.Commands.BACK), "phone_chrome_back_button",
                action.kind + " " + action.command);
        action = Browser.ChromeAction.parse(Browser.chromeTouch(Browser.TOUCH_LONG_PRESS, 20, 776, 0, 0));
        check(action.kind == Browser.ChromeAction.COMMAND && action.command.equals(Browser.Commands.FORWARD), "phone_chrome_back_long_press",
                action.kind + " " + action.command);
        action = Browser.ChromeAction.parse(Browser.chromeTouch(Browser.TOUCH_SWIPE, 200, 776, 10, -80));
        byte[] editor = Browser.chromeEditor();
        String url = skin.chrome.url;
        String text = editor == null ? "" : new String(editor, 12, editor.length - 12, StandardCharsets.UTF_8);
        int which = editor == null ? -1 : java.nio.ByteBuffer.wrap(editor).getInt(0);
        int selectionEnd = editor == null ? -1 : java.nio.ByteBuffer.wrap(editor).getInt(8);
        check(action.kind == Browser.ChromeAction.EDIT && action.keyboard == 1 && which == 1 && text.equals(url)
                && selectionEnd == url.getBytes(StandardCharsets.UTF_8).length,
                "phone_chrome_swipe_up_edits_the_url", action.kind + " '" + text + "'");
        byte[] typed = "example.org".getBytes(StandardCharsets.UTF_8);
        Browser.chromeMirror(typed, typed.length, typed.length, 0, 0);
        action = Browser.ChromeAction.parse(Browser.chromeEnter());
        check(action.kind == Browser.ChromeAction.COMMAND && action.command.equals(Browser.Commands.NAVIGATE) && action.argument.equals("example.org")
                && action.keyboard == -1, "phone_chrome_enter_navigates", action.command + " " + action.argument);
        action = Browser.ChromeAction.parse(Browser.chromeTouch(Browser.TOUCH_TAP, 412 - 26 - 52, 776, 0, 0));
        check(action.kind == Browser.ChromeAction.AREA && (Browser.chromeAreaFlags() & Browser.PANEL_AREA_NO_TABS) == 0, "phone_chrome_tabs_button",
                action.kind);
        int beforeStrip = skin.panels;
        browser.panelArea(412, 800, Browser.chromeAreaFlags());
        waitFor(() -> skin.panels > beforeStrip, 3000);
        Browser.chromeBuild(412, 800, keyboard);
        page = Browser.chromePage();
        check(page[3] == 800 - 48 - 40, "phone_chrome_strip_takes_room", java.util.Arrays.toString(page));
        // Every native MainActivity calls crosses once here (a mismatched JNI signature fails on the
        // first call, so the phone never has to find one).
        action = Browser.ChromeAction.parse(Browser.chromeSkinCommand("console.toggle".getBytes(StandardCharsets.UTF_8), new byte[0]));
        check(action.kind == Browser.ChromeAction.AREA && (Browser.chromeAreaFlags() & Browser.PANEL_AREA_CONSOLE) != 0, "phone_chrome_console_toggle",
                action.kind);
        browser.command(Browser.Commands.URL_FOCUS, "");
        Browser.ChromeAction focused = Browser.ChromeAction.parse(Browser.chromeSkinCommand("url.focus".getBytes(StandardCharsets.UTF_8), new byte[0]));
        Browser.ChromeAction back = Browser.ChromeAction.parse(Browser.chromeBack());
        check(focused.kind == Browser.ChromeAction.EDIT && back.kind == Browser.ChromeAction.REDRAW && back.keyboard == -1 && Browser.chromePageTapped() == 0,
                "phone_chrome_back_key_leaves_the_field", focused.kind + " " + back.kind);
        browser.command("panel.add", "browser.tabs");
        check(waitFor(() -> Browser.chromePanels() != null, 3000), "phone_chrome_panel_lists", null);
        browser.panelInput(1, 2, 10, 40, 1);
        browser.command("panel.reset", "");
        check(waitFor(() -> Browser.chromePanels() == null, 3000), "phone_chrome_panel_reset", null);
        browser.command(Browser.Commands.CONFIG_SET, "global android.chrome native");
        check(waitFor(() -> skin.chrome != null && !skin.chrome.chromePanels, 3000), "phone_chrome_back_to_native", null);
        browser.panelArea(0, 0, 0);
    }

    static Browser.Config config(Path js) throws java.io.IOException {
        Browser.Config config = new Browser.Config();
        config.prelude = Files.readAllBytes(js.resolve("prelude.js"));
        config.moduleNames = Browser.PRELUDE_MODULES;
        config.moduleSources = new byte[Browser.PRELUDE_MODULES.length][];
        for (int index = 0; index < Browser.PRELUDE_MODULES.length; index++) {
            config.moduleSources[index] = Files.readAllBytes(js.resolve(Browser.PRELUDE_MODULES[index] + ".js"));
        }
        config.userAgent = "Mozilla/5.0 (Linux; Android 16; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36";
        config.acceptLanguage = "en-US,en;q=0.9";
        config.restoreSession = false;
        config.density = 2.625f;
        return config;
    }

    static boolean waitLoaded(Browser browser, long timeoutMs) throws InterruptedException {
        long until = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < until) {
            if (!browser.loading(browser.activeTab())) {
                return true;
            }
            Thread.sleep(10);
        }
        return false;
    }

    // ---- #81: cancelled requests end ------------------------------------------------------------
    //
    // The same rounds as tests/test_browser.c cancel_cases, over Browser.java's platform (the one
    // the phone runs): the core frees a fetch slot only when its platform ends the request, so a
    // cancel Browser.java never answers keeps the slot for the process lifetime.
    static final int CANCEL_COUNT = 12;
    static final String CANCEL_PAGE = "<title>cancels</title><script>window.stopped = 0;"
            + "function abortNow(count, path) { for (var i = 0; i < count; i++) { var controller = new AbortController();"
            + " fetch(path + '?' + i, {signal: controller.signal}).catch(function () {}); controller.abort(); } }"
            + "function closeNow(count, path) { for (var i = 0; i < count; i++) new EventSource(path + '?' + i).close(); }"
            + "function abortAfterHead(count, path) { for (var i = 0; i < count; i++) (function (controller) {"
            + " fetch(path + '?' + i, {signal: controller.signal}).then(function () { controller.abort(); window.stopped++; }, function () {});"
            + " })(new AbortController()); }"
            + "function closeAfterMessage(count, path) { for (var i = 0; i < count; i++) (function (source) {"
            + " source.onmessage = function () { source.close(); window.stopped++; }; })(new EventSource(path + '?' + i)); }"
            + "function keepOpen(count, path) { for (var i = 0; i < count; i++) {"
            + " fetch(path + '?' + i).then(function () { window.stopped++; }, function () {});"
            + " var request = new XMLHttpRequest(); request.open('GET', '/slow?x' + i); request.send(); } }"
            + "</script>";
    static final java.util.concurrent.ConcurrentHashMap<String, java.util.concurrent.atomic.AtomicInteger> hits = new java.util.concurrent.ConcurrentHashMap<>();

    static int hits(String path) {
        java.util.concurrent.atomic.AtomicInteger count = hits.get(path);
        return count == null ? 0 : count.get();
    }

    // Navigates and waits until the tab shows that URL and is done loading (open streams do not count).
    static void settle(Browser browser, String url) throws InterruptedException {
        browser.navigate(url);
        long until = System.currentTimeMillis() + 5000;
        while (System.currentTimeMillis() < until) {
            int tab = browser.activeTab();
            if (browser.url(tab).equals(url) && !browser.loading(tab)) {
                return;
            }
            Thread.sleep(10);
        }
    }

    static void waitStopped(Browser browser, int expected) throws InterruptedException {
        long until = System.currentTimeMillis() + 5000;
        while (System.currentTimeMillis() < until) {
            String stopped = browser.evaluate(browser.activeTab(), "window.stopped", "<test>").text;
            if (stopped.matches("\\d+") && Integer.parseInt(stopped) >= expected) {
                return;
            }
            Thread.sleep(20);
        }
    }

    // Returns counters() once nothing is in use or 3 s passed: [6] slots made, [7] slots in use.
    static long[] cancelRound(Browser browser, String base) throws InterruptedException {
        settle(browser, base + "/cancel-page");
        int tab = browser.activeTab();
        // In the turn that started them: start and cancel reach the platform in one poll.
        browser.evaluate(tab, "abortNow(" + CANCEL_COUNT + ", '/drip-now'); closeNow(" + CANCEL_COUNT + ", '/drip-close-now')", "<test>");
        // Once the answer began: the server still sending (drip), or silent after one event (hold).
        browser.evaluate(tab, "abortAfterHead(" + CANCEL_COUNT + ", '/drip-head'); abortAfterHead(" + CANCEL_COUNT + ", '/hold-head'); closeAfterMessage("
                + CANCEL_COUNT + ", '/hold-close')", "<test>");
        waitStopped(browser, 3 * CANCEL_COUNT);
        // Whole answers. A navigation leaves its sheets in flight.
        browser.navigate(base + "/cancel-sheets");
        Thread.sleep(200);
        settle(browser, base + "/landing?1");
        // Images of a page that is left: the next page's first paint drops them.
        settle(browser, base + "/cancel-images");
        Thread.sleep(200);
        settle(browser, base + "/landing?2");
        // A navigation replaced before its document came.
        browser.navigate(base + "/slow-doc");
        settle(browser, base + "/landing?3");
        // A tab closed with streams and XHRs open.
        browser.openTab();
        Thread.sleep(50);
        settle(browser, base + "/cancel-page");
        browser.evaluate(browser.activeTab(), "keepOpen(" + CANCEL_COUNT + ", '/hold-tab')", "<test>");
        waitStopped(browser, CANCEL_COUNT);
        browser.closeTab(browser.activeTab());
        // Well under the 10 s a held stream lasts and the 300 s stream timeout: the platform must
        // end them, not the server.
        long until = System.currentTimeMillis() + 3000;
        long[] counters = browser.counters();
        while (counters[7] != 0 && System.currentTimeMillis() < until) {
            Thread.sleep(20);
            counters = browser.counters();
        }
        return counters;
    }

    static void stream(com.sun.net.httpserver.HttpExchange exchange, boolean drip) throws java.io.IOException {
        exchange.getResponseHeaders().add("Content-Type", "text/event-stream");
        exchange.sendResponseHeaders(200, 0);
        java.io.OutputStream output = exchange.getResponseBody();
        try {
            output.write("data: x\n\n".getBytes(StandardCharsets.UTF_8));
            output.flush();
            for (int tick = 0; tick < (drip ? 60 : 200); tick++) {
                Thread.sleep(50);
                if (drip) {
                    output.write("data: x\n\n".getBytes(StandardCharsets.UTF_8));
                    output.flush();
                }
            }
        } catch (java.io.IOException | InterruptedException gone) {
            // the client went away: what a cancel looks like from here
        }
        exchange.close();
    }

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        com.sun.net.httpserver.HttpServer server = com.sun.net.httpserver.HttpServer.create(new java.net.InetSocketAddress("127.0.0.1", 0), 16);
        // Cached: #81's held streams each keep a thread for up to 10 s.
        server.setExecutor(java.util.concurrent.Executors.newCachedThreadPool());
        server.createContext("/", exchange -> {
            String path = exchange.getRequestURI().getPath();
            hits.computeIfAbsent(path, key -> new java.util.concurrent.atomic.AtomicInteger()).incrementAndGet();
            byte[] body;
            String type = "text/html";
            int status = 200;
            if (path.startsWith("/drip") || path.startsWith("/hold")) {
                stream(exchange, path.startsWith("/drip"));
                return;
            }
            if (path.equals("/slow") || path.equals("/slow-doc")) {
                try {
                    Thread.sleep(600);
                } catch (InterruptedException ignored) {
                    Thread.currentThread().interrupt();
                }
            }
            if (path.equals("/slow")) {
                body = "slow".getBytes(StandardCharsets.UTF_8);
                type = "text/plain";
            } else if (path.equals("/slow-doc")) {
                body = "<title>slow</title>".getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/landing")) {
                body = "<title>landed</title>".getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/cancel-page")) {
                body = CANCEL_PAGE.getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/cancel-sheets")) {
                body = ("<title>sheets</title><link rel=stylesheet href='/slow?s1'><link rel=stylesheet href='/slow?s2'>"
                        + "<link rel=stylesheet href='/slow?s3'><link rel=stylesheet href='/slow?s4'><p>text</p>").getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/cancel-images")) {
                body = ("<title>images</title><img src='/slow?i1' width=20 height=20><img src='/slow?i2' width=20 height=20>"
                        + "<img src='/slow?i3' width=20 height=20><img src='/slow?i4' width=20 height=20>").getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/")) {
                body = ("<title>home</title><link rel=stylesheet href=/a.css><p id=p>x</p><script src=/s.js></script>"
                        + "<script>fetch('/data').then(function (r) { return r.text(); }).then(function (t) { window.got = t; console.log('got ' + t); })</script>")
                        .getBytes(StandardCharsets.UTF_8);
            } else if (path.equals("/worker.js")) {
                // #83: a dedicated worker whose fetch goes out through this platform (the phone's).
                body = ("onmessage = function (e) { fetch('/data').then(function (r) { return r.text(); })"
                        + ".then(function (t) { postMessage(e.data + ' ' + t); }); };").getBytes(StandardCharsets.UTF_8);
                type = "text/javascript";
            } else if (path.equals("/a.css")) {
                body = "#p{color:rgb(9,9,9)}".getBytes(StandardCharsets.UTF_8);
                type = "text/css";
            } else if (path.equals("/s.js")) {
                body = "window.ran = 'yes';".getBytes(StandardCharsets.UTF_8);
                type = "text/javascript";
            } else if (path.equals("/data")) {
                body = ("cookie=" + exchange.getRequestHeaders().getFirst("Cookie")).getBytes(StandardCharsets.UTF_8);
                type = "text/plain";
            } else if (path.equals("/login")) {
                exchange.getResponseHeaders().add("Set-Cookie", "session=abc; Path=/");
                exchange.getResponseHeaders().add("Location", "/");
                exchange.sendResponseHeaders(302, -1);
                exchange.close();
                return;
            } else {
                body = new byte[0];
                status = 404;
            }
            exchange.getResponseHeaders().add("Content-Type", type);
            exchange.sendResponseHeaders(status, body.length);
            exchange.getResponseBody().write(body);
            exchange.close();
        });
        server.start();
        Path files = Files.createTempDirectory("browser-test");
        // The core writes its session and cache here. A shutdown hook, not the end of main, removes
        // it, so a thrown check or timeout's SIGTERM does not leave one more directory in /tmp
        // (which is RAM on this VM; 47 of them were found there 2026-11-04).
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            try (java.util.stream.Stream<Path> walk = Files.walk(files)) {
                walk.sorted(java.util.Comparator.reverseOrder()).forEach(path -> path.toFile().delete());
            } catch (java.io.IOException ignored) {
            }
        }));
        RecordingSkin skin = new RecordingSkin();
        Browser.Config config = config(js);
        config.filesDirectory = files.toString();
        Browser browser = new Browser(skin, config);
        skin.browser = browser;
        try {
            String base = "http://127.0.0.1:" + server.getAddress().getPort();
            long transitionsBefore = browser.transitions.get();
            browser.navigate(base + "/login");
            boolean loaded = waitLoaded(browser, 10000);
            Thread.sleep(300);
            int tab = browser.activeTab();
            check(loaded && browser.title(tab).equals("home"), "loads_through_java_platform", browser.title(tab));
            check(browser.url(tab).equals(base + "/"), "redirect_followed_by_core", browser.url(tab));
            check(skin.presents >= 1 && skin.last != null && skin.last.count > 0, "present_reaches_skin", skin.presents);
            check(skin.chrome != null && skin.chrome.title.equals("home") && skin.chrome.tabIds.length == 1, "chrome_reaches_skin",
                    skin.chrome == null ? null : skin.chrome.title);
            Browser.Result ran = browser.evaluate(tab, "window.ran + ' ' + getComputedStyle(document.getElementById('p')).color", "<test>");
            check(ran.text.equals("yes rgb(9, 9, 9)"), "script_and_sheet_ran", ran.text);
            Browser.Result got = browser.evaluate(tab, "window.got", "<test>");
            check(got.text.equals("cookie=session=abc"), "cookie_from_302_sent_by_fetch", got.text);
            check(browser.console(tab).contains("got cookie=session=abc"), "console_text", browser.console(tab));
            long transitions = browser.transitions.get() - transitionsBefore;
            System.out.println("  (JNI transitions for this load incl. the test's own queries: " + transitions + ")");
            browser.consoleOpen(true);
            Thread.sleep(100);
            check(skin.console.contains("got cookie"), "console_panel_receives_text", skin.console);
            // A worker's thread posts to the core from outside the JVM: the wake reaches the skin
            // (an attached daemon thread), and its fetch is this platform's (#83).
            browser.evaluate(tab, "window.workerSays = null; var w = new Worker('/worker.js');"
                    + " w.onmessage = function (e) { window.workerSays = e.data; }; w.postMessage('java'); 'ok'", "<test>");
            String workerSays = "";
            for (int waited = 0; waited < 5000 && !workerSays.equals("java cookie=session=abc"); waited += 50) {
                Thread.sleep(50);
                workerSays = browser.evaluate(tab, "String(window.workerSays)", "<test>").text;
            }
            check(workerSays.equals("java cookie=session=abc"), "worker_through_java_platform", workerSays);
            long[] first = cancelRound(browser, base);
            check(first[7] == 0, "cancelled_requests_release_their_slots", first[7] + " of " + first[6] + " slots in use");
            long[] second = cancelRound(browser, base);
            // A leak makes a slot per cancelled request (more than 80 a round); the in-flight peak
            // of the two rounds differs by timing only.
            check(second[7] == 0 && second[6] < first[6] + CANCEL_COUNT, "second_round_reuses_slots",
                    second[7] + " of " + second[6] + " slots in use, " + first[6] + " made after round one");
            System.out.println("  (slots made: " + first[6] + " after round one, " + second[6] + " after round two; the server saw "
                    + hits("/drip-now") + " of " + 2 * CANCEL_COUNT
                    + " fetches and " + hits("/drip-close-now") + " of " + 2 * CANCEL_COUNT + " EventSources cancelled in their own turn)");
            browser.command(Browser.Commands.NAVIGATE, "merhaba dünya");
            Thread.sleep(50);
            check(browser.url(tab).startsWith("https://www.google.com/search?q=merhaba+d%C3%BCnya"), "typed_text_searches", browser.url(tab));
            // #85: rows the skin carries out come back through the Java platform; the palette is
            // the core's ranking over JNI.
            skin.commands.setLength(0);
            browser.command(Browser.Commands.FIND, "");
            browser.command(Browser.Commands.LOG_EXPORT, "");
            for (int waited = 0; waited < 2000 && !skin.commands.toString().contains("log.export"); waited += 20) {
                Thread.sleep(20);
            }
            String commands = skin.commands.toString();
            check(commands.startsWith("palette.open > find \nlog.export (") && skin.lastArgument.contains("last navigations"),
                    "skin_commands_through_java_platform", commands.replace('\n', '|'));
            Browser.Palette palette = Browser.palette("> rel");
            check(palette.mode == Browser.Palette.COMMANDS && palette.names.length > 0 && palette.names[0].equals(Browser.Commands.RELOAD)
                    && palette.argumentKinds[0] == 0, "palette_through_jni", palette.names.length > 0 ? palette.names[0] : "(none)");
            palette = Browser.palette("> nav example.com");
            check(palette.names.length > 0 && palette.names[0].equals(Browser.Commands.NAVIGATE) && palette.argument.equals("example.com"),
                    "palette_argument_through_jni", palette.argument);
            palette = Browser.palette("about:mem");
            check(palette.mode == Browser.Palette.PAGES && palette.labels.length > 0 && palette.labels[0].equals("about:memory"), "palette_pages_through_jni",
                    palette.labels.length > 0 ? palette.labels[0] : "(none)");
            corePanels(browser, skin);
        } finally {
            browser.close();
            server.stop(0);
        }
        check(Files.exists(files.resolve("session.bin")), "session_written_on_close", files);
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
