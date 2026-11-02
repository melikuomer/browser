package dev.meliksah.browser;

import java.awt.BasicStroke;
import java.awt.Color;
import java.awt.Font;
import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.Shape;
import java.awt.geom.AffineTransform;
import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

// Host screenshots (milestone 7; #67: through the browser core): each page loads through the
// app's own path -- the C core's fetches (with the app's headers), sheets, scripts, the
// web-globals prelude, layout at 412 CSS px -- behind Browser.java, and the display list is
// drawn with Java2D the way PageView draws it, at 2x, into a PNG. Fonts are Android's own Roboto
// and Droid Sans Mono (out/fonts, copied from the redroid rootfs), and layout measures with the
// same fonts, so line breaks match what is drawn.
//   name=url               live: every response the page fetched is saved as a fixture
//                          (<fixture dir>/<name>.<n>.bin) with <fixture dir>/../loads/<name>.map
//   name=fixture:<f>@<url> offline: the saved fixture <f> (its tests/fixtures/loads/<f>.map),
//                          URLs not in the map answer 404
//   name=about:<page>      an about: page (#84) of the page shot before it: the first one opens a
//                          tab of its own and keeps the page's tab (about: pages inspect the tab
//                          active before theirs); the ones after it reuse that tab
//   java -Dsun.awt.fontconfig=out/fonts/fontconfig.properties -Djava.library.path=out/host \
//        -cp <classes> dev.meliksah.browser.Screenshot <src/js> <fonts dir> <png dir> <fixture dir> name=url...
// (m18 drove the Java shell classes, and saved fixtures by sheet/script ordinal:
// snapshots/c67/Screenshot-m18.java.)
public final class Screenshot {
    static Font regular;
    static Font monospace;
    static boolean aboutViewer;

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        loadFonts(arguments[1]);
        Files.createDirectories(Paths.get(arguments[2]));
        Files.createDirectories(Paths.get(arguments[3]));
        HostSkin skin = new HostSkin();
        Browser browser = new Browser(skin, HostSkin.config(js, 412, 780, 2.625f, measureFonts(), "[\"tr-TR\",\"tr\",\"en-US\"]"));
        skin.browser = browser;
        for (int index = 4; index < arguments.length; index++) {
            String name = arguments[index].substring(0, arguments[index].indexOf('='));
            String url = arguments[index].substring(arguments[index].indexOf('=') + 1);
            shoot(browser, skin, name, url, arguments[2], arguments[3]);
        }
        browser.close();
        System.exit(0);
    }

    // URL -> file lines (tests/fixtures/loads/<name>.map), files relative to the fixtures root.
    static java.util.Map<String, Path> readMap(Path map, Path root) throws java.io.IOException {
        java.util.Map<String, Path> files = new java.util.HashMap<>();
        for (String line : Files.readAllLines(map, StandardCharsets.UTF_8)) {
            int tab = line.indexOf('\t');
            if (tab > 0) {
                files.put(line.substring(0, tab), root.resolve(line.substring(tab + 1)));
            }
        }
        return files;
    }

    static void shoot(Browser browser, HostSkin skin, String name, String url, String pngDirectory, String fixtureDirectory) throws Exception {
        long started = System.nanoTime();
        boolean offline = url.startsWith("fixture:");
        Path fixtures = Paths.get(fixtureDirectory);
        Path root = fixtures.getParent();
        java.util.Map<String, Path> map = new java.util.HashMap<>();
        java.util.Map<String, String> recorded = new java.util.concurrent.ConcurrentHashMap<>();
        if (offline) {
            String fixture = url.substring(8, url.indexOf('@'));
            url = url.substring(url.indexOf('@') + 1);
            map = readMap(root.resolve("loads").resolve(fixture + ".map"), root);
            java.util.Map<String, Path> answers = map;
            Browser.fixtureNetwork = requested -> {
                // The map holds URLs as written; requests come percent-encoded and "/"-rooted.
                Path file = answers.get(requested);
                if (file == null && requested.endsWith("/")) {
                    file = answers.get(requested.substring(0, requested.length() - 1));
                }
                try {
                    return file != null && Files.exists(file) ? Files.readAllBytes(file) : null;
                } catch (java.io.IOException unreadable) {
                    return null;
                }
            };
        } else {
            Browser.fixtureNetwork = null;
            String fixtureName = name;
            java.util.concurrent.atomic.AtomicInteger saved = new java.util.concurrent.atomic.AtomicInteger();
            Browser.recorder = (requested, status, body, length) -> {
                if (status >= 400 || recorded.containsKey(requested)) {
                    return;
                }
                String file = fixtures.getFileName() + "/" + fixtureName + "." + saved.getAndIncrement() + ".bin";
                try {
                    Files.write(root.resolve(file), java.util.Arrays.copyOf(body, length));
                    recorded.put(requested, file);
                } catch (java.io.IOException failure) {
                    System.out.println("  fixture not saved: " + failure.getMessage());
                }
            };
        }
        int tab;
        if (url.startsWith("about:")) {
            if (!aboutViewer) {
                int old = browser.activeTab();
                browser.openTab();
                long until = System.nanoTime() + 5_000_000_000L;
                while (browser.activeTab() == old && System.nanoTime() < until) {
                    Thread.sleep(1);
                }
            }
            aboutViewer = true;
        } else {
            HostSkin.freshTab(browser);
            aboutViewer = false;
        }
        browser.navigate(url);
        HostSkin.waitLoaded(browser, 60000);
        tab = browser.activeTab();
        // As the m18 tool: 30 frames' worth of the page's own timers and frames.
        Thread.sleep(500);
        HostSkin.waitQuiet(browser, Browser.BUSY_IMAGES | Browser.BUSY_FRAMES | Browser.BUSY_LAYOUT, 3000);
        DisplayList list = DisplayList.parse(browser.layout(tab, 412));
        String console = browser.console(tab);
        // The whole console (stacks included) beside the PNG, for finding where a page dies.
        Files.write(Paths.get(pngDirectory, name + ".console.txt"), console.getBytes(StandardCharsets.UTF_8));
        File output = new File(pngDirectory, name + ".png");
        java.util.Map<Integer, BufferedImage> installed = skin.images.getOrDefault(tab, new java.util.HashMap<>());
        images = installed::get;
        draw(list, output);
        images = null;
        Browser.fixtureNetwork = null;
        Browser.recorder = null;
        if (!offline && !recorded.isEmpty()) {
            StringBuilder lines = new StringBuilder();
            for (java.util.Map.Entry<String, String> entry : recorded.entrySet()) {
                lines.append(entry.getKey()).append('\t').append(entry.getValue()).append('\n');
            }
            Files.createDirectories(root.resolve("loads"));
            Files.write(root.resolve("loads").resolve(name + ".map"), lines.toString().getBytes(StandardCharsets.UTF_8));
            System.out.println("  saved " + recorded.size() + " responses as fixture " + name + " (loads/" + name + ".map)");
        }
        System.out.println(name + ": " + browser.url(tab) + " -> " + output + " (" + list.count + " items, content " + Math.round(list.contentWidth) + "x"
                + Math.round(list.contentHeight) + " px, " + (System.nanoTime() - started) / 1000000 + " ms)");
        for (String line : console.split("\n")) {
            if (line.startsWith("Uncaught") || line.startsWith("missing web API") || line.startsWith("[stylesheet not loaded")) {
                System.out.println("  console: " + (line.length() > 160 ? line.substring(0, 160) : line));
            }
        }
    }

    static Font ahem;

    static Font face(int flags, float size) {
        if ((flags & DisplayList.TEXT_AHEM) != 0 && ahem != null) {
            return ahem.deriveFont(Font.PLAIN, size);
        }
        Font base = (flags & DisplayList.TEXT_MONOSPACE) != 0 ? monospace : regular;
        int style = ((flags & DisplayList.TEXT_BOLD) != 0 ? Font.BOLD : 0) | ((flags & DisplayList.TEXT_ITALIC) != 0 ? Font.ITALIC : 0);
        return base.deriveFont(style, size);
    }

    // The same table PageView.measureFontMetrics makes on the phone, from these fonts.
    static float[] measureFonts() {
        BufferedImage scratch = new BufferedImage(1, 1, BufferedImage.TYPE_INT_RGB);
        Graphics2D graphics = scratch.createGraphics();
        graphics.setRenderingHint(RenderingHints.KEY_FRACTIONALMETRICS, RenderingHints.VALUE_FRACTIONALMETRICS_ON);
        int table = 768;
        float[] advances = new float[4 * table + 4 + 1];
        int[] flags = {0, DisplayList.TEXT_BOLD, DisplayList.TEXT_MONOSPACE, DisplayList.TEXT_MONOSPACE | DisplayList.TEXT_BOLD};
        for (int face = 0; face < 4; face++) {
            Font font = face(flags[face], 100);
            java.awt.FontMetrics metrics = graphics.getFontMetrics(font);
            for (int codePoint = 0; codePoint < table; codePoint++) {
                advances[face * table + codePoint] = (float) font.getStringBounds(String.valueOf((char) codePoint), graphics.getFontRenderContext()).getWidth() / 100f;
            }
            advances[4 * table + face] = metrics.charWidth('n') / 100f;
        }
        advances[4 * table + 4] = 1.0f;
        graphics.dispose();
        return advances;
    }

    static void loadFonts(String directory) throws java.io.IOException {
        try {
            regular = Font.createFont(Font.TRUETYPE_FONT, new File(directory, "RobotoStatic-Regular.ttf"));
            monospace = Font.createFont(Font.TRUETYPE_FONT, new File(directory, "DroidSansMono.ttf"));
            File ahemFile = new File(directory, "Ahem.ttf");
            if (ahemFile.exists()) {
                ahem = Font.createFont(Font.TRUETYPE_FONT, ahemFile);
            }
        } catch (java.awt.FontFormatException error) {
            throw new java.io.IOException(error);
        }
    }

    // Draws a display list the way PageView does, at 2x, into a PNG (SiteProbe uses it too).
    // SiteProbe passes the font directory as -Dprobe.fonts.
    static void draw(DisplayList list, File output) throws java.io.IOException {
        draw(list, output, 412);
    }

    // layoutWidth > 412: the page asked for a wider viewport (<meta name=viewport>); the app
    // zooms out by 412 / layoutWidth, and so does the picture.
    static void draw(DisplayList list, File output, float layoutWidth) throws java.io.IOException {
        float zoom = layoutWidth > 412 ? 412 / layoutWidth : 1;
        if (regular == null) {
            loadFonts(System.getProperty("probe.fonts"));
        }
        int scale = 2;
        int height = (int) Math.min(Math.max(list.contentHeight, 780 / zoom), 4000);
        // A page wider than the viewport pans sideways on the phone; draw all of it (up to
        // 3x) with a red line at the viewport's edge so the overflow shows instead of being cropped away.
        float viewportWidth = 412 / zoom;
        int pageWidth = (int) Math.min(Math.max(list.contentWidth, viewportWidth), 3 * viewportWidth);
        BufferedImage image = render(list, Math.round(pageWidth * scale * zoom), Math.round(height * scale * zoom), scale * zoom, pageWidth, height);
        Graphics2D graphics = image.createGraphics();
        graphics.scale(scale * zoom, scale * zoom);
        if (pageWidth > viewportWidth + 0.5f) {
            graphics.setColor(Color.RED);
            graphics.fill(new java.awt.geom.Rectangle2D.Float(viewportWidth, 0, 1 / zoom, height));
        }
        graphics.dispose();
        javax.imageio.ImageIO.write(image, "png", output);
    }

    // The display list painted into a pixelWidth x pixelHeight image, CSS px scaled by
    // factor (WptRunner renders reftests at 1x into 800 x 600). pageWidth/height bound clips.
    // Image index -> its pixels, for render (null: placeholders). Set by WptRunner per page.
    static java.util.function.IntFunction<BufferedImage> images;

    // A box with its edges on whole device pixels (PageView.snap does the same on the phone).
    static java.awt.geom.Rectangle2D.Float snapped(float x, float y, float width, float height, float factor) {
        float left = Math.round(x * factor) / factor;
        float top = Math.round(y * factor) / factor;
        return new java.awt.geom.Rectangle2D.Float(left, top, Math.round((x + width) * factor) / factor - left, Math.round((y + height) * factor) / factor - top);
    }

    static BufferedImage render(DisplayList list, int pixelWidth, int pixelHeight, float factor, int pageWidth, int height) {
        BufferedImage image = new BufferedImage(pixelWidth, pixelHeight, BufferedImage.TYPE_INT_RGB);
        Graphics2D graphics = image.createGraphics();
        graphics.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
        graphics.setRenderingHint(RenderingHints.KEY_TEXT_ANTIALIASING, RenderingHints.VALUE_TEXT_ANTIALIAS_ON);
        graphics.setRenderingHint(RenderingHints.KEY_FRACTIONALMETRICS, RenderingHints.VALUE_FRACTIONALMETRICS_ON);
        graphics.setColor(Color.WHITE);
        graphics.fillRect(0, 0, image.getWidth(), image.getHeight());
        graphics.scale(factor, factor);
        ArrayDeque<Shape> clips = new ArrayDeque<>();
        // #110: an OPACITY group draws into a transparent layer of the image's size with the same
        // transform and clip; OPACITY_END composites it at the group's alpha onto what was under.
        ArrayDeque<Graphics2D> outer = new ArrayDeque<>();
        ArrayDeque<BufferedImage> layers = new ArrayDeque<>();
        ArrayDeque<Integer> alphas = new ArrayDeque<>();
        for (int index = 0; index < list.count; index++) {
            int kind = list.kinds[index];
            if (kind == DisplayList.OPACITY) {
                BufferedImage layer = new BufferedImage(pixelWidth, pixelHeight, BufferedImage.TYPE_INT_ARGB);
                Graphics2D inner = layer.createGraphics();
                inner.setRenderingHints(graphics.getRenderingHints());
                inner.setTransform(graphics.getTransform());
                inner.setClip(graphics.getClip());
                outer.push(graphics);
                layers.push(layer);
                alphas.push(list.flags[index]);
                graphics = inner;
            } else if (kind == DisplayList.OPACITY_END && !outer.isEmpty()) {
                graphics.dispose();
                graphics = outer.pop();
                BufferedImage layer = layers.pop();
                java.awt.Composite composite = graphics.getComposite();
                AffineTransform transform = graphics.getTransform();
                graphics.setComposite(java.awt.AlphaComposite.getInstance(java.awt.AlphaComposite.SRC_OVER, alphas.pop() / 255f));
                graphics.setTransform(new AffineTransform());
                graphics.drawImage(layer, 0, 0, null);
                graphics.setTransform(transform);
                graphics.setComposite(composite);
            } else if (kind == DisplayList.CLIP_PUSH) {
                clips.push(graphics.getClip() == null ? new java.awt.Rectangle(0, 0, pageWidth, height) : graphics.getClip());
                graphics.clip(snapped(list.x[index], list.y[index], list.width[index], list.height[index], factor));
            } else if (kind == DisplayList.CLIP_POP) {
                graphics.setClip(clips.isEmpty() ? null : clips.pop());
            } else if (kind == DisplayList.TEXT) {
                graphics.setColor(new Color(list.colors[index], true));
                graphics.setFont(face(list.flags[index], list.fontSize[index]));
                // Baselines on whole device pixels, like PageView.snap.
                graphics.drawString(list.texts[index], list.x[index], Math.round(list.y[index] * factor) / factor);
                if ((list.flags[index] & (DisplayList.TEXT_UNDERLINE | DisplayList.TEXT_STRIKE)) != 0) {
                    float width = (float) graphics.getFont().getStringBounds(list.texts[index], graphics.getFontRenderContext()).getWidth();
                    float y = list.y[index] + ((list.flags[index] & DisplayList.TEXT_UNDERLINE) != 0 ? 2 : -list.fontSize[index] * 0.3f);
                    graphics.fill(new java.awt.geom.Rectangle2D.Float(list.x[index], y, width, 1));
                }
            } else if (kind == DisplayList.RECT) {
                graphics.setColor(new Color(list.colors[index], true));
                int shape = list.flags[index];
                float radius = (shape & DisplayList.RECT_ROUND) != 0 ? Math.max((shape >>> 8) / 4f, 2) : 0;
                // Skia (the device) scales radii down to fit the box; Java2D would clamp each
                // arc to the box instead and turn a 9999px pill into an ellipse.
                radius = Math.min(radius, Math.min(list.width[index], list.height[index]) / 2);
                Shape rectangle = (shape & DisplayList.RECT_OVAL) != 0
                        ? new java.awt.geom.Ellipse2D.Float(list.x[index], list.y[index], list.width[index], list.height[index])
                        : radius == 0 ? snapped(list.x[index], list.y[index], list.width[index], list.height[index], factor)
                        : new java.awt.geom.RoundRectangle2D.Float(list.x[index], list.y[index], list.width[index], list.height[index], radius * 2, radius * 2);
                if ((shape & DisplayList.RECT_OUTLINE) != 0) {
                    graphics.setStroke(new BasicStroke(1));
                    graphics.draw(rectangle);
                } else {
                    graphics.fill(rectangle);
                }
            } else if (kind == DisplayList.PATTERN) {
                BufferedImage pixels = images != null ? images.apply(list.flags[index]) : null;
                if (pixels != null) {
                    int ordinal = (int) list.fontSize[index];
                    int repeat = list.repeats[ordinal];
                    // The tile grid starts on a whole device pixel, like box edges.
                    float tileX = Math.round(list.tiles[ordinal * 4] * factor) / factor;
                    float tileY = Math.round(list.tiles[ordinal * 4 + 1] * factor) / factor;
                    float tileWidth = list.tiles[ordinal * 4 + 2];
                    float tileHeight = list.tiles[ordinal * 4 + 3];
                    Shape saved = graphics.getClip();
                    graphics.clip(snapped(list.x[index], list.y[index], list.width[index], list.height[index], factor));
                    // A direction that does not repeat is clipped to the one tile's band.
                    if ((repeat & DisplayList.REPEAT_X) == 0) {
                        graphics.clip(snapped(tileX, list.y[index] - 1e6f, tileWidth, 2e6f, factor));
                    }
                    if ((repeat & DisplayList.REPEAT_Y) == 0) {
                        graphics.clip(snapped(list.x[index] - 1e6f, tileY, 2e6f, tileHeight, factor));
                    }
                    graphics.setPaint(new java.awt.TexturePaint(pixels, new java.awt.geom.Rectangle2D.Float(tileX, tileY, tileWidth, tileHeight)));
                    graphics.fill(snapped(list.x[index], list.y[index], list.width[index], list.height[index], factor));
                    graphics.setClip(saved);
                }
            } else if (kind == DisplayList.PATH) {
                // The same replay as PageView, into Java2D.
                int ordinal = (int) list.fontSize[index];
                float originX = list.x[index];
                float originY = list.y[index];
                int pathFlags = list.flags[index];
                java.awt.geom.Path2D.Float shape = new java.awt.geom.Path2D.Float(
                        (pathFlags & DisplayList.PATH_EVENODD) != 0 ? java.awt.geom.Path2D.WIND_EVEN_ODD : java.awt.geom.Path2D.WIND_NON_ZERO);
                float[] data = list.pathData;
                int at = list.pathStart[ordinal];
                int end = at + list.pathLength[ordinal];
                while (at < end) {
                    int command = (int) data[at++];
                    if (command == DisplayList.PATH_MOVE) {
                        shape.moveTo(originX + data[at], originY + data[at + 1]);
                        at += 2;
                    } else if (command == DisplayList.PATH_LINE) {
                        shape.lineTo(originX + data[at], originY + data[at + 1]);
                        at += 2;
                    } else if (command == DisplayList.PATH_CUBIC) {
                        shape.curveTo(originX + data[at], originY + data[at + 1], originX + data[at + 2], originY + data[at + 3], originX + data[at + 4],
                                originY + data[at + 5]);
                        at += 6;
                    } else {
                        shape.closePath();
                    }
                }
                Object antialias = graphics.getRenderingHint(RenderingHints.KEY_ANTIALIASING);
                graphics.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
                int fill = list.colors[index];
                if ((fill >>> 24) != 0) {
                    graphics.setColor(new Color(fill, true));
                    graphics.fill(shape);
                }
                int stroke = list.pathStroke[ordinal];
                if ((stroke >>> 24) != 0) {
                    int cap = (pathFlags >> 1) & 3;
                    int join = (pathFlags >> 3) & 3;
                    java.awt.Stroke saved = graphics.getStroke();
                    graphics.setStroke(new java.awt.BasicStroke(list.width[index],
                            cap == 1 ? java.awt.BasicStroke.CAP_ROUND : cap == 2 ? java.awt.BasicStroke.CAP_SQUARE : java.awt.BasicStroke.CAP_BUTT,
                            join == 1 ? java.awt.BasicStroke.JOIN_ROUND : join == 2 ? java.awt.BasicStroke.JOIN_BEVEL : java.awt.BasicStroke.JOIN_MITER));
                    graphics.setColor(new Color(stroke, true));
                    graphics.draw(shape);
                    graphics.setStroke(saved);
                }
                graphics.setRenderingHint(RenderingHints.KEY_ANTIALIASING, antialias);
            } else if (kind == DisplayList.IMAGE) {
                // Pixels when the caller has them (WptRunner keeps what it installed); else
                // the placeholder PageView draws before an image arrives.
                BufferedImage pixels = images != null ? images.apply(list.flags[index]) : null;
                if (pixels != null) {
                    graphics.setRenderingHint(RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BILINEAR);
                    graphics.drawImage(pixels, Math.round(list.x[index]), Math.round(list.y[index]), Math.round(list.width[index]),
                            Math.round(list.height[index]), null);
                } else {
                    graphics.setColor(new Color(0xFFF1F3F4, true));
                    graphics.fill(new java.awt.geom.Rectangle2D.Float(list.x[index], list.y[index], list.width[index], list.height[index]));
                }
            }
            // LAYER: the screenshot is taken at scroll 0, where fixed and scrolling coincide.
        }
        // A list cut short leaves groups open: they still land on the image.
        while (!outer.isEmpty()) {
            graphics.dispose();
            graphics = outer.pop();
            graphics.setComposite(java.awt.AlphaComposite.getInstance(java.awt.AlphaComposite.SRC_OVER, alphas.pop() / 255f));
            graphics.setTransform(new AffineTransform());
            graphics.drawImage(layers.pop(), 0, 0, null);
        }
        graphics.dispose();
        return image;
    }
}
