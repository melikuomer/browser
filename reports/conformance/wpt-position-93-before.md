## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| css/css-position | 363 | 108 | 255 | 3 | 837 | 670 |
| css/CSS2/abspos | 33 | 21 | 12 | 0 | 1 | 5 |
| css/CSS2/positioning | 528 | 328 | 200 | 0 | 5 | 8 |
| css/CSS2/visudet | 38 | 18 | 20 | 0 | 0 | 0 |
| css/CSS2/normal-flow | 770 | 481 | 289 | 1 | 76 | 42 |
| **total** | 1732 | 956 | 776 | 4 | 919 | 725 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| css/CSS2/normal-flow | other hosts/ports | 1 |
| css/css-position | other hosts/ports | 2 |
| css/css-position | testdriver (needs automation) | 1 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 683 | reftest pixels differ:  | css/CSS2/abspos, css/CSS2/normal-flow, css/CSS2/positioning, css/CSS2/visudet, css/css-position |
| 70 | FAIL: assert_equals | css/CSS2/abspos, css/CSS2/normal-flow, css/CSS2/positioning, css/css-position |
| 18 | FAIL: assert_true | css/css-position |
| 3 | FAIL: assert_not_equals | css/css-position |
| 1 | harness TIMEOUT::  | css/css-position |
| 1 | NOTRUN::  | css/css-position |
| 1 | FAIL: assert_unreached | css/css-position |
| 1 | FAIL: assert_less_than | css/css-position |
| 1 | Node.showPopover is not a function | css/css-position |
| 1 | cannot read property 'scrollTop' | css/css-position |
| 1 | Node.elementsFromPoint is not a function | css/CSS2/normal-flow |
