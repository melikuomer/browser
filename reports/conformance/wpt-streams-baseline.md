# WPT streams baseline (#75), corpus 819e9fa (streams/, encoding/streams/, fetch/api/response/), tree a7e3582, host JVM runner (tests/wpt/WptRunner.java through the C core), JDK 21.0.12.1

## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| streams | 87 | 0 | 87 | 2 | 26 | 1399 |
| encoding/streams | 12 | 0 | 12 | 1 | 0 | 106 |
| fetch/api/response | 28 | 0 | 28 | 4 | 45 | 165 |
| **total** | 127 | 0 | 127 | 7 | 71 | 1670 |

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
| 70 | ReadableStream is not defined | encoding/streams, fetch/api/response, streams |
| 23 | WritableStream is not defined | fetch/api/response, streams |
| 15 | TransformStream is not defined | streams |
| 9 | harness TIMEOUT::  | encoding/streams, fetch/api/response, streams |
| 8 | FAIL: assert_equals | fetch/api/response, streams |
| 6 | cannot read property 'getReader' | fetch/api/response |
| 5 | FAIL: promise_test | encoding/streams, fetch/api/response, streams |
| 4 | CountQueuingStrategy is not defined | streams |
| 4 | TextDecoderStream is not defined | encoding/streams |
| 4 | FAIL: assert_throws_js | fetch/api/response |
| 3 | TIMEOUT: Test timed out | fetch/api/response |
| 2 | ByteLengthQueuingStrategy is not defined | streams |
| 2 | TextEncoderStream is not defined | encoding/streams |
| 2 | Object.formData is not a function | fetch/api/response |
| 2 | Object.blob is not a function | fetch/api/response |
| 2 | Function.redirect is not a function | fetch/api/response |
| 2 | FAIL: assert_true | fetch/api/response |
| 1 | FAIL: assert_own_property | streams |
| 1 | FAIL: not a function | streams |
| 1 | ReadableStreamDefaultReader is not defined | streams |
