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
    // False for a tab restored from the session whose page has not been loaded yet: tabs
    // in the background load when first shown, not all at once at startup.
    boolean loaded = true;
    // "Saved copy from 17:05, updating..." while a stored page is shown; "" otherwise.
    String status = "";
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

    void appendConsole(String text) {
        console.append(text);
        int excess = console.length() - CONSOLE_CHARACTER_LIMIT;
        if (excess > 0) {
            console.delete(0, excess);
        }
    }
}
