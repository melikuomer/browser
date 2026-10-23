## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| streams | 73 | 58 | 15 | 0 | 1169 | 236 |
| url | 22 | 10 | 12 | 0 | 1483 | 730 |
| fetch | 72 | 36 | 36 | 0 | 568 | 579 |
| encoding | 10 | 8 | 2 | 0 | 93 | 9 |
| xhr | 32 | 14 | 18 | 0 | 126 | 192 |
| dom | 38 | 10 | 28 | 0 | 222 | 313 |
| **total** | 247 | 136 | 111 | 0 | 3661 | 2059 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 37 | FAIL: assert_equals | dom, fetch, streams, url, xhr |
| 22 | Observable is not defined | dom |
| 18 | FAIL: assert_throws_js | dom, fetch, streams, url, xhr |
| 16 | FAIL: assert_array_equals | fetch, streams, url, xhr |
| 14 | FAIL: promise_test | encoding, fetch, streams |
| 13 | FAIL: assert_true | dom, fetch, url, xhr |
| 8 | FAIL: assert_false | dom, fetch, url, xhr |
| 5 | FAIL: Failed to execute 'getReader' on 'ReadableStream' | fetch, streams |
| 4 | FAIL: assert_class_string | dom, streams, url, xhr |
| 4 | FAIL: assert_not_equals | dom, fetch, streams |
| 3 | FAIL: assert_own_property | dom, streams, xhr |
| 3 | FAIL: assert_inherits | dom, streams, xhr |
| 3 | harness TIMEOUT::  | fetch, xhr |
| 3 | TIMEOUT: Test timed out | fetch, xhr |
| 3 | FAIL: assert_unreached | fetch, xhr |
| 3 | FAIL: assert_throws_dom | xhr |
| 2 | cannot read property 'respond' | streams |
| 2 | FAIL: Invalid URL | url |
| 2 | NOTRUN::  | fetch |
| 2 | FAIL: assert_implements | dom |
