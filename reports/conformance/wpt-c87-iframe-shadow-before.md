## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| html/semantics/embedded-content/the-iframe-element | 122 | 25 | 97 | 36 | 28 | 132 |
| shadow-dom | 206 | 59 | 147 | 110 | 1125 | 7741 |
| **total** | 328 | 84 | 244 | 146 | 1153 | 7873 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| html/semantics/embedded-content/the-iframe-element | https | 1 |
| html/semantics/embedded-content/the-iframe-element | other hosts/ports | 11 |
| html/semantics/embedded-content/the-iframe-element | python handler | 10 |
| html/semantics/embedded-content/the-iframe-element | testdriver (needs automation) | 14 |
| shadow-dom | testdriver (needs automation) | 108 |
| shadow-dom | xml document | 2 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 62 | harness TIMEOUT::  | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 53 | FAIL: assert_equals | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 48 | FAIL: assert_true | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 34 | NOTRUN::  | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 30 | TIMEOUT: Test timed out | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 20 | cannot read property 'getElementById' | shadow-dom |
| 18 | reftest pixels differ:  | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 7 | cannot read property 'length' | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 7 | FAIL: assert_throws_dom | shadow-dom |
| 7 | cannot read property 'adoptedStyleSheets' | shadow-dom |
| 6 | Object.open is not a function | html/semantics/embedded-content/the-iframe-element |
| 5 | Node.getHTML is not a function | shadow-dom |
| 4 | cannot read property 'querySelector' | shadow-dom |
| 3 | FAIL: not a function | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 3 | FAIL: assert_unreached | html/semantics/embedded-content/the-iframe-element |
| 3 | FAIL: assert_array_equals | shadow-dom |
| 3 | Event.initMouseEvent is not a function | shadow-dom |
| 2 | FAIL: assert_not_equals | html/semantics/embedded-content/the-iframe-element, shadow-dom |
| 2 | host is not defined | shadow-dom |
| 2 | Node.getSelection is not a function | shadow-dom |
