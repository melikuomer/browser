// Images: stb_image decoding with a box-filter downsample, srcset choice, and the page's
// image table (lazy requests, installs, the decoded-bytes cap). See image.h.
#include "image.h"
#include "style.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// stb_image, compiled here and nowhere else, with only the formats the brief names.
// Its own warnings are not ours to fix (vendored, unmodified).
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS (1 << 15)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../vendor/stb/stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// ---- decoding ----------------------------------------------------------------------------

int image_needs_platform_decoder(const uint8_t *bytes, size_t length)
{
    if (length >= 12 && memcmp(bytes, "RIFF", 4) == 0 && memcmp(bytes + 8, "WEBP", 4) == 0)
        return 1;
    // ISO BMFF: size, "ftyp", then a brand; AVIF is avif (still) or avis (sequence).
    if (length >= 12 && memcmp(bytes + 4, "ftyp", 4) == 0 && (memcmp(bytes + 8, "avif", 4) == 0 || memcmp(bytes + 8, "avis", 4) == 0))
        return 1;
    return 0;
}

// The signatures stb would take: a file that starts like one of these and still fails is
// broken, not merely a format for someone else.
static int looks_like_stb_format(const uint8_t *bytes, size_t length)
{
    if (length >= 8 && memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) == 0)
        return 1;
    if (length >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF)
        return 1;
    if (length >= 4 && memcmp(bytes, "GIF8", 4) == 0)
        return 1;
    if (length >= 2 && bytes[0] == 'B' && bytes[1] == 'M')
        return 1;
    return 0;
}

// Box-filter downsample from straight RGBA to premultiplied RGBA (same size: premultiply
// only). Every source pixel is read once; the sums are 64-bit because a whole image can
// collapse into one destination pixel.
static int downscale_premultiplied(const uint8_t *source, uint32_t source_width, uint32_t source_height, uint8_t *destination,
                                   uint32_t width, uint32_t height)
{
    uint32_t *column_start = malloc(((size_t)width + 1) * sizeof *column_start);
    uint64_t *sums = malloc((size_t)width * 4 * sizeof *sums);
    if (!column_start || !sums) {
        free(column_start);
        free(sums);
        return -1;
    }
    for (uint32_t column = 0; column <= width; column++)
        column_start[column] = (uint32_t)((uint64_t)column * source_width / width);
    for (uint32_t row = 0; row < height; row++) {
        uint32_t first_row = (uint32_t)((uint64_t)row * source_height / height);
        uint32_t end_row = (uint32_t)((uint64_t)(row + 1) * source_height / height);
        if (end_row <= first_row)
            end_row = first_row + 1;
        memset(sums, 0, (size_t)width * 4 * sizeof *sums);
        for (uint32_t source_row = first_row; source_row < end_row; source_row++) {
            const uint8_t *line = source + (size_t)source_row * source_width * 4;
            for (uint32_t column = 0; column < width; column++) {
                uint32_t first = column_start[column];
                uint32_t end = column_start[column + 1] > first ? column_start[column + 1] : first + 1;
                uint64_t *sum = sums + (size_t)column * 4;
                for (uint32_t x = first; x < end; x++) {
                    const uint8_t *pixel = line + (size_t)x * 4;
                    uint32_t alpha = pixel[3];
                    sum[0] += (uint64_t)pixel[0] * alpha;
                    sum[1] += (uint64_t)pixel[1] * alpha;
                    sum[2] += (uint64_t)pixel[2] * alpha;
                    sum[3] += alpha;
                }
            }
        }
        uint8_t *out = destination + (size_t)row * width * 4;
        for (uint32_t column = 0; column < width; column++) {
            uint32_t first = column_start[column];
            uint32_t end = column_start[column + 1] > first ? column_start[column + 1] : first + 1;
            uint64_t count = (uint64_t)(end - first) * (end_row - first_row);
            const uint64_t *sum = sums + (size_t)column * 4;
            // Colour sums carry an extra factor of 255 from the premultiply.
            out[column * 4 + 0] = (uint8_t)((sum[0] + count * 255 / 2) / (count * 255));
            out[column * 4 + 1] = (uint8_t)((sum[1] + count * 255 / 2) / (count * 255));
            out[column * 4 + 2] = (uint8_t)((sum[2] + count * 255 / 2) / (count * 255));
            out[column * 4 + 3] = (uint8_t)((sum[3] + count / 2) / count);
        }
    }
    free(column_start);
    free(sums);
    return 0;
}

ImageDecodeStatus image_decode(const uint8_t *bytes, size_t length, uint32_t max_width, uint32_t max_height, DecodedImage *output)
{
    memset(output, 0, sizeof *output);
    if (!bytes || length == 0 || length > INT_MAX)
        return IMAGE_DECODE_BROKEN;
    // ICO (favicon.ico, #177: Cloudflare's challenge page loads /favicon.ico with new Image and
    // Chrome fires load): a directory of PNG or BMP entries. The largest entry stands for the
    // file. A PNG entry is decoded as the PNG it is; a BMP entry is a headerless DIB with an AND
    // mask after it, which stb does not read, so it gives its size only (load fires, nothing
    // is painted).
    if (length >= 6 && bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 1 && bytes[3] == 0) {
        uint32_t entry_count = (uint32_t)bytes[4] | (uint32_t)bytes[5] << 8;
        if (entry_count == 0 || length < 6 + (size_t)entry_count * 16)
            return IMAGE_DECODE_BROKEN;
        uint32_t best_width = 0;
        uint32_t best_height = 0;
        size_t best_offset = 0;
        size_t best_size = 0;
        for (uint32_t index = 0; index < entry_count; index++) {
            const uint8_t *entry = bytes + 6 + (size_t)index * 16;
            uint32_t entry_width = entry[0] ? entry[0] : 256;  // 0 means 256
            uint32_t entry_height = entry[1] ? entry[1] : 256;
            size_t entry_size = (size_t)entry[8] | (size_t)entry[9] << 8 | (size_t)entry[10] << 16 | (size_t)entry[11] << 24;
            size_t entry_offset = (size_t)entry[12] | (size_t)entry[13] << 8 | (size_t)entry[14] << 16 | (size_t)entry[15] << 24;
            if (entry_offset >= length || entry_size > length - entry_offset || entry_size < 8)
                continue;
            if (entry_width * entry_height <= best_width * best_height)
                continue;
            best_width = entry_width;
            best_height = entry_height;
            best_offset = entry_offset;
            best_size = entry_size;
        }
        if (best_width == 0)
            return IMAGE_DECODE_BROKEN;
        static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
        if (memcmp(bytes + best_offset, png_signature, 8) == 0)
            return image_decode(bytes + best_offset, best_size, max_width, max_height, output);
        output->natural_width = best_width;
        output->natural_height = best_height;
        return IMAGE_DECODE_SIZE_ONLY;
    }
    if (image_needs_platform_decoder(bytes, length))
        return IMAGE_DECODE_UNSUPPORTED;
    int width;
    int height;
    int components;
    if (!stbi_info_from_memory(bytes, (int)length, &width, &height, &components))
        return looks_like_stb_format(bytes, length) ? IMAGE_DECODE_BROKEN : IMAGE_DECODE_UNSUPPORTED;
    if (width <= 0 || height <= 0)
        return IMAGE_DECODE_BROKEN;
    if ((uint64_t)width * (uint64_t)height > IMAGE_MAXIMUM_PIXELS)
        return IMAGE_DECODE_TOO_LARGE;
    uint8_t *rgba = stbi_load_from_memory(bytes, (int)length, &width, &height, &components, 4);
    if (!rgba) {
        // The header decoded, the pixel data did not (a corrupt or foreign IDAT, say). Browsers
        // still fire load for it with this size: "broken" is for files whose dimensions cannot
        // be obtained.
        output->natural_width = (uint32_t)width;
        output->natural_height = (uint32_t)height;
        return IMAGE_DECODE_SIZE_ONLY;
    }
    double scale = 1.0;
    if (max_width && (uint32_t)width > max_width)
        scale = (double)max_width / width;
    if (max_height && (uint32_t)height * scale > max_height)
        scale = (double)max_height / height;
    uint32_t out_width = (uint32_t)lround(width * scale);
    uint32_t out_height = (uint32_t)lround(height * scale);
    if (out_width == 0)
        out_width = 1;
    if (out_height == 0)
        out_height = 1;
    if (out_width == (uint32_t)width && out_height == (uint32_t)height) {
        // Drawn at its own size: premultiply in place and keep stb's buffer (stb allocates
        // with plain malloc, so free() is its matching release). Measured before this path
        // existed: a 4000x3000 JPEG peaked at +96 MB and took 426 ms through the copy.
        size_t count = (size_t)out_width * out_height;
        for (size_t index = 0; index < count; index++) {
            uint8_t *pixel = rgba + index * 4;
            uint32_t alpha = pixel[3];
            if (alpha == 255)
                continue;
            pixel[0] = (uint8_t)((pixel[0] * alpha + 127) / 255);
            pixel[1] = (uint8_t)((pixel[1] * alpha + 127) / 255);
            pixel[2] = (uint8_t)((pixel[2] * alpha + 127) / 255);
        }
        output->width = out_width;
        output->height = out_height;
        output->natural_width = (uint32_t)width;
        output->natural_height = (uint32_t)height;
        output->pixels = rgba;
        return IMAGE_DECODE_OK;
    }
    uint8_t *pixels = malloc((size_t)out_width * out_height * 4);
    if (!pixels || downscale_premultiplied(rgba, (uint32_t)width, (uint32_t)height, pixels, out_width, out_height) != 0) {
        free(pixels);
        stbi_image_free(rgba);
        return IMAGE_DECODE_OUT_OF_MEMORY;
    }
    stbi_image_free(rgba);
    output->width = out_width;
    output->height = out_height;
    output->natural_width = (uint32_t)width;
    output->natural_height = (uint32_t)height;
    output->pixels = pixels;
    return IMAGE_DECODE_OK;
}

void image_decoded_free(DecodedImage *image)
{
    free(image->pixels);
    image->pixels = NULL;
}

// ---- srcset ------------------------------------------------------------------------------

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f' || character == '\r';
}

int image_choose_source(const char *srcset, size_t srcset_length, const char *src, size_t src_length, float device_pixel_ratio,
                        float layout_width, size_t *offset, size_t *length, int *from_srcset, float *density)
{
    float ratio = device_pixel_ratio > 0 ? device_pixel_ratio : 1;
    int found = 0;
    int have_one_x = 0;
    int have_width_descriptor = 0;
    float best_density = 0;
    size_t best_offset = 0;
    size_t best_length = 0;
    // Candidates are kept by the rule "smallest density >= ratio, else the largest", so
    // nothing is stored: each candidate is compared against the best so far.
    size_t position = 0;
    while (srcset && position < srcset_length) {
        while (position < srcset_length && (is_space(srcset[position]) || srcset[position] == ','))
            position++;
        if (position >= srcset_length)
            break;
        size_t url_start = position;
        while (position < srcset_length && !is_space(srcset[position]))
            position++;
        size_t url_end = position;
        int ended = 0;
        // A URL ending in commas ends the candidate (those commas are separators).
        while (url_end > url_start && srcset[url_end - 1] == ',') {
            url_end--;
            ended = 1;
        }
        float candidate_density = 1;
        int valid = url_end > url_start;
        if (!ended) {
            while (position < srcset_length && srcset[position] != ',') {
                while (position < srcset_length && is_space(srcset[position]))
                    position++;
                size_t descriptor_start = position;
                while (position < srcset_length && !is_space(srcset[position]) && srcset[position] != ',')
                    position++;
                size_t descriptor_length = position - descriptor_start;
                if (descriptor_length < 2)
                    continue;
                char unit = srcset[descriptor_start + descriptor_length - 1];
                char number[32];
                size_t number_length = descriptor_length - 1 < sizeof number - 1 ? descriptor_length - 1 : sizeof number - 1;
                memcpy(number, srcset + descriptor_start, number_length);
                number[number_length] = 0;
                char *end;
                double value = strtod(number, &end);
                if (end == number || *end != 0 || !(value > 0) || value > 1e6) {
                    valid = 0;
                    continue;
                }
                if (unit == 'x') {
                    candidate_density = (float)value;
                } else if (unit == 'w') {
                    have_width_descriptor = 1;
                    candidate_density = layout_width > 0 ? (float)(value / layout_width) : 1;
                } else if (unit != 'h') {
                    valid = 0;
                }
            }
        }
        if (!valid)
            continue;
        if (candidate_density == 1)
            have_one_x = 1;
        int better = !found || (best_density < ratio ? candidate_density > best_density
                                                     : candidate_density >= ratio && candidate_density < best_density);
        if (better) {
            best_density = candidate_density;
            best_offset = url_start;
            best_length = url_end - url_start;
            *from_srcset = 1;
            found = 1;
        }
    }
    // src counts as the 1x candidate unless srcset already had one (or speaks in widths).
    size_t src_start = 0;
    size_t src_end = src_length;
    while (src && src_start < src_end && is_space(src[src_start]))
        src_start++;
    while (src && src_end > src_start && is_space(src[src_end - 1]))
        src_end--;
    if (src && src_end > src_start && !have_one_x && !have_width_descriptor) {
        int better = !found || (best_density < ratio ? 1 > best_density : 1 >= ratio && 1 < best_density);
        if (better) {
            best_density = 1;
            best_offset = src_start;
            best_length = src_end - src_start;
            *from_srcset = 0;
            found = 1;
        }
    }
    if (!found)
        return 0;
    *offset = best_offset;
    *length = best_length;
    *density = best_density;
    return 1;
}

// ---- the page's table --------------------------------------------------------------------

void image_set_device_pixel_ratio(Document *document, float ratio)
{
    document->device_pixel_ratio = ratio > 0 ? ratio : 1;
}

void image_set_decoded_cap(Document *document, size_t cap)
{
    document->decoded_cap = cap;
}

static float pixel_ratio(const Document *document)
{
    return document->device_pixel_ratio > 0 ? document->device_pixel_ratio : 1;
}

static size_t decoded_cap(const Document *document)
{
    return document->decoded_cap ? document->decoded_cap : IMAGE_DEFAULT_DECODED_CAP;
}

PageImage *image_for_node(const Document *document, uint32_t node)
{
    if (node >= document->node_images_capacity || !document->node_images[node])
        return NULL;
    return &document->images[document->node_images[node] - 1];
}

PageImage *image_for_background(const Document *document, uint32_t node)
{
    if (node >= document->node_backgrounds_capacity || !document->node_backgrounds[node])
        return NULL;
    return &document->images[document->node_backgrounds[node] - 1];
}

uint32_t image_index(const Document *document, const PageImage *image)
{
    return (uint32_t)(image - document->images);
}

static void queue_evicted(Document *document, uint32_t index);

static PageImage *new_image(Document *document, uint32_t node)
{
    if (node >= document->node_images_capacity) {
        uint32_t capacity = document->node_capacity > node ? document->node_capacity : node + 1;
        uint32_t *grown = arena_resize(document->arena, document->node_images, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        memset(grown + document->node_images_capacity, 0, (size_t)(capacity - document->node_images_capacity) * sizeof *grown);
        document->node_images = grown;
        document->node_images_capacity = capacity;
    }
    if (document->image_count == document->image_capacity) {
        uint32_t capacity = document->image_capacity ? document->image_capacity * 2 : 16;
        PageImage *grown = arena_resize(document->arena, document->images, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        document->images = grown;
        document->image_capacity = capacity;
    }
    PageImage *image = &document->images[document->image_count];
    memset(image, 0, sizeof *image);
    image->node = node;
    image->box_top = 1;
    image->box_bottom = 0;
    document->image_count++;
    document->node_images[node] = document->image_count;
    return image;
}

// Makes the PageImage for one <img> (none when it has one already). Returns 0 when out of
// memory.
static int collect_one(Document *document, uint32_t node, float layout_width)
{
    if (image_for_node(document, node))
        return 1;
    size_t srcset_length = 0;
    size_t src_length = 0;
    const char *srcset = document_attribute(document, node, "srcset", &srcset_length);
    const char *src = document_attribute(document, node, "src", &src_length);
    size_t offset;
    size_t length;
    int from_srcset = 0;
    float density = 1;
    int chosen = image_choose_source(srcset, srcset_length, src, src_length, pixel_ratio(document), layout_width, &offset, &length,
                                     &from_srcset, &density);
    // Pointers first: new_image may move nothing in the string pool, but read them
    // before any allocation anyway.
    const char *base = from_srcset ? srcset : src;
    uint32_t source_offset = chosen ? (uint32_t)((base + offset) - document->strings) : 0;
    PageImage *image = new_image(document, node);
    if (!image)
        return 0;
    if (!chosen) {
        image->state = IMAGE_BROKEN;
        return 1;
    }
    image->source_offset = source_offset;
    image->source_length = (uint32_t)length;
    image->source_density = density > 0 ? density : 1;
    return 1;
}

static void queue_evicted(Document *document, uint32_t index);

int image_collect_backgrounds(Document *document)
{
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        const ComputedStyle *style = style_of(document, node);
        if (!style || !style->background_image || style->background_image_length == 0)
            continue;
        PageImage *image = image_for_background(document, node);
        if (image && image->source_length == style->background_image_length &&
            memcmp(document->strings + image->source_offset, style->background_image, image->source_length) == 0)
            continue;
        // The URL goes into the document's string pool, where requests point.
        uint32_t offset = document_store_string(document, style->background_image, style->background_image_length);
        if (offset == UINT32_MAX)
            return 0;
        if (image) {
            uint32_t index = image_index(document, image);
            int shown = image->state == IMAGE_DECODED || image->state == IMAGE_UPLOADED;
            free(image->pixels);
            image->pixels = NULL;
            document->decoded_bytes -= image->decoded_bytes;
            image->decoded_bytes = 0;
            if (shown)
                queue_evicted(document, index);
            image->natural_width = 0;
            image->natural_height = 0;
            image->generation++;
        } else {
            if (node >= document->node_backgrounds_capacity) {
                uint32_t capacity = document->node_capacity > node ? document->node_capacity : node + 1;
                uint32_t *grown = arena_resize(document->arena, document->node_backgrounds, (size_t)capacity * sizeof *grown);
                if (!grown)
                    return 0;
                memset(grown + document->node_backgrounds_capacity, 0, (size_t)(capacity - document->node_backgrounds_capacity) * sizeof *grown);
                document->node_backgrounds = grown;
                document->node_backgrounds_capacity = capacity;
            }
            // new_image files it under node_images too; put that slot back as it was.
            uint32_t had_image = node < document->node_images_capacity ? document->node_images[node] : 0;
            image = new_image(document, node);
            if (!image)
                return 0;
            document->node_images[node] = had_image;
            image->background = 1;
            document->node_backgrounds[node] = document->image_count;
        }
        image->source_offset = offset;
        image->source_length = style->background_image_length;
        image->source_density = 1;
        image->state = IMAGE_IDLE;
    }
    return 1;
}

void image_collect(Document *document, float layout_width)
{
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        const Node *current = &document->nodes[node];
        if (current->kind != NODE_ELEMENT || current->tag != TAG_IMG || image_for_node(document, node))
            continue;
        if (!collect_one(document, node, layout_width))
            return;
    }
}

void image_source_changed(Document *document, uint32_t node, float layout_width)
{
    PageImage *image = image_for_node(document, node);
    if (!image)
        return;  // not collected yet: the next collection reads the new source
    uint32_t index = image_index(document, image);
    int shown = image->state == IMAGE_DECODED || image->state == IMAGE_UPLOADED;
    free(image->pixels);
    image->pixels = NULL;
    document->decoded_bytes -= image->decoded_bytes;
    image->decoded_bytes = 0;
    if (shown)
        queue_evicted(document, index);  // the shell drops its bitmap
    image->natural_width = 0;
    image->natural_height = 0;
    image->generation++;
    size_t srcset_length = 0;
    size_t src_length = 0;
    const char *srcset = document_attribute(document, node, "srcset", &srcset_length);
    const char *src = document_attribute(document, node, "src", &src_length);
    size_t offset;
    size_t length;
    int from_srcset = 0;
    float density = 1;
    int chosen = image_choose_source(srcset, srcset_length, src, src_length, pixel_ratio(document), layout_width, &offset, &length,
                                     &from_srcset, &density);
    if (!chosen) {
        image->state = IMAGE_BROKEN;
        return;
    }
    const char *base = from_srcset ? srcset : src;
    image->source_offset = (uint32_t)((base + offset) - document->strings);
    image->source_length = (uint32_t)length;
    image->source_density = density > 0 ? density : 1;
    // A fetch still out for the old source is refused when it lands (it wants LOADING).
    image->state = IMAGE_IDLE;
}

int image_collect_detached(Document *document, uint32_t node, float layout_width)
{
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_IMG)
        return 0;
    if (!collect_one(document, node, layout_width))
        return 0;
    PageImage *image = image_for_node(document, node);
    if (image)
        image->unrendered = 1;
    return image != NULL;
}

// A dimension attribute: leading digits ("100", "100px"); 0 when missing or not a number
// (percentages mean nothing without CSS and are ignored).
static float dimension_attribute(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    const char *value = document_attribute(document, node, name, &length);
    if (!value)
        return 0;
    size_t position = 0;
    while (position < length && is_space(value[position]))
        position++;
    double number = 0;
    size_t digits = 0;
    while (position < length && value[position] >= '0' && value[position] <= '9' && digits < 7) {
        number = number * 10 + (value[position] - '0');
        position++;
        digits++;
    }
    if (position < length && value[position] == '%')
        return 0;
    return (float)number;
}

// A replaced box's size (CSS 2 10.3.2 / 10.6.2, cut down): width and height from the
// cascade, where the width/height attributes already are (presentational hints); an auto
// side follows the aspect ratio, the natural one or else the attributes'; then max-width
// and min-width. Percent heights are auto (no definite containing height here). Padding and
// borders are not added: the box is the content box.
int image_css_size(const Document *document, uint32_t node, float available_width, float *width, float *height)
{
    const PageImage *image = image_for_node(document, node);
    float natural_width = image ? (float)image->natural_width : 0;
    float natural_height = image ? (float)image->natural_height : 0;
    float attribute_width = dimension_attribute(document, node, "width");
    float attribute_height = dimension_attribute(document, node, "height");
    float ratio = 0;  // width / height
    if (natural_width > 0 && natural_height > 0)
        ratio = natural_width / natural_height;
    else if (attribute_width > 0 && attribute_height > 0)
        ratio = attribute_width / attribute_height;
    const ComputedStyle *style = style_of(document, node);
    // Content-box sizes: border-box ones lose the padding and borders (percent heights are
    // not resolved here: no containing block height).
    float extra_width = 0;
    float extra_height = 0;
    if (style && style->border_box) {
        extra_width = style->padding[SIDE_LEFT].px + style->padding[SIDE_RIGHT].px + style->border_width[SIDE_LEFT] + style->border_width[SIDE_RIGHT];
        extra_height = style->padding[SIDE_TOP].px + style->padding[SIDE_BOTTOM].px + style->border_width[SIDE_TOP] + style->border_width[SIDE_BOTTOM];
    }
#define HORIZONTAL(length) ((length).px + (length).percent * available_width / 100 - extra_width)
#define VERTICAL(length) ((length).px - extra_height)
    float css_width = 0;
    float css_height = 0;
    if (style && style->width.kind == LENGTH_FIXED)
        css_width = HORIZONTAL(style->width);
    if (style && style->height.kind == LENGTH_FIXED && style->height.percent == 0)
        css_height = VERTICAL(style->height);
    if (!style) {
        css_width = attribute_width;
        css_height = attribute_height;
    }
    float min_width = style && style->min_width.kind == LENGTH_FIXED ? HORIZONTAL(style->min_width) : 0;
    float max_width = style && style->max_width.kind == LENGTH_FIXED ? HORIZONTAL(style->max_width) : INFINITY;
    float min_height = style && style->min_height.kind == LENGTH_FIXED && style->min_height.percent == 0 ? VERTICAL(style->min_height) : 0;
    float max_height = style && style->max_height.kind == LENGTH_FIXED && style->max_height.percent == 0 ? VERTICAL(style->max_height) : INFINITY;
#undef HORIZONTAL
#undef VERTICAL
    min_width = fmaxf(min_width, 0);
    min_height = fmaxf(min_height, 0);
    max_width = fmaxf(max_width, min_width);
    max_height = fmaxf(max_height, min_height);
    float drawn_width;
    float drawn_height;
    if (css_width > 0 && css_height > 0) {
        drawn_width = fminf(fmaxf(css_width, min_width), max_width);
        drawn_height = fminf(fmaxf(css_height, min_height), max_height);
    } else if (css_width > 0 && ratio > 0) {
        drawn_width = fminf(fmaxf(css_width, min_width), max_width);
        drawn_height = fminf(fmaxf(drawn_width / ratio, min_height), max_height);
    } else if (css_height > 0 && ratio > 0) {
        drawn_height = fminf(fmaxf(css_height, min_height), max_height);
        drawn_width = fminf(fmaxf(drawn_height * ratio, min_width), max_width);
    } else if (natural_width > 0 && natural_height > 0) {
        // Both auto: CSS 2.1 10.4's table, which keeps the ratio where the limits allow.
        float w = natural_width;
        float h = natural_height;
        drawn_width = w;
        drawn_height = h;
        if (w > max_width && h > max_height) {
            if (max_width / w <= max_height / h) {
                drawn_width = max_width;
                drawn_height = fmaxf(min_height, max_width * h / w);
            } else {
                drawn_width = fmaxf(min_width, max_height * w / h);
                drawn_height = max_height;
            }
        } else if (w < min_width && h < min_height) {
            if (min_width / w <= min_height / h) {
                drawn_width = fminf(max_width, min_height * w / h);
                drawn_height = min_height;
            } else {
                drawn_width = min_width;
                drawn_height = fminf(max_height, min_width * h / w);
            }
        } else if (w < min_width && h > max_height) {
            drawn_width = min_width;
            drawn_height = max_height;
        } else if (w > max_width && h < min_height) {
            drawn_width = max_width;
            drawn_height = min_height;
        } else if (w > max_width) {
            drawn_width = max_width;
            drawn_height = fmaxf(max_width * h / w, min_height);
        } else if (w < min_width) {
            drawn_width = min_width;
            drawn_height = fminf(min_width * h / w, max_height);
        } else if (h > max_height) {
            drawn_width = fmaxf(max_height * w / h, min_width);
            drawn_height = max_height;
        } else if (h < min_height) {
            drawn_width = fminf(min_height * w / h, max_width);
            drawn_height = min_height;
        }
    } else {
        return 0;  // no size and no ratio yet: the alt box until the pixels say
    }
    // Narrower than the line, like max-width: 100%: a phone page should not scroll
    // sideways for one wide photo (a choice, not the CSS default).
    if (available_width > 0 && drawn_width > available_width) {
        if (!(css_height > 0))
            drawn_height = drawn_height * available_width / drawn_width;
        drawn_width = available_width;
    }
    *width = drawn_width;
    *height = drawn_height;
    return 1;
}

void image_update_boxes(Document *document, const float *tops, const float *bottoms, uint32_t count)
{
    for (uint32_t index = 0; index < count && index < document->image_count; index++) {
        document->images[index].box_top = tops[index];
        document->images[index].box_bottom = bottoms[index];
    }
}

void image_set_viewport(Document *document, float top, float bottom)
{
    document->viewport_top = top;
    document->viewport_bottom = bottom;
}

// The viewport, or a phone-sized first screen when the shell has not said yet.
static void viewport(const Document *document, float *top, float *bottom)
{
    if (document->viewport_bottom > document->viewport_top) {
        *top = document->viewport_top;
        *bottom = document->viewport_bottom;
    } else {
        *top = 0;
        *bottom = 800;
    }
}

uint32_t image_requests(Document *document, float layout_width, ImageRequest *output, uint32_t capacity)
{
    float top;
    float bottom;
    viewport(document, &top, &bottom);
    float screen = bottom - top;
    uint32_t written = 0;
    for (uint32_t index = 0; index < document->image_count && written < capacity; index++) {
        PageImage *image = &document->images[index];
        if (image->state != IMAGE_IDLE && image->state != IMAGE_EVICTED)
            continue;
        int laid_out = image->box_bottom >= image->box_top;
        if (!laid_out && !image->unrendered)
            continue;  // not laid out (yet, or hidden): nothing to show it in
        if (laid_out && (image->box_top > bottom + 2 * screen || image->box_bottom < top - 2 * screen))
            continue;  // lazy: more than two screens away
        float ratio = pixel_ratio(document);
        float width;
        float height;
        ImageRequest *request = &output[written++];
        request->index = index;
        request->source_offset = image->source_offset;
        request->source_length = image->source_length;
        if (!image->background && image_css_size(document, image->node, layout_width, &width, &height)) {
            request->max_width = (uint32_t)ceilf(width * ratio);
            request->max_height = (uint32_t)ceilf(height * ratio);
        } else {
            // Size unknown until decoded: no wider than the layout, whatever the height.
            request->max_width = layout_width > 0 ? (uint32_t)ceilf(layout_width * ratio) : 0;
            request->max_height = 0;
        }
        image->state = IMAGE_LOADING;
    }
    return written;
}

static void queue_evicted(Document *document, uint32_t index)
{
    if (document->evicted_count == document->evicted_capacity) {
        uint32_t capacity = document->evicted_capacity ? document->evicted_capacity * 2 : 16;
        uint32_t *grown = arena_resize(document->arena, document->evicted, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;  // the shell keeps a stale bitmap; it is still dropped with the page
        document->evicted = grown;
        document->evicted_capacity = capacity;
    }
    document->evicted[document->evicted_count++] = index;
}

// Over the cap: drop the largest images outside one screen of the viewport until under it
// (or nothing is left to drop). keep is the image just installed; it stays.
static void enforce_cap(Document *document, uint32_t keep)
{
    float top;
    float bottom;
    viewport(document, &top, &bottom);
    float screen = bottom - top;
    while (document->decoded_bytes > decoded_cap(document)) {
        uint32_t victim = UINT32_MAX;
        size_t victim_bytes = 0;
        for (uint32_t index = 0; index < document->image_count; index++) {
            const PageImage *image = &document->images[index];
            if (index == keep || (image->state != IMAGE_DECODED && image->state != IMAGE_UPLOADED))
                continue;
            int near = image->box_bottom >= image->box_top && image->box_bottom >= top - screen && image->box_top <= bottom + screen;
            if (near)
                continue;
            if (image->decoded_bytes > victim_bytes) {
                victim = index;
                victim_bytes = image->decoded_bytes;
            }
        }
        if (victim == UINT32_MAX)
            return;
        PageImage *image = &document->images[victim];
        free(image->pixels);
        image->pixels = NULL;
        document->decoded_bytes -= image->decoded_bytes;
        image->decoded_bytes = 0;
        image->state = IMAGE_EVICTED;
        image->generation++;
        queue_evicted(document, victim);
    }
}

static void account(Document *document, PageImage *image, uint32_t pixel_width, uint32_t pixel_height, uint32_t natural_width,
                    uint32_t natural_height)
{
    float density = image->source_density > 0 ? image->source_density : 1;
    image->pixel_width = pixel_width;
    image->pixel_height = pixel_height;
    image->natural_width = (uint32_t)lroundf((float)natural_width / density);
    image->natural_height = (uint32_t)lroundf((float)natural_height / density);
    if (image->natural_width == 0)
        image->natural_width = 1;
    if (image->natural_height == 0)
        image->natural_height = 1;
    image->decoded_bytes = (size_t)pixel_width * pixel_height * 4;
    document->decoded_bytes += image->decoded_bytes;
    image->generation++;
}

int image_install(Document *document, uint32_t index, DecodedImage *decoded)
{
    int size_only = !decoded->pixels && decoded->natural_width > 0 && decoded->natural_height > 0;
    if (index >= document->image_count || document->images[index].state != IMAGE_LOADING || (!decoded->pixels && !size_only)) {
        image_decoded_free(decoded);
        return 0;
    }
    PageImage *image = &document->images[index];
    if (size_only) {
        image->state = IMAGE_UNDECODABLE;
        account(document, image, 0, 0, decoded->natural_width, decoded->natural_height);
        return 1;
    }
    image->pixels = decoded->pixels;
    decoded->pixels = NULL;
    image->state = IMAGE_DECODED;
    account(document, image, decoded->width, decoded->height, decoded->natural_width, decoded->natural_height);
    enforce_cap(document, index);
    return 1;
}

int image_install_platform(Document *document, uint32_t index, uint32_t pixel_width, uint32_t pixel_height, uint32_t natural_width,
                           uint32_t natural_height)
{
    if (index >= document->image_count || document->images[index].state != IMAGE_LOADING || pixel_width == 0 || pixel_height == 0)
        return 0;
    PageImage *image = &document->images[index];
    image->state = IMAGE_UPLOADED;
    account(document, image, pixel_width, pixel_height, natural_width, natural_height);
    enforce_cap(document, index);
    return 1;
}

void image_mark_broken(Document *document, uint32_t index)
{
    if (index >= document->image_count || document->images[index].state != IMAGE_LOADING)
        return;
    document->images[index].state = IMAGE_BROKEN;
    document->images[index].generation++;
}

void image_uploaded(Document *document, uint32_t index)
{
    if (index >= document->image_count || document->images[index].state != IMAGE_DECODED)
        return;
    PageImage *image = &document->images[index];
    free(image->pixels);
    image->pixels = NULL;
    image->state = IMAGE_UPLOADED;
}

uint32_t image_take_evicted(Document *document, uint32_t *output, uint32_t capacity)
{
    uint32_t count = document->evicted_count < capacity ? document->evicted_count : capacity;
    if (count == 0)
        return 0;
    memcpy(output, document->evicted, (size_t)count * sizeof *output);
    memmove(document->evicted, document->evicted + count, (size_t)(document->evicted_count - count) * sizeof *output);
    document->evicted_count -= count;
    return count;
}

void image_table_free(Document *document)
{
    for (uint32_t index = 0; index < document->image_count; index++) {
        free(document->images[index].pixels);
        document->images[index].pixels = NULL;
    }
    document->decoded_bytes = 0;
}
