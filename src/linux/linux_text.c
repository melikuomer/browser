// Text for the Linux skin (#90): the advance table layout measures with, the advances past it
// (#94), and glyph coverage masks for raster.c, all from the same fonts. The UI thread draws and
// measures its chrome; the core thread measures page text past the table through
// text_measure_advances. Both reach FreeType only under GlyphCache.lock.
//
// Faces: fontconfig's answer for "sans-serif" and "monospace" at regular and bold weight, roman
// and italic, which is whatever the user's configuration says those are (DejaVu on this VM). A
// face fontconfig could only answer with a roman or a regular weight is synthesized: sheared 12
// degrees for italic, the outline thickened for bold. A code point the face lacks is drawn from
// the first font of fontconfig's sorted fallback list that has it, and measured the same way,
// so layout and drawing agree on where it comes from.
//
// Advances are what layout measured, times the size, not FreeType's hinted advance at that
// size: raster moves the pen by what the glyph function says, and layout broke lines with the
// same numbers, so anything else would let drawn text drift off its lines. Under the table they
// are the table's; past it the UI thread's advance cache answers, filled by the same function
// the core's cache is (text_measure_advances), so a Cyrillic letter is as wide on screen as in
// the line layout broke (before #94 it was an 'n' wide, and wide letters overlapped). Hinting is
// FreeType's light mode (vertical only), which keeps glyph shapes where the unhinted advances
// put them and lets the quarter-pixel pen offset raster passes be honoured (Win32's GDI drops it).
//
// Not drawn: colour emoji (CBDT/sbix/COLR glyphs; raster's glyph callback is a coverage mask),
// and code points no installed font has (a gap of the table's advance, no box).
#include "layout.h"

#include <stdlib.h>
#include <string.h>

#include "linux_skin.h"

#include FT_ADVANCES_H
#include FT_OUTLINE_H

#define MASK_CACHE_LIMIT (32u << 20)

// Layout's four faces are the first four of ours (bold = bit 0, monospace = bit 1).
static int face_of(uint32_t text_flags)
{
    return ((text_flags & TEXT_BOLD) ? 1 : 0) | ((text_flags & TEXT_MONOSPACE) ? 2 : 0) | ((text_flags & TEXT_ITALIC) ? 4 : 0);
}

static FT_Face fallback_face(GlyphCache *cache, uint32_t code_point)
{
    for (uint32_t index = 0; index < cache->fallback_count; index++) {
        FallbackFont *font = &cache->fallbacks[index];
        if (font->failed || !font->charset || !FcCharSetHasChar(font->charset, code_point))
            continue;
        if (!font->face && FT_New_Face(cache->library, font->path, font->index, &font->face) != 0) {
            font->failed = 1;
            font->face = NULL;
            continue;
        }
        if (FT_Get_Char_Index(font->face, code_point))
            return font->face;
    }
    return NULL;
}

// Width of code_point in face as a fraction of the em, from the font itself or its fallback;
// -1 when no font has it.
static float measure(GlyphCache *cache, FT_Face face, uint32_t code_point)
{
    FT_UInt index = FT_Get_Char_Index(face, code_point);
    if (!index) {
        face = fallback_face(cache, code_point);
        index = face ? FT_Get_Char_Index(face, code_point) : 0;
    }
    if (!index)
        return -1;
    FT_Fixed advance = 0;
    if (FT_Get_Advance(face, index, FT_LOAD_NO_SCALE, &advance) != 0 || face->units_per_EM == 0)
        return -1;
    return (float)advance / (float)face->units_per_EM;
}

void text_measure_advances(void *context, int face, const uint32_t *code_points, uint32_t count, float *advances)
{
    App *app = context;
    GlyphCache *cache = &app->glyphs;
    pthread_mutex_lock(&cache->lock);
    for (uint32_t index = 0; index < count; index++) {
        float advance = measure(cache, cache->faces[face], code_points[index]);
        advances[index] = advance >= 0 ? advance : cache->missing_advance[face];
    }
    pthread_mutex_unlock(&cache->lock);
}

int text_start(App *app)
{
    GlyphCache *cache = &app->glyphs;
    pthread_mutex_init(&cache->lock, NULL);
    cache->arena = arena_create(16 * 1024);
    if (!cache->arena)
        return -1;
    if (FT_Init_FreeType(&cache->library) != 0)
        return -1;
    if (!FcInit())
        return -1;
    for (int face = 0; face < TEXT_FACES; face++) {
        int bold = face & 1;
        int monospace = (face & 2) != 0;
        int italic = (face & 4) != 0;
        FcPattern *pattern = FcPatternCreate();
        FcPatternAddString(pattern, FC_FAMILY, (const FcChar8 *)(monospace ? "monospace" : "sans-serif"));
        FcPatternAddInteger(pattern, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
        FcPatternAddInteger(pattern, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcConfigSubstitute(NULL, pattern, FcMatchPattern);
        FcDefaultSubstitute(pattern);
        FcResult result;
        FcPattern *match = FcFontMatch(NULL, pattern, &result);
        if (face == 0) {
            // Everything fontconfig would fall back to for sans-serif, best first.
            FcFontSet *sorted = FcFontSort(NULL, pattern, FcTrue, NULL, &result);
            if (sorted && sorted->nfont > 0) {
                cache->fallbacks = calloc((size_t)sorted->nfont, sizeof *cache->fallbacks);
                for (int index = 0; cache->fallbacks && index < sorted->nfont; index++) {
                    FcChar8 *file = NULL;
                    int font_index = 0;
                    FcCharSet *charset = NULL;
                    if (FcPatternGetString(sorted->fonts[index], FC_FILE, 0, &file) != FcResultMatch)
                        continue;
                    FcPatternGetInteger(sorted->fonts[index], FC_INDEX, 0, &font_index);
                    FcPatternGetCharSet(sorted->fonts[index], FC_CHARSET, 0, &charset);
                    FallbackFont *font = &cache->fallbacks[cache->fallback_count++];
                    font->path = strdup((const char *)file);
                    font->index = font_index;
                    font->charset = charset ? FcCharSetCopy(charset) : NULL;
                }
            }
            if (sorted)
                FcFontSetDestroy(sorted);
        }
        FcPatternDestroy(pattern);
        if (!match)
            return -1;
        FcChar8 *file = NULL;
        int font_index = 0;
        int weight = FC_WEIGHT_REGULAR;
        int slant = FC_SLANT_ROMAN;
        FcPatternGetString(match, FC_FILE, 0, &file);
        FcPatternGetInteger(match, FC_INDEX, 0, &font_index);
        FcPatternGetInteger(match, FC_WEIGHT, 0, &weight);
        FcPatternGetInteger(match, FC_SLANT, 0, &slant);
        cache->synthetic_bold[face] = bold && weight < FC_WEIGHT_DEMIBOLD;
        cache->synthetic_italic[face] = italic && slant == FC_SLANT_ROMAN;
        cache->face_paths[face] = file ? strdup((const char *)file) : NULL;
        int opened = file && FT_New_Face(cache->library, (const char *)file, font_index, &cache->faces[face]) == 0;
        FcPatternDestroy(match);
        if (!opened)
            return -1;
    }
    FontMetrics *metrics = &app->metrics;
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        // .notdef's width for code points nothing has (what GDI measures for them on Windows).
        FT_Fixed missing = 0;
        FT_Face font = cache->faces[face];
        FT_Get_Advance(font, 0, FT_LOAD_NO_SCALE, &missing);
        float missing_advance = font->units_per_EM ? (float)missing / (float)font->units_per_EM : 0.5f;
        cache->missing_advance[face] = missing_advance;
        for (uint32_t code_point = 0; code_point < FONT_TABLE_SIZE; code_point++) {
            // Control characters draw nothing and take no room.
            if (code_point < 32) {
                metrics->advance[face][code_point] = 0;
                continue;
            }
            float advance = measure(cache, font, code_point);
            metrics->advance[face][code_point] = advance >= 0 ? advance : missing_advance;
        }
        // Past the table the platform measures (#94); these are only the estimates for a cache
        // that is full: most other alphabets average about an 'n' (PageView does the same).
        metrics->fallback_advance[face] = metrics->advance[face]['n'];
    }
    // CJK advances: a full em in every CJK font; measured anyway in case the installed one differs.
    float wide = measure(cache, cache->faces[0], 0x6C49);
    metrics->wide_advance = wide >= 0.5f && wide <= 1.5f ? wide : 1.0f;
    // The UI thread's own cache past the table: the chrome's text, and the pen in text_glyph.
    metrics->measured = font_advance_cache_create(cache->arena, text_measure_advances, app);
    return 0;
}

static GlyphCacheEntry *cache_slot(GlyphCache *cache, uint32_t code_point, uint64_t key)
{
    uint64_t hash = ((uint64_t)code_point * 2654435761u) ^ (key * 0x9E3779B97F4A7C15ull);
    hash ^= hash >> 29;
    for (uint32_t probe = 0; probe < 64; probe++) {
        GlyphCacheEntry *entry = &cache->entries[(hash + probe) & (GLYPH_CACHE_SLOTS - 1)];
        if (!entry->used || (entry->code_point == code_point && entry->key == key))
            return entry;
    }
    return NULL;
}

// Rasterizes one glyph with FreeType into the cache, the caller holding cache->lock. 0 on
// success (an empty glyph, a space or a code point no font has, is a success with a 0 x 0 mask).
static int rasterize(GlyphCache *cache, GlyphCacheEntry *entry, uint32_t code_point, uint64_t key, int face_index, uint32_t size64, int quarter)
{
    entry->code_point = code_point;
    entry->key = key;
    entry->used = 1;
    entry->width = 0;
    entry->height = 0;
    entry->left = 0;
    entry->top = 0;
    entry->offset = 0;
    cache->entry_count++;
    FT_Face face = cache->faces[face_index];
    int embolden = cache->synthetic_bold[face_index];
    int shear = cache->synthetic_italic[face_index];
    FT_UInt index = FT_Get_Char_Index(face, code_point);
    if (!index) {
        // A fallback font is a regular roman: synthesize whatever the text asked for.
        face = fallback_face(cache, code_point);
        index = face ? FT_Get_Char_Index(face, code_point) : 0;
        embolden = (face_index & 1) != 0;
        shear = (face_index & 4) != 0;
    }
    if (!index)
        return 0;
    if (FT_Set_Char_Size(face, 0, (FT_F26Dot6)size64, 72, 72) != 0)
        return 0;
    // tan(12 degrees) in 16.16 for a synthetic oblique; the pen's quarter pixel as 26.6.
    FT_Matrix matrix = {0x10000, shear ? 0x366A : 0, 0, 0x10000};
    FT_Vector delta = {quarter * 16, 0};
    FT_Set_Transform(face, &matrix, &delta);
    if (FT_Load_Glyph(face, index, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) != 0)
        return 0;
    FT_GlyphSlot slot = face->glyph;
    if (embolden && slot->format == FT_GLYPH_FORMAT_OUTLINE)
        FT_Outline_Embolden(&slot->outline, (FT_Pos)(size64 / 24 > 1 ? size64 / 24 : 1));
    if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0)
        return 0;
    FT_Bitmap *bitmap = &slot->bitmap;
    if (bitmap->width == 0 || bitmap->rows == 0 || bitmap->pixel_mode != FT_PIXEL_MODE_GRAY)
        return 0;
    size_t bytes = (size_t)bitmap->width * bitmap->rows;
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
    int pitch = bitmap->pitch;
    for (unsigned row = 0; row < bitmap->rows; row++) {
        const uint8_t *source = pitch >= 0 ? bitmap->buffer + (size_t)row * (size_t)pitch : bitmap->buffer + (size_t)(bitmap->rows - 1 - row) * (size_t)-pitch;
        memcpy(mask + (size_t)row * bitmap->width, source, bitmap->width);
    }
    entry->offset = (uint32_t)cache->masks_length;
    cache->masks_length += bytes;
    entry->width = (int32_t)bitmap->width;
    entry->height = (int32_t)bitmap->rows;
    entry->left = slot->bitmap_left;
    entry->top = -slot->bitmap_top;
    return 0;
}

int text_glyph(void *context, uint32_t code_point, uint32_t text_flags, float size, float subpixel, RasterGlyph *glyph)
{
    App *app = context;
    GlyphCache *cache = &app->glyphs;
    int face = face_of(text_flags);
    glyph->advance = layout_code_point_advance(&app->metrics, face & 3, code_point) * size;
    if (!(size >= 1 && size <= 4096) || code_point < 32 || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF))
        return 0;
    if (text_flags & TEXT_AHEM) {
        // Ahem: every glyph is a 1em square on the baseline, 0.8em above it.
        int32_t side = (int32_t)(size + 0.5f);
        if (side > 511)
            side = 511;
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
    int quarter = (int)(subpixel * 4 + 0.5f) & 3;
    uint32_t size64 = (uint32_t)(size * 64 + 0.5f);
    uint64_t key = ((uint64_t)size64 << 8) | ((uint64_t)face << 2) | (uint64_t)quarter;
    GlyphCacheEntry *entry = cache_slot(cache, code_point, key);
    if (!entry || cache->masks_length > MASK_CACHE_LIMIT || cache->entry_count > GLYPH_CACHE_SLOTS * 3 / 4) {
        // Full: start over (pages that cycle through many sizes and scripts).
        memset(cache->entries, 0, sizeof cache->entries);
        cache->entry_count = 0;
        cache->masks_length = 0;
        entry = cache_slot(cache, code_point, key);
        if (!entry)
            return 0;
    }
    if (!entry->used) {
        pthread_mutex_lock(&cache->lock);
        int status = rasterize(cache, entry, code_point, key, face, size64, quarter);
        pthread_mutex_unlock(&cache->lock);
        if (status != 0)
            return 0;
    }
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
    for (int face = 0; face < TEXT_FACES; face++) {
        if (cache->faces[face])
            FT_Done_Face(cache->faces[face]);
        cache->faces[face] = NULL;
        free(cache->face_paths[face]);
        cache->face_paths[face] = NULL;
    }
    for (uint32_t index = 0; index < cache->fallback_count; index++) {
        FallbackFont *font = &cache->fallbacks[index];
        if (font->face)
            FT_Done_Face(font->face);
        if (font->charset)
            FcCharSetDestroy(font->charset);
        free(font->path);
    }
    free(cache->fallbacks);
    cache->fallbacks = NULL;
    cache->fallback_count = 0;
    free(cache->masks);
    cache->masks = NULL;
    cache->masks_length = 0;
    cache->masks_capacity = 0;
    if (cache->library)
        FT_Done_FreeType(cache->library);
    cache->library = NULL;
    app->metrics.measured = NULL;
    if (cache->arena)
        arena_destroy(cache->arena);
    cache->arena = NULL;
    pthread_mutex_destroy(&cache->lock);
    // fontconfig's own caches (what a leak checker would otherwise report at exit).
    FcFini();
}
