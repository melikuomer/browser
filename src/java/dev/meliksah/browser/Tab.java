package dev.meliksah.browser;

import java.util.ArrayList;
import java.util.concurrent.ScheduledFuture;

// Tab lifetime. Two owners, split by thread:
//   UI thread  url, title, history, console, the display list being shown, loadGeneration.
//   JS thread  jsHandle: the C tab, which owns the tab's console and its current page (a
//              fresh QuickJS context per page plus that page's DOM arena), and the two
//              scheduling fields below. Created, used and destroyed only there, which is
//              why closing a tab or replacing its page is a task queued on the JS thread.
final class Tab {
    final int id;
    String url = "";
    String title = "";
    // Where relative links on the current page resolve (page URL or its <base href>).
    String baseUrl = "";
    boolean loading;
    final ArrayList<String> backHistory = new ArrayList<>();
    final StringBuilder console = new StringBuilder();
    DisplayList displayList = DisplayList.EMPTY;
    // The CSS width displayList was laid out for; a different view width means re-layout.
    float displayWidth;
    // Bumped on every navigation; a page load that finishes for an older generation is
    // dropped, so a slow first page cannot overwrite the one the user went to after it.
    int loadGeneration;
    // Written on the UI thread at close, read by JS-thread tasks queued before the close.
    volatile boolean closed;
    long jsHandle;
    // JS thread only. The pending timer tick, so a new one can replace it.
    ScheduledFuture<?> timerTick;
    // JS thread only. A frame callback is already on its way to lay this tab out again;
    // more DOM changes before it runs ride along with it.
    boolean relayoutPending;

    // The console view is a TextView; past this many characters the oldest output goes.
    static final int CONSOLE_CHARACTER_LIMIT = 200_000;

    Tab(int id) {
        this.id = id;
    }

    String label() {
        if (loading) {
            return "Loading…";
        }
        String name = !title.isEmpty() ? title : (!url.isEmpty() ? url.replaceFirst("^https?://", "") : "New tab");
        if (name.length() > 18) {
            name = name.substring(0, 17) + "…";
        }
        return name;
    }

    void appendConsole(String text) {
        console.append(text);
        int excess = console.length() - CONSOLE_CHARACTER_LIMIT;
        if (excess > 0) {
            console.delete(0, excess);
        }
    }
}
