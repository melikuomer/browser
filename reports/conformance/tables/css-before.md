## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css | 12494 | 5584 | 6910 | 91 | 6562 | 13336 |
| **total** | 12494 | 5584 | 6910 | 91 | 6562 | 13336 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| css | other hosts/ports | 10 |
| css | python handler | 3 |
| css | testdriver (needs automation) | 76 |
| css | xml document | 2 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 5630 | reftest pixels differ:  | css |
| 780 | FAIL: assert_equals | css |
| 226 | FAIL: assert_true | css |
| 114 | harness TIMEOUT::  | css |
| 52 | FAIL: assert_not_equals | css |
| 27 | CSS is not defined | css |
| 25 | FAIL: unsupported selector | css |
| 24 | FAIL: assert_approx_equals | css |
| 24 | FAIL: Cannot convert undefined or null to object | css |
| 19 | cannot read property 'insertRule' | css |
| 11 | cannot read property 'cssRules' | css |
| 7 | NOTRUN::  | css |
| 7 | TIMEOUT: Test timed out | css |
| 6 | harness ERROR: Test named 'Basic usage' specified N 'cleanup' function, and N failed. | css |
| 5 | Node.animate is not a function | css |
| 5 | FAIL: assert_in_array | css |
| 4 | FAIL: assert_unreached | css |
| 4 | harness ERROR: N duplicate test names | css |
| 4 | FAIL: assert_false | css |
| 4 | FAIL: assert_throws_dom | css |
