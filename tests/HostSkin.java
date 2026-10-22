package dev.meliksah.browser;

import java.awt.image.BufferedImage;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

// The skin the host tools use (#67): WptRunner, Screenshot, SiteProbe drive the browser core
// through Browser.java (the Android skin's platform half, HttpURLConnection included) and this
// class stands in for the views: it keeps what the core presents, makes BufferedImages of the
// page's images for drawing, answers requested frames every 16 ms, and decodes formats C
// does not read with ImageIO (as the app's ImageDecoder does on the phone).
class HostSkin implements Browser.Skin {
    volatile Browser browser;
    volatile DisplayList list = DisplayList.EMPTY;
    volatile int presents;
    // The width the core laid the shown page out at (a <meta name=viewport> page is wider).
    volatile float layoutWidth;
    volatile Browser.Chrome chrome;
    // Images of the shown pages by tab, then index (core thread writes, the tool reads after).
    final java.util.Map<Integer, java.util.Map<Integer, BufferedImage>> images = new java.util.concurrent.ConcurrentHashMap<>();
    private final java.util.Map<Long, BufferedImage> decoded = new java.util.concurrent.ConcurrentHashMap<>();
    private final java.util.concurrent.atomic.AtomicLong nextHandle = new java.util.concurrent.atomic.AtomicLong(1);
    private final ScheduledExecutorService frames = Executors.newSingleThreadScheduledExecutor(runnable -> {
        Thread thread = new Thread(runnable, "frames");
        thread.setDaemon(true);
        return thread;
    });
    private final java.util.concurrent.atomic.AtomicBoolean frameQueued = new java.util.concurrent.atomic.AtomicBoolean();
    private final long started = System.nanoTime();

    // The prelude and its modules from src/js, and a host device: tools only differ in size.
    static Browser.Config config(Path js, float width, float height, float density, float[] fontMetrics, String languages) throws java.io.IOException {
        Browser.Config config = new Browser.Config();
        config.prelude = Files.readAllBytes(js.resolve("prelude.js"));
        config.moduleNames = Browser.PRELUDE_MODULES;
        config.moduleSources = new byte[Browser.PRELUDE_MODULES.length][];
        for (int index = 0; index < Browser.PRELUDE_MODULES.length; index++) {
            config.moduleSources[index] = Files.readAllBytes(js.resolve(Browser.PRELUDE_MODULES[index] + ".js"));
        }
        config.userAgent = Browser.chromeUserAgent("16", "Linux");
        config.acceptLanguage = "en-US,en;q=0.9";
        config.environmentJson = "{\"userAgent\":\"" + config.userAgent + "\",\"languages\":" + languages + ",\"platform\":\"Linux aarch64\","
                + "\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,\"screenWidth\":" + Math.round(width)
                + ",\"screenHeight\":" + Math.round(height) + ",\"devicePixelRatio\":" + density + "}";
        config.restoreSession = false;
        config.width = width;
        config.height = height;
        config.density = density;
        config.fontMetrics = fontMetrics;
        return config;
    }

    @Override
    public void present(int tab, DisplayList displayList, float layoutWidth, float pageWidth, int scrollY, int scrollX) {
        list = displayList;
        this.layoutWidth = layoutWidth;
        presents++;
    }

    @Override
    public void chrome(Browser.Chrome value) {
        chrome = value;
    }

    @Override
    public void console(int tab, String text) {
    }

    @Override
    public void field(Browser.Field field) {
    }

    @Override
    public void select(Browser.Select select) {
    }

    @Override
    public void download(int tab, String name, String type, byte[] bytes) {
        try {
            Path saved = java.nio.file.Paths.get(System.getProperty("java.io.tmpdir"), "probe-download-" + name.replaceAll("[^A-Za-z0-9.-]", "_"));
            Files.write(saved, bytes);
            System.out.println("  download " + name + " (" + bytes.length + " bytes, " + type + ") -> " + saved);
        } catch (java.io.IOException failure) {
            System.out.println("  download " + name + " not saved: " + failure.getMessage());
        }
    }

    @Override
    public void imageReady(int tab, int index, byte[] rgba, int width, int height, long handle) {
        BufferedImage made;
        if (rgba != null) {
            made = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    int at = (y * width + x) * 4;
                    made.setRGB(x, y, ((rgba[at + 3] & 255) << 24) | ((rgba[at] & 255) << 16) | ((rgba[at + 1] & 255) << 8) | (rgba[at + 2] & 255));
                }
            }
        } else {
            made = decoded.remove(handle);
        }
        if (made != null) {
            images.computeIfAbsent(tab, unused -> new java.util.concurrent.ConcurrentHashMap<>()).put(index, made);
        }
    }

    @Override
    public void imagesDropped(int tab, int[] indices) {
        java.util.Map<Integer, BufferedImage> shown = images.get(tab);
        if (shown == null) {
            return;
        }
        if (indices == null) {
            shown.clear();
            return;
        }
        for (int index : indices) {
            shown.remove(index);
        }
    }

    @Override
    public void requestFrame() {
        if (frameQueued.compareAndSet(false, true)) {
            frames.schedule(() -> {
                frameQueued.set(false);
                Browser target = browser;
                if (target != null) {
                    target.frame((System.nanoTime() - started) / 1e6);
                }
            }, 16, TimeUnit.MILLISECONDS);
        }
    }

    @Override
    public long decodeImage(byte[] bytes, int maximumWidth, int maximumHeight, int[] sizes) {
        BufferedImage image;
        try {
            image = javax.imageio.ImageIO.read(new java.io.ByteArrayInputStream(bytes));
        } catch (java.io.IOException | RuntimeException failure) {
            return 0;
        }
        if (image == null) {
            return 0;
        }
        long handle = nextHandle.getAndIncrement();
        decoded.put(handle, image);
        sizes[0] = image.getWidth();
        sizes[1] = image.getHeight();
        sizes[2] = image.getWidth();
        sizes[3] = image.getHeight();
        return handle;
    }

    @Override
    public void imageDiscard(long handle) {
        decoded.remove(handle);
    }

    // ---- helpers the tools share ----------------------------------------------------------------

    // Until the active tab's load is over (document, sheets, scripts), or the deadline.
    static boolean waitLoaded(Browser browser, long timeoutMs) throws InterruptedException {
        long until = System.nanoTime() + timeoutMs * 1_000_000L;
        while (System.nanoTime() < until) {
            if (!browser.loading(browser.activeTab())) {
                return true;
            }
            Thread.sleep(2);
        }
        return false;
    }

    // Until the active tab waits for none of mask (Browser.BUSY_*), or the deadline.
    static boolean waitQuiet(Browser browser, int mask, long timeoutMs) throws InterruptedException {
        long until = System.nanoTime() + timeoutMs * 1_000_000L;
        while (System.nanoTime() < until) {
            if ((browser.busy(browser.activeTab()) & mask) == 0) {
                return true;
            }
            Thread.sleep(2);
        }
        return false;
    }

    // Until source evaluates to true in the active tab, checking every pollMs.
    static boolean waitUntil(Browser browser, String source, long timeoutMs, long pollMs) throws InterruptedException {
        long until = System.nanoTime() + timeoutMs * 1_000_000L;
        while (System.nanoTime() < until) {
            if (browser.evaluate(browser.activeTab(), source, "<tool>").text.equals("true")) {
                return true;
            }
            Thread.sleep(pollMs);
        }
        return false;
    }

    // A fresh tab per run (history.length 1, nothing left from the last page), the old one closed.
    static int freshTab(Browser browser) throws InterruptedException {
        int old = browser.activeTab();
        browser.openTab();
        long until = System.nanoTime() + 5_000_000_000L;
        while (browser.activeTab() == old && System.nanoTime() < until) {
            Thread.sleep(1);
        }
        browser.closeTab(old);
        return browser.activeTab();
    }
}
