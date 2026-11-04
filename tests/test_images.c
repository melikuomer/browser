// Images: the stb wrapper on each format (plus truncated, corrupt, oversized and
// platform-only inputs), downsampling with premultiplied alpha, srcset choice, space
// reservation before pixels arrive, lazy requests, the decoded-bytes cap and its eviction
// order, and installs cancelled by navigation (run under ASan+LSan by tests/run.sh's
// sanitized mode: a decode dropped on the floor would be a leak report).
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "image.h"
#include "js_test_util.h"
#include "layout.h"

static const char *fixtures;
static FontMetrics metrics;
static Arena *frame;
static char detail[512];

static uint8_t *load(const char *name, size_t *length)
{
    char path[512];
    snprintf(path, sizeof path, "%s/images", fixtures);
    uint8_t *bytes = (uint8_t *)read_file(path, name, length);
    if (!bytes) {
        fprintf(stderr, "missing fixture %s/%s\n", path, name);
        exit(2);
    }
    return bytes;
}

// Pixel (x, y) of a decoded image equals rgba within tolerance (JPEG is lossy).
static int pixel_is(const DecodedImage *image, uint32_t x, uint32_t y, int red, int green, int blue, int alpha, int tolerance)
{
    const uint8_t *pixel = image->pixels + ((size_t)y * image->width + x) * 4;
    int same = abs(pixel[0] - red) <= tolerance && abs(pixel[1] - green) <= tolerance && abs(pixel[2] - blue) <= tolerance &&
               abs(pixel[3] - alpha) <= tolerance;
    if (!same)
        snprintf(detail, sizeof detail, "(%u,%u) is %d,%d,%d,%d wanted %d,%d,%d,%d", x, y, pixel[0], pixel[1], pixel[2], pixel[3], red, green,
                 blue, alpha);
    return same;
}

static void test_formats(void)
{
    static const char *const names[] = {"quad.png", "quad.jpg", "quad.gif", "quad.bmp"};
    for (size_t index = 0; index < 4; index++) {
        size_t length;
        uint8_t *bytes = load(names[index], &length);
        DecodedImage image;
        ImageDecodeStatus status = image_decode(bytes, length, 0, 0, &image);
        int tolerance = index == 1 ? 24 : 1;
        int white_alpha = index == 0 ? 128 : 255;
        char name[64];
        snprintf(name, sizeof name, "decode_%s", names[index]);
        detail[0] = 0;
        int ok = status == IMAGE_DECODE_OK && image.width == 40 && image.height == 30 && image.natural_width == 40 &&
                 pixel_is(&image, 5, 5, 255, 0, 0, 255, tolerance) && pixel_is(&image, 30, 5, 0, 255, 0, 255, tolerance) &&
                 pixel_is(&image, 5, 25, 0, 0, 255, 255, tolerance) &&
                 // Premultiplied: half-transparent white is 128,128,128,128.
                 pixel_is(&image, 30, 25, white_alpha, white_alpha, white_alpha, white_alpha, tolerance);
        check(ok, name, detail);
        image_decoded_free(&image);
        // Downsampled to half: same quadrants.
        status = image_decode(bytes, length, 20, 0, &image);
        snprintf(name, sizeof name, "downsample_%s", names[index]);
        ok = status == IMAGE_DECODE_OK && image.width == 20 && image.height == 15 && image.natural_width == 40 &&
             pixel_is(&image, 2, 2, 255, 0, 0, 255, tolerance) && pixel_is(&image, 17, 12, white_alpha, white_alpha, white_alpha, white_alpha,
                                                                             tolerance);
        check(ok, name, detail);
        image_decoded_free(&image);
        // Truncated anywhere: never a crash; a cut header is broken.
        int all_safe = 1;
        for (size_t cut = 0; cut < length; cut += (length / 37) + 1) {
            ImageDecodeStatus truncated = image_decode(bytes, cut, 0, 0, &image);
            if (truncated == IMAGE_DECODE_OK && !image.pixels)
                all_safe = 0;
            image_decoded_free(&image);
        }
        snprintf(name, sizeof name, "truncated_never_crash_%s", names[index]);
        check(all_safe, name, NULL);
        snprintf(name, sizeof name, "truncated_header_broken_%s", names[index]);
        check(image_decode(bytes, 6, 0, 0, &image) != IMAGE_DECODE_OK, name, NULL);
        image_decoded_free(&image);
        free(bytes);
    }
    // A bounded box keeps the aspect ratio (the tighter side wins).
    size_t length;
    uint8_t *png = load("quad.png", &length);
    DecodedImage image;
    image_decode(png, length, 100, 6, &image);
    check(image.width == 8 && image.height == 6, "downsample_height_bound", NULL);
    image_decoded_free(&image);
    image_decode(png, length, 400, 400, &image);
    check(image.width == 40 && image.height == 30, "never_upscaled", NULL);
    image_decoded_free(&image);
    // PNG signature then garbage: broken, not "someone else's format".
    uint8_t corrupt[64];
    memcpy(corrupt, png, 16);
    for (size_t index = 16; index < sizeof corrupt; index++)
        corrupt[index] = (uint8_t)(index * 37);
    check(image_decode(corrupt, sizeof corrupt, 0, 0, &image) == IMAGE_DECODE_BROKEN, "corrupt_png_broken", NULL);
    free(png);
    // A valid IHDR (3x2, 8-bit gray) over an IDAT that is not a zlib stream: the dimensions are
    // known, the pixels are not. HTML calls that image completely available, not broken: it fires
    // load with its natural size, and only decode() reports the bad data (#173: Turnstile's ci
    // image is such a file).
    static const uint8_t size_only[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
        0x00, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0xb8, 0x1f, 0x39, 0xc6, 0x00, 0x00, 0x00, 0x08, 0x49, 0x44, 0x41, 0x54, 0x01, 0xe0, 0x07,
        0x1f, 0x55, 0xaa, 0x12, 0x34, 0xaf, 0x8b, 0x68, 0xa5, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
    ImageDecodeStatus size_status = image_decode(size_only, sizeof size_only, 0, 0, &image);
    snprintf(detail, sizeof detail, "status %d natural %ux%u pixels %p", (int)size_status, image.natural_width, image.natural_height,
             (void *)image.pixels);
    check(size_status != IMAGE_DECODE_OK && size_status != IMAGE_DECODE_BROKEN && image.natural_width == 3 && image.natural_height == 2 &&
              !image.pixels,
          "undecodable_pixels_keep_their_size", detail);
    image_decoded_free(&image);
    // ICO (#177, favicon.ico): a 16x16 BMP entry and the 40x30 quad.png as a PNG entry. The
    // largest entry stands for the file, and a PNG entry decodes in full; an ICO of BMP entries
    // only keeps the entry's size (load fires, nothing painted).
    size_t quad_length;
    uint8_t *quad = load("quad.png", &quad_length);
    size_t ico_length = 6 + 2 * 16 + 48 + quad_length;
    uint8_t *ico = calloc(1, ico_length);
    ico[2] = 1;
    ico[4] = 2;
    uint8_t *entry = ico + 6;
    entry[0] = 16;
    entry[1] = 16;
    entry[8] = 48;
    entry[12] = 6 + 32;
    entry = ico + 6 + 16;
    entry[0] = 40;
    entry[1] = 30;
    entry[8] = (uint8_t)quad_length;
    entry[9] = (uint8_t)(quad_length >> 8);
    entry[12] = (uint8_t)(6 + 32 + 48);
    ico[6 + 32] = 40;  // the BMP entry's DIB header size
    memcpy(ico + 6 + 32 + 48, quad, quad_length);
    ImageDecodeStatus ico_status = image_decode(ico, ico_length, 0, 0, &image);
    detail[0] = 0;
    check(ico_status == IMAGE_DECODE_OK && image.natural_width == 40 && image.natural_height == 30 && pixel_is(&image, 5, 5, 255, 0, 0, 255, 1),
          "ico_png_entry_decodes", detail);
    image_decoded_free(&image);
    ico[4] = 1;  // only the BMP entry
    ico_status = image_decode(ico, ico_length, 0, 0, &image);
    snprintf(detail, sizeof detail, "status %d natural %ux%u", (int)ico_status, image.natural_width, image.natural_height);
    check(ico_status == IMAGE_DECODE_SIZE_ONLY && image.natural_width == 16 && image.natural_height == 16 && !image.pixels,
          "ico_bmp_entry_size_only", detail);
    image_decoded_free(&image);
    ico[4] = 0;
    check(image_decode(ico, ico_length, 0, 0, &image) == IMAGE_DECODE_BROKEN, "ico_without_entries_broken", NULL);
    free(ico);
    free(quad);
    check(image_decode((const uint8_t *)"", 0, 0, 0, &image) == IMAGE_DECODE_BROKEN, "empty_broken", NULL);
    check(image_decode((const uint8_t *)"<svg xmlns='http://www.w3.org/2000/svg'/>", 41, 0, 0, &image) == IMAGE_DECODE_UNSUPPORTED,
          "svg_unsupported", NULL);
    const uint8_t webp[16] = {'R', 'I', 'F', 'F', 8, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' '};
    const uint8_t avif[16] = {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f', 0, 0, 0, 0};
    check(image_decode(webp, 16, 0, 0, &image) == IMAGE_DECODE_UNSUPPORTED && image_needs_platform_decoder(webp, 16), "webp_to_platform",
          NULL);
    check(image_decode(avif, 16, 0, 0, &image) == IMAGE_DECODE_UNSUPPORTED && image_needs_platform_decoder(avif, 16), "avif_to_platform",
          NULL);
    // A BMP whose header claims 30000 x 30000: refused before any pixel is allocated.
    uint8_t *bmp = load("quad.bmp", &length);
    int32_t huge = 30000;
    memcpy(bmp + 18, &huge, 4);
    memcpy(bmp + 22, &huge, 4);
    check(image_decode(bmp, length, 0, 0, &image) == IMAGE_DECODE_TOO_LARGE, "oversized_refused", NULL);
    free(bmp);
}

static int chooses(const char *srcset, const char *src, float ratio, float width, const char *expected, float expected_density)
{
    size_t offset;
    size_t length;
    int from_srcset;
    float density;
    int found = image_choose_source(srcset, srcset ? strlen(srcset) : 0, src, src ? strlen(src) : 0, ratio, width, &offset, &length,
                                    &from_srcset, &density);
    if (!expected)
        return !found;
    const char *base = from_srcset ? srcset : src;
    int same = found && length == strlen(expected) && memcmp(base + offset, expected, length) == 0 && density > expected_density - 0.01f &&
               density < expected_density + 0.01f;
    if (!same)
        printf("  (chose %.*s density %.3f, wanted %s %.3f)\n", found ? (int)length : 4, found ? base + offset : "none", found ? density : 0,
               expected, expected_density);
    return same;
}

static void test_srcset(void)
{
    check(chooses("a.png 1x, b.png 2x", "s.png", 2, 400, "b.png", 2), "srcset_density_exact", NULL);
    check(chooses("a.png 1x, b.png 2x", "s.png", 1, 400, "a.png", 1), "srcset_density_low", NULL);
    check(chooses("a.png 1x, b.png 2x", NULL, 3, 400, "b.png", 2), "srcset_density_largest_when_none_enough", NULL);
    check(chooses("a.png 1.5x,b.png 3x", "s.png", 2.625f, 400, "b.png", 3), "srcset_phone_ratio", NULL);
    check(chooses("s.jpg 480w, m.jpg 800w, l.jpg 1200w", "x.jpg", 2.625f, 400, "l.jpg", 3), "srcset_width_descriptors_phone", NULL);
    check(chooses("s.jpg 480w, m.jpg 800w, l.jpg 1200w", "x.jpg", 1, 400, "s.jpg", 1.2f), "srcset_width_descriptors_1x", NULL);
    check(chooses("a.png 2x", "b.png", 1, 400, "b.png", 1), "src_is_the_1x_candidate", NULL);
    check(chooses(NULL, "  only.png ", 2, 400, "only.png", 1), "src_only_trimmed", NULL);
    check(chooses("data:image/png;base64,AAA= 2x, b.png 1x", NULL, 2, 400, "data:image/png;base64,AAA=", 2), "srcset_data_url_with_comma",
          NULL);
    check(chooses("a.png 2q, b.png 1x", NULL, 1, 400, "b.png", 1), "srcset_bad_descriptor_skipped", NULL);
    // A comma inside the URL is part of it; only a trailing one ends the candidate.
    check(chooses("a.png,b.png 2x", NULL, 1, 400, "a.png,b.png", 2), "srcset_comma_inside_url", NULL);
    check(chooses("a.png, b.png 2x", NULL, 1, 400, "a.png", 1), "srcset_trailing_comma_ends_candidate", NULL);
    check(chooses("", NULL, 1, 400, NULL, 0), "no_source", NULL);
    check(chooses(" , ,", "", 1, 400, NULL, 0), "only_commas_no_source", NULL);
}

// The y of the first TEXT item whose bytes are text, from a fresh layout at 400.
static float text_y(Document *document, const char *text)
{
    size_t length;
    char *list = layout_document(document, &metrics, 400, frame, &length);
    float y = -1;
    size_t at = 16;
    uint32_t count;
    memcpy(&count, list + 4, 4);
    for (uint32_t item = 0; item < count; item++) {
        uint32_t kind;
        memcpy(&kind, list + at, 4);
        if (kind == DISPLAY_TEXT) {
            uint32_t text_length;
            memcpy(&text_length, list + at + 24, 4);
            if (text_length == strlen(text) && memcmp(list + at + 28, text, text_length) == 0 && y < 0)
                memcpy(&y, list + at + 8, 4);
            at += 28 + ((text_length + 3u) & ~3u);
        } else if (kind == DISPLAY_LINK) {
            uint32_t href_length;
            memcpy(&href_length, list + at + 20, 4);
            at += 24 + ((href_length + 3u) & ~3u);
        } else {
            at += 28;
        }
    }
    arena_reset(frame);
    return y;
}

// Counts IMAGE items and the size of the first one.
static uint32_t image_items(Document *document, float *width, float *height)
{
    size_t length;
    char *list = layout_document(document, &metrics, 400, frame, &length);
    uint32_t count;
    memcpy(&count, list + 4, 4);
    uint32_t images = 0;
    size_t at = 16;
    for (uint32_t item = 0; item < count; item++) {
        uint32_t kind;
        memcpy(&kind, list + at, 4);
        if (kind == DISPLAY_IMAGE) {
            if (images == 0) {
                memcpy(width, list + at + 12, 4);
                memcpy(height, list + at + 16, 4);
            }
            images++;
        }
        if (kind == DISPLAY_TEXT) {
            uint32_t text_length;
            memcpy(&text_length, list + at + 24, 4);
            at += 28 + ((text_length + 3u) & ~3u);
        } else if (kind == DISPLAY_LINK) {
            uint32_t href_length;
            memcpy(&href_length, list + at + 20, 4);
            at += 24 + ((href_length + 3u) & ~3u);
        } else {
            at += 28;
        }
    }
    arena_reset(frame);
    return images;
}

// Boxes from one image-box pass, then the requests for this viewport.
static uint32_t request(Document *document, float top, float bottom, ImageRequest *requests, uint32_t capacity)
{
    image_collect(document, 400);
    float tops[64];
    float bottoms[64];
    layout_image_boxes(document, &metrics, 400, frame, tops, bottoms);
    arena_reset(frame);
    image_update_boxes(document, tops, bottoms, document->image_count);
    image_set_viewport(document, top, bottom);
    return image_requests(document, 400, requests, capacity);
}

static DecodedImage synthetic(uint32_t width, uint32_t height)
{
    DecodedImage image;
    image.width = width;
    image.height = height;
    image.natural_width = width;
    image.natural_height = height;
    image.pixels = calloc((size_t)width * height, 4);
    return image;
}

// Images are replaced boxes sized by CSS (owner, after m7): width/height from the cascade
// (attributes arrive there as presentational hints), the other side from the aspect ratio
// (natural, else the attributes'), max-width clamps. Layout width 400, line 384; the
// installed fixture is 40x30, so the natural ratio is 4:3.
static int first_image_size(const char *html, float *width, float *height)
{
    Document *document = html_parse(html, strlen(html));
    image_collect(document, 400);
    *width = 0;
    *height = 0;
    ImageRequest requests[4];
    uint32_t count = request(document, 0, 600, requests, 4);
    size_t length;
    uint8_t *png = load("quad.png", &length);  // natural 40x30
    if (count) {
        DecodedImage decoded;
        image_decode(png, length, 0, 0, &decoded);
        image_install(document, 0, &decoded);
    }
    free(png);
    uint32_t items = image_items(document, width, height);
    document_destroy(document);
    return items > 0;
}

static void test_css_sizing(void)
{
    float width;
    float height;
    // The height attribute is a height: 200px hint, so a CSS width alone stretches the image,
    // as in browsers; pages say height: auto to keep the ratio.
    int ok = first_image_size("<img src=a.png width=400 height=200 style='width:120px'>", &width, &height);
    check(ok && width == 120 && height == 200, "css_width_with_height_attribute_stretches", NULL);
    ok = first_image_size("<img src=a.png width=400 height=200 style='width:120px; height:auto'>", &width, &height);
    check(ok && width == 120 && height == 90, "css_width_height_auto_keeps_ratio", NULL);
    ok = first_image_size("<style>img { width: 50%; height: auto }</style><img src=a.png width=400 height=200>", &width, &height);
    check(ok && width == 192 && height == 144, "css_percent_width_of_the_line", NULL);
    ok = first_image_size("<style>img { max-width: 100px; height: auto }</style><img src=a.png width=400 height=200>", &width, &height);
    check(ok && width == 100 && height == 75, "css_max_width_clamps", NULL);
    ok = first_image_size("<img src=a.png width=100 height=50 style='height:20px'>", &width, &height);
    check(ok && width == 100 && height == 20, "css_both_sides_win", NULL);
    ok = first_image_size("<img src=a.png style='width:80px'>", &width, &height);
    check(ok && width == 80 && height == 60, "css_width_with_natural_ratio_only", NULL);
    ok = first_image_size("<img src=a.png>", &width, &height);
    check(ok && width == 40 && height == 30, "no_css_natural_size", NULL);
    // CSS 2.1 10.4: both sides auto, the limits keep the ratio where they can.
    ok = first_image_size("<img src=a.png style='min-width:80px'>", &width, &height);
    check(ok && width == 80 && height == 60, "min_width_scales_up_with_ratio", NULL);
    ok = first_image_size("<img src=a.png style='max-height:15px'>", &width, &height);
    check(ok && width == 20 && height == 15, "max_height_scales_down_with_ratio", NULL);
    ok = first_image_size("<img src=a.png style='min-width:80px; max-height:40px'>", &width, &height);
    check(ok && width == 80 && height == 40, "min_width_and_max_height_both_win", NULL);
    ok = first_image_size("<img src=a.png style='width:100px; height:100px; box-sizing:border-box; padding:10px'>", &width, &height);
    check(ok && width == 80 && height == 80, "border_box_content_size", NULL);
}

static void test_reservation(void)
{
    const char *html = "<p>before</p><img src=a.png width=100 height=50><p>after</p><img src=b.png alt=logo><p>end</p>";
    Document *document = html_parse(html, strlen(html));
    image_collect(document, 400);
    float after_before = text_y(document, "after");
    float end_before = text_y(document, "end");
    float width = 0;
    float height = 0;
    check(image_items(document, &width, &height) == 0 && end_before > after_before, "reserved_box_before_pixels", NULL);
    ImageRequest requests[8];
    uint32_t count = request(document, 0, 600, requests, 8);
    check(count == 2 && requests[0].max_width == 100 && requests[0].max_height == 50 && requests[1].max_width == 400 &&
              requests[1].max_height == 0,
          "requests_carry_decode_bounds", NULL);
    size_t length;
    uint8_t *png = load("quad.png", &length);
    DecodedImage decoded;
    image_decode(png, length, requests[0].max_width, requests[0].max_height, &decoded);
    check(image_install(document, 0, &decoded) == 1 && decoded.pixels == NULL, "install_takes_pixels", NULL);
    check(text_y(document, "after") == after_before, "no_jump_when_sized_image_arrives", NULL);
    check(image_items(document, &width, &height) == 1 && width == 100 && height == 50, "image_item_at_attribute_size", NULL);
    // The unsized one jumps (it has to): alt box first, the natural 40x30 after.
    image_decode(png, length, requests[1].max_width, requests[1].max_height, &decoded);
    image_install(document, 1, &decoded);
    check(image_items(document, &width, &height) == 2 && text_y(document, "end") != end_before, "unsized_image_takes_natural_size", NULL);
    check(image_install(document, 1, &decoded) == 0, "second_install_refused", NULL);
    free(png);
    // Broken: the alt text again.
    const char *broken_html = "<img src=x.png alt=gone width=10 height=10>";
    Document *broken = html_parse(broken_html, strlen(broken_html));
    request(broken, 0, 600, requests, 8);
    image_mark_broken(broken, 0);
    check(image_items(broken, &width, &height) == 0 && text_y(broken, "gone") > 0, "broken_shows_alt_box", NULL);
    document_destroy(broken);
    document_destroy(document);
}

static void test_lazy_and_cap(void)
{
    // Image 0 at the top, images 1..3 under 200 line breaks (~3840 px down).
    char html[8192];
    size_t length = (size_t)snprintf(html, sizeof html, "<img src=0.png width=10 height=10>");
    for (int line = 0; line < 200; line++)
        length += (size_t)snprintf(html + length, sizeof html - length, "<br>");
    length += (size_t)snprintf(html + length, sizeof html - length,
                               "<img src=1.png width=10 height=10><br><img src=2.png width=10 height=10><br><img src=3.png width=10 height=10>");
    Document *document = html_parse(html, length);
    image_set_decoded_cap(document, 600 * 1024);
    ImageRequest requests[8];
    uint32_t count = request(document, 0, 600, requests, 8);
    check(count == 1 && requests[0].index == 0, "lazy_only_near_images_requested", NULL);
    count = request(document, 0, 600, requests, 8);
    check(count == 0, "loading_not_requested_twice", NULL);
    count = request(document, 3500, 4100, requests, 8);
    check(count == 3, "scrolling_near_requests_the_rest", NULL);
    // Back at the top: 1..3 are far now. Sizes 300^2, 200^2, 100^2, 250^2 px x 4 bytes.
    image_set_viewport(document, 0, 600);
    DecodedImage decoded = synthetic(300, 300);
    image_install(document, 0, &decoded);
    decoded = synthetic(200, 200);
    image_install(document, 1, &decoded);
    decoded = synthetic(100, 100);
    image_install(document, 2, &decoded);
    check(document->decoded_bytes == (300 * 300 + 200 * 200 + 100 * 100) * 4 && document->evicted_count == 0, "under_cap_nothing_evicted",
          NULL);
    decoded = synthetic(250, 250);
    image_install(document, 3, &decoded);
    uint32_t evicted[8];
    uint32_t evicted_count = image_take_evicted(document, evicted, 8);
    snprintf(detail, sizeof detail, "evicted %u: %u %u, bytes %zu", evicted_count, evicted_count > 0 ? evicted[0] : 99,
             evicted_count > 1 ? evicted[1] : 99, document->decoded_bytes);
    // 810000 bytes against a 614400 cap. Largest off-screen first (1, then 2), stopping once
    // under; 0 is on screen and 3 was just installed, so neither is a candidate.
    check(evicted_count == 2 && evicted[0] == 1 && evicted[1] == 2, "evicts_largest_offscreen_first", detail);
    check(document->images[0].state == IMAGE_DECODED && document->images[3].state == IMAGE_DECODED &&
              document->images[1].state == IMAGE_EVICTED && document->images[1].pixels == NULL &&
              document->decoded_bytes == (300 * 300 + 250 * 250) * 4,
          "eviction_frees_pixels_and_accounting", NULL);
    check(image_take_evicted(document, evicted, 8) == 0, "evicted_taken_once", NULL);
    image_uploaded(document, 0);
    check(document->images[0].state == IMAGE_UPLOADED && document->images[0].pixels == NULL &&
              document->decoded_bytes == (300 * 300 + 250 * 250) * 4,
          "upload_frees_c_copy_keeps_accounting", NULL);
    count = request(document, 3500, 4100, requests, 8);
    check(count == 2 && requests[0].index == 1 && requests[1].index == 2, "evicted_rerequested_when_near", NULL);
    uint32_t generation = document->images[1].generation;
    decoded = synthetic(10, 10);
    image_install(document, 1, &decoded);
    check(document->images[1].generation != generation, "generation_bumps_on_install", NULL);
    // Destroy with pixels still held (images 1, 3): LeakSanitizer checks they go.
    document_destroy(document);
}

static void test_cancellation(void)
{
    JsProcess *process = js_process_create();
    JsTab *tab = js_tab_create(process);
    const char *page_a = "<img src=a.png width=20 height=20>";
    js_tab_navigate(tab, html_parse(page_a, strlen(page_a)), "a");
    uint32_t serial_a = js_tab_page_serial(tab);
    ImageRequest requests[4];
    uint32_t count = js_tab_image_requests(tab, &metrics, frame, 400, 0, 600, requests, 4);
    arena_reset(frame);
    check(count == 1, "seam_requests", NULL);
    js_tab_take_dirty(tab);
    const char *page_b = "<img src=b.png width=20 height=20>";
    js_tab_navigate(tab, html_parse(page_b, strlen(page_b)), "b");
    check(js_tab_page_serial(tab) != serial_a, "serial_changes_on_navigation", NULL);
    DecodedImage early = synthetic(20, 20);
    check(js_tab_image_install(tab, js_tab_page_serial(tab), 0, &early) == 0 && early.pixels == NULL, "install_without_request_freed", NULL);
    // Page B's image 0 is LOADING when page A's decode for its own index 0 lands: only the
    // serial tells them apart.
    count = js_tab_image_requests(tab, &metrics, frame, 400, 0, 600, requests, 4);
    arena_reset(frame);
    DecodedImage late = synthetic(20, 20);
    check(count == 1 && js_tab_image_install(tab, serial_a, 0, &late) == 0 && late.pixels == NULL &&
              js_tab_document(tab)->images[0].state == IMAGE_LOADING,
          "late_decode_for_old_page_freed", NULL);
    DecodedImage good = synthetic(20, 20);
    js_tab_take_dirty(tab);
    check(js_tab_image_install(tab, js_tab_page_serial(tab), 0, &good) == 1 && js_tab_take_dirty(tab), "install_marks_dirty", NULL);
    check(js_tab_image_install_platform(tab, serial_a, 0, 10, 10, 10, 10) == 0, "platform_install_old_serial_refused", NULL);
    // Tab closed with a decoded image held: freed with the page (LeakSanitizer).
    js_tab_destroy(tab);
    js_process_destroy(process);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_font_metrics(&metrics);
    frame = arena_create(64 * 1024);
    test_formats();
    test_srcset();
    test_reservation();
    test_css_sizing();
    test_lazy_and_cap();
    test_cancellation();
    arena_destroy(frame);
    return check_summary("images");
}
