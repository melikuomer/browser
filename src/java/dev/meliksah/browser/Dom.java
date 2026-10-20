package dev.meliksah.browser;

import java.nio.charset.StandardCharsets;

// Java face of the DOM half of src/c/jni_bridge.c: the C parser, the page queries and the
// layout. Thread rules (see MainActivity): parsePage runs on a network thread on a document
// nobody else has seen. Once JsEngine.tabNavigate has taken a document, the tab owns it and
// Java only reaches it through JsEngine; destroy is for documents that never got that far.
final class Dom {
    static {
        System.loadLibrary("browser");
    }

    private Dom() {
    }

    static native long parse(byte[] utf8, boolean xhtml);

    static native void destroy(long document);

    private static native byte[] title(long document);

    private static native byte[] baseHref(long document);

    private static native byte[] scripts(long document);

    private static native float viewportWidth(long document);

    private static native byte[] stylesheets(long document);

    // The fetched text of link number ordinal (document order), for a document no tab owns
    // yet: the network thread does this right after parsing a frame.
    static native void setLinkSheet(long document, int ordinal, byte[] text);

    // FONT_FACE_COUNT x FONT_TABLE_SIZE advances in em, then one fallback per face, then
    // the wide advance (layout.h). Call once per process, on the JS thread.
    static native void setFontMetrics(float[] advances);

    // The packed display list for a viewport this many CSS px wide (format in layout.h).
    static native byte[] layout(long document, float width);

    // Parses page.html into a new document and copies out what the shell needs before
    // anyone else can see the document. On failure page.documentHandle stays 0.
    static void parsePage(Page page) {
        page.documentHandle = parse(page.html.getBytes(StandardCharsets.UTF_8), page.xhtml);
        if (page.documentHandle == 0) {
            return;
        }
        byte[] rawTitle = title(page.documentHandle);
        page.title = rawTitle == null ? "" : new String(rawTitle, StandardCharsets.UTF_8);
        byte[] rawBase = baseHref(page.documentHandle);
        page.baseHref = rawBase == null ? null : new String(rawBase, StandardCharsets.UTF_8);
        page.viewportWidth = viewportWidth(page.documentHandle);
        page.scripts.addAll(PageScripts.unpack(scripts(page.documentHandle)));
        byte[] links = stylesheets(page.documentHandle);
        if (links != null) {
            java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(links).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            int count = buffer.getInt();
            for (int index = 0; index < count; index++) {
                int length = buffer.getInt();
                page.stylesheetHrefs.add(new String(links, buffer.position(), length, StandardCharsets.UTF_8));
                buffer.position(buffer.position() + length);
            }
        }
    }

    // Network thread: an <iframe>'s load fetched and parsed the way a page is (Page.load,
    // parsePage, its linked stylesheets, its external scripts). The caller hands the result
    // to the JS thread.
    static Page loadFrame(String url) {
        Page page = Page.load(url);
        parsePage(page);
        applyStylesheets(page);
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), Page::fetchScript);
        return page;
    }

    // Network thread, on a document no tab owns yet: fetches page's linked sheets and hands
    // each to the document. Failures are in page.stylesheetFailures.
    static void applyStylesheets(Page page) {
        if (page.documentHandle == 0 || page.stylesheetHrefs.isEmpty()) {
            return;
        }
        page.fetchStylesheets(page.stylesheetFailures);
        for (int ordinal = 0; ordinal < page.stylesheets.size(); ordinal++) {
            if (page.stylesheets.get(ordinal) != null) {
                setLinkSheet(page.documentHandle, ordinal, page.stylesheets.get(ordinal));
            }
        }
    }
}
