package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;

// Drives the DOM half of the real JNI bridge (src/c/jni_bridge.c, built for the host JVM
// by tests/run.sh) through Dom.java and DisplayList.java, the same Java the APK ships:
// parse, title/base/scripts across JNI, the font table hand-off, one-call layout, and the
// Java parse of the packed display list. Positions use a fixed 0.5 em font, so they match
// tests/test_layout.c.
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

    public static void main(String[] arguments) throws Exception {
        String fixtures = arguments.length > 0 ? arguments[0] : "tests/fixtures";
        float[] advances = new float[4 * 768 + 4 + 1];
        java.util.Arrays.fill(advances, 0.5f);
        advances[advances.length - 1] = 1.0f;
        Dom.setFontMetrics(advances);

        Page page = Page.fromHtml("https://example.com/dir/page.html",
            "<!doctype html><title> Héllo  😀 </title><base href=/root/>"
                + "<script>console.log('a')</script><script src=x.js></script>"
                + "<p>Text <a href=\"next.html\">link</a> & more</p><script>var b = '😀';</script>");
        Dom.parsePage(page);
        check(page.documentHandle != 0, "parse_returns_handle", null);
        check("Héllo 😀".equals(page.title), "title_utf8_across_jni", page.title);
        check("/root/".equals(page.baseHref), "base_href_across_jni", page.baseHref);
        // Run order: the three blocking scripts in document order, the external one in place.
        check(page.scripts.size() == 3 && !page.scripts.get(0).external && page.scripts.get(1).external
            && "x.js".equals(page.scripts.get(1).text) && page.scripts.get(2).text.equals("var b = '😀';"), "scripts_across_jni", page.scripts.size());
        check("https://example.com/root/".equals(page.baseUrl()), "page_base_url", page.baseUrl());
        check(page.viewportWidth == 0, "no_meta_viewport_is_device_width", page.viewportWidth);
        Page wide = Page.fromHtml("https://browserbench.org/Speedometer3.1/", "<meta name=\"viewport\" content=\"width=850\" /><p>x</p>");
        Dom.parsePage(wide);
        check(near(wide.viewportWidth, 850), "meta_viewport_width_across_jni", wide.viewportWidth);
        Dom.destroy(wide.documentHandle);

        // Linked sheets handed to a document before any tab owns it (frames load this way).
        Page styled = Page.fromHtml("https://example.com/", "<link rel=stylesheet href=a.css><p>hidden by the sheet</p><div>shown</div>");
        Dom.parsePage(styled);
        Dom.setLinkSheet(styled.documentHandle, 0, "p { display: none }".getBytes(StandardCharsets.UTF_8));
        DisplayList styledList = DisplayList.parse(Dom.layout(styled.documentHandle, 400));
        StringBuilder styledText = new StringBuilder();
        for (int index = 0; index < styledList.count; index++) {
            if (styledList.kinds[index] == DisplayList.TEXT) {
                styledText.append(styledList.texts[index]).append('|');
            }
        }
        check("shown|".equals(styledText.toString()), "link_sheet_set_on_document", styledText);
        Dom.destroy(styled.documentHandle);

        DisplayList list = DisplayList.parse(Dom.layout(page.documentHandle, 400));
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
        check("https://example.com/root/next.html".equals(Page.resolveLink(page.baseUrl(), list.linkAt(50, 20, 0))), "tap_resolves_against_base", null);
        check(near(list.contentHeight, 51.2f), "layout_content_height", list.contentHeight);
        Dom.destroy(page.documentHandle);
        page.documentHandle = 0;

        // Two documents alive at once (old page and the next one during a navigation).
        Page first = Page.fromHtml("https://a/", "<p>one");
        Page second = Page.fromHtml("https://b/", "<h1>two</h1>");
        Dom.parsePage(first);
        Dom.parsePage(second);
        DisplayList firstList = DisplayList.parse(Dom.layout(first.documentHandle, 300));
        DisplayList secondList = DisplayList.parse(Dom.layout(second.documentHandle, 300));
        check(firstList.count == 1 && "one".equals(firstList.texts[0]) && secondList.count == 1 && near(secondList.fontSize[0], 32)
            && (secondList.flags[0] & DisplayList.TEXT_BOLD) != 0, "two_documents_independent", null);
        Dom.destroy(first.documentHandle);
        Dom.destroy(second.documentHandle);

        byte[] example = Files.readAllBytes(Paths.get(fixtures, "example.com.html"));
        Page saved = Page.fromHtml("https://example.com/", new String(example, StandardCharsets.UTF_8));
        Dom.parsePage(saved);
        DisplayList savedList = DisplayList.parse(Dom.layout(saved.documentHandle, 360));
        check("Example Domain".equals(saved.title) && saved.scripts.size() == 1 && saved.scripts.get(0).external && savedList.count >= 4
            && savedList.texts[0] != null && savedList.texts[0].startsWith("This domain is for use"), "example_com_fixture_across_jni", savedList.texts[0]);
        Dom.destroy(saved.documentHandle);

        byte[] hostile = Files.readAllBytes(Paths.get(fixtures, "hostile.html"));
        Page hostilePage = Page.fromHtml("https://hostile/", new String(hostile, StandardCharsets.ISO_8859_1));
        Dom.parsePage(hostilePage);
        DisplayList hostileList = DisplayList.parse(Dom.layout(hostilePage.documentHandle, 360));
        check(hostileList.count > 10 && hostileList.contentHeight > 0, "hostile_fixture_across_jni", hostileList.count);
        Dom.destroy(hostilePage.documentHandle);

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
