# Per-URL bytecode cache on disk (queue item #63; faster-than-jit.md section 7 item 4)

Queue item #65 changed how files are made (writer thread, source as offsets): see "#65" at the end. The sections
before it describe #63 and are kept as measured then; where #65 changed a fact, the bullet says so.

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
  compiled. Writes go to a temporary file and are renamed, so a reader sees an old file or a whole new one; leftover
  .tmp files are deleted at startup. No fsync: after a power cut a renamed file may hold garbage, which the checksum
  turns into a miss. (#65: all of that now happens on the cache's writer thread.)
- **What is cached**: external classic scripts and modules (including imports and dynamic import()), named by an http(s)
  URL, of at least 2048 bytes. Not inline scripts: the shell names them "<page URL> inline script N", so every
  search-results page (a new URL per query) would write new entries. Not tiny scripts: a file read costs more than
  compiling them (hypothesis from the 2-4 ns/byte read and ~0.15 ms/KB compile rates below, not measured at 2 KB).
- **Source text kept** in the bytecode: Function.prototype.toString and error line numbers must be the same on a first
  and a second visit. Cost measured below (files 1.3-4.6x bigger than stripped; read 3-30 % slower). (#65: kept as
  offsets into the script instead of copies; same toString, files about the stripped size.)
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

- (#63) First visits paid for the write on the JS thread. Fixed by #65, below.
- Inline scripts are not cached (see above).
- The 64-bit content hash means two different versions of one URL's script collide with odds of about 2^-64. The
  checksum guards corruption, not tampering: the directory belongs to the app.
- No phone numbers. The phone's flash read speed and the NDK clang build of JS_ReadObject decide the real ratio.

## #65: writes off the JS thread, function sources as offsets

Host, quiet VM this time (load average about 1 on 2 cores; daily-learn idle). Every number measured unless it says
hypothesis.

### What changed

- On a miss the JS thread compiles as it would without a cache, then copies the source into a queue (32 scripts or
  32 MB of source; full means the write is dropped, never waited for; a URL already queued is not queued twice).
- The cache's writer thread (one per cache, nice 10, 4 MB stack) compiles that source again in a runtime of its own,
  serializes it, checksums, writes `<name>.bc.<pid>.<cache>.tmp`, renames it over `<name>.bc`, and evicts. It also does
  the startup .tmp cleanup and directory scan. The lock guards the queue and the counters only, never a file
  operation, a hash or JS_ReadObject. Closing the cache (process destroy) finishes what is queued. No fsync, still: a
  garbage file after a power cut is a checksum miss, and an fsync would force flash write-back during page loads.
- Why compile twice instead of serializing the page's compile: JS_WriteObject must run on the thread that owns the
  page's runtime, and on the JS thread it was not cheap (below). Bytecode belongs to no runtime (the prelude already
  ships that way), and the same engine compiling the same bytes under the same name and flags writes the same program.
  A module's imports are empty stub modules in the writer's runtime: the bytes name imports by specifier, and the page
  links the real ones after a read. Cost: a second compile per first visit of each script, on another core (energy,
  not latency; the battery cost is not measured).
- Function sources: engine patch 3 (VENDORED.txt, "browser patch (#65)"). JS_WriteObjectWithSourceOffsets stores each
  function's source as an offset into the script (checked with memcmp; the text itself if it is not there);
  JS_ReadObjectWithSource points every function's source into one refcounted copy of the script, which the reader has
  anyway (it hashed it to find the file). Function.prototype.toString is unchanged for every function shape
  (tests/test_script_cache.c every_function_source_survives_a_cached_visit). Cache format version 2.

### Red test: first-visit compile within noise of no cache

`tests/measure/script_cache_first_visit.sh 15` then `.py`: an -O2 timing build; per round four JVMs per workload in
rotating order: no cache (side a), no cache (side b), an empty cache (visit 1), the same cache again (visit 2).
Metric: JS-thread script time, compile + cache read + cache write (timing.h counters). Noise floor: the 95 % bootstrap
interval of the A/A median difference (b vs a). Pass: visit 1 is no more than the floor above side a. n = 15 per side.

| run | CodeMirror visit 1 vs no cache (floor) | Nuxt | site fixtures | log |
|---|---|---|---|---|
| before (#63 code) | +26.6 % (5.8): FAIL | +7.6 % (4.0): FAIL | +12.9 % (3.0): FAIL | logs/104048-c65-first-visit-before.log |
| v1: file write + checksum + eviction on the writer, JS_WriteObject on the JS thread | +17.1 % (5.4): FAIL | +2.5 % (7.3): PASS | +8.5 % (2.9): FAIL | logs/105038-c65-first-visit-writer.log |
| v2: writer compiles and writes, source text in the file | +2.3 % (5.1): PASS | +3.3 % (5.0): PASS | -1.7 % (2.5): PASS | logs/110013-c65-first-visit-v2.log |
| v2 stripped (measurement only, toString broken) | +6.6 % (6.5): FAIL | +3.8 % (4.6): PASS | -0.3 % (2.0): PASS | logs/110948-c65-first-visit-v2-stripped.log |
| final (v2 + offsets, commit f002623) | +3.8 % (5.3): PASS | +4.9 % (4.2): FAIL | -0.5 % (3.3): PASS | logs/114506-c65-first-visit-final.log |
| final, writer held until close (measurement only) | +3.0 % (8.3): PASS | -0.2 % (3.8): PASS | -1.1 % (5.0): PASS | logs/115540-c65-first-visit-writer-paused.log |

JS-thread cache work on visit 1 (the "write" counter): before 35.5 / 12.0 / 90.4 ms (CodeMirror / Nuxt / sites), v1
28.7 / 8.7 / 73.1, final 2.3 / 1.0 / 4.1 (the source copy). Each .verdict.txt next to its log has medians and raw runs.

Reading it:
- The JS thread's own cost is gone: 0.5-1.3 % of compile time, the source copy.
- What is left is the JS thread's compile running slower while the writer compiles on the other core. Visit-1 compile
  vs no-cache compile, Nuxt: +2.8, +3.3, +4.3 % in the three runs with the writer running, -0.7 % with it held until
  close. On this 2-vCPU VM that is at the edge of the floor: of nine workload results with the writer running, two
  failed, by 0.1 and 0.7 points (CodeMirror in the stripped run, Nuxt in the final run). My reading, not measured on a
  phone: shared-cache and memory contention between the two cores (the VM shows 2 cores, 1 thread each; the J5040 host
  shares its L2). A phone has 8 cores; whether the effect shows there is not measured.
- If it matters on the phone, the lever is already in the code: hold the writer (script_cache_pause_writer) from
  navigation start until the page's load event, so it works while the page is idle. Not done: no phone numbers say it is
  needed, and it moves the writer's work into whatever the page does after load.

### Second visit, unchanged or better

JS-thread script ms on the second visit, before -> final: CodeMirror 19.6 -> 18.7, Nuxt 10.8 -> 11.4, sites 208.1 ->
177.7 (cache read 71.9 -> 51.9: the offsets format). End to end (PageScripts.run, ScriptCacheBench) visit 2, before ->
final: dotnet 329.3 -> 318.8, facebook 205.7 -> 197.1, google-signin 99.5 -> 92.3 ms.

### Source text in the file or offsets: decision

Measured three ways. Micro-bench (tests/measure/script_cache_write_bench.c, gcc -O2, medians of 15,
logs/114450-c65-write-bench-offsets.log), text / stripped / offsets:

| script | file bytes | JS_WriteObject ms | read ms |
|---|---|---|---|
| google-signin 1.2 MB | 3,516,230 / 1,174,867 / 1,194,160 | 8.65 / 5.25 / 6.94 | 10.42 / 8.01 / 8.38 |
| facebook 1.1 MB | 3,325,698 / 1,195,049 / 1,210,420 | 12.27 / 5.91 / 7.29 | 11.21 / 8.82 / 9.39 |
| Nuxt entry 0.8 MB | 1,055,413 / 819,563 / 824,032 | 4.30 / 3.73 / 3.84 | 4.21 / 3.90 / 4.13 |
| Angular main 0.23 MB | 1,082,812 / 336,917 / 345,037 | 3.03 / 2.16 / 2.43 | 3.82 / 2.64 / 2.69 |

End to end, second visit JS-thread script ms, text (v2) / stripped / offsets (final): CodeMirror 19.5 / 16.2 / 18.7,
Nuxt 11.2 / 9.5 / 11.4, sites 198.1 / 164.4 / 177.7. Cache on disk, text (#63) / stripped / offsets: CodeMirror
4.1 MB / 2,870,599 B / 2,880,158 B, Nuxt 1.3 MB / 927,286 / 932,726, sites 14,490,509 / 4.36-4.58 MB / 4.42-4.64 MB.

Decision: offsets. Stripping alone breaks Function.prototype.toString (a stripped user function prints like a native
one: QuickJS falls back to "function f() {\n    [native code]\n}", which `[native code]` feature checks then misread), so the choice was text or offsets. Offsets give 3.2x smaller
site caches (so the 64 MB cap holds about three times as many scripts) and a 10 % shorter second visit on the sites,
for a fourth local engine patch (154 added lines in quickjs.c/.h, VENDORED.txt patch 3) that a QuickJS update has to carry. The
stripped variant's remaining lead (164.4 vs 177.7 ms on sites) is the copy of the script and the shared-source
bookkeeping on read; not profiled further. Memory per page is lower too, by reasoning, not measured: the read-back
functions share one copy of the script instead of holding a copy of their own text each (google-signin's functions
held 2.3 MB of text for a 1.2 MB script).

### Tests

tests/test_script_cache.c, 25 cases (14 before): the write is queued and the JS thread returns; a queued URL is not
queued twice; a full queue drops writes (37 pages with the writer held: 32 queued, 5 dropped) and they land after
release; closing finishes the queue (the next process hits); a leftover .tmp is removed at startup; two processes on
one directory, one flipping a key between two sources while the other reads it, 150 rounds: no torn read (0 corrupt
rejections, about half hits); every function shape keeps its source across a cached visit; no function text in the
file. Red first: the queue cases did not compile against the #63 cache (logs/104944-c65-red-script-cache.log); the
no-text case failed on v2 (logs/112433-c65-function-sources-v2.log). The concurrent case guards the new design; the
old one wrote synchronously and could not tear.
Host suites failed 0, script_cache 25 (logs/112447-c65-host-tests.log); ASan+UBSan failed 0 (logs/112729-c65-asan.log).

### Sharp edges

- The writer needs a thread: pthreads, and setpriority by thread id on Linux only. The Windows skin (#68) needs its own
  thread and lock for this file.
- A script whose writer compile fails (it compiled on the page, so only a resource limit can do that: the writer's
  QuickJS stack limit is the same 1 MB) is simply never cached.
- An app killed with writes queued loses them; the next visit compiles and queues again.
- Stats: `dropped` (queue full) and `queued` (now) are new; `writes` counts files the writer finished, so it lags the
  page that caused them.
