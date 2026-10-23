## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| streams | 73 | 58 | 15 | 0 | 1169 | 236 |
| url | 22 | 10 | 12 | 0 | 1483 | 731 |
| fetch | 72 | 36 | 36 | 0 | 568 | 579 |
| encoding | 10 | 8 | 2 | 0 | 93 | 9 |
| xhr | 32 | 12 | 20 | 0 | 135 | 219 |
| dom | 36 | 7 | 29 | 0 | 47 | 268 |
| **total** | 245 | 131 | 114 | 0 | 3495 | 2042 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 39 | FAIL: assert_equals | dom, fetch, streams, url, xhr |
| 22 | Observable is not defined | dom |
| 18 | FAIL: assert_throws_js | dom, fetch, streams, url, xhr |
| 16 | FAIL: assert_array_equals | fetch, streams, url, xhr |
| 14 | FAIL: promise_test | encoding, fetch, streams |
| 12 | FAIL: assert_true | dom, fetch, url, xhr |
| 7 | FAIL: assert_false | dom, fetch, url, xhr |
| 5 | FAIL: Failed to execute 'getReader' on 'ReadableStream' | fetch, streams |
| 5 | harness TIMEOUT::  | fetch, streams, xhr |
| 5 | FAIL: assert_not_equals | dom, fetch, streams |
| 3 | FAIL: assert_class_string | streams, url, xhr |
| 3 | NOTRUN::  | fetch, xhr |
| 3 | TIMEOUT: Test timed out | fetch, xhr |
| 3 | FAIL: assert_unreached | fetch, xhr |
| 3 | FAIL: assert_throws_dom | xhr |
| 2 | FAIL: assert_own_property | streams, xhr |
| 2 | FAIL: assert_inherits | streams, xhr |
| 2 | cannot read property 'respond' | streams |
| 2 | FAIL: Invalid URL | url |
| 2 | FAIL: assert_implements | dom |
