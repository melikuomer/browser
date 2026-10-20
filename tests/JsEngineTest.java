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

    // Module scripts through the shell's path (milestone 8, G1): PageScripts marks them,
    // runs them after the classic ones, and their imports come back through JNI to
    // JsEngine.loadModule on this thread.
    private static void moduleScriptsWithMapLoader(long process) {
        java.util.Map<String, String> served = new java.util.HashMap<>();
        served.put("https://m.example/app/main.mjs", "import { dep } from './lib/dep.mjs'; console.log('main ' + dep + ' ' + import.meta.url);");
        served.put("https://m.example/app/lib/dep.mjs", "export const dep = 'dep'; console.log('dep evaluated');");
        java.util.List<String> fetched = new java.util.ArrayList<>();
        JsEngine.moduleLoader = url -> {
            fetched.add(url);
            String body = served.get(url);
            if (body == null) {
                throw new java.io.IOException("404 " + url);
            }
            return body;
        };
        check(JsEngine.processSetModuleLoader(process), "jni_module_loader_installed", null);
        Page page = Page.fromHtml("https://m.example/app/index.html#top",
            "<script type=module src=main.mjs></script>"
                + "<script type=module>import { dep } from './lib/dep.mjs'; console.log('inline ' + dep + ' ' + import.meta.url);"
                + " import('./lib/gone.mjs').catch(function (error) { console.log('dynamic failed ' + error.message); });</script>"
                + "<script nomodule>console.log('nomodule must not run');</script>"
                + "<script>console.log('classic first');</script>");
        Dom.parsePage(page);
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), url -> {
            fetched.add(url);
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
        String expected = "classic first\n"
            + "dep evaluated\n"
            + "main dep https://m.example/app/main.mjs\n"
            + "inline dep https://m.example/app/index.html#inline-module-2\n"
            + "dynamic failed Failed to fetch module https://m.example/app/lib/gone.mjs\n";
        check(expected.equals(console), "jni_module_scripts_order_and_imports", console);
        check(java.util.Collections.frequency(fetched, "https://m.example/app/lib/dep.mjs") == 1, "jni_module_fetched_once", fetched);
        JsEngine.tabDestroy(tab);
    }

    // Parsed <script src>: load after it ran, error when it could not be fetched (m10).
    private static void scriptElementEvents(long process) {
        Page page = Page.fromHtml("https://s.example/",
            "<script>var log = []; function seen(e) { log.push(e.type + ':' + e.target.id); }"
                + " document.addEventListener('load', seen, true); document.addEventListener('error', seen, true);</script>"
                + "<script id=good src=good.js></script><script id=bad src=bad.js></script>"
                + "<script>console.log(log.join())</script>");
        Dom.parsePage(page);
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), url -> {
            if (url.endsWith("good.js")) {
                return "log.push('ran')";
            }
            throw new java.io.IOException("404 " + url);
        });
        long tab = JsEngine.tabCreate(process);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        PageScripts.run(tab, page.scripts);
        String console = JsEngine.takeConsole(tab);
        check(console.contains("ran,load:good,error:bad"), "jni_parsed_script_load_and_error_events", console);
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

    // The form natives end to end on the google.com fixture: tap the field, the mirror
    // sends "merhaba dünya" as a Java String (UTF-16), Enter, take the submission, build
    // the URL the shell navigates to.
    private static void forms(long process, String fixtures) {
        long tab = JsEngine.tabCreate(process);
        String html;
        try {
            html = new String(java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(fixtures, "google-home-tr.html")),
                    java.nio.charset.StandardCharsets.UTF_8);
        } catch (java.io.IOException missing) {
            check(false, "jni_forms_fixture", missing);
            return;
        }
        Page page = Page.fromHtml("https://www.google.com/", html);
        Dom.parsePage(page);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        JsEngine.FormState before = JsEngine.formState(tab);
        check(before.focused == -1 && before.openSelect == -1 && !before.hasSubmission, "jni_form_state_initial", before.focused);
        JsEngine.evaluate(tab, "document.getElementById('mib').focus()", "<test>");
        JsEngine.FormState focused = JsEngine.formState(tab);
        check(focused.focused >= 0 && focused.focusedKind == JsEngine.KIND_TEXT && focused.focusGeneration != before.focusGeneration,
                "jni_form_state_focused", focused.focusedKind);
        JsEngine.Field field = JsEngine.focusedField(tab);
        check(field != null && field.value.isEmpty() && field.maxLength == 2048 && field.hint == JsEngine.FIELD_HINT_TEXT, "jni_focused_field",
                field == null ? null : field.maxLength);
        boolean changed = JsEngine.tabEdit(tab, "merhaba dünya", 13, -1, -1);
        JsEngine.Field typed = JsEngine.focusedField(tab);
        check(changed && typed != null && "merhaba dünya".equals(typed.value) && typed.caret == 13, "jni_edit_utf16_round_trip",
                typed == null ? null : typed.value + " " + typed.caret);
        float[] box = JsEngine.tabFocusBox(tab, 412);
        check(box != null && box[2] > 100 && box[3] > 10, "jni_focus_box", box == null ? null : java.util.Arrays.toString(box));
        JsEngine.tabEnter(tab);
        JsEngine.FormState submitted = JsEngine.formState(tab);
        JsEngine.Submission submission = JsEngine.takeSubmission(tab);
        String url = submission == null ? null : Page.submissionUrl(page.baseUrl(), submission.action, submission.encoded, submission.isPost);
        check(submitted.hasSubmission && url != null && url.startsWith("https://www.google.com/search?q=merhaba+d%C3%BCnya&btnG=&source=hp&sca_esv="),
                "jni_enter_submits_google_search", url);
        check(JsEngine.takeSubmission(tab) == null, "jni_submission_taken_once", null);
        Page select = Page.fromHtml("https://t.example/", "<select id=s><option>bir<option disabled>iki<option selected>üç</select>");
        Dom.parsePage(select);
        JsEngine.tabNavigate(tab, select.documentHandle, select.finalUrl);
        JsEngine.Result index = JsEngine.evaluate(tab, "1", "<test>");
        DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 400));
        float selectX = -1;
        float selectY = -1;
        for (int item = 0; item < list.count; item++) {
            if ("üç".equals(list.texts[item])) {
                selectX = list.x[item] + 2;
                selectY = list.y[item] - 4;
            }
        }
        JsEngine.click(tab, 400, selectX, selectY);
        JsEngine.FormState opened = JsEngine.formState(tab);
        JsEngine.Options options = opened.openSelect >= 0 ? JsEngine.selectOptions(tab, opened.openSelect) : null;
        check(options != null && options.selected == 2 && options.labels.length == 3 && "üç".equals(options.labels[2]) && options.disabled[1]
                && !options.disabled[0], "jni_select_options", options == null ? null : options.selected);
        JsEngine.tabChooseOption(tab, opened.openSelect, 0);
        JsEngine.Result value = JsEngine.evaluate(tab, "document.getElementById('s').value", "<test>");
        check(!index.isException && "bir".equals(value.text), "jni_choose_option", value.text);
        JsEngine.tabDestroy(tab);
    }

    // Web globals through the real JNI natives: prelude from src/js, the environment JSON,
    // a location change and a rAF frame coming back as requests.
    private static void webGlobals(String fixtures) throws java.io.IOException {
        long process = JsEngine.processCreate();
        byte[] prelude = java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(fixtures, "..", "..", "src", "js", "prelude.js"));
        check(JsEngine.processSetPrelude(process, prelude), "jni_prelude_compiles", null);
        for (String module : JsEngine.PRELUDE_MODULES) {
            byte[] source = java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(fixtures, "..", "..", "src", "js", module + ".js"));
            check(JsEngine.processAddModule(process, module, source), "jni_module_" + module, null);
        }
        JsEngine.setEnvironment(process, "{\"userAgent\":\"" + Page.userAgent + "\",\"languages\":[\"tr-TR\",\"tr\"],\"platform\":\"Linux aarch64\","
                + "\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,\"screenWidth\":412,\"screenHeight\":915,"
                + "\"devicePixelRatio\":2.625}");
        long tab = JsEngine.tabCreate(process);
        Page page = Page.fromHtml("https://duckduckgo.com/?q=a", "<p>x</p>");
        Dom.parsePage(page);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        JsEngine.Result agent = JsEngine.evaluate(tab, "navigator.userAgent === '" + Page.userAgent + "' && new URLSearchParams(location.search).get('q')", "<test>");
        check("a".equals(agent.text), "jni_navigator_and_location", agent.text);
        JsEngine.evaluate(tab, "requestAnimationFrame(function(){ window.ran = 1; }); location.assign('/next')", "<test>");
        JsEngine.Requests requests = JsEngine.takeRequests(tab);
        check(requests != null && "https://duckduckgo.com/next".equals(requests.navigateUrl) && requests.wantsFrame, "jni_requests",
                requests == null ? null : requests.navigateUrl);
        boolean more = JsEngine.tabRunFrame(tab, 400, 16);
        JsEngine.Result ran = JsEngine.evaluate(tab, "window.ran", "<test>");
        check(!more && "1".equals(ran.text), "jni_run_frame", ran.text);
        JsEngine.tabDestroy(tab);
        JsEngine.processDestroy(process);
    }

    public static void main(String[] arguments) {
        // m7.3: tabTakeNet's packing (js_seam.h js_tab_take_net_requests).
        {
            byte[] packed = java.nio.ByteBuffer.allocate(4 + 8 + 16 + 3 + 5 + 0 + 2).order(java.nio.ByteOrder.LITTLE_ENDIAN).putInt(1).putInt(7).putInt(1)
                    .putInt(3).put("GET".getBytes()).putInt(5).put("https".getBytes()).putInt(0).putInt(2).put("ab".getBytes()).array();
            java.util.List<JsEngine.NetRequest> unpacked = JsEngine.unpackNet(packed);
            check(unpacked.size() == 1 && unpacked.get(0).id == 7 && unpacked.get(0).credentials && unpacked.get(0).url.equals("https")
                    && unpacked.get(0).body.length == 2, "net_requests_unpacked", unpacked.size());
        }

        long process = JsEngine.processCreate();
        check(process != 0, "jni_process_create", null);
        long first = JsEngine.tabCreate(process);
        long second = JsEngine.tabCreate(process);
        check(first != 0 && second != 0 && first != second, "jni_tab_create", first + " " + second);

        // Milestone 6 seam: decodes on a network thread hand back a handle, -1 for the
        // platform decoder's formats, 0 for garbage; cookies through the same process.
        try {
            byte[] png = java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(arguments[0], "images", "quad.png"));
            long decoded = JsEngine.imageDecode(png, 20, 0);
            check(decoded > 0, "jni_image_decode_png", decoded);
            JsEngine.imageDecodedFree(decoded);
            byte[] webp = "RIFF\0\0\0\0WEBPVP8 ".getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            check(JsEngine.imageDecode(webp, 0, 0) == -1, "jni_image_webp_goes_to_platform", null);
            // Unknown bytes go to the platform decoder (which may know them); a corrupt PNG is ours.
            check(JsEngine.imageDecode(new byte[] {1, 2, 3, 4, 5, 6, 7, 8}, 0, 0) == -1, "jni_image_unknown_to_platform", null);
            check(JsEngine.imageDecode(java.util.Arrays.copyOf(png, 60), 0, 0) == 0, "jni_image_truncated_png_broken", null);
        } catch (java.io.IOException missing) {
            check(false, "jni_image_fixture", missing);
        }
        check(JsEngine.cookieStore(process, "https://example.com/", null, "jni=1; Max-Age=60")
            && "jni=1".equals(JsEngine.cookieHeader(process, "https://example.com/", null, 0))
            && JsEngine.cookieHeader(process, "https://example.com/", "https://other.example/", 0) == null, "jni_cookies", null);
        byte[] saved = JsEngine.cookieSave(process);
        JsEngine.cookieClear(process);
        check(JsEngine.cookieHeader(process, "https://example.com/", null, 0) == null && JsEngine.cookieLoad(process, saved)
            && "jni=1".equals(JsEngine.cookieHeader(process, "https://example.com/", null, 0)), "jni_cookie_save_load", null);
        JsEngine.cookieClear(process);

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
        moduleScriptsWithMapLoader(process);
        scriptElementEvents(process);
        tapsAndTimers(process);
        forms(process, arguments.length > 0 ? arguments[0] : "tests/fixtures");
        try {
            webGlobals(arguments.length > 0 ? arguments[0] : "tests/fixtures");
        } catch (java.io.IOException missing) {
            check(false, "jni_prelude_file", missing);
        }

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
