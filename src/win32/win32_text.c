// Text for the Win32 skin (#68): the advance table layout measures with, and glyph coverage
// masks for raster.c, both from GDI so measuring and drawing use the same fonts. UI thread.
//
// Faces: Segoe UI for the proportional faces, Consolas for the monospace ones (the system's
// UI and code fonts since Vista). A code point the face lacks is drawn from the first font in
// FALLBACK_FAMILIES that has it (GDI's own linking applies to TextOut, not to the glyph
// outlines read here). Code points past the BMP (emoji, historic scripts) are not drawn:
// GetGlyphOutlineW takes one UTF-16 unit. Their advance still comes from layout's table, so
// text after them stays where layout put it.
//
// Advances come from the metrics table times the size, not from GDI's hinted, whole-pixel
// advance at that size: raster moves the pen by what the glyph function says, and layout
// broke lines with the table, so anything else would let drawn text drift off its lines.
#include "win32_skin.h"

#include <stdlib.h>
#include <string.h>

static const wchar_t *const FALLBACK_FAMILIES[] = {
    L"Segoe UI Symbol", L"Microsoft YaHei", L"Yu Gothic", L"Malgun Gothic", L"Nirmala UI", L"Leelawadee UI", L"Ebrima", L"Gadugi",
    L"Microsoft Himalaya", L"Mongolian Baiti", L"Segoe UI Historic", L"Arial Unicode MS",
};
#define FALLBACK_COUNT ((int)(sizeof FALLBACK_FAMILIES / sizeof FALLBACK_FAMILIES[0]))

// The em size the advance table is measured at: large, so GDI's whole-pixel advances are
// within 1/2048 em of the design widths.
#define MEASURE_EM 2048

static HFONT create_font(int pixel_size, int bold, int italic, int monospace, const wchar_t *family)
{
    LOGFONTW description;
    memset(&description, 0, sizeof description);
    description.lfHeight = -pixel_size;  // negative: the em, not the cell, is this tall
    description.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    description.lfItalic = (BYTE)italic;
    description.lfCharSet = DEFAULT_CHARSET;
    description.lfOutPrecision = OUT_TT_ONLY_PRECIS;
    description.lfQuality = ANTIALIASED_QUALITY;
    description.lfPitchAndFamily = monospace ? FIXED_PITCH | FF_MODERN : VARIABLE_PITCH | FF_SWISS;
    const wchar_t *name = family ? family : monospace ? L"Consolas" : L"Segoe UI";
    wcsncpy(description.lfFaceName, name, LF_FACESIZE - 1);
    return CreateFontIndirectW(&description);
}

void text_measure_metrics(App *app)
{
    GlyphCache *cache = &app->glyphs;
    if (!cache->dc)
        cache->dc = CreateCompatibleDC(NULL);
    FontMetrics *metrics = &app->metrics;
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        int bold = face == FONT_FACE_BOLD || face == FONT_FACE_MONOSPACE_BOLD;
        int monospace = face == FONT_FACE_MONOSPACE || face == FONT_FACE_MONOSPACE_BOLD;
        HFONT font = create_font(MEASURE_EM, bold, 0, monospace, NULL);
        HGDIOBJ previous = SelectObject(cache->dc, font);
        static ABCFLOAT widths[FONT_TABLE_SIZE];
        if (GetCharABCWidthsFloatW(cache->dc, 0, FONT_TABLE_SIZE - 1, widths)) {
            for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++) {
                float advance = widths[code_point].abcfA + widths[code_point].abcfB + widths[code_point].abcfC;
                metrics->advance[face][code_point] = advance / MEASURE_EM;
            }
        } else {
            for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
                metrics->advance[face][code_point] = 0.5f;
        }
        // Control characters draw nothing and take no room.
        for (int code_point = 0; code_point < 32; code_point++)
            metrics->advance[face][code_point] = 0;
        // Past the table: most other alphabets average about an 'n' (PageView does the same).
        metrics->fallback_advance[face] = metrics->advance[face]['n'];
        SelectObject(cache->dc, previous);
        DeleteObject(font);
    }
    // CJK advances: a full em in every CJK font; measured anyway in case the system font differs.
    HFONT wide_font = create_font(MEASURE_EM, 0, 0, 0, L"Microsoft YaHei");
    HGDIOBJ previous = SelectObject(cache->dc, wide_font);
    ABCFLOAT wide;
    metrics->wide_advance = GetCharABCWidthsFloatW(cache->dc, 0x6C49, 0x6C49, &wide) ? (wide.abcfA + wide.abcfB + wide.abcfC) / MEASURE_EM : 1.0f;
    if (metrics->wide_advance < 0.5f || metrics->wide_advance > 1.5f)
        metrics->wide_advance = 1.0f;
    SelectObject(cache->dc, previous);
    DeleteObject(wide_font);
}

static int face_of(uint32_t text_flags)
{
    int bold = (text_flags & TEXT_BOLD) != 0;
    if (text_flags & TEXT_MONOSPACE)
        return bold ? FONT_FACE_MONOSPACE_BOLD : FONT_FACE_MONOSPACE;
    return bold ? FONT_FACE_BOLD : FONT_FACE_REGULAR;
}

static float table_advance(const FontMetrics *metrics, int face, uint32_t code_point)
{
    if (code_point < FONT_TABLE_SIZE)
        return metrics->advance[face][code_point];
    // The ranges layout.c counts as wide (CJK, Hangul, full-width forms, emoji).
    if ((code_point >= 0x1100 && code_point <= 0x115F) || (code_point >= 0x2E80 && code_point <= 0xA4CF) ||
        (code_point >= 0xAC00 && code_point <= 0xD7A3) || (code_point >= 0xF900 && code_point <= 0xFAFF) ||
        (code_point >= 0xFE30 && code_point <= 0xFE4F) || (code_point >= 0xFF00 && code_point <= 0xFF60) ||
        (code_point >= 0xFFE0 && code_point <= 0xFFE6) || code_point >= 0x1F300)
        return metrics->wide_advance;
    return metrics->fallback_advance[face];
}

// The font for a face key and size, made once (fallback: index into FALLBACK_FAMILIES, -1 the
// face's own family). When the slots run out the oldest go.
static HFONT font_for(GlyphCache *cache, uint32_t key, int fallback)
{
    for (uint32_t index = 0; index < cache->font_count; index++) {
        if (cache->fonts[index].key == key && cache->fonts[index].fallback == fallback)
            return cache->fonts[index].font;
    }
    if (cache->font_count == GLYPH_FONT_SLOTS) {
        DeleteObject(cache->fonts[0].font);
        memmove(cache->fonts, cache->fonts + 1, (GLYPH_FONT_SLOTS - 1) * sizeof cache->fonts[0]);
        cache->font_count--;
    }
    int pixel_size = (int)(key & 0xFFFF);
    uint32_t flags = key >> 16;
    HFONT font = create_font(pixel_size, (flags & TEXT_BOLD) != 0, (flags & TEXT_ITALIC) != 0, (flags & TEXT_MONOSPACE) != 0,
                             fallback >= 0 ? FALLBACK_FAMILIES[fallback] : NULL);
    if (!font)
        return NULL;
    GlyphFont *slot = &cache->fonts[cache->font_count++];
    slot->key = key;
    slot->fallback = fallback;
    slot->font = font;
    return font;
}

static int font_has(GlyphCache *cache, HFONT font, uint32_t code_point)
{
    SelectObject(cache->dc, font);
    WCHAR unit = (WCHAR)code_point;
    WORD index = 0xFFFF;
    if (GetGlyphIndicesW(cache->dc, &unit, 1, &index, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR)
        return 0;
    return index != 0xFFFF;
}

static GlyphCacheEntry *cache_slot(GlyphCache *cache, uint32_t code_point, uint32_t key)
{
    uint32_t hash = (code_point * 2654435761u) ^ (key * 40503u);
    for (uint32_t probe = 0; probe < GLYPH_CACHE_SLOTS; probe++) {
        GlyphCacheEntry *entry = &cache->entries[(hash + probe) & (GLYPH_CACHE_SLOTS - 1)];
        if (!entry->used || (entry->code_point == code_point && entry->key == key))
            return entry;
    }
    return NULL;
}

// Rasterizes one glyph with GDI into the cache. 0 on success (an empty glyph, a space, is a
// success with a 0 x 0 mask).
static int rasterize(GlyphCache *cache, GlyphCacheEntry *entry, uint32_t code_point, uint32_t key)
{
    uint32_t flags = key >> 16;
    HFONT font = font_for(cache, key, -1);
    if (!font)
        return -1;
    if (code_point >= 0x20 && !font_has(cache, font, code_point)) {
        for (int fallback = 0; fallback < FALLBACK_COUNT; fallback++) {
            HFONT other = font_for(cache, key, fallback);
            if (other && font_has(cache, other, code_point)) {
                font = other;
                break;
            }
        }
    }
    SelectObject(cache->dc, font);
    (void)flags;
    MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    GLYPHMETRICS metrics;
    DWORD size = GetGlyphOutlineW(cache->dc, code_point, GGO_GRAY8_BITMAP, &metrics, 0, NULL, &identity);
    entry->code_point = code_point;
    entry->key = key;
    entry->used = 1;
    entry->width = 0;
    entry->height = 0;
    entry->left = 0;
    entry->top = 0;
    entry->offset = 0;
    if (size == GDI_ERROR || size == 0)
        return 0;
    if (cache->scratch_capacity < size) {
        uint8_t *grown = realloc(cache->scratch, size);
        if (!grown)
            return -1;
        cache->scratch = grown;
        cache->scratch_capacity = size;
    }
    if (GetGlyphOutlineW(cache->dc, code_point, GGO_GRAY8_BITMAP, &metrics, size, cache->scratch, &identity) == GDI_ERROR)
        return 0;
    int32_t width = (int32_t)metrics.gmBlackBoxX;
    int32_t height = (int32_t)metrics.gmBlackBoxY;
    // GGO bitmaps have DWORD-aligned rows of 0..64 levels.
    int32_t source_stride = (width + 3) & ~3;
    size_t bytes = (size_t)width * height;
    if (cache->masks_length + bytes > cache->masks_capacity) {
        size_t capacity = cache->masks_capacity ? cache->masks_capacity * 2 : 1 << 20;
        while (capacity < cache->masks_length + bytes)
            capacity *= 2;
        uint8_t *grown = realloc(cache->masks, capacity);
        if (!grown)
            return -1;
        cache->masks = grown;
        cache->masks_capacity = capacity;
    }
    uint8_t *mask = cache->masks + cache->masks_length;
    for (int32_t row = 0; row < height; row++) {
        for (int32_t column = 0; column < width; column++) {
            uint32_t level = cache->scratch[row * source_stride + column];
            mask[row * width + column] = (uint8_t)(level >= 64 ? 255 : level * 4);
        }
    }
    entry->offset = (uint32_t)cache->masks_length;
    cache->masks_length += bytes;
    entry->width = width;
    entry->height = height;
    entry->left = metrics.gmptGlyphOrigin.x;
    entry->top = -metrics.gmptGlyphOrigin.y;
    return 0;
}

int text_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph)
{
    (void)subpixel;  // GDI draws on whole pixels; the pen's quarter-pixel offset is dropped
    App *app = context;
    GlyphCache *cache = &app->glyphs;
    int face = face_of(text_flags);
    glyph->advance = table_advance(&app->metrics, face, code_point) * size;
    int pixel_size = (int)(size + 0.5f);
    if (pixel_size < 1 || pixel_size > 4096 || code_point > 0xFFFF || (code_point >= 0xD800 && code_point <= 0xDFFF))
        return 0;
    if (text_flags & TEXT_AHEM) {
        // Ahem: every glyph is a 1em square on the baseline, 0.8em above it.
        int32_t side = pixel_size < 512 ? pixel_size : 511;
        if (code_point == ' ')
            return 0;
        memset(cache->ahem, 255, (size_t)side * side);
        glyph->coverage = cache->ahem;
        glyph->width = side;
        glyph->height = side;
        glyph->stride = side;
        glyph->left = 0;
        glyph->top = -(int32_t)(side * 0.8f + 0.5f);
        glyph->advance = size;
        return 1;
    }
    uint32_t key = ((text_flags & (TEXT_BOLD | TEXT_ITALIC | TEXT_MONOSPACE)) << 16) | (uint32_t)pixel_size;
    GlyphCacheEntry *entry = cache_slot(cache, code_point, key);
    if (!entry || cache->masks_length > (32u << 20)) {
        // Full: start over (pages that cycle through many sizes and scripts).
        memset(cache->entries, 0, sizeof cache->entries);
        cache->masks_length = 0;
        entry = cache_slot(cache, code_point, key);
        if (!entry)
            return 0;
    }
    if (!entry->used && rasterize(cache, entry, code_point, key) != 0)
        return 0;
    if (entry->width == 0 || entry->height == 0)
        return 0;
    glyph->coverage = cache->masks + entry->offset;
    glyph->width = entry->width;
    glyph->height = entry->height;
    glyph->stride = entry->width;
    glyph->left = entry->left;
    glyph->top = entry->top;
    return 1;
}

void text_release(App *app)
{
    GlyphCache *cache = &app->glyphs;
    for (uint32_t index = 0; index < cache->font_count; index++)
        DeleteObject(cache->fonts[index].font);
    cache->font_count = 0;
    free(cache->masks);
    free(cache->scratch);
    cache->masks = NULL;
    cache->scratch = NULL;
    if (cache->dc)
        DeleteDC(cache->dc);
    cache->dc = NULL;
}
