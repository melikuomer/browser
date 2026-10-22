## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| streams | 87 | 61 | 26 | 2 | 1197 | 296 |
| encoding/streams | 12 | 8 | 4 | 1 | 82 | 24 |
| fetch/api/response | 28 | 19 | 9 | 4 | 203 | 19 |
| **total** | 127 | 88 | 39 | 7 | 1482 | 339 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| encoding/streams | cross-origin isolation | 1 |
| fetch/api/response | python handler | 4 |
| streams | https | 2 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 15 | FAIL: promise_test | encoding/streams, fetch/api/response, streams |
| 7 | FAIL: assert_equals | fetch/api/response, streams |
| 7 | harness TIMEOUT::  | encoding/streams, fetch/api/response, streams |
| 6 | FAIL: assert_throws_js | fetch/api/response, streams |
| 5 | FAIL: Failed to execute 'getReader' on 'ReadableStream' | fetch/api/response, streams |
| 4 | TIMEOUT: Test timed out | fetch/api/response, streams |
| 3 | FAIL: assert_false | streams |
| 3 | FAIL: assert_unreached | fetch/api/response, streams |
| 3 | FAIL: assert_throws_dom | streams |
| 3 | FAIL: assert_true | streams |
| 2 | cannot read property 'respond' | streams |
| 2 | FAIL: assert_array_equals | streams |
| 1 | FAIL: assert_inherits | streams |
| 1 | FAIL: assert_class_string | streams |
| 1 | FAIL: assert_own_property | streams |
| 1 | cannot read property 'respondWithNewView' | streams |
| 1 | cannot read property 'view' | streams |
| 1 | WebAssembly is not defined | streams |
| 1 | FAIL: assert_not_equals | streams |
| 1 | FAIL: Failed to construct 'ReadableStreamDefaultReader' | streams |
