# raster.c: a software renderer for the display list (#70)

Status (2026-10-22, branch `raster`): src/c/raster.{h,c} paints every item kind of the current
display list into a 32-bit premultiplied BGRA framebuffer, plus two proposed kinds (styled
borders, opacity groups) that layout.c does not emit yet. Unit suite `raster` 113/0/0 (zig cc,
and gcc with ASan+UBSan+float-cast-overflow). Against the Java2D reference painter on 11 saved
site fixtures at 412 px @2x and 1920 px @1x, 22/22 pass at the stated tolerance. A frame of the
fixtures takes 0.24-1.05 ms at 412x915 @1x, 2.2-7.3 ms at 1082x2402 (412x915 at the phone's
2.625x) and 1.5-4.8 ms at 1920x1080 (host, clang -O2, medians, measured under shared load: see
"Noise"). Nothing in Java or the Android build changed; `tests/RasterReference.java` is a new
test-only file.

Commits: f85850d (first version), bd9170c (speed pass, N1 hardening), and the commit carrying
this report (covering-rect skip, run.sh suite, report).

## The interface (src/c/raster.h)

```c
int raster_draw(const RasterTarget *target, const RasterView *view, const RasterPlatform *platform,
                const char *list, size_t length, Arena *frame, RasterStats *stats);
```

- **Target**: `uint32_t` pixels `0xAARRGGBB`, premultiplied, any stride. On a little-endian
  machine the bytes are B, G, R, A: a Win32 32-bpp top-down DIB section is drawn into directly.
  (The same layout is CoreGraphics' `kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little`,
  for the macOS lane, #71.)
- **View**: device px per CSS px, scroll in CSS px (fixed layers ignore it), a background colour.
- **Platform callbacks**: `glyph(code point, TEXT_* face flags, size in device px, subpixel
  quarter) -> coverage mask + bearings + advance` and `image(index, generation) -> RGBA
  premultiplied pixels` (the format image.c's `DecodedImage` already holds). A NULL glyph
  callback skips text; a missing image draws the phone's grey placeholder (IMAGE) or nothing
  (PATTERN).
- **Lifetimes**: raster.c has no globals and makes no allocator call (`grep` finds no
  malloc/calloc/realloc/free in it). Every byte of scratch (clip stack, edges, one row of
  coverage cells, image sample tables, opacity group buffers) is pushed into the caller's frame
  arena. `RasterStats.scratch_bytes` reports it: 3.5-45 KB per frame on the fixtures (largest:
  marginalia at 1920x1080), so a frame arena with a 1 MB first chunk resets with no malloc per
  frame (test `scratch_in_frame_arena`). Glyph masks belong to the platform and only need to live
  until the next glyph call. No globals means a skin can paint off its UI thread.

## What it draws, and how

Rules follow the phone's painter (`PageView.java`), the shipped product, rather than the Java2D
reference where the two differ:

| item | painting |
|---|---|
| RECT fill | edges snapped to whole device px; a fast store / blend loop |
| RECT round / oval | at real coordinates, anti-aliased; radius in quarter px, 0 = the controls' 2 px; radii scaled down to fit (CSS overlap rule; same as Skia for one radius) |
| RECT outline | a 1 CSS px ring centred on the edges (snapped for plain rects) |
| CLIP_PUSH / POP | snapped rect, intersected with the current clip; unbalanced pops ignored |
| LAYER | fixed: viewport coordinates (no scroll); scrolling: page coordinates |
| TEXT | one glyph-callback call per code point (UTF-8, malformed bytes -> U+FFFD), pen at real x, baseline snapped, quarter-pixel subpixel offset passed to the platform; underline / strike as the reference draws them (1 CSS px, baseline+2 / -0.3 em) |
| IMAGE | bilinear, pixels whose centre is inside the box; placeholder 0xFFF1F3F4 without pixels |
| PATTERN | tile grid from a snapped origin, repeat-x/-y per the item, one-to-one copy when the tile is the image's size, else bilinear with wrap |
| PATH | fill (non-zero / even-odd) then stroke (butt/round/square caps, miter/round/bevel joins, miter limit 4 as SVG and Android) |
| LINK | nothing (hit testing only) |
| BORDER (proposed, 10) | per-side widths (snapped, at least 1 device px), colours and styles; elliptical radii, inner radii = outer minus widths; sides meet on the outer-to-inner corner line; solid, dashed (3x width, gaps fitted so each side starts and ends on a dash), dotted (round dots), double (outer and inner thirds), inset/outset/groove/ridge (two-tone) |
| OPACITY / OPACITY_END (proposed, 11/12) | the group is drawn into a clip-sized buffer and composited once; alpha 0 skips the content, 255 passes through |

**One rasterizer for every shape that is not a snapped rect.** The shape becomes line edges in
device px; for each row, every edge crossing it adds the signed area it sweeps to a row of
cells as differences, and a running sum along the row is then each pixel's covered area (the
accumulation scheme popularised by font-rs). The fill rule is applied to that sum. For one
contour this is exact area coverage; where contours of opposite winding share a pixel, the
areas cancel and that pixel is too light (one such pixel in the whole diff below). Each row
keeps the cell ranges its edges touched; between ranges the sum is constant, so interiors are
filled as spans. Curves are flattened to 0.05 px (the chords lie inside the curve, so this bounds
how much lighter an edge pixel can be: 13/255); circle polygons for caps, joins and dots use the
radius that gives them the circle's area. Strokes are one polygon per segment, join and cap,
all wound the same way and filled non-zero in one pass: overlaps add up instead of cancelling,
and there are no seams because no piece is blended on its own (test
`stroke_overlap_blends_once`).

**Covering rect.** Before drawing, one pass over the list finds the last opaque rect that
covers the whole target outside any clip or group; everything before it, the background fill
included, is skipped (counted as culled). Pages paint html/body backgrounds the size of the
page, often several deep (GitHub's list starts with five page-sized fills), and each of those
was a full-target pass.

## Format additions (src/c/layout.h), not emitted yet

`DISPLAY_BORDER = 10` (88 bytes: box, widths, colours, a style byte per side, 8 radii) and
`DISPLAY_OPACITY = 11` / `DISPLAY_OPACITY_END = 12` (8 bytes each). raster.c draws them and the
unit tests drive them; layout.c does not emit them, because `DisplayList.parse` throws on a kind
it does not know and Java is out of scope here. Until the phone's painter learns them, borders
arrive as four filled RECTs (square corners under a rounded background) and CSS `opacity` is
not painted at all (layout applies it only inside SVG). Emitting them is a layout.c change plus
DisplayList/PageView (and Screenshot) learning the two kinds.

## Hostile lists (bug hunt m17, note N1)

The coordinator relayed N1 during this item: PATH items can carry inf (`d='M0 0L1e39 5'`,
`transform='scale(1e30)'`), the format promises no finiteness, and a hand-written rasterizer
converting such a value with `(int)` is undefined behaviour. What raster.c does:

- Every coordinate is clamped to +-2^24 device px before any integer conversion; NaN becomes the
  negative limit, so a box with a NaN edge is empty. N1's own two cases were already handled by
  this in the first version (tests `path_with_inf_point`, `path_scaled_past_float_range` pass on
  the old code too).
- Found while auditing the casts, and fixed with a red test: an edge whose height underflows to
  a denormal while its width is large (`(0,0)-(1e7,1e-40)`) has dx/dy = inf, so x at the row
  top was `0 * inf = NaN`, and `(int)NaN` indexed the cell row: SIGSEGV in a forked child under
  zig cc, "nan is outside the range of representable values of type 'int'" under gcc UBSan
  (`logs/132018-raster-n1-red.log`). Now each edge's slope is computed once and an edge with a
  non-finite slope is dropped (its height is under 1e-31 px), and x is clamped to the edge's own
  range. Test `path_denormal_height_edge`.
- Edge tables are bounded: at most 2^19 points and 2^19 edges per shape; over that the shape is
  not drawn and `RasterStats.dropped` counts it. Without the cap, one 9000-cubic path took 159 MB
  of frame arena (`logs/132319-raster-n1-red-variants.log`); with it, under 40 MB and dropped.
  Test `shape_over_edge_budget_dropped`.
- A cubic whose control points all lie outside the clip (grown by 4 stroke half-widths, a miter
  tip's reach) becomes its chord: the curve and the chord bound a region with no visible pixel,
  so every visible pixel's winding is unchanged. Without it, 2000 off-screen cubics cost 32.5 MB
  and the stroke was dropped (`logs/132404-raster-n1-chord-red-green.log`). Test
  `offscreen_cubics_flatten_to_chords`.
- Glyphs over 16384 device px and text with a non-finite pen are skipped (the sanitizer caught a
  NaN cast I had introduced in the speed pass; never committed).

## Tests

**Unit suite** (`tests/test_raster.c`, in `tests/run.sh` as `raster`): 113 checks. Rect snapping
at 1x/2x, alpha blending; nested clips, pop restores, unbalanced pops, culling; scroll and fixed
layers; the covering-rect rule and its four exceptions (inside a clip, translucent, inside a
group, scrolled partly away); rounded-rect, pill, oval and outline areas against the formula
(within 0.2-0.3 %); a pentagram under non-zero and even-odd (the difference is the inner
pentagon's area within 0.5 %), squares with holes wound both ways; edge coverage is area (an
edge at x = 10.25 leaves 3/4 of the pixel); a slanted triangle's ink equals its area within 1 px;
a circle from four cubics within 0.3 %; caps and joins by area (miter - bevel = 12.5 px^2 for a
10 px right angle); miter limit; zero-length subpaths; one-alpha strokes over self-crossings;
opacity groups (composited once, nested multiply, 0 and 255); borders (ring area, side colours
and the corner diagonal, widths, radii and inner radii, dashed, dotted, double, inset, none);
text through a box-glyph callback (snapped baseline, advances, subpixel quarters, UTF-8 2-4
bytes and malformed, underline extent, scale, clip, culling); images (corners keep source
pixels, filtered middle, placeholder); patterns (grid origin, repeat-x only, no repeat, scaled
tile); malformed lists (bad magic, short header, truncated item, unknown kind, count past the
end, lying path data); hostile numbers; the N1 cases; scratch staying in the frame arena's
first chunk.

Result: `suite raster: passed 113 failed 0 skipped 0` with zig cc (clang 22.1.8) and with gcc
14.2 under `-fsanitize=address,undefined,float-cast-overflow`
(`logs/133022-raster-units-covering.log`).

**Pixel diff against Java2D** (`tests/raster-diff.sh`; `tests/run.sh` runs it on hackernews,
github and kagi as suite `raster_diff`). `tests/raster_fixtures.c` parses each saved site fixture
with its saved sheets (no scripts: what is compared is the painters, so the page's own state
does not matter), lays it out at the width with metrics from the test font, writes the list
(`.bdl`) and raster.c's picture of it; `tests/RasterReference.java` paints the same bytes with
`Screenshot.render` (the reference painter, unmodified) at the same size and compares. Pixels
are split into three buckets:

- **text** (every TEXT item's box, plus an em per code point the font lacks): compared apart
  and not held to the tolerance. The glyphs come from different rasterizers (FreeType inside the
  JDK, stb_truetype in the C test font, `tests/raster_font.h`); bold is synthesized differently
  and italic not at all in the test font. Reported: mean |difference| and the ink ratio (sum of
  darkness, raster.c / Java2D), which says whether text is in the right place at the right
  weight.
- **strokes** (a band around every RECT_OUTLINE, the box of every stroked PATH): reported apart.
  Java2D's default stroke control moves a stroke half a device pixel, measured: a 1 CSS px
  outline on whole pixels at 2x comes out `127 0 128` by default and `0 0` with
  `KEY_STROKE_CONTROL = STROKE_PURE`, which is what raster.c (and Skia on the phone) draw.
  Screenshot.render sets no such hint, and changing it is outside this item.
- **everything else** must match: a pixel matches when no channel differs by more than
  **16/255**, and a fixture passes when **99.99 %** of its pixels match. 16/255 because Java2D's
  rasterizer (Marlin) samples 8 sub-rows per pixel, so a horizontal edge at a fractional y is
  quantized to 1/8 of coverage, up to 1/16 (16/255) from the exact area raster.c computes.
  Measured on a GitHub icon: edge at y 783.3125, exact coverage 0.6875 = 175, raster.c 175,
  Java2D 191 (6 of 8 sub-rows).

Result (`logs/133348-raster-diff-all.log`), first 2400 CSS px of each page:

| fixture | 412 @2x: exact / <=16 / max | text ink | 1920 @1x: exact / <=16 / max | text ink |
|---|---|---|---|---|
| hackernews | 100.000 % / 100 % / 0 | 0.997 | 100.000 % / 100 % / 0 | 0.980 |
| github | 99.849 % / 99.9999 % / 19 | 1.000 | 99.945 % / 100.0000 % / 65 | 1.001 |
| wikipedia | 100.000 % / 100 % / 0 | 0.993 | 100.000 % / 100 % / 0 | 0.975 |
| dotnet | 99.985 % / 99.9999 % / 21 | 0.996 | 99.995 % / 100 % / 10 | 0.967 |
| google-home | 99.862 % / 99.9997 % / 18 | 0.990 | 99.956 % / 100 % / 15 | 0.996 |
| kagi | 99.832 % / 99.9999 % / 17 | 0.985 | 99.843 % / 99.9998 % / 19 | 0.982 |
| kagi-serp | 100.000 % / 100 % / 0 | 0.993 | 100.000 % / 100 % / 0 | 0.985 |
| marginalia | 99.989 % / 100 % / 9 | 0.995 | 99.946 % / 100 % / 7 | 0.967 |
| wikipedia-portal | 100.000 % / 100 % / 0 | 0.997 | 100.000 % / 100 % / 0 | 0.981 |
| duckduckgo | 100.000 % / 100 % / 0 | (no text) | 100.000 % / 100 % / 0 | (no text) |
| google-search | 100.000 % / 100 % / 0 | (no text) | 100.000 % / 100 % / 0 | (no text) |

All 22 PASS. The duckduckgo and google-search fixtures lay out to a blank page without their
scripts, so they only show the background. The single 65/255 pixel (github @1920, 192,1165) is
the accumulation approximation: a self-crossing icon path with winding +1 and -1 inside one
pixel, raster.c 14, Java2D 79. How the diff was reached (`logs/130045-*` to `logs/130701-*`):
on hackernews every large difference of the first run was a 1 px outline (Java2D's stroke
normalization, above); across the other fixtures the rest were stroked SVG icons (the same
normalization), missing glyphs drawn at different widths by the two font engines (now inside
the text bucket), and edge pixels of the GitHub logo 9-25/255 off, which came from flattening
cubics at 0.1 px; 0.05 px fixed those.

Pictures (Java2D | raster.c | difference, enlarged; grey = match, blue = text area, green =
stroke band, red/orange = over the tolerance):
`raster/outline-normalization-java-raster-diff.png` (hackernews logo: Java2D's half-pixel stroke
shift on a 1 px border) and `raster/octocat-java-raster-diff.png` (the GitHub logo after the
0.05 px flattening: two edge pixels left over the tolerance).

## Measurements

Host x86-64 VM, 2 vCPUs shared with the other lanes (load average 2-3 during every run), so the
absolute numbers are noisy and only differences larger than the run-to-run spread are claimed.
`tests/measure/raster.sh` builds `tests/measure/raster_bench.c` with gcc -O2 and clang -O2 (zig
cc 22.1.8, the compiler a Windows cross-build would use) and runs each twice. Glyphs come from
the test font's warm cache; "text off" draws with no glyph callback.

**Per frame, after the covering-rect skip** (clang -O2, top of the page, median of 21, the two B
rounds of `logs/133103-measure-raster-covering-ab.log`; sweep = median frame scrolling down the
page by half viewports):

| fixture | 412x915 @1x | text off | sweep | 1082x2402 (412x915 @2.625x) | sweep | 1920x1080 @1x | sweep | glyphs @1920 |
|---|---|---|---|---|---|---|---|---|
| hackernews | 1.05 / 1.00 ms | 0.11 | 1.09 | 5.90 / 5.65 ms | 6.14 | 4.06 / 3.94 ms | 3.96 | 3238 |
| github | 0.73 / 0.71 | 0.48 | 0.95 | 4.02 / 3.86 | 6.73 | 2.58 / 2.30 | 4.70 | 327 |
| wikipedia | 0.85 / 0.81 | 0.28 | 0.87 | 6.00 / 5.88 | 5.74 | 4.00 / 4.07 | 4.00 | 1842 |
| dotnet | 0.24 / 0.25 | 0.11 | 0.46 | 2.31 / 2.24 | 3.15 | 1.52 / 1.47 | 1.98 | 291 |
| google-home | 0.37 / 0.36 | 0.30 | 0.35 | 2.47 / 2.41 | 2.49 | 1.66 / 1.69 | 1.88 | 124 |
| kagi | 0.62 / 0.60 | 0.24 | 0.63 | 3.83 / 4.70 | 4.32 | 2.16 / 2.36 | 2.27 | 613 |
| kagi-serp | 0.49 / 0.48 | 0.28 | 0.49 | 3.20 / 3.71 | 3.32 | 1.75 / 1.73 | 2.06 | 318 |
| marginalia | 0.83 / 0.79 | 0.29 | 0.85 | 6.03 / 6.46 | 6.17 | 3.58 / 4.85 | 4.04 | 1516 |
| wikipedia-portal | 0.95 / 0.92 | 0.22 | 0.88 | 6.34 / 7.27 | 6.44 | 3.72 / 3.43 | 3.87 | 2485 |

Every frame is under 7.3 ms on this host at the phone's pixel count and under 5 ms at
1920x1080. The phone itself was not measured (raster.c is not in the APK).

**The covering-rect skip, A/B** (A = raster.c at bd9170c, B = the skip; same bench source, clang
-O2, order A B A B, 21 runs each; `logs/133103-measure-raster-covering-ab.log`, verdict table in
`logs/133103-measure-raster-covering-ab.verdict.txt`; `tests/measure/raster-ab.sh bd9170c` repeats it). The A/A floor was large in this run
(A1 vs A2 up to 80 % on rows where other lanes hit the CPU; B/B up to 30 %), so the claim is the
conservative one: in all 27 fixture/size rows the slowest B median is below the fastest A
median, by 15.7 % (wikipedia-portal @2.625x) to 73.5 % (github @1920). Medians: github @1920
9.7/13.8 -> 2.6/2.3 ms, wikipedia @1920 8.0/17.1 -> 4.0/4.1 ms, hackernews @2.625x 8.2/8.7 ->
5.9/5.7 ms. Few items are skipped (github: 4 more culled); the gain is whole-target passes: the
background fill whenever the page's first item covers the screen, and the hidden page-sized
fills. Pixels unchanged: the diff statistics are identical before and after
(`logs/132427-*`, `logs/133348-*`).

**Where a frame's time went before the skip** (gcc -O2, `logs/132629-measure-raster.log`,
pass 1; each kind = the list filtered to that kind's items with clips and layers kept, minus
the markers-only list, which is the background fill):

| fixture @ size | background | rects | text | round/oval | paths |
|---|---|---|---|---|---|
| github @1082x2402 | 2.89 ms | 10.07 ms (160 items) | 1.23 (959) | 1.30 (32) | 0.24 (176) |
| wikipedia @1082x2402 | 2.88 | 6.04 (212) | 2.61 (1314) | 0.08 (3) | - |
| hackernews @1082x2402 | 2.93 | 1.87 (3) | 4.50 (409 items, 1799 glyphs) | - | - |
| github @1920x1080 | 2.33 | 7.56 (186) | 0.54 (939) | 0.53 (31) | 0.17-2.99 (181)* |
| marginalia @1920x1080 | 2.30 | 1.72 (16) | 0.95 (177) | 1.49 (7) | 0.24 (13) |

\* github's paths at 1920 measured 2.99 ms in pass 1 and 0.17 ms in pass 2: noise, not a
number to use. The background column is ~1.1 ns per device pixel: a full-target write on this
VM costs 0.4 ms at 412x915, 2.3 ms at 1920x1080 and 2.9 ms at 1082x2402, which is why removing
whole-target passes paid more than anything per item.

**Per item** (1920x1080 target, `(list - empty list) / count`, median of 21, pass 1 of each
compiler in `logs/132629-measure-raster.log`; clang pass 2 ran at load 3.1 and is disregarded):

| item | gcc -O2 | clang -O2 |
|---|---|---|
| rect 100x20 opaque | 1.68 us | 1.39 us |
| rect 100x20 alpha | 9.36 us | 3.46 us |
| round rect 100x40 r8 | 15.7 us | 14.2 us |
| round outline 100x40 r8 | 29.0 us | 29.0 us |
| text, 12 glyphs at 16 px | 6.24 us (0.52 us/glyph) | 6.36 us |
| SVG icon 24 px, fill | 11.3 us | 11.1 us |
| SVG icon 24 px, 2 px stroke, round joins | 73.2 us | 68.9 us (min) |
| image 64 px drawn at 100x100 | 129 us | 94 us (min) |
| pattern 16 px over 200x100 | 56.8 us | 59.3 us (min) |
| border 100x40, 2 px, r6 | 24.8 us | 25.3 us (min) |
| opacity group 100x40 | 41.5 us | 39.6 us (min) |
| full 1920x1080 opaque | 1.47 ms (0.71 ns/px) | 1.31 ms (0.63 ns/px) |
| full 1920x1080 alpha | 8.58 ms (4.1 ns/px) | 2.50-3.82 ms (1.2-1.8 ns/px) |

(min) where clang's median was visibly disturbed. The translucent span is the one place the
compilers differ: gcc -O2's vectorizer cost model leaves the blend loop scalar, clang vectorizes
it (`-fopt-info-vec` shows gcc vectorizing only the opaque store loop). The Windows and macOS
builds are clang, so clang's column is the relevant one.

The speed pass before these numbers (bd9170c), per item, gcc -O2, 3 runs each, so direction
only: round rect 30.0 -> 15.2 us (span fills between edge ranges), filtered image 324 -> 125 us
(per-column sample tables, two channels per multiply), pattern 138 -> 55 us, border 53 -> 24
us, stroked icon 109 -> 71 us (bevels where a round/miter join adds under 1/50 px), and
`floorf`/`ceilf` replaced by inline versions (on baseline x86-64 SSE2 they are library calls).

## Known approximations and sharp edges

- Pixels where contours of opposite winding overlap are too light (the area accumulation sees
  area, not winding). One pixel in the 22-run diff.
- Strokes are per-segment quads plus join pieces: about 7 edges per flattened vertex. A 24 px
  stroked icon costs ~70 us, six times its fill. An offset-curve stroker (2 edges per vertex)
  is the next step if stroked SVG shows up in frame times; it does not on these fixtures.
- Bilinear without mipmaps: an image drawn at under half its size aliases (Skia's default
  filter does the same).
- Text decorations follow the reference painter, not the font's underline metrics.
- BORDER: double/groove/ridge use the straight distance from the outer edge even inside rounded
  corners, and dashes are laid along the straight side lengths (corners drawn solid).
- Opacity groups are clip-sized buffers; a group under a huge clip pays for the whole clip.
- A shape over 2^19 points or edges is dropped, not simplified.
- The test font: synthetic bold by widening the mask, no italic, missing glyphs as stb draws
  them. It exists to test the plumbing; the skins plug their own.

## For the Win32 skin (#68)

- Create the window's DIB section (`BI_RGB`, 32 bpp, negative height for top-down) and pass its
  bits as the target; `StretchDIBits` or `BitBlt` from a memory DC shows it.
- Glyph callback: render a glyph's coverage into a cache. From the API documentation, not tried
  here: GDI `GetGlyphOutlineW` with `GGO_GRAY8_BITMAP` gives 65-level coverage (scale it to
  0..255), DirectWrite's `IDWriteGlyphRunAnalysis::CreateAlphaTexture` gives 0..255 alpha. Cache
  key as the test font does: face
  flags, size in quarter px, code point, subpixel quarter (`tests/raster_font.h` is the model).
  FontMetrics for layout must come from the same fonts.
- Images: keep image.c's decoded pixels (do not call `image_uploaded`, which frees C's copy on
  the assumption that the shell holds a bitmap) or keep the skin's own copy; return them from
  the image callback.
- Frame arena: one per window, first chunk 1 MB, reset after each paint.

## Files and how to reproduce

- `src/c/raster.h`, `src/c/raster.c`; `src/c/layout.h` (BORDER, OPACITY kinds documented).
- `tests/test_raster.c` (units), `tests/raster_font.h` (test font, stb_truetype),
  `tests/raster_fixtures.c` + `tests/RasterReference.java` + `tests/raster-diff.sh` (pixel diff),
  `tests/measure/raster_bench.c` + `tests/measure/raster.sh` (bench), `tests/measure/raster-ab.sh` (A/B against a commit).
- `vendor/stb/stb_truetype.h` v1.26 at the same stb commit as stb_image (test-only; recorded in
  `vendor/stb/VENDORED.txt`).
- Commands: `tests/run.sh` (suites `raster`, `raster_diff`); `tests/raster-diff.sh` (all 11
  fixtures, PNGs of both painters and a diff picture per fixture in `out/raster/`);
  `tests/measure/raster.sh [runs]`.
