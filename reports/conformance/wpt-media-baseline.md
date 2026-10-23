## Results

| directory | tests run | passed | failed | skipped | subtests passed | subtests failed |
|---|---:|---:|---:|---:|---:|---:|
| html/semantics/embedded-content/media-elements | 250 | 26 | 224 | 73 | 223 | 436 |
| media-source | 82 | 1 | 81 | 4 | 22 | 568 |
| **total** | 332 | 27 | 305 | 77 | 245 | 1004 |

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
| 106 | harness TIMEOUT::  | html/semantics/embedded-content/media-elements, media-source |
| 71 | MediaSource is not defined | html/semantics/embedded-content/media-elements, media-source |
| 65 | TIMEOUT: Test timed out | html/semantics/embedded-content/media-elements |
| 38 | NOTRUN::  | html/semantics/embedded-content/media-elements |
| 33 | Node.addTextTrack is not a function | html/semantics/embedded-content/media-elements |
| 18 | Node.play is not a function | html/semantics/embedded-content/media-elements |
| 15 | FAIL: assert_equals | html/semantics/embedded-content/media-elements |
| 12 | cannot read property 'length' | html/semantics/embedded-content/media-elements |
| 10 | FAIL: cannot set property 'mode' of undefined | html/semantics/embedded-content/media-elements |
| 9 | FAIL: assert_true | html/semantics/embedded-content/media-elements, media-source |
| 7 | FAIL: assert_unreached | html/semantics/embedded-content/media-elements |
| 5 | VTTCue is not defined | html/semantics/embedded-content/media-elements |
| 4 | Node.load is not a function | html/semantics/embedded-content/media-elements |
| 4 | FAIL: assert_false | html/semantics/embedded-content/media-elements |
| 4 | cannot read property 'mode' | html/semantics/embedded-content/media-elements |
| 2 | TextTrackCue is not defined | html/semantics/embedded-content/media-elements |
| 2 | FAIL: promise_test | html/semantics/embedded-content/media-elements |
| 2 | cannot read property 'addEventListener' | html/semantics/embedded-content/media-elements |
| 2 | Audio is not defined | html/semantics/embedded-content/media-elements |
| 2 | Node.pause is not a function | html/semantics/embedded-content/media-elements |
