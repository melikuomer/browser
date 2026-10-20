package dev.meliksah.browser;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

// One frame's display list, unpacked from the bytes Dom.layout returns (format in
// src/c/layout.h) into parallel arrays the View can walk without allocating. Built on the
// JS thread, then handed to the UI thread and never mutated after that.
//
// Plain JDK, so the host tests parse exactly what the APK parses.
final class DisplayList {
    static final int TEXT = 1;
    static final int RECT = 2;
    static final int LINK = 3;
    // Milestone 6/7 ops (layout.h): IMAGE carries the image index in flags and its
    // generation in colors; CLIP_PUSH a rect; CLIP_POP nothing; LAYER its mode in flags.
    static final int IMAGE = 4;
    static final int CLIP_PUSH = 5;
    static final int CLIP_POP = 6;
    static final int LAYER = 7;
    static final int LAYER_FIXED = 1;
    // A CSS background-image (m11): x/y/width/height the area painted, flags the image
    // index, colors its generation, and tiles[4 * ordinal ...] one tile's x, y, width,
    // height, with the ordinal in fontSize and the repeat bits in texts' place: repeats.
    static final int PATTERN = 8;
    static final int REPEAT_X = 1;
    static final int REPEAT_Y = 2;

    static final int TEXT_BOLD = 1;
    static final int TEXT_ITALIC = 2;
    static final int TEXT_MONOSPACE = 4;
    static final int TEXT_UNDERLINE = 8;
    static final int TEXT_STRIKE = 16;
    static final int TEXT_AHEM = 32;  // the CSS test font (src/assets/Ahem.ttf); layout gave every glyph 1em
    static final int RECT_OUTLINE = 1;
    static final int RECT_ROUND = 2;
    static final int RECT_OVAL = 4;

    private static final int MAGIC = 0x314C4442;

    final int count;
    final float contentWidth;
    final float contentHeight;
    final int[] kinds;
    // TEXT: x, baseline, font size. RECT and LINK: x, y, width, height.
    final float[] x;
    final float[] y;
    final float[] width;
    final float[] height;
    final float[] fontSize;
    // TEXT: TEXT_* flags. RECT: RECT_* flags.
    final int[] flags;
    final int[] colors;
    // TEXT: the run's text. LINK: the raw href.
    final String[] texts;
    // PATTERN only (few per page, so not one more array per item): tile boxes and repeats.
    float[] tiles = new float[0];
    int[] repeats = new int[0];
    int patternCount;

    private DisplayList(int count, float contentWidth, float contentHeight) {
        this.count = count;
        this.contentWidth = contentWidth;
        this.contentHeight = contentHeight;
        kinds = new int[count];
        x = new float[count];
        y = new float[count];
        width = new float[count];
        height = new float[count];
        fontSize = new float[count];
        flags = new int[count];
        colors = new int[count];
        texts = new String[count];
    }

    static final DisplayList EMPTY = new DisplayList(0, 0, 0);

    // Throws IllegalArgumentException on anything malformed; the C side and this parser are
    // built from the same tree, so that means a bug, and a blank page beats a wrong one.
    static DisplayList parse(byte[] bytes) {
        if (bytes == null || bytes.length < 16) {
            throw new IllegalArgumentException("display list shorter than its header");
        }
        ByteBuffer buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (buffer.getInt() != MAGIC) {
            throw new IllegalArgumentException("display list magic mismatch");
        }
        int count = buffer.getInt();
        // Every item is at least 8 bytes, so a count beyond that is a lie.
        if (count < 0 || count > bytes.length / 8) {
            throw new IllegalArgumentException("display list count " + count);
        }
        DisplayList list = new DisplayList(count, buffer.getFloat(), buffer.getFloat());
        for (int index = 0; index < count; index++) {
            int kind = buffer.getInt();
            list.kinds[index] = kind;
            if (kind == TEXT) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.fontSize[index] = buffer.getFloat();
                list.flags[index] = buffer.getInt();
                list.colors[index] = buffer.getInt();
                list.texts[index] = readString(buffer, bytes);
            } else if (kind == RECT) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.width[index] = buffer.getFloat();
                list.height[index] = buffer.getFloat();
                list.colors[index] = buffer.getInt();
                list.flags[index] = buffer.getInt();
            } else if (kind == LINK) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.width[index] = buffer.getFloat();
                list.height[index] = buffer.getFloat();
                list.texts[index] = readString(buffer, bytes);
            } else if (kind == IMAGE) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.width[index] = buffer.getFloat();
                list.height[index] = buffer.getFloat();
                list.flags[index] = buffer.getInt();
                list.colors[index] = buffer.getInt();
            } else if (kind == CLIP_PUSH) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.width[index] = buffer.getFloat();
                list.height[index] = buffer.getFloat();
            } else if (kind == PATTERN) {
                list.x[index] = buffer.getFloat();
                list.y[index] = buffer.getFloat();
                list.width[index] = buffer.getFloat();
                list.height[index] = buffer.getFloat();
                int ordinal = list.patternCount++;
                if (ordinal >= list.repeats.length) {
                    list.tiles = java.util.Arrays.copyOf(list.tiles, Math.max(16, list.tiles.length * 2));
                    list.repeats = java.util.Arrays.copyOf(list.repeats, Math.max(4, list.repeats.length * 2));
                }
                for (int field = 0; field < 4; field++) {
                    list.tiles[ordinal * 4 + field] = buffer.getFloat();
                }
                list.flags[index] = buffer.getInt();
                list.colors[index] = buffer.getInt();
                list.repeats[ordinal] = buffer.getInt();
                list.fontSize[index] = ordinal;
            } else if (kind == CLIP_POP || kind == LAYER) {
                list.flags[index] = buffer.getInt();
            } else {
                throw new IllegalArgumentException("display list item kind " + kind);
            }
        }
        if (buffer.remaining() != 0) {
            throw new IllegalArgumentException("display list has " + buffer.remaining() + " trailing bytes");
        }
        return list;
    }

    private static String readString(ByteBuffer buffer, byte[] bytes) {
        int length = buffer.getInt();
        int padded = (length + 3) & ~3;
        if (length < 0 || padded > buffer.remaining()) {
            throw new IllegalArgumentException("display list string length " + length);
        }
        String text = new String(bytes, buffer.position(), length, StandardCharsets.UTF_8);
        buffer.position(buffer.position() + padded);
        return text;
    }

    // The href of the link box under (x, y) in CSS px, or null. A box that contains the
    // point wins; failing that, the nearest box within slop px (a fingertip is wider than
    // a 16 px line). Among equals, later boxes win, the way later content paints on top.
    String linkAt(float pointX, float pointY, float slop) {
        String nearest = null;
        float nearestDistance = Float.MAX_VALUE;
        for (int index = count - 1; index >= 0; index--) {
            if (kinds[index] != LINK) {
                continue;
            }
            float dx = Math.max(Math.max(x[index] - pointX, 0), pointX - (x[index] + width[index]));
            float dy = Math.max(Math.max(y[index] - pointY, 0), pointY - (y[index] + height[index]));
            float distance = Math.max(dx, dy);
            if (distance <= slop && distance < nearestDistance) {
                nearest = texts[index];
                nearestDistance = distance;
            }
        }
        return nearest;
    }
}
