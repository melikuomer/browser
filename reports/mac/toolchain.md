# macOS toolchain spike (#71)

**Status: built and statically verified on Linux; nothing has run.** There is no Mac and no
macOS emulator on this VM, so every runtime claim below is either checked statically (with the
log that shows it) or labelled as believed/unverified with the checklist step that settles it.
The owner's run checklist is `reports/mac/run-checklist.md` (also inside the zip).

## What was built

| artifact | size | notes |
|---|---|---|
| `out/mac/arm64/browser-probe` | 71,152 B | ad-hoc linker signature, 5/5 page hashes verified |
| `out/mac/x86_64/browser-probe` | 49,768 B | unsigned (Intel Macs do not require it) |
| `out/mac/BrowserProbe.app/Contents/MacOS/browser-probe` | 153,072 B | universal: x86_64 at 16384, arm64 at 65536 |
| `out/browser-mac-probe.zip` | 38,547 B | the .app + RUN-CHECKLIST.md, Unix modes kept |

Sizes from `logs/130820-c71-build-macos.log`; the final build (`logs/131537-c71-build-macos-final.log`)
gave the same zip, sha256 `2a44e0e5f2db8fc33ee329c2a1c65f9cd019eb44a4b9fe33d777cbea7e5d714a`.
Rebuild with `scripts/build-macos.sh`: 0.7 s wall with zig's compile cache warm (cold not timed);
two builds in a row are byte-identical (`logs/130142-c71-build-macos-repeat.log`).

- `src/platform/macos/probe.c` — the probe: a window, CoreText text drawn into a BGRA buffer the
  program owns and blitted, key/mouse/scroll events, an HTTPS fetch through the OS stack, a
  font-metrics table like the one Android hands the core, and a self-check of its own message
  casts. Modes: no arguments (window), `--self-check`, `--fetch-only [url]` (no AppKit).
- `src/platform/macos/Info.plist` — the bundle (`dev.meliksah.browser.probe`, minimum 11.0,
  `NSHighResolutionCapable`, `NSAllowsArbitraryLoads` for plain http).
- `scripts/build-macos.sh` — the whole build, six numbered steps, every check fails the build.
- `scripts/macos-tool.py` — what Linux lacks: `lipo` (fat header), `check` (load commands and a
  page-by-page re-hash of the embedded code signature), `zip` (Unix modes, fixed timestamps),
  `plist`.

## How a Mac binary gets made here

zig 0.17 ships, for macOS, the libc headers and `libSystem.tbd` (a text stub listing what
`/usr/lib/libSystem.B.dylib` exports: libc, pthreads, libdispatch, dyld's dlopen/dlsym, the
blocks runtime). Nothing above libSystem: no AppKit, Foundation, CoreGraphics, CoreText or
libobjc headers or stubs, and the SDK's licence keeps it off the VM. So the probe links
libSystem only and reaches the rest at run time:

- `load_libraries` (`src/platform/macos/probe.c:489`) dlopens libobjc, CoreFoundation,
  Foundation, CoreGraphics, CoreText and AppKit by their documented paths and dlsyms each C
  function and constant into a pointer of our own declared type. The declarations are X-macro
  lists, so each name and prototype is written once. A failed dlsym prints the name and exits 2;
  a failed framework dlopen retries the versioned install name (`Versions/A` or `C`) first
  (`probe.c:464`).
- Objective-C: classes by name (`objc_getClass`), selectors by name, and every message through
  `objc_msgSend` cast to the method's exact C prototype (`MSG(...)`, `probe.c:250`). Calling it
  as variadic would be wrong on arm64 (variadic arguments go on the stack). Our own classes
  (view, window delegate, app delegate, URL session delegate) are built with
  `objc_allocateClassPair` + `class_addMethod`, methods being plain C functions.
- ABI traps, each handled where it bites: `BOOL` is `bool` on arm64 and `signed char` on x86_64
  (checked from clang's `__OBJC_BOOL_IS_BOOL`); methods returning `NSRect` (32 bytes) use
  `objc_msgSend_stret` on x86_64 and plain `objc_msgSend` on arm64, where `_stret` does not exist
  (`view_bounds`, `probe.c:404`); `NSPoint` (16 bytes) and `CGFloat` returns are plain
  `objc_msgSend` on both.
- No blocks are created. NSURLSession is driven by a delegate; the one block AppKit hands us
  (didReceiveResponse's completion handler) is called through the documented block layout
  (`probe.c:561`).
- Event loop: `[NSApp run]` once so AppKit finishes launching normally, stopped from
  `applicationDidFinishLaunching:` (`probe.c:1200`), then our own loop around
  `nextEventMatchingMask:untilDate:inMode:dequeue:` (`probe.c:1468`). Background threads wake it
  by posting an application-defined NSEvent (`wake_main_loop`, `probe.c:530`). Cmd+Q is turned
  into "leave our loop" instead of AppKit's `exit()` (`probe.c:1214`).
- Pixels: one 32-bit premultiplied BGRA buffer, the format of the raster lane's `raster.h` and a
  Win32 DIB. CoreText draws into it through a CGBitmapContext over the same memory; per-glyph
  coverage masks come from an 8-bit gray context and are blended by our own loop
  (`glyph_mask` / `blend_mask`, `probe.c:844`, `probe.c:909`), the shape of `raster.h`'s
  `RasterGlyphFunction`. The blit wraps the buffer in a CGImage without copying and draws it in
  `drawRect:` (`probe.c:1071`).

The alternative named in the brief, hand-written `.tbd` stubs, also works: a 9-line libobjc stub
and an AppKit.framework stub linked with zig for both archs and produced the expected
`LC_LOAD_DYLIB` entries (tested by hand, `/tmp/macspike/tbd`, PROGRESS.md 12:55). Kept dlopen:
on a machine we cannot test, a wrong guess about an install name or an export fails at dyld load
time with no output from us, whereas a dlsym failure prints the missing name; and `--fetch-only`
can skip AppKit entirely. The cost is the pointer table and the loader (67 lines with comments, `probe.c:460-526`). Revisit if the
skin's import list grows past what a table is comfortable for.

## Verified statically

1. Both slices compile with `-std=c11 -O2 -Wall -Wextra -Werror` (`logs/130820-c71-build-macos.log`).
2. Each imports only `/usr/lib/libSystem.B.dylib`; the link fails on any symbol the tbd lacks
   (checked with a deliberately undefined function: "error: undefined symbol").
3. Our 10 libobjc prototypes plus `BOOL`, `NSInteger`, `NSUInteger` match zig's copy of Apple's
   public objc headers, by `_Static_assert` on each arch (build step 1).
4. Mach-O: `MH_EXECUTE`, PIE, `LC_MAIN`, `LC_BUILD_VERSION` platform macos minos 11.0 sdk 27.0,
   dylinker `/usr/lib/dyld`, classic dyld binding (no chained fixups at this minimum).
5. arm64 code signature: `LC_CODE_SIGNATURE` present; one SuperBlob with one CodeDirectory,
   version 0x20400, flags adhoc|linker-signed, SHA-256, 16 KB pages, identifier `browser-probe`,
   exec segment flagged main binary, no special slots (Info.plist not bound), no CMS blob, no
   team. All 5 page hashes recomputed from the file and equal; `codeLimit` equals the signature
   offset. The checker itself was tested: one flipped byte gives "4/5 match" and exit 1
   (`logs/130021-c71-checker-negative.log`).
6. Universal header agrees across our checker, `file` and `llvm-objdump --universal-headers`.
7. Info.plist parses and names an executable present at `Contents/MacOS/browser-probe`; the zip
   lists mode 755 for it and passes its CRC test.
8. No local paths in the binaries (linked with `-Wl,-S`; the build fails if `$HOME` appears).
9. The self-check's encoding normalizer: 11 host cases, 0 failures, for each BOOL flavour
   (`logs/130755-c71-normalize-encoding-host-test.log`; sample strings written in the runtime's
   format, not captured from a Mac).
10. Every selector the probe sends is in the self-check table and vice versa (71; cross-checked
    by script, PROGRESS.md 13:08).
11. The existing core: QuickJS-ng and 18 of 19 `src/c` files compile unchanged for
    aarch64-macos; with a throwaway shim for `script_cache.c` all 21 objects link into a dylib
    whose 103 imports resolve in libSystem (`logs/131341-c71-core-link-aarch64-macos.log`).

## Not verified: what is believed, and what settles it

| claim | why believed | settled by (checklist) |
|---|---|---|
| The 71 message casts match the real methods | written from Apple's documentation; `--self-check` compares each with `method_getTypeEncoding` on the Mac | step 4 |
| The dlsym'd C function prototypes (CoreFoundation, CoreGraphics, CoreText, 34) and constants are right | from Apple's documentation; no headers here to compare against, and no runtime encoding exists for C functions | steps 4-5 (a wrong one crashes or draws garbage) |
| dlopen of `/System/Library/Frameworks/X.framework/X` finds the framework in the dyld shared cache on macOS 11+ | it is the documented way to test for a framework since 11.0; versioned-path fallback is built in | step 4 (a fallback prints a line) |
| The kernel accepts the zig linker's ad-hoc signature on Apple Silicon | same structure Apple's own linker writes for arm64 (adhoc + linker-signed CodeDirectory, verified above) | step 4 (`Killed: 9` if not) |
| LaunchServices launches the bundle although the signature does not bind Info.plist or seal resources | common for hand-assembled bundles; not verified | steps 6-7 |
| Gatekeeper: quarantined download is blocked; Sequoia+ needs System Settings > Open Anyway, older Control-click > Open; `xattr -dr com.apple.quarantine` clears it | Apple's documented behaviour | step 6 |
| `postEvent:atStart:` is safe from a background thread | GLFW's empty-event wakeup relies on it | step 5.3 (fetch line updates) |
| CoreText draws into an 8-bit DeviceGray context with subpixel positioning and no smoothing | documented context options; not run | step 5.1 (header and numbered lines) |
| `negotiatedTLSProtocolVersion` exists only on newer systems | guarded by `respondsToSelector:` | step 4 (`TLS ?` when absent) |
| Frame cost (render + blit) is acceptable | not measured; the probe prints it | step 5.8 |
| zig's `sdk 27.0` in LC_BUILD_VERSION makes AppKit apply its newest linked-on-or-after behaviours | that is what the field means; harmless for the probe | step 5 |

## Code signing on Apple Silicon, in short

The kernel refuses to run arm64 code without a valid signature; an ad-hoc one (no certificate)
suffices locally. zig's linker writes one for arm64 automatically and, verified above, it is
valid page by page. The x86_64 slice is unsigned, which Intel Macs accept. What zig does not
write is a *bundle* signature (Info.plist hash in special slot -1, `_CodeSignature/CodeResources`
in slot -3). If step 4 or 6 shows macOS wants one, two ways: the owner runs
`codesign --force --sign - BrowserProbe.app` on the Mac (codesign ships with macOS), or
`macos-tool.py` learns to write the special slots and CodeResources itself (a few dozen lines:
rebuild the CodeDirectory with 3 special slots inside the linker-reserved signature space, or
grow `__LINKEDIT`). Neither notarization nor a Developer ID is possible without an Apple
developer account, so every download through a browser will be quarantined; transferring by
`curl`, `scp` or a USB stick avoids the quarantine flag.

## Plan for the real skin (after #67 and #70)

#67 has not written the platform interface yet, so this maps the calls its brief lists (fetch,
timers/wakeups, storage, clock, font metrics, frame present, input) plus `raster.h`'s glyph and
image callbacks. Re-check the names once #67 lands.

| platform call | macOS API | thread / lifetime | sharp edges |
|---|---|---|---|
| fetch(request) -> streamed response events | NSURLSession data task with a delegate, ephemeral configuration, no cookie storage or URL cache (probe `fetch_start`): response (status, `allHeaderFields`, read with `CFDictionaryGetKeysAndValues`), data chunks (`bytes`/`length`, copied into the page-load arena), completion/error. Method, body and headers on NSMutableURLRequest; cancel with `[task cancel]` | callbacks on the session's serial queue; copy out, then wake the consumer | NSURLSession decodes Content-Encoding itself (as Android's HttpURLConnection does) and adds headers it is not given (User-Agent, Accept-Language, Accept-Encoding): set them all. Redirects: implement `willPerformHTTPRedirection:...` and call its handler with nil so the 3xx and its Set-Cookie reach the core's jar. Plain http needs `NSAllowsArbitraryLoads`. |
| timers / wakeups | main loop's `untilDate:` = next deadline; cross-thread wake = application-defined NSEvent (probe); other threads: `pthread_cond` | main thread owns the loop | one wake per state change, not per data chunk |
| persistent storage (session, cookies, pages, script cache) | POSIX files under `~/Library/Application Support/dev.meliksah.browser/` and `~/Library/Caches/dev.meliksah.browser/` | process | `fsync` on macOS does not flush the drive cache: use `fcntl(fd, F_FULLFSYNC)` before the rename where the Android code relies on fsync for durability |
| clock | `clock_gettime(CLOCK_MONOTONIC)` (keeps counting through sleep) or `CLOCK_UPTIME_RAW` (stops); `CLOCK_REALTIME` for wall time | any | pick per use: timers want uptime, performance.now() is a choice |
| font metrics provider (Dom.setFontMetrics table) | CoreText: system UI font, bold via `CTFontCreateCopyWithSymbolicTraits`, monospace via `kCTFontUIFontUserFixedPitch`, italics via the italic trait; `CTFontGetGlyphsForCharacters` + `CTFontGetAdvancesForGlyphs` at 100 pt (probe `font_table_build`, `probe.c:703`); Ahem from the bundle's Resources via `CTFontManagerCreateFontDescriptorFromData` | process | measuring and drawing must use the same faces and sizes, as on Android |
| glyph source (`RasterGlyphFunction`) | `glyph_mask` as in the probe; add a mask cache keyed by code point, face, size and quarter-pixel phase, and one fallback font per script | window (masks depend on backing scale) | colour emoji: CoreText draws them as colour bitmaps, `raster.h` takes coverage only (raise with the raster lane). Per-code-point glyphs mean no shaping (Arabic, Indic, ligatures, kerning), same limit as the core's layout today |
| image source (`RasterImageFunction`) | stb_image (`image.c`) as now; formats Android decodes with ImageDecoder (#67 will name them) via ImageIO: `CGImageSourceCreateWithData` + `CGImageSourceCreateImageAtIndex`, drawn into an RGBA CGBitmapContext over our memory | page | ImageIO is one more dlopen |
| frame present | probe path: CGImage over our pixels (no copy) drawn in `drawRect:`; partial redraw with `setNeedsDisplayInRect:` | main thread; pixels window lifetime | if step 5.8's blit is too slow at full screen: layer `contents` or an IOSurface-backed layer |
| input events in | view overrides as in the probe; text through `NSTextInputClient` (add the protocol with `class_addProtocol`, call `interpretKeyEvents:` from `keyDown:`) so IME, dead keys, Option-compose and the emoji picker work; `NSCursor` for link/text cursors; menu key equivalents for Cmd+L/T/W/R/[/] | main thread | `firstRectForCharacterRange:actualRange:` returns NSRect: as an IMP we write it as a normal struct-returning C function, which is what x86_64's `_stret` caller expects |
| clipboard | `NSPasteboard generalPasteboard`, `clearContents` + `setString:forType:` / `stringForType:` with `public.utf8-plain-text` | main thread | |
| locale, User-Agent | `CFLocaleCopyPreferredLanguages` for Accept-Language and navigator.languages; UA in Chrome's macOS shape, which freezes the OS part at `Intel Mac OS X 10_15_7` even on Apple Silicon | process | |
| crash log | `sigaction` path of `error_log.c` unchanged (POSIX); export by revealing the file in Finder (`NSWorkspace activateFileViewerSelectingURLs:`) | process | |
| background threads | pthreads as now (`script_cache.c` writer) | | lower the writer with `pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0)`; the Linux `setpriority` line is `#ifdef __linux__` already |

Order of work for the skin item:

1. Port fixes in the core, two lines, in whichever lane owns `src/c` then: `script_cache.c:39`
   includes `<sys/syscall.h>` unconditionally (guard it with `__linux__`, where its only use at
   `:355` already is), and `:219` reads `st_mtim` (macOS: `st_mtimespec`).
2. `src/platform/macos/skin.c`, one file: the probe's loader, message casts and self-check
   table, event loop, NSURLSession delegate and glyph source, implementing #67's interface.
3. `scripts/build-macos.sh` grows to compile `src/c/*.c` (minus `jni_bridge.c`) and QuickJS per
   arch, the same checks, the bundle with `Resources/Ahem.ttf` (and an icon later: `.icns` is a
   simple container, writable from Python).
4. Host tests stay the safety net for the core (it is platform-free); the Mac-only part is the
   checklist plus `--self-check`.
5. Decide the signing question from the probe's step 7 before the first skin build.

## Sharp edges found on the way

- zig defaults to `minos 15.0`; the target must say `aarch64-macos.11.0` to run on older Macs
  (11.0 is the lowest it accepts for arm64).
- zig writes `LC_MAIN` with a 16 MB main-thread stack, and a debug map naming the build
  machine's paths unless linked with `-Wl,-S`; stripping afterwards would invalidate the arm64
  signature, so it has to be the linker flag.
- `objc_autoreleasePoolPush/Pop` are not in Apple's public headers; they are the functions clang
  emits for `@autoreleasepool`, so their ABI is stable. Every background callback opens a pool.
- `NSEvent` raises an Objective-C exception (which ends the process here) for accessors that do
  not apply to the event type, e.g. `characters` on flagsChanged; the probe only asks per type
  (`view_event`, `probe.c:1126`).
- Class clusters: `--self-check` may report NSURLSession methods "not found" on the public class
  because they live on private subclasses; that is reported, not failed.
