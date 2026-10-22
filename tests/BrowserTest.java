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

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        com.sun.net.httpserver.HttpServer server = com.sun.net.httpserver.HttpServer.create(new java.net.InetSocketAddress("127.0.0.1", 0), 16);
        server.setExecutor(java.util.concurrent.Executors.newFixedThreadPool(8));
        server.createContext("/", exchange -> {
            String path = exchange.getRequestURI().getPath();
            byte[] body;
            String type = "text/html";
            int status = 200;
            if (path.equals("/")) {
                body = ("<title>home</title><link rel=stylesheet href=/a.css><p id=p>x</p><script src=/s.js></script>"
                        + "<script>fetch('/data').then(function (r) { return r.text(); }).then(function (t) { window.got = t; console.log('got ' + t); })</script>")
                        .getBytes(StandardCharsets.UTF_8);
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
            browser.typed("merhaba dünya");
            Thread.sleep(50);
            check(browser.url(tab).startsWith("https://www.google.com/search?q=merhaba+d%C3%BCnya"), "typed_text_searches", browser.url(tab));
        } finally {
            browser.close();
            server.stop(0);
        }
        check(Files.exists(files.resolve("session.bin")), "session_written_on_close", files);
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
