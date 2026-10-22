# Browser probe on a Mac: run checklist

`browser-mac-probe.zip` holds `BrowserProbe.app`, a toolchain probe, not the browser: one window
that draws text with CoreText into pixels the program owns, shows keyboard, mouse and scroll
events, and fetches https://example.com/ through macOS's own HTTPS stack. It was built on Linux
and has never run on a Mac. Everything below is what the build could not check.

Takes about ten minutes. Steps 3 and 4 need Terminal (Applications > Utilities > Terminal).

## 1. Note the machine

Apple menu > About This Mac: the chip (Apple M1/M2/... or Intel) and the macOS version.

## 2. Unzip

Double-click the zip (Archive Utility), or in Terminal: `ditto -x -k browser-mac-probe.zip .`
You get `BrowserProbe.app` and this file.

If the zip came through a web browser, AirDrop, Mail or Messages, macOS has marked it as
downloaded ("quarantine"); step 6 deals with that. Steps 3-5 work either way.

## 3. What macOS sees (Terminal, in the folder with the app)

```
xattr -l BrowserProbe.app
file BrowserProbe.app/Contents/MacOS/browser-probe
codesign -dv --verbose=4 BrowserProbe.app/Contents/MacOS/browser-probe
codesign --verify --verbose BrowserProbe.app
spctl --assess --type execute -vv BrowserProbe.app
```

Expected:
- `xattr`: nothing, or `com.apple.quarantine: ...` if downloaded through a browser.
- `file`: "Mach-O universal binary with 2 architectures: [x86_64 ...] [arm64 ...]".
- `codesign -dv` on Apple Silicon: `Identifier=browser-probe`, `Signature=adhoc`, a line with
  `flags=0x20002(adhoc,linker-signed)` and `hashes=5+0`, `TeamIdentifier=not set`. On an Intel
  Mac it reports the x86_64 slice: "code object is not signed at all" (fine on Intel).
- `codesign --verify` on the bundle: probably a complaint (the signature covers the program
  but not Info.plist; nothing seals the bundle). Copy whatever it prints.
- `spctl`: "rejected" is expected (not notarized). It only matters for quarantined launches.

## 4. Self-check and network, no window

```
./BrowserProbe.app/Contents/MacOS/browser-probe --self-check ; echo "exit $?"
```

Expected: one `probe: self-check ok ...` line per method, then
`probe: self-check: 71 methods, 71 match, 0 MISMATCH, 0 not found` and `exit 0`. This compares
how the probe calls each macOS method with how macOS says the method is declared. A `MISMATCH`
line is a bug in the probe (send it); a few `NOT FOUND` lines for NSURLSession classes may be
harmless (macOS can implement those on hidden subclasses).

```
./BrowserProbe.app/Contents/MacOS/browser-probe --fetch-only ; echo "exit $?"
./BrowserProbe.app/Contents/MacOS/browser-probe --fetch-only http://example.com/ ; echo "exit $?"
```

Expected: `probe: libraries loaded (objc, CoreFoundation, Foundation)`, then one line like
`fetch https://example.com/: HTTP 200, 1256 bytes, text/html, h2, TLS 1.3, 180 ms`, and `exit 0`.
The byte count is example.com's page size today; any 200 with roughly a kilobyte is right. The
second command checks that plain http:// is allowed (Info.plist's App Transport Security key).

If the shell prints `Killed: 9` with no output at all: macOS refused the signature. Go to step 7,
then come back.

## 5. The window, from Terminal (so its log is visible)

```
./BrowserProbe.app/Contents/MacOS/browser-probe
```

A 960x640 window "Browser probe" with a blue header opens in front. Check, in order:

1. The header is white text on blue, sharp, not blurry or doubled. The numbered lines lower down
   are drawn the same way (glyph by glyph, blended by our own code).
2. First grey line: `arm64` on Apple Silicon (`x86_64` on Intel), your macOS version, `backing
   scale 2.0` on a Retina screen (1.0 on a plain external display), and a surface twice the
   window size in pixels on Retina.
3. The fetch line turns into `HTTP 200, ... bytes, text/html, h2 (or http/1.1), TLS 1.3 (or
   1.2), N ms` within a second or two.
4. Type a few letters, including Turkish ones (ğ ü ş ı ö ç İ). They appear on both the
   `CTLineDraw:` and the `glyph masks:` line, looking the same. Backspace removes one
   character. The `last event:` line shows `keyDown keyCode ... chars "..."`. An emoji (Ctrl+Cmd+
   Space) is expected to be in colour on the first line and grey or blank on the second: the
   mask path carries coverage only, and that difference is worth a screenshot.
   (Accented letters made with dead keys or the Option key may not compose: the probe reads raw
   key events, the real skin will use the system text input.)
5. Move the mouse: the `mouse (x, y) pt` numbers follow it, (0, 0) at the window content's
   top-left. Click: a red square appears where you clicked; right-click shows button 1;
   double-click shows count 2.
6. Scroll with the trackpad and, if you have one, a mouse wheel: the numbered block moves
   under the status lines; the scroll line says `precise, trackpad` or `lines, wheel`.
7. Resize the window, go full screen (green button), come back. The text stays sharp and
   reflows to the new width; nothing is stretched. With two displays, drag the window across:
   the backing scale follows the display.
8. Leave it full screen for a moment and note `previous frame: render ... ms, blit ... ms`.
9. Quit with Cmd+Q. Run it again and close it with the red button instead. Both should end
   with `probe: ... frames, last render ... ms, blit ... ms; bye` in Terminal.

## 6. Launch it like an app

Double-click `BrowserProbe.app` in Finder. If it was not downloaded through a browser, it opens
like step 5 (without the Terminal log). If it was, Gatekeeper stops it, because it is not
signed by a registered developer and not notarized:

- macOS 15 Sequoia and later: the dialog says it was not opened. Click Done, open System
  Settings > Privacy & Security, scroll to "BrowserProbe.app was blocked...", click Open
  Anyway, authenticate, then Open.
- macOS 11-14: Control-click (or right-click) the app > Open > Open.
- Either version, from Terminal instead: `xattr -dr com.apple.quarantine BrowserProbe.app`
- "BrowserProbe.app is damaged and can't be opened": the same quarantine problem on Apple
  Silicon; the `xattr -dr` line fixes it.

## 7. Only if step 4 or 5 died with `Killed: 9` or a signature error

Re-sign the bundle on the Mac (codesign comes with macOS), check, and retry step 4:

```
codesign --force --sign - BrowserProbe.app
codesign --verify --deep --strict --verbose=2 BrowserProbe.app
```

Say whether this was needed: it decides whether the Linux build must write a full bundle
signature itself (it writes only the linker's signature of the program today).

## 8. Optional, Apple Silicon only: the Intel slice under Rosetta

```
arch -x86_64 ./BrowserProbe.app/Contents/MacOS/browser-probe --fetch-only
arch -x86_64 ./BrowserProbe.app/Contents/MacOS/browser-probe
```

Same results as steps 4 and 5, with `x86_64` on the first grey line. macOS offers to install
Rosetta if it is missing; skip this step if you would rather not.

## What to send back

- chip and macOS version (step 1)
- the Terminal output of steps 3, 4 and 5 (every line starting with `probe:` matters, the
  `self-check` lines most of all)
- a screenshot of the window after step 5.6 (Cmd+Shift+4, Space, click the window)
- the render/blit numbers at full screen (step 5.8)
- which launch path worked in step 6, and whether step 7 was needed
- anything that looked wrong: blurry or misplaced text, missing letters, wrong mouse
  coordinates, scroll going the wrong way, a crash (if macOS shows a crash report, its first
  ~60 lines)
