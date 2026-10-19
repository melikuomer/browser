package dev.meliksah.browser;

import java.util.ArrayList;
import java.util.concurrent.ScheduledFuture;

// Tab lifetime. Two owners, split by thread:
//   UI thread  the history, title, console text, the display list being shown, the
//              saved-copy status, loadGeneration.
//   JS thread  jsHandle: the C tab, which owns the tab's console and its current page (a
//              fresh QuickJS runtime per page plus that page's DOM arena), and the two
//              scheduling fields below. Created, used and destroyed only there, which is
//              why closing a tab or replacing its page is a task queued on the JS thread.
final class Tab {
    final int id;
    // Back/forward list. history.get(historyIndex) is the entry on screen (or loading);
    // -1 means the tab never navigated. Entries carry their own scroll position (CSS px)
    // and title, which is what the session file saves.
    final ArrayList<Session.Entry> history = new ArrayList<>();
    int historyIndex = -1;
    String title = "";
    // Where relative links on the current page resolve (page URL or its <base href>).
    String baseUrl = "";
    boolean loading;
    // The load bar (UI thread): 0 hidden, then rising through the load's phases (HTML,
    // sheets, first paint, scripts) to 1, when it hides again. Never goes back down.
    float progress;
    // The page is on screen but its external scripts are still downloading (progressive
    // first paint); they run, with DOMContentLoaded and load, when they arrive.
    boolean scriptsPending;
    // False for a tab restored from the session whose page has not been loaded yet: tabs
    // in the background load when first shown, not all at once at startup.
    boolean loaded = true;
    // "Saved copy from 17:05, updating..." while a stored page is shown; "" otherwise.
    String status = "";
    final StringBuilder console = new StringBuilder();
    DisplayList displayList = DisplayList.EMPTY;
    // The CSS width displayList was laid out for; a different view width means re-layout.
    float displayWidth;
    // The shown page's <meta name=viewport> width (Page.viewportWidth), 0 for the device's.
    // PageView zooms out so that many CSS px fit the screen.
    float pageWidth;
    // Bumped on every navigation; a page load that finishes for an older generation is
    // dropped, so a slow first page cannot overwrite the one the user went to after it.
    int loadGeneration;
    // Written on the UI thread at close, read by JS-thread tasks queued before the close.
    volatile boolean closed;
    long jsHandle;
    // Images (milestone 6): the bitmaps and fetch pool live in MainActivity.TabImages (this
    // class also compiles on the host, without Android). view*: the JS thread's copy of the
    // viewport in CSS px, for lazy loading.
    volatile float viewTop;
    volatile float viewBottom = 2000;
    float lastImagePumpTop = -1e9f;
    // JS thread only. The pending timer tick, so a new one can replace it.
    ScheduledFuture<?> timerTick;
    // JS thread only. A frame callback is already on its way to lay this tab out again;
    // more DOM changes before it runs ride along with it.
    boolean relayoutPending;
    // JS thread only. A script frame (requestAnimationFrame) is already on its way.
    boolean scriptFramePending;
    // JS thread only. The page's focus generation the shell last mirrored (JsEngine.FormState);
    // a different one means focus moved or script changed the field.
    int focusGeneration = -1;

    // The console view is a TextView; past this many characters the oldest output goes.
    static final int CONSOLE_CHARACTER_LIMIT = 200_000;
    // Back stays useful long before this; past it the oldest entries go.
    static final int HISTORY_LIMIT = 100;

    Tab(int id) {
        this.id = id;
    }

    Session.Entry current() {
        return historyIndex >= 0 ? history.get(historyIndex) : null;
    }

    String url() {
        Session.Entry entry = current();
        return entry == null ? "" : entry.url;
    }

    String label() {
        if (loading) {
            return "Loading…";
        }
        String url = url();
        String name = !title.isEmpty() ? title : (!url.isEmpty() ? url.replaceFirst("^https?://", "") : "New tab");
        if (name.length() > 18) {
            name = name.substring(0, 17) + "…";
        }
        return name;
    }

    // UI thread. The last complete line, how often it repeated, and where it starts in
    // console: a page logging the same error in a loop costs one line with "(xN)".
    private String lastLine;
    private int lastLineRepeats;
    private int lastLineStart;

    // Appends console output line by line: an identical consecutive line becomes "(xN)" on
    // the first one, and a form-feed line (what console.clear() sends) empties the console.
    void appendConsole(String text) {
        int start = 0;
        while (start < text.length()) {
            int end = text.indexOf('\n', start);
            if (end < 0) {
                // A partial line (only the shell's own notes could do that): kept as is,
                // and it ends any run of repeats.
                console.append(text, start, text.length());
                lastLine = null;
                break;
            }
            String line = text.substring(start, end);
            start = end + 1;
            if (line.equals("\f")) {
                clearConsole();
                continue;
            }
            if (line.equals(lastLine)) {
                lastLineRepeats++;
                console.setLength(lastLineStart);
                console.append(line).append(" (x").append(lastLineRepeats).append(")\n");
                continue;
            }
            lastLineStart = console.length();
            console.append(line).append('\n');
            lastLine = line;
            lastLineRepeats = 1;
        }
        int excess = console.length() - CONSOLE_CHARACTER_LIMIT;
        if (excess > 0) {
            console.delete(0, excess);
            lastLineStart -= excess;
            if (lastLineStart < 0) {
                lastLine = null;
            }
        }
    }

    void clearConsole() {
        console.setLength(0);
        lastLine = null;
        lastLineRepeats = 0;
        lastLineStart = 0;
    }
}
