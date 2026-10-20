# WPT after milestone 10

Build at 6c7105f (frozen copy of libbrowser.so, classes and src/js), checkout ~/tools/wpt at 819e9fa plus the
helper paths scripts/wpt-checkout.sh added after the baseline; run 2026-10-20 08:45-09:22, three workers on two
cores [logs/084500-wpt-final-a.log, logs/084500-wpt-final-b.log, logs/091100-wpt-final-c.log]. Machine-readable:
wpt-m10.json.gz (tests/wpt/run.py --diff compares two such files).

Skips differ from the baseline (1283 -> 1634): XHTML testharness tests are now skipped as XML documents, and
tests whose own helper scripts need Python handlers are found; 351 fewer tests run for those reasons.

## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css/CSS2 | 6287 | 1466 | 4821 | 1 | 352 | 1046 |
| css/css-backgrounds | 847 | 224 | 623 | 0 | 211 | 886 |
| css/css-box | 148 | 40 | 108 | 0 | 139 | 276 |
| css/css-cascade | 140 | 29 | 111 | 3 | 88 | 777 |
| css/css-display | 249 | 57 | 192 | 3 | 81 | 297 |
| css/css-flexbox | 1394 | 202 | 1192 | 0 | 227 | 3766 |
| css/css-position | 363 | 74 | 289 | 3 | 122 | 414 |
| css/css-sizing | 758 | 155 | 603 | 6 | 464 | 2101 |
| css/css-text | 1858 | 490 | 1368 | 1 | 1177 | 1850 |
| css/selectors | 450 | 184 | 266 | 74 | 3115 | 2509 |
| custom-elements | 185 | 21 | 164 | 13 | 2435 | 1450 |
| dom | 596 | 216 | 380 | 142 | 39950 | 18726 |
| fetch/api | 96 | 7 | 89 | 91 | 321 | 959 |
| html/dom | 342 | 106 | 236 | 29 | 34123 | 30198 |
| html/semantics | 2026 | 498 | 1528 | 803 | 4678 | 6712 |
| html/syntax | 123 | 46 | 77 | 132 | 2727 | 675 |
| shadow-dom | 206 | 57 | 149 | 110 | 1124 | 7742 |
| url | 31 | 10 | 21 | 3 | 4102 | 4644 |
| xhr | 112 | 24 | 88 | 220 | 148 | 323 |
| **total** | 16211 | 3906 | 12305 | 1634 | 95584 | 85351 |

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
| 8560 | reftest pixels differ:  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, html/dom, html/semantics, html/syntax, shadow-dom |
| 1535 | FAIL: assert_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 630 | harness TIMEOUT::  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 484 | FAIL: assert_true | css/CSS2, css/css-backgrounds, css/css-box, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 331 | TIMEOUT: Test timed out | css/css-cascade, css/css-sizing, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 233 | FAIL: assert_array_equals | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 232 | NOTRUN::  | css/css-cascade, css/css-position, css/css-sizing, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 136 | FAIL: assert_false | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 104 | FAIL: assert_not_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, custom-elements, dom, fetch/api, html/dom, html/semantics, shadow-dom |
| 72 | FAIL: assert_throws_dom | css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom, url, xhr |
| 64 | FAIL: assert_unreached | css/css-position, css/selectors, dom, fetch/api, html/semantics, html/syntax, url, xhr |
| 59 | FAIL: assert_approx_equals | css/CSS2, css/css-sizing, css/css-text, html/semantics |
| 59 | FAIL: assert_throws_js | custom-elements, dom, fetch/api, html/dom, html/semantics, shadow-dom, url, xhr |
| 49 | cannot read property 'length' | css/css-cascade, css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom |
| 46 | FAIL: promise_test | custom-elements, dom, fetch/api, html/semantics, shadow-dom |
| 44 | FAIL: unsupported selector | css/selectors, dom, html/semantics |
| 33 | Node.addTextTrack is not a function | html/semantics |
| 31 | CSS is not defined | css/css-backgrounds, css/css-box, css/css-cascade, css/css-flexbox, css/css-sizing, css/css-text, css/selectors, dom, html/semantics, shadow-dom |
| 30 | Node.showPopover is not a function | css/css-position, css/selectors, dom, html/semantics |
| 27 | FAIL: Cannot convert undefined or null to object | css/css-cascade, css/selectors, html/dom, html/semantics |

## Against the baseline (m9 build)

`tests/wpt/run.py --diff reports/conformance/wpt-baseline.json.gz reports/conformance/wpt-m10.json.gz`
[logs/092215-wpt-m10-diff.log]: a test counts as passing when the harness finished OK and every subtest passed
(reftests: pixels within WPT's fuzzy rule).

| directory | tests passed before | after | subtests passed before | after |
|---|---:|---:|---:|---:|
| css/CSS2 | 1384 | 1466 | 343 | 352 |
| css/css-backgrounds | 219 | 224 | 211 | 211 |
| css/css-box | 34 | 40 | 97 | 139 |
| css/css-cascade | 24 | 29 | 16 | 88 |
| css/css-display | 53 | 57 | 70 | 81 |
| css/css-flexbox | 184 | 202 | 122 | 227 |
| css/css-position | 74 | 74 | 115 | 122 |
| css/css-sizing | 170 | 155 | 341 | 464 |
| css/css-text | 457 | 490 | 1166 | 1177 |
| css/selectors | 111 | 184 | 269 | 3115 |
| custom-elements | 11 | 21 | 227 | 2435 |
| dom | 142 | 216 | 2334 | 39950 |
| fetch/api | 9 | 7 | 313 | 321 |
| html/dom | 71 | 106 | 32828 | 34123 |
| html/semantics | 375 | 498 | 2901 | 4678 |
| html/syntax | 41 | 46 | 2693 | 2727 |
| shadow-dom | 38 | 57 | 381 | 1124 |
| url | 10 | 10 | 3026 | 4102 |
| xhr | 8 | 24 | 46 | 148 |
| **total** | 3415 | 3906 | 47499 | 95584 |

newly passing: 560, newly failing: 60

Of the 60 newly failing tests, three were bugs fixed after this run (0f3411e: `:lang()` argument rules, a
script removed by an earlier inserted script ran anyway, the runner resolved images before `<base>`). The rest
passed in the baseline only because a feature was missing: images never loaded (16 css-sizing and ~15 img
reftests now render the image and meet replaced-element layout gaps), `showModal` threw before the page changed
(top-layer dialog reftests), lazy-loading tests expect far images to stay unloaded (the runner loads every
laid-out image), and request bodies that were never constructed now reach unimplemented streams.
