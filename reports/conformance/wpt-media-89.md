# WPT media rounds for #89 (media elements and Media Source Extensions)

Corpus: web-platform-tests 819e9fa2 (2026-10-20), sparse checkout ~/tools/wpt with /media and /media-source
added for this item (15 MB + 3.1 MB on disk, 202 files; sized first through the GitHub tree API: 14 737 680 +
2 738 458 bytes). Runner: tests/wpt/wpt.sh (WptRunner on the host JVM, JDK 21.0.12.1, the Java skin with the
tools-only fake decoder and no autoplay policy), `--timeout 12000` (movie_5 plays for 5 s). Directories:
html/semantics/embedded-content/media-elements and media-source.

| run | what | tests passed / run | subtests passed / failed | report |
|---|---|---:|---:|---|
| baseline | the core before #89 (worktree of 2045509, its own runner) | 27 / 332 | 245 / 1004 | wpt-media-baseline.md |
| r1 | the media core as first committed (832b70c) | 114 / 332 | 824 / 609 | wpt-media-r1.md |
| r2 | round 1: stable state, media before load, MSE IDL details | 145 / 332 | 930 / 503 | wpt-media-r2.md |
| r3 | rounds 2-3: type rules, muted latch, decode order, seekable... | 161 / 332 | 968 / 465 | wpt-media-r3.md |
| r4 | media fragments, live seekable before metadata | 163 / 332 | 970 / 463 | wpt-media-r4.md |

Per directory at r4: media-elements 106 of 250 (493 subtests passed, 223 failed), media-source 57 of 82 (477 / 240).
77 tests are skipped by the runner for reasons it counts (other hosts/ports 48, Python handlers 15, https 7, manual 3,
testdriver 3, cross-origin isolation 1).

## Newly failing against the baseline (4), each explained

- loading-the-media-resource/resource-selection-invoke-set-src-in-namespace.html: setAttributeNS('bogus', 'src', '')
  must not start a load. Attribute namespaces are not modelled (setAttributeNS stores the plain name), so it loads.
  It passed before only because nothing loaded at all.
- track/track-element/track-cue-rendering-after-controls-added.html, -after-controls-removed.html,
  track-webvtt-non-snap-to-lines.html (reftests): before, neither test nor reference drew anything; now the video
  box and the reference's controls bar are drawn, while the test's script stops at addTextTrack (text tracks are not
  implemented). They need text tracks.

## What is left, by group (r4: 169 failing)

| group | tests | what it takes |
|---|---:|---|
| text tracks (track/, interfaces/TextTrack*, VTTCue, TrackEvent, HTMLTrackElement) | ~125 | TextTrack, TextTrackList, cues and their timing (time marches on), a WebVTT parser, cue rendering: days of work; YouTube draws its own captions |
| MSE in dedicated workers (MediaSourceHandle) | 7 | MediaSource on a worker thread with its handle transferred to the page |
| WebCodecs into MSE (appendEncodedChunks) | 2 | WebCodecs first |
| frame-accurate playback (correct-frames, last-frame-dimensions, short-frame endOfStream) | 4 | timing the tests read off canvas draws of the video, not available on the host |
| audio/video track lists (avtracks, activesourcebuffers' track switching) | 2 | AudioTrackList/VideoTrackList with enabled/selected |
| the rest, one cause each | ~29 | permissionsPolicy, controlsList, quota-exceeded's gap check, seek during a pending seek's order, error-sequence's ordering, history back in an iframe, playback in a detached document, ogg/iamf (optional) |

## The gate

64 of the passing media tests (314 subtests) joined tests/wpt/fast-subset.txt and fast-expected.json: picked from
r4 by excluding playback, seeking and timing-dependent names, then run three times in a row at the gate's default
4000 ms timeout: 64 passed each time [logs/212118-89-media-fast-trials.log]. Raising one expectation
(mediasource-closed.html 10 -> 11 subtests) makes the suite fail with exit 1 [logs/113751-c83-wpt-fast-gate-raised.log].
