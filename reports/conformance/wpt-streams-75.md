# #75: WPT streams, encoding/streams, fetch/api/response

Corpus: web-platform-tests 819e9fa (scripts/wpt-checkout.sh; /streams/, /encoding/streams/ and
/encoding/resources/ added to the sparse set for #75). Runner: tests/wpt/wpt.sh (WptRunner on
Browser.java + HostSkin, the core in C behind it), host JVM openjdk 21.0.12.1. Raw results:
wpt-streams-{baseline,r1,r2,r3,r4}.{md,json.gz} next to this file.

## Before and after

| directory | tests run | passed before | after | subtests passed before | after | subtests failed after |
|---|---:|---:|---:|---:|---:|---:|
| streams | 87 | 0 | 61 | 26 | 1204 | 289 |
| encoding/streams | 12 | 0 | 9 | 0 | 97 | 9 |
| fetch/api/response | 28 | 0 | 22 | 45 | 211 | 11 |
| **total** | 127 | 0 | 92 | 71 | 1512 | 309 |

Skipped, both runs: 7 (streams: 2 need https; encoding/streams: 1 needs cross-origin isolation;
fetch/api/response: 4 need python handlers, among them the network-streaming ones
response-cancel-stream and response-clone; the network path is covered by tests/kagi_stream and
web_globals test_fetch_streams instead).

Newly passing tests: 92. Newly failing tests: 0. Subtests that passed in the baseline and fail now: 0.

## Rounds

| round | log | tests passed | subtests passed | what |
|---|---|---:|---:|---|
| baseline | logs/161330-c75-wpt-streams-baseline.log | 0 | 71 | before any streams code |
| r1 | logs/163433-c75-wpt-streams-r1.log | 64 | 1325 | src/js/streams.js |
| r2 | logs/164205-c75-wpt-streams-r2.log | 88 | 1482 | new-promise "resolved with", pipe write a microtask later, from() on primitives, AbortSignal brand, Response/Request body records, fetch() streamed |
| r3 | logs/170708-c75-wpt-streams-r3.log | 90 | 1510 | interface globals as data properties, UTF-16, bytes by callback (broken then()), formData edges |
| r4 | logs/171039-c75-wpt-streams-r4.log | 92 | 1512 | immutable headers on fetched / error / redirect responses |

r3 had one newly failing test, response-form-data "Empty form data", from making an empty
FormData an empty body for response-consume-empty; the two WPT files disagree and the HTML
standard's multipart encoding says "--boundary--", so r4 went back to it (response-consume-empty
keeps 1 failing subtest).

## What is left (failing subtests in r4, by cause)

| subtests | tests | cause | what it would take |
|---:|---:|---|---|
| 229 | 12 | byte streams: ReadableByteStreamController, BYOB reader and request, read({min}) | the standard's byte-stream half (pull-into descriptors, buffer transfer/detach); about the size of the default-stream code again. Real pages rarely ask for BYOB readers. |
| 45 | 8 | transferable streams (postMessage) | structured transfer of streams over a MessagePort pair; needs transfer lists in structuredClone first |
| 12 | 3 | owning type (tentative) | VideoFrame and transfer lists; tentative spec |
| 11 | 5 | realms: a stream or Response used from another iframe's realm | slots shared across realms and promises made in the stream's realm |
| 9 | 2 | legacy encodings in TextDecoder(Stream) (Shift_JIS, ISO-2022-JP, iso-8859-2, ascii labels) | a native decoder binding over text_decode.c (single-byte) and the platform (multi-byte) |
| 1 | 1 | response-consume-empty: empty FormData body | conflicts with response-form-data (see above) |
| 1 | 1 | idlharness: stringification of a BYOB request | byte streams |
| 1 | 1 | multi-globals url-parsing | realms |

## Gate

72 of these tests (11 encoding/streams, 21 fetch/api/response, every other streams test) are in
tests/wpt/fast-subset.txt with expectations from three identical runs
(logs/171208-c75-wpt-gate-stability.log); the suite goes red when one expectation is raised
(logs/171326-c75-wpt-gate-red-proof.log).

## Benches

Prelude cost per page, base 3194081 vs this JS (tests/measure/prelude_ab.sh, 15 rounds A, B, A2,
host under load ~4 from other lanes, logs/171347-c75-prelude-ab.log): example.com +0.4 % (floor
+-9.3 %), google-home-tr +0.8 % (floor +-8.3 %): within noise. Page loads: see NOTES.md "#75".
