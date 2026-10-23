## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| workers | 252 | 120 | 132 | 48 | 451 | 354 |
| **total** | 252 | 120 | 132 | 48 | 451 | 354 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| workers | cross-origin isolation | 2 |
| workers | https | 11 |
| workers | other hosts/ports | 12 |
| workers | python handler | 18 |
| workers | worker-only (no window variant) | 5 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 57 | SharedWorker is not defined | workers |
| 16 | FAIL: assert_equals | workers |
| 15 | harness TIMEOUT::  | workers |
| 10 | Worker is not defined | workers |
| 8 | TIMEOUT: Test timed out | workers |
| 6 | FAIL: assert_true | workers |
| 5 | NOTRUN::  | workers |
| 4 | FAIL: assert_unreached | workers |
| 4 | FAIL: assert_regexp_match | workers |
| 4 | FAIL: assert_array_equals | workers |
| 3 | FAIL: Only ArrayBuffers can be transferred here. | workers |
| 3 | FAIL: assert_class_string | workers |
| 3 | FAIL: promise_test | workers |
| 2 | FAIL: assert_throws_js | workers |
| 2 | with_iframe is not defined | workers |
| 2 | FAIL: assert_throws_dom | workers |
| 2 | FAIL: Failed to execute 'importScripts' on 'WorkerGlobalScope' | workers |
| 2 | Object.open is not a function | workers |
| 2 | FAIL: assert_not_equals | workers |
| 1 | requestAnimationFrame is not defined | workers |
