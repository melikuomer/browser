# WPT after milestone 11

Build at 9730c46 (host libbrowser.so, -O1 -g as tests/run.sh builds it), checkout ~/tools/wpt at 819e9fa, JVM runner
tests/wpt/WptRunner.java (800x600, Ahem installed). Full run 2026-10-20 14:58-16:02, one worker
[logs/145745-wpt-m11-final.log]. The VM was busy with other jobs during it: up to 49 long testharness files (html/dom
reflection-*, dom/ranges) were cut short by their time limit, and were re-run alone on a quiet machine
[logs/160352-wpt-m11-rerun-timeouts.log, logs/160518-wpt-m11-rerun-dropped.log]; the merged result is
wpt-m11.json.gz. Same 16211 tests and 1634 skips as m10.

Raw counts: **6525 passed, 9686 failed, 1634 skipped of 16211; subtests 96252 passed, 84715 failed**
(m10: 3906 passed, subtests 95584 passed). 40.2 % of tests pass (m10: 24.1 %).

## Against m10

`tests/wpt/run.py --diff reports/conformance/wpt-m10.json.gz reports/conformance/wpt-m11.json.gz`
[logs/160623-wpt-m11-diff.log]

| directory | tests passed m10 | m11 | subtests passed m10 | m11 |
|---|---:|---:|---:|---:|
| css/CSS2 | 1466 | 3713 | 352 | 353 |
| css/css-backgrounds | 224 | 206 | 211 | 221 |
| css/css-box | 40 | 43 | 139 | 139 |
| css/css-cascade | 29 | 24 | 88 | 89 |
| css/css-display | 57 | 110 | 81 | 81 |
| css/css-flexbox | 202 | 275 | 227 | 282 |
| css/css-position | 74 | 102 | 122 | 123 |
| css/css-sizing | 155 | 148 | 464 | 518 |
| css/css-text | 490 | 707 | 1177 | 1588 |
| css/selectors | 184 | 205 | 3115 | 3115 |
| custom-elements | 21 | 21 | 2435 | 2435 |
| dom | 216 | 216 | 39950 | 40085 |
| fetch/api | 7 | 7 | 321 | 321 |
| html/dom | 106 | 107 | 34123 | 34123 |
| html/semantics | 498 | 502 | 4678 | 4678 |
| html/syntax | 46 | 46 | 2727 | 2727 |
| shadow-dom | 57 | 59 | 1124 | 1124 |
| url | 10 | 10 | 4102 | 4102 |
| xhr | 24 | 24 | 148 | 148 |
| **total** | 3906 | 6525 | 95584 | 96252 |

Newly passing 3061, newly failing 442.

## Rounds (each its own commit; red list in reports/conformance/m11/)

| round | what | red list | passing after | commit |
|---|---|---:|---:|---|
| 1 | XHTML documents get XML's text rules: CDATA-wrapped sheets apply, `<x/>` is empty | 3580 | 608 | 6719193 |
| 2 | borders under content, author widths under 32 px, currentColor borders, pixel-snapped painting | probe 800 | 27 -> 133 | 749c66a |
| 3 | line-height 0, unitless line-height inheritance, font shorthand resets, inherit/initial/unset everywhere | probe 800 | 133 -> 140 | 119ad3f |
| 4 | ::first-letter (Unicode punctuation table) | 372 | 361 | c428e78 |
| 5 | background images (url, repeat, position, attachment, canvas propagation) | 623 | 167 | fa45809 |
| 6 | floats, clear, block formatting contexts | 744 | 48 -> 210 | 9e36818 |
| 7 | line breaking: UAX #14 subset, word-break, line-break | 409 | 170 | c4a5556 |
| 8 | counters, counters(), attr(), quotes | 259 | 216 | e79e41e |
| 9 | percentage heights, max-height | 452 | 87 | 9730c46 |

Ranking method: failing reftests grouped first by reference file (round 1: 2961 failures shared CDATA references),
then by looking at 120-200 test/reference image pairs (WPT_DUMP=<dir>/) and by which CSS features a failing test
uses alone. Each estimate was a hypothesis; the yields above are measured.

## Newly failing (442), by cause

Classified by what the test or its reference uses (a heuristic per test, spot-checked on images, not proven per case):

| tests | cause |
|---:|---|
| 322 | XHTML test or reference with a CDATA sheet: in m10 both sides drew unstyled and matched by accident; now the styles apply and the test meets a layout gap (tables, border-collapse, writing modes, flex align-content...) |
| 58 | uses url() images: in m10 no background image drew on either side |
| 30 | generated content (counters, ::first-letter): both sides used to lack it |
| 27 | floats: both sides used to stack floats as blocks |
| 5 | not investigated: inline-block-width-002a, inline-table-width-002a (XHTML self-closing tags), border-radius-dynamic-from-no-radius, flexbox-definite-sizes-005, percentage-heights-004 (hypothesis: percentage heights now resolve) |

Two CSSOM parsing tests lost subtests: background-image-invalid (14) and background-position-invalid (11). Those
properties are now known, and the parser stores any value it is given; m10 dropped them as unknown properties, which
read back as "" -- the expected answer for invalid values. Value validation at parse time is not done.

## Known crash (not fixed in m11; queued as its own item)

The runner's JVM died four times today with the same native stack: SIGSEGV in js_free_value_rt+0x3a <-
js_create_module_function+0x194 <- js_create_module_function+0x1d0 (recursing), i.e. QuickJS freeing a value while
instantiating a module graph. Crash dumps moved to logs/hs_err/ (hs_err_pid1413317 06:44, 1510483 08:18, 1594971
09:12 -- m10 runs -- and 2123825 15:55 -- this run). In this run the runner recorded the crash on
/html/semantics/scripting-1/the-script-element/module/dynamic-import/propagate-nonce-inline-module.html (outcome
CRASH); the dump's lines were read as the answers of the two tests before it (nomodule-attribute.html,
single-evaluation-1.html: "unparsable"), so all three count as failed. The crash is in module loading, not in the
layout code m11 changed. One HANG: /css/selectors/invalidation/has-complexity.html.

## Benches (host, gcc -O2, 21 runs, interleaved A/B against 31f0d81 = m10 sources)

- Parse (tests/measure/parse.sh, 2 rounds) [logs/161030-measure-parse-ab-final.log]: no change (wikipedia 7823/8062 ->
  7856/7950 us, github 11398/11599 -> 11281/11265, hackernews 790/810 -> 792/791).
- Style + layout (tests/measure/style.sh, 3 rounds, medians of the round medians) [logs/160644-measure-style-ab-final.log]:
  hackernews 2511 -> 2752 us (+9.6 %; layout part 1646 -> 1852), wikipedia 10711 -> 11618 (+8.5 %; layout 1613 -> 1917),
  kagi 4536 -> 4462 and duckduckgo 2264 -> 2196 (noise), google-search 44 -> 42.
  Where it comes from, per round (PROGRESS.md): floats +3.5 % hackernews layout and +7 % wikipedia (its floats are
  real now), line breaking +7 % layout (per-token UAX #14 scan of tokens with non-ASCII or hyphens), counters +6 % on
  wikipedia (its reference numbers now render and its counter pass runs per layout). Each was recorded with its
  numbers and kept; the next cut, if layout time matters, is place_run's per-token cost and layout_block's per-block
  checks.
- Speedometer 3.1 on the host (-O1): 20/20 workloads finish, no errors [logs/161200-speedometer-suites-m11.log].

## What is left (failing CSS reftests of CSS run 2, before rounds 7-9, by what they use; a test can count in several rows)

| failing | group | what it would take |
|---:|---|---|
| ~1450 | position: absolute in the test | a mix: replaced-element sizing (absolute-replaced-width/height), static position in inline/rtl, containing blocks of inline ancestors; each sub-group is tens of tests for half a day to a day |
| ~930 | tables (display: table / `<table>`) | a real table layout (CSS 2.1 17: fixed layout, border-collapse, anonymous objects, row groups, captions, percent widths): days |
| ~865 | flexbox | the full flex algorithm (definite sizes, aspect ratios, min-size auto, align-content, writing modes): days |
| ~440 | padding/border/background on inline boxes | an inline box model in the line builder: about a day |
| ~330 | white-space pre-wrap / break-spaces / pre-line details | trailing/leading space rules: half a day to a day for ~100 |
| ~265 | aspect-ratio | the property in block and flex sizing: about a day |
| ~260 | writing modes | vertical layout: days |
| ~230 | direction: rtl / bidi | bidi reordering and rtl block layout: days |
| ~110 | letter-/word-spacing details | hours |

Non-CSS directories are as m10 left them (media playback, frame navigation, XML documents, declarative shadow DOM).

## Results by directory (generated by run.py)

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css/CSS2 | 6287 | 3713 | 2574 | 1 | 353 | 1045 |
| css/css-backgrounds | 847 | 206 | 641 | 0 | 221 | 876 |
| css/css-box | 148 | 43 | 105 | 0 | 139 | 276 |
| css/css-cascade | 140 | 24 | 116 | 3 | 89 | 776 |
| css/css-display | 249 | 110 | 139 | 3 | 81 | 297 |
| css/css-flexbox | 1394 | 275 | 1119 | 0 | 282 | 3711 |
| css/css-position | 363 | 102 | 261 | 3 | 123 | 413 |
| css/css-sizing | 758 | 148 | 610 | 6 | 518 | 2047 |
| css/css-text | 1858 | 707 | 1151 | 1 | 1588 | 1439 |
| css/selectors | 450 | 205 | 245 | 74 | 3115 | 2509 |
| custom-elements | 185 | 21 | 164 | 13 | 2435 | 1450 |
| dom | 596 | 216 | 380 | 142 | 40085 | 18623 |
| fetch/api | 96 | 7 | 89 | 91 | 321 | 959 |
| html/dom | 342 | 107 | 235 | 29 | 34123 | 30198 |
| html/semantics | 2026 | 502 | 1524 | 803 | 4678 | 6712 |
| html/syntax | 123 | 46 | 77 | 132 | 2727 | 675 |
| shadow-dom | 206 | 59 | 147 | 110 | 1124 | 7742 |
| url | 31 | 10 | 21 | 3 | 4102 | 4644 |
| xhr | 112 | 24 | 88 | 220 | 148 | 323 |
| **total** | 16211 | 6525 | 9686 | 1634 | 96252 | 84715 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| css/CSS2 | other hosts/ports | 1 |
| css/css-cascade | other hosts/ports | 1 |
| css/css-cascade | testdriver (needs automation) | 2 |
| css/css-display | testdriver (needs automation) | 3 |
| css/css-position | other hosts/ports | 2 |
| css/css-position | testdriver (needs automation) | 1 |
| css/css-sizing | other hosts/ports | 6 |
| css/css-text | testdriver (needs automation) | 1 |
| css/selectors | python handler | 3 |
| css/selectors | testdriver (needs automation) | 69 |
| css/selectors | xml document | 2 |
| custom-elements | python handler | 1 |
| custom-elements | testdriver (needs automation) | 5 |
| custom-elements | xml document | 7 |
| dom | https | 2 |
| dom | other hosts/ports | 4 |
| dom | python handler | 6 |
| dom | testdriver (needs automation) | 86 |
| dom | worker-only (no window variant) | 1 |
| dom | xml document | 43 |
| fetch/api | https | 18 |
| fetch/api | other hosts/ports | 8 |
| fetch/api | python handler | 65 |
| html/dom | https | 2 |
| html/dom | other hosts/ports | 5 |
| html/dom | python handler | 8 |
| html/dom | testdriver (needs automation) | 2 |
| html/dom | worker-only (no window variant) | 1 |
| html/dom | xml document | 11 |
| html/semantics | https | 31 |
| html/semantics | manual | 33 |
| html/semantics | other hosts/ports | 139 |
| html/semantics | python handler | 180 |
| html/semantics | testdriver (needs automation) | 388 |
| html/semantics | worker-only (no window variant) | 12 |
| html/semantics | xml document | 20 |
| html/syntax | other hosts/ports | 4 |
| html/syntax | python handler | 126 |
| html/syntax | testdriver (needs automation) | 1 |
| html/syntax | xml document | 1 |
| shadow-dom | testdriver (needs automation) | 108 |
| shadow-dom | xml document | 2 |
| url | python handler | 1 |
| url | xml document | 2 |
| xhr | https | 1 |
| xhr | manual | 3 |
| xhr | other hosts/ports | 48 |
| xhr | python handler | 167 |
| xhr | testdriver (needs automation) | 1 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 5982 | reftest pixels differ:  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, html/dom, html/semantics, html/syntax, shadow-dom |
| 1543 | FAIL: assert_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 630 | harness TIMEOUT::  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 484 | FAIL: assert_true | css/CSS2, css/css-backgrounds, css/css-box, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 331 | TIMEOUT: Test timed out | css/css-cascade, css/css-sizing, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 233 | FAIL: assert_array_equals | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 232 | NOTRUN::  | css/css-cascade, css/css-position, css/css-sizing, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 136 | FAIL: assert_false | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 96 | FAIL: assert_not_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, custom-elements, dom, fetch/api, html/dom, html/semantics, shadow-dom |
| 72 | FAIL: assert_throws_dom | css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom, url, xhr |
| 64 | FAIL: assert_unreached | css/css-position, css/selectors, dom, fetch/api, html/semantics, html/syntax, url, xhr |
| 59 | FAIL: assert_throws_js | custom-elements, dom, fetch/api, html/dom, html/semantics, shadow-dom, url, xhr |
| 49 | cannot read property 'length' | css/css-cascade, css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom |
| 46 | FAIL: promise_test | custom-elements, dom, fetch/api, html/semantics, shadow-dom |
| 44 | FAIL: unsupported selector | css/selectors, dom, html/semantics |
| 33 | Node.addTextTrack is not a function | html/semantics |
| 31 | CSS is not defined | css/css-backgrounds, css/css-box, css/css-cascade, css/css-flexbox, css/css-sizing, css/css-text, css/selectors, dom, html/semantics, shadow-dom |
| 30 | Node.showPopover is not a function | css/css-position, css/selectors, dom, html/semantics |
| 27 | FAIL: assert_approx_equals | css/CSS2, css/css-sizing, css/css-text, html/semantics |
| 27 | FAIL: Cannot convert undefined or null to object | css/css-cascade, css/selectors, html/dom, html/semantics |
