// macOS toolchain probe: one window, text drawn by CoreText into pixels we own and blitted,
// key/mouse/scroll events, and one HTTPS fetch through the OS stack. Built on Linux by
// scripts/build-macos.sh with zig cc; nothing here has run on a Mac yet.
//
// Why it looks like this:
//
//   zig ships libSystem.tbd and the libc headers for macOS and nothing else: no AppKit,
//   CoreText, CoreGraphics or Foundation headers or link stubs, and the Apple SDK's licence
//   keeps it off this machine. So the executable links libSystem only, and everything above
//   it is reached at run time: dlopen the framework, dlsym its C functions and constants,
//   look classes up by name, and send Objective-C messages through objc_msgSend cast to the
//   exact C prototype of each method.
//
//   Every declaration below is ours, written from Apple's documented signatures, and covers
//   only what this file calls. A wrong prototype is not a compile error here; it is a crash or
//   a garbage value on the Mac. The ABI traps are named where they bite: BOOL is bool on arm64
//   and signed char on x86_64; a method returning a struct larger than 16 bytes (NSRect) goes
//   through objc_msgSend_stret on x86_64 and plain objc_msgSend on arm64 (arm64 has no _stret);
//   CGFloat is double; NSInteger is long.
//
//   No block is ever created. NSURLSession is driven by a delegate class built at run time, and
//   the one block AppKit hands us (the completion handler of didReceiveResponse) is called
//   through the documented, stable block layout.
//
// Threads:
//   main thread              AppKit, the event loop, rendering, the blit.
//   NSURLSession's queue     the fetch callbacks (a background serial queue the session owns).
//                            They write the Fetch struct (atomics for what the main thread
//                            polls) and wake the main loop with an application-defined NSEvent,
//                            which postEvent:atStart: accepts from any thread.
//
// Lifetimes (one owner each, as in the core):
//   process   library handles, function pointers, our classes, the font metrics table.
//   window    Surface: the BGRA pixels, the CoreGraphics context over them, the glyph mask
//             scratch, the fonts at the current backing scale. Rebuilt on resize / scale change.
//   fetch     the Fetch struct: one per process here.
//   frame     nothing allocated by us; the CGImage + data provider wrapping the pixels for the
//             blit are created and released inside drawRect:.
//
// Usage:
//   browser-probe                       the window, and a fetch of https://example.com/
//   browser-probe --self-check          compare every message cast with the runtime, print, exit
//   browser-probe --fetch-only [url]    no AppKit at all: fetch, print one line, exit 0 on 2xx

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- Objective-C runtime and Foundation/AppKit scalar types (ours, no SDK) ----

typedef struct objc_object *id;
typedef struct objc_class *Class;
typedef struct objc_selector *SEL;
typedef void (*IMP)(void);
typedef struct objc_method *Method;

#if defined(__aarch64__)
typedef bool BOOL;
#define BOOL_ENCODING "B"
#elif defined(__x86_64__)
typedef signed char BOOL;
#define BOOL_ENCODING "c"
#else
#error "macOS probe: arm64 or x86_64 only"
#endif
#define YES ((BOOL)1)
#define NO ((BOOL)0)

typedef long NSInteger;
typedef unsigned long NSUInteger;
typedef double CGFloat;

typedef struct CGPoint {
    CGFloat x;
    CGFloat y;
} CGPoint;

typedef struct CGSize {
    CGFloat width;
    CGFloat height;
} CGSize;

// NSRect is CGRect on 64-bit. 32 bytes: returned in memory on x86_64 (hence _stret), in d0-d3
// on arm64 (a homogeneous floating-point aggregate).
typedef struct CGRect {
    CGPoint origin;
    CGSize size;
} CGRect;

#define CGRECT_ENCODING "{CGRect={CGPoint=dd}{CGSize=dd}}"

// AppKit / Foundation constants used below (values from Apple's headers' documented enums).
enum {
    APPLICATION_ACTIVATION_POLICY_REGULAR = 0,
    WINDOW_STYLE_TITLED = 1 << 0,
    WINDOW_STYLE_CLOSABLE = 1 << 1,
    WINDOW_STYLE_MINIATURIZABLE = 1 << 2,
    WINDOW_STYLE_RESIZABLE = 1 << 3,
    BACKING_STORE_BUFFERED = 2,
    TERMINATE_CANCEL = 0,
    URL_SESSION_RESPONSE_ALLOW = 1,
};

enum {
    EVENT_LEFT_MOUSE_DOWN = 1,
    EVENT_LEFT_MOUSE_UP = 2,
    EVENT_RIGHT_MOUSE_DOWN = 3,
    EVENT_RIGHT_MOUSE_UP = 4,
    EVENT_MOUSE_MOVED = 5,
    EVENT_LEFT_MOUSE_DRAGGED = 6,
    EVENT_RIGHT_MOUSE_DRAGGED = 7,
    EVENT_KEY_DOWN = 10,
    EVENT_KEY_UP = 11,
    EVENT_FLAGS_CHANGED = 12,
    EVENT_APPLICATION_DEFINED = 15,
    EVENT_SCROLL_WHEEL = 22,
};

#define EVENT_MODIFIER_COMMAND (1ul << 20)
#define KEY_CODE_DELETE 51

// ---- CoreFoundation / CoreGraphics / CoreText types (ours, opaque pointers) ----

typedef const void *CFTypeRef;
typedef const struct __CFAllocator *CFAllocatorRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFDictionary *CFDictionaryRef;
typedef const struct __CFAttributedString *CFAttributedStringRef;
typedef const struct __CFBoolean *CFBooleanRef;
typedef long CFIndex;
typedef uint32_t CFStringEncoding;
typedef uint16_t UniChar;

typedef struct CFRange {
    CFIndex location;
    CFIndex length;
} CFRange;

typedef struct CGContext *CGContextRef;
typedef struct CGColorSpace *CGColorSpaceRef;
typedef struct CGImage *CGImageRef;
typedef struct CGDataProvider *CGDataProviderRef;
typedef uint16_t CGGlyph;
typedef void (*CGDataProviderReleaseDataCallback)(void *info, const void *data, size_t size);

typedef const struct __CTFont *CTFontRef;
typedef const struct __CTLine *CTLineRef;

#define STRING_ENCODING_UTF8 0x08000100u
// kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little: bytes B, G, R, A in memory,
// the same pixel the core's renderer (raster.h) and a Win32 DIB use.
#define BITMAP_BGRA_PREMULTIPLIED (2u | (2u << 12))
#define BITMAP_ALPHA_NONE 0u
#define INTERPOLATION_NONE 1
#define RENDERING_INTENT_DEFAULT 0
#define FONT_UI_SYSTEM 2u
#define FONT_UI_USER_FIXED_PITCH 1u
#define FONT_ORIENTATION_DEFAULT 0u
#define FONT_BOLD_TRAIT (1u << 1)

// ---- Function pointers, loaded by dlsym (process lifetime) ----
//
// One list per library: the X macro declares the pointer and, in load_libraries, loads it, so
// a name and its prototype are written once. Names are Apple's, so a reader can look them up.

#define OBJC_FUNCTIONS(X)                                                                  \
    X(Class, objc_getClass, (const char *name))                                            \
    X(SEL, sel_registerName, (const char *name))                                           \
    X(Class, objc_allocateClassPair, (Class superclass, const char *name, size_t extra))    \
    X(void, objc_registerClassPair, (Class class_pair))                                    \
    X(BOOL, class_addMethod, (Class target, SEL name, IMP implementation, const char *types)) \
    X(void *, objc_autoreleasePoolPush, (void))                                            \
    X(void, objc_autoreleasePoolPop, (void *pool))                                         \
    X(Method, class_getInstanceMethod, (Class target, SEL name))                           \
    X(Method, class_getClassMethod, (Class target, SEL name))                              \
    X(const char *, method_getTypeEncoding, (Method method))

#define COREFOUNDATION_FUNCTIONS(X)                                                                    \
    X(void, CFRelease, (CFTypeRef object))                                                             \
    X(CFStringRef, CFStringCreateWithCString, (CFAllocatorRef allocator, const char *text, CFStringEncoding encoding)) \
    X(CFStringRef, CFStringCreateWithCharacters, (CFAllocatorRef allocator, const UniChar *characters, CFIndex count)) \
    X(CFDictionaryRef, CFDictionaryCreate,                                                             \
      (CFAllocatorRef allocator, const void **keys, const void **values, CFIndex count,                \
       const void *key_callbacks, const void *value_callbacks))                                        \
    X(CFAttributedStringRef, CFAttributedStringCreate,                                                 \
      (CFAllocatorRef allocator, CFStringRef text, CFDictionaryRef attributes))

#define COREGRAPHICS_FUNCTIONS(X)                                                                       \
    X(CGColorSpaceRef, CGColorSpaceCreateWithName, (CFStringRef name))                                  \
    X(CGColorSpaceRef, CGColorSpaceCreateDeviceGray, (void))                                            \
    X(void, CGColorSpaceRelease, (CGColorSpaceRef space))                                               \
    X(CGContextRef, CGBitmapContextCreate,                                                              \
      (void *data, size_t width, size_t height, size_t bits_per_component, size_t bytes_per_row,        \
       CGColorSpaceRef space, uint32_t bitmap_info))                                                    \
    X(void, CGContextRelease, (CGContextRef context))                                                   \
    X(void, CGContextSetRGBFillColor, (CGContextRef context, CGFloat red, CGFloat green, CGFloat blue, CGFloat alpha)) \
    X(void, CGContextSetGrayFillColor, (CGContextRef context, CGFloat gray, CGFloat alpha))             \
    X(void, CGContextSetTextPosition, (CGContextRef context, CGFloat x, CGFloat y))                     \
    X(void, CGContextSetShouldSmoothFonts, (CGContextRef context, bool value))                          \
    X(void, CGContextSetAllowsFontSubpixelPositioning, (CGContextRef context, bool value))              \
    X(void, CGContextSetShouldSubpixelPositionFonts, (CGContextRef context, bool value))                \
    X(void, CGContextSetShouldSubpixelQuantizeFonts, (CGContextRef context, bool value))                \
    X(void, CGContextSetInterpolationQuality, (CGContextRef context, int32_t quality))                  \
    X(void, CGContextDrawImage, (CGContextRef context, CGRect rect, CGImageRef image))                  \
    X(CGDataProviderRef, CGDataProviderCreateWithData,                                                  \
      (void *info, const void *data, size_t size, CGDataProviderReleaseDataCallback release))           \
    X(void, CGDataProviderRelease, (CGDataProviderRef provider))                                        \
    X(CGImageRef, CGImageCreate,                                                                        \
      (size_t width, size_t height, size_t bits_per_component, size_t bits_per_pixel, size_t bytes_per_row, \
       CGColorSpaceRef space, uint32_t bitmap_info, CGDataProviderRef provider, const CGFloat *decode,  \
       bool should_interpolate, int32_t intent))                                                        \
    X(void, CGImageRelease, (CGImageRef image))

#define CORETEXT_FUNCTIONS(X)                                                                           \
    X(CTFontRef, CTFontCreateUIFontForLanguage, (uint32_t type, CGFloat size, CFStringRef language))    \
    X(CTFontRef, CTFontCreateCopyWithSymbolicTraits,                                                    \
      (CTFontRef font, CGFloat size, const void *matrix, uint32_t trait_value, uint32_t trait_mask))    \
    X(CTFontRef, CTFontCreateForString, (CTFontRef current, CFStringRef text, CFRange range))           \
    X(bool, CTFontGetGlyphsForCharacters, (CTFontRef font, const UniChar *characters, CGGlyph *glyphs, CFIndex count)) \
    X(double, CTFontGetAdvancesForGlyphs,                                                               \
      (CTFontRef font, uint32_t orientation, const CGGlyph *glyphs, CGSize *advances, CFIndex count))   \
    X(CGRect, CTFontGetBoundingRectsForGlyphs,                                                          \
      (CTFontRef font, uint32_t orientation, const CGGlyph *glyphs, CGRect *rects, CFIndex count))      \
    X(void, CTFontDrawGlyphs, (CTFontRef font, const CGGlyph *glyphs, const CGPoint *positions, size_t count, CGContextRef context)) \
    X(CGFloat, CTFontGetAscent, (CTFontRef font))                                                       \
    X(CGFloat, CTFontGetDescent, (CTFontRef font))                                                      \
    X(CTLineRef, CTLineCreateWithAttributedString, (CFAttributedStringRef text))                        \
    X(void, CTLineDraw, (CTLineRef line, CGContextRef context))

#define DECLARE_FUNCTION(ReturnType, name, parameters) static ReturnType(*name) parameters;
OBJC_FUNCTIONS(DECLARE_FUNCTION)
COREFOUNDATION_FUNCTIONS(DECLARE_FUNCTION)
COREGRAPHICS_FUNCTIONS(DECLARE_FUNCTION)
CORETEXT_FUNCTIONS(DECLARE_FUNCTION)

// objc_msgSend has no prototype of its own: every call site casts it to the method's real C
// signature, receiver and selector first. Calling it as variadic would be wrong on arm64,
// where variadic arguments go on the stack and fixed ones in registers.
static void (*objc_msgSend)(void);
#if defined(__x86_64__)
static void (*objc_msgSend_stret)(void);
#endif
#define MSG(ReturnType, ...) ((ReturnType(*)(__VA_ARGS__))objc_msgSend)

// Constants are data symbols: dlsym gives the variable's address.
static CFStringRef NSDefaultRunLoopMode;
static CFStringRef kCTFontAttributeName;
static CFStringRef kCTForegroundColorFromContextAttributeName;
static CFStringRef kCGColorSpaceSRGB;
static CFBooleanRef kCFBooleanTrue;
static const void *kCFTypeDictionaryKeyCallBacks;    // address of the callbacks struct
static const void *kCFTypeDictionaryValueCallBacks;  // address of the callbacks struct

// The block layout of the Block ABI (clang's Block-ABI-Apple.rst): enough to call a block we
// are handed. We never build one.
typedef struct BlockLiteral {
    void *isa;
    int flags;
    int reserved;
    void (*invoke)(void);
    void *descriptor;
} BlockLiteral;

// ---- State ----

enum {
    FETCH_IDLE,
    FETCH_CONNECTING,
    FETCH_RECEIVING,
    FETCH_DONE,
    FETCH_FAILED,
};

// One fetch. The session's queue writes; the main thread reads. Strings are written before
// the phase that makes them visible is stored (release) and read after it is loaded (acquire).
typedef struct Fetch {
    _Atomic int phase;
    _Atomic long status;
    _Atomic long long bytes;
    double started_ms;
    double finished_ms;   // before DONE / FAILED
    char url[512];
    char mime_type[64];   // before RECEIVING
    char protocol[32];    // before DONE: metrics arrive before completion
    unsigned tls_version; // before DONE; 0 when the OS does not report it (older macOS)
    char error[256];      // before FAILED
    bool gui;             // true: wake the event loop; false: signal `finished`
    pthread_mutex_t mutex;
    pthread_cond_t finished;
} Fetch;

#define MASK_SIZE 256

// Window lifetime: everything here dies or is rebuilt with the window's pixel size and scale.
typedef struct Surface {
    uint32_t *pixels;           // 0xAARRGGBB premultiplied, top row first
    int32_t width;              // device pixels
    int32_t height;
    int32_t stride;             // pixels per row
    CGContextRef text_context;  // CoreGraphics over `pixels`, so CTLineDraw writes our memory
    double scale;               // backing scale the fonts were made for
    CTFontRef font;             // system UI font, 13 pt at `scale`
    CTFontRef fallback_font;    // the last font CoreText found for a code point `font` lacks
    unsigned long fallback_searches;
    CGFloat ascent;
    CGFloat descent;
    CGContextRef mask_context;  // 8-bit gray over `mask`: one glyph's coverage at a time
    uint8_t mask[MASK_SIZE * MASK_SIZE];
} Surface;

// What the glyph source hands the blender; same shape as raster.h's RasterGlyph so the real
// skin's glyph callback is this function with another name.
typedef struct GlyphMask {
    const uint8_t *coverage;
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t left;   // pen's whole-pixel x to the mask's first column
    int32_t top;    // baseline row to the mask's first row (negative: above it)
    float advance;  // device px
} GlyphMask;

typedef struct Input {
    char last_event[160];
    double mouse_x;  // points from the view's top-left
    double mouse_y;
    double click_x;
    double click_y;
    long click_count;
    long click_button;
    bool clicked;
    double scroll_delta_y;
    bool scroll_precise;
    double scroll_offset;  // points the scrolling block has moved up
    char typed[256];       // UTF-8
} Input;

// The core's font metrics table (PageView.measureFontMetrics on Android): 4 faces x 768 code
// points of advances in em, measured once per process.
#define FONT_TABLE_SIZE 768
typedef struct FontTable {
    float advances[4 * FONT_TABLE_SIZE];
    int unmapped[4];
    bool face_missing[4];
    double build_ms;
} FontTable;

typedef struct Probe {
    id application;
    id window;
    id view;
    bool running;
    Surface surface;
    Input input;
    FontTable font_table;
    double render_ms;  // previous frame's, shown on the next one
    double blit_ms;
    unsigned long frame_count;
    char os_version[128];
} Probe;

static Probe probe;
static Fetch fetch;

// ---- Small helpers (each used from several places) ----

static double now_ms(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1e6;
}

static SEL sel(const char *name) {
    return sel_registerName(name);
}

static id class_named(const char *name) {
    return (id)objc_getClass(name);
}

// Autoreleased; valid until the enclosing pool pops.
static id nsstring(const char *text) {
    return MSG(id, id, SEL, const char *)(class_named("NSString"), sel("stringWithUTF8String:"), text);
}

static void copy_nsstring(char *destination, size_t size, id string) {
    destination[0] = 0;
    if (string == NULL) {
        return;
    }
    const char *text = MSG(const char *, id, SEL)(string, sel("UTF8String"));
    if (text != NULL) {
        snprintf(destination, size, "%s", text);
    }
}

static CGRect view_bounds(id view) {
#if defined(__x86_64__)
    return ((CGRect(*)(id, SEL))objc_msgSend_stret)(view, sel("bounds"));
#else
    return MSG(CGRect, id, SEL)(view, sel("bounds"));
#endif
}

// Next code point of NUL-terminated UTF-8; malformed bytes come back as U+FFFD one at a time.
static uint32_t utf8_next(const char **cursor) {
    const uint8_t *bytes = (const uint8_t *)*cursor;
    uint32_t first = bytes[0];
    if (first < 0x80) {
        *cursor += 1;
        return first;
    }
    int length = 0;
    uint32_t code_point = 0;
    if ((first & 0xE0) == 0xC0) {
        length = 2;
        code_point = first & 0x1F;
    } else if ((first & 0xF0) == 0xE0) {
        length = 3;
        code_point = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
        length = 4;
        code_point = first & 0x07;
    } else {
        *cursor += 1;
        return 0xFFFD;
    }
    for (int index = 1; index < length; index++) {
        if ((bytes[index] & 0xC0) != 0x80) {
            *cursor += 1;
            return 0xFFFD;
        }
        code_point = (code_point << 6) | (bytes[index] & 0x3F);
    }
    *cursor += length;
    return code_point;
}

// UTF-16 for one code point: 1 or 2 units.
static int utf16_encode(uint32_t code_point, UniChar *units) {
    if (code_point < 0x10000) {
        units[0] = (UniChar)code_point;
        return 1;
    }
    uint32_t offset = code_point - 0x10000;
    units[0] = (UniChar)(0xD800 + (offset >> 10));
    units[1] = (UniChar)(0xDC00 + (offset & 0x3FF));
    return 2;
}

// ---- Loading ----

// The frameworks' binaries are not on disk since macOS 11; they live in the dyld shared cache,
// and dlopen of the documented path finds them there. The cache records each framework under
// its versioned install name, and (as far as known, unverified here) the short alias too: the
// versioned name is the fallback, so one wrong guess costs a line on stderr, not the run.
static void *open_library(const char *path, const char *versioned_path) {
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (library == NULL && versioned_path != NULL) {
        fprintf(stderr, "probe: dlopen %s failed (%s), trying %s\n", path, dlerror(), versioned_path);
        path = versioned_path;
        library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    }
    if (library == NULL) {
        fprintf(stderr, "probe: dlopen %s failed: %s\n", path, dlerror());
        exit(2);
    }
    return library;
}

static void *load_symbol(void *library, const char *name) {
    void *symbol = dlsym(library, name);
    if (symbol == NULL) {
        fprintf(stderr, "probe: dlsym %s failed: %s\n", name, dlerror());
        exit(2);
    }
    return symbol;
}

#define LOAD_FUNCTION(ReturnType, name, parameters) name = (ReturnType(*) parameters)load_symbol(library, #name);

static void load_libraries(bool gui) {
    void *library = open_library("/usr/lib/libobjc.A.dylib", NULL);
    OBJC_FUNCTIONS(LOAD_FUNCTION)
    objc_msgSend = (void (*)(void))load_symbol(library, "objc_msgSend");
#if defined(__x86_64__)
    objc_msgSend_stret = (void (*)(void))load_symbol(library, "objc_msgSend_stret");
#endif

    library = open_library("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                           "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation");
    COREFOUNDATION_FUNCTIONS(LOAD_FUNCTION)
    kCFBooleanTrue = *(CFBooleanRef *)load_symbol(library, "kCFBooleanTrue");
    kCFTypeDictionaryKeyCallBacks = load_symbol(library, "kCFTypeDictionaryKeyCallBacks");
    kCFTypeDictionaryValueCallBacks = load_symbol(library, "kCFTypeDictionaryValueCallBacks");

    // Foundation registers NSString, NSURLSession and friends with the runtime when loaded.
    library = open_library("/System/Library/Frameworks/Foundation.framework/Foundation",
                           "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation");
    NSDefaultRunLoopMode = *(CFStringRef *)load_symbol(library, "NSDefaultRunLoopMode");
    if (!gui) {
        return;
    }

    library = open_library("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
                           "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics");
    COREGRAPHICS_FUNCTIONS(LOAD_FUNCTION)
    kCGColorSpaceSRGB = *(CFStringRef *)load_symbol(library, "kCGColorSpaceSRGB");

    library = open_library("/System/Library/Frameworks/CoreText.framework/CoreText",
                           "/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText");
    CORETEXT_FUNCTIONS(LOAD_FUNCTION)
    kCTFontAttributeName = *(CFStringRef *)load_symbol(library, "kCTFontAttributeName");
    kCTForegroundColorFromContextAttributeName =
        *(CFStringRef *)load_symbol(library, "kCTForegroundColorFromContextAttributeName");

    open_library("/System/Library/Frameworks/AppKit.framework/AppKit",
                 "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit");
}

// ---- Fetch: NSURLSession with a delegate, no blocks of our own ----

static void wake_main_loop(void) {
    if (!fetch.gui) {
        pthread_mutex_lock(&fetch.mutex);
        pthread_cond_signal(&fetch.finished);
        pthread_mutex_unlock(&fetch.mutex);
        return;
    }
    // An application-defined event is the cheapest way to make nextEventMatchingMask return;
    // the loop treats it as "fetch state changed, repaint".
    CGPoint origin = {0, 0};
    id event = MSG(id, id, SEL, NSUInteger, CGPoint, NSUInteger, double, NSInteger, id, short, NSInteger, NSInteger)(
        class_named("NSEvent"), sel("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:"),
        EVENT_APPLICATION_DEFINED, origin, 0, 0.0, 0, NULL, 0, 0, 0);
    MSG(void, id, SEL, id, BOOL)(probe.application, sel("postEvent:atStart:"), event, NO);
}

static void fetch_did_receive_response(id self, SEL command, id session, id task, id response, BlockLiteral *completion) {
    (void)self;
    (void)command;
    (void)session;
    (void)task;
    void *pool = objc_autoreleasePoolPush();
    long status = 0;
    if (MSG(BOOL, id, SEL, id)(response, sel("isKindOfClass:"), class_named("NSHTTPURLResponse"))) {
        status = MSG(NSInteger, id, SEL)(response, sel("statusCode"));
    }
    copy_nsstring(fetch.mime_type, sizeof fetch.mime_type, MSG(id, id, SEL)(response, sel("MIMEType")));
    atomic_store_explicit(&fetch.status, status, memory_order_relaxed);
    atomic_store_explicit(&fetch.phase, FETCH_RECEIVING, memory_order_release);
    // Not calling the handler would stall the task forever. NSURLSessionResponseDisposition
    // is an NSInteger.
    ((void (*)(BlockLiteral *, NSInteger))completion->invoke)(completion, URL_SESSION_RESPONSE_ALLOW);
    wake_main_loop();
    objc_autoreleasePoolPop(pool);
}

static void fetch_did_receive_data(id self, SEL command, id session, id task, id data) {
    (void)self;
    (void)command;
    (void)session;
    (void)task;
    NSUInteger length = MSG(NSUInteger, id, SEL)(data, sel("length"));
    atomic_fetch_add_explicit(&fetch.bytes, (long long)length, memory_order_relaxed);
    // No wake per chunk: the final count arrives with completion, and a wake per 16 KB chunk
    // would repaint for nothing.
}

static void fetch_did_finish_metrics(id self, SEL command, id session, id task, id metrics) {
    (void)self;
    (void)command;
    (void)session;
    (void)task;
    void *pool = objc_autoreleasePoolPush();
    id transactions = MSG(id, id, SEL)(metrics, sel("transactionMetrics"));
    id last = MSG(id, id, SEL)(transactions, sel("lastObject"));
    if (last != NULL) {
        copy_nsstring(fetch.protocol, sizeof fetch.protocol, MSG(id, id, SEL)(last, sel("networkProtocolName")));
        // Newer than some systems this binary allows (minimum 11.0): ask before calling.
        if (MSG(BOOL, id, SEL, SEL)(last, sel("respondsToSelector:"), sel("negotiatedTLSProtocolVersion"))) {
            id version = MSG(id, id, SEL)(last, sel("negotiatedTLSProtocolVersion"));
            if (version != NULL) {
                fetch.tls_version = MSG(unsigned short, id, SEL)(version, sel("unsignedShortValue"));
            }
        }
    }
    objc_autoreleasePoolPop(pool);
}

static void fetch_did_complete(id self, SEL command, id session, id task, id error) {
    (void)self;
    (void)command;
    (void)task;
    void *pool = objc_autoreleasePoolPush();
    fetch.finished_ms = now_ms();
    if (error != NULL) {
        char description[200];
        copy_nsstring(description, sizeof description, MSG(id, id, SEL)(error, sel("localizedDescription")));
        long code = MSG(NSInteger, id, SEL)(error, sel("code"));
        snprintf(fetch.error, sizeof fetch.error, "error %ld: %s", code, description);
        atomic_store_explicit(&fetch.phase, FETCH_FAILED, memory_order_release);
    } else {
        atomic_store_explicit(&fetch.phase, FETCH_DONE, memory_order_release);
    }
    // The session holds its delegate strongly until invalidated.
    MSG(void, id, SEL)(session, sel("finishTasksAndInvalidate"));
    wake_main_loop();
    objc_autoreleasePoolPop(pool);
}

static void fetch_start(const char *url, bool gui) {
    snprintf(fetch.url, sizeof fetch.url, "%s", url);
    fetch.gui = gui;
    pthread_mutex_init(&fetch.mutex, NULL);
    pthread_cond_init(&fetch.finished, NULL);

    Class delegate_class = objc_allocateClassPair(objc_getClass("NSObject"), "BrowserProbeFetchDelegate", 0);
    class_addMethod(delegate_class, sel("URLSession:dataTask:didReceiveResponse:completionHandler:"),
                    (IMP)fetch_did_receive_response, "v@:@@@@?");
    class_addMethod(delegate_class, sel("URLSession:dataTask:didReceiveData:"), (IMP)fetch_did_receive_data, "v@:@@@");
    class_addMethod(delegate_class, sel("URLSession:task:didFinishCollectingMetrics:"), (IMP)fetch_did_finish_metrics,
                    "v@:@@@");
    class_addMethod(delegate_class, sel("URLSession:task:didCompleteWithError:"), (IMP)fetch_did_complete, "v@:@@@");
    objc_registerClassPair(delegate_class);
    id delegate = MSG(id, id, SEL)(MSG(id, id, SEL)((id)delegate_class, sel("alloc")), sel("init"));

    // Ephemeral, no cookie store, no URL cache: the core keeps its own jar and cache, as on
    // Android, and redirects would be taken over by the delegate in the real skin.
    id configuration = MSG(id, id, SEL)(class_named("NSURLSessionConfiguration"), sel("ephemeralSessionConfiguration"));
    MSG(void, id, SEL, id)(configuration, sel("setHTTPCookieStorage:"), NULL);
    MSG(void, id, SEL, BOOL)(configuration, sel("setHTTPShouldSetCookies:"), NO);
    MSG(void, id, SEL, id)(configuration, sel("setURLCache:"), NULL);
    id session = MSG(id, id, SEL, id, id, id)(class_named("NSURLSession"),
                                              sel("sessionWithConfiguration:delegate:delegateQueue:"), configuration,
                                              delegate, NULL);
    id address = MSG(id, id, SEL, id)(class_named("NSURL"), sel("URLWithString:"), nsstring(url));
    if (address == NULL) {
        snprintf(fetch.error, sizeof fetch.error, "not a URL: %s", url);
        fetch.finished_ms = now_ms();
        atomic_store_explicit(&fetch.phase, FETCH_FAILED, memory_order_release);
        return;
    }
    id request = MSG(id, id, SEL, id)(class_named("NSMutableURLRequest"), sel("requestWithURL:"), address);
    id task = MSG(id, id, SEL, id)(session, sel("dataTaskWithRequest:"), request);
    fetch.started_ms = now_ms();
    atomic_store_explicit(&fetch.phase, FETCH_CONNECTING, memory_order_release);
    MSG(void, id, SEL)(task, sel("resume"));
}

// One line for the window and for --fetch-only.
static void fetch_describe(char *text, size_t size) {
    int phase = atomic_load_explicit(&fetch.phase, memory_order_acquire);
    long status = atomic_load_explicit(&fetch.status, memory_order_relaxed);
    long long bytes = atomic_load_explicit(&fetch.bytes, memory_order_relaxed);
    if (phase == FETCH_IDLE) {
        snprintf(text, size, "fetch: not started");
    } else if (phase == FETCH_CONNECTING) {
        snprintf(text, size, "fetch %s: connecting", fetch.url);
    } else if (phase == FETCH_RECEIVING) {
        snprintf(text, size, "fetch %s: HTTP %ld, %lld bytes so far", fetch.url, status, bytes);
    } else if (phase == FETCH_DONE) {
        char tls[24] = "TLS ?";
        if (fetch.tls_version >= 0x0301 && fetch.tls_version <= 0x0304) {
            snprintf(tls, sizeof tls, "TLS 1.%u", fetch.tls_version - 0x0301);
        }
        snprintf(text, size, "fetch %s: HTTP %ld, %lld bytes, %s, %s, %s, %.0f ms", fetch.url, status, bytes,
                 fetch.mime_type[0] ? fetch.mime_type : "?", fetch.protocol[0] ? fetch.protocol : "?", tls,
                 fetch.finished_ms - fetch.started_ms);
    } else {
        snprintf(text, size, "fetch %s: FAILED after %.0f ms, %s", fetch.url, fetch.finished_ms - fetch.started_ms,
                 fetch.error);
    }
}

static int fetch_only(const char *url) {
    void *pool = objc_autoreleasePoolPush();
    fetch_start(url, false);
    pthread_mutex_lock(&fetch.mutex);
    while (atomic_load_explicit(&fetch.phase, memory_order_acquire) < FETCH_DONE) {
        pthread_cond_wait(&fetch.finished, &fetch.mutex);
    }
    pthread_mutex_unlock(&fetch.mutex);
    char line[1024];
    fetch_describe(line, sizeof line);
    printf("%s\n", line);
    objc_autoreleasePoolPop(pool);
    long status = atomic_load_explicit(&fetch.status, memory_order_relaxed);
    bool ok = atomic_load_explicit(&fetch.phase, memory_order_acquire) == FETCH_DONE && status >= 200 && status < 300;
    return ok ? 0 : 1;
}

// ---- Fonts ----

// The table layout measures with (Dom.setFontMetrics): what the Mac would hand the core.
static void font_table_build(FontTable *table) {
    double start = now_ms();
    CTFontRef regular = CTFontCreateUIFontForLanguage(FONT_UI_SYSTEM, 100.0, NULL);
    CTFontRef monospace = CTFontCreateUIFontForLanguage(FONT_UI_USER_FIXED_PITCH, 100.0, NULL);
    CTFontRef faces[4];
    faces[0] = regular;
    faces[1] = CTFontCreateCopyWithSymbolicTraits(regular, 0.0, NULL, FONT_BOLD_TRAIT, FONT_BOLD_TRAIT);
    faces[2] = monospace;
    faces[3] = CTFontCreateCopyWithSymbolicTraits(monospace, 0.0, NULL, FONT_BOLD_TRAIT, FONT_BOLD_TRAIT);
    for (int face = 0; face < 4; face++) {
        table->face_missing[face] = faces[face] == NULL;
        if (faces[face] == NULL) {
            faces[face] = regular;
        }
        UniChar characters[FONT_TABLE_SIZE];
        CGGlyph glyphs[FONT_TABLE_SIZE];
        CGSize advances[FONT_TABLE_SIZE];
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++) {
            characters[code_point] = (UniChar)code_point;
        }
        // Returns false when any character is unmapped; the unmapped ones get glyph 0.
        CTFontGetGlyphsForCharacters(faces[face], characters, glyphs, FONT_TABLE_SIZE);
        CTFontGetAdvancesForGlyphs(faces[face], FONT_ORIENTATION_DEFAULT, glyphs, advances, FONT_TABLE_SIZE);
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++) {
            bool mapped = glyphs[code_point] != 0;
            table->unmapped[face] += mapped ? 0 : 1;
            table->advances[face * FONT_TABLE_SIZE + code_point] = mapped ? (float)(advances[code_point].width / 100.0) : 0.0f;
        }
    }
    for (int face = 0; face < 4; face++) {
        if (faces[face] != regular && faces[face] != monospace) {
            CFRelease(faces[face]);
        }
    }
    CFRelease(regular);
    CFRelease(monospace);
    table->build_ms = now_ms() - start;
}

// ---- Surface (window lifetime) ----

static void surface_release(Surface *surface) {
    if (surface->text_context != NULL) {
        CGContextRelease(surface->text_context);
        surface->text_context = NULL;
    }
    free(surface->pixels);
    surface->pixels = NULL;
    surface->width = 0;
    surface->height = 0;
}

static void surface_prepare(Surface *surface, int32_t width, int32_t height, double scale) {
    if (surface->mask_context == NULL) {
        CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
        surface->mask_context =
            CGBitmapContextCreate(surface->mask, MASK_SIZE, MASK_SIZE, 8, MASK_SIZE, gray, BITMAP_ALPHA_NONE);
        CGColorSpaceRelease(gray);
        // Coverage only: no stem darkening, and glyph origins kept at the fraction we ask for
        // (the core's renderer positions in quarter pixels).
        CGContextSetShouldSmoothFonts(surface->mask_context, false);
        CGContextSetAllowsFontSubpixelPositioning(surface->mask_context, true);
        CGContextSetShouldSubpixelPositionFonts(surface->mask_context, true);
        CGContextSetShouldSubpixelQuantizeFonts(surface->mask_context, false);
        CGContextSetGrayFillColor(surface->mask_context, 1.0, 1.0);
    }
    if (surface->scale != scale || surface->font == NULL) {
        if (surface->font != NULL) {
            CFRelease(surface->font);
        }
        if (surface->fallback_font != NULL) {
            CFRelease(surface->fallback_font);
            surface->fallback_font = NULL;
        }
        surface->font = CTFontCreateUIFontForLanguage(FONT_UI_SYSTEM, 13.0 * scale, NULL);
        surface->ascent = CTFontGetAscent(surface->font);
        surface->descent = CTFontGetDescent(surface->font);
        surface->scale = scale;
    }
    if (surface->width == width && surface->height == height && surface->pixels != NULL) {
        return;
    }
    surface_release(surface);
    surface->pixels = malloc((size_t)width * (size_t)height * 4);
    if (surface->pixels == NULL) {
        fprintf(stderr, "probe: out of memory for a %dx%d surface\n", width, height);
        exit(3);
    }
    surface->width = width;
    surface->height = height;
    surface->stride = width;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    surface->text_context = CGBitmapContextCreate(surface->pixels, (size_t)width, (size_t)height, 8,
                                                  (size_t)width * 4, srgb, BITMAP_BGRA_PREMULTIPLIED);
    CGColorSpaceRelease(srgb);
}

static void fill_rect(Surface *surface, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t color) {
    int32_t left = x < 0 ? 0 : x;
    int32_t top = y < 0 ? 0 : y;
    int32_t right = x + width > surface->width ? surface->width : x + width;
    int32_t bottom = y + height > surface->height ? surface->height : y + height;
    for (int32_t row = top; row < bottom; row++) {
        uint32_t *line = surface->pixels + (size_t)row * (size_t)surface->stride;
        for (int32_t column = left; column < right; column++) {
            line[column] = color;
        }
    }
}

// CoreText lays out and draws the whole line (shaping, kerning, font fallback) straight into
// our pixels. y is the baseline in pixels from the top.
static void draw_line_coretext(Surface *surface, const char *text, double x, double baseline, uint32_t color) {
    CFStringRef string = CFStringCreateWithCString(NULL, text, STRING_ENCODING_UTF8);
    if (string == NULL) {
        return;
    }
    const void *keys[2] = {kCTFontAttributeName, kCTForegroundColorFromContextAttributeName};
    const void *values[2] = {surface->font, kCFBooleanTrue};
    CFDictionaryRef attributes =
        CFDictionaryCreate(NULL, keys, values, 2, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed = CFAttributedStringCreate(NULL, string, attributes);
    CTLineRef line = CTLineCreateWithAttributedString(attributed);
    double red = (double)((color >> 16) & 0xFF) / 255.0;
    double green = (double)((color >> 8) & 0xFF) / 255.0;
    double blue = (double)(color & 0xFF) / 255.0;
    CGContextSetRGBFillColor(surface->text_context, red, green, blue, 1.0);
    // CoreGraphics' y grows upward from the bottom row of the bitmap.
    CGContextSetTextPosition(surface->text_context, x, (double)surface->height - baseline);
    CTLineDraw(line, surface->text_context);
    CFRelease(line);
    CFRelease(attributed);
    CFRelease(attributes);
    CFRelease(string);
}

// The glyph source the core's renderer wants (raster.h RasterGlyphFunction): one code point's
// coverage at a quarter-pixel pen fraction, bearings relative to the pen and the baseline.
// A code point the UI font lacks goes to the last fallback font CoreText picked, and only if
// that one lacks it too, to CTFontCreateForString (slow: a font cascade search). One cached
// font is enough for a page of one foreign script; the real skin wants one per script.
static bool glyph_mask(Surface *surface, uint32_t code_point, float subpixel, GlyphMask *mask) {
    UniChar units[2];
    int unit_count = utf16_encode(code_point, units);
    CGGlyph glyphs[2] = {0, 0};
    CTFontRef font = surface->font;
    bool mapped = CTFontGetGlyphsForCharacters(font, units, glyphs, unit_count) && glyphs[0] != 0;
    if (!mapped && surface->fallback_font != NULL) {
        glyphs[0] = 0;
        mapped = CTFontGetGlyphsForCharacters(surface->fallback_font, units, glyphs, unit_count) && glyphs[0] != 0;
        font = mapped ? surface->fallback_font : font;
    }
    if (!mapped) {
        CFStringRef string = CFStringCreateWithCharacters(NULL, units, unit_count);
        CFRange range = {0, unit_count};
        CTFontRef fallback = CTFontCreateForString(surface->font, string, range);
        CFRelease(string);
        if (fallback != NULL) {
            if (surface->fallback_font != NULL) {
                CFRelease(surface->fallback_font);
            }
            surface->fallback_font = fallback;
            surface->fallback_searches += 1;
            font = fallback;
            glyphs[0] = 0;
            CTFontGetGlyphsForCharacters(font, units, glyphs, unit_count);
        }
    }
    CGSize advance;
    CTFontGetAdvancesForGlyphs(font, FONT_ORIENTATION_DEFAULT, glyphs, &advance, 1);
    CGRect bounds;
    CTFontGetBoundingRectsForGlyphs(font, FONT_ORIENTATION_DEFAULT, glyphs, &bounds, 1);
    mask->advance = (float)advance.width;
    mask->width = 0;
    mask->height = 0;
    bool drawn = false;
    if (bounds.size.width > 0 && bounds.size.height > 0) {
        // One pixel of slack each side: anti-aliasing bleeds past the outline's bounds.
        int32_t left = (int32_t)floor(bounds.origin.x + subpixel) - 1;
        int32_t right = (int32_t)ceil(bounds.origin.x + bounds.size.width + subpixel) + 1;
        int32_t bottom = (int32_t)floor(bounds.origin.y) - 1;
        int32_t top = (int32_t)ceil(bounds.origin.y + bounds.size.height) + 1;
        int32_t width = right - left;
        int32_t height = top - bottom;
        if (width <= MASK_SIZE && height <= MASK_SIZE) {
            // The glyph goes in the bitmap's bottom-left corner (CoreGraphics' origin), which is
            // the last `height` rows of memory.
            uint8_t *first_row = surface->mask + (size_t)(MASK_SIZE - height) * MASK_SIZE;
            for (int32_t row = 0; row < height; row++) {
                memset(first_row + (size_t)row * MASK_SIZE, 0, (size_t)width);
            }
            CGPoint position = {subpixel - (double)left, -(double)bottom};
            CTFontDrawGlyphs(font, glyphs, &position, 1, surface->mask_context);
            mask->coverage = first_row;
            mask->width = width;
            mask->height = height;
            mask->stride = MASK_SIZE;
            mask->left = left;
            mask->top = -top;
            drawn = true;
        }
    }
    return drawn;
}

// Our blend, the one the core's renderer does: opaque color over the surface by coverage.
static void blend_mask(Surface *surface, const GlyphMask *mask, int32_t pen_x, int32_t baseline, uint32_t color,
                       int32_t clip_top) {
    uint32_t source_red = (color >> 16) & 0xFF;
    uint32_t source_green = (color >> 8) & 0xFF;
    uint32_t source_blue = color & 0xFF;
    for (int32_t row = 0; row < mask->height; row++) {
        int32_t y = baseline + mask->top + row;
        if (y < clip_top || y < 0 || y >= surface->height) {
            continue;
        }
        const uint8_t *coverage = mask->coverage + (size_t)row * (size_t)mask->stride;
        uint32_t *line = surface->pixels + (size_t)y * (size_t)surface->stride;
        for (int32_t column = 0; column < mask->width; column++) {
            int32_t x = pen_x + mask->left + column;
            uint32_t alpha = coverage[column];
            if (alpha == 0 || x < 0 || x >= surface->width) {
                continue;
            }
            uint32_t destination = line[x];
            uint32_t inverse = 255 - alpha;
            uint32_t red = (source_red * alpha + ((destination >> 16) & 0xFF) * inverse + 127) / 255;
            uint32_t green = (source_green * alpha + ((destination >> 8) & 0xFF) * inverse + 127) / 255;
            uint32_t blue = (source_blue * alpha + (destination & 0xFF) * inverse + 127) / 255;
            line[x] = 0xFF000000u | (red << 16) | (green << 8) | blue;
        }
    }
}

static void draw_line_glyphs(Surface *surface, const char *text, double x, int32_t baseline, uint32_t color,
                             int32_t clip_top) {
    double pen = x;
    const char *cursor = text;
    while (*cursor != 0) {
        uint32_t code_point = utf8_next(&cursor);
        double whole = floor(pen);
        float subpixel = (float)(floor((pen - whole) * 4.0) / 4.0);
        GlyphMask mask;
        if (glyph_mask(surface, code_point, subpixel, &mask)) {
            blend_mask(surface, &mask, (int32_t)whole, baseline, color, clip_top);
        }
        pen += mask.advance;
    }
}

// ---- Frame ----

static void render_frame(Surface *surface) {
    double scale = surface->scale;
    double line_height = ceil(19.0 * scale);
    double margin = ceil(10.0 * scale);
    int32_t header_height = (int32_t)(line_height * 1.5);
    int32_t status_lines = 9;
    int32_t status_bottom = header_height + (int32_t)(line_height * (status_lines + 0.5));
    uint32_t ink = 0xFF202124u;
    uint32_t quiet = 0xFF5F6368u;

    fill_rect(surface, 0, 0, surface->width, surface->height, 0xFFFAFAF7u);

    // The scrolling block first, clipped below the status area, which is painted over it.
    int32_t block_top = status_bottom + (int32_t)margin;
    double offset = probe.input.scroll_offset * scale;
    for (int line = 0; line < 200; line++) {
        double baseline = (double)block_top + line_height * (line + 1) - offset;
        if (baseline < block_top || baseline - line_height > surface->height) {
            continue;
        }
        char text[160];
        snprintf(text, sizeof text, "%03d  glyph masks blended by our code: The quick brown fox, ğüşıöç İ, 日本語, ½ → ∞",
                 line + 1);
        draw_line_glyphs(surface, text, margin, (int32_t)baseline, line % 10 == 0 ? 0xFF1A73E8u : ink, block_top);
    }

    fill_rect(surface, 0, 0, surface->width, status_bottom, 0xFFFAFAF7u);
    fill_rect(surface, 0, 0, surface->width, header_height, 0xFF2B5D9Bu);
    fill_rect(surface, 0, status_bottom, surface->width, (int32_t)ceil(scale), 0xFFDADCE0u);
    draw_line_glyphs(surface, "Browser probe: AppKit, CoreGraphics, CoreText and NSURLSession through dlopen, no SDK",
                     margin, (int32_t)(line_height * 1.05), 0xFFFFFFFFu, 0);

    char text[1024];
    double baseline = header_height + line_height;
#if defined(__aarch64__)
    const char *architecture = "arm64";
#else
    const char *architecture = "x86_64";
#endif
    snprintf(text, sizeof text, "%s, %s, backing scale %.1f, surface %dx%d px BGRA, frame %lu", architecture,
             probe.os_version, scale, surface->width, surface->height, probe.frame_count);
    draw_line_coretext(surface, text, margin, baseline, quiet);
    baseline += line_height;
    fetch_describe(text, sizeof text);
    draw_line_coretext(surface, text, margin, baseline, ink);
    baseline += line_height;
    snprintf(text, sizeof text, "previous frame: render %.2f ms, blit %.2f ms; fallback font searches so far %lu",
             probe.render_ms, probe.blit_ms, surface->fallback_searches);
    draw_line_coretext(surface, text, margin, baseline, quiet);
    baseline += line_height;
    FontTable *table = &probe.font_table;
    snprintf(text, sizeof text,
             "font table: 4 faces x %d code points in %.2f ms; 'n' %.3f em, 'W' %.3f em, mono 'n' %.3f em; "
             "unmapped %d/%d/%d/%d; bold missing %s/%s",
             FONT_TABLE_SIZE, table->build_ms, table->advances['n'], table->advances['W'],
             table->advances[2 * FONT_TABLE_SIZE + 'n'], table->unmapped[0], table->unmapped[1], table->unmapped[2],
             table->unmapped[3], table->face_missing[1] ? "yes" : "no", table->face_missing[3] ? "yes" : "no");
    draw_line_coretext(surface, text, margin, baseline, quiet);
    baseline += line_height;
    snprintf(text, sizeof text, "last event: %s", probe.input.last_event[0] ? probe.input.last_event : "none yet");
    draw_line_coretext(surface, text, margin, baseline, ink);
    baseline += line_height;
    snprintf(text, sizeof text, "mouse (%.1f, %.1f) pt; last click (%.1f, %.1f) button %ld count %ld", probe.input.mouse_x,
             probe.input.mouse_y, probe.input.click_x, probe.input.click_y, probe.input.click_button,
             probe.input.click_count);
    draw_line_coretext(surface, text, margin, baseline, ink);
    baseline += line_height;
    snprintf(text, sizeof text, "scroll: last delta %.2f (%s), offset %.1f pt", probe.input.scroll_delta_y,
             probe.input.scroll_precise ? "precise, trackpad" : "lines, wheel", probe.input.scroll_offset);
    draw_line_coretext(surface, text, margin, baseline, ink);
    baseline += line_height;
    snprintf(text, sizeof text, "CTLineDraw:  %s|", probe.input.typed);
    draw_line_coretext(surface, text, margin, baseline, ink);
    baseline += line_height;
    snprintf(text, sizeof text, "glyph masks: %s|", probe.input.typed);
    draw_line_glyphs(surface, text, margin, (int32_t)baseline, ink, 0);

    if (probe.input.clicked) {
        int32_t size = (int32_t)ceil(8.0 * scale);
        int32_t x = (int32_t)(probe.input.click_x * scale) - size / 2;
        int32_t y = (int32_t)(probe.input.click_y * scale) - size / 2;
        fill_rect(surface, x, y, size, size, 0xFFD93025u);
    }
}

// ---- AppKit glue: our classes' methods ----

static void view_draw_rect(id self, SEL command, CGRect dirty) {
    (void)command;
    (void)dirty;
    double start = now_ms();
    CGRect bounds = view_bounds(self);
    id window = MSG(id, id, SEL)(self, sel("window"));
    double scale = MSG(CGFloat, id, SEL)(window, sel("backingScaleFactor"));
    int32_t width = (int32_t)lround(bounds.size.width * scale);
    int32_t height = (int32_t)lround(bounds.size.height * scale);
    if (width <= 0 || height <= 0) {
        return;
    }
    surface_prepare(&probe.surface, width, height, scale);
    probe.frame_count += 1;
    render_frame(&probe.surface);
    double rendered = now_ms();

    id graphics = MSG(id, id, SEL)(class_named("NSGraphicsContext"), sel("currentContext"));
    CGContextRef context = MSG(CGContextRef, id, SEL)(graphics, sel("CGContext"));
    Surface *surface = &probe.surface;
    size_t bytes = (size_t)surface->stride * 4 * (size_t)surface->height;
    // Wraps our pixels without copying; both wrappers die before this method returns, and the
    // pixels outlive them (only a resize, on this thread, frees them).
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, surface->pixels, bytes, NULL);
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef image = CGImageCreate((size_t)surface->width, (size_t)surface->height, 8, 32, (size_t)surface->stride * 4,
                                     srgb, BITMAP_BGRA_PREMULTIPLIED, provider, NULL, false, RENDERING_INTENT_DEFAULT);
    CGContextSetInterpolationQuality(context, INTERPOLATION_NONE);
    // The view is not flipped, so the image's top row lands at the top: no transform needed.
    CGContextDrawImage(context, bounds, image);
    CGImageRelease(image);
    CGColorSpaceRelease(srgb);
    CGDataProviderRelease(provider);
    probe.render_ms = rendered - start;
    probe.blit_ms = now_ms() - rendered;
}

static BOOL view_answer_yes(id self, SEL command) {
    (void)self;
    (void)command;
    return YES;
}

static void request_repaint(void) {
    MSG(void, id, SEL, BOOL)(probe.view, sel("setNeedsDisplay:"), YES);
}

static void record_typed(id event) {
    unsigned short key_code = MSG(unsigned short, id, SEL)(event, sel("keyCode"));
    size_t length = strlen(probe.input.typed);
    if (key_code == KEY_CODE_DELETE) {
        while (length > 0) {
            length -= 1;
            bool continuation = ((uint8_t)probe.input.typed[length] & 0xC0) == 0x80;
            probe.input.typed[length] = 0;
            if (!continuation) {
                break;
            }
        }
        return;
    }
    char characters[64];
    copy_nsstring(characters, sizeof characters, MSG(id, id, SEL)(event, sel("characters")));
    const char *cursor = characters;
    while (*cursor != 0) {
        const char *start = cursor;
        uint32_t code_point = utf8_next(&cursor);
        // Control characters and the private-use range AppKit uses for arrows and F-keys.
        if (code_point < 0x20 || code_point == 0x7F || (code_point >= 0xF700 && code_point <= 0xF8FF)) {
            continue;
        }
        size_t bytes = (size_t)(cursor - start);
        if (length + bytes + 1 >= sizeof probe.input.typed) {
            break;
        }
        memcpy(probe.input.typed + length, start, bytes);
        length += bytes;
        probe.input.typed[length] = 0;
    }
}

// Every input method of the view lands here: the probe only needs to show that each kind of
// event arrives with sane values. Accessors are called only for event types that define them;
// NSEvent raises for, e.g., `characters` on a flagsChanged event.
static void view_event(id self, SEL command, id event) {
    (void)command;
    NSUInteger type = MSG(NSUInteger, id, SEL)(event, sel("type"));
    NSUInteger modifiers = MSG(NSUInteger, id, SEL)(event, sel("modifierFlags"));
    Input *input = &probe.input;
    bool mouse = type == EVENT_LEFT_MOUSE_DOWN || type == EVENT_LEFT_MOUSE_UP || type == EVENT_RIGHT_MOUSE_DOWN ||
                 type == EVENT_RIGHT_MOUSE_UP || type == EVENT_MOUSE_MOVED || type == EVENT_LEFT_MOUSE_DRAGGED ||
                 type == EVENT_RIGHT_MOUSE_DRAGGED || type == EVENT_SCROLL_WHEEL;
    if (mouse) {
        CGPoint in_window = MSG(CGPoint, id, SEL)(event, sel("locationInWindow"));
        CGPoint in_view = MSG(CGPoint, id, SEL, CGPoint, id)(self, sel("convertPoint:fromView:"), in_window, NULL);
        CGRect bounds = view_bounds(self);
        input->mouse_x = in_view.x;
        input->mouse_y = bounds.size.height - in_view.y;
    }
    if (type == EVENT_KEY_DOWN || type == EVENT_KEY_UP) {
        unsigned short key_code = MSG(unsigned short, id, SEL)(event, sel("keyCode"));
        char characters[64];
        copy_nsstring(characters, sizeof characters, MSG(id, id, SEL)(event, sel("characters")));
        BOOL repeat = MSG(BOOL, id, SEL)(event, sel("isARepeat"));
        snprintf(input->last_event, sizeof input->last_event, "%s keyCode %u chars \"%s\" modifiers 0x%lx%s",
                 type == EVENT_KEY_DOWN ? "keyDown" : "keyUp", key_code, characters, modifiers,
                 repeat ? " (repeat)" : "");
        if (type == EVENT_KEY_DOWN && (modifiers & EVENT_MODIFIER_COMMAND) == 0) {
            record_typed(event);
        }
    } else if (type == EVENT_FLAGS_CHANGED) {
        snprintf(input->last_event, sizeof input->last_event, "flagsChanged modifiers 0x%lx", modifiers);
    } else if (type == EVENT_SCROLL_WHEEL) {
        double delta_x = MSG(CGFloat, id, SEL)(event, sel("scrollingDeltaX"));
        double delta_y = MSG(CGFloat, id, SEL)(event, sel("scrollingDeltaY"));
        BOOL precise = MSG(BOOL, id, SEL)(event, sel("hasPreciseScrollingDeltas"));
        // Wheel deltas are in lines; trackpad deltas are already points.
        double points = precise ? delta_y : delta_y * 19.0;
        input->scroll_delta_y = delta_y;
        input->scroll_precise = precise;
        input->scroll_offset -= points;
        if (input->scroll_offset < 0) {
            input->scroll_offset = 0;
        }
        snprintf(input->last_event, sizeof input->last_event, "scrollWheel delta (%.2f, %.2f) %s", delta_x, delta_y,
                 precise ? "precise" : "lines");
    } else if (mouse) {
        const char *name = "mouseMoved";
        if (type == EVENT_LEFT_MOUSE_DOWN || type == EVENT_RIGHT_MOUSE_DOWN) {
            name = type == EVENT_LEFT_MOUSE_DOWN ? "mouseDown" : "rightMouseDown";
            input->click_x = input->mouse_x;
            input->click_y = input->mouse_y;
            input->click_count = MSG(NSInteger, id, SEL)(event, sel("clickCount"));
            input->click_button = MSG(NSInteger, id, SEL)(event, sel("buttonNumber"));
            input->clicked = true;
        } else if (type == EVENT_LEFT_MOUSE_UP || type == EVENT_RIGHT_MOUSE_UP) {
            name = type == EVENT_LEFT_MOUSE_UP ? "mouseUp" : "rightMouseUp";
        } else if (type == EVENT_LEFT_MOUSE_DRAGGED || type == EVENT_RIGHT_MOUSE_DRAGGED) {
            name = "mouseDragged";
        }
        snprintf(input->last_event, sizeof input->last_event, "%s at (%.1f, %.1f) modifiers 0x%lx", name,
                 input->mouse_x, input->mouse_y, modifiers);
    } else {
        snprintf(input->last_event, sizeof input->last_event, "event type %lu", type);
    }
    request_repaint();
}

static void window_will_close(id self, SEL command, id notification) {
    (void)self;
    (void)command;
    (void)notification;
    probe.running = false;
}

// [NSApp run] is entered once so AppKit finishes launching the way it does for any app (menu
// bar ownership, activation, Dock), then stopped here; our own loop takes over. stop: only
// takes effect after the next event, hence the posted one.
static void application_did_finish_launching(id self, SEL command, id notification) {
    (void)self;
    (void)command;
    (void)notification;
    MSG(void, id, SEL, id)(probe.application, sel("stop:"), NULL);
    CGPoint origin = {0, 0};
    id event = MSG(id, id, SEL, NSUInteger, CGPoint, NSUInteger, double, NSInteger, id, short, NSInteger, NSInteger)(
        class_named("NSEvent"), sel("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:"),
        EVENT_APPLICATION_DEFINED, origin, 0, 0.0, 0, NULL, 0, 0, 0);
    MSG(void, id, SEL, id, BOOL)(probe.application, sel("postEvent:atStart:"), event, YES);
}

// Cmd+Q goes through the menu's terminate:, which would exit() inside AppKit. Cancel it and
// leave through our loop instead, so the end of main is the one exit path.
static NSUInteger application_should_terminate(id self, SEL command, id sender) {
    (void)self;
    (void)command;
    (void)sender;
    probe.running = false;
    return TERMINATE_CANCEL;
}

static void build_menu(void) {
    id menu_bar = MSG(id, id, SEL)(MSG(id, id, SEL)(class_named("NSMenu"), sel("alloc")), sel("init"));
    id application_item = MSG(id, id, SEL)(MSG(id, id, SEL)(class_named("NSMenuItem"), sel("alloc")), sel("init"));
    MSG(void, id, SEL, id)(menu_bar, sel("addItem:"), application_item);
    id application_menu = MSG(id, id, SEL)(MSG(id, id, SEL)(class_named("NSMenu"), sel("alloc")), sel("init"));
    id quit = MSG(id, id, SEL, id, SEL, id)(MSG(id, id, SEL)(class_named("NSMenuItem"), sel("alloc")),
                                             sel("initWithTitle:action:keyEquivalent:"), nsstring("Quit Browser Probe"),
                                             sel("terminate:"), nsstring("q"));
    MSG(void, id, SEL, id)(application_menu, sel("addItem:"), quit);
    MSG(void, id, SEL, id)(application_item, sel("setSubmenu:"), application_menu);
    MSG(void, id, SEL, id)(probe.application, sel("setMainMenu:"), menu_bar);
}

static void create_window(void) {
    Class view_class = objc_allocateClassPair(objc_getClass("NSView"), "BrowserProbeView", 0);
    class_addMethod(view_class, sel("drawRect:"), (IMP)view_draw_rect, "v@:" CGRECT_ENCODING);
    class_addMethod(view_class, sel("isOpaque"), (IMP)view_answer_yes, BOOL_ENCODING "@:");
    class_addMethod(view_class, sel("acceptsFirstResponder"), (IMP)view_answer_yes, BOOL_ENCODING "@:");
    const char *event_methods[] = {
        "keyDown:",      "keyUp:",          "flagsChanged:",  "mouseDown:",     "mouseUp:",
        "mouseDragged:", "mouseMoved:",     "rightMouseDown:", "rightMouseUp:", "rightMouseDragged:",
        "scrollWheel:",
    };
    for (size_t index = 0; index < sizeof event_methods / sizeof event_methods[0]; index++) {
        class_addMethod(view_class, sel(event_methods[index]), (IMP)view_event, "v@:@");
    }
    objc_registerClassPair(view_class);

    Class delegate_class = objc_allocateClassPair(objc_getClass("NSObject"), "BrowserProbeWindowDelegate", 0);
    class_addMethod(delegate_class, sel("windowWillClose:"), (IMP)window_will_close, "v@:@");
    objc_registerClassPair(delegate_class);
    id window_delegate = MSG(id, id, SEL)(MSG(id, id, SEL)((id)delegate_class, sel("alloc")), sel("init"));

    CGRect frame = {{0, 0}, {960, 640}};
    probe.view = MSG(id, id, SEL, CGRect)(MSG(id, id, SEL)((id)view_class, sel("alloc")), sel("initWithFrame:"), frame);
    NSUInteger style = WINDOW_STYLE_TITLED | WINDOW_STYLE_CLOSABLE | WINDOW_STYLE_MINIATURIZABLE | WINDOW_STYLE_RESIZABLE;
    probe.window = MSG(id, id, SEL, CGRect, NSUInteger, NSUInteger, BOOL)(
        MSG(id, id, SEL)(class_named("NSWindow"), sel("alloc")), sel("initWithContentRect:styleMask:backing:defer:"),
        frame, style, BACKING_STORE_BUFFERED, NO);
    // We hold the window for the process's life; AppKit must not free it on close.
    MSG(void, id, SEL, BOOL)(probe.window, sel("setReleasedWhenClosed:"), NO);
    MSG(void, id, SEL, id)(probe.window, sel("setDelegate:"), window_delegate);
    MSG(void, id, SEL, id)(probe.window, sel("setTitle:"), nsstring("Browser probe"));
    MSG(void, id, SEL, id)(probe.window, sel("setContentView:"), probe.view);
    MSG(void, id, SEL, BOOL)(probe.window, sel("setAcceptsMouseMovedEvents:"), YES);
    MSG(BOOL, id, SEL, id)(probe.window, sel("makeFirstResponder:"), probe.view);
    MSG(void, id, SEL)(probe.window, sel("center"));
    MSG(void, id, SEL, id)(probe.window, sel("makeKeyAndOrderFront:"), NULL);
    MSG(void, id, SEL, BOOL)(probe.application, sel("activateIgnoringOtherApps:"), YES);
}

// ---- Self-check: our casts against the runtime's own type encodings ----
//
// Every objc_msgSend cast in this file is a claim about a method's C signature that nothing on
// Linux can test. The Objective-C runtime on the Mac knows each method's real signature as a
// type encoding string, so the probe compares: one run reports every wrong prototype, instead
// of crashing on the first. Encodings: @ object, : selector, # class, v void, B bool, c signed
// char (BOOL on x86_64), q/Q 64-bit signed/unsigned, s/S short, d double, * C string,
// ^{CGContext=} pointer to that struct, {CGRect=...} struct by value. Written with B for BOOL;
// x86_64 compares it as c.
//
// The table repeats the call sites' casts by hand, so it can drift from them; it lives next to
// a probe, not the skin. A method not found on the public class is reported, not failed: class
// clusters (NSURLSessionConfiguration and friends) may implement it on a private subclass.

typedef struct MessageSignature {
    const char *class_name;
    const char *selector;
    bool class_method;
    const char *encoding;
} MessageSignature;

#define RECT_ENCODING "{CGRect={CGPoint=dd}{CGSize=dd}}"

static const MessageSignature message_signatures[] = {
    {"NSObject", "alloc", true, "@@:"},
    {"NSObject", "init", false, "@@:"},
    {"NSObject", "isKindOfClass:", false, "B@:#"},
    {"NSObject", "respondsToSelector:", false, "B@::"},
    {"NSString", "stringWithUTF8String:", true, "@@:*"},
    {"NSString", "UTF8String", false, "*@:"},
    {"NSProcessInfo", "processInfo", true, "@@:"},
    {"NSProcessInfo", "operatingSystemVersionString", false, "@@:"},
    {"NSDate", "distantFuture", true, "@@:"},
    {"NSURLSessionConfiguration", "ephemeralSessionConfiguration", true, "@@:"},
    {"NSURLSessionConfiguration", "setHTTPCookieStorage:", false, "v@:@"},
    {"NSURLSessionConfiguration", "setHTTPShouldSetCookies:", false, "v@:B"},
    {"NSURLSessionConfiguration", "setURLCache:", false, "v@:@"},
    {"NSURLSession", "sessionWithConfiguration:delegate:delegateQueue:", true, "@@:@@@"},
    {"NSURLSession", "dataTaskWithRequest:", false, "@@:@"},
    {"NSURLSession", "finishTasksAndInvalidate", false, "v@:"},
    {"NSURLSessionTask", "resume", false, "v@:"},
    {"NSURL", "URLWithString:", true, "@@:@"},
    {"NSMutableURLRequest", "requestWithURL:", true, "@@:@"},
    {"NSURLResponse", "MIMEType", false, "@@:"},
    {"NSHTTPURLResponse", "statusCode", false, "q@:"},
    {"NSData", "length", false, "Q@:"},
    {"NSURLSessionTaskMetrics", "transactionMetrics", false, "@@:"},
    {"NSArray", "lastObject", false, "@@:"},
    {"NSURLSessionTaskTransactionMetrics", "networkProtocolName", false, "@@:"},
    {"NSURLSessionTaskTransactionMetrics", "negotiatedTLSProtocolVersion", false, "@@:"},
    {"NSNumber", "unsignedShortValue", false, "S@:"},
    {"NSError", "code", false, "q@:"},
    {"NSError", "localizedDescription", false, "@@:"},
    {"NSApplication", "sharedApplication", true, "@@:"},
    {"NSApplication", "setActivationPolicy:", false, "B@:q"},
    {"NSApplication", "setDelegate:", false, "v@:@"},
    {"NSApplication", "setMainMenu:", false, "v@:@"},
    {"NSApplication", "run", false, "v@:"},
    {"NSApplication", "stop:", false, "v@:@"},
    {"NSApplication", "activateIgnoringOtherApps:", false, "v@:B"},
    {"NSApplication", "nextEventMatchingMask:untilDate:inMode:dequeue:", false, "@@:Q@@B"},
    {"NSApplication", "sendEvent:", false, "v@:@"},
    {"NSApplication", "postEvent:atStart:", false, "v@:@B"},
    {"NSMenu", "addItem:", false, "v@:@"},
    {"NSMenuItem", "initWithTitle:action:keyEquivalent:", false, "@@:@:@"},
    {"NSMenuItem", "setSubmenu:", false, "v@:@"},
    {"NSWindow", "initWithContentRect:styleMask:backing:defer:", false, "@@:" RECT_ENCODING "QQB"},
    {"NSWindow", "setReleasedWhenClosed:", false, "v@:B"},
    {"NSWindow", "setDelegate:", false, "v@:@"},
    {"NSWindow", "setTitle:", false, "v@:@"},
    {"NSWindow", "setContentView:", false, "v@:@"},
    {"NSWindow", "setAcceptsMouseMovedEvents:", false, "v@:B"},
    {"NSWindow", "makeFirstResponder:", false, "B@:@"},
    {"NSWindow", "center", false, "v@:"},
    {"NSWindow", "makeKeyAndOrderFront:", false, "v@:@"},
    {"NSWindow", "backingScaleFactor", false, "d@:"},
    {"NSView", "initWithFrame:", false, "@@:" RECT_ENCODING},
    {"NSView", "bounds", false, RECT_ENCODING "@:"},
    {"NSView", "window", false, "@@:"},
    {"NSView", "setNeedsDisplay:", false, "v@:B"},
    {"NSView", "convertPoint:fromView:", false, "{CGPoint=dd}@:{CGPoint=dd}@"},
    {"NSGraphicsContext", "currentContext", true, "@@:"},
    {"NSGraphicsContext", "CGContext", false, "^{CGContext=}@:"},
    {"NSEvent", "otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:", true,
     "@@:Q{CGPoint=dd}Qdq@sqq"},
    {"NSEvent", "type", false, "Q@:"},
    {"NSEvent", "modifierFlags", false, "Q@:"},
    {"NSEvent", "keyCode", false, "S@:"},
    {"NSEvent", "characters", false, "@@:"},
    {"NSEvent", "isARepeat", false, "B@:"},
    {"NSEvent", "locationInWindow", false, "{CGPoint=dd}@:"},
    {"NSEvent", "scrollingDeltaX", false, "d@:"},
    {"NSEvent", "scrollingDeltaY", false, "d@:"},
    {"NSEvent", "hasPreciseScrollingDeltas", false, "B@:"},
    {"NSEvent", "clickCount", false, "q@:"},
    {"NSEvent", "buttonNumber", false, "q@:"},
};

// Drops frame offsets (digits) and the const/in/out qualifiers the runtime adds outside structs.
static void normalize_encoding(const char *encoding, char *out, size_t size, bool expected) {
    size_t length = 0;
    int depth = 0;
    for (const char *cursor = encoding; *cursor != 0 && length + 1 < size; cursor++) {
        char symbol = *cursor;
        depth += symbol == '{' ? 1 : 0;
        depth -= symbol == '}' ? 1 : 0;
        if (depth == 0 && symbol >= '0' && symbol <= '9') {
            continue;
        }
        if (depth == 0 && strchr("rnNoORV", symbol) != NULL) {
            continue;
        }
        if (expected && depth == 0 && symbol == 'B') {
            symbol = BOOL_ENCODING[0];
        }
        out[length] = symbol;
        length += 1;
    }
    out[length] = 0;
}

// Returns the number of mismatches; `verbose` prints every row, otherwise only the bad ones.
static int self_check(bool verbose) {
    int count = (int)(sizeof message_signatures / sizeof message_signatures[0]);
    int matched = 0;
    int mismatched = 0;
    int not_found = 0;
    for (int index = 0; index < count; index++) {
        const MessageSignature *signature = &message_signatures[index];
        Class target = objc_getClass(signature->class_name);
        Method method = NULL;
        if (target != NULL) {
            SEL selector = sel(signature->selector);
            method = signature->class_method ? class_getClassMethod(target, selector)
                                             : class_getInstanceMethod(target, selector);
        }
        char expected[160];
        normalize_encoding(signature->encoding, expected, sizeof expected, true);
        if (method == NULL) {
            not_found += 1;
            fprintf(stderr, "probe: self-check NOT FOUND %c[%s %s] (%s)\n", signature->class_method ? '+' : '-',
                    signature->class_name, signature->selector, target == NULL ? "no such class" : "no such method");
            continue;
        }
        const char *raw = method_getTypeEncoding(method);
        char actual[160];
        normalize_encoding(raw != NULL ? raw : "", actual, sizeof actual, false);
        bool same = strcmp(expected, actual) == 0;
        matched += same ? 1 : 0;
        mismatched += same ? 0 : 1;
        if (!same || verbose) {
            fprintf(stderr, "probe: self-check %s %c[%s %s] ours %s, runtime %s\n", same ? "ok      " : "MISMATCH",
                    signature->class_method ? '+' : '-', signature->class_name, signature->selector, expected,
                    raw != NULL ? raw : "(none)");
        }
    }
    fprintf(stderr, "probe: self-check: %d methods, %d match, %d MISMATCH, %d not found\n", count, matched, mismatched,
            not_found);
    return mismatched;
}

static int run_window(void) {
    void *pool = objc_autoreleasePoolPush();
    probe.application = MSG(id, id, SEL)(class_named("NSApplication"), sel("sharedApplication"));
    MSG(BOOL, id, SEL, NSInteger)(probe.application, sel("setActivationPolicy:"), APPLICATION_ACTIVATION_POLICY_REGULAR);

    Class delegate_class = objc_allocateClassPair(objc_getClass("NSObject"), "BrowserProbeApplicationDelegate", 0);
    class_addMethod(delegate_class, sel("applicationDidFinishLaunching:"), (IMP)application_did_finish_launching, "v@:@");
    class_addMethod(delegate_class, sel("applicationShouldTerminate:"), (IMP)application_should_terminate, "Q@:@");
    objc_registerClassPair(delegate_class);
    id application_delegate = MSG(id, id, SEL)(MSG(id, id, SEL)((id)delegate_class, sel("alloc")), sel("init"));
    MSG(void, id, SEL, id)(probe.application, sel("setDelegate:"), application_delegate);
    build_menu();
    MSG(void, id, SEL)(probe.application, sel("run"));
    fprintf(stderr, "probe: launched\n");

    id process = MSG(id, id, SEL)(class_named("NSProcessInfo"), sel("processInfo"));
    char version[112];
    copy_nsstring(version, sizeof version, MSG(id, id, SEL)(process, sel("operatingSystemVersionString")));
    snprintf(probe.os_version, sizeof probe.os_version, "macOS %s", version);
    font_table_build(&probe.font_table);
    fprintf(stderr, "probe: %s; font table %.2f ms, 'n' %.3f em, unmapped %d/%d/%d/%d\n", probe.os_version,
            probe.font_table.build_ms, probe.font_table.advances['n'], probe.font_table.unmapped[0],
            probe.font_table.unmapped[1], probe.font_table.unmapped[2], probe.font_table.unmapped[3]);
    create_window();
    fprintf(stderr, "probe: window up\n");
    fetch_start("https://example.com/", true);
    // A process-wide singleton: it outlives the pool it was returned into.
    id distant_future = MSG(id, id, SEL)(class_named("NSDate"), sel("distantFuture"));
    objc_autoreleasePoolPop(pool);

    probe.running = true;
    while (probe.running) {
        pool = objc_autoreleasePoolPush();
        id event = MSG(id, id, SEL, NSUInteger, id, id, BOOL)(probe.application,
                                                              sel("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                                                              ~(NSUInteger)0, distant_future, (id)NSDefaultRunLoopMode, YES);
        if (event != NULL) {
            NSUInteger type = MSG(NSUInteger, id, SEL)(event, sel("type"));
            if (type == EVENT_APPLICATION_DEFINED) {
                request_repaint();
            } else {
                MSG(void, id, SEL, id)(probe.application, sel("sendEvent:"), event);
            }
        }
        objc_autoreleasePoolPop(pool);
    }
    char line[1024];
    fetch_describe(line, sizeof line);
    fprintf(stderr, "probe: %s\nprobe: %lu frames, last render %.2f ms, blit %.2f ms; bye\n", line, probe.frame_count,
            probe.render_ms, probe.blit_ms);
    surface_release(&probe.surface);
    return 0;
}

int main(int argument_count, char **arguments) {
    bool fetch_only_mode = argument_count >= 2 && strcmp(arguments[1], "--fetch-only") == 0;
    bool self_check_mode = argument_count == 2 && strcmp(arguments[1], "--self-check") == 0;
    if (argument_count >= 2 && !fetch_only_mode && !self_check_mode) {
        fprintf(stderr, "usage: %s [--self-check | --fetch-only [url]]\n", arguments[0]);
        return 64;
    }
    load_libraries(!fetch_only_mode);
    fprintf(stderr, "probe: libraries loaded (%s)\n", fetch_only_mode ? "objc, CoreFoundation, Foundation" : "all");
    if (fetch_only_mode) {
        return fetch_only(argument_count >= 3 ? arguments[2] : "https://example.com/");
    }
    if (self_check_mode) {
        return self_check(true) == 0 ? 0 : 1;
    }
    // Before anything is called: a wrong cast below may crash, and this line says which.
    self_check(false);
    return run_window();
}
