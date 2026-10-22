## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| streams | 87 | 56 | 31 | 2 | 1191 | 302 |
| encoding/streams | 12 | 8 | 4 | 1 | 82 | 24 |
| fetch/api/response | 28 | 0 | 28 | 4 | 52 | 170 |
| **total** | 127 | 64 | 63 | 7 | 1325 | 496 |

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
| 18 | FAIL: promise_test | encoding/streams, fetch/api/response, streams |
| 13 | FAIL: assert_equals | fetch/api/response, streams |
| 10 | FAIL: assert_throws_js | fetch/api/response, streams |
| 7 | harness TIMEOUT::  | encoding/streams, fetch/api/response, streams |
| 6 | FAIL: assert_true | fetch/api/response, streams |
| 6 | cannot read property 'getReader' | fetch/api/response |
| 5 | FAIL: assert_false | fetch/api/response, streams |
| 4 | FAIL: Failed to execute 'getReader' on 'ReadableStream' | streams |
| 4 | FAIL: assert_unreached | fetch/api/response, streams |
| 4 | TIMEOUT: Test timed out | fetch/api/response, streams |
| 3 | FAIL: assert_throws_dom | streams |
| 3 | cannot read property 'pipeTo' | fetch/api/response |
| 2 | cannot read property 'respond' | streams |
| 2 | FAIL: assert_array_equals | streams |
| 2 | cannot read property 'pipeThrough' | fetch/api/response, streams |
| 2 | Object.formData is not a function | fetch/api/response |
| 2 | Object.blob is not a function | fetch/api/response |
| 2 | Function.redirect is not a function | fetch/api/response |
| 2 | FAIL: not a function | fetch/api/response |
| 1 | FAIL: assert_class_string | streams |
