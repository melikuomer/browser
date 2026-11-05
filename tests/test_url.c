// URL rules of the core (src/c/url.c): PageTest's cases from the m18 Java shell, ported with
// the same expectations, plus the resolution cases RFC 3986 section 5.4 lists.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "url.h"

static Arena *arena;

static void same(const char *name, const char *got, const char *expected)
{
    int equal = expected == NULL ? got == NULL : (got != NULL && strcmp(got, expected) == 0);
    char detail[1024];
    snprintf(detail, sizeof detail, "got \"%s\", wanted \"%s\"", got ? got : "(null)", expected ? expected : "(null)");
    check(equal, name, detail);
}

static void resolves(const char *name, const char *base, const char *href, const char *expected)
{
    same(name, url_resolve(arena, base, href, strlen(href)), expected);
}

static const char *typed(const char *text, int engine)
{
    return url_from_typed(arena, text, strlen(text), engine, NULL);
}

static void links(void)
{
    const char *page = "https://example.com/docs/guide/intro.html?x=1";
    resolves("link_relative_file", page, "next.html", "https://example.com/docs/guide/next.html");
    resolves("link_parent_directory", page, "../api/", "https://example.com/docs/api/");
    resolves("link_root_relative", page, "/about", "https://example.com/about");
    resolves("link_protocol_relative", page, "//cdn.example.org/a", "https://cdn.example.org/a");
    resolves("link_absolute_other_host", page, "http://other.test/b", "http://other.test/b");
    resolves("link_query_only", page, "?page=2", "https://example.com/docs/guide/intro.html?page=2");
    resolves("link_whitespace_and_newlines_stripped", page, "  \n /a\tb \n", "https://example.com/ab");
    resolves("link_javascript_rejected", page, "javascript:alert(1)", NULL);
    resolves("link_mailto_rejected", page, "mailto:someone@example.com", NULL);
    resolves("link_data_rejected", page, "data:text/html,hi", NULL);
    resolves("link_garbage_port_rejected", page, "http://host:notaport/", NULL);
    resolves("link_fragment_only", page, "#top", "https://example.com/docs/guide/intro.html?x=1#top");
    resolves("link_empty_is_document", page, "", "https://example.com/docs/guide/intro.html?x=1");
    resolves("link_scheme_uppercase_lowered", page, "HTTPS://Example.com/A", "https://example.com/A");  // host lowered too since #126
    resolves("link_same_scheme_relative", "http://a/b/c/d;p?q", "http:g", "http://a/b/c/g");
    // RFC 3986 5.4.1 and 5.4.2 against its base.
    const char *rfc = "http://a/b/c/d;p?q";
    resolves("rfc_g", rfc, "g", "http://a/b/c/g");
    resolves("rfc_dot_g", rfc, "./g", "http://a/b/c/g");
    resolves("rfc_g_slash", rfc, "g/", "http://a/b/c/g/");
    resolves("rfc_slash_g", rfc, "/g", "http://a/g");
    resolves("rfc_query", rfc, "?y", "http://a/b/c/d;p?y");
    resolves("rfc_g_query", rfc, "g?y", "http://a/b/c/g?y");
    resolves("rfc_fragment", rfc, "#s", "http://a/b/c/d;p?q#s");
    resolves("rfc_dot", rfc, ".", "http://a/b/c/");
    resolves("rfc_dot_slash", rfc, "./", "http://a/b/c/");
    resolves("rfc_dot_dot", rfc, "..", "http://a/b/");
    resolves("rfc_dot_dot_g", rfc, "../g", "http://a/b/g");
    resolves("rfc_dot_dot_twice", rfc, "../..", "http://a/");
    resolves("rfc_dot_dot_twice_g", rfc, "../../g", "http://a/g");
    resolves("rfc_above_root", rfc, "../../../g", "http://a/g");
    resolves("rfc_dot_inside", rfc, "/./g", "http://a/g");
    resolves("rfc_dot_dot_inside", rfc, "/../g", "http://a/g");
    resolves("rfc_g_dot", rfc, "g.", "http://a/b/c/g.");
    resolves("rfc_dot_dot_g_name", rfc, "..g", "http://a/b/c/..g");
    resolves("rfc_g_semicolon", rfc, "g;x=1/../y", "http://a/b/c/y");
    resolves("relative_on_host_without_path", "https://example.com", "a.css", "https://example.com/a.css");

    // <base href> is itself relative to the page; links then resolve against it.
    const char *base = url_resolve(arena, page, "/static/v2/", 11);
    same("base_href_resolved_against_page", base, "https://example.com/static/v2/");
    resolves("link_against_base", base, "img/a.html", "https://example.com/static/v2/img/a.html");
}

static void typed_urls(void)
{
    same("url_bare_host_gets_https", url_normalize_typed(arena, "example.com", 11), "https://example.com");
    same("url_bare_host_with_path", url_normalize_typed(arena, "  example.com/a?b=c ", 20), "https://example.com/a?b=c");
    same("url_explicit_http_kept", url_normalize_typed(arena, "http://example.com", 18), "http://example.com");
    same("url_empty_rejected", url_normalize_typed(arena, "", 0), NULL);
    same("url_other_scheme_rejected", url_normalize_typed(arena, "ftp://example.com", 17), NULL);
    // The host is case-insensitive and browsers keep it lowercased (WHATWG host parser). open-slum.org links
    // "https://Randombook.org": sent as typed, the page's module scripts resolved against a host the JS side had
    // lowercased, and the Nuxt app never mounted (#126).
    same("url_typed_host_lowercased", url_normalize_typed(arena, "https://Randombook.ORG/A/B?Q=X", 30), "https://randombook.org/A/B?Q=X");
    same("url_typed_bare_host_lowercased", url_normalize_typed(arena, "Libgen.PW", 9), "https://libgen.pw");
    resolves("link_absolute_host_lowercased", "https://example.com/", "HTTPS://User@Mixed.Example:8080/Path?Q#F", "https://User@mixed.example:8080/Path?Q#F");
    resolves("link_protocol_relative_host_lowercased", "https://example.com/", "//CDN.Example.org/A", "https://cdn.example.org/A");
    resolves("link_relative_on_upper_base_lowercased", "https://Randombook.org/", "_nuxt/entry.js", "https://randombook.org/_nuxt/entry.js");
    // No "://", so it becomes https://javascript:alert(1), whose port is not a number.
    same("url_javascript_scheme_rejected", url_normalize_typed(arena, "javascript:alert(1)", 19), NULL);

    same("search_google", typed("merhaba dünya", SEARCH_GOOGLE), "https://www.google.com/search?q=merhaba+d%C3%BCnya");
    same("search_duckduckgo", typed("merhaba dünya", SEARCH_DUCKDUCKGO), "https://html.duckduckgo.com/html/?q=merhaba+d%C3%BCnya");
    same("search_single_word", typed("istanbul", SEARCH_GOOGLE), "https://www.google.com/search?q=istanbul");
    same("search_decimal_number", typed("1.5", SEARCH_GOOGLE), "https://www.google.com/search?q=1.5");
    same("search_question_with_dot", typed("what is node.js", SEARCH_GOOGLE), "https://www.google.com/search?q=what+is+node.js");
    same("search_javascript_text", typed("javascript:alert(1)", SEARCH_GOOGLE), "https://www.google.com/search?q=javascript%3Aalert%281%29");
    same("address_bare_host", typed("example.com", SEARCH_GOOGLE), "https://example.com");
    same("address_with_path", typed(" example.com/a?b=c ", SEARCH_GOOGLE), "https://example.com/a?b=c");
    same("address_scheme", typed("http://x", SEARCH_GOOGLE), "http://x");
    same("address_localhost_port", typed("localhost:8080/a", SEARCH_GOOGLE), "https://localhost:8080/a");
    same("address_ipv4", typed("192.168.1.1", SEARCH_GOOGLE), "https://192.168.1.1");
    same("address_turkish_tld_host", typed("www.sahibinden.com.tr", SEARCH_GOOGLE), "https://www.sahibinden.com.tr");
    same("address_idn_tld", typed("örnek.рф", SEARCH_GOOGLE), "https://örnek.рф");
    same("typed_empty", typed("   ", SEARCH_GOOGLE), NULL);
    // about: pages (#84) are the core's own: typed or posted, they are addresses, never searches.
    same("typed_about_page", typed(" about:dom ", SEARCH_GOOGLE), "about:dom");
    same("typed_about_scheme_lowercased", typed("ABOUT:Memory?tab=2", SEARCH_GOOGLE), "about:Memory?tab=2");
    // data: typed into the bar is a navigation, never a search (#186: two live google.com requests by accident).
    same("typed_data_html", typed("data:text/html,<p>x", SEARCH_GOOGLE), "data:text/html,<p>x");
    same("typed_data_empty", typed("data:,", SEARCH_GOOGLE), "data:,");
    same("typed_data_uppercase_scheme", typed(" DATA:text/plain,Hi there", SEARCH_GOOGLE), "data:text/plain,Hi there");
    same("typed_data_without_comma_is_search", typed("data:nocomma", SEARCH_GOOGLE), "https://www.google.com/search?q=data%3Anocomma");
    same("typed_javascript_still_search", typed("javascript:alert(1)", SEARCH_GOOGLE), "https://www.google.com/search?q=javascript%3Aalert%281%29");
    same("typed_about_with_space_is_search", typed("about: dom", SEARCH_GOOGLE), "https://www.google.com/search?q=about%3A+dom");
    same("posted_about_page", url_normalize_typed(arena, "about:fetch", 11), "about:fetch");
    check(url_is_about("About:x", 7) && !url_is_about("about", 5) && !url_is_about("https://about:x", 15), "url_is_about_rule", NULL);

    // #190: a file: URL or an absolute path typed (or given on the command line) is a local file, never a search
    // (#189 loaded google.com for a path argument).
    same("typed_file_url", typed("file:///home/me/a.html", SEARCH_GOOGLE), "file:///home/me/a.html");
    same("typed_file_url_uppercase_scheme", typed("FILE:///home/me/a.html", SEARCH_GOOGLE), "file:///home/me/a.html");
    same("typed_file_url_localhost", typed("file://localhost/etc/hosts", SEARCH_GOOGLE), "file:///etc/hosts");
    same("typed_file_url_single_slash", typed("file:/etc/hosts", SEARCH_GOOGLE), "file:///etc/hosts");
    same("typed_file_url_space_encoded", typed("file:///home/me/my file.html", SEARCH_GOOGLE), "file:///home/me/my%20file.html");
    same("typed_file_url_kept_encoding", typed("file:///a%20b.html?x=1#top", SEARCH_GOOGLE), "file:///a%20b.html?x=1#top");
    same("typed_file_url_other_host_is_search", typed("file://server/share/a.html", SEARCH_GOOGLE),
         "https://www.google.com/search?q=file%3A%2F%2Fserver%2Fshare%2Fa.html");
    same("typed_file_url_relative_is_search", typed("file:notes", SEARCH_GOOGLE), "https://www.google.com/search?q=file%3Anotes");
    same("typed_absolute_path", typed("/home/me/a.html", SEARCH_GOOGLE), "file:///home/me/a.html");
    same("typed_absolute_path_with_specials", typed("  /tmp/a b#c?d%e.html ", SEARCH_GOOGLE), "file:///tmp/a%20b%23c%3Fd%25e.html");
    same("typed_windows_path", typed("C:\\Users\\me\\a.html", SEARCH_GOOGLE), "file:///C:/Users/me/a.html");
    same("typed_windows_path_forward_slashes", typed("d:/x/y.html", SEARCH_GOOGLE), "file:///d:/x/y.html");
    same("typed_double_slash_is_not_a_path", typed("//example.com/a", SEARCH_GOOGLE), "https://www.google.com/search?q=%2F%2Fexample.com%2Fa");
    same("typed_drive_without_slash_is_not_a_path", typed("c:foo", SEARCH_GOOGLE), "https://www.google.com/search?q=c%3Afoo");
    check(url_is_file("file:///a", 8) && url_is_file("FILE://localhost/a", 18) && !url_is_file("file://host/a", 13) && !url_is_file("file:a", 6) &&
              !url_is_file("https://a/b", 11) && !url_is_file("about:blank", 11),
          "url_is_file_rule", NULL);
    same("file_path_decoded", url_file_path(arena, "file:///tmp/a%20b.html?q=1#f", 28), "/tmp/a b.html");
    same("file_path_windows_drive", url_file_path(arena, "file:///C:/Users/x.html", 23), "C:/Users/x.html");
    same("file_path_other_host_refused", url_file_path(arena, "file://server/x", 15), NULL);
    same("file_path_nul_refused", url_file_path(arena, "file:///tmp/a%00b", 17), NULL);
    same("file_path_http_refused", url_file_path(arena, "https://e.test/a", 16), NULL);
    // A file page's links stay files; a web page's never become files.
    resolves("file_link_relative", "file:///d/e/a.html", "b.css", "file:///d/e/b.css");
    resolves("file_link_parent", "file:///d/e/a.html", "../c.png", "file:///d/c.png");
    resolves("file_link_root_relative", "file:///d/e/a.html", "/etc/hosts", "file:///etc/hosts");
    resolves("file_link_absolute_file", "file:///d/a.html", "file:///x/y.html", "file:///x/y.html");
    resolves("file_link_to_web", "file:///d/a.html", "https://e.test/x", "https://e.test/x");
    resolves("web_link_to_file_refused", "https://e.test/a", "file:///etc/passwd", NULL);
    resolves("web_link_to_file_scheme_relative_refused", "https://e.test/a", "//etc/passwd", "https://etc/passwd");
    const char *custom = "https://kagi.com/search?token=SECRET&q=%s";
    same("search_custom_template", url_from_typed(arena, "a b", 3, SEARCH_CUSTOM, custom), "https://kagi.com/search?token=SECRET&q=a+b");
    same("search_custom_without_template_is_google", url_from_typed(arena, "a", 1, SEARCH_CUSTOM, ""), "https://www.google.com/search?q=a");
    check(url_is_search_template(custom) && !url_is_search_template("ftp://x/%s") && !url_is_search_template("https://x/"), "search_template_rule", NULL);
    same("redact_custom_search", url_redact_custom_search("https://kagi.com/search?token=SECRET&q=x", custom), "[custom search]");
    same("redact_other_url_kept", url_redact_custom_search("https://kagi.com/other", custom), "https://kagi.com/other");
}

static void forms(void)
{
    const char *page = "https://www.google.com/webhp?hl=tr#frag";
    same("submit_get_replaces_query_and_fragment", url_submission(arena, page, "/search?old=1#x", 15, "q=merhaba+d%C3%BCnya", 0),
         "https://www.google.com/search?q=merhaba+d%C3%BCnya");
    same("submit_get_empty_action_is_document", url_submission(arena, page, "", 0, "a=1", 0), "https://www.google.com/webhp?a=1");
    same("submit_get_relative_action", url_submission(arena, "https://e.test/a/b.html", "c.php", 5, "x=", 0), "https://e.test/a/c.php?x=");
    same("submit_get_empty_entries", url_submission(arena, "https://e.test/", "/s", 2, "", 0), "https://e.test/s?");
    same("submit_post_keeps_url", url_submission(arena, "https://e.test/a", "/post?id=3", 10, "a=1", 1), "https://e.test/post?id=3");
    same("submit_javascript_action_refused", url_submission(arena, "https://e.test/", "javascript:alert(1)", 19, "a=1", 0), NULL);
    same("submit_query_only_action", url_submission(arena, "https://e.test/a/b.html?z=9", "?p=1", 4, "q=2", 0), "https://e.test/a/b.html?q=2");

    const char *mixed = "a b+c&d=e%f*-._~!'()/?#ü";
    same("urlencode_matches_c_rules", url_form_encode(arena, mixed, strlen(mixed)), "a+b%2Bc%26d%3De%25f*-._%7E%21%27%28%29%2F%3F%23%C3%BC");
    const char *turkish = "ığüşöçİĞÜŞÖÇ";
    same("urlencode_turkish", url_form_encode(arena, turkish, strlen(turkish)),
         "%C4%B1%C4%9F%C3%BC%C5%9F%C3%B6%C3%A7%C4%B0%C4%9E%C3%9C%C5%9E%C3%96%C3%87");
    same("urlencode_emoji", url_form_encode(arena, "😀", 4), "%F0%9F%98%80");
}

static void wire_and_data(void)
{
    const char *spaced = "http://h/next?scope=openid email profile&x=|{}";
    same("request_form_encodes_unsafe", url_request_form(arena, spaced, strlen(spaced)), "http://h/next?scope=openid%20email%20profile&x=%7C%7B%7D");
    same("request_form_keeps_percent", url_request_form(arena, "http://h/a%20b", 14), "http://h/a%20b");
    same("request_form_utf8", url_request_form(arena, "http://h/ü", 11), "http://h/%C3%BC");

    size_t length = 0;
    char *type = NULL;
    uint8_t *bytes = url_data_bytes(arena, "data:text/plain,a%20b", 21, &length, &type);
    check(bytes && length == 3 && memcmp(bytes, "a b", 3) == 0 && strcmp(type, "text/plain") == 0, "data_url_percent", NULL);
    const char *base64 = "data:image/png;base64,aGVs bG8=";
    bytes = url_data_bytes(arena, base64, strlen(base64), &length, &type);
    check(bytes && length == 5 && memcmp(bytes, "hello", 5) == 0 && strcmp(type, "image/png") == 0, "data_url_base64_skips_spaces", NULL);
    const char *escaped = "data:;base64,aGk%3D";
    bytes = url_data_bytes(arena, escaped, strlen(escaped), &length, &type);
    check(bytes && length == 2 && memcmp(bytes, "hi", 2) == 0 && type[0] == 0, "data_url_base64_escaped_padding", NULL);
    check(url_data_bytes(arena, "data:,%zz", 9, &length, NULL) == NULL, "data_url_broken_escape_refused", NULL);
    check(url_data_bytes(arena, "https://x/", 10, &length, NULL) == NULL, "data_url_other_scheme", NULL);
    check(url_data_bytes(arena, "data:nocomma", 12, &length, NULL) == NULL, "data_url_without_comma", NULL);

    same("fetch_site_navigation", url_fetch_site("https://a.test/", NULL), "none");
    same("fetch_site_same_origin", url_fetch_site("http://127.0.0.1:80/x", "http://127.0.0.1:80/page"), "same-origin");
    same("fetch_site_same_site", url_fetch_site("https://cdn.example.com/a", "https://www.example.com/"), "same-site");
    same("fetch_site_cross_site", url_fetch_site("https://example.org/a", "https://example.com/"), "cross-site");
    same("fetch_site_scheme_differs", url_fetch_site("http://example.com/a", "https://example.com/"), "cross-site");

    same("escape_html", html_escape(arena, "<script>\"&", 10), "&lt;script&gt;&quot;&amp;");
}

int main(void)
{
    arena = arena_create(64 * 1024);
    links();
    typed_urls();
    forms();
    wire_and_data();
    arena_destroy(arena);
    return check_summary("url");
}
