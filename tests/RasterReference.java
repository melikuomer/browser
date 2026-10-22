package dev.meliksah.browser;

import java.awt.Font;
import java.awt.font.FontRenderContext;
import java.awt.font.LineMetrics;
import java.awt.geom.Rectangle2D;
import java.awt.image.BufferedImage;
import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

// The Java2D side of the raster.c pixel diff (#70, tests/raster-diff.sh). For each name it
// reads <dir>/<name>.bdl (a display list) and <dir>/<name>.bgra (raster.c's picture of it,
// written by tests/raster_fixtures.c), paints the same list with Screenshot.render (the
// reference painter) at the same size and scale, and compares the two.
//
// Text is compared apart from everything else: the glyphs come from different rasterizers
// (FreeType inside the JDK, stb_truetype in the C test font; synthetic bold and italic differ
// too), so text pixels are expected to differ and their numbers say whether text is in the
// right place at the right weight, not whether it is identical. 1 px outlines (RECT_OUTLINE:
// form controls, alt-text boxes) are reported apart too: Java2D's default stroke control
// moves a stroke half a device pixel (a 2 px line on whole pixels comes out 127/0/128 instead
// of 0/0; with STROKE_PURE it is 0/0, as raster.c and the phone's Skia draw it), and
// Screenshot.render cannot be told otherwise. Every other pixel is held to `tolerance`
// (largest channel difference out of 255) for at least `fraction` of them.
//   java -Djava.awt.headless=true -Dsun.awt.fontconfig=<fonts>/fontconfig.properties -cp <classes> \
//        dev.meliksah.browser.RasterReference <fonts dir> <dir> <tolerance> <fraction> name...
public final class RasterReference {
    public static void main(String[] arguments) throws Exception {
        Screenshot.loadFonts(arguments[0]);
        Path directory = Paths.get(arguments[1]);
        int tolerance = Integer.parseInt(arguments[2]);
        double fraction = Double.parseDouble(arguments[3]);
        int failed = 0;
        for (int index = 4; index < arguments.length; index++) {
            if (!compare(directory, arguments[index], tolerance, fraction)) {
                failed++;
            }
        }
        System.out.println("raster diff: " + (arguments.length - 4 - failed) + " within tolerance, " + failed + " not");
        System.exit(failed == 0 ? 0 : 1);
    }

    static boolean compare(Path directory, String name, int tolerance, double fraction) throws Exception {
        DisplayList list = DisplayList.parse(Files.readAllBytes(directory.resolve(name + ".bdl")));
        ByteBuffer raw = ByteBuffer.wrap(Files.readAllBytes(directory.resolve(name + ".bgra"))).order(ByteOrder.LITTLE_ENDIAN);
        if (raw.getInt() != 0x41524742) {
            throw new IllegalArgumentException(name + ".bgra: bad magic");
        }
        int width = raw.getInt();
        int height = raw.getInt();
        float scale = raw.getFloat();
        int[] raster = new int[width * height];
        raw.asIntBuffer().get(raster);
        int pageWidth = Math.round(width / scale);
        int pageHeight = Math.round(height / scale);
        long started = System.nanoTime();
        BufferedImage reference = Screenshot.render(list, width, height, scale, pageWidth, pageHeight);
        double javaMilliseconds = (System.nanoTime() - started) / 1e6;
        int[] java = reference.getRGB(0, 0, width, height, null, 0, width);
        boolean[] text = textMask(list, width, height, scale);
        boolean[] outline = outlineMask(list, width, height, scale);

        long otherPixels = 0;
        long exact = 0;
        long withinTwo = 0;
        long withinEight = 0;
        long withinTolerance = 0;
        long withinThirtyTwo = 0;
        int largest = 0;
        int left = Integer.MAX_VALUE;
        int top = Integer.MAX_VALUE;
        int right = -1;
        int bottom = -1;
        long outlinePixels = 0;
        long outlineOver = 0;
        long textPixels = 0;
        double textDifference = 0;
        double rasterInk = 0;
        double javaInk = 0;
        int[] diff = new int[width * height];
        for (int index = 0; index < width * height; index++) {
            int a = raster[index];
            int b = java[index];
            int difference = Math.max(Math.abs(((a >> 16) & 0xFF) - ((b >> 16) & 0xFF)),
                    Math.max(Math.abs(((a >> 8) & 0xFF) - ((b >> 8) & 0xFF)), Math.abs((a & 0xFF) - (b & 0xFF))));
            int grey = 255 - (255 - luminance(b)) / 4;
            if (outline[index] && !text[index]) {
                outlinePixels++;
                if (difference > tolerance) {
                    outlineOver++;
                }
                // Outline band: light green, darker where the two differ.
                int shade = Math.min(255, difference * 2);
                diff[index] = 0xFF000000 | (grey - shade / 2 < 0 ? 0 : grey - shade / 2) << 16 | 255 << 8 | (grey - shade / 2 < 0 ? 0 : grey - shade / 2);
                continue;
            }
            if (text[index]) {
                textPixels++;
                textDifference += (Math.abs(((a >> 16) & 0xFF) - ((b >> 16) & 0xFF)) + Math.abs(((a >> 8) & 0xFF) - ((b >> 8) & 0xFF))
                        + Math.abs((a & 0xFF) - (b & 0xFF))) / 3.0;
                rasterInk += 255 - luminance(a);
                javaInk += 255 - luminance(b);
                // Text area: light blue, darker where the two differ.
                int shade = Math.min(255, difference * 2);
                diff[index] = 0xFF000000 | (grey - shade / 2 < 0 ? 0 : grey - shade / 2) << 16 | (grey - shade / 3 < 0 ? 0 : grey - shade / 3) << 8 | 255;
                continue;
            }
            otherPixels++;
            if (difference == 0) {
                exact++;
            }
            if (difference <= 2) {
                withinTwo++;
            }
            if (difference <= 8) {
                withinEight++;
            }
            if (difference <= tolerance) {
                withinTolerance++;
            } else {
                int x = index % width;
                int y = index / width;
                left = Math.min(left, x);
                top = Math.min(top, y);
                right = Math.max(right, x);
                bottom = Math.max(bottom, y);
            }
            if (difference <= 32) {
                withinThirtyTwo++;
            }
            largest = Math.max(largest, difference);
            // Everything else: the reference faded, differences over the tolerance in red.
            diff[index] = difference > tolerance ? 0xFFFF0000 | (255 - Math.min(255, difference * 4)) << 8 : 0xFF000000 | grey << 16 | grey << 8 | grey;
        }
        double share = otherPixels == 0 ? 1 : (double) withinTolerance / otherPixels;
        boolean pass = share >= fraction;
        System.out.printf("%-26s %dx%d @%.3gx | other %d px: exact %.3f %%, <=2 %.3f %%, <=8 %.3f %%, <=%d %.4f %%, <=32 %.4f %%, max %d%s"
                + " | text %d px: mean |diff| %.2f, ink raster/java %.3f | strokes %d px, %d over | java2d %.0f ms | %s%n",
                name, width, height, scale, otherPixels, 100.0 * exact / otherPixels, 100.0 * withinTwo / otherPixels,
                100.0 * withinEight / otherPixels, tolerance, 100.0 * share, 100.0 * withinThirtyTwo / otherPixels, largest,
                right >= 0 ? " (over tolerance in " + left + "," + top + "-" + right + "," + bottom + ")" : "",
                textPixels, textPixels == 0 ? 0 : textDifference / textPixels, javaInk == 0 ? 1 : rasterInk / javaInk, outlinePixels, outlineOver,
                javaMilliseconds,
                pass ? "PASS" : "FAIL");
        javax.imageio.ImageIO.write(reference, "png", directory.resolve(name + ".java.png").toFile());
        BufferedImage ours = new BufferedImage(width, height, BufferedImage.TYPE_INT_RGB);
        ours.setRGB(0, 0, width, height, raster, 0, width);
        javax.imageio.ImageIO.write(ours, "png", directory.resolve(name + ".raster.png").toFile());
        BufferedImage marked = new BufferedImage(width, height, BufferedImage.TYPE_INT_RGB);
        marked.setRGB(0, 0, width, height, diff, 0, width);
        javax.imageio.ImageIO.write(marked, "png", directory.resolve(name + ".diff.png").toFile());
        return pass;
    }

    static int luminance(int rgb) {
        return (((rgb >> 16) & 0xFF) * 77 + ((rgb >> 8) & 0xFF) * 150 + (rgb & 0xFF) * 29) >> 8;
    }

    // The band around every RECT_OUTLINE item's edges, in device px: the stroke (1 CSS px)
    // plus the half pixel Java2D's normalization moves it, plus a pixel of anti-aliasing; and
    // the box of every stroked PATH.
    static boolean[] outlineMask(DisplayList list, int width, int height, float scale) {
        boolean[] mask = new boolean[width * height];
        int band = (int) Math.ceil(scale) + 2;
        for (int index = 0; index < list.count; index++) {
            if (list.kinds[index] == DisplayList.PATH && (list.pathStroke[(int) list.fontSize[index]] >>> 24) != 0) {
                // A stroked SVG shape: Java2D normalizes those too. Its whole box, grown by the stroke.
                int ordinal = (int) list.fontSize[index];
                float grow = list.width[index] + 2 / scale;
                float minimumX = Float.MAX_VALUE;
                float maximumX = -Float.MAX_VALUE;
                for (int at = list.pathStart[ordinal]; at < list.pathStart[ordinal] + list.pathLength[ordinal];) {
                    int command = (int) list.pathData[at++];
                    int points = command == DisplayList.PATH_CUBIC ? 3 : command == DisplayList.PATH_CLOSE ? 0 : 1;
                    for (int point = 0; point < points; point++) {
                        minimumX = Math.min(minimumX, list.pathData[at + point * 2]);
                        maximumX = Math.max(maximumX, list.pathData[at + point * 2]);
                    }
                    at += points * 2;
                }
                if (minimumX > maximumX) {
                    continue;
                }
                int left = (int) Math.floor((list.x[index] + minimumX - grow) * scale);
                int right = (int) Math.ceil((list.x[index] + maximumX + grow) * scale);
                int top = (int) Math.floor((list.y[index] + list.pathExtent[ordinal * 2] - grow) * scale);
                int bottom = (int) Math.ceil((list.y[index] + list.pathExtent[ordinal * 2 + 1] + grow) * scale);
                for (int y = Math.max(0, top); y < Math.min(height, bottom); y++) {
                    for (int x = Math.max(0, left); x < Math.min(width, right); x++) {
                        mask[y * width + x] = true;
                    }
                }
                continue;
            }
            if (list.kinds[index] != DisplayList.RECT || (list.flags[index] & DisplayList.RECT_OUTLINE) == 0) {
                continue;
            }
            int left = Math.round(list.x[index] * scale);
            int top = Math.round(list.y[index] * scale);
            int right = Math.round((list.x[index] + list.width[index]) * scale);
            int bottom = Math.round((list.y[index] + list.height[index]) * scale);
            for (int y = Math.max(0, top - band); y < Math.min(height, bottom + band); y++) {
                for (int x = Math.max(0, left - band); x < Math.min(width, right + band); x++) {
                    boolean nearEdge = x < left + band || x >= right - band || y < top + band || y >= bottom - band;
                    if (nearEdge) {
                        mask[y * width + x] = true;
                    }
                }
            }
        }
        return mask;
    }

    // Every TEXT item's box in device px, with room for synthetic bold/italic overhang and
    // the decorations (underline 2-3 px under the baseline).
    static boolean[] textMask(DisplayList list, int width, int height, float scale) {
        boolean[] mask = new boolean[width * height];
        FontRenderContext context = new FontRenderContext(null, true, true);
        for (int index = 0; index < list.count; index++) {
            if (list.kinds[index] != DisplayList.TEXT) {
                continue;
            }
            Font font = Screenshot.face(list.flags[index], list.fontSize[index]);
            Rectangle2D bounds = font.getStringBounds(list.texts[index], context);
            LineMetrics metrics = font.getLineMetrics(list.texts[index], context);
            float size = list.fontSize[index];
            // Code points the font lacks get each engine's own missing-glyph box, of different
            // widths: allow a whole em for each.
            String text = list.texts[index];
            int missing = 0;
            for (int at = 0; at < text.length(); at = text.offsetByCodePoints(at, 1)) {
                if (!font.canDisplay(text.codePointAt(at))) {
                    missing++;
                }
            }
            int boxLeft = (int) Math.floor((list.x[index] - size * 0.1f) * scale) - 2;
            int boxRight = (int) Math.ceil((list.x[index] + (float) bounds.getWidth() + size * (0.15f + missing)) * scale) + 2;
            int boxTop = (int) Math.floor((list.y[index] - metrics.getAscent()) * scale) - 2;
            int boxBottom = (int) Math.ceil((list.y[index] + Math.max(metrics.getDescent(), 3)) * scale) + 2;
            for (int y = Math.max(0, boxTop); y < Math.min(height, boxBottom); y++) {
                for (int x = Math.max(0, boxLeft); x < Math.min(width, boxRight); x++) {
                    mask[y * width + x] = true;
                }
            }
        }
        return mask;
    }
}
