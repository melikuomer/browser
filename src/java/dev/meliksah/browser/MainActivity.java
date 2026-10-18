package dev.meliksah.browser;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

// The whole shell: tab strip, URL bar, the rendered page, per-tab JS console.
//
// Threads, one job each:
//   UI thread      owns the views and every Tab field the JS thread does not (Tab.java).
//   JS thread      owns the QuickJS process and every tab's jsHandle (console + current
//                  page: context, DOM, listeners, timers), runs scripts, timers, click
//                  dispatch and layout. One thread for all tabs, so a page stuck in a loop
//                  delays other tabs until the budget cuts it off (5 s per script, console
//                  line or event dispatch, 50 ms per timer callback; js_seam.c).
//   network pool   fetches pages and their external scripts, parses pages into a fresh
//                  document nobody else can see yet; touches neither views nor JS.
//
// A document's life: parsed on the network pool (Page.documentHandle), carried to the UI
// thread inside the Page, then handed to the JS thread in adoptPage, where tabNavigate
// gives it to the tab: the tab's previous page (context, timers, listeners, DOM) dies in
// that same call. Every path that drops a Page with a document still attached queues
// Dom.destroy on the JS thread (releaseDocument), so no exit leaks the arena.
//
// Re-layout after script: every JS-thread task ends in afterScript, which asks for a
// layout when the DOM changed. The request waits for the next Choreographer frame, and
// every change made before that frame rides along: at most one layout per frame per tab.
public final class MainActivity extends Activity {
    // Process lifetime: the JS thread and runtime outlive any one Activity instance. The
    // runtime is never freed; the process dying frees it.
    // Scheduled, because timers are ticks on this same thread.
    private static final ScheduledExecutorService jsThread = Executors.newSingleThreadScheduledExecutor(runnable -> {
        // QuickJS recurses on the native stack for deep expressions; the default 1 MB
        // Java thread stack is tight for a hostile page.
        Thread thread = new Thread(null, runnable, "js", 16L * 1024 * 1024);
        thread.setDaemon(true);
        return thread;
    });
    private static final ExecutorService networkPool = Executors.newFixedThreadPool(2);
    private static long jsProcess;
    // Font metrics go to C once per process, before the first layout (same thread).
    private static boolean fontMetricsSent;

    private final List<Tab> tabs = new ArrayList<>();
    private Tab currentTab;
    private int nextTabId = 1;

    private LinearLayout tabStrip;
    private EditText urlField;
    private PageView pageView;
    private TextView consoleView;
    private ScrollView consoleScroll;
    private EditText consoleInput;
    private OnBackInvokedCallback backCallback;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        jsThread.execute(() -> {
            if (jsProcess == 0) {
                jsProcess = JsEngine.processCreate();
            }
            if (!fontMetricsSent) {
                Dom.setFontMetrics(PageView.measureFontMetrics());
                fontMetricsSent = true;
            }
        });
        setContentView(buildLayout());
        openTab();
        if (Build.VERSION.SDK_INT >= 33) {
            // Apps targeting 36 get predictive back: onBackPressed is no longer called.
            backCallback = this::goBack;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        }
    }

    @Override
    protected void onDestroy() {
        if (Build.VERSION.SDK_INT >= 33 && backCallback != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(backCallback);
        }
        // Tabs belong to this Activity; their JS contexts go with it.
        for (Tab tab : tabs) {
            destroyTabScript(tab);
        }
        tabs.clear();
        super.onDestroy();
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        goBack();
    }

    private int dp(int value) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, getResources().getDisplayMetrics());
    }

    private View buildLayout() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.WHITE);
        // Target 35+ draws edge to edge; pad by the system bars and keyboard ourselves.
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            int left;
            int top;
            int right;
            int bottom;
            if (Build.VERSION.SDK_INT >= 30) {
                android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.ime());
                left = bars.left;
                top = bars.top;
                right = bars.right;
                bottom = bars.bottom;
            } else {
                left = insets.getSystemWindowInsetLeft();
                top = insets.getSystemWindowInsetTop();
                right = insets.getSystemWindowInsetRight();
                bottom = insets.getSystemWindowInsetBottom();
            }
            view.setPadding(left, top, right, bottom);
            return insets;
        });

        HorizontalScrollView stripScroll = new HorizontalScrollView(this);
        stripScroll.setBackgroundColor(0xFFE8E8EC);
        tabStrip = new LinearLayout(this);
        tabStrip.setOrientation(LinearLayout.HORIZONTAL);
        stripScroll.addView(tabStrip);
        root.addView(stripScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout urlRow = new LinearLayout(this);
        urlRow.setOrientation(LinearLayout.HORIZONTAL);
        urlRow.setGravity(Gravity.CENTER_VERTICAL);
        Button backButton = new Button(this);
        backButton.setText("←");
        backButton.setContentDescription("Back");
        backButton.setOnClickListener(view -> goBack());
        urlRow.addView(backButton, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        urlField = new EditText(this);
        urlField.setSingleLine(true);
        urlField.setHint("Type a URL or host");
        urlField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        urlField.setImeOptions(EditorInfo.IME_ACTION_GO);
        urlField.setSelectAllOnFocus(true);
        urlField.setOnEditorActionListener((view, actionId, event) -> {
            boolean enterKey = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN;
            if (actionId == EditorInfo.IME_ACTION_GO || enterKey) {
                navigateFromUrlField();
                return true;
            }
            return false;
        });
        urlRow.addView(urlField, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        Button goButton = new Button(this);
        goButton.setText("Go");
        goButton.setOnClickListener(view -> navigateFromUrlField());
        urlRow.addView(goButton, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(urlRow, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        pageView = new PageView(this);
        pageView.setTapListener(this::onPageTapped);
        pageView.setWidthListener(() -> {
            if (currentTab != null) {
                relayout(currentTab, false);
            }
        });
        root.addView(pageView, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));

        consoleScroll = new ScrollView(this);
        consoleScroll.setBackgroundColor(0xFF1E1E24);
        consoleView = new TextView(this);
        consoleView.setTypeface(Typeface.MONOSPACE);
        consoleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        consoleView.setTextColor(0xFFE0E0E0);
        consoleView.setTextIsSelectable(true);
        consoleView.setPadding(dp(8), dp(4), dp(8), dp(4));
        consoleScroll.addView(consoleView);
        root.addView(consoleScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(150)));

        LinearLayout consoleRow = new LinearLayout(this);
        consoleRow.setOrientation(LinearLayout.HORIZONTAL);
        consoleRow.setBackgroundColor(0xFF2A2A32);
        consoleRow.setGravity(Gravity.CENTER_VERTICAL);
        TextView prompt = new TextView(this);
        prompt.setText(" js>");
        prompt.setTypeface(Typeface.MONOSPACE);
        prompt.setTextColor(0xFF8FD18F);
        consoleRow.addView(prompt);
        consoleInput = new EditText(this);
        consoleInput.setSingleLine(true);
        consoleInput.setTypeface(Typeface.MONOSPACE);
        consoleInput.setTextColor(Color.WHITE);
        consoleInput.setHintTextColor(0xFF888888);
        consoleInput.setHint("expression");
        consoleInput.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        consoleInput.setImeOptions(EditorInfo.IME_ACTION_DONE);
        consoleInput.setOnEditorActionListener((view, actionId, event) -> {
            boolean enterKey = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN;
            if (actionId == EditorInfo.IME_ACTION_DONE || enterKey) {
                runConsoleLine();
                return true;
            }
            return false;
        });
        consoleRow.addView(consoleInput, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        Button runButton = new Button(this);
        runButton.setText("Run");
        runButton.setOnClickListener(view -> runConsoleLine());
        consoleRow.addView(runButton, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(consoleRow, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return root;
    }

    private void renderTabStrip() {
        tabStrip.removeAllViews();
        for (Tab tab : tabs) {
            LinearLayout chip = new LinearLayout(this);
            chip.setOrientation(LinearLayout.HORIZONTAL);
            chip.setGravity(Gravity.CENTER_VERTICAL);
            chip.setBackgroundColor(tab == currentTab ? Color.WHITE : 0xFFD4D4DA);
            TextView label = new TextView(this);
            label.setText(tab.label());
            label.setTextColor(Color.BLACK);
            label.setPadding(dp(12), dp(10), dp(4), dp(10));
            label.setOnClickListener(view -> switchTo(tab));
            chip.addView(label);
            TextView close = new TextView(this);
            close.setText("×");
            close.setContentDescription("Close tab");
            close.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
            close.setTextColor(0xFF555555);
            close.setPadding(dp(6), dp(6), dp(10), dp(6));
            close.setOnClickListener(view -> closeTab(tab));
            chip.addView(close);
            LinearLayout.LayoutParams chipParams = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT);
            chipParams.setMargins(0, 0, dp(1), 0);
            tabStrip.addView(chip, chipParams);
        }
        TextView newTab = new TextView(this);
        newTab.setText("+");
        newTab.setContentDescription("New tab");
        newTab.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        newTab.setTextColor(Color.BLACK);
        newTab.setPadding(dp(16), dp(4), dp(16), dp(4));
        newTab.setOnClickListener(view -> openTab());
        tabStrip.addView(newTab);
    }

    private void renderCurrentTab() {
        urlField.setText(currentTab.url);
        pageView.setDisplayList(currentTab.displayList, true);
        if (Math.abs(currentTab.displayWidth - layoutWidth()) > 0.5f) {
            relayout(currentTab, true);
        }
        consoleView.setText(currentTab.console);
        consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
    }

    private void openTab() {
        Tab tab = new Tab(nextTabId);
        nextTabId++;
        tabs.add(tab);
        jsThread.execute(() -> {
            tab.jsHandle = JsEngine.tabCreate(jsProcess);
        });
        currentTab = tab;
        renderTabStrip();
        renderCurrentTab();
        urlField.requestFocus();
    }

    private void switchTo(Tab tab) {
        currentTab = tab;
        renderTabStrip();
        renderCurrentTab();
    }

    private void closeTab(Tab tab) {
        int index = tabs.indexOf(tab);
        if (index < 0) {
            return;
        }
        tabs.remove(index);
        destroyTabScript(tab);
        if (tabs.isEmpty()) {
            // Always one tab: an empty strip has no URL bar to type into.
            openTab();
            return;
        }
        if (tab == currentTab) {
            currentTab = tabs.get(Math.min(index, tabs.size() - 1));
            renderCurrentTab();
        }
        renderTabStrip();
    }

    private static void destroyTabScript(Tab tab) {
        tab.closed = true;
        // Queued behind any script or layout still pending for this tab, so the handle is
        // never freed under a running evaluation or layout. Its page, DOM and timers go
        // with it.
        jsThread.execute(() -> {
            if (tab.timerTick != null) {
                tab.timerTick.cancel(false);
                tab.timerTick = null;
            }
            if (tab.jsHandle != 0) {
                JsEngine.tabDestroy(tab.jsHandle);
                tab.jsHandle = 0;
            }
        });
    }

    // A parsed page that will never be shown still owns its C document.
    private static void releaseDocument(Page page) {
        long document = page.documentHandle;
        page.documentHandle = 0;
        if (document != 0) {
            jsThread.execute(() -> Dom.destroy(document));
        }
    }

    // CSS px the page view is wide, or the screen width before the first measure.
    private float layoutWidth() {
        float width = pageView.layoutWidth();
        if (width > 0) {
            return width;
        }
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        return metrics.widthPixels / metrics.density;
    }

    // JS thread only: the tab's document laid out at width. A malformed list (a bug on one
    // side of the seam) shows as a blank page rather than a crash.
    private static DisplayList layoutOnJsThread(Tab tab, float width) {
        if (tab.jsHandle == 0) {
            return DisplayList.EMPTY;
        }
        try {
            return DisplayList.parse(JsEngine.tabLayout(tab.jsHandle, width));
        } catch (IllegalArgumentException malformed) {
            return DisplayList.EMPTY;
        }
    }

    // JS thread: lays the tab out and shows the result (and the title script may have
    // set). Any DOM change made so far is covered, so the dirty flag is cleared first.
    private void layoutAndShow(Tab tab, float width, boolean resetScroll, int generation) {
        JsEngine.tabTakeDirty(tab.jsHandle);
        DisplayList list = layoutOnJsThread(tab, width);
        String title = JsEngine.title(tab.jsHandle);
        runOnUiThread(() -> {
            if (tab.closed || (generation >= 0 && generation != tab.loadGeneration)) {
                return;
            }
            tab.displayList = list;
            tab.displayWidth = width;
            boolean titleChanged = !tab.loading && !title.equals(tab.title);
            if (titleChanged) {
                tab.title = title;
                renderTabStrip();
            }
            if (tab == currentTab) {
                pageView.setDisplayList(list, resetScroll);
            }
        });
    }

    // Re-layout of the document the tab already has (width change, tab switch).
    private void relayout(Tab tab, boolean resetScroll) {
        float width = layoutWidth();
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            layoutAndShow(tab, width, resetScroll, -1);
        });
    }

    // JS thread, at the end of every task that ran page script (page scripts, a console
    // line, a tap, a timer tick): runs timers that are due, sends the console to the UI,
    // asks for a layout at the next frame if the DOM changed, and re-arms the timer tick.
    private void afterScript(Tab tab) {
        long delay = JsEngine.tabRunTimers(tab.jsHandle);
        String logged = JsEngine.takeConsole(tab.jsHandle);
        if (!logged.isEmpty()) {
            runOnUiThread(() -> {
                if (!tab.closed) {
                    appendConsole(tab, logged);
                }
            });
        }
        if (JsEngine.tabTakeDirty(tab.jsHandle)) {
            requestFrameLayout(tab);
        }
        if (tab.timerTick != null) {
            tab.timerTick.cancel(false);
            tab.timerTick = null;
        }
        if (delay >= 0) {
            tab.timerTick = jsThread.schedule(() -> {
                tab.timerTick = null;
                if (!tab.closed && tab.jsHandle != 0) {
                    afterScript(tab);
                }
            }, delay, TimeUnit.MILLISECONDS);
        }
    }

    // JS thread. One layout per frame no matter how many mutations: the first request
    // posts a frame callback, later ones find it pending and do nothing.
    private void requestFrameLayout(Tab tab) {
        if (tab.relayoutPending) {
            return;
        }
        tab.relayoutPending = true;
        runOnUiThread(() -> Choreographer.getInstance().postFrameCallback(frameTimeNanos -> {
            float width = layoutWidth();
            jsThread.execute(() -> {
                tab.relayoutPending = false;
                if (tab.closed || tab.jsHandle == 0) {
                    return;
                }
                layoutAndShow(tab, width, false, -1);
            });
        }));
    }

    // Hands the page's document to the tab (JS thread), which ends the old page; then the
    // page's scripts and load events run, and the result is laid out and shown.
    private void adoptPage(Tab tab, int generation, Page page) {
        long document = page.documentHandle;
        page.documentHandle = 0;
        float width = layoutWidth();
        String url = page.finalUrl;
        boolean runScripts = page.error == null;
        List<PageScripts.Script> scripts = new ArrayList<>(page.scripts);
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                if (document != 0) {
                    Dom.destroy(document);
                }
                return;
            }
            JsEngine.tabNavigate(tab.jsHandle, document, url);
            if (runScripts) {
                PageScripts.run(tab.jsHandle, scripts);
            }
            layoutAndShow(tab, width, true, generation);
            afterScript(tab);
        });
    }

    // Every tap runs the page's click listeners first; the link default action (or the
    // finger-slop link when the tap hit nothing) follows unless a listener prevented it.
    private void onPageTapped(float pageX, float pageY, String nearbyHref) {
        Tab tab = currentTab;
        if (tab == null) {
            return;
        }
        int generation = tab.loadGeneration;
        // The width the visible list was laid out at, so the hit test sees the same lines.
        float width = tab.displayWidth > 0 ? tab.displayWidth : layoutWidth();
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            JsEngine.Click click = JsEngine.click(tab.jsHandle, width, pageX, pageY);
            afterScript(tab);
            String href = click.outcome == JsEngine.CLICK_FOLLOW ? click.href : (click.outcome == JsEngine.CLICK_HIT_NOTHING ? nearbyHref : null);
            if (href == null) {
                return;
            }
            runOnUiThread(() -> {
                if (!tab.closed && generation == tab.loadGeneration) {
                    onLinkTapped(tab, href);
                }
            });
        });
    }

    private void onLinkTapped(Tab tab, String href) {
        if (href.trim().startsWith("#")) {
            // Same-document fragment: there are no anchor positions to scroll to yet.
            return;
        }
        String target = Page.resolveLink(tab.baseUrl, href);
        if (target == null) {
            appendConsole(tab, "[link not followed: " + href + "]\n");
            return;
        }
        navigate(tab, target, true);
    }

    // Replaces the tab's page with a short message, through the same parse and layout.
    private void showMessage(Tab tab, String heading, String detail) {
        tab.loadGeneration++;
        int generation = tab.loadGeneration;
        String url = tab.url;
        networkPool.execute(() -> {
            Page page = Page.message(url, heading, detail);
            Dom.parsePage(page);
            runOnUiThread(() -> showPage(tab, generation, page));
        });
    }

    private void hideKeyboard(View view) {
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.hideSoftInputFromWindow(view.getWindowToken(), 0);
        }
    }

    private void navigateFromUrlField() {
        String url = Page.normalizeTypedUrl(urlField.getText().toString());
        if (url == null) {
            showMessage(currentTab, "Not a web address", urlField.getText().toString());
            return;
        }
        hideKeyboard(urlField);
        urlField.clearFocus();
        navigate(currentTab, url, true);
    }

    private void goBack() {
        if (currentTab == null || currentTab.backHistory.isEmpty()) {
            // Nothing to go back to in this tab: leave the app but keep it (and its tabs)
            // alive, the way a browser's back behaves at the start of history.
            moveTaskToBack(true);
            return;
        }
        String previous = currentTab.backHistory.remove(currentTab.backHistory.size() - 1);
        navigate(currentTab, previous, false);
    }

    private void navigate(Tab tab, String url, boolean pushHistory) {
        if (pushHistory && !tab.url.isEmpty() && !tab.url.equals(url)) {
            tab.backHistory.add(tab.url);
        }
        tab.url = url;
        tab.title = "";
        tab.loading = true;
        tab.loadGeneration++;
        int generation = tab.loadGeneration;
        if (tab == currentTab) {
            // The old page stays on screen until the new one is laid out.
            urlField.setText(url);
        }
        renderTabStrip();
        networkPool.execute(() -> {
            Page loaded = Page.load(url);
            Page page = loaded;
            if (loaded.error != null) {
                page = Page.message(url, "Could not load this page", url + "\n" + loaded.error);
                page.error = loaded.error;
            } else if (loaded.status >= 400 && loaded.html.trim().isEmpty()) {
                page = Page.message(loaded.finalUrl, "HTTP " + loaded.status, loaded.finalUrl);
                page.status = loaded.status;
            }
            Dom.parsePage(page);
            if (page.error == null) {
                PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), Page::fetchScript);
            }
            Page parsed = page;
            runOnUiThread(() -> showPage(tab, generation, parsed));
        });
    }

    private void showPage(Tab tab, int generation, Page page) {
        if (tab.closed || generation != tab.loadGeneration) {
            releaseDocument(page);
            return;
        }
        // Keep the redirect target in the bar so back and reload use the real address; the
        // history entry is still whatever was navigated from.
        tab.url = page.finalUrl;
        tab.title = page.title;
        tab.baseUrl = page.baseUrl();
        tab.loading = false;
        if (tab == currentTab) {
            urlField.setText(tab.url);
        }
        renderTabStrip();
        if (page.status >= 400) {
            appendConsole(tab, "[HTTP " + page.status + " for " + page.finalUrl + "]\n");
        }
        adoptPage(tab, generation, page);
    }

    private void runConsoleLine() {
        String source = consoleInput.getText().toString();
        if (source.trim().isEmpty()) {
            return;
        }
        consoleInput.setText("");
        Tab tab = currentTab;
        appendConsole(tab, "> " + source + "\n");
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            JsEngine.Result result = JsEngine.evaluate(tab.jsHandle, source, "<console>");
            String logged = JsEngine.takeConsole(tab.jsHandle);
            String line = (result.isException ? "Uncaught " : "< ") + result.text + "\n";
            runOnUiThread(() -> {
                if (!tab.closed) {
                    appendConsole(tab, logged + line);
                }
            });
            // A console line can change the page like any script.
            afterScript(tab);
        });
    }

    private void appendConsole(Tab tab, String text) {
        tab.appendConsole(text);
        if (tab == currentTab) {
            consoleView.setText(tab.console);
            consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
        }
    }
}
