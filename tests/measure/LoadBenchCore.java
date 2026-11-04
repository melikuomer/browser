package dev.meliksah.browser;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

// #67 "after": the same page loads as LoadBench (the m18 Java shell's path), through the browser
// core in C behind Browser.java -- the Android skin's own platform half, its core thread and
// JNI -- on the host JVM. Same fixture network (tests/fixtures/loads/<site>.map, answered at
// once, images 404), same -O2 library flags, same 412 x 780 viewport. Each load gets a fresh tab
// (the old one closed before the clock starts), as LoadBench made a tab per load.
//
// First paint: navigate() posted -> the first present() of that load. Complete: -> the chrome
// whose progress reaches 1 (scripts ran, load events, the layout after them). JNI transitions:
// Browser.transitions, every native call and every callback, from the navigate post to first
// paint, to complete, and "settled" 300 ms after complete (image answers that came after).
//   bench: ... LoadBenchCore <src/js> <fixtures dir> <maps dir> <runs> name ...
public final class LoadBenchCore {
    static final class Skin extends HostSkin {
        volatile CountDownLatch done;
        volatile long started;
        volatile long firstPaint;
        volatile long complete;
        volatile long transitionsAtFirstPaint;
        volatile long transitionsAtComplete;
        volatile int items;

        @Override
        public void present(int tab, DisplayList displayList, float layoutWidth, float pageWidth, int scrollY, int scrollX) {
            super.present(tab, displayList, layoutWidth, pageWidth, scrollY, scrollX);
            if (done != null && firstPaint == 0) {
                firstPaint = System.nanoTime();
                transitionsAtFirstPaint = browser.transitions.get();
            }
            items = displayList.count;
        }

        @Override
        public void chrome(Browser.Chrome value) {
            super.chrome(value);
            CountDownLatch latch = done;
            if (latch != null && firstPaint != 0 && complete == 0 && value.progress >= 1) {
                complete = System.nanoTime();
                transitionsAtComplete = browser.transitions.get();
                latch.countDown();
            }
        }
    }

    static Map<String, Path> readMap(Path mapFile, Path fixtures) throws Exception {
        Map<String, Path> map = new HashMap<>();
        for (String line : Files.readAllLines(mapFile)) {
            int tab = line.indexOf('\t');
            if (tab > 0) {
                map.put(line.substring(0, tab), fixtures.resolve(line.substring(tab + 1)));
            }
        }
        return map;
    }

    static double median(double[] values) {
        double[] sorted = values.clone();
        Arrays.sort(sorted);
        return sorted[sorted.length / 2];
    }

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[1]);
        Path fixtures = Paths.get(arguments[2]);
        Path maps = Paths.get(arguments[3]);
        int runs = Integer.parseInt(arguments[4]);
        Skin skin = new Skin();
        Browser.Config config = HostSkin.config(js, 412, 780, 2.625f, null, "[\"en-US\",\"en\"]");
        config.userAgent = Browser.chromeUserAgent("16", "Linux");
        // load_bench.sh owns this directory (out/load-bench/run.*/<side>.*) and deletes it on every
        // exit, so one JVM per side per round no longer leaves a directory behind (453 were found in
        // /tmp, 1.2 GB of RAM, 2026-11-04).
        Path files = Paths.get(System.getProperty("loadbench.files"));
        Files.createDirectories(files);
        config.filesDirectory = files.toString();
        // The m18 bench passed the environment with its own UA; the core takes the same JSON.
        config.environmentJson = "{\"userAgent\":\"" + config.userAgent + "\",\"languages\":[\"en-US\",\"en\"],"
                + "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,"
                + "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}";
        Browser browser = new Browser(skin, config);
        skin.browser = browser;
        for (int index = 5; index < arguments.length; index++) {
            String name = arguments[index];
            Map<String, Path> map = readMap(maps.resolve(name + ".map"), fixtures);
            String url = Files.readAllLines(maps.resolve(name + ".map")).get(0).split("\t")[0];
            Browser.fixtureNetwork = requested -> {
                Path file = map.get(requested);
                if (file == null && requested.endsWith("/")) {
                    file = map.get(requested.substring(0, requested.length() - 1));
                }
                try {
                    return file != null && Files.exists(file) ? Files.readAllBytes(file) : null;
                } catch (java.io.IOException unreadable) {
                    return null;
                }
            };
            double[] firstPaints = new double[runs];
            double[] completes = new double[runs];
            long jniFirstPaint = 0;
            long jniComplete = 0;
            long jniSettled = 0;
            // One unrecorded warm-up load, as LoadBench: JIT and process-lifetime scratch.
            for (int run = -1; run < runs; run++) {
                HostSkin.freshTab(browser);
                Thread.sleep(50);  // the old tab's close is done before the clock starts
                CountDownLatch latch = new CountDownLatch(1);
                skin.firstPaint = 0;
                skin.complete = 0;
                long transitionsBefore = browser.transitions.get();
                skin.started = System.nanoTime();
                skin.done = latch;
                browser.navigate(url);
                if (!latch.await(60, TimeUnit.SECONDS)) {
                    System.out.println("TIMEOUT " + name);
                }
                skin.done = null;
                Thread.sleep(300);
                long settled = browser.transitions.get();
                if (run < 0) {
                    continue;
                }
                firstPaints[run] = (skin.firstPaint - skin.started) / 1e6;
                completes[run] = (skin.complete - skin.started) / 1e6;
                jniFirstPaint = skin.transitionsAtFirstPaint - transitionsBefore;
                jniComplete = skin.transitionsAtComplete - transitionsBefore;
                jniSettled = settled - transitionsBefore;
            }
            System.out.printf("RESULT %s first_paint_ms %.2f complete_ms %.2f jni_first_paint %d jni_complete %d jni_settled %d items %d runs %d%n", name,
                    median(firstPaints), median(completes), jniFirstPaint, jniComplete, jniSettled, skin.items, runs);
        }
        Browser.fixtureNetwork = null;
        browser.close();
        System.exit(0);
    }
}
