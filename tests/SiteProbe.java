package dev.meliksah.browser;

// Loads real sites on the host the way the app does -- the browser core in C (#67) behind
// Browser.java, the Android skin's platform half -- runs each page for a while and prints its
// console. The C twin without Java is tests/site_probe.c; this one exists for what needs Java2D:
// PNGs of the 412 px layout at chosen steps (Screenshot.draw) for phone repros (m8.3).
//   -Dprobe.steps=120 -Dprobe.sleepMs=16    how long to run after the load (steps x sleep)
//   -Dprobe.png=<prefix> -Dprobe.pngSteps=0,300   PNGs at those steps (-Dprobe.fonts=<dir>: phone fonts)
//   -Dprobe.tapStep=<n> -Dprobe.tap=<selector>, -Dprobe.taps=150:#a,180:#b   taps at the element's centre
//   -Dprobe.eval=<js> -Dprobe.evalEvery=<n>  printed every n steps and at the end ("[end] ...")
//   -Dprobe.logRequests=true                every request as it starts, and every whole answer's status
//   java -Djava.library.path=out/host -cp out/host/java dev.meliksah.browser.SiteProbe <src/js/prelude.js> url...
// (m18's version drove the Java shell classes: snapshots/c67/SiteProbe-m18.java.)
public final class SiteProbe {
    public static void main(String[] arguments) throws Exception {
        float[] fonts = null;
        if (System.getProperty("probe.fonts") != null) {
            // Measure text with the phone's own fonts, as Screenshot does, so lines break where they will on the phone.
            Screenshot.loadFonts(System.getProperty("probe.fonts"));
            fonts = Screenshot.measureFonts();
        }
        java.nio.file.Path js = java.nio.file.Paths.get(arguments[0]).getParent();
        HostSkin skin = new HostSkin();
        Browser.Config config = HostSkin.config(js, 412, 780, 2.625f, fonts, "[\"tr-TR\",\"tr\",\"en-US\",\"en\"]");
        if (System.getProperty("probe.scriptCache") != null) {
            config.cacheDirectory = System.getProperty("probe.scriptCache");
        }
        if (Boolean.getBoolean("probe.logRequests")) {
            Browser.recorder = new Browser.Recorder() {
                public void answered(String url, int status, byte[] body, int length) {
                    System.out.println("  [answer] " + status + " " + url + " (" + length + " B)");
                }

                public void started(String method, String url, boolean stream) {
                    System.out.println("  [request] " + method + " " + url + (stream ? " (stream)" : ""));
                }
            };
        }
        Browser browser = new Browser(skin, config);
        skin.browser = browser;
        for (int index = 1; index < arguments.length; index++) {
            String url = arguments[index];
            long started = System.nanoTime();
            browser.navigate(url);
            boolean loaded = HostSkin.waitLoaded(browser, 60000);
            int tab = browser.activeTab();
            System.out.println("==== " + url + " -> " + browser.url(tab) + " (" + browser.title(tab) + ", load " + (System.nanoTime() - started) / 1000000 + " ms"
                    + (loaded ? "" : ", not finished") + ")");
            int steps = Integer.getInteger("probe.steps", 120);
            long sleep = Long.getLong("probe.sleepMs", 16);
            String pngSteps = "," + System.getProperty("probe.pngSteps", "") + ",";
            String probeEval = System.getProperty("probe.eval");
            int evalEvery = Integer.getInteger("probe.evalEvery", 0);
            for (int step = 0; step < steps; step++) {
                if (System.getProperty("probe.png") != null && pngSteps.contains("," + step + ",")) {
                    float layoutWidth = skin.layoutWidth > 0 ? skin.layoutWidth : 412;
                    byte[] bytes = browser.layout(tab, layoutWidth);
                    DisplayList list = bytes != null ? DisplayList.parse(bytes) : DisplayList.EMPTY;
                    java.io.File output = new java.io.File(System.getProperty("probe.png") + "-" + step + ".png");
                    java.util.Map<Integer, java.awt.image.BufferedImage> installed = skin.images.getOrDefault(tab, new java.util.HashMap<>());
                    Screenshot.images = installed::get;
                    Screenshot.draw(list, output, layoutWidth);
                    System.out.println("  [step " + step + "] png " + output + " (" + list.count + " items, content " + Math.round(list.contentWidth) + "x"
                            + Math.round(list.contentHeight) + ")");
                }
                String selector = step == Integer.getInteger("probe.tapStep", -1) ? System.getProperty("probe.tap", ".start-tests-button") : null;
                for (String planned : System.getProperty("probe.taps", "").split(",")) {
                    int colon = planned.indexOf(':');
                    if (colon > 0 && Integer.parseInt(planned.substring(0, colon)) == step) {
                        selector = planned.substring(colon + 1);
                    }
                }
                if (selector != null) {
                    String box = browser.evaluate(tab, "(function () { var e = document.querySelector('" + selector + "'); if (!e) return 'none';"
                            + " var r = e.getBoundingClientRect(); return (r.left + r.width / 2) + ' ' + (r.top + r.height / 2); })()", "<probe>").text;
                    System.out.println("  [step " + step + "] tap " + selector + " centre " + box);
                    if (!box.equals("none")) {
                        String[] parts = box.split(" ");
                        browser.tap(Float.parseFloat(parts[0]), Float.parseFloat(parts[1]), null);
                    }
                }
                if (probeEval != null && evalEvery > 0 && step % evalEvery == 0) {
                    System.out.println("  [step " + step + "] " + browser.evaluate(tab, probeEval, "<probe>").text);
                }
                Thread.sleep(sleep);
            }
            System.out.println(browser.console(tab));
            System.out.println("  [presents] " + skin.presents);
            if (probeEval != null) {
                System.out.println("  [end] " + browser.evaluate(tab, probeEval, "<probe>").text);
            }
        }
        browser.close();
        System.exit(0);
    }
}
