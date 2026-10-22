package dev.meliksah.browser;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextWatcher;
import android.util.TypedValue;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.PopupMenu;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.io.File;
import java.io.IOException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

// The whole shell: the page, and one bottom toolbar within thumb reach (back, the URL /
// title field, the tab count that opens the tab strip, the console toggle). There is no
// top bar any more: everything it held is in the bottom bar or one tap from it, and the
// page gets the space. Swipes on the bottom bar: up focuses the URL field, left/right
// switch tabs. Long-press back goes forward.
//
// Threads, one job each:
//   UI thread      owns the views and every Tab field the JS thread does not (Tab.java).
//   JS thread      owns the QuickJS process and every tab's jsHandle (console + current
//                  page: runtime, DOM, listeners, timers), runs scripts, timers, click
//                  dispatch and layout. One thread for all tabs, so a page stuck in a loop
//                  delays other tabs until the budget cuts it off (5 s per script, console
//                  line or event dispatch, 50 ms per timer callback; js_seam.c).
//   network pool   reads stored pages, fetches pages and their external scripts, parses
//                  them into fresh documents nobody else can see yet, saves fresh pages
//                  to the store; touches neither views nor JS.
//   io thread      writes the session file, so onPause and navigations never wait on fsync.
//
// A document's life: parsed on the network pool (Page.documentHandle), carried to the UI
// thread inside the Page, then handed to the JS thread in adoptPage, where tabNavigate
// gives it to the tab: the tab's previous page dies in that same call. Every path that
// drops a Page with a document still attached queues Dom.destroy on the JS thread
// (releaseDocument), so no exit leaks the arena.
//
// Re-layout after script: every JS-thread task ends in afterScript, which asks for a
// layout when the DOM changed. The request waits for the next Choreographer frame, and
// every change made before that frame rides along: at most one layout per frame per tab.
//
// Persistence: the session (tabs, history with scroll per entry, console text) is saved
// on every navigation, tab change and onPause, and restored on a cold start. Back, forward
// and restore show the stored copy of a page first and revalidate it from the network.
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
    // A page's external scripts download here while its stylesheets download on the network
    // thread, so the first paint waits for the sheets only. Threads come and go with use.
    private static final ExecutorService scriptFetchPool = Executors.newCachedThreadPool(runnable -> {
        Thread thread = new Thread(runnable, "script-fetch");
        thread.setDaemon(true);
        return thread;
    });
    private static final ExecutorService ioThread = Executors.newSingleThreadExecutor();
    private static long jsProcess;
    // Device px per CSS px, for decode sizes (set once in onCreate).
    private static float imageDensity = 1;
    // Font metrics go to C once per process, before the first layout (same thread).
    private static boolean fontMetricsSent;
    // Process lifetime; made on the first onCreate (it needs the files dir).
    private static PageStore pageStore;

    private static final int NAVIGATE_NEW = 0;
    private static final int NAVIGATE_BACK = 1;
    private static final int NAVIGATE_FORWARD = 2;
    private static final int NAVIGATE_RESTORE = 3;
    // location.replace(): loads like NEW but takes the current entry's place.
    private static final int NAVIGATE_REPLACE = 4;

    private final List<Tab> tabs = new ArrayList<>();
    private Tab currentTab;
    private int nextTabId = 1;

    private PageView pageView;
    private TextView statusLine;
    private LinearLayout consolePanel;
    private TextView consoleView;
    private ScrollView consoleScroll;
    private EditText consoleInput;
    private HorizontalScrollView tabStripScroll;
    private LinearLayout tabStrip;
    private BottomBar bottomBar;
    // The load bar: a 3 dp strip above the bottom bar; its fill is scaled to the progress.
    private FrameLayout loadBar;
    private View loadBarFill;
    private Button backButton;
    private EditText urlField;
    // The one platform text field behind every page field: the focused form control's
    // value, caret and IME composition live here while it has focus, and every change is
    // mirrored into the page (JsEngine.tabEdit). See NOTES.md "Forms".
    private FieldMirror fieldMirror;
    // UI thread: the shell itself is writing the mirror (page -> field), so its watcher
    // must not send that back as an edit.
    private boolean mirrorUpdating;
    // Session.SEARCH_*: what the URL bar searches with; saved in the session file.
    private int searchEngine = Session.SEARCH_GOOGLE;
    // The custom engine's URL template ("" when none). Static so recordNavigation (static)
    // can redact it; UI thread writes, any thread reads.
    private static volatile String customSearchTemplate = "";
    private Button tabsButton;
    private OnBackInvokedCallback backCallback;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // Once per process, before the first request: the UA and Accept-Language every
        // request sends, which navigator.userAgent / languages (environmentJson) repeat.
        Page.userAgent = Page.chromeUserAgent(Build.VERSION.RELEASE, Build.MODEL);
        Page.acceptLanguage = Page.acceptLanguageFrom(localeTags());
        imageDensity = getResources().getDisplayMetrics().density;
        String environment = environmentJson();
        File cookieFile = new File(getFilesDir(), COOKIE_FILE_NAME);
        File scriptCache = new File(getCacheDir(), "scripts");
        jsThread.execute(() -> {
            if (jsProcess == 0) {
                jsProcess = JsEngine.processCreate();
                // A missing or damaged file is an empty jar (cookieLoad checks magic,
                // version, length and CRC, and loads all or nothing).
                if (cookieFile.isFile()) {
                    try {
                        JsEngine.cookieLoad(jsProcess, java.nio.file.Files.readAllBytes(cookieFile.toPath()));
                    } catch (IOException unreadable) {
                        // empty jar
                    }
                }
                Page.cookieProcess = jsProcess;
                // Compiled scripts kept across visits and restarts, in the cache dir (Android
                // may clear it; a missing file is a compile, nothing more).
                if (!JsEngine.processSetScriptCache(jsProcess, scriptCache.getPath(), SCRIPT_CACHE_BYTES)) {
                    android.util.Log.e("browser", "script cache unavailable; scripts compile on every visit");
                }
                // Module imports through JsEngine.loadModule (Page.fetchScript by default).
                if (!JsEngine.processSetModuleLoader(jsProcess)) {
                    android.util.Log.e("browser", "module loader not installed; module imports will fail");
                }
                // The web-globals prelude ships as an asset (the file edited is the file
                // that runs); without it pages still run, minus navigator & co.
                byte[] prelude = readAsset("prelude.js");
                if (prelude == null || !JsEngine.processSetPrelude(jsProcess, prelude)) {
                    android.util.Log.e("browser", "prelude.js missing or does not compile");
                }
                for (String module : JsEngine.PRELUDE_MODULES) {
                    byte[] source = readAsset(module + ".js");
                    if (source == null || !JsEngine.processAddModule(jsProcess, module, source)) {
                        android.util.Log.e("browser", module + ".js missing or does not compile");
                    }
                }
                JsEngine.setEnvironment(jsProcess, environment);
            }
            if (!fontMetricsSent) {
                Dom.setFontMetrics(PageView.measureFontMetrics());
                fontMetricsSent = true;
            }
        });
        if (pageStore == null) {
            pageStore = new PageStore(new File(getFilesDir(), "pages"), PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
        }
        setContentView(buildLayout());
        // Edge to edge (target 35+) puts the white root behind the status and navigation
        // bars, and Theme.Material.Light still asks for light (white) system icons: on the
        // owner's phone the clock and icons vanished and only the battery percentage, drawn
        // dark inside its white pill, showed through as a stray "73" at the top right.
        // Dark icons on our light background fix it.
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().getInsetsController().setSystemBarsAppearance(
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                            | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS,
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                            | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
        } else {
            getWindow().getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR);
        }
        // A few KB, read once at startup on the UI thread; the host measurement for 10 tabs
        // x 20 entries is in NOTES.md.
        installCrashHandlers();
        Session saved = Session.load(getFilesDir());
        if (saved != null && !saved.tabs.isEmpty()) {
            searchEngine = saved.searchEngine;
            customSearchTemplate = saved.customSearchTemplate;
            restoreSession(saved);
        } else {
            openTab();
        }
        offerCrashLog();
        openTrainingTabs();
        if (Build.VERSION.SDK_INT >= 33) {
            // Apps targeting 36 get predictive back: onBackPressed is no longer called.
            backCallback = this::goBack;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        }
    }

    @Override
    protected void onPause() {
        saveSession();
        saveCookies();
        super.onPause();
    }

    static final String COOKIE_FILE_NAME = "cookies.bin";
    // The bytecode cache's cap: see NOTES.md "#63" for the sizes it was chosen from.
    static final long SCRIPT_CACHE_BYTES = 64L << 20;

    // The jar's persistent cookies, written like the session file (temp file, fsync, rename)
    // on the io thread. The jar has its own lock, so reading it here is safe.
    private void saveCookies() {
        long process = jsProcess;
        if (process == 0) {
            return;
        }
        File directory = getFilesDir();
        ioThread.execute(() -> {
            byte[] bytes = JsEngine.cookieSave(process);
            if (bytes == null) {
                return;
            }
            try {
                Session.writeAtomically(directory, COOKIE_FILE_NAME, bytes);
            } catch (IOException failure) {
                // Keep the previous file; the next pause tries again.
            }
        });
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

    // ---- layout ---------------------------------------------------------------------

    // The toolbar row. It recognises swipes itself (intercepting only once a drag passes
    // the touch slop, so taps still reach its buttons and field) and leaves the decision
    // of what a swipe means to the activity.
    static final class BottomBar extends LinearLayout {
        static final int SWIPE_UP = 0;
        static final int SWIPE_LEFT = 1;
        static final int SWIPE_RIGHT = 2;

        interface SwipeListener {
            void onSwipe(int direction);
        }

        private final int touchSlop;
        private final float minimumSwipe;
        private float downX;
        private float downY;
        private boolean swiping;
        SwipeListener listener;
        // Off while the URL field is being edited: a drag there selects text.
        boolean swipesEnabled = true;

        BottomBar(Context context) {
            super(context);
            touchSlop = ViewConfiguration.get(context).getScaledTouchSlop();
            minimumSwipe = 48 * context.getResources().getDisplayMetrics().density;
        }

        @Override
        public boolean onInterceptTouchEvent(MotionEvent event) {
            if (!swipesEnabled) {
                return false;
            }
            if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                downX = event.getX();
                downY = event.getY();
                swiping = false;
                return false;
            }
            if (event.getActionMasked() == MotionEvent.ACTION_MOVE) {
                float moveX = event.getX() - downX;
                float moveY = event.getY() - downY;
                if (Math.abs(moveX) > touchSlop || Math.abs(moveY) > touchSlop) {
                    swiping = true;
                    return true;
                }
            }
            return false;
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    // Down on the bar's own background (no child took it).
                    downX = event.getX();
                    downY = event.getY();
                    swiping = false;
                    return swipesEnabled;
                case MotionEvent.ACTION_MOVE:
                    if (Math.abs(event.getX() - downX) > touchSlop || Math.abs(event.getY() - downY) > touchSlop) {
                        swiping = true;
                    }
                    return true;
                case MotionEvent.ACTION_UP: {
                    float moveX = event.getX() - downX;
                    float moveY = event.getY() - downY;
                    if (swiping && listener != null) {
                        if (-moveY > minimumSwipe && -moveY > Math.abs(moveX)) {
                            listener.onSwipe(SWIPE_UP);
                        } else if (Math.abs(moveX) > minimumSwipe && Math.abs(moveX) > Math.abs(moveY)) {
                            listener.onSwipe(moveX < 0 ? SWIPE_LEFT : SWIPE_RIGHT);
                        }
                    }
                    swiping = false;
                    return true;
                }
                case MotionEvent.ACTION_CANCEL:
                    swiping = false;
                    return true;
                default:
                    return true;
            }
        }
    }

    private View buildLayout() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.WHITE);
        // Target 35+ draws edge to edge; pad by the system bars and the keyboard ourselves.
        // The bottom also clears the system gesture area, so a swipe that starts on the
        // toolbar is ours and not the system's home gesture.
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            int left;
            int top;
            int right;
            int bottom;
            if (Build.VERSION.SDK_INT >= 30) {
                android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.ime());
                android.graphics.Insets gestures = insets.getInsets(WindowInsets.Type.mandatorySystemGestures());
                left = bars.left;
                top = bars.top;
                right = bars.right;
                bottom = Math.max(bars.bottom, gestures.bottom);
            } else {
                left = insets.getSystemWindowInsetLeft();
                top = insets.getSystemWindowInsetTop();
                right = insets.getSystemWindowInsetRight();
                bottom = insets.getSystemWindowInsetBottom();
                if (Build.VERSION.SDK_INT == 29) {
                    bottom = Math.max(bottom, insets.getMandatorySystemGestureInsets().bottom);
                }
            }
            view.setPadding(left, top, right, bottom);
            return insets;
        });

        pageView = new PageView(this);
        pageView.setTapListener(this::onPageTapped);
        pageView.setWidthListener(() -> {
            if (currentTab != null) {
                relayout(currentTab);
            }
        });
        pageView.setShrinkListener(this::revealFocusedField);
        pageView.setScrollListener(this::onPageScrolled);
        fieldMirror = buildFieldMirror();
        // The mirror sits under the page, 1 px and transparent: it must be a real, attached,
        // focusable view for the IME to talk to, but the page draws the field the user sees.
        FrameLayout pageFrame = new FrameLayout(this);
        pageFrame.addView(fieldMirror, new FrameLayout.LayoutParams(1, 1));
        pageFrame.addView(pageView, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        root.addView(pageFrame, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));

        statusLine = new TextView(this);
        statusLine.setBackgroundColor(0xFFFFF4C2);
        statusLine.setTextColor(0xFF5A4A00);
        statusLine.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        statusLine.setPadding(dp(10), dp(3), dp(10), dp(3));
        statusLine.setVisibility(View.GONE);
        root.addView(statusLine, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        consolePanel = new LinearLayout(this);
        consolePanel.setOrientation(LinearLayout.VERTICAL);
        consolePanel.setVisibility(View.GONE);
        consoleScroll = new ScrollView(this);
        consoleScroll.setBackgroundColor(0xFF1E1E24);
        consoleView = new TextView(this);
        consoleView.setTypeface(Typeface.MONOSPACE);
        consoleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        consoleView.setTextColor(0xFFE0E0E0);
        consoleView.setTextIsSelectable(true);
        consoleView.setPadding(dp(8), dp(4), dp(8), dp(4));
        consoleScroll.addView(consoleView);
        consolePanel.addView(consoleScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(160)));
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
        Button exportButton = new Button(this);
        exportButton.setText("Log");
        exportButton.setContentDescription("Export error log");
        exportButton.setOnClickListener(view -> exportErrorLog(null));
        consoleRow.addView(exportButton, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        consolePanel.addView(consoleRow, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(consolePanel, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        tabStripScroll = new HorizontalScrollView(this);
        tabStripScroll.setBackgroundColor(0xFFE8E8EC);
        tabStripScroll.setVisibility(View.GONE);
        tabStrip = new LinearLayout(this);
        tabStrip.setOrientation(LinearLayout.HORIZONTAL);
        tabStripScroll.addView(tabStrip);
        root.addView(tabStripScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadBar = new FrameLayout(this);
        loadBar.setBackgroundColor(0xFFF2F2F5);
        loadBarFill = new View(this);
        loadBarFill.setBackgroundColor(0xFF1A73E8);
        loadBarFill.setPivotX(0);
        loadBar.addView(loadBarFill, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        loadBar.setVisibility(View.INVISIBLE);
        root.addView(loadBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(3)));

        bottomBar = new BottomBar(this);
        bottomBar.setOrientation(LinearLayout.HORIZONTAL);
        bottomBar.setGravity(Gravity.CENTER_VERTICAL);
        bottomBar.setBackgroundColor(0xFFF2F2F5);
        bottomBar.setPadding(dp(2), dp(4), dp(2), dp(4));
        bottomBar.listener = this::onBottomBarSwipe;
        backButton = new Button(this);
        backButton.setText("←");
        backButton.setContentDescription("Back (long press: forward)");
        backButton.setOnClickListener(view -> goBack());
        backButton.setOnLongClickListener(view -> {
            goForward();
            return true;
        });
        bottomBar.addView(backButton, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        urlField = new EditText(this);
        urlField.setSingleLine(true);
        urlField.setHint("Search or type a URL");
        urlField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        urlField.setImeOptions(EditorInfo.IME_ACTION_GO);
        urlField.setSelectAllOnFocus(true);
        urlField.setOnFocusChangeListener((view, focused) -> {
            // Editing shows the URL; at rest the field shows the page title.
            bottomBar.swipesEnabled = !focused;
            showAddress();
        });
        urlField.setOnEditorActionListener((view, actionId, event) -> {
            boolean enterKey = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN;
            if (actionId == EditorInfo.IME_ACTION_GO || enterKey) {
                navigateFromUrlField();
                return true;
            }
            return false;
        });
        urlField.setOnLongClickListener(view -> {
            showSearchEngineMenu();
            return true;
        });
        bottomBar.addView(urlField, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        tabsButton = new Button(this);
        tabsButton.setContentDescription("Tabs");
        tabsButton.setOnClickListener(view -> togglePanel(tabStripScroll));
        bottomBar.addView(tabsButton, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        Button consoleButton = new Button(this);
        consoleButton.setText(">_");
        consoleButton.setContentDescription("JavaScript console");
        consoleButton.setOnClickListener(view -> togglePanel(consolePanel));
        bottomBar.addView(consoleButton, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(bottomBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return root;
    }

    private void togglePanel(View panel) {
        panel.setVisibility(panel.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
        if (panel == consolePanel && panel.getVisibility() == View.VISIBLE) {
            consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
        }
    }

    private void onBottomBarSwipe(int direction) {
        if (direction == BottomBar.SWIPE_UP) {
            urlField.requestFocus();
            InputMethodManager manager = getSystemService(InputMethodManager.class);
            if (manager != null) {
                manager.showSoftInput(urlField, InputMethodManager.SHOW_IMPLICIT);
            }
            return;
        }
        int index = tabs.indexOf(currentTab);
        int next = direction == BottomBar.SWIPE_LEFT ? index + 1 : index - 1;
        if (next >= 0 && next < tabs.size()) {
            switchTo(tabs.get(next));
        }
    }

    // ---- tabs -----------------------------------------------------------------------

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
        tabsButton.setText(String.valueOf(tabs.size()));
    }

    // The field at rest shows where you are (title, else the URL); while editing, the URL.
    private void showAddress() {
        if (currentTab == null) {
            return;
        }
        if (urlField.hasFocus()) {
            urlField.setText(currentTab.url());
            urlField.selectAll();
        } else {
            urlField.setText(currentTab.loading || currentTab.title.isEmpty() ? currentTab.url() : currentTab.title);
        }
        backButton.setEnabled(currentTab.historyIndex > 0 || currentTab.historyIndex < currentTab.history.size() - 1);
    }

    // INVISIBLE, not GONE, when idle: the strip keeps its 3 dp so the page does not jump.
    private void showProgress() {
        float progress = currentTab == null ? 0 : currentTab.progress;
        boolean shown = progress > 0 && progress < 1;
        loadBar.setVisibility(shown ? View.VISIBLE : View.INVISIBLE);
        loadBarFill.setScaleX(shown ? progress : 0);
    }

    // Any thread: moves tab's load bar forward for the load `generation` (a stale load's
    // progress is dropped).
    private void reportProgress(Tab tab, int generation, float progress) {
        runOnUiThread(() -> {
            if (tab.closed || generation != tab.loadGeneration || progress <= tab.progress) {
                return;
            }
            tab.progress = progress;
            if (tab == currentTab) {
                showProgress();
            }
        });
    }

    private void showStatus() {
        boolean shown = currentTab != null && !currentTab.status.isEmpty();
        statusLine.setVisibility(shown ? View.VISIBLE : View.GONE);
        if (shown) {
            statusLine.setText(currentTab.status);
        }
    }

    private void renderCurrentTab() {
        showAddress();
        showStatus();
        showProgress();
        Session.Entry entry = currentTab.current();
        pageView.setPageWidth(currentTab.pageWidth);
        pageView.setImages(imagesOf(currentTab).bitmaps);
        pageView.setDisplayList(currentTab.displayList, entry == null ? 0 : entry.scrollY);
        if (Math.abs(currentTab.displayWidth - layoutWidth()) > 0.5f) {
            relayout(currentTab);
        }
        consoleView.setText(currentTab.console);
        consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
    }

    // The pgo-gen build (scripts/build.sh --variant pgo-gen) opens its training set
    // (scripts/pgo-training.txt, packed as an asset) as tabs on its first start: Speedometer and
    // real page loads are what its profile should describe.
    private void openTrainingTabs() {
        if (!JsEngine.buildVariant().equals("pgo-gen")) {
            return;
        }
        File opened = new File(getFilesDir(), "pgo-training-opened");
        byte[] list = readAsset("pgo-training.txt");
        if (opened.exists() || list == null) {
            return;
        }
        for (String line : new String(list, java.nio.charset.StandardCharsets.UTF_8).split("\n")) {
            String url = line.trim();
            if (url.isEmpty() || url.startsWith("#")) {
                continue;
            }
            openTab();
            navigate(currentTab, url, NAVIGATE_NEW);
        }
        try {
            opened.createNewFile();
        } catch (IOException ignored) {
            // opens them again next start: harmless
        }
    }

    private Tab newTab() {
        Tab tab = new Tab(nextTabId);
        nextTabId++;
        tabs.add(tab);
        jsThread.execute(() -> {
            tab.jsHandle = JsEngine.tabCreate(jsProcess);
        });
        return tab;
    }

    private void openTab() {
        rememberScroll(currentTab);
        currentTab = newTab();
        renderTabStrip();
        renderCurrentTab();
        urlField.requestFocus();
        saveSession();
    }

    private void switchTo(Tab tab) {
        if (tab == currentTab) {
            return;
        }
        rememberScroll(currentTab);
        currentTab = tab;
        renderTabStrip();
        renderCurrentTab();
        if (!tab.loaded && tab.current() != null) {
            navigate(tab, tab.url(), NAVIGATE_RESTORE);
        }
        saveSession();
    }

    private void closeTab(Tab tab) {
        int index = tabs.indexOf(tab);
        if (index < 0) {
            return;
        }
        tabs.remove(index);
        destroyTabScript(tab);
        // The tab's images die with it: fetches stop, bitmaps go (UI thread, here).
        TabImages images = tabImages.remove(tab);
        if (images != null) {
            if (images.pool != null) {
                images.pool.shutdownNow();
            }
            for (int bitmap = 0; bitmap < images.bitmaps.size(); bitmap++) {
                images.bitmaps.valueAt(bitmap).recycle();
            }
            images.bitmaps.clear();
        }
        if (tabs.isEmpty()) {
            // Always one tab: an empty strip has no URL field to type into.
            currentTab = null;
            openTab();
            return;
        }
        if (tab == currentTab) {
            currentTab = tabs.get(Math.min(index, tabs.size() - 1));
            renderCurrentTab();
            if (!currentTab.loaded && currentTab.current() != null) {
                navigate(currentTab, currentTab.url(), NAVIGATE_RESTORE);
            }
        }
        renderTabStrip();
        saveSession();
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

    // ---- session --------------------------------------------------------------------

    // While a page is loading the previous one is still on screen; its scroll position
    // must not land in the new entry.
    private void rememberScroll(Tab tab) {
        if (tab != null && tab == currentTab && tab.current() != null && tab.loaded && !tab.loading) {
            tab.current().scrollY = pageView.scrollCssY();
        }
    }

    // Snapshot on the UI thread (it owns the tabs), write on the io thread.
    private void saveSession() {
        if (tabs.isEmpty()) {
            return;
        }
        rememberScroll(currentTab);
        Session session = new Session();
        for (Tab tab : tabs) {
            Session.TabState state = new Session.TabState();
            for (Session.Entry entry : tab.history) {
                state.history.add(new Session.Entry(entry.url, entry.title, entry.scrollY));
            }
            state.index = tab.historyIndex;
            state.console = tab.console.toString();
            session.tabs.add(state);
        }
        session.active = Math.max(0, tabs.indexOf(currentTab));
        session.searchEngine = searchEngine;
        session.customSearchTemplate = customSearchTemplate;
        byte[] bytes = Session.encode(session);
        File directory = getFilesDir();
        ioThread.execute(() -> {
            try {
                Session.writeAtomically(directory, Session.FILE_NAME, bytes);
            } catch (IOException failure) {
                // Nothing to do but keep the previous file; the next save tries again.
            }
        });
    }

    private void restoreSession(Session saved) {
        for (Session.TabState state : saved.tabs) {
            Tab tab = newTab();
            tab.history.addAll(state.history);
            tab.historyIndex = state.index;
            tab.appendConsole(state.console);
            Session.Entry entry = tab.current();
            tab.title = entry == null ? "" : entry.title;
            tab.loaded = entry == null;
        }
        currentTab = tabs.get(saved.active);
        renderTabStrip();
        renderCurrentTab();
        if (!currentTab.loaded) {
            navigate(currentTab, currentTab.url(), NAVIGATE_RESTORE);
        }
    }

    // ---- layout and the JS thread ---------------------------------------------------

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
        float device = metrics.widthPixels / metrics.density;
        return currentTab != null && currentTab.pageWidth > device ? currentTab.pageWidth : device;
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
    // scrollCssY: PageView.KEEP_SCROLL, or where a newly shown page starts.
    private void layoutAndShow(Tab tab, float width, int scrollCssY, int generation) {
        JsEngine.tabTakeDirty(tab.jsHandle);
        DisplayList list = layoutOnJsThread(tab, width);
        pumpImages(tab, width);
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
                if (tab.current() != null) {
                    tab.current().title = title;
                }
                renderTabStrip();
            }
            if (tab == currentTab) {
                pageView.setImages(imagesOf(tab).bitmaps);
                pageView.setDisplayList(list, scrollCssY);
                onPageScrolled();
                if (titleChanged) {
                    showAddress();
                }
            } else if (scrollCssY != PageView.KEEP_SCROLL && tab.current() != null) {
                tab.current().scrollY = scrollCssY;
            }
        });
    }

    // Re-layout of the document the tab already has (width change, tab switch).
    private void relayout(Tab tab) {
        float width = layoutWidth();
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            layoutAndShow(tab, width, PageView.KEEP_SCROLL, -1);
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
        pollForms(tab);
        pollRequests(tab);
        pollNet(tab);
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
                layoutAndShow(tab, width, PageView.KEEP_SCROLL, -1);
            });
        }));
    }

    // Hands the page's document to the tab (JS thread), which ends the old page; then the
    // page's scripts and load events run, and the result is laid out and shown.
    private void adoptPage(Tab tab, int generation, Page page, int scrollCssY) {
        long document = page.documentHandle;
        page.documentHandle = 0;
        float width = layoutWidth();
        String url = page.finalUrl;
        boolean runScripts = page.error == null && !page.scriptsPending;
        List<PageScripts.Script> scripts = new ArrayList<>(page.scripts);
        List<byte[]> stylesheets = new ArrayList<>(page.stylesheets);
        List<String> stylesheetFailures = new ArrayList<>(page.stylesheetFailures);
        int historyLength = tab.history.size();
        long[] timing = {page.fetchStartedAt, page.responseStartedAt, page.responseEndedAt};
        float viewportWidth = pageView.layoutWidth();
        float viewportHeight = pageView.heightCss();
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                if (document != 0) {
                    Dom.destroy(document);
                }
                return;
            }
            resetImages(tab);
            JsEngine.tabSetNavigationTiming(tab.jsHandle, timing[0], timing[1], timing[2]);
            JsEngine.tabNavigate(tab.jsHandle, document, url);
            tab.focusGeneration = -1;
            JsEngine.tabSetHistoryLength(tab.jsHandle, historyLength);
            // Scripts read innerWidth/innerHeight before the first layout; scroll starts at 0.
            JsEngine.tabSetViewport(tab.jsHandle, viewportWidth, viewportHeight, 0, 0);
            // Linked stylesheets join the cascade in document order before any script runs,
            // so getComputedStyle and offset* see the page as styled.
            for (int ordinal = 0; ordinal < stylesheets.size(); ordinal++) {
                if (stylesheets.get(ordinal) != null) {
                    JsEngine.tabSetLinkSheet(tab.jsHandle, ordinal, stylesheets.get(ordinal));
                }
            }
            for (String failure : stylesheetFailures) {
                JsEngine.note(tab.jsHandle, "[stylesheet not loaded: " + failure + "]");
            }
            if (runScripts) {
                PageScripts.run(tab.jsHandle, scripts);
            }
            layoutAndShow(tab, width, scrollCssY, generation);
            afterScript(tab);
            reportProgress(tab, generation, runScripts || page.error != null ? 1f : 0.8f);
        });
    }

    // ---- taps and links -------------------------------------------------------------

    // Every tap runs the page's click listeners first; the link default action (or the
    // finger-slop link when the tap hit nothing) follows unless a listener prevented it.
    private void onPageTapped(float pageX, float pageY, String nearbyHref) {
        Tab tab = currentTab;
        if (tab == null) {
            return;
        }
        if (urlField.hasFocus()) {
            urlField.clearFocus();
            hideKeyboard(urlField);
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
            // Tapping the field that already has focus moves no focus, so pollForms stays
            // quiet; the keyboard may have been dismissed with back, so ask for it again.
            JsEngine.FormState form = JsEngine.formState(tab.jsHandle);
            if (form.focused >= 0 && isTextKind(form.focusedKind)) {
                runOnUiThread(() -> {
                    if (tab == currentTab && fieldMirror.hasFocus()) {
                        showKeyboard(fieldMirror);
                    }
                });
            }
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
        navigate(tab, target, NAVIGATE_NEW);
    }

    // Replaces the tab's page with a short message, through the same parse and layout.
    // History is left alone: the message stands in for the current entry.
    private void showMessage(Tab tab, String heading, String detail) {
        tab.loadGeneration++;
        int generation = tab.loadGeneration;
        String url = tab.url();
        networkPool.execute(() -> {
            Page page = Page.message(url, heading, detail);
            Dom.parsePage(page);
            runOnUiThread(() -> showPage(tab, generation, page, 0));
        });
    }

    private void hideKeyboard(View view) {
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.hideSoftInputFromWindow(view.getWindowToken(), 0);
        }
    }

    private void navigateFromUrlField() {
        String typed = urlField.getText().toString();
        // An address navigates; anything else is a search with the chosen engine.
        String url = Page.typedToUrl(typed, searchEngine, customSearchTemplate);
        hideKeyboard(urlField);
        urlField.clearFocus();
        if (url == null) {
            return;
        }
        navigate(currentTab, url, NAVIGATE_NEW);
    }

    private void goBack() {
        if (currentTab == null || currentTab.historyIndex <= 0) {
            // Nothing to go back to in this tab: leave the app but keep it (and its tabs)
            // alive, the way a browser's back behaves at the start of history.
            moveTaskToBack(true);
            return;
        }
        if (moveInDocument(currentTab, -1)) {
            return;
        }
        navigate(currentTab, null, NAVIGATE_BACK);
    }

    private void goForward() {
        if (currentTab != null && currentTab.historyIndex < currentTab.history.size() - 1) {
            if (moveInDocument(currentTab, 1)) {
                return;
            }
            navigate(currentTab, null, NAVIGATE_FORWARD);
        }
    }

    // Back/forward between entries of one document that differ only in the fragment (an
    // in-page link, location.hash): no load, the page keeps its state and gets hashchange.
    // Speedometer's results live only in the page: loading index.html#summary again would
    // throw them away. Entries made by pushState with another path still load (no popstate).
    private boolean moveInDocument(Tab tab, int delta) {
        Session.Entry from = tab.current();
        int index = tab.historyIndex + delta;
        if (from == null || index < 0 || index >= tab.history.size() || tab.jsHandle == 0) {
            return false;
        }
        String target = tab.history.get(index).url;
        int fromHash = from.url.indexOf('#');
        int targetHash = target.indexOf('#');
        String fromDocument = fromHash < 0 ? from.url : from.url.substring(0, fromHash);
        String targetDocument = targetHash < 0 ? target : target.substring(0, targetHash);
        if (targetHash < 0 || !fromDocument.equals(targetDocument) || from.url.equals(target)) {
            return false;
        }
        rememberScroll(tab);
        tab.historyIndex = index;
        StringBuilder quoted = new StringBuilder("\"");
        for (int at = 0; at < target.length(); at++) {
            char character = target.charAt(at);
            if (character == '"' || character == '\\') {
                quoted.append('\\').append(character);
            } else if (character < 0x20) {
                quoted.append(String.format(Locale.ROOT, "\\u%04x", (int) character));
            } else {
                quoted.append(character);
            }
        }
        quoted.append('"');
        // location.replace: the URL changes and hashchange is queued; the replace request it
        // sends renames the entry we just moved to, to the same URL.
        String source = "location.replace(" + quoted + ")";
        jsThread.execute(() -> {
            if (!tab.closed && tab.jsHandle != 0) {
                JsEngine.evaluate(tab.jsHandle, source, "<history>");
                afterScript(tab);
            }
        });
        showAddress();
        saveSession();
        return true;
    }

    // ---- navigation -----------------------------------------------------------------

    // NEW pushes url (dropping any forward entries); BACK and FORWARD move through the
    // history; RESTORE loads the current entry of a restored tab. All but NEW show the
    // stored copy first (if there is one) at the entry's saved scroll position, then
    // replace it with the network's answer, keeping wherever the user has scrolled to.
    private void navigate(Tab tab, String url, int kind) {
        navigate(tab, url, kind, null);
    }

    // postBody: a form's urlencoded entries to POST to url (NEW only); null for a GET.
    private void navigate(Tab tab, String url, int kind, byte[] postBody) {
        rememberScroll(tab);
        if (kind == NAVIGATE_NEW) {
            while (tab.history.size() > tab.historyIndex + 1) {
                tab.history.remove(tab.history.size() - 1);
            }
            Session.Entry current = tab.current();
            if (current == null || !current.url.equals(url)) {
                tab.history.add(new Session.Entry(url, "", 0));
            } else {
                current.scrollY = 0;  // the same URL again is a reload from the top
            }
            while (tab.history.size() > Tab.HISTORY_LIMIT) {
                tab.history.remove(0);
            }
            tab.historyIndex = tab.history.size() - 1;
        } else if (kind == NAVIGATE_BACK) {
            tab.historyIndex--;
        } else if (kind == NAVIGATE_REPLACE) {
            Session.Entry current = tab.current();
            if (current == null) {
                tab.history.add(new Session.Entry(url, "", 0));
                tab.historyIndex = tab.history.size() - 1;
            } else {
                current.url = url;
                current.title = "";
                current.scrollY = 0;
            }
        } else if (kind == NAVIGATE_FORWARD) {
            tab.historyIndex++;
        }
        Session.Entry entry = tab.current();
        String target = entry.url;
        recordNavigation(target);
        int scrollCssY = entry.scrollY;
        boolean storedFirst = kind == NAVIGATE_BACK || kind == NAVIGATE_FORWARD || kind == NAVIGATE_RESTORE;
        tab.title = entry.title;
        tab.loading = true;
        tab.loaded = true;
        tab.status = "";
        tab.loadGeneration++;
        int generation = tab.loadGeneration;
        tab.progress = 0.05f;
        tab.scriptsPending = false;
        if (tab == currentTab) {
            // The old page stays on screen until the new one (or its stored copy) is laid out.
            showAddress();
            showStatus();
            showProgress();
        }
        renderTabStrip();
        saveSession();
        networkPool.execute(() -> {
            boolean shownStored = false;
            if (storedFirst) {
                PageStore.Stored stored = pageStore.load(target);
                if (stored != null) {
                    Page copy = Page.fromStored(target, stored);
                    Dom.parsePage(copy);
                    PageScripts.fetch(copy.scripts, copy.finalUrl, copy.baseUrl(), scriptUrl -> Page.fetchScript(scriptUrl, copy.finalUrl));
                    copy.fetchStylesheets(copy.stylesheetFailures);
                    runOnUiThread(() -> showPage(tab, generation, copy, scrollCssY));
                    shownStored = true;
                }
            }
            Page loaded = postBody != null ? Page.load(target, postBody) : Page.load(target);
            reportProgress(tab, generation, 0.25f);
            // Error log entries from the shell carry the shell's tab number (C's own entries
            // carry C's): both count tabs from 1 in creation order.
            if (loaded.error != null) {
                JsEngine.logError(JsEngine.ERROR_NETWORK, tab.id, target, loaded.error, null);
            } else if (loaded.status >= 400) {
                JsEngine.logError(JsEngine.ERROR_HTTP_STATUS, tab.id, loaded.finalUrl, "HTTP " + loaded.status, null);
            }
            if (shownStored && (loaded.error != null || loaded.status >= 400)) {
                // Keep the stored copy on screen and say why it is not fresh.
                String reason = loaded.error != null ? loaded.error : "HTTP " + loaded.status;
                runOnUiThread(() -> {
                    if (!tab.closed && generation == tab.loadGeneration) {
                        tab.status = tab.status.replace("updating…", "could not update: " + reason);
                        if (tab == currentTab) {
                            showStatus();
                        }
                    }
                });
                return;
            }
            Page page = loaded;
            if (loaded.error != null) {
                page = Page.message(target, "Could not load this page", target + "\n" + loaded.error);
                page.error = loaded.error;
            } else if (loaded.status >= 400 && loaded.html.trim().isEmpty()) {
                page = Page.message(loaded.finalUrl, "HTTP " + loaded.status, loaded.finalUrl);
                page.status = loaded.status;
            }
            Dom.parsePage(page);
            // Progressive first paint: the page is shown once its HTML and stylesheets are in
            // (render-blocking, as in every browser); external scripts download meanwhile and
            // run when they all arrive. github.com was blank 4-5 s waiting for everything.
            java.util.concurrent.Future<?> scriptFetch = null;
            if (page.error == null) {
                reportProgress(tab, generation, 0.3f);
                String scriptSite = page.finalUrl;
                Page fetching = page;
                if (shownStored) {
                    PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), scriptUrl -> Page.fetchScript(scriptUrl, scriptSite));
                } else {
                    scriptFetch = scriptFetchPool.submit(
                            () -> PageScripts.fetch(fetching.scripts, fetching.finalUrl, fetching.baseUrl(), scriptUrl -> Page.fetchScript(scriptUrl, scriptSite)));
                }
                int sheets = Math.max(1, page.stylesheetHrefs.size());
                page.fetchStylesheets(page.stylesheetFailures, done -> reportProgress(tab, generation, 0.3f + 0.45f * Math.min(1f, done / (float) sheets)));
                page.scriptsPending = scriptFetch != null;
            }
            // A POST's answer is not what a GET of the same URL returns: never stored.
            if (page == loaded && loaded.status < 400 && postBody == null) {
                try {
                    pageStore.save(loaded.finalUrl, loaded.finalUrl, loaded.title, System.currentTimeMillis(), loaded.html);
                } catch (IOException ignored) {
                    // A full disk only costs the next restore its instant copy.
                }
            }
            Page parsed = page;
            int scroll = shownStored ? PageView.KEEP_SCROLL : scrollCssY;
            runOnUiThread(() -> showPage(tab, generation, parsed, scroll));
            if (scriptFetch != null) {
                try {
                    scriptFetch.get();
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    return;
                } catch (java.util.concurrent.ExecutionException failure) {
                    // PageScripts.fetch records failures per script; nothing escapes it.
                }
                runOnUiThread(() -> runPendingScripts(tab, generation, parsed.scripts));
            }
        });
    }

    // UI thread: the scripts of a page shown before they arrived, if that page is still the
    // tab's. The JS thread runs tasks in order, so they meet the document adoptPage gave it.
    private void runPendingScripts(Tab tab, int generation, List<PageScripts.Script> scripts) {
        if (tab.closed || generation != tab.loadGeneration) {
            return;
        }
        tab.scriptsPending = false;
        float width = layoutWidth();
        List<PageScripts.Script> copy = new ArrayList<>(scripts);
        reportProgress(tab, generation, 0.9f);
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            PageScripts.run(tab.jsHandle, copy);
            layoutAndShow(tab, width, PageView.KEEP_SCROLL, generation);
            afterScript(tab);
            reportProgress(tab, generation, 1f);
        });
    }

    private void showPage(Tab tab, int generation, Page page, int scrollCssY) {
        if (tab.closed || generation != tab.loadGeneration) {
            releaseDocument(page);
            return;
        }
        // Keep the redirect target in the entry so back, reload and the store use the real
        // address.
        Session.Entry entry = tab.current();
        if (entry != null) {
            entry.url = page.finalUrl;
            entry.title = page.title;
        }
        tab.title = page.title;
        tab.baseUrl = page.baseUrl();
        tab.loading = false;
        // Before adoptPage reads layoutWidth(): a <meta name=viewport> width is the width the
        // page is laid out (and its scripts' innerWidth) at, and the view zooms out to fit it.
        tab.pageWidth = page.viewportWidth;
        if (tab == currentTab) {
            pageView.setPageWidth(tab.pageWidth);
        }
        if (page.fromStore) {
            String time = new SimpleDateFormat("HH:mm", Locale.ROOT).format(new Date(page.fetchedAt));
            tab.status = "Saved copy from " + time + " · updating…";
        } else {
            tab.status = "";
        }
        if (tab == currentTab) {
            showAddress();
            showStatus();
        }
        renderTabStrip();
        if (page.status >= 400) {
            appendConsole(tab, "[HTTP " + page.status + " for " + page.finalUrl + "]\n");
        }
        adoptPage(tab, generation, page, scrollCssY);
        saveSession();
    }

    // ---- console --------------------------------------------------------------------

    private void runConsoleLine() {
        String source = consoleInput.getText().toString();
        if (source.trim().isEmpty()) {
            return;
        }
        consoleInput.setText("");
        Tab tab = currentTab;
        if (source.trim().equals("clear")) {
            // A console command, as in desktop devtools: empties this tab's console (and
            // anything C still holds for it).
            tab.clearConsole();
            consoleView.setText("");
            jsThread.execute(() -> {
                if (!tab.closed && tab.jsHandle != 0) {
                    JsEngine.takeConsole(tab.jsHandle);
                }
            });
            return;
        }
        appendConsole(tab, "> " + source + "\n");
        String command = source.trim();
        boolean maybeCommand = command.equals("help") || command.equals("reload") || command.equals("cookies") || command.equals("errors")
                || command.equals("ls");
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                return;
            }
            // Console commands, only when the page has no global by that name (a page's own
            // `help` or `ls` wins).
            if (maybeCommand && JsEngine.evaluate(tab.jsHandle, "typeof " + command, "<console>").text.equals("undefined")) {
                String output;
                if (command.equals("help")) {
                    output = "commands: help, clear, reload, cookies (this site's, values cut), errors (this page's log entries), ls (globals the page added)";
                } else if (command.equals("reload")) {
                    output = "reloading";
                    runOnUiThread(() -> {
                        if (!tab.closed && tab.current() != null) {
                            navigate(tab, tab.current().url, NAVIGATE_REPLACE);
                        }
                    });
                } else if (command.equals("errors")) {
                    StringBuilder lines = new StringBuilder();
                    String url = tab.current() != null ? tab.current().url : "";
                    for (String line : JsEngine.errorLog().split("\n")) {
                        if (!url.isEmpty() && line.contains(" " + url + " ")) {
                            lines.append(line).append('\n');
                        }
                    }
                    output = lines.length() == 0 ? "(no errors logged for this page)" : lines.toString().trim();
                } else {
                    JsEngine.Result listed = JsEngine.evaluate(tab.jsHandle, "globalThis[Symbol.for('dev.meliksah.browser.console')]." + command + "()",
                            "<console>");
                    output = listed.text;
                }
                String shown = output;
                runOnUiThread(() -> {
                    if (!tab.closed) {
                        appendConsole(tab, shown + "\n");
                    }
                });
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

    // ---- forms (milestone 5) --------------------------------------------------------

    private static boolean isTextKind(int kind) {
        return kind == JsEngine.KIND_TEXT || kind == JsEngine.KIND_PASSWORD || kind == JsEngine.KIND_TEXTAREA;
    }

    // An EditText that also reports caret moves (TextWatcher only sees text changes).
    static final class FieldMirror extends EditText {
        Runnable selectionListener;

        FieldMirror(Context context) {
            super(context);
        }

        @Override
        protected void onSelectionChanged(int start, int end) {
            super.onSelectionChanged(start, end);
            if (selectionListener != null) {
                selectionListener.run();
            }
        }
    }

    private FieldMirror buildFieldMirror() {
        FieldMirror mirror = new FieldMirror(this);
        mirror.setAlpha(0f);
        mirror.setBackground(null);
        mirror.setCursorVisible(false);
        mirror.setSingleLine(true);
        mirror.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence text, int start, int count, int after) {
            }

            @Override
            public void onTextChanged(CharSequence text, int start, int before, int count) {
            }

            @Override
            public void afterTextChanged(Editable text) {
                sendMirror();
            }
        });
        mirror.selectionListener = this::sendMirror;
        mirror.setOnEditorActionListener((view, actionId, event) -> {
            boolean enterKey = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN;
            boolean multiLine = (mirror.getInputType() & InputType.TYPE_TEXT_FLAG_MULTI_LINE) != 0;
            if (multiLine) {
                return false;  // Enter in a textarea is a newline, not a submit
            }
            if (actionId != EditorInfo.IME_NULL || enterKey) {
                Tab tab = currentTab;
                if (tab != null) {
                    jsThread.execute(() -> {
                        if (!tab.closed && tab.jsHandle != 0) {
                            JsEngine.tabEnter(tab.jsHandle);
                            afterScript(tab);
                        }
                    });
                }
                return true;
            }
            return false;
        });
        return mirror;
    }

    // UI thread: the mirror changed (typing, IME composition, caret): send its whole state.
    private void sendMirror() {
        Tab tab = currentTab;
        if (mirrorUpdating || tab == null || !fieldMirror.hasFocus()) {
            return;
        }
        Editable text = fieldMirror.getText();
        String value = text.toString();
        int caret = fieldMirror.getSelectionEnd();
        int compositionStart = BaseInputConnection.getComposingSpanStart(text);
        int compositionEnd = BaseInputConnection.getComposingSpanEnd(text);
        jsThread.execute(() -> {
            if (!tab.closed && tab.jsHandle != 0) {
                JsEngine.tabEdit(tab.jsHandle, value, caret, compositionStart, compositionEnd);
                afterScript(tab);
            }
        });
    }

    // JS thread, from afterScript: what the page's forms want from the shell. Focus moved
    // (or script rewrote the focused field) -> reload the mirror; a tapped <select> -> its
    // list; a submission -> navigate.
    private void pollForms(Tab tab) {
        JsEngine.FormState form = JsEngine.formState(tab.jsHandle);
        float width = tab.displayWidth;
        if (form.focusGeneration != tab.focusGeneration) {
            tab.focusGeneration = form.focusGeneration;
            JsEngine.Field field = isTextKind(form.focusedKind) ? JsEngine.focusedField(tab.jsHandle) : null;
            float[] box = field != null && width > 0 ? JsEngine.tabFocusBox(tab.jsHandle, width) : null;
            runOnUiThread(() -> {
                if (!tab.closed && tab == currentTab) {
                    showField(field, box);
                }
            });
        }
        if (form.openSelect >= 0) {
            int select = form.openSelect;
            JsEngine.Options options = JsEngine.selectOptions(tab.jsHandle, select);
            if (options != null) {
                runOnUiThread(() -> {
                    if (!tab.closed && tab == currentTab) {
                        showSelect(tab, select, options);
                    }
                });
            }
        }
        if (form.hasSubmission) {
            JsEngine.Submission submission = JsEngine.takeSubmission(tab.jsHandle);
            if (submission != null) {
                runOnUiThread(() -> {
                    if (!tab.closed) {
                        submitForm(tab, submission);
                    }
                });
            }
        }
    }

    private static int inputTypeFor(int hint) {
        switch (hint) {
            case JsEngine.FIELD_HINT_EMAIL:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS;
            case JsEngine.FIELD_HINT_URL:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
            case JsEngine.FIELD_HINT_TEL:
                return InputType.TYPE_CLASS_PHONE;
            case JsEngine.FIELD_HINT_NUMBER:
                return InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL | InputType.TYPE_NUMBER_FLAG_SIGNED;
            case JsEngine.FIELD_HINT_PASSWORD:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD;
            case JsEngine.FIELD_HINT_TEXTAREA:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES;
            default:
                return InputType.TYPE_CLASS_TEXT;
        }
    }

    // UI thread. field null: no text field has focus, so the keyboard goes away.
    private void showField(JsEngine.Field field, float[] box) {
        if (field == null) {
            if (fieldMirror.hasFocus()) {
                hideKeyboard(fieldMirror);
                fieldMirror.clearFocus();
            }
            return;
        }
        mirrorUpdating = true;
        fieldMirror.setInputType(inputTypeFor(field.hint));
        fieldMirror.setImeOptions(field.hint == JsEngine.FIELD_HINT_SEARCH ? EditorInfo.IME_ACTION_SEARCH : EditorInfo.IME_ACTION_GO);
        fieldMirror.setFilters(field.maxLength >= 0 ? new InputFilter[] {new InputFilter.LengthFilter(field.maxLength)} : new InputFilter[0]);
        fieldMirror.setText(field.value);
        fieldMirror.setSelection(Math.min(field.caret, fieldMirror.getText().length()));
        mirrorUpdating = false;
        if (urlField.hasFocus()) {
            urlField.clearFocus();
        }
        fieldMirror.requestFocus();
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            // The input type may have changed under an active connection.
            manager.restartInput(fieldMirror);
        }
        showKeyboard(fieldMirror);
        if (box != null) {
            pageView.revealCss(box[1], box[1] + box[3]);
        }
    }

    private void showKeyboard(View view) {
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.showSoftInput(view, InputMethodManager.SHOW_IMPLICIT);
        }
    }

    // UI thread: the page view got shorter (the keyboard came up); keep the field in view.
    private void revealFocusedField() {
        Tab tab = currentTab;
        if (tab == null || !fieldMirror.hasFocus()) {
            return;
        }
        float width = tab.displayWidth;
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0 || width <= 0) {
                return;
            }
            float[] box = JsEngine.tabFocusBox(tab.jsHandle, width);
            if (box != null) {
                runOnUiThread(() -> {
                    if (tab == currentTab) {
                        pageView.revealCss(box[1], box[1] + box[3]);
                    }
                });
            }
        });
    }

    // A <select>: the platform's single-choice list. Disabled options ignore taps.
    private void showSelect(Tab tab, int select, JsEngine.Options options) {
        new AlertDialog.Builder(this)
                .setSingleChoiceItems(options.labels, options.selected, (dialog, which) -> {
                    if (options.disabled[which]) {
                        return;
                    }
                    dialog.dismiss();
                    jsThread.execute(() -> {
                        if (!tab.closed && tab.jsHandle != 0) {
                            JsEngine.tabChooseOption(tab.jsHandle, select, which);
                            afterScript(tab);
                        }
                    });
                })
                .show();
    }

    // A form submission becomes a navigation: GET with the entries as the query, POST
    // with them as the body. Resolved against the page's base like links.
    private void submitForm(Tab tab, JsEngine.Submission submission) {
        String url = Page.submissionUrl(tab.baseUrl, submission.action, submission.encoded, submission.isPost);
        if (url == null) {
            appendConsole(tab, "[form not submitted: action " + submission.action + "]\n");
            return;
        }
        if (fieldMirror.hasFocus()) {
            hideKeyboard(fieldMirror);
            fieldMirror.clearFocus();
        }
        byte[] body = submission.isPost ? submission.encoded.getBytes(java.nio.charset.StandardCharsets.US_ASCII) : null;
        navigate(tab, url, NAVIGATE_NEW, body);
    }

    private static final int MENU_CLEAR_COOKIES = 1000;
    private static final int MENU_SET_CUSTOM_ENGINE = 1001;

    // The custom search engine: a URL with %s for the query (Kagi's "search URL with token",
    // for one). Choosing the custom engine with no template asks for one first.
    private void askForSearchTemplate() {
        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setHint("https://example.com/search?q=%s");
        input.setText(customSearchTemplate);
        new android.app.AlertDialog.Builder(this)
                .setTitle("Custom search engine")
                .setMessage("Search URL with %s where the query goes")
                .setView(input)
                .setPositiveButton("Use", (dialog, which) -> {
                    String template = input.getText().toString().trim();
                    if (!Page.isSearchTemplate(template)) {
                        android.widget.Toast.makeText(this, "Needs an http(s) address containing %s", android.widget.Toast.LENGTH_LONG).show();
                        return;
                    }
                    customSearchTemplate = template;
                    searchEngine = Session.SEARCH_CUSTOM;
                    saveSession();
                })
                .setNegativeButton("Cancel", null)
                .show();
    }

    private void showSearchEngineMenu() {
        PopupMenu menu = new PopupMenu(this, urlField);
        for (int engine = 0; engine < Session.SEARCH_ENGINE_COUNT; engine++) {
            menu.getMenu().add(0, engine, engine, "Search with " + Page.SEARCH_ENGINE_NAMES[engine]).setChecked(engine == searchEngine);
        }
        menu.getMenu().setGroupCheckable(0, true, true);
        menu.getMenu().add(1, MENU_SET_CUSTOM_ENGINE, Session.SEARCH_ENGINE_COUNT, "Set custom search URL…");
        menu.getMenu().add(1, MENU_CLEAR_COOKIES, Session.SEARCH_ENGINE_COUNT + 1, "Clear cookies");
        menu.setOnMenuItemClickListener(item -> {
            if (item.getItemId() == MENU_CLEAR_COOKIES) {
                long process = jsProcess;
                if (process != 0) {
                    JsEngine.cookieClear(process);
                    saveCookies();
                    android.widget.Toast.makeText(this, "Cookies cleared", android.widget.Toast.LENGTH_SHORT).show();
                }
                return true;
            }
            if (item.getItemId() == MENU_SET_CUSTOM_ENGINE
                    || (item.getItemId() == Session.SEARCH_CUSTOM && !Page.isSearchTemplate(customSearchTemplate))) {
                askForSearchTemplate();
                return true;
            }
            searchEngine = item.getItemId();
            saveSession();
            return true;
        });
        menu.show();
    }

    // ---- web globals (milestone 5.1) ------------------------------------------------

    private byte[] readAsset(String name) {
        try (java.io.InputStream input = getAssets().open(name)) {
            java.io.ByteArrayOutputStream output = new java.io.ByteArrayOutputStream();
            byte[] chunk = new byte[16384];
            int count;
            while ((count = input.read(chunk)) > 0) {
                output.write(chunk, 0, count);
            }
            return output.toByteArray();
        } catch (IOException missing) {
            return null;
        }
    }

    // The device's locales the way browsers list them: "tr-TR" then "tr" for each. Both
    // navigator.languages and the Accept-Language header come from this one list.
    private static List<String> localeTags() {
        android.os.LocaleList locales = android.os.LocaleList.getDefault();
        List<String> tags = new ArrayList<>();
        for (int index = 0; index < locales.size(); index++) {
            String tag = locales.get(index).toLanguageTag();
            if (!tags.contains(tag)) {
                tags.add(tag);
            }
            String language = locales.get(index).getLanguage();
            if (!language.isEmpty() && !tags.contains(language)) {
                tags.add(language);
            }
        }
        return tags;
    }

    // The device as navigator and screen describe it to pages. UI thread (resources).
    private String environmentJson() {
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        org.json.JSONObject json = new org.json.JSONObject();
        try {
            json.put("userAgent", Page.userAgent);
            org.json.JSONArray languages = new org.json.JSONArray();
            for (String tag : localeTags()) {
                languages.put(tag);
            }
            json.put("languages", languages);
            String abi = Build.SUPPORTED_ABIS.length > 0 ? Build.SUPPORTED_ABIS[0] : "";
            String machine = abi.startsWith("arm64") ? "aarch64" : abi.startsWith("x86_64") ? "x86_64" : abi.startsWith("armeabi") ? "armv8l" : abi;
            json.put("platform", "Linux " + machine);
            json.put("vendor", "");
            json.put("hardwareConcurrency", Runtime.getRuntime().availableProcessors());
            // deviceMemory as browsers report it: GB rounded down to a power of two, 0.25..8.
            android.app.ActivityManager activities = getSystemService(android.app.ActivityManager.class);
            android.app.ActivityManager.MemoryInfo memory = new android.app.ActivityManager.MemoryInfo();
            double gigabytes = 4;
            if (activities != null) {
                activities.getMemoryInfo(memory);
                gigabytes = memory.totalMem / (1024.0 * 1024 * 1024);
            }
            double deviceMemory = 0.25;
            while (deviceMemory * 2 <= gigabytes && deviceMemory < 8) {
                deviceMemory *= 2;
            }
            json.put("deviceMemory", deviceMemory);
            json.put("maxTouchPoints", 5);
            json.put("screenWidth", Math.round(metrics.widthPixels / metrics.density));
            json.put("screenHeight", Math.round(metrics.heightPixels / metrics.density));
            json.put("devicePixelRatio", (double) metrics.density);
        } catch (org.json.JSONException impossible) {
            throw new IllegalStateException(impossible);
        }
        return json.toString();
    }

    // JS thread, from afterScript: what page script asked of the shell.
    // JS thread: the page's fetch()/XMLHttpRequest requests go out on scriptFetchPool and
    // their answers come back to the JS thread for the page that asked (the page serial: an
    // answer for a page that has gone is dropped in C).
    private void pollNet(Tab tab) {
        byte[] packed = JsEngine.tabTakeNet(tab.jsHandle);
        if (packed == null) {
            return;
        }
        int serial = JsEngine.tabPageSerial(tab.jsHandle);
        String site = tab.baseUrl;
        for (JsEngine.NetRequest request : JsEngine.unpackNet(packed)) {
            if (request.cancel) {
                java.util.concurrent.atomic.AtomicBoolean running = openStreams.remove(request.id);
                if (running != null) {
                    running.set(false);
                }
                continue;
            }
            if (request.stream) {
                startStream(tab, serial, site, request);
                continue;
            }
            scriptFetchPool.execute(() -> {
                Page answer = null;
                String failure = null;
                try {
                    answer = Page.fetchForScript(request.method, request.url, request.headers, request.body, site, request.credentials);
                } catch (IOException | RuntimeException error) {
                    failure = error.getClass().getSimpleName() + ": " + error.getMessage();
                }
                Page done = answer;
                byte[] error = failure == null ? null : failure.getBytes(java.nio.charset.StandardCharsets.UTF_8);
                jsThread.execute(() -> {
                    if (tab.closed || tab.jsHandle == 0) {
                        return;
                    }
                    if (done == null) {
                        JsEngine.tabNetDone(tab.jsHandle, serial, request.id, 0, null, null, null, error);
                    } else {
                        JsEngine.tabNetDone(tab.jsHandle, serial, request.id, done.status,
                                done.finalUrl.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                                done.responseHeaders.getBytes(java.nio.charset.StandardCharsets.UTF_8), done.scriptBody, null);
                    }
                    afterScript(tab);
                });
            });
        }
    }

    // Streamed answers (EventSource) by request id: each runs on a thread of its own for as
    // long as the server keeps it open (the fetch pool's threads must not be held), and stops
    // when its flag drops (close()), its tab closes or its page changes.
    private final java.util.concurrent.ConcurrentHashMap<Integer, java.util.concurrent.atomic.AtomicBoolean> openStreams =
            new java.util.concurrent.ConcurrentHashMap<>();

    private void startStream(Tab tab, int serial, String site, JsEngine.NetRequest request) {
        java.util.concurrent.atomic.AtomicBoolean running = new java.util.concurrent.atomic.AtomicBoolean(true);
        openStreams.put(request.id, running);
        Thread reader = new Thread(() -> {
            String failure = null;
            int[] lastStatus = {0};
            String[] lastUrl = {request.url};
            String[] lastHeaders = {""};
            try {
                Page.streamForScript(request.method, request.url, request.headers, site, request.credentials, (status, finalUrl, headers, bytes) -> {
                    if (!running.get() || tab.closed) {
                        return false;
                    }
                    lastStatus[0] = status;
                    lastUrl[0] = finalUrl;
                    lastHeaders[0] = headers;
                    jsThread.execute(() -> {
                        if (tab.closed || tab.jsHandle == 0) {
                            return;
                        }
                        JsEngine.tabNetChunk(tab.jsHandle, serial, request.id, status, finalUrl.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                                headers.getBytes(java.nio.charset.StandardCharsets.UTF_8), bytes);
                        afterScript(tab);
                    });
                    return true;
                });
            } catch (IOException | RuntimeException error) {
                failure = error.getClass().getSimpleName() + ": " + error.getMessage();
            }
            openStreams.remove(request.id);
            if (!running.get()) {
                return;  // cancelled: the page no longer listens
            }
            byte[] error = failure == null ? null : failure.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            int status = lastStatus[0];
            String url = lastUrl[0];
            String headers = lastHeaders[0];
            jsThread.execute(() -> {
                if (tab.closed || tab.jsHandle == 0) {
                    return;
                }
                JsEngine.tabNetDone(tab.jsHandle, serial, request.id, error == null ? status : 0, url.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                        headers.getBytes(java.nio.charset.StandardCharsets.UTF_8), new byte[0], error);
                afterScript(tab);
            });
        }, "event-stream-" + request.id);
        reader.setDaemon(true);
        reader.start();
    }

    private void pollRequests(Tab tab) {
        JsEngine.Requests requests = JsEngine.takeRequests(tab.jsHandle);
        if (requests == null) {
            return;
        }
        if (requests.wantsFrame) {
            requestScriptFrame(tab);
        }
        for (int index = 0; index < requests.frameLoads.length; index++) {
            loadFrame(tab, requests.frameLoads[index], requests.frameLoadUrls[index]);
        }
        if (requests.downloadBytes != null) {
            saveDownload(tab, requests.downloadName, requests.downloadType, requests.downloadBytes);
        }
        runOnUiThread(() -> {
            if (!tab.closed) {
                applyRequests(tab, requests);
            }
        });
    }

    // <a download href=blob:...> (m8.3): the bytes go to cache/exports (served read-only by
    // LogProvider, like the error log) and to the share sheet, from where the owner can send
    // or save them; Speedometer's "Download JSON"/"Download CSV" go this way. The directory
    // keeps only the newest export: an error-log export empties it too.
    private void saveDownload(Tab tab, String name, String type, byte[] bytes) {
        StringBuilder safe = new StringBuilder();
        for (int index = 0; index < name.length() && safe.length() < 100; index++) {
            char character = name.charAt(index);
            boolean plain = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9')
                    || character == '.' || character == '-' || character == '_';
            safe.append(plain ? character : '_');
        }
        String fileName = safe.length() == 0 || safe.charAt(0) == '.' ? "download" + safe : safe.toString();
        String mime = type == null || type.isEmpty() ? "application/octet-stream" : type;
        File exports = new File(getCacheDir(), "exports");
        ioThread.execute(() -> {
            exports.mkdirs();
            File[] old = exports.listFiles();
            if (old != null) {
                for (File file : old) {
                    file.delete();
                }
            }
            try {
                java.nio.file.Files.write(new File(exports, fileName).toPath(), bytes);
            } catch (IOException failure) {
                runOnUiThread(() -> appendConsole(tab, "[download not saved: " + failure.getMessage() + "]\n"));
                return;
            }
            runOnUiThread(() -> {
                appendConsole(tab, "[download " + fileName + ": " + bytes.length + " bytes, " + mime + "; share sheet opened]\n");
                android.content.Intent send = new android.content.Intent(android.content.Intent.ACTION_SEND);
                send.setType(mime);
                send.putExtra(android.content.Intent.EXTRA_STREAM, LogProvider.exportUri(fileName));
                send.putExtra(android.content.Intent.EXTRA_SUBJECT, fileName);
                send.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
                startActivity(android.content.Intent.createChooser(send, "Save or send " + fileName));
            });
        });
    }

    // An <iframe>'s load: fetched and parsed off the JS thread, run on it. A frame whose page
    // went away in the meantime gets nothing (tabFrameNavigate refuses a frame it cannot find,
    // and destroys the document).
    private void loadFrame(Tab tab, long frame, String url) {
        int generation = tab.loadGeneration;
        scriptFetchPool.submit(() -> {
            Page page = Dom.loadFrame(url);
            jsThread.execute(() -> {
                if (tab.closed || tab.jsHandle == 0 || generation != tab.loadGeneration || page.documentHandle == 0) {
                    releaseDocument(page);
                    return;
                }
                if (JsEngine.tabFrameNavigate(tab.jsHandle, frame, page.documentHandle, page.finalUrl) == 0) {
                    PageScripts.runInFrame(tab.jsHandle, frame, page.scripts);
                }
                afterScript(tab);
            });
        });
    }

    private void applyRequests(Tab tab, JsEngine.Requests requests) {
        if (requests.navigateUrl != null) {
            String target = Page.resolveLink(tab.baseUrl, requests.navigateUrl);
            if (target == null) {
                appendConsole(tab, "[navigation refused: " + requests.navigateUrl + "]\n");
            } else {
                navigate(tab, target, requests.navigateReplace ? NAVIGATE_REPLACE : NAVIGATE_NEW);
            }
            return;  // the page is going away; its other requests go with it
        }
        if (requests.reload) {
            navigate(tab, tab.url(), NAVIGATE_NEW);
            return;
        }
        if (requests.historyUrl != null) {
            // pushState/replaceState/#fragment: a new entry (or the current one renamed),
            // no load. Going back to it later loads that URL; there is no popstate yet.
            Session.Entry current = tab.current();
            if (requests.historyReplace && current != null) {
                current.url = requests.historyUrl;
            } else {
                rememberScroll(tab);
                while (tab.history.size() > tab.historyIndex + 1) {
                    tab.history.remove(tab.history.size() - 1);
                }
                tab.history.add(new Session.Entry(requests.historyUrl, tab.title, 0));
                while (tab.history.size() > Tab.HISTORY_LIMIT) {
                    tab.history.remove(0);
                }
                tab.historyIndex = tab.history.size() - 1;
            }
            int length = tab.history.size();
            jsThread.execute(() -> {
                if (!tab.closed && tab.jsHandle != 0) {
                    JsEngine.tabSetHistoryLength(tab.jsHandle, length);
                }
            });
            if (tab == currentTab) {
                showAddress();
            }
            saveSession();
        }
        if (requests.hasHistoryDelta && requests.historyDelta != 0) {
            int target = Math.max(0, Math.min(tab.history.size() - 1, tab.historyIndex + requests.historyDelta));
            if (target != tab.historyIndex) {
                rememberScroll(tab);
                tab.historyIndex = target;
                navigate(tab, null, NAVIGATE_RESTORE);
                return;
            }
        }
        if (requests.hasScroll && tab == currentTab) {
            float scale = pageView.scale();
            pageView.scrollTo(Math.round(requests.scrollX * scale), Math.round(requests.scrollY * scale));
        }
    }

    // JS thread. requestAnimationFrame / IntersectionObserver: one script frame on the next
    // vsync, more while script keeps asking.
    private void requestScriptFrame(Tab tab) {
        if (tab.scriptFramePending) {
            return;
        }
        tab.scriptFramePending = true;
        runOnUiThread(() -> Choreographer.getInstance().postFrameCallback(frameTimeNanos -> {
            float width = tab.displayWidth > 0 ? tab.displayWidth : layoutWidth();
            jsThread.execute(() -> {
                tab.scriptFramePending = false;
                if (tab.closed || tab.jsHandle == 0) {
                    return;
                }
                boolean more = JsEngine.tabRunFrame(tab.jsHandle, width, frameTimeNanos / 1e6);
                afterScript(tab);
                if (more) {
                    requestScriptFrame(tab);
                }
            });
        }));
    }

    // UI thread: the page view scrolled (or got a new list). Once per frame at most, the
    // page learns its viewport and gets a frame (IntersectionObserver checks; a page with
    // no observers returns at once). Not measured: the cost of that empty frame per scroll.
    private boolean viewportUpdatePending;

    private void onPageScrolled() {
        if (viewportUpdatePending) {
            return;
        }
        viewportUpdatePending = true;
        Choreographer.getInstance().postFrameCallback(frameTimeNanos -> {
            viewportUpdatePending = false;
            Tab tab = currentTab;
            if (tab == null) {
                return;
            }
            float width = pageView.layoutWidth();
            float height = pageView.heightCss();
            float scrollX = pageView.scrollCssXExact();
            float scrollY = pageView.scrollCssYExact();
            float density = pageView.density();
            float layoutWidth = tab.displayWidth > 0 ? tab.displayWidth : width;
            jsThread.execute(() -> {
                if (tab.closed || tab.jsHandle == 0) {
                    return;
                }
                JsEngine.tabSetViewport(tab.jsHandle, width, height, scrollX, scrollY);
                JsEngine.setLayoutViewport(height, density);
                tab.viewTop = scrollY;
                tab.viewBottom = scrollY + height;
                // Lazy images: ask again once the viewport moved half a screen (each ask is
                // one image-box layout pass, too much for every scrolled frame).
                if (Math.abs(scrollY - tab.lastImagePumpTop) > height / 2) {
                    pumpImages(tab, layoutWidth);
                }
                boolean more = JsEngine.tabRunFrame(tab.jsHandle, layoutWidth, frameTimeNanos / 1e6);
                afterScript(tab);
                if (more) {
                    requestScriptFrame(tab);
                }
            });
        });
    }

    // ---- images (milestone 6) --------------------------------------------------------
    //
    // JS thread asks C which images to fetch (visible and up to two screens below; C keeps
    // the states), a page-lifetime pool of 4 fetches and decodes them (stb in C, WebP/AVIF
    // with ImageDecoder), the JS thread installs the result, makes the Bitmap once from C's
    // pixels (C then frees its copy) and the UI thread keeps it. Arrivals mark the page dirty
    // in C, and requestFrameLayout folds them into at most one layout per frame.

    // Per tab, for the page it shows. bitmaps: UI thread only, index -> Bitmap, made once per
    // decoded image, dropped in one step when the page goes (or one by one when C evicts for
    // the decoded-bytes cap). pool: page lifetime, at most 4 fetches at once, shut down
    // (in-flight ones interrupted) on navigation; a late result carries the old page serial
    // and C refuses it.
    static final class TabImages {
        final android.util.SparseArray<android.graphics.Bitmap> bitmaps = new android.util.SparseArray<>();
        volatile java.util.concurrent.ExecutorService pool;
    }

    private static final java.util.Map<Tab, TabImages> tabImages = new java.util.concurrent.ConcurrentHashMap<>();

    private static TabImages imagesOf(Tab tab) {
        return tabImages.computeIfAbsent(tab, unused -> new TabImages());
    }

    // JS thread, on navigation: the old page's fetches stop and its bitmaps go in one step.
    private void resetImages(Tab tab) {
        TabImages images = imagesOf(tab);
        if (images.pool != null) {
            images.pool.shutdownNow();
        }
        java.util.concurrent.ThreadPoolExecutor pool = new java.util.concurrent.ThreadPoolExecutor(4, 4, 10, TimeUnit.SECONDS,
                new java.util.concurrent.LinkedBlockingQueue<>());
        pool.allowCoreThreadTimeOut(true);  // idle tabs keep no threads
        images.pool = pool;
        tab.lastImagePumpTop = -1e9f;
        runOnUiThread(() -> {
            for (int index = 0; index < images.bitmaps.size(); index++) {
                images.bitmaps.valueAt(index).recycle();
            }
            images.bitmaps.clear();
        });
    }

    // JS thread.
    private void pumpImages(Tab tab, float width) {
        java.util.concurrent.ExecutorService pool = imagesOf(tab).pool;
        if (tab.closed || tab.jsHandle == 0 || pool == null) {
            return;
        }
        tab.lastImagePumpTop = tab.viewTop;
        String[] requests = JsEngine.imageRequests(tab.jsHandle, width, tab.viewTop, tab.viewBottom, imageDensity);
        if (requests == null) {
            return;
        }
        int serial = Integer.parseInt(requests[0]);
        String base = tab.baseUrl;
        String site = tab.current() != null ? tab.current().url : null;
        for (int index = 1; index < requests.length; index++) {
            String[] fields = requests[index].split(" ", 4);
            int image = Integer.parseInt(fields[0]);
            int maxWidth = Integer.parseInt(fields[1]);
            int maxHeight = Integer.parseInt(fields[2]);
            String raw = fields.length > 3 ? fields[3].trim() : "";
            byte[] inline = Page.dataUrlBytes(raw);
            String url = inline != null ? null : Page.resolveLink(base, raw);
            if (inline == null && url == null) {
                JsEngine.imageBroken(tab.jsHandle, serial, image);
                requestFrameLayout(tab);
                continue;
            }
            try {
                pool.execute(() -> loadImage(tab, serial, image, url, inline, site, maxWidth, maxHeight));
            } catch (java.util.concurrent.RejectedExecutionException navigatedAway) {
                return;
            }
        }
    }

    // Image pool thread: fetch and decode, then hand the result to the JS thread.
    private void loadImage(Tab tab, int serial, int image, String url, byte[] inline, String site, int maxWidth, int maxHeight) {
        byte[] bytes = inline;
        if (bytes == null) {
            try {
                bytes = Page.fetchImage(url, site);
            } catch (IOException | RuntimeException failure) {
                bytes = null;
            }
        }
        long decoded = bytes != null ? JsEngine.imageDecode(bytes, maxWidth, maxHeight) : 0;
        android.graphics.Bitmap platform = null;
        int[] natural = new int[2];
        if (decoded == -1) {
            platform = decodeWithPlatform(bytes, maxWidth, maxHeight, natural);
            decoded = 0;
        }
        long pixels = decoded;
        android.graphics.Bitmap platformBitmap = platform;
        jsThread.execute(() -> {
            if (tab.closed || tab.jsHandle == 0) {
                JsEngine.imageDecodedFree(pixels);
                if (platformBitmap != null) {
                    platformBitmap.recycle();
                }
                return;
            }
            android.graphics.Bitmap made = null;
            if (pixels != 0) {
                if (JsEngine.imageInstall(tab.jsHandle, serial, image, pixels)) {
                    int[] size = new int[3];
                    byte[] rgba = JsEngine.imagePixels(tab.jsHandle, image, size);
                    if (rgba != null) {
                        made = android.graphics.Bitmap.createBitmap(size[0], size[1], android.graphics.Bitmap.Config.ARGB_8888);
                        made.copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(rgba));
                    }
                }
            } else if (platformBitmap != null) {
                if (JsEngine.imageInstallPlatform(tab.jsHandle, serial, image, platformBitmap.getWidth(), platformBitmap.getHeight(), natural[0],
                        natural[1])) {
                    made = platformBitmap;
                } else {
                    platformBitmap.recycle();
                }
            } else {
                JsEngine.imageBroken(tab.jsHandle, serial, image);
            }
            int[] evicted = JsEngine.imageEvicted(tab.jsHandle);
            android.graphics.Bitmap bitmap = made;
            TabImages images = imagesOf(tab);
            runOnUiThread(() -> {
                if (bitmap != null) {
                    android.graphics.Bitmap old = images.bitmaps.get(image);
                    if (old != null && old != bitmap) {
                        old.recycle();
                    }
                    images.bitmaps.put(image, bitmap);
                }
                if (evicted != null) {
                    for (int index : evicted) {
                        android.graphics.Bitmap gone = images.bitmaps.get(index);
                        images.bitmaps.remove(index);
                        if (gone != null) {
                            gone.recycle();
                        }
                    }
                }
            });
            requestFrameLayout(tab);
        });
    }

    // WebP / AVIF: the second non-handmade layer (after HTTP), behind the same C table. The
    // decode is scaled to fit maxWidth x maxHeight (0 = unbounded), never up. natural[] gets
    // the file's own size. null when Android cannot read it either.
    private static android.graphics.Bitmap decodeWithPlatform(byte[] bytes, int maxWidth, int maxHeight, int[] natural) {
        if (Build.VERSION.SDK_INT < 28) {
            return null;
        }
        try {
            android.graphics.ImageDecoder.Source source = android.graphics.ImageDecoder.createSource(java.nio.ByteBuffer.wrap(bytes));
            return android.graphics.ImageDecoder.decodeBitmap(source, (decoder, info, unused) -> {
                int width = info.getSize().getWidth();
                int height = info.getSize().getHeight();
                natural[0] = width;
                natural[1] = height;
                float scale = 1;
                if (maxWidth > 0 && width > maxWidth) {
                    scale = Math.min(scale, (float) maxWidth / width);
                }
                if (maxHeight > 0 && height > maxHeight) {
                    scale = Math.min(scale, (float) maxHeight / height);
                }
                if (scale < 1) {
                    decoder.setTargetSize(Math.max(1, Math.round(width * scale)), Math.max(1, Math.round(height * scale)));
                }
                decoder.setAllocator(android.graphics.ImageDecoder.ALLOCATOR_SOFTWARE);
            });
        } catch (IOException | RuntimeException unreadable) {
            return null;
        }
    }

    // ---- error log (milestone 5.2) --------------------------------------------------

    // Process lifetime: the last pages visited, for the export (UI thread writes, the io
    // thread reads a copy).
    private static final java.util.ArrayDeque<String> recentNavigations = new java.util.ArrayDeque<>();
    private static boolean crashHandlersInstalled;

    private static void recordNavigation(String url) {
        String stamp = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date());
        synchronized (recentNavigations) {
            // A custom engine's search URL may carry its token: the log never sees it.
            recentNavigations.addLast(stamp + " " + Page.redactCustomSearch(url, customSearchTemplate));
            while (recentNavigations.size() > ErrorReport.NAVIGATIONS_KEPT) {
                recentNavigations.removeFirst();
            }
        }
    }

    // Native crashes: C's signal handlers write files/crash-<time>-<signal>.log. Java
    // crashes: this handler logs the stack and writes the same kind of file, then lets the
    // platform's handler do what it always does. Once per process.
    private void installCrashHandlers() {
        if (crashHandlersInstalled) {
            return;
        }
        crashHandlersInstalled = true;
        JsEngine.installCrashHandler(getFilesDir().getAbsolutePath());
        Thread.UncaughtExceptionHandler previous = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, failure) -> {
            try {
                java.io.StringWriter stack = new java.io.StringWriter();
                failure.printStackTrace(new java.io.PrintWriter(stack));
                JsEngine.logError(JsEngine.ERROR_JAVA_CRASH, 0, "", stack.toString(), "thread " + thread.getName());
                JsEngine.writeCrashFile("java crash on thread " + thread.getName() + ": " + failure);
            } catch (Throwable ignored) {
                // Crashing inside the crash handler would hide the original crash.
            }
            if (previous != null) {
                previous.uncaughtException(thread, failure);
            }
        });
    }

    // A crash file from an earlier run: offered once for export, then renamed to .seen.
    private void offerCrashLog() {
        File directory = getFilesDir();
        ioThread.execute(() -> {
            File[] crashes = directory.listFiles((parent, name) -> name.startsWith("crash-") && name.endsWith(".log"));
            if (crashes == null || crashes.length == 0) {
                return;
            }
            java.util.Arrays.sort(crashes, java.util.Comparator.comparing(File::getName));
            File newest = crashes[crashes.length - 1];
            for (File crash : crashes) {
                if (crash != newest) {
                    crash.renameTo(new File(directory, crash.getName() + ".seen"));
                }
            }
            runOnUiThread(() -> new AlertDialog.Builder(this)
                    .setMessage("The browser stopped unexpectedly last time. Export the crash log?")
                    .setPositiveButton("Export", (dialog, which) -> exportErrorLog(newest))
                    .setNegativeButton("Not now", (dialog, which) -> ioThread.execute(() ->
                            newest.renameTo(new File(directory, newest.getName() + ".seen"))))
                    .show());
        });
    }

    // Writes the log (plus a crash file, if given) to cache/exports and opens the share sheet.
    private void exportErrorLog(File crash) {
        java.util.Map<String, String> info = new java.util.LinkedHashMap<>();
        try {
            android.content.pm.PackageInfo packageInfo = getPackageManager().getPackageInfo(getPackageName(), 0);
            info.put("app", packageInfo.versionName + " (versionCode " + packageInfo.versionCode + ")");
        } catch (android.content.pm.PackageManager.NameNotFoundException impossible) {
            info.put("app", "?");
        }
        info.put("android", Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")");
        info.put("device", Build.MANUFACTURER + " " + Build.MODEL);
        info.put("locale", Locale.getDefault().toLanguageTag());
        String apkPath = getPackageCodePath();
        File exports = new File(getCacheDir(), "exports");
        File filesDirectory = getFilesDir();
        List<String> navigations;
        synchronized (recentNavigations) {
            navigations = new ArrayList<>(recentNavigations);
        }
        ioThread.execute(() -> {
            info.put("apk sha256", sha256(new File(apkPath)));
            info.put("exported", new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssZ", Locale.ROOT).format(new Date()));
            String crashText = null;
            if (crash != null) {
                try {
                    crashText = new String(java.nio.file.Files.readAllBytes(crash.toPath()), java.nio.charset.StandardCharsets.UTF_8);
                } catch (IOException unreadable) {
                    crashText = "(unreadable: " + unreadable.getMessage() + ")";
                }
            }
            String text = ErrorReport.redact(ErrorReport.format(info, navigations, JsEngine.errorLog(), crash == null ? null : crash.getName(), crashText),
                    customSearchTemplate);
            // Measurement builds (scripts/build.sh --variant): the engine-time split rides along.
            String variant = JsEngine.buildVariant();
            if (!variant.isEmpty()) {
                text += "\n== build variant " + variant + (JsEngine.sourceId().isEmpty() ? "" : " (sources " + JsEngine.sourceId() + ")") + "\n"
                        + JsEngine.timingReport();
            }
            exports.mkdirs();
            File[] old = exports.listFiles();
            if (old != null) {
                for (File file : old) {
                    file.delete();
                }
            }
            String name = "error-log-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".txt";
            try {
                java.nio.file.Files.write(new File(exports, name).toPath(), text.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            } catch (IOException failure) {
                runOnUiThread(() -> appendConsole(currentTab, "[error log not exported: " + failure.getMessage() + "]\n"));
                return;
            }
            if (crash != null) {
                crash.renameTo(new File(filesDirectory, crash.getName() + ".seen"));
            }
            // The pgo-gen build shares its profile with the log: the owner's way to get the
            // .profraw off the phone without adb. Its name carries the source id that
            // build.sh --pgo-use checks.
            String profileName = null;
            if (variant.equals("pgo-gen")) {
                String candidate = "browser-" + JsEngine.sourceId() + ".profraw";
                if (JsEngine.writeProfile(new File(exports, candidate).getPath())) {
                    profileName = candidate;
                }
            }
            String sharedProfile = profileName;
            runOnUiThread(() -> {
                android.content.Intent send;
                if (sharedProfile == null) {
                    send = new android.content.Intent(android.content.Intent.ACTION_SEND);
                    send.setType("text/plain");
                    send.putExtra(android.content.Intent.EXTRA_STREAM, LogProvider.exportUri(name));
                } else {
                    send = new android.content.Intent(android.content.Intent.ACTION_SEND_MULTIPLE);
                    send.setType("*/*");
                    ArrayList<android.net.Uri> streams = new ArrayList<>();
                    streams.add(LogProvider.exportUri(name));
                    streams.add(LogProvider.exportUri(sharedProfile));
                    send.putParcelableArrayListExtra(android.content.Intent.EXTRA_STREAM, streams);
                }
                send.putExtra(android.content.Intent.EXTRA_SUBJECT, "Browser error log " + name);
                send.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
                startActivity(android.content.Intent.createChooser(send, "Export error log"));
            });
        });
    }

    private static String sha256(File file) {
        try (java.io.InputStream input = new java.io.FileInputStream(file)) {
            java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-256");
            byte[] chunk = new byte[65536];
            int count;
            while ((count = input.read(chunk)) > 0) {
                digest.update(chunk, 0, count);
            }
            StringBuilder hex = new StringBuilder();
            for (byte value : digest.digest()) {
                hex.append(String.format("%02x", value & 0xFF));
            }
            return hex.toString();
        } catch (IOException | java.security.NoSuchAlgorithmException failure) {
            return "? (" + failure.getMessage() + ")";
        }
    }
}
