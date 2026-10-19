package dev.meliksah.browser;

// Host test for Page's URL rules and the shell-written message pages (plain JDK, no
// Android, no native code). Run by tests/run.sh; prints "passed N failed N skipped N".
public final class PageTest {
    private static int passed;
    private static int failed;

    private static void check(boolean condition, String name, Object detail) {
        if (condition) {
            passed++;
            System.out.println("PASS " + name);
        } else {
            failed++;
            System.out.println("FAIL " + name + ": " + detail);
        }
    }

    private static void resolves(String name, String base, String href, String expected) {
        String got = Page.resolveLink(base, href);
        check(expected == null ? got == null : expected.equals(got), name, got);
    }

    // m7.1 (INBOX 22:55): a Chrome-shaped UA and Accept-Language from the locale list.
    private static void testUserAgentAndLanguages() {
        String agent = Page.chromeUserAgent("16", "SM-S721B");
        check(agent.equals("Mozilla/5.0 (Linux; Android 16; SM-S721B) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" + Page.CHROME_MAJOR
            + ".0.0.0 Mobile Safari/537.36"), "chrome_shaped_user_agent", agent);
        check(Page.chromeUserAgent("16", "Odd; Model)").contains("Android 16; Odd  Model) AppleWebKit"), "user_agent_model_cannot_break_parentheses",
            Page.chromeUserAgent("16", "Odd; Model)"));
        String languages = Page.acceptLanguageFrom(java.util.Arrays.asList("tr-TR", "tr", "en-US", "en"));
        check(languages.equals("tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7"), "accept_language_from_locales", languages);
        check(Page.acceptLanguageFrom(java.util.Arrays.asList("en-US", "en")).equals("en-US,en;q=0.9"), "accept_language_en_us",
            Page.acceptLanguageFrom(java.util.Arrays.asList("en-US", "en")));
        check(Page.acceptLanguageFrom(new java.util.ArrayList<>()).equals("en-US,en;q=0.9"), "accept_language_empty_list_default", null);
        check(!Page.userAgent.contains("dev.meliksah"), "no_unknown_browser_token", Page.userAgent);
    }

    // m7.2 (INBOX 23:15): sheets and scripts fetched in parallel, a repeated sheet once and
    // handed over at its last position, scripts kept in document order. A local server
    // answers each request after 300 ms; one at a time, three would take 900 ms.
    private static void testParallelFetches() throws Exception {
        java.util.Map<String, java.util.concurrent.atomic.AtomicInteger> hits = new java.util.concurrent.ConcurrentHashMap<>();
        com.sun.net.httpserver.HttpServer server = com.sun.net.httpserver.HttpServer.create(new java.net.InetSocketAddress("127.0.0.1", 0), 16);
        server.setExecutor(java.util.concurrent.Executors.newFixedThreadPool(8));
        server.createContext("/", exchange -> {
            String path = exchange.getRequestURI().getPath();
            hits.computeIfAbsent(path, key -> new java.util.concurrent.atomic.AtomicInteger()).incrementAndGet();
            try {
                Thread.sleep(path.equals("/s1.js") ? 450 : 300);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
            byte[] body = ("/* " + path + " */").getBytes(java.nio.charset.StandardCharsets.UTF_8);
            exchange.sendResponseHeaders(200, body.length);
            exchange.getResponseBody().write(body);
            exchange.close();
        });
        server.start();
        try {
            String base = "http://127.0.0.1:" + server.getAddress().getPort() + "/";
            Page page = Page.fromHtml(base, "");
            page.stylesheetHrefs.add("a.css");
            page.stylesheetHrefs.add("b.css");
            page.stylesheetHrefs.add("a.css");
            page.stylesheetHrefs.add("c.css");
            long start = System.nanoTime();
            page.fetchStylesheets(new java.util.ArrayList<>());
            long sheetsMs = (System.nanoTime() - start) / 1000000;
            String handed = "";
            for (byte[] sheet : page.stylesheets) {
                handed += (sheet == null ? "-" : new String(sheet, java.nio.charset.StandardCharsets.UTF_8)) + " ";
            }
            check(hits.get("/a.css").get() == 1 && hits.get("/b.css").get() == 1, "repeated_sheet_fetched_once", hits);
            check(handed.equals("- /* /b.css */ /* /a.css */ /* /c.css */ "), "repeated_sheet_at_last_position", handed);
            check(sheetsMs < 800, "sheets_fetched_in_parallel", sheetsMs + " ms for 3 x 300 ms");
            java.util.List<PageScripts.Script> scripts = new java.util.ArrayList<>();
            scripts.add(new PageScripts.Script(true, false, false, "s1.js"));
            scripts.add(new PageScripts.Script(false, false, false, "inline()"));
            scripts.add(new PageScripts.Script(true, false, false, "s2.js"));
            scripts.add(new PageScripts.Script(true, false, false, "s3.js"));
            start = System.nanoTime();
            PageScripts.fetch(scripts, base, base, Page::fetchScript);
            long scriptsMs = (System.nanoTime() - start) / 1000000;
            String order = "";
            for (PageScripts.Script script : scripts) {
                order += script.source + " ";
            }
            check(order.equals("/* /s1.js */ inline() /* /s2.js */ /* /s3.js */ "), "scripts_keep_document_order", order);
            check(scriptsMs < 900, "scripts_fetched_in_parallel", scriptsMs + " ms for 450 + 2 x 300 ms");
        } finally {
            server.stop(0);
        }
    }

    // m7.1 leftover (INBOX 23:05-2, the 400 on Kagi's "Sign in with Google"): the redirect
    // chain's Location headers carry raw spaces ("scope=openid email profile ..."). Browsers
    // percent-encode them; sent raw, the request line is malformed and nginx/Google answer 400.
    private static void testRedirectWithSpaces() throws Exception {
        com.sun.net.httpserver.HttpServer server = com.sun.net.httpserver.HttpServer.create(new java.net.InetSocketAddress("127.0.0.1", 0), 4);
        server.createContext("/", exchange -> {
            String raw = exchange.getRequestURI().getRawPath() + "?" + exchange.getRequestURI().getRawQuery();
            if (exchange.getRequestURI().getPath().equals("/start")) {
                exchange.getResponseHeaders().add("Location", "/next?scope=openid email profile&x=|{}");
                exchange.sendResponseHeaders(302, -1);
            } else {
                byte[] body = raw.getBytes(java.nio.charset.StandardCharsets.UTF_8);
                exchange.sendResponseHeaders(200, body.length);
                exchange.getResponseBody().write(body);
            }
            exchange.close();
        });
        server.start();
        try {
            String base = "http://127.0.0.1:" + server.getAddress().getPort();
            Page page = Page.load(base + "/start");
            check(page.status == 200 && page.html.equals("/next?scope=openid%20email%20profile&x=%7C%7B%7D"), "redirect_location_percent_encoded",
                    page.status + " " + page.html + " " + page.error);
            // INBOX 23:05-1: google.com/sorry answers 429 with the CAPTCHA page as its body. The
            // load keeps status and body (MainActivity shows it and logs one http-status entry).
            server.createContext("/sorry", exchange -> {
                byte[] body = "<p>unusual traffic</p>".getBytes(java.nio.charset.StandardCharsets.UTF_8);
                exchange.sendResponseHeaders(429, body.length);
                exchange.getResponseBody().write(body);
                exchange.close();
            });
            Page sorry = Page.load(base + "/sorry/index?continue=x");
            check(sorry.status == 429 && sorry.error == null && sorry.html.contains("unusual traffic"), "status_429_keeps_page", sorry.status + " " + sorry.error);
            // m7.1 leftover (INBOX 23:05-5): m.facebook.com answers 400 to a navigation without
            // Chrome's Sec-Fetch-* headers (curl: Chrome UA alone 400, with them 302).
            server.createContext("/headers", exchange -> {
                com.sun.net.httpserver.Headers headers = exchange.getRequestHeaders();
                byte[] body = (headers.getFirst("Sec-Fetch-Dest") + " " + headers.getFirst("Sec-Fetch-Mode") + " " + headers.getFirst("Sec-Fetch-Site") + " "
                        + headers.getFirst("Sec-Fetch-User")).getBytes(java.nio.charset.StandardCharsets.UTF_8);
                exchange.sendResponseHeaders(200, body.length);
                exchange.getResponseBody().write(body);
                exchange.close();
            });
            Page navigation = Page.load(base + "/headers");
            check("document navigate none ?1".equals(navigation.html), "navigation_sec_fetch_headers", navigation.html);
            String script = Page.fetchScript(base + "/headers", base + "/page");
            check("script no-cors same-origin null".equals(script), "script_sec_fetch_headers", script);
            String crossSite = Page.fetchScript(base + "/headers", "https://example.org/");
            check("script no-cors cross-site null".equals(crossSite), "cross_site_script_sec_fetch_headers", crossSite);
            // #40 (4): a page's fetch()/XMLHttpRequest through Page.fetchForScript.
            server.createContext("/echo", exchange -> {
                byte[] sent = exchange.getRequestBody().readAllBytes();
                com.sun.net.httpserver.Headers request = exchange.getRequestHeaders();
                byte[] answer = (exchange.getRequestMethod() + " " + request.getFirst("X-Custom") + " " + request.getFirst("Sec-Fetch-Mode") + " "
                        + new String(sent, java.nio.charset.StandardCharsets.UTF_8)).getBytes(java.nio.charset.StandardCharsets.UTF_8);
                exchange.getResponseHeaders().add("X-Answer", "yes");
                exchange.sendResponseHeaders(200, answer.length);
                exchange.getResponseBody().write(answer);
                exchange.close();
            });
            Page scripted = Page.fetchForScript("put", base + "/echo", "x-custom: 1\ncookie: no\n", "{}".getBytes(java.nio.charset.StandardCharsets.UTF_8), base + "/",
                    true);
            check(scripted.status == 200 && "PUT 1 cors {}".equals(new String(scripted.scriptBody, java.nio.charset.StandardCharsets.UTF_8))
                    && scripted.responseHeaders.contains("x-answer: yes\n"), "fetch_for_script", scripted.responseHeaders);
            page = Page.load(base + "/typed path?q=a b");
            check(page.status == 200 && page.html.equals("/typed%20path?q=a%20b"), "request_url_percent_encoded", page.status + " " + page.html + " " + page.error);
        } finally {
            server.stop(0);
        }
    }

    // #40 (5): the custom search template may hold a token; an exported log never shows it.
    private static void testCustomSearchRedaction() {
        String template = "https://kagi.com/search?token=SECRET&q=%s";
        String text = ErrorReport.format(new java.util.LinkedHashMap<>(), java.util.Arrays.asList("2026 [custom search]"),
                "... js-uncaught https://kagi.com/search?token=SECRET&q=hello https://kagi.com/asset/k.js:1:2 | x\n", null, null);
        String redacted = ErrorReport.redact(text, template);
        check(!redacted.contains("SECRET") && redacted.contains("[custom search] https://kagi.com/asset/k.js:1:2"), "export_redacts_custom_search", redacted);
        check(ErrorReport.redact(text, "").equals(text), "export_without_template_unchanged", null);
    }

    public static void main(String[] arguments) throws Exception {
        testCustomSearchRedaction();
        testUserAgentAndLanguages();
        testRedirectWithSpaces();
        testParallelFetches();
        check("https://example.com".equals(Page.normalizeTypedUrl("example.com")), "url_bare_host_gets_https", Page.normalizeTypedUrl("example.com"));
        check("https://example.com/a?b=c".equals(Page.normalizeTypedUrl("  example.com/a?b=c ")), "url_bare_host_with_path", Page.normalizeTypedUrl("example.com/a?b=c"));
        check("http://example.com".equals(Page.normalizeTypedUrl("http://example.com")), "url_explicit_http_kept", null);
        check(Page.normalizeTypedUrl("") == null, "url_empty_rejected", null);
        check(Page.normalizeTypedUrl("ftp://example.com") == null, "url_other_scheme_rejected", null);
        // No "://", so it becomes https://javascript:alert(1), whose port is not a number.
        check(Page.normalizeTypedUrl("javascript:alert(1)") == null, "url_javascript_scheme_rejected", Page.normalizeTypedUrl("javascript:alert(1)"));

        String page = "https://example.com/docs/guide/intro.html?x=1";
        resolves("link_relative_file", page, "next.html", "https://example.com/docs/guide/next.html");
        resolves("link_parent_directory", page, "../api/", "https://example.com/docs/api/");
        resolves("link_root_relative", page, "/about", "https://example.com/about");
        resolves("link_protocol_relative", page, "//cdn.example.org/a", "https://cdn.example.org/a");
        resolves("link_absolute_other_host", page, "http://other.test/b", "http://other.test/b");
        resolves("link_query_only", page, "?page=2", "https://example.com/docs/guide/intro.html?page=2");
        resolves("link_whitespace_and_newlines_stripped", page, "  \n /a\tb \n", "https://example.com/ab");
        resolves("link_javascript_rejected", page, "javascript:alert(1)", null);
        resolves("link_mailto_rejected", page, "mailto:someone@example.com", null);
        resolves("link_data_rejected", page, "data:text/html,hi", null);
        resolves("link_garbage_port_rejected", page, "http://host:notaport/", null);

        // <base href> is itself relative to the page; links then resolve against it.
        Page withBase = Page.fromHtml(page, "");
        withBase.baseHref = "/static/v2/";
        check("https://example.com/static/v2/".equals(withBase.baseUrl()), "base_href_resolved_against_page", withBase.baseUrl());
        resolves("link_against_base", withBase.baseUrl(), "img/a.html", "https://example.com/static/v2/img/a.html");
        Page badBase = Page.fromHtml(page, "");
        badBase.baseHref = "javascript:void(0)";
        check(page.equals(badBase.baseUrl()), "bad_base_href_falls_back_to_page", badBase.baseUrl());
        Page noBase = Page.fromHtml(page, "");
        check(page.equals(noBase.baseUrl()), "no_base_href_is_page_url", noBase.baseUrl());

        Page message = Page.message("https://x/", "Could not <load>", "a & b\nline two");
        check(message.html.contains("<title>Could not &lt;load&gt;</title>") && message.html.contains("a &amp; b<br>line two"),
            "message_page_escaped", message.html);
        check("&lt;script&gt;&quot;&amp;".equals(Page.escapeHtml("<script>\"&")), "escape_html", Page.escapeHtml("<script>\"&"));

        forms();
        console();
        errorReport();
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }

    private static void same(String name, String got, String expected) {
        check(expected == null ? got == null : expected.equals(got), name, got);
    }

    // Milestone 5: submission URLs, search, and the URL bar's address-or-search rule.
    private static void forms() {
        String page = "https://www.google.com/webhp?hl=tr#frag";
        same("submit_get_replaces_query_and_fragment", Page.submissionUrl(page, "/search?old=1#x", "q=merhaba+d%C3%BCnya", false),
                "https://www.google.com/search?q=merhaba+d%C3%BCnya");
        same("submit_get_empty_action_is_document", Page.submissionUrl(page, "", "a=1", false), "https://www.google.com/webhp?a=1");
        same("submit_get_relative_action", Page.submissionUrl("https://e.test/a/b.html", "c.php", "x=", false), "https://e.test/a/c.php?x=");
        same("submit_get_empty_entries", Page.submissionUrl("https://e.test/", "/s", "", false), "https://e.test/s?");
        same("submit_post_keeps_url", Page.submissionUrl("https://e.test/a", "/post?id=3", "a=1", true), "https://e.test/post?id=3");
        same("submit_javascript_action_refused", Page.submissionUrl("https://e.test/", "javascript:alert(1)", "a=1", false), null);
        same("submit_query_only_action", Page.submissionUrl("https://e.test/a/b.html?z=9", "?p=1", "q=2", false), "https://e.test/a/b.html?q=2");

        same("urlencode_matches_c_rules", Page.urlEncode("a b+c&d=e%f*-._~!'()/?#ü"), "a+b%2Bc%26d%3De%25f*-._%7E%21%27%28%29%2F%3F%23%C3%BC");
        same("urlencode_turkish", Page.urlEncode("ığüşöçİĞÜŞÖÇ"), "%C4%B1%C4%9F%C3%BC%C5%9F%C3%B6%C3%A7%C4%B0%C4%9E%C3%9C%C5%9E%C3%96%C3%87");
        same("urlencode_emoji", Page.urlEncode("😀"), "%F0%9F%98%80");

        same("search_google", Page.typedToUrl("merhaba dünya", Session.SEARCH_GOOGLE), "https://www.google.com/search?q=merhaba+d%C3%BCnya");
        same("search_duckduckgo", Page.typedToUrl("merhaba dünya", Session.SEARCH_DUCKDUCKGO), "https://html.duckduckgo.com/html/?q=merhaba+d%C3%BCnya");
        same("search_single_word", Page.typedToUrl("istanbul", Session.SEARCH_GOOGLE), "https://www.google.com/search?q=istanbul");
        same("search_decimal_number", Page.typedToUrl("1.5", Session.SEARCH_GOOGLE), "https://www.google.com/search?q=1.5");
        same("search_question_with_dot", Page.typedToUrl("what is node.js", Session.SEARCH_GOOGLE), "https://www.google.com/search?q=what+is+node.js");
        same("search_javascript_text", Page.typedToUrl("javascript:alert(1)", Session.SEARCH_GOOGLE), "https://www.google.com/search?q=javascript%3Aalert%281%29");
        same("address_bare_host", Page.typedToUrl("example.com", Session.SEARCH_GOOGLE), "https://example.com");
        same("address_with_path", Page.typedToUrl(" example.com/a?b=c ", Session.SEARCH_GOOGLE), "https://example.com/a?b=c");
        same("address_scheme", Page.typedToUrl("http://x", Session.SEARCH_GOOGLE), "http://x");
        same("address_localhost_port", Page.typedToUrl("localhost:8080/a", Session.SEARCH_GOOGLE), "https://localhost:8080/a");
        same("address_ipv4", Page.typedToUrl("192.168.1.1", Session.SEARCH_GOOGLE), "https://192.168.1.1");
        same("address_turkish_tld_host", Page.typedToUrl("www.sahibinden.com.tr", Session.SEARCH_GOOGLE), "https://www.sahibinden.com.tr");
        same("typed_empty", Page.typedToUrl("   ", Session.SEARCH_GOOGLE), null);
    }

    // Tab console: repeats collapse to "(xN)", a form-feed line clears.
    private static void console() {
        Tab tab = new Tab(1);
        tab.appendConsole("a\nb\nb\nb\nc\n");
        same("console_collapses_repeats", tab.console.toString(), "a\nb (x3)\nc\n");
        tab.appendConsole("c\n");
        tab.appendConsole("c\n");
        same("console_collapses_across_appends", tab.console.toString(), "a\nb (x3)\nc (x3)\n");
        tab.appendConsole("before\n\f\nafter\n");
        same("console_form_feed_clears", tab.console.toString(), "after\n");
        tab.appendConsole("after\n");
        same("console_repeat_after_clear", tab.console.toString(), "after (x2)\n");
        tab.clearConsole();
        tab.appendConsole("x");
        tab.appendConsole("x\n");
        same("console_partial_line_not_collapsed", tab.console.toString(), "xx\n");
    }

    // The exported error log's text (ErrorReport): header, navigations, ring, crash file.
    private static void errorReport() {
        java.util.Map<String, String> info = new java.util.LinkedHashMap<>();
        info.put("app", "0.5.2-m5.2 (versionCode 7)");
        info.put("apk sha256", "abc");
        String text = ErrorReport.format(info, java.util.Arrays.asList("2026-10-18 20:00:00 https://a.test/"),
                "2026-10-18T17:00:00.000Z +5 tab 1 js-uncaught https://a.test/ x.js:1:2 | TypeError: boom\n", "crash-1-11.log",
                "native crash: signal 11\nline");
        same("error_report_format", text, "dev.meliksah.browser error log\napp: 0.5.2-m5.2 (versionCode 7)\napk sha256: abc\n\n"
                + "last navigations (oldest first, up to 20):\n  2026-10-18 20:00:00 https://a.test/\n\n"
                + "errors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n"
                + "2026-10-18T17:00:00.000Z +5 tab 1 js-uncaught https://a.test/ x.js:1:2 | TypeError: boom\n\n"
                + "crash file crash-1-11.log:\nnative crash: signal 11\nline\n");
        String empty = ErrorReport.format(new java.util.LinkedHashMap<>(), java.util.Collections.emptyList(), "", null, null);
        same("error_report_empty", empty, "dev.meliksah.browser error log\n\nlast navigations (oldest first, up to 20):\n  (none)\n\n"
                + "errors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n  (none)\n");
    }
}
