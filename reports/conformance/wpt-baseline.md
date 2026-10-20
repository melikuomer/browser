# WPT baseline (before milestone 10)

The m9 browser (sources as at 5dc66c1, frozen copy) against ~/tools/wpt at 819e9fa, run 2026-10-20 05:39-07:44
[logs/053935-wpt-baseline.log], 19 directories. Runner as of that morning: XHTML testharness tests still ran (and
failed: no XML parser), canvas/idlharness helpers were missing from the checkout. Machine-readable:
wpt-baseline.json.gz. The state after milestone 10 and the comparison: wpt-m10.md.

## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css/CSS2 | 6287 | 1384 | 4903 | 1 | 343 | 1039 |
| css/css-backgrounds | 847 | 219 | 628 | 0 | 211 | 822 |
| css/css-box | 148 | 34 | 114 | 0 | 97 | 202 |
| css/css-cascade | 140 | 24 | 116 | 3 | 16 | 826 |
| css/css-display | 249 | 53 | 196 | 3 | 70 | 295 |
| css/css-flexbox | 1394 | 184 | 1210 | 0 | 122 | 606 |
| css/css-position | 363 | 74 | 289 | 3 | 115 | 355 |
| css/css-sizing | 761 | 170 | 591 | 3 | 341 | 1266 |
| css/css-text | 1858 | 457 | 1401 | 1 | 1166 | 1850 |
| css/selectors | 452 | 111 | 341 | 72 | 269 | 1609 |
| custom-elements | 190 | 11 | 179 | 8 | 227 | 3248 |
| dom | 629 | 142 | 487 | 109 | 2334 | 5286 |
| fetch/api | 104 | 9 | 95 | 83 | 313 | 930 |
| html/dom | 354 | 71 | 283 | 17 | 32828 | 31505 |
| html/semantics | 2233 | 375 | 1858 | 596 | 2901 | 8854 |
| html/syntax | 187 | 41 | 146 | 68 | 2693 | 574 |
| shadow-dom | 208 | 38 | 170 | 108 | 381 | 8446 |
| url | 33 | 10 | 23 | 1 | 3026 | 6955 |
| xhr | 125 | 8 | 117 | 207 | 46 | 372 |
| **total** | 16562 | 3415 | 13147 | 1283 | 47499 | 75040 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| css/CSS2 | other hosts/ports | 1 |
| css/css-cascade | python handler | 1 |
| css/css-cascade | testdriver (needs automation) | 2 |
| css/css-display | testdriver (needs automation) | 3 |
| css/css-position | other hosts/ports | 2 |
| css/css-position | testdriver (needs automation) | 1 |
| css/css-sizing | other hosts/ports | 3 |
| css/css-text | testdriver (needs automation) | 1 |
| css/selectors | python handler | 3 |
| css/selectors | testdriver (needs automation) | 69 |
| custom-elements | python handler | 1 |
| custom-elements | testdriver (needs automation) | 5 |
| custom-elements | xml document | 2 |
| dom | https | 2 |
| dom | other hosts/ports | 3 |
| dom | python handler | 4 |
| dom | testdriver (needs automation) | 86 |
| dom | worker-only (no window variant) | 1 |
| dom | xml document | 13 |
| fetch/api | https | 18 |
| fetch/api | other hosts/ports | 6 |
| fetch/api | python handler | 59 |
| html/dom | https | 2 |
| html/dom | other hosts/ports | 4 |
| html/dom | python handler | 8 |
| html/dom | testdriver (needs automation) | 2 |
| html/dom | worker-only (no window variant) | 1 |
| html/semantics | https | 31 |
| html/semantics | manual | 33 |
| html/semantics | other hosts/ports | 39 |
| html/semantics | python handler | 91 |
| html/semantics | testdriver (needs automation) | 388 |
| html/semantics | worker-only (no window variant) | 12 |
| html/semantics | xml document | 2 |
| html/syntax | other hosts/ports | 3 |
| html/syntax | python handler | 64 |
| html/syntax | testdriver (needs automation) | 1 |
| shadow-dom | testdriver (needs automation) | 108 |
| url | python handler | 1 |
| xhr | https | 1 |
| xhr | manual | 3 |
| xhr | other hosts/ports | 5 |
| xhr | python handler | 197 |
| xhr | testdriver (needs automation) | 1 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 8689 | reftest pixels differ:  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, html/dom, html/semantics, html/syntax, shadow-dom |
| 1275 | harness TIMEOUT::  | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 1138 | FAIL: assert_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 448 | NOTRUN::  | css/css-cascade, css/css-position, css/css-sizing, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 441 | FAIL: assert_true | css/CSS2, css/css-backgrounds, css/css-box, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, xhr |
| 369 | TIMEOUT: Test timed out | css/css-cascade, css/css-sizing, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 217 | FAIL: assert_array_equals | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, url, xhr |
| 100 | FAIL: assert_false | css/selectors, custom-elements, dom, fetch/api, html/dom, html/semantics, html/syntax, shadow-dom, xhr |
| 93 | FAIL: assert_not_equals | css/CSS2, css/css-backgrounds, css/css-box, css/css-cascade, css/css-display, css/css-flexbox, css/css-position, css/css-sizing, css/css-text, custom-elements, dom, fetch/api, html/semantics, shadow-dom |
| 81 | FAIL: promise_test | css/css-cascade, custom-elements, dom, fetch/api, html/semantics, shadow-dom, url, xhr |
| 75 | FAIL: assert_throws_dom | css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom, url, xhr |
| 69 | FAIL: assert_unreached | css/selectors, dom, fetch/api, html/semantics, html/syntax, url, xhr |
| 57 | FAIL: assert_approx_equals | css/CSS2, css/css-sizing, css/css-text, html/semantics |
| 54 | FAIL: cannot set property 'mode' of undefined | html/semantics |
| 52 | cannot read property 'length' | css/selectors, custom-elements, dom, html/dom, html/semantics, shadow-dom |
| 43 | FAIL: assert_throws_js | custom-elements, dom, fetch/api, html/dom, html/semantics, url, xhr |
| 35 | FAIL: unsupported selector | css/selectors, dom, html/semantics |
| 33 | Node.addTextTrack is not a function | html/semantics |
| 32 | Object.createDocument is not a function | custom-elements, dom, html/dom, html/semantics, html/syntax, shadow-dom |
| 31 | CSS is not defined | css/css-backgrounds, css/css-box, css/css-cascade, css/css-flexbox, css/css-sizing, css/css-text, css/selectors, dom, html/semantics, shadow-dom |
