package dev.meliksah.browser;

// Loads real sites on the host the way the app does (Page.load with the app's headers,
// Dom.parsePage, external scripts fetched in order, the web-globals prelude, scripts run,
// DOMContentLoaded/load, timers and frames for ~2 s of fake time) and prints each tab's
// console. With --save <dir> it also writes the fetched HTML there as a fixture.
// Phone repros (m8.3): -Dprobe.png=<prefix> -Dprobe.pngSteps=0,300 draws the 412 px layout at
// those steps (tests/Screenshot.draw); -Dprobe.tapStep=<n> -Dprobe.tap=<selector> taps the
// element's laid-out centre at step n through the app's own JsEngine.click path.
//   java -Djava.library.path=out/host -cp out/host/java dev.meliksah.browser.SiteProbe <prelude.js> [--save dir] url...
public final class SiteProbe {
    public static void main(String[] arguments) throws Exception {
        if (System.getProperty("probe.fonts") != null) {
            // Measure text with the phone's own fonts, as Screenshot does, so lines break where they will on the phone.
            Screenshot.loadFonts(System.getProperty("probe.fonts"));
            Dom.setFontMetrics(Screenshot.measureFonts());
        }
        long process = JsEngine.processCreate();
        byte[] prelude = java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(arguments[0]));
        if (!JsEngine.processSetPrelude(process, prelude)) {
            throw new IllegalStateException("prelude does not compile");
        }
        if (!JsEngine.processSetModuleLoader(process)) {
            throw new IllegalStateException("module loader not installed");
        }
        // -Dprobe.scriptCache=<dir>: the app's bytecode cache (#63) in that directory.
        if (System.getProperty("probe.scriptCache") != null
                && !JsEngine.processSetScriptCache(process, System.getProperty("probe.scriptCache"), 64L << 20)) {
            throw new IllegalStateException("script cache unavailable: " + System.getProperty("probe.scriptCache"));
        }
        java.nio.file.Path directory = java.nio.file.Paths.get(arguments[0]).getParent();
        for (String module : JsEngine.PRELUDE_MODULES) {
            JsEngine.processAddModule(process, module, java.nio.file.Files.readAllBytes(directory.resolve(module + ".js")));
        }
        JsEngine.setEnvironment(process, "{\"userAgent\":\"" + Page.userAgent + "\",\"languages\":[\"tr-TR\",\"tr\",\"en-US\",\"en\"],"
                + "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,"
                + "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}");
        JsEngine.setLayoutViewport(780, 2.625f);
        String saveDirectory = null;
        for (int index = 1; index < arguments.length; index++) {
            if (arguments[index].equals("--save")) {
                saveDirectory = arguments[++index];
                continue;
            }
            String url = arguments[index];
            Page page = Page.load(url);
            System.out.println("==== " + url + " -> " + page.finalUrl + " (HTTP " + page.status + ", " + page.html.length() + " chars"
                    + (page.error != null ? ", error " + page.error : "") + ")");
            if (saveDirectory != null && page.error == null) {
                String name = url.replaceFirst("^https?://", "").replaceAll("[^A-Za-z0-9.]+", "_") + ".html";
                java.nio.file.Files.write(java.nio.file.Paths.get(saveDirectory, name), page.html.getBytes(java.nio.charset.StandardCharsets.UTF_8));
                System.out.println("saved " + saveDirectory + "/" + name);
            }
            Dom.parsePage(page);
            // -Dprobe.css=false: no author stylesheets (how probes ran before 2026-10-20).
            if (!"false".equals(System.getProperty("probe.css"))) {
                Dom.applyStylesheets(page);
            }
            PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), Page::fetchScript);
            long tab = JsEngine.tabCreate(process);
            // As MainActivity: a <meta name=viewport> width wider than the 412 px screen is the
            // layout width, and the view (780 px tall) zooms out to fit it.
            float width = page.viewportWidth > 412 ? page.viewportWidth : 412;
            float height = 780 * width / 412;
            JsEngine.setLayoutViewport(height, 2.625f);
            JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
            JsEngine.tabSetViewport(tab, width, height, 0, 0);
            JsEngine.tabSetHistoryLength(tab, 1);
            // As the app does before the first paint: lay out once, which also gives the tab
            // its layout metrics (getBoundingClientRect, clientWidth answer from then on).
            JsEngine.tabLayout(tab, width);
            PageScripts.run(tab, page.scripts);
            int steps = Integer.getInteger("probe.steps", 120);
            // The shell's display-list layouts (since m8.3 they paint the frames inside them).
            long layoutNanos = 0;
            int layoutCount = 0;
            for (int step = 0; step < steps; step++) {
                // The app lays out again when script changed the DOM, once per frame at most.
                if (JsEngine.tabTakeDirty(tab)) {
                    long layoutStarted = System.nanoTime();
                    JsEngine.tabLayout(tab, width);
                    layoutNanos += System.nanoTime() - layoutStarted;
                    layoutCount++;
                }
                String pngSteps = "," + System.getProperty("probe.pngSteps", "") + ",";
                if (System.getProperty("probe.png") != null && pngSteps.contains("," + step + ",")) {
                    DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, width));
                    java.io.File output = new java.io.File(System.getProperty("probe.png") + "-" + step + ".png");
                    Screenshot.draw(list, output, width);
                    System.out.println("  [step " + step + "] png " + output + " (" + list.count + " items, content "
                            + Math.round(list.contentWidth) + "x" + Math.round(list.contentHeight) + ")");
                }
                // -Dprobe.taps=150:#show-details,180:#download-full-json: several taps in turn.
                String selector = step == Integer.getInteger("probe.tapStep", -1) ? System.getProperty("probe.tap", ".start-tests-button") : null;
                for (String planned : System.getProperty("probe.taps", "").split(",")) {
                    int colon = planned.indexOf(':');
                    if (colon > 0 && Integer.parseInt(planned.substring(0, colon)) == step) {
                        selector = planned.substring(colon + 1);
                    }
                }
                if (selector != null) {
                    String box = JsEngine.evaluate(tab, "(function () { var e = document.querySelector('" + selector + "'); if (!e) return 'none';"
                            + " var r = e.getBoundingClientRect(); return (r.left + r.width / 2) + ' ' + (r.top + r.height / 2); })()", "<probe>").text;
                    System.out.println("  [step " + step + "] tap " + selector + " centre " + box);
                    if (!box.equals("none")) {
                        String[] parts = box.split(" ");
                        JsEngine.Click click = JsEngine.click(tab, width, Float.parseFloat(parts[0]), Float.parseFloat(parts[1]));
                        System.out.println("  [step " + step + "] click outcome " + click.outcome + (click.href != null ? " href " + click.href : ""));
                    }
                }
                JsEngine.tabRunFrame(tab, width, step * 16.0);
                JsEngine.tabRunTimers(tab);
                // fetch()/XMLHttpRequest, answered synchronously here (the app uses a pool).
                byte[] net = JsEngine.tabTakeNet(tab);
                if (net != null) {
                    int serial = JsEngine.tabPageSerial(tab);
                    for (JsEngine.NetRequest request : JsEngine.unpackNet(net)) {
                        if (request.cancel) {
                            continue;  // streams are read whole here: nothing to stop
                        }
                        try {
                            Page done = Page.fetchForScript(request.method, request.url, request.headers, request.body, page.finalUrl, request.credentials);
                            JsEngine.tabNetDone(tab, serial, request.id, done.status, done.finalUrl.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                                    done.responseHeaders.getBytes(java.nio.charset.StandardCharsets.UTF_8), done.scriptBody, null);
                        } catch (java.io.IOException | RuntimeException error) {
                            JsEngine.tabNetDone(tab, serial, request.id, 0, null, null, null,
                                    (error.getClass().getSimpleName() + ": " + error.getMessage()).getBytes(java.nio.charset.StandardCharsets.UTF_8));
                        }
                    }
                }
                JsEngine.Requests requests = JsEngine.takeRequests(tab);
                if (requests != null && requests.downloadBytes != null) {
                    // What the app would save and share (MainActivity.saveDownload).
                    java.nio.file.Path saved = java.nio.file.Paths.get(System.getProperty("java.io.tmpdir"), "probe-download-" + requests.downloadName.replaceAll("[^A-Za-z0-9.-]", "_"));
                    java.nio.file.Files.write(saved, requests.downloadBytes);
                    System.out.println("  [step " + step + "] download " + requests.downloadName + " (" + requests.downloadBytes.length + " bytes, "
                            + requests.downloadType + ") -> " + saved);
                }
                // Frame loads synchronously here (the app fetches them off the JS thread).
                for (int load = 0; requests != null && load < requests.frameLoads.length; load++) {
                    Page frame = Dom.loadFrame(requests.frameLoadUrls[load]);
                    System.out.println("  frame load " + requests.frameLoadUrls[load] + " (HTTP " + frame.status + ")");
                    if (frame.documentHandle != 0 && JsEngine.tabFrameNavigate(tab, requests.frameLoads[load], frame.documentHandle, frame.finalUrl) == 0) {
                        PageScripts.runInFrame(tab, requests.frameLoads[load], frame.scripts);
                    }
                    String frameConsole = JsEngine.takeConsole(tab);
                    if (!frameConsole.isEmpty()) {
                        System.out.print(frameConsole);
                    }
                }
                // -Dprobe.eval=<js>: the page's state, printed every probe.evalEvery steps and
                // at the end (the Speedometer runner reports through its UI, not the console).
                String probeEval = System.getProperty("probe.eval");
                int evalEvery = Integer.getInteger("probe.evalEvery", 0);
                if (probeEval != null && evalEvery > 0 && step % evalEvery == 0) {
                    System.out.print(JsEngine.takeConsole(tab));
                    System.out.println("  [step " + step + "] " + JsEngine.evaluate(tab, probeEval, "<probe>").text);
                }
                Thread.sleep(Long.getLong("probe.sleepMs", 16));
            }
            System.out.println(JsEngine.takeConsole(tab));
            System.out.println("  [layouts] " + layoutCount + " display-list layouts, " + layoutNanos / 1000000 + " ms");
            if (System.getProperty("probe.eval") != null) {
                System.out.println("  [end] " + JsEngine.evaluate(tab, System.getProperty("probe.eval"), "<probe>").text);
            }
            JsEngine.tabDestroy(tab);
        }
        JsEngine.processDestroy(process);
    }
}
