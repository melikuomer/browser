m7 CSS starter set is done to the host-testable bar (tests, fuzz, screenshots, out/browser-m7.apk, verified unpublished download page), but the INBOX 22:25 speed target is not met: wikipedia's first frame is 19.2 ms and +2.9 MB on the host against <10 ms and <1 MB.

## APK
- out/browser-m7.apk, 2851549 B, sha256 20c8e1001f18577ac5ad569282e5757e4c881b0069d9f7925523fb09897d0c86 (versionCode 8, 0.7-m7), clean build logs/224422-build-clean.log
- check.sh: checks passed 18 failed 0 (logs/224553-check.log)
- download-page/index.html rendered as m7 with notes-m7.html; embedded entry == APK == hash on the page (logs/*-download-page.log). NOT published.
- m5.2 APK kept at snapshots/m5/browser-m5.2.apk.

## Tests (host cc clang 22.1.8; Java suites on OpenJDK 21; no Node in this project)
| suite | passed/failed/skipped |
|---|---|
| arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0 | |
| layout 98/0/0 (tables +7, boxes +13), css 23/0/0, style 56/0/0 (hints +18, :visited +1), selector 36/0/0 | |
| forms 62/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 22/0/0, js_forms 43/0/0, images 62/0/0, web_globals 99/0/0, error_log 15/0/0 | |
| PageTest 53/0/0, SessionTest 27/0/0, JsEngineTest 39/0/0, DomTest 18/0/0 | |
- Log: logs/222729-host-tests.log, "suites failed 0".
- ASan+UBSan (gcc 14.2): 20 suites, 0 failed, 0 skipped checks. JsEngineTest and DomTest are skipped as whole suites (SANITIZE set: the JVM cannot load an ASan library). Log: logs/222841-host-tests-asan.log
- Fuzz, 60 s each under ASan: fuzz_html, fuzz_css, fuzz_image, fuzz_js all crashes 0 (logs/223634-fuzz.log). fuzz.sh had not linked since m7 began; fixed.
- Red first for the 21:47 work: logs/214743-m7-tables-red.log (style 15 failed, layout 6 failed), then cell height (logs/*-m7-cell-height-red.log) and :visited (logs/*-m7-visited-red.log).
- Tables for cascade/specificity/inheritance/var() are in tests/test_style.c; layout fixtures with exact boxes in tests/test_layout.c (test_styled, test_boxes, test_tables).

## Screenshots
reports/screens/{google-search,duckduckgo,kagi,wikipedia,hackernews}.png (tests/screenshots.sh, logs/220049-screenshots.log; Java2D with Android's Roboto). HN now shows the orange bar, ranks in their own column, and black titles.

## Measured (host, tests/measure/style_bench.c, first frame at 412 px, median of 21; before = 3c51535 without CSS)
| page | before | m7 first cut | m7 now | page arena now |
|---|---|---|---|---|
| wikipedia | 0.77 ms | 69.0 ms | 19.2 ms (style 17.2: sheet parse 4.9 + cascade 11.7) | +2.9 MB (was +5.6 MB) |
| hackernews | 0.14 ms | 5.2 ms | 3.4 ms | +538 KB |
| kagi | 0.18 ms | 6.8 ms | 6.1 ms | +1.1 MB |
| duckduckgo | 0.05 ms | 4.0 ms | 3.6 ms | +694 KB |
| google-search | 0.006 ms | 0.04 ms | 0.04 ms | +43 KB |
Allocator calls per first frame: 1-18 (arena chunks only). Logs: logs/220336-measure-style.log (first cut), logs/224325-measure-style.log (now). Phone times were not measured; "a few times slower on a phone" is a hypothesis.

## Not handled
rowspan, percentage cell widths, <col>, border-collapse, floats (laid out as blocks), grid (laid out as blocks), sticky, transforms other than translate, :hover and other state pseudo-classes, web fonts, @import, background images, linked sheets in the page store (offline copies render unstyled), incremental restyle (any DOM mutation restyles the whole page). Hit testing does not see the vertical-align shift of table cells. Site errors that remain: DuckDuckGo DocumentFragment and document.write, Kagi HTMLDetailsElement, Google's JS-required page.

## Judgment calls
- Shipped the APK above the speed target. INBOX 22:25 allowed this when usage would not stretch (weekly use was 91% against the 95% guard). The next steps are listed in PROGRESS.md: a faster sheet parser, style sharing between siblings, a smaller ComputedStyle, and parse-time arena growth.
- The 22:25 entry suspected a per-page UA parse. That was my bench column: "sheets" counted only linked sheets, and DuckDuckGo carries 92 KB of CSS in <style> elements. The UA sheet is parsed once per process.
- :visited never matches, because there is no history and it avoids the history-sniffing leak. A selector test that expected the old behaviour was updated.
- Table cells: vertical-align middle is the default (UA). Cell and row heights act as minimums. Long words cannot be split when min-content is measured. Text-align is ignored while measuring.
- Presentational attribute values containing ; { } ! \ quotes < or control characters are dropped rather than escaped.
