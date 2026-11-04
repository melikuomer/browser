package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicInteger;

// #67 "before": one page load of a saved site fixture the way MainActivity does it in m18
// (navigate -> network thread: HTML, Dom.parsePage, scripts on scriptFetchPool while the sheets
// download in parallel, page store save -> UI thread showPage -> JS thread adoptPage: navigate,
// sheets, first layout, afterScript -> scripts arrive -> UI runPendingScripts -> JS thread:
// scripts, load events, layout, afterScript), with the same executors, on the host JVM with
// the real JNI library. The network is the fixture map (tests/fixtures/loads/<name>.map: URL ->
// file), answered at once: what is timed is orchestration + parse + style + layout + JS, not
// the network. Images are answered 404 (fixtures keep none), as the C side will.
//
// JNI transitions are counted at every JsEngine/Dom native call this file makes, plus one
// JsEngine.cookieHeader per request that Page.fetch would make on the phone (the fixture
// network skips Page.fetch; Set-Cookie stores are 0 here: the fixtures carry no headers).
//
//   maps:  ... LoadBench maps <fixtures dir> <out dir> name=url=html-file ...
//   bench: ... LoadBench bench <src/js> <fixtures dir> <maps dir> <runs> name ...
public final class LoadBench {
    static final AtomicInteger jni = new AtomicInteger();

    // ---- fixture network ------------------------------------------------------------

    static Map<String, Path> readMap(Path mapFile, Path fixtures) throws Exception {
        Map<String, Path> map = new HashMap<>();
        for (String line : Files.readAllLines(mapFile, StandardCharsets.UTF_8)) {
            int tab = line.indexOf('\t');
            if (tab > 0) {
                map.put(line.substring(0, tab), fixtures.resolve(line.substring(tab + 1)));
            }
        }
        return map;
    }

    static byte[] answer(Map<String, Path> map, String url) throws java.io.IOException {
        Path file = map.get(url);
        if (file == null || !Files.exists(file)) {
            throw new java.io.IOException("HTTP 404");
        }
        return Files.readAllBytes(file);
    }

    // The map: the page URL -> its HTML; every linked sheet (resolved as Page.fetchStylesheets
    // does) -> <name>.<ordinal>.css, the last ordinal winning for a repeated URL (the one the
    // app hands over); external scripts in document order -> <name>.script.<k>.js.
    static void writeMaps(Path fixtures, Path output, String[] specs) throws Exception {
        Files.createDirectories(output);
        for (String spec : specs) {
            // name=url=file: the URL may hold '=' itself (a query), so the file is after the last one.
            String name = spec.substring(0, spec.indexOf('='));
            String htmlFile = spec.substring(spec.lastIndexOf('=') + 1);
            String url = spec.substring(spec.indexOf('=') + 1, spec.lastIndexOf('='));
            Page page = Page.fromHtml(url, new String(Files.readAllBytes(fixtures.resolve(htmlFile)), StandardCharsets.UTF_8));
            Dom.parsePage(page);
            StringBuilder lines = new StringBuilder();
            lines.append(url).append('\t').append(htmlFile).append('\n');
            String directory = htmlFile.contains("/") ? htmlFile.substring(0, htmlFile.lastIndexOf('/') + 1) : "";
            Map<String, String> sheets = new java.util.LinkedHashMap<>();
            for (int ordinal = 0; ordinal < page.stylesheetHrefs.size(); ordinal++) {
                String resolved = Page.resolveLink(page.baseUrl(), page.stylesheetHrefs.get(ordinal));
                String file = directory + name + "." + ordinal + ".css";
                if (resolved != null && Files.exists(fixtures.resolve(file))) {
                    sheets.put(resolved, file);
                }
            }
            for (Map.Entry<String, String> sheet : sheets.entrySet()) {
                lines.append(sheet.getKey()).append('\t').append(sheet.getValue()).append('\n');
            }
            int external = 0;
            for (PageScripts.Script script : page.scripts) {
                if (!script.external) {
                    continue;
                }
                String resolved = Page.resolveLink(page.baseUrl(), script.text);
                String file = directory + name + ".script." + external + ".js";
                external++;
                if (resolved != null && Files.exists(fixtures.resolve(file))) {
                    lines.append(resolved).append('\t').append(file).append('\n');
                }
            }
            Files.write(output.resolve(name + ".map"), lines.toString().getBytes(StandardCharsets.UTF_8));
            Dom.destroy(page.documentHandle);
            System.out.println(name + ": " + lines.toString().split("\n").length + " URLs (" + page.stylesheetHrefs.size() + " sheet links, "
                    + external + " external scripts)");
        }
    }

    // ---- the app's load, step for step ---------------------------------------------

    static final ExecutorService networkPool = Executors.newFixedThreadPool(2);
    static final ExecutorService scriptFetchPool = Executors.newCachedThreadPool();
    static final ExecutorService uiThread = Executors.newSingleThreadExecutor();
    static final ExecutorService jsThread = Executors.newSingleThreadExecutor(runnable -> new Thread(null, runnable, "js", 16L * 1024 * 1024));

    static final class Timing {
        long start;
        long firstPaint;
        long complete;
        int jniAtFirstPaint;
        int jniAtComplete;
        int sheets;
        int scripts;
        int items;
        int jniSettled;
        long storeNanos;
    }

    // PageScripts.run with every native call counted.
    static void runScripts(long tab, List<PageScripts.Script> scripts) {
        for (int ordinal = 0; ordinal < scripts.size(); ordinal++) {
            PageScripts.Script script = scripts.get(ordinal);
            if (script.source == null) {
                jni.incrementAndGet();
                JsEngine.note(tab, "[script not loaded: " + script.name + ": " + script.failure + "]");
                if (script.external && !script.module) {
                    jni.incrementAndGet();
                    JsEngine.tabScriptEvent(tab, ordinal, true);
                }
                continue;
            }
            if (script.module) {
                jni.incrementAndGet();
                JsEngine.runModule(tab, script.source, script.name);
                continue;
            }
            jni.addAndGet(2);
            JsEngine.tabSetCurrentScript(tab, ordinal);
            JsEngine.runScript(tab, script.source, script.name);
            if (script.external) {
                jni.incrementAndGet();
                JsEngine.tabScriptEvent(tab, ordinal, false);
            }
        }
        jni.incrementAndGet();
        JsEngine.tabDispatchLoaded(tab);
    }

    // layoutAndShow: take the dirty flag, lay out, ask for images, read the title.
    static int layoutAndShow(long tab, float width, Map<String, Path> map, String base) {
        jni.addAndGet(2);
        JsEngine.tabTakeDirty(tab);
        DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, width));
        pumpImages(tab, width, map, base);
        jni.incrementAndGet();
        JsEngine.title(tab);
        return list.count;
    }

    // pumpImages + loadImage with every fetch failing (no image bytes in the fixtures), as the
    // app ran them: the request list on the JS thread, each fetch on the image pool (its
    // cookieHeader), the 404 back on the JS thread as imageBroken, then one relayout per frame
    // (requestFrameLayout). (Until 14:2x on 2026-10-22 this bench failed images synchronously
    // inside the first paint, which the app never did: logs/125902 and the smoke run before
    // charged those calls to first paint.)
    static final ExecutorService imagePool = Executors.newFixedThreadPool(4);
    static final java.util.concurrent.ScheduledExecutorService frameClock = Executors.newSingleThreadScheduledExecutor();
    static final java.util.concurrent.atomic.AtomicBoolean relayoutPending = new java.util.concurrent.atomic.AtomicBoolean();

    static void pumpImages(long tab, float width, Map<String, Path> map, String base) {
        jni.incrementAndGet();
        String[] requests = JsEngine.imageRequests(tab, width, 0, 2000, 2.625f);
        if (requests == null) {
            return;
        }
        int serial = Integer.parseInt(requests[0]);
        for (int index = 1; index < requests.length; index++) {
            int image = Integer.parseInt(requests[index].split(" ", 4)[0]);
            imagePool.execute(() -> {
                jni.incrementAndGet();  // Page.fetchImage's cookieHeader
                jsThread.execute(() -> {
                    jni.incrementAndGet();
                    JsEngine.imageBroken(tab, serial, image);
                    requestFrameLayout(tab, width, map, base);
                });
            });
        }
    }

    static void requestFrameLayout(long tab, float width, Map<String, Path> map, String base) {
        if (!relayoutPending.compareAndSet(false, true)) {
            return;
        }
        frameClock.schedule(() -> jsThread.execute(() -> {
            relayoutPending.set(false);
            if (destroyed.contains(tab)) {
                return;
            }
            layoutAndShow(tab, width, map, base);
        }), 16, java.util.concurrent.TimeUnit.MILLISECONDS);
    }

    static final java.util.Set<Long> destroyed = java.util.concurrent.ConcurrentHashMap.newKeySet();

    // afterScript: timers, console, dirty flag, forms, requests, net.
    static void afterScript(long tab) {
        jni.addAndGet(6);
        JsEngine.tabRunTimers(tab);
        JsEngine.takeConsole(tab);
        JsEngine.tabTakeDirty(tab);
        JsEngine.formState(tab);
        JsEngine.takeRequests(tab);
        JsEngine.tabTakeNet(tab);
    }

    static Timing load(long process, String url, Map<String, Path> map, PageStore store) throws Exception {
        Timing timing = new Timing();
        CountDownLatch done = new CountDownLatch(1);
        float width = 412;
        jni.set(0);
        timing.start = System.nanoTime();
        long[] tabHandle = new long[1];
        jsThread.submit(() -> {
            jni.incrementAndGet();
            tabHandle[0] = JsEngine.tabCreate(process);
        }).get();
        timing.start = System.nanoTime();
        jni.set(0);
        networkPool.execute(() -> {
            try {
                // Page.load: the body as a String in the page's charset.
                jni.incrementAndGet();  // cookieHeader for the document request
                Page page = Page.fromHtml(url, new String(answer(map, url), StandardCharsets.UTF_8));
                jni.addAndGet(6);
                Dom.parsePage(page);
                String site = page.finalUrl;
                Future<?> scriptFetch = scriptFetchPool.submit(() -> PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), scriptUrl -> {
                    jni.incrementAndGet();  // cookieHeader
                    return new String(answer(map, scriptUrl), StandardCharsets.UTF_8);
                }));
                // Page.fetchStylesheets over the fixture network: each distinct URL once, in
                // parallel, handed over at its last position.
                String base = page.baseUrl();
                int count = page.stylesheetHrefs.size();
                String[] urls = new String[count];
                Map<String, Integer> last = new HashMap<>();
                List<Integer> unique = new ArrayList<>();
                for (int index = 0; index < count; index++) {
                    urls[index] = Page.resolveLink(base, page.stylesheetHrefs.get(index));
                    if (urls[index] != null && last.put(urls[index], index) == null) {
                        unique.add(index);
                    }
                }
                byte[][] texts = new byte[count][];
                Page.fetchInParallel(unique.size(), job -> {
                    int index = unique.get(job);
                    jni.incrementAndGet();  // cookieHeader
                    try {
                        texts[index] = answer(map, urls[index]);
                    } catch (java.io.IOException missing) {
                        page.stylesheetFailures.add(page.stylesheetHrefs.get(index) + ": " + missing.getMessage());
                    }
                });
                Map<String, Integer> first = new HashMap<>();
                for (int index : unique) {
                    first.put(urls[index], index);
                }
                for (int index = 0; index < count; index++) {
                    page.stylesheets.add(urls[index] == null ? null : (last.get(urls[index]) == index ? texts[first.get(urls[index])] : null));
                }
                page.scriptsPending = true;
                long storeStarted = System.nanoTime();
                store.save(page.finalUrl, page.finalUrl, page.title, System.currentTimeMillis(), page.html);
                timing.storeNanos = System.nanoTime() - storeStarted;
                uiThread.execute(() -> {
                    // showPage -> adoptPage
                    long document = page.documentHandle;
                    page.documentHandle = 0;
                    List<byte[]> sheets = new ArrayList<>(page.stylesheets);
                    List<String> failures = new ArrayList<>(page.stylesheetFailures);
                    jsThread.execute(() -> {
                        long tab = tabHandle[0];
                        jni.addAndGet(4);
                        JsEngine.tabSetNavigationTiming(tab, 0, 0, 0);
                        JsEngine.tabNavigate(tab, document, url);
                        JsEngine.tabSetHistoryLength(tab, 1);
                        JsEngine.tabSetViewport(tab, width, 780, 0, 0);
                        for (int ordinal = 0; ordinal < sheets.size(); ordinal++) {
                            if (sheets.get(ordinal) != null) {
                                jni.incrementAndGet();
                                JsEngine.tabSetLinkSheet(tab, ordinal, sheets.get(ordinal));
                                timing.sheets++;
                            }
                        }
                        for (String failure : failures) {
                            jni.incrementAndGet();
                            JsEngine.note(tab, "[stylesheet not loaded: " + failure + "]");
                        }
                        layoutAndShow(tab, width, map, base);
                        timing.firstPaint = System.nanoTime();
                        timing.jniAtFirstPaint = jni.get();
                        afterScript(tab);
                    });
                });
                scriptFetch.get();
                uiThread.execute(() -> {
                    List<PageScripts.Script> scripts = new ArrayList<>(page.scripts);
                    jsThread.execute(() -> {
                        long tab = tabHandle[0];
                        runScripts(tab, scripts);
                        timing.scripts = scripts.size();
                        timing.items = layoutAndShow(tab, width, map, base);
                        afterScript(tab);
                        timing.complete = System.nanoTime();
                        timing.jniAtComplete = jni.get();
                        done.countDown();
                    });
                });
            } catch (Exception failure) {
                failure.printStackTrace();
                done.countDown();
            }
        });
        done.await();
        // Image answers and their relayout come after complete, as in the app: counted as
        // "settled" 300 ms later, the same window LoadBenchCore uses.
        Thread.sleep(300);
        timing.jniSettled = jni.get();
        jsThread.submit(() -> {
            destroyed.add(tabHandle[0]);
            JsEngine.tabDestroy(tabHandle[0]);
        }).get();
        return timing;
    }

    static double median(double[] values) {
        double[] sorted = values.clone();
        Arrays.sort(sorted);
        return sorted[sorted.length / 2];
    }

    public static void main(String[] arguments) throws Exception {
        if (arguments[0].equals("maps")) {
            writeMaps(Paths.get(arguments[1]), Paths.get(arguments[2]), Arrays.copyOfRange(arguments, 3, arguments.length));
            return;
        }
        Path js = Paths.get(arguments[1]);
        Path fixtures = Paths.get(arguments[2]);
        Path maps = Paths.get(arguments[3]);
        int runs = Integer.parseInt(arguments[4]);
        long process = jsThread.submit(() -> {
            long made = JsEngine.processCreate();
            try {
                JsEngine.processSetPrelude(made, Files.readAllBytes(js.resolve("prelude.js")));
                for (String module : JsEngine.PRELUDE_MODULES) {
                    JsEngine.processAddModule(made, module, Files.readAllBytes(js.resolve(module + ".js")));
                }
            } catch (java.io.IOException failure) {
                throw new IllegalStateException(failure);
            }
            JsEngine.setEnvironment(made, "{\"userAgent\":\"" + Page.userAgent + "\",\"languages\":[\"en-US\",\"en\"],"
                    + "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,"
                    + "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}");
            JsEngine.setLayoutViewport(780, 2.625f);
            return made;
        }).get();
        // Owned and deleted by load_bench.sh, as in LoadBenchCore.
        Path storeDirectory = Paths.get(System.getProperty("loadbench.files"));
        Files.createDirectories(storeDirectory);
        PageStore store = new PageStore(storeDirectory.toFile(), PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
        for (int index = 5; index < arguments.length; index++) {
            String name = arguments[index];
            Map<String, Path> map = readMap(maps.resolve(name + ".map"), fixtures);
            String url = Files.readAllLines(maps.resolve(name + ".map")).get(0).split("\t")[0];
            double[] firstPaints = new double[runs];
            double[] completes = new double[runs];
            double[] stores = new double[runs];
            Timing last = null;
            // One unrecorded warm-up load: the JIT and the first page's process-lifetime
            // scratch (style tables) are not what a page load costs in a running app.
            load(process, url, map, store);
            for (int run = 0; run < runs; run++) {
                last = load(process, url, map, store);
                firstPaints[run] = (last.firstPaint - last.start) / 1e6;
                completes[run] = (last.complete - last.start) / 1e6;
                stores[run] = last.storeNanos / 1e6;
            }
            System.out.printf("RESULT %s first_paint_ms %.2f complete_ms %.2f store_save_ms %.2f jni_first_paint %d jni_complete %d jni_settled %d sheets %d scripts %d items %d runs %d%n",
                    name, median(firstPaints), median(completes), median(stores), last.jniAtFirstPaint, last.jniAtComplete, last.jniSettled, last.sheets,
                    last.scripts, last.items, runs);
        }
        jsThread.submit(() -> JsEngine.processDestroy(process)).get();
        System.exit(0);
    }
}
