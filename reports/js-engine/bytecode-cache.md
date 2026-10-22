# Per-URL bytecode cache on disk (queue item #63; faster-than-jit.md section 7 item 4)

Host only. Every number is measured unless it says hypothesis. The VM was running daily-learn's Gradle unit tests
throughout (load average 4-5 on 2 cores), so the absolute times are inflated and noisy; the ratios hold the same
load on both sides.

## What it does

`src/c/script_cache.{h,c}`. Process lifetime, one per JsProcess, in the app's cache dir (`getCacheDir()/scripts`).

- **Key**: the script's URL (file name = 64-bit hash of it, the URL itself stored and compared). Checked against the
  source's length and 64-bit hash: a changed script is a miss and replaces its entry. Eval kind (classic or module)
  stored and compared.
- **Engine build**: every file carries the engine id; a file from another build is deleted, never read. The APK's id is
  build.sh's SOURCE_ID (the same hash `--pgo-use` checks: QuickJS + src/c sources and flags), passed as
  `-DBROWSER_ENGINE_ID`.
- **Corruption**: a 64-bit checksum over everything after it, verified before JS_ReadObject sees a byte (QuickJS trusts
  the bytecode it reads). Short, truncated, wrong-magic, bad-checksum or unreadable files are deleted and the script is
  compiled. Writes go to `<name>.tmp` and are renamed, so a reader sees an old file or a whole new one; leftover .tmp
  files are deleted at startup. No fsync: after a power cut a renamed file may hold garbage, which the checksum turns
  into a miss.
- **What is cached**: external classic scripts and modules (including imports and dynamic import()), named by an http(s)
  URL, of at least 2048 bytes. Not inline scripts: the shell names them "<page URL> inline script N", so every
  search-results page (a new URL per query) would write new entries. Not tiny scripts: a file read costs more than
  compiling them (hypothesis from the 2-4 ns/byte read and ~0.15 ms/KB compile rates below, not measured at 2 KB).
- **Source text kept** in the bytecode: Function.prototype.toString and error line numbers must be the same on a first
  and a second visit. Cost measured below (files 1.3-4.6x bigger than stripped; read 3-30 % slower).
- **Cap: 64 MB**, least recently used evicted first (a hit refreshes the file's mtime) down to 48 MB. Why 64: the 20
  Speedometer 3.1 workloads with source text kept make 56 files, 20.1 MB; the six script-heavy site fixtures (dotnet,
  facebook, google sign-in, kagi, marginalia, wikipedia portal) make 23 files, 14.5 MB. 32 MB would already evict
  while alternating between those two sets; 64 MB holds both with room for about as many again. It is the app's cache
  dir, which Android empties itself when storage runs low.

Engine patches (vendor/quickjs-ng/VENDORED.txt, "browser patch (#63)"): JS_ResolveModuleKeepFailed, and JS_ReadModule
no longer loads imports in the middle of a read. The first version deadlocked on that (the loader re-entered the cache
under its lock), and upstream's read path frees a module whose import fails while modules loaded meanwhile may point at
it: the bug #53 crash shape. Imports are resolved right after reading, the way JS_Eval's own path does it.

## Decision data measured before building (host gcc -O2, best of 5)

| bundle | source B | compile ms | with source: bytecode B / read ms (x faster) | stripped: B / read ms (x) |
|---|---:|---:|---:|---:|
| news-nuxt entry | 800,824 | 96.32 | 1,055,413 / 5.13 (18.8x) | 819,563 / 4.92 (19.6x) |
| angular-complex main | 233,901 | 51.41 | 1,082,812 / 3.29 (15.6x) | 336,917 / 2.80 (18.4x) |
| react-redux app.bundle | 170,420 | 31.16 | 721,995 / 1.92 (16.2x) | 194,391 / 1.33 (23.4x) |

Read path pieces (google sign-in's 1.2 MB script, 3.5 MB of bytecode): checksum 1.20 ms, source hash 0.40 ms,
JS_ReadObject 10.66 ms. Write path (same script): JS_WriteObject 7.36 ms, file write + rename 2.72 ms.

## Success criterion: CodeMirror and Nuxt, second visit

Through the real Speedometer 3.1 runner under SiteProbe, timing build (`SCRIPT_CACHE=<dir>
tests/measure/profile/phases.sh <suite>`, three runs on one cache directory, each a fresh JVM),
logs/043119-c63-phases-cache.log:

| workload | visit 1: compile (writes) | visit 2: compile + cache read | visit 3 | compile time ratio |
|---|---|---|---|---:|
| Editor-CodeMirror | 281.4 ms in 13 compiles (44.1 ms writing 11 files, 4.1 MB) | 0.1 + 18.6 ms (11 hits) | 0.1 + 22.3 ms | 12.6-15.1x |
| NewsSite-Nuxt | 274.3 ms in 11 (15.0 ms writing 10 files, 1.3 MB) | 0.1 + 12.1 ms (10 hits) | 0.0 + 13.2 ms | 20.8-22.7x |

Criterion (>= 10x less in script compile on the second visit): met for both.

The first visit pays for the writes: +15.7 % of compile time on CodeMirror, +5.5 % on Nuxt.

All 20 workloads, cold then warm on one cache (`SCRIPT_CACHE=... tests/measure/speedometer-suites.sh` twice):
40 of 40 runs "done true", no error (logs/043306-c63-speedometer-suites-cache.log).

## Page loads of the saved site fixtures, first visit vs second

`tests/measure/script_cache.sh 5`: per round an empty cache, then three JVMs (no cache, visit 1, visit 2) loading the
six fixtures offline (HTML and saved external scripts; sheets not applied); -O2 library like the APK's. "scripts" is
PageScripts.run (every script compiled or read back, run, then DOMContentLoaded/load); "load" adds parse and navigate.
logs/043918-c63-script-cache-sites-5.log. Medians of 5 rounds:

| fixture | scripts ms: no cache / visit 1 / visit 2 | load ms: no cache / visit 1 / visit 2 | visit 2 scripts, raw |
|---|---|---|---|
| dotnet | 464.0 / 540.9 / 403.5 | 681.5 / 736.2 / 624.0 | 403.5 412.1 401.6 387.4 451.3 |
| facebook | 489.2 / 573.0 / 240.4 | 531.4 / 641.7 / 315.4 | 225.6 214.6 251.0 268.5 240.4 |
| google-signin | 262.1 / 266.7 / 109.3 | 295.6 / 310.8 / 144.9 | 102.7 98.7 109.3 111.2 109.3 |
| kagi-home | 1.1 / 2.6 / 1.0 | 15.4 / 16.2 / 17.7 | 0.9 1.0 1.1 0.8 1.0 |
| marginalia | 0.8 / 1.5 / 0.8 | 14.1 / 14.7 / 13.8 | 1.4 0.8 0.9 0.7 0.8 |
| wikipedia-portal | 15.8 / 14.2 / 11.8 | 43.8 / 40.3 / 40.5 | 9.9 15.5 9.2 11.8 11.8 |

Cache after a round: 23 files, 14,490,509 B. Reading those numbers:
- facebook and google sign-in second visits spend about half the script time.
- dotnet gains less: its time is mostly running its scripts, not compiling them.
- kagi, marginalia and the wikipedia portal have small scripts. Their differences are within this VM's noise.
- Visit 1 is slower than no cache on the big sites (+77 ms dotnet, +84 ms facebook). That is the write cost (below)
  plus noise.

Timing-build breakdown of the same fixtures, dotnet + facebook, one JVM per visit
(logs/050555-c63-sites-timing-breakdown.log):
- No cache: compile 613.4 ms in 61 compiles.
- Visit 1: compile 597.4 ms, plus 77.0 ms writing 19 files.
- Visit 2: compile 122.1 ms (44 inline, small or changed scripts), plus a cache read of 63.6 ms for 17 hits.

For these sites, then, the cacheable scripts go from about 475 ms of compiling to 64 ms of reading (about 7.5x). That
is less than Speedometer's 12-23x, and I have not found why.
- Hypothesis (mine, not measured): reading allocates every function's bytecode and source text from the page arena's
  size classes, and those reads are slower per byte than the malloc-backed bench (3-4 ns/byte).
- Two dotnet scripts miss on every visit. That is a fixture artifact: one URL appears twice in the page with different
  saved bytes.

## Not done / sharp edges

- First visits pay for the write: JS_WriteObject, a copy, the checksum and the file write, all on the JS thread (+5 to
  +16 % of the compile time measured above; +13 % on dotnet + facebook). Moving the file write off the JS thread is possible, since the bytes no
  longer need QuickJS. It was not done: the copy and the hash would still be on the JS thread, and they are most of the
  cost.
- Inline scripts are not cached (see above).
- The 64-bit content hash means two different versions of one URL's script collide with odds of about 2^-64. The
  checksum guards corruption, not tampering: the directory belongs to the app.
- No phone numbers. The phone's flash read speed and the NDK clang build of JS_ReadObject decide the real ratio.
