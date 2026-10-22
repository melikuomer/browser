package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

// Page-load time of the saved site fixtures with the bytecode cache (#63), one JVM per visit
// so a "second visit" is a fresh process reading what the first one wrote, as after an app
// restart. Offline: HTML and external scripts come from the fixture directory (the files
// Screenshot's fixture mode saved, numbered in fetch order), sheets are not applied.
// Per fixture it prints: scripts ms (PageScripts.run: every script compiled or read back,
// run, then DOMContentLoaded/load) and load ms (parse + navigate + scripts).
//   java -Djava.library.path=<lib> -cp <classes> dev.meliksah.browser.ScriptCacheBench <prelude.js> <fixture dir> <cache dir | -> name=url...
public final class ScriptCacheBench {
    public static void main(String[] arguments) throws Exception {
        long process = JsEngine.processCreate();
        Path prelude = Paths.get(arguments[0]);
        if (!JsEngine.processSetPrelude(process, Files.readAllBytes(prelude))) {
            throw new IllegalStateException("prelude does not compile");
        }
        for (String module : JsEngine.PRELUDE_MODULES) {
            JsEngine.processAddModule(process, module, Files.readAllBytes(prelude.getParent().resolve(module + ".js")));
        }
        JsEngine.processSetModuleLoader(process);
        String fixtures = arguments[1];
        if (!arguments[2].equals("-") && !JsEngine.processSetScriptCache(process, arguments[2], 64L << 20)) {
            throw new IllegalStateException("script cache unavailable");
        }
        for (int index = 3; index < arguments.length; index++) {
            String name = arguments[index].substring(0, arguments[index].indexOf('='));
            String url = arguments[index].substring(arguments[index].indexOf('=') + 1);
            String html = new String(Files.readAllBytes(Paths.get(fixtures, name + ".html")), StandardCharsets.UTF_8);
            long started = System.nanoTime();
            Page page = Page.fromHtml(url, html);
            Dom.parsePage(page);
            // The fixture's script files in document order of the external scripts: the same
            // URL gets the same bytes on every visit (fetch order is parallel, so it is not used).
            PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), scriptUrl -> {
                throw new java.io.IOException("offline");
            });
            int ordinal = 0;
            for (PageScripts.Script script : page.scripts) {
                if (!script.external || script.name == null) {
                    continue;
                }
                Path saved = Paths.get(fixtures, name + ".script." + ordinal++ + ".js");
                if (Files.exists(saved)) {
                    script.source = new String(Files.readAllBytes(saved), StandardCharsets.UTF_8);
                    script.failure = null;
                }
            }
            long tab = JsEngine.tabCreate(process);
            JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
            long scriptsStarted = System.nanoTime();
            PageScripts.run(tab, page.scripts);
            long finished = System.nanoTime();
            JsEngine.takeConsole(tab);
            JsEngine.tabDestroy(tab);
            int count = 0;
            for (PageScripts.Script script : page.scripts) {
                count += script.source != null ? 1 : 0;
            }
            long[] stats = JsEngine.processScriptCacheStats(process);
            System.out.printf("RESULT %s scripts %.2f ms load %.2f ms (%d scripts run; cache so far: %d hits %d misses %d writes)%n", name,
                    (finished - scriptsStarted) / 1e6, (finished - started) / 1e6, count, stats[0], stats[1], stats[4]);
        }
        // Closing the cache finishes its queued file writes (#65): the next JVM is the second visit.
        JsEngine.processDestroy(process);
    }
}
