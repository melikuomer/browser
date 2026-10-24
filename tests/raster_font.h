// The host's test font for src/c/raster.c: stb_truetype rasterizing the fonts the Java2D
// reference painter uses (tests/Screenshot.java: Android's Roboto and Droid Sans Mono, plus
// Ahem), behind raster.h's glyph callback, with layout's FontMetrics measured from the same
// files so line breaks and drawn advances agree. Test-only: the platforms bring their own
// glyphs (GDI/DirectWrite on Windows, Skia on Android).
//
// Lifetimes: one TestFont per process; masks live in its arena until test_font_free. The
// cache is keyed by face, size (quarter px), code point and subpixel quarter, like a
// platform's glyph cache would be; a full table rasterizes into scratch instead of growing.
//
// Faces Java2D synthesizes and stb does not: bold is emboldened here by widening the mask
// by size/24 px (FreeType's synthetic bold strength); italic is drawn upright. Text is
// compared apart from everything else for exactly these reasons.
#ifndef BROWSER_TESTS_RASTER_FONT_H
#define BROWSER_TESTS_RASTER_FONT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "layout.h"
#include "raster.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "../vendor/stb/stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

enum { TEST_FACE_REGULAR = 0, TEST_FACE_MONOSPACE = 1, TEST_FACE_AHEM = 2, TEST_FACE_COUNT = 3 };

typedef struct TestGlyph {
    uint64_t key;  // 0: empty slot
    uint8_t *coverage;
    int32_t width;
    int32_t height;
    int32_t left;
    int32_t top;
    float advance;
} TestGlyph;

#define TEST_GLYPH_SLOTS (1u << 16)

typedef struct TestFont {
    stbtt_fontinfo faces[TEST_FACE_COUNT];
    unsigned char *files[TEST_FACE_COUNT];
    int loaded[TEST_FACE_COUNT];
    Arena *arena;
    TestGlyph *slots;
    uint32_t used;
    uint8_t *scratch;        // a mask that did not fit in the cache
    size_t scratch_capacity;
    uint64_t rasterized;
    uint64_t hits;
} TestFont;

static unsigned char *test_font_read(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    unsigned char *bytes = malloc((size_t)size);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    return bytes;
}

// Loads RobotoStatic-Regular.ttf, DroidSansMono.ttf and Ahem.ttf (optional) from directory.
// Returns 0 when the first two are missing.
static int test_font_load(TestFont *font, const char *directory)
{
    memset(font, 0, sizeof *font);
    const char *names[TEST_FACE_COUNT] = { "RobotoStatic-Regular.ttf", "DroidSansMono.ttf", "Ahem.ttf" };
    for (int face = 0; face < TEST_FACE_COUNT; face++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", directory, names[face]);
        font->files[face] = test_font_read(path);
        if (font->files[face] && stbtt_InitFont(&font->faces[face], font->files[face], stbtt_GetFontOffsetForIndex(font->files[face], 0)))
            font->loaded[face] = 1;
    }
    font->arena = arena_create(4 << 20);
    font->slots = calloc(TEST_GLYPH_SLOTS, sizeof *font->slots);
    return font->loaded[TEST_FACE_REGULAR] && font->loaded[TEST_FACE_MONOSPACE] && font->arena && font->slots;
}

static void test_font_free(TestFont *font)
{
    for (int face = 0; face < TEST_FACE_COUNT; face++)
        free(font->files[face]);
    free(font->slots);
    free(font->scratch);
    if (font->arena)
        arena_destroy(font->arena);
    memset(font, 0, sizeof *font);
}

static int test_font_face(const TestFont *font, uint32_t flags)
{
    if ((flags & TEXT_AHEM) && font->loaded[TEST_FACE_AHEM])
        return TEST_FACE_AHEM;
    return (flags & TEXT_MONOSPACE) ? TEST_FACE_MONOSPACE : TEST_FACE_REGULAR;
}

// Advances in em for layout, as Screenshot.measureFonts makes them (bold measured upright:
// the synthetic bold here keeps the advance).
static void test_font_metrics(const TestFont *font, FontMetrics *metrics)
{
    memset(metrics, 0, sizeof *metrics);  // measured: none (#94), estimates past the table
    int faces[FONT_FACE_COUNT] = { TEST_FACE_REGULAR, TEST_FACE_REGULAR, TEST_FACE_MONOSPACE, TEST_FACE_MONOSPACE };
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        const stbtt_fontinfo *info = &font->faces[faces[face]];
        float em = stbtt_ScaleForMappingEmToPixels(info, 1.0f);
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++) {
            int advance;
            int bearing;
            stbtt_GetCodepointHMetrics(info, code_point, &advance, &bearing);
            metrics->advance[face][code_point] = (float)advance * em;
        }
        int advance;
        int bearing;
        stbtt_GetCodepointHMetrics(info, 'n', &advance, &bearing);
        metrics->fallback_advance[face] = (float)advance * em;
    }
    metrics->wide_advance = 1.0f;
}

static uint64_t test_font_key(uint32_t code_point, int face, int bold, float size, float subpixel)
{
    uint64_t size_quarters = (uint64_t)(size * 4.0f + 0.5f) & 0xFFFFF;
    uint64_t subpixel_quarter = (uint64_t)(subpixel * 4.0f + 0.5f) & 3;
    return 1 | (uint64_t)(code_point & 0x1FFFFF) << 1 | (uint64_t)face << 22 | (uint64_t)bold << 24 | subpixel_quarter << 25 |
           size_quarters << 27;
}

// raster.h's RasterGlyphFunction; context is the TestFont.
static int test_font_glyph(void *context, uint32_t code_point, uint32_t flags, float size, float subpixel, RasterGlyph *glyph)
{
    TestFont *font = context;
    int face = test_font_face(font, flags);
    int bold = (flags & TEXT_BOLD) != 0 && face != TEST_FACE_AHEM;
    uint64_t key = test_font_key(code_point, face, bold, size, subpixel);
    uint32_t slot = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 48) & (TEST_GLYPH_SLOTS - 1);
    while (font->slots[slot].key != 0 && font->slots[slot].key != key)
        slot = (slot + 1) & (TEST_GLYPH_SLOTS - 1);
    TestGlyph *entry = &font->slots[slot];
    TestGlyph made;
    if (entry->key == key) {
        font->hits++;
        made = *entry;
    } else {
        font->rasterized++;
        const stbtt_fontinfo *info = &font->faces[face];
        float scale = stbtt_ScaleForMappingEmToPixels(info, size);
        int advance;
        int bearing;
        stbtt_GetCodepointHMetrics(info, (int)code_point, &advance, &bearing);
        int x0;
        int y0;
        int x1;
        int y1;
        stbtt_GetCodepointBitmapBoxSubpixel(info, (int)code_point, scale, scale, subpixel, 0, &x0, &y0, &x1, &y1);
        int embolden = bold ? (int)(size / 24.0f + 0.5f) : 0;
        memset(&made, 0, sizeof made);
        made.key = key;
        made.width = x1 > x0 ? x1 - x0 + embolden : 0;
        made.height = y1 > y0 ? y1 - y0 : 0;
        made.left = x0;
        made.top = y0;
        made.advance = (float)advance * scale;
        size_t bytes = (size_t)made.width * (size_t)made.height;
        int cache = font->used < TEST_GLYPH_SLOTS / 2;
        if (bytes > 0) {
            uint8_t *mask;
            if (cache) {
                mask = arena_push(font->arena, bytes);
            } else {
                if (bytes > font->scratch_capacity) {
                    free(font->scratch);
                    font->scratch = malloc(bytes);
                    font->scratch_capacity = font->scratch ? bytes : 0;
                }
                mask = font->scratch;
            }
            if (!mask)
                return 0;
            memset(mask, 0, bytes);
            stbtt_MakeCodepointBitmapSubpixel(info, mask, x1 - x0, made.height, made.width, scale, scale, subpixel, 0, (int)code_point);
            // Synthetic bold: every pixel takes the darkest of itself and the `embolden`
            // pixels to its left, right to left so each reads unwidened values.
            for (int row = 0; row < made.height && embolden > 0; row++) {
                uint8_t *line = mask + (size_t)row * (size_t)made.width;
                for (int column = made.width - 1; column >= 0; column--) {
                    uint8_t darkest = line[column];
                    for (int back = 1; back <= embolden && column - back >= 0; back++)
                        darkest = line[column - back] > darkest ? line[column - back] : darkest;
                    line[column] = darkest;
                }
            }
            made.coverage = mask;
        }
        if (cache) {
            *entry = made;
            font->used++;
        }
    }
    glyph->coverage = made.coverage;
    glyph->width = made.width;
    glyph->height = made.height;
    glyph->stride = made.width;
    glyph->left = made.left;
    glyph->top = made.top;
    glyph->advance = made.advance;
    return made.coverage != NULL;
}

#endif
