## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| html/dom | 344 | 110 | 234 | 28 | 34768 | 30362 |
| **total** | 344 | 110 | 234 | 28 | 34768 | 30362 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| html/dom | https | 2 |
| html/dom | other hosts/ports | 5 |
| html/dom | python handler | 8 |
| html/dom | testdriver (needs automation) | 2 |
| html/dom | xml document | 11 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 81 | reftest pixels differ:  | html/dom |
| 70 | FAIL: assert_equals | html/dom |
| 40 | FAIL: assert_false | html/dom |
| 26 | FAIL: assert_true | html/dom |
| 10 | harness TIMEOUT::  | html/dom |
| 10 | FAIL: assert_implements | html/dom |
| 7 | NOTRUN::  | html/dom |
| 6 | TIMEOUT: Test timed out | html/dom |
| 6 | cannot read property 'textContent' | html/dom |
| 5 | FAIL: assert_array_equals | html/dom |
| 4 | FAIL: assert_throws_dom | html/dom |
| 4 | cannot read property 'length' | html/dom |
| 3 | FAIL: assert_throws_js | html/dom |
| 3 | Node.streamAppendHTMLUnsafe is not a function | html/dom |
| 2 | FAIL: cannot read property 'Symbol.iterator' of undefined | html/dom |
| 2 | FAIL: assert_class_string | html/dom |
| 1 | cannot read property 'war' | html/dom |
| 1 | FAIL: assert_inherits | html/dom |
| 1 | FAIL: assert_own_property | html/dom |
| 1 | Origin is not defined | html/dom |
