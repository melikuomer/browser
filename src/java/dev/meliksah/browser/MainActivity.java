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
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.PopupMenu;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

// The Android skin (#67): it draws what the browser core presents and forwards input to it.
// Tabs, history, page loads, fetches, cookies, the session file and the page store live in
// the core (src/c/browser*.c, NOTES.md "#67"); Browser.java is the platform in Java
// (HttpURLConnection, the core thread). What stays here is what only Android can do: views,
// the IME, ImageDecoder for WebP/AVIF, Choreographer frames, dialogs and the share sheet.
//
// The page, and one bottom toolbar within thumb reach (back, the URL / title field, the tab
// count that opens the tab strip, the console toggle). Swipes on the bottom bar: up focuses the
// URL field, left/right switch tabs. Long-press back goes forward.
//
// #107: with android.chrome core the same bar is drawn by the core (chrome.c's phone toolbar,
// placed by config_shipped_phone's layout lines) inside PageView, and these views are hidden.
// The touches on it are classified here and decided in C (chrome_phone.c); the URL field and the
// console input type through chromeMirror, an EditText the IME talks to, as page fields do.
//
// Threads: the UI thread owns the views and everything below marked "UI". Skin callbacks come
// on the core thread and hop to the UI thread; decodeImage comes on the core's decode worker.
//
// Lifetimes: the core is process lifetime (static): an Activity the system recreates (rotation
// does not: the manifest takes those changes) finds the tabs, pages and their scripts alive. The Activity attaches to the shell (SHELL) when created
// and detaches when destroyed; what the core showed meanwhile is replayed from the shell.
public final class MainActivity extends Activity {
    // Process lifetime.
    private static Browser browser;
    private static final Shell SHELL = new Shell();
    private static final ExecutorService ioThread = Executors.newSingleThreadExecutor();
    private static boolean crashHandlersInstalled;

    static final long SCRIPT_CACHE_BYTES = 64L << 20;

    private PageView pageView;
    // Media (#91): TextureViews of the playing videos, under the page (PageView leaves their
    // pictures' rectangles transparent).
    private FrameLayout videoLayer;
    private boolean started;
    private final float[] videoBox = new float[4];
    private TextView statusLine;
    private LinearLayout consolePanel;
    private TextView consoleView;
    private ScrollView consoleScroll;
    private EditText consoleInput;
    private HorizontalScrollView tabStripScroll;
    private LinearLayout tabStrip;
    private BottomBar bottomBar;
    private FrameLayout loadBar;
    private View loadBarFill;
    private Button backButton;
    private EditText urlField;
    private Button tabsButton;
    // The URL field as a palette (#85): the rows browser_palette lists for its text, above the
    // bottom bar while the field has focus and starts with '>' or "about:".
    private ScrollView paletteScroll;
    private LinearLayout paletteList;
    // The one platform text field behind every page field: the focused form control's value,
    // caret and IME composition live here while it has focus, and every change goes to the
    // core (Browser.edit). See NOTES.md "Forms".
    private FieldMirror fieldMirror;
    // UI: the shell itself is writing the mirror (page -> field), so its watcher must not send
    // that back as an edit.
    private boolean mirrorUpdating;
    private OnBackInvokedCallback backCallback;
    private boolean viewportUpdatePending;
    // #107: the IME's side of the core-drawn URL field and console input (UI). Its text, selection
    // and composition go to the core's editor (Browser.chromeMirror) on every change.
    private FieldMirror chromeMirror;
    private boolean chromeMirrorUpdating;
    private boolean coreChrome;

    // ---- what the core showed, kept for whichever Activity is attached ---------------------------

    // Core-thread callbacks land here. Everything they keep is read and written on the UI thread
    // only (each callback hops there first), except the decoded-bitmap handles (any thread).
    static final class Shell implements Browser.Skin {
        volatile MainActivity activity;
        // UI.
        Browser.Chrome chrome;
        int shownTab;
        DisplayList list = DisplayList.EMPTY;
        float pageWidth;
        String console = "";
        Browser.Field field;
        // Per tab id, the shown page's bitmaps by image index. UI.
        final java.util.HashMap<Integer, android.util.SparseArray<android.graphics.Bitmap>> bitmaps = new java.util.HashMap<>();
        // Decoded by ImageDecoder, waiting for imageReady to place them. Any thread.
        final java.util.concurrent.ConcurrentHashMap<Long, android.graphics.Bitmap> decoded = new java.util.concurrent.ConcurrentHashMap<>();
        final java.util.concurrent.atomic.AtomicLong nextHandle = new java.util.concurrent.atomic.AtomicLong(1);

        private static final android.os.Handler ui = new android.os.Handler(android.os.Looper.getMainLooper());

        android.util.SparseArray<android.graphics.Bitmap> bitmapsOf(int tab) {
            return bitmaps.computeIfAbsent(tab, unused -> new android.util.SparseArray<>());
        }

        @Override
        public void present(int tab, DisplayList displayList, float layoutWidth, float width, int scrollY, int scrollX) {
            ui.post(() -> {
                shownTab = tab;
                list = displayList;
                pageWidth = width;
                MainActivity shown = activity;
                if (shown != null) {
                    shown.showPage(scrollY == Integer.MIN_VALUE ? PageView.KEEP_SCROLL : scrollY);
                    if (scrollX != Integer.MIN_VALUE && scrollY != Integer.MIN_VALUE) {
                        // Script scrolled (scrollTo/scrollBy): both axes, as m18's applyRequests did.
                        float scale = shown.pageView.scale();
                        shown.pageView.scrollTo(Math.round(scrollX * scale), Math.round(scrollY * scale));
                    }
                }
            });
        }

        @Override
        public void chrome(Browser.Chrome value) {
            ui.post(() -> {
                chrome = value;
                MainActivity shown = activity;
                if (shown != null) {
                    shown.showChrome();
                }
            });
        }

        @Override
        public void console(int tab, String text) {
            ui.post(() -> {
                console = text;
                MainActivity shown = activity;
                if (shown != null) {
                    shown.showConsole();
                }
            });
        }

        @Override
        public void field(Browser.Field value) {
            ui.post(() -> {
                field = value;
                MainActivity shown = activity;
                if (shown != null) {
                    shown.showField(value);
                }
            });
        }

        @Override
        public void select(Browser.Select select) {
            ui.post(() -> {
                MainActivity shown = activity;
                if (shown != null) {
                    shown.showSelect(select);
                }
            });
        }

        @Override
        public void download(int tab, String name, String type, byte[] bytes) {
            ui.post(() -> {
                MainActivity shown = activity;
                if (shown != null) {
                    shown.saveDownload(name, type, bytes);
                }
            });
        }

        @Override
        public void command(String name, String argument) {
            ui.post(() -> {
                MainActivity shown = activity;
                if (shown != null) {
                    shown.runSkinCommand(name, argument);
                }
            });
        }

        // #107: the core placed the page and the chrome again.
        @Override
        public void panels() {
            ui.post(() -> {
                MainActivity shown = activity;
                if (shown != null && shown.coreChrome) {
                    shown.refreshChrome();
                }
            });
        }

        // Core thread: the Bitmap is made here from C's pixels (C drops its copy after this).
        @Override
        public void imageReady(int tab, int index, byte[] rgba, int width, int height, long handle) {
            android.graphics.Bitmap made;
            if (rgba != null) {
                made = android.graphics.Bitmap.createBitmap(width, height, android.graphics.Bitmap.Config.ARGB_8888);
                made.copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(rgba));
            } else {
                made = decoded.remove(handle);
            }
            if (made == null) {
                return;
            }
            android.graphics.Bitmap bitmap = made;
            ui.post(() -> {
                android.util.SparseArray<android.graphics.Bitmap> images = bitmapsOf(tab);
                android.graphics.Bitmap old = images.get(index);
                if (old != null && old != bitmap) {
                    old.recycle();
                }
                images.put(index, bitmap);
                MainActivity shown = activity;
                if (shown != null && tab == shownTab) {
                    shown.pageView.invalidate();
                }
            });
        }

        @Override
        public void imagesDropped(int tab, int[] indices) {
            ui.post(() -> {
                android.util.SparseArray<android.graphics.Bitmap> images = bitmaps.get(tab);
                if (images == null) {
                    return;
                }
                if (indices == null) {
                    for (int at = 0; at < images.size(); at++) {
                        images.valueAt(at).recycle();
                    }
                    images.clear();
                    return;
                }
                for (int index : indices) {
                    android.graphics.Bitmap gone = images.get(index);
                    images.remove(index);
                    if (gone != null) {
                        gone.recycle();
                    }
                }
            });
        }

        @Override
        public void requestFrame() {
            ui.post(() -> Choreographer.getInstance().postFrameCallback(frameTimeNanos -> {
                Browser core = browser;
                if (core != null) {
                    core.frame(frameTimeNanos / 1e6);
                }
            }));
        }

        // Core thread only (Paint is not thread-safe; the UI thread draws with its own).
        private android.graphics.Paint measuring;

        @Override
        public boolean measureAdvances(int face, int[] codePoints, float[] advances) {
            if (measuring == null) {
                measuring = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG | android.graphics.Paint.SUBPIXEL_TEXT_FLAG);
            }
            return PageView.measureAdvances(measuring, face, codePoints, advances);
        }

        // WebP / AVIF: the one platform image service (no C decoder exists for either; NOTES.md
        // "#67"). Decoded to fit maximumWidth x maximumHeight (0 = unbounded), never up.
        @Override
        public long decodeImage(byte[] bytes, int maximumWidth, int maximumHeight, int[] sizes) {
            if (Build.VERSION.SDK_INT < 28) {
                return 0;
            }
            int[] natural = new int[2];
            android.graphics.Bitmap bitmap;
            try {
                android.graphics.ImageDecoder.Source source = android.graphics.ImageDecoder.createSource(java.nio.ByteBuffer.wrap(bytes));
                bitmap = android.graphics.ImageDecoder.decodeBitmap(source, (decoder, info, unused) -> {
                    int width = info.getSize().getWidth();
                    int height = info.getSize().getHeight();
                    natural[0] = width;
                    natural[1] = height;
                    float scale = 1;
                    if (maximumWidth > 0 && width > maximumWidth) {
                        scale = Math.min(scale, (float) maximumWidth / width);
                    }
                    if (maximumHeight > 0 && height > maximumHeight) {
                        scale = Math.min(scale, (float) maximumHeight / height);
                    }
                    if (scale < 1) {
                        decoder.setTargetSize(Math.max(1, Math.round(width * scale)), Math.max(1, Math.round(height * scale)));
                    }
                    decoder.setAllocator(android.graphics.ImageDecoder.ALLOCATOR_SOFTWARE);
                });
            } catch (IOException | RuntimeException unreadable) {
                return 0;
            }
            long handle = nextHandle.getAndIncrement();
            decoded.put(handle, bitmap);
            sizes[0] = bitmap.getWidth();
            sizes[1] = bitmap.getHeight();
            sizes[2] = natural[0];
            sizes[3] = natural[1];
            return handle;
        }

        @Override
        public void imageDiscard(long handle) {
            android.graphics.Bitmap bitmap = decoded.remove(handle);
            if (bitmap != null) {
                bitmap.recycle();
            }
        }

        // ---- media (#91): the phone's decoders are media_android.c -----------------------------

        // One per <video> surface the core named. The SurfaceTexture and its Surface live as long
        // as the core needs them (process lifetime, like the core): MediaCodec keeps rendering
        // into them while an Activity is recreated or the app sits in the background. The
        // TextureView that shows one belongs to the attached Activity and is made again by the
        // next one.
        static final class Video {
            final int id;
            // Overlay: MediaCodec renders into texture through surface (both made on the core thread).
            android.graphics.SurfaceTexture texture;
            android.view.Surface surface;
            // The last picture's size, and whether there is one. Core thread writes, UI reads.
            volatile int width;
            volatile int height;
            volatile boolean pictured;
            // A TextureView shows texture now. UI writes, the core reads it as videoShown's answer:
            // with false the decoder keeps at most one picture waiting in the texture.
            volatile boolean viewed;
            // UI: the attached Activity's view of the texture.
            android.view.TextureView view;
            // The fallback (no surface): pictures as pixels, two bitmaps so the core fills one
            // while the UI draws the other.
            final android.graphics.Bitmap[] pixels = new android.graphics.Bitmap[2];
            volatile int front = -1;

            Video(int id) {
                this.id = id;
            }
        }

        final java.util.concurrent.ConcurrentHashMap<Integer, Video> videos = new java.util.concurrent.ConcurrentHashMap<>();

        // Core thread.
        @Override
        public Object videoSurface(int id) {
            android.graphics.SurfaceTexture texture;
            android.view.Surface surface;
            try {
                // Detached from any GL context (API 26): the TextureView that shows it attaches it.
                texture = new android.graphics.SurfaceTexture(false);
                surface = new android.view.Surface(texture);
            } catch (RuntimeException failed) {
                android.util.Log.e("browser", "video surface " + id + ": " + failed);
                return null;
            }
            Video video = new Video(id);
            video.texture = texture;
            video.surface = surface;
            Video replaced = videos.put(id, video);
            if (replaced != null) {
                ui.post(() -> forget(replaced));
            }
            return surface;
        }

        // Core thread, once per picture rendered: cheap unless the size changed.
        @Override
        public boolean videoShown(int id, int width, int height) {
            Video video = videos.get(id);
            if (video == null) {
                return false;
            }
            if (!video.pictured || video.width != width || video.height != height) {
                video.width = width;
                video.height = height;
                video.pictured = true;
                ui.post(() -> {
                    MainActivity shown = activity;
                    if (shown != null) {
                        shown.placeVideos();
                    }
                });
            }
            return video.viewed;
        }

        // Core thread. Taken out of the table now, so a new surface under the same id (the
        // element's next load) is never the one the UI then forgets.
        @Override
        public void videoGone(int id) {
            Video video = videos.remove(id);
            if (video != null) {
                ui.post(() -> forget(video));
            }
        }

        // Core thread: the fallback's pictures, RGBA as ARGB_8888 holds them in memory.
        @Override
        public void videoPixels(int id, java.nio.ByteBuffer rgba, int width, int height) {
            Video video = videos.computeIfAbsent(id, Video::new);
            int back = video.front == 0 ? 1 : 0;
            android.graphics.Bitmap bitmap = video.pixels[back];
            if (bitmap == null || bitmap.getWidth() != width || bitmap.getHeight() != height) {
                bitmap = android.graphics.Bitmap.createBitmap(width, height, android.graphics.Bitmap.Config.ARGB_8888);
                video.pixels[back] = bitmap;
            }
            rgba.rewind();
            bitmap.copyPixelsFromBuffer(rgba);
            video.width = width;
            video.height = height;
            video.pictured = true;
            video.front = back;
            ui.post(() -> {
                MainActivity shown = activity;
                if (shown != null) {
                    shown.pageView.invalidate();
                }
            });
        }

        // UI: the view goes, then what the core no longer renders into.
        private void forget(Video video) {
            if (video.view != null && video.view.getParent() instanceof ViewGroup) {
                ((ViewGroup) video.view.getParent()).removeView(video.view);
            }
            video.view = null;
            video.viewed = false;
            if (video.surface != null) {
                video.surface.release();
            }
            if (video.texture != null) {
                video.texture.release();
            }
            video.pixels[0] = null;
            video.pixels[1] = null;
            video.front = -1;
            MainActivity shown = activity;
            if (shown != null) {
                shown.placeVideos();
                shown.pageView.invalidate();
            }
        }
    }

    // ---- lifecycle ---------------------------------------------------------------------------------

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        installCrashHandlers();
        setContentView(buildLayout());
        // Edge to edge (target 35+) puts the white root behind the status and navigation bars,
        // and Theme.Material.Light still asks for light (white) system icons: on the owner's
        // phone the clock and icons vanished and only the battery percentage, drawn dark inside
        // its white pill, showed through as a stray "73" at the top right. Dark icons fix it.
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().getInsetsController().setSystemBarsAppearance(
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                            | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS,
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                            | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR);
        }
        SHELL.activity = this;
        if (browser == null) {
            browser = new Browser(SHELL, config());
            openTrainingTabs();
        } else {
            // A recreated Activity: show what the core showed the last one.
            showChrome();
            showPage(PageView.KEEP_SCROLL);
            showConsole();
        }
        offerCrashLog();
        if (Build.VERSION.SDK_INT >= 33) {
            // Apps targeting 36 get predictive back: onBackPressed is no longer called.
            backCallback = this::goBack;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        }
    }

    // The core's configuration, once per process: who we say we are on every request (and
    // navigator.userAgent / languages repeat it), the prelude, the fonts, the directories.
    private Browser.Config config() {
        Browser.Config config = new Browser.Config();
        config.userAgent = Browser.chromeUserAgent(Build.VERSION.RELEASE, Build.MODEL);
        String version = "dev";
        try {
            version = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (android.content.pm.PackageManager.NameNotFoundException impossible) {
            // the running package always has itself
        }
        config.honestUserAgent = Browser.honestUserAgent(Build.VERSION.RELEASE, version);
        config.acceptLanguage = Browser.acceptLanguageFrom(localeTags());
        config.environmentJson = environmentJson(config.userAgent);
        config.filesDirectory = getFilesDir().getAbsolutePath();
        // Compiled scripts kept across visits and restarts, in the cache dir (Android may clear
        // it; a missing file is a compile, nothing more).
        config.cacheDirectory = getCacheDir().getAbsolutePath();
        config.scriptCacheBytes = SCRIPT_CACHE_BYTES;
        config.fontMetrics = PageView.measureFontMetrics();
        // The prelude ships as an asset (the file edited is the file that runs); without it pages
        // still run, minus navigator & co.
        config.prelude = readAsset("prelude.js");
        if (config.prelude == null) {
            android.util.Log.e("browser", "prelude.js missing");
        }
        List<String> names = new ArrayList<>();
        List<byte[]> sources = new ArrayList<>();
        for (String module : Browser.PRELUDE_MODULES) {
            byte[] source = readAsset(module + ".js");
            if (source == null) {
                android.util.Log.e("browser", module + ".js missing");
                continue;
            }
            names.add(module);
            sources.add(source);
        }
        config.moduleNames = names.toArray(new String[0]);
        config.moduleSources = sources.toArray(new byte[0][]);
        config.restoreSession = true;
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        config.density = metrics.density;
        config.width = metrics.widthPixels / metrics.density;
        config.height = metrics.heightPixels / metrics.density;
        return config;
    }

    @Override
    protected void onStart() {
        super.onStart();
        started = true;
        placeVideos();
    }

    // In the background no view shows a texture: decoders keep one picture waiting, not more.
    @Override
    protected void onStop() {
        started = false;
        placeVideos();
        super.onStop();
    }

    @Override
    protected void onPause() {
        Browser core = browser;
        if (core != null) {
            core.pause();
        }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        if (Build.VERSION.SDK_INT >= 33 && backCallback != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(backCallback);
        }
        if (SHELL.activity == this) {
            SHELL.activity = null;
        }
        // The TextureViews die with this Activity; the textures stay with the shell.
        for (Shell.Video video : SHELL.videos.values()) {
            if (video.view != null && video.view.getContext() == this) {
                video.view = null;
                video.viewed = false;
            }
        }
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

    // ---- layout ---------------------------------------------------------------------------------------

    // The toolbar row. It recognises swipes itself (intercepting only once a drag passes the
    // touch slop, so taps still reach its buttons and field) and leaves the decision of what a
    // swipe means to the activity.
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
        // Target 35+ draws edge to edge; pad by the system bars and the keyboard ourselves. The
        // bottom also clears the system gesture area, so a swipe that starts on the toolbar is
        // ours and not the system's home gesture.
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
        pageView.setWidthListener(this::onPageMoved);
        pageView.setShrinkListener(this::revealFocusedField);
        pageView.setScrollListener(this::onPageMoved);
        pageView.setVideos(SHELL.videos);
        pageView.setChromeListener(packed -> applyChromeAction(Browser.ChromeAction.parse(packed)));
        pageView.setSizeListener(this::postPanelArea);
        fieldMirror = buildFieldMirror();
        chromeMirror = buildChromeMirror();
        // The mirror sits under the page, 1 px and transparent: it must be a real, attached,
        // focusable view for the IME to talk to, but the page draws the field the user sees.
        FrameLayout pageFrame = new FrameLayout(this);
        pageFrame.addView(fieldMirror, new FrameLayout.LayoutParams(1, 1));
        pageFrame.addView(chromeMirror, new FrameLayout.LayoutParams(1, 1));
        // No background and GONE until a video is placed: under an opaque page it would only be
        // one more full-screen fill per frame.
        videoLayer = new FrameLayout(this);
        videoLayer.setVisibility(View.GONE);
        pageFrame.addView(videoLayer, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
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
        exportButton.setOnClickListener(view -> browser.command(Browser.Commands.LOG_EXPORT, ""));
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

        paletteScroll = new ScrollView(this);
        paletteScroll.setBackgroundColor(0xFFFAFAFC);
        paletteScroll.setVisibility(View.GONE);
        paletteList = new LinearLayout(this);
        paletteList.setOrientation(LinearLayout.VERTICAL);
        paletteScroll.addView(paletteList);
        root.addView(paletteScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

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
            browser.command(Browser.Commands.FORWARD, "");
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
            Browser.Chrome chrome = SHELL.chrome;
            if (focused && chrome != null) {
                urlField.setText(chrome.url);
                urlField.selectAll();
            }
            showAddress();
            showPalette();
        });
        urlField.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence text, int start, int count, int after) {
            }

            @Override
            public void onTextChanged(CharSequence text, int start, int before, int count) {
            }

            @Override
            public void afterTextChanged(Editable text) {
                showPalette();
            }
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
        consoleButton.setOnClickListener(view -> browser.command(Browser.Commands.CONSOLE_TOGGLE, ""));
        bottomBar.addView(consoleButton, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(bottomBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return root;
    }

    private void togglePanel(View panel) {
        panel.setVisibility(panel.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
        if (panel == consolePanel) {
            boolean open = panel.getVisibility() == View.VISIBLE;
            // The core sends the console text only while the panel is open.
            browser.consoleOpen(open);
            if (open) {
                consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
            }
        }
    }

    private void onBottomBarSwipe(int direction) {
        if (direction == BottomBar.SWIPE_UP) {
            urlField.requestFocus();
            showKeyboard(urlField);
            return;
        }
        Browser.Chrome chrome = SHELL.chrome;
        if (chrome == null) {
            return;
        }
        int next = direction == BottomBar.SWIPE_LEFT ? chrome.active + 1 : chrome.active - 1;
        if (next >= 0 && next < chrome.tabIds.length) {
            browser.command(Browser.Commands.TAB_SWITCH, Integer.toString(chrome.tabIds[next]));
        }
    }

    // ---- what the core presents (UI) ----------------------------------------------------------------

    private void showPage(int scrollCssY) {
        pageView.setPageWidth(SHELL.pageWidth);
        pageView.setImages(SHELL.bitmapsOf(SHELL.shownTab));
        pageView.setDisplayList(SHELL.list, scrollCssY);
        onViewportChanged();
        placeVideos();
    }

    // The page scrolled or changed size: the core learns the viewport, the videos follow the page.
    private void onPageMoved() {
        onViewportChanged();
        placeVideos();
    }

    // Media (#91): a TextureView per pictured video of the shown list, at its picture's
    // rectangle in view pixels, under the page. Called on every scroll: with no video it is one
    // check. A video not in the list (another tab, gone) is hidden and not viewed: its decoder
    // then keeps one picture waiting instead of queueing them.
    void placeVideos() {
        if (videoLayer == null) {
            return;
        }
        if (SHELL.videos.isEmpty() && videoLayer.getVisibility() == View.GONE) {
            return;
        }
        DisplayList list = SHELL.list;
        float scale = pageView.scale();
        int scrollX = pageView.getScrollX();
        int scrollY = pageView.getScrollY();
        boolean any = false;
        for (Shell.Video video : SHELL.videos.values()) {
            int ordinal = -1;
            for (int at = 0; at < list.videoCount && ordinal < 0; at++) {
                if (list.flags[list.videoItems[at]] == video.id) {
                    ordinal = at;
                }
            }
            if (ordinal < 0 || video.texture == null || !video.pictured || !started) {
                if (video.view != null) {
                    video.view.setVisibility(View.INVISIBLE);
                }
                video.viewed = false;
                continue;
            }
            if (video.view == null) {
                video.view = makeVideoView(video);
                videoLayer.addView(video.view, new FrameLayout.LayoutParams(1, 1));
            }
            list.videoPicture(ordinal, video.width, video.height, videoBox);
            int left = Math.round(videoBox[0] * scale);
            int top = Math.round(videoBox[1] * scale);
            int width = Math.max(1, Math.round(videoBox[2] * scale) - left);
            int height = Math.max(1, Math.round(videoBox[3] * scale) - top);
            ViewGroup.LayoutParams params = video.view.getLayoutParams();
            if (params.width != width || params.height != height) {
                params.width = width;
                params.height = height;
                video.view.setLayoutParams(params);
            }
            // Fixed layers undo the vertical scroll only, as PageView draws them. The page's rect
            // starts inside the view when the core draws the chrome (#107).
            video.view.setTranslationX(pageView.pageLeft() + left - scrollX);
            video.view.setTranslationY(pageView.pageTop() + (list.videoFixed[ordinal] ? top : top - scrollY));
            video.view.setVisibility(View.VISIBLE);
            video.viewed = video.view.isAttachedToWindow();
            any = true;
        }
        int layerVisibility = any ? View.VISIBLE : View.GONE;
        if (videoLayer.getVisibility() != layerVisibility) {
            videoLayer.setVisibility(layerVisibility);
        }
        pageView.setOverlayVideos(any);
    }

    private android.view.TextureView makeVideoView(Shell.Video video) {
        android.view.TextureView view = new android.view.TextureView(this);
        // False from onSurfaceTextureDestroyed: the texture is the shell's, it outlives this view.
        view.setSurfaceTextureListener(new android.view.TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(android.graphics.SurfaceTexture texture, int width, int height) {
            }

            @Override
            public void onSurfaceTextureSizeChanged(android.graphics.SurfaceTexture texture, int width, int height) {
            }

            @Override
            public boolean onSurfaceTextureDestroyed(android.graphics.SurfaceTexture texture) {
                return false;
            }

            @Override
            public void onSurfaceTextureUpdated(android.graphics.SurfaceTexture texture) {
            }
        });
        view.setSurfaceTexture(video.texture);
        return view;
    }

    private void showChrome() {
        Browser.Chrome chrome = SHELL.chrome;
        if (chrome == null) {
            return;
        }
        if (chrome.chromePanels != coreChrome) {
            setCoreChrome(chrome.chromePanels);
        }
        if (coreChrome) {
            refreshChrome();
            return;
        }
        renderTabStrip(chrome);
        showAddress();
        boolean shown = !chrome.status.isEmpty();
        statusLine.setVisibility(shown ? View.VISIBLE : View.GONE);
        if (shown) {
            statusLine.setText(chrome.status);
        }
        // INVISIBLE, not GONE, when idle: the strip keeps its 3 dp so the page does not jump.
        boolean loading = chrome.progress > 0 && chrome.progress < 1;
        loadBar.setVisibility(loading ? View.VISIBLE : View.INVISIBLE);
        loadBarFill.setScaleX(loading ? chrome.progress : 0);
        backButton.setEnabled(chrome.canGoBack || chrome.canGoForward);
    }

    private void showConsole() {
        if (coreChrome) {
            refreshChrome();  // the text is the core's copy (jni_browser.c); the chrome draws it
            return;
        }
        consoleView.setText(SHELL.console);
        consoleScroll.post(() -> consoleScroll.fullScroll(View.FOCUS_DOWN));
    }

    private void renderTabStrip(Browser.Chrome chrome) {
        tabStrip.removeAllViews();
        for (int index = 0; index < chrome.tabIds.length; index++) {
            int id = chrome.tabIds[index];
            LinearLayout chip = new LinearLayout(this);
            chip.setOrientation(LinearLayout.HORIZONTAL);
            chip.setGravity(Gravity.CENTER_VERTICAL);
            chip.setBackgroundColor(index == chrome.active ? Color.WHITE : 0xFFD4D4DA);
            TextView label = new TextView(this);
            label.setText(chrome.tabLabels[index]);
            label.setTextColor(Color.BLACK);
            label.setPadding(dp(12), dp(10), dp(4), dp(10));
            label.setOnClickListener(view -> browser.command(Browser.Commands.TAB_SWITCH, Integer.toString(id)));
            chip.addView(label);
            TextView close = new TextView(this);
            close.setText("×");
            close.setContentDescription("Close tab");
            close.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
            close.setTextColor(0xFF555555);
            close.setPadding(dp(6), dp(6), dp(10), dp(6));
            close.setOnClickListener(view -> browser.command(Browser.Commands.TAB_CLOSE, Integer.toString(id)));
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
        // The core asks for the URL field back (url.focus) once the tab is there.
        newTab.setOnClickListener(view -> browser.command(Browser.Commands.TAB_NEW, ""));
        tabStrip.addView(newTab);
        tabsButton.setText(String.valueOf(chrome.tabIds.length));
    }

    // The field at rest shows where you are (title, else the URL). While it is being edited the
    // chrome leaves it alone: a page loading meanwhile would replace what is being typed (the
    // focus listener put the URL in when editing began).
    private void showAddress() {
        Browser.Chrome chrome = SHELL.chrome;
        if (chrome == null || urlField.hasFocus()) {
            return;
        }
        urlField.setText(chrome.loading || chrome.title.isEmpty() ? chrome.url : chrome.title);
    }

    // The palette under the URL field: rebuilt on each edit (a few dozen rows at most, ranked
    // by the core; nothing here but the views).
    private void showPalette() {
        Browser.Palette palette = urlField.hasFocus() ? Browser.palette(urlField.getText().toString()) : null;
        paletteList.removeAllViews();
        if (palette == null || palette.mode == Browser.Palette.ADDRESS) {
            paletteScroll.setVisibility(View.GONE);
            return;
        }
        int shown = Math.min(palette.names.length, 8);
        for (int index = 0; index < shown; index++) {
            int chosen = index;
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.VERTICAL);
            row.setPadding(dp(14), dp(6), dp(14), dp(6));
            if (index == 0) {
                row.setBackgroundColor(0xFFE8F0FE);  // what Enter takes
            }
            TextView label = new TextView(this);
            label.setText(palette.labels[index]);
            label.setTextColor(Color.BLACK);
            label.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
            row.addView(label);
            TextView description = new TextView(this);
            description.setText(palette.descriptions[index]);
            description.setTextColor(0xFF5F6368);
            description.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
            row.addView(description);
            row.setOnClickListener(view -> runPaletteEntry(palette, chosen));
            paletteList.addView(row);
        }
        if (shown == 0) {
            TextView empty = new TextView(this);
            empty.setText(palette.mode == Browser.Palette.PAGES ? "No about: page by that name; Go opens the address" : "No command matches");
            empty.setTextColor(0xFF5F6368);
            empty.setPadding(dp(14), dp(10), dp(14), dp(10));
            paletteList.addView(empty);
        }
        paletteScroll.setVisibility(View.VISIBLE);
    }

    private void runPaletteEntry(Browser.Palette palette, int index) {
        String argument = palette.argumentKinds[index] == 0 ? "" : palette.argument;
        hideKeyboard(urlField);
        urlField.clearFocus();
        browser.command(palette.names[index], argument);
    }

    // A command row the core handed back for this skin to carry out (Shell.command). UI.
    private void runSkinCommand(String name, String argument) {
        if (coreChrome && !name.equals(Browser.Commands.LOG_EXPORT)) {
            applyChromeAction(Browser.ChromeAction.parse(
                    Browser.chromeSkinCommand(name.getBytes(StandardCharsets.UTF_8), argument.getBytes(StandardCharsets.UTF_8))));
            return;
        }
        switch (name) {
            case Browser.Commands.URL_FOCUS:
                urlField.requestFocus();
                showKeyboard(urlField);
                break;
            case Browser.Commands.PALETTE_OPEN:
                urlField.requestFocus();
                urlField.setText(argument.isEmpty() ? ">" : argument);
                urlField.setSelection(urlField.getText().length());
                showKeyboard(urlField);
                break;
            case Browser.Commands.CONSOLE_TOGGLE:
                togglePanel(consolePanel);
                break;
            case Browser.Commands.LOG_EXPORT:
                // The core's report is the argument; this skin's own has more in it (the device,
                // the APK's hash, a crash file, the build variant's timing), so it is used instead.
                exportErrorLog(null);
                break;
            default:
                break;
        }
    }

    // ---- input (UI) ------------------------------------------------------------------------------------

    // The page view's size or scroll changed: once per frame at most, the core learns it (and
    // runs IntersectionObserver checks and lazy image requests from it).
    private void onViewportChanged() {
        if (viewportUpdatePending) {
            return;
        }
        viewportUpdatePending = true;
        Choreographer.getInstance().postFrameCallback(frameTimeNanos -> {
            viewportUpdatePending = false;
            float density = pageView.density();
            if (pageView.pageWidthPixels() <= 0 || density <= 0) {
                return;
            }
            browser.viewport(pageView.pageWidthDensity(), pageView.pageHeightDensity(), pageView.scrollCssXExact(), pageView.scrollCssYExact(), density);
        });
    }

    private void onPageTapped(float pageX, float pageY, String nearbyHref) {
        if (coreChrome && Browser.chromePageTapped() == 1) {
            leaveChromeMirror();
            refreshChrome();
        }
        if (urlField.hasFocus()) {
            urlField.clearFocus();
            hideKeyboard(urlField);
        }
        browser.tap(pageX, pageY, nearbyHref);
    }

    // Go in the URL field: the palette's first row when it lists any, else the text is an
    // address or words to search for (the core decides which).
    private void navigateFromUrlField() {
        String typed = urlField.getText().toString();
        Browser.Palette palette = Browser.palette(typed);
        if (palette.mode != Browser.Palette.ADDRESS && palette.names.length > 0) {
            runPaletteEntry(palette, 0);
            return;
        }
        if (palette.mode == Browser.Palette.COMMANDS) {
            return;  // nothing matches: the field stays open to fix the word
        }
        hideKeyboard(urlField);
        urlField.clearFocus();
        if (!typed.trim().isEmpty()) {
            browser.command(Browser.Commands.NAVIGATE, typed);
        }
    }

    private void goBack() {
        if (coreChrome) {
            applyChromeAction(Browser.ChromeAction.parse(Browser.chromeBack()));
            return;
        }
        Browser.Chrome chrome = SHELL.chrome;
        if (chrome == null || !chrome.canGoBack) {
            // Nothing to go back to in this tab: leave the app but keep it (and its tabs) alive,
            // the way a browser's back behaves at the start of history.
            moveTaskToBack(true);
            return;
        }
        browser.command(Browser.Commands.BACK, "");
    }

    private void runConsoleLine() {
        String source = consoleInput.getText().toString();
        if (source.trim().isEmpty()) {
            return;
        }
        consoleInput.setText("");
        browser.consoleLine(source);
    }

    private void hideKeyboard(View view) {
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.hideSoftInputFromWindow(view.getWindowToken(), 0);
        }
    }

    private void showKeyboard(View view) {
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.showSoftInput(view, InputMethodManager.SHOW_IMPLICIT);
        }
    }

    // ---- forms (UI) --------------------------------------------------------------------------------------

    // ---- #107: the core-drawn chrome (UI) -----------------------------------------------------------

    // android.chrome changed: the skin's own views give way to the core's chrome, or come back.
    private void setCoreChrome(boolean on) {
        coreChrome = on;
        int hidden = on ? View.GONE : View.VISIBLE;
        bottomBar.setVisibility(hidden);
        loadBar.setVisibility(on ? View.GONE : View.INVISIBLE);
        statusLine.setVisibility(View.GONE);
        paletteScroll.setVisibility(View.GONE);
        tabStripScroll.setVisibility(View.GONE);
        if (consolePanel.getVisibility() == View.VISIBLE) {
            togglePanel(consolePanel);
        }
        if (urlField.hasFocus()) {
            hideKeyboard(urlField);
            urlField.clearFocus();
        }
        if (!on) {
            leaveChromeMirror();
        }
        pageView.setCoreChrome(on);
        if (on) {
            postPanelArea();
        } else {
            browser.panelArea(0, 0, 0);
            onPageMoved();
        }
    }

    // The window the core lays the chrome and the page out in: the whole page view, with the
    // console's and the tab strip's room as the chrome has them now.
    private void postPanelArea() {
        if (!coreChrome || browser == null || pageView.getWidth() <= 0) {
            return;
        }
        float density = pageView.density();
        int flags = Browser.chromeAreaFlags();
        browser.consoleOpen((flags & Browser.PANEL_AREA_CONSOLE) != 0);
        browser.panelArea(pageView.getWidth() / density, pageView.getHeight() / density, flags);
        refreshChrome();
    }

    // Rebuilds the chrome's picture from what the core showed and the editors' state, and places
    // the page where the core put it.
    void refreshChrome() {
        if (!coreChrome || pageView.getWidth() <= 0) {
            return;
        }
        float density = pageView.density();
        int[] keyboard = new int[1];
        byte[] bytes = Browser.chromeBuild(pageView.getWidth() / density, pageView.getHeight() / density, keyboard);
        DisplayList list;
        try {
            list = bytes != null ? DisplayList.parse(bytes) : DisplayList.EMPTY;
        } catch (IllegalArgumentException malformed) {
            list = DisplayList.EMPTY;
        }
        pageView.setChrome(list, Browser.chromePage(), Browser.chromePanels());
        if (keyboard[0] == 1) {
            loadChromeMirror();
        } else if (keyboard[0] == -1) {
            leaveChromeMirror();
        }
    }

    private void applyChromeAction(Browser.ChromeAction action) {
        switch (action.kind) {
            case Browser.ChromeAction.COMMAND:
                browser.command(action.command, action.argument);
                break;
            case Browser.ChromeAction.AREA:
                postPanelArea();
                break;
            case Browser.ChromeAction.PANEL:
                browser.panelInput(action.panel, action.panelKind, action.x, action.y, action.delta);
                break;
            case Browser.ChromeAction.CONSOLE_LINE:
                browser.consoleLine(action.argument);
                break;
            case Browser.ChromeAction.BACKGROUND:
                // Nothing to go back to in this tab: leave the app but keep it alive (goBack's rule).
                moveTaskToBack(true);
                break;
            case Browser.ChromeAction.SEARCH_ENGINES:
                showSearchEngineMenu();
                break;
            default:
                break;
        }
        if (action.keyboard == -1) {
            leaveChromeMirror();
        }
        if (action.kind == Browser.ChromeAction.EDIT || action.kind == Browser.ChromeAction.CONSOLE_LINE || action.keyboard == 1) {
            loadChromeMirror();
        }
        refreshChrome();
    }

    private FieldMirror buildChromeMirror() {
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
                sendChromeMirror();
            }
        });
        mirror.selectionListener = this::sendChromeMirror;
        mirror.setOnEditorActionListener((view, actionId, event) -> {
            boolean enterKey = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN;
            if (actionId != EditorInfo.IME_NULL || enterKey) {
                applyChromeAction(Browser.ChromeAction.parse(Browser.chromeEnter()));
                return true;
            }
            return false;
        });
        return mirror;
    }

    // UTF-8 bytes of text before UTF-16 index (the core's editors count bytes).
    private static int utf8Offset(String text, int index) {
        int clamped = Math.max(0, Math.min(index, text.length()));
        return text.substring(0, clamped).getBytes(StandardCharsets.UTF_8).length;
    }

    // The IME changed the mirror (typing, composition, a selection): its whole state to the core.
    private void sendChromeMirror() {
        if (chromeMirrorUpdating || !chromeMirror.hasFocus() || !coreChrome) {
            return;
        }
        Editable editable = chromeMirror.getText();
        String text = editable.toString();
        int compositionStart = BaseInputConnection.getComposingSpanStart(editable);
        int compositionEnd = BaseInputConnection.getComposingSpanEnd(editable);
        if (compositionStart < 0 || compositionEnd < 0) {
            compositionStart = 0;
            compositionEnd = 0;
        }
        Browser.chromeMirror(text.getBytes(StandardCharsets.UTF_8), utf8Offset(text, chromeMirror.getSelectionStart()),
                utf8Offset(text, chromeMirror.getSelectionEnd()), utf8Offset(text, compositionStart), utf8Offset(text, compositionEnd));
        refreshChrome();
    }

    // An editor of the core's took the keyboard: the mirror loads its text and selection and the
    // IME comes up on it.
    private void loadChromeMirror() {
        byte[] packed = Browser.chromeEditor();
        if (packed == null || packed.length < 12) {
            return;
        }
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(packed);
        int which = buffer.getInt();
        int selectionStart = buffer.getInt();
        int selectionEnd = buffer.getInt();
        String text = new String(packed, 12, packed.length - 12, StandardCharsets.UTF_8);
        // Byte offsets back to UTF-16 units.
        int start = new String(packed, 12, Math.min(selectionStart, packed.length - 12), StandardCharsets.UTF_8).length();
        int end = new String(packed, 12, Math.min(selectionEnd, packed.length - 12), StandardCharsets.UTF_8).length();
        chromeMirrorUpdating = true;
        if (which == 1) {
            chromeMirror.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
            chromeMirror.setImeOptions(EditorInfo.IME_ACTION_GO);
        } else {
            chromeMirror.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
            chromeMirror.setImeOptions(EditorInfo.IME_ACTION_DONE);
        }
        chromeMirror.setText(text);
        chromeMirror.setSelection(Math.min(start, text.length()), Math.min(end, text.length()));
        chromeMirrorUpdating = false;
        if (fieldMirror.hasFocus()) {
            fieldMirror.clearFocus();
        }
        chromeMirror.requestFocus();
        InputMethodManager manager = getSystemService(InputMethodManager.class);
        if (manager != null) {
            manager.restartInput(chromeMirror);
        }
        showKeyboard(chromeMirror);
    }

    private void leaveChromeMirror() {
        if (chromeMirror != null && chromeMirror.hasFocus()) {
            hideKeyboard(chromeMirror);
            chromeMirror.clearFocus();
        }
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
                browser.enter();
                return true;
            }
            return false;
        });
        return mirror;
    }

    // The mirror changed (typing, IME composition, caret): its whole state goes to the core.
    private void sendMirror() {
        if (mirrorUpdating || !fieldMirror.hasFocus() || browser == null) {
            return;
        }
        Editable text = fieldMirror.getText();
        browser.edit(text.toString(), fieldMirror.getSelectionEnd(), BaseInputConnection.getComposingSpanStart(text),
                BaseInputConnection.getComposingSpanEnd(text));
    }

    private static int inputTypeFor(int hint) {
        switch (hint) {
            case Browser.FIELD_HINT_EMAIL:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS;
            case Browser.FIELD_HINT_URL:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
            case Browser.FIELD_HINT_TEL:
                return InputType.TYPE_CLASS_PHONE;
            case Browser.FIELD_HINT_NUMBER:
                return InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL | InputType.TYPE_NUMBER_FLAG_SIGNED;
            case Browser.FIELD_HINT_PASSWORD:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD;
            case Browser.FIELD_HINT_TEXTAREA:
                return InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES;
            default:
                return InputType.TYPE_CLASS_TEXT;
        }
    }

    // field null: no text field has focus, so the keyboard goes away.
    private void showField(Browser.Field field) {
        if (field == null) {
            if (fieldMirror.hasFocus()) {
                hideKeyboard(fieldMirror);
                fieldMirror.clearFocus();
            }
            return;
        }
        mirrorUpdating = true;
        fieldMirror.setInputType(inputTypeFor(field.hint));
        fieldMirror.setImeOptions(field.hint == Browser.FIELD_HINT_SEARCH ? EditorInfo.IME_ACTION_SEARCH : EditorInfo.IME_ACTION_GO);
        fieldMirror.setFilters(field.maximumLength >= 0 ? new InputFilter[] {new InputFilter.LengthFilter(field.maximumLength)} : new InputFilter[0]);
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
        if (field.box[3] > 0) {
            pageView.revealCss(field.box[1], field.box[1] + field.box[3]);
        }
    }

    // The page view got shorter (the keyboard came up): keep the focused field in view.
    private void revealFocusedField() {
        Browser.Field field = SHELL.field;
        if (field != null && fieldMirror.hasFocus() && field.box[3] > 0) {
            pageView.revealCss(field.box[1], field.box[1] + field.box[3]);
        }
    }

    // A <select>: the platform's single-choice list. Disabled options ignore taps.
    private void showSelect(Browser.Select select) {
        new AlertDialog.Builder(this).setSingleChoiceItems(select.labels, select.selected, (dialog, which) -> {
            if (select.disabled[which]) {
                return;
            }
            dialog.dismiss();
            browser.chooseOption(select.select, which);
        }).show();
    }

    // ---- search engine and cookies (UI) -----------------------------------------------------------

    private static final int MENU_CLEAR_COOKIES = 1000;
    private static final int MENU_SET_CUSTOM_ENGINE = 1001;
    private static final int MENU_CLEAR_CACHE = 1002;
    private static final int MENU_REOPEN_TAB = 1003;
    private static final int MENU_FIND = 1004;
    private static final int MENU_RELOAD = 1005;
    private static final int MENU_STOP = 1006;
    private static final int MENU_COMMANDS = 1007;
    private static final int MENU_SITE_JAVASCRIPT = 1008;
    private static final int MENU_SITE_IMAGES = 1009;
    // search.engine's argument for each of Browser.SEARCH_ENGINE_NAMES (custom: its template).
    private static final String[] SEARCH_ENGINE_ARGUMENTS = {"google", "duckduckgo"};

    // The custom search engine: a URL with %s for the query (Kagi's "search URL with token", for
    // one). Choosing the custom engine with no template asks for one first.
    private void askForSearchTemplate() {
        Browser.Chrome chrome = SHELL.chrome;
        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setHint("https://example.com/search?q=%s");
        input.setText(chrome != null ? chrome.searchTemplate : "");
        new AlertDialog.Builder(this).setTitle("Custom search engine").setMessage("Search URL with %s where the query goes").setView(input)
                .setPositiveButton("Use", (dialog, which) -> {
                    String template = input.getText().toString().trim();
                    if (!Browser.isSearchTemplate(template)) {
                        android.widget.Toast.makeText(this, "Needs an http(s) address containing %s", android.widget.Toast.LENGTH_LONG).show();
                        return;
                    }
                    browser.command(Browser.Commands.SEARCH_ENGINE, template);
                }).setNegativeButton("Cancel", null).show();
    }

    private void showSearchEngineMenu() {
        Browser.Chrome chrome = SHELL.chrome;
        int engine = chrome != null ? chrome.searchEngine : Browser.SEARCH_GOOGLE;
        String template = chrome != null ? chrome.searchTemplate : "";
        PopupMenu menu = new PopupMenu(this, urlField);
        for (int choice = 0; choice < Browser.SEARCH_ENGINE_NAMES.length; choice++) {
            menu.getMenu().add(0, choice, choice, "Search with " + Browser.SEARCH_ENGINE_NAMES[choice]).setChecked(choice == engine);
        }
        menu.getMenu().setGroupCheckable(0, true, true);
        int order = Browser.SEARCH_ENGINE_NAMES.length;
        menu.getMenu().add(1, MENU_SET_CUSTOM_ENGINE, order++, "Set custom search URL…");
        menu.getMenu().add(1, MENU_RELOAD, order++, "Reload");
        menu.getMenu().add(1, MENU_STOP, order++, "Stop loading");
        menu.getMenu().add(1, MENU_FIND, order++, "Find in page…");
        menu.getMenu().add(1, MENU_REOPEN_TAB, order++, "Reopen closed tab");
        menu.getMenu().add(1, MENU_SITE_JAVASCRIPT, order++, "JavaScript on/off for this site");
        menu.getMenu().add(1, MENU_SITE_IMAGES, order++, "Images on/off for this site");
        menu.getMenu().add(1, MENU_COMMANDS, order++, "All commands…");
        menu.getMenu().add(1, MENU_CLEAR_COOKIES, order++, "Clear cookies");
        menu.getMenu().add(1, MENU_CLEAR_CACHE, order++, "Clear cache");
        menu.setOnMenuItemClickListener(item -> {
            switch (item.getItemId()) {
                case MENU_CLEAR_COOKIES:
                    browser.command(Browser.Commands.COOKIES_CLEAR, "");
                    android.widget.Toast.makeText(this, "Cookies cleared", android.widget.Toast.LENGTH_SHORT).show();
                    return true;
                case MENU_CLEAR_CACHE:
                    browser.command(Browser.Commands.CACHE_CLEAR, "");
                    android.widget.Toast.makeText(this, "Cache cleared", android.widget.Toast.LENGTH_SHORT).show();
                    return true;
                case MENU_RELOAD:
                    browser.command(Browser.Commands.RELOAD, "");
                    return true;
                case MENU_STOP:
                    browser.command(Browser.Commands.STOP, "");
                    return true;
                case MENU_FIND:
                    browser.command(Browser.Commands.FIND, "");  // no text: the core opens the palette on it
                    return true;
                case MENU_REOPEN_TAB:
                    browser.command(Browser.Commands.TAB_REOPEN, "");
                    return true;
                case MENU_COMMANDS:
                    browser.command(Browser.Commands.PALETTE_OPEN, "");
                    return true;
                case MENU_SITE_JAVASCRIPT:
                    browser.command(Browser.Commands.SITE_JAVASCRIPT, "");  // the console says which way it went
                    return true;
                case MENU_SITE_IMAGES:
                    browser.command(Browser.Commands.SITE_IMAGES, "");
                    return true;
                default:
                    break;
            }
            if (item.getItemId() == MENU_SET_CUSTOM_ENGINE || (item.getItemId() == Browser.SEARCH_CUSTOM && !Browser.isSearchTemplate(template))) {
                askForSearchTemplate();
                return true;
            }
            boolean custom = item.getItemId() == Browser.SEARCH_CUSTOM;
            browser.command(Browser.Commands.SEARCH_ENGINE, custom ? template : SEARCH_ENGINE_ARGUMENTS[item.getItemId()]);
            return true;
        });
        menu.show();
    }

    // ---- assets and the device ----------------------------------------------------------------------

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

    // The device as navigator and screen describe it to pages.
    private String environmentJson(String userAgent) {
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        org.json.JSONObject json = new org.json.JSONObject();
        try {
            json.put("userAgent", userAgent);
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
            browser.command(Browser.Commands.TAB_NEW, url);
        }
        try {
            opened.createNewFile();
        } catch (IOException ignored) {
            // opens them again next start: harmless
        }
    }

    // ---- downloads and the error log (UI) ------------------------------------------------------------

    // <a download href=blob:...> (m8.3): the bytes go to cache/exports (served read-only by
    // LogProvider, like the error log) and to the share sheet, from where the owner can send or
    // save them. The directory keeps only the newest export: an error-log export empties it too.
    private void saveDownload(String name, String type, byte[] bytes) {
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
                runOnUiThread(() -> android.widget.Toast.makeText(this, "Download not saved: " + failure.getMessage(), android.widget.Toast.LENGTH_LONG)
                        .show());
                return;
            }
            runOnUiThread(() -> {
                android.content.Intent send = new android.content.Intent(android.content.Intent.ACTION_SEND);
                send.setType(mime);
                send.putExtra(android.content.Intent.EXTRA_STREAM, LogProvider.exportUri(fileName));
                send.putExtra(android.content.Intent.EXTRA_SUBJECT, fileName);
                send.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
                startActivity(android.content.Intent.createChooser(send, "Save or send " + fileName));
            });
        });
    }

    // Native crashes: C's signal handlers write files/crash-<time>-<signal>.log. Java crashes:
    // this handler logs the stack and writes the same kind of file, then lets the platform's
    // handler do what it always does. Once per process.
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
            runOnUiThread(() -> new AlertDialog.Builder(this).setMessage("The browser stopped unexpectedly last time. Export the crash log?")
                    .setPositiveButton("Export", (dialog, which) -> exportErrorLog(newest))
                    .setNegativeButton("Not now", (dialog, which) -> ioThread.execute(() -> newest.renameTo(new File(directory, newest.getName() + ".seen"))))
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
        Browser.Chrome chrome = SHELL.chrome;
        String template = chrome != null ? chrome.searchTemplate : "";
        Browser core = browser;
        ioThread.execute(() -> {
            // The core keeps the last navigations (custom searches already redacted there).
            List<String> navigations = core != null ? core.recentNavigations() : new ArrayList<>();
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
                    template);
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
                return;
            }
            if (crash != null) {
                crash.renameTo(new File(filesDirectory, crash.getName() + ".seen"));
            }
            // The pgo-gen build shares its profile with the log: the owner's way to get the
            // .profraw off the phone without adb. Its name carries the source id that build.sh
            // --pgo-use checks.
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
