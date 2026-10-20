# m12 part 1: PGO reproduction and the engine-time split

Queue item #51, items 1 of faster-than-jit.md section 7 plus C-level PGO. Host numbers are measured; phone numbers
are **pending the owner's run** of the two measurement APKs.

## (a) PGO on the host: the earlier table does not reproduce

`reports/js-engine/bench/pgo.sh` builds the vendored QuickJS-ng twice with the NDK's clang 21 (the APK's compiler,
targeting x86_64-linux-gnu): plain -O2, and -O2 with `-fprofile-instr-use` from a profile trained on micro.js
**without** four held-out loops (array_map_filter_reduce, string_replace_regex, call_small_function,
numeric_float_loop). Three interleaved rounds, min per loop. The host has no glibc clang profile runtime; the NDK's
x86_64-android one links through two shimmed bionic symbols (pgo_shim.c). Log: logs/164342-pgo.log (raw jsonl beside it).

| set | geomean (plain / pgo time) | range |
|---|---:|---|
| trained, 19 loops | 1.003x | 0.786x (prop_monomorphic) .. 1.301x (json_roundtrip) |
| held out, 4 loops | 0.987x | 0.884x (map) .. 1.175x (numeric float); regex 1.005x, calls 0.909x |

Measured, not inferred: property access, prototype-chain calls and the closure-counter loop got 14-21 % **slower**
with the profile; string building, JSON, vdom diff and allocation got 4-30 % faster. The unverified table the owner
was shown (1.04-1.19x on trained loops; numeric -6 %, regex -16 % held out) is refuted on this host: trained loops
are a wash, numeric float went +17.5 % and regex +0.5 %.

Hypothesis (mine, not measured): the profile moves the hot paths of JS_CallInternal's dispatch and the property
lookup around in ways that cost the dispatch-bound loops more than the runtime-library loops gain. Only the phone
run on Speedometer + page loads can say whether PGO is worth adopting (section 7 asks for >= 5 % phone geomean).

## (b) Where JS-bound time goes on the host

Timing build of libbrowser.so (-O2, `-DBROWSER_TIMING`), `tests/measure/profile/phases.sh <suite>` under SiteProbe
with the real Speedometer 3.1 runner, whole process (page load and runner included). Exclusive time per phase from a
phase stack: **js** = inside QuickJS (interpreter, its builtins, and the JS-implemented web APIs of src/js/prelude.js),
**bindings** = the browser's own C functions QuickJS calls (96 registered), **style**, **layout**.
Log: logs/165446-split.log.

| workload | js | bindings | style | layout | engine time |
|---|---:|---:|---:|---:|---:|
| TodoMVC-React-Redux | 96.9 % | 2.3 % | 0.6 % | 0.2 % | 1197 ms |
| TodoMVC-jQuery | 80.6 % | 17.3 % | 2.0 % | 0.1 % | 1920 ms |
| React-Stockcharts-SVG | 98.0 % | 1.2 % | 0.8 % | 0.1 % | 1438 ms |
| TodoMVC-Lit-Complex-DOM | 21.6 % | 7.9 % | 66.4 % | 4.0 % | 737 ms |

What this decides (my reading): for React-Redux and Stockcharts the time is the interpreter, so section 7 items
2/3 (runtime-library fixes, inline caches) come before binding work; jQuery has a real binding share (17 %, 156k
calls) worth a binding-level look; Lit-Complex-DOM is a style problem (two thirds in style), not a JS one.

Overhead: two clock reads per phase switch (~300k switches for Stockcharts); not separately measured.

## (c) Phone builds for one owner run

- `out/browser-m12-timing.apk` (scripts/build.sh --variant timing, versionCode 20, 3937751 B, sha256
  4b7d2d72bd0b...): the same split since app start, appended to the exported error log (console "Log").
- `out/browser-m12-pgo-gen.apk` (--variant pgo-gen, 6415900 B, sha256 400ab4e1ed11...): `-fprofile-instr-generate`
  for QuickJS and src/c; opens the training set (scripts/pgo-training.txt: Speedometer 3.1 + 11 sites) as tabs on its
  first start; the error-log export also writes and shares `browser-<source id>.profraw` (the runtime's own at-exit
  write never happens in an Android app). Debug-only builds.
- Using the profile: `scripts/pgo-merge.sh browser-<id>.profraw` -> out/pgo/<id>.profdata (+ .source-id), then
  `scripts/build.sh --pgo-use out/pgo/<id>.profdata`. The source id hashes the engine's C sources and flags; a
  profile from other sources is refused (tested: exit 3 with a wrong id; the accept path built with a stand-in host
  profile, logs/*-build-m12-pgo-use-*.log, that APK deleted), and clang's out-of-date profile warning is an error.
- Both APKs: static checks 18 passed 0 failed; download pages rendered and verified (download-page/index.html is the
  timing build's, index-m12-pgo-gen.html the pgo-gen's), not published.

## (d) Phone numbers

Pending the owner's run. The table in (b) gets a phone column from the timing APK's export; PGO is judged by
Speedometer on a --pgo-use build against the same sources without it.
