## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| html/semantics/embedded-content/media-elements | 250 | 98 | 152 | 73 | 470 | 246 |
| media-source | 82 | 47 | 35 | 4 | 460 | 257 |
| **total** | 332 | 145 | 187 | 77 | 930 | 503 |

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
| 61 | harness TIMEOUT::  | html/semantics/embedded-content/media-elements, media-source |
| 60 | TIMEOUT: Test timed out | html/semantics/embedded-content/media-elements, media-source |
| 19 | FAIL: assert_true | html/semantics/embedded-content/media-elements, media-source |
| 19 | FAIL: Text tracks are not supported here yet. | html/semantics/embedded-content/media-elements |
| 18 | FAIL: assert_equals | html/semantics/embedded-content/media-elements, media-source |
| 14 | harness ERROR: NotSupportedError | html/semantics/embedded-content/media-elements |
| 13 | FAIL: cannot set property 'mode' of undefined | html/semantics/embedded-content/media-elements |
| 7 | FAIL: assert_unreached | html/semantics/embedded-content/media-elements, media-source |
| 6 | cannot read property 'mode' | html/semantics/embedded-content/media-elements |
| 5 | FAIL: assert_false | html/semantics/embedded-content/media-elements, media-source |
| 5 | VTTCue is not defined | html/semantics/embedded-content/media-elements |
| 5 | reftest pixels differ:  | html/semantics/embedded-content/media-elements |
| 3 | FAIL: assert_throws_js | html/semantics/embedded-content/media-elements, media-source |
| 3 | cannot read property 'cues' | html/semantics/embedded-content/media-elements |
| 2 | TextTrackCue is not defined | html/semantics/embedded-content/media-elements |
| 2 | FAIL: promise_test | html/semantics/embedded-content/media-elements |
| 2 | FAIL: assert_throws_dom | html/semantics/embedded-content/media-elements, media-source |
| 2 | FAIL: assert_array_equals | html/semantics/embedded-content/media-elements |
| 2 | FAIL: assert_not_equals | html/semantics/embedded-content/media-elements, media-source |
| 2 | FAIL: assert_own_property | media-source |
