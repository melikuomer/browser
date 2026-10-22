# #78 paint order: WPT positioning and stacking directories

Corpus ~/tools/wpt at 819e9fa (scripts/wpt-checkout.sh). Frozen builds (out/dev/build-frozen.sh): base = layout a0e3597
(main 3194081 merged, measure cache, paint in flow order), new = + paint order (PaintSegment, paint_reorder).
Raw: out/dev/wpt/base.json.gz, new2.json.gz (git-ignored); logs/163105-c78-wpt-paint-ab.log (first pass: 5 newly
failing, fixed), logs/164012-c78-wpt-paint-new2.log (final pass).

| directory | tests passed before | after | subtests passed before | after |
|---|---:|---:|---:|---:|
| css/CSS2/abspos | 20 | 21 | 1 | 1 |
| css/CSS2/positioning | 313 | 328 | 5 | 5 |
| css/CSS2/stacking-context | 5 | 5 | 0 | 0 |
| css/CSS2/zindex | 19 | 21 | 0 | 0 |
| css/CSS2/zorder | 0 | 0 | 0 | 0 |
| css/css-position | 101 | 103 | 123 | 123 |
| **total** | 458 | 478 | 129 | 129 |

Newly passing 20, newly failing 0:

- /css/CSS2/abspos/table-caption-is-containing-block-001.html
- /css/CSS2/positioning/position-relative-016.xht
- /css/CSS2/positioning/relpos-calcs-001.xht
- /css/CSS2/positioning/relpos-calcs-002.xht
- /css/CSS2/positioning/top-019.xht
- /css/CSS2/positioning/top-020.xht
- /css/CSS2/positioning/top-031.xht
- /css/CSS2/positioning/top-032.xht
- /css/CSS2/positioning/top-043.xht
- /css/CSS2/positioning/top-044.xht
- /css/CSS2/positioning/top-055.xht
- /css/CSS2/positioning/top-056.xht
- /css/CSS2/positioning/top-067.xht
- /css/CSS2/positioning/top-068.xht
- /css/CSS2/positioning/top-079.xht
- /css/CSS2/positioning/top-080.xht
- /css/CSS2/zindex/z-index-abspos-001.xht
- /css/CSS2/zindex/z-index-dynamic-001.xht
- /css/css-position/position-fixed-scroll-overlap.html
- /css/css-position/position-relative-table-caption.html

## All of css/ (12494 tests)

A = main 3194081 (no #78), B = layout with #78 (1), (2) and flex-item z-index. logs/173522-c78-wpt-css-all.log (A),
logs/182839-c78-wpt-css-all-new2.log (B). Passed 5882 -> 6008, subtests 6751 -> 6751; newly passing 128, newly failing 2:

- /css/CSS2/margin-padding-clear/margin-collapse-004.xht: passed only because test and reference were painted the
  same wrong way. Its reference (a relative z-index:-1 box) now paints under the text; the test (a later block pulled
  over the text by a negative margin) still paints over it: block backgrounds and inline content of one context are
  painted in tree order, not steps 3 then 5 (NOTES.md #78, not modelled).
- /css/CSS2/cascade-import/cascade-import-dynamic-002.xht: fails alone on main and on B, 3 of 3 runs each
  (logs/184547-c78-wpt-cascade-import.log); passes or fails in a full run depending on what ran before. Not this change.

The first B run (before flex-item z-index, logs/180628-c78-wpt-css-all-new.log) also had
css-flexbox/flexbox-items-as-stacking-contexts-001 and flexbox-paint-ordering-002 newly failing: their references use
position: relative + z-index (now painted in stacking order), the tests z-index on plain flex items, which is modelled now.
