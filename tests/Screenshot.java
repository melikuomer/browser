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

// Host screenshots (milestone 7): each page goes through the app's own path - Page.load
// with the app's headers, Dom.parsePage, scripts and <link> stylesheets fetched, the
// web-globals prelude, JsEngine layout at 412 CSS px - and the display list is drawn with
// Java2D the way PageView draws it, at 2x, into a PNG. Fonts are Android's own Roboto and
// Droid Sans Mono (out/fonts, copied from the redroid rootfs), and layout measures with
// the same fonts, so line breaks match what is drawn. The HTML and every fetched sheet are
// saved as fixtures for the style/layout measurement.
//   java -Dsun.awt.fontconfig=out/fonts/fontconfig.properties -Djava.library.path=out/host \
//        -cp <classes> dev.meliksah.browser.Screenshot <src/js> <fonts dir> <png dir> <fixture dir> name=url...
public final class Screenshot {
    static Font regular;
    static Font monospace;

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        loadFonts(arguments[1]);
        Files.createDirectories(Paths.get(arguments[2]));
        Files.createDirectories(Paths.get(arguments[3]));
        Dom.setFontMetrics(measureFonts());
        long process = JsEngine.processCreate();
        JsEngine.processSetPrelude(process, Files.readAllBytes(js.resolve("prelude.js")));
        for (String module : JsEngine.PRELUDE_MODULES) {
            JsEngine.processAddModule(process, module, Files.readAllBytes(js.resolve(module + ".js")));
        }
        JsEngine.setEnvironment(process, "{\"userAgent\":\"" + Page.userAgent + "\",\"languages\":[\"tr-TR\",\"tr\",\"en-US\"],"
                + "\"platform\":\"Linux aarch64\",\"vendor\":\"\",\"hardwareConcurrency\":8,\"deviceMemory\":8,\"maxTouchPoints\":5,"
                + "\"screenWidth\":412,\"screenHeight\":915,\"devicePixelRatio\":2.625}");
        JsEngine.setLayoutViewport(780, 2.625f);
        for (int index = 4; index < arguments.length; index++) {
            String name = arguments[index].substring(0, arguments[index].indexOf('='));
            String url = arguments[index].substring(arguments[index].indexOf('=') + 1);
            shoot(process, name, url, arguments[2], arguments[3]);
        }
        JsEngine.processDestroy(process);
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

    static void shoot(long process, String name, String url, String pngDirectory, String fixtureDirectory) throws Exception {
        long started = System.nanoTime();
        // "fixture:<name>@<url>" replays a saved page offline: its HTML, sheets and external
        // scripts from the fixture directory, so before/after screenshots see the same bytes.
        String fixture = url.startsWith("fixture:") ? url.substring(8, url.indexOf('@')) : null;
        Page page;
        if (fixture != null) {
            page = Page.fromHtml(url.substring(url.indexOf('@') + 1), new String(Files.readAllBytes(Paths.get(fixtureDirectory, fixture + ".html")), StandardCharsets.UTF_8));
        } else {
            page = Page.load(url);
            if (page.error != null) {
                System.out.println(name + ": load failed: " + page.error);
                return;
            }
            fixture = name;
            Files.write(Paths.get(fixtureDirectory, name + ".html"), page.html.getBytes(StandardCharsets.UTF_8));
        }
        Dom.parsePage(page);
        List<String> failures = new ArrayList<>();
        final String fixtureName = fixture;
        final boolean offline = url.startsWith("fixture:");
        int[] scriptOrdinal = {0};
        PageScripts.fetch(page.scripts, page.finalUrl, page.baseUrl(), scriptUrl -> {
            Path saved = Paths.get(fixtureDirectory, fixtureName + ".script." + scriptOrdinal[0]++ + ".js");
            if (offline) {
                if (!Files.exists(saved)) {
                    throw new java.io.IOException("not in the fixture");
                }
                return new String(Files.readAllBytes(saved), StandardCharsets.UTF_8);
            }
            String text = Page.fetchScript(scriptUrl);
            Files.write(saved, text.getBytes(StandardCharsets.UTF_8));
            return text;
        });
        if (offline) {
            for (int ordinal = 0; ordinal < page.stylesheetHrefs.size(); ordinal++) {
                Path saved = Paths.get(fixtureDirectory, fixture + "." + ordinal + ".css");
                page.stylesheets.add(Files.exists(saved) ? Files.readAllBytes(saved) : null);
            }
        } else {
            page.fetchStylesheets(failures);
        }
        long tab = JsEngine.tabCreate(process);
        JsEngine.tabNavigate(tab, page.documentHandle, page.finalUrl);
        JsEngine.tabSetViewport(tab, 412, 780, 0, 0);
        for (int ordinal = 0; ordinal < page.stylesheets.size(); ordinal++) {
            byte[] sheet = page.stylesheets.get(ordinal);
            if (sheet != null) {
                JsEngine.tabSetLinkSheet(tab, ordinal, sheet);
                if (!offline) {
                    Files.write(Paths.get(fixtureDirectory, name + "." + ordinal + ".css"), sheet);
                }
            }
        }
        PageScripts.run(tab, page.scripts);
        for (int step = 0; step < 30; step++) {
            JsEngine.tabRunFrame(tab, 412, step * 16.0);
            JsEngine.tabRunTimers(tab);
            JsEngine.takeRequests(tab);
        }
        DisplayList list = DisplayList.parse(JsEngine.tabLayout(tab, 412));
        String console = JsEngine.takeConsole(tab);
        // The whole console (stacks included) beside the PNG, for finding where a page dies.
        Files.write(Paths.get(pngDirectory, name + ".console.txt"), console.getBytes(StandardCharsets.UTF_8));
        JsEngine.tabDestroy(tab);
        File output = new File(pngDirectory, name + ".png");
        draw(list, output);
        System.out.println(name + ": " + page.finalUrl + " -> " + output + " (" + list.count + " items, content " + Math.round(list.contentWidth) + "x" + Math.round(list.contentHeight)
                + " px, " + page.stylesheets.size() + " sheets, " + failures.size() + " sheet failures, "
                + (System.nanoTime() - started) / 1000000 + " ms)");
        for (String failure : failures) {
            System.out.println("  sheet failed: " + failure);
        }
        for (String line : console.split("\n")) {
            if (line.startsWith("Uncaught") || line.startsWith("missing web API")) {
                System.out.println("  console: " + (line.length() > 160 ? line.substring(0, 160) : line));
            }
        }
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
        for (int index = 0; index < list.count; index++) {
            int kind = list.kinds[index];
            if (kind == DisplayList.CLIP_PUSH) {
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
        graphics.dispose();
        return image;
    }
}
