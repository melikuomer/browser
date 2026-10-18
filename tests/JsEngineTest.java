package dev.meliksah.browser;

// Drives the real JNI bridge (src/c/jni_bridge.c, built for the host JVM by tests/run.sh)
// through JsEngine.java, the same Java the APK ships. Covers what the C tests cannot: the
// byte-array marshalling and the exception flag byte. The last check fetches
// https://example.com with Page.load; it is reported skipped when the network is down.
public final class JsEngineTest {
    private static int passed;
    private static int failed;
    private static int skipped;

    private static void check(boolean condition, String name, Object detail) {
        if (condition) {
            passed++;
            System.out.println("PASS " + name);
        } else {
            failed++;
            System.out.println("FAIL " + name + ": " + detail);
        }
    }

    // Milestone 3 through JNI: a navigation replaces the page and keeps the console.
    private static void pageLifetime(long process) {
        long tab = JsEngine.tabCreate(process);
        Page first = Page.fromHtml("https://one.example/", "<title>One</title><p id=p>first</p>");
        Dom.parsePage(first);
        JsEngine.tabNavigate(tab, first.documentHandle, first.finalUrl);
        JsEngine.evaluate(tab, "var kept = 1; console.log('page one')", "<console>");
        JsEngine.Result text = JsEngine.evaluate(tab, "document.getElementById('p').textContent = 'changed 😀'; document.title = 'Script title'", "<console>");
        check(!text.isException && JsEngine.tabTakeDirty(tab) && !JsEngine.tabTakeDirty(tab), "jni_mutation_sets_dirty_once", text.text);
        check("Script title".equals(JsEngine.title(tab)), "jni_title_after_script", JsEngine.title(tab));
        DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 400));
        boolean shown = false;
        for (int index = 0; index < list.count; index++) {
            shown |= "changed 😀".equals(list.texts[index]);
        }
        check(shown, "jni_tab_layout_shows_mutation", null);
        Page second = Page.fromHtml("https://two.example/", "<p>second</p>");
        Dom.parsePage(second);
        JsEngine.tabNavigate(tab, second.documentHandle, second.finalUrl);
        JsEngine.Result fresh = JsEngine.evaluate(tab, "typeof kept + ' ' + document.querySelector('p').textContent", "<console>");
        check("undefined second".equals(fresh.text), "jni_navigation_fresh_context", fresh.text);
        String console = JsEngine.takeConsole(tab);
        check("page one\n---- navigated to https://two.example/ ----\n".equals(console), "jni_console_survives_navigation", console);
        JsEngine.tabDestroy(tab);
    }

    // PageScripts.fetch + run with a map standing in for the network: order, a failed
    // load noted in sequence, an error with file:line, then the load events.
    private static void pageScriptsWithMapLoader(long process) {
        java.util.Map<String, String> served = new java.util.HashMap<>();
        served.put("https://s.example/js/a.js", "console.log('a.js'); order.push('a');");
        served.put("https://s.example/js/d.js", "console.log('d.js deferred'); order.push('d');");
        served.put("https://s.example/js/bad.js", "\nthrow new Error('bad');");
        Page page = Page.fromHtml("https://s.example/index.html",
            "<base href=/js/><script>var order = ['inline1'];</script><script src=d.js defer></script><script src=a.js></script>"
                + "<script src=bad.js></script><script src=gone.js></script><script src='javascript:alert(1)'></script>"
                + "<script>order.push('inline2'); document.addEventListener('DOMContentLoaded', function () { console.log('DCL ' + order.join()); });"
                + "addEventListener('load', function () { console.log('load'); });</script>");
        Dom.parsePage(page);
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), url -> {
            String body = served.get(url);
            if (body == null) {
                throw new java.io.IOException("404 " + url);
            }
            return body;
        });
        long tab = JsEngine.tabCreate(process);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        PageScripts.run(tab, page.scripts);
        String console = JsEngine.takeConsole(tab);
        String expected = "a.js\n"
            + "Uncaught Error: bad\n    at <eval> (https://s.example/js/bad.js:2:11)\n"
            + "[script not loaded: https://s.example/js/gone.js: IOException: 404 https://s.example/js/gone.js]\n"
            + "[script not loaded: javascript:alert(1): not an http(s) URL]\n"
            + "d.js deferred\n"
            + "DCL inline1,a,inline2,d\n"
            + "load\n";
        check(expected.equals(console), "page_scripts_order_failures_and_load_events", console);
        JsEngine.tabDestroy(tab);
    }

    // A tap through JNI on a laid-out page, and a timer tick.
    private static void tapsAndTimers(long process) {
        long tab = JsEngine.tabCreate(process);
        Page page = Page.fromHtml("https://t.example/", "<p><a href=/go id=a>go somewhere</a></p><p id=b>plain text here</p>");
        Dom.parsePage(page);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 400));
        float linkX = 0;
        float linkY = 0;
        float plainX = 0;
        float plainY = 0;
        for (int index = 0; index < list.count; index++) {
            if ("go somewhere".equals(list.texts[index])) {
                linkX = list.x[index] + 2;
                linkY = list.y[index] - 4;
            }
            if ("plain text here".equals(list.texts[index])) {
                plainX = list.x[index] + 2;
                plainY = list.y[index] - 4;
            }
        }
        JsEngine.Click follow = JsEngine.click(tab, 400, linkX, linkY);
        check(follow.outcome == JsEngine.CLICK_FOLLOW && "/go".equals(follow.href), "jni_tap_link_follows", follow.outcome + " " + follow.href);
        JsEngine.Click plain = JsEngine.click(tab, 400, plainX, plainY);
        check(plain.outcome == JsEngine.CLICK_HANDLED && plain.href == null, "jni_tap_plain_handled", plain.outcome);
        JsEngine.Click nothing = JsEngine.click(tab, 400, 200, 9000);
        check(nothing.outcome == JsEngine.CLICK_HIT_NOTHING, "jni_tap_nothing", nothing.outcome);
        JsEngine.evaluate(tab, "document.getElementById('a').addEventListener('click', function (e) { e.preventDefault(); console.log('clicked ' + e.target.id); })", "<console>");
        JsEngine.Click prevented = JsEngine.click(tab, 400, linkX, linkY);
        check(prevented.outcome == JsEngine.CLICK_HANDLED && "clicked a\n".equals(JsEngine.takeConsole(tab)), "jni_tap_prevented", prevented.outcome);
        JsEngine.evaluate(tab, "setTimeout(function () { console.log('tick'); }, 0); setTimeout(function () {}, 60000)", "<console>");
        long next = JsEngine.tabRunTimers(tab);
        check("tick\n".equals(JsEngine.takeConsole(tab)) && next > 50000 && next <= 60000, "jni_timers_run_and_next_delay", next);
        JsEngine.tabDestroy(tab);
    }

    public static void main(String[] arguments) {
        long process = JsEngine.processCreate();
        check(process != 0, "jni_process_create", null);
        long first = JsEngine.tabCreate(process);
        long second = JsEngine.tabCreate(process);
        check(first != 0 && second != 0 && first != second, "jni_tab_create", first + " " + second);

        JsEngine.Result sum = JsEngine.evaluate(first, "1+2", "<console>");
        check(!sum.isException && "3".equals(sum.text), "jni_evaluate_1_plus_2", sum.text);
        JsEngine.Result thrown = JsEngine.evaluate(first, "null.x", "<console>");
        check(thrown.isException && thrown.text.startsWith("TypeError"), "jni_exception_flag", thrown.text);
        JsEngine.Result unicode = JsEngine.evaluate(first, "'çö 😀'.length", "<console>");
        check(!unicode.isException && "5".equals(unicode.text), "jni_utf8_source_with_emoji", unicode.text);
        JsEngine.Result unicodeBack = JsEngine.evaluate(first, "'😀' + 'x'", "<console>");
        check("😀x".equals(unicodeBack.text), "jni_utf8_result_with_emoji", unicodeBack.text);
        JsEngine.Result nul = JsEngine.evaluate(first, "'a\\0b'", "<console>");
        check("a\u0000b".equals(nul.text), "jni_embedded_nul_survives", nul.text);

        check("".equals(JsEngine.takeConsole(first)), "jni_console_empty", null);
        JsEngine.evaluate(first, "console.log('from first', '😀')", "<console>");
        JsEngine.evaluate(second, "console.log('from second')", "<console>");
        check("from first 😀\n".equals(JsEngine.takeConsole(first)), "jni_console_first", null);
        check("from second\n".equals(JsEngine.takeConsole(second)), "jni_console_second", null);

        JsEngine.evaluate(first, "var onlyHere = 1", "<console>");
        JsEngine.Result isolated = JsEngine.evaluate(second, "typeof onlyHere", "<console>");
        check("undefined".equals(isolated.text), "jni_tabs_isolated", isolated.text);

        JsEngine.tabDestroy(first);
        JsEngine.tabDestroy(second);
        pageLifetime(process);
        pageScriptsWithMapLoader(process);
        tapsAndTimers(process);

        JsEngine.processDestroy(process);
        check(true, "jni_destroy_no_crash", null);

        Page page = Page.load("https://example.com");
        if (page.error != null && (page.error.contains("UnknownHost") || page.error.contains("Connect"))) {
            skipped++;
            System.out.println("SKIP network_example_com: " + page.error);
        } else {
            // The live page (2026-10-18) has no <h1>: title "Example Domain", one <p>, and an
            // external <script src=/s.js> that must not count as inline. Parsed by the C
            // parser through Dom, as the shell does it.
            if (page.error == null) {
                Dom.parsePage(page);
            }
            check(page.error == null && page.status == 200 && page.documentHandle != 0 && "Example Domain".equals(page.title)
                && page.html.contains("This domain is for use") && page.scripts.size() == 1 && page.scripts.get(0).external,
                "network_example_com", page.status + " " + page.error + " " + page.title + " " + page.scripts.size());
            if (page.documentHandle != 0) {
                Dom.destroy(page.documentHandle);
            }
        }
        System.out.println("passed " + passed + " failed " + failed + " skipped " + skipped);
        System.exit(failed == 0 ? 0 : 1);
    }
}
