package dev.meliksah.browser;

import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

// #86's User-Agent comparison on live sites: each URL loaded once with Chrome's User-Agent and
// once with ours (ua = honest), through the browser core behind Browser.java (the phone's
// network code, HttpURLConnection, so https works), each run in a fresh Browser with no
// profile (no cookies carried from one UA's run to the other's). One line per load:
//   [ua] <chrome|honest> | <url> | status <n> | <bytes> B | final <url> | title <t> | items <n> | errors <n> | requests <n>
// status and bytes are the final document answer's; items the display list's at 412 px;
// errors the console lines that start with "Uncaught" or "[script not loaded"; requests every
// request the load started (documents, sheets, scripts, images, fetch/XHR).
//   java -Djava.library.path=out/host -cp out/host/java dev.meliksah.browser.UaProbe <src/js> <run ms> url...
public final class UaProbe {
    static final class Answer {
        final String url;
        final int status;
        final int length;

        Answer(String url, int status, int length) {
            this.url = url;
            this.status = status;
            this.length = length;
        }
    }

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        long runMs = Long.parseLong(arguments[1]);
        String honest = Browser.honestUserAgent("16", "0.32");
        for (String ua : new String[] {"chrome", "honest"}) {
            List<Answer> answers = java.util.Collections.synchronizedList(new ArrayList<>());
            int[] requests = new int[1];
            Browser.recorder = new Browser.Recorder() {
                public void answered(String url, int status, byte[] body, int length) {
                    answers.add(new Answer(url, status, length));
                }

                public void started(String method, String url, boolean stream) {
                    synchronized (requests) {
                        requests[0]++;
                    }
                }
            };
            HostSkin skin = new HostSkin();
            Browser.Config config = HostSkin.config(js, 412, 780, 2.625f, null, "[\"tr-TR\",\"tr\",\"en-US\",\"en\"]");
            config.honestUserAgent = honest;
            Browser browser = new Browser(skin, config);
            skin.browser = browser;
            browser.command(Browser.Commands.CONFIG_SET, "global ua " + ua);
            for (int index = 2; index < arguments.length; index++) {
                String url = arguments[index];
                answers.clear();
                synchronized (requests) {
                    requests[0] = 0;
                }
                browser.navigate(url);
                HostSkin.waitLoaded(browser, 45000);
                Thread.sleep(runMs);
                int tab = browser.activeTab();
                String finalUrl = browser.url(tab);
                Answer document = null;
                synchronized (answers) {
                    // The final document's answer; a URL the page rewrote after loading (history API)
                    // has none, and then the last document-looking answer of the chain is taken.
                    for (Answer answer : answers) {
                        if (answer.url.equals(finalUrl) && document == null) {
                            document = answer;
                        }
                    }
                    String stem = finalUrl.indexOf('?') > 0 ? finalUrl.substring(0, finalUrl.indexOf('?')) : finalUrl;
                    for (Answer answer : answers) {
                        if (document == null && answer.url.startsWith(stem)) {
                            document = answer;
                        }
                    }
                }
                byte[] list = browser.layout(tab, 412);
                int items = list != null ? DisplayList.parse(list).count : 0;
                // The tab's console holds every page of the run: this page's lines follow the last
                // "---- navigated to" separator.
                String console = browser.console(tab);
                int separator = console.lastIndexOf("---- navigated to");
                String pageConsole = separator >= 0 ? console.substring(separator) : console;
                int errors = 0;
                for (String line : pageConsole.split("\n")) {
                    if (line.startsWith("Uncaught") || line.startsWith("[script not loaded")) {
                        errors++;
                    }
                }
                int started;
                synchronized (requests) {
                    started = requests[0];
                }
                System.out.println("[ua] " + ua + " | " + url + " | status " + (document != null ? document.status : -1) + " | "
                        + (document != null ? document.length : -1) + " B | final " + finalUrl + " | title " + browser.title(tab).replace('|', '/')
                        + " | items " + items + " | errors " + errors + " | requests " + started);
                String words = browser.evaluate(tab, "document.body ? document.body.innerText.replace(/\\s+/g, ' ').slice(0, 160) : ''", "<probe>").text;
                System.out.println("[text] " + ua + " | " + url + " | " + words);
                if (Boolean.getBoolean("probe.console")) {
                    System.out.println(pageConsole);
                }
            }
            browser.close();
        }
        System.exit(0);
    }
}
