## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| html/semantics/embedded-content/media-elements | 250 | 106 | 144 | 73 | 493 | 223 |
| media-source | 82 | 57 | 25 | 4 | 477 | 240 |
| **total** | 332 | 163 | 169 | 77 | 970 | 463 |

A test passes when its harness finished OK and every subtest passed (reftests: the pixels compare as WPT says, fuzzy included). Subtest counts are testharness subtests.

## Skipped

| directory | reason | tests |
|---|---|---:|
| html/semantics/embedded-content/media-elements | https | 5 |
| html/semantics/embedded-content/media-elements | manual | 3 |
| html/semantics/embedded-content/media-elements | other hosts/ports | 48 |
| html/semantics/embedded-content/media-elements | python handler | 15 |
| html/semantics/embedded-content/media-elements | testdriver (needs automation) | 2 |
| media-source | cross-origin isolation | 1 |
| media-source | https | 2 |
| media-source | testdriver (needs automation) | 1 |

## Top 20 failure causes (tests affected)

| tests | cause | directories |
|---:|---|---|
| 60 | harness TIMEOUT::  | html/semantics/embedded-content/media-elements, media-source |
| 59 | TIMEOUT: Test timed out | html/semantics/embedded-content/media-elements, media-source |
| 19 | FAIL: Text tracks are not supported here yet. | html/semantics/embedded-content/media-elements |
| 14 | harness ERROR: NotSupportedError | html/semantics/embedded-content/media-elements |
| 14 | FAIL: assert_true | html/semantics/embedded-content/media-elements, media-source |
| 13 | FAIL: assert_equals | html/semantics/embedded-content/media-elements, media-source |
| 13 | FAIL: cannot set property 'mode' of undefined | html/semantics/embedded-content/media-elements |
| 6 | cannot read property 'mode' | html/semantics/embedded-content/media-elements |
| 5 | VTTCue is not defined | html/semantics/embedded-content/media-elements |
| 5 | reftest pixels differ:  | html/semantics/embedded-content/media-elements |
| 4 | FAIL: assert_false | html/semantics/embedded-content/media-elements, media-source |
| 3 | FAIL: assert_throws_js | html/semantics/embedded-content/media-elements, media-source |
| 3 | cannot read property 'cues' | html/semantics/embedded-content/media-elements |
| 2 | TextTrackCue is not defined | html/semantics/embedded-content/media-elements |
| 2 | FAIL: promise_test | html/semantics/embedded-content/media-elements |
| 2 | FAIL: assert_unreached | html/semantics/embedded-content/media-elements, media-source |
| 2 | FAIL: assert_own_property | media-source |
| 2 | harness ERROR: Error | media-source |
| 1 | cannot read property 'features' | html/semantics/embedded-content/media-elements |
| 1 | harness ERROR: N duplicate test name | html/semantics/embedded-content/media-elements |
