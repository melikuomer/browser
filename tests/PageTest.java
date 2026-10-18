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

    public static void main(String[] arguments) {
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

        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
