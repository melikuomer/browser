package dev.meliksah.browser;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.view.GestureDetector;
import android.view.MotionEvent;
import android.view.View;
import android.widget.OverScroller;

// Draws a DisplayList with Canvas and scrolls it. Layout happens in C on the JS thread;
// this View only replays what it was given, so drawing never waits on layout or JS.
//
// Coordinates: the display list is in CSS px; the canvas is scaled by display density
// times zoom (zoom < 1 only when the page's <meta name=viewport> asks for a layout wider
// than the screen: Speedometer's width=850 on a 412 dp phone draws at 0.48), so at zoom 1
// 16 CSS px text is 16 dp. Scroll offsets (getScrollX/Y) are in device px, as View wants.
final class PageView extends View {
    // Every tap goes to the page (click listeners run in C on the JS thread). nearbyHref
    // is the link within finger's reach of the tap, for when the tap itself hit nothing.
    interface TapListener {
        void onTap(float pageX, float pageY, String nearbyHref);
    }

    private DisplayList list = DisplayList.EMPTY;
    // The shown page's bitmaps by image index (Tab.bitmaps), drawn into IMAGE items' boxes.
    // No allocation per frame: one RectF, one Paint.
    private android.util.SparseArray<android.graphics.Bitmap> images = new android.util.SparseArray<>();
    private final android.graphics.RectF imageBox = new android.graphics.RectF();
    private final Paint imagePaint = new Paint(Paint.FILTER_BITMAP_FLAG);
    // Background images (DisplayList.PATTERN): a shader per draw, the matrix reused.
    private final Paint patternPaint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final android.graphics.Matrix patternMatrix = new android.graphics.Matrix();
    private static final int IMAGE_PLACEHOLDER = 0xFFF1F3F4;
    // Inline-SVG shapes (DisplayList.PATH): one Path rewound per shape, no allocation per draw.
    private final android.graphics.Path svgPath = new android.graphics.Path();
    private final float density;
    // CSS px -> device px: density * zoom. Every conversion in this class goes through it.
    private float scale;
    // The width the shown page asked for (Tab.pageWidth), 0 for the view's own width.
    private float pageWidth;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final OverScroller scroller;
    private final GestureDetector gestures;
    private TapListener tapListener;
    // Media (#91): the shell's videos by surface id. A VIDEO item whose video has a TextureView
    // placed under this view gets its picture's rectangle cleared to transparent (the view then
    // draws into its own hardware layer, so the clear reaches the TextureView and not the window);
    // what the list draws after the item still lands on top of the video, as it should.
    private java.util.Map<Integer, MainActivity.Shell.Video> videos = java.util.Collections.emptyMap();
    private boolean overlayVideos;
    private final float[] videoBox = new float[4];
    private final Paint clearPaint = new Paint();
    // #107, android.chrome core: the core draws the chrome and places the page. The page is drawn
    // in pageLeft..pageRight x pageTop..pageBottom (device px of this view) and every page metric
    // below (scroll range, layout width, height) is that rect's, not the view's; the chrome's
    // list and the panels' lists are drawn over the rest at density. Native mode: the rect is the
    // whole view and nothing else changes.
    interface ChromeListener {
        // A touch on the chrome or a panel was classified: what the core said to do (packed ChromeAction).
        void onChromeAction(byte[] action);
    }

    private boolean coreChrome;
    private int pageLeft;
    private int pageTop;
    private int pageRight;
    private int pageBottom;
    private DisplayList chromeList = DisplayList.EMPTY;
    private DisplayList[] panelLists = new DisplayList[0];
    private float[] panelRects = new float[0];
    private ChromeListener chromeListener;
    // The chrome's touch in progress (UI): who it belongs to (chromeOwner at the down), where it
    // went down and was last, CSS px, and whether it moved past the slop or fired a long press.
    private int touchOwner = -1;
    private float downX;
    private float downY;
    private float lastX;
    private float lastY;
    private boolean touchMoved;
    private boolean longPressFired;
    private final int touchSlop;
    private final Runnable longPress = () -> {
        longPressFired = true;
        dispatchChromeTouch(Browser.TOUCH_LONG_PRESS, downX, downY, 0, 0);
    };
    // The scale the list being drawn uses (snap rounds to its device pixels): the page's scale, or
    // density for the chrome and the panels.
    private float drawScale;
    // Reported to the owner when the width changes, so it can ask C for a new layout.
    private Runnable widthListener;
    private Runnable shrinkListener;
    private Runnable scrollListener;

    // The faces layout measured with (measureFontMetrics) plus their italics. Drawing with a
    // face layout did not measure would put text where layout did not expect it.
    private static final Typeface[] FACES = {
        Typeface.DEFAULT,
        Typeface.DEFAULT_BOLD,
        Typeface.MONOSPACE,
        Typeface.create(Typeface.MONOSPACE, Typeface.BOLD),
    };
    private static final Typeface[] ITALIC_FACES = {
        Typeface.create(Typeface.DEFAULT, Typeface.ITALIC),
        Typeface.create(Typeface.DEFAULT, Typeface.BOLD_ITALIC),
        Typeface.create(Typeface.MONOSPACE, Typeface.ITALIC),
        Typeface.create(Typeface.MONOSPACE, Typeface.BOLD_ITALIC),
    };
    private static final int FONT_TABLE_SIZE = 768;

    // Ahem, the CSS test font (web-platform-tests reftests): loaded from the APK's assets on
    // the first page that asks for it. Layout gives every glyph 1em, which is what Ahem draws.
    private Typeface ahemFace;

    private Typeface ahem() {
        if (ahemFace == null) {
            try {
                ahemFace = Typeface.createFromAsset(getContext().getAssets(), "Ahem.ttf");
            } catch (RuntimeException missing) {
                ahemFace = Typeface.DEFAULT;
            }
        }
        return ahemFace;
    }

    PageView(Context context) {
        super(context);
        density = context.getResources().getDisplayMetrics().density;
        scale = density;
        setBackgroundColor(Color.WHITE);
        setFocusable(true);
        setVerticalScrollBarEnabled(true);
        clearPaint.setXfermode(new android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.CLEAR));
        scroller = new OverScroller(context);
        touchSlop = android.view.ViewConfiguration.get(context).getScaledTouchSlop();
        gestures = new GestureDetector(context, new GestureDetector.SimpleOnGestureListener() {
            @Override
            public boolean onDown(MotionEvent event) {
                scroller.forceFinished(true);
                return true;
            }

            @Override
            public boolean onScroll(MotionEvent first, MotionEvent current, float distanceX, float distanceY) {
                scrollTo(getScrollX() + Math.round(distanceX), getScrollY() + Math.round(distanceY));
                return true;
            }

            @Override
            public boolean onFling(MotionEvent first, MotionEvent current, float velocityX, float velocityY) {
                scroller.fling(getScrollX(), getScrollY(), -Math.round(velocityX), -Math.round(velocityY), 0, maximumScrollX(), 0, maximumScrollY());
                postInvalidateOnAnimation();
                return true;
            }

            @Override
            public boolean onSingleTapUp(MotionEvent event) {
                float pageX = (event.getX() + getScrollX()) / scale;
                float pageY = (event.getY() + getScrollY()) / scale;
                String href = list.linkAt(pageX, pageY, 8);
                if (tapListener != null) {
                    tapListener.onTap(pageX, pageY, href);
                }
                return true;
            }
        });
    }

    void setTapListener(TapListener listener) {
        tapListener = listener;
    }

    void setVideos(java.util.Map<Integer, MainActivity.Shell.Video> shellVideos) {
        videos = shellVideos;
    }

    // Whether a TextureView is placed under this view now. The layer costs a full-view texture,
    // so it exists only while a video is shown this way.
    void setOverlayVideos(boolean any) {
        if (any == overlayVideos) {
            return;
        }
        overlayVideos = any;
        setLayerType(any ? View.LAYER_TYPE_HARDWARE : View.LAYER_TYPE_NONE, null);
        invalidate();
    }

    // Called after the scroll position changed (finger, fling, or scrollTo), at most once
    // per draw: the shell tells the page its viewport and lazy work follows it.
    void setScrollListener(Runnable listener) {
        scrollListener = listener;
    }

    @Override
    protected void onScrollChanged(int left, int top, int oldLeft, int oldTop) {
        super.onScrollChanged(left, top, oldLeft, oldTop);
        if (scrollListener != null) {
            scrollListener.run();
        }
    }

    // CSS px from the top of the page to the top of the view.
    float scrollCssYExact() {
        return getScrollY() / scale;
    }

    float scrollCssXExact() {
        return getScrollX() / scale;
    }

    float heightCss() {
        return pageHeightPixels() / scale;
    }

    // The page's rect in this view, device px: the whole view unless the core places it (#107).
    int pageWidthPixels() {
        return coreChrome ? pageRight - pageLeft : getWidth();
    }

    int pageHeightPixels() {
        return coreChrome ? pageBottom - pageTop : getHeight();
    }

    // The page's size in CSS px at density (no zoom): what the viewport is.
    float pageWidthDensity() {
        return pageWidthPixels() / density;
    }

    float pageHeightDensity() {
        return pageHeightPixels() / density;
    }

    boolean coreChrome() {
        return coreChrome;
    }

    // Where the page's rect starts in this view, device px (videos are placed under it).
    int pageLeft() {
        return pageLeft;
    }

    int pageTop() {
        return pageTop;
    }

    void setChromeListener(ChromeListener listener) {
        chromeListener = listener;
    }

    // #107: the core draws the chrome (on) or the skin's views do (off). Off puts the page back
    // over the whole view.
    void setCoreChrome(boolean on) {
        if (on == coreChrome) {
            return;
        }
        coreChrome = on;
        setVerticalScrollBarEnabled(!on);
        if (!on) {
            chromeList = DisplayList.EMPTY;
            panelLists = new DisplayList[0];
            panelRects = new float[0];
        }
        setPageRect(0, 0, getWidth(), getHeight());
    }

    // The chrome as the core last built it (Browser.chromeBuild), the page's rect (CSS px at
    // density) and the panels (Browser.chromePanels' packing). UI.
    void setChrome(DisplayList list, float[] page, byte[] panels) {
        chromeList = list != null ? list : DisplayList.EMPTY;
        if (panels == null) {
            panelLists = new DisplayList[0];
            panelRects = new float[0];
        } else {
            java.nio.ByteBuffer buffer = java.nio.ByteBuffer.wrap(panels);
            int count = buffer.getInt();
            DisplayList[] lists = new DisplayList[count];
            float[] rects = new float[count * 4];
            for (int index = 0; index < count; index++) {
                buffer.getInt();  // the panel's id: chromeTouch finds panels by position
                for (int side = 0; side < 4; side++) {
                    rects[index * 4 + side] = buffer.getFloat();
                }
                int length = buffer.getInt();
                byte[] bytes = new byte[length];
                buffer.get(bytes);
                DisplayList parsed;
                try {
                    parsed = DisplayList.parse(bytes);
                } catch (IllegalArgumentException malformed) {
                    parsed = DisplayList.EMPTY;
                }
                lists[index] = parsed;
            }
            panelLists = lists;
            panelRects = rects;
        }
        if (page != null && page.length == 4) {
            setPageRect(Math.round(page[0] * density), Math.round(page[1] * density), Math.round((page[0] + page[2]) * density),
                    Math.round((page[1] + page[3]) * density));
        }
        invalidate();
    }

    // The page moved or changed size inside the view: the same reactions as a view size change.
    private void setPageRect(int left, int top, int right, int bottom) {
        int oldWidth = pageWidthPixels();
        int oldHeight = pageHeightPixels();
        pageLeft = left;
        pageTop = top;
        pageRight = Math.max(left, right);
        pageBottom = Math.max(top, bottom);
        pageChanged(pageWidthPixels(), pageHeightPixels(), oldWidth, oldHeight);
    }

    float density() {
        return density;
    }

    // Device px per CSS px as drawn: density, times the zoom-out of a wide viewport page.
    float scale() {
        return scale;
    }

    // Called when the view gets shorter (the keyboard came up), so a focused field can be
    // brought back into view.
    void setShrinkListener(Runnable listener) {
        shrinkListener = listener;
    }

    // Scrolls the least distance that shows CSS px top..bottom with a small margin; the
    // bottom wins when the range is taller than the view.
    void revealCss(float top, float bottom) {
        int margin = Math.round(16 * scale);
        int topPixels = Math.round(top * scale) - margin;
        int bottomPixels = Math.round(bottom * scale) + margin;
        int y = getScrollY();
        int height = pageHeightPixels();
        if (bottomPixels > y + height) {
            y = bottomPixels - height;
        }
        if (topPixels < y) {
            y = topPixels;
        }
        scroller.forceFinished(true);
        scrollTo(getScrollX(), y);
    }

    // The shown page's requested layout width (0: the view's width). A wider request zooms
    // the drawing out so the whole width fits; layoutWidth() then answers that width. The
    // caller re-lays the page out when layoutWidth() changed. No pinch zoom: the page is
    // shown whole, as a phone browser shows it at its initial scale.
    void setPageWidth(float width) {
        pageWidth = width;
        updateScale();
    }

    private void updateScale() {
        float viewCss = pageWidthPixels() / density;
        scale = pageWidth > viewCss && viewCss > 0 ? density * viewCss / pageWidth : density;
    }

    void setWidthListener(Runnable listener) {
        widthListener = listener;
    }

    // Width in CSS px that layout should use, or 0 before the first measure.
    float layoutWidth() {
        return pageWidthPixels() / scale;
    }

    static final int KEEP_SCROLL = -1;

    // scrollCssY: where to put the top of the view, in CSS px (0 for a new page, a saved
    // position for back/forward and restore), or KEEP_SCROLL for the same page laid out
    // again (new width, a script's change, the fresh copy replacing a saved one).
    void setImages(android.util.SparseArray<android.graphics.Bitmap> bitmaps) {
        images = bitmaps;
        invalidate();
    }

    void setDisplayList(DisplayList displayList, int scrollCssY) {
        list = displayList != null ? displayList : DisplayList.EMPTY;
        scroller.forceFinished(true);
        if (scrollCssY == KEEP_SCROLL) {
            scrollTo(getScrollX(), getScrollY());  // clamped to the new extent
        } else {
            scrollTo(0, Math.round(scrollCssY * scale));
        }
        invalidate();
    }

    // The scroll position in CSS px, what a history entry keeps.
    int scrollCssY() {
        return Math.round(getScrollY() / scale);
    }

    private int maximumScrollX() {
        return Math.max(0, Math.round(list.contentWidth * scale) - pageWidthPixels());
    }

    private int maximumScrollY() {
        return Math.max(0, Math.round(list.contentHeight * scale) - pageHeightPixels());
    }

    @Override
    public void scrollTo(int x, int y) {
        super.scrollTo(Math.max(0, Math.min(x, maximumScrollX())), Math.max(0, Math.min(y, maximumScrollY())));
    }

    @Override
    public void computeScroll() {
        if (scroller.computeScrollOffset()) {
            scrollTo(scroller.getCurrX(), scroller.getCurrY());
            postInvalidateOnAnimation();
        }
    }

    @Override
    protected int computeVerticalScrollRange() {
        return Math.max(pageHeightPixels(), Math.round(list.contentHeight * scale));
    }

    @Override
    protected int computeVerticalScrollOffset() {
        return getScrollY();
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (!coreChrome) {
            return gestures.onTouchEvent(event) || super.onTouchEvent(event);
        }
        float x = event.getX() / density;
        float y = event.getY() / density;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            touchOwner = Browser.chromeOwner(x, y);
            downX = x;
            downY = y;
            lastX = x;
            lastY = y;
            touchMoved = false;
            longPressFired = false;
            if (touchOwner != 0) {
                postDelayed(longPress, android.view.ViewConfiguration.getLongPressTimeout());
            }
        }
        if (touchOwner == 0) {
            // The page's own scrolling and taps, in the page rect's coordinates.
            event.offsetLocation(-pageLeft, -pageTop);
            boolean handled = gestures.onTouchEvent(event);
            event.offsetLocation(pageLeft, pageTop);
            return handled || super.onTouchEvent(event);
        }
        if (action == MotionEvent.ACTION_MOVE) {
            if (!touchMoved && (Math.abs(x - downX) * density > touchSlop || Math.abs(y - downY) * density > touchSlop)) {
                touchMoved = true;
                removeCallbacks(longPress);
            }
            if (touchMoved && touchOwner == 2) {
                dispatchChromeTouch(Browser.TOUCH_DRAG, x, y, x - lastX, y - lastY);
            }
            lastX = x;
            lastY = y;
        } else if (action == MotionEvent.ACTION_UP) {
            removeCallbacks(longPress);
            if (!longPressFired) {
                if (!touchMoved) {
                    dispatchChromeTouch(Browser.TOUCH_TAP, x, y, 0, 0);
                } else if (touchOwner == 1) {
                    dispatchChromeTouch(Browser.TOUCH_SWIPE, downX, downY, x - downX, y - downY);
                }
            }
            touchOwner = -1;
        } else if (action == MotionEvent.ACTION_CANCEL) {
            removeCallbacks(longPress);
            touchOwner = -1;
        }
        return true;
    }

    private void dispatchChromeTouch(int kind, float x, float y, float dx, float dy) {
        byte[] packed = Browser.chromeTouch(kind, x, y, dx, dy);
        if (chromeListener != null) {
            chromeListener.onChromeAction(packed);
        }
    }

    @Override
    protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        super.onSizeChanged(width, height, oldWidth, oldHeight);
        if (coreChrome) {
            // The core places the page in the new window (the owner posts the area from its size
            // listener); the page's reactions wait for that rect.
            if (sizeListener != null) {
                sizeListener.run();
            }
            return;
        }
        pageChanged(width, height, oldWidth, oldHeight);
    }

    // The core chrome's owner reposts the panel area when the view's size changes (#107).
    private Runnable sizeListener;

    void setSizeListener(Runnable listener) {
        sizeListener = listener;
    }

    private void pageChanged(int width, int height, int oldWidth, int oldHeight) {
        updateScale();
        if (width != oldWidth && widthListener != null) {
            widthListener.run();
        }
        if (height < oldHeight && shrinkListener != null) {
            shrinkListener.run();
        }
        // A new height (keyboard up or down) is a new viewport: the page learns it now, and C
        // then reports the shown list stale so it is laid out again. Before m8.3 this waited
        // for the next scroll or list, and taps were hit-tested against geometry the screen
        // did not show (Speedometer's centred Start button moved ~110 px under the finger).
        if (height != oldHeight && scrollListener != null) {
            scrollListener.run();
        }
    }

    // Box edges and text baselines land on whole device pixels, as browsers paint them: a
    // fill edge at y=51.2 would blend a row half-and-half, and two boxes that meet at a
    // fraction would show a seam. Layout stays fractional; only painting rounds.
    private float snap(float value) {
        return Math.round(value * drawScale) / drawScale;
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (!coreChrome) {
            drawList(canvas, list, scale, getScrollY() / scale, getHeight() / scale);
            return;
        }
        // View.draw translated the canvas by the scroll offset: the page's rect is placed in
        // scrolled coordinates, the chrome and the panels in the view's own.
        int scrollX = getScrollX();
        int scrollY = getScrollY();
        canvas.save();
        canvas.clipRect(scrollX + pageLeft, scrollY + pageTop, scrollX + pageRight, scrollY + pageBottom);
        canvas.translate(pageLeft, pageTop);
        drawList(canvas, list, scale, scrollY / scale, pageHeightPixels() / scale);
        canvas.restore();
        canvas.save();
        canvas.translate(scrollX, scrollY);
        for (int index = 0; index < panelLists.length; index++) {
            float left = panelRects[index * 4] * density;
            float top = panelRects[index * 4 + 1] * density;
            float width = panelRects[index * 4 + 2];
            float height = panelRects[index * 4 + 3];
            canvas.save();
            canvas.clipRect(left, top, left + width * density, top + height * density);
            canvas.translate(left, top);
            drawList(canvas, panelLists[index], density, 0, height);
            canvas.restore();
        }
        drawList(canvas, chromeList, density, 0, getHeight() / density);
        canvas.restore();
    }

    // One display list at listScale (device px per its CSS px), the part from scrolledTop to
    // scrolledTop + viewHeight (CSS px) only. The page's images and videos are this view's.
    private void drawList(Canvas canvas, DisplayList current, float listScale, float scrolledTop, float viewHeight) {
        drawScale = listScale;
        canvas.save();
        canvas.scale(listScale, listScale);
        // Inside a fixed layer items are in viewport coordinates: the scroll is undone there,
        // and culling uses the viewport range. Clips nest with save/restore.
        boolean fixed = false;
        for (int index = 0; index < current.count; index++) {
            int kind = current.kinds[index];
            float top = fixed ? 0 : scrolledTop;
            float bottom = top + viewHeight;
            if (kind == DisplayList.LAYER) {
                boolean wantFixed = current.flags[index] == DisplayList.LAYER_FIXED;
                if (wantFixed && !fixed) {
                    canvas.save();
                    canvas.translate(0, scrolledTop);
                } else if (!wantFixed && fixed) {
                    canvas.restore();
                }
                fixed = wantFixed;
            } else if (kind == DisplayList.CLIP_PUSH) {
                canvas.save();
                canvas.clipRect(snap(current.x[index]), snap(current.y[index]), snap(current.x[index] + current.width[index]),
                        snap(current.y[index] + current.height[index]));
            } else if (kind == DisplayList.CLIP_POP) {
                canvas.restore();
            } else if (kind == DisplayList.OPACITY) {
                // One offscreen layer per group, composited at its alpha on restore: children
                // that overlap inside it do not darken each other. Clips and the fixed layer
                // nest inside it (layout writes the group around the whole box).
                canvas.saveLayerAlpha(null, current.flags[index]);
            } else if (kind == DisplayList.OPACITY_END) {
                canvas.restore();
            } else if (kind == DisplayList.PATTERN) {
                float areaTop = current.y[index];
                float areaBottom = areaTop + current.height[index];
                if (areaBottom < top || areaTop > bottom) {
                    continue;
                }
                android.graphics.Bitmap bitmap = images.get(current.flags[index]);
                if (bitmap == null || bitmap.isRecycled()) {
                    continue;
                }
                int ordinal = (int) current.fontSize[index];
                int repeat = current.repeats[ordinal];
                // The tile grid starts on a whole device pixel, like box edges.
                float tileX = snap(current.tiles[ordinal * 4]);
                float tileY = snap(current.tiles[ordinal * 4 + 1]);
                float tileWidth = current.tiles[ordinal * 4 + 2];
                float tileHeight = current.tiles[ordinal * 4 + 3];
                float left = current.x[index];
                float right = left + current.width[index];
                canvas.save();
                canvas.clipRect(snap(left), snap(areaTop), snap(right), snap(areaBottom));
                // A direction that does not repeat shows the one tile's band of the area.
                if ((repeat & DisplayList.REPEAT_X) == 0) {
                    canvas.clipRect(snap(tileX), snap(areaTop), snap(tileX + tileWidth), snap(areaBottom));
                }
                if ((repeat & DisplayList.REPEAT_Y) == 0) {
                    canvas.clipRect(snap(left), snap(tileY), snap(right), snap(tileY + tileHeight));
                }
                android.graphics.BitmapShader shader = new android.graphics.BitmapShader(bitmap, android.graphics.Shader.TileMode.REPEAT,
                        android.graphics.Shader.TileMode.REPEAT);
                patternMatrix.setScale(tileWidth / bitmap.getWidth(), tileHeight / bitmap.getHeight());
                patternMatrix.postTranslate(tileX, tileY);
                shader.setLocalMatrix(patternMatrix);
                patternPaint.setShader(shader);
                canvas.drawRect(left, areaTop, right, areaBottom, patternPaint);
                patternPaint.setShader(null);
                canvas.restore();
            } else if (kind == DisplayList.PATH) {
                int ordinal = (int) current.fontSize[index];
                float originX = current.x[index];
                float originY = current.y[index];
                float strokeWidth = current.width[index];
                if (originY + current.pathExtent[ordinal * 2 + 1] + strokeWidth < top
                        || originY + current.pathExtent[ordinal * 2] - strokeWidth > bottom) {
                    continue;
                }
                svgPath.rewind();
                int pathFlags = current.flags[index];
                svgPath.setFillType((pathFlags & DisplayList.PATH_EVENODD) != 0 ? android.graphics.Path.FillType.EVEN_ODD
                        : android.graphics.Path.FillType.WINDING);
                float[] data = current.pathData;
                int at = current.pathStart[ordinal];
                int end = at + current.pathLength[ordinal];
                while (at < end) {
                    int command = (int) data[at++];
                    if (command == DisplayList.PATH_MOVE) {
                        svgPath.moveTo(originX + data[at], originY + data[at + 1]);
                        at += 2;
                    } else if (command == DisplayList.PATH_LINE) {
                        svgPath.lineTo(originX + data[at], originY + data[at + 1]);
                        at += 2;
                    } else if (command == DisplayList.PATH_CUBIC) {
                        svgPath.cubicTo(originX + data[at], originY + data[at + 1], originX + data[at + 2], originY + data[at + 3],
                                originX + data[at + 4], originY + data[at + 5]);
                        at += 6;
                    } else {
                        svgPath.close();
                    }
                }
                int fill = current.colors[index];
                if ((fill >>> 24) != 0) {
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(fill);
                    canvas.drawPath(svgPath, paint);
                }
                int stroke = current.pathStroke[ordinal];
                if ((stroke >>> 24) != 0) {
                    int cap = (pathFlags >> 1) & 3;
                    int join = (pathFlags >> 3) & 3;
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setColor(stroke);
                    paint.setStrokeWidth(strokeWidth);
                    paint.setStrokeCap(cap == 1 ? Paint.Cap.ROUND : cap == 2 ? Paint.Cap.SQUARE : Paint.Cap.BUTT);
                    paint.setStrokeJoin(join == 1 ? Paint.Join.ROUND : join == 2 ? Paint.Join.BEVEL : Paint.Join.MITER);
                    canvas.drawPath(svgPath, paint);
                    // The shared paint goes back to what the rect and text code expects.
                    paint.setStrokeCap(Paint.Cap.BUTT);
                    paint.setStrokeJoin(Paint.Join.MITER);
                    paint.setStrokeWidth(1);
                }
            } else if (kind == DisplayList.VIDEO) {
                float videoTop = current.y[index];
                if (videoTop + current.height[index] < top || videoTop > bottom) {
                    continue;
                }
                // Black box first: the letterbox bars, and the whole picture until there is one.
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(current.colors[index]);
                canvas.drawRect(current.x[index], videoTop, current.x[index] + current.width[index], videoTop + current.height[index], paint);
                MainActivity.Shell.Video video = videos.get(current.flags[index]);
                if (video == null || !video.pictured) {
                    continue;
                }
                current.videoPicture((int) current.fontSize[index], video.width, video.height, videoBox);
                if (overlayVideos && video.view != null && video.view.getVisibility() == View.VISIBLE) {
                    canvas.drawRect(videoBox[0], videoBox[1], videoBox[2], videoBox[3], clearPaint);
                } else {
                    int front = video.front;
                    android.graphics.Bitmap pixels = front >= 0 ? video.pixels[front] : null;
                    if (pixels != null) {
                        imageBox.set(videoBox[0], videoBox[1], videoBox[2], videoBox[3]);
                        canvas.drawBitmap(pixels, null, imageBox, imagePaint);
                    }
                }
            } else if (kind == DisplayList.IMAGE) {
                float imageTop = current.y[index];
                float imageBottom = imageTop + current.height[index];
                if (imageBottom < top || imageTop > bottom) {
                    continue;
                }
                imageBox.set(current.x[index], imageTop, current.x[index] + current.width[index], imageBottom);
                android.graphics.Bitmap bitmap = images.get(current.flags[index]);
                if (bitmap != null && !bitmap.isRecycled()) {
                    canvas.drawBitmap(bitmap, null, imageBox, imagePaint);
                } else {
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(IMAGE_PLACEHOLDER);
                    canvas.drawRect(imageBox, paint);
                }
            } else if (kind == DisplayList.TEXT) {
                float size = current.fontSize[index];
                float baseline = current.y[index];
                if (baseline + size * 0.5f < top || baseline - size * 1.2f > bottom) {
                    continue;
                }
                int flags = current.flags[index];
                int face = ((flags & DisplayList.TEXT_BOLD) != 0 ? 1 : 0) + ((flags & DisplayList.TEXT_MONOSPACE) != 0 ? 2 : 0);
                if ((flags & DisplayList.TEXT_AHEM) != 0) {
                    paint.setTypeface(ahem());
                } else {
                    paint.setTypeface((flags & DisplayList.TEXT_ITALIC) != 0 ? ITALIC_FACES[face] : FACES[face]);
                }
                paint.setTextSize(size);
                paint.setColor(current.colors[index]);
                paint.setStyle(Paint.Style.FILL);
                paint.setUnderlineText((flags & DisplayList.TEXT_UNDERLINE) != 0);
                paint.setStrikeThruText((flags & DisplayList.TEXT_STRIKE) != 0);
                canvas.drawText(current.texts[index], current.x[index], snap(baseline), paint);
            } else if (kind == DisplayList.RECT) {
                float rectTop = current.y[index];
                float rectBottom = rectTop + current.height[index];
                if (rectBottom < top || rectTop > bottom) {
                    continue;
                }
                paint.setColor(current.colors[index]);
                int shape = current.flags[index];
                boolean outline = (shape & DisplayList.RECT_OUTLINE) != 0;
                paint.setStyle(outline ? Paint.Style.STROKE : Paint.Style.FILL);
                paint.setStrokeWidth(1);
                float left = current.x[index];
                float right = left + current.width[index];
                if ((shape & DisplayList.RECT_OVAL) != 0) {
                    canvas.drawOval(left, rectTop, right, rectBottom, paint);
                } else if ((shape & DisplayList.RECT_ROUND) != 0) {
                    // border-radius in quarter px in bits 8..31; 0 there means the 2 px of controls.
                    float radius = (shape >>> 8) / 4f;
                    if (radius == 0) {
                        radius = 2;
                    }
                    canvas.drawRoundRect(left, rectTop, right, rectBottom, radius, radius, paint);
                } else {
                    canvas.drawRect(snap(left), snap(rectTop), snap(right), snap(rectBottom), paint);
                }
            }
        }
        if (fixed) {
            canvas.restore();
        }
        canvas.restore();
    }

    // Advances in em of code points past FONT_TABLE_SIZE (#94), each measured alone, in the
    // Typeface drawText draws that face with, so a Cyrillic run ends where layout put the next
    // item. paint belongs to the calling thread (the core thread's, MainActivity.Shell).
    // getTextWidths gives a surrogate pair's advance on its first unit and 0 on the second.
    static boolean measureAdvances(Paint paint, int face, int[] codePoints, float[] advances) {
        paint.setTypeface(FACES[face]);
        paint.setTextSize(100);
        char[] units = new char[2];
        float[] widths = new float[2];
        for (int index = 0; index < codePoints.length; index++) {
            int count = Character.toChars(codePoints[index], units, 0);
            paint.getTextWidths(units, 0, count, widths);
            advances[index] = (widths[0] + (count == 2 ? widths[1] : 0)) / 100f;
        }
        return true;
    }

    // Advance widths in em for every code point below FONT_TABLE_SIZE in each of the four
    // faces, then a fallback per face and a wide advance, in the order Dom.setFontMetrics
    // wants. Measured at 100 px so rounding inside measureText stays below 1%. Any thread:
    // it uses its own Paint.
    static float[] measureFontMetrics() {
        float[] advances = new float[4 * FONT_TABLE_SIZE + 4 + 1];
        Paint measuring = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        measuring.setTextSize(100);
        char[] one = new char[1];
        for (int face = 0; face < 4; face++) {
            measuring.setTypeface(FACES[face]);
            for (int codePoint = 0; codePoint < FONT_TABLE_SIZE; codePoint++) {
                one[0] = (char) codePoint;
                advances[face * FONT_TABLE_SIZE + codePoint] = measuring.measureText(one, 0, 1) / 100f;
            }
            // Past the table: Greek, Cyrillic and most other alphabets average about an 'n'.
            advances[4 * FONT_TABLE_SIZE + face] = measuring.measureText("n") / 100f;
        }
        measuring.setTypeface(FACES[0]);
        advances[4 * FONT_TABLE_SIZE + 4] = measuring.measureText("汉") / 100f;
        return advances;
    }
}
