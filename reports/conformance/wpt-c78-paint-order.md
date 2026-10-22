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
