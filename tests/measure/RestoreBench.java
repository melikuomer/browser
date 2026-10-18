package dev.meliksah.browser;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

// Cold-start restore for 10 tabs x 20 history entries, the steps MainActivity.onCreate
// runs before the first page is on screen, through the shipped classes and the real JNI
// library (built for the host JVM by tests/run.sh):
//   session    Session.load: read + decode the file, rebuild 10 Tabs with their history
//   store      a new PageStore + load of the active tab's stored page
//   parse      Dom.parsePage of that copy (C tokenizer + tree builder via JNI) and
//              PageScripts.fetch (inline sources; no external scripts on this page)
//   page       JsEngine.tabNavigate + PageScripts.run (scripts, load events)
//   layout     JsEngine.tabLayout + DisplayList.parse
// Background tabs are not loaded at startup (they load when first shown), so this is the
// whole restore. Run 1 is reported apart (cold JIT, like a real cold start of the JVM part);
// then the median of the next 21.
//   java -Djava.library.path=<host lib dir> -cp <classes> dev.meliksah.browser.RestoreBench <fixtures> <scratch>
public final class RestoreBench {
    static double median(List<Double> values) {
        Double[] sorted = values.toArray(new Double[0]);
        Arrays.sort(sorted);
        return sorted[sorted.length / 2];
    }

    public static void main(String[] arguments) throws IOException {
        String fixtures = arguments[0];
        File scratch = new File(arguments[1]);
        scratch.mkdirs();
        String demo = new String(Files.readAllBytes(Paths.get(fixtures, "demo.html")), StandardCharsets.UTF_8);
        String example = new String(Files.readAllBytes(Paths.get(fixtures, "example.com.html")), StandardCharsets.UTF_8);

        Session session = new Session();
        for (int tab = 0; tab < 10; tab++) {
            Session.TabState state = new Session.TabState();
            for (int entry = 0; entry < 20; entry++) {
                state.history.add(new Session.Entry("https://site" + tab + ".example/article/" + entry, "Article " + entry + " on site " + tab,
                    entry * 300));
            }
            state.index = 19;
            StringBuilder console = new StringBuilder();
            for (int line = 0; line < 200; line++) {
                console.append("[log] line ").append(line).append(" from tab ").append(tab).append('\n');
            }
            state.console = console.toString();
            session.tabs.add(state);
        }
        session.active = 4;
        byte[] encoded = Session.encode(session);
        Session.writeAtomically(scratch, Session.FILE_NAME, encoded);
        PageStore store = new PageStore(new File(scratch, "pages"), PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
        for (int tab = 0; tab < 10; tab++) {
            String url = "https://site" + tab + ".example/article/19";
            store.save(url, url, "Article 19 on site " + tab, 1_700_000_000_000L + tab, tab == 4 ? demo : example);
        }
        System.out.printf("(java %s; session file %d bytes for 10 tabs x 20 entries + 10 x ~7 KB console)%n", System.getProperty("java.version"),
            encoded.length);

        long process = JsEngine.processCreate();
        float[] advances = new float[4 * 768 + 5];
        Arrays.fill(advances, 0.5f);  // the shell's guess before it measures real fonts
        Dom.setFontMetrics(advances);
        String[] names = {"session", "store", "parse", "page", "layout", "total"};
        List<List<Double>> samples = new ArrayList<>();
        for (int phase = 0; phase < names.length; phase++) {
            samples.add(new ArrayList<>());
        }
        double[] first = new double[names.length];
        int runs = 22;
        for (int run = 0; run < runs; run++) {
            double[] times = new double[names.length];
            long started = System.nanoTime();
            long mark = started;
            Session loaded = Session.load(scratch);
            List<Tab> tabs = new ArrayList<>();
            for (Session.TabState state : loaded.tabs) {
                Tab tab = new Tab(tabs.size() + 1);
                tab.history.addAll(state.history);
                tab.historyIndex = state.index;
                tab.appendConsole(state.console);
                tab.title = tab.current().title;
                tabs.add(tab);
            }
            Tab active = tabs.get(loaded.active);
            long now = System.nanoTime();
            times[0] = (now - mark) / 1e6;
            mark = now;
            PageStore reopened = new PageStore(new File(scratch, "pages"), PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
            PageStore.Stored stored = reopened.load(active.url());
            now = System.nanoTime();
            times[1] = (now - mark) / 1e6;
            mark = now;
            Page page = Page.fromStored(active.url(), stored);
            Dom.parsePage(page);
            // As MainActivity does; the demo page has no external scripts, so no network.
            PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), url -> {
                throw new IOException("offline");
            });
            now = System.nanoTime();
            times[2] = (now - mark) / 1e6;
            mark = now;
            long tab = JsEngine.tabCreate(process);
            JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
            page.documentHandle = 0;
            PageScripts.run(tab, page.scripts);
            now = System.nanoTime();
            times[3] = (now - mark) / 1e6;
            mark = now;
            DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 400));
            now = System.nanoTime();
            times[4] = (now - mark) / 1e6;
            times[5] = (now - started) / 1e6;
            if (list.count == 0 || !"demo ready\n".equals(JsEngine.takeConsole(tab))) {
                throw new IllegalStateException("restored page did not run as expected");
            }
            JsEngine.tabDestroy(tab);
            if (run == 0) {
                first = times;
            } else {
                for (int phase = 0; phase < names.length; phase++) {
                    samples.get(phase).add(times[phase]);
                }
            }
        }
        JsEngine.processDestroy(process);
        StringBuilder firstLine = new StringBuilder("first run (cold JIT):");
        StringBuilder medianLine = new StringBuilder("median of " + (runs - 1) + ":       ");
        for (int phase = 0; phase < names.length; phase++) {
            firstLine.append(String.format(" %s %.2f ms", names[phase], first[phase]));
            medianLine.append(String.format(" %s %.2f ms", names[phase], median(samples.get(phase))));
        }
        System.out.println(firstLine);
        System.out.println(medianLine);
    }
}
