package dev.meliksah.browser;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

// Time to first paint (INBOX 2026-10-18 23:15): from "Go" to the first display list, on the
// host JVM with the real JNI library, the way MainActivity loads a page.
//   serial       what m7.1 did: HTML, then every external script one at a time, then every
//                sheet one at a time, then navigate + sheets + scripts + layout. First paint
//                is that layout.
//   progressive  m7.2: HTML; scripts download on another thread while the sheets download
//                in parallel (deduplicated); navigate + sheets + layout is the first paint;
//                the scripts run when they arrive (reported as "complete").
// Each JVM's first run is cold (TLS set-up and JIT on the host JVM; connections to every
// host are new) and reported apart from the median of the warm runs after it.
// The pipeline is this file's; the fetching is whichever Page/PageScripts classes it is
// compiled with, so tests/measure/first_paint.sh builds it twice (old tree, new tree).
//   live:    ... FirstPaintBench <src/js> live <mode> <runs> <url>
//   offline: ... FirstPaintBench <src/js> offline <mode> <runs> <fixture dir> <name> <url>
//            (no network: parse + cascade + layout from the saved HTML and sheets; "serial"
//            hands over every linked sheet, "progressive" each distinct one at its last place)
public final class FirstPaintBench {
    static double median(List<Double> values) {
        Double[] sorted = values.toArray(new Double[0]);
        Arrays.sort(sorted);
        return sorted[sorted.length / 2];
    }

    static double milliseconds(long from, long to) {
        return (to - from) / 1e6;
    }

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        String where = arguments[1];
        String mode = arguments[2];
        int runs = Integer.parseInt(arguments[3]);
        long process = JsEngine.processCreate();
        JsEngine.processSetPrelude(process, Files.readAllBytes(js.resolve("prelude.js")));
        for (String module : JsEngine.PRELUDE_MODULES) {
            JsEngine.processAddModule(process, module, Files.readAllBytes(js.resolve(module + ".js")));
        }
        float[] advances = new float[4 * 768 + 5];
        Arrays.fill(advances, 0.5f);
        Dom.setFontMetrics(advances);
        JsEngine.setLayoutViewport(780, 2.625f);
        List<Double> firstPaints = new ArrayList<>();
        List<Double> completes = new ArrayList<>();
        List<Double> htmls = new ArrayList<>();
        ExecutorService scriptThread = Executors.newSingleThreadExecutor();
        for (int run = 0; run < runs; run++) {
            long start = System.nanoTime();
            Page page;
            if (where.equals("live")) {
                page = Page.load(arguments[4]);
            } else {
                page = Page.fromHtml(arguments[6], new String(Files.readAllBytes(Paths.get(arguments[4], arguments[5] + ".html")), "UTF-8"));
            }
            long html = System.nanoTime();
            Dom.parsePage(page);
            Future<?> scripts = null;
            if (where.equals("live")) {
                Page fetching = page;
                if (mode.equals("serial")) {
                    PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), Page::fetchScript);
                } else {
                    scripts = scriptThread.submit(() -> PageScripts.fetch(fetching.scripts, fetching.finalUrl, fetching.baseUrl(), Page::fetchScript));
                }
                page.fetchStylesheets(new ArrayList<>());
            } else {
                for (int ordinal = 0; ordinal < page.stylesheetHrefs.size(); ordinal++) {
                    Path saved = Paths.get(arguments[4], arguments[5] + "." + ordinal + ".css");
                    page.stylesheets.add(Files.exists(saved) ? Files.readAllBytes(saved) : null);
                }
                if (mode.equals("progressive")) {
                    // Each distinct sheet once, at its last position (Page.fetchStylesheets' rule).
                    for (int ordinal = 0; ordinal < page.stylesheets.size(); ordinal++) {
                        for (int later = ordinal + 1; later < page.stylesheets.size(); later++) {
                            if (page.stylesheetHrefs.get(later).equals(page.stylesheetHrefs.get(ordinal))) {
                                page.stylesheets.set(ordinal, null);
                                break;
                            }
                        }
                    }
                }
            }
            long tab = JsEngine.tabCreate(process);
            JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
            JsEngine.tabSetViewport(tab, 412, 780, 0, 0);
            for (int ordinal = 0; ordinal < page.stylesheets.size(); ordinal++) {
                if (page.stylesheets.get(ordinal) != null) {
                    JsEngine.tabSetLinkSheet(tab, ordinal, page.stylesheets.get(ordinal));
                }
            }
            if (mode.equals("serial") && where.equals("live")) {
                PageScripts.run(tab, page.scripts);
            }
            DisplayList.parse(JsEngine.tabLayout(tab, 412));
            long firstPaint = System.nanoTime();
            if (scripts != null) {
                scripts.get();
                PageScripts.run(tab, page.scripts);
                DisplayList.parse(JsEngine.tabLayout(tab, 412));
            }
            long complete = System.nanoTime();
            JsEngine.tabDestroy(tab);
            htmls.add(milliseconds(start, html));
            firstPaints.add(milliseconds(start, firstPaint));
            completes.add(milliseconds(start, complete));
            System.out.printf("run %d: html %.1f ms, first paint %.1f ms, complete %.1f ms (%d sheets linked, %d scripts)%n", run + 1,
                    milliseconds(start, html), milliseconds(start, firstPaint), milliseconds(start, complete), page.stylesheetHrefs.size(),
                    page.scripts.size());
        }
        scriptThread.shutdown();
        // Run 1 is a cold JVM: TLS set-up, JIT, and new connections to every host. The rest
        // reuse warm connections (as a phone does within its keep-alive window).
        System.out.printf("%s %s: cold run: html %.1f ms, first paint %.1f ms, complete %.1f ms%n", where, mode, htmls.get(0), firstPaints.get(0),
                completes.get(0));
        if (runs > 1) {
            System.out.printf("%s %s: warm median of %d: html %.1f ms, first paint %.1f ms, complete %.1f ms%n", where, mode, runs - 1,
                    median(htmls.subList(1, runs)), median(firstPaints.subList(1, runs)), median(completes.subList(1, runs)));
        }
        JsEngine.processDestroy(process);
    }
}
