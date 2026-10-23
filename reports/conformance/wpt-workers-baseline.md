## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| workers | 252 | 1 | 251 | 48 | 3 | 435 |
| **total** | 252 | 1 | 251 | 48 | 3 | 435 |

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
| 130 | Worker is not defined | workers |
| 61 | harness TIMEOUT::  | workers |
| 57 | SharedWorker is not defined | workers |
| 11 | NOTRUN::  | workers |
| 2 | TIMEOUT: Test timed out | workers |
| 2 | with_iframe is not defined | workers |
| 2 | Object.open is not a function | workers |
| 1 | FAIL: assert_throws_js | workers |
| 1 | FAIL: cannot set property 'onmessage' of undefined | workers |
| 1 | FAIL: assert_throws_dom | workers |
| 1 | FAIL: assert_class_string | workers |
| 1 | FAIL: assert_equals | workers |
| 1 | cannot read property 'hello' | workers |
| 1 | FAIL: assert_not_equals | workers |
