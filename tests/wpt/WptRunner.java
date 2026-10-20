package dev.meliksah.browser;

import java.awt.image.BufferedImage;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;

// Runs web-platform-tests in one JVM through the app's own path (Page.load, Dom.parsePage,
// linked sheets, scripts and modules, frames, fetch/XHR, timers, rAF, layout at WPT's
// 800 x 600), one test per stdin line, one JSON result per stdout line. tests/wpt/run.py
// drives it, restarts it after a crash and writes the reports.
//   testharness <url> <timeout ms>
//       -> {"test":url,"kind":"testharness","harness":status|null,"message":..,"subtests":[{name,status,message}]}
//          status numbers are testharness.js's: test 0 PASS 1 FAIL 2 TIMEOUT 3 NOTRUN 4 PRECONDITION_FAILED;
//          harness 0 OK 1 ERROR 2 TIMEOUT 3 PRECONDITION_FAILED. harness null: the harness never
//          finished, even after its timeout() (it never loaded, or a script died before setup).
//   reftest <url> <match|mismatch> <reference url> <max difference low-high> <total pixels low-high>
//       -> {"test":url,"kind":"reftest","result":"PASS"|"FAIL","differing":n,"max_difference":d}
// Images load (load/error events, natural sizes) and reftests draw their pixels.
public final class WptRunner {
    static long process;
    // WPT_CONSOLE=1: the page's console on stderr, for finding why a test does not finish.
    static final boolean DEBUG = System.getenv("WPT_CONSOLE") != null;

    public static void main(String[] arguments) throws Exception {
        String js = arguments[0];
        Screenshot.loadFonts(arguments[1]);
        Dom.setFontMetrics(Screenshot.measureFonts());
        process = JsEngine.processCreate();
        JsEngine.processSetPrelude(process, Files.readAllBytes(Paths.get(js, "prelude.js")));
        JsEngine.processSetModuleLoader(process);
        for (String module : JsEngine.PRELUDE_MODULES) {
            JsEngine.processAddModule(process, module, Files.readAllBytes(Paths.get(js, module + ".js")));
        }
        JsEngine.setEnvironment(process, "{\"userAgent\":\"" + Page.userAgent + "\",\"languages\":[\"en-US\",\"en\"],"
                + "\"platform\":\"Linux x86_64\",\"vendor\":\"\",\"hardwareConcurrency\":2,\"deviceMemory\":4,\"maxTouchPoints\":0,"
                + "\"screenWidth\":800,\"screenHeight\":600,\"devicePixelRatio\":1}");
        JsEngine.setLayoutViewport(600, 1);
        BufferedReader input = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
        String line;
        while ((line = input.readLine()) != null) {
            String[] parts = line.split(" ");
            String result;
            try {
                if (parts[0].equals("testharness")) {
                    result = testharness(parts[1], Long.parseLong(parts[2]));
                } else {
                    result = reftest(parts[1], parts[2].equals("match"), parts[3], parts[4], parts[5]);
                }
            } catch (Throwable error) {
                result = "{\"test\":" + quote(parts.length > 1 ? parts[1] : line) + ",\"kind\":" + quote(parts[0]) + ",\"error\":"
                        + quote(error.getClass().getSimpleName() + ": " + error.getMessage()) + "}";
            }
            System.out.println(result);
            System.out.flush();
        }
        JsEngine.processDestroy(process);
    }

    static String quote(String text) {
        if (text == null) {
            return "null";
        }
        StringBuilder out = new StringBuilder("\"");
        for (int index = 0; index < text.length(); index++) {
            char character = text.charAt(index);
            if (character == '"' || character == '\\') {
                out.append('\\').append(character);
            } else if (character < 0x20) {
                out.append(String.format("\\u%04x", (int) character));
            } else {
                out.append(character);
            }
        }
        return out.append('"').toString();
    }

    // A page loaded as the app loads it, run until done() says so or the deadline passes.
    // done: evaluated every few steps; returns true when the page has finished.
    interface Done {
        boolean check(long tab);
    }

    // The loaded page's base URL, for resolving image sources (one test at a time).
    static String base;

    // Pixels of the images installed for the page being run, by image index (reftests draw
    // them: an image test against a reference of coloured boxes needs the real pixels).
    static final java.util.Map<Integer, BufferedImage> installed = new java.util.HashMap<>();

    static long open(String url) throws Exception {
        Page page = Page.load(url);
        installed.clear();
        if (page.error != null) {
            throw new java.io.IOException("load failed: " + page.error);
        }
        Dom.parsePage(page);
        base = page.baseUrl();  // after parsing: <base href> counts
        Dom.applyStylesheets(page);
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), Page::fetchScript);
        long tab = JsEngine.tabCreate(process);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        JsEngine.tabSetViewport(tab, 800, 600, 0, 0);
        JsEngine.tabSetHistoryLength(tab, 1);
        JsEngine.tabLayout(tab, 800);
        PageScripts.run(tab, page.scripts);
        return tab;
    }

    static void pump(long tab, long deadline, Done done) throws Exception {
        long started = System.nanoTime();
        for (int step = 0; System.nanoTime() < deadline; step++) {
            if (JsEngine.tabTakeDirty(tab)) {
                JsEngine.tabLayout(tab, 800);
            }
            JsEngine.tabRunFrame(tab, 800, (System.nanoTime() - started) / 1e6);
            JsEngine.tabRunTimers(tab);
            byte[] net = JsEngine.tabTakeNet(tab);
            if (net != null) {
                int serial = JsEngine.tabPageSerial(tab);
                for (JsEngine.NetRequest request : JsEngine.unpackNet(net)) {
                    if (request.cancel) {
                        continue;  // streams are read whole here: nothing to stop
                    }
                    try {
                        Page answer = Page.fetchForScript(request.method, request.url, request.headers, request.body, request.url, request.credentials);
                        JsEngine.tabNetDone(tab, serial, request.id, answer.status, answer.finalUrl.getBytes(StandardCharsets.UTF_8),
                                answer.responseHeaders.getBytes(StandardCharsets.UTF_8), answer.scriptBody, null);
                    } catch (java.io.IOException | RuntimeException error) {
                        JsEngine.tabNetDone(tab, serial, request.id, 0, null, null, null,
                                (error.getClass().getSimpleName() + ": " + error.getMessage()).getBytes(StandardCharsets.UTF_8));
                    }
                }
            }
            pumpImages(tab);
            JsEngine.Requests requests = JsEngine.takeRequests(tab);
            for (int load = 0; requests != null && load < requests.frameLoads.length; load++) {
                Page frame = Dom.loadFrame(requests.frameLoadUrls[load]);
                if (frame.documentHandle != 0 && JsEngine.tabFrameNavigate(tab, requests.frameLoads[load], frame.documentHandle, frame.finalUrl) == 0) {
                    PageScripts.runInFrame(tab, requests.frameLoads[load], frame.scripts);
                }
            }
            String console = JsEngine.takeConsole(tab);
            if (DEBUG && !console.isEmpty()) {
                System.err.print(console);
            }
            if (step % 4 == 0 && done.check(tab)) {
                return;
            }
            Thread.sleep(1);
        }
    }

    // The shell's image loop (MainActivity.pumpImages), synchronous: fetch, decode, install,
    // which fires the img's load or error event. The viewport is the whole page, so every
    // laid-out image loads, not only the first screens as on the phone. Formats the C
    // decoder hands back (-1) go through ImageIO, as the app's platform decoder.
    static void pumpImages(long tab) {
        String[] requests = JsEngine.imageRequests(tab, 800, 0, 1_000_000, 1);
        if (requests == null) {
            return;
        }
        int serial = Integer.parseInt(requests[0]);
        for (int index = 1; index < requests.length; index++) {
            String[] fields = requests[index].split(" ", 4);
            int image = Integer.parseInt(fields[0]);
            String raw = fields.length > 3 ? fields[3].trim() : "";
            byte[] bytes = Page.dataUrlBytes(raw);
            if (bytes == null) {
                String resolved = Page.resolveLink(base, raw);
                try {
                    bytes = resolved == null ? null : Page.fetchImage(resolved, base);
                } catch (java.io.IOException | RuntimeException failure) {
                    bytes = null;
                }
            }
            long decoded = bytes != null ? JsEngine.imageDecode(bytes, Integer.parseInt(fields[1]), Integer.parseInt(fields[2])) : 0;
            if (decoded == -1) {
                BufferedImage platform = null;
                try {
                    platform = javax.imageio.ImageIO.read(new java.io.ByteArrayInputStream(bytes));
                } catch (java.io.IOException | RuntimeException failure) {
                    platform = null;
                }
                if (platform != null) {
                    if (JsEngine.imageInstallPlatform(tab, serial, image, platform.getWidth(), platform.getHeight(), platform.getWidth(), platform.getHeight())) {
                        installed.put(image, platform);
                    }
                } else {
                    JsEngine.imageBroken(tab, serial, image);
                }
            } else if (decoded != 0) {
                if (JsEngine.imageInstall(tab, serial, image, decoded)) {
                    int[] size = new int[3];
                    byte[] rgba = JsEngine.imagePixels(tab, image, size);
                    if (rgba != null) {
                        BufferedImage pixels = new BufferedImage(size[0], size[1], BufferedImage.TYPE_INT_ARGB);
                        for (int y = 0; y < size[1]; y++) {
                            for (int x = 0; x < size[0]; x++) {
                                int at = (y * size[0] + x) * 4;
                                pixels.setRGB(x, y, ((rgba[at + 3] & 255) << 24) | ((rgba[at] & 255) << 16) | ((rgba[at + 1] & 255) << 8) | (rgba[at + 2] & 255));
                            }
                        }
                        installed.put(image, pixels);
                    }
                }
            } else {
                JsEngine.imageBroken(tab, serial, image);
            }
        }
        JsEngine.imageEvicted(tab);
    }

    static String testharness(String url, long timeoutMs) throws Exception {
        long tab = open(url);
        try {
            Done finished = page -> {
                JsEngine.Result result = JsEngine.evaluate(page, "typeof window.__wptResults === 'string'", "<wpt>");
                return result.text.equals("true");
            };
            pump(tab, System.nanoTime() + timeoutMs * 1_000_000L, finished);
            if (!finished.check(tab)) {
                // Out of time: testharness's global timeout() closes the run (explicit_timeout
                // is set, so it acts at once): every unfinished test becomes TIMEOUT or NOTRUN,
                // and the completion callback reports what passed so far.
                JsEngine.evaluate(tab, "try { if (typeof timeout === 'function') timeout(); } catch (e) {}", "<wpt>");
                pump(tab, System.nanoTime() + 500_000_000L, finished);
            }
            if (DEBUG) {
                System.err.println("[wpt] " + JsEngine.evaluate(tab, "[typeof add_completion_callback, typeof tests, typeof setup, document.readyState,"
                        + " (window.tests && tests.phase), (window.tests && tests.tests && tests.tests.length), typeof window.__wptResults].join()", "<wpt>").text);
            }
            JsEngine.Result results = JsEngine.evaluate(tab, "window.__wptResults || ''", "<wpt>");
            if (results.isException || results.text.isEmpty()) {
                return "{\"test\":" + quote(url) + ",\"kind\":\"testharness\",\"harness\":null,\"message\":\"no results (harness did not finish)\",\"subtests\":[]}";
            }
            return "{\"test\":" + quote(url) + ",\"kind\":\"testharness\",\"results\":" + results.text + "}";
        } finally {
            JsEngine.tabDestroy(tab);
        }
    }

    static BufferedImage snapshot(String url) throws Exception {
        long tab = open(url);
        try {
            // reftest-wait: the test removes the class from the root when it is ready.
            Done ready = page -> JsEngine.evaluate(page, "!document.documentElement.classList.contains('reftest-wait')", "<wpt>").text.equals("true");
            pump(tab, System.nanoTime() + 2_000_000_000L, ready);
            DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 800));
            Screenshot.images = installed::get;
            return Screenshot.render(list, 800, 600, 1, 800, 600);
        } finally {
            JsEngine.tabDestroy(tab);
        }
    }

    static int[] range(String text) {
        String[] bounds = text.split("-");
        return new int[] {Integer.parseInt(bounds[0]), Integer.parseInt(bounds[bounds.length - 1])};
    }

    static String reftest(String url, boolean match, String reference, String maxDifference, String totalPixels) throws Exception {
        BufferedImage test = snapshot(url);
        BufferedImage expected = snapshot(reference);
        String dump = System.getenv("WPT_DUMP");
        if (dump != null) {
            // WPT_DUMP=<prefix>: both renderings as <prefix>-test.png / -ref.png, for looking.
            // A prefix ending in '/' is a directory: one pair per test, named after its path.
            String prefix = dump.endsWith("/") ? dump + url.replaceAll("^https?://[^/]+/", "").replaceAll("[/?#]", "_") : dump;
            javax.imageio.ImageIO.write(test, "png", new java.io.File(prefix + "-test.png"));
            javax.imageio.ImageIO.write(expected, "png", new java.io.File(prefix + "-ref.png"));
        }
        int differing = 0;
        int largest = 0;
        for (int y = 0; y < 600; y++) {
            for (int x = 0; x < 800; x++) {
                int a = test.getRGB(x, y);
                int b = expected.getRGB(x, y);
                if (a == b) {
                    continue;
                }
                int difference = Math.max(Math.abs(((a >> 16) & 255) - ((b >> 16) & 255)),
                        Math.max(Math.abs(((a >> 8) & 255) - ((b >> 8) & 255)), Math.abs((a & 255) - (b & 255))));
                if (difference > 0) {
                    differing++;
                    largest = Math.max(largest, difference);
                }
            }
        }
        int[] allowedDifference = range(maxDifference);
        int[] allowedPixels = range(totalPixels);
        // WPT's fuzzy rule: equal within both ranges counts as a match (no fuzzy = exact).
        boolean same = differing == 0 || (largest >= allowedDifference[0] && largest <= allowedDifference[1] && differing >= allowedPixels[0]
                && differing <= allowedPixels[1]);
        boolean pass = match == same;
        return "{\"test\":" + quote(url) + ",\"kind\":\"reftest\",\"result\":\"" + (pass ? "PASS" : "FAIL") + "\",\"differing\":" + differing
                + ",\"max_difference\":" + largest + "}";
    }
}
