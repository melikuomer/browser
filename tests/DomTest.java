package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;

// The page as the skin receives it (#67): documents loaded by the browser core, laid out, and
// the packed display list parsed by DisplayList.java (the same Java the APK ships) -- title,
// <base href>, scripts and linked sheets going through the core, link boxes and the finger-slop
// hit test PageView uses, the <meta name=viewport> width, UTF-8 across JNI. Positions use the
// core's default 0.5 em font, so they match tests/test_layout.c. The network is a fixture map.
// (m18's version drove the Java shell's Dom/Page classes: snapshots/c67/DomTest-m18.java.)
public final class DomTest {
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

    private static boolean near(float actual, float expected) {
        return Math.abs(actual - expected) < 0.01f;
    }

    static final java.util.Map<String, byte[]> pages = new java.util.concurrent.ConcurrentHashMap<>();

    static void serve(String url, String body) {
        pages.put(url, body.getBytes(StandardCharsets.UTF_8));
    }

    static int load(Browser browser, String url) throws InterruptedException {
        HostSkin.freshTab(browser);
        browser.navigate(url);
        HostSkin.waitLoaded(browser, 10000);
        HostSkin.waitQuiet(browser, Browser.BUSY_LAYOUT, 2000);
        return browser.activeTab();
    }

    public static void main(String[] arguments) throws Exception {
        String fixtures = arguments.length > 0 ? arguments[0] : "tests/fixtures";
        java.nio.file.Path js = Paths.get(arguments.length > 1 ? arguments[1] : "src/js");
        Browser.fixtureNetwork = pages::get;
        HostSkin skin = new HostSkin();
        Browser browser = new Browser(skin, HostSkin.config(js, 412, 780, 1, null, "[\"en-US\"]"));
        skin.browser = browser;
        try {
            serve("https://example.com/dir/page.html", "<!doctype html><title> Héllo  😀 </title><base href=/root/>"
                    + "<script>console.log('a 😀')</script><script src=x.js></script>"
                    + "<p>Text <a href=\"next.html\">link</a> & more</p><script>var b = '😀';</script>");
            serve("https://example.com/root/x.js", "window.ranExternal = 'yes';");
            int tab = load(browser, "https://example.com/dir/page.html");
            check("Héllo 😀".equals(browser.title(tab)), "title_utf8_across_jni", browser.title(tab));
            check(browser.console(tab).contains("a 😀"), "console_utf8_across_jni", browser.console(tab));
            // The external script resolved against <base href> and ran in order.
            check(browser.evaluate(tab, "window.ranExternal + ' ' + b", "<test>").text.equals("yes 😀"), "scripts_through_core",
                    browser.evaluate(tab, "window.ranExternal", "<test>").text);
            DisplayList list = DisplayList.parse(browser.layout(tab, 400));
            // "Text " (40) then the link at 8 + 40 = 48, 4 characters wide, on the first line.
            int textCount = 0;
            int linkIndex = -1;
            for (int index = 0; index < list.count; index++) {
                if (list.kinds[index] == DisplayList.TEXT) {
                    textCount++;
                }
                if (list.kinds[index] == DisplayList.LINK) {
                    linkIndex = index;
                }
            }
            check(textCount == 3, "layout_text_runs", textCount);
            check(linkIndex >= 0 && near(list.x[linkIndex], 48) && near(list.y[linkIndex], 16) && near(list.width[linkIndex], 32)
                    && near(list.height[linkIndex], 19.2f) && "next.html".equals(list.texts[linkIndex]), "layout_link_box", linkIndex);
            check("next.html".equals(list.linkAt(50, 20, 0)), "link_hit_inside", list.linkAt(50, 20, 0));
            check(list.linkAt(47, 20, 0) == null, "link_miss_outside", list.linkAt(47, 20, 0));
            check("next.html".equals(list.linkAt(45, 38, 8)), "link_hit_within_slop", list.linkAt(45, 38, 8));
            check(list.linkAt(30, 60, 8) == null, "link_miss_beyond_slop", list.linkAt(30, 60, 8));
            check(near(list.contentHeight, 51.2f), "layout_content_height", list.contentHeight);
            // A tap on the link: the core resolves it against <base href> and navigates.
            serve("https://example.com/root/next.html", "<title>next</title>");
            browser.tap(50, 20, null);
            long until = System.currentTimeMillis() + 5000;
            while (!browser.title(browser.activeTab()).equals("next") && System.currentTimeMillis() < until) {
                Thread.sleep(5);
            }
            check(browser.url(browser.activeTab()).equals("https://example.com/root/next.html"), "tap_resolves_against_base",
                    browser.url(browser.activeTab()));

            serve("https://browserbench.org/Speedometer3.1/", "<meta name=\"viewport\" content=\"width=850\" /><p>x</p>");
            load(browser, "https://browserbench.org/Speedometer3.1/");
            check(near(skin.layoutWidth, 850), "meta_viewport_width_through_core", skin.layoutWidth);

            serve("https://example.com/styled", "<link rel=stylesheet href=a.css><p>hidden by the sheet</p><div>shown</div>");
            serve("https://example.com/a.css", "p { display: none }");
            tab = load(browser, "https://example.com/styled");
            DisplayList styled = DisplayList.parse(browser.layout(tab, 400));
            StringBuilder styledText = new StringBuilder();
            for (int index = 0; index < styled.count; index++) {
                if (styled.kinds[index] == DisplayList.TEXT) {
                    styledText.append(styled.texts[index]).append('|');
                }
            }
            check("shown|".equals(styledText.toString()), "link_sheet_applied", styledText);

            pages.put("https://example.com/", Files.readAllBytes(Paths.get(fixtures, "example.com.html")));
            tab = load(browser, "https://example.com/");
            DisplayList saved = DisplayList.parse(browser.layout(tab, 360));
            check("Example Domain".equals(browser.title(tab)) && saved.count >= 4 && saved.texts[0] != null && saved.texts[0].startsWith("This domain is for use"),
                    "example_com_fixture_through_core", saved.texts[0]);

            pages.put("https://hostile/", new String(Files.readAllBytes(Paths.get(fixtures, "hostile.html")), StandardCharsets.ISO_8859_1)
                    .getBytes(StandardCharsets.UTF_8));
            tab = load(browser, "https://hostile/");
            DisplayList hostile = DisplayList.parse(browser.layout(tab, 360));
            check(hostile.count > 10 && hostile.contentHeight > 0, "hostile_fixture_through_core", hostile.count);
        } finally {
            browser.close();
            Browser.fixtureNetwork = null;
        }

        boolean threw = false;
        try {
            DisplayList.parse(new byte[] {1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        } catch (IllegalArgumentException expected) {
            threw = true;
        }
        check(threw, "display_list_bad_magic_rejected", null);
        threw = false;
        try {
            DisplayList.parse(null);
        } catch (IllegalArgumentException expected) {
            threw = true;
        }
        check(threw, "display_list_null_rejected", null);

        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
