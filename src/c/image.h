// Images: decoding (stb_image for PNG/JPEG/GIF/BMP; WebP and AVIF go to the platform's
// decoder in the shell), the page's image table, srcset choice, lazy-load requests and the
// decoded-bytes cap with eviction.
//
// Lifetimes:
//   DecodedImage  decode output, made on a network thread by image_decode (pure: touches
//                 no page). Owned by whoever holds it until image_install takes it into a
//                 page, or image_decoded_free drops it (the page went away meanwhile).
//   PageImage     one per <img>, page lifetime, in the page arena like the DOM. Its pixel
//                 buffer is the one page-lifetime allocation NOT in the arena: an arena block
//                 is never given back before the page dies, so evicting an image there would
//                 cap nothing. Pixels are malloc'd per image (big blocks are mmap'd by libc,
//                 so free really returns them) and image_table_free drops every one of them
//                 when the document dies, in one call from document_destroy.
//
// Once the shell has made its Bitmap from the pixels (image_uploaded), C frees its copy and
// keeps only the accounting: one decoded copy per image, never two.
#ifndef BROWSER_IMAGE_H
#define BROWSER_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

// Default cap on decoded bytes a page may hold (pixels in C plus the shell's bitmaps).
#define IMAGE_DEFAULT_DECODED_CAP ((size_t)64 << 20)
// Files claiming more pixels than this are refused before decoding: a decode holds the full
// image (stb cannot downsample while decoding) and 32 M pixels is already 128 MB.
#define IMAGE_MAXIMUM_PIXELS (32u * 1024u * 1024u)

typedef enum ImageDecodeStatus {
    IMAGE_DECODE_OK = 0,
    IMAGE_DECODE_UNSUPPORTED = 1,  // WebP/AVIF/anything stb does not take: try the platform decoder
    IMAGE_DECODE_BROKEN = 2,       // a format we know, but corrupt or truncated
    IMAGE_DECODE_TOO_LARGE = 3,    // over IMAGE_MAXIMUM_PIXELS
    IMAGE_DECODE_OUT_OF_MEMORY = 4,
    // The header gave the dimensions (natural_* set) but the pixel data does not decode (pixels
    // NULL). HTML counts that image completely available, not broken: load fires with the
    // natural size, and only decode() reports the bad data.
    IMAGE_DECODE_SIZE_ONLY = 5,
} ImageDecodeStatus;

typedef struct DecodedImage {
    uint32_t width;           // pixels after downsampling
    uint32_t height;
    uint32_t natural_width;   // the file's own size
    uint32_t natural_height;
    uint8_t *pixels;          // RGBA, premultiplied alpha (what an Android ARGB_8888 Bitmap holds), malloc'd
} DecodedImage;

// Decodes bytes, downsampled (box filter) to fit max_width x max_height when it is larger
// (0 = no bound on that side), never upscaled. Any thread.
ImageDecodeStatus image_decode(const uint8_t *bytes, size_t length, uint32_t max_width, uint32_t max_height, DecodedImage *output);
void image_decoded_free(DecodedImage *image);
// 1 for WebP or AVIF signatures: formats only the platform decoder handles.
int image_needs_platform_decoder(const uint8_t *bytes, size_t length);

typedef enum ImageState {
    IMAGE_IDLE = 0,    // not asked for yet (or lazily waiting below the viewport)
    IMAGE_LOADING,     // handed to the shell in a request
    IMAGE_DECODED,     // pixels here, the shell has not made its bitmap yet
    IMAGE_UPLOADED,    // the shell's bitmap holds the pixels
    IMAGE_EVICTED,     // dropped for the cap; re-requested when it comes near the viewport
    IMAGE_BROKEN,      // no usable source, fetch failed, or not even the dimensions decode: the alt box
    IMAGE_UNDECODABLE, // dimensions known, pixels not (IMAGE_DECODE_SIZE_ONLY): sized, loaded, never painted
} ImageState;

typedef struct PageImage {
    uint32_t node;              // the <img>
    uint32_t source_offset;     // the chosen candidate URL (raw, unresolved) in Document.strings
    uint32_t source_length;
    float source_density;       // its density (1 for src or "1x"); natural CSS size = pixels / density
    uint8_t state;              // ImageState
    uint8_t unrendered;         // asked for by script while detached (new Image().src): loads unseen
    uint8_t background;         // a CSS background-image of node (no load/error events, no alt box)
    uint32_t generation;        // bumps whenever the pixels change hands or go: the shell's bitmap key
    uint32_t natural_width;     // CSS px, 0 until decoded
    uint32_t natural_height;
    uint32_t pixel_width;       // of the decoded pixels / the shell's bitmap
    uint32_t pixel_height;
    uint8_t *pixels;            // IMAGE_DECODED only (malloc'd, see the top of this file)
    size_t decoded_bytes;       // counted while DECODED or UPLOADED
    float box_top;              // CSS px from the last image_update_boxes; box_bottom < box_top: never laid out
    float box_bottom;
} PageImage;

typedef struct ImageRequest {
    uint32_t index;
    uint32_t source_offset;     // into Document.strings
    uint32_t source_length;
    uint32_t max_width;         // device px to decode to at most, 0 = unbounded
    uint32_t max_height;
} ImageRequest;

// Settings from the shell: device pixel ratio (CSS px -> device px) and the cap.
void image_set_device_pixel_ratio(Document *document, float ratio);
void image_set_decoded_cap(Document *document, size_t cap);

// Makes a PageImage for every <img> in the document that has none yet, choosing its
// source from srcset/src for the device pixel ratio and layout width (CSS px). An <img>
// with no usable source is IMAGE_BROKEN at once. Idempotent; cheap when nothing is new.
void image_collect(Document *document, float layout_width);

// The candidate srcset (+ src) picks: writes its offset/length into the attribute bytes
// and its density. Width descriptors ("480w") count as width / layout_width. Returns 0
// when there is no candidate. Exposed for the tests.
int image_choose_source(const char *srcset, size_t srcset_length, const char *src, size_t src_length, float device_pixel_ratio,
                        float layout_width, size_t *offset, size_t *length, int *from_srcset, float *density);

// The image for an <img> node, or NULL.
PageImage *image_for_node(const Document *document, uint32_t node);
// The background-image of an element, or NULL (made by image_collect_backgrounds).
PageImage *image_for_background(const Document *document, uint32_t node);
// Makes or updates a PageImage for every element whose last computed style has a
// background-image: a changed URL sends its entry back to IDLE with the new source.
// Returns 0 when out of memory.
int image_collect_backgrounds(Document *document);
// A detached <img> script gave a source (new Image(); img.src = ...): collected now and
// requested whatever the viewport, so its load event fires as in a browser. 0 when node is
// not an <img> or memory ran out.
int image_collect_detached(Document *document, uint32_t node, float layout_width);
// Script changed an <img>'s src or srcset: the source is chosen again and the image goes
// back to IDLE (pixels dropped, the shell's bitmap queued as evicted), so it is fetched
// anew and fires load/error again. A missing source makes it BROKEN.
void image_source_changed(Document *document, uint32_t node, float layout_width);
uint32_t image_index(const Document *document, const PageImage *image);

// The CSS size an <img> draws at: width/height attributes first (one of them plus the
// natural aspect ratio fills the other), then the natural size; scaled down to fit
// available_width. Returns 0 when the size is not known yet (no attributes, not decoded).
int image_css_size(const Document *document, uint32_t node, float available_width, float *width, float *height);

// Records where every image's box is (CSS px), from a layout pass: tops and bottoms are
// indexed like Document.images. Used for lazy loading and for picking eviction victims.
void image_update_boxes(Document *document, const float *tops, const float *bottoms, uint32_t count);

// The viewport (CSS px) the user sees now. Images within two viewport heights of it are
// requested; images outside one viewport height of it may be evicted.
void image_set_viewport(Document *document, float top, float bottom);

// Images to fetch now: IDLE or EVICTED ones whose box is within two viewport heights of
// the viewport (or never laid out but sized: those load too), moved to LOADING. Writes up
// to capacity; returns how many were written.
uint32_t image_requests(Document *document, float layout_width, ImageRequest *output, uint32_t capacity);

// A decode for image index arrived. Takes ownership of decoded (frees it when the image is
// no longer LOADING: a stale or cancelled request). Then enforces the cap. Returns 1 when
// installed. A decode with no pixels but a natural size (IMAGE_DECODE_SIZE_ONLY) installs as
// IMAGE_UNDECODABLE, which still counts as loaded.
int image_install(Document *document, uint32_t index, DecodedImage *decoded);
// The shell decoded it itself (WebP/AVIF) and holds the bitmap: only the accounting comes
// here. natural_* are the file's pixels. Returns 1 when installed.
int image_install_platform(Document *document, uint32_t index, uint32_t pixel_width, uint32_t pixel_height, uint32_t natural_width,
                           uint32_t natural_height);
void image_mark_broken(Document *document, uint32_t index);
// The shell made its bitmap from image->pixels: C's copy goes.
void image_uploaded(Document *document, uint32_t index);
// Indices evicted since the last call (the shell drops those bitmaps). Returns the count
// written (up to capacity); the rest stay queued.
uint32_t image_take_evicted(Document *document, uint32_t *output, uint32_t capacity);

// Every pixel buffer goes; called by document_destroy before the arena.
void image_table_free(Document *document);

#endif
