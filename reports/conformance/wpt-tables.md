# WPT round: CSS table layout (queue item #64)

Corpus: ~/tools/wpt at 819e9fa2265c0639a4f64b9d125d6424335266a4, unchanged. Its sparse checkout has css/CSS2/tables
(374 tests) but not css/css-tables; the round stayed on the pinned paths. Runner: tests/wpt/wpt.sh (WptRunner.java over
out/host/libbrowser.so, zig cc -O1), host only. Raw counts first.

## Before / after

| run | passed | failed | skipped | subtests passed / failed | log |
|---|---:|---:|---:|---:|---|
| css/CSS2/tables, before (a7b47dc) | 92 | 282 | 0 | 0 / 0 | logs/051014-c64-wpt-tables-before.log |
| after round 1 (anonymous objects) | 208 | 166 | 0 | | /tmp run, PROGRESS.md |
| after round 2 (fixed layout, col) | 215 | 159 | 0 | | |
| after round 3 (border-collapse) | 257 | 117 | 0 | | |
| after round 4 (captions outside the table box) | 267 | 107 | 0 | 0 / 0 | |
| all css dirs, before | 5584 | 6910 | 91 | 6562 / 13336 | logs/*-c64-wpt-css-before.log |
| all css dirs, after round 3 | 5867 | 6627 | 91 | 6560 / 13338 | logs/073437-c64-wpt-css-r3.log |
| all css dirs, after round 4 | 5878 | 6616 | 91 | 6560 / 13338 | logs/080940-c64-wpt-css-r4.log |

Newly failing after round 3 (8, each with its reason; per-round lists checked image by image):
- css/css-display/display-contents-table-001/002, display-contents-dynamic-table-001/002-inline/none (6): display:
  contents is approximated as inline here. These passed only while nothing was laid out as a table: test and
  reference both flowed inline the same wrong way.
- css/CSS2/linebox/vertical-align-baseline-009: a table holding only a caption is now as wide as the caption's
  min-content, and the min-content measure breaks between "XXXXX" and a following <span>XXXXX</span> with no space
  between them (a line-breaking gap at inline element boundaries, not a table one).
- css/selectors/i18n/css3-selectors-lang-002: failed in both full runs after rounds 3 and 4, passed 3 of 3 alone:
  order-dependent in the shared JVM, not investigated. Subtests 6562 -> 6560: not traced.

Cases that passed before only because the feature was missing, and were fixed rather than accepted: border-*-applies-to-005/006
(column groups were inline boxes drawing their own border), float-applies-to-005/006/015, inline-table-*,
table-with-float-paint, *-applies-to-007 and abspos-containing-block-initial-004e/f (out-of-flow children of tables),
outline-applies-to-016/017 (replaced elements with table-internal display), max-width-applies-to-013.

## Rounds

Red lists are the failing WPT cases of each group (reports/conformance/tables/r1-anonymous-red.txt for round 1).

1. **Anonymous table objects (CSS 2.1 17.2.1)**, red 0/135 -> 105/135. The table box tree is built from a sibling
   range: a table element's children, or a run of table parts in a block that is not a table (an anonymous table;
   inside an inline box an anonymous inline-table atom). Content where a cell is due gets an anonymous cell (laid out
   as a range of siblings), cells where a row is due an anonymous row. New display values: inline-table (a real table
   on the line), table-header/footer-group (first header above, first footer below), table-caption (+ caption-side),
   table-column(-group). A table's baseline is its first row's.
2. **table-layout: fixed and <col>/<colgroup> widths (17.5.2.1)**: columns from col widths, else the first row's
   cells, the rest sharing what is left; no content measure. <col> widths also count in the auto layout.
3. **Collapsing border model (17.6.2)**: every grid line segment gets its winning border (hidden, then width, then
   style, then cell > row > row group > column > column group > table); cells and the table lay out with half of
   each line as their border; the table paints the lines. Also empty-cells: hide, out-of-flow children of tables,
   replaced elements never table parts.
4. **Captions outside the table box (17.4)**: the table's background and borders cover its rows only.

## Real sites (fixtures, offline, tests/screens-fixtures.sh; tests/PngDiff.java)

hackernews, github, dotnet, google-home, kagi, kagi-serp: pixel-identical before and after. wikipedia: its thumbnail
figures are display: table with a figcaption caption-side: bottom, and now render as tables. Offline the image is a
broken alt box, so the figure is narrow. On the phone the image loads at its 250 px and the caption takes that width.
marginalia: its keyword table has border-collapse, so it lost its 2 px spacing. wikipedia-portal: identical after round 4. The marginalia change looks as the CSS asks.

## Cost (host gcc -O2, tests/measure/style.sh, 21 runs, rounds interleaved with the before tree)

Style+layout: wikipedia, kagi, duckduckgo, google-search are within noise. hackernews' layout part is +5 to +7 %
(about +110 us of ~1850 us) in 3 rounds [logs/073437-c64-style-ab-r3.log] and in 4 rounds again
[logs/080051-c64-style-ab-r3b.log]. gprof call counts are identical: the same layouts and the same cell layouts. The
cost is per cell, from the table model's extra steps: the part classification, the collapse-aware frames, and the
cell wrapper.
- Kept as the price of the model. This is my decision; the owner may weigh it differently.
- Two cheaper attempts were measured and dropped. One looked up the parent's style lazily. The other force-inlined
  layout_children; it did not move hackernews, and it grew the zig -O1 stack per nesting level.
- The stack per nesting level matters. The hostile fixture's 512-deep nesting needs ~800-900 KB with zig -O1 (base
  700-800 KB), under the JVM's 1 MB main-thread stack. The anonymous-table paths are noinline to keep their frames out
  of layout_children.

## What is left in css/CSS2/tables (107 failing) and what each needs

| failing | group | what it would take |
|---:|---|---|
| 30 | table-anonymous-objects (rest) | mostly whitespace handling inside anonymous cells and dynamic DOM changes; mixed, hours each |
| 13 | fixed-table-layout | percentage cell widths, colspan in the first row with borders, collapse rounding; a day |
| 7 | separated-border-model | border-spacing two values (h v), backgrounds under spacing; half a day |
| 7 | table-vertical-align-baseline | baseline alignment of cells within a row; half a day to a day |
| 12 | height-width-(inline-)table | a z-index: -1 positioned box painted over the flow (not tables) |
| ~20 | backgrounds layers, visibility: collapse, row heights (table height distribution), rowspan | each tens of tests, days together |

Stop rule (conformance-loop): the next groups are each tens of cases for a day or more (rowspan and height
distribution, baseline alignment, background layering), so the round stops here.

After round 4 (logs/080940-c64-*): host suites all failed 0, layout 174; wpt_fast "passed 99 failed 236 skipped 0
(regressions 0, improved 2)", expectations refreshed (2 tests now pass) [logs/082948-c64-wpt-fast-expect.log];
Speedometer 20/20 done, no error. Screens before/after: reports/conformance/tables/screens-{before,after}/.
