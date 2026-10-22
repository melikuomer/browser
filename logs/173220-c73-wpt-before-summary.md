## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| url | 31 | 10 | 21 | 3 | 4002 | 4744 |
| css/css-flexbox | 1394 | 284 | 1110 | 0 | 285 | 3708 |
| **total** | 1425 | 294 | 1131 | 3 | 4287 | 8452 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| url | python handler | 1 |
| url | xml document | 2 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 774 | reftest pixels differ:  | css/css-flexbox |
| 328 | FAIL: assert_equals | css/css-flexbox, url |
| 12 | FAIL: assert_true | css/css-flexbox, url |
| 8 | harness TIMEOUT::  | css/css-flexbox, url |
| 6 | FAIL: assert_throws_js | url |
| 4 | FAIL: Invalid URL | url |
| 4 | CSS is not defined | css/css-flexbox |
| 3 | FAIL: assert_array_equals | url |
| 2 | TIMEOUT: Test timed out | url |
| 2 | FAIL: assert_not_equals | css/css-flexbox |
| 2 | FAIL: assert_in_array | css/css-flexbox |
| 1 | FAIL: assert_unreached | url |
| 1 | cannot read property 'name' | url |
| 1 | FAIL: assert_throws_dom | url |
| 1 | Object.open is not a function | url |
| 1 | FAIL: assert_throws_exactly | url |
| 1 | FAIL: assert_class_string | url |
| 1 | FAIL: assert_false | url |
| 1 | NOTRUN::  | url |
| 1 | cannot read property 'href' | url |
