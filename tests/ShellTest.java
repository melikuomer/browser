package dev.meliksah.browser;

// The skin's own Java that runs without the native library (#67; the URL, session and console
// cases PageTest/SessionTest had moved to C with the code: tests/test_url.c, test_session.c,
// test_browser.c): the request identity (User-Agent, Accept-Language), the search-template
// check the dialog uses, and the exported error log's text (ErrorReport).
public final class ShellTest {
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

    private static void same(String name, String got, String expected) {
        check(expected == null ? got == null : expected.equals(got), name, got);
    }

    public static void main(String[] arguments) {
        // m7.1 (INBOX 22:55): a Chrome-shaped UA and Accept-Language from the locale list.
        String agent = Browser.chromeUserAgent("16", "SM-S721B");
        check(agent.equals("Mozilla/5.0 (Linux; Android 16; SM-S721B) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" + Browser.CHROME_MAJOR
                + ".0.0.0 Mobile Safari/537.36"), "chrome_shaped_user_agent", agent);
        check(Browser.chromeUserAgent("16", "Odd; Model)").contains("Android 16; Odd  Model) AppleWebKit"), "user_agent_model_cannot_break_parentheses",
                Browser.chromeUserAgent("16", "Odd; Model)"));
        String languages = Browser.acceptLanguageFrom(java.util.Arrays.asList("tr-TR", "tr", "en-US", "en"));
        check(languages.equals("tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7"), "accept_language_from_locales", languages);
        same("accept_language_en_us", Browser.acceptLanguageFrom(java.util.Arrays.asList("en-US", "en")), "en-US,en;q=0.9");
        same("accept_language_empty_list_default", Browser.acceptLanguageFrom(new java.util.ArrayList<>()), "en-US,en;q=0.9");
        check(!agent.contains("dev.meliksah"), "no_unknown_browser_token", agent);
        check(Browser.isSearchTemplate("https://kagi.com/search?token=x&q=%s") && !Browser.isSearchTemplate("https://kagi.com/search")
                && !Browser.isSearchTemplate("javascript:%s"), "search_template_validated", null);

        // #40 (5): the custom search template may hold a token; an exported log never shows it.
        String template = "https://kagi.com/search?token=SECRET&q=%s";
        String text = ErrorReport.format(new java.util.LinkedHashMap<>(), java.util.Arrays.asList("2026 [custom search]"),
                "... js-uncaught https://kagi.com/search?token=SECRET&q=hello https://kagi.com/asset/k.js:1:2 | x\n", null, null);
        String redacted = ErrorReport.redact(text, template);
        check(!redacted.contains("SECRET") && redacted.contains("[custom search] https://kagi.com/asset/k.js:1:2"), "export_redacts_custom_search", redacted);
        check(ErrorReport.redact(text, "").equals(text), "export_without_template_unchanged", null);

        java.util.Map<String, String> info = new java.util.LinkedHashMap<>();
        info.put("app", "0.5.2-m5.2 (versionCode 7)");
        info.put("apk sha256", "abc");
        String report = ErrorReport.format(info, java.util.Arrays.asList("2026-10-18 20:00:00 https://a.test/"),
                "2026-10-18T17:00:00.000Z +5 tab 1 js-uncaught https://a.test/ x.js:1:2 | TypeError: boom\n", "crash-1-11.log",
                "native crash: signal 11\nline");
        same("error_report_format", report, "dev.meliksah.browser error log\napp: 0.5.2-m5.2 (versionCode 7)\napk sha256: abc\n\n"
                + "last navigations (oldest first, up to 20):\n  2026-10-18 20:00:00 https://a.test/\n\n"
                + "errors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n"
                + "2026-10-18T17:00:00.000Z +5 tab 1 js-uncaught https://a.test/ x.js:1:2 | TypeError: boom\n\n"
                + "crash file crash-1-11.log:\nnative crash: signal 11\nline\n");
        String empty = ErrorReport.format(new java.util.LinkedHashMap<>(), java.util.Collections.emptyList(), "", null, null);
        same("error_report_empty", empty, "dev.meliksah.browser error log\n\nlast navigations (oldest first, up to 20):\n  (none)\n\n"
                + "errors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n  (none)\n");
        // #91: VIDEO items keep their surface, natural size and fixed-layer state for the shell's
        // TextureView, and the picture is letterboxed inside the box (object-fit: contain).
        java.nio.ByteBuffer bytes = java.nio.ByteBuffer.allocate(16 + 36 + 8 + 36).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        bytes.putInt(0x314C4442).putInt(3).putFloat(400).putFloat(900);
        bytes.putInt(DisplayList.VIDEO).putFloat(10).putFloat(20).putFloat(300).putFloat(150).putInt(7).putInt(640).putInt(480).putInt(0);
        bytes.putInt(DisplayList.LAYER).putInt(DisplayList.LAYER_FIXED);
        bytes.putInt(DisplayList.VIDEO).putFloat(0).putFloat(0).putFloat(100).putFloat(100).putInt(8).putInt(0).putInt(0).putInt(0);
        DisplayList videos = DisplayList.parse(bytes.array());
        check(videos.videoCount == 2 && videos.videoItems[0] == 0 && videos.videoItems[1] == 2 && videos.flags[0] == 7 && videos.flags[2] == 8
                && videos.videoNatural[0] == 640 && videos.videoNatural[1] == 480 && !videos.videoFixed[0] && videos.videoFixed[1],
                "display_list_video_items", videos.videoCount);
        float[] picture = new float[4];
        videos.videoPicture(0, 640, 480, picture);
        check(picture[0] == 60 && picture[1] == 20 && picture[2] == 260 && picture[3] == 170, "video_picture_letterboxed",
                java.util.Arrays.toString(picture));
        videos.videoPicture(1, 0, 0, picture);
        check(picture[0] == 0 && picture[1] == 0 && picture[2] == 100 && picture[3] == 100, "video_picture_unknown_size_fills_the_box",
                java.util.Arrays.toString(picture));
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
