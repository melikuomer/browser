package dev.meliksah.browser;

import java.awt.image.BufferedImage;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Paths;

// Runs web-platform-tests in one JVM through the app's own path: the browser core in C (#67:
// loads, sheets, scripts and modules, frames, fetch/XHR, timers, images) behind Browser.java,
// the Android skin's platform half (HttpURLConnection to tests/wpt/server.py), at WPT's
// 800 x 600, one test per stdin line, one JSON result per stdout line. tests/wpt/run.py drives
// it, restarts it after a crash and writes the reports. Each test gets a fresh tab (history
// length 1, as before).
//   testharness <url> <timeout ms>
//       -> {"test":url,"kind":"testharness","harness":status|null,"message":..,"subtests":[{name,status,message}]}
//          status numbers are testharness.js's: test 0 PASS 1 FAIL 2 TIMEOUT 3 NOTRUN 4 PRECONDITION_FAILED;
//          harness 0 OK 1 ERROR 2 TIMEOUT 3 PRECONDITION_FAILED. harness null: the harness never
//          finished, even after its timeout() (it never loaded, or a script died before setup).
//   reftest <url> <match|mismatch> <reference url> <max difference low-high> <total pixels low-high>
//       -> {"test":url,"kind":"reftest","result":"PASS"|"FAIL","differing":n,"max_difference":d}
// Images load (every laid-out one, whatever the viewport: Config.loadAllImages) and reftests
// draw their pixels. (The m18 runner drove the Java shell classes: snapshots/c67/WptRunner-m18.java.)
public final class WptRunner {
    static Browser browser;
    static final HostSkin skin = new HostSkin();
    // WPT_CONSOLE=1: the page's console on stderr, for finding why a test does not finish.
    static final boolean DEBUG = System.getenv("WPT_CONSOLE") != null;

    public static void main(String[] arguments) throws Exception {
        String js = arguments[0];
        Screenshot.loadFonts(arguments[1]);
        Browser.Config config = HostSkin.config(Paths.get(js), 800, 600, 1, Screenshot.measureFonts(), "[\"en-US\",\"en\"]");
        config.loadAllImages = true;
        config.fakeMedia = true;
        config.autoplayAllowed = true;
        browser = new Browser(skin, config);
        skin.browser = browser;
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
        browser.close();
        System.exit(0);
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

    // A test page in a fresh tab, loaded by the core; the tool then waits on done().
    static int open(String url) throws Exception {
        int tab = HostSkin.freshTab(browser);
        browser.navigate(url);
        HostSkin.waitLoaded(browser, 30000);
        return browser.activeTab();
    }

    static void debugConsole(int tab) {
        if (DEBUG) {
            System.err.print(browser.console(tab));
        }
    }

    static final String FINISHED = "typeof window.__wptResults === 'string'";

    static String testharness(String url, long timeoutMs) throws Exception {
        long deadline = System.nanoTime() + timeoutMs * 1_000_000L;
        int tab = open(url);
        long left = Math.max(0, (deadline - System.nanoTime()) / 1_000_000L);
        boolean finished = HostSkin.waitUntil(browser, FINISHED, left, 4);
        if (!finished) {
            // Out of time: testharness's global timeout() closes the run (explicit_timeout is
            // set, so it acts at once): every unfinished test becomes TIMEOUT or NOTRUN, and the
            // completion callback reports what passed so far.
            browser.evaluate(tab, "try { if (typeof timeout === 'function') timeout(); } catch (e) {}", "<wpt>");
            HostSkin.waitUntil(browser, FINISHED, 500, 4);
        }
        debugConsole(tab);
        if (DEBUG) {
            System.err.println("[wpt] " + browser.evaluate(tab, "[typeof add_completion_callback, typeof tests, typeof setup, document.readyState,"
                    + " (window.tests && tests.phase), (window.tests && tests.tests && tests.tests.length), typeof window.__wptResults].join()", "<wpt>").text);
        }
        Browser.Result results = browser.evaluate(tab, "window.__wptResults || ''", "<wpt>");
        if (results.isException || results.text.isEmpty()) {
            return "{\"test\":" + quote(url) + ",\"kind\":\"testharness\",\"harness\":null,\"message\":\"no results (harness did not finish)\",\"subtests\":[]}";
        }
        return "{\"test\":" + quote(url) + ",\"kind\":\"testharness\",\"results\":" + results.text + "}";
    }

    static BufferedImage snapshot(String url) throws Exception {
        int tab = open(url);
        // reftest-wait: the test removes the class from the root when it is ready. test-wait too
        // (#110: css/compositing/root-element-opacity-change.html changes opacity after two
        // frames and marks the wait with it); whether wptrunner honours it for reftests was not
        // checked, and waiting for a class that is never there costs one check.
        HostSkin.waitUntil(browser,
                "!document.documentElement.classList.contains('reftest-wait') && !document.documentElement.classList.contains('test-wait')", 2000, 4);
        // The m18 runner loaded every image synchronously before drawing: wait for them here.
        HostSkin.waitQuiet(browser, Browser.BUSY_IMAGES | Browser.BUSY_FRAMES | Browser.BUSY_LAYOUT, 3000);
        debugConsole(tab);
        DisplayList list = DisplayList.parse(browser.layout(tab, 800));
        java.util.Map<Integer, BufferedImage> installed = skin.images.getOrDefault(tab, new java.util.HashMap<>());
        Screenshot.images = installed::get;
        return Screenshot.render(list, 800, 600, 1, 800, 600);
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
