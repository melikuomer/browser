## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css/css-color | 377 | 126 | 251 | 0 | 1342 | 11367 |
| css/compositing | 75 | 11 | 64 | 0 | 9 | 158 |
| **total** | 452 | 137 | 315 | 0 | 1351 | 11525 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 236 | reftest pixels differ:  | css/compositing, css/css-color |
| 34 | FAIL: assert_equals | css/compositing, css/css-color |
| 33 | FAIL: assert_true | css/compositing, css/css-color |
| 6 | FAIL: assert_not_equals | css/compositing, css/css-color |
| 5 | FAIL: Colors do not match. Actual | css/css-color |
| 3 | NumberFormatException: For input string | css/compositing |
| 2 | Node.computedStyleMap is not a function | css/css-color |
| 1 | FAIL: assert_in_array | css/css-color |
| 1 | FAIL: assert_approx_equals | css/compositing |
