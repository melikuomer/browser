# PROGRESS — milestone 1 (queue item #21, worker w-0b7cc9)

- 2026-10-18 start. Usage guard: weekly all-models 79% (< 90%), proceed.
- Note: NOTES.md still says "Proposed design (not yet approved)" and "Thin Kotlin shell";
  the queue item text (owner-enqueued) says Java shell, no Gradle. Followed the queue item.
- Coordinator change (mid-job): NO redroid. Smoke step replaced by static checks: host tests,
  apksigner verify, zipalign -c -P 16 4, aapt2 dump badging, readelf -d on libbrowser.so both ABIs
  (no missing symbols, 16 KB alignment). No out/m1-smoke.png. (JOB-RULES.md did not yet show this
  rule when checked.)
- Vendored: vendor/quickjs-ng (21 files, 2.8M), QuickJS-ng v0.17.0 commit 6d46d07d04041b40f4f49eaa7fdebe44c314c699.
  Recorded in NOTES.md "Vendored" and vendor/quickjs-ng/VENDORED.txt.
- Read INBOX.md up to 2026-10-18 08:20 (no-emulator entry; same as coordinator change above).
- C seam written: src/c/js_seam.h, src/c/js_seam.c (JsProcess=process/JSRuntime, JsTab=tab/JSContext+console buffer).
  Host tests: tests/test_js_seam.c, runner tests/run.sh (out/host/).
  - first run (zig cc): passed 40 failed 1 skipped 0 — console_flood_capped: marker appended past the 1 MB cap
    (fix: reserve marker room in console_append, src/c/js_seam.c).
  - after fix, zig cc: passed 41 failed 0 skipped 0
  - HOST_CC=/usr/bin/gcc SANITIZE="-fsanitize=address,undefined" tests/run.sh: passed 41 failed 0 skipped 0
    (zig cc silently ignores -fsanitize=address; gcc 14 links libasan — 43 asan symbols in binary).
- Next: src/c/jni_bridge.c, Java shell, scripts/build.sh.
- Java shell written: src/java/dev/meliksah/browser/{JsEngine,Page,Tab,MainActivity}.java; JNI: src/c/jni_bridge.c;
  manifest: src/android/AndroidManifest.xml. Build: scripts/build.sh (--clean wipes out/).
- First APK build (incremental out/, obj dirs removed): OK, out/browser-m1.apk 2208290 bytes, 1m34s wall.
- Next: scripts/check.sh static checks, clean build, Java host test for Page.
- Read INBOX.md up to 08:17 entry (log every build/test step to logs/<HHMMSS>-<step>.log) — applied from here on.
- scripts/check.sh (static checks) first run: checks passed 14 failed 4 — [logs/082121-check.log](logs/082121-check.log).
  All 4 were bugs in check.sh itself (grep -q + pipefail SIGPIPE on Machine check; mawk lacks strtonum), fixed.
- tests/PageTest.java added (Page URL rules + tag stripping on JDK), run by tests/run.sh.
  - [logs/082155-host-tests.log](logs/082155-host-tests.log): C seam passed 41 failed 0 skipped 0; Page passed 13 failed 1 skipped 0
    (url_javascript_scheme_not_run: test expectation wrong — "javascript:alert(1)" is rejected (null), which is the safe outcome; test fixed).
  - [logs/082206-host-tests.log](logs/082206-host-tests.log): C seam passed 41 failed 0 skipped 0; Page passed 14 failed 0 skipped 0; java 21.0.12.1.
- Clean build: scripts/build.sh --clean OK — [logs/082218-build-clean.log](logs/082218-build-clean.log); out/browser-m1.apk 2208290 bytes,
  sha256 887d6421f0fda283e86f624478aad14f1452ac4a5319036cad39bc8db0afa06f.
- Static checks on that APK: checks passed 18 failed 0 — [logs/082403-check.log](logs/082403-check.log)
  (apksigner v2+v3, zipalign -c -P 16 4, .so stored, badging package/minSdk 26/targetSdk 36/launcher/native-code/INTERNET,
  per ABI: ELF machine, LOAD align 0x4000 x3, 0 unresolved undefined symbols vs NEEDED libc/libm/libdl at API 26 (72 arm64, 69 x86_64),
  exported Java_ symbols == 6 natives in dex).
- tests/JsEngineTest.java added: real jni_bridge.c + JsEngine.java on host JVM, plus live fetch of https://example.com via Page.load.
  - [logs/082443-host-tests.log](logs/082443-host-tests.log): seam 41/0/0, Page 14/0/0, JsEngine 12 passed 1 failed 0 skipped
    (network_example_com: expectation wrong — live example.com has no <h1>; fixed to title + <p> + no inline scripts).
  - [logs/082514-host-tests.log](logs/082514-host-tests.log): seam passed 41 failed 0 skipped 0; Page passed 14 failed 0 skipped 0;
    JsEngine passed 13 failed 0 skipped 0; java 21.0.12.1.
  - [logs/082537-host-tests-asan.log](logs/082537-host-tests-asan.log) (gcc ASan+UBSan): seam 41/0/0, Page 14/0/0, JsEngine suite skipped (SANITIZE set).
- No device run (owner INBOX 08:09/08:20). Not verified on device: System.loadLibrary on a real loader, the UI itself,
  HttpURLConnection on Android, predictive back.
- DONE for milestone 1 (pending owner device check if wanted).

## Milestone 2 (queue item #24, worker w-20dabf)

- 2026-10-18 start. Usage guard: weekly all-models 81% (< 90%), proceed. Read INBOX.md up to 08:17 entry (no new entries).
- Snapshots of every milestone-1 file this milestone replaces: snapshots/m1/ (Page, MainActivity, PageTest, JsEngineTest, jni_bridge.c, build.sh, check.sh, run.sh, ...).
- Fixture tests/fixtures/example.com.html: live https://example.com/ saved 2026-10-18 (577 bytes; title + one <p> + <script src>, no <a>).
- Plan (files): src/c/dom.{h,c} (tab-lifetime arena, tag table), src/c/html_tokenizer.{h,c} (page-load lifetime),
  src/c/html_tree.c (tree builder, html_parse), src/c/layout.{h,c} (frame lifetime, packed display list),
  jni_bridge.c gains Dom natives; Java: Dom.java (natives), DisplayList.java (parse), PageView.java (Canvas + scroll + tap).
  Document handles: created by parse on the network thread, owned by the JS thread from adoption on, freed there on navigate/close.
- Tokenizer written: src/c/html_tokenizer.{h,c}; tests/test_html_tokenizer.c, shared tests/check.h.
  - first runs (gcc ASan+UBSan, ad hoc, not logged): hang in plaintext (read_raw_text stopped at "</plaintext>" and re-emitted
    empty text forever; fixed with a to-end loop in html_tokenizer_next), and a wrong test expectation (`<a =x>` is name "=x" per spec).
  - now passed 63 failed 0 skipped 0 (ad hoc; logged run comes with tests/run.sh below).
- DOM arena src/c/dom.{h,c} and tree builder src/c/html_tree.c compile (gcc -Wall -Wextra -Werror).
- Tree tests: tests/test_html_tree.c + fixtures tests/fixtures/{example.com.html,hostile.html} (hostile generated by
  tests/fixtures/make_hostile.py: stray end tags, bad references, misnesting, nested links, 10k nesting, 300 KB href, NUL, bad UTF-8,
  unclosed script). First runs (ad hoc, ASan+UBSan): 4 failures, all test expectations (renderer closes void elements; saved
  file's trailing newline lands in body). Now passed 58 failed 0 skipped 0 (ad hoc). Next: layout.
- Layout written: src/c/layout.{h,c} (display list format in layout.h). tests/test_layout.c (fixed 0.5 em test font):
  passed 53 failed 0 skipped 0 on first run (ad hoc, ASan+UBSan); mutation check (LINE_HEIGHT 1.2 -> 1.25) fails 20 of 53, so the
  position asserts bite. Next: tests/run.sh wiring + logged run, fuzz harness, then JNI + Java.
- JNI: src/c/jni_bridge.c gains Dom natives (parse, destroy, title, baseHref, inlineScripts, setFontMetrics, layout; null handles
  return null). Java: Dom.java, DisplayList.java, PageView.java (new), Page.java (stripping removed; resolveLink, message pages),
  Tab.java (documentHandle, displayList), MainActivity.java (PageView, adoptPage/relayout/releaseDocument). javac vs android.jar OK.
- tests/run.sh rewritten (suites: js_seam, html_tokenizer, html_tree, layout, PageTest, JsEngineTest, DomTest); new tests/DomTest.java,
  PageTest.java rewritten (URL resolution), JsEngineTest network check now parses through Dom.
  - [logs/155944-host-tests.log](logs/155944-host-tests.log) (zig cc): js_seam 41/0/0, html_tokenizer 63/0/0, html_tree 58/0/0,
    layout 53/0/0, PageTest 22 passed 1 failed 0 skipped, JsEngineTest 13/0/0, DomTest 18/0/0. The failure is a real bug:
    link_query_only — java.net.URL resolves "?page=2" RFC 2396-style, dropping the file name. Fixed in Page.resolveLink.
- [logs/160031-host-tests.log](logs/160031-host-tests.log) (zig cc): js_seam passed 41 failed 0 skipped 0; html_tokenizer 63/0/0;
  html_tree 58/0/0; layout 53/0/0; PageTest 23/0/0; JsEngineTest 13/0/0 (live example.com fetched, not skipped); DomTest 18/0/0; java 21.0.12.1.
- [logs/160054-host-tests-asan.log](logs/160054-host-tests-asan.log) (gcc 14 ASan+UBSan, -fno-sanitize-recover): js_seam 41/0/0,
  html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0, PageTest 23/0/0; JsEngineTest and DomTest skipped by design (SANITIZE set:
  ASan inside the JVM needs a preloaded runtime).
- Fuzzer tests/fuzz_html.c + tests/fuzz.sh (gcc ASan+UBSan; random bytes / fragment soup / fixture mutation; parse + tree consistency
  check + layout at random width; crash input saved to out/fuzz/fuzz-crash.bin, hang >10 s to fuzz-hang.bin).
  - smoke [logs/160208-fuzz-smoke.log](logs/160208-fuzz-smoke.log): 5 s seed 1, 1284 inputs, 0 crashes.
  - [logs/160221-fuzz-60s.log](logs/160221-fuzz-60s.log): 60 s, seed 1792328541, 11032 inputs (3692 bytes / 3680 soup / 3660 mutation),
    149 MB input, 0 crashes, 0 hangs, no leak reports. Next: build.sh/check.sh for m2, clean APK build.
- scripts/build.sh -> out/browser-m2.apk (versionCode 2, 0.2-m2; compiles html_tokenizer/html_tree/dom/layout too); scripts/check.sh
  default APK m2 and the JNI symbol check now covers every class's natives (JsEngine 6 + Dom 7 = 13).
  out/browser-m1.apk preserved as snapshots/m1/browser-m1.apk (sha256 887d6421...) before the clean build wiped out/.
- Clean build: scripts/build.sh --clean OK — [logs/160351-build-clean.log](logs/160351-build-clean.log); out/browser-m2.apk 2298402 bytes,
  sha256 dcf63ba9e9f7d9f35d3953aa1a961d264e5cd30be325b7be6ee09423c2d66ec2. libbrowser.so arm64 1093216 B, x86_64 1160192 B.
- Static checks: checks passed 18 failed 0 — [logs/160525-check.log](logs/160525-check.log) (13 natives in dex == 13 exported per ABI,
  0 unresolved symbols at API 26, 16 KB LOAD alignment, v2 signature, zipalign).
- Read INBOX.md up to 08:17 entry again (nothing new). No device run (INBOX 08:09). Not verified on device: PageView drawing and
  scrolling, tap-to-navigate, Paint-measured font table vs Canvas drawing, rotation re-layout.
- DONE for milestone 2 (pending owner device check).

## Milestone 3 (queue item #27, worker w-b07753)

- 2026-10-18 start. Usage guard: weekly all-models 82% (< 90%), proceed. Read INBOX.md up to 08:17 entry (no new entries).
- Snapshots of milestone-2 src/, tests/, scripts/ (35 files) and out/browser-m2.apk (sha256 dcf63ba9...) in snapshots/m2/ before any edit.
- dom.h/dom.c: Node.flags (NODE_FLAG_DISPLAY_NONE, in former padding), arena caps DOM_MAXIMUM_NODES 2M / DOM_MAXIMUM_STRING_BYTES 128 MB,
  mutation primitives (remove_child, insert_before with cycle/depth checks, set/remove_attribute, text_content get/set,
  serialize_children, set_inner_html via "<body>"+fragment parse and import, set_title, document_scripts in run order).
  New src/c/selector.{h,c} (subset parser, right-to-left table matcher). layout.c: display-none flag, layout_hit_test.
  Regression run of the m2 suites: [logs/161505-host-tests-regression.log](logs/161505-host-tests-regression.log) — all suites 0 failed (counts in log).
- JS restructured to page lifetime: src/c/js_page.h (internal: JsProcess/JsTab/JsPage structs, Listener, Timer), js_seam.h/.c rewritten
  (JsTab = console + current page; js_tab_navigate destroys old page: opaque NULL -> js_dom_release -> JS_FreeContext -> document_destroy -> JS_RunGC;
  separator line "---- navigated to <url> ----" from the 2nd navigation on), new src/c/js_dom.c (node wrappers by index+1 in opaque,
  DOM API, classList, style.display, events with capture/target/bubble, timers with 50 ms budget). gcc -Wall -Wextra -Werror clean. Tests next.
- New suites (ad hoc gcc ASan+UBSan runs, logged runs come with tests/run.sh): tests/test_selector.c passed 33 failed 0 skipped 0;
  tests/test_js_dom.c (fixture tests/fixtures/dom_page.html) passed 85 failed 0 skipped 0; tests/test_js_lifetime.c passed 21 failed 0 skipped 0;
  tests/test_js_timers.c (fake clock) passed 30 failed 0 skipped 0. Helpers: tests/js_test_util.h.
  Mutation checks (temp edits, reverted): child combinator -> descendant fails 2 selector tests; dropping NODE_FLAG_DISPLAY_NONE in layout
  + appendChild dirty fails 2 js_dom tests; dropping JS_SetContextOpaque(NULL) in page_destroy -> ASan heap-use-after-free js_dom.c:119.
  Next: events suite, scripts suite, run.sh wiring.
- tests/test_js_events.c (capture/target/bubble, stop*, preventDefault, once, handleEvent, load events, listener budget, taps via
  layout_hit_test) passed 32 failed 0 skipped 0 (ad hoc ASan); mutation (no bubbling + block-over-item hit) fails 16 of 32.
  tests/test_js_scripts.c (fixtures tests/fixtures/scripts/*, fixture loader) passed 12 failed 0 skipped 0 (ad hoc ASan).
  m1 tests/test_js_seam.c against the new seam: passed 41 failed 0 skipped 0 (ad hoc ASan).
- JNI: jni_bridge.c gains JsEngine tabNavigate/tabRunScript/tabNote/tabDispatchLoaded/tabClick/tabRunTimers/tabTakeDirty/tabLayout/tabTitle,
  Dom.inlineScripts -> Dom.scripts. js_tab_note added (shell lines in console order). Java: JsEngine.java rewritten, new PageScripts.java
  (unpack/fetch/run, Loader interface), Page.fetchScript, Tab (timerTick, relayoutPending; documentHandle gone), PageView TapListener,
  MainActivity (ScheduledExecutorService JS thread, adoptPage = navigate+scripts+layout+afterScript, afterScript = timers+console+dirty->
  Choreographer frame layout, taps through JsEngine.click with slop-link fallback). javac vs android.jar OK (4 pre-existing deprecation warnings).
  JsEngineTest/DomTest extended; tests/run.sh builds 12 suites. Next: logged host test run.
- [logs/163628-host-tests.log](logs/163628-host-tests.log) (zig cc): html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0, selector 33/0/0,
  js_seam 41/0/0, js_dom 85/0/0, js_lifetime 21/0/0, js_timers 30/0/0, js_events 32/0/0, js_scripts 12/0/0, PageTest 23/0/0,
  JsEngineTest 24/0/0 (live example.com fetched), DomTest 18/0/0 (passed/failed/skipped); java 21.0.12.1. suites failed 0.
- Read INBOX.md up to the 2026-10-18 16:20 entry (NEW: arenas per lifetime, QuickJS JSMallocFunctions backed by the page arena,
  measure malloc/free counts + peak bytes before/after for example.com fixture and demo page, numbers in PROGRESS.md and NOTES.md).
  It overrides the brief; taking it on now. Plan: (1) baseline measurement with an LD_PRELOAD counting shim on the current code,
  (2) arena allocator + per-page QuickJS runtime on it, (3) re-measure, (4) decide and record.
- Demo page: tests/fixtures/demo.html (counter, todo add/done/remove via one delegated listener, show/hide box via style.display,
  guarded link with preventDefault, setInterval page timer, DOMContentLoaded status line).
- Measurement tooling: tests/measure/alloc_count.c (LD_PRELOAD shim: malloc/calloc/realloc/free/aligned counts, live+peak bytes via
  malloc_usable_size), tests/measure/measure_alloc.c (phases parse/page/interact/layout/teardown, counts from run 1, median time of 21),
  tests/measure/run.sh (gcc -O2).
- BASELINE (before arenas) [logs/164040-measure-baseline.log](logs/164040-measure-baseline.log), measured, gcc 14 -O2, host x86_64:
  example.com: 145 allocation calls per load (parse 9, page 66, layout 3, teardown 67); times parse 15.7 us, page 260 us, layout 4.4 us, teardown 258 us.
  demo: 288 allocation calls per load (parse 15, page 138, interact 65, layout 3, teardown 67); peak +28 KB in page phase;
  times parse 82 us, page 491 us, interact 156 us, layout 20.8 us, teardown 289 us. Setup (process+tab+blank page) 68 malloc / 9 calloc / 7 realloc.
  Finding: QuickJS-ng v0.17 already pools objects <=512 B in 4 KB size-classed blocks (quickjs.c:259), so libc sees block refills and
  large blocks, not one call per JS object (checked: 1000 small objects = 44 mallocs).
- Plan for INBOX 16:20: src/c/arena.{h,c} (chunked bump + size-class free lists, ASan poisoning); page arena = the Document's arena,
  created at parse, holding DOM arrays, the per-page QuickJS runtime (JS_NewRuntime2 with arena-backed JSMallocFunctions), JsPage,
  wrappers/listeners/timers; page-load arena inside the tokenizer; frame arena (JNI-owned, reset per layout) for layout and hit test;
  tab console as one buffer read in place (no malloc per drain). Teardown variants to measure: JS_FreeRuntime + arena drop vs arena drop only.
- Arenas landed: src/c/arena.{h,c}; page arena = Document->arena (DOM arrays, string pool, JsPage, per-page QuickJS runtime via
  JS_NewRuntime2 + arena-backed JSMallocFunctions, wrappers/listeners/timers, display strings, script source copies); tokenizer +
  TreeBuilder in a page-load arena (html_tokenizer.c); layout + hit test in a caller frame arena (JNI-owned, arena_reset after copy);
  tab console read in place (js_tab_console / js_tab_clear_console, no malloc per drain). Teardown = document_destroy (one arena drop).
  First ASan run: use-after-poison in JS_ConcatString2 (QuickJS writes into block slack it learns of via usable_size) -> slack no longer
  poisoned, only released blocks and chunk tails. JS suites then (ad hoc ASan+LSan): js_dom 85/0/0, js_lifetime 20/0/0 (guard test
  rewritten: per-page runtime makes old-wrapper-after-navigation unrepresentable; the InvalidStateError guard is tested by clearing the
  page opaque on a live page), js_timers 29/0/0, js_events 31/0/0, js_scripts 11/0/0, js_seam 41/0/0 (vacuous check(1) leak lines removed).
- MEASURED (gcc 14 -O2, host x86_64, 21 runs, median):
  | load | baseline calls | arenas calls | page phase us | teardown us | page footprint |
  | example.com | 145 | 10 | 260 -> 218 | 258 -> 218 | blank page live 207 KB -> 262 KB; page arena 262 KB reserved / 235 KB used |
  | demo (+20 clicks) | 288 | 11 | 491 -> 425 | 289 -> 225 | page arena 328 KB reserved / 309 KB used |
  Logs: baseline [logs/164040-measure-baseline.log](logs/164040-measure-baseline.log), both teardowns
  [logs/165151-measure-arenas.log](logs/165151-measure-arenas.log) (JS_FreeRuntime first: +70-90 us per navigation, rejected),
  chunk growth x2 vs x1 [logs/165302-measure-chunk-growth.log](logs/165302-measure-chunk-growth.log) (x2: 8 calls but 459 KB reserved; x1 chosen),
  final [logs/165340-measure-final.log](logs/165340-measure-final.log). Layout and interaction phases: 0 allocation calls (were 3 and 65).
  Cost: +55 KB per blank page vs the shared runtime (a runtime per page has its own atoms/shapes), parse peak +64 KB (page arena's first chunk).
- tests/test_arena.c (new suite). Bug found by DomTest under the JVM: [logs/165435-host-tests.log](logs/165435-host-tests.log) SIGSEGV in
  arena_reset (Dom.layout): an oversized block pushed while only the first chunk existed was linked behind that chunk, so reset freed the
  chunk holding the Arena header. Red test reset_after_oversized_first (ASan heap-use-after-free arena.c:142), fixed (home_chunk), green.
- [logs/165607-host-tests.log](logs/165607-host-tests.log) (zig cc / clang 22): arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0,
  selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 11/0/0, PageTest 23/0/0,
  JsEngineTest 24/0/0, DomTest 18/0/0; java 21.0.12.1; suites failed 0.
- [logs/165621-host-tests-asan.log](logs/165621-host-tests-asan.log) (gcc 14 ASan+UBSan+LSan): same C suites same counts, PageTest 23/0/0;
  JsEngineTest and DomTest skipped by design (SANITIZE set: ASan runtime inside the JVM). suites failed 0.
- Read INBOX.md up to the 16:20 entry (nothing newer). Next: JS DOM fuzzer, APK, check.sh.
- JS DOM fuzzer tests/fuzz_js.c, run by tests/fuzz.sh after fuzz_html (QuickJS built with ASan into out/fuzz). Harness bugs fixed on the way:
  fuzz_html leaked its frame arena + death callback wrote a freed buffer ([logs/165926-fuzz-smoke.log](logs/165926-fuzz-smoke.log));
  selectors with quotes broke generated programs (45/373 threw outside try/catch; escaped -> 0).
  Mutation check: removing the cycle check in document_insert_before -> fuzz_js aborts in 10 s with "node 1 deeper than the cap (or a cycle)"
  and saves page+program ([logs/170228-fuzz-mutation-check.log](logs/170228-fuzz-mutation-check.log)); restored.
- FUZZ [logs/170302-fuzz-60s.log](logs/170302-fuzz-60s.log), seed 1792332182, gcc 14 ASan+UBSan+LSan: fuzz_html 60 s 16499 inputs (237 MB), 0 crashes;
  fuzz_js 60 s 1990 programs, 683 navigations, 80 tabs closed with everything attached, 2281 taps, 2153 timer runs, 0 crashes, 0 leaks.
- tests/test_js_scripts.c gains test_demo_page (tests/fixtures/demo.html through run_page: scripts clean, counter, todo add/done/remove via the
  delegated listener, remove-done, box hide/show through layout, guarded link prevented once then followed, interval pending).
- Read INBOX.md up to the 17:09 entry (repo is now local git; commit after every green step per JOB-RULES). Applied from here on.
- Clean build: scripts/build.sh --clean OK — [logs/170526-build-clean.log](logs/170526-build-clean.log); out/browser-m3.apk 2425378 bytes,
  sha256 fdc55e90a00e27ebac1f3cc4107dab1e4cf1b6a5de7c45c8e22b10d44a3ad7ab; libbrowser.so arm64 1153032 B, x86_64 1221704 B (stripped).
  (out/browser-m2.apk was preserved first as snapshots/m2/browser-m2.apk, sha256 dcf63ba9....)
- Static checks: [logs/170645-check.log](logs/170645-check.log) checks passed 18 failed 0 (22 natives in dex == 22 exported per ABI, 0 unresolved
  symbols at API 26, 16 KB LOAD alignment, v2 signature, zipalign).
- FINAL host runs (same src/ as the APK; only tests changed after the build):
  [logs/170945-host-tests.log](logs/170945-host-tests.log) zig cc / clang 22.1.8: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0,
  selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 22/0/0, PageTest 23/0/0,
  JsEngineTest 24/0/0 (live example.com fetched), DomTest 18/0/0; java 21.0.12.1; suites failed 0.
  [logs/170723-host-tests-asan.log](logs/170723-host-tests-asan.log) gcc 14 ASan+UBSan+LSan: same C suites same counts, PageTest 23/0/0,
  JsEngineTest + DomTest skipped by design (SANITIZE set).
- No device run (INBOX 08:09). Not verified on device: Choreographer frame relayout, timer ticks on the scheduled JS thread, taps through
  JsEngine.click on a real PageView, external script fetch over HttpURLConnection on Android.
- DONE for milestone 3 (pending owner device check of the demo page).

## Milestone 4 (queue item #28, worker w-b07753)

- 2026-10-18 start. Usage guard: weekly all-models 84% (< 90%), proceed. Read INBOX.md up to the 17:09 entry (git: commit after every green step;
  16:20 arena rule applies to everything new here).
- Snapshots: snapshots/m3/ (MainActivity, Tab, PageView, Page, JsEngine .java, tests/run.sh, JsEngineTest.java, browser-m3.apk sha256 fdc55e90...).
- src/java/dev/meliksah/browser/Session.java (versioned binary session format, CRC-32, hard limits, atomic temp+fsync+rename, session.bad fallback)
  and PageStore.java (file per page named by FNV-1a of the URL, CRC-32, eviction by fetch-time mtime past 30 pages / 25 MB).
- MEASURED page store layout [logs/171407-measure-pagestore.log](logs/171407-measure-pagestore.log) (tests/measure/PageStoreBench.java, java 21, 31 runs,
  warm page cache, store full 30 pages 22 MB): cold restore 1 page files 2.40 ms vs append 2.13 ms; 10 pages 34.16 vs 30.44 ms;
  save with eviction 13.79 vs 81.83 ms. Chose file per page (restore loads only the active tab's page: 0.27 ms difference).
- tests/SessionTest.java (round trip 10x20, restore order, every truncation + 20000 bit-flip/overwrite variants with and without CRC fix-up:
  0 crashes, session.bad fallback on disk, page store round trip / eviction by count and bytes / over-cap page / corrupt / collision).
- UI + wiring: Tab (history list + index, per-entry scroll, loaded/status), PageView (setDisplayList with scroll position, scrollCssY),
  Page.fromStored, MainActivity rewritten (bottom toolbar, BottomBar swipes, back long-press = forward, session save on navigation /
  tab change / onPause via io thread, restore on cold start with lazy background tabs, stored copy first on back/forward/restore then
  revalidate, status line). javac vs android.jar OK (5 deprecation warnings: 4 pre-existing insets calls + the API-29 gesture inset path).
- First run of the new suite list failed to compile PageTest (Page.java now needs PageStore/Session on the javac line):
  [logs/171944-host-tests.log](logs/171944-host-tests.log); fixed in tests/run.sh.
- [logs/171957-host-tests.log](logs/171957-host-tests.log) zig cc: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0, selector 33/0/0,
  js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 22/0/0, PageTest 23/0/0, SessionTest 23/0/0,
  JsEngineTest 24/0/0, DomTest 18/0/0; java 21.0.12.1; suites failed 0.
- MEASURED cold-start restore, 10 tabs x 20 entries [logs/172137-measure-m4.log](logs/172137-measure-m4.log) (tests/measure/RestoreBench.java, host x86_64,
  java 21, real JNI library): session file 63644 B; first run (cold JIT) 22.14 ms total (session 4.26, store 0.76, parse+script fetch 15.27,
  page 1.54, layout 0.32); median of 21: 2.25 ms (session 0.59, store 0.34, parse 0.13, page 1.02, layout 0.08). Background tabs are not
  loaded at startup. Phone numbers: not measured (no device run). First bench run aborted on its own sanity check because it skipped
  PageScripts.fetch (which fills inline sources): [logs/172026-measure-m4.log](logs/172026-measure-m4.log); bench fixed.
  Same log re-measures the page store layouts: files 2.51 / append 2.19 ms (1 page), save with eviction 13.13 / 81.28 ms.
- Read INBOX.md again: nothing after the 17:09 entry.
- scripts/build.sh and check.sh bumped to m4 (versionCode 4, 0.4-m4; UA 0.4). A first clean build still wrote out/browser-m3.apk
  ([logs/172211-build-clean.log](logs/172211-build-clean.log), discarded). Clean build: [logs/172334-build-clean.log](logs/172334-build-clean.log)
  out/browser-m4.apk 2441762 bytes, sha256 210cce38051e78d7b2a01cf0a3c2dfcdd089c4d82970581295811a1ee45799a4.
- Static checks [logs/172454-check.log](logs/172454-check.log): checks passed 18 failed 0 (22 natives == 22 exported per ABI).
- Download page: download-page/notes-m4.html written; scripts/download-page.py out/browser-m4.apk m4 download-page/notes-m4.html ->
  download-page/index.html (1532096 B). Verified [logs/172515-download-page.log](logs/172515-download-page.log): embedded zip 1143337 B,
  sha256 8cbcc5c769aa4e458b9558bebdbc5f8f1e1907af4b44d72de8b5baf86d582b6c, one entry browser-m4.apk whose sha256 == out/browser-m4.apk ==
  hash shown on the page (210cce38...). NOT published (coordinator asks the publishing session).
- FINAL host runs: [logs/172524-host-tests.log](logs/172524-host-tests.log) zig cc / clang 22.1.8: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0,
  layout 53/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 22/0/0,
  PageTest 23/0/0, SessionTest 23/0/0, JsEngineTest 24/0/0, DomTest 18/0/0; java 21.0.12.1; suites failed 0.
  [logs/172540-host-tests-asan.log](logs/172540-host-tests-asan.log) gcc 14 ASan+UBSan+LSan: same C suites same counts, PageTest 23/0/0,
  SessionTest 23/0/0; JsEngineTest + DomTest skipped by design (SANITIZE set).
- No device run (INBOX 08:09). Not verified on device: bottom bar swipes vs the system gesture area, keyboard pushing the bar up, kill-and-
  reopen restore, fsync/rename on the app files dir, saved-copy status line.
- DONE for milestone 4 (pending owner device check).

## Milestone 5 (queue item #29, worker w-5c25b3)

- 2026-10-18 start. Usage guard: weekly all-models 85% (< 90%), proceed. Read INBOX.md up to the 17:45 entry (phone test of m4:
  no search box, logo as "image", unexplained "73" top right; 16:20 arena rule applies to everything new).
- Snapshots: snapshots/m4/ (src/ tree, tests/run.sh, fuzz.sh, fuzz_html.c, fuzz_js.c, scripts/*, browser-m4.apk sha256 210cce38...).
- "73" investigation. App headers (src/java/dev/meliksah/browser/Page.java:208-209): User-Agent "Mozilla/5.0 (Linux; Android)
  dev.meliksah.browser/0.4", Accept "text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5", no Accept-Language (Google answers
  lang="tr" from this VM's IP with or without tr-TR). New probe tests/probe_page.c (parse + inline scripts + load events + timers +
  layout at a width, dumps the display list). 4 fetches (out/m5-google/{tr,app1,app2,app3}.html) laid out at 412 px: no TEXT item
  containing "73"; the only "73" is inside one href. The page draws exactly what the phone shows below the status bar.
  Owner screenshot (~/.claude/uploads/c84be771-.../5858bba0-image.jpg, 1080x2340): "73" sits at y~58 px, inside the status bar
  strip, where the clock and icons are missing. Verdict (mine, not device-verified): a shell bug. Target 35+ is edge to edge, the
  root is white (MainActivity.java buildLayout), Theme.Material.Light asks for light (white) system icons, so the icons vanish
  white-on-white and only the battery percentage, drawn dark inside the battery pill, shows: "73" = battery 73%.
  Fix: MainActivity.onCreate sets APPEARANCE_LIGHT_STATUS_BARS | APPEARANCE_LIGHT_NAVIGATION_BARS (API 30+), SYSTEM_UI_FLAG_LIGHT_*
  below. javac vs android.jar OK [logs/181137-javac-statusbar.log](logs/181137-javac-statusbar.log).
- Fixture tests/fixtures/google-home-tr.html (host fetch with the app's headers + Accept-Language tr-TR, 31636 B; form#tsf GET /search,
  input name=q, hidden source=hp and sca_esv).
- Baseline host run [logs/181147-host-tests-baseline.log](logs/181147-host-tests-baseline.log) (clang 22.1.8, java 21.0.12.1): arena 18/0/0,
  html_tokenizer 63/0/0, html_tree 58/0/0, layout 53/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers
  29/0/0, js_events 31/0/0, js_scripts 22/0/0, PageTest 23/0/0, SessionTest 23/0/0, JsEngineTest 24/0/0, DomTest 18/0/0; suites failed 0.
- Design (forms): control state in Document (src/c/dom.h: controls[], node_controls[] node->control+1, focused, form_scratch), all
  page arena, nothing allocated until a control is touched. Attributes are defaults, FormControl holds dirty value/checked/selected
  (src/c/form.h). Value bytes in a per-control arena block resized in place (typing does not grow the string pool). Editing: the shell
  mirrors one platform EditText (IME/composition stay Android's) and reports text + caret + composition in UTF-16 units to
  form_edit_sync, which converts to UTF-8 byte offsets (judgment call: a custom InputConnection would be a second IME implementation,
  untestable without a device).
- src/c/form.{h,c} + tests/test_forms.c (62 checks: kinds, values/defaults, radio groups incl. form=, ownership/labels, urlencode edge
  cases + Turkish, entry list with repeated names/checkboxes/selects/multiple/textarea CRLF/_charset_/disabled/fieldset/datalist/
  submitter, formmethod/formaction, implicit submission rules, reset, editing incl. Gboard-style composition with "dü", surrogate pairs,
  no arena growth over 2000 edits, google fixture: field found, "merhaba dünya" -> q=merhaba+d%C3%BCnya&btnG=&source=hp&sca_esv=...).
  ASan+UBSan first run 62/0/0 [logs/181820-forms-first.log](logs/181820-forms-first.log); mutation (space -> %20, no radio exclusivity)
  fails 7 [logs/*-forms-mutation.log]. form.c added to tests/run.sh, scripts/build.sh, tests/fuzz.sh.
- Layout: controls are atomic inline boxes (src/c/layout.c add_control/draw_control): Chrome-like 13.33 px text, size/cols/rows sizing,
  fill+outline with RECT_ROUND, password bullets per code point, placeholder grey, checkbox (fill + check mark) / radio (RECT_OVAL),
  grey buttons (<button> children are its label), select with selected label + arrow, textarea lines, focus ring, caret, composition
  underline, long focused value keeps the caret in view. layout_find_box (new, layout.h) for scroll-into-view. Bug found by UBSan on the
  way: store_line_text memcpy(NULL, .., 0) for an empty control (fixed). test_layout +19 checks; the old input_box_hidden_skipped
  expectation (1 RECT per input) updated to fill+outline. PageView draws ROUND/OVAL.
- [logs/182343-host-tests.log](logs/182343-host-tests.log) clang 22.1.8 / java 21.0.12.1: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0,
  layout 71/0/0, forms 62/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0,
  js_scripts 22/0/0, PageTest 23/0/0, SessionTest 23/0/0, JsEngineTest 24/0/0, DomTest 18/0/0; suites failed 0. Usage 85% weekly.
- Read INBOX.md again: nothing after 17:45.
- JS form API (src/c/js_dom.c "forms" section): value/defaultValue/checked/defaultChecked/type/name/disabled/form/selectedIndex/options/
  selected/elements (snapshot array + named access, first wins)/length/placeholder, focus()/blur()/submit()/requestSubmit()/reset(),
  document.activeElement; events focus/blur/input/change/submit/reset. JsPage (src/c/js_page.h) gains the pending submission (newest
  wins), focus_generation, open_select, firing_submit (requestSubmit inside a submit listener is ignored, not recursed).
- Seam (src/c/js_seam.h): js_tab_click now runs control activation with spec pre-activation (checkbox/radio change before 'click',
  revert when cancelled), label -> its control, select -> open_select, submit/reset buttons, tap on page text blurs. New:
  js_tab_form_state, js_tab_take_submission, js_tab_edit (fires input), js_tab_enter (change + implicit submission via a synthetic
  click on the default button), js_tab_choose_option, js_tab_blur. No TAG_LABEL in the tag table: label matched by name.
- tests/test_js_forms.c (43 checks incl. google fixture with its 3 inline scripts run (0 threw), tap field, type "merhaba dünya", Enter ->
  GET /search q=merhaba+d%C3%BCnya&btnG=&source=hp&sca_esv=...). ASan first run 43/0/0 [logs/182923-js-forms-first.log](logs/182923-js-forms-first.log);
  mutation (ignore submit preventDefault, no checkbox revert) fails 3 [logs/*-js-forms-mutation.log].
- [logs/182952-host-tests.log](logs/182952-host-tests.log) clang 22.1.8 / java 21.0.12.1: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0,
  layout 71/0/0, forms 62/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0,
  js_scripts 22/0/0, js_forms 43/0/0, PageTest 23/0/0, SessionTest 23/0/0, JsEngineTest 24/0/0, DomTest 18/0/0; suites failed 0.
- Next: JNI natives + Java (hidden EditText mirror, select dialog, submission navigation incl. POST, scroll into view), URL bar search
  + engine setting + session v2, then fuzz, APK, check.sh, download page.
- JNI (src/c/jni_bridge.c "forms"): tabFormState, tabTakeSubmission, tabFocusedField (kind, keyboard hint, caret in UTF-16, maxlength,
  value), tabEdit (jstring UTF-16 straight into form_edit_sync), tabEnter, tabBlur, tabSelectOptions, tabChooseOption, tabFocusBox.
- Java: JsEngine wrappers; MainActivity: hidden FieldMirror EditText (1 px, alpha 0, under the PageView) mirrors the focused field
  (TextWatcher + onSelectionChanged -> tabEdit with BaseInputConnection composing span), keyboard type per input type, maxlength filter,
  Enter -> tabEnter (textarea: newline), pollForms after every script task (focus generation -> reload mirror + show/hide keyboard +
  reveal box; open select -> AlertDialog single choice; submission -> Page.submissionUrl -> navigate GET or POST), PageView.revealCss +
  shrink listener (keyboard up keeps the field visible), tap on the already-focused field re-shows the keyboard. Page: load(url,
  postBody) (POST urlencoded; 301/302/303 -> GET, 307/308 repeat), POST answers never stored, submissionUrl, urlEncode (same rules as
  C), typedToUrl/looksLikeAddress (address vs search), searchUrl (Google /search?q=, DuckDuckGo html.duckduckgo.com/html/?q= - its
  no-JS endpoint, judgment call). URL field long-press -> PopupMenu with the two engines. Session v2 (+int search engine; v1 still read).
  UA 0.5. javac vs android.jar OK [logs/183515-javac-forms.log](logs/183515-javac-forms.log) (only the deprecation note).
- [logs/183631-host-tests.log](logs/183631-host-tests.log) clang 22.1.8 / java 21.0.12.1: arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0,
  layout 71/0/0, forms 62/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0, js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0,
  js_scripts 22/0/0, js_forms 43/0/0, PageTest 46/0/0, SessionTest 27/0/0, JsEngineTest 33/0/0, DomTest 18/0/0; suites failed 0.
- Read INBOX.md: nothing after 17:45. Next: fuzz (form markup + form JS), ASan run, clean APK, check.sh, download page.
- Fuzz: fuzz_html gains form fragments + exercise_forms (random set_value / UTF-16 edits with lone surrogates and out-of-range
  offsets / ticks / select indexes / focus on every control, every form's submission checked to be urlencoded bytes only, reset, layout
  again + find box); fuzz_js gains form markup, 17 form statements and edit/enter/choose/take/blur actions. Smoke
  [logs/183831-fuzz-smoke.log](logs/183831-fuzz-smoke.log); 60 s each [logs/184153-fuzz-60s.log](logs/184153-fuzz-60s.log) seed 1792338113:
  fuzz_html 9455 inputs (135 MB), 15831 control operations, 1138 submissions, 0 crashes; fuzz_js 845 programs, 287 navigations, 510 taps,
  1809 form actions, 0 crashes, 0 leaks.
- [logs/184423-host-tests-asan.log](logs/184423-host-tests-asan.log) gcc 14 ASan+UBSan+LSan: all C suites same counts as 183631, PageTest
  46/0/0, SessionTest 27/0/0; JsEngineTest + DomTest skipped by design (SANITIZE set). suites failed 0.
- scripts/build.sh + check.sh -> m5 (versionCode 5, 0.5-m5). Clean build [logs/184729-build-clean.log](logs/184729-build-clean.log):
  out/browser-m5.apk 2511394 B, sha256 67b44b5c2f5b8115657b9b39e39a9ed0f2666ca478fbbf06ab3b06bd199e5178 (m4 APK kept in snapshots/m4/).
- Static checks [logs/184942-check.log](logs/184942-check.log): checks passed 18 failed 0 (31 natives in dex == 31 exported per ABI,
  0 unresolved symbols at API 26).
- FINAL host run (same src/ as the APK) [logs/185033-host-tests-final.log](logs/185033-host-tests-final.log) clang 22.1.8 / java 21.0.12.1:
  arena 18/0/0, html_tokenizer 63/0/0, html_tree 58/0/0, layout 71/0/0, forms 62/0/0, selector 33/0/0, js_seam 41/0/0, js_dom 85/0/0,
  js_lifetime 20/0/0, js_timers 29/0/0, js_events 31/0/0, js_scripts 22/0/0, js_forms 43/0/0, PageTest 46/0/0, SessionTest 27/0/0,
  JsEngineTest 33/0/0, DomTest 18/0/0; suites failed 0.
- MEASURED Google search without cookies/JS: GET https://www.google.com/search?q=merhaba+d%C3%BCnya&btnG=&source=hp&sca_esv=... with the
  app's headers -> 200, 92739 B, a JS-required interstitial (noscript meta refresh to /httpservice/retry/enablejs); laid out at 412 px:
  7 text items, no results. DuckDuckGo html endpoint same query -> 200, 32944 B, 100 text items / 89 links (results). Kept Google as the
  default because the brief says so; owner decision flagged in NOTES.md.
- Download page: download-page/notes-m5.html; scripts/download-page.py out/browser-m5.apk m5 download-page/notes-m5.html ->
  download-page/index.html 1590276 B. Verified [logs/185155-download-page.log](logs/185155-download-page.log): embedded zip 1186859 B, one
  entry browser-m5.apk whose sha256 == out/browser-m5.apk == hash shown on the page (67b44b5c...). NOT published.
- Side effect noted: a curl during the Google check ran with the clean-build-wiped out/ as cwd and wrote search.html/.hdr into
  ~/.claude/skills/enqueue/tools; both removed right away (checked the directory: q.py and __pycache__ only).
- No device run (INBOX 08:09). Not verified on device: the status bar icon fix, the mirror EditText with Gboard (Turkish composition,
  autocorrect), keyboard type per input type, the field staying above the keyboard, the select AlertDialog, POST over HttpURLConnection.
- DONE for milestone 5 (pending owner device check and the default-engine decision).

## Milestone 6 (queue item #30, worker w-5c25b3)

- 2026-10-18 start. Usage guard: weekly all-models 86% (< 90%), proceed. Read INBOX.md up to the 17:45 entry (nothing newer).
- Vendored vendor/stb/stb_image.h v2.30, commit 2c980bb59875b0d32144a71867fbdebb2f77cd20, sha256 594c2fe3... (vendor/stb/VENDORED.txt).
- Design (images): src/c/image.{h,c}. Decode = pure function on a network thread (stb for PNG/JPEG/GIF/BMP, STBI_ONLY_* and
  STBI_NO_STDIO; WebP/AVIF signatures and unknown formats return UNSUPPORTED for the platform decoder), box-filter downsample to the
  drawn size x DPR, premultiplied RGBA (Android ARGB_8888 layout), refuse > 32 M pixels before decoding. Page image table in Document
  (page arena) with a node -> image map; pixel buffers are the one page-lifetime allocation outside the arena (an arena block is never
  returned before the page dies, so eviction inside it would cap nothing); image_table_free from document_destroy drops them all.
  Once the shell has its Bitmap, C frees its copy (image_uploaded): one decoded copy, never two. Cap default 64 MB; victims = largest
  DECODED/UPLOADED image outside one screen of the viewport; lazy = only images within two screens are requested. srcset per the
  HTML candidate parser (density and width descriptors; src is the 1x candidate), width/height attributes reserve the box (no jump),
  images narrower than the line (judgment: max-width 100% on a phone), placeholder #F1F3F4 while a sized image loads, alt box when
  size unknown or broken. Display list IMAGE op (kind 4: x, y, w, h, index, generation). Seam: js_tab_page_serial, js_tab_image_requests,
  js_tab_image_install(_platform), js_tab_image_broken (serial mismatch = cancelled, decode freed).
- Fixtures tests/fixtures/images/quad.{png,jpg,gif,bmp} (40x30, 4 coloured quadrants, half-transparent white in the PNG) made by
  tests/MakeImages.java (JDK ImageIO; no image tools on this VM); --large writes out/measure/large-4000x3000.jpg (2031457 B, not committed).
- tests/test_images.c: first ASan run 59/2 [logs/190555-images-first.log](logs/190555-images-first.log) - both test bugs: srcset "a.png,b.png 2x"
  is one URL per the spec (my expectation was wrong), and the cap arithmetic (400 KB was exceeded before the case under test).
  Then 62/0/0 [logs/190628-images.log](logs/190628-images.log). Mutation (evict smallest; ignore serial) first missed the serial
  mutation (stale install refused anyway as page B was not LOADING) - test strengthened; now fails 3 [logs/*-images-mutation.log].
- [logs/190814-host-tests.log](logs/190814-host-tests.log) clang 22.1.8: all 18 suites 0 failed (images 62/0/0; others unchanged).
- MEASURED decode of a 4000x3000 JPEG (2031457 B, tests/MakeImages.java --large) drawn 412 px wide, gcc 14 -O2 host, tests/measure/images.sh:
  first version [logs/190943-measure-images.log](logs/190943-measure-images.log): full size kept 48.0 MB held, peak +96.1 MB, 426 ms median (11 runs);
  downsampled 412x309: 0.51 MB held, peak +66.1 MB, 135 ms. The full-size path copied into a second buffer to premultiply; changed to
  premultiply in place on stb's buffer. Final [logs/191012-measure-images.log](logs/191012-measure-images.log): full size 48.0 MB held,
  peak +66.1 MB, 130 ms; downsampled 0.51 MB held (94x less), peak +66.1 MB (stb decodes whole first: the peak is the same), 135 ms.
- Fuzz: new tests/fuzz_image.c (mutated fixtures, random bounds, every OK result's bytes read under ASan), fuzz_html adds image markup and
  the page path (collect, boxes, requests at a random viewport, random installs/breaks, random caps, layout). Smoke 10 s seed 2
  [logs/191338-fuzz-smoke.log](logs/191338-fuzz-smoke.log): fuzz_image 107967 inputs, fuzz_html 1828 images, 0 crashes.
- PARKED m6 at 19:2x (coordinator + INBOX 19:00/19:05/19:10: m5.1 web globals, then m5.2 error log, before the rest of m6). Done and
  committed: C side (image.{h,c}, layout IMAGE op, seam, tests, fuzzers, measurement). Not started: JNI image natives, Java (DisplayList
  kind 4, PageView drawing, fetch pool + cancellation, platform decoder, PageStore images, viewport pump), m6 APK/notes. Java never calls
  the image seam yet, so builds from this tree draw images as m5 did (alt boxes). Resume from here after m5.2.

## Milestone 5.1 (web globals; INBOX 19:00 + 19:10, worker w-5c25b3)

- Read INBOX.md up to the 19:10 entry and reports/phone-console-2026-10-18-m5.md.
- RED first: tests/fixtures/web_globals.html (one probe per error in the owner's phone console) through tests/test_web_globals.c:
  passed 1 failed 11 [logs/191848-web-globals-red.log](logs/191848-web-globals-red.log) - navigator/location/URLSearchParams/URL/
  MutationObserver/localStorage not defined, currentScript undefined, matchMedia/requestAnimationFrame not a function, no IntersectionObserver.
- Design: src/js/prelude.js (JS, shipped as an APK asset; the shell hands it to C once, C compiles it once to bytecode, each page loads
  the bytecode and calls it with `native`, which never reaches the global object) + src/c/js_web.c (natives: page URL, requests for the
  shell, monotonic now, viewport, history length, storage, currentScript, display, layout box, observer count, console clear, reportError;
  localStorage per origin = process lifetime, sessionStorage per tab+origin = tab lifetime, each its own arena, 5 MB per origin; the
  page's URL/hooks/requests in the page arena). MutationObserver hooks in the DOM bindings (js_dom.c) only run while an observer is
  connected (one int compare otherwise). document_script_node shares document_scripts' walk, so script ordinals name the same <script>.
  Uncaught ReferenceError "X is not defined" adds "missing web API: X". Console: repeated lines collapse to "(xN)" (Tab.appendConsole),
  console.clear() sends a form-feed line, typing `clear` clears. Deliberately absent: fetch, XMLHttpRequest, WebSocket,
  navigator.serviceWorker/clipboard/sendBeacon/userAgentData. matchMedia always matches=false (owner's call).
- tests/test_web_globals.c 91 checks (fixture page + per global: window/navigator, location incl. href/replace/search/hash/reload,
  history push/replace/back/forward/length/state + cross-origin refusal, viewport/screen/scroll, performance.now, queueMicrotask, rAF incl.
  cancel and next-frame, btoa/atob incl. errors, IntersectionObserver initial/no-change/leave, storage per origin/tab/quota/Proxy access,
  matchMedia, getComputedStyle, console levels/clear, missing web API line, URL resolution/encoding/canParse/opaque, URLSearchParams
  live link/parse/sort/iterate/encode, MutationObserver childList/attributes/oldValue/characterData/subtree/filter/takeRecords/disconnect,
  currentScript). First full run 89/2 + a test leak [logs/192810-web-globals.log](logs/192810-web-globals.log): history_replace flag bug
  (pending check after the store) and String(location) returning the raw URL instead of href - both fixed; then 91/0/0.
- JNI + Java: processSetPrelude/Environment (asset + JSON from LocaleList, ABI, cores, memory, screen dp, density; userAgent =
  Page.USER_AGENT, the HTTP header), tabTakeRequests -> navigate / NAVIGATE_REPLACE / reload / pushState entry without load / history go /
  scroll, script frames via Choreographer (tabRunFrame), viewport + an empty frame per scroll frame (not measured), history length.
  JsEngineTest +4 (prelude through JNI), PageTest +5 (console collapse/clear). fuzz_js loads the prelude and adds 14 web-API statements
  and request/viewport/frame actions.
- [logs/193353-host-tests.log] all 19 suites 0 failed; ASan [logs/193641-host-tests-asan.log] same, JVM suites skipped by design;
  fuzz 60 s each [logs/194028-fuzz-60s.log](logs/194028-fuzz-60s.log): fuzz_html 14045 inputs, fuzz_image 656594, fuzz_js 1794 programs,
  0 crashes, 0 leaks.
- MEASURED prelude cost per navigation (tests/measure/prelude_bench.c, gcc 14 -O2 host, 41 runs): first version +700 us and +328 KB page
  arena (example.com 220 -> 922 us) [logs/194543-measure-prelude.log](logs/194543-measure-prelude.log). Probe: ~200 us reading bytecode,
  ~440 us running it; bisect [logs/*-measure-prelude-bisect.log]: URL defs +150, navigator section +158 (it ran the URL parser for
  window.origin at install), storage +100 (two Proxies). Changes: bytecode without source text (127 -> 31 KB, -130 KB arena), navigator/
  screen/storage/origin/isSecureContext built on first access. Final [logs/*-measure-prelude-final.log]: example.com 230 -> 749 us,
  google home 228 -> 746 us (+519 us), page arena +196 KB; compile once per process 4.5 ms. Follow-up idea (not done): split the
  prelude into separately loaded blobs (URL, observers) to cut the ~200 us read.
- [logs/194900-host-tests.log](logs/194900-host-tests.log) after the lazy changes: 19 suites 0 failed (web_globals 91/0/0, PageTest 51/0/0,
  JsEngineTest 37/0/0).
- Site check (tests/SiteProbe.java: real Page.load + scripts + prelude + 120 frames/timer runs on the host JNI library; fixtures saved in
  tests/fixtures/sites/{www.google.com_search_q_hello,duckduckgo.com_,kagi.com_}.html). First pass [logs/195022-site-probe.log]:
  google search 0 errors (its JS-required page); duckduckgo document.cookie undefined (.split), document.write (inline 19, unsupported
  by design); kagi HTMLElement missing, getBoundingClientRect missing. Fixed with red tests first (test_site_check_gaps: 7 checks,
  2 first-run failures were my expected numbers: margins collapse to y 16): document.cookie "" / writes dropped, Node/Element/HTMLElement/
  Text/Document/HTMLDocument constructors for instanceof (Illegal constructor when called), getBoundingClientRect/offset*/client* from
  layout_find_box (one layout pass per call, rounded to 1/1000; the shell records its layout context in tabLayout).
  web_globals 98/0/0 [logs/195228-web-globals.log]; all 19 suites 0 failed [logs/195254-host-tests.log](logs/195254-host-tests.log).
- REMAINING errors after that [logs/195343-site-probe.log](logs/195343-site-probe.log): google.com/search?q=hello none; duckduckgo.com:
  `DocumentFragment is not defined` (inline 17:1:14470), `not a function` (inline 19 = document.write, unsupported by design);
  kagi.com: `HTMLDetailsElement is not defined` (marketing-header.js:38; left out on purpose: one shared element prototype would make
  `instanceof HTMLDetailsElement` true for every element). Not checked on the phone.
- m5.1 APK: snapshots/m5/browser-m5.apk kept (sha256 67b44b5c...). scripts/build.sh -> out/browser-m5.1.apk (versionCode 6, 0.5.1-m5.1,
  prelude.js as assets/prelude.js via aapt2 -A). Clean build [logs/195421-build-clean.log](logs/195421-build-clean.log): 2617953 B, sha256
  761dbeb98c4885b39431fea8f4a40567fe4ca75bf80fafe197ea450d7da15e8f. check.sh [logs/195601-check.log](logs/195601-check.log): checks passed 18 failed 0
  (38 natives in dex == 38 exported per ABI). Download page with download-page/notes-m5.1.html, verified
  [logs/195602-download-page.log](logs/195602-download-page.log): embedded entry sha256 == APK == hash on the page. NOT published.
- No device run (INBOX 08:09). Not verified on the phone: prelude loading from assets, navigation/history requests, rAF via Choreographer.
- DONE m5.1. Next: m5.2 (error log, INBOX 19:05), then resume m6 (see "PARKED m6" above).

## Milestone 5.2 (error log; INBOX 19:05, worker w-5c25b3)

- Start 19:5x. Usage 88% weekly (< 90%). Design: src/c/error_log.{h,c}: one static 256 KB ring of 256 fixed 1 KB slots (no malloc ever;
  a slot's sequence number is written last and is the commit marker, so a crash dump skips half-written slots); a mutex for the
  writers (JS thread, network threads via JNI); the crash path only reads. Build flag BROWSER_ERROR_LOG_OFF turns every call into a
  no-op for the A/B. Crash: sigaction SEGV/ABRT/BUS/FPE on an alternate stack, write(2)-only dump to files/crash-<time>.log, previous
  handler restored and the signal re-raised (so Android's own crash report still happens). Java: default uncaught-exception handler
  does the same through JNI. Export: console "Export log" button -> text file in cache/exports + share sheet via a hand-written
  ContentProvider.
- src/c/error_log.{h,c} (ring, formatter with its own ISO date code - gmtime_r is not async-signal-safe -, crash handler with
  alternate stack, previous handler restored before re-raise). Hooks: js_report_exception (js-uncaught, source from the first stack
  frame), console.error (magic on the console functions), missing-web-api, parse-limit at navigation (document->out_of_memory); Java:
  network / http-status from navigate's network thread (shell tab number), java-crash from the default uncaught-exception handler.
  JNI: errorLogAdd/Text/InstallCrashHandler/WriteCrash. Java: ErrorReport (export text, plain JDK), LogProvider (hand-written
  ContentProvider, two directories, read only), MainActivity: crash handlers at start, crash-file offer on next start (then .seen),
  console "Log" button -> cache/exports/error-log-<time>.txt -> share sheet, last 20 navigations.
- tests/test_error_log.c 15 checks (wraparound 300 -> newest 256 in order, line format, UTF-8 boundary truncation + control chars,
  2 threads x 200000 writes with a concurrent formatter: no torn lines, fork+SIGSEGV child writes crash-<t>-11.log and dies of the
  re-raised signal (under ASan: ASan's handler is the previous one and exits instead - accepted there), Java crash file path, JS hooks).
  First ASan run 13/2 [logs/200027-error-log-first.log] - both test expectations (ASan re-raise; "fine" matched "not defined"); then
  15/0/0 [logs/200101-error-log.log]. PageTest +2 (export format).
- [logs/200342-host-tests.log](logs/200342-host-tests.log) clang 22.1.8 (plain: exact SIGSEGV check): 20 suites 0 failed (error_log 15/0/0,
  PageTest 53/0/0).
- Next: A/B measurement (logging on vs -DBROWSER_ERROR_LOG_OFF), ASan + fuzz, m5.2 APK, download page.
- MEASURED A/B, logging on vs -DBROWSER_ERROR_LOG_OFF (tests/measure/error_log_ab.sh, gcc 14 -O2 host, java 21, each variant run twice;
  [logs/200525-measure-error-log-ab.log](logs/200525-measure-error-log-ab.log)):
  | | on run 1 / run 2 | off run 1 / run 2 | noise floor (same-build spread) |
  |---|---|---|---|
  | allocation calls per load, example.com / demo / google | 10 / 12 / 17 both runs | 10 / 12 / 17 both runs | 0 (exact counts): 0 extra |
  | page phase median (21), example.com | 239.4 / 244.3 us | 246.0 / 241.6 us | ~5 us |
  | page phase median (21), demo | 455.7 / 482.0 us | 483.5 / 462.7 us | ~26 us |
  | page phase median (21), google home | 2013.1 / 2210.5 us | 2192.1 / 2077.2 us | ~200 us |
  | error_log_add, 1e6 calls x 7 rounds | 139.1 / 140.7 ns per call | 0.0 / 0.0 ns | ~1.6 ns |
  | JNI harness cold start (load lib + process + tab), 21 launches | 2976 / 2900 us | 3072 / 2880 us | 76-192 us |
  Verdict (mine): page load and cold start differences are under the noise floor; allocation calls identical; a log call costs ~140 ns
  (only made when something already went wrong).
- ASan run [logs/201709-host-tests-asan.log] caught a real race: concurrent_no_torn_entries_seen FAILED - the exporter could print an
  entry a lapping writer was rewriting. Fixed with a seqlock read (copy the slot, re-check its sequence, skip on change); test buffer
  race also fixed. 5/5 runs 15/0/0 [logs/*-error-log-seqlock.log].
- fuzz_image found UBSan memcpy(NULL, p, 0) in vendored stbi__getn (seed 1792343578, [logs/201258-fuzz-60s.log]). One local change
  (`if (n == 0) return 1;`), recorded in vendor/stb/VENDORED.txt with the new sha256; same seed 517767 inputs clean.
- Prelude cost cut (INBOX 19:50): split into src/js/prelude.js (core) + url.js (URL, URLSearchParams, parser) + observers.js
  (MutationObserver, IntersectionObserver), each compiled to bytecode once per process and read into a page on first use
  (native.module). MEASURED (tests/measure/prelude_bench.c, host gcc 14 -O2, 41 runs, same bench both sides,
  [logs/*-measure-prelude-split.log], [logs/*-measure-prelude-unsplit.log], [logs/*-measure-prelude-location-only.log]):
  | example.com / google home | before split | after split |
  |---|---|---|
  | navigate only (no prelude: 215-231 us) | 801 / 793 us, arena 459 / 524 KB | 546 / 542 us, arena 393 / 459 KB |
  | + script reading location | 884 / 884 us | 882 / 928 us |
  | + script reading location and making a MutationObserver | 900 / 894 us | 934 / 996 us |
  | core bytecode / compile once | 32.5 KB / 4.8 ms | 14.8 KB / 2.1 ms |
  Verdict (mine): -255 us on pages touching neither, location-only within noise, pages using both +34..+100 us. Reading location
  costs 84 us of JS URL parsing even unsplit: URL parsing in C is the next lever (not done).
- [logs/203324-host-tests.log] 20 suites 0 failed (web_globals 98/0/0, error_log 15/0/0, JsEngineTest 39/0/0); ASan
  [logs/203540-host-tests-asan.log] 18 suites 0 failed, JVM suites skipped by design; fuzz 60 s [logs/204000-fuzz-60s.log]: fuzz_html
  13368, fuzz_image 624535, fuzz_js 1437 programs, 0 crashes.
- m5.2 APK: snapshots/m5/ holds browser-m5.apk and browser-m5.1.apk. Clean build [logs/204402-build-clean.log](logs/204402-build-clean.log):
  out/browser-m5.2.apk 2646749 B, sha256 aabcefbf789fa65f1b9debadf089db7e5c95311bf308af37b60cbac5c13f9dd2 (versionCode 7, 0.5.2-m5.2;
  assets prelude.js, url.js, observers.js). check.sh [logs/204543-check.log](logs/204543-check.log): 18/0 (43 natives == exported).
  Download page notes-m5.2.html (covers m5.1 + m5.2), verified [logs/204544-download-page.log](logs/204544-download-page.log): embedded entry == APK == hash on page. NOT published.
- Not verified on the phone: crash handlers on Android (debuggerd chaining), the share sheet through LogProvider, asset modules.
- DONE m5.2. Per INBOX 20:20: m6 (#30) stays parked at its C side (1396b49 + later m6 commits); CSS (#37) next.

## Milestone 7 (CSS; queue item #37, worker w-5c25b3)

- 2026-10-18 20:4x start. Usage guard (now 95%, INBOX 20:27): weekly all-models 89%, proceed. Read INBOX.md up to 20:27.
- Plan, one commit per phase: (1) CSS tokenizer + parser into page-arena sheets, tests + fuzz; (2) selector.c extensions; (3) cascade,
  UA stylesheet, computed style struct per node, inheritance, var(), calc(); (4) layout on computed style (box model, inline-block,
  positioning, flex, overflow clip) and new display-list ops; (5) Java drawing, host rasteriser + PNG screenshots, measurements,
  m7 APK and download page.
- Phase 2 first (the parser builds on it): src/c/selector.{h,c} rewritten (old copies in snapshots/m6pre/). One parser and one matcher
  over plain uint32-indexed arrays (stack list for querySelector, arena arrays for stylesheets: selector_complex_matches). Added
  + and ~ combinators, ^= $= *= ~= |= and the i flag, :first/last/only-child, :nth-child/:nth-last-child(an+b), :not(compound), :root,
  :empty, :link/:visited/:any-link (= a[href]), :checked, :disabled, :enabled, :hover/:focus/:active/... parsed but never matching,
  ::before/::after (also single-colon), specificity per complex selector. Matching is right to left with match / fails locally /
  fails all siblings / fails completely, so descendant and sibling chains stay linear (test: 5000 siblings, "li ~ li ~ li ~ li.z").
  test_selector 36/0/0 [logs/205102-selector.log] (old "rejected" cases that are now supported moved to "accepted"; my case
  [ID=l1 i] expectation was wrong: HTML attribute names are case-insensitive). js_dom: two querySelector refusal tests now use
  still-unsupported selectors (li::marker, a:unknown).
- [logs/205153-host-tests.log](logs/205153-host-tests.log): 20 suites 0 failed.
- Phase 1: src/c/css.{h,c} - sheets into flat page-arena arrays (rules, declarations, selector parts/compounds/complexes, media list).
  Comments blanked in one lexer pass that respects strings (one arena copy per sheet; selector names and values point into it).
  Structure by matched braces/brackets/parens/strings: stray '}' skipped, a block without '}' runs to the end, bad declarations
  dropped to ';', one invalid selector drops its whole rule (spec). Each complex selector of a comma list parsed alone (resets with
  42 selectors pass the SelectorList limits), one CssRule each sharing one declaration run. @media nested with a parent chain;
  @supports applies unless "not ..."; @layer applies (no layer order); @import/@charset statements, @font-face/@keyframes/@page
  skipped. Declarations: property table (85 incl. shorthands), custom properties kept with names, !important / ! important,
  has_var flag, unknown properties dropped. css_parse_inline for style attributes.
- tests/test_css.c 23/0/0 [logs/205507-css.log, then 205822 run]: first run 17/3 - all three my expectations (3 declarations not 4,
  18-char media text, 42 selectors). Mutation (comments not stripped) first passed - the comment cases were too weak (a commented rule
  just dies as a bad selector); added comments-inside-values/selectors tests, mutation now fails 2 [logs/*-css-mutation.log].
- tests/fuzz_css.c (soup + mutated real sheets, invariant checks on every index and value byte) found a UBSan bug in seconds:
  memcpy(NULL, p, 0) in append_complex for a part-less first selector ("*", "::before") [logs/205653-fuzz-css-60s.log]; fixed +
  regression test partless_first_selector; then 60 s seed 1: 1415675 inputs, 800336 rules, 0 crashes [logs/205714-fuzz-css-60s.log].
  fuzz_css added to tests/fuzz.sh; css.c to run.sh/build.sh.
- [logs/205822-host-tests.log](logs/205822-host-tests.log): 21 suites 0 failed (css 23/0/0).
- Next: phase 3 (cascade + computed style).
- Phase 3: src/c/style.{h,c} - UA stylesheet (HTML rendering defaults, replaces milestone 2's hard-coded block list / margins /
  heading sizes / list indent / monospace for style purposes; layout.c still uses its own until phase 4), StyleSet per page (arena):
  rule buckets by rightmost compound's id / first class / tag / universal (open addressing), media evaluated once per media entry per
  environment, cascade order UA normal < author normal (specificity, order) < style attribute < author !important < style attribute
  !important < UA !important, inheritance (color, font-*, line-height, text-align, white-space, letter-spacing, text-transform,
  visibility, list-style; text-decoration carried down), custom properties as an inherited arena chain, var() with fallbacks
  (depth-limited, cycles do not hang), calc() with + - * / on lengths (px + percent kept for layout), em/rem/%/vw/vh/vmin/vmax/pt/
  in/cm/mm/ch, min()/max()/clamp() take their first argument (simplification), colors (#hex 3/4/6/8, rgb/rgba incl. space syntax,
  hsl/hsla, 64 named, transparent, currentcolor), shorthands (margin/padding/inset/border*/background color/font/flex/flex-flow/gap/
  overflow/list-style/text-decoration), display incl. two-value syntax (grid/table treated as block, said so in the code),
  ::before/::after with string content (hex escapes decoded), getComputedStyle values (style_value_text), element.style.display =
  'none' still wins.
- tests/test_style.c 35 checks. First ASan run: use-after-poison in collect_customs [logs/210542-style-first.log] - a REAL bug:
  per-node inline first/count arrays not zeroed on growth, so elements without a style attribute read a garbage declaration range;
  fixed. 35/0/0 [logs/210615-style.log]. Mutation (style attribute normal pass dropped) fails 2 [logs/*-style-mutation.log].
- [logs/210659-host-tests.log](logs/210659-host-tests.log): 22 suites 0 failed (style 35/0/0, css 23/0/0).
- NOT done yet (resume here): subtree-only restyle (style_compute recomputes the whole tree when anything is stale; DOM mutations
  must call style_invalidate - not wired yet), getComputedStyle in the prelude still uses layout_display_name (wire to
  style_value_text), <link rel=stylesheet> fetching + page store, layout on computed style (phase 4), new display-list ops,
  Java drawing, host rasteriser + screenshots, measurements, m7 APK.
- Phase 4a: layout.c driven by computed style (old copy in snapshots/m6pre/layout.c): display from style (none/block/list-item/
  flex/table-row as block for now, inline/inline-block/inline-flex flow inline for now, table-cell as before), fonts/color/
  decoration from style, visibility hidden (space kept, text not drawn), line-height with half-leading, white-space pre/pre-wrap/
  nowrap, text-transform (ASCII only), text-align left/center/right, block box model: margins (collapsing; a top padding/border/
  background or a set height stops collapse-through), padding, borders (filled strips per side), width/min-width/max-width incl.
  box-sizing, margin auto centering, height/min-height (no clipping), background rect emitted first and patched once the height is
  known (RECT_ROUND when border-radius > 0), list markers from list-style-type (disc/circle/square/decimal/alpha/roman/none),
  ::before/::after content in the flow. Styles computed in layout_begin; layout_set_viewport gives vh/media the shell's height and DPR.
  Removed the milestone 2 tag tables (heading_scale, tag_vertical_margin) - the UA sheet does that now.
- Bugs found on the way: em in margins resolved against the parent (UA margin rule precedes font-size rule) - fixed with a
  font-size-first cascade pass; min-height: 0 double-counted the pending margin (empty document 16 px instead of 8) - fixed.
  Style invalidation added to the DOM mutation primitives, element.style.display and form checked/select changes (4 JS suites
  failed until then: cached styles). Test updates: example.com fixture now renders with its own CSS (centered, 25vh padding,
  line-height 1.6) - checks rewritten to that; DomTest checks the first line's prefix and >= 4 lines.
- layout +7 checks (78/0/0) [logs/212052-layout-styled.log]; [logs/212126-host-tests.log](logs/212126-host-tests.log): all 22 suites 0 failed.
- NEXT (resume): 4b inline-block atoms (shrink-to-fit), flex row/column/wrap/justify/align/gap, position relative/absolute/fixed
  (+ fixed layer op so Java keeps it unscrolled), z-index order, overflow clip ops; prelude getComputedStyle -> style_value_text;
  <link rel=stylesheet> fetch + page store; Java drawing of radius/clip/fixed; host rasteriser + PNG screenshots; measurements;
  CSS fuzz on documents (style_compute on random pages); m7 APK + download page.
- Phase 4b (layout.c): nested sub-layouts sharing the output with their own line state (measure mode = output off, findings
  dropped); inline-block / inline-flex as atoms (shrink-to-fit: max-content measured at an unbounded width, capped to the line);
  flex row (basis from flex-basis / width / max-content, wrap, grow, shrink, gap, order, justify-content incl. space-*, align-items/
  -self start/end/center, row-reverse) and column (stacked with gap, cross alignment); position relative (emitted items shifted),
  absolute/fixed deferred to after the normal flow, against the nearest positioned ancestor's box or the viewport, in z-index order,
  out of flow (page height unchanged); fixed boxes wrapped in DISPLAY_LAYER fixed/scrolling ops; overflow hidden/clip/auto/scroll
  (not on html/body) as DISPLAY_CLIP_PUSH (height patched) / CLIP_POP. New ops in layout.h: CLIP_PUSH 5, CLIP_POP 6, LAYER 7.
  Simplifications (in code comments): flex text children not laid out; stretch does not force item heights; inline-block baseline =
  bottom margin edge; hit testing does not know fixed layers; sticky = static.
- layout +13 checks 91/0/0 [logs/212658-layout-boxes.log]; mutation (no space-between, no deferral) fails 4 [logs/*-layout-mutation.log];
  [logs/212737-host-tests.log](logs/212737-host-tests.log): all 22 suites 0 failed.
- Phase 5a-c: <link rel=stylesheet> (style_link_hrefs, Dom.stylesheets JNI, Page.fetchStylesheets on the network thread for fresh
  and stored copies, JsEngine.tabSetLinkSheet before scripts run; sheets cascade in document position among <style>s, a late
  one is appended; alternate stylesheets skipped; failures noted in the console). NOT kept in the page store yet (refetched; offline
  restores render unstyled). Java: DisplayList parses IMAGE/CLIP_PUSH/CLIP_POP/LAYER (count bound now /8); PageView draws clips
  (save/clipRect/restore), fixed layers (scroll undone, culled in viewport coordinates), border-radius from RECT flags bits 8..31
  (quarter px). JsEngine.setLayoutViewport (height + density for media queries / vh) on each viewport frame. getComputedStyle: real
  computed values via native.computed -> style_value_text (camelCase or dashed; "" for unsupported).
- Tests: style +3 (link order, alternate skipped, late append) 38/0/0; web_globals +1 (computed values) 99/0/0.
  [logs/213230-host-tests.log](logs/213230-host-tests.log): all 22 suites 0 failed. javac vs android.jar OK [logs/*-javac-css.log].
- Phase 6 (screenshots, 21:37-21:42): tests/Screenshot.java + tests/screenshots.sh render the host display list with Java2D using
  Android's Roboto/DroidSansMono (copied from the redroid rootfs into out/fonts; custom fontconfig.properties because the host has
  no system fonts) -> reports/screens/{google-search,duckduckgo,kagi,wikipedia,hackernews}.png; saved pages/sheets are fixtures
  in tests/fixtures/sites/. Fixes found by looking: UA `table { text-align: start }` (HN was centred by quirks inheritance);
  table rows laid out as nowrap flex rows with a 2px gap (HN rows stacked); `transform: translate*()` as a shift of emitted items
  (Wikipedia's off-canvas menu overlaid the article); flex items floor at min-content (HN cells squeezed to nothing).
  Still wrong: HN header nav cell wraps one word per line (cell min-content wins over the title cell's share); google search shows
  its JS-required page; duckduckgo throws on DocumentFragment / document.write; kagi needs HTMLDetailsElement.
- [logs/214149-host-tests.log](logs/214149-host-tests.log): 22 suites, 0 failed (arena 18, html_tokenizer 63, html_tree 58,
  layout 91, css 23, style 38, forms 62, selector 36, js_seam 41, js_dom 85, js_lifetime 20, js_timers 29, js_events 31,
  js_scripts 22, js_forms 43, images 62, web_globals 99, error_log 15, PageTest 53, SessionTest 27, JsEngineTest 39, DomTest 18;
  all 0 failed 0 skipped). Usage 91% weekly at 21:45.
- Phase 7 (INBOX 21:47, coordinator review): red first [logs/214743-m7-tables-red.log] (style 15 failed, layout 6 failed).
  Presentational attributes (style.c presentational_hints): bgcolor, body text, width/height (table/td/th/img/hr/col/iframe/
  canvas), align (cells, rows, div, p, h1-6, caption; table align=center and tables inside <center>/<div align=center> get auto
  margins), valign (row's reaches its cells), nowrap, cellpadding (cells of the table), cellspacing (border-spacing), table border
  (table Npx + cells 1px), img border, <font color size face> (size 1..7 / +-n). Generated as CSS text per element, parsed like a
  style attribute (cached by hash), applied after the last UA rule and before every author rule. Attribute values with ; { } ! \ quotes
  < or control characters drop that hint (untrusted text into a CSS parser).
  Auto table layout (layout.c table_collect/table_measure/table_distribute/table_rows): display table / table-row-group; per-column
  min-content (laid out 1px wide with words unsplittable: new Layout.min_content, also fixes flex's min-content floor) and
  max-content; px cell widths fix a column; colspan spreads equally; width shared min -> max -> extra to auto columns; rows at shared
  column x; row height = tallest cell or row height; vertical-align middle (UA default for cells) / bottom shift a cell's ops;
  cell and row backgrounds stretched to the row; cell/row height is a minimum. Tables holding non-row content fall back to block flow.
  Measures ignore text-align (a centered th measured unbounded was half a million px wide).
  Found by looking at HN again: :visited matched like :link (titles grey); now never matches (no history) [logs/215914-m7-visited.log].
  Host renderer clamps radius to half the box like Skia (DDG pills drew as ellipses).
- [logs/220019-host-tests.log](logs/220019-host-tests.log): arena 18, html_tokenizer 63, html_tree 58, layout 98, css 23, style 56,
  forms 62, selector 36, js_seam 41, js_dom 85, js_lifetime 20, js_timers 29, js_events 31, js_scripts 22, js_forms 43, images 62,
  web_globals 99, error_log 15, PageTest 53, SessionTest 27, JsEngineTest 39, DomTest 18: all 0 failed, 0 skipped. Screenshots
  [logs/220049-screenshots.log]: HN header is one orange bar, rank column right width, titles black.
- Phase 8 (measure, INBOX 22:25): tests/measure/style_bench.c, first frame (style + layout at 412 px) on the site fixtures,
  median of 21, before = 3c51535 (no CSS) built from git archive. First run [logs/220336-measure-style.log]: wikipedia
  0.77 -> 69.0 ms, page arena +5.6 MB; hackernews 0.14 -> 5.2 ms; kagi 0.18 -> 6.8 ms; duckduckgo 0.05 -> 4.0 ms (its 92 KB of
  CSS is in <style> elements: the bench's "sheets" column counts linked sheets only, so "no author sheets" was my column's
  fault, not a per-page UA parse; the UA sheet is process lifetime). gprof: descendant matching + class tests ~60%.
  Fixes: ancestor filter (256-bit, per element, depth stack; rules carry what their ancestor compounds need), one candidate
  pass for the element + ::before + ::after (was three), memmem class test, styles per element (slot per node) sized exactly
  (was doubling from 256 per node), bucket tables sized per kind.
  After [logs/224325-measure-style.log]: wikipedia 19.2 ms (style 17.2: sheet parse 4.9 ms + cascade 11.7 ms), arena +2.9 MB
  (parse 1.46 MB + cascade 1.43 MB); hackernews 3.4 ms / +538 KB; kagi 6.1 ms / +1.1 MB; duckduckgo 3.6 ms / +694 KB;
  google-search 0.04 ms / +43 KB. Allocator calls per first frame 1-18 (arena chunks). Target <10 ms and <1 MB on wikipedia:
  NOT met. Next: the sheet parser (4.9 ms / 186 KB; find_at_depth_zero is a third of it), style sharing between siblings,
  a smaller ComputedStyle (384 B), parse-time arena growth (1.46 MB for 186 KB of CSS).
- After the speedups: [logs/222729-host-tests.log](logs/222729-host-tests.log) 22 suites 0 failed 0 skipped (layout 98, style 56,
  selector 36, css 23, ...); ASan+UBSan [logs/222841-host-tests-asan.log](logs/222841-host-tests-asan.log) 20 suites 0 failed,
  JsEngineTest + DomTest skipped (SANITIZE set, by design: the JVM does not load an ASan library); fuzz 60 s x 4 (html, css,
  image, js) crashes 0 [logs/223634-fuzz.log]. fuzz.sh had not linked since m7 began (dom.c -> style_invalidate): fixed.
- m7 APK: snapshots/m5/browser-m5.2.apk kept (sha256 aabcefbf...). Clean build [logs/224422-build-clean.log](logs/224422-build-clean.log):
  out/browser-m7.apk 2851549 B, sha256 20c8e1001f18577ac5ad569282e5757e4c881b0069d9f7925523fb09897d0c86 (versionCode 8, 0.7-m7).
  check.sh [logs/224553-check.log](logs/224553-check.log): 18/0 (46 natives == exported). Download page with notes-m7.html, verified
  [logs/*-download-page.log]: embedded entry == APK == hash on page. NOT published.
- 22:47 w-4a4c62 resumes #30 (owner follow-up: CSS speed first, then m6 images). Usage guard: weekly all-models 92% (< 95%), proceed. Read INBOX.md up to 22:25.
- CSS speed (INBOX 22:25, worker w-4a4c62). Bench script tests/measure/style.sh (style_bench + style_split). Baseline
  [logs/224729-measure-style-baseline.log]: wikipedia 19.3 ms style+layout, page arena +2.89 MB (parse 5.3 ms/+1.46 MB, cascade 11.9 ms/+1.43 MB).
  Steps, each measured (wikipedia):
  1. style sharing (style.c compute_element ShareEntry; key: parent slot, parent customs, 64-bit hash of matched lists incl. ::before/
     ::after, hint-text hash, display-none flag; no style attribute; never stored when pseudo content was made). Styles computed into
     per-thread scratch, copied out at the unique count. 2294 elements -> 512 styles. 19.3 -> 17.7 ms, +2.04 MB [logs/225037-measure-style-sharing.log]
  2. SelectorCache on Document during the walk (selector.h): id, class string, class-name hashes per node; SelectorPart.tag/hash; tag
     tests by TagId. cascade 9.5 -> 6.9 ms [logs/*-measure-style-cache.log]
  3. css_scratch_begin/commit (css.c): a page's sheets parse into per-thread realloc scratch, copied to the arena once; css_parse_sheet_in_place
     for link copies and <style> text (kept, not re-copied). parse +1.46 MB -> +357 KB; total +1.03 MB [logs/*-measure-style-scratch.log]
  4. ParsedRun table (style.c parsed_run) replaces six per-node inline/hint arrays; pseudos in scratch, exact copy. +827 KB [logs/*-measure-style-runs.log]
  5. selector_parse clears counts only; css_property_lookup first-byte check; byte-class-table scanners (find_at_depth_zero, matching_brace,
     copy_without_comments): wikipedia.0.css 4.7 -> 2.6 ms; total 11.0 ms [logs/230111-measure-style-scan.log]
  6. RuleReference carries media/list (filter before touching the rule): ~0 [logs/230313-measure-style-refs.log]; style_pseudo binary search
     (sorted at copy-out): 10.4 ms [logs/*-measure-style-pseudo.log]; never-matching rules out of buckets + 64-bit self filter: 10.3 ms
     [logs/230641-measure-style-self.log]; ancestor filter 256 -> 2048 bits, needs as 6 bit positions: 9.67 ms [logs/230818-measure-style-filter.log]
  Final [logs/233113-measure-style.log]: wikipedia 9.59 ms (style 8.21), page arena +859 KB, alloc calls 10 (scratch growth on first page);
  hackernews 2.42 ms/+98 KB; kagi 3.60 ms/+435 KB; duckduckgo 2.11 ms/+302 KB; google-search 0.04 ms/+27 KB. Targets (<10 ms, <1 MB) met.
  Tests: test_style +8 (style_sharing: different matches kept apart, identical siblings share, pseudo content, repeated style attribute,
  hints; comments_in_place: string with "/*", DOM text untouched). First run 61/3 - REAL: `*, ::before, ::after` rules (kagi) disabled
  sharing for every element [logs/231413-host-tests.log]; fixed (pseudo lists in the key). [logs/231453-host-tests.log]: 22 suites 0 failed
  (style 64/0/0, others unchanged). ASan+UBSan [logs/231606-host-tests-asan.log]: 20 suites 0 failed, JsEngineTest/DomTest skipped (SANITIZE,
  by design; the SEGV in the log is error_log's deliberate crash child). Fuzz 60 s x 4 seed 7 crashes 0 [logs/232429-fuzz.log].
  Read INBOX up to 23:05 (m7.1 next: UA, Accept-Language, cookies, + 23:00/23:05 entries; then images).

## Milestone 7.1 (INBOX 22:55 + 23:00 + 23:05; worker w-4a4c62)

- 23:3x start. Usage 92% weekly. Read INBOX up to 23:32 (23:15 = m7.2 after this; 23:32 = #38 waits for the reset).
- Cookie jar: src/c/cookie.{h,c} (RFC 6265 subset, process lifetime, mutex; registrable domains from a small suffix list incl.
  com.tr; third party blocked both ways; Domain/Path/Expires/Max-Age/Secure/HttpOnly/SameSite default Lax; __Secure-/__Host-;
  180 per site / 3000 total, oldest first; persisted format BRCK v1 + CRC-32, session cookies not written).
  tests/test_cookies.c first run 24/3 [logs/233652-cookies-first.log]: one test-order bug (max_age_expires read after expiring),
  one REAL bug: cookie_registrable_domain returned the eTLD+1 pointer with the whole host's length, so every 3+-label host was
  "not same-site" with its siblings (cdn.example.com vs www.example.com). Fixed; 27/0/0 under ASan+UBSan [logs/233827-cookies.log].
- Wired: JsProcess owns the jar (js_page.h, js_seam.c js_process_cookies); document.cookie = native.cookie (js_web.c, prelude.js)
  with COOKIE_FROM_SCRIPT; JNI JsEngine.cookieHeader/cookieStore/cookieSave/cookieLoad/cookieClear (jni_bridge.c). Page.fetch sends
  Cookie (site = the document for sheets/scripts, null for top-level) and stores every Set-Cookie on EVERY hop incl. 3xx (redirects
  were already manual). MainActivity: jar loaded from files/cookies.bin before Page.cookieProcess is set; saved atomically on
  pause (Session.writeAtomically, io thread); "Clear cookies" in the URL-bar long-press menu.
  UA: Page.chromeUserAgent(Build.VERSION.RELEASE, Build.MODEL), Chrome/153 (estimated from the 4-week train, not looked up);
  navigator.userAgent reads the same Page.userAgent. Accept-Language: Page.acceptLanguageFrom(localeTags()), the same list as
  navigator.languages. Accept for documents: Chrome's minus signed exchanges.
  Tests: web_globals cookie checks rewritten (old stub expected "" for a write; new: write/read, HttpOnly refused and hidden,
  max-age=0 delete, per site) 102/0/0; PageTest +6 (UA shape, model sanitised, Accept-Language q ladder) 59/0/0 after one wrong
  expectation of mine (trim) [logs/234202-host-tests.log]. [logs/234310-host-tests.log]: 23 suites 0 failed 0 skipped.
  Not done: SameSite Strict/Lax on cross-site navigations is not enforced for documents (the shell does not track the initiator;
  top-level loads send Strict cookies); Sec-CH-UA client hints not sent (navigator.userAgentData stays undefined per INBOX 19:10).
- INBOX 23:05 (6) missing-web-api once per name per page: red [logs/234414-m71-missing-red.log] (missing_web_api_once_per_page),
  then JsPage.missing_reported (32 name hashes, page lifetime) in js_web_note_missing_api. js-uncaught entries stay per throw.
- INBOX 23:05 (4) per-tag interfaces at the root: JsPage.tag_prototypes[TAG_COUNT] (js_page.h), prototype_for picks it
  (js_dom.c), the prelude makes ~50 HTML*Element prototypes inheriting the element prototype and hands them over with
  native.tagPrototype (unknown tags -> HTMLUnknownElement; section/nav/b... stay plain HTMLElement). (3) new Image(w, h) -> <img>
  with width/height attributes, prototype HTMLImageElement.prototype; no load/error events until images load (m6).
  <details>/<summary>: UA rules (closed: only element children that are summaries; marker U+25B8/U+25BE via ::before);
  js_dom_summary_activate (first summary child toggles open, observers told, 'toggle' fired synchronously - spec queues it),
  called from js_tab_click after unprevented click listeners; a link inside the summary wins.
  Tests: web_globals +2 (per_tag_interfaces, image_constructor) 106/0/0; js_events +3 (closed shows summary only, tap opens +
  toggle, tap closes) 34/0/0 - first runs failed on my helper (prefix match vs the marker) and on a real bug of mine (open
  state read from capture_attribute, which records only when observers listen) [logs/234758-host-tests.log, logs/235000-host-tests.log].
  [logs/235104-host-tests.log]: 23 suites 0 failed 0 skipped.
- ASan+UBSan [logs/235214-host-tests-asan.log]: 21 C suites 0 failed (cookies 27), JsEngineTest/DomTest skipped (SANITIZE, by design);
  the SEGV in the log is error_log's deliberate crash child.
- m7.1 APK: out/browser-m7.apk kept as snapshots/m7/browser-m7.apk (sha256 20c8e100...). Clean build
  [logs/235943-build-clean.log]: out/browser-m7.1.apk 2917085 B, sha256 643809233f6571cc7821b256597585f5108c02e8dcabab0b6cd693df2eced0a4
  (versionCode 9, 0.7.1-m7.1). check.sh [logs/000120-check.log]: 18/0 (51 natives == exported). Download page notes-m7.1.html
  rendered and verified [logs/000140-download-page.log]: entry == APK == hash on page. NOT published.
- m7.1 NOT done (owner list): (23:00-1) page under the status bar - root already pads by systemBars() insets
  (MainActivity.java buildLayout listener), so the cause is not visible on the host; needs a device look (blocked by the
  no-emulator rule). (23:00-2) Material outlined text field and (23:00-3) inline baseline alignment: not started.
  (23:05-1) 429 path: not re-checked. (23:05-2) the 400 on accounts.google.com: needs a live replay with the jar (not done).
  (23:05-5) facebook 4:5:1126: needs a saved m.facebook.com fixture (not done). SameSite on cross-site navigations: see above.

## Milestone 6 resumed (queue item #30, worker w-4a4c62, after m7.1)

- 00:0x. Rebased on the m7 CSS code: image_css_size (image.c) sizes <img> as a replaced box from the cascade (width/height,
  attributes arriving as presentational hints; auto side from the natural ratio, else the attributes'; max-width/min-width;
  percent heights auto; content box only), keeping the m6 judgment that an image never exceeds the line.
  Red first [logs/000300-m6-css-sizing-red.log]: 4 failed. Two rounds of my own wrong expectations (IMAGE ops only appear once
  pixels are installed; a height attribute is a height hint, so CSS width alone stretches - as browsers do)
  [logs/000617-host-tests.log]. [logs/000650-host-tests.log]: 23 suites 0 failed 0 skipped (images 69/0/0).
  object-fit: not done (needs the Java draw's source rect).
- Java side of images: JNI natives (jni_bridge.c): imageRequests (entry 0 = page serial, then "index maxW maxH url"), imageDecode
  (network thread: DecodedImage* / 0 broken / -1 platform), imageDecodedFree, imageInstall, imagePixels (copy for
  Bitmap.copyPixelsFromBuffer, then image_uploaded frees C's copy), imageInstallPlatform, imageBroken, imageEvicted.
  js_tab_image_requests now marks the page dirty only when collection changed something (it was unconditional: a pump
  after every layout would have relaid out forever). MainActivity: TabImages per tab (bitmaps SparseArray on the UI thread,
  a 4-thread page-lifetime pool, shutdownNow on navigation and tab close, bitmaps recycled in one step); pumpImages after
  every layout and when the viewport moved half a screen; loadImage: data: URLs decoded in Java (Page.dataUrlBytes), else
  Page.fetchImage (cookies, site = the page); stb in C, WebP/AVIF/unknown with ImageDecoder (target size = decode bounds,
  software allocator) - the second non-handmade layer; arrivals go through requestFrameLayout (one layout per frame).
  PageView draws IMAGE items from the bitmap table (one RectF, one Paint, no per-frame allocation), #F1F3F4 placeholder.
  Tests: JsEngineTest +5 (decode handle, WebP/unknown -> platform, truncated PNG broken, cookies through JNI incl. save/load)
  45/0/0 after one wrong expectation of mine (unknown bytes are the platform's, per image.h) [logs/001120-host-tests.log].
  [logs/001148-host-tests.log]: 23 suites 0 failed 0 skipped. javac vs android.jar OK.
  Not done: re-decode of evicted images from kept response bytes (they are re-fetched); object-fit; PageStore copies of images.
- ASan+UBSan [logs/001233-host-tests-asan.log]: 21 C suites 0 failed, JNI suites skipped (SANITIZE). Fuzz 60 s x 4 seed 11 under
  ASan+UBSan [logs/002056-fuzz.log]: html (7142 images), css, image (678842 inputs), js - crashes 0.
- Decode measurement re-run on this tree (tests/measure/images.sh relinked: image.c reads the cascade now) [logs/002809-measure-images.log]:
  4000x3000 JPEG at 412 px: full size 48.0 MB held, peak +66.1 MB, 130 ms median (11 runs); downsampled 412x309 0.51 MB held
  (94x less), peak +66.1 MB (stb decodes whole first), 137 ms. Same as the m6 numbers from 19:10.
- m6 APK: snapshots/m7.1/browser-m7.1.apk kept. Clean build [logs/002832-build-clean.log]: out/browser-m6.apk 3089117 B,
  sha256 690fc7735afce83e439dd3c4921d3a8c11b19cf5cf9230842f1e2c1956da420f (versionCode 10, 0.7.2-m6). check.sh 18/0, 59 natives
  [logs/003005-check.log]. Download page notes-m6.html verified [logs/003011-download-page.log]. NOT published. Not run on a device.
- 00:30 w-4a4c62: #30 recorded done. Claimed #39 (m7.2) and released it unstarted: weekly usage 94% (guard 95%) and this worker's context is very long; a fresh worker should take it.
- 16:13 w-d4d7de claimed #39 (m7.2). Usage guard: weekly all-models 94% (< 99%), proceed. Read INBOX up to 00:40.

## Milestone 7.2 (INBOX 23:15 + 00:05; queue item #39, worker w-d4d7de)

- Baseline [logs/161350-host-tests-baseline.log]: 23 suites, 0 failed, 0 skipped.
- Fixtures: tests/fixtures/sites/github.{html,0..27.css} and google-signin.{html,script.0.js} saved by the screenshot tool
  [logs/161611-screens-before.log]. tests/Screenshot.java: `name=fixture:<fixture>@<url>` replays a saved page offline (HTML,
  sheets, saved external scripts), draws pages wider than 412 in full with a red line at 412. tests/probe_page.c: `--sheets <prefix>`,
  all item kinds; tests/probe.sh builds it with LAYOUT_TRACE (every box drawn past N px, tag/id/class/visibility/overflow).
  tests/suite.sh runs single suites. Before: reports/screens/github-before.png (content 500228 x 9875 px).
- github.com findings (probe on the fixture, not on a phone): (2) page width 500 228 px: flex items with percent widths
  measured against the 1e6 px max-content width (Sign up button, Sign in link), justify-content/align/auto margins
  centering inside measures, absolute boxes inside overflow clips, fixed boxes counted; (3) the black staircase is GitHub's
  five closed nav dropdowns (div.dropdown__jv_u56: position fixed, visibility hidden, background #000) whose backgrounds we
  drew - visibility:hidden only hid text; (4) the Sign up button was laid out as a block (controls as flex items lost their
  control path) and stretched 500 093 px. Also found: media range syntax `(width<=767px)` never matched (all of GitHub's
  breakpoints), the background shorthand kept earlier colors, text directly in a flex container was dropped.
- Red first [logs/162121-m72-overflow-red.log] style 5 failed, layout 4 failed; [logs/162350-m72-measure-center-red.log] 2;
  [logs/163045-m72-controls-red.log] 3; [logs/163244-m72-alt-red.log] 1; [logs/163522-m72-abs-clip-red.log] 1.
  Fixes: layout.c definite_length (percent of the unbounded measure width = auto), flex hypothetical from width against
  the container, no centering/auto margins/row-reverse inside measures, anonymous flex items for text runs
  (flex_item_layout), clip_right in Layout (note_width capped by the innermost overflow clip; deferred boxes keep theirs),
  fixed boxes never widen the page, visibility:hidden paints no background/border/link/control, controls and images as
  flex/absolute items go through layout_atomic, controls honor CSS width/height/forced width, author background/border/
  color/radius, centered button labels, alt-text boxes cut to the line. style.c: media range syntax (media_range),
  background shorthand resets the color and never takes a gradient's color stop.
- [logs/163536-host-tests.log]: 23 suites 0 failed 0 skipped (layout 113, style 71, others unchanged). After:
  reports/screens/github-after.png [logs/163632-screens-github-after.log]: content 412 x 10820 px, hero, sign-up form and
  sections readable, no black staircase.
- Read INBOX up to 00:40 (no new entries). (1) blank page / first paint: measured first on the host
  [logs/164937-measure-first-paint.log, tests/measure/first_paint.sh 2877d23 6]: github.com links 28 sheets (9 repeats,
  6.1 MB handed to the cascade) and 0 classic scripts; m7.1 fetched them one at a time, closing every connection
  (HttpURLConnection.disconnect) and parsed every repeat. Red first [logs/165157-m72-fetch-red.log]: PageTest 4 failed
  (repeat fetched twice, repeat at both positions, 3 x 300 ms sheets took 1498 ms, scripts 1197 ms).
  Fixes: Page.fetchInParallel (6 per page load, page-load-lifetime threads), fetchStylesheets fetches each distinct URL
  once and hands a repeated sheet over at its last position only (same cascade), Page.fetch keeps the connection for
  reuse when the body was read to the end; PageScripts.fetch parallel, order kept. MainActivity: progressive first paint
  (sheets block, scripts download on scriptFetchPool meanwhile and run with DOMContentLoaded/load when all arrive:
  runPendingScripts), and a 3 dp load bar above the bottom bar (Tab.progress: 5% go, 25% HTML, 30-75% sheets, 80% first
  paint, 90-100% scripts). javac against android.jar OK; not run on a device.
  Measured, host JVM, IPv4 only (this VM's resolver spends 5.1 s per AAAA lookup), 3 JVMs x 6 runs each side alternating:
  time from Go to first layout, cold JVM 4.5-5.0 s -> 2.26-2.34 s; warm connections median 2.74-2.97 s -> 0.68-0.71 s;
  CPU part alone (offline fixture: parse + cascade + layout, median of 21) 823 -> 197 ms (the dropped repeats).
  Not measured on the phone; the phone's network and CPU differ, so the ratio there is a hypothesis.
  [logs/165208-host-tests.log]: 23 suites 0 failed 0 skipped (PageTest 64).
- m7.1 leftovers, accounts.google.com fixture (tests/fixtures/sites/google-signin.html, saved 16:16; before:
  reports/screens/google-signin-before.png, laid out 3x too wide). (23:00-2) outlined text field: the input now spans its
  container (controls take CSS width, see above); the card was 460 px in a 412 px viewport because `*, :after, :before {
  box-sizing: inherit }` was ignored. Red [logs/165726-m72-box-sizing-red.log] style 1 failed; style.c: inherit/unset
  for box-sizing. (23:00-3) inline baseline: red [logs/165956-m72-baseline-red.log] (plain 27.2 vs link 19.2): an
  inline-block sat its bottom margin edge on the baseline; now its last line's baseline (Layout.last_baseline /
  subtree_baseline; overflow-clipping or line-less boxes keep the bottom edge). Buttons take the page's padding as their
  inset [logs/170020-m72-button-padding-red.log]. [logs/170044-host-tests.log]: 23 suites 0 failed 0 skipped (layout 116,
  style 73). After: reports/screens/google-signin-after.png (card, full-width field with its label inside, Next pill,
  footer links all inside 412 px).
- (23:05-2) Google 400 replay with the jar: tests/Replay.java walks a chain the way the app fetches (jar on/off,
  follow:<regex> for fresh ids). [logs/170418-replay-google-signin.log]: kagi.com/signin -> account.kagi.com/loginname -> /idp/google/start ->
  accounts.google.com/v3/signin/identifier answers 200 now, with the jar (Google sets __Host-GAPS) and without it. The
  m7.1 Page reproduces a 400 one step earlier: Kagi redirects to ".../authorize?...&scope=openid email profile ..." with
  raw spaces in Location, and HttpURLConnection sent them raw (nginx 400). Red [logs/170332-m72-url-encoding-red.log]:
  PageTest 2 failed; Page.requestForm percent-encodes what a browser's URL parser would (spaces, controls, non-ASCII as
  UTF-8, " < > ` { } | \ ^) on every request, utf8Header re-reads a UTF-8 Location. The owner's 400 was on the Google URL
  with app_domain=...; on the host that exact step is not reproduced (the chain now lands on the opparams= URL with 200),
  so "the 400 is gone" is unconfirmed on the phone: hypothesis that it was the same raw-space redirect, not measured.
- (23:05-1) 429 re-check: one http-status log site per navigation (MainActivity.navigate, the only ERROR_HTTP_STATUS
  call); the phone log shows exactly one entry for the 429. PageTest status_429_keeps_page (status 429, body kept, no
  error) passes; nothing to fix (the reCAPTCHA "not a function" stays: no iframes).
- (23:05-5) facebook: from this host m.facebook.com answered 400 to us (and 302 to curl only with Chrome's Sec-Fetch-*
  headers: UA alone 400, any Chrome version). Red [logs/170615-m72-sec-fetch-red.log] PageTest 3 failed. Page sends
  Sec-Fetch-Dest/Mode/Site/User (+ Upgrade-Insecure-Requests for documents; subresources no-cors, site from Page.fetchSite);
  the host JDK drops Sec-* request headers unless sun.net.http.allowRestrictedHeaders is set (Page's static init; Android
  does not filter). Replay [logs/170710-replay-facebook.log]: facebook.com -> m.facebook.com/unified/login_via/... 200,
  datr/sb/fr cookies. Fixture tests/fixtures/sites/facebook.{html,0-4.css,script.0-11.js}; Screenshot.java writes
  <name>.console.txt. 4:5:1126 is `document.getElementsByTagName("html")[0]` (missing, also #40 (a)). Red
  [logs/170826-m72-get-elements-red.log] web_globals 4 failed; prelude.js getElementsByTagName/ClassName on document and
  elements (snapshot arrays, not live). Facebook now runs with no uncaught error and draws nothing (its login UI is built
  by script bundles we do not run to completion: content height 0).
- [logs/170856-host-tests.log]: 23 suites 0 failed 0 skipped (PageTest 70, web_globals 110).
- (00:05) status bar overlap with fixed layers: not reproduced on the host. Checked: the display lists of six fixtures
  (github, google-signin, kagi, wikipedia, hackernews, duckduckgo; probe --no-scripts) have balanced CLIP/LAYER nesting (no
  restore below a layer's base); a fixed top:0 box is emitted at viewport y 0 inside LAYER_FIXED and PageView.onDraw
  translates it by the scroll only; PageView is a child of the root that pads by systemBars() and clips children. Nothing
  on the host draws above y 0 of the page view. Needs a device look (blocked by the no-emulator rule).
- Regression pass, all site fixtures offline [logs/171337-screens-m72.log] vs the m7 screenshots: kagi
  ("Start your journey" button, menu) and duckduckgo (tabs, search field, list labels) gained text that flex containers
  had dropped; wikipedia unchanged apart from its search button; hackernews first rendered ranks broken "1" / "."
  (found by looking): clip_right was applied inside measures, so an overflow:hidden cell measured 1 px of min-content.
  Red [logs/171214-m72-clip-measure-red.log] layout 1 failed; clips no longer cap measures (sublayout_begin resets clip_right for a measure).
  HN matches m7 again. [logs/171239-host-tests.log]: 23 suites 0 failed 0 skipped (layout 117).
- ASan+UBSan [logs/171411-host-tests-asan.log]: 21 C suites 0 failed, JsEngineTest/DomTest skipped (SANITIZE, by design;
  the SEGV in the log is error_log's deliberate crash child). Fuzz 60 s x 4 seed 13 under ASan+UBSan [logs/172310-fuzz.log]:
  html, css, image, js crashes 0.
- m7.2 APK: out/browser-m6.apk kept as snapshots/m6/browser-m6.apk (sha256 690fc773...). scripts/build.sh and check.sh now
  name out/browser-m7.2.apk (versionCode 11, 0.7.3-m7.2; it contains m6's images too). Clean build
  [logs/173026-build-clean.log]: 3093213 B, sha256 968434fe645cd15b1685c211429191f1978e9a524d290e20f3b641211dea3188.
  check.sh [logs/173209-check.log]: 18/0 (59 natives == exported). Download page notes-m7.2.html rendered and verified
  [logs/173235-download-page.log]: entry == APK == hash on page. NOT published. Not run on a device.

## Milestone 7.3 (queue item #40, worker w-d4d7de)

- 17:33 claimed #40. Usage guard: weekly all-models 95% (< 99%), proceed. Read INBOX up to 00:40: the 00:12 triage list goes first; (a) getElementsByTagName/ClassName already landed in m7.2 (c56247e).
- Read INBOX up to 17:45 (new #40 items: marginalia getElementById/null, DDG anomaly.js navigation, github signup 403,
  google home inline errors, console commands) - queued after the 00:12 list and the brief's items.
- INBOX 00:12 (b)-(f): red [logs/173459-m73-triage-red.log] web_globals 8 failed. Landed: NODE_DOCUMENT_FRAGMENT (dom.h; never in the tree,
  insert_node in js_dom.c moves its children with mutation records), document.createDocumentFragment / new
  DocumentFragment (prelude), cloneNode(deep) (dom.c document_clone_node: attributes copied, strings shared since never
  changed in place), matches/webkitMatchesSelector/closest (js_dom.c element_matches, same engine as querySelector),
  append/prepend/replaceChildren/before/after/replaceWith and document.createRange().createContextualFragment (prelude;
  other Range methods are no-ops), crypto.getRandomValues/randomUUID (native.random = arc4random_buf, 64 KB quota, no
  crypto.subtle). (d) + #40 (2): selector.c now parses :is/:where/:matches/:-webkit-any, :not(list), :has(relative
  list), the -of-type family, :scope, :placeholder-shown, :required/:optional, :defined, and accepts :lang/:dir/... as
  never-matching. Nested lists are parsed after the selector (parse_nested) into compound runs after the top-level ones
  (SelectorCompound.leading marks each nested complex), matched through a MatchContext; css.c rebases nested indices.
  querySelector already used the m7 engine (one parser for both); its stale "supported: tag, ..." message is gone.
  Specificity: :is/:not/:has count as one class, :where as none (CSS takes the most specific argument). test_selector
  +18 (written with the engine change; web_globals has_pseudo_class was the red one). [logs/174317-host-tests.log]:
  23 suites 0 failed 0 skipped (selector 55, web_globals 118).
- #40 (1) diagnostics: red [logs/174930-m73-diagnostics-red.log] error_log 2 failed (line:column cut off by a 96-byte source field with a long
  script URL; "not a function" without a name). error_log.c keeps the END of an over-long source ("..." + tail);
  QuickJS patched to name the method ("Object.missingMethod is not a function", "<class>.<name>" for DOM objects;
  vendor/quickjs-ng/VENDORED.txt has the patch and both hashes). [logs/175041-host-tests.log]: 23 suites 0 failed 0
  skipped (error_log 17).
- #40 (3) site fixtures (saved by the screenshot tool with their scripts; consoles in reports/screens/<name>.console.txt):
  tests/fixtures/sites/dotnet.* (17 scripts), wikipedia-portal.*, kagi-home.*, and kagi's k_lan.js/k_m_lan.js
  (tests/fixtures/scripts/kagi/, the owner's 0d8ae6c build). With the named errors the dotnet chain was: webpack
  "Automatic publicPath" (script.src), "Array.item is not a function" (NodeList.item), theme-toggle dataset,
  general.min.js 2:148434 = jQuery's input.type = "checkbox" ("no setter"), so jQuery never defined $ (every
  "$ is not defined" and recordStepLoaded), document.createEvent, then jQuery's createHTMLDocument and a page selector
  missing its "]". Red [logs/175355-m73-dotnet-red.log] web_globals 6 failed; [logs/175840-m73-kagi-red.log] visualViewport. Landed: Event constructor,
  dispatchEvent (nodes, window), initEvent, isTrusted (js_dom.c event_new/dispatch_event split out of js_dom_dispatch),
  CustomEvent/createEvent (prelude); node collections get Array.prototype + item() (node_list_new; not on
  Array.prototype); getAttributeNames; reflected IDL attributes (URL ones resolved: script.src, a.href, img.src,
  form.action, ...; strings, booleans, numbers) for ~30 interfaces; input.type setter; dataset (Proxy);
  document.implementation.createHTMLDocument (a detached html/head/body in this document, not a second Document);
  window.visualViewport; selectors closed by end of input (CSS Syntax: '[a=\"b' is valid, as in Chrome). dotnet now runs
  with no uncaught error; kagi's columns map to closest (8780, 79323, 79925), :has (45803), dataset (14467, k_m_lan 1162),
  visualViewport (30456); wikipedia portal's to matches/closest/getElementsByTagName (all fixed) and XMLHttpRequest (#40 (4)).
  [logs/175907-host-tests.log]: 23 suites 0 failed 0 skipped (selector 58, web_globals 126).
- #40 (5) custom search engine: red [logs/180027-m73-custom-search-red.log] (SessionTest did not compile: no SEARCH_CUSTOM). Session v3 stores
  the template (v1/v2 load; custom engine without a valid template is a bad file); Page.searchUrl substitutes the
  urlencoded query for %s; Page.isSearchTemplate (http(s) + %s); URL-bar long press: "Search with custom engine" and
  "Set custom search URL..." (AlertDialog; choosing custom without a template asks). Never in the error log: the
  navigation list records "[custom search]" (Page.redactCustomSearch) and the export (and crash-file export) passes
  ErrorReport.redact over the whole text (any URL starting with the template's address up to "?"). SessionTest +5,
  PageTest +2. #40 (6): NOTES.md "Google's unusual traffic page" records that the 429 is per network address.
  [logs/180202-host-tests.log]: 23 suites 0 failed 0 skipped (PageTest 72, SessionTest 32). Usage 97%.
- #40 (4) fetch / XMLHttpRequest: red [logs/180546-m73-fetch-red.log] web_globals 8 failed. src/js/net.js (loaded on first use like url.js):
  fetch, Headers, Request, Response (text/json/arrayBuffer/clone), AbortController/AbortSignal (abort, timeout),
  XMLHttpRequest (async only; readyState, events, responseType text/json/arraybuffer, response headers). Same-origin
  requests send cookies; cross-origin ones send Origin, cookies only with credentials include / withCredentials, and
  are readable only with a matching Access-Control-Allow-Origin ("*" not with cookies); mode no-cors gives an opaque
  response. No CORS preflight and no synchronous XHR (said in the file). C: native.net queues NetRequest in the page
  arena, js_tab_take_net_requests packs them, js_tab_net_done calls the prelude's netDone hook for the page serial that
  asked (stale answers dropped), native.decodeUtf8. JNI tabTakeNet/tabPageSerial/tabNetDone; MainActivity.pollNet
  (after every script turn) runs Page.fetchForScript on scriptFetchPool (same stack, jar, caps; page's headers minus
  forbidden ones, Sec-Fetch-Mode cors) and answers on the JS thread. Tests: web_globals +7, PageTest +1
  (fetch_for_script), JsEngineTest +1 (packing). [logs/180818-host-tests.log]: 23 suites 0 failed 0 skipped.
  Not run on a device.
- #40 (4) Intl + timing: red [logs/181002-m73-intl-timing-red.log] (did not compile: no js_tab_set_navigation_timing; Intl undefined). src/js/intl.js
  (lazy module, says what it does not do): NumberFormat (grouping/decimal by language, fraction digits, percent,
  currency prefix), DateTimeFormat (numeric date, en-US order else day-first, hour:minute, UTC or device zone),
  PluralRules (one/other), Collator (code point, numeric, base), Locale, RelativeTimeFormat (English); Number
  toLocaleString goes through it. performance.timing / getEntriesByType('navigation') / navigation from the shell's real
  request times (Page.fetchStartedAt/responseStartedAt/responseEndedAt -> JsEngine.tabSetNavigationTiming before
  tabNavigate), DOMContentLoaded/load times recorded by the prelude; timeOrigin = fetch start, performance.now() from it.
  [logs/181133-host-tests.log]: 23 suites 0 failed 0 skipped (web_globals 136, JsEngineTest 48). YouTube itself not
  re-checked (video out of scope; no fixture run).
- INBOX 17:45: (1) marginalia: language-button.js:4:10 is document.getElementById("language-button-sidebar"), and
  that id is not in the HTML the site serves to this browser (fixture tests/fixtures/sites/marginalia.html: 0
  occurrences; "language-button" itself is at line 123 and found). Chrome would throw the same on this HTML; not our
  bug (hypothesis: the sidebar exists only in the desktop layout). (4) google.com home: inline 1:1:241 is
  document.fonts.load(...).catch() - red [logs/181326-m73-google-home-red.log]; document.fonts (FontFaceSet stand-in: everything "loaded") and
  FontFace. After it the host's copy of the page runs with no uncaught error; the owner's other columns (3:18:1510,
  5:2:74, 6:1:132) belong to a different HTML than Google serves this host, not reproduced. (2) DuckDuckGo: its bot
  check page (HTTP 202) has <form id=img-form target=ifr method=POST action=//duckduckgo.com/anomaly.js?...>; target
  names an iframe, and we loaded the answer (a script) into the tab. Red [logs/181420-m73-ddg-red.log]; js_dom_submit no longer submits a
  form aimed at a named frame (formtarget/target other than _self/_top/_parent/_blank) and says so in the console.
  What DDG's check wants: an image CAPTCHA answered inside that iframe - not passable without frames. (5) console
  commands help/clear/reload/cookies/errors/ls in MainActivity, only when the page has no global of that name; ls and
  cookies live under Symbol.for('dev.meliksah.browser.console') in the prelude (web_globals console_commands).
  [logs/181542-host-tests.log]: 23 suites 0 failed 0 skipped (web_globals 139). (3) github signup 403: next.
- INBOX 17:45 (3) github.com/signup 403 [logs/*-replay-github-signup.log]: with the jar (after visiting github.com:
  _gh_sess, _octo, logged_in) the signup GET is 403 and sets a `datadome` cookie; without the jar 403; curl with
  Chrome's UA and Sec-Fetch headers and a Referer: 403 too. GitHub's signup sits behind DataDome's bot wall, which
  wants its JavaScript challenge (captcha in an iframe); not a header or cookie we send wrong. Not fixable here now.
- Prelude cost, measured (tests/measure/prelude_bench.c, host gcc -O2, median of 41, 2 rounds alternating, m7.2's src/js
  vs this tree): m7.3's additions first cost +820 us per page (example.com navigate 1046 -> 1866 us, arena +131 KB,
  bytecode 18.6 -> 33.2 KB) [logs/181831-measure-prelude-m73.log]; the split [logs/*-measure-prelude-split.log] put
  ~520 us on the JS attribute-reflection table. It moved to C (js_dom.c reflected[]: one getter/setter pair by magic
  index, installed with the element prototype; URL attributes resolve through hooks.resolveUrl). Now
  [logs/182032-measure-prelude-m73.log]: 1069-1088 -> 1369-1380 us (+290 us), arena +64 KB, bytecode 30.1 KB. The rest
  is the DOM conveniences, events, fonts, dataset, crypto and performance code (net/intl load only when used).
  [logs/182046-host-tests.log]: 23 suites 0 failed 0 skipped.
- ASan+UBSan [logs/182130-host-tests-asan.log]: 21 C suites 0 failed, JsEngineTest/DomTest skipped (SANITIZE, by design;
  the one SEGV is error_log's deliberate crash child). Fuzz 4 x 60 s seed 17 under ASan+UBSan [logs/183028-fuzz.log]:
  crashes 0.
- m7.3 APK: snapshots/m7.2/browser-m7.2.apk kept. scripts/build.sh and check.sh name out/browser-m7.3.apk (versionCode
  12, 0.7.4-m7.3). Clean build [logs/183737-build-clean.log]: 3171156 B, sha256
  59f17f9cbf2fccb055a4dc4836b1122404dc042ff2e7933f8572daefab84feff; assets include net.js and intl.js. check.sh
  [logs/183913-check.log]: 18/0 (63 natives == exported). Download page notes-m7.3.html rendered and verified
  [logs/183926-download-page.log]: entry == APK == hash on page. NOT published. Not run on a device. Usage 98%.
- 18:40 w-d4d7de: #38 (Speedometer) handed out before the weekly reset; released unstarted per INBOX 23:32. Weekly usage 98%.
- 20:18 w-6d3e3f: #38 claimed; usage 99% weekly (<100% guard, INBOX 19:00 allows start). Phase 1 begins.
- 20:24 Mirror: scripts/fetch-speedometer.sh -> tests/fixtures/speedometer (gitignored, 343 files, 30.6 MB, commit 1386415b release/3.1, manifest reports/speedometer/mirror-manifest.txt) [logs/*-fetch-speedometer.log]. Baseline [logs/201954-host-tests-baseline.log]: 23 suites 0 failed (java 21.0.12.1).

## Milestone 8 (queue item #38, Speedometer 3.1)

- Phase 1 gap report: reports/speedometer/gap-report.md. Host probe of the runner + 20 workloads over a loopback
  server [logs/202103-speedometer-probe-workloads.log, logs/202207-speedometer-probe-workloads-xss.log], static scan
  scripts/speedometer-scan.py [logs/*-speedometer-scan.log]. First blocker: module scripts (src/c/dom.c:336 skips
  them; index.html's only script is main.mjs), then iframes (absent). 14 gaps G1-G14, ~26 d estimated (hypothesis).
  Finding (suspicion, no red test): NewsSite-Next SIGSEGVs the JVM at the default -Xss, clean at -Xss64m.
- Phase 2 [logs/202837-measure-js-speed.log, *-split.log, *-jitless.log]: tests/measure/js-speed/run.sh 5 (host, gcc -O2, node v24.22.0): QuickJS/V8 geomean 22.3x (Splay 4.9 .. DeltaBlue 79.5), TodoMVC-ES5 logic over a JS fake DOM 8.0x (6.4x without the fake DOMParser); QuickJS/V8-jitless 0.8-2.8x. Report reports/speedometer/js-speed.md, verdict NOTES.md 'Milestone 8 verdict'.
- 20:35 Phase 3 step 1 (G3+G4 small gaps, done before iframes because each is hours and the warmup suite needs them; iframe lifetime design written first, see gap report). Red [logs/203458-m8-small-gaps-red.log]: web_globals 139 passed 6 failed (speedometer_globals, on_handler_properties, dom_parser, event_constructors, element_click, element_from_point; tests/test_web_globals.c test_speedometer_gaps).
- Phase 3 step 1 green [logs/204225-host-tests.log]: 23 suites 0 failed 0 skipped (web_globals 145, java 21.0.12.1). Landed:
  element.click() (js_seam.c js_dom_element_click: tap activation minus focus, link navigation and the microtask checkpoint;
  per-element click-in-progress set, JsPage.clicking), on<event> handler properties as C accessors (js_dom.c install_handlers,
  74 types, HandlerSlot in js_page.h), document.elementFromPoint (js_web.c native_hit_test, layout_context shared with
  native_box), and in the prelude: UIEvent/MouseEvent/WheelEvent/PointerEvent/KeyboardEvent/InputEvent/FocusEvent/
  CompositionEvent (lazy), DOMParser text/html (lazy), NodeList/HTMLCollection/SVGElement/SVGGraphicsElement/SVGSVGElement
  globals, document.defaultView, alert/confirm/prompt (console, false, null).
- Prelude cost A/B (prelude_bench, host gcc -O2, median of 41, 3 rounds alternating) [logs/204218-measure-prelude-m8.log]:
  example.com navigate 1172-1185 -> 1349-1351 us (+170 us), page arena 524288 -> 589824 B (+64 KB); of that, the C
  handler accessors are +68 us (navigate without prelude 279 -> 348 us). First version with the handlers as prelude closures
  cost +700 us / +128 KB [logs/203927-measure-prelude-m8.log, -split.log, -split2.log]: moved to C, event classes and
  DOMParser made lazy.
- Probe after [logs/203823-speedometer-probe-after-small-gaps.log]: ES5, ES6-Webpack-CD, React-CD, React-Redux, Backbone,
  jQuery load with no error as top-level pages; Vue stops at createComment (G6); Perf-Dashboard's alert now says it needs
  Shadow DOM (G9).
- Phase 3 step 2, iframes C core (G2) + element.style: red = tests/test_js_frames.c does not compile against a8d0a37
  [logs/*-m8-frames-red.log]. Green [logs/205457-host-tests.log]: 24 suites 0 failed 0 skipped (js_frames 17, web_globals 147,
  js_dom 85). ASan+UBSan [logs/205608-host-tests-asan.log]: 22 C suites 0 failed; JsEngineTest/DomTest skipped (SANITIZE, by
  design); the one SEGV is error_log's deliberate crash child (test_error_log.c:140). Landed: frame JsPage per <iframe>
  (js_seam.c "frames": page_create(parent), frame_destroy releases every held JSValue + JS_FreeContext + JS_RunGC, then
  drops the frame arena; prune_frames only from tab-level calls), realm id in wrapper opaques (js_dom.c node_opaque; a node
  of another document is refused), EventState.realm (events built in one realm, dispatched in another), contentDocument/
  contentWindow, iframe src -> JsPageRequests.frame_navigations, js_tab_frame_navigate/_run_script/_dispatch_loaded,
  frame timers/rAF/requests through the tab calls, frame viewport = iframe's px width/height (default 300x150).
  element.style is now a CSSStyleDeclaration over the style attribute (exotic class: get/set/has; setProperty,
  getPropertyValue, removeProperty, cssText); test_js_dom display_other_value_shows now expects "block" (was the old
  display-only limitation). Frame churn (60 loads, 2000 objects + 200 nodes each): page arena 1769472 B after 10 loads and
  after 60 (bounded). Decision: only script-inserted iframes get frames (parsed ones still do not load; real sites'
  ad/embed iframes would cost a page load each).
- Phase 3 step 3, frame loads through the shell: JNI tabFrameNavigate/tabFrameRunScript/tabFrameDispatchLoaded, Requests
  carry frame loads (jni_bridge.c packing + JsEngine.takeRequests), Dom.loadFrame (fetch + parse + scripts, network thread),
  PageScripts.runInFrame, MainActivity.loadFrame (scriptFetchPool -> jsThread, stale loads released), SiteProbe loads
  frames synchronously (-Dprobe.steps). performance.now() at 5 us resolution (js_process_now_precise; red
  [logs/*-m8-now-red.log] web_globals 147/1). Green [logs/210930-host-tests.log]: 24 suites 0 failed 0 skipped.
- First workload run inside an iframe (tests/measure/speedometer-driver.html copied to the mirror as driver.html; a
  classic-script stand-in for the runner until G1) [logs/211036-speedometer-driver-es5.log]: TodoMVC-JavaScript-ES5
  completes all three steps: 100 items added, 100 completed, 0 left. Sync times on the host with the -O1 -g test library
  (not representative, not the phone): Adding100Items 106.4 ms, CompletingAllItems 68.7 ms, DeletingAllItems 43.8 ms.
  Forced layout reads 0 in SiteProbe (no layout metrics set on the host path; the app sets them).
- G14 resolved as a harness artifact (inference from code): the app's JS thread has a 16 MB stack
  (MainActivity.java:87); SiteProbe ran JS on the JVM main thread (1 MB default -Xss). Probes use -Xss64m.
- 21:12 APK build [logs/211100-build.log]: out/browser-m8.apk (versionCode 13, 0.8.0-m8, 3203924 B); m7.3 APK kept at snapshots/m7.3/. check.sh [logs/*-check.log]: 18 passed 0 failed (66 natives == exported). Not run on a device; not published.
- 21:13 STOP: usage guard, weekly all-models 100% (claude-usage, resets ~22:00). #38 marked blocked until the reset.
  Resume from here. Done: phase 1 (gap report), phase 2 (JS speed + verdict), phase 3 steps 1-3 (G3, G4, G2 core +
  shell plumbing, element.style, performance.now). Next, in order: G1 module scripts (src/c/dom.c:336 skips them;
  QuickJS JS_EVAL_TYPE_MODULE + a loader over the shell's fetch) so the real runner (index.html -> resources/main.mjs)
  starts; then run the real runner in SiteProbe and record per-workload completion; frame documents' <link> sheets
  are not loaded yet (Dom.loadFrame fetches scripts only; layout cost inside frames is unstyled until then); G5
  MessageChannel/postMessage; G6 Comment nodes (Vue stops at createComment); G7 <template>/TreeWalker; then G8/G9.
  Probe loop: python3 -m http.server 8031 --bind 127.0.0.1 in tests/fixtures/speedometer, cp
  tests/measure/speedometer-driver.html there as driver.html, java -Xss64m -Dprobe.steps=40 ... SiteProbe.
- 22:08 resume (#38, worker w-5339b5): read inbox up to 2026-10-19 22:08; claude-usage weekly all-models 0% (guard 95%).
- 22:12 G1 module scripts red [logs/221210-m8-modules-red.log]: html_tree 57/1 (scripts_in_order_module_last_nomodule_skipped),
  js_scripts 20/12 (test_modules + page.html's inline module now expected to run after the deferred scripts), js_frames 17/2
  (test_frame_module). API stubbed in src/c/js_seam.h (js_process_set_module_fetch, js_tab_run_module,
  js_tab_frame_run_module) so the red is assertions, not a compile error. Fixtures tests/fixtures/scripts/modules/.
- 22:23 G1 module scripts green [logs/222324-host-tests.log]: 24 suites 0 failed 0 skipped (java 21.0.12.1; js_scripts 32,
  js_frames 19, html_tree 58, JsEngineTest 51). ASan+UBSan [logs/*-host-tests-asan.log]: 22 C suites 0 failed; JsEngineTest/
  DomTest skipped (SANITIZE, by design); the one SEGV is error_log's deliberate crash child. Java red first
  [logs/*-m8-modules-java-red.log: JsEngineTest does not compile]. Landed: document_scripts packs modules (flags bit 1,
  always deferred, document order with defer scripts; nomodule skipped) src/c/dom.c walk_scripts; js_seam.c "ES modules":
  module_normalize (URL-like specifiers only, bare -> TypeError), module_load (sync fetch through
  js_process_set_module_fetch, fetch time added back to the budget, import.meta.url), page_run_module (compile resolves the
  graph, JS_EvalFunction, rejection reported as Uncaught); JNI processSetModuleLoader -> JsEngine.loadModule
  (moduleLoader, Page::fetchScript by default), tabRunModule/tabFrameRunModule; PageScripts module flag, inline module
  name = base URL + "#inline-module-N"; MainActivity and SiteProbe install the loader. Also: frames' window.parent/top/
  frameElement now point up the chain (were the frame's own global; js_seam.c install_frame).
- 22:34 Real runner on the host (index.html?startAutomatically&iterationCount=1&suites=<one>, SiteProbe, -O1 -g library, not
  phone numbers): tests/measure/speedometer-suites.sh, SiteProbe -Dprobe.eval/-Dprobe.evalEvery/-Dprobe.sleepMs
  [logs/223412-speedometer-runner-es5.log, logs/223451-speedometer-suites.log, logs/223505-speedometer-suites-all.log].
  Steps finished with no uncaught error (9/20): ES5 (254 ms), ES6-Webpack-CD (318), React-CD (626), React-Redux (847),
  Backbone (185), jQuery (4816 -- outlier, look at it), Preact-CD (61), Svelte-CD (42). Steps finished but errors:
  WebComponents (CSSStyleSheet, shadowRoot), Angular-CD (createComment), Vue (createComment), Lit-CD (createTreeWalker),
  CodeMirror (getSelection), TipTap (getSelection), Plot (createElementNS), Chartjs (getBoundingClientRect of null),
  Stockcharts (getContext). Never start (0/3, no error): NewsSite-Next, Perf-Dashboard; Nuxt 0/3 (createElementNS,
  createComment). "Finished" = the runner's step count; it does not check the workload did its work.
- 22:36 G5 MessageChannel/postMessage red [logs/223600-m8-messaging-red.log]: web_globals 148/5 (test_messaging).
- 22:41 G5 green [logs/223940-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 153, JsEngineTest 52). MessageEvent in
  the prelude's lazy event classes; window.postMessage (task via 0 ms timer, source = this window); MessageChannel/
  MessagePort in src/js/messaging.js, read on first use (native.module, PRELUDE_MODULES + js_test_util.h). Data passed by
  reference, not cloned (comment says so). Prelude cost A/B (prelude_bench gcc -O2, median of 41, 3 alternating rounds)
  [logs/224035-measure-prelude-messaging-split.log]: example.com navigate old 1491/1455/1464 us, new 1490/1493/1482 us
  (-2..+38 us; old's own round spread is 37 us, so under the noise floor); page arena 589824 B both. The first version with
  MessagePort inside prelude.js cost one more 64 KB arena chunk on the location+MutationObserver page
  [logs/223859-measure-prelude-messaging.log], hence the split.
- 22:43 Timer task budget 50 ms -> 5 s (NewsSite-Next's first React render ran in a setTimeout and was stopped at 50 ms:
  "[setTimeout 1 ran past the 50 ms timer budget and was stopped]" [logs/*-speedometer-next-debug.log]). Red
  [logs/224201-m8-timer-budget-red.log]: js_timers 29/1 (long_timer_task_completes). Green [logs/224233-host-tests.log]: 24
  suites 0 failed 0 skipped (js_timers 30). The stop mechanism tests now set a 50 ms budget themselves.
- 22:46 G6 Comment nodes. Red [logs/224447-m8-comments-red.log]: web_globals 153/3 (test_comments). Green
  [logs/224535-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 156). document.createComment (js_dom.c
  document_create_comment), comment_prototype (data/nodeValue, not instanceof Text; released in frame_destroy), Comment
  global; createHTMLDocument's createComment no longer returns a Text node.
- 22:55 G10 (no drawing) createElementNS. Red [logs/224758-m8-element-ns-red.log]: web_globals 156/4 (test_element_ns). Green
  [logs/225450-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 160). NODE_FLAG_SVG (dom.h): name kept as written,
  tagName not upper-cased, attribute names keep case (js_dom.c attribute_name_argument keep_case); localName and
  namespaceURI getters on every node; svg_prototype via native.tagPrototype('#svg'); prelude: SVGElement chain registered,
  getBBox/getComputedTextLength/getTotalLength/getScreenCTM answer zeros (SVG is not laid out or drawn), *AttributeNS
  methods drop the namespace.
- 23:00 NewsSite gaps. Red [logs/225637-m8-newssite-red.log]: web_globals 160/3 (test_newssite_gaps). Green
  [logs/225943-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 163). Object.prototype.toString tags DOM objects
  ("[object HTMLDivElement]"; Nuxt's Vue proxied untagged elements and every native getter then threw "not a DOM node" x92),
  element scrollTo/scroll/scrollBy/scrollIntoView no-ops with scrollTop/Left 0, isEqualNode/isSameNode.
  Prelude cost of this and G6/G10's prelude parts vs 5eb0f24 (prelude_bench gcc -O2, median of 41, 3 alternating rounds,
  example.com navigate): one Symbol.toStringTag per interface +107/+110/+117 us [logs/225810-measure-prelude-dom-gaps.log],
  of which the tags ~45 us [logs/225825-...-split.log]; a recorded name per interface +74/+75/+94 us
  [logs/225916-...-getter.log]; final (getter walks to the nearest own constructor, 10 recorded names) +35/+77/+42 us
  [logs/230005-measure-prelude-dom-gaps-walk.log]. Page arena unchanged (589824 B). Follow-up: the remaining ~40 us is
  JS-side defines (scroll no-ops, *NS, SVG stubs, isEqualNode); C function lists would cut it as in m7.3.
- 23:08 G11 without pixels: canvas 2D. Red [logs/230138-m8-canvas-red.log]: web_globals 163/4 (test_canvas). Green
  [logs/230645-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 167, JsEngineTest 53). src/js/canvas.js (lazy
  module): drawing state + save/restore, transforms, line dash, measureText through native.measureText
  (layout_measure_text, the layout font table; 0.5 em per code point before the shell sets metrics); paths/fills/text/
  images dropped, getImageData zeros, toDataURL a blank PNG. Prelude keeps one getContext define; width/height (300x150),
  toDataURL, toBlob are installed on first getContext. Prelude A/B vs HEAD (example.com navigate, median of 41, 3 rounds)
  [logs/230707-measure-prelude-canvas-lazy.log]: 1559/1561/1564 -> 1573/1585/1566 us (+2..+24 us); page arena 589824 ->
  655360 B reserved (one more 64 KB chunk; the eager version did the same [logs/230622-measure-prelude-canvas.log], so the
  page sat just under a chunk boundary and this milestone's prelude growth crossed it).
- 23:10 G13 ResizeObserver + block boxes. Red [logs/230759-m8-resize-red.log]: web_globals 167/5 (test_resize_observer).
  First green attempt showed native.box gave a div the box of its first text run (width 8 for a 200 px div): the
  layout_find_box contract was "first line item". Now a block's own border box wins (layout.c, block end overwrites the
  line item; layout.h comment updated), which also fixes getBoundingClientRect/offsetWidth/clientWidth of blocks (the
  runner's page.layout() reads body.getBoundingClientRect()). Green [logs/230932-host-tests.log]: 24 suites 0 failed 0
  skipped (web_globals 172). ResizeObserver in observers.js, checked in the frame hook after IntersectionObserver.
- 23:23 All 20 again [logs/231239-speedometer-suites-all-2.log]: 14/20 finish with no uncaught error (adds Vue, Angular-CD,
  News-Next, News-Nuxt, Plot, Chartjs since 22:34). Left: WebComponents (CSSStyleSheet, shadow DOM), Lit-CD
  (createTreeWalker, then custom elements/shadow), CodeMirror + TipTap (getSelection), Stockcharts (crosshair cursor
  element missing after Render), Perf-Dashboard (never starts: needs custom elements + shadow DOM). jQuery 4713 ms stays an
  outlier (host -O1 -g).
- 23:33 G7 <template> content, importNode/adoptNode, TreeWalker/NodeIterator/NodeFilter. Red against HEAD sources (src
  stashed) [logs/232143-m8-templates-red.log]: html_tree 58/1 (template_in_head_keeps_content: the tree builder spilled a
  head <template>'s content into an implied body), web_globals 172/4. Green [logs/232716-host-tests.log]: 24 suites 0
  failed 0 skipped (html_tree 59, web_globals 176, JsEngineTest 54). Landed: html_tree.c no implied body inside an open
  template; dom.c document_next_queryable (querySelector*/getElementById skip template insides); prelude template.content
  (children moved into a fragment on read; innerHTML get/set through content), importNode = cloneNode, adoptNode =
  detach; src/js/traversal.js (lazy). Prelude A/B vs HEAD [logs/233311-measure-prelude-templates.log]: 1707/1582/1597 ->
  1630/1623/1618 us (round 1 old is an outlier; rounds 2-3 +21..+41 us); arena 655360 B both.
- 23:37 EventTarget + CSSStyleSheet objects. Red [logs/233604-m8-event-target-red.log]: web_globals 176/2. Green
  [logs/233720-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 178, JsEngineTest 56). src/js/eventtarget.js
  (constructible, puts its prototype under Node.prototype and the window), src/js/stylesheets.js (text split into rules,
  replaceSync/replace/insertRule/deleteRule; not applied to anything yet), document.adoptedStyleSheets stored.
  JS_MODULE_LIMIT 8 -> 16 (9 modules now). Prelude cost measured with the shadow DOM batch (next).
- 23:50 G9 shadow DOM core. Red [logs/233952-m8-shadow-red.log]: web_globals 178/5 (test_shadow_dom). Green
  [logs/234859-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 183). ASan+UBSan [logs/234950-host-tests-asan.log]:
  22 C suites 0 failed (JsEngineTest/DomTest skipped by design; the SEGV is error_log's crash child). Landed: dom.h
  NODE_FLAG_SHADOW_ROOT/CLOSED/HOST, shadow root = fragment node with host index in data_offset, Document.shadow_hosts/
  shadow_roots (dom.c document_attach_shadow, _shadow_root, _shadow_host, _composed_parent, _is_connected,
  _composed_first_child, _next_composed); attachShadow/shadowRoot/host/mode/getRootNode/ShadowRoot.innerHTML (js_dom.c),
  isConnected through hosts, events: composed flag (browser events composed), path crosses root->host only when composed,
  listeners outside see the host as target, target cleared after a shadow dispatch; style_compute walks the composed tree
  (inheritance from the host), layout lays out a host's shadow children instead of its light children (no slots yet).
  Not yet: shadow-scoped style sheets (document rules still match inside shadow trees; shadow <style>/adopted sheets
  ignored), slots, custom elements.
- 00:03 G8 custom elements. Red [logs/235937-m8-custom-elements-red.log]: web_globals 183/7 (test_custom_elements). Green
  [logs/000301-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 190, JsEngineTest 57). src/js/customelements.js
  (lazy): define/get/getName/whenDefined/upgrade; HTMLElement constructible as super() (prelude); upgrades at define
  (document + shadow trees), on createElement and cloneNode (wrapped once the module loads), and for parser-made nodes via
  the mutation hook; connected/disconnected/attributeChanged run synchronously from the hook, which C now calls while
  page->custom_reactions is set (observer_count = MutationObservers + custom_reactions; native.customReactions,
  native.shadowRoot for closed roots). Template content is inert (no upgrades inside templates or their content fragments).
- 00:06 Unhandled promise rejections are reported ("Uncaught (in promise) ...", QuickJS rejection tracker, js_seam.c
  track_rejection/report_unhandled_rejections at the end of each job run; frames too) -- Lit's update loop was failing
  silently on a missing element.hasAttributes, now added (js_dom.c). Red [logs/000506-m8-rejections-red.log]: js_seam 41/2,
  web_globals 190/1. Green [logs/000600-host-tests.log]: 24 suites 0 failed 0 skipped (js_seam 43, web_globals 191).
- 00:10 Blob/File/TextEncoder/TextDecoder (src/js/blob.js, lazy) + URL.createObjectURL/revokeObjectURL: the runner's results
  page builds download links from Blobs; with rejections now reported this showed up on every finished run. Custom element
  names are queried 16 per selector list (Perf-Dashboard's 31 definitions hit the selector engine's 16-complex cap:
  "unsupported selector" [logs/*-perfdash-debug.log]; the chunking landed before its test ran, so that probe log is its red).
  Red [logs/000810-m8-blob-red.log]: web_globals 192/2. Green [logs/000953-host-tests.log]: 24 suites 0 failed 0 skipped
  (web_globals 194, JsEngineTest 58).
- 00:20 All 20 [logs/001022-speedometer-suites-all-3.log]: 16/20 finish with no uncaught error (adds WebComponents 81 ms and
  Lit-CD 92 ms -- both with shadow-tree styles not applied yet, so their layout is cheaper than it should be). Left:
  CodeMirror, TipTap (getSelection/contenteditable), Stockcharts (crosshair cursor element missing after Render),
  Perf-Dashboard (never starts, no error). Host -O1 -g totals, not phone numbers.
- 00:14 fetch/XHR from frames: requests were queued on the frame's JsPage and never taken (js_tab_take_net_requests read the
  top page only). Now ids come from the top page's counter, take walks the frames, and js_tab_net_done routes the answer
  to the asking realm (js_web.c NetRoute table in the top page). SiteProbe now answers fetch/XHR (synchronously). Red
  [logs/001304-m8-frame-fetch-red.log]: js_frames 19/2 (test_frame_fetch). Green [logs/001344-host-tests.log]: 24 suites 0
  failed 0 skipped (js_frames 21).
- 00:16 element.attributes (snapshot NamedNodeMap-like list; Perf-Dashboard copies attributes when it upgrades its own
  components). Red [logs/001526-m8-attributes-red.log]: web_globals 194/1. Green [logs/001558-host-tests.log]: 24 suites 0
  failed 0 skipped (web_globals 195).
- 00:17 Node.replaceChild was missing (prelude, insertBefore + removeChild). Red [logs/001637-m8-replace-child-red.log]:
  web_globals 195/1. Green [logs/001708-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 196).
- 00:20 SiteProbe now lays out like the app (tabLayout after navigate and whenever the DOM is dirty); before this every probe
  ran with no layout metrics, so getBoundingClientRect/clientWidth answered 0 and forced layouts cost nothing -- earlier host
  totals exclude layout. getComputedStyle width/height return the used size in px (content box; border box under
  box-sizing: border-box) instead of "auto" (react-stockcharts' fitWidth parsed NaN and never drew). Red
  [logs/001928-m8-computed-width-red.log]: web_globals 196/1. Green [logs/002011-host-tests.log]: 24 suites 0 failed 0
  skipped (web_globals 197).
- 00:23 clientLeft/clientTop (border widths; d3's mouse position subtracts them), and getComputedStyle now answers
  border-*-width and box-sizing (style.c style_value_text; the width/height used-size code read "" for both). Red
  [logs/002121-m8-client-left-red.log]: web_globals 197/1. Green [logs/002230-host-tests.log]: 24 suites 0 failed 0 skipped
  (web_globals 198).
- 00:25 Stockcharts clean after clientLeft [logs/*-speedometer-suites-stockcharts.log]: 18/20 finish with no uncaught error on
  the host (Perf-Dashboard needed fetch from frames, element.attributes and replaceChild; Stockcharts getComputedStyle width
  and clientLeft). Left: CodeMirror, TipTap (contenteditable + Selection/Range, G12).
- 00:25 APK m8.1 [logs/002426-build.log]: out/browser-m8.1.apk (versionCode 14, 0.8.1-m8.1, 3269916 B, sha256
  f536a135f7bbdfd3fd681826f887f25b5099754964990e5a4393631376d6c61e); m8 APK kept at snapshots/m8/. check.sh
  [logs/002506-check.log]: 18 passed 0 failed (69 natives == exported). Download page rendered as m8.1
  (download-page/notes-m8.1.html) and verified [logs/002528-download-page.log]; not published. Not run on a device.
- 00:29 G12 part 1: Range + Selection (src/js/selection.js, lazy): boundary points, compare*, toString, insertNode/
  deleteContents/extract/clone/surround, approximate geometry (element boxes; one-line text extents measured with the font
  table), Selection with anchor/focus/direction and coalesced selectionchange, getSelection on window/document,
  caretRangeFromPoint (element start), Node.compareDocumentPosition + DOCUMENT_POSITION_*. Ranges are not live (documented).
  Red [logs/002630-m8-selection-red.log]: web_globals 198/8. Green [logs/002923-host-tests.log]: 24 suites 0 failed 0
  skipped (web_globals 206, JsEngineTest 59). Two expectations in the red test were mine and wrong (toString length 13 not
  14; caretRangeFromPoint needs a viewport), fixed in the test.
- 00:33 Editors: TipTap clean after Range/Selection; CodeMirror needed document.hasFocus, get/remove/setAttributeNode and
  Element.getClientRects (red/green logs: 003009/003040, 003116/003148, 003224/003258). Green
  [logs/003258-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 209). All 20 workloads now finish with no
  uncaught error when run one at a time on the host.
- 00:40 First full Speedometer 3.1 run on the host (all 20 workloads, iterationCount=1, one SiteProbe process, -O1 -g test
  library, no author stylesheets in frames or page, 412 px layout) [logs/003338-speedometer-full-run.log]: finished 58/58
  steps, no uncaught error, total 12166.5 ms, geomean 331.30 ms, score 3.018. Not a phone number and not comparable to
  Chrome's 24.91 on the phone; it says the whole runner completes.
- 00:35 Frames get their linked stylesheets: Dom.loadFrame fetches them (Dom.applyStylesheets, Page.fetchStylesheets) and
  hands each to the not-yet-owned document (new JNI Dom.setLinkSheet -> style_set_link_sheet). Before this every workload
  ran unstyled in its frame, on the phone too. SiteProbe applies the page's sheets as well (-Dprobe.css=false for the old
  behaviour). Red against HEAD sources [logs/003507-m8-frame-sheets-red.log]: DomTest does not compile (no setLinkSheet).
  Green [logs/003437-host-tests.log]: 24 suites 0 failed 0 skipped (DomTest 19).
- 00:58 All 20 one at a time with author stylesheets (page and frames) and layout like the app
  [logs/003635-speedometer-suites-all-css.log]: 20/20 finish, no uncaught error. Host -O1 -g totals (ms, one iteration):
  ES5 262, ES6-CD 1062, WebComponents 94, React-CD 1363, React-Redux 847, Backbone 184, Angular-CD 759, Vue 200,
  jQuery 1680, Preact-CD 774, Svelte-CD 756, Lit-CD 835, News-Next 1012, News-Nuxt 1542, CodeMirror 590, TipTap 651,
  Plot 336, Chartjs 475, Stockcharts 893, Perf-Dashboard 600. Complex-DOM workloads grew 4-18x once their CSS applied:
  style and layout, not JS, dominate them here (inference from the before/after; not profiled yet).
- 00:56 G9 part 2: shadow-tree styles. Red against HEAD sources [logs/003838-m8-shadow-styles-red.log]: web_globals 209/3
  (test_shadow_styles). Green [logs/004053-host-tests.log]: 24 suites 0 failed 0 skipped (web_globals 212). ASan+UBSan
  [logs/004612-host-tests-asan.log]: C suites 0 failed (SEGV = error_log's crash child). Landed: CssRule.sheet_id (0 =
  document sheets, else a constructed sheet's id; CSS_SHEET_DEAD after replaceSync), style_define_sheet/style_adopt_sheets
  (style.c AdoptedList per tree scope, 16 sheets max), consider() gates rules by the element's tree scope (document rules
  stay out of shadow trees; a root's adopted sheets style its tree and its host through :host), selector :host and
  :host(list) (selector.c SELECTOR_HOST, match_parent steps from a tree's top to its host), ShadowRoot.adoptedStyleSheets
  (C accessor -> prelude hook), document.adoptedStyleSheets applied. Not yet: <style> elements inside shadow trees,
  <slot>. Prelude A/B vs 5dac5b2 (everything since the shadow DOM core) [logs/005524-measure-prelude-components.log]:
  example.com navigate 1756/1743/1748 -> 1713/1739/1730 us (within noise; this run's machine was slower than earlier
  runs), prelude bytecode 38833 -> 43900 B, page arena 655360 -> 720896 B reserved (one more 64 KB chunk).
- 01:05 Where the time goes (tests/measure/profile/phases.sh: -O2 build with -DBROWSER_TIMING counters in style_compute and
  layout passes, src/c/timing.h; a SIGPROF/CPU-timer sampler did not work inside the JVM, which replaces the handler)
  [logs/*-phases-five.log]: React-CD total 1374 ms, style 703 ms in 11 runs (64 ms each = a full restyle of the ~6000-element
  complex DOM per change), layout 11 ms; Preact-CD 772 ms, JS sync only 22 ms, style 698 ms; ES5 266 ms, style 11 ms;
  News-Next 1006 ms, style 416 ms in 158 runs + layout 378 ms in 163 passes (forced layouts from page.layout());
  CodeMirror 590 ms, layout 415 ms in 369 passes. Counters cover the whole process, so they bound style/layout from above.
- 01:20 Incremental restyle: style_invalidate_node (dom.c, form.c, js_dom.c call it with the changed node; style_invalidate
  still means everything) records changed nodes; style_compute redoes only their composed subtrees (later siblings too when
  a + or ~ rule exists; full when a :has() rule exists, >256 changed nodes, rules or environment changed). style.c:
  plan_restyle (marks), style_subtree (shared walker; ancestor filter rebuilt above each root), old unique styles kept and
  new ones appended (full restyle once garbage outnumbers elements), old pseudo styles kept for unmarked elements.
  Red against HEAD sources [logs/011536-m8-incremental-style-red.log]: test_style does not compile (style_last_restyled).
  Green [logs/012011-host-tests.log]: 24 suites 0 failed 0 skipped (style 77: partial == full after 60 random mutation
  rounds with descendant/structural/pseudo rules and with sibling rules; one class change in a 400-item list restyles
  <= 4 of 800+ elements).
- 01:57 Box cache: one layout pass answers every geometry question (native.box: getBoundingClientRect, offset*, client*,
  getClientRects) until Document.layout_generation changes (bumped by style_invalidate*, image installs) or the width/fonts
  do (layout.c layout_all_boxes records every node like layout_find_box; js_page.h box_cache*). Red
  [logs/012722-m8-box-cache-red.log]: "150 passes for 150 questions". Green [logs/015632-host-tests.log]: 24 suites 0
  failed 0 skipped (web_globals 216, style 77). ASan+UBSan [logs/014733-host-tests-asan.log]: C suites 0 failed (SEGV =
  error_log's crash child); its first run caught a bug in my own new test (string and length from two random draws),
  fixed in the test. layout_pass_count() added for tests.
- 02:09 Restyle follow-ups: nodes in no tree are not recorded as dirty (building 100 items overflowed the list), a NONE
  parent is ignored (was "full"), limit 1024; timing build counts why a restyle was full. Frames are styled before their
  load event (js_seam.c js_tab_frame_dispatch_loaded -> layout_compute_styles; new js_tab_frame_document): the runner
  starts timing after that event and step 1 paid for the whole workload page's first style. Red
  [logs/020526-m8-frame-style-red.log]: js_frames 21/1. Green [logs/020938-host-tests.log]: 24 suites 0 failed 0 skipped
  (js_frames 22).
- 02:12 All 20 after restyle/box cache/frame styling [logs/021036-speedometer-suites-all-fast.log]: 20/20 clean. Totals (ms, -O1 -g host, the VM was busier this
  run: ES5 353 vs 262 before with no relevant change): ES5 353, ES6-CD 441 (was 1062), WebComponents 150, React-CD 1132
  (1363), React-Redux 1073, Backbone 276, Angular-CD 391 (759), Vue 244, jQuery 1963, Preact-CD 121 (774), Svelte-CD 80
  (756), Lit-CD 411 (835), News-Next 744 (1012), News-Nuxt 1089 (1542), CodeMirror 341 (590), TipTap 462 (651), Plot 418,
  Chartjs 522, Stockcharts 1131, Perf-Dashboard 633.
- 02:15 APK m8.2 from clean [logs/021208-build.log]: out/browser-m8.2.apk (versionCode 15, 0.8.2-m8.2, 3282269 B, sha256
  6f2578e0faa8a587074d760d6b5d486823e5ce57767fa191af0597e67daf2396); m8.1 kept at snapshots/m8.1/. check.sh
  [logs/021423-check.log]: 18 passed 0 failed. Download page m8.2 (download-page/notes-m8.2.html) rendered and verified
  [logs/021435-download-page.log]; not published. Not run on a device. NOTES.md "Milestone 8 verdict" updated.
- 02:35 Phase split of the slowest four [logs/021503-phases-slowest.log]: jQuery 2017 ms (style 47, layout 1: JS/DOM-call bound), React-Redux 1155
  (style 5, layout 1: JS bound), Stockcharts 993 (style 12, layout 1: JS bound), Nuxt 1089 (layout 414 ms in 161 forced
  passes of 2.6 ms between clicks, style 151).
- 02:36 Hand-off (item #38 recorded done; the owner runs m8.2 on the phone). Next, by expected gain: (1) phone numbers
  from the owner's m8.2 run decide everything below; (2) split JS time into QuickJS execution vs DOM bindings for the
  JS-bound four (jQuery, React-Redux, Stockcharts) -- a counter around the C bindings in the timing build; (3) incremental
  or cheaper layout for forced layouts between DOM changes (Nuxt 414 ms, Next ~360 ms); (4) prelude per-page bytes
  (bytecode 43.9 KB, arena chunk crossings measured above): move rarely used DOM methods to lazily installed modules;
  (5) <style> inside shadow roots, <slot>; (6) drawing canvas/SVG (Charts, Stockcharts look blank); (7) module graph
  prefetch on the network thread (imports are fetched one by one on the JS thread).

## Milestone 8.3 (queue item #41, worker w-a25ea1; Speedometer on the phone)

- 02:22 Start. Read inbox up to 2026-10-19 22:08. Usage guard: weekly all-models 8% (< 95%). Owner's m8.2 screenshots:
  reports/phone/speedometer-m8.2-landing.jpg, -after-start.jpg.
- 02:24 Host repro tool: tests/speedometer-phone.sh (mirrored runner on loopback, SiteProbe at 412 px with the app's
  layout path and the phone's Roboto metrics; -Dprobe.pngSteps draws the layout via Screenshot.draw, -Dprobe.tapStep taps
  an element's laid-out centre through JsEngine.click). Baseline [logs/022239-host-tests-baseline.log]: 24 suites 0 failed
  0 skipped. tests/fixtures/speedometer/index.html and resources/main.css are byte-identical to the live 3.1 site
  (curl, 02:23).
- 02:25 Repro of the landing page [logs/022501-m83-repro-landing.log, out/phone/speedometer-310.png]: same picture as the
  phone. Findings (facts): #home is left -215 top 390 width 842 at 412 px (main.css: section width 800px, left:50%,
  margin-left -421, top:50%, margin-top calc(var(--viewport-height) / -2 - 21px)); margin-top was dropped (y = 50% of
  780 exactly); body background rgb(46,51,55) painted 0 px (body has only absolute children) while text is
  rgb(235,235,235): that is the "faded grey", not an animation (main.css has no @keyframes; one transition, in the
  details view). No SVG on the landing page: the logo is resources/logo.png (75x406, vertical), at left:-70px of the
  section, so off-screen at any width under ~930 px. The page asks for <meta name=viewport content="width=850">.
  Tap at step 312 (~5 s) on the host hit the button and started the run (click outcome 1, section "running").
- 02:29 Negative margins + canvas background. Red [logs/022806-m83-layout-red.log]: layout 119/5. Fix: layout.c
  collapse_margin keeps positive and negative parts (pending_negative), canvas_background() paints the root's (else
  body's) background over max(viewport, page) as the first item, not counted in the page extent. Green
  [logs/022856-m83-layout-green.log] layout 124/0; all suites [logs/022909-host-tests.log]: 24 suites 0 failed 0 skipped
  (layout 124). openjdk version "21.0.12.1" 2026-08-18 LTS.
- 02:42 <meta name=viewport content=width=N> (owner item 1). dom.c document_viewport_width (width=N >= 200 px, else 0 =
  device width; pages without the meta keep the device width, no 980 px fallback: decision, no pinch zoom to undo it),
  JNI Dom.viewportWidth -> Page.viewportWidth -> Tab.pageWidth; PageView.setPageWidth zooms the drawing to
  412/850 = 0.485 (every CSS<->device conversion in PageView goes through `scale` = density x zoom: taps, scroll,
  reveal, drawing), so layoutWidth()/innerWidth answer 850 and innerHeight 780/0.485. The overflowing box at 412 px was
  section#home (width 800px + 2x15 padding + 2x6 border, left:50% margin-left:-421px -> x -215..627); at 850 it is
  x 4..846. Red: the function did not exist (test_layout meta_viewport_width x6, DomTest meta_viewport_width_across_jni
  added with it). Green [logs/023337-host-tests.log]: 24 suites 0 failed 0 skipped (layout 130, DomTest 21). Repro
  [logs/024036-m83-repro-viewport.log, out/phone/speedometer-10.png]: whole section on screen, dark background, light
  text, tap at ~5 s starts the run. App sources compile against android-36 (javac --release 11). SiteProbe and
  Screenshot.draw follow the page width (speedometer-suites.sh now lays out at 850, as the phone will).
- 02:50 Owner item 5 (Start Test untappable after ~5 s). Not reproducible on the host as a plain timer/frame delay (tap at
  step 312 works, logs/024036). Mechanism found from the screenshot + code (inference, not seen on the device): the
  phone's landing list has the section top at ~278 CSS px = half of ~556, the page view's height with the keyboard up
  (the owner had just typed the URL). The layout viewport height is process-global (layout.c viewport_height) and was
  only updated in MainActivity.onPageScrolled, which runs on scroll or a new display list, never on a size change. When
  the module graph finished (~5 s of sequential fetches on the JS thread) the new list triggered onPageScrolled ->
  setLayoutViewport(~770) without a re-layout: the screen kept the 556 list while every hit test laid out at 770, so
  the centred button moved ~107 px away from where it was drawn. Red [logs/024303-m83-tap-red.log]: js_events 37/4
  (test_tap_after_viewport_change: tap at the shown button hits nothing; take_dirty 0). Fix: JsTab remembers the height
  its shown list was laid out with (js_tab_set_layout); js_tab_take_dirty reports the list stale when the height moved;
  js_tab_click hit-tests at the shown height; PageView.onSizeChanged reports height changes (scrollListener ->
  onPageScrolled). Green [logs/024341-m83-tap-green.log] js_events 41/0; all [logs/024355-host-tests.log]: 24 suites 0
  failed 0 skipped.
- 03:06 Owner item 4 (running view blank but a grey bar). Facts from the host render before the fix
  [logs/024804-m83-repro-running.log, out/phone/speedometer-150.png]: the UA sheet made every <iframe> display:none
  (layout never placed the test frame), and <progress> was an unknown inline element (value/max were JS expandos, so
  only the author's track background showed: the grey bar). Red [logs/025053-m83-frame-paint-red.log]: js_frames 23/3
  (test_frame_painted); [logs/025401-m83-progress-red.log]: layout 131/2, web_globals 216/3. Landed: iframe is an
  atomic inline-block (CSS px size, else 300x150), layout.c paint_frame lays the frame document out at the iframe
  width through a resolver the JS seam registers (Document.script_page -> js_dom_frame_of) and copies its TEXT/RECT/
  CLIP items into the parent list moved to the box and clipped to it, over the iframe's background (links, images
  and fixed layers of the frame are dropped, see the comment there); translate() applies to atomic positioned boxes
  (the runner centres its frame with translate(-50%,-50%)) and the page extent follows the moved box; TAG_PROGRESS
  with HTMLProgressElement value/max/position reflecting attributes and the value part painted in the element's
  color (no ::-webkit-progress-value in this cascade; Speedometer sets both to its foreground). Green
  [logs/025519-m83-progress-green.log, logs/030338-m83-frame-width.log]; all [logs/030402-host-tests.log]: 24 suites 0
  failed 0 skipped (layout 133, js_frames 27, web_globals 219). The page-width check
  (translated_frame_does_not_widen_page) was added together with its fix, not run red on its own. Render:
  out/phone/speedometer-60.png (Backbone, progress 15/580), -90.png (jQuery 26/580). Visible leftovers: inline-SVG
  <style> text shows inside jQuery's buttons (button labels take all descendant text), icons/SVG not drawn.
- 03:22 Results screen reachable, readable, exportable (brief: "make sure the results screen is reachable ... add an
  Export results path"). Host run ES5 only, iterationCount=1 [logs/030731-m83-repro-results.log]: summary shows
  score 5.131 (out/phone/speedometer-290.png). Found and fixed, red first each:
  (a) the Details link is <a href="#details">: C returned it to the shell, which drops "#..." links, so the details
  view was unreachable [logs/031109: click outcome 2 href #details, section stays summary]. Red
  [logs/030955-m83-fragment-red.log] js_events 42/3. Fix: js_tab_click runs location.assign for fragment links;
  the prelude queues hashchange (oldURL/newURL) on same-document navigation; MainActivity back/forward between
  entries of one document that differ only in the fragment uses location.replace instead of a load (Android-only
  code: compiled, not run). Green [logs/031016-m83-fragment-green.log] js_events 45/0.
  (b) section#details uses --viewport-width: max(800px, 80vw): min()/max() took their first argument at parse
  time, but inside calc() they failed the whole value, so the section lost its centring margins. Red
  [logs/031352-m83-minmax-red.log] style 77/3; fix: calc_primary evaluates min/max/clamp when every argument is
  absolute (first/preferred argument when a percentage is involved, as before); green
  [logs/031405-m83-minmax-green.log] style 80/0.
  (c) the gauge needle (absolute, 400 px, rotate(-70deg) unsupported) escaped its overflow:hidden absolute window:
  positioned boxes that clip now clip their absolute descendants (PositionedBox.clips). Red
  [logs/030816-m83-clip-red.log] layout 133/1, green [logs/030909-m83-clip-green.log] 134/0. The window's height
  from top+bottom is not computed (absolute boxes are content-sized), so the needle is hidden rather than drawn
  short; noted in the test.
  (d) Export: the page's own Download JSON/CSV are <a download href=blob:...>. The prelude's window click
  listener hands blob bytes/type/name to native.download -> JsPageRequests.download_* -> JNI requests packing ->
  MainActivity.saveDownload (cache/exports, share sheet through LogProvider, which now types .json/.csv). Red
  [logs/031811-m83-download-red.log]: does not compile (no download fields); green
  [logs/031852-m83-download-green.log] web_globals 223/0 (my first expectation said 11 bytes for a 13-byte
  string; fixed in the test). Copy JSON/CSV use navigator.clipboard, kept absent on purpose (INBOX 19:00).
  End to end through JNI on the host [logs/032135-m83-repro-download.log]: details -> Download JSON 5273 bytes
  application/json, Download CSV 886 bytes text/csv, contents are the runner's results.
  All suites [logs/031950-host-tests.log]: 24 suites 0 failed 0 skipped. Details render:
  out/phone/speedometer-210.png (score table readable; per-test names cut by the legend's rtl ellipsis cell,
  `direction: rtl` is not supported - the CSV/JSON carry the full names).
- 03:24 All 20 workloads one at a time at the phone's 850 px layout with frames painted
  [logs/032233-speedometer-suites-m83.log]: 20/20 finish, no uncaught error. SiteProbe now prints the shell's
  display-list layouts per run: 5-7 per workload, 3-29 ms total (-O1 -g host, load average ~5 on 2 cores: direction
  only; this is the frame-painting cost the phone adds, not measured there).
- 03:27 APK m8.3 from clean [logs/032416-build.log]: out/browser-m8.3.apk (versionCode 16, 0.8.3-m8.3, 3306845 B,
  sha256 679656b272b0a126b10cd3efdd60f3d31a52a0237dc26252db2e4d2cba462b61); m8.2 kept at snapshots/m8.2/. check.sh
  [logs/032633-check.log]: 18 passed 0 failed (71 JNI exports == natives). Download page m8.3
  (download-page/notes-m8.3.html) rendered and verified [logs/032653-download-page.log]: OK, zip member sha256
  matches, no network calls. Not published (the coordinator asks the publishing session). Not run on a device.
  Read inbox up to 2026-10-19 22:08 (no newer entries).

## Milestone 9 (queue item #42, worker w-a25ea1; html5lib-tests conformance)

- 03:29 Start. Read inbox up to 2026-10-19 22:08.
- 03:33 Vendored html5lib-tests at 9329e64 (a72de1d; HEAD c777c408 no longer has tree-construction/, it moved to WPT
  on 2026-06-26: VENDORED.txt). Harnesses: tests/html5lib_tool.c (C: tokenize / tree dump, length-prefixed cases on
  stdin) + tests/html5lib.py (JSON/.dat, comparison, known-failure lists tests/html5lib-known/{tokenizer,tree}.txt,
  --update, --report). html_tokenizer.h gains `standalone` (tests run the tokenizer without the tree builder's
  RCDATA/RAWTEXT switch). Parse errors are not compared (not tracked). Baseline
  [reports/conformance/html5lib-baseline.md]: tokenizer 3917 passed 3059 failed 60 skipped (56.1 %; namedEntities
  alone 2196 failures), tree 926 passed 839 failed 27 skipped (52.5 %). Both suites in tests/run.sh; all
  [logs/033202-host-tests.log]: 26 suites 0 failed (24 earlier suites 0 failed 0 skipped; html5lib suites 0
  regressions).
- 03:34 Parse-time baseline before any parser change (tests/measure/parse.sh, gcc 14 -O2, median of 21, load ~4.4 on 2
  cores) [logs/033350-measure-parse-baseline.log]: wikipedia 330 KB 9312.9 us (4377 nodes), github 573 KB 13456.8 us
  (2254), google-home 221 KB 4157.5 us (407), google-search 93 KB 1566.0 us (31), hackernews 35 KB 937.7 us (1307).
- 03:37 Named character references: the full spec table (2231 keys) generated from the vendored namedEntities.test
  (scripts/gen-entities.py -> src/c/html_entities.h; no extra download), longest-key match by binary search per
  length (html_tokenizer.c html_decode_reference). Red: 2196 namedEntities cases + others in
  tests/html5lib-known/tokenizer.txt at ebf1c4c. Now tokenizer 6121 passed 855 failed 60 skipped (87.7 %, was
  56.1 %), tree 949/816/27 (53.8 %, was 52.5 %); known lists rewritten. All [logs/033525-host-tests.log]: 24 suites
  0 failed 0 skipped + html5lib 0 regressions. Parse time [logs/033614-measure-parse-entities.log]: wikipedia 9093.8
  us, github 12448.3, google-home 3875.8, google-search 1566.3, hackernews 901.7 (all within noise of the baseline
  or below).
- 03:44 Tokenizer to the spec's states where it differed: DOCTYPE (name, public/system identifiers, force-quirks;
  Token gains public/system offsets, has_*, force_quirks), comment states (start/dash, nested "<!--", "--!>",
  EOF), script data with the escape / double-escape states (TOKENIZER_SCRIPT_DATA; "<!--<script></script>-->"
  inside a script no longer ends it), NUL passed through in the data state (tree builder drops it), "</" and
  "</title" at EOF are text, no end tag is appropriate without a start tag, "<![CDATA[" when the builder allows it
  (cdata_allowed; foreign content, used once the builder is rewritten). Plain runs are copied in one go. Red: the 855
  tokenizer cases in tests/html5lib-known/tokenizer.txt at db4a539. Now tokenizer 6976 passed 0 failed 60 skipped
  (100 % of the compared cases; parse errors not compared), tree 1018/747/27 (57.7 %). Two old tests changed with
  the spec: test_html_tokenizer nul_kept_in_data_state (was U+FFFD), test_js_scripts empty_src_and_blank_skipped
  passed length 54 for a 55-byte string (the cut "</script" at EOF is text now). All [logs/034328-host-tests.log]:
  24 suites 0 failed 0 skipped + html5lib 0 regressions. Parse time [logs/034135-measure-parse-tokenizer.log]:
  wikipedia 9312.9 -> 7999.1 us, github 13456.8 -> 11393.3, google-home 4157.5 -> 2285.9, google-search 1566.0 ->
  284.7 (script text copied in runs), hackernews 937.7 -> 869.2.
- 04:15 Tree builder rewritten to the spec (src/c/html_tree.c, old one at snapshots/html_tree-m8.3.c): insertion
  modes, open-element stack with the five scopes, active formatting elements + Noah's ark + reconstruction, adoption
  agency, foster parenting, implied tbody/tr/colgroup/head/body, template contents and template modes, frameset,
  foreign content (svg/math names and attributes, integration points, breakout tags, CDATA via the tokenizer hook),
  quirks mode from the DOCTYPE (Document.quirks_mode; identifiers kept as publicId/systemId attributes of the doctype
  node), fragment parsing with a context element (html_parse_fragment; innerHTML now uses it instead of the
  "<body>"-prefix trick), and the 2025 select parsing (no in-select modes; select is a scope boundary; nested select,
  input, option/optgroup/hr rules; <selectedcontent> filled from the selected option at the end of the parse). New
  TagIds basefont, bgsound, font, frame, nobr, rb, rtc, ruby (style.c <font> hints switch to TAG_FONT);
  NODE_FLAG_MATHML (namespaceURI/tagName in js_dom.c). Red: the 747 tree cases in tests/html5lib-known/tree.txt at
  385bb90. Now tree 1765 passed 0 failed 27 skipped (100 % of compared cases). Old html_tree tests that encoded the
  simplified builder changed to the spec results: whitespace kept in head, implied tbody, adoption agency for
  "<b><i>x</b>y</i>z" and "<b><div>x</b>y</div>z" (test_html_tree.c, comments say m9). All
  [logs/041455-host-tests.log]: 24 suites 0 failed 0 skipped + html5lib 0 regressions.
- 04:16 Parse speed: the first spec builder was slower (wikipedia 12.1 ms, hackernews 1.80 ms
  [logs/040850-measure-parse-tree.log]; string tag lists: a start tag walked ~150 words). Fixed by switching on TagId
  (html_tag, is_special_tag, scope_boundary, implied end tags), one tag_lookup per token (Token.tag, filled by the run
  loop) and a binary-search tag_lookup (dom.c tag_names is sorted; gprof had the linear lookup at 34 % of hackernews).
  Now [logs/041429-measure-parse-tree3.log] vs the m9 baseline [logs/033350]: wikipedia 9312.9 -> 8208.2 us, github
  13456.8 -> 11724.6, google-home 4157.5 -> 2236.7, google-search 1566.0 -> 345.5, hackernews 937.7 -> 821.8
  (median of 21, gcc -O2, load ~4 on 2 cores).
- 04:55 ASan+UBSan (gcc) [logs/043331-host-tests-asan.log]: all C suites 0 failed 0 skipped, html5lib tokenizer
  6976/0/60 and tree 1765/0/27, 0 regressions; the one SEGV line is error_log's crash child (expected); JsEngineTest
  and DomTest skipped by design under SANITIZE. (test_html_tokenizer's failure-detail snprintf bounded to %.1000s:
  gcc -Werror=format-truncation stopped the sanitized build.) After tidying style.c's <font> block and adding
  MathML namespaceURI/tagName in js_dom.c: all [logs/045456-host-tests.log] 24 suites 0 failed 0 skipped + html5lib 0
  regressions.
- 05:00 All 20 Speedometer workloads with the new parser [logs/045744-speedometer-suites-m9.log]: 20/20 finish, no
  error (ES6-CD 641 ms in that run, 464/472 in two reruns: noise). Host screenshots of the hackernews and wikipedia
  fixtures (reports/screens/hn9.png, wiki9.png) [logs/*-screens-m9.log] look as before.
- 05:03 APK m9 from clean [logs/050004-build.log]: out/browser-m9.apk (versionCode 17, 0.9.0-m9, 3736925 B, sha256
  9f89cf5f2021c443c7ff8df7c529785b2bc4afba674989c7378dae3ff5370033); m8.3 kept at snapshots/m8.3/. check.sh
  [logs/050219-check.log]: 18 passed 0 failed. Download page m9 (download-page/notes-m9.html) rendered and verified
  [logs/050248-download-page.log]; not published. Not run on a device. Stopping: both corpora at 100 % of the
  compared cases. Left, by decision: parse-error reporting, scripting-off parsing, CDATA as a tokenizer start state.

## Milestone 10 (queue item #43, worker w-a25ea1; web-platform-tests)

- 05:06 Start. Usage weekly 12 % (< 95 %). Read inbox up to 2026-10-19 22:08. WPT at ~/tools/wpt, commit
  819e9fa2265c0639a4f64b9d125d6424335266a4 (2026-10-20), sparse, 138 MB on disk (du, .git excluded).
- 05:30 WPT harness: tests/wpt/server.py (static server: .sub. substitution, .any.js/.window.js window wrappers, our
  testharnessreport.js with wptrunner's settings output:false + explicit_timeout and a completion callback leaving
  JSON in window.__wptResults, .headers files, .py -> 404), tests/wpt/WptRunner.java (one JVM, the app's load path,
  frames/net/timers/rAF, 800x600 layout; testharness: polls results, calls tests.timeout() at the deadline; reftest:
  both pages rendered at 1x with Screenshot.render and compared with WPT's fuzzy rule), tests/wpt/run.py (discovery,
  skip reasons, crash/hang watchdog with restart, JSON + Markdown reports, --combine, --list/--expect for a fixed
  subset), tests/wpt/wpt.sh (fonts, classes), scripts/wpt-checkout.sh (recreates ~/tools/wpt at 819e9fa, sparse).
  Smoke run url/ [logs/*-wpt-smoke-url.log]: 31 run, 10 passed, 21 failed, 3 skipped (1 python handler, 2 xml);
  subtests 3024 passed 5639 failed, 17 s. Before output:false, 17 of the 31 never finished: testharness's own
  results table calls Element.insertAdjacentText, which we lack (a real gap, fixed later).
- 05:50 Baseline run 1 was stopped twice: (a) it read src/js and out/host live, so edits made while it ran leaked
  into later directories -> runs now use a frozen build (WPT_BUILD=/tmp/w41/wpt-build: libbrowser.so, classes and
  src/js copied from the m9 browser (sources as at 5dc66c1, before any m10 fix)); (b) the runner's deadline called tests.timeout(), but
  `tests` is not exposed by testharness.js: every unfinished test reported nothing. It now calls the exposed
  timeout() (unfinished subtests become TIMEOUT/NOTRUN, finished ones count). Baseline run 2 started 05:39
  [logs/053935-wpt-baseline.log] into reports/conformance/wpt-baseline/; the partial outputs of run 1 are left in
  reports/conformance/wpt/ (untracked; the delete was refused by the sandbox, not needed).
- 05:50 Fixes so far (each with its red test in the C suites; the WPT failures themselves are the larger red set,
  re-measured after the baseline): insertAdjacentElement/Text/HTML [logs/051219 red, 051238 green]; <a>/<area> URL
  parts (HTMLHyperlinkElementUtils) [051711]; event handler content attributes (onclick=, <body onload=> on the
  window, setAttribute/removeAttribute, innerHTML, cloneNode) [052319 red, 052600 green]; Text/Comment constructors
  and Node.moveBefore [052647]; getElementsByName [053723]; document.doctype (DocumentType), document.readyState +
  readystatechange, <iframe> in parsed markup loads (about:blank or its src; before, only script-inserted iframes
  loaded) [054039 red, 054213 green]; customized built-in elements (extends/is) [054354]; CustomElementRegistry
  interface [054410]; Ahem: FAMILY_AHEM/TEXT_AHEM, 1em glyphs, ascent 0.8, normal line height 1em, drawn with
  src/assets/Ahem.ttf in the app (second aapt2 -A) and on the host [051514 red, 051626 green]. All suites
  [logs/054422-host-tests.log] (nice 19 while the baseline ran): 24 suites 0 failed 0 skipped + html5lib 0
  regressions. Note on the handler test: form IDL properties sit on every element here, so `elements` in an
  onclick= scope resolves on the element first (expando used in the test instead).
- 06:10 Script-made documents (m10): new Document(), implementation.createHTMLDocument/createDocument/
  createDocumentType and document.cloneNode make real documents -- a JsPage each sharing the realm's context and
  prototypes (js_seam.c js_document_page_create; JsPage.realm_page/documents) -- and nodes of another document (one
  of those, or a frame's) inserted here are adopted (js_dom.c js_dom_adopt over dom.c document_import_subtree):
  the subtree is copied into this document's arena and the wrapper objects (re-pointed with JS_SetOpaque), listeners
  and expandos come along; on* slots stay readable by realm+index. unwrap resolves a wrapper of another realm's page
  instead of refusing it. CharacterData interface (+ appendData/insertData/deleteData/replaceData/substringData)
  [logs/055653]. Two old expectations changed with the spec: web_globals create_html_document (the shim's body
  belonged to this document; now false) and js_frames cross_document_node_refused -> cross_document_node_adopted.
  Green [logs/060425-m10-documents.log]; all [logs/060437-host-tests.log]: 24 suites 0 failed 0 skipped + html5lib
  0 regressions. Speedometer jQuery/Backbone/Nuxt still finish (1659/182/885 ms host -O1, noise-level vs m9).
  Known limits: secondary documents have no prelude (readyState etc. come from the main document's closures),
  mutation observers do not see them, and they live until navigation (jQuery.parseHTML makes one per call).
- 06:20 ASan+UBSan over the multi-document code [logs/061029-host-tests-asan.log]: C suites 0 failed (the one SEGV
  line is error_log's crash child), html5lib 0 regressions. FormData (+ multipart bodies in net.js), ProgressEvent,
  Element.setHTMLUnsafe (innerHTML; no declarative shadow DOM) [logs/061128-m10-formdata.log]; synchronous
  XMLHttpRequest through a blocking shell call like the module loader (js_seam.h JsSyncFetch, jni_bridge.c
  jni_sync_fetch -> JsEngine.syncFetch -> Page.fetchForScript; native.syncFetch) [logs/061304-m10-sync-xhr.log]. All
  [logs/062242-host-tests.log]: 24 suites 0 failed 0 skipped + html5lib 0 regressions.
- 06:27 document.write/writeln while a page script runs (fragments placed after the script, inline scripts in
  them run; dropped after load). currentScript ordinals are now taken once before any script runs: scripts
  inserted later shifted a fresh walk onto the wrong element [logs/062725-web-globals.log, 062754-host-tests.log].
- 06:46 Real DOMExceptions everywhere (QuickJS-ng's intrinsic, with legacy codes; C throw_dom_error and the JS
  modules; a torn-down frame realm falls back to an Error), DOM name rules of the current standard,
  customElements.define step by step (TypeError/SyntaxError/NotSupportedError order, definition-running flag, the
  standard's Get order, shadow-including upgrade order via native.shadowHosts, one whenDefined promise per name)
  [logs/064628-host-tests.log].
- 07:07 ProcessingInstruction and CDATASection node kinds, XMLDocument, Node constants, nodeValue, childElementCount,
  document URL/characterSet/contentType/compatMode; <img> load/error events, complete/naturalWidth/decode(),
  detached images load. Found by the C suites: style_of read uninitialised slots for nodes made after the last
  style compute (segfault in client_left_top once node counts shifted); fixed by bounding with slot_valid_count.
  ASan/UBSan clean apart from the deliberate crash test [logs/070101-host-tests-asan.log, 070731-host-tests.log].
- 07:21 Script-inserted <script>s run (inline at once; src fetched no-cors, run on arrival, load/error; modules via
  import(); async=false ordered). Before this, no script-inserted script ever ran on any page. data: URLs for
  scripts and fetch [logs/072117-host-tests.log]. WPT dom (dev build at 07:14): 191 of 629 pass vs 142 baseline,
  subtests 39115 vs 2334 [logs/071543-wpt-dev-dom.log].
- 07:29 Named access on window for parsed ids. 07:32 forms.js (constraint validation, input selection, dialog,
  Option). 07:36 Attr objects, namedItem, DOMTokenList extras, namespace lookups; WPT html/dom 96 of 354 vs 71
  [logs/073335-wpt-dev-htmldom.log]. 07:39 :lang()/:dir() selectors, innerText/outerText, translate
  [logs/073924-host-tests.log].
- 07:44 Baseline run 2 done: 16562 tests run, 3415 passed, 13147 failed, 1283 skipped; subtests 47499/75040
  [logs/053935-wpt-baseline.log] -> reports/conformance/wpt-baseline.md + .json.gz (committed, raw per-directory
  JSON git-ignored). Runner changes after it: XHTML testharness skipped as XML; helper-script Python handlers
  detected; WebIDLParser alias; checkout + /interfaces/, canvas/aria/web-animations helpers.
- 07:52 Re-run of all 19 directories with the build at c23d29c (frozen in /tmp/w41/run1), two halves in parallel
  [logs/075200-wpt-run1-a.log, logs/075200-wpt-run1-b.log].
- 08:00 Live <style> elements (script-inserted/removed/rewritten <style> used to be ignored after the first style
  pass) and script-inserted stylesheet links (fetched, applied, load/error) [logs/075936-host-tests.log].
- 08:10 The first re-run showed 16 css-sizing reftests passing in the baseline only because no image ever loaded.
  Replaced elements now size by CSS 2.1 10.4 (min/max on both axes, border-box), and reftests draw image pixels
  [logs/081027-host-tests.log, 081254-images.log]. Slots (HTMLSlotElement, assignment API), composedPath,
  cancelBubble/returnValue [081444]; parsed <script src> load/error events [082502].
- 08:28 Re-run 1 (build c23d29c) was stopped part way (a background time limit on half a; numbers kept in
  /tmp/w41/run1-out, superseded). Final run with the build at 2e87a26 (frozen /tmp/w41/final) started, two halves
  [logs/082800-wpt-final-a.log, logs/082800-wpt-final-b.log]. Stopping fixes here: what is left in the big groups is
  deep (media playback, frame navigation and form submission into frames, layout of reftests: ~75 % of CSS reftests),
  each group days of work for tens of tests, against minutes per test for the API gaps fixed so far.
- 09:30 Bench check of all m10 fixes, gcc -O2, median of 21 per run, base = 5dc66c1 (m9 sources) in a worktree.
  Parse (tests/measure/parse.sh, two interleaved rounds) [logs/093136-measure-parse-ab.log]: no slowdown; wikipedia
  8034/7673 -> 7513/7664 us, github 11389/11290 -> 10956/11013, google-home 2161/2327 -> 2141/2146, google-search
  256/336 -> 273/257, hackernews 797/823 -> 798/796. Style+layout (tests/measure/style.sh, width 412): single runs
  swing +-5 % here, so four interleaved rounds each [logs/094447-measure-style-ab3.log], median of the rounds:
  wikipedia 10455 -> 10736 us (+2.7 %; style 8883 -> 9137), kagi 4344 -> 4399 (+1.3 %), hackernews 2488 -> 2514
  (+1.1 %, style unchanged). Cause of most of wikipedia's: its 34 :lang() rules, dropped as never-matching before
  m10 and evaluated now; turning :lang/:dir back into never-matching gives 10601 [logs/093802-...langexperiment]
  (one run). A per-element cache of the language lookup took the :lang cost from ~460 to ~280 us; the rest is the
  correctness cost of the selector, kept. Decision: keep :lang (sites use it for scripts' typography), accept +2.7 %.
- 09:55 APK out/browser-m10.apk (versionCode 18, 3827159 B, sha256 7c4a7a9dd810...) [logs/095138-build.log]; checks
  18 passed 0 failed [logs/095230-check.log]; download page m10 rendered and verified (zip member hash matches, no
  network calls) [logs/095249-download-page.log], not published. Speedometer: 20/20 workloads finish, no errors, host
  -O1 [logs/095133-speedometer-suites-m10.log]. Item #43 done.

## Milestone 11 (queue item #47, worker w-f187a6; WPT CSS layout rounds)

- 10:00 Start. claude-usage: weekly all-models 20 % (guard 95 %), session 6 %. Read inbox up to 2026-10-19 22:08 (no
  newer entries). Start point: reports/conformance/wpt-m10.md (3906/16211, corpus ~/tools/wpt 819e9fa), HEAD 31f0d81.
- 10:05 Ranking (m10 results, CSS reftests: 8261 failing). Grouped by reference file first: 2961 failing tests have an
  XHTML reference whose <style> is wrapped in <![CDATA[ ]]> (177 more have it in the test). WPT serves .xht as
  application/xhtml+xml; read as HTML text that sheet is one [ ] block matching nothing, so every such reference drew
  unstyled. Estimate: hundreds of tests for ~1 h, far ahead of any layout feature. Round 1 = XHTML text rules.
- 10:30 Round 1 done. dom.h xhtml_parse (html_tree.c parse(..., xhtml), apply_xml_text_rules: CDATA unwrapped,
  comments dropped, predefined + numeric references decoded in <style>/<script> text; "<div/>" is empty), Page.xhtml
  from the Content-Type, Dom.parse(bytes, xhtml). Red list reports/conformance/m11/r1-cdata-red.txt (3580 tests):
  0 passed [logs/101102-m11-r1-red.log] -> 608 passed, 2972 failed [logs/101534-m11-r1-green.log]. Tree tests
  xhtml_* (5) in tests/test_html_tree.c. All suites [logs/101725-host-tests.log]: 0 failed except wpt_fast 2
  regressions, both earlier accidental passes (border-conflict-style-104: border-collapse/hidden unsupported, its
  reference used to draw unstyled too; revert-layer-012: revert-layer unsupported, reference was blank too) +6
  improved; expectations refreshed [logs/*-wpt-fast-expect.log]. Parse A/B vs 31f0d81 (gcc -O2, 21 runs, 7
  interleaved rounds) [logs/*-measure-parse-ab-r1*.log]: rounds swing 3-5 % (other jobs on the VM); wikipedia new
  vs base -2..+4 % by round, github +-1 %: within noise. XHTML path marked cold.
- 10:55 Full CSS re-run after round 1 (build 6719193) [logs/103231-m11-css-run1.log]: 12494 run, 3205 passed (m10: 2921
  in the same dirs); --diff vs m10 [logs/105047-m11-css-run1-diff.log]: 623 newly passing, 339 newly failing, all 339 with an
  XHTML test or reference whose CDATA sheet used to be dropped (both sides drew unstyled and matched by accident).
  Probe set for quick rounds: reports/conformance/m11/probe800.txt (800 random failing CSS reftests, seed 11).
- 11:00 Round 2 (found by looking at 120 failing pairs, WPT_DUMP=<dir>/ now writes one pair per test): (a) block borders
  painted after the content -- a child pulled over its parent's border by a negative margin was covered (layout.c
  layout_block: borders emitted with the background, sized at the end); (b) a width under 32 px was raised to 32
  (MINIMUM_LINE_WIDTH now only floors auto widths); (c) border colors defaulted to transparent and currentColor took
  the color at declaration time (style.h STYLE_CURRENT_COLOR, resolved in style.c finish_borders; initial width medium);
  (d) fill edges and text baselines were painted at fractional px, so equal boxes reached by different routes blended
  edge rows differently (max difference 48/64 on ~500 tests): PageView.snap / Screenshot.snapped round to whole
  device pixels. Probe set: 27 -> 133 passed of 800, 0 newly failing [logs/110930-m11-r2-probe800-diff.log]. All suites
  [logs/105524-host-tests.log]: 0 failed; wpt_fast +6, expectations refreshed. Style+layout A/B vs 31f0d81, 3
  interleaved rounds [logs/110334-measure-style-ab-r2.log]: new <= base in every round (wikipedia 11254/10862/11174 vs
  12157/11294/11252 us; kagi, hackernews, duckduckgo the same way) -- no cost visible above the noise.
- 11:35 Round 3 (line height, CSS-wide keywords): line-height 0 was read as normal (layout.c finish_line: >= 0) and
  negative values as normal instead of invalid; a unitless line-height is inherited as the number (style.h
  line_height_number, applied after the cascade in finish_borders); the font shorthand resets style/weight/line-height;
  inherit/initial/unset/revert now work for every property with a field here (only a handful did; 146 failing tests
  use inherit). Probe set 133 -> 140 [logs/*-m11-r3...: /tmp/m11/probe800-c]. All suites [logs/111939-host-tests.log]
  0 failed. Style A/B [logs/112310-measure-style-ab-r3.log, logs/*-r3b.log]: not readable -- a daily-learn Gradle build
  held 1-1.5 cores throughout (load 3.8 on 2 cores), medians swing 50 %, minimums new vs base -1..+6 %. Re-measure
  every m11 change together against 31f0d81 when the VM is quiet, before the milestone closes.
- 11:40 Ranking after round 3 (failing CSS reftests from the full run, by what the test uses): ::first-letter 372 fail /
  14 pass (not implemented; ~200 of them are CSS2 first-letter-punctuation-* with color + size only), background-image
  url() 623 / 118 (not implemented), float 741 / 117 (laid out as blocks), counter() 138 / 3 (not implemented).
  Estimates (hypotheses): first-letter ~150-200 tests for ~3 h; counters ~80 for ~2 h; background images ~250 for ~5 h;
  floats ~300 for 1-2 days. Order: first-letter, counters, background images, floats.
- 11:50 Round 4: ::first-letter (selector.c parse_pseudo, style.c match list 3 / pseudo kind 2, layout.c
  feed_first_letter: punctuation + one letter + punctuation in the pseudo's style; src/c/punctuation.h generated by
  scripts/gen-punctuation.py from Unicode 15.1 categories Ps/Pe/Pi/Pf/Po). Red list
  reports/conformance/m11/r4-first-letter-red.txt: 372 failing in the post-round-1 run -> 361 passed, 11 failed
  [logs/114203-m11-r4-first-letter.log]. Probe set 140 -> 174, 0 newly failing. All suites [logs/114232-host-tests.log] 0 failed.
  Not done: ::first-letter floats (laid out inline), ::first-line.
- 12:20 Round 5: background images. style: background-image/-repeat/-position/-attachment longhands and the full
  shorthand (url, repeat incl. two-value, position 1-4 values with edge offsets, fixed; size and origin/clip parsed
  and ignored), URLs interned in the page arena (StyleSet.urls: a var() substitution lives on the stack).
  image.c image_collect_backgrounds: one PageImage per element background (Document.node_backgrounds; no load/error
  events; URL change refetches). layout: DISPLAY_PATTERN op (layout.h; 48 bytes) emitted with the background and
  patched at the block's end, positioned in the padding box (viewport when fixed), painted over the border box;
  root/body images go to the canvas, positioned against the root's padding box. Renderers tile it (Screenshot
  TexturePaint, PageView BitmapShader), tile origin snapped to device px. List
  reports/conformance/m11/r5-background-image-red.txt (623 failing after round 1): 167 pass now (rounds 2-5
  together) [logs/121654-m11-r5-bgimage.log]; probe set 174 -> 193, 0 newly failing. All suites [logs/121805-host-tests.log]: wpt_fast 1
  regression, background-repeat-space-1c, an accidental pass (no image drew on either side; its reference needs
  flex align-content), expectations refreshed. Not done: background-size, -origin, -clip, 'space'/'round' (drawn as
  repeat), inline-box backgrounds, CSS-relative URLs in linked sheets (resolved against the page).
- 13:15 Round 6: floats. layout.c: FloatBox list per block formatting context (frame arena; nested Layouts are
  contexts of their own), layout_float (shrink-to-fit like an inline-block, CSS 2.1 9.5.1 placement simplified:
  as high as the current line, past earlier floats, moved down until it fits; mid-line floats go on the line when
  it has room, else after it), begin_line shortens each line to the span floats leave and moves it down when a word
  does not fit, clear (clearance replaces the collapsed margin), new formatting contexts (html, overflow, flow-root,
  grid, floats, inline-blocks, flex items, tables, positioned boxes) contain their floats and paint them at their
  end, and in the flow avoid floats (move below when they do not fit, narrow when auto). style: clear, float values,
  display_root (flow-root/grid), width: stretch as 100 %. Red list reports/conformance/m11/r6-floats-red.txt (744
  float/clear reftests failing after round 1): on fa45809 48 passed [logs/122646-m11-r6-floats-red.log] -> 210 [logs/131049-m11-r6-floats.log]; 166 newly passing,
  4 newly failing: floats-wrap-bfc-with-margin-008/009.tentative (an ancestor's margin narrows the BFC; not
  modelled), min-height-106 (a relatively positioned block must paint over a float; floats paint at the context's
  end, after it), flexbox-writing-mode-016 (accidental pass: test and reference both stacked without writing modes).
  Probe set 193 -> 205, 0 newly failing. Host tests: tests/test_layout.c test_floats + test_painting_m11 (8 checks;
  7 red on the m10 sources [logs/131859-m11-layout-tests-on-base.log]). All suites [logs/131151-host-tests.log] 0 failed.
- 13:15 Bench (style+layout, gcc -O2, 21 runs, base 31f0d81, interleaved; quiet VM, load ~1.1):
  [logs/123851-measure-style-ab-r6.log] layout part (style+layout minus style) went hackernews 1650 -> 1755 us,
  wikipedia 1575 -> 1720, kagi 495 -> 525; bisected per commit [logs/124257-measure-layout-bisect.log]: most of it in
  the floats commit, the rest spread over rounds 2-5 within noise. gprof (hackernews x2000) showed feed_text no
  longer inlined (first-letter recursion) and layout_block self time +15 %. Fixes: feed_first_letter out of line
  without recursion, ::first-letter lookup only when the page has such rules (style_has_first_letter), begin_line's
  no-float test inline, float work in layout_block moved to noinline avoid_floats / close_context_floats. After
  [3-round interleaved A/B, medians of the round medians, base sources vs these; logs/125932-measure-style-ab-r6b.log for the earlier step]: hackernews layout 1645 -> 1702 us (+3.5 %),
  kagi 476 -> 495 (+4 %), wikipedia 1562 -> 1674 (+7 %: its infobox and thumbnails are floats and are now laid
  out as floats, measured twice). On style+layout totals that is +2.2 % / +0.5 % / +2.5 %. Decision: keep -- the
  cost is the float machinery's per-block checks and real float layout; recorded here and in NOTES.md.
- 13:40 Full CSS re-run after round 6 (build 9e36818) [logs/132028-m11-css-run2.log]: 12494 run, 5054 passed
  (m10: 2921 in the same directories; after round 1: 3205), 91 skipped; result file /tmp/m11/css2.json.gz.
- 14:15 Round 7: line breaking. src/c/linebreak.h generated by scripts/gen-linebreak.py from Unicode 15.1
  LineBreak.txt (~/tools/unicode-15.1, 255876 B, sha256 a55cdc11...; ranges of the classes layout uses, direct tables
  below U+0800 and for U+2000..20FF). layout.c place_run: a non-space run with non-ASCII or a hyphen is split at UAX #14
  opportunities (subset: around ideographs, never before CL/CP/EX/IS/SY/NS/IN or small kana under strict, never after
  OP or around QU, after a hyphen unless a number follows) and CSS word-break (break-all, keep-all) and line-break
  (strict, anywhere). style: word-break, line-break (inherited), overflow-wrap/word-wrap parsed (long words already
  break). Red list reports/conformance/m11/r7-line-breaking-red.txt (409 failing in css-text i18n, line-break,
  line-breaking, word-break, overflow-wrap after run 2): 170 pass [logs/141059-m11-r7-linebreak.log]; probe set 205 -> 225, 0 newly failing.
  Layout tests test_line_breaking (3). All suites [logs/141150-host-tests.log] 0 failed.
  Cost (layout part, 3-round interleaved A/B against 9e36818 [logs/140249-measure-layout-ab-r7d.log]):
  hackernews 1700 -> 1822 us (+7 %), kagi 485 -> 515 (+6 %), wikipedia 1634 -> 1750 (+7 %); a bypass experiment puts
  ~74 us of hackernews' on place_run itself (369 tokens per layout with non-ASCII or hyphens, long URLs scanned per
  code point). Tried and kept: the breakability test folded into feed_text's word scan, direct class tables. Decision:
  keep (correct breaking around CJK and hyphens is visible on real pages); the per-token cost is the next thing to
  cut if layout time matters more than this.
- 14:45 Round 8: counters and generated content. style: counter-reset/-increment/-set (interned text), content_of keeps
  counter()/counters()/attr()/open-quote/close-quote/no-*-quote as 0x01-marked templates and sets uses_counters.
  layout.c generated_pass: before a layout (only when some content has markers), a document-order walk with CSS 2.1
  12.4 scoping (instances die with the parent of the element that made them; pseudos' own counter properties
  apply) expands every marked ::before/::after into text (frame arena, sorted by node * 2 + after); styles decimal,
  decimal-leading-zero, roman, alpha/latin (bijective), lower-greek, disc/circle/square/none; quotes default " " ' '
  by depth. Red list reports/conformance/m11/r8-counters-red.txt (259 failing): 0 [logs/141723-m11-r8-counters-red.log] -> 216 [logs/143943-m11-r8-counters.log];
  probe set 225 -> 251, 0 newly failing. Layout tests test_generated_content (3). All suites
  [logs/144030-host-tests.log] 0 failed.
  Cost [logs/143518-measure-style-ab-r8c.log], against c4a5556: hackernews and kagi unchanged; wikipedia
  layout 1670 -> 1915 us and style+layout 10980 -> 11667 us (+6 %). Wikipedia uses counter() and attr() for its
  reference and external-link numbering: those texts were not drawn before (now they are, more to lay out), the walk
  runs every layout, and elements whose pseudos have content are never style-sharing representatives (gprof: matching
  +4 %). Tried: the walk's pseudo lookups use a cursor (style_pseudo_walk) instead of a search per element. Decision:
  keep -- the numbers are part of the page.
- 14:55 Round 9: percentage heights and max-height (layout.c definite_height, Layout.containing_height: the
  viewport for the root, a box's own definite height for its children, else -1 and percentages act as auto;
  max-height caps, min-height wins; box-sizing applies to all three; max-height was ignored before). Red list
  reports/conformance/m11/r9-heights-red.txt (452 failing that use max-height or a percentage height, 2 skipped): 0
  [logs/144919-m11-r9-heights-red.log] -> 87 [logs/144942-m11-r9-heights.log], 0 newly failing; probe set 251 -> 259. All suites [logs/145041-host-tests.log]: 0
  failed, wpt_fast +1 (expectations refreshed). Style+layout A/B against e79e41e [logs/145246-measure-style-ab-r9.log]: within noise.
- 16:05 Stop rule reached: what is left is a real table layout, the full flex algorithm, writing modes, bidi, an inline
  box model and absolute-positioning sub-cases -- each a day or days of work for tens of tests. Full WPT run of the
  19 directories with the build at 9730c46 [logs/145745-wpt-m11-final.log]; the VM was busy (other jobs), so 49 long
  testharness files cut short by their time limit were re-run alone and merged [logs/160352-wpt-m11-rerun-timeouts.log,
  logs/160518-wpt-m11-rerun-dropped.log]: 16211 run, 6525 passed, 9686 failed, 1634 skipped; subtests 96252 passed,
  84715 failed (m10: 3906 passed, subtests 95584). Diff vs m10 [logs/160623-wpt-m11-diff.log]: 3061 newly passing,
  442 newly failing, classified in reports/conformance/wpt-m11.md (322 XHTML accidental passes, 58 images, 30
  generated content, 27 floats, 5 not investigated; 2 CSSOM parsing tests lose subtests because the new background
  properties accept invalid values). wpt_fast expectations refreshed after each round (335 tests, 0 regressions).
- 16:10 Read inbox up to 2026-10-20 16:10 (coordinator: module-instantiation crash). hs_err_pid*.log moved from the
  repo root to logs/hs_err/; the crash is named in wpt-m11.md (recorded on dynamic-import/propagate-nonce-inline-module.html),
  not fixed here.
- 16:10 Final benches against 31f0d81: parse unchanged [logs/161030-measure-parse-ab-final.log]; style+layout
  hackernews +9.6 %, wikipedia +8.5 %, kagi/duckduckgo/google-search within noise [logs/160644-measure-style-ab-final.log]
  (per-round decisions above). Speedometer 3.1 host: 20/20 workloads finish, no errors
  [logs/161200-speedometer-suites-m11.log].
- 16:15 APK out/browser-m11.apk (versionCode 19, 0.11.0-m11, 3913175 B, sha256 07e25e12048f...)
  [logs/161324-build.log]; checks 18 passed 0 failed [logs/161414-check.log]; download page m11
  (download-page/notes-m11.html) rendered and verified: zip member hash matches, no network calls
  [logs/*-download-page.log], not published. Item #47 done.

## Bug #53 (queue item #53, worker w-f187a6): QuickJS module-instantiation crash

- 16:20 Start. Inbox read up to 2026-10-20 16:10. Usage weekly 25 %.
- 16:40 Found: WPT html/semantics/scripting-1/the-script-element/module/nested-imports.html (crashes alone; graph
  a -> b -> c -> d -> e -> f -> g -> h -> c, d also imports a .py the static server cannot run, second entry e)
  [logs/161634-bug53-module-dir.log has the run where the dump follows it]. Mechanism (vendor/quickjs-ng/quickjs.c
  __JS_EvalInternal, fail1): resolution of a's graph fails at d's missing import; each failing module's JS_Eval frees
  its JSModuleDef (d, c, b, a), but e..h, loaded in the same resolution and still in loaded_modules, point at c; the
  next entry (e) walks e -> f -> g -> h -> c in js_create_module_function: use after free (ASan use-after-poison at
  quickjs.c:31499 [logs/161927-bug53-red-asan.log]). Upstream master has the same code (fetched 2026-10-20).
- 16:45 Red: tests/test_js_scripts.c test_module_cycle_with_failed_import (fixtures modules/cycle/*.mjs) SIGSEGV
  [logs/161754-bug53-red.log], ASan use-after-poison [logs/161927-bug53-red-asan.log]. Fix (browser patch, VENDORED.txt):
  a module whose resolution fails is kept and marked load_failed, the mark spreads to every resolved module that
  imports a failed one or has an unresolved import, js_resolve_module throws for them; parse failures are still freed.
  Green: js_scripts 34/0 under ASan [logs/162302-bug53-green-asan.log]; frame realm: tests/test_js_frames.c
  test_frame_module_cycle_failed_import green (js_frames 31/0, logs/164022-bug53-frames-green.log; the full run above predates it at 29/0), SIGSEGV with the pre-patch engine
  [logs/164120-bug53-frames-red-prepatch.log]. All suites [logs/162309-host-tests.log] 0 failed; ASan+UBSan
  [logs/162557-host-tests-asan.log] 0 failed (the one SEGV report is error_log's deliberate crash child). WPT module
  directory: no crash, 6 newly passing (the tests after the old crash point), 0 newly failing
  [logs/163905-bug53-module-dir-green.log].

## Milestone 12 part 1 (queue item #51, worker w-f187a6): PGO reproduction and JS time split

- 16:45 Start. Usage weekly 30 %. Inbox read up to 2026-10-20 16:10.
- 17:15 (a) Host PGO reproduction: reports/js-engine/bench/pgo.sh (NDK clang 21 = the APK's compiler, targeting
  x86_64-linux-gnu; the NDK's x86_64-android profile runtime linked into the glibc binary through pgo_shim.c's two
  bionic symbols), trained on micro.js minus 4 held-out loops (array_map_filter_reduce, string_replace_regex,
  call_small_function, numeric_float_loop), 3 interleaved rounds, min per loop [reports/js-engine/logs/164342-pgo.log, raw
  jsonl next to it]. Trained loops: geomean 1.003x (0.786x prop_monomorphic .. 1.301x json_roundtrip; property
  access, proto chain and closure-counter loops 14-21 % SLOWER, string/JSON/vdom/allocation loops 4-30 % faster);
  held-out: geomean 0.987x (map 0.884x, calls 0.909x, numeric float 1.175x, regex 1.005x). The table the owner was
  shown (1.04-1.19x trained, numeric -6 %, regex -16 % held-out) is not reproduced: here PGO on this training set is a
  wash overall and costs the interpreter's dispatch-heavy loops. Host only; phone numbers need the owner's run (c).
- 17:45 (b) Three-way split on the host (-O2 timing build, -DBROWSER_TIMING): exclusive time by phase through a
  phase stack (timing.h TIMING_PHASE_*, tests/measure/profile/onload.c), JS entered through QuickJS's public calls
  and bindings recognised when QuickJS calls a C function the browser registered (96 of them; quickjs.c hooks inside
  #ifdef BROWSER_TIMING, VENDORED.txt). Also fixed phases.sh (its javac list missed tests/Screenshot.java, so it had
  been failing silently). [reports/js-engine/logs/165446-split.log], engine time = js + bindings + style + layout:
  React-Redux js 96.9 %, bindings 2.3 %, style 0.6 %, layout 0.2 % of 1197 ms; jQuery 80.6 / 17.3 / 2.0 / 0.1 % of
  1920 ms; Stockcharts 98.0 / 1.2 / 0.8 / 0.1 % of 1438 ms; Lit-Complex-DOM 21.6 / 7.9 / 66.4 / 4.0 % of 737 ms.
  "js" includes QuickJS's builtins and the JS-implemented web APIs of src/js/prelude.js; "bindings" is only the C
  functions. Whole process (page load + the runner), as phases.sh always measured.
- 17:20 (c) Phone builds. scripts/build.sh --variant timing | pgo-gen | --pgo-use <profdata> (per-variant object
  dirs, versionCode 20 / 0.12.0-m12-<variant>); src/c/timing.c holds the phase accounting (empty unless
  BROWSER_TIMING); jni_bridge.c JsEngine.buildVariant/sourceId/timingReport/writeProfile; MainActivity appends the
  split to the error-log export, and in pgo-gen writes browser-<source id>.profraw (__llvm_profile_write_file) and
  shares it with the log (ACTION_SEND_MULTIPLE through LogProvider); pgo-gen opens scripts/pgo-training.txt (packed
  as an asset) as tabs on first start; scripts/pgo-merge.sh merges exports into out/pgo/<id>.profdata + .source-id;
  --pgo-use refuses another source id (tested, exit 3) and makes clang's out-of-date warning an error (accept path
  built with a stand-in host profile, APK deleted) [logs/165841-build-m12-timing.log, logs/170034-build-m12-pgo-gen.log,
  logs/*-build-m12-pgo-use-*.log]. out/browser-m12-timing.apk 3937751 B sha256 4b7d2d72bd0b...,
  out/browser-m12-pgo-gen.apk 6415900 B sha256 400ab4e1ed11...; checks 18/0 each [logs/171335-check-m12-timing.log,
  logs/171336-check-m12-pgo-gen.log]; download pages rendered and verified, not published
  [logs/171348-download-page-m12.log] (index.html = timing, index-m12-pgo-gen.html = pgo-gen).
- 17:25 (d) reports/js-engine/m12-split.md written (host measured, phone pending, labelled); faster-than-jit.md item 3
  gained the JS-level profile delivery note. All suites [logs/171432-host-tests.log] 0 failed. Stopping as the item
  says: items 2-5 not started; coordinator asks the peer to publish.

## Site compat #54 (worker w-f187a6): EventSource, label.control + ARIA reflection, structuredClone

- 17:30 Start. Inbox read up to 2026-10-20 16:10. Usage weekly ~31 %.
- 18:10 (1) EventSource. Red: tests/test_web_globals.c test_event_source, 8 checks failing [logs/172237-c54-eventsource-red.log].
  Streamed requests end to end: native.net flags (bit 1 stream), native.netCancel; js_web.c deliver_net -> prelude
  netChunk / netDone hooks; jni tabNetChunk; JsEngine.NetRequest.stream/cancel; Page.streamForScript (pieces as
  read, 5 min read timeout); MainActivity.startStream (a thread per stream, stopped by close(), tab close); net.js
  EventSource (HTML 9.2 parsing across pieces incl. split UTF-8, event/data/id/retry, reconnection with
  Last-Event-ID, CORS like fetch, wrong status/type fails for good). Green 8/8
  [logs/172328-c54-eventsource-green.log], suites [logs/172507-c54-suites.log]. Host end-to-end through
  SiteProbe and a local text/event-stream server (whole-body path): three result events rendered
  [logs/172454-c54-eventsource-probe.log]. Kagi itself not checked: its results need the owner's
  logged-in session (the host has none); the app's incremental path runs only on the phone.
- 18:35 (2) label.control/form + ARIA reflection. Red: test_label_control_and_aria 2 checks [logs/172603-c54-label-aria-red.log]. label,
  output, meter, data, datalist and time were not tags the tree builder knew (they were HTMLUnknownElement): added to
  TagId/tag_names in order and to the prelude's interface map (HTMLLabelElement, HTMLOutputElement,
  HTMLMeterElement, HTMLDataListElement, HTMLTimeElement, HTMLDataElement). HTMLLabelElement.control (for= when
  labelable, else first labelable descendant) and .form in the prelude; ARIAMixin as 42 nullable reflected
  attributes on every element (js_dom.c REFLECT_NULLABLE: null when absent, null removes). Green [logs/173039-c54-label-aria-green.log]; all
  suites [logs/173047-host-tests.log] 0 failed (html5lib unchanged), wpt_fast +1, expectations refreshed.
- 18:55 (3) structuredClone. Red: test_structured_clone 2 checks (ReferenceError) [logs/173750-c54-structured-clone-red.log]. js_web.c clone_value:
  one walk against the QuickJS API with an identity-keyed memory (cycles, shared references): primitives, plain
  objects/arrays (own enumerable string keys), Date, RegExp, Map, Set, ArrayBuffer, typed arrays, DataView, Error
  (standard names keep their constructor); functions, DOM wrappers and other non-plain prototypes, symbols, proxies,
  promises, weak collections throw DataCloneError (a DOMException). Prelude defines structuredClone(value); transfer
  is not supported, boxed primitives clone as plain objects. Green [logs/173842-c54-structured-clone-green.log]; ASan+UBSan web_globals 327/0 [logs/174108-c54-web-globals-asan.log].
- 19:00 Missing-API sweep: tests/probe_page.c now loads the prelude when PROBE_FIXTURES is set (without it every
  fixture reported navigator/localStorage as missing: a probe artifact). Over the 16 saved site fixtures
  [logs/174217-c54-missing-api-probe.log] only page-defined globals remain (requireLazy, recordStepLoaded,
  MPageLoadClientMetrics: from external scripts the probe does not run), one site each. reports/ mention only APIs
  that exist now (DocumentFragment, HTMLDetailsElement...). No API on 3+ sites: no candidate.
- 19:05 All suites [logs/174227-host-tests.log] 0 failed. out/browser-m11.1.apk (versionCode 21, 0.11.1-m11.1, above
  the m12 measurement builds' 20; 3941847 B, sha256 092bef8ae559...) [logs/174356-build.log], checks 18/0
  [logs/174536-check.log]; download page m11.1 rendered and verified [logs/174544-download-page.log]; the timing
  build's page moved to download-page/index-m12-timing.html (verified again), pgo-gen's stays in
  index-m12-pgo-gen.html. Not published.

## #55 (worker w-69fd69): Kagi visuals, m11 background-* parse regression, m13 APKs

- Start 2026-10-21. Inbox read up to 2026-10-21 coordinator (next APK is m13). Usage weekly 40 %.
- Baseline host suites [logs/214546-c55-baseline-host-tests.log]: all 0 failed (layout 150, css 23, style 80, js_dom 85, web_globals 327, html5lib tokenizer 6976/0/60 skip, tree 1765/0/27 skip — skips are the html5lib known-unsupported list).
- Kagi facts (logged-out search redirects to account.kagi.com login, so the SERP HTML is not fetchable; its CSS is, names from the Wayback CDX of kagi.com/asset/*): saved to tests/fixtures/sites/kagi-serp-*.css (asset 0d8ae6c, the phone's).
- (2) background-* validation. Red: test_css invalid_background_values_dropped + 6 js_dom checks [logs/214642-c55-bg-validate-red.log].
  src/c/css.c css_value_valid (grammar checks for background-image <bg-image># incl. gradients' negative radii,
  cross-fade percentages, image-set options, light-dark only at layer level; background-position <bg-position># 1-4
  values); dropped at parse (parse_declarations) and refused by element.style (js_dom.c set_style_value). var()/env()
  and CSS-wide keywords pass. Green [logs/214837-c55-bg-validate-green.log]. WPT css/css-backgrounds re-run
  [logs/215630-c55-wpt-css-backgrounds.log, reports/conformance/c55/wpt-css-backgrounds.{md,json.gz}]: 847 tests,
  208 passed (m11 206), subtests 246 (m11 221: +14 image-invalid, +11 position-invalid); --diff vs wpt-m11.json.gz
  [logs/220106-c55-wpt-diff.log]: newly passing 2, newly failing 0 (other directories not re-run: shown as 0 there).
- (1a) Kagi hidden inputs. Fact from kagi-serp-m-search-layout.css / kagi-serp-search-layout.css:
  `.dropdown .dd-toggle{position:absolute;width:1px;height:1px;padding:0;margin:-1px;overflow:hidden;clip:rect(0,0,0,0);border:0}`
  (same for .sr-only and .serp-nav radios); `.k_ui_btn_group input{position:absolute;clip-path:inset(50%)}`; mobile
  `input[type=checkbox]{width:20px;height:20px;appearance:none}`. We lacked clip, clip-path and appearance, and
  ignored CSS width/height on checkboxes. Red: test_layout test_hidden_controls 6 checks [logs/215808-c55-hidden-controls-red.log].
  Added CSS_CLIP/CSS_CLIP_PATH/CSS_APPEARANCE/-webkit-appearance (css.h), ComputedStyle clip_rect*/clip_path*/
  appearance_none (style.h), parsing in style.c (rect() lengths/auto; inset() 1-4 values, round dropped), layout.c
  layout_deferred clip push around absolute/fixed boxes (border-box based), add_control/draw_control checkbox CSS size
  and appearance:none. Green layout 156/0 [logs/215952-c55-hidden-controls-green.log]; all suites 0 failed
  [logs/220117-c55-host-tests.log]. Not done: clip-path on non-positioned boxes, clip-path shapes other than inset().
- (1b) Kagi icons. Facts: icons are inline <svg> in buttons (kagi-serp-*.css `#searchFormSubmit svg{width:24px;height:24px}`,
  ~100 svg selectors, 0 mask-image, 0 data: URLs); `button{background-color:unset;border:0}`. We lacked: any SVG
  rendering (UA sheet had svg {display:none}) and button content (a <button> was one native box showing its text).
  Red: test_layout test_inline_svg 7 checks [logs/221131-c55-svg-red.log]. Added: DISPLAY_PATH (layout.h format;
  layout.c paint_svg/svg_* : path data incl. compact arc flags, rect/circle/ellipse/line/poly*, g/a/use/symbol/nested
  svg, transforms, viewBox+preserveAspectRatio, url(#gradient) as first stop color), CSS fill/stroke/stroke-*/fill-rule/
  opacities (inherited; SVG presentation attributes as hints), svg as a replaced box (is_box 6), buttons holding
  svg/img laid out from content with a native look unless author_box. Java: DisplayList.PATH parse (extent for culling),
  PageView drawPath with one rewound Path, tests/Screenshot.java Path2D. Fixture tests/fixtures/sites/kagi-serp.html
  (reconstructed, labelled) -> reports/screens/kagi-serp.png [logs/222956-c55-screenshot-kagi-serp.log; site fixtures re-shot logs/223011-c55-screenshots-sites.log: github and kagi logos now drawn]: send and grid
  icons drawn, filter labels without boxes. Cost measured [logs/223724-c55-svg-layout-ab3.log]: github style+layout
  35.3 -> 38.0-40.7 ms, kagi 4.51 -> 4.64-4.92 ms, wikipedia/hackernews unchanged; numbers and decisions in NOTES.md #55.
  All suites 0 failed [logs/223821-c55-host-tests.log]; ASan+UBSan 0 failed [logs/224046-c55-asan.log] (its one
  SEGV report is test_error_log's deliberate crash child, present in earlier ASan logs too; JsEngineTest/DomTest skip
  under SANITIZE by design).
- (3) APKs from HEAD 8ffa950 (+ m13 numbering in scripts/build.sh, scripts/check.sh; versionCode 22 for both, timing
  keeps the number with a suffix). out/browser-m13.apk 4007383 B sha256 474cae24a6ed... [logs/225532-c55-build-m13.log],
  checks 18/0 [logs/225709-c55-check-m13.log]; out/browser-m13-timing.apk (0.13.0-m13-timing, -DBROWSER_TIMING) 4031959 B
  sha256 6665e2f9aee5... [logs/225621-c55-build-m13-timing.log], checks 18/0 [logs/225709-c55-check-m13-timing.log].
  Download pages rendered and verified, not published [logs/225741-c55-download-page-m13.log]: download-page/index.html
  (m13, notes-m13.html), download-page/index-m13-timing.html (notes-m13-timing.html). Inbox read up to 2026-10-21 coordinator.

## #56 (worker w-69fd69): JS speed part 2 (runtime-library fixes)

- Start 2026-10-21 23:05. Inbox read up to 2026-10-21 coordinator. Usage weekly 41 %. No perf on this VM (not
  installed, perf_event_paranoid 3, no sudo): profiling by an in-process sampler (thread CPU-time timer, SIGRTMIN
  signal to the JS thread, PC + frame-pointer callers recorded only while timing.c's phase is JS).
- 23:10 Profile done: reports/js-engine/m12-part2.md section 1 (sampler + symbolizer in tests/measure/profile/,
  sample logs reports/js-engine/logs/*-sample-*.txt; raw .samples beside them, not committed). Biggest
  runtime-library areas: property add/shapes 7.5 % / 10.6 %, allocator 5.8 % / 8.5 %, atoms 5.8 % / 6.8 %.
  A/B harness tests/measure/js-speed/workload_ab.sh; A/A noise floor [logs/230452-c56-ab-aa.log]: medians +-1.5 %, mins +-0.5 %.
- 23:45 Fix attempt 1, shape transition cache (each shape holds a reference to the shape its last one-property
  extension led to, chains up to 16 props): micro rows -1 % to -5 % [logs/231425-c56-micro-transition.log],
  workloads within noise (B/A min 1.006 / 0.998, median 0.998 / 0.992, n=15 per side) [logs/231927-c56-ab-transition.log].
  Counted why (BROWSER_SHAPE_STATS scratch build): Stockcharts 1.04M cache hits but 492k clones, because a cached
  child has a second reference and so the next new key clones it where QuickJS grew it in place. Reverted; the patch
  is kept as reports/js-engine/patches/c56-shape-transition-cache.diff.
- 23:55 Fix attempt 2, one spare 4 KB arena per size class instead of releasing each arena when it empties:
  workloads within noise (B/A min 0.999 / 0.995; medians 1.012 / 0.962 with A's spread) [logs/232930-c56-ab-spare-arena.log].
  Reverted (reports/js-engine/patches/c56-spare-arena.diff). vendor/quickjs-ng/quickjs.c is back to 14dd03a9 (unchanged by #56).
- 00:05 Speedometer 20/20 finish on host [logs/233510-c56-speedometer-suites.log]. Report m12-part2.md sections 2-3
  written: stopping per the brief's rule (two measured attempts within noise; remaining items are redesigns). No APK:
  nothing in the app changed since out/browser-m13.apk (quickjs.c byte-identical; only tools and a BROWSER_TIMING-only
  accessor), so an m14 would be the same app under a new number. Host suites not re-run for the same reason; test262
  subset not re-run (engine unchanged).

## #57 (worker w-69fd69): Kagi results page layout on m13

- Start 2026-10-22 00:10. Inbox read up to 2026-10-21 coordinator.
- (1)+(4) Result URL overflow. Facts (kagi-serp.3.css / kagi-serp.4.css): `.__sri-url-box{align-items:center;display:flex}`,
  `.__sri-url{max-width:calc(100% - 25px)}` (mobile `calc(100% - 60px)`, display:flex), `.__sri-url .__sri_url_path_box{overflow:hidden;
  text-overflow:ellipsis;white-space:nowrap}`, `.__sri_more_menu_box{display:flex;margin-left:auto}` (the '+' button). We lacked, in row
  flex: max-width clamping the hypothetical size, the zero automatic minimum of overflow!=visible items, and auto margins.
  Red: test_layout test_flex_item_confinement, content width 598.4 > 412, '+' at 591.6 [logs/233832-c57-flex-confine-red.log];
  auto margin red seen in the probe (button right edge 363.7, wanted 397). layout.c layout_flex: FlexItem.maximum, min 0 for
  scroll containers, auto margins take free space before justify-content. Green layout 166/0 [logs/233955-c57-auto-margin.log];
  all suites 0 failed [logs/234011-c57-host-tests.log].
- (2) Filter rows overlapping the result count. Facts (kagi-serp.5.css, mobile): `.sidebar-filter-nav-form{overflow-x:auto;
  overflow-y:hidden;width:100vw;padding-inline:15px;white-space:nowrap;flex-wrap:unset}` over the desktop sheet's
  `.sidebar-filter-nav-form{display:flex;flex-wrap:wrap}`, inside `._0_filters-panel{height:40px;display:flex}`: one
  scrolling row. Our cascade had no CSS-wide-keyword case for flex-wrap, so `unset` kept `wrap` and the second line
  spilled out of the 40 px panel. Red: test_flex_wrap_unset (Quick Answer y 19.2, Options y 50.4)
  [logs/234733-c57-flex-wrap-red.log]. style.c: unset/initial/inherit cases for overflow-x/y, flex-wrap/direction/flow,
  flex, flex-grow/shrink/basis, order, gap/row-gap/column-gap, border-radius, transform. Green [logs/234756-c57-flex-wrap-green.log];
  all suites 0 failed [logs/234914-c57-host-tests.log]; WPT css/css-flexbox 278 passed (m11 275), newly failing 0
  [logs/235420-c57-wpt-flexbox.log, logs/235529-c57-wpt-flexbox-diff.log].
- (3) "Checkbox-like box before Shopping": not determinable from the CSS alone. Every hidden-input rule in Kagi's sheets
  is handled since m13. Shopping's "▾" is filled where the others are SVG chevrons, so it is a different widget (most
  likely a <select> or a lens dropdown), and its markup needs a signed-in page. Left open with a question in the result.
- (1b) text-overflow: ellipsis (Kagi's `.__sri_url_path_box{text-overflow:ellipsis}`): CSS_TEXT_OVERFLOW, ComputedStyle
  text_overflow_ellipsis, layout.c apply_ellipsis in finish_line for blocks that clip. Red: text_overflow_ellipsis
  [logs/235602-c57-ellipsis-red.log]; green layout 169/0 [logs/235804-c57-ellipsis-green.log]; all suites 0 failed
  [logs/000838-c57-host-tests.log]. Fixture tests/fixtures/sites/kagi-serp.html extended (filter bar + one result, still
  reconstructed and labelled; sheets renumbered 0-5, each desktop sheet before its mobile override) ->
  reports/screens/kagi-serp.png [logs/000820-c57-screenshot-kagi-serp.log]: filters in one clipped row, the result count
  below them, the URL cut with an ellipsis, '+' at the row's end, page 412 px wide. Seen there, not fixed: the ellipsis
  sits ~10 px after the cut text in the Java2D render (layout's per-code-point advance table vs the drawn string).
- APK: out/browser-m14.apk (0.14.0-m14, versionCode 23, 4011479 B, sha256 c3a85a2cb147...) [logs/001010-c57-build-m14.log],
  checks 18/0 [logs/001155-c57-check-m14.log]; download page m14 rendered and verified, not published [logs/001218-c57-download-page-m14.log]
  (download-page/index.html; the m13 page kept as download-page/index-m13.html). Inbox read up to 2026-10-21 coordinator.

## #61 (worker w-69fd69): QuickJS-ng v0.17.0 -> upstream master 270b8c974a

- Start 2026-10-22 00:13. Inbox read up to 2026-10-21 coordinator. Upstream cloned to /tmp/w61/qjs (24 commits after
  v0.17.0). No test262 harness existed in the repo: tests/test262/run.sh builds upstream's run-test262 (matching
  commit) around a vendor-style engine dir and runs a pinned subset (test262 5ef1e572, the commit both v0.17.0 and
  master pin; ~/tools/test262-subset, 18384 files: built-ins Array/Object/String/JSON/Function/Promise/Map/Set/
  Symbol/Error/RegExp, language template-literal/computed-property-names/object/class/call/for-in/module-code).
- Before, test262 subset [logs/001708-c61-test262-before.log]: "Result: 9/18115 errors, 113 skipped"; all 9 are in
  upstream v0.17.0's own test262_errors.txt (reports/js-engine/c61-test262-before.errors). Host suites before:
  logs/000838-c57-host-tests.log (all 0 failed, same tree).
- Before (more): js-speed [logs/001903-c61-js-speed-before.log] (TodoMVC-ES5 1083.9 ms, Richards 8.871, DeltaBlue
  16.372, NavierStokes 161.264, Splay 5.139, RayTrace 98.343; QuickJS/V8 geomean 21.3); micro rows
  [logs/002008-c61-micro-before.log].
- Update: master's quickjs.c/.h, quickjs-atom.h, libunicode.c, builtin-iterator-zip*.h; our three patches re-applied
  as one diff against v0.17.0 (17 hunks, offsets only). Upstream did not touch the bug #53 path: patch kept, no issue
  filed (note in VENDORED.txt). src/c/js_seam.c interrupt_when_over_budget takes JSContext * (#1802). VENDORED.txt
  updated (commit, date, files, patches, sha256 899569b0...). snapshots/c61/quickjs.c.pre-update.
- After: host suites, every count identical to before (diff of the summary lines is empty) [logs/002132-c61-host-tests-after.log];
  ASan+UBSan 0 failed [logs/003538-c61-asan.log] (the one SEGV report is test_error_log's deliberate crash child);
  test262 subset "Result: 9/18115 errors, 113 skipped", the same 9 tests (diff empty) [logs/002432-c61-test262-after.log];
  js-speed [logs/003222-c61-js-speed-after.log]: TodoMVC-ES5 1072.1 (-1.1 %), Richards 8.647 (-2.5 %), DeltaBlue 15.652
  (-4.4 %), NavierStokes 125.861 (-22.0 %), Splay 5.120 (-0.4 %), RayTrace 98.079 (-0.3 %); micro geomean 0.974
  [logs/*-c61-micro-compare.log] (template_literal_html 1.053, string_replace_regex 1.022, closure_create 1.035 the
  slower rows, within this VM's micro noise); workload A/B, A = a worktree of the pre-update commit, n=15 per side
  [logs/002624-c61-ab-update.log]: Stockcharts B/A min 0.984 median 0.985, React-Redux min 0.982 median 0.975
  (A/A floor: mins +-0.5 %, medians +-1.5 %). Speedometer 20/20 finish on host [logs/003422-c61-speedometer-suites.log].
- No APK: page-visible behaviour changes are upstream spec fixes plus uncatchable InternalError/OOM; nothing in the
  shell or the browser's own code changed besides the interrupt handler's signature.

## #60 (worker w-69fd69): JS speed part 3, inline caches (gated)

- Start 2026-10-22 00:47. Inbox read up to 2026-10-21 coordinator. Engine base: master 270b8c974a (#61).
- Upstream history read: IC added in #120 (2023), reworked #609 (2024), removed #884 (2025-02, "mixed bag ... always
  more memory hungry"); findings in reports/js-engine/m12-part3.md section 1 before code.
- Gate 1 prototype (monomorphic get_field/get_field2 cache, slot on a site's second run, JSShape.id guard): host suites
  identical counts [logs/005627-c60-host-tests-ic.log]; workloads v1 B/A medians React-Redux 1.020 / Stockcharts 1.002
  [logs/010240-c60-ab-gate1.log], v2 1.011 / 1.002 [logs/011316-c60-ab-gate1-v2.log]: gate (>= 3 % median gain) not met.
  Micro [logs/011137-c60-micro-ic2.log], Octane [logs/011820-c60-js-speed-ic.log]: Richards -5.3 %, DeltaBlue +6.4 %.
  Stopped; patch kept as reports/js-engine/patches/c60-field-cache-gate1.diff; vendor reverted (byte-identical to #61).
  (The Speedometer loopback server had expired between runs: the first gate-1 A/B got "no client" on both sides,
  logs/005820-c60-ab-gate1.log, and was rerun after restarting it.) No APK (no engine change).

## #62 (worker w-16dbc9): Speedometer non-interpreter levers (Lit style, jQuery bindings), gated

- Start 2026-10-21 (VM clock). Inbox read up to "2026-10-21 coordinator" (next APK number follows build order: m14 exists,
  so this item's APK is m15). Usage guard: weekly all-models 44 % (< 95 %). Base: d2757ed.
- Profiles before code (reports/speedometer/m15-style-bindings.md section 1): Lit style = var() lookups walking the
  custom-property chain (66,938 lookups walked 74.07M nodes, substitute 51.8 % of style samples)
  [logs/012159-c62-sample-lit-style.log, logs/012442-c62-phases-lit-before.log]; jQuery bindings = innerHTML (node_set
  72.2 % of binding self time, 351 us/call; fragment parse 52 %, import 12 %, node-array growth memcpy 5.4 %)
  [logs/012638-c62-sample-jquery-binding2.log]. Tools: sample.sh BROWSER_SAMPLE_PHASE, per-binding table
  (timing.c, tests/measure/profile/bindings.py), libc names via maps copy, customs counters (timing.h).
- Host suites before (zig cc, tree d2757ed + timing-only edits): all suites failed 0; wpt_fast "passed 98 failed 237
  skipped 0 (regressions 0, improved 1)"; html5lib 6976/60 skipped, 1765/27 skipped [logs/012837-c62-host-tests-before.log].
- A (Lit style) fix: src/c/style.c custom-property chain gets a hash index (CustomIndex) at a head once
  CUSTOM_INDEX_RUN=32 entries sit above the previous index; entries carry an FNV-1a name hash. New test
  test_custom_property_index (style suite 84/0, ASan+UBSan 84/0) [logs/*-c62-style-suite.log]. Counters: 66,932 lookups
  walked 716,342 nodes (was 74,070,998), style 704.8 -> 355.1 ms one iteration [logs/013622-c62-phases-lit-after.log].
  Workload A/B, A = worktree of d2757ed, n=15 processes/side x 5 kept iterations [logs/013642-c62-ab-lit.log]:
  Lit-Complex-DOM min 445.6 -> 263.2 ms (0.591), median 456.7 -> 267.7 ms (0.586). Gate (-10 %) met.
- A gates: host suites identical counts except style 80 -> 84 (new test), wpt_fast "passed 98 failed 237 skipped 0
  (regressions 0, improved 1)" [logs/014630-c62-host-tests-a.log]; Speedometer 20/20 done, no error
  [logs/014910-c62-speedometer-suites-a.log]; site benches not worse (kagi/duckduckgo faster, others noise), duckduckgo
  arena +32.8 KB [logs/015028-c62-style-ab-a.log]. Committed as "m15: ..." (A).
- B step 1 (innerHTML parses into the page document, html_parse_fragment_into; test inner_html_in_place, html_tree 69/0 under ASan, passes on old code too): jQuery A/B min 1751.4 -> 1719.3 (0.982), median 1869.6 -> 1824.1 (0.976) [logs/021022-c62-ab-jquery-b1.log]; host suites identical counts [logs/015806-c62-host-tests-b1.log]. Below the 5 % gate alone; step 2 = run-based name/value appends in read_tag.
- B step 2 (read_tag name/value runs, append_name_run/append_value_run): host suites identical [logs/023127-c62-host-tests-b2.log];
  A/B under load (daily-learn Gradle tests, load avg ~4 on 2 cores) min 0.986 median 0.994 [logs/*-c62-ab-jquery-b2.log]:
  inconclusive under that load. Re-profile: node_set 351 -> 315 us/call under load [logs/025528-c62-sample-jquery-binding-b2.log].
- B step 3 (html_tokenizer_init copies runs between CRs with memchr; test cr_at_ends_and_doubled): host suites all
  failed 0, html_tokenizer 64 [logs/025713-c62-host-tests-b3.log]. Next: A/B + A/A for jQuery on B1+B2+B3.
- B steps 1+2+3 jQuery A/B vs d2757ed: min 1744.0 -> 1714.0 (0.983), median 1881.5 -> 1819.5 (0.967)
  [logs/025928-c62-ab-jquery-b3.log]; A/A same load: jQuery 0.995/1.004, Lit 1.032/0.988 [logs/025928-c62-ab-jquery-aa.log].
  Gate (-5 %) NOT met: B stops here; steps kept (outside the floor, suites identical), as their own commit.
  Speedometer 20/20 [logs/033848-c62-speedometer-suites-b.log]; html_parse 1.3-2.2x faster (google-home 1.3-1.4x, github 2.1-2.2x) on site fixtures
  [logs/034019-c62-style-parse-ab-b.log]; style+layout vs A commit within noise [logs/034834-c62-style-ab-b-wiki.log].
  Report: reports/speedometer/m15-style-bindings.md sections 3-4.
- APK: out/browser-m15.apk (0.15.0-m15, versionCode 24, 4007383 B, sha256 d71330e29786...; includes #61's QuickJS
  270b8c974a, objects rebuilt) [logs/035834-c62-build-m15.log]; checks 18/0 [logs/040058-c62-check-m15.log];
  download page m15 rendered (download-page/notes-m15.html) and verified, not published [logs/040137-c62-download-page-m15.log].
- Inbox re-read at end: no new entries after "2026-10-21 coordinator".

## #63 (worker w-16dbc9): per-URL bytecode cache on disk

- Start 2026-10-22 04:05 (VM clock). Inbox read up to "2026-10-21 coordinator" (next APK m16). Usage 46 % weekly.
- Measured before design (host gcc -O2, best of 5, /tmp/c63/rd.c): reading bytecode with source text kept is 15.6-18.8x
  faster than compiling (Nuxt entry 96.3 ms -> 5.13 ms, Angular 51.4 -> 3.29, React-Redux 31.2 -> 1.92); stripped
  18.4-23.4x. Decision: keep source text (Function.prototype.toString must not differ between visits).
- Red: tests/test_script_cache.c (hit/miss, toString and file:line kept, changed source, flipped byte, truncated file,
  other engine build, inline/small/non-URL not cached, module + import, cap with LRU) did not compile: no API
  [logs/040717-c63-red-script-cache.log].
- Built: src/c/script_cache.{h,c} (format, checksum before JS_ReadObject, LRU eviction by mtime), JsProcess.script_cache,
  js_seam.c run_classic / page_run_module / module_load through script_cache_compile; build.sh -DBROWSER_ENGINE_ID=SOURCE_ID.
  Engine patches (quickjs.c/.h, browser patch #63): JS_ResolveModuleKeepFailed; JS_ReadModule no longer loads imports
  while reading (it called the loader mid-read: deadlocked the first version, and a failed import freed a module others
  pointed at, the bug #53 shape). Suite script_cache 14/0, under ASan+UBSan 14/0 (incl. a cached module whose import
  fails, then comes back).
- JNI JsEngine.processSetScriptCache / processScriptCacheStats; MainActivity: getCacheDir()/scripts, cap 64 MB
  (SCRIPT_CACHE_BYTES); SiteProbe -Dprobe.scriptCache; phases.sh / speedometer-suites.sh SCRIPT_CACHE=<dir>.
  Host suites all failed 0, script_cache 14 [logs/044232-c63-host-tests-2.log].
- Measured (host, VM under daily-learn load ~4-5): Speedometer workloads through the real runner, timing build
  [logs/043119-c63-phases-cache.log]: Editor-CodeMirror compile 281.4 ms (13 compiles) -> visit 2/3 cache read 18.6 /
  22.3 ms (11 hits) + 0.1 ms compile = 12.6-15.1x; NewsSite-Nuxt 274.3 ms -> 12.1 / 13.2 ms = 20.8-22.7x. First-visit
  write cost 44.1 ms (CodeMirror, 4.1 MB, 11 files) / 15.0 ms (Nuxt, 1.3 MB).
  All 20 workloads cold then warm with one cache: 40/40 done, no error; cache 56 files, 20,140,021 B
  [logs/043306-c63-speedometer-suites-cache.log].
  Site fixtures, 5 rounds, one JVM per visit [logs/043918-c63-script-cache-sites-5.log], tests/measure/script_cache.sh.
  Medians of 5, scripts ms no cache / visit 1 / visit 2: dotnet 464.0/540.9/403.5, facebook 489.2/573.0/240.4,
  google-signin 262.1/266.7/109.3, kagi-home 1.1/2.6/1.0, marginalia 0.8/1.5/0.8, wikipedia-portal 15.8/14.2/11.8.
  Timing breakdown dotnet+facebook [logs/050555-c63-sites-timing-breakdown.log]: compile 613.4 ms -> visit 1 597.4 +
  77.0 write -> visit 2 122.1 + 63.6 read (17 hits).
- ASan+UBSan all suites failed 0, script_cache 14, JsEngineTest/DomTest skipped (SANITIZE set, as always); the one
  SEGV report is test_error_log's deliberate crash child [logs/044424-c63-asan.log].
- Report reports/js-engine/bytecode-cache.md; VENDORED.txt patch notes. Committing "#63: ...".
- APK: out/browser-m16.apk (0.16.0-m16, versionCode 25, 4015575 B, sha256 0137d7b68e4d...; engine id f8034945e36e5527
  in libbrowser.so) [logs/050636-c63-build-m16.log]; checks 18/0 [logs/050855-c63-check-m16.log]; download page m16
  rendered (notes-m16.html) and verified, not published [logs/050906-c63-download-page-m16.log]. Inbox re-read: no new entries.

## #64 (worker w-16dbc9): WPT round, CSS table layout

- Start 2026-10-22 05:10 (VM clock). Inbox read up to "2026-10-21 coordinator" (next APK m17). Usage 47 % weekly.
- Corpus: ~/tools/wpt 819e9fa (unchanged). Its sparse checkout has css/CSS2/tables (1235 files, 5.2 MB) but not
  css/css-tables; this round stays on the pinned paths (CSS2/tables plus table-using CSS2 tests elsewhere).
- Baseline (tree a7b47dc, out/host lib from run.sh): css/CSS2/tables "ran 374 tests in 27 s: 92 passed, 282 failed, 0 skipped"
  [logs/051014-c64-wpt-tables-before.log] -> reports/conformance/tables/before.{md,json.gz}; all css dirs "ran 12494 tests in
  1107 s: 5584 passed, 6910 failed, 91 skipped; subtests 6562 passed 13336 failed" [logs/*-c64-wpt-css-before.log] ->
  reports/conformance/tables/css-before.*. Failing groups in CSS2/tables: table-anonymous-objects 135 (27 pass),
  fixed-table-layout* 54, collapsing-border-model 12, caption-side-applies-to 11, empty-cells-applies-to 8,
  table-vertical-align-baseline 8, separated-border-model 7, height-width-(inline-)table 12, border-conflict-element 5, ...
  Screens before: tests/screens-fixtures.sh -> reports/conformance/tables/screens-before/ [logs/051425-c64-screens-before.log].
- Round 1 (anonymous table objects, CSS 2.1 17.2.1): table box tree from a sibling range (anonymous rows/cells,
  range_layout for anonymous cell content), runs of table parts outside tables get anonymous tables (block) or
  anonymous inline-table atoms (is_box 7); display values inline-table, table-header/footer-group, table-caption,
  table-column(-group); caption-side; caption min-content widens the table; header first / footer last; first-row
  baseline. Red list reports/conformance/tables/r1-anonymous-red.txt: 0/135 -> 105/135 [logs/054127-c64-r1-anon.log];
  CSS2/tables 92 -> 208. Fixes found on the way: floats in anonymous cells (close_context_floats), cell-less tables are
  tables (captions only), layout_children single style lookup + lazy parent lookup (HN layout +6 % -> within noise),
  anonymous-table paths noinline (DomTest hostile fixture overflowed the 1 MB JVM stack: 2112 vs 1440 B per nesting
  level with zig clang -O1; now as before).
- Round 2 (table-layout: fixed, <col>/<colgroup> widths): CSS2/tables 208 -> 215.
- Round 3 (border-collapse model 17.6.2: conflict resolution over cells/rows/groups/columns/table, half-line borders,
  lines painted by the table; empty-cells: hide; out-of-flow table children; replaced elements never table parts;
  fixed columns after max/min-width): CSS2/tables 215 -> 257, newly failing 0. layout suite 169 -> 174
  (test_table_model) [logs/072515-c64-host-tests-r3.log].
- Full validation chain running: logs/073437-c64-*.
- Validation of rounds 1-3 [logs/073437-c64-*]: host suites all failed 0 (layout 174, wpt_fast "passed 99 failed 236
  skipped 0 (regressions 0, improved 2)"); all css "ran 12494 tests: 5867 passed, 6627 failed, 91 skipped; subtests 6560
  passed 13338 failed" (before 5584 / 6562): newly failing 8 = vertical-align-baseline-009 (caption min-content breaks
  between inline elements: line-breaking gap, not tables), 6 display-contents-*table* (display: contents is not
  supported; they passed while nothing was a table), css3-selectors-lang-002 (flaky: passes 3/3 alone);
  Speedometer 20/20 no error; screens vs before: hackernews/github/dotnet/google-home/kagi same, wikipedia figure is
  now a table with its caption below (offline image is a broken alt box, so narrow), marginalia and wikipedia-portal
  changed (to inspect next). Style+layout: hackernews layout +5-7 % (~+110 us, call counts identical: per-cell overhead
  of the table model), others within noise [logs/073437-c64-style-ab-r3.log, logs/080051-c64-style-ab-r3b.log].
  default.profraw (untracked artifact) moved to logs/artifacts/.
- Round 4 (captions outside the table box, 17.4): CSS2/tables 257 -> 267; all css 5878 passed (before 5584), newly
  failing the same 8 (lang-002 order-dependent: passes alone) [logs/080940-c64-wpt-css-r4.log]; host suites failed 0;
  Speedometer 20/20; screens: wikipedia-portal back to identical. wpt_fast expectations refreshed
  [logs/082948-c64-wpt-fast-expect.log]. Report reports/conformance/wpt-tables.md (stop rule reached).
- APK: out/browser-m17.apk (0.17.0-m17, versionCode 26, 4048343 B, sha256 33bb32e118a0...) [logs/083138-c64-build-m17.log];
  checks 18/0 [logs/083225-c64-check-m17.log]; download page m17 rendered and verified, not published [logs/083239-c64-download-page-m17.log].

## #65 (worker w-91a9f9): bytecode cache writes off the JS thread

- Start 2026-10-22 10:35 (VM clock). Inbox read up to "2026-10-21 coordinator" (next APK m18; brief: no APK unless #66 is
  cancelled). Usage 54 % weekly.
- Write-path pieces, host gcc -O2, medians of 15 (tests/measure/script_cache_write_bench.c) [logs/103732-c65-write-bench.log]:
  google-signin 1.2 MB: compile 131.1 ms; JS_WriteObject with source 8.42 ms (3.5 MB) / stripped 4.72 ms (1.17 MB); copy
  1.58; source hash 0.30; checksum 0.91; file write + rename 2.78; read with source 8.34 / stripped 5.94. facebook 1.1 MB:
  compile 136.5; write 10.06 / 5.06; copy 2.07; checksum 0.88; file 2.64; read 9.22 / 6.88. Nuxt entry: 100.8; 3.83 / 3.28;
  read 3.19 / 2.85. So JS_WriteObject alone is 3-8 % of compile; the checksum + file write another 2-3 %.
- Red harness: tests/measure/script_cache_first_visit.{sh,py} (A/A no-cache sides give the noise floor, n=15/side,
  rotating order; JS-thread compile + cache read + cache write from the timing build). Smoke 1 round
  [logs/103926-c65-first-visit-smoke.log]. Baseline (tree 733032f) running: logs/104048-c65-first-visit-before.log.
- Baseline (red) [logs/104048-c65-first-visit-before.log, verdict .verdict.txt]: JS-thread script ms medians n=15/side,
  no-cache a / no-cache b / visit 1 / visit 2: CodeMirror 172.0 / 170.8 / 217.8 (write 35.5) / 19.6 -> first visit
  +26.6 %, floor +-5.8 %: FAIL; Nuxt 190.0 / 189.5 / 204.5 (write 12.0) / 10.8 -> +7.6 %, floor +-4.0 %: FAIL; sites
  655.7 / 667.4 / 740.6 (write 90.4) / 208.1 -> +12.9 %, floor +-3.0 %: FAIL. Workloads failed 3 of 3.
- Red unit tests: tests/test_script_cache.c new cases (queued write, pending key not queued twice, full queue drops,
  close finishes queue, leftover .tmp removed, concurrent write vs read of one key) do not compile against the old cache
  (no flush/pause API, no queued/dropped stats) [logs/104944-c65-red-script-cache.log]. The concurrent case is a guard
  for the new design (old writes were synchronous), not a reproduction.
- Writer thread: src/c/script_cache.c queue_write (JS thread: JS_WriteObject, source hash, copy into a malloc'd file
  buffer, queue) / writer_main + write_job + evict (writer: checksum, write to a per-cache .tmp, rename, eviction, startup
  .tmp cleanup and scan; nice 10). Lock never held across I/O, hashing or JS_ReadObject. Queue 16 files / 32 MB, drop on
  full. Stats dropped + queued (JNI array 7 -> 9). No fsync (reason in the file header). Suite script_cache 23/0, run
  3x [logs/105027-c65-script-cache-suite.log].
- v1 measured (JS_WriteObject + copy + source hash still on the JS thread; checksum, file write, eviction on the writer)
  [logs/105038-c65-first-visit-writer.log + .verdict.txt]: CodeMirror visit 1 write 28.7 ms (was 35.5), +17.1 % vs
  floor +-5.4 %: FAIL; Nuxt write 8.7 (was 12.0), +2.5 % vs +-7.3 %: PASS; sites write 73.1 (was 90.4), +8.5 % vs
  +-2.9 %: FAIL. So JS_WriteObject is not cheap on the JS thread (in the app it costs more than in the micro-bench:
  28.7 ms for CodeMirror's 4.1 MB). v1 kept as snapshots/script_cache.c.c65-v1-serialize-on-js-thread.
- v2: the JS thread queues a copy of the source; the writer compiles it again in a runtime of its own (imports are empty
  stub modules: a module's bytes name imports by specifier), JS_WriteObject, checksum, write, rename, evict. Writer stack
  4 MB (QuickJS stops at 1 MB). Queue 32 scripts / 32 MB of source.
- v2 measured, GREEN [logs/110013-c65-first-visit-v2.log + .verdict.txt]: JS-thread script ms medians n=15/side,
  no-cache a / b / visit 1 (write = the source copy) / visit 2: CodeMirror 171.9 / 168.7 / 175.9 (2.3) / 19.5 -> +2.3 %,
  floor +-5.1 %: PASS; Nuxt 186.9 / 186.4 / 193.1 (0.9) / 11.2 -> +3.3 %, floor +-5.0 %: PASS; sites 663.8 / 662.9 /
  652.4 (3.9) / 198.1 -> -1.7 %, floor +-2.5 %: PASS. Workloads failed 0 of 3. Second visit unchanged (before: 19.6 /
  10.8 / 208.1). End to end per fixture (PageScripts.run, visit 1 vs no-cache a): dotnet 409.6 vs 407.1 (before 434.4
  vs 405.8), facebook 448.9 vs 443.3 (before 482.4 vs 442.9), google-signin 212.3 vs 232.3 (before 245.2 vs 229.4).
  Suite script_cache 23/0 x3 [logs/110002-c65-script-cache-suite-v2.log].
- Source-text decision, measured with a stripped variant (JS_WRITE_OBJ_STRIP_SOURCE: toString broken, measurement only)
  [logs/110948-c65-first-visit-v2-stripped.log + .verdict.txt], visit 2 JS-thread ms with source -> stripped:
  CodeMirror 19.5 -> 16.2 (read 19.4 -> 16.1), Nuxt 11.2 -> 9.5, sites 198.1 -> 164.4 (read 71.0 -> 45.9); cache on disk
  stripped: CodeMirror 2,870,599 B (11 files), Nuxt 927,286 B, sites 4.36-4.58 MB (with source, #63: 4.1 MB / 1.3 MB /
  14.49 MB). Decision: drop the copies, keep toString: engine patch #65 (quickjs.c/h) JS_WriteObjectWithSourceOffsets
  writes each function's source as offset+1 into the script (memcmp-checked, else the text inline);
  JS_ReadObjectWithSource points every function's source into one refcounted copy of the script (JSSharedSource; the
  reader holds a ref until done, each function one). Cache FORMAT_VERSION 2.
- Red: function_sources test (toString of nested/class/getter/static/arrow/method/async/generator/anonymous equal across a
  cached visit; no function text in the file) FAILS on v2 (cache_file_holds_no_function_text)
  [logs/112433-c65-function-sources-v2.log], passes with the patch: suite 25/0 [logs/112434-c65-function-sources-new.log].
- Validation: host suites all failed 0, script_cache 25 (others as #64: layout 174, web_globals 327, html5lib tokenizer
  6976/0/60 and tree 1765/0/27 skipped = the pre-existing CDATA/xmlViolation/script-off cases, wpt_fast 99/236/0
  regressions 0), Java JDK 21.0.12.1 [logs/112447-c65-host-tests.log]; ASan+UBSan (gcc) all failed 0, script_cache 25,
  JsEngineTest/DomTest skipped (SANITIZE set, as always), the one SEGV report is test_error_log's deliberate crash child
  [logs/112729-c65-asan.log]; NDK aarch64 compile of script_cache/js_seam/jni_bridge (-Werror) and quickjs.c ok
  [logs/114305-c65-ndk-compile-check.log]. VENDORED.txt patch 3 notes. Committing "#65: ...".
- Final code (f002623) A/B [logs/114506-c65-first-visit-final.log + .verdict.txt]: CodeMirror 174.3 / 173.9 / 180.9
  (write 2.3) / 18.7 -> +3.8 %, floor +-5.3 %: PASS; Nuxt 182.5 / 180.9 / 191.4 (write 1.0) / 11.4 -> +4.9 %, floor
  +-4.2 %: FAIL (by 0.7 points); sites 655.7 / 663.7 / 652.4 (write 4.1) / 177.7 -> -0.5 %, floor +-3.3 %: PASS.
  Cache on disk: CodeMirror 2,880,158 B (11 files; 4.1 MB with text), Nuxt 932,726 B (1.3 MB), sites 4.42-4.64 MB
  (14.49 MB). Second visit sites 208.1 -> 177.7 ms (read 71.9 -> 51.9).
- Why Nuxt's compile is slower on visit 1 although the JS thread's cache work is 1.0 ms: the writer compiling in
  parallel on this 2-vCPU VM. Variant with the writer held until process close (temporary flag, removed)
  [logs/115540-c65-first-visit-writer-paused.log]: Nuxt visit 1 compile 182.8 vs no-cache 184.1 (-0.2 % total), PASS
  all 3. Visit-1 compile vs no-cache with the writer running: Nuxt +2.8 / +3.3 / +4.3 % over three runs, paused -0.7 %.
- Write-path micro-bench with the offsets format [logs/114450-c65-write-bench-offsets.log]: google-signin write 8.65
  (text) / 5.25 (stripped) / 6.94 ms (offsets), file 3,516,230 / 1,174,867 / 1,194,160 B, read 10.42 / 8.01 / 8.38 ms.
- Report: reports/js-engine/bytecode-cache.md section "#65" (red/green table, source-text decision with numbers, sharp
  edges); NOTES.md "#65 notes". No APK: #66 is queued, not cancelled. Inbox re-read: new entry "2026-10-22 owner (via
  coordinator)" (core self-contained C; #67 page-load orchestration into C, #68 Win32 skin) does not change this item;
  noted in the report that the writer thread uses pthreads (the Win32 skin needs a thread/lock for script_cache.c).
- test262 subset on the patched engine (tests/test262/run.sh, upstream 270b8c974a checked out to /tmp/c65/qjs)
  [logs/120734-c65-test262.log, .out, .errors]: error lines 9, identical to #61's (reports/js-engine/c61-test262-after.errors).
  Result: 9/18115 errors, 113 skipped

## #66 (worker w-91a9f9): Hacker News layout cost from table layout (#64)

- Start 2026-10-22 12:2x (VM clock). Inbox read up to "2026-10-22 owner (via coordinator)". Usage 56 % weekly.
- Harness: tests/measure/layout_ab.{sh,py} (style_bench per process, 21 first frames per site; 15 rounds rotating base /
  new / base again for an A/A floor; style_bench now also prints a per-run layout median). Base = /tmp/c66/base (git
  worktree at ada8d8c = f2cc186~1).
- Red [logs/121113-c66-layout-ab-before.log + .verdict.txt]: hackernews layout 1847.8 -> 1953.2 us (+5.7 %, A/A +0.1 %,
  floor +-0.9 %): SLOWER; style +0.2 % (noise); wikipedia layout +1.7 % (floor 1.8), kagi +2.4 % (floor 2.6).
- Profiling: gprof (10 ms ticks, mcount) too coarse; wrote tests/measure/profile/pc_sampler.{c,py} (LD_PRELOAD,
  100 us CLOCK_MONOTONIC timer, PCs symbolized with addr2line -i so inlined code is charged to itself; --lines for
  per-source-line). Top-level table phases (instrumented copies, /tmp): base measure 1.21-1.23 ms + rows 0.62-0.64 per
  frame, new +75 / +40 us: the whole HN layout is inside one outer table.
- Fix 1: layout_block zeroed a TableGrid (80 -> 184 bytes in #64) for every block, ~2300 a frame; sampled 32.6 us/frame
  at layout.c:5730 (base: 4.8 us). table_collect zeroes it already; removed (src/c/layout.c layout_block). A/B
  [logs/122729-c66-layout-ab-memset.log]: hackernews layout +5.7 % -> +2.0 % (floor +-1.1 %), still SLOWER.
- Tried: cell_layout split into an inlinable fast path for element cells in the separate model. A/B
  [logs/123259-c66-layout-ab-cellpath.log]: hackernews layout +2.5 % (floor +-1.1 %), no gain over fix 1 within
  run-to-run drift; reverted (smallest diff). Sampled remainder (pc_sampler, 4 interleaved runs x 2000 frames each side):
  spread over the table model's per-element and per-cell steps: layout_children/layout_element split + table-part
  check ~+15 us, table_part/collect ~+7, Layout 24 bytes bigger (collapsed_node/border) copied by sublayout_begin
  ~+6, table_rows ~+5, cell wrappers ~+5; no single item over ~10 us.
- Coordinator (mid-item): finish #66 as briefed, then exit the worker loop (no next claim).
- Final A/B (memset fix only) [logs/123739-c66-layout-ab-final.log + .verdict.txt]: hackernews layout 1885.0 -> 1936.2 us
  +2.7 % (A/A -0.0 %, floor +-1.5 %): SLOWER (gate not met; before the fix +5.7 %). Other rows within noise: hackernews
  style +0.6 %, total +2.3 % (floor 2.7); wikipedia layout -0.3 %; kagi layout +1.2 % (floor 1.4).
- Validation: host suites failed 0 (layout 174, DomTest 21 incl. the hostile nesting fixture, wpt_fast "passed 99 failed
  236 skipped 0 (regressions 0, improved 0)"), JDK 21.0.12.1 [logs/123906-c66-host-tests.log]; WPT css/CSS2/tables "ran
  374 tests: 267 passed, 107 failed, 0 skipped" [logs/124213-c66-wpt-tables.log], --diff vs #64 after: newly passing 0,
  newly failing 0 [logs/124245-c66-wpt-tables-diff.log]; Speedometer 20/20 done, no error
  [logs/124326-c66-speedometer-suites.log] (the script's exit 1 is its last iteration's empty error grep under
  pipefail, not a failure); stack per nesting level unchanged: zig -O1 frames layout_block 1296, subtree_layout 640,
  layout_element 144, layout_children 128 B before and after (objdump prologues, /tmp/c66/frames.py).
- APK: out/browser-m18.apk (0.18.0-m18, versionCode 27, 4068823 B, sha256 078a3e65b4af...; sources c6da149c34bb30a0;
  includes #65's cache writer and engine patch 3, and #66) [logs/124524-c66-build-m18.log]; checks 18/0
  [logs/124718-c66-check-m18.log]; download page m18 (download-page/notes-m18.html) rendered and verified (network
  calls False, zip member sha256 matches), not published [logs/124727-c66-download-page-m18.log].
- Report: reports/conformance/wpt-tables.md "Follow-up #66"; NOTES.md "#66 notes". Inbox re-read: no entries after
  "2026-10-22 owner (via coordinator)". Worker exits after #66 (coordinator).

## #71 (worker w-f215b0): macOS toolchain spike (branch mac, worktree ~/projects/browser-wt/mac)

- 12:45 start. claude-usage: weekly all-models 57 % (guard 95 %), session 8 %. Read JOB-RULES.md, NOTES.md,
  INBOX.md (worktree copy, then the main tree's newer copy up to "2026-10-22 12:45 coordinator: lane browser-mac").
- Toolchain facts checked by hand (no log, interactive): zig 0.17.0 `-target aarch64-macos.11.0` and
  `x86_64-macos.11.0` link plain C against zig's libSystem.tbd (SDKSettings "27.0"); default minos is 15.0, 11.0 is
  accepted for both, aarch64 10.15 is not (no arm64 headers before 11). Predefined: `__OBJC_BOOL_IS_BOOL` 1 on arm64,
  0 on x86_64 (BOOL is bool vs signed char); `__BLOCKS__` on both. libSystem.tbd exports dlopen/dlsym, libdispatch,
  _Block_copy/_NSConcrete*Block but not libobjc. aarch64 output carries LC_CODE_SIGNATURE (256 B for a 50 KB hello);
  x86_64 output has none. NDK r30 has llvm-objdump/llvm-nm/llvm-readobj (Mach-O capable), no lipo/otool/codesign.
- 12:55 probe written: src/platform/macos/probe.c (window + CoreText into our BGRA pixels + key/mouse/scroll +
  NSURLSession fetch, everything above libSystem by dlopen/dlsym, objc_msgSend cast per call, no blocks created).
  First compile, both archs, -Wall -Wextra -Werror: ok, imports only libSystem (llvm-nm -u: dlopen, dlsym,
  pthread_*, malloc, snprintf, ...) [logs/125501-c71-probe-compile-first.log]. A symbol missing from
  libSystem.tbd fails the link (checked by hand with an undefined function: "error: undefined symbol").
- libobjc prototypes (OBJC_FUNCTIONS, 7) + BOOL/NSInteger/NSUInteger vs zig's objc headers: _Static_assert TU,
  both archs ok [logs/125625-c71-objc-prototype-check.log; 125620 is my first attempt, missing an include].
- Alternative checked: hand-written .tbd stubs (libobjc + AppKit.framework) link with zig, LC_LOAD_DYLIB
  entries appear for both archs (interactive, /tmp/macspike/tbd). Kept dlopen; reasons in reports/mac/toolchain.md.
- scripts/macos-tool.py (lipo / check / zip / plist; Linux has no lipo, otool, codesign) and
  scripts/build-macos.sh. Build [logs/130231-c71-build-macos.log]: arm64 70,704 B, x86_64 45,267 B, universal
  136,240 B, zip out/browser-mac-probe.zip 34,475 B sha256 acd0dfd5...; arm64 slice: LC_CODE_SIGNATURE present,
  CodeDirectory v0x20400 flags adhoc|linker-signed, sha256, 16 KB pages, 5/5 page hashes re-computed and
  matching, identifier 'browser-probe', no special slots (Info.plist not bound), no CMS blob; x86_64 unsigned.
  minos 11.0, sdk 27.0, classic dyld binding, only /usr/lib/libSystem.B.dylib. `file` and llvm-objdump
  --universal-headers agree on the fat header.
- Checker negative test [logs/130021-c71-checker-negative.log]: one flipped byte in page 1 -> "4/5 match",
  FAILED, exit 1; an unsigned slice marked required -> FAILED, exit 1.
- Determinism: two builds in a row give byte-identical zip and universal binary
  [logs/130139-c71-build-macos.log, 130142-c71-build-macos-repeat.log]. Then found the binaries carried the
  debug map (stabs with /home/meliksah/... and zig cache paths); build now links with -Wl,-S (symbols kept,
  116 in arm64) and fails if $HOME appears in a binary [logs/130231-c71-build-macos.log].
- Nothing has run: there is no macOS here. Owner checklist: reports/mac/run-checklist.md (also in the zip).
- 13:08 probe hardening (desk review, nothing can run): framework dlopen falls back to the versioned install name
  (Versions/A or C) with a stderr line; glyph path caches the last CoreText fallback font (counter shown on screen)
  so the render time is not dominated by CTFontCreateForString; runtime self-check: 71 message casts (every
  selector the probe sends, cross-checked by script: 0 sent-but-missing, 0 extra) compared with
  method_getTypeEncoding on the Mac, run quietly before the window and verbosely with `--self-check`. Three more
  libobjc functions (class_getInstanceMethod, class_getClassMethod, method_getTypeEncoding) are in the header check:
  10/10 match [logs/130820-c71-build-macos.log]. Encoding normalizer host test, both BOOL flavours: 11 passed,
  0 failed each (gcc 14.2 host; runtime strings written in method_getTypeEncoding's shape, not captured from a Mac;
  test source appended to the log) [logs/130755-c71-normalize-encoding-host-test.log].
- Build [logs/130820-c71-build-macos.log]: arm64 71,152 B, x86_64 49,768 B, universal 153,072 B, zip 38,547 B
  sha256 2a44e0e5...; arm64 signature 5/5 page hashes. Checklist step 4 now starts with --self-check.
- 13:14 feasibility of the real skin's core, aarch64-macos.11.0, -O1, zig cc, objects in /tmp/macspike/core
  [logs/130932-c71-core-compile-aarch64-macos.log]: QuickJS-ng (4 files) and 18 of 19 src/c files (jni_bridge.c
  skipped: JNI) compile unchanged. script_cache.c fails: src/c/script_cache.c:39 includes <sys/syscall.h>
  unconditionally (its only use, :355, is already under #ifdef __linux__), and :219 reads stat.st_mtim (macOS:
  st_mtimespec). With a throwaway shim for both (not committed) the 21 objects link into a 1,915,160 B dylib whose
  103 imports all resolve in libSystem.tbd [logs/131341-c71-core-link-aarch64-macos.log; 131319 and 131331 are the
  attempts that found the two gaps]. Not fixed here (core code, other lanes edit src/c): listed for the skin item.
- 13:16 reports/mac/toolchain.md written (what works, what is believed + which checklist step settles it, signing,
  platform-interface -> macOS API table for the skin, order of work, sharp edges); NOTES.md "#71 notes". Final build
  [logs/131537-c71-build-macos-final.log]: 0.7 s warm, zip 38,547 B sha256 2a44e0e5..., same bytes as 130820.
  Inbox re-read (main tree copy): nothing after "2026-10-22 12:45 coordinator: lane browser-mac added".
## #70 raster: C software renderer for the display list (worker w-7c5518, branch raster, 2026-10-22)

- 12:42 start. Worktree ~/projects/browser-wt/raster at 9fd4c37, clean; nothing on disk from the earlier worker (no
  raster.c, no reports/windows), so fresh start. claude-usage: weekly 57 % (guard 95 %). Inbox read up to the main
  checkout's "2026-10-22 coordinator: parallel lanes" (this worktree's INBOX.md stops at 2026-10-21; the 2026-10-22
  entries are uncommitted in ~/projects/browser/INBOX.md). VM 2 cores, other lanes running: benches state the A/A floor.
- Plan: src/c/raster.{h,c} (list -> premultiplied BGRA, frame arena scratch, glyph/image callbacks); tests/test_raster.c
  (units); tests/raster_fixtures.c + tests/RasterReference.java (new test-only file; no existing Java touched) for the
  Java2D pixel diff; tests/measure/raster_bench.c; reports/windows/raster.md.
- 12:55 src/c/raster.{h,c} first version compiles clean (zig cc and gcc, -Wall -Wextra -Werror). Format additions in
  src/c/layout.h: DISPLAY_BORDER (10, styles + radii per side) and DISPLAY_OPACITY / OPACITY_END (11/12), drawn by
  raster.c, NOT emitted by layout.c (DisplayList.java throws on unknown kinds; Java is out of scope for #70).
- 12:56 tests/test_raster.c: first run 87/13/0 [logs/125513-raster-units-first.log]: curve areas 0.4 % short (inscribed
  chords at 0.2 px flatness) + 5 wrong expectations of mine; after flatness 0.05 for arcs, area-preserving circle
  polygons and fixed expectations: passed 100 failed 0 skipped 0 [logs/125639-raster-units.log]; gcc ASan+UBSan
  100/0/0 [logs/125645-raster-units-asan.log], + float-cast-overflow 100/0/0 [logs/125655-raster-units-asan-floatcast.log].
- 13:00 pixel diff vs Java2D (tests/raster-diff.sh: tests/raster_fixtures.c lays out 11 site fixtures, HTML + saved
  sheets, no scripts; tests/RasterReference.java paints the same .bdl with Screenshot.render). Finding: every large
  difference on hackernews was a 1 px RECT_OUTLINE; Java2D's default stroke control moves strokes half a pixel
  (verified: 2 px line at 2x = 127/0/128 default vs 0/0 with STROKE_PURE, which is what raster.c and Skia draw).
  Strokes now a separate bucket. Octocat edge pixels 9-25/255 off: cubic flatness 0.1 -> 0.05 px. Remaining
  differences: Marlin's 8 sub-rows per pixel (edge at y 783.3125: exact 175, Java2D 191) and one pixel at a
  self-crossing path (github-1920 192,1165: 14 vs 79; the area-accumulation approximation). All 22 fixture/width
  runs pass at 8/255 for 99.9 % of non-text, non-stroke pixels [logs/130701-raster-diff-all.log]; default set to
  16/255 for 99.99 % (the Marlin quantization bound).
- 13:13 full host suite (zig cc) all suites failed 0: raster 100/0/0, layout 174, html5lib tokenizer 6976/0/60 and tree
  1765/0/27 skipped (the existing CDATA/xmlViolation/script-off cases), wpt_fast 99 passed / 236 known / 0 regressions,
  PageTest 73, SessionTest 32, JsEngineTest 61, DomTest 21 [logs/125715-host-tests.log]. Committing "#70: raster.c ...".
- 13:14-13:17 optimization pass (measured, tests/measure/raster_bench.c, 3 runs, load ~0.8-2, direction only): cells
  between a row's edge ranges filled as spans; fast_floor/fast_ceil (floorf is a libm call on SSE2 x86-64); per-column
  sample tables + packed bilinear; bevel instead of a circle where a join's round/miter part is < 1/50 px. gcc -O2,
  per item before -> after: round rect 100x40 30.0 -> 15.2 us, image 64->100x100 324 -> 125 us, pattern 16 px over
  200x100 138 -> 55 us, border 100x40 53 -> 24 us, 24 px icon 2 px stroke 109 -> 71 us. Translucent fill: gcc -O2 4.17
  ns/px (blend_span left scalar by gcc's very-cheap vectorizer model), clang -O2 1.25 ns/px. Units 100/0/0
  [logs/131614-raster-units.log].
- 13:18 coordinator message (bug hunt m17 note N1: PATH items carry inf; raster.c must reject/clamp before scan
  conversion, no float->int overflow, no giant edge tables, red test). N1's own cases (inf from 1e39, scale(1e30)) were
  already clamped (tests path_with_inf_point, path_scaled_past_float_range pass on the old code too). Found and fixed:
  (1) an edge with a denormal height and a large width: dx/dy = inf, x = 0 * inf = NaN, (int)NaN indexes cells[] —
  RED: SIGSEGV in a forked child (zig cc), UBSan "nan is outside the range of int" at fast_floor (gcc)
  [logs/132018-raster-n1-red.log]; fix: slope stored per edge at add_edge, non-finite slope -> edge dropped (its
  height < 1e-31 px), x clamped to the edge's x range. (2) No bound on edge tables: RASTER_MAXIMUM_EDGES 2^19 points
  and edges per shape, over it the shape is dropped and counted (RasterStats.dropped) — RED without it: dropped 0,
  159 MB scratch [logs/132319-raster-n1-red-variants.log]. (3) Cubics whose hull misses the clip (grown by 4 stroke
  half-widths: a miter tip's reach) flatten to their chord — RED without it: 32.5 MB scratch, stroke dropped
  [logs/132404-raster-n1-chord-red-green.log]. Also caught by the sanitizer: my fast_floor change had made the hostile
  text item (x NaN) a NaN->int cast; text with a non-finite pen or a glyph over 16384 device px is now skipped (never
  committed). Green: raster 106/0/0 zig cc and gcc ASan+UBSan+float-cast-overflow [logs/132404-raster-n1-chord-red-green.log].
- 13:24 pixel diff after both: 22/22 PASS at 16/255 for 99.99 % (worst kagi-1920 99.9998 %; exact-match shares equal to
  before the optimizations) [logs/132427-raster-diff-all.log]. Committing "#70: raster speed pass; N1 ...".
- 13:26 bench [logs/132629-measure-raster.log] (21 runs, gcc and clang -O2, two passes each, load 2.4-3.1): per-frame and
  per-item tables in reports/windows/raster.md; clang pass 2 disturbed (frames up to 2x pass 1), disregarded. Bench bug
  found and fixed: the scroll sweep overwrote the top frame's stats (glyph/culled/paths/scratch columns of that log
  are the sweep's last frame; ms columns are right).
- 13:30 covering-rect skip (the last opaque, unclipped, ungrouped rect covering the whole target hides every earlier item
  and the background fill). Units 113/0/0 zig cc and gcc ASan+UBSan+float-cast [logs/133022-raster-units-covering.log];
  red on bd9170c: covering_rect_skips_what_it_hides, fixed_layer_rect_covers [logs/133042-raster-covering-red.log].
  A/B clang -O2, A B A B x 21 runs [logs/133103-measure-raster-covering-ab.log, .verdict.txt]: A/A floor up to 80 %
  under load, so the claim is conservative: in all 27 rows the slowest B median beats the fastest A median, by 15.7 %
  (wikipedia-portal @2.625x) to 73.5 % (github @1920). Pixel diff unchanged, 22/22 PASS [logs/133348-raster-diff-all.log].
- 13:35 tests/run.sh gains suite raster_diff (hackernews, github, kagi at both sizes; skipped without the fonts or under
  SANITIZE). Full host suite failed 0: raster 113/0/0, raster_diff 6/0/0, layout 174, html5lib 6976/0/60 and 1765/0/27
  skipped (existing), wpt_fast 99/236 known/0 regressions, js_seam 43, PageTest 73, SessionTest 32, JsEngineTest 61,
  DomTest 21; clang 22.1.8, OpenJDK 21.0.12.1 [logs/133539-host-tests.log].
- 13:40 reports/windows/raster.md written (+ two crops in reports/windows/raster/), NOTES.md "#70 notes". Inbox re-read
  (main checkout): 12:45 entry adds lane browser-mac (#71) building on raster.c after #70; no change to this item.
  Committing "#70: covering-rect skip, raster_diff suite, report".
## #67 (worker w-58b4c0): page-load orchestration from Java into C

- Start 2026-10-22 12:48 (VM clock). Inbox read up to "2026-10-22 12:45 coordinator" (lane browser-mac). Usage 57 % weekly
  (claude-usage), under the 95 % guard. Read JOB-RULES.md, INBOX.md, NOTES.md.
- Baseline host suites at ab1cfa3 [logs/125324-c67-host-tests-baseline.log]: all "failed 0"; arena 18, html_tokenizer 64,
  html_tree 69, layout 174, css 25, style 84, cookies 27, forms 62, selector 69, html5lib_tokenizer 6976 (skipped 60),
  html5lib_tree 1765 (skipped 27), js_seam 43, js_dom 93, js_lifetime 20, js_timers 30, js_events 45, js_scripts 34,
  js_forms 43, js_frames 31, images 73, web_globals 327, error_log 17, script_cache 25, PageTest 73, SessionTest 32,
  JsEngineTest 61, DomTest 21, wpt_fast "passed 99 failed 236 skipped 0 (regressions 0, improved 0)"; JDK 21.0.12.1.
- Findings before design (read, not measured): orchestration lives in MainActivity.navigate/showPage/adoptPage/
  runPendingScripts/afterScript/pollNet/startStream/loadFrame/pumpImages/loadImage (MainActivity.java:1192-2311), Page.java
  (fetch: headers, cookies via 2 JNI calls per hop, manual redirects, charset, 5 MB cap), PageScripts.java, Session.java,
  PageStore.java, Tab.java; module imports and sync XHR call back into Java on the JS thread (jni_bridge.c:469, 505).
  ImageDecoder (MainActivity.java:2316-2342) decodes exactly what image_needs_platform_decoder (src/c/image.c:41) routes
  there: WebP (RIFF/WEBP) and AVIF (ftyp avif/avis); stb in C does PNG, JPEG, GIF, BMP. Reason: no C decoder for either.
- Before-bench: tests/measure/LoadBench.java + load_bench.sh (m18's load path step for step: network pool -> UI ->
  JS thread, scriptFetchPool, parallel sheets, page store save; fixture network from tests/fixtures/loads/<site>.map
  (12 sites, URL -> file, written by `MAPS=1 load_bench.sh` with the Java resolver), answered at once, images 404; -O2
  libbrowser.so; JNI transitions counted at each native call plus one cookieHeader per request Page.fetch makes).
  [logs/125902-c67-load-bench-before.log], 2 rounds x 21 loads/site after 1 warm-up, VM load 3.0-3.6 (other lanes):
  medians round 1 / round 2, first paint ms | complete ms | JNI at first paint / complete:
  example 9.1/9.4 | 10.1/9.5 | 16/35; hackernews 20.6/27.5 | 25.2/36.1 | 82/101; wikipedia 78.9/82.6 | 103.2/105.5 | 26/59;
  github 226.0/271.3 | 260.6/314.2 | 77/102; google-home 24.2/26.7 | 98.7/112.6 | 19/62; kagi 27.1/18.4 | 31.1/20.5 | 43/68;
  dotnet 61.0/65.7 | 806.9/979.7 | 43/128; marginalia 28.1/28.5 | 32.6/33.0 | 22/50; wikipedia-portal 26.9/31.1 |
  67.9/71.5 | 19/46; facebook 35.4/45.8 | 839.8/1046.5 | 37/150; google-signin 115.6/121.1 | 503.9/618.7 | 18/82;
  kagi-home 24.9/25.8 | 35.8/35.2 | 43/70. Round-to-round (A/A) spread up to 25 % (facebook complete): the floor any
  after-number is compared against. Finding: the page-store save (temp file + fsync + rename) runs on the network
  thread BEFORE showPage, i.e. on the path to first paint: 0.6-19.5 ms median (google-signin 19.5 ms of 115.6).
- Step 1, URL rules + session + page store in C [logs/130835-c67-url-session-suites.log]: src/c/url.{h,c} (Page.java's
  resolveLink/requestForm/typedToUrl/looksLikeAddress/searchUrl/urlEncode/submissionUrl/dataUrlBytes/fetchSite/escapeHtml),
  src/c/session.{h,c} (Session.java format v3, limits, session.bad), src/c/page_store.{h,c} (PageStore.java format, FNV-1a
  names, eviction by mtime on the writer thread), src/c/file_io.{h,c} (CRC-32, big-endian fields, atomic write with
  fsync, FileWriter thread). Tests: tests/test_url.c "suite url: passed 87 failed 0 skipped 0" (PageTest's URL/forms
  cases + RFC 3986 5.4); tests/test_session.c "suite session: passed 33 failed 0 skipped 0" (SessionTest's cases incl.
  20000-variant fuzz, plus golden files from the m18 Java writers in tests/fixtures/session/ via
  tests/MakeSessionFixtures.java: C reads them and writes the same bytes). Both also under gcc ASan+UBSan: same counts.
  Wired into tests/run.sh.
- Step 2, the core and the host platform: src/c/platform.h (the interface NOTES.md "#67" describes), src/c/browser.h
  (skin API: create/run/destroy, browser_post_* from any thread, core-thread queries, crossing counters),
  src/c/browser_internal.h, browser.c (inbox with front/back/deferred buffers, run loop, input events, chrome, session
  save/restore through the writer thread, present), browser_fetch.c (headers incl. Sec-Fetch-*, cookies stored on every
  hop, redirects followed in C, blocking waits for module imports and sync XHR), browser_load.c (navigate, document,
  parallel sheets with dedup at the last position, scripts in parallel, progressive first paint, stored copy first,
  error/HTTP pages, iframes), browser_tab.c (history, console "(xN)", forms, script requests through the inbox, fetch()/
  XHR/EventSource, taps, console commands, images with a C decode worker), text_decode.{h,c} + charsets.h (UTF-8 repair,
  UTF-16, 24 single-byte tables from the JDK via scripts/GenCharsets.java; multi-byte via Platform.decode_text),
  src/host/host_platform.{h,c} (fixture maps, HTTP/1.1 client, virtual clock, iconv). Navigations script/links/forms ask
  for go through the inbox (EVENT_TAB_NAVIGATE), never inline: a navigation ends the page whose script is on the stack.
- tests/test_browser.c "suite browser: passed 35 failed 0 skipped 0" (PageTest's network cases on a loopback server in C,
  fixture loads, progressive paint, parallel/dedup sheets, script order, cookies across a 302, windows-1254 by header and
  meta, script navigation, form POST, console collapse, pushState/back, tabs, session restore with the stored copy first);
  same count under gcc ASan+UBSan (no leak report). All host suites [logs/134254-c67-host-tests-step2.log]: every suite
  failed 0, browser 35, url 87, session 33, wpt_fast "passed 99 failed 236 skipped 0 (regressions 0, improved 0)", JDK
  21.0.12.1, exit 0. Inbox read up to "2026-10-22 13:42 coordinator" (raster/mac merge is #68's first step, not #67's).
- tests/site_probe.c (+ tests/build-site-probe.sh): the C twin of SiteProbe.java on the host platform; Speedometer's
  tests/measure/speedometer-suites.sh now drives it (m18 version kept as tests/measure/speedometer-suites-m18.sh).
  TodoMVC-JavaScript-ES5 "finished 3/3 done true" through the core [logs/134519-c67-speedometer-one.log].
- Speedometer through the C core (site_probe, real clock, -O1 -g) [logs/134529-c67-speedometer-suites.log]: 20/20 workloads "done true", every one "no
  error" (the script's final exit 1 is its last empty error grep under pipefail, as before). Totals are n=1 on a loaded
  VM (direction only; m18 Java path for reference in logs/124326-c66-speedometer-suites.log, same order of magnitude).
- Step 3, the Android skin: src/c/jni_browser.c (Browser.java's natives, one per browser.h call; the Platform functions
  call back into the Browser object; C threads attach as daemons and detach through a pthread key), Browser.java
  (plain JDK: core thread with 16 MB stack, HttpURLConnection exchanges with no redirects/cookies of its own, Charset for
  multi-byte text, a Skin interface, JNI transition counter, a fixture-network hook for host tools), MainActivity.java
  rewritten as a view layer (2515 -> ~900 lines: presents, chrome, console, field mirror, select, downloads, bitmaps per
  tab incl. ImageDecoder for WebP/AVIF, Choreographer frames, viewport posts once per frame); the core is process
  lifetime (rotation keeps tabs and pages alive). The first navigation of a restored session moved to the first
  browser_run (Java stores the handle answers carry only after create returns). m18 Java shell kept in snapshots/c67/.
  scripts/build.sh compiles the core into libbrowser.so. NDK aarch64/x86_64 compile -Werror and javac against
  android-36 ok [logs/135642-c67-ndk-java-compile-check.log]. tests/BrowserTest.java (host JVM, JDK HttpServer)
  "passed 10 failed 0 skipped 0". All host suites failed 0 [logs/135823-c67-host-tests-step3.log], wpt_fast "passed 99
  failed 236 skipped 0 (regressions 0, improved 0)". Not run on a device (no emulator, owner rule).
- Step 4, tools on the core and the m18 Java shell removed: WptRunner, Screenshot, SiteProbe (Java) now load through
  Browser.java + the core (tests/HostSkin.java; m18 copies in snapshots/c67/), DomTest rewritten on the core (17 cases),
  ShellTest (11, plain JDK: UA, Accept-Language, ErrorReport), PageTest/SessionTest/JsEngineTest/Replay deleted (their
  cases live in test_url/test_session/test_browser or were JNI wrappers that are gone); Page, PageScripts, Session,
  PageStore, Tab, Dom .java deleted; JsEngine.java + jni_bridge.c trimmed to the error log, crash handlers and build info
  (1449 -> 149 lines). m18-only measurement scripts guarded (they say to use a checkout of ab1cfa3). New C cases:
  EventSource pieces, synchronous XHR, platform field focus/edit, Tab.appendConsole's cases (suite browser 45).
- Bug found by WPT image-loading-lazy-data-url-to-https.html (red with the core runner, PASS with m18's synchronous runner):
  an old image answer (the data: SVG nobody decodes -> "broken") arriving after script changed the src marked the new
  PNG broken. Answers now carry the image generation from request time and are dropped when it changed (browser_tab.c
  image_current). The race was the phone's too (async decode in m18). Green after [WptRunner one-test run above].
- Flaky restore test (1 in ~4 runs, traced with a host ring): the restored tab's first load ran before the inbox swap, so
  a fast network answer was processed in the same browser_run and the "Saved copy" chrome never went out. The first load
  now starts after the swap (browser.c browser_run); 25/25 runs green.
- WPT url/failure.html and url/a-element.html fail under VM load 6-10 (5 s script budget around thousands of subtests in
  one promise job): url/failure "Loading data..." TIMEOUT for the m18 runner too at the same load (A/B above, both sides
  status 2); a-element at load 4.8 passes 416/897 (= expected) with the core runner.
- Page-load A/B per tests/measure/load_bench.{sh,py} (ab-measure method: A = m18 Java path from ab1cfa3, B = core behind
  Browser.java, A2 = A again; 15 rounds, 5 loads/site/process after 1 warm-up, gcc -O2 both, JDK 21.0.12.1; host under
  load 3.5-5.8 from other lanes; phone not measured) [logs/142334-c67-load-ab.log, .verdict.txt]. Across 12 sites,
  geomean of per-site median ratios with 95 % bootstrap over rounds: first paint B/A 0.702 [0.660, 0.769] vs A/A 1.025
  [0.956, 1.159] -> faster by 30 % (12/12 sites B < A; A2 < A on 4/12); complete (scripts + load events + layout) B/A
  0.880 [0.820, 0.962] vs A/A 1.023 [0.955, 1.157] -> within noise (the intervals touch at 0.955-0.962). Per site the
  A/A floors are 10-54 %; outside them: hackernews first paint -44.6 % (floor 15.5) and complete -17.1 % (13.6),
  google-signin first paint -30.2 % (10.0). Why first paint: m18 saved the page store (temp file + fsync + rename) on the
  network thread before showPage (median 0.6-19.5 ms), and hopped network -> UI -> JS thread; the core shows the page on
  the core thread right after the sheets and writes the store on its writer thread. Hypothesis, not separated by a
  variant run: how much each of the two contributes.
- JNI transitions per load (counted at every native call and callback; m18: in LoadBench at each JsEngine/Dom call + one
  cookieHeader per request; core: Browser.transitions), before -> after, first paint / complete / settled (+300 ms):
  example 16/35/35 -> 10/15/15; hackernews 19/69/101 -> 14/26/93; wikipedia 20/53/59 -> 18/31/42; github 70/95/102 ->
  72/85/98; google-home 18/61/62 -> 12/27/36; kagi 33/54/64 -> 24/36/65; dotnet 41/126/128 -> 48/74/95; marginalia
  22/50/50 -> 23/29/31; wikipedia-portal 18/45/46 -> 12/22/26; facebook 37/145/150 -> 52/75/153; google-signin
  16/81/82 -> 10/27/33; kagi-home 24/56/66 -> 20/32/60. Per request the core costs 2 (fetchStart, postFetchComplete) +
  a coalesced run; the m18 shell's 3 per script (setCurrentScript, runScript, scriptEvent) and its per-poll calls are
  gone. Image-heavy pages (facebook, kagi, hackernews) stay about even: each image is a fetch either way.
- Correction to step 3's line: rotation never recreated the Activity (the manifest's configChanges), so "rotation keeps
  tabs alive" was not a change; a recreated Activity (system-initiated) is what now finds the tabs alive.
- All host suites [logs/150129-c67-host-tests-step4b.log]: every suite failed 0; browser 45, url 87, session 33, ShellTest 11, DomTest 17, BrowserTest 10,
  wpt_fast "passed 99 failed 236 skipped 0 (regressions 0, improved 0)" at load 4.7; JDK 21.0.12.1; exit 0.
- Safety net after step 4: Speedometer 20/20 workloads "done true", all "no error", through tests/site_probe.c
  [logs/150503-c67-speedometer-suites-step4.log] (totals inflated: an ASan build ran alongside, load 4.7; not a speed
  number). Core C suites under gcc ASan+UBSan: browser 45, session 33, url 87, all failed 0 [logs/150511-c67-asan-core.log].
  (The step 4 commit message names logs/150208-...; the run is logs/150129-c67-host-tests-step4b.log.)
- APK: out/browser-m19.apk (0.19.0-m19, versionCode 28, 4224471 B, sha256 0d47db43a5942794...; sources 793775166ac43cb8)
  [logs/150723-c67-build-m19.log]; checks 18/0 incl. "exported JNI symbols match the natives in the dex" on both ABIs
  [logs/150914-c67-check-m19.log]; download page m19 (download-page/notes-m19.html) rendered and verified: network calls
  False, zip member sha256 matches, not published [logs/150924-c67-download-page-m19.log]. m18 APK kept as
  snapshots/m18/browser-m18.apk. Usage 68 % weekly. Inbox read up to "2026-10-22 13:50 coordinator" (ab-measure, followed).

## #72 (worker w-ad8370): bug-hunt m17 part 1 — crashes and DoS from page content (branch fix)

- Start 2026-10-22 13:18 (VM clock) in worktree ~/projects/browser-wt/fix, branch fix fast-forwarded to main af903d9
  (`git merge --ff-only main`, clean). Usage 61 % weekly (claude-usage), under the 95 % guard. Read JOB-RULES.md,
  INBOX.md (up to "2026-10-21 coordinator"), ~/projects/browser-review/bughunt-m17.md. Findings in scope, in order:
  F20, F17, F9, F10, F16, F11, F8, F14, then script_cache.c macOS guards + zig aarch64-macos compile check.
- Baseline at af903d9 [logs/131821-c72-host-tests-baseline.log]: all "failed 0", same counts as #67's baseline above
  (layout 174, css 25, style 84, html_tree 69, ...; html5lib skips 60/27 are the known lists; wpt_fast passed 99
  failed 236 regressions 0); JDK 21.0.12.1.
- F20 red [logs/132957-c72-f20-red.log]: tests/test_css.c test_deep_background_image_nesting, each case in a child with a
  1 MB stack and a 5 s alarm: image-set x5000 and cross-fade x5000 "child killed by signal 11", image-set x100000
  "signal 14" (stall); "suite css: passed 26 failed 3". Fix src/c/css.c nesting_exceeds + VALUE_NESTING_LIMIT 32 in
  css_value_valid (background-image only: one linear scan, strings skipped, before any recursion). Green
  [logs/133017-c72-f20-green.log] "suite css: passed 29 failed 0 skipped 0".
- F20 full suites [logs/133118-c72-f20-host-tests.log]: all "failed 0", css 29 (was 25), wpt_fast passed 99 failed 236
  regressions 0; ASan+UBSan [logs/133118-c72-f20-host-tests-asan.log]: all "failed 0", css 29; JsEngineTest/DomTest skipped
  (SANITIZE set, as always); the one ASan SEGV report is test_error_log's deliberate crash child.
- F17 red [logs/135501-c72-f17-red.log]: tests/test_layout.c test_collapsed_table_failed_edges (70 rows, colspan=1000,
  border-collapse; in a child, mallocs over 512 KB fail through a --wrap=malloc hook that tests/run.sh and suite.sh now
  link into test_layout) "child killed by signal 11"; "suite layout: passed 174 failed 1". (A first try with
  RLIMIT_AS did not bite: free heap space inside the address space absorbed the edge arrays,
  logs/135323-c72-f17-red.log.) Fix src/c/layout.c table_collapse_edges: grid->collapse set only after both edge arrays
  exist; on failure both are released and 0 returned, so layout_block keeps separate borders. Green
  [logs/135516-c72-f17-green.log] "suite layout: passed 175 failed 0 skipped 0"; ASan+UBSan layout
  [logs/140302-c72-f17-asan-layout.log] passed 175 failed 0 (after fixing the test's own gcc argument-order bug:
  parse_list(layout_document(.., &length), length) read length first, logs/135536-c72-f17-asan-layout.log).
- F17 alone, full suites [logs/140458-c72-f17-host-tests.log]: all "failed 0", layout 175, wpt_fast 99/236 regressions 0.
- F9 red [logs/141256-c72-f9-red.log]: tests/test_layout.c test_collapsed_table_edges_bounded, 2000 one-cell rows with
  colspan=1000 and border-collapse: "frame arena reserved 134742016 bytes" (limit 8 MB); "suite layout: passed 176
  failed 1". Fix src/c/layout.c TABLE_EDGE_LIMIT (2 x TABLE_CELL_LIMIT + TABLE_ROW_LIMIT + TABLE_COLUMN_LIMIT, what a dense
  table at the cell limit needs) checked in table_collapse_edges before allocating: past it the table fails over to
  separate borders as on a failed allocation. Green [logs/141358-c72-f9-green2.log] "frame arena reserved 1769472
  bytes", layout passed 177 failed 0; dense_collapsed_table_still_collapses (a 2-cell collapsed table: one shared line)
  green before and after. ASan+UBSan layout [logs/141514-c72-f9-asan-layout.log] passed 177 failed 0. F17 and F9 go in
  one commit (same function, the report pairs them).
- F17+F9 full suites [logs/141734-c72-f9-host-tests.log]: all "failed 0", layout 177, css 29, wpt_fast passed 99 failed 236
  regressions 0. Full ASan+UBSan of this commit runs from a git archive copy (/tmp/w-ad8370/asan_at.sh), counts below.
- F10 red [logs/142337-c72-f10-red.log]: tests/test_layout.c test_svg_use_fan_out_bounded (60 uses per level, 4 levels,
  3.7 KB of HTML): "599185 paths, 22591.8 ms" (VM load ~8), layout passed 177 failed 1. Fix src/c/layout.c
  SVG_INSTANCE_LIMIT 100000 svg elements per layout pass (Layout.svg_instances, carried back from nested layouts like
  `full`), checked at the top of svg_element. Green [logs/142439-c72-f10-green2.log] "49164 paths, 102.8 ms".
- F16 red [logs/142656-c72-f16-red.log]: test_svg_reference_lookup_not_linear, 20000 divs + 1000 <svg><use href=#i>,
  the sprite last: "with uses 555.7 ms, without 6.4 ms (best of 3)", layout 178/1. The first version of this test put
  the sprite first and did not reproduce (the scan stops at the first match: 6.9 vs 6.2 ms,
  logs/142458-c72-f16-red.log, misnamed red). Fix src/c/layout.c SvgIds: an id -> element table (FNV-1a, open
  addressing, first element in node order kept: the scan's answer) built on the first svg_reference of a pass in the
  frame arena and shared back from nested layouts (Layout.svg_ids); the scan stays as the fallback when the table
  cannot be allocated. svg_reference/svg_href/svg_server_color/svg_paint_color take the Layout. Green
  [logs/142715-c72-f16-green.log] "with uses 13.8 ms, without 9.6 ms", layout 179/0. ASan+UBSan layout with F10+F16
  [logs/142734-c72-f10f16-asan-layout.log] 179/0 (F10 case 1127 ms under ASan with the load: its time bound loosened to
  5 s, the path count is the check). F15 (part 2, #73) is left as it was: the table keeps the scan's semantics, so
  detached and template elements still resolve; #73 can build the table from a tree walk instead.
- F10+F16 full suites [logs/142909-c72-f10f16-host-tests.log]: all "failed 0", layout 179, wpt_fast passed 99 failed 236
  regressions 0. (The archive ASan run of 4a88dd5 died at link: /tmp, a shared 2 GB tmpfs, was full,
  logs/142331-c72-f17f9-host-tests-asan.log; scratch builds moved to ~/scratch/w-ad8370, rerun below.)
- F11 red [logs/143727-c72-f11-red.log]: tests/test_layout.c test_ellipsis_long_word, a 40000-byte unbreakable word in a
  200 px nowrap/overflow:hidden/text-overflow:ellipsis box: "ellipsis 2832.4 ms, clip 1.6 ms", layout 181/1; the cut
  checks (24 code points of 8 px then the mark at x 192; 48 bytes for two-byte code points) pass on the old code and pin
  its answer. Fix src/c/layout.c apply_ellipsis: one forward pass summing code_point_advance (Ahem: 1 em each) in the
  order measure() sums, keeping the longest prefix that fits. Green [logs/143752-c72-f11-green.log] "ellipsis 0.1 ms,
  clip 0.1 ms", layout 182/0, cut checks unchanged; ASan+UBSan layout [logs/143823-c72-f11-asan-layout.log] 182/0.
- F11 full suites [logs/143937-c72-f11-host-tests.log]: all "failed 0", layout 182, wpt_fast passed 99 failed 236
  regressions 0.
- F8 red [logs/144402-c72-f8-red.log]: tests/test_style.c test_custom_chains_reclaimed, 200 customs on :root, 50 divs,
  class toggled on <html> 200 times (warm-up) then 1000 times: "page arena +13722240 bytes over 1000 toggles", style
  85/1. (The red build carried a stub style_custom_bytes returning 0, true then: the chains lived in the page arena,
  which the test measures.) Fix src/c/style.c: chains and their indexes go to StyleSet.custom_arena (custom_push, made on
  the first push, 16 KB chunks); a full restyle swaps in a fresh arena, NULLs set->customs and destroys the old arena
  after the walk; a partial restyle becomes full once the arena's pushes exceed 2 x what the last full restyle left +
  64 KB (the rule the styles array already follows). style_destroy (style.h) frees it from document_destroy (dom.c);
  style_custom_bytes reports it. Green [logs/144501-c72-f8-green.log] "page arena +10240 bytes over 1000 toggles,
  chains hold 65536" (the 10 KB are the class values in the string pool), style 86/0, chain values right after the
  swaps. ASan+UBSan style/html_tree/js_dom [logs/144610-c72-f8-asan.log] 86/0, 69/0, 93/0.
- F8's first full run [logs/145018-c72-f8-host-tests.log, all failed 0] is not a clean gate: my wait for its compile
  phase timed out (590 s) and I started the F14 edits while it still compiled (its html_tree has the F14 test). F8 is
  re-gated on HEAD + the F8 files alone in ~/scratch/w-ad8370/zig-f8 (/tmp/w-ad8370/zig_at.sh).
- F8 clean full suites [logs/150659-c72-f8-clean-host-tests.log] (HEAD c15d38b + the F8 files only): all "failed 0",
  style 86, html_tree 69, wpt_fast passed 99 failed 236 regressions 0.
- Full ASan+UBSan of 9711598 (F20, F17+F9, F10+F16) from an archive copy [logs/143724-c72-9711598-host-tests-asan.log]: all
  "failed 0" (layout 179, css 29); JsEngineTest/DomTest skipped (SANITIZE set); one ASan report, test_error_log's
  deliberate crash child.
- F14 red [logs/150030-c72-f14-red.log]: tests/test_html_tree.c test_inner_html_node_cost, 1000 x
  document_set_inner_html(div, "tick"): "4000 nodes for 1000 sets", html_tree 72/1. Fix: Document.spare_nodes[3] (dom.h);
  document_set_inner_html retires the holder, the context element (html_parse_fragment_into now hands it back through
  an out-parameter) and the html root after moving the content out (links cleared), and document_add_node takes a spare
  before growing the array. Green [logs/150052-c72-f14-green.log] "1003 nodes for 1000 sets" (the first set's three
  stay counted), html_tree 73/0, plus reuse checks (other contexts, a node made after, the rendered tree). ASan+UBSan
  html_tree/js_dom/js_lifetime [logs/150704-c72-f14-asan.log] 73/0, 93/0, 20/0.
- F14 full suites on HEAD 4f4b4b0 + the F14 files [logs/152400-c72-f14-host-tests.log]: all "failed 0", html_tree 73,
  wpt_fast passed 99 failed 236 regressions 0.
- macOS [logs/151105-c72-macos-red.log]: tests/macos_compile.sh (new; run.sh runs it after selector) compiles every
  src/c/*.c but jni_*.c with zig cc -target aarch64-macos.11.0 -c -O0 -Werror: "passed 19 failed 2" (script_cache.c:39
  sys/syscall.h not found; page_store.c:171 no st_mtim). Fix: the include under __linux__ (its only use, SYS_gettid at
  script_cache.c:355, already was), st_mtimespec under __APPLE__ at script_cache.c:219 and page_store.c:171 (page_store.c
  is #67's: one line). Green [logs/151221-c72-macos-green2.log] "passed 21 failed 0". Main at 1e36112 also has
  jni_browser.c (needs jni.h), hence jni_*.c rather than jni_bridge.c only; every other #67 file there compiles for
  macOS (read-only check of ~/projects/browser/src/c into ~/scratch).
- macOS full suites [logs/153759-c72-macos-host-tests.log]: all "failed 0", new "suite macos_compile: passed 21 failed 0
  skipped 0"; script_cache 25, session 33 (the Linux branches are the old lines); wpt_fast 99/236 regressions 0.
- A/B (ab-measure shape; base af903d9 in a detached worktree ~/scratch/w-ad8370/base, new efb87a8): site fixtures
  [logs/154820-c72-layout-ab-sites.log + -verdict.log] all within noise; pathological pages
  [logs/155411-c72-layout-ab-patho.log + -verdict.log, reproduction appended] faster by 70.9-100 % outside floors of
  +-12.4-26.5 %; display lists byte-identical on 12 sites [logs/160018-c72-display-lists-base-vs-new.log]; allocator
  calls and page-arena growth per first frame [logs/155209-c72-alloc-counts-sites.log,
  logs/155232-c72-arena-growth-sites.log]. Numbers and decisions in NOTES.md "#72 notes".
- Full ASan+UBSan of efb87a8 (everything above) from an archive copy [logs/155944-c72-efb87a8-host-tests-asan.log]: all
  "failed 0" (layout 182, css 29, style 86, html_tree 73, macos_compile 21); JsEngineTest/DomTest skipped (SANITIZE
  set); one ASan report, test_error_log's deliberate crash child. Inbox re-read (main's copy, up to "13:50
  coordinator"): the ab-measure rule is why the A/B above exists. Usage 72 % weekly. #72 done.

## #74 (worker w-85b8cd, branch compat): Facebook login on m18, missing web APIs

- Start 2026-10-22 13:53 (VM clock), worktree ~/projects/browser-wt/compat at c3ca5e6. Inbox read up to "2026-10-22
  13:50 coordinator" (main tree copy; ab-measure skill line). Usage 63 % weekly (claude-usage), under the 95 % guard.
  Read JOB-RULES.md, INBOX.md, NOTES.md. Input: ~/projects/browser/reports/phone/2026-10-22/facebook-console-m18.txt
  (4 errors: instanceof inline 4:5:247; getElementsByTagName of undefined 8H9JaCQIU3P.js:71:4234; WebBloks null;
  sendBeacon in the fbsbx pixel iframe). QuickJS objects copied from the main tree's out/host (same vendor commit,
  same flags) to skip the rebuild.
- Fixtures (logged-out, fetched from this host 13:55 with Chrome-for-Android headers; never the owner's URL):
  m.facebook.com/ -> 302 -> /unified/login_via/app/?<fresh anonymous ids> 200, 174 KB, same script list and the same
  inline script 4 as the owner's log. Saved as tests/fixtures/sites/facebook-login.html, facebook-login-pixel.html (the
  www.fbsbx.com/paid_ads_pixel/iframe/ page in the HTML's sem_pixel_iframe), facebook-login.script.0-11.js (12 new:
  7 in the HTML, 5 named only in its JSON for the Bootloader), facebook-login.0.css; 9 byte-identical files reuse the
  existing facebook.* fixtures. Map: tests/fixtures/loads/facebook-login.map (page URL without the query).
- Read, not yet run: (1) inline script 4:5:247 is `e.dataset instanceof window.DOMStringMap` (bootloader's script/link
  scan); we have no DOMStringMap and dataset is a Proxy over a plain {} (src/js/prelude.js:1511-1535). (2) 8H9JaCQIU3P.js
  71:4234 F is MDOM.scry: `e.getElementsByTagName(t)` with e = MViewport's module variable N, set only by MViewport.init()
  (`N=nullthrows(document.body)`), reached from scrollToHeader (83:4496) <- AddressBar's window 'load' listener
  (zLtag6cmZlx.js:11). No script in the 24 files calls MViewport.init; to be checked on the host what order differs.
  (4) facebook-login-pixel.html inline script 3 col 17 is `window.navigator.sendBeacon(...)`.
- Repro on the host, before any change [logs/140741-c74-facebook-login-before.log]: out/host/site_probe (C core, host
  platform) on the fixture map, --fixtures-only, 5 s: the owner's four errors at the owner's positions (inline script
  4:5:247; 8H9JaCQIU3P.js:71:4234 <- 83:4496 <- zLtag6cmZlx.js:11:268/482; WebBloks null at OPli_KsFP1G.js:3:353 <- 54:4038 <-
  51:653; Object.sendBeacon in the pixel frame's inline script 3:1:17). Body text 8 chars, 138 elements.
- (3) read: OPli_KsFP1G.js 51:653 is WebBloksStyle's insertRule path: it appends a <style data-styled> to document.head
  and nullthrows(style.sheet); HTMLStyleElement.sheet does not exist here. Its own missing API, not downstream of 1-2.
- (1) red [logs/141147-c74-dataset-red.log]: tests/test_web_globals.c test_facebook_dataset (dataset instanceof
  DOMStringMap, SameObject, toString tag, not constructible) and test_instanceof_interfaces (the sweep below): "suite
  web_globals: passed 328 failed 8 skipped 0" (built alone by out/scratch/build-web-globals.sh, same flags as run.sh).
- Sweep census (read, not a Chrome run): Window-exposed interfaces from ~/tools/wpt/interfaces/*.idl (1063, a superset of
  Chrome's), present on a page here 126, missing 937 (out/scratch/census.js). Commonly tested with instanceof, from the
  `instanceof X` right operands in tests/fixtures/sites (82 names) and the Speedometer fixtures (166 files): of the
  missing ones DOMStringMap, TouchEvent, MediaSource, ManagedMediaSource, OffscreenCanvas, PerformanceResourceTiming
  occur; all but DOMStringMap sit behind a typeof/existence guard or a loop over an empty list (read at each site). Chosen to add: the
  interfaces whose objects already exist here (so a feature check stays truthful) plus Event subclasses.
- Baseline host suites at c3ca5e6 (+ the new fixtures, unused by them) [logs/135330-c74-host-tests-baseline.log]: every
  suite "failed 0": arena 18, html_tokenizer 64, html_tree 69, layout 174, css 25, style 84, cookies 27, url 87, session 33,
  forms 62, selector 69, html5lib_tokenizer 6976 (skipped 60), html5lib_tree 1765 (skipped 27), js_seam 43, js_dom 93,
  js_lifetime 20, js_timers 30, js_events 45, js_scripts 34, js_forms 43, js_frames 31, images 73, web_globals 327,
  error_log 17, script_cache 25, browser 35, PageTest 73, SessionTest 32, JsEngineTest 61, DomTest 21, wpt_fast "passed 99
  failed 236 skipped 0 (regressions 0, improved 0)"; JDK 21.0.12.1, clang 22.1.8; "suites failed 0", exit 0.
- (1) green [logs/142451-c74-dataset-green.log]: "suite web_globals: passed 336 failed 0 skipped 0" (the red run's sweep list
  also named BeforeUnloadEvent; dropped, since Chrome's is not constructible). src/js/prelude.js: interfacePrototype /
  exposeInterface (lazy illegal constructors; instances inherit a toStringTag'd prototype); dataset = one DOMStringMap Proxy
  per element (WeakMap), names without an attribute fall through to DOMStringMap.prototype; Window.prototype under the
  global (and QuickJS's own "global" toStringTag deleted), EventTarget.prototype under Window.prototype
  (src/js/eventtarget.js); Location/History/Navigator/Screen/Performance/Storage/MediaQueryList/VisualViewport/
  DOMImplementation prototypes on the objects made here; DOMTokenList/CSSStyleDeclaration over the C prototypes;
  HTMLMediaElement under <audio>/<video>; HTMLFontElement/Marquee/Frame/FrameSet/Directory for font/marquee/frame/frameset/
  dir; ErrorEvent, PromiseRejectionEvent, PopStateEvent, HashChangeEvent (now what hashchange dispatches),
  PageTransitionEvent, StorageEvent, SubmitEvent, AnimationEvent, TransitionEvent, ClipboardEvent, DragEvent, CloseEvent,
  ToggleEvent, TouchEvent (lazy, with the other event classes).
  Not added, and why: HTMLMapElement (<map> is not a tag the tree builder knows: dom.c tag_names); NamedNodeMap,
  HTMLFormControlsCollection/HTMLOptionsCollection/RadioNodeList/HTMLAllCollection (those objects are plain arrays made in C;
  a prototype swap is a C change); DOMRect/DOMRectReadOnly (getBoundingClientRect returns a literal; constructible rects are
  more than an interface object); BeforeUnloadEvent (not constructible in Chrome); Touch/TouchList; and every interface whose
  feature is absent here (WebSocket, Worker, ReadableStream, OffscreenCanvas, PerformanceObserver, MediaSource, FileReader,
  XMLSerializer...): exposing them would make `'X' in window` feature checks lie.
- Site probe with the item-1 prelude (staged copy, out/stage/js): the instanceof error is gone; the other three remain.
- (2) on the host: instrumented copy of the fixture (out/instr, a head script logging load listeners): AddressBar adds its
  window 'load' listener at 896 ms, load fires at 959 ms, the listener runs u() -> MViewport.getScrollTop() (pageYOffset 0)
  < 60 -> scrollToHeader -> ue -> MDOM.scry(N, "*", "MAppTopBanner") with N undefined. N is MViewport's module variable,
  assigned only in MViewport.init() (`N=nullthrows(document.body)`); no call of MViewport.init exists in the page or any of
  its 24 scripts (grep of `"MViewport").init`, of every MViewport reference, and of the pre_display_requires list:
  AddressBar.setupLoadListener, MobileBigPipeStratcomProxy.init, Stratcom.init, ViewportDimensions.init, onSyncTTI.run,
  MLiteInit.init (-> WebLite.init, Kite.init)). document.head, template.content, iframe.contentDocument all exist here.
- (1) all host suites [logs/142501-c74-host-tests-item1.log]: every suite failed 0 with the counts of the baseline except
  web_globals 336 (was 327); wpt_fast "passed 100 failed 235 skipped 0 (regressions 1, improved 2)": the regression is
  permission-element/camera/idlharness.window.html 15 -> 12 subtests. Cause, read and re-run: idlharness.js exposed_in()
  checks `'Window' in self`; without Window every [Exposed=Window] interface counted as not exposed and its "must not
  have property" subtests passed vacuously (the camera test alone: 28 subtests, 12 passed [logs/142801-c74-wpt-camera-idl.log];
  with HEAD's prelude it runs 19 subtests, 15 passed). The four changed tests alone with HEAD's prelude
  [logs/143733-c74-wpt-four-head-prelude.log] and with this one [logs/143750-c74-wpt-four-item1-prelude.log]: camera 15 ->
  12, Node-appendChild-script-and-source-from-fragment 0 -> 1 (and pass), html/dom/historical 8 -> 9, url/failure 351 ->
  351. A full subset run with --write-expect [logs/142920-c74-wpt-fast-item1-write.log] had shown url/failure 302: load
  noise. tests/wpt/fast-expected.json: those three entries only. wpt_fast again [logs/143321-c74-wpt-fast-item1.log]:
  "passed 100 failed 235 skipped 0 (regressions 0, improved 0)".
- (1) prelude A/B vs c3ca5e6 [logs/143542-c74-prelude-ab-item1.log]: within noise on all four rows (NOTES.md "#74");
  page arena +1 chunk (917504 -> 983040 B reserved).
- Logs of this job live in ~/projects/browser-wt/compat/logs/ (untracked, as #67's are in the main tree).
- (3) red [logs/143851-c74-style-sheet-red.log]: test_style_element_sheet (WebBloks' path: <style data-styled> appended
  to the head, style.sheet, insertRule(rule, cssRules.length), computed style follows; deleteRule; new text -> new sheet):
  "suite web_globals: passed 336 failed 2 skipped 0".
- (3) staged fix on the page (site_probe, staged prelude): the WebBloks error is gone and the login form renders (body text
  "Facebook / Get Facebook for Android and browse faster. / English (UK) / Mobile number or email address / Password /
  Log in / Forgotten password? / Create new account", 268 elements; was 8 chars, 138 elements). But load went from ~1.4-1.6 s
  to 5-7.5 s (single runs, loaded host). Split by JS-level timers around the layout reads (out/instr2, head script wrapping
  getBoundingClientRect/offset*/client*/getComputedStyle/insertRule): with the sheet applied, 2 getBoundingClientRect
  took 1697 ms and 4 clientHeight 1517 ms; 134 insertRule calls 44 ms; with the same rules not handed to C, those reads
  take 0.35 ms. One relayout of the rendered page: 1622 ms; it has 26 nested flex containers.
- FINDING (not this item's to fix: src/c/layout.c, flex): nested flex layout is exponential in depth. site_probe on a blank
  fixture, one getBoundingClientRect after appending N nested divs [logs/144401-c74-nested-flex-repro.log,
  logs/145431-c74-nested-flex-row.log]: `display:flex` only, depth 8 -> 20.4 ms, depth 10 -> 621 ms; WebBloks' .wbloks_1
  shape (flex 0 1 auto, row, min-height/min-width 0) depth 8 -> 26.1 ms, 10 -> 654 ms, 12 -> 9484 ms; alternating
  row/column 12 -> 8.1 ms, 16 -> 105 ms; all column 16 -> 0.2 ms. Roughly x4-5 per row level: each row flex item seems to
  be laid out again per measuring pass of every ancestor, with no cache of intrinsic sizes. This is what makes the
  rendered facebook login take seconds per layout; queue it as its own layout item.
- (3) green [logs/145500-c74-style-sheet-green.log]: "suite web_globals: passed 338 failed 0 skipped 0". src/js/prelude.js:
  HTMLStyleElement.prototype.sheet (a CSSStyleSheet over the element's text, kept per element while the text stays, null
  when disconnected, ownerNode); styleSheetChanged hands an owned sheet's text to C (native.setElementSheet) on every
  change, at once (a microtask-batched variant kept 4.7 s of the load in one run: the cost is the layout, not the calls).
  All host suites [logs/145508-c74-host-tests-item3.log]: every suite failed 0, web_globals 338, other counts as the
  baseline; wpt_fast "passed 100 failed 235 skipped 0 (regressions 0, improved 1)"; the improvement is
  css/css-cascade/layer-rule-invalid-name.html 0 -> 1 subtests [logs/145822-c74-wpt-fast-item3-write.log];
  fast-expected.json updated for it. Prelude A/B vs 6c41171 [logs/145742-c74-prelude-ab-item3.log]: the host was so loaded
  that the A/A floors were +-46..103 %; medians say nothing, min(B)/min(A) -3.5 / -2.8 / -1.1 / +3.1 %; page arena unchanged.
- (2) result: no browser change; the undefined is MViewport's private N (NOTES.md "#74" has the chain). My inference,
  not checked on Chrome: Chrome throws the same from that load listener.
- FINDING (not fixed, not this brief's; a red repro is one line): an element's 'load' event reaches window capture
  listeners, and the prelude's own capture listener (src/js/prelude.js `global.addEventListener('load', ..., true)` ->
  setReadyState('complete')) then flips document.readyState to "complete" while the page is still loading. On the
  login fixture readyState reads "complete" at 156 ms, DOMContentLoaded fires at 1211 ms (out/instr probe). Browsers
  leave Window out of the path of 'load' events dispatched at nodes (HTML: a Document's get-the-parent returns null for
  "load"). Repro (out/scratch/eval_page.c): `window.addEventListener('load', f, true); p.dispatchEvent(new Event('load'))`
  -> f runs, readyState "complete".
- (4) red [logs/145630-c74-send-beacon-red.log]: test_send_beacon (POST, cookies flag, text/plain and Origin headers,
  Blob type and bytes, URLSearchParams body, 64 KiB quota and its release, TypeErrors, answer ignored): "suite
  web_globals: passed 340 failed 9 skipped 0".
- (4) green [logs/150036-c74-send-beacon-green.log]: "suite web_globals: passed 349 failed 0 skipped 0"; the m5.1 check
  navigator_absent_features no longer lists sendBeacon. src/js/net.js sendBeacon; src/js/prelude.js
  Navigator.prototype.sendBeacon -> net.js; the header comment no longer calls fetch/XHR absent.
- Login fixture after (1), (3), (4) [logs/150053-c74-facebook-login-after.log]: only (2)'s error is left; the form renders
  (191 chars, 268 elements; before: 8 chars, 138 elements); load 6277 ms (the nested-flex layouts).
- (4) all host suites [logs/150112-c74-host-tests-item4.log]: every suite failed 0, web_globals 349, the rest as the
  baseline; wpt_fast "passed 100 failed 235 skipped 0 (regressions 1, improved 0)": /url/failure.html 351 -> 249. Alone,
  twice, 249 with this prelude and 351 with 2fff52f's [logs/150348-c74-wpt-url-failure-item4.log]: the 102 lost subtests
  are all "sendBeacon(): <bad URL> should throw"; before, sendBeacon did not exist and the call threw "not a function"
  (vacuous pass). Each of the 102 inputs also fails this file's URL-constructor subtest: our URL parser (src/js/url.js)
  accepts them, and sendBeacon parses with it (XHR, Location and window.open rows of the same file: 0 of 190 before and
  after). fast-expected.json /url/failure.html -> 249; wpt_fast again [logs/150453-c74-wpt-fast-item4.log]: "passed 100
  failed 235 skipped 0 (regressions 0, improved 0)".
- (4) prelude A/B vs 2fff52f, twice [logs/150620-c74-prelude-ab-item4.log, logs/150647-c74-prelude-ab-item4-again.log]:
  google-home rows within noise both times; example.com rows +6.5/+6.0 % (run 1: navigate within noise, touched "slower
  by 6.0 %") and +4.5/+6.6 % (run 2: within noise), mins +3.4..+6.1 %. An identical-sides run of the harness
  [logs/150726-c74-prelude-ab-aa-check.log] shows no side bias (medians -1.1..+0.9 %). Mechanism not found: (4) adds no
  eager work (the sendBeacon define runs inside the lazy navigator build, net.js loads on first use); prelude bytecode
  83752 -> 83869 B. Recorded as a possible ~5 % on example.com's navigate, unexplained.
- Host screenshot, m18 Java path (JsEngine/PageScripts, Screenshot.draw), offline from the fixture map
  [logs/151100-c74-screens-facebook-login.log]: tests/Screenshot.java's own fixture mode could not be used (it maps
  external scripts to files by call order, and the parallel script fetch scrambles that: "__d is not defined" in the first
  script), so out/scratch/java/FixtureShot.java answers scripts, sheets, fetch()/XHR and the pixel frame from the map by
  URL (404 for the rest, no network). reports/screens/c74/facebook-login-before.png (c3ca5e6's src/js: the four errors,
  body text "Facebook", 18 items) and facebook-login-after.png (this branch: only (2)'s error; the DOM holds the whole
  form; WebBloks logs ROOT_MOUNTED at 4052 ms; 60 steps 9622 ms, final layout 939 ms; 106 items, 412x798). The after
  PNG is still white: see the next finding.
- FINDING (not fixed, src/c/layout.c paint order): position:relative boxes are painted with the normal flow, and every
  absolute/fixed box after it (layout_deferred, layout.c:4301). CSS paints positioned descendants with z-index auto in
  tree order, relative ones included (CSS 2.1 Appendix E, step 8). On the login page an absolute white box
  (div.wbloks_119 in div.wbloks_116, 412x780 at y 18) comes before the form in tree order, and the form sits inside
  twenty position:relative .wbloks_1 boxes: browsers paint the form over the white box, we paint the white box over the
  form, so the rendered login looks blank. Together with the nested-flex cost this is what stands between this branch
  and a usable login on the phone.
- Main moved under this branch: 125f7f5 (#67 step 3), 193befb (#67 step 4: m18 Java orchestration deleted), da73040 (m19
  APK), 1e36112 (#77 start; its tree is mid-merge). Per the brief no APK from here. `git merge-tree --write-tree main
  compat`: conflicts only in NOTES.md and PROGRESS.md (appends). The net.js comment was reworded (amend of (4)) so it stays
  true after #67 step 4.
- Merge check (not a merge: a detached worktree of main 1e36112, `git merge --no-ff compat`, NOTES.md/PROGRESS.md taken
  as the union of both sides, then removed) [logs/151317-c74-merge-check-host-tests.log]: every suite failed 0 (web_globals
  349, browser 45, ShellTest 11, DomTest 17, BrowserTest 10, the rest as the baseline; html5lib skipped 60/27 as always:
  CDATA-state and xmlViolation tokenizer cases, #script-off tree cases, by design in tests/html5lib.py), wpt_fast "passed
  100 failed 235 skipped 0 (regressions 0, improved 0)"; JDK 21.0.12.1. The coordinator's merge has only the two append
  conflicts to resolve.
- Done 2026-10-22 15:35. Branch compat: 6c41171 (1), 2fff52f (3), c1a3b97 (2, notes), b1dc3f1 (4), and this wrap-up.
  No APK (main moved). Open, not this item's: layout.c paint order of relative vs absolute boxes, exponential nested row
  flex, element 'load' events reaching window capture listeners (readyState "complete" early).

## #76 (worker w-85b8cd, branch compat): Cloudflare managed challenge on sahibinden.com

- Start 2026-10-22 15:40 (VM clock), compat at 6bdad37. Inbox read up to "2026-10-22 13:50 coordinator" (main tree copy).
  Usage 70 % weekly, under the 95 % guard. Hard rules from the brief: standard APIs only, no fingerprint spoofing, no
  faking Chrome, no defeating or reversing the challenge's detection, no automated solving; a handful of fresh requests
  to sahibinden.com, never the owner's cookies.
- Requests to sahibinden.com in all (curl, own, no cookies of the owner): / -> 302 /cs/checkLoading?returnUrl=... -> 403
  "Just a moment..." (cf-mitigated: challenge, critical-ch/accept-ch asking for Sec-CH-UA-*, CSP with worker-src blob:,
  frame-src challenges.cloudflare.com blob:), and the page's orchestrate script (/cdn-cgi/challenge-platform/h/b/
  orchestrate/chl_page/v1?ray=..., 256 KB, 200). Saved as tests/fixtures/sites/sahibinden-challenge.{html,script.0.js} +
  tests/fixtures/loads/sahibinden-challenge.map. Later one live run through the app's Java load path (below).
- Offline repro, before [logs/153334-c76-challenge-before.log]: "Uncaught TypeError: not a function at hW (<input>:2:9263)".
  "<input>" is the orchestrate script itself: inserted classic scripts run through `(0, eval)(text)`
  (src/js/prelude.js runInsertedClassic), which QuickJS names "<input>" (no sourceURL support in the vendored QuickJS-ng);
  the owner's "<input>:3:62652" is the same file in an older build. 2:9263 is `new Q[...](callback)`; a diagnostic page
  copy (out/cf-instr, never shipped) with a stub PerformanceObserver logged `observe {"entryTypes":["resource",
  "navigation"]}` and the error went away: the missing constructor is PerformanceObserver.
- (PO) red [logs/153542-c76-performance-observer-red.log]: test_performance_observer: "suite web_globals: passed 349
  failed 5 skipped 0". green [logs/153642-c76-performance-observer-green.log]: "passed 354 failed 0 skipped 0".
  src/js/prelude.js: PerformanceObserver (entryTypes / type+buffered modes, supportedEntryTypes ['navigation'], callback as a
  task with a PerformanceObserverEntryList, takeRecords, disconnect, InvalidModificationError on a mode switch), the
  navigation entry queued to observers after the load event; PerformanceEntry > PerformanceResourceTiming >
  PerformanceNavigationTiming as the navigation entry's prototype chain.
- After PO, offline [logs/153649-c76-challenge-offline-po.log] and on the m18 Java path [logs/153726-c76-challenge-offline-java.log]:
  no error; the challenge shows "Tarayıcı desteklenmiyor" (browser not supported) and makes no request of its own (only
  the orchestrate GET). Which absent standard API it reads: a diagnostic page copy with logging getters for ~150 absent
  window/navigator names logged only `Worker`; with a diagnostic Worker stub the page logged `new Worker(blob:...)` then
  `terminate`, then read `ReadableStream` ("cannot read property 'prototype' of undefined"); with a ReadableStream stub as
  well it read `ReadableStream.prototype.pipeTo`, stopped saying "not supported" and made its next request (404 here,
  fixtures only). So its support gate needs dedicated Workers from blob: URLs and the Streams API (pipeTo, so
  WritableStream too). Stubs were diagnostic only, offline, and are not in the tree.
- Live, once, through the app's own Java load path (tests/SiteProbe.java, 180 steps) [logs/153944-c76-challenge-live.log]:
  HTTP 403 challenge page, no uncaught error, ends on "Browser not supported / Your browser does not support the security
  verification required by www.sahibinden.com...". No further request to Cloudflare was made by the page.
- (PO) all host suites [logs/154025-c76-host-tests.log]: every suite failed 0, web_globals 354, the rest as #74's last
  run; wpt_fast "passed 100 failed 235 skipped 0 (regressions 0, improved 0)" (no performance-timeline test in the fast
  subset); JDK 21.0.12.1. (An intermediate web_globals run with `forEach(exposeInterface)` passing the index as the new
  prototype argument failed 5 older checks; fixed before this run, its log deleted.) Prelude A/B vs 6bdad37
  [logs/154227-c76-prelude-ab.log]: all four rows within noise (example.com -5.8 / -4.6 %, google-home +1.9 / +1.0 %;
  floors +-11.8 / 4.7 / 8.4 / 6.1 %; host load ~3); page arena one more chunk on two rows (983040 -> 1048576 B); prelude
  bytecode 83869 -> 87572 B. #74 (4)'s example.com +5 % reads as noise in this light.

## #77 (worker w-58b4c0): merge raster, mac, fix (compat skipped: #74 still running) and build m20

- Start 15:10. Inbox read up to "2026-10-22 13:50 coordinator". Usage 68 % weekly. #74 status running -> compat not merged
  (brief: merge only if done). #72 running -> fix merged at its current tip.
- Merged raster (#70, 3 commits): conflicts in NOTES.md/PROGRESS.md (appends, both kept: #70 after #66) and tests/run.sh (both
  SANITIZE skip lines kept). Ported tests/raster-diff.sh to the post-#67 classes (it compiled Page/Dom/PageScripts; only
  Screenshot.render is used) [logs/151135-c77-raster-diff-after-merge.log: suite raster_diff passed 6 failed 0]. Host
  suites [logs/151248-c77-host-tests-raster.log]: all failed 0, raster 113, raster_diff 6, wpt_fast "passed 99 failed 236 skipped 0 (regressions 0, improved
  0)", JDK 21.0.12.1.
- Merged mac (#71, 4 commits): NOTES.md/PROGRESS.md append conflicts, both kept (#71 after #66). scripts/build-macos.sh builds
  out/browser-mac-probe.zip after the merge [logs/152452-c77-build-macos-probe.log]. Core compile for aarch64-macos.11.0
  with zig [logs/152516-c77-core-compile-aarch64-macos.log]: 25 of 27 src/c files (JNI ones skipped) compile; fail:
  page_store.c:171 st_mtim (#67 code, macOS st_mtimespec) and script_cache.c:39 sys/syscall.h (the gap #71 listed).
  Host suites [logs/152621-c77-host-tests-mac.log]: all failed 0, wpt_fast "passed 99 failed 236 skipped 0 (regressions 0, improved 0)".
- page_store.c reads Darwin's st_mtimespec on __APPLE__ (#67 code; zig aarch64-macos -Wall -Werror compiles it; suite
  session passed 33 failed 0). script_cache.c's two macOS gaps stay for the macOS skin item (#71 listed them).
- Merged fix (#72 at its tip 4f4b4b0, 5 commits: F20, F17+F9, F10+F16, F11, F8; #72 still running, later commits merge
  later): PROGRESS.md append conflict (both kept, #72 before #77); run.sh/suite.sh (layout --wrap=malloc) merged cleanly.
  Host suites [logs/153039-c77-host-tests-fix.log]: all failed 0, layout 182, css 29, style 86, raster 113, raster_diff 6, wpt_fast "passed 99 failed 236
  skipped 0 (regressions 0, improved 0)". Coordinator 15:3x: #74 done, merge compat too.
- Merged compat (#74 done 15:32, 6 commits; it had checked a merge against 1e36112): NOTES.md/PROGRESS.md appends, both
  kept. JS-only changes (prelude.js, net.js, eventtarget.js), a fixture map in the #67 format. Host suites [logs/154303-c77-host-tests-compat.log]: all
  failed 0, web_globals 349, browser 45, wpt_fast "passed 100 failed 235 skipped 0 (regressions 0, improved 0)".
- tests/test_browser.c send_beacon_posts_through_core: #74's navigator.sendBeacon goes through the core's fetch path
  (loopback server counts the POST); suite browser passed 46 failed 0.
- After all four merges: Speedometer 20/20 "done true", no error, through the core [logs/154609-c77-speedometer-suites.log];
  raster_diff 6/0 inside the suites above; macOS: probe builds, core compiles except script_cache.c (known).
- APK: out/browser-m20.apk (0.20.0-m20, versionCode 29, 4228567 B, sha256 31d34e57a1d49362...) [logs/154709-c77-build-m20.log];
  checks 18/0 [logs/154805-c77-check-m20.log]; download page m20 (download-page/notes-m20.html, covering m19's C core, which
  was never published) rendered and verified: network calls False, zip member sha256 matches, not published
  [logs/154823-c77-download-page-m20.log]. m19 APK kept as snapshots/m19/browser-m19.apk.
- Merged fix again (#72 at efb87a8: F14, and tests/macos_compile.sh): page_store.c conflict was the same st_mtimespec
  fix on both sides (kept one); #72 PROGRESS lines moved into its section. Host suites [logs/154916-c77-host-tests-fix2.log]: all failed 0, macos_compile
  27 (every src/c file but jni_*.c compiles for aarch64-macos), html_tree 73, browser 46, wpt_fast "passed 100 failed 235
  skipped 0 (regressions 0, improved 0)". compat has a later commit for #76 (another item): not merged.
- After the second fix merge: Speedometer 20/20 "done true", no error [logs/160742-c77-speedometer-suites-2.log]. m20 rebuilt
  from the merged tree (it supersedes the 15:48 build, which lacked F14 and the macOS check): out/browser-m20.apk
  (0.20.0-m20, versionCode 29, 4228567 B, sha256 fe443c0a9ccbaf4a...) [logs/160845-c77-build-m20b.log]; checks 18/0
  [logs/160946-c77-check-m20b.log]; download page m20 re-rendered and verified (network calls False, zip member sha256
  matches), not published [logs/160952-c77-download-page-m20b.log].

## #75 (worker w-58b4c0): Streams (Response.body as a ReadableStream)

- Start 16:10. Inbox read up to "2026-10-22 13:50 coordinator". Usage checked (see line below).
- Usage 72 % weekly. Inbox 16:12 coordinator: the 16:09 rebuild should have been m21 (a built number is never reused); the
  next APK is m21. Restoring the published m20 file (sha 31d34e57) by rebuilding 4f53a6d in a worktree, if the build is
  reproducible.
- The published m20 (sha 31d34e57...) was overwritten on disk by my 16:09 rebuild, and the build is not bit-reproducible: the
  same commit 4f53a6d rebuilt in a worktree gives sha 486dd8ec... [logs/161101-c75-rebuild-published-m20.log] (signing or zip
  metadata differ run to run; not chased). The 16:09 rebuild (fe443c0a...) moved out of the m20 name to
  snapshots/m20-rebuild/browser-m20-rebuild-f6d4997.apk; out/ has no browser-m20.apk now. The next APK is m21 (versionCode 30).
- WPT checkout: /streams/, /encoding/streams/, /encoding/resources/ added to scripts/wpt-checkout.sh's sparse set (corpus still
  819e9fa; 127 + 18 files, 1.2 MB + 220 KB) [logs/161300-c75-wpt-checkout.log].
- Baseline [logs/161330-c75-wpt-streams-baseline.log, reports/conformance/wpt-streams-baseline.{md,json.gz}]: streams,
  encoding/streams, fetch/api/response: "ran 127 tests: 0 passed, 127 failed, 7 skipped; subtests 71 passed 1670 failed".
  Causes: ReadableStream not defined (70 tests), WritableStream (23), TransformStream (15), getReader of undefined (6).
- Round 1 (16:34) [logs/163433-c75-wpt-streams-r1.log, reports/conformance/wpt-streams-r1.{md,json.gz}]: src/js/streams.js (new
  lazy prelude module "streams": ReadableStream + default reader/controller, tee, pipeTo/pipeThrough, async iteration, from(),
  WritableStream, TransformStream, both queuing strategies, TextEncoderStream/TextDecoderStream) -> "ran 127 tests: 64 passed,
  63 failed, 7 skipped; subtests 1325 passed 496 failed".
- Round 2 (16:42) [logs/164205-c75-wpt-streams-r2.log, reports/conformance/wpt-streams-r2.{md,json.gz}]: "a promise resolved
  with" is a new promise (start order of TransformStream vs an early cancel), pipeTo writes a microtask after the read,
  from() rejects primitives, AbortSignal brand check; Response/Request bodies rewritten in src/js/net.js (body record: memory
  bytes / network pieces / stream made on first .body; bodyUsed, clone via tee, blob/formData/bytes, Response.redirect);
  fetch() over the streamed request path (resolves at the head, Response.body streams the pieces; HWM 0 pull source, so a
  piece sits in one place) -> "ran 127 tests: 88 passed, 39 failed, 7 skipped; subtests 1482 passed 339 failed". --diff vs
  baseline: newly passing 88, newly failing 0; subtest level: 0 subtests that passed before fail now (/tmp script, same JSON).
- C: browser_fetch.c fetch_handle_event hands a streamed request answered whole (fixture networks) to the owner as head, body,
  end; browser_tab.c poll_net Accept "*/*" for every script request (EventSource sends its own text/event-stream), body pieces
  carry no headers (tab_stream_piece); host_platform.c stream path takes off chunked framing, honours Content-Length, drops
  consumed bytes, reports a cut or timed-out stream as an error. Module lists: browser.h count 14, browser.c, Browser.java,
  tests/js_test_util.h.
- TextDecoder (blob.js): {stream: true} keeps an unfinished UTF-8 sequence for the next call; fatal mode; UTF-16LE/BE labels
  (TextDecoderStream decodes what TextDecoder does).
- Kagi check (red first): tests/kagi_stream/{server.py,check.py,check.sh}, Kagi's public k_serp.js saved as
  tests/fixtures/sites/kagi-k_serp-8de782a.js (sha256 485c556d...). Base JS (3194081) on both platforms [logs/164945-c75-kagi-
  stream-red.log]: "fetchStream failed: TypeError: cannot read property 'getReader' of undefined" (the phone's error). This tree
  [logs/165011-c75-kagi-stream-green.log]: "SiteProbe (Java platform): PASS (7 events, first message 1254 ms before close,
  abort -> AbortError)", "site_probe (host C platform): PASS (7 events, first message 1252 ms before close, abort ->
  AbortError)".
- Host suites [logs/164526-c75-host-tests.log]: web_globals 346/3 failed (tests assumed one queued entry per fetch; an abort
  or a CORS-blocked stream now also queues its cancel) -> test_web_globals.c finds requests by URL; fetch skips the cancel for
  an answer that came whole. Re-run [logs/165111-c75-host-tests-2.log]: every suite failed 0 except wpt_fast "passed 101 failed
  234 skipped 0 (regressions 1, improved 5)": /url/failure.html 0 subtests (expected 249). Alone it passes 249; A/B base JS vs
  this JS, 5 rounds A,B,A2 [logs/165636-c75-url-failure-ab.log]: wall medians A 36.2 s, B 31.0 s, A2 32.8 s, all 249 passed:
  within noise, the load-induced flake #67 already recorded. wpt_fast alone [logs/170453-c75-wpt-fast.log]: "passed 101
  failed 234 skipped 0 (regressions 0, improved 5)". JDK 21.0.12.1, host cc clang 22.1.8.
- Round 3 (17:07) [logs/170708-c75-wpt-streams-r3.log]: stream interface globals become data properties once streams.js is
  read (idlharness), UTF-16 in TextDecoder, body bytes passed by callback (a page's Object.prototype.then cannot intercept:
  response-stream-with-broken-then), formData() needs the closing delimiter -> "ran 127 tests: 90 passed, 37 failed, 7
  skipped; subtests 1510 passed 311 failed". Newly failing 1: response-form-data "Empty form data" (an empty FormData had
  become an empty body for response-consume-empty; the two WPT files disagree, the HTML standard says "--boundary--":
  restored).
- Round 4 (17:10) [logs/171039-c75-wpt-streams-r4.log, reports/conformance/wpt-streams-r4.{md,json.gz}]: Headers guard
  'immutable' for fetched responses, Response.error/redirect -> "ran 127 tests: 92 passed, 35 failed, 7 skipped; subtests
  1512 passed 309 failed". vs baseline: 0 subtests that passed before fail now. Left failing: byte streams (BYOB reader,
  ReadableByteStreamController), transferable streams, owning type (tentative), cross-realm/iframe realms, legacy encodings
  in TextDecoder(Stream), response-consume-empty's empty FormData (conflicts with response-form-data).
- web_globals: test_fetch_streams (17 checks: resolves at head, each piece read as it arrived with its own boundaries, text()
  after getReader rejects, text waits for the end, clone + json, abort after head -> AbortError + cancel queued, Response
  from a ReadableStream, stream body rules) [logs/171006-c75-suite-web-globals-3.log]: "passed 364 failed 0 skipped 0".
- Gate: 72 tests added to tests/wpt/fast-subset.txt (11 encoding/streams, 21 fetch/api/response, 42 streams: every other
  passing-or-stable one), expectations from 3 identical runs [logs/171208-c75-wpt-gate-stability.log: 74 entries, 0
  unstable]; red when one expectation is raised [logs/171326-c75-wpt-gate-red-proof.log: "REGRESSION
  /streams/piping/abort.any.html ... exit 1"]. kagi_stream is a run.sh suite now.
- Prelude A/B base 3194081 vs this JS, 15 rounds, host under load ~4 from other lanes [logs/171347-c75-prelude-ab.log,
  .verdict.txt]: example.com navigate +0.4 % (A/A -2.1 %, floor +-9.3 %), google-home-tr navigate +0.8 % (floor +-8.3 %),
  touched variants -0.7 % / +0.1 %: within noise. Page arena reserved: example.com touched 983040 -> 1048576 B (one growth
  step), the rest unchanged.
- Host suites [logs/171642-c75-host-tests-3.log]: "suites failed 0"; web_globals 364/0/0, browser 46/0/0, wpt_fast "passed
  160 failed 247 skipped 0 (regressions 0, improved 3)", kagi_stream "passed 2 failed 0 skipped 0", raster_diff 6/0/0,
  macos_compile 27/0/0. JDK 21.0.12.1, host cc clang 22.1.8.
- Page-load A/B, core 3194081 vs this tree (load_bench.sh A_KIND=core, new option; 12 sites, 15 rounds A, B, A2, 5 loads
  per site per process; load 1.6-4 from other lanes) [logs/172234-c75-load-ab.log, .verdict.txt]: first paint geomean B/A
  1.011 [0.856, 1.253] vs A/A 0.964 [0.794, 1.162]; complete 1.051 [0.865, 1.277] vs A/A 0.973 [0.790, 1.174]: within
  noise. Min-ratio geomeans B/A 1.035 / 1.029 vs A/A 1.017 / 1.008 (a ~2 % cost may hide in the noise; recorded in NOTES
  "#75", not chased). NOTES.md "#75" written (design, lifetimes, what is not backpressure, left out, measured);
  reports/conformance/wpt-streams-75.md (before/after, rounds, what is left by cause, gate, benches).
- APK m21 (versionCode 30, 0.21.0-m21; scripts/build.sh, check.sh bumped) [logs/181540-c75-build-m21.log]:
  out/browser-m21.apk 4245014 B, sha256 66ef4e4b64a5dc93b7ff11ba3cb3d1dd75eddc59c14c685490db4854450f849e. check.sh got a new
  check (the prelude and every Browser.PRELUDE_MODULES file in assets/; shown to catch a missing name): "checks passed 19
  failed 0" [logs/181658-c75-check-m21.log]. Download page rendered from download-page/notes-m21.html and verified:
  network calls False, zip member browser-m21.apk sha256 66ef4e4b... matches, OK [logs/181709-c75-download-page-m21.log].
  Not published. Not run on a device.

## #73 (worker w-ad8370): bug-hunt m17 part 2 — wrong results (branch fix)

- Start 16:25 (VM clock). `git merge --ff-only main` refused (fix carries #72's commits beyond what #77 merged), so
  main 3194081 was merged in: 87eae30, NOTES.md/PROGRESS.md append conflicts kept both sides, host suites all failed 0
  [logs/162211-c73-merge-main-host-tests.log]. Usage 73 % weekly. Inbox (~/projects/browser/INBOX.md, the coordinator's
  working copy) read up to "13:50 coordinator". Order: structuredClone F1-F4 + F19, EventSource F5-F7 + F22, F13, F15,
  F18, F21 + F12, then WPT for the touched directories.
- structuredClone F1-F4 + F19 red [logs/163330-c73-clone-red.log]: 11 new EXPECTs in tests/test_web_globals.c
  test_structured_clone, web_globals 349/11: F1 "A,A,true", F2 DataCloneError for a class instance / Object.create /
  new Number / new String, F3 "0,1", F4 "cloned", F19 Map size 0 under a page Array.from, Date 0 under a page valueOf,
  "TypeError: not a function" under a page Map, "false," under a page TypeError. Fix src/c/js_web.c: CloneMemory holds
  each source (dup'd) until the walk ends (F1); ordinary objects (QuickJS class id read off a probe per call) clone as
  Objects whatever their prototype, boxed Number/String/Boolean stay boxed (F2); arrays get their length (F3); a
  detached ArrayBuffer is a DataCloneError with QuickJS's TypeError cleared (F4); 24 intrinsics (JsPage.clone_intrinsics:
  Map/Set + forEach + set/add, Date getTime, RegExp + source/flags getters, DataView + getters, the 7 error constructors,
  the 3 boxed valueOfs) are taken in js_web_install before any page script, released in frame_destroy (F19). Green
  [logs/163627-c73-clone-green.log] web_globals 360/0 (on the way: JS_SetLength returns 1 on success, logs/163612-*).
  ASan+UBSan web_globals/js_frames [logs/163700-c73-clone-asan.log] 360/0, 31/0. Page creation A/B (C at 87eae30 vs
  the worktree, prelude_bench, 15 rounds) [logs/163943-c73-clone-page-create-ab.log + -verdict.log]: within noise on both
  fixtures (floors +-7.7 to +-12.5 %). The first full gate of this [logs/164446-c73-clone-host-tests.log] failed
  wpt_fast: /url/historical.any.html 7 -> 5 subtests (structuredClone(new URL(...)) and of URLSearchParams must throw):
  the prelude's JS-implemented interfaces are ordinary objects to the engine. So the prelude now records their
  prototypes (native.platformPrototype from lazy(), interfacePrototype() and every native.module factory's exported
  constructors; JsPage.platform_prototypes, held for the realm, released in frame_destroy) and the clone refuses an
  ordinary object with one on its chain: new test structured_clone_prelude_interfaces_refused (URL, URLSearchParams,
  Headers, Blob, Event, navigator) [logs/170742-c73-clone-platform.log] web_globals 366/0.
- Clone family full suites on HEAD 87eae30 + its files [logs/170912-c73-clone-host-tests.log]: all "failed 0",
  web_globals 361, wpt_fast passed 100 failed 235 regressions 0.
- EventSource F5-F7 red [logs/164308-c73-eventsource-red.log] (a first run, logs/164214-*, had reds from the test
  itself: take_one returns 0 when a cancel record is queued too; the tests drain the queue first now): F5 "error:0|0",
  empty event-stream answer "error:0" (no open), F6 nothing dispatched for "data: x\r\r", F7 nothing for a BOM-led stream.
  Fix src/js/net.js: a whole answer from netDone goes through the first-piece header check even when empty (a failure
  there cancels nothing); a CR ending a piece is a line end, an LF opening the next piece is skipped; one U+FEFF at the
  start of the stream is dropped. Green [logs/164330-c73-eventsource-green.log] web_globals 365/0 (the CRLF-split guard
  passed before and after).
- F22 red [logs/164401-c73-f22-red.log]: tests/test_js_frames.c test_frame_event_source_routes: "routes 1 after open,
  201 after close + done + 100 open/close". Fix src/c/js_web.c pack_net_requests: a frame's cancel record removes the
  id's route instead of adding one. Green [logs/164417-c73-f22-green.log] js_frames 32/0.
- F13 red [logs/164534-c73-f13-red.log]: tests/test_layout.c test_flex_clamp_redistributes: "a 50.0 wide at 0.0, b 200.0
  wide at 50.0" (want b 350); shrinking under a min-width: "a 300.0 wide, b 200.0" (want b 100), layout 182/2. Fix
  src/c/layout.c layout_flex: the grow/shrink step is the CSS Flexbox 9.7 loop (clamp, freeze the violators by the
  sign of the total violation, share the free space again; FlexItem.frozen); factors summing below 1 keep taking all
  the free space as before. Green [logs/164602-c73-f13-green.log] layout 184/0.
- F15 red [logs/164712-c73-f15-red.log]: test_svg_reference_in_tree: a sprite re-rendered with innerHTML draws "1 ...
  before, 1 after, 0 after a full restyle" (a partial restyle leaves the detached old symbol its stale style; the
  first version of the test without the full restyle passed on the old code, logs/164645-*), and a template's copy of
  the id drew its 9-float path instead of the live 6-float one. Fix: svg_ids_build and the fallback scan walk the
  document's tree and then each shadow root's (svg_next_in_scopes, template content skipped, as getElementById)
  instead of the node array. Green [logs/164843-c73-f15-green3.log] layout 187/0, plus svg_use_resolves_inside_shadow_tree
  (the shadow-root walk was added after a document-only walk would have dropped components' own sprites).
- F18 red [logs/164940-c73-f18-red.log]: test_ellipsis_after_box, an inline-block cut in a 100 px ellipsis box: "mark
  missing". Fix: apply_ellipsis builds the mark past a box from the block's face/size (strut) and colour
  (Layout.ellipsis_color, set and restored with Layout.ellipsis). Green [logs/165150-c73-f18-green.log] layout 188/0.
  An image case was dropped from the test: an image wraps to its own line even under nowrap here (add_atom, the
  report's out-of-range note), so it never overflows a line (logs/165004-*, 165126-*).
- F21 + F12 red [logs/165336-c73-cache-red.log]: tests/test_script_cache.c: "writes 1, hits 0, misses 4, directory
  exists 0" (F21); F12 flush still waiting 3 s after the pause. Fix src/c/script_cache.c: a temporary file that fails
  with ENOENT makes the directory and tries once more (F21; no failed-write counter added); the writer broadcasts
  `idle` whenever the job in hand ends and pause_writer broadcasts it too (F12). F12's test then waits for the job in
  hand first (the writer runs at nice 10; seconds under load) and gives flush 2 s; that version is red on the old
  writer [logs/165525-c73-f12-red2.log: "still waiting 2 s after the paused writer finished its job"]. Green
  [logs/165507-c73-cache-green.log] script_cache 27/0. tests/suite.sh now builds script_cache as a JS suite.
- Full suites with every part-2 fix (= the tree of the F21/F12 commit) [logs/170912-c73-part2-host-tests.log]: all
  "failed 0": layout 188, web_globals 366, js_frames 32, script_cache 27, wpt_fast passed 100 failed 235 regressions 0.
  The F13/F15/F18 commits in between were gated by the layout suite on their exact files
  [logs/171037-c73-layout-state3.log 184/0, logs/171149-c73-layout-state4.log 187/0], the EventSource one by this run.
- WPT for the touched directories present in the pinned sparse checkout (url/, css/css-flexbox/; eventsource/, svg/,
  css/css-overflow/ and html/infrastructure/ are not checked out, and the checkout is shared, so not widened):
  base 87eae30 [logs/173220-c73-wpt-before.log, -before-summary.md] vs 97c8716 [logs/173220-c73-wpt-after.log,
  -after-summary.md], both run at the same time: 1425 tests, 294 passed each; --diff [logs/173220-c73-wpt-diff.log]
  "newly passing: 0, newly failing: 0" (css-flexbox 284 = 284, url 10 = 10, subtests 4287 = 4287). Inbox read up to
  "16:12 coordinator" (APK numbering; no APK built here).
- Full ASan+UBSan of 97c8716 from an archive copy [logs/173635-c73-97c8716-host-tests-asan.log]: every suite failed 0
  except web_globals, which ASan stopped with a global-buffer-overflow in my own F6 test: two js_tab_net_chunk calls
  passed 14 for a 12-byte literal (tests/test_web_globals.c:630, 633; zig had read the 2 bytes past it and passed).
  Fixed with strlen(); web_globals ASan+UBSan 366/0 [logs/175712-c73-f6-test-length-asan.log], zig 366/0
  [logs/175834-c73-f6-test-length.log]. The F6 red is unaffected (its CR-only chunk was 9 bytes, right). The other
  suites in that run: layout 188, css 29, style 86, html_tree 73, js_frames 32, script_cache 27, macos_compile 27;
  JsEngineTest/DomTest/BrowserTest/raster_diff skipped under SANITIZE as run.sh says; the other ASan report is
  test_error_log's deliberate crash child. #73 done.
- Merged main 3917359 into fix again (#75 streams changed net.js; the coordinator's merge of fix would have
  conflicted): net.js resolved on main's shape (streamedRequests, done(error, status, url, headerText), the shared done
  hook chunks only a non-empty whole answer), with the F5 check moved into EventSource's own done() (an empty whole
  answer is checked there, as main's fetch() does for its own); PROGRESS.md appends kept both sides. web_globals 381/0,
  js_frames 32/0 [logs/175954-c73-merge2-web-globals.log]; host suites all failed 0, wpt_fast passed 160 failed 247
  regressions 0 improved 3, kagi_stream 2/0 [logs/180011-c73-merge2-host-tests.log].

## #78 (worker w-6f1f5c, branch layout): Facebook login renders white: nested flex cost and paint order

- Start 2026-10-22 15:47 (VM clock), worktree ~/projects/browser-wt/layout at 13ddb52 (= main). Inbox read up to
  "2026-10-22 13:50 coordinator" (main tree copy; worktree copy ends at 2026-10-21). Usage 71 % weekly (claude-usage),
  under the 95 % guard. Read JOB-RULES.md, INBOX.md, NOTES.md, ab-measure SKILL.md, compat PROGRESS.md "#74".
- main does not contain compat yet (#77 mid-merge in the main tree: NOTES/PROGRESS conflicts unresolved, 15:47). The
  layout work does not need compat; the facebook-login fixture and its prelude changes do: merge main again once #77
  commits. QuickJS objects copied from the main tree's out/host (same vendor commit, same flags), touched.
- (1) counter: layout_node_visits() (layout.h; layout.c layout_node and subtree_layout count). Probe out/dev/flex_depth.c
  (untracked) before any fix [logs/155332-c78-nested-flex-depth-before.log]: plain display:flex depth 2/4/6/8/10 ->
  20/340/5460/87380/1398100 visits (x4 per level), 644 ms at 10; WebBloks .wbloks_1 shape the same counts, 636 ms;
  row/column(align-items:center) alternating x8 per two levels, 56172 visits at 10.
- (1) red [logs/155153-c78-nested-flex-red.log]: tests/test_layout.c test_nested_flex_linear (depth 10 and 20 in a forked
  child with alarm(10); gate: visits(20) <= 800 and <= 3 x visits(10); sanity: < 200 ms): "suite layout: passed 182
  failed 6 skipped 0", all three shapes killed by SIGALRM at depth 20.
- Cause, read (layout.c layout_flex, row branch): each item gets flex_item_max_content (a measure at UNBOUNDED_WIDTH),
  a min-content measure (min-width auto: layout at 1 px), a cross-size measure at its final width, then the real layout;
  each of those lays the item's own items out four times. Nothing remembers a measure: 4^depth.
- (1) fix: layout.c MeasureKey/MeasureEntry/MeasureCache + subtree_layout: a nested layout with output off (measure, or
  anything inside one) is looked up per node by (node, depth, min_content, x, y, width, forced content width, containing
  height, collapsed-border halves, parent text style) and stored after computing (frame arena, per-node list capped at
  16 keys, released at the end of layout_run). Atomic boxes not cached (they read the parent's strut). A hit for a placed
  subtree inside a measure widens the parent's content_width as sublayout_end would.
- (1) identity check [logs/155825-c78-cache-list-identity.log]: out/dev/list_dump.c (untracked) hashes the display list
  and every node's box (layout_all_boxes) for all 18 site fixtures at 320/412/1024 px, base 13ddb52 (+ the counter
  only, out/base/13ddb52) vs this tree: 54 of 54 identical. Visits per layout fall on pages with nested measures:
  google-home 4071 -> 326, google-signin 4647 -> 528, hackernews 5670 -> 3805 (table cells), wikipedia 3713 -> 2763,
  kagi 1024 px 3868 -> 1594; flat pages unchanged.
- (1) green [logs/155844-c78-nested-flex-green.log]: "suite layout: passed 188 failed 0 skipped 0"; depth 20: plain 136
  visits 0.08 ms, webbloks 136 / 0.07 ms, alternating 123 / 0.06 ms. Depth probe after
  [logs/155907-c78-nested-flex-depth-after.log]: 76/88/136/256 visits at depth 10/12/20/40 (12 + 6 per level).
- Baseline: my first full run (logs/154808-c78-host-tests-baseline.log) was stopped: it compiled from the worktree while I
  edited layout.c, so it was no baseline. Base counts are #77's on this same commit 13ddb52 (main tree
  logs/153039-c77-host-tests-fix.log): all failed 0, layout 182, css 29, style 86, raster 113, raster_diff 6, wpt_fast
  "passed 99 failed 236 skipped 0". From here every full run is on a frozen copy (git checkout-index into
  ~/scratch/w-6f1f5c/), never the live tree.
- (1) staged for its own commit: index holds layout.c = HEAD + counter + cache only (out/dev/cache-only/layout.c,
  identity re-checked 54/54 [logs/161252-c78-cache-only-list-identity.log]), layout.h, test_layout.c (nested flex tests).
  Full suites on the exported index running: logs/161306-c78-host-tests-cache.log (~/scratch/w-6f1f5c/c78-cache).
- (2) paint order, red [logs/161442-c78-paint-order-red.log]: test_layout.c test_paint_order (8 checks: facebook's shape
  absolute-before-later-relative, negative z under flow, positive z over auto, z-index context holding its negative
  child, auto is not a context, opacity context, moved box keeps its overflow clip, fixed layer holds its descendants)
  against the cache-only build: "suite layout: passed 189 failed 7 skipped 0" (auto-is-not-a-context passes today).
- (2) fix (working tree, unstaged): layout.c PaintSegment per box painted out of flow order (positioned, opacity < 1,
  translate; deferred boxes always), made where the box sits in the tree (layout_block; defer_box for absolute/fixed, so
  index order = tree order), start/content/tail/end offsets, paint parent = the open segment. paint_reorder at the end of
  layout_pass: range tree of segments, clip chains from one scan, per stacking context own box -> negative z -> flow ->
  auto/0 in tree order -> positive z; moved segments get the CLIP_PUSHes opened inside their context written again around
  them; nested fixed layers fold to the outermost. op_size() shared by shift_items, paint_frame and the reorder.
- (2) green [logs/161456-c78-paint-order-green.log]: "suite layout: passed 196 failed 0 skipped 0".
- (1) full host suites on the exported index (cache only) [logs/161306-c78-host-tests-cache.log]: every suite failed 0:
  arena 18, raster 113, html_tokenizer 64, html_tree 69, layout 188, css 29, style 86, cookies 27, url 87, session 33,
  forms 62, selector 69, html5lib_tokenizer 6976 (skipped 60), html5lib_tree 1765 (skipped 27), js_seam 43, js_dom 93,
  js_lifetime 20, js_timers 30, js_events 45, js_scripts 34, js_forms 43, js_frames 31, images 73, web_globals 327,
  error_log 17, script_cache 25, browser 45, ShellTest 11, DomTest 17, BrowserTest 10, wpt_fast "passed 99 failed 236
  skipped 0 (regressions 0, improved 0)", raster_diff 6; JDK 21.0.12.1, clang 22.1.8 (zig cc); "suites failed 0", exit 0.
  html5lib skips are the usual CDATA-state/xmlViolation and #script-off cases (tests/html5lib.py, by design).
  ASan+UBSan layout suite with (1)+(2) [logs/161515-c78-layout-asan.log]: "passed 196 failed 0 skipped 0", no report.
- Merged main 3194081 (#74 compat via 632ca57, #72 F14, m20, #75 start) into layout: PROGRESS.md append conflict (both
  kept, main's first). Full suites on the exported merge index [logs/162827-c78-host-tests-merge.log]: every suite failed 0 (html_tree 73,
  macos_compile 27, web_globals 349, browser 46, layout 188, the rest as above), wpt_fast "passed 100 failed 235 skipped
  0 (regressions 0, improved 0)", raster_diff 6, JDK 21.0.12.1; "suites failed 0", exit 0.
- (2) WPT first pass [logs/163105-c78-wpt-paint-ab.log], frozen builds (out/dev/build-frozen.sh; base = merge index with the
  cache-only layout.c, new = + paint order): css/CSS2/{zindex,zorder,stacking-context,abspos,positioning} + css/css-position,
  963 tests: 458 -> 473 passed, 20 newly passing, 5 newly failing. Causes, read from the tests: (a) floats inside a
  position:relative box that is no formatting context were painted at the outer context's end, outside the box's
  segment, i.e. under its background once the box moved to step 8 (static-position/inline-level-absolute-in-block-level-
  context-004/009/010, position-absolute-dynamic-static-position-floats-004); (b) a fixed box inside a clipping fixed box
  was painted inside the parent's overflow clip (position-fixed-scroll-nested-fixed). Fixed: floats placed inside a
  segment's box paint before its tail (FloatBox.painted, layout_block); deferred (absolute/fixed) segments paint outside
  every clip still open and reopen them after (their own ops already hold their containing block's clip). Guards:
  test_paint_order float_paints_with_its_positioned_box, fixed_escapes_fixed_parent_clip (both pass on the base: they
  guard this change's own regressions, the WPT failures above were their red).
- (2) WPT again [logs/164012-c78-wpt-paint-new2.log]: 458 -> 478 passed, newly passing 20, newly failing 0 (zindex 19 -> 21,
  positioning 313 -> 328, abspos 20 -> 21, css-position 101 -> 103; names in out/dev/wpt/newly-passing.txt, copied to
  reports/conformance/wpt-c78-paint-order.md).
- (2) cost split (out/dev/layout_time.c, gcc -O2, 7 rounds x 41 runs, min of mins; variants cache / segments recorded but
  no reorder / full) [logs/170125-c78-reorder-split2.log]: first version's reorder pass ~100 us on github and wikipedia
  (two op walks + op-by-op copy + a fresh 200 KB buffer); rewritten with clip records kept at layout time (ClipRecord,
  emit_clip_push / CLIP_POP) and whole-region copies (regions between a box's clip push and pop are balanced; only a
  context's edges go op by op): reorder pass github 35.6 us, wikipedia 37.4, hackernews 2.8, kagi 8.5. Output byte-identical
  to the walking version on all 60 fixture lists [logs/170011-c78-paint-order-list-check4.log]; header item counts match.
- (2) clip-chain sharing: consecutive segments re-open only the part of their clip chain that differs (facebook login:
  29 -> 338 clip pushes with per-segment wrapping, see census below; shared chains fix most of that).
- (2) ASan+UBSan [logs/170153-c78-layout-asan2.log]: "suite layout: passed 198 failed 0 skipped 0"; the 20 site fixtures
  x 3 widths under ASan: no report (the probe's own unreleased frame arena aside), hashes equal to the plain build.
- (2) facebook login on the host, frozen builds, Screenshot fixture mode [logs/170534-c78-facebook-login-census.log and
  logs/163227-c78-facebook-login-shots.log]: main 3194081 105 items, load 9.5 s, white; cache only 105 items, 2.2 s, still
  white (byte-identical PNG to main's); + paint order 117 items (clip pushes 29 -> 35), 2.4 s, the form shows (email and
  password fields, Log in, Forgotten password?, Create new account). reports/screens/c78/facebook-login-{before,
  cache-only,after}.png. Left: the field labels sit under the inputs' native box: the inputs carry inline
  "background: transparent" and we still draw the native fill and border (control styling, not this item; not chased).
- (2) full host suites on the final tree (git stash create 87ed2d9 exported to ~/scratch/w-6f1f5c/c78-final)
  [logs/170802-c78-host-tests-final.log]: every suite failed 0: arena 18, raster 113, html_tokenizer 64, html_tree 73, layout 198, css 29, style 86,
  cookies 27, url 87, session 33, forms 62, selector 69, macos_compile 27, html5lib_tokenizer 6976 (skipped 60),
  html5lib_tree 1765 (skipped 27), js_seam 43, js_dom 93, js_lifetime 20, js_timers 30, js_events 45, js_scripts 34,
  js_forms 43, js_frames 31, images 73, web_globals 349, error_log 17, script_cache 25, browser 46, ShellTest 11, DomTest
  17, BrowserTest 10, wpt_fast "passed 100 failed 235 skipped 0 (regressions 0, improved 0)", raster_diff 6; JDK
  21.0.12.1, clang 22.1.8 (zig cc); "suites failed 0", exit 0. html5lib skips: CDATA-state/xmlViolation and #script-off
  cases, by design (tests/html5lib.py).
- Speedometer 3.1 through site_probe (-O1 -g, this tree at 5b7161d, PORT 8531, fixtures linked read-only from the main
  tree) [logs/173039-c78-speedometer-suites.log]: 20 of 20 workloads "finished N/N done true", "no error" on every one
  (CodeMirror and TipTap 2/2, the rest 3/3). The log's trailing "exit 1" is the script's last grep finding no error
  lines under pipefail, not a failed workload.
- Benches per ab-measure, style_bench at -O2 (gcc 14), A = main 3194081, B = layout 5b7161d, A2 = A, 15 rounds x 21 runs,
  hackernews/wikipedia/github/kagi [logs/173147-c78-layout-ab-final.log, .verdict.txt]; host under load from other lanes
  (load 2.2-3.5 on 2 vCPUs): medians all within noise, the floors are +-71..98 % on layout (useless as evidence either
  way). Min of per-process medians: hackernews layout -26.0 % (A/A +1.9 %), style+layout -21.6 % (A/A -3.2 %): faster;
  wikipedia layout -2.4 % (A/A +2.7 %), github +1.0 % (A/A -3.9 %), kagi -1.6 % (A/A -0.2 %): within noise except kagi's
  -1.6 %, which a single min pair does not establish. The reorder pass alone, by the variant split above: github +36 us,
  wikipedia +37 us, hackernews +3, kagi +9 (min of 7 x 41, not an A/A-floored number: a hypothesis-grade split).
- Inbox re-read 17:36 up to "2026-10-22 16:12 coordinator" (main tree copy): nothing for this item. NOTES.md "#78 notes"
  written (decisions with the numbers above).
- WPT all of css/, A = main 3194081 (frozen-main), B = 5b7161d (frozen-new): A [logs/173522-c78-wpt-css-all.log] 12494
  tests, 5882 passed, 6612 failed, 91 skipped. B's first run was cut by my job's 30-min background limit (no result);
  re-run in logs/180628-c78-wpt-css-all-new.log.
- WPT all of css/, B = 5b7161d [logs/180628-c78-wpt-css-all-new.log]: 12494 tests, 5882 -> 6006 passed, 127 newly
  passing, 3 newly failing. Read and re-run alone with WPT_DUMP PNGs [logs/182540-c78-wpt-three.log]:
  css-flexbox/flexbox-items-as-stacking-contexts-001 and flexbox-paint-ordering-002 put z-index on flex items that are
  not positioned; their references use position: relative + z-index, which now paints in stacking order, while the
  tests' flex items did not (z-index on flex items was not modelled): both passed before only because test and
  reference were painted the same wrong way. CSS2/margin-padding-clear/margin-collapse-004: the reference is a
  relative z-index:-1 box now painted under the text (right); the test is a later non-positioned block pulled up over
  the text by a negative margin, which we paint over the text (CSS paints all block backgrounds of a context before its
  inline content, steps 3 and 5; layout paints them in tree order). Same story: it passed because both sides were
  wrong; the test side is a pre-existing gap (NOTES.md #78), not touched here.
- Flex items with z-index are stacking contexts now (Layout.flex_item set by flex_item_layout; paint_segment_open).
  Red against 5b7161d's layout.c [logs/182725-c78-flex-z-red.log]: "passed 198 failed 1" (paint_order_flex_item_z_index);
  green [logs/182740-c78-flex-z-green.log]: "suite layout: passed 199 failed 0 skipped 0". Fixture lists: multiset,
  balance and counts still 60/60 [logs/182758-c78-paint-order-list-check5.log]. The three tests again: 2 pass, 1 fails
  (margin-collapse-004, above). Full css/ re-run on this build: logs/182839-c78-wpt-css-all-new2.log.
- WPT all of css/ on the flex-item z-index build [logs/182839-c78-wpt-css-all-new2.log]: 5882 -> 6008 passed, newly passing
  128, newly failing 2: margin-collapse-004 (as above: the reference is right now, the test side is the steps 3/5 gap)
  and cascade-import-dynamic-002, which fails alone on main and on this build 3 of 3 runs each
  [logs/184547-c78-wpt-cascade-import.log] (order-dependent in full runs; not this change). Report:
  reports/conformance/wpt-c78-paint-order.md; NOTES.md #78 updated.
- Full host suites on the final tree (git stash create 7664df0, ~/scratch/w-6f1f5c/c78-final) running:
  logs/184630-c78-host-tests-final2.log.
- Full host suites on the final tree [logs/184630-c78-host-tests-final2.log]: every suite failed 0, layout 199 (182 at
  13ddb52 + 17 from this item), the rest as the merge run (html_tree 73, macos_compile 27, web_globals 349, browser 46,
  js_seam 43, ShellTest 11, DomTest 17, BrowserTest 10...), wpt_fast "passed 100 failed 235 skipped 0 (regressions 0,
  improved 0)", raster_diff 6; JDK 21.0.12.1; "suites failed 0", exit 0.
- Final ab-measure on a quiet host (load ~1.0) [logs/185859-c78-layout-ab-final2.log, .verdict.txt], A = main 3194081,
  B = eb6d450, 15 rounds A/B/A2 x 21: hackernews layout faster by 25.7 % (floor +-1.4 %), style+layout faster by 17.2 %
  (+-3.1 %); wikipedia and kagi within noise on every row (floors +-0.9..3.3 %); github layout SLOWER by 8.0 % (floor
  +-3.5 %), style+layout within noise (-1.0 %, +-2.2 %). (layout_ab.py prints only SLOWER or "within noise": a drop
  past the floor reads "within noise" there; the wording above is ab-measure's.)
- github's +8 % chased (style_bench variants main / cache-only / B, 12 interleaved rounds, logs/190244-c78-github-split-
  stylebench.log): the cache costs nothing there, the reorder ~210 us a layout. Timers inside paint_reorder: 186 us of it
  was writing the new list into a fresh 200 KB buffer (page faults; the same copy took ~30 us in a harness that reused
  memory). Rewritten: the pass plans the new order as pieces of the old list (PaintPiece) and moves bytes once, in place,
  from the first piece that moves, with a scratch copy of every moving piece except the largest (memmoved): github moves
  61 KB aside instead of 199 KB, wikipedia 5 KB; a list whose boxes all stay put is not touched. Output byte-identical
  on all 60 fixture lists [logs/190825-c78-paint-order-list-check7.log]; style_bench github layout cache-only 2450.9 ->
  B 2539.2 us median (+3.6 %), wikipedia 1462.5 -> 1508.0 (+3.1 %; main 1676.3) [logs/190847-c78-github-split-
  stylebench3.log]: in-harness splits, no A/A floor; the A/B with floors is redone below.
- ASan+UBSan [logs/191023-c78-layout-asan3.log]: layout "passed 199 failed 0 skipped 0"; 60 fixture lists under ASan, no
  report, hashes equal to the plain build. WPT css/CSS2/{zindex,zorder,stacking-context,abspos,positioning},
  css/css-position, css/css-flexbox on this build [logs/191206-c78-wpt-paint-new3.log]: 2360 tests, newly failing vs main
  none, results identical to the css-wide run of eb6d450 for every one of them.
- Full host suites on this tree (git stash create 20d5e10) running: logs/191507-c78-host-tests-final3.log.
- Full host suites on 20d5e10 [logs/191507-c78-host-tests-final3.log]: every suite failed 0 with the counts of
  logs/184630-c78-host-tests-final2.log (layout 199, wpt_fast "passed 100 failed 235 skipped 0 (regressions 0, improved
  0)", raster_diff 6, js_seam 43, ShellTest 11, DomTest 17, BrowserTest 10); JDK 21.0.12.1; "suites failed 0", exit 0.
- Final ab-measure, quiet host (load 1.0-1.2) [logs/192731-c78-layout-ab-final3.log, .verdict.txt], A = main 3194081,
  B = 20d5e10: hackernews layout faster by 24.8 % (floor +-2.6 %), style+layout faster by 16.6 % (+-4.0 %); wikipedia
  layout faster by 5.8 % (+-3.4 %), style+layout within noise (-1.9 %, +-4.3 %); github layout slower by 5.6 % (+-2.8 %),
  style+layout within noise (-0.1 %, +-1.1 %); kagi layout within noise (+0.7 %, +-0.9 %), style +0.8 % (+-0.6 %) and
  style+layout +0.7 % (+-0.6 %) with style.c identical on both sides. NOTES.md "#78" holds the decision.
- Speedometer again on 20d5e10 [logs/192929-c78-speedometer-suites-final.log]: 20 of 20 "done true", no error.
  Facebook login on 20d5e10 [logs/193015-c78-facebook-login-final.log]: PNG byte-identical to
  reports/screens/c78/facebook-login-after.png, 117 items, 35 clip pushes, 1.7 s.
- Done 2026-10-22 19:35. Branch layout: 42f2eec (1) measure cache, a0e3597 merge of main 3194081, 5b7161d (2) paint
  order, 5406cc1 notes, eb6d450 (3) flex-item z-index, 8655d64 (4) in-place reorder, and this line. `git merge-tree
  --write-tree main layout` against main 17574da (#75 m21, #80 start): conflicts only in NOTES.md and PROGRESS.md
  (appends); main has not touched layout.c/layout.h/test_layout.c since 3194081. No APK (coordinator merges and builds).
  Open, not this item's: block backgrounds vs inline content within a context (CSS steps 3/5, WPT margin-collapse-004);
  min-width: 0 stored like the initial value (flex content-based minimum still applied); the login inputs' native box
  drawn over their labels despite inline background: transparent; element 'load' events reaching window capture
  listeners (#74's finding, untouched). Scratch: ~/scratch/w-6f1f5c (exports), out/dev (probes, frozen builds; ignored).

## #79 (worker w-ad8370): two small findings from #74/#76 (branch fix)

- Start 18:04. Inbox (~/projects/browser/INBOX.md) read up to "16:12 coordinator".
- (a) red [logs/180644-c79-red.log]: tests/test_web_globals.c test_element_load_stays_off_window: an element's load
  event reached window capture and bubble listeners, its path ran to the window (5) and document.readyState changed
  ("capture+bubble+ping,5,false"). Fix src/c/js_dom.c dispatch_event: the window joins the path after the document
  except for a "load" event (DOM: a Document's get-the-parent is null then). The page's own load is dispatched at the
  window itself (js_seam.c), so it is untouched.
- (b) red [same log]: tests/test_error_log.c: script-inserted classic scripts logged "<input>:2:2" / "<input>:2:3".
  Fix: native.evalScript(text, url) (src/c/js_web.c, JS_Eval with url as the file name) used by
  src/js/prelude.js runInsertedClassic in place of (0, eval): an external script is named by its URL, inline text by
  document.URL; line and column as the script's own (no wrapper, no offset).
- Green [logs/180718-c79-green.log]: web_globals 382/0, error_log 19/0, js_events 45/0, js_scripts 34/0.
- Full suites with both [logs/180753-c79-host-tests.log]: all "failed 0" (web_globals 382, error_log 19, js_events 45,
  wpt_fast passed 160 failed 247 regressions 0, kagi_stream 2) except two that failed on a full /tmp (a shared 2 GB
  tmpfs; other sessions' files, not deleted): script_cache's F12 test ("writes then 0": every cache write failed) and
  BrowserTest session_written_on_close (its file under /tmp). Rerun with space [logs/181412-c79-rerun-tmp-full-suites.log]:
  script_cache 27/0, BrowserTest 10/0.
- ASan+UBSan web_globals/error_log/js_events [logs/181437-c79-asan.log]: 382/0, 19/0, 45/0 (the one ASan report is
  test_error_log's deliberate crash child). #79 done.

## #80 (worker w-58b4c0): merge layout (#78) and fix (#73 + #79) into main, build m22

- Claimed 18:18. #73 done, #79 done, #78 running (w-6f1f5c): per the item's follow-up I wait (q.py show 78 every 5 min,
  heartbeat; /tmp/c80-wait.sh) instead of releasing. Inbox read: nothing after 16:12. Read-only meanwhile: fix has 13
  commits not in main (it merged main 3917359 in dced3d9, net.js #75 conflict already resolved there: EventSource F5-F7,
  F22 on top of the streams code); layout has 4 (42f2eec flex depth, 5b7161d paint order, 5406cc1 notes).
- 19:31 #78 done. Merge 1, layout (f850236): NOTES/PROGRESS appends only. Host suites on the merged tree
  [logs/193450-c80-host-tests-layout.log]: "suites failed 0"; layout 199/0/0, web_globals 364/0/0, wpt_fast "passed 160
  failed 247 skipped 0 (regressions 0, improved 3)", kagi_stream 2/0/0, raster_diff 6/0/0, macos_compile 27/0/0.
- Merge 2, fix (c393be0): tests/test_layout.c (both sides added tests + calls; both kept), NOTES/PROGRESS appends (#73's
  PROGRESS section moved whole after #75's; its 17:59 merge entry put back inside it). src/c/layout.c auto-merged (#73 F13
  and #78's measure cache in layout_flex): WPT css/css-flexbox, layout branch e722c01 built from git archive vs the merged
  tree [logs/195143-c80-wpt-flexbox.log, logs/200152-c80-wpt-flexbox-ref.log]: both "ran 1394 tests: 318 passed, 1076
  failed, 0 skipped; subtests 285 passed 3708 failed", newly passing 0, newly failing 0. (The first reference run crashed
  every test: main's Browser.java lists the streams module the layout tree lacks; rebuilt its classes from its own source.)
  Host suites [logs/194417-c80-host-tests-fix.log]: "suites failed 0"; layout 205/0/0, web_globals 382/0/0, error_log
  19/0/0, script_cache 27/0/0, js_frames 32/0/0, wpt_fast "passed 160 failed 247 skipped 0 (regressions 0, improved 3)",
  kagi_stream 2/0/0, raster_diff 6/0/0, macos_compile 27/0/0, js_seam 43, ShellTest 11, DomTest 17, BrowserTest 10. JDK
  21.0.12.1. /tmp (shared tmpfs) at 98 % with 47 MB free throughout (others' files; I removed 20 MB of my own scratch).
- After both: Speedometer through the core [logs/200320-c80-speedometer-suites.log]: 20 of 20 workloads "done true", "no
  error" (the script's trailing grep exits 1, as in #77). Facebook login fixture (Screenshot fixture mode, merged tree)
  [logs/200414-c80-facebook-login.log]: 117 items, 1844 ms, PNG byte-identical to reports/screens/c78/facebook-login-after.png:
  the form shows (email, password, Log in, Forgotten password?, Create new account; labels under the inputs, known).
- APK m22 (versionCode 31, 0.22.0-m22) [logs/200439-c80-build-m22.log]: out/browser-m22.apk 4277782 B, sha256
  9678cd921b7eb894f5a17e3d07afb31e2bc7ed41b3eba4e5c1f551ffdad4081a (carries #79's evalScript native and #73's net.js).
  check.sh "checks passed 19 failed 0" [logs/200530-c80-check-m22.log]. Download page from download-page/notes-m22.html:
  network calls False, zip member sha256 9678cd92... matches, OK [logs/200549-c80-download-page-m22.log]. Not published.
  Not run on a device.

## #68 (worker w-58b4c0): Windows exe, a thin Win32 skin over the C core

- Claimed 20:08. Inbox read (nothing after 16:12). Usage: weekly 12 % (claude-usage), under the 95 % guard.
- Wine sizing (apt-get -s on Debian 13, wine 10.0~repack-6): "apt-get install wine" 245 packages, 252.3 MB download,
  1357.4 MB installed; the least, "apt-get install --no-install-recommends wine64", 126 packages, 163.5 MB download,
  924.5 MB installed. Over the ~100 MB line: running the exe waits for the owner's yes (the item blocks on it at the end,
  after everything that needs no Wine). Disk: / 17 GB free.
- Toolchain: zig 0.17.0 cc -target x86_64-windows-gnu (mingw-w64 headers, winpthreads, import libs): a pthread +
  clock_gettime + dirent test links (out/win-probe/t/p.exe, PE32+ x86-64).
- Core for Windows: 20 of 28 src/c files (jni_* excluded) compiled as they were; 8 used POSIX-only calls. New src/c/os.h
  (POSIX: static inline wrappers; Windows: declarations) + src/c/os_windows.c (the one core file that includes
  windows.h): os_make_directory, os_sync (fsync/_commit), os_replace_file (rename / MoveFileEx REPLACE_EXISTING |
  WRITE_THROUGH), os_local_time (localtime_r/localtime_s), os_random_bytes (arc4random_buf/BCryptGenRandom),
  os_set_modified + os_touch (utimes/utimensat / _utime), os_find_bytes (memmem / a loop), OS_OPEN_FLAGS (O_CLOEXEC /
  O_BINARY: the CRT would turn \n into \r\n). Call sites: browser.c, browser_load.c, page_store.c, file_io.c,
  js_web.c, selector.c, session.c, script_cache.c (sys/resource.h now Linux-only), error_log.c (signal crash handler
  POSIX-only; on Windows the skin's exception filter calls error_log_write_crash_file). All 28 + os_windows.c and
  QuickJS (quickjs, libregexp, libunicode, dtoa) compile for x86_64-windows-gnu.
- Host suites after the change [logs/201938-c68-host-tests-os.log]: "suites failed 0"; selector 69, session 33, browser 46, script_cache 27, error_log 19,
  web_globals 382, layout 205, macos_compile 28 (os_windows.c compiles empty there), wpt_fast "passed 160 failed 247
  skipped 0 (regressions 0, improved 3)", kagi_stream 2/0, raster_diff 6/0. JDK 21.0.12.1.
- Win32 skin written: src/win32/win32_skin.h (App: UI-thread, core-thread and shared fields), win32_platform.c (core
  thread, Platform callbacks, WinHTTP one thread per exchange, Downloads, legacy code pages), win32_text.c (GDI advance
  table and glyph masks with a cache and fallback fonts), win32_main.c (window, DIB, chrome as a display list with hit
  regions, URL/console/field editors, clipboard, wheel/keys, select overlay, crash filter); browser.manifest + browser.rc
  (UTF-8 code page, per-monitor DPI v2). scripts/build-windows.sh (zig cc, JS embedded as C data, engine id = source
  hash), scripts/check-windows.sh (static checks), tests/windows_compile.sh (run.sh suite).
- Builds [logs/203240-c68-build-windows-1.log .. logs/204034-c68-build-windows-4.log]: two compile errors fixed (UNICODE
  for IDC_* names; __DATE__ engine id -> source hash), then clean with -Wall -Wextra -Werror.
- out/browser-m23.exe [logs/204242-c68-build-windows-m23.log]: 2909184 B, sha256
  254766584b8a507e14e08df440fa06b2a2c5b5828a64c3ba3c0bdbdf160fb5be (the next build number after m22). Static checks
  [logs/204245-c68-check-windows-m23.log]: "checks passed 6 failed 0" (AMD64, GUI
  subsystem, imports only KERNEL32 USER32 GDI32 WINHTTP bcrypt + UCRT api sets, manifest 1125 B, prelude + 14 modules
  embedded).
- Renderer against the Java2D reference, all eleven fixtures at both sizes [logs/204122-c68-raster-diff-all.log]: "suite
  raster_diff: passed 22 failed 0 skipped 0", tolerance 16/255 for 0.9999 of non-text pixels.
- Host suites [logs/204252-c68-host-tests-skin.log]: "suites failed 0"; windows_compile 31/0/0 (new), macos_compile 28/0/0, layout 205, web_globals 382,
  browser 46, wpt_fast "passed 160 failed 247 skipped 0 (regressions 0, improved 3)", kagi_stream 2/0, raster_diff 6/0.
  JDK 21.0.12.1.
- Not run: no Wine. Blocking for the owner's yes on: sudo apt-get install --no-install-recommends wine64 (Debian 13,
  wine 10.0~repack-6: 126 packages, 163.5 MB download, 924.5 MB installed). NOTES.md "#68" has the design, the gaps, and
  a finding about Browser.java (cancelled requests never answered: their fetch slots stay for the process lifetime).

## #81 (worker w-2afaa6): cancelled requests always end (Browser.java, host platform), platform.h rule

- Claimed 20:47. Inbox read up to the 16:12 entry (nothing newer). Usage: weekly 13 % (claude-usage), under the 95 % guard.
- Read: NOTES.md "#67", "#68" (Found on the way), "#75"; src/c/browser_fetch.c, platform.h, Browser.java, src/host/host_platform.c,
  src/win32/win32_platform.c.
- Code reading (before any test): the core frees a slot only on EVENT_FETCH_COMPLETE / EVENT_FETCH_END for an OWNER_NONE slot
  (src/c/browser_fetch.c fetch_handle_event, "Its owner died"). Browser.java exchange() posts nothing when cancelled on ANY
  path: before start (`if (cancelled.remove(id) ...) return`), stream end (`if (!cancelled.remove(id)) postFetchEnd`), whole
  complete and the catch (`!cancelled.remove(id) && ...`). Cancels come from fetch abort / EventSource close (browser_tab.c
  poll_net flag 4), navigation (browser_load.c load_cancel_all: document, sheets, scripts, frames), image resets
  (browser_tab.c tab_reset_images), tab close (tab_destroy: images, fetch/XHR, streams) and a timed-out blocking fetch.
  Host C platform: always posts, but a cancel only sets an id in a 64-entry ring (host_fetch_cancel: past 64 cancels every
  new id overwrites entry 0) checked between reads, so a silent stream (Kagi's shape) holds its slot until the server
  closes or the 300 s stream timeout. Win32 (win32_platform.c fetch_main "done:"): one complete/end on every path already.
- Slot table bound: browser_fetch.c slot_acquire refuses past 0xFFFF slots (the id keeps the index in 16 bits, send_hop).
- Observability (no behaviour change): BrowserCounters.fetch_slots (made = high-water) and fetch_slots_in_use (browser.h,
  browser.c browser_counters), JNI counters() 6 -> 8 values (jni_browser.c); FETCH_SLOT_LIMIT 0xFFFF named in
  browser_internal.h and Browser.fetch_slot_limit (browser_fetch.c slot_acquire) so a test can fill the table cheaply.
- Red tests: tests/test_browser.c cancel_cases (C host platform) and tests/BrowserTest.java cancelRound (Browser.java on
  the host JVM, the phone's platform code): 12 each of fetch aborted in its own turn, EventSource closed in its own turn,
  fetch aborted after the head on a dripping and on a silent stream (Kagi's shape), EventSource closed after its first
  message; a navigation leaving 4 sheets in flight, a page left with 4 images in flight, a navigation replaced before its
  document, a tab closed with 12 streams + 12 XHRs open; then 3 s for in-use slots to reach 0; twice.
  - Java red [logs/210007-c81-browsertest-red.log]: "FAIL cancelled_requests_release_their_slots: 93 of 93 slots in use",
    "FAIL second_round_reuses_slots: 186 of 186 slots in use, 93 made after round one"; the server saw 6 of 24 own-turn
    fetches (18 cancelled before the exchange began, 6 after); "passed 10 failed 2 skipped 0", JDK 21.0.12.1.
  - C host red [logs/205721-c81-test-browser-red.log]: "34 of 60 slots in use", "68 of 121 slots in use, 60 made after
    round one" (silent streams held until the server's 10 s, ring-forgotten cancels read to the end), then SIGSEGV
    [logs/205748-c81-test-browser-red-gdb.log: free() in http_main after browser_destroy]: test_browser's stop() destroyed the
    browser while HTTP threads still ran; stop() now waits for them first (bounded 15 s).
- Fix, host C platform (src/host/host_platform.{h,c}): the 64-id cancel ring is replaced by the list of HTTP jobs in flight
  (HostPlatform.jobs, under lock); host_fetch_cancel marks the job and shutdown()s its socket, so a read blocked on a
  silent stream returns now; a job cancelled before it connects never connects; a cancelled job ends with
  "IOException: Canceled" (stream end or complete), never with the partial body as an answer. Green
  [logs/210153-c81-test-browser-green.log]: "suite browser: passed 51 failed 0 skipped 0"; round one made 60 slots, the
  server saw 1 of 24 own-turn fetches (23 cancelled before connecting).
- Fix, Browser.java, first try (thread posts the answer with an error when cancelled): still red
  [logs/210215-c81-browsertest-green.log, misnamed: "36 of 48 slots in use"]. Thread dump (out/c81/jstack.txt): OpenJDK's
  HttpURLConnection.disconnect() from another thread waits on ChunkedInputStream's lock, which the reader holds while
  blocked in a socket read; so the read never ends before data or the 300 s stream timeout.
- Fix, Browser.java, kept: one Exchange record per request (stream flag, answered AtomicBoolean, cancelled, connection)
  replaces the `open` map and the `cancelled` id set (which kept ids forever when a cancel came after the answer; a slot's
  id returns after 65536 hops). fetchCancel removes the record and answers at once (CANCELLED end/complete through the
  inbox), then asks disconnect(); the exchange thread posts its final answer only if it wins `answered`; nothing posts
  while closing. Green [logs/210523-c81-browsertest-green.log]: "passed 12 failed 0 skipped 0", JDK 21.0.12.1; round
  one made 36 slots; the server saw 5 of 24 own-turn fetches.
- platform.h: the rule written at PlatformRequest (one complete or end per request, cancelled ones included; cancel is
  not an answer; may come after the answer or before the exchange; a platform may answer from fetch_cancel).
- Win32 (src/win32/win32_platform.c fetch_main): already one answer per request on every path (done: label), cancel
  closes the WinHTTP handle; nothing changed.
- Full table (test_browser slot_table_full_cases, limit lowered to 4, four held streams), what the page sees: fetch()
  rejects "TypeError: Failed to fetch: out of memory"; XHR fires error with status 0; an inserted <script> and an
  Image fire error; a navigation changes the URL bar and history, then stays loading (progress 0.05, title "") with no
  console line, until another navigation once slots are free (that one loads).
- Host suites [logs/210605-c81-host-tests.log]: "suites failed 0"; browser 51/0/0 (was 46; +5: cancel rounds and the
  full-table case), BrowserTest 12/0/0 (was 10), ShellTest 11/0/0, DomTest 17/0/0, js_seam 43/0/0, web_globals 382, layout
  205, raster 113, selector 69, session 33, url 87, macos_compile 28/0/0, windows_compile 31/0/0, html5lib tokenizer 6976/0
  skipped 60 and tree 1765/0 skipped 27 (the suite's standing skips: CDATA-state and xmlViolation tokenizer cases,
  #script-off tree cases), wpt_fast "passed 160 failed 247 skipped 0 (regressions 0, improved 3)" (as before), kagi_stream
  2/0/0, raster_diff 6/0/0. JDK 21.0.12.1, host cc clang 22.1.8. Side effect seen in kagi_stream: site_probe's Kagi load
  1529 ms (was 11529 ms in out/host/kagi-stream before: the aborted silent stream held the C host until the server's 10 s).
- Speedometer through the core [logs/210932-c81-speedometer-suites.log]: 20 of 20 workloads "done true", "no error" (the
  script's trailing grep exits 1, as in #77/#80).
- Tests print round two's slot count too; rerun [logs/211016-c81-browser-suites-rerun.log]: test_browser "passed 51
  failed 0 skipped 0", slots made 60 after round one and 60 after round two; BrowserTest "passed 12 failed 0 skipped 0",
  36 and 36. ASan+UBSan (gcc 14.2.0) of test_browser [logs/211043-c81-browser-asan.log]: "suite browser: passed 51 failed 0
  skipped 0", no sanitizer report.
- NOTES.md "#81" written (rule, per-platform fix and why, slot table bound and what a page sees, Win32 suspicion).
- APK m24 (versionCode 32, 0.24.0-m24; scripts/build.sh and check.sh bumped; m23 is #68's exe) [logs/211228-c81-build-m24.log]:
  out/browser-m24.apk 4277782 B (same byte size as m22: zipalign padding; entries total 4725149 B vs m22's 4724293 B),
  sha256 685d609cdab43e3c45952959ee7c2e0a61846d7a99c56bcee5fbd8a30d986c6a; classes.dex carries "IOException: Canceled"
  (the new Browser.java). check.sh "checks passed 19 failed 0" [logs/211325-c81-check-m24.log] (apksigner, zipalign,
  badging versionCode='32' versionName='0.24.0-m24', llvm-readelf per ABI, JNI exports match the dex natives).
  Download page from download-page/notes-m24.html: network calls False, zip member browser-m24.apk sha256 685d609c...
  matches, OK [logs/211346-c81-download-page-m24.log]. Not published. Not run on a device.

## #82 (worker w-587c61): merge compat (#76 PerformanceObserver) into main, build m25

- Claimed 09:53 (2026-10-23). Inbox read up to "2026-10-22 16:12 coordinator" (nothing newer). Usage: weekly 14 %
  (claude-usage), under the 95 % guard. main at 0361d68, compat at 140888e (one commit past the merge base 6bdad37,
  which #77 merged). Owner's m24 console: "PerformanceNavigationTiming is not defined", "cannot read property
  querySelector of undefined" (sahibinden.com challenge, by the brief's guess).
- Merge compat (140888e): NOTES.md/PROGRESS.md append conflicts only, both sides kept (#76's sections placed after #74's,
  its branch sibling). src/js/prelude.js and tests/test_web_globals.c merged without conflict; #75's streams/net.js and
  #81 (Browser.java, host_platform.c) untouched by #76, nothing to port. Host suites on the merged tree
  [logs/095549-c82-host-tests-merge.log]: "suites failed 0"; web_globals 387/0/0 (382 + #76's 5), browser 51/0/0,
  js_seam 43, ShellTest 11, DomTest 17, BrowserTest 12, layout 205, raster 113, wpt_fast "passed 160 failed 247 skipped 0
  (regressions 0, improved 3)", kagi_stream 2/0/0, raster_diff 6/0/0, macos_compile 28, windows_compile 31; html5lib
  tokenizer 6976/0 skipped 60 and tree 1765/0 skipped 27 (the standing skips). JDK 21.0.12.1, host cc clang 22.1.8.
- Challenge fixture on the merged tree (out/host/site_probe, --fixtures-only, 8 s run) [logs/095907-c82-challenge-offline-merged.log]:
  no uncaught error, no console line; neither "PerformanceNavigationTiming is not defined" nor "querySelector of
  undefined". The page ends on "Tarayıcı desteklenmiyor" (browser not supported). Same binary with m24's src/js (git
  archive 0361d68 into out/c82/m24-js) [logs/095930-c82-challenge-offline-m24-prelude.log]: "Uncaught TypeError: not a
  function at hW (https://www.sahibinden.com/cdn-cgi/challenge-platform/h/b/orchestrate/chl_page/v1?ray=a4e886f1ea8aba2b:2:9263)",
  i.e. #76's PerformanceObserver, now named by URL (#79). So the saved script build does not reproduce the owner's m24
  wording. Inference, not tested: Cloudflare serves a newly obfuscated orchestrate script per ray, and the owner's copy
  names PerformanceNavigationTiming as a global (the merged tree defines it); whether their querySelector error followed
  from that one cannot be told from this fixture.
- Which gate refuses, merged tree, diagnostic page copy (out/c82/diag, a logging getter per name on window, not in the
  tree; the getter makes `'Worker' in window` true, the value stays undefined) [logs/100024-c82-challenge-diag-reads.log]: "diag read PerformanceObserver -> function", "diag read Worker ->
  undefined", then "not supported shown"; it never reads ReadableStream / WritableStream / PerformanceNavigationTiming.
  The refusal is the challenge's support gate on dedicated Workers (streams landed with #75, so Worker is the first
  missing piece now). Per the brief: the challenge refusing us, said and stopped; no fix attempted.
- Speedometer through the core, merged tree [logs/100102-c82-speedometer-suites.log]: 20 of 20 workloads "done true", "no
  error" on every one (the script's exit 1 is its last empty error grep under pipefail, as in #77/#80/#81).
- APK m25 (versionCode 33, 0.25.0-m25; scripts/build.sh and check.sh bumped) [logs/100138-c82-build-m25.log]:
  out/browser-m25.apk 4294166 B, sha256 6c054176adf971770ed44e8367105aa7a0a42f459322227d8a1bdee8fca36952;
  assets/prelude.js in the APK byte-identical to src/js/prelude.js (PerformanceObserver x18, PerformanceNavigationTiming x3).
  check.sh "checks passed 19 failed 0" [logs/100239-c82-check-m25.log] (apksigner v2, zipalign -P 16, badging
  versionCode='33' versionName='0.25.0-m25', llvm-readelf per ABI, JNI exports match the dex natives).
  Download page from download-page/notes-m25.html: network calls False, zip member browser-m25.apk sha256 6c054176...
  matches, OK [logs/100253-c82-download-page-m25.log]. Not published. Not run on a device.
- NOTES.md "#82" written. Done 2026-10-23 10:03.

## #83 (worker w-587c61): Web Workers (dedicated), owner said yes 2026-10-23

- Claimed 10:05 (2026-10-23). Inbox read up to "2026-10-22 16:12 coordinator" (nothing newer). Usage: weekly 14 %
  (claude-usage, 09:53), under the 95 % guard. main at 6e48e12 (#82: compat merged, m25 built). Next APK number: m26;
  the Windows exe after it: m27 (INBOX 2026-10-21: numbers follow build order, never reused).
- Read: JOB-RULES.md, INBOX.md, NOTES.md (#67 design + status, #75 streams, #76/#82 challenge, #68, #81),
  conformance-loop and ab-measure skills.
- Design written: NOTES.md "#83" (lifetimes: worker thread owns its arena/runtime, a shared mailbox with two references,
  the page handle in the owner page's arena, the process waits for live threads; messages through
  StructuredSerialize/Deserialize bytes; worker network through the core with routes; scripts; global scope; cap 16).
- WPT workers/ sized before fetching: 607 files, 411630 B content (GitHub trees API, tree 19e03cc of 819e9fa); added
  to the sparse checkout (git sparse-checkout add /workers/): 2.6 MB on disk. Under the ~100 MB line.
- Harness for worker tests (before any product code): tests/wpt/server.py serves wptserve's dedicated worker variants
  (foo.any.worker.html + generated foo.any.worker.js, foo.any.worker-module.{html,js}, foo.worker.html for a test's own
  foo.worker.js); tests/wpt/run.py discovers them (.any.js with dedicatedworker/worker/dedicatedworker-module globals,
  .worker.js files); scripts/wpt-checkout.sh lists /workers/. Baseline, WPT 819e9fa workers/ [logs/101406-c83-wpt-workers-baseline.log]:
  "ran 252 tests in 258 s: 1 passed, 251 failed, 48 skipped; subtests 3 passed 435 failed"
  (reports/conformance/wpt-workers-baseline.{md,json.gz}). Top causes: "Worker is not defined" 130 tests, harness
  TIMEOUT 61, "SharedWorker is not defined" 57 (stays: no SharedWorker by design). JDK 21.0.12.1.
- Structured serialization (js_web.c): clone_value's one walk replaced by StructuredSerialize to bytes and
  StructuredDeserialize from them (CloneRealm: intrinsics + platform prototypes per realm, JsPage.clone); adds BigInt
  objects, DOMException, ArrayBuffer transfer (detach), structuredClone(value, {transfer}). web_globals 387/0/0 on it
  [logs/103432-c83-web-globals-clone2.log] (one fix on the way: Map/Set wrote one element short, 384/3 in
  logs/103413-c83-web-globals-clone.log).
- Workers: src/c/js_worker.c (mailbox, thread, natives, page side), src/js/workerscope.js (global scope),
  src/js/worker.js (Worker interface), prelude.js (lazy Worker, hooks.worker, no SharedArrayBuffer), browser.c
  (EVENT_WORKER: wake -> js_tab_poll_workers -> tab_after_script), js_web.c routes (NetRoute.local, worker requests and
  answers), js_seam.c (page/frame end tells workers, process waits for threads), url.js (a blob: URL's origin is its
  path's). Module lists: browser.c/h (16), Browser.java, js_test_util.h; js_worker.c added to every build list.
- tests/test_js_workers.c (new suite, JS layer, blob: workers): red with the pre-#83 JS (1fc9798's src/js + the two new
  modules) [logs/103823-c83-js-workers-red-base-js.log]: "passed 6 failed 33", "ReferenceError: Worker is not defined".
  First run on the new tree "passed 30 failed 9" (JS_Eval needs NUL-terminated script bytes) then 38/1 (blob: URL origin
  'null' in url.js; and a test variable shadowing window.origin), then 39/0 [logs/104007-c83-js-workers-4.log];
  5 more runs 39/0 each [logs/104014-c83-js-workers-repeat.log]; gcc ASan+UBSan 39/0, no report
  [logs/104029-c83-js-workers-asan.log].
- Host suites, first run [logs/104133-c83-host-tests-1.log]: js_frames 30/2 and wpt_fast regression 1
  (v8-code-cache.html): a frame's context has no DOMException global (QuickJS-ng adds it only to a runtime's first
  context), the new DOMException intrinsics threw on its prototype and left the exception pending. clone_intrinsic now
  returns undefined quietly. Second run [logs/104837-c83-host-tests-2.log]: "suites failed 0"; js_workers 39/0/0 (new), js_frames 32, web_globals 387,
  browser 51, BrowserTest 12, ShellTest 11, DomTest 17, js_seam 43, macos_compile 29, windows_compile 32, wpt_fast "passed
  160 failed 247 skipped 0 (regressions 0, improved 5)", kagi_stream 2/0, raster_diff 6/0, html5lib 6976/0 skip 60 and
  1765/0 skip 27 (standing). JDK 21.0.12.1, clang 22.1.8.
- ThreadSanitizer (gcc 14, QuickJS objects rebuilt with -fsanitize=thread into out/c83/tsan; run under setarch -R, TSan
  aborts on this kernel's ASLR otherwise) [logs/105318-c83-js-workers-tsan.log]: "suite js_workers: passed 39 failed 0
  skipped 0", no ThreadSanitizer report.
- Network-backed worker cases in tests/test_browser.c worker_cases (core + loopback server): script over http,
  importScripts order / missing (NetworkError) / text/html (NetworkError), fetch with same-origin cookies, sync XHR,
  module worker with an import (and importScripts refused with TypeError), EventSource, a streamed body, a data: URL
  worker, a 404 and a text/html worker script (error Event + console line), workers after a navigation. Red with the
  pre-#83 JS (out/c83/red-tree/src/js) [logs/105504-c83-test-browser-workers-red-base-js.log]: "passed 51 failed 15".
  Green [logs/105448-c83-test-browser-workers.log]: "suite browser: passed 66 failed 0 skipped 0" (one test expectation fixed on the way:
  typeof importScripts is 'function' in a module worker; calling it throws TypeError, which the case now checks).
- tests/BrowserTest.java worker_through_java_platform (the phone's platform: the worker thread's wake reaches the skin,
  its fetch goes out through Browser.java) [logs/105647-c83-browsertest-worker.log]: "passed 13 failed 0 skipped 0".
- WPT workers/ round 1 (workers in, harness unchanged) [logs/105751-c83-wpt-workers-r1.log]: "ran 252 tests: 120 passed, 132 failed, 48 skipped;
  subtests 451 passed 354 failed"; --diff against the baseline: newly passing 119, newly failing 0
  (reports/conformance/wpt-workers-r1.{md,json.gz}).
- Round 2 fixes: page event classes say [object MessageEvent] and need new; a worker's message data as sent (undefined
  stays undefined, page and worker); a script that does not parse is a plain Event (classic and module), runtime errors
  ErrorEvents; string timer handlers in workers; requestAnimationFrame in workers (16 ms timer); User Timing marks and
  measures in workers; self readonly, name replaceable and own; transfer lists of non-objects throw TypeError;
  WorkerNavigator/WorkerLocation/Crypto/Performance refuse cloning; importScripts checks the MIME type for every scheme
  and reads the worker's own blob: URLs; error filename from the first frame with a URL; FormData.length 0; <base href>
  for the script URL; an unhandled worker error is fired at the window (window.onerror gets the five-argument form for
  ErrorEvents, js_dom.c handler_listener). js_workers 41/0 (two new cases: parse error is a plain Event + console line;
  JSON.parse error is an ErrorEvent).
- Round 2 [logs/110406-c83-wpt-workers-r2.log]: "ran 252 tests: 147 passed, 105 failed, 48 skipped; subtests 503 passed 302 failed"; --diff r1 -> r2:
  newly passing 27, newly failing 0. Host suites [logs/110544-c83-host-tests-3.log]: "suites failed 0"; js_workers 41, browser 66, wpt_fast "passed 160
  failed 247 skipped 0 (regressions 0, improved 5)". JDK 21.0.12.1.
- Challenge fixture with workers (offline, out/host/site_probe --log-requests; diagnostic copy out/c83/diag logs Worker
  traffic and cookies, not in the tree): the support gate passes now (`new Worker(blob:...)` then `terminate()`, no
  messages) and the page went to "JavaScript ve çerezler gereklidir" (JavaScript and cookies are required)
  [logs/111115-c83-challenge-offline-workers.log, logs/111238-c83-challenge-diag-worker.log: "cookieEnabled false"].
  navigator.cookieEnabled was hard-coded false since m6 (before the cookie jar); fixed to true with a red test
  (web_globals red 386/2 [logs/111259-c83-cookie-enabled-red.log], green 388/0). Then offline the page says
  "Cihaz saati hatalı" (device clock is wrong) [logs/111332-c83-challenge-diag-cookies.log]: the fixture's
  cITimeS is 1792672371 (2026-10-22 15:32), about 20 h before this run; expected for a day-old fixture (inference).
- One live fresh run (rules of #76: no spoofing, no owner cookies, standard APIs only), the Java platform (SiteProbe,
  -Dprobe.logRequests=true, a recorder hook added for host tools) [logs/111441-c83-challenge-live.log]:
  GET / -> 403 challenge; GET orchestrate (200, 255687 B); GET challenges.cloudflare.com/turnstile/v0/b/d2d3316b729e/
  api.js?onload=DraY9&render=explicit (200, 86732 B); GET /favicon.ico (200); POST /cdn-cgi/challenge-platform/h/b/fo/
  .../a4ef4a4bfe07db8b/... (200, 107272 B); the URL becomes /?__cf_chl_rt_tk=...; then "Performing security
  verification" for the rest of the ~10 s run, no console error, no further request (no Turnstile iframe from
  challenges.cloudflare.com was requested). It no longer says "Browser not supported".
- Nested workers (a worker's own new Worker): handles in WorkerHandles (a page's or a worker's), a child wakes its parent's
  thread (children_posted on the parent's mailbox, which it holds a reference to until it ends), the parent handles the
  child's records as its tasks: messages and errors through the same worker.js (shared.base, shared.propagate), console
  and load failures passed up, requests forwarded up under the parent's own ids and the answers mapped back down
  (ForwardedRequest), children ended with their parent. Nested threads bounded by 64 live worker threads in the process.
  The error event's cancellation is checked after a microtask checkpoint ('error', jobs, 'errorcheck'), page and worker.
  Red with the pre-nested JS (11e40d8's src/js): js_workers "passed 42 failed 8" ("Worker is not defined" in the worker)
  [logs/112105-c83-nested-red-old-js.log], test_browser "passed 66 failed 2"
  [logs/112206-c83-test-browser-nested-red.log]. Green: js_workers 50/0, browser 68/0 (nested requests and an
  EventSource through the parent). ASan+UBSan 50/0 no report [logs/112234-c83-js-workers-asan-2.log]; TSan 50/0 no
  report [logs/112336-c83-js-workers-tsan-2.log].
- WPT round 3 [logs/112415-c83-wpt-workers-r3.log]: "ran 252 tests: 156 passed, 96 failed, 48 skipped; subtests 533 passed 272 failed", newly passing 9,
  newly failing 0. Round 4 (the Worker constructor converts its URL once: a recursive toString used to re-enter from
  the error message and ran exponentially into the 5 s budget; importScripts resolves object URLs before running any and
  checks their type) [logs/112733-c83-wpt-workers-r4.log]: "ran 252 tests: 159 passed, 93 failed, 48 skipped; subtests 558 passed 252 failed", newly
  passing 3, newly failing 0. Host suites [logs/112854-c83-host-tests-4.log]: "suites failed 0"; js_workers 50, browser 68, BrowserTest 13,
  web_globals 388, wpt_fast "passed 160 failed 247 skipped 0 (regressions 0, improved 5)". JDK 21.0.12.1.
- WPT gate (conformance-loop phase 4): 60 workers/ tests spread over round 4's runnable ones (no harness timeout, no
  TIMEOUT/NOTRUN subtest) added to tests/wpt/fast-subset.txt with their round-4 results in fast-expected.json (467
  expectations). Three runs [logs/113354-c83-wpt-fast-gate-3runs.log]: "suite wpt_fast: passed 202 failed 265 skipped 0 (regressions 0,
  improved 5)" each time. Red when one expectation is raised (shared-worker-parse-error-failure set to pass)
  [logs/212148-89-gate-raised.log]: "REGRESSION ...", "(regressions 1, improved 5)", exit 1.
- Worker variants of the other checked-out directories (streams, fetch/api, url, xhr, dom, encoding/streams; the
  .any.worker.html variants run.py discovers now) [logs/113925-c83-wpt-worker-variants.log]: "ran 247 tests: 136 passed, 111 failed, 0 skipped; subtests
  3661 passed 2059 failed" (reports/conformance/wpt-worker-variants-r1.{md,json.gz}). Their window variants on the same
  build [logs/114022-c83-wpt-window-variants.log]: "ran 245 tests: 131 passed, 114 failed; subtests 3495 passed 2042 failed". Only 2 worker variants pass
  fewer subtests than their window twin: xhr/idlharness (14: no XMLHttpRequestEventTarget interface object in workers)
  and url/historical (1).
- Speedometer through the core [logs/114124-c83-speedometer-suites.log]: 20 of 20 workloads "done true", "no error"
  on every one (the script's exit 1 is its last empty error grep, as in #77/#80/#81/#82).
- Page-load A/B (ab-measure, workers unused), the core at m25 6e48e12 vs this tree, load_bench A_KIND=core, 12 sites, 15
  rounds A/B/A2 [logs/114206-c83-load-ab.log, .verdict.txt]: first paint geomean B/A 1.001 [0.973, 1.039] vs A/A 0.976 [0.953, 1.011];
  complete 1.002 [0.967, 1.038] vs A/A 0.991 [0.957, 1.020]: within noise; all 24 rows within noise (hackernews complete:
  floor over 20 %). Another lane's load bench ran during part of it (load 1.6-2.2). Prelude A/B [logs/121212-c83-prelude-ab.log]: navigate within
  noise (+0.2 % floor 6.9 %, +1.3 % floor 63.8 %), touched within noise (+8.8 % floor 47.3 %, +12.7 % floor 43.7 %, min
  ratios +11.6/+11.8 %); a base/new/variant rotation [logs/121331-c83-prelude-touched-variants.log] did not pin it on
  the SharedArrayBuffer delete. Written into NOTES.md "#83 status" with the decision (kept).
- APK m26 (versionCode 34, 0.26.0-m26; scripts/build.sh and check.sh bumped) [logs/121442-c83-build-m26.log]:
  out/browser-m26.apk 4384407 B, sha256 3d216ce1604b890ac01956a1b8ed955116950d2dcf41e94ce601bc3df66afe76; assets carry
  worker.js and workerscope.js, prelude.js byte-identical to src/js; both ABIs' libbrowser.so carry the worker natives.
  check.sh "checks passed 19 failed 0" [logs/121546-c83-check-m26.log] ("prelude modules listed: 16; missing from
  assets: none"). Download page from download-page/notes-m26.html: network calls False, zip member browser-m26.apk sha256
  3d216ce1... matches, OK [logs/121552-c83-download-page-m26.log]. Not published. Not run on a device.
- Windows exe m27 (the next number after m26) [logs/121605-c83-build-windows-m27.log]: out/browser-m27.exe 3022336 B, sha256
  c0678b7b9ea4c7278fab5225c6547bad981baa10c7e1cd42f55e76c09a23f87e (zig 0.17.0 -O2; worker threads through
  winpthreads, linked in). check-windows.sh "checks passed 6 failed 0" [logs/121645-c83-check-windows-m27.log]
  ("modules listed: 16; missing from the embedded JS: none"; imports KERNEL32 USER32 GDI32 WINHTTP bcrypt + UCRT only).
  Download page download-page/index-windows.html from notes-m27.html + template-windows.html (its subtitle said "first
  build, never run"; now "test build, not yet run on Windows"): network calls False, zip member browser-m27.exe sha256
  c0678b7b... matches, OK [logs/121701-c83-download-page-m27.log]. Not published. Not run (no Wine).
- Final host suites on c92b1be [logs/121716-c83-host-tests-final.log]: "suites failed 0"; js_workers 50/0/0, browser 68/0/0, BrowserTest 13/0/0, ShellTest
  11, DomTest 17, js_seam 43, web_globals 388, js_frames 32, layout 205, raster 113, macos_compile 29, windows_compile 32,
  html5lib tokenizer 6976/0 skipped 60 and tree 1765/0 skipped 27 (the standing CDATA-state/xmlViolation and #script-off
  skips), wpt_fast "passed 202 failed 265 skipped 0 (regressions 0, improved 5)" (60 worker tests added), kagi_stream
  2/0/0, raster_diff 6/0/0. JDK 21.0.12.1, host cc clang 22.1.8. No Node in these suites.
- Done 2026-10-23 12:20. Not done, with reasons: NOTES.md "#83 status", "Left out".

## #84 (worker w-426990): internal about: pages over the core's own state (branch viz)

- Claimed 10:46 (2026-10-23). Worktree ~/projects/browser-wt/viz, branch viz at 1fc9798 (= main then; #83 Web Workers
  is changing main). Inbox read up to "2026-10-21 coordinator" (nothing newer). Usage: weekly 15 % (claude-usage), under
  the 95 % guard. Ports for anything served: 8600-8699 (Speedometer mirror on 8631).
- Read: JOB-RULES.md, INBOX.md, NOTES.md (#67 design + status, #81, #83), browser.h, browser_internal.h, browser_load.c
  (load_navigate, show), browser_tab.c (tab_tap, queue_navigation), url.c (url_from_typed, url_resolve refuses non-http),
  layout.h (layout_document, layout_all_boxes), style.h, dom.h, arena.{h,c}, js_seam.h, js_page.h, script_cache.{h,c},
  error_log.h, timing.h, tests/test_browser.c, tests/run.sh.
- Design (written into src/c/browser_about.c's head comment and browser_internal.h about_page): an about: URL is a navigation
  like any other, but browser_load.c load_navigate hands it to start_about before the stored-copy and network paths;
  about_page (browser_about.c) writes the HTML into the PageLoad arena (page-load lifetime, where a response would be),
  then the normal parse -> show path renders it. No platform call, no request. The inspected tab: tab=N, else the tab
  active before (Browser.previous_tab, set in open_tab/switch_to), else the tab itself, whose old page is still shown
  when the page is made. The URL gets tab= filled in (reload inspects the same tab). Typed/posted about: URLs:
  url.c url_is_about + about_typed; links between about: pages: browser_tab.c tab_tap (a web page's about: link stays
  refused by url_resolve).
- Red tests first. tests/test_arena.c reset_keeps_high_water + smaller_reset_keeps_high_water: red on the old arena.c
  [logs/105449-c84-arena-red.log: "passed 18 failed 2"], green [logs/105453-c84-arena-green.log: "passed 20 failed 0"].
  tests/test_url.c typed_about_page, typed_about_scheme_lowercased, posted_about_page: red
  [logs/105516-c84-url-red.log: "passed 89 failed 3"], green [logs/105528-c84-url-green.log: "passed 92 failed 0"].
  tests/test_about.c (new suite "about", in tests/run.sh and tests/suite.sh): every page opened from a second tab over
  the HN fixture, key rows asserted (element count = the page's getElementsByTagName('*').length, a <details> tree, a
  computed style on <body>, a row per laid-out box at 412 px, a row per display list item = the inspected list's item
  count, every lifetime in memory, fetch "requests started" = BrowserCounters.fetches, scriptcache entries naming the
  wikipedia-portal script URL with a cache directory, the log showing a console.error), each page's content width
  <= 412, no "Uncaught"; navigation rules; and the inspected display list byte-identical before/after. Red against the
  unchanged core [logs/110532-c84-about-red.log: "suite about: passed 30 failed 35 skipped 0" -- the 30 are the
  fits/uncaught/unchanged checks a 404 page also passes]; green [logs/110629-c84-about-green.log: "suite about: passed
  65 failed 0 skipped 0"] (the first run had one test selector looking in the wrong table, logs/110430-c84-about-first.log).
- Files: src/c/browser_about.c (new: the ten pages), browser_internal.h (about_page, Browser.previous_tab, BrowserTab
  navigation_started_ms/shown_*_ms), browser.h (BrowserCounters.fetch_bytes, fetch_cancelled), browser.c (previous_tab),
  browser_fetch.c (the two counters), browser_load.c (start_about, timing stores), browser_tab.c (about links), url.{h,c},
  arena.{h,c} (high_water_bytes, updated in arena_reset only), js_seam.{h,c} (js_process_arenas, js_tab_arenas, js_tab_url,
  js_process_script_cache), js_web.c (js_tab_navigation_timing), style.{h,c} (style_custom_arena,
  style_user_agent_arena), script_cache.{h,c} (script_cache_entries/queue/directory). browser_about.c added to every
  build list (scripts/build.sh, build-windows.sh, tests/run.sh, suite.sh, build-site-probe.sh, wpt/build-lib.sh,
  measure/load_bench.sh (A side only when its tree has the file), profile/{phases,sample}.sh, js-speed/workload_ab.sh).
- Baseline, full host suites on HEAD 414a040 (= main 1fc9798 code) from a git-archive copy (out/c84/base)
  [logs/105346-c84-host-tests-baseline.log]: "suites failed 0"; arena 18, raster 113, layout 205, url 87, session 33,
  web_globals 387, browser 51, js_seam 43, ShellTest 11, DomTest 17, BrowserTest 12, macos_compile 28, windows_compile 31,
  html5lib tokenizer 6976/0 skipped 60 and tree 1765/0 skipped 27 (standing skips), wpt_fast "passed 160 failed 247
  skipped 0 (regressions 0, improved 3)", kagi_stream 2/0/0, raster_diff 6/0/0. clang 22.1.8, JDK 21.0.12.1.
- Looked at every page as the phone draws it: tests/Screenshot.java learned name=about:<page> (opens one viewer tab
  after the page shot before it and keeps that page's tab; later about: shots reuse the viewer)
  [logs/110819-c84-screens.log, out/c84/screens/*.png, not committed]. Fixed from the pictures: number cells broke
  mid-number (td.n nowrap; rect/clip as "x,y" over "w×h"), sizes "6144.0 KB" -> MB past 1 MB, summary bold from the
  UA sheet (summary{font-weight:normal}), the wireframe now fits the whole page in 900 px when it can (HN at 0.51x),
  layout rows link to about:dom?node=, an empty log says so [logs/111017-c84-screens-2.log]. Seen on the way (not
  changed): HN's header <table> is 416 px wide inside a 412 px cell (about:layout row "table 0,0 416×42"); the
  <details> markers U+25B8/U+25BE are not in the host's Roboto (Java2D draws a box; Android falls back to a font that
  has them, not checked on a device).
- Suites after the fixes [logs/111145-c84-suites-about-browser.log]: about 65/0/0, browser 51/0/0, url 92/0/0, session
  33/0/0, arena 20/0/0; macos_compile 29/0/0 and windows_compile 32/0/0 (one more file each)
  [logs/111308-c84-cross-compile.log].
- Inbox read up to "2026-10-22 16:12 coordinator" in ~/projects/browser/INBOX.md (the live copy; the committed one stops at
  2026-10-21): the ab-measure rule applies to the A/B below; nothing else for #84.
- Merged main at c10c1d5 (#83's dedicated workers had landed, #83 still running) [logs/111506-c84-merge-suites.log]:
  build-list conflicts only (main's js_worker + this branch's browser_about in each list), PROGRESS.md both sides.
- about:workers made real (the brief: "if #83 has landed when you merge"). Red first: tests/fixtures/about/worker.html
  starts a blob: worker named "doubler"; test_about worker_cases (real clock: a virtual one skips ahead while a worker
  thread works) [logs/111707-c84-workers-red.log: "passed 67 failed 4", the stub page]. Code: JsWorker keeps url/name/
  module/started_ms as page-arena copies, read before pthread_create (the thread may free its own at once)
  (src/c/js_worker.c js_native_worker_start, js_page.h); js_tab_workers / js_tab_live_workers /
  js_process_worker_threads (end of js_worker.c, declared in js_seam.h) read only the page-side handle and the mailbox
  under its lock (a worker's arena and heap are its thread's; reading them from the core thread would race). Green
  [logs/111840-c84-workers-green.log: "suite about: passed 71 failed 0 skipped 0"], js_workers 41/0/0
  [logs/111812-c84-workers-green.log]; macos_compile 30/0/0, windows_compile 33/0/0 [logs/111848-c84-cross-compile-2.log].
- Read-only, tightened: the inspected tab's title is read from its <title> text in place (document_title takes a block
  from the inspected page's arena); test_about inspected_page_arena_untouched (page arenas' pushed bytes equal before
  and after all the pages). about 72/0/0 [logs/112430-c84-about-readonly.log].
- ASan+UBSan, gcc 14.2.0 (out/c84/tools/asan.sh, not committed: tests/run.sh SANITIZE's flags on four suites)
  [logs/111937-c84-asan.log]: about 72/0/0, browser 66/0/0, js_workers 41/0/0, arena 20/0/0, no sanitizer report.
- NOTES.md "#84" written (what each page answers, where the pages come from, which tab, read-only, the hooks on the
  normal path); A/B numbers follow.
- Page-load A/B, ab-measure shape (tests/measure/load_bench.sh A_KIND=core BEFORE_REV=c10c1d5: A = main as merged,
  B = 20cbb85, A2 = A; "gcc" 22.1.8 -O2 both sides, JDK 21.0.12.1, 15 rounds x A,B,A2, 5 loads per site per process
  after 1 warm-up, 12 site fixtures, no about: page open; host under load from other lanes, load 0.85-2.56; phone not
  measured) [logs/112446-c84-load-ab.log, verdict logs/112446-c84-load-ab.verdict.txt]: first paint geomean B/A 0.960
  [95 %: 0.925-1.012] against the A/A 0.960 [0.931-1.007]; complete 0.969 [0.918-1.015] against A/A 0.971
  [0.931-1.006]. Per site: within noise on 21 of 24 rows (floors 5.9-17.4 %); hackernews (both metrics, floors 21 %
  and 33 %) and dotnet first paint (26 %) have floors over 20 %, so only "slowest B vs fastest A" stands there
  (149 %, 151 %, 38 %), no claim. JNI crossings: A and A2 vary run to run as much as B does (kagi complete A 32-47,
  A2 31-37, B 32-45), so the table's single numbers are timing, not the change. No new allocation on the normal path:
  by reading (the hooks are stores and adds), not measured.
- Code style pass: single-call helpers inlined (whitespace test, subtree count, lifetime index, the log row, the page
  head); parse_request kept as the trust boundary with a comment. about 72/0/0 [logs/115601-c84-about-inlined.log].
- Speedometer through the core (tests/measure/speedometer-suites.sh, PORT=8631, mirror served from the main worktree's
  tests/fixtures/speedometer, which this worktree does not have) [logs/115630-c84-speedometer-suites.log]: 20 of 20
  workloads "done true", "no error" (the script's exit 1 is its trailing empty error grep under pipefail, as in
  #77/#80/#81/#82).
- Merged main again at 561bfc2 (#83: nested workers, WPT fast gate with 60 worker tests): js_worker.c/js_page.h
  conflicted with #83's WorkerOwner/WorkerHandles rewrite; took main's and re-applied the handle fields (copies in the
  owner's arena, read before pthread_create). The ENDED state went: a worker's children hold references on its
  mailbox, so the count cannot tell it; nested workers are counted (threads) but not listed (their handles are their
  parent's). about 72/0/0, browser 68/0/0, js_workers 50/0/0 [logs/115847-c84-merge2-suites.log].
- Full host suites on the merged tree 6fc6cf6 [logs/115941-c84-host-tests.log]: "suites failed 0". arena 20 (18 + 2),
  raster 113, html_tokenizer 64, html_tree 73, layout 205, css 29, style 86, cookies 27, url 92 (87 + 5), session 33,
  forms 62, selector 69, macos_compile 30, windows_compile 33 (one file more each: browser_about.c; js_worker.c came with
  main), html5lib tokenizer 6976/0 skipped 60 and tree 1765/0 skipped 27 (the standing skips: CDATA-state and
  xmlViolation tokenizer cases, #script-off tree cases), js_seam 43, js_dom 93, js_lifetime 20, js_timers 30, js_events
  45, js_scripts 34, js_forms 43, js_frames 32, js_workers 50, images 73, web_globals 388, error_log 19, script_cache 27,
  browser 68, about 72 (new), ShellTest 11, DomTest 17, BrowserTest 13, wpt_fast "passed 202 failed 265 skipped 0
  (regressions 0, improved 5)" (main's gate with #83's worker tests), kagi_stream 2/0/0, raster_diff 6/0/0. Every suite
  0 failed; the only skips are html5lib's standing ones. clang 22.1.8, JDK 21.0.12.1.
- Screens after the fixes [logs/121342-c84-screens-3.log, out/c84/screens/, not committed]: memory, fetch, workers, log
  fit 404 px of content; no "Uncaught" on any page's console.
- Done 2026-10-23 12:20. No APK (the coordinator merges and builds).

## #88 (worker w-587c61): merge viz (#84 about: pages) into main

- Claimed 12:20 (2026-10-23). Inbox read (nothing after 2026-10-22 16:12). main at f46e2d0 (#83 done), viz at a542a6f
  (#84 done; it merged main up to 561bfc2). Usage under the guard (14 % weekly at 09:53).
- Merge viz (a542a6f): NOTES.md/PROGRESS.md append conflicts only, both sides kept (#84's sections after #83's, #88's
  after them); scripts/build.sh merged cleanly (browser_about added to C_NAMES next to #83's js_worker; m26 version
  kept). Host suites on the merged tree [logs/122112-c88-host-tests-merge.log]: "suites failed 0"; about 72/0/0 (new from #84), arena 20, url 92,
  macos_compile 30, windows_compile 33, js_workers 50, browser 68, BrowserTest 13, web_globals 388, wpt_fast "passed 202
  failed 265 skipped 0 (regressions 0, improved 5)", kagi_stream 2/0/0, raster_diff 6/0/0; html5lib standing skips 60 +
  27. JDK 21.0.12.1, clang 22.1.8.
- Speedometer through the core on the merged tree [logs/123645-c88-speedometer-suites.log]: 20 of 20 workloads "done
  true", "no error" (exit 1 is the script's trailing empty grep). No APK here (#87 builds the next one).
- Done 2026-10-23 12:41.

## #87 (worker w-587c61): Turnstile investigation (why the challenge never requests its iframe)

- Claimed 12:43 (2026-10-23). Inbox read (nothing after 2026-10-22 16:12). Usage: weekly 20 % (claude-usage), under the
  95 % guard. main at f2c78a2 (#83 workers, #88 viz merged). Read: #76 and #83 results, NOTES "#76", "#82", "#83 status".
  Hard rules (#76): standard APIs only, no fingerprint spoofing, no faking Chrome, no defeating or reversing the
  challenge's detection, no automated solving, a handful of fresh live requests, never the owner's cookies.
- Turnstile's api.js fetched once from challenges.cloudflare.com (86732 B, etag d2d3316b729e-api; out/c87/fetched, not in
  the tree): it creates its iframe and puts it in a closed shadow root (attachShadow({mode:"closed"})). Offline harness
  (out/c87/harness: a page loading that api.js with render=explicit and calling turnstile.render; logging createElement/
  attachShadow; site_probe --fixtures-only --log-requests) [logs/123822-c87-turnstile-harness-before.log]: "diag iframe 0
  connected true src https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/vbymo
  contentWindow null" and no request for it. Cause (js_dom.c insert_node): only an iframe inserted by itself into the light
  tree got its frame; one in a shadow tree (or inside an inserted subtree) never did, and every frame check used light-tree
  ancestry (js_seam.c js_dom_frame_of, prune_frames, src changes, frame navigations).
- Red (tests/test_js_frames.c test_frames_in_subtrees_and_shadow_trees) [logs/124410-c87-frames-red.log]: "suite js_frames: passed
  34 failed 5 skipped 0". Fix: js_dom.c connect_subtree (one walk of the inserted subtree and the shadow roots in it:
  pending scripts as before, every iframe attached once connected, shadow-including); js_seam.c frame checks use
  document_is_connected. Green [logs/124512-c87-frames-green.log]: js_frames 39/0, js_dom 93, js_scripts 34, web_globals 388,
  js_workers 50. Harness after [logs/124540-c87-turnstile-harness-after.log]: "contentWindow yes" and "[request] GET
  https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/2fn5o/0x4AAAAAAAAAAAAAAAAAAAAA/
  auto/fbE/new/normal?lang=auto" (404 offline).
- WPT the-iframe-element + shadow-dom, before [logs/123908-c87-wpt-iframe-shadow-before.log] / after [logs/124553-c87-wpt-iframe-shadow-after.log]: 84/1153 -> 83/1152
  (tests/subtests passed); --diff: newly passing 0, newly failing 1 (iframe-loading-lazy-in-scroller-nested-4.html, a 2 s
  in-test timeout; alone 5 of 5 runs pass on the after build: a timing flake, not this change). No WPT case covers an
  iframe in a shadow tree loading. Host suites [logs/125119-c87-host-tests.log]: "suites failed 0"; js_frames 39, about 72, browser 68, js_workers 50,
  wpt_fast "passed 202 failed 265 skipped 0 (regressions 0, improved 6)", kagi_stream 2/0/0. JDK 21.0.12.1.
- Live run 1 with the iframe fix [logs/125501-c87-challenge-live-1.log]: the Turnstile iframe is now requested and loads
  (GET https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/nmixe/0x4AAAAAAADnPIDROrmt1Wwj/
  light/fbE/new/normal?lang=auto, 200, 272819 B); then nothing more for the 30 s run, no console error, the page stays on
  "Performing security verification". api.js (fetched copy) accepts a frame's message only when
  e.isTrusted && ... (function Eu) and the origin is a challenges.cloudflare.com one (Tu -> wi(e.origin)); ours made
  every window message untrusted, with the receiver's own origin and window as origin and source (prelude.js
  postMessage: "the caller's realm is not known here").
- Red (tests/test_js_frames.c test_cross_realm_post_message: frame -> parent, parent -> frame, same window, targetOrigin
  '*', '/', a URL, a mismatch, a bad one, an uncloneable message) [logs/125802-c87-post-message-red.log]: "passed 42
  failed 5". Fix: QuickJS browser patch (#87) JS_GetIncumbentRealm(ctx, skip) (VENDORED.txt has it and the sha256s): the
  realm of the innermost bytecode function after skipping n; js_web.c natives incumbent (the caller's window and URL),
  windowClone (StructuredSerialize in the caller's realm, Deserialize in the receiver's), trustEvent (js_dom.c
  js_dom_mark_trusted); prelude.js postMessage per HTML (options dictionary, '/', '*', origin parse without a base ->
  SyntaxError, transfer list, targetOrigin checked when the task runs, trusted MessageEvent with the caller's origin and
  source, data as cloned). Green [logs/130019-c87-post-message-green.log]: js_frames 47/0, web_globals 388, js_workers 50.
- Host suites [logs/130036-c87-host-tests-2.log]: one wpt_fast regression, /streams/transferable/reason.html 21 -> 2 subtests: it transfers a
  ReadableStream with window.postMessage(rs, '*', [rs]); before, postMessage handed the object over by reference, so the
  "transferred" stream was the original and 19 subtests passed for that reason only; stream transfer is not
  implemented (#75 notes) and the transfer list now throws DataCloneError for it. Expectation lowered to 2 (this note is
  the reason). Every WPT test in the checkout that uses postMessage outside workers (31, from the source), the frozen
  9bd194e build vs this one [logs/130648-c87-wpt-postmessage-before.log, logs/130829-c87-wpt-postmessage-after.log]:
  subtests 8 -> 7; --diff newly passing 0, newly failing 0; per test: streams/transferable/readable-stream.html 8 -> 0
  (same by-reference reason), transfer-with-messageport.window.html 0 -> 3, transform-stream.html 0 -> 3,
  writable-stream.html 0 -> 1. wpt_fast after the expectation change [logs/131013-c87-wpt-fast.log]: "passed 202 failed
  265 skipped 0 (regressions 0, improved 8)".
- Live run 2 with the postMessage fix [logs/131159-c87-challenge-live-2.log]: the iframe loads again (200, 271228 B), its
  first message now reaches api.js, which throws "Uncaught TypeError: cannot read property 'length' of undefined at P
  (api.js 2:63779)": its requestExtraParams handler reads document.scripts.length; we had none of the document's named
  collections. That was the second and last live run the brief allows; what follows is offline.
- Red [logs/131323-c87-collections-red.log]: web_globals 388/1 (document_named_collections). Fix: document.scripts, images,
  forms, links, anchors, embeds, plugins (snapshot collections like getElementsByTagName's; a new one each read, not live:
  WPT's liveness checks still fail). Green [logs/131335-c87-collections-green.log]: 389/0. WPT html/dom before (frozen
  9bd194e) / after [logs/131343-c87-wpt-accessors-before.log, logs/131511-c87-wpt-accessors-after.log]: 110/110 tests, subtests
  34761 -> 34768; newly passing 0, newly failing 0.
- Offline, driving that handler with a message from the frame's own realm (the harness evals parent.postMessage(...) in
  the widget iframe, whose URL is challenges.cloudflare.com's: origin, source and isTrusted as a real one) [logs/131705-c87-
  turnstile-harness-extra-params.log]: next "cannot read property 'length' of undefined at iu (2:44777)":
  document.styleSheets.length. Red [logs/131747-c87-stylesheets-red.log]: web_globals 389/1 (document_style_sheets).
  Fix: document.styleSheets (style and link rel=stylesheet sheets in document order) and <link>.sheet (a CSSStyleSheet with
  href and ownerNode; its rules are not readable here, cssRules empty: a sharp edge). Green [logs/131802-c87-stylesheets-green.log]:
  390/0, js_frames 47, js_dom 93. Harness again [logs/131810-c87-turnstile-harness-extra-params-2.log]: no error; api.js
  answers the frame with "extraParams" (action, apiJsResourceTiming, appearance, cData, chlPageData...) and "execute":
  the parent side of the widget protocol runs. What the widget frame does next needs its document (Cloudflare's, 271 KB),
  so only a live run shows it; not done (two live runs were the brief's limit).
- Host suites [logs/131825-c87-host-tests-3.log]: "suites failed 0"; web_globals 390, js_frames 47, js_workers 50, browser 68, about 72, wpt_fast "passed
  202 failed 265 skipped 0 (regressions 0, improved 9)", kagi_stream 2/0/0. JDK 21.0.12.1, clang 22.1.8.
- Speedometer [logs/132126-c87-speedometer-suites.log]: 20 of 20 "done true", "no error".
- APK m28 (versionCode 35, 0.28.0-m28; m27 is #83's exe) [logs/132151-c87-build-m28.log]: out/browser-m28.apk 4515479 B,
  sha256 cced1d5befb1f52bde8effec696bd90ae2025f325c1c4b1d3dd4c7231bbd9010 (QuickJS recompiled for both ABIs with the #87
  patch; carries #84's about: pages). check.sh "checks passed 19 failed 0" [logs/132357-c87-check-m28.log]. Download page from
  notes-m28.html: network calls False, zip member sha256 matches, OK [logs/132411-c87-download-page-m28.log].
- Windows exe m29 [logs/132412-c87-build-windows-m29.log]: out/browser-m29.exe 3092480 B, sha256
  1d47da04d1e8112675f357c21620c06692dc2fa70b7342a4b8cef03b1bebe9a3; check-windows.sh "checks passed 6 failed 0"
  [logs/132533-c87-check-windows-m29.log]; index-windows.html from notes-m29.html verified (network calls False, sha matches)
  [logs/132542-c87-download-page-m29.log]. Neither published nor run on a device / Windows.
- NOTES.md "#87" written. Done 2026-10-23 13:26.

## #85 (worker w-587c61): command table + URL bar as palette

- Claimed 13:28 (2026-10-23). Inbox read (nothing after 2026-10-22 16:12). main at 4025422 (#87 done; #84 about: pages
  merged by #88, so about: commands can come from the table directly). Next numbers: APK m30, Windows exe m31.
- 13:42 red: tests/test_browser.c command_table_cases/palette_cases/skin_binding_cases/command_cases + test_about.c on
  commands, against a stub table (src/c/browser_commands.c, no rows): browser passed 65 failed 54, about passed 28
  failed 44 ([log](logs/134150-85-red.log)). API in src/c/browser.h "commands (#85)"; Platform.command in platform.h; Win32
  bindings as data in src/win32/win32_bindings.h.
- 13:51 core green: src/c/browser_commands.c (29 rows: 19 actions + 10 about pages; palette ranking; find; stop rolls
  history back to the page shown, browser_load.c load_navigate stop_index/stop_pushed; cache.clear =
  script_cache_clear + page_store_clear; log.export builds the shared report, redacted, and hands it to the skin);
  browser.c: EVENT_COMMAND replaces EVENT_TYPED/BACK/FORWARD/RELOAD/TAB_*/SEARCH_ENGINE/CLEAR_COOKIES (posts removed
  from browser.h; browser_post_navigate stays for tools). browser passed 117 failed 3 (the 3: skins not converted
  yet), about passed 72 failed 0 ([log](logs/135054-85-green3.log), [about](logs/134917-85-green2.log)).
- 14:00 skins: Win32 (src/win32/win32_main.c: key/button tables, palette dropdown drawn by our renderer, Up/Down/Enter,
  stop button while loading; win32_platform.c platform_command: log.export to Downloads, the rest posted to the UI
  thread as MESSAGE_COMMAND); Android (Browser.java: command(), Commands constants, Palette over JNI, Skin.command
  default; jni_browser.c postCommand/palette/skinCommand; MainActivity: names only, palette list above the bottom bar,
  long-press menu gains reload/stop/find/reopen/all commands/clear cache, URL field not overwritten while edited).
  windows_compile passed 34 failed 0 [logs/135303-85-windows-compile.log]. BrowserTest passed 17 failed 0
  [logs/140315-85-browsertest.log] (JDK 21.0.12.1).
- 14:03 Speedometer through the core [logs/140347-85-speedometer-suites.log]: 20 of 20 workloads "done true", 20 "no error".
- 14:07 host suites [logs/140419-85-host-tests.log]: "suites failed 0"; browser passed 120 failed 0, about 72/0, BrowserTest
  17/0, DomTest 17/0, ShellTest 11/0, web_globals 390/0, js_workers 50/0, windows_compile 34/0, macos_compile 31/0,
  raster_diff 6/0, kagi_stream 2/0; wpt_fast "passed 202 failed 265 skipped 0 (regressions 0, improved 9)" (same as #87's
  end); html5lib tokenizer 6976/0 skipped 60 and tree 1765/0 skipped 27 (skips unchanged from earlier runs: corpus cases
  the runner does not run). clang 22.1.8, JDK 21.0.12.1. Committed green; next: APK m30, exe m31.
- APK m30 (versionCode 36, 0.30.0-m30) [logs/140727-85-build-m30.log]: out/browser-m30.apk 4548247 B, sha256
  656cbe56e2fe11f7d501eb9a91f63fc1e23c2c18dcb6752f3dfbe4bf5534794b; check.sh "checks passed 19 failed 0"
  [logs/140827-85-check-m30.log]; download-page/index.html from notes-m30.html: network calls False, zip member sha256
  matches, OK [logs/140836-85-download-page-m30.log].
- Windows exe m31 [logs/140841-85-build-windows-m31.log]: out/browser-m31.exe 3107840 B, sha256
  15b6e2ec867944025d5a57591007a584301571e352c7c74bd381ade29c822696; check-windows.sh "checks passed 6 failed 0"
  [logs/140924-85-check-windows-m31.log]; index-windows.html (template-windows.html, notes-m31.html): network calls
  False, sha matches, OK [logs/140924-85-download-page-m31.log]. Neither published nor run on a device / Windows.
- Done 2026-10-23 14:10.

## #86 (worker w-587c61): config tree, per-site features, User-Agent policy

- Claimed 14:11 (2026-10-23). claude-usage: weekly all-models 22 % (guard 95 %). INBOX read (nothing after 2026-10-22
  16:12). main at 5028396 (#85 done). Next numbers: APK m32, Windows exe m33. Design first: NOTES.md "#86".
- 14:15 red: m24 profile fixture tests/fixtures/profiles/m24 (session.bin v3, cookies.bin, pages/e04d5fc1a5815ab0.page),
  written by m24's own code: tests/make-m24-profile.sh builds tests/make_m24_profile.c against `git archive 4a9ef7e`
  [logs/141430-86-m24-profile.log; rerun gives the same sha256s]. tests/test_browser.c profile_migration_cases:
  browser passed 132 failed 4 (config.txt missing, session v3 with the template, config lookups NULL)
  [logs/141530-86-red-migration.log].
- 14:21 green: src/c/config.{h,c} (key table, grammar, generations, resolution), src/c/config_shipped.c, session.c v4
  (reader v1-v4, writer v4 without settings), browser.c config_load/config_use/config_save/config_migrate_session/
  browser_config_edit/browser_config_value. session 36/0, browser 136/0, about 72/0 [logs/142130-86-config-green1.log];
  tests/test_config.c config 35/0 [logs/142259-86-config-suite.log].
- 14:31 per-site features: js_seam.h js_tab_set_page_features (scriptless JsPage: no runtime/context; workers_allowed,
  script_cache_allowed, environment per page), js_web.c deletes Worker when off, js_worker.c refuses + per-worker
  environment, browser_load.c (PageLoad.config snapshot, parse skips scripts when JS off, show hands decision to the tab),
  browser_fetch.c user_agent_for, browser_tab.c images pump off; commands site.javascript/images/workers/scriptcache,
  site.ua, config.set. site_feature_cases: browser passed 156 failed 0, about 72/0 [logs/143144-86-features-3.log].
- 14:47 ASan+UBSan (gcc 14.2, /tmp script, test_browser + test_config): config 35/0, browser 156/0, no sanitizer
  report [logs/144656-86-asan-browser.log].
- 14:47-14:56 User-Agent measurement: fixtures [logs/144708-86-ua-fixtures.log], live [logs/145153-86-ua-live-2.log,
  logs/145546-86-ua-live-google-search.log]; table in NOTES.md "#86 User-Agent measurement": no page broke with ours, so
  ua defaults to honest (config.c) and config_shipped.c has no ua=chrome line (comment says where one goes).
- 15:00 host suites [logs/145706-86-host-tests.log]: "suites failed 0"; config 35/0, session 36/0, browser 156/0, about 72/0, web_globals 390/0,
  js_workers 50/0, windows_compile 36/0, macos_compile 33/0, BrowserTest 17/0, DomTest 17/0, ShellTest 11/0;
  wpt_fast "passed 202 failed 265 skipped 0 (regressions 0, improved 9)". clang 22.1.8, JDK 21.0.12.1.
- 15:10 scripting flag: html_tree.c MODE_IN_HEAD_NOSCRIPT + builder->scripting, html_parse_without_scripting (dom.h),
  Document.scripting_disabled shows noscript (style.c presentational hint), browser_load.c parses JS-off pages with it;
  html5lib.py runs #script-off cases through "-script-off". browser 157/0 (javascript_off_noscript_is_content),
  html_tree 73/0; html5lib tree "passed 1792 failed 0 skipped 0" (was 1765 / skipped 27), tokenizer 6976/0 skipped 60
  (unchanged) [logs/150615-86-noscript.log]. A/B running meanwhile (logs/150308-86-load-ab.log, B built at 861b92a
  before this change).
- 15:31 page-load A/B [logs/150308-86-load-ab.log, logs/150308-86-load-ab.verdict.txt]: first paint B/A 1.006 [0.995, 1.016] vs A/A 0.999 [0.989, 1.009]; complete 1.007
  [1.001, 1.015] vs 1.004 [0.993, 1.017]; 24/24 rows within noise. NOTES.md "#86 page-load A/B".
- 15:37 Speedometer through the core [logs/153234-86-speedometer-suites.log]: 20 of 20 "done true", 20 "no error" (the script's own exit status is 1
  because its last grep for errors finds none; same as every earlier run).
- 15:45 host suites [logs/153346-86-host-tests-2.log] (after tab_create/user_agent_for take the default UA from the config): "suites failed 0";
  browser 157/0, about 72/0, config 35/0, session 36/0, html_tree 73/0, html5lib_tree 1792/0 skipped 0,
  windows_compile 36/0, macos_compile 33/0; wpt_fast "passed 202 failed 265 skipped 0 (regressions 0, improved 9)".
- APK m32 (versionCode 37, 0.32.0-m32) [logs/154656-86-build-m32.log]: out/browser-m32.apk 4585111 B, sha256
  713800699116a5f2af9088ec7648f0f7e02564486d9eab071c094f3b15ec87a1; check.sh "checks passed 19 failed 0"
  [logs/154751-86-check-m32.log]; download-page/index.html from notes-m32.html: network calls False, zip member sha256
  matches, OK [logs/154849-86-download-page-m32.log].
- Windows exe m33 [logs/154759-86-build-windows-m33.log]: out/browser-m33.exe 3127808 B, sha256
  121c2d66b6a3a1780d75b637028cbadbafc252949ecfc7e2766560904507d991 (honest UA "Browser/m33"); check-windows.sh "checks
  passed 6 failed 0" [logs/154837-86-check-windows-m33.log]; index-windows.html (template-windows.html, notes-m33.html):
  network calls False, sha matches, OK [logs/154841-86-download-page-m33.log]. Neither published nor run on a device or
  on Windows.
- Done 2026-10-23 15:49.

## #89 (worker w-ede378): video part 1, the platform-free media core

- Claimed 18:17 (2026-10-23). claude-usage: weekly all-models 27 % (guard 95 %). INBOX read up to 2026-10-23 16:00
  (nothing newer). main at 2045509. Next numbers: APK m34, Windows exe m35 (highest built: m33.exe).
- WPT sizes (GitHub tree API at the pinned 819e9fa, the checkout is sparse): /media 40 files 14 737 680 B, /media-source
  162 files 2 738 458 B; html/semantics/embedded-content/media-elements is checked out (2.1 MB, 447 files).
- ffmpeg encoders present: libx264, libx265, libvpx(-vp9), libaom-av1, aac, libopus.
- Design written first: NOTES.md "#89" (files, lifetimes, demuxers, track buffers, MSE with the memory cap, the pull
  platform seam, player and clock, the A/V sync policy, layout/drawing, about:media, gates).
- 18:28 fixtures tests/fixtures/media/ (ffmpeg 7 encoders above; 9 files, 160 KB total: h264-aac.mp4 (moov at end),
  h264-aac-faststart.mp4, h264-frag.mp4 + aac-frag.mp4 (fragmented, default-base-is-moof), hevc.mp4, av1.mp4, vp9-opus.webm,
  vp8.webm, av1.webm) and ffmpeg's packet tables as oracles (<file>.framecrc: dts, pts, duration, size, adler32 per packet).
- 18:40 demuxers: src/c/media.h, media_internal.h, media_mp4.c, media_webm.c, media.c (dispatch, sniff, Opus TOC, codec
  strings, MIME rules). tests/test_media.c oracle cases, first run: passed 5 failed 19 (adler32 started at 1, ffmpeg's
  framecrc starts at 0; ffmpeg shifts Opus codec delay and fragmented B-frame starts: compared with a per-stream offset
  for those two; ffmpeg reports AAC's codec frame length for a last packet the trun shortens to 768: last-packet
  duration not compared). Then hand-built WebM (Xiph/EBML/fixed lacing, unknown-size Segment and Clusters,
  BlockGroup with BlockDuration/ReferenceBlock, Cues), MIME table, Opus TOC: passed 58 failed 0.
- 18:43-18:50 fuzz (tests/fuzz_media.c, gcc 14 ASan+UBSan, mutated fixtures incl. size fields at box/element headers,
  random pieces, both modes) [logs/184345-89-fuzz-media.log]: mp4 180 s 13 859 inputs 329 730 frames, webm 180 s
  12 173 inputs 309 877 frames, crashes 0, leaks 0.
- 18:46 MSE red: test_media mse_cases written against media.h's new SourceBuffer API, link fails (8 undefined
  media_source_buffer_*) [logs/184624-89-mse-red.log]. 18:49 green: track buffers (staged frames merged once per append,
  marked removals, dead-byte compaction, per-frame codec config index), coded frame processing, range removal,
  eviction with the stated caps, buffered intersection: media passed 73 failed 0; under gcc ASan+UBSan 73/0
  [logs/185001-89-media-asan.log]. tests/run.sh + suite.sh run suite media; tests/fuzz.sh runs fuzz_media.
- 18:56 element red: tests/test_media_element.c (core + host platform + fake decoder, virtual clock; parsed <video>
  event ladder, attributes, play promise, play to the end, frames to the skin, audio clock, seek, loop, autoplay policy,
  canPlayType, errors 4 for not-media and 404, navigation ends resources, <source> selection, no-decoder platform, MSE
  open/append/endOfStream/play, NotSupportedError): passed 0 failed 25 [logs/185626-89-element-red.log].
- 19:14 element green: src/c/platform.h media seam (pull decoders: media_supports, decoder_open/feed/output/flush/close;
  audio sink open/write/position/pause/flush/close; video_frame), media_fake.{h,c}, media_player.{h,c} (element state
  machine, load algorithm and resource selection, progressive fetch through js_page_queue_request, MSE objects, pipeline,
  audio-master clock, ticks via js_tab_run_timers), src/js/media.js + prelude forwarders, js_web/js_seam/js_dom hooks
  (src attribute, <source> insertion, page/frame end, user activation on taps, media handler types 61 -> 81),
  host platform plugs the fake. media_element passed 25 failed 0 [logs/191439-89-element-run4.log]; gcc ASan+UBSan
  25/0, no leaks [logs/191620-89-element-asan.log].
- 19:17-19:33 host suites [logs/191745-89-host-tests-1.log]: "suites failed 3": js_workers 12/38 and web_globals 386/4
  (URL.createObjectURL touched the lazy MediaSource, loading media.js in suites that do not register it), wpt_fast
  "passed 201 failed 266 skipped 0 (regressions 1, improved 9)": dom/nodes/insertion-removing-steps/
  Node-appendChild-script-and-source-from-fragment.html (passed before only because NETWORK_NO_SOURCE was undefined on
  both sides; a fragment's script ran before the <source> after it was inserted).
- 19:34 video box red: test_layout media boxes passed 206 failed 6, test_raster video does not compile (no video
  callback) [logs/193428-89-video-layout-red.log]. 19:38 green: <video> replaced box (300x150, attributes, natural size,
  aspect, max-width), <audio controls> bar, poster letterboxed, controls glyph, DISPLAY_VIDEO = 13 (layout.h), raster.c
  draw_video (BGRA, letterboxed on black), about:displaylist, Win32 link walker, DisplayList.java + PageView (black box),
  about:media (11th page, about.media command row), DOM insert: a fragment's children all go in before scripts run,
  createObjectURL checks mediaExports only, BrowserConfig.autoplay_allowed + JNI tool flags (1 images, 2 fake media,
  4 autoplay) set by WptRunner. layout 212/0, raster 116/0, media_element 25/0, about 72/0, browser 157/0
  [logs/193538-89-video-layout-green.log]; js_workers 50/0, web_globals 390/0, js_dom 93/0, js_frames 47/0
  [logs/193752-89-js-suites.log]; the regressed WPT test passes [logs/193930-89-wpt-fragment.log, the rerun of
  dom/nodes/insertion-removing-steps: 11 passed 9 failed 2 skipped, as before]; macos_compile 38/0, windows_compile
  41/0 [logs/194012-89-cross-compile.log].
- 19:42 controls: a tap on a media element with controls plays or pauses it (media_controls_tap from js_tab_click, the
  tap is the user gesture); player_play/player_pause shared with the natives. media_element 28/0 (3 new cases, written
  with the change: red not shown) [logs/194215-89-element-controls.log].
- 19:44 MP3 (WPT's audio tests pick sound_5.mp3 when canPlayType('audio/ogg') is ""): MEDIA_FORMAT_MP3 in media.c
  (ID3v2 skip, Layer III frame headers, Xing/Info/VBRI frame skipped and its count as duration, resync, trailing tags),
  audio/mpeg + audio/mp3 in the MIME rules, "mp3" in the fake decoder. Fixtures sine.mp3 (CBR), vbr.mp3 (ID3v2 +
  Xing) with framecrc oracles: media 81/0 [logs/194429-89-mp3.log]; fuzz_media mp3 120 s 45 323 inputs, 0 crashes
  [logs/194451-89-fuzz-mp3.log].
- 19:41 WPT: /media and /media-source added to the sparse checkout (15 MB + 3.1 MB on disk, 202 files)
  [logs/193247-89-wpt-sparse-add.log]; pre-#89 baseline running in a worktree of 2045509.
- 20:06 WPT media baseline (pre-#89 core, worktree of 2045509, its own runner; corpus 819e9fa; JDK 21; --timeout 12000)
  [logs/194119-89-wpt-media-baseline.log, reports/conformance/wpt-media-baseline.md]: "ran 332 tests in 1476 s: 27
  passed, 305 failed, 77 skipped; subtests 245 passed 1004 failed" (media-elements 250 run 26 passed, media-source 82
  run 1 passed). Run 1 on this tree started [logs/200656-89-wpt-media-r1.log].
- 20:22 WPT media run 1 on this tree [logs/200656-89-wpt-media-r1.log, reports/conformance/wpt-media-r1.md]: "ran 332
  tests in 914 s: 114 passed, 218 failed, 77 skipped; subtests 824 passed 609 failed" (baseline 27 / 245). Diff
  [logs/202251-89-wpt-diff-r1.log]: newly passing 94, newly failing 7: four resource-selection tests (no "await a stable
  state": selection ran at the next media run, after the next <script>) and three track reftests that passed before
  only because nothing was drawn in test or reference (now the reference's controls bar shows; the test's addTextTrack
  throws before it adds controls: they need text tracks).
- 20:28 round 1 (groups: stable state and the load event, MSE IDL details): MIME red cases (empty codecs list = none,
  "Opus"/"fLaC" spellings) media 85/3 -> 88/0 [logs/202517-89-r1-mime-red.log, logs/202527-89-r1-mime-green.log]; resource selection's waiting part runs at
  the microtask checkpoint (media_stable_state from js_run_pending_jobs), media tasks run before window load; MediaSource
  objects per page 16 -> 1024 (dynamic arrays); revoked MediaSource URLs still found by the selection that was waiting;
  activeSourceBuffers holds a SourceBuffer once its first init segment came (list events per list); endOfStream('')
  throws TypeError; MediaSource.duration, timestampOffset and currentTime before metadata keep the exact double;
  buffered keeps one TimeRanges object while unchanged; an ended MediaSource extends every SourceBuffer's last range to
  the highest end across them; resize fires when the shown frame's size changes; audio/mpeg in MSE generates timestamps
  (sequence mode; setting segments throws TypeError; changeType does the same and reopens an ended source); media
  fragments #t=; played ranges accumulate; isTypeSupported needs codecs for mp4/WebM and none for audio/mpeg.
  media 88/0, media_element 31/0 [logs/202826-89-r1-build.log]. WPT round 2 running [logs/202852-89-wpt-media-r2.log].
- 20:44 WPT round 2 [logs/202852-89-wpt-media-r2.log, reports/conformance/wpt-media-r2.md]: "ran 332 tests in 954 s:
  145 passed, 187 failed, 77 skipped; subtests 930 passed 503 failed". Diff r1 -> r2 [logs/204517-89-wpt-diff-r2.log]:
  newly failing 5: four SourceBuffer-abort tests (isTypeSupported('video/mp4') now false: WPT wants mp4 without codecs
  supported but WebM without codecs not) and resource-selection-invoke-set-src-in-namespace (setAttributeNS drops the
  namespace here, so a 'bogus' src loads; it passed before only because nothing loaded: needs namespaced attributes).
- 20:48 round 3 (more MSE and element details from r2's list): mp4 without codecs supported in MSE; muted follows the
  muted attribute until the setter is used (HTML's latch); autoplay's play/playing after canplaythrough (WPT's order);
  a fragment's frames in decode order across tracks (sequence mode's offset comes from the earliest track); seekable
  for infinite durations (live range united with buffered, else 0 to buffered's end); SourceBuffer.buffered extends to
  its own highest end; WebM blocks for undeclared tracks are an error; detached buffers append nothing; a media element
  removed from its document pauses at a stable state; a MediaSource URL revoked while a selection waited still attaches
  that element (no global stash: later uses fail); preload=none still attaches a MediaSource; mode/timestampOffset throw
  InvalidStateError mid media segment; played stays within the duration. media 88/0, media_element 31/0
  [logs/204818-89-r3-build.log]. WPT round 3 running.
- 20:58-21:20 WPT round 3 [logs/204849-89-wpt-media-r3.log]: "ran 332 tests in 918 s: 161 passed, 171 failed, 77
  skipped; subtests 968 passed 465 failed"; round 4 (media fragments #t= with npt/hh:mm:ss/percent-encoding, seekable
  for an MSE source before metadata) [logs/210522-89-wpt-media-r4.log]: "ran 332 tests in 922 s: 163 passed, 169
  failed, 77 skipped; subtests 970 passed 463 failed". r3 -> r4 newly failing 0; baseline -> r4 newly passing 140,
  newly failing 4, each explained [logs/212111-89-wpt-diff-r4.log, reports/conformance/wpt-media-89.md].
  Stop rule: what is left is text tracks (~125 tests: days), MSE in workers, WebCodecs, frame-accurate timing, track
  lists, and ~29 single-cause tests.
- 21:21 gate: 64 media tests (314 subtests) added to tests/wpt/fast-subset.txt + fast-expected.json after three
  identical runs at 4000 ms [logs/212118-89-media-fast-trials.log]; a raised expectation fails the suite (exit 1)
  [logs/212148-89-gate-raised.log].
- 21:23-21:58 host suites [logs/212240-89-host-tests-2.log]: "suites failed 0"; media 88/0, media_element 31/0,
  layout 212/0, raster 116/0, browser 157/0, about 72/0, web_globals 390/0, js_dom 93/0, js_frames 47/0, js_workers
  50/0, macos_compile 38/0, windows_compile 41/0, ShellTest 11/0, DomTest 17/0, BrowserTest 17/0, html5lib tokenizer
  6976/0 skipped 60 (standing), tree 1792/0 skipped 0; wpt_fast "passed 266 failed 264 skipped 0 (regressions 0,
  improved 9)". clang 22.1.8, JDK 21.0.12.1.
- 21:58 Speedometer through the core [logs/213318-89-speedometer-suites.log]: 20 of 20 "done true", 20 "no error" (the
  script's exit status 1 is its last grep finding no error, as in every earlier run). Ran beside the ASan suites.
- 22:05 INBOX read up to 2026-10-23 21:40 (usage guard now 85 % weekly, checked before each long step). claude-usage:
  weekly all-models 34 %.
- 22:00 ASan+UBSan suites (gcc 14.2.0) [logs/213311-89-asan-suites.log]: every C suite green (media 88/0, media_element
  31/0, layout 212/0, raster 116/0, browser 157/0, about 72/0, web_globals 390/0, js_* all 0 failed) except script_cache
  26/1: flush_returns_when_paused_mid_job ("flush still waiting 2 s after the paused writer finished its job"), with
  Speedometer running beside it. Not #89's: alternating this tree's and 2045509's ASan builds of that suite on a quiet
  machine, six each [logs/220351-89-asan-script-cache-compare.log]: this tree 6/6 green, the base 5/6 (the same
  failure once). A timing flake in the F12 test (writer at nice 10 under ASan), pre-existing; worth its own item.
  (The SEGV in the log is test_error_log's deliberate crash child, which passes.)
- 22:09-22:39 page-load A/B, no media on the pages [logs/220931-89-load-ab.log, .verdict.txt]: first paint geomean
  B/A 1.026 [0.927, 1.083] vs A/A 1.059 [0.935, 1.265]; complete 1.009 [0.918, 1.071] vs 1.052 [0.941, 1.257]:
  within noise (host loaded by two other lanes compiling; min ratios lean slow: a few-% cost not ruled out, NOTES).
  Prelude A/B [logs/224155-89-prelude-ab.log]: within noise, floors 56-107 %, uninformative under that load.
- 22:44 claude-usage weekly 38 % (guard 85 %). APK m34 (versionCode 38, 0.34.0-m34) [logs/224419-89-build-m34.log]: out/browser-m34.apk
  4851412 B, sha256 531733fc6070f0ba2bc3db60c727c011f789cdb8a57b92b019f4b906f91064a2; check.sh "checks passed 19 failed
  0" [logs/224621-89-check-m34.log]; download-page/index.html from notes-m34.html: network calls False, zip member sha256 matches, OK
  [logs/224626-89-download-page-m34.log].
- Windows exe m35 [logs/224633-89-build-windows-m35.log]: out/browser-m35.exe 3314176 B, sha256
  92407890c24c4741cb7597d8c0ace9d510a131b6ac080d9cc9c3c67b74ec7d2d; check-windows.sh out/browser-m35.exe "checks passed 6
  failed 0" [logs/224801-89-check-windows-m35.log] (run on the m35 file: without an argument the script checks out/browser-dev.exe);
  index-windows.html (template-windows.html, notes-m35.html): network calls False, sha matches, OK [logs/224801-89-download-page-m35.log].
  Neither published nor run on a device or on Windows. Video plays on neither (no decoder on Android or Windows yet).
- Done 2026-10-23 22:50.

## #90: Linux desktop port (lane browser-linux, worktree ~/projects/browser-wt/linux, branch linux from main 370aecf)

- 21:31 start. Usage guard: weekly all-models 33 % (under 95 %). Read INBOX up to 2026-10-23 16:00 (thin handmade
  skins over OS APIs), NOTES #67/#68/#85/#89, skills browser-release and ab-measure. Packages: all 14 present
  (dpkg -s), /usr/bin/Xvfb. Not present: xwd (x11-apps), so screenshots come from our own grabber (tests/linux_grab.c,
  XGetImage -> PNG via zlib). Toolchain: env.sh cc = zig cc (clang 22.1.8) links the system's X11/OpenSSL 3.5.7/
  FreeType/fontconfig/ALSA/libavcodec 61 (AV1 = libdav1d) [probe /tmp/l90probe]. Network: https://example.com answers
  200. Fonts on the VM: DejaVu only (8 files; no sans oblique, no CJK).
- 21:33 baseline host suites on the untouched worktree running [logs/213343-l90-baseline-run.log].
- 21:45 read INBOX (main tree) up to 2026-10-23 21:40: usage guard now 85 % weekly; checked before each long step
  (now 33 %).
- 21:56 baseline (untouched worktree, 370aecf) [logs/213343-l90-baseline-run.log], zig cc = clang 22.1.8, openjdk
  21.0.12.1: "suites failed 0". arena 20/0/0, raster 116/0/0, html_tokenizer 64/0/0, html_tree 73/0/0, layout 212/0/0,
  css 29/0/0, style 86/0/0, cookies 27/0/0, url 92/0/0, media 88/0/0, config 35/0/0, session 36/0/0, forms 62/0/0,
  selector 69/0/0, macos_compile 38/0/0, windows_compile 41/0/0, html5lib_tokenizer 6976/0/60 (the standing skips),
  html5lib_tree 1792/0/0, js_seam 43/0/0, js_dom 93/0/0, js_lifetime 20/0/0, js_timers 30/0/0, js_events 45/0/0,
  js_scripts 34/0/0, js_forms 43/0/0, js_frames 47/0/0, js_workers 50/0/0, images 73/0/0, web_globals 390/0/0,
  error_log 19/0/0, script_cache 27/0/0, browser 157/0/0, media_element 31/0/0, about 72/0/0, ShellTest 11/0/0,
  DomTest 17/0/0, BrowserTest 17/0/0, wpt_fast "passed 266 failed 264 skipped 0 (regressions 0, improved 9)",
  kagi_stream 2/0/0, raster_diff 6/0/0.
- 21:56 skin written: src/linux/{linux_skin.h, linux_bindings.h, linux_main.c, linux_platform.c, linux_http.c,
  linux_text.c, linux_media.c}, scripts/build-linux.sh, scripts/run-linux-xvfb.sh, tests/linux_grab.c. Build
  [logs/215610-l90-build-dev.log]: -Wall -Wextra -Werror clean, out/browser-dev-linux 2834472 B stripped.
- 21:57 first run under Xvfb [logs/215716-l90-first-run.log]: window, chrome and the error page drawn, but every
  request failed "IOException: no thread": glibc puts each thread's static TLS on its stack and the core's TLS is
  332 KB (readelf: TLS MemSiz 0x51160: style.c share_table/matches, css.c, selector.c caches), so Win32's 256 KB
  exchange stack is EINVAL here. linux_http.c: 1 MB (address space, committed as touched).
- 21:58 https://example.com/ live [logs/215758-l90-example-live.log]: "Example Domain" drawn (out/linux/example.png),
  trace: GET / 200 new connection gzip, GET /s.js 200 reused connection gzip; "http stop requests=2 opened=1 reused=1
  tls=1 inflated=2"; SIGTERM -> "exit 0".
- 22:01 linux_smoke written (tests/linux_smoke/{check.sh, server.py, png_stats.py, site/}): first run 8/0/0
  [logs/220130-l90-smoke-1.log] - http_page (gzip+chunked sheet and script, a streamed gzip fetch of 3000 bytes),
  http_render (red 20000 px, blue 1600 px), http_keepalive (5 requests on 2 connections), https_page (throwaway CA
  via SSL_CERT_FILE), https_untrusted ("certificate verify failed: unable to get local issuer certificate"),
  example_live, tabs_restore (tabs=2 after SIGTERM + restart), media (H.264+AAC through libavcodec: canPlayType
  "probably" x3, frames on screen). Screens viewed: out of /tmp, the testsrc2 clip shows at 00:00:01.533.
- 22:05 test_browser gains linux_bindings_resolve + linux_names_only_from_bindings (tests/run.sh: -I src/linux). Red
  first: a binding renamed "stopp" -> "FAIL linux_bindings_resolve: 28 names, 1 unresolved", "suite browser: passed
  158 failed 1"; restored -> "passed 159 failed 0" (baseline 157 + 2).
- 22:08 ASan+UBSan build (gcc 14, -O1 -g; scripts/build-linux.sh now keeps QuickJS objects per compiler+flags and
  takes STRIP=) [logs/220421-l90-build-asan.log], smoke suite against it with detect_leaks=0: 8/0/0, no ASan or UBSan
  report in any trace [logs/220745-l90-smoke-asan.log]. Leak pass (two tabs incl. media, SIGTERM exit)
  [logs/221119-l90-asan-leaks-trace.log]: 14 allocations / 60262 B, every one the core's thread-local caches
  (style.c compute_styles/plan_restyle, css.c css_scratch_begin) that die with the core thread unfreed; none in
  src/linux. fontconfig's 320 B went with FcFini() in text_release. Not fixed here (core code; it only shows on a
  skin whose core thread ends before the process).
- 22:10 observed, core behaviour, not the skin: a background tab's script-set title reaches its tab label only when
  the tab is laid out (browser_present reads document_title), so labels of background tabs go stale until shown.
- 22:12 full host suites with linux_smoke added running [LOG below].
  [logs/221225-l90-run-1.log]
- 22:14 input cases (tests/linux_input.c: synthetic X events, since XTest's client library is not installed;
  input.html with fixed boxes): field typing, wheel, link click, Alt+Left, Ctrl+L + typing + Enter, Ctrl+C read by
  another client, Ctrl+V from another client, Ctrl+T, palette tab.close. Smoke on :98: 17/0/0
  [logs/221428-l90-smoke-input.log].
- 22:30 run 1, full host suites with the Linux additions [logs/221225-l90-run-1.log]: "suites failed 0"; every
  suite's counts equal the baseline's except browser 159/0/0 (+2: linux_bindings_resolve,
  linux_names_only_from_bindings) and the new "suite linux_smoke: passed 17 failed 0 skipped 0". wpt_fast "passed 266
  failed 264 skipped 0 (regressions 0, improved 9)" (as baseline), html5lib_tokenizer 6976/0/60 (standing skips).
- 22:31 scripts/check-linux.sh (static: ELF, NEEDED set, resolves, newest glibc symbol GLIBC_2.38, stripped, JS
  embedded, --help and no-display behaviour): "checks passed 9 failed 0" on out/browser-dev-linux.
- 22:21 more smoke cases: media_vp9 (vp9-opus.webm), media_av1 (av1.webm through libdav1d), audio_alsa (ALSA's null
  device as "default" via HOME/.asoundrc), redirect (302 handed over as is, the core follows), webp (48-byte lossless
  WebP with alpha, made with libavcodec's libwebp encoder, through decode_image), no_shm (Xvfb -extension MIT-SHM:
  the XPutImage path). Red first: audio_alsa FAILED [logs/221808-l90-smoke-2.log] - the sink opened through ALSA but
  the clock never moved: snd_pcm_set_params' start threshold is a full buffer (100 ms) and the null device never
  starts on its own (probe /tmp/l90alsa: PREPARED, delay 0, forever), so position stayed 0. The same stall waits for a
  real card after a flush with < 100 ms left (a seek into a track's last 100 ms). Fix: start threshold 1 frame
  (linux_media.c alsa_open). Smoke 23/0/0 [logs/222013-l90-smoke-3.log]; WebP crop viewed (green | pink).
- 22:23-22:45 run 2 on the frozen tree at ec46d51 [logs/222238-l90-run-2.log]:
  "suites failed 0"; all counts as run 1 (browser 159/0/0, wpt_fast 266/264/0 regressions 0, html5lib_tokenizer
  6976/0/60), linux_smoke 23/0/0. Then input_close (WM_DELETE_WINDOW through linux_input.c) made it 24 cases.
- 22:28 ASan+UBSan (gcc 14) [logs/222651-l90-build-asan.log] smoke 24/0/0, 0 reports in any trace
  [logs/222817-l90-smoke-asan-2.log].
- 22:30 out/browser-m36-linux (m34/m35 reserved by #89 at main e242f2c) [logs/222935-l90-build-m36-linux.log]:
  2835816 B, sha256 2a0b916e46800f03ad42286f2f437f6a36728465e7559972361740e0465f81f4. check-linux.sh "checks passed 9
  failed 0" [logs/223031-l90-check-m36-linux.log]; smoke against it 24/0/0 [logs/223037-l90-smoke-m36-linux.log].
  Hacker News live: 27 requests on 2 TLS connections, drawn [logs/223129-l90-hn-live.log,
  reports/linux/m36-hackernews-live.png]. Not published, no download page (none exists for Linux).
- NOTES.md "#90 status" written. Usage at 37 % weekly.

## #92 (worker w-ede378): merge branch linux (#90) into main

- Claimed 22:55 (2026-10-23). claude-usage weekly 39 % (guard 85 %). INBOX read up to 21:40. linux forked from main at
  370aecf (inside #89, media core included); main has 4 commits since, none in src/c or src/js. git merge --no-ff linux:
  conflicts only in NOTES.md and PROGRESS.md (appends), both sides kept [logs/224910-92-merge-linux.log]. The Linux media
  backend (src/linux/linux_media.c) already sits on main's platform.h media seam; the core is untouched by the branch.
- 23:24 host suites on the merged tree [logs/224935-92-host-tests.log]: "suites failed 0"; linux_smoke 24/0/0, browser
  159/0 (the Linux binding tables now checked), media 88/0, media_element 31/0, about 72/0, ShellTest 11/0, DomTest 17/0,
  BrowserTest 17/0, html5lib tokenizer 6976/0 skipped 60 (standing), tree 1792/0; wpt_fast "passed 266 failed 264 skipped
  0 (regressions 0, improved 9)". clang 22.1.8, JDK 21.0.12.1.
- 23:20 Speedometer through the core [logs/225910-92-speedometer-suites.log]: 20 of 20 "done true", 20 "no error" (exit 1
  is the script's last grep, as always).
- Linux binary m37 (next number after m36-linux) [logs/225917-92-build-linux-m37.log]: out/browser-m37-linux 2835816 B stripped, sha256
  8c408e3f6aa11a587c267b7ab68bcdcc2f2f10005db785796dfb9af532b626bd; check-linux.sh "checks passed 9 failed 0"
  [logs/230045-92-check-linux-m37.log]; linux_smoke against it 24/0/0 [logs/230059-92-smoke-m37-linux.log]. Not published (no Linux page). No
  APK or exe here.
- Done 2026-10-23 23:21.

## #93 (worker w-ede378): YouTube end to end on the Linux build under Xvfb

- Claimed 23:22 (2026-10-23). claude-usage weekly 40 % (guard 85 %). INBOX read up to 21:40. main at 1769159 (#89 media
  core, #90 Linux port merged, Linux m37 built). Approach: bug hunt; each blocker with evidence, red test, minimal
  fix, commit per blocker. Rules: standard behaviour only, honest User-Agent, a handful of videos, no request loops.
- 23:00 tooling for driving the Linux build from a shell: `--console-file FILE` (the active tab's console text, rewritten
  whole through a .tmp rename; src/linux/linux_platform.c platform_console) and `--control FIFO` (each line a console
  line, `> name argument` a command; src/linux/linux_main.c read_control), wrapped by scripts/drive-linux.sh
  (start/js/cmd/console/grab/stop, state in /tmp/drive).
- Blocker 1 (evidence): m.youtube.com with the honest UA lands on www.youtube.com/?app=desktop; the console shows
  "SyntaxError: unexpected token in expression: ''" at kevlar_base...es5 21889:107. That script is 10 801 908 bytes;
  the error's offset is byte 5 242 880 = FETCH_MAXIMUM_BODY_BYTES (src/c/browser_internal.h:108, 5 MB, the m18-era
  Java cut carried into the core), applied to every whole-body request (src/c/browser_fetch.c:303). The platforms cut
  silently. Plain QuickJS compiles the full file (/tmp/qjs-probe at 128 MB heap).
- 23:10 red: test_browser script_over_5_mb_runs_whole (an 11 MB script whose last statement sets a global; route
  /huge.js) FAIL "undefined"; fetch_body_over_5_mb_whole PASS (fetch() streams, never cut) [logs/231015-93-browser-red.log].
- 23:10 fix: the cap is 32 MB (3x YouTube's script; Java read path peak estimated ~3x the body, not measured), comment
  at src/c/browser_internal.h:108 says which requests it cuts. Green: browser 161/0/0 [logs/231046-93-browser-green.log].
- 23:12-23:19 host suites [logs/231149-93-host-tests-1.log]: "suites failed 1": wpt_fast 266/264 "regressions 1"
  (/url/failure.html 249 -> 215), every other suite 0 failed (browser 161/0/0, linux_smoke 24/0/0, media 88/0/0,
  media_element 31/0/0). url/failure alone three times: regressions 0 each [logs/231948-, 232027-, 232058-93-wpt-url-
  failure-{1,2,3}.log]; the same load-sensitive test as PROGRESS c74 (lines ~2638, ~2805). Not this change.
- Blocker 2 (evidence, after blocker 1's fix): kevlar_base now runs to "Uncaught TypeError: not a DOM node / at async
  (native) / at <anonymous> (kevlar_base...:9211:1)". Line 9211 is `S.prototype.async=function(U,r){...}` on a class whose
  prototype inherits HTMLElement.prototype. Every reflected attribute (async, src, href, open, size, start, ...) was one
  accessor on the shared element prototype (src/c/js_dom.c reflected[], "They live on every element"), so the
  assignment called the async setter with this = a prototype. kevlar.js also assigns .prototype.open (5x), .size (9x),
  .start (20x), .width, .height, .content.
- 23:26 red: web_globals custom_prototype_takes_reflected_names ("threw TypeError: not a DOM node"),
  div_has_no_per_interface_attributes, reflected_on_their_interfaces, per_interface_reflection_works: 390/4
  [logs/232613-93-web-globals-red.log].
- 23:28 fix: reflected[] gains a `tags` field (NULL = every element: title lang dir accessKey slot role hidden tabIndex
  inputMode aria-*; otherwise the HTML standard's interfaces by tag), installed per interface when the prelude hands a
  tag prototype over (native.tagPrototype -> js_dom_install_reflected, src/c/js_web.c). poster/autoplay/loop/muted/
  controls left the table: media.js owns them on HTMLMediaElement.prototype. Green: web_globals 394/0/0
  [logs/232818-93-web-globals-green.log]. Seen on the way, not fixed (not YouTube's): th.colSpan reads 0 without the
  attribute (the standard: 1); value/type/name/disabled/checked... are still C accessors on every element.
- 23:28-23:36 host suites [logs/232846-93-host-tests-2.log]: "suites failed 0"; web_globals 394/0/0, js_dom 93/0/0,
  browser 161/0/0, media_element 31/0/0, linux_smoke 24/0/0, wpt_fast 266/264 (regressions 0, improved 9, as before).
  web_globals under ASan+UBSan (gcc) 394/0/0 [logs/233731-93-web-globals-asan.log].
- Blocker 3 (evidence, after blocker 2's fix): kevlar_base runs; the next modules die with "Uncaught (in job)
  InternalError: interrupted" (the 5 s script budget, src/c/js_seam.c:84) inside customElements.define -> visit ->
  sort (customelements.js:125) from base_module_set m=late,app:624, and in m=base:3783. Measured in the page: one
  define() took 21 ms at 1224 elements. define() ran visit(document) over every name defined so far (querySelectorAll
  per 16-name group), so each define cost names x elements and a few hundred defines in one task ran past 5 s.
- 23:41 red: web_globals define_many_into_a_big_document (800 defines into 1200 elements, bound 1500 ms) "threw
  InternalError: interrupted" [logs/234127-93-web-globals-red2.log].
- 23:42 fix: visit/visitOne take the selector lists to look for; define passes only its own selector (the standard's
  upgrade candidates: that definition's elements), insertion/clone/upgrade() keep every name. Green: web_globals
  395/0/0 [logs/234237-93-web-globals-green2.log].
- 23:43-23:52 host suites [logs/234251-93-host-tests-3.log]: "suites failed 0"; web_globals 395/0/0, browser 161/0/0, linux_smoke 24/0/0, wpt_fast
  266/264 (regressions 0, improved 9).
- Blocker 4 (evidence, after blocker 3's fix): no more interrupts; the app still shows only its skeleton
  (reports/youtube/ screenshots come later). Console: "TypeError: Node.created is not a function" (kevlar_base 9174:313,
  `this.created()` in the legacy element's _initializeProperties, reached through the ES5 constructor chain 8703 ->
  8742 -> 8754 -> 8772 -> 8732) and, after it, "Node.detached is not a function" (9170:140, a disconnectedCallback on the
  same kind of element). ytd-app's own chain is right (created on two of its prototypes; createElement('ytd-app') from the
  console builds it). Cause: customelements.js kept one `upgrading` stack for every definition, so an element constructor
  that makes another custom element while being upgraded got the outer element back for the inner one (and gave it the
  inner class's prototype). The standard keeps a construction stack per definition.
- 23:50 red: web_globals nested_construction_during_upgrade -> "false,inner,true,false,inner," [logs/235050-93-web-globals-red3.log].
- 23:51 fix: definition.constructionStack (src/js/customelements.js), the global stack gone. Green: web_globals 396/0/0
  [logs/235118-93-web-globals-green3.log]. Seen, not fixed: a failed upgrade still gets connected/disconnected callbacks
  (the standard marks it failed and gives it none); the "detached" error above is that, after the failed construct.
- 23:51-00:00 host suites [logs/235131-93-host-tests-4.log]: "suites failed 0"; web_globals 396/0/0, browser 161/0/0, linux_smoke 24/0/0,
  wpt_fast 266/264 (regressions 0, improved 9).
- 00:00 after blocker 4: the logged-out home renders (masthead, guide, "Try searching to get started"):
  reports/youtube/01-home-try-searching.png.
- Blocker 5 (evidence): "Uncaught TypeError: no setter for property" x2 at kevlar_base 8725:184 (Polymer
  _attributeToProperty: `this[name] = value` for an observed attribute) from attributeChangedCallback via an attribute
  mutation. In the page, the only observed attribute whose property has a getter and no setter on a standard prototype
  is yt-icon's `style` (also visibility-observer -> YouTube's own visibilityObserver accessor). `style` is
  [PutForwards=cssText] in the standard; ours was getter-only (src/c/js_dom.c element_functions).
- 23:58 red: web_globals style_put_forwards_css_text "threw TypeError: no setter for property"
  [logs/235828-93-web-globals-red4.log]. Fix: element_style_set forwards to style.cssText. Green 397/0/0
  [logs/235842-93-web-globals-green4.log]. Not done: classList [PutForwards=value] has the same shape, no evidence yet.
- 23:59-00:08 host suites [logs/235904-93-host-tests-5.log]: "suites failed 0"; web_globals 397/0/0, browser 161/0/0, linux_smoke 24/0/0,
  wpt_fast 266/264 (regressions 0, improved 9).
- Blocker 6 (evidence): on the watch page (https://www.youtube.com/watch?v=jNQXAC9IVRw, "Me at the zoo", 19 s, public)
  "Uncaught (in promise) ReferenceError: CSS is not defined" at kevlar_base 34878:184 (`(T=CSS)==null||!T.supports("filter:
  blur(0)")`, a capability check). The CSS namespace (CSSOM escape(), css-conditional supports()) did not exist.
- 00:06 red (WPT, css/cssom/escape.html and css/css-conditional/js/* added to the sparse checkout: 13 files, 59 677
  bytes): 7 tests, 0 passed, subtests 128/1564, "CSS is not defined" in 6 [logs/000538-93-wpt-css-namespace-red.log].
- fix: native.cssSupports (src/c/js_web.c: the rule sheets go through, a known property and css_value_valid) and a lazy
  `CSS` global in src/js/prelude.js: supports() with the <supports-condition> grammar (not/and/or, selector(),
  general-enclosed = false, the spec's second try in parentheses), escape() per CSSOM. Green: 3 of 7 pass, subtests
  1549/1564 [logs/001422-93-wpt-css-namespace-green2.log; 000653 ran the old library: native.cssSupports missing]: escape 10/10, L4 18/18, CSSStyleDeclaration 1495/1495, L3 15/17
  and L5 7/9 (invalid values reported supported: css_value_valid checks two properties only, the same leniency sheets
  get; font-format()/font-tech() false: @font-face is not loaded), selector-logical 4/5 (:has in :has), 001.html 0/10
  (CSSGroupingRule/insertRule, the CSSOM rule tree, not here). The six with passes joined tests/wpt/fast-subset.txt and
  fast-expected.json; the gate over them: regressions 0 [logs/001448-93-wpt-fast-css-gate.log].
- tooling: scripts/drive-linux.sh `input` (tests/linux_input.c: click, key, type, wheel) and `start --alsa-file`.
- 00:15-00:24 host suites [logs/001509-93-host-tests-7.log]: "suites failed 0"; wpt_fast 269/267 (the six new ones in: regressions 0, improved 9),
  web_globals 397/0/0, browser 161/0/0, linux_smoke 24/0/0.
- 00:28 m.youtube.com -> www.youtube.com/?app=desktop home with no console errors: reports/youtube/02-m-youtube-home.png.
  The masthead search shows suggestions (reports/youtube/03-search-results.png: the dropdown) but Enter never shows results.
- Blocker 7 (evidence): Enter -> POST youtubei/v1/search 200, then "Uncaught TypeError: not a function / at domError
  (prelude.js:61) / at changeState (prelude.js:326) / at pushState" from kevlar_base 17861 (cGE.replaceState/pushState).
  YouTube's bindHistoryStateFunctions (kevlar 17863-17865) appends a hidden about:blank iframe and takes
  pushState/replaceState from iframe.contentWindow.history, bound to window.history. Ours were closures over their own
  realm: they acted on the iframe's about:blank document, a relative URL did not parse against it, and domError then
  hit the frame realm's missing DOMException (typeof contentWindow.DOMException === "undefined"; known, js_web.c:744).
- 00:24 red: js_frames iframe_push_state_bound_to_top_history ("TypeError: not a function | /start | null") and
  history_methods_check_this (history.pushState.call({}) changed the URL) [logs/002458-93-js-frames-red.log].
- 00:25 fix: native.realmShared() (src/c/js_web.c; JsPage.realm_shared on the top page, released in frame_destroy) holds
  one WeakMap every realm of the tab uses; each realm files {change, go} for its history; History's methods look up
  `this` (TypeError "Illegal invocation" for anything else). Green: js_frames 49/0/0 [logs/002537-93-js-frames-green.log],
  ASan+UBSan 49/0/0 [logs/002555-93-js-frames-asan.log].
- Seen on the way, not fixed (queue candidates): a cross-origin frame's location.href is readable from the top page (the
  accounts.google.com iframe on YouTube: contentWindow.location.href returned its URL; the same-origin policy says
  SecurityError); frame realms have no DOMException; iframe.sandbox is not reflected (YouTube's sandbox stayed an
  expando); Element.outerHTML does not exist at all (no getter anywhere in src/js or src/c).
- 00:27-00:36 host suites [logs/002737-93-host-tests-8.log]: "suites failed 0"; js_frames 49/0/0, web_globals 397/0/0, browser 161/0/0,
  linux_smoke 24/0/0, wpt_fast 269/267 (regressions 0).
- Blocker 8 (evidence): after blocker 7 the search lands on /results (youtubei/v1/search 200, 4 ytd-video-renderer, the
  first "Me at the zoo") but nothing shows: every result has a 0x0 box under ytd-two-column-search-results-renderer[hidden]
  (display:none). Its template binds hidden="[[data.hideContents]]" (undefined). Hooks on the hidden setter and on
  Polymer.sanitizeDOMValue showed: in=undefined -> out="zClosurez". YouTube's binding sanitizer (polymer-resin, kevlar
  2432: `return r || r === document.all ? H(Q,T,U)(r) : r`) treats a value equal to document.all as one to sanitize;
  ours had no document.all (undefined), so every undefined binding became the innocuous string "zClosurez" (truthy),
  and hidden = "zClosurez" hid the results.
- 00:46 red (WPT, two files added to the sparse checkout, 11 648 + 15 932 bytes listed): htmlallcollection.html and
  document-all.html, 1/43 subtests [logs/004938-93-wpt-document-all-red.log].
- fix: document.all as HTML's HTMLAllCollection in src/js/prelude.js: a Proxy over a non-constructor method (indexed
  and id/name access, item(), namedItem(), legacy caller, HTMLAllCollection interface), given [[IsHTMLDDA]] through
  native.markHTMLDDA (JS_SetIsHTMLDDA, src/c/js_web.c): typeof "undefined", falsy, == undefined, !== undefined.
  Green: 42/43 [logs/005127-93-wpt-document-all-green.log]; the one left wants named results to be live collections
  (ours are made when asked). Both joined the fast gate.
- Blocker 9 (evidence): the results page then failed with "InternalError: out of memory" (blob.js encodeUtf8, kevlar).
  about:memory gained a "JS heap (this tab)" table (JS_ComputeMemoryUsage, src/c/js_seam.c js_tab_heap): 109.2 MB live of
  128 MB on a fresh results page (295 572 objects, 50 280 functions); with a 512 MB measuring build, 186.1 MB live after
  home -> search -> watch -> 19 s of playback (586 985 objects, 68 926 functions), page arenas 355 MB, process RSS 549 MB.
- 00:55 red: js_lifetime page_heap_holds_150_mb "InternalError: out of memory" [logs/005546-93-js-lifetime-red.log].
  fix: PAGE_JS_MEMORY_LIMIT 384 MB (src/c/js_seam.c, about twice the largest measured; longer sessions are a hypothesis).
  Green: js_lifetime 22/0/0, and the limit still throws past it (QuickJS throws null when even the error does not fit)
  [logs/005616-93-js-lifetime-green.log].
- 00:52 PLAYS (measuring build, ALSA "default" = the file plugin over the null device, scripts/drive-linux.sh --alsa-file):
  results -> click "Me at the zoo" -> /watch?v=jNQXAC9IVRw (SPA), autoplay after the click: readyState 4, paused false;
  currentTime 12.081 -> 17.121 -> 19.021 (ended) at 2.5 s steps; video region 83.8 % and 70.7 % of pixels changed between
  frames (reports/youtube/06-playing-t12.png, 07-playing-t17.png); /tmp/drive/audio.raw 7 262 784 bytes = 907 848 frames
  of 48 kHz stereo float = 18.91 s, peak 0.87, RMS 0.11, 99.8 % non-zero. The null device takes samples as fast as they
  come, so the media clock ran ~2x real time there (5.04 s of media in 2.49 s); a paced run with the clock sink follows.
- 00:56-01:05 host suites [logs/005633-93-host-tests-9.log]: "suites failed 0"; wpt_fast 270/268 (regressions 0, improved 10), js_lifetime 22/0/0,
  js_frames 49/0/0, web_globals 397/0/0, browser 161/0/0, about 72/0/0, linux_smoke 24/0/0. Committed as two commits
  (document.all; the heap limit with the about:memory table) on this one run.
- 01:10 coordinator asked for YouTube's measured JS heap high-water and whether Android should differ. about:memory
  gained "peak live since the page began": the page runtime's allocator opaque is now a JsHeapCount (js_page.h; live and
  peak bytes of the blocks handed out, src/c/js_seam.c page_js_*). Measured (Linux x86-64, this VM, clock sink):
  watch page loaded directly and played to the end: peak 175.5 MB, live 162.8 MB, page arenas 324 MB, RSS 525 MB;
  home -> search -> watch -> 19 s of playback in one document: peak 205.0 MB, live 185.5 MB, arenas 355 MB, RSS 553 MB.
  PAGE_JS_MEMORY_LIMIT is now 320 MB = 205 MB x 1.5 rounded up to 32 MB (was 384 in ba539d0). Longer sessions not
  measured. Android: one cap for all platforms (the page needs the same heap on a phone: QuickJS on arm64 has the same
  object sizes as x86-64; a lower cap fails YouTube the same way); the many-tabs sum is not bounded by a per-page cap at
  all and needs discarding background tabs' pages under memory pressure (my judgement, not measured on a device).
  js_lifetime 22/0/0 [logs/011702-93-js-lifetime-320.log]; ASan+UBSan js_lifetime 22/0/0, js_frames 49/0/0
  [logs/011709-, 011814-93-*-asan-peak.log].
- 01:05 paced playback (clock sink, no ALSA), direct watch page: currentTime 1.201, 2.497, 4.825, 7.157, 9.532, 11.858,
  14.229, 16.559, 18.889 at ~2.33 s wall steps (1.0x), then ended at 19.021. But that page draws the frames off screen:
  the <video> box is at y=-296 (626x352) while #movie_player measures 0 high, so the player area stays black
  (reports/youtube/08-direct-watch-black-before-layout-fix-{a,b}.png, identical). Through search (SPA) the video is drawn and frames
  change (reports/youtube/06-, 07-). Next: why #movie_player has no height on a direct load.
- Seen, not fixed: Back from a pushState entry reloads the page (one GET /results) instead of firing popstate in the same
  document; search result thumbnails are not drawn; one "cannot set property '__dataHost' of undefined" on the watch
  page (Polymer _stampTemplate's findTemplateNode returned nothing: a stamped template's node path did not match).
- 01:19-01:28 host suites [logs/011940-93-host-tests-10.log]: "suites failed 0"; js_lifetime 22/0/0, about 72/0/0, browser 161/0/0, linux_smoke 24/0/0,
  wpt_fast 270/268 (regressions 0, improved 10).
- Blocker 10 (evidence): on a directly loaded watch page the frames play off screen. Ancestors of the <video>:
  div#full-bleed-container flex 1100x557 > div#player-full-bleed-container 1100x0 > div#player-container (absolute) 0 high
  > ytd-player > #movie_player 0 high; YouTube then places the 626x352 video at top -352px. kevlar_base.css:
  `#player-full-bleed-container.ytd-watch-flexy{position:relative;flex:1}` inside a row flex container with
  `height:56.25vw;max-height:calc(100vh - 169px)`: the item has height auto and align-self stretch, so CSS gives it the
  line's 557 px. Probe in the page: display:flex;height:300px around an item holding only an absolute box -> item 0 high;
  around an item holding a 10 px block -> 10 (no cross-axis stretch in row flex at all; src/c/layout.c layout_flex sized
  items to their content and lined them up).
- 01:25 red: layout flex_item_stretches_to_definite_height (h 0, wanted 300), flex_item_stretches_to_tallest_item (19.2,
  wanted 57.6), stretched_item_height_is_definite_for_children (0, wanted 170); flex_start_item_keeps_its_height passes
  [logs/012458-93-layout-stretch-red.log].
- 01:28 fix (src/c/layout.c): a single-line row container with a definite height gives its line that cross size (9.4 step
  15); an item with align-self auto/stretch, height auto and no auto cross margins is laid out with the line's cross size
  as its outer height (Layout.stretch_node/stretch_height, taken by layout_block as a set height, so its children's
  percentages resolve), outside measures only (the measure cache keys results without it). Green: layout 216/0/0
  [logs/012829-93-layout-stretch-green.log].
- 01:30-01:34 WPT css/css-flexbox, whole directory, before (HEAD 3d2397a's library) and after: 1394 tests, passed 319 ->
  424 (107 newly passing, 2 newly failing), subtests 924 -> 939 [logs/012849-93-wpt-flexbox-before.log,
  logs/013407-93-wpt-flexbox-after2.log; reports/conformance/wpt-flexbox-93-{before,after}.{md,json.gz}]. Along the way:
  a single-line line is clamped to the container's min-height/max-height (layout_block hands them to layout_flex), a
  stretched item's height is definite for its children only when the line's size was (flex-basis-011), and `order`
  takes integers only (style.c; "order: 1.5" was read as 1: flexbox_order-noninteger-invalid). The 2 still newly failing
  pass before only by accident (items had no height): flexbox-safe-overflow-position-001 needs `safe` alignment (ours
  reads "safe center" as center), balance/balance-flex-grow needs `flex-wrap: balance` (not supported).
- 01:35-01:43 host suites [logs/013513-93-host-tests-11.log]: "suites failed 0"; layout 216/0/0, raster_diff 6/0/0, linux_smoke 24/0/0, browser
  161/0/0, web_globals 397/0/0, wpt_fast 272/266 (regressions 0, improved 12). layout under ASan+UBSan 216/0/0
  [logs/014407-93-layout-asan.log].
- Blocker 11 (evidence, after the stretch fix): #player-full-bleed-container is 557 high now, but #player-container
  (kevlar_base.css `{position:absolute;top:0;right:0;bottom:0;left:0}`) stayed 0 high: an absolute box with height auto
  and top and bottom set did not take the containing block's height less those (CSS 2.1 10.6.4); width already did.
- 01:47 red: layout absolute_height_from_top_and_bottom (h 0, wanted 270), absolute_inset_height_is_definite_for_children
  (0, wanted 200) [logs/014742-93-layout-abs-red.log]. fix: the deferred absolute box gets that height through the same
  Layout.stretch_node path, definite for its children. Green 218/0/0 [logs/014757-93-layout-abs-green.log].
- Blocker 12 (evidence): the player then showed its controls, with three red panels over it: .ytp-progress-linear-live-buffer
  (background #c00) at 726 px high, inside .ytp-progress-bar (`position:absolute;bottom:0;height:100%` in a 6 px
  .ytp-progress-bar-container): an absolute box's percentage height resolved against whatever height the layout had when
  it was deferred (here the viewport's 726), not its containing block's.
- 01:55 red: layout absolute_percent_height_of_containing_block (y -700 h 800, wanted 90/10)
  [logs/015556-93-layout-abs-percent-red.log]. fix: the deferred absolute box is laid out with containing_height = its
  containing block's height. Green 219/0/0 [logs/015610-93-layout-abs-percent-green.log].
- WPT css/css-position + CSS2 abspos, positioning, visudet, normal-flow (1732 tests): 956 -> 964 passed (9 newly passing, 1
  newly failing: position-absolute-fit-content passed by accident; max-height: fit-content is not supported), subtests 919
  -> 923 [logs/014815-93-wpt-position-before.log, logs/015632-93-wpt-position-after2.log, reports/conformance/wpt-position-93-{before,after}.*];
  css-flexbox again: 425 passed, none newly failing against the stretch run [logs/015818-93-wpt-flexbox-after3.log].
- 01:59-02:08 host suites [logs/015915-93-host-tests-12.log]: "suites failed 0"; layout 219/0/0, raster_diff 6/0/0, linux_smoke 24/0/0, browser 161/0/0,
  wpt_fast 272/266 (regressions 0, improved 12). layout under ASan+UBSan [logs/020630-93-layout-asan-2.log].
- 02:13 PLAYS on a directly loaded watch page too (ALSA file plugin over null): the player area shows the video centred
  (743x557, 4:3), YouTube's control bar, progress bar and its own captions; currentTime 0.641, 0.961, 2.201, 5.441, 9.081,
  13.721 (the null device paces nothing, so faster than real time there); 58.7 % of the player's pixels changed between
  frames (reports/youtube/09-, 10-direct-watch-playing-*.png); audio.raw 19.01 s of 48 kHz stereo float, peak 0.87, RMS
  0.11, 99.8 % non-zero. The time display stays "0:00 / 0:19" (not looked into).
- Blocker 13 (evidence): that run logged "Uncaught (in job) InternalError: interrupted" in a script evaluated from a string
  (<input>:5936, from player base.js) and in two jobs after it: the 5 s script budget. A measuring build (budget 120 s,
  a stderr line per run over 500 ms; not committed) on the same page: 11 runs over 500 ms, longest 4100, 3253, 2592 ms,
  no interrupts; load average 4.70 on 2 vCPUs (other lanes) [/tmp/drive/trace.log, MEASURE lines]. fix: the time and
  timer budgets are 20 s (src/c/js_seam.c, about five times the longest measured). No red test: a policy constant; the
  tests that need a budget set their own.
- 02:12-02:21 host suites [logs/021224-93-host-tests-13.log]: "suites failed 0"; js_timers 30/0/0, js_events 45/0/0, browser 161/0/0, linux_smoke
  24/0/0 (display :99, before reading INBOX 01:15), wpt_fast 272/266 (regressions 0).
- INBOX 01:15 read at 02:22 (Xvfb :99 is shared; #94's screenshot caught #93's window): my driven browser on :99 is
  stopped; from here my runs use a private display, :193 (LINUX_DISPLAY=:193 for drive-linux.sh and the suites).
  Release numbers: m38 is taken (#91's APK on branch amedia, b659253); the next free ones are checked right before each
  build.
- Blocker 14 (evidence): the one remaining watch-page error, "cannot set property '__dataHost' of undefined" (kevlar_base
  8832, Polymer _stampTemplate: findTemplateNode walks the stamped copy by the node paths recorded from the template and
  found nothing). Probe on about:blank (display :193): template.cloneNode(true), document.importNode(template, true):
  content 0 children, original 2; the prelude said so ("A deep clone of the template element does not clone its content
  (unlike the spec)"): contents live in a JS WeakMap the C clone cannot see. (WPT's template-clone tests pass: they clone
  in a createHTMLDocument document.)
- 02:20 red: web_globals template_deep_clone_copies_contents "threw TypeError: cannot read property 'content' of null"
  [logs/022052-93-web-globals-red5.log]. fix (src/js/prelude.js): a cloneNode wrapper gives each template in a deep copy
  its source's contents (deep-copied, so nested templates follow). Green: web_globals 398/0/0
  [logs/022112-93-web-globals-green5.log].
- 02:21-02:31 host suites, LINUX_DISPLAY=:193 [logs/022133-93-host-tests-14.log]: "suites failed 0"; web_globals 398/0/0, js_dom 93/0/0, browser
  161/0/0, linux_smoke 24/0/0 (display :193), wpt_fast 272/266 (regressions 0, improved 12).
- 02:33 watch page after e1cade3 (display :193): the kevlar_base __dataHost error is gone; the same text remains, twice,
  from another script, base_module_set m=late,app:953 (YouTube's late module), not looked into. The video was playing
  when read (currentTime 9.681, paused false).
- Release phase 2 (browser-release): 02:29 Speedometer through the core [logs/022903-93-speedometer-suites.log]: 20 of 20
  "done true", 20 "no error" (exit 1 is the script's last grep, as always). Page-load A/B (A_KIND=core BEFORE_REV=1769159,
  15 rounds x A,B,A2, 5 loads per site) and prelude A/B (base 1769159) running, load average 4.2-4.6 at start (other lanes).
- 03:01 page-load A/B [logs/022932-93-load-ab.log, .verdict.txt]: first paint geomean B/A 1.050 [1.019, 1.075] vs A/A 1.023
  [0.998, 1.037]; complete 1.040 [1.012, 1.060] vs 1.008 [0.988, 1.029]; 22/24 rows within noise, google-home complete
  +7.4 % (floor 6.1), marginalia complete +11.2 % (floor 7.8); load 4.7-5.9 on 2 vCPUs. Prelude A/B
  [logs/030153-93-prelude-ab.log, .verdict.txt]: 4/4 within noise (+0.4 to +4.5 %, floors 4.4-6.1 %), arena +64 KB
  touched. Decision in NOTES.md "#93 ... what it cost": a few-% cost likely, kept; the deep-clone template walk now only
  runs once a template's contents exist (web_globals 398/0/0 [logs/030318-93-web-globals-clone-guard.log]).
- /tmp (2 GB tmpfs, shared) ran full at 02:5x (tool outputs lost; other lanes' files, mine were ~55 MB): my downloads moved
  to out/w-ede378-yt-src, my temp files deleted; my builds from here use TMPDIR=out/tmp-w-ede378.
- 03:04-03:13 host suites, frozen tree for the release [logs/030348-93-host-tests-15.log]: "suites failed 0"; layout 219/0/0, web_globals 398/0/0,
  browser 161/0/0, linux_smoke 24/0/0 (display :193), html5lib_tokenizer 6976/0/60 (the standing skips), wpt_fast
  272/266 (regressions 0, improved 12); clang 22.1.8. ASan+UBSan this item: web_globals, js_frames, js_lifetime, layout
  (logs above).
- m39 APK number claimed by #93 (w-ede378) at 03:09:33
- m40 exe number claimed by #93 (w-ede378) at 03:11:31
- m41 Linux number claimed by #93 (w-ede378) at 03:12:43
- 03:09-03:13 release (browser-release phase 3), numbers checked free in every worktree and branch right before each build:
  APK m39 (versionCode 40, 0.39.0-m39; m38 = #91's on amedia used 39) [logs/030933-93-build-m39.log]: out/browser-m39.apk
  4875988 B, sha256 2f92decbf106968d5215a893c38c9eae575c76883795ea31bbaa0339c1380eb6; check.sh "checks passed 19 failed 0"
  [logs/031115-93-check-m39.log]; download-page/index.html from notes-m39.html: network calls False, zip member sha256
  matches, OK [logs/031123-93-download-page-m39.log].
  exe m40 [logs/031131-93-build-windows-m40.log]: out/browser-m40.exe 3336704 B, sha256
  bde49681b30918014ab8e3707559db6ba87cd936a67b91b413f118f2287ed66e; check-windows.sh out/browser-m40.exe "checks passed 6
  failed 0" [logs/031226-93-check-windows-m40.log]; download-page/index-windows.html from notes-m40.html: OK
  [logs/031231-93-download-page-m40.log].
  Linux m41 [logs/031243-93-build-linux-m41.log]: out/browser-m41-linux 2859304 B, sha256
  6782b698f9ba964d4287be6bff5601f704b7bdebdff5dc859441ae0afe53d9ac; check-linux.sh "checks passed 9 failed 0"
  [logs/031335-93-check-linux-m41.log]; linux_smoke against it 24/0/0 on :193 [logs/031335-93-smoke-m41-linux.log].
  Nothing published. Nothing run on a phone or on Windows.
- 03:14 final end to end on out/browser-m41-linux (display :193, ALSA "default" = file plugin over the null device):
  m.youtube.com -> www.youtube.com/?app=desktop (reports/youtube/11-m41-home.png), masthead search "me at the zoo" -> results
  (12-m41-results.png), click "Me at the zoo" -> /watch?v=jNQXAC9IVRw (SPA), autoplay after the click: currentTime 1.601,
  1.961, 5.121, 7.401 at ~2.4-3 s samples (the null device is not paced; the clock sink run earlier was 1.0x: 2.33 s media
  per 2.33 s wall), player frames 13-m41-playing-a.png vs 14-m41-playing-b.png: 65.3 % of the player's pixels changed,
  captions and progress bar drawn; audio reaching ALSA: 912648 frames = 19.01 s of 48 kHz stereo float, peak 0.87, RMS
  0.11, 99.8 % non-zero; console: one "cannot set property '__dataHost' of undefined" (base_module_set m=late,app)
  [reports/youtube/m41-console.txt, m41-media-trace.txt]. Requests: one video (jNQXAC9IVRw) in all of #93, its watch
  page loaded roughly fifteen times over the runs and about ten searches (an estimate: the per-run traces were not kept),
  no account, no request loops.
- Left (not fixed here, with evidence above): the late module's __dataHost error; YouTube's time display stays at 0:0x;
  search thumbnails not drawn; Back from an in-app (pushState) entry reloads the page instead of popstate; `safe`
  alignment, `flex-wrap: balance`, `max-height: fit-content` unsupported; th.colSpan default 0; value/type/name/... still C
  accessors on every element; Element.outerHTML missing; frames lack DOMException; iframe.sandbox not reflected; a
  cross-origin frame's location.href is readable (same-origin policy hole: worth its own item first); the null ALSA
  device runs the media clock fast (no pacing); the page-load cost of a few % (NOTES "#93").
- Done 2026-10-24 03:15.

## #91: real decode on Android (AMediaCodec, AAudio, a native video surface), branch amedia (2026-10-23)

- 21:45 start. claude-usage: weekly all-models 33 % (guard 85 %), session 24 %. Read INBOX up to 2026-10-23 21:40,
  JOB-RULES.md, NOTES.md "#89", skills browser-release and ab-measure. #89 still running on main (amedia = main at
  0163158); main gets merged in when #89 is done. Highest artifact built anywhere: m33 (exe), so the APK is m34 or later.
  Plan: (1) src/c/mediacodec_config.{h,c}, platform-free, host red tests first (codec string -> MIME/profile/level,
  avcC/hvcC/av1C/vpcC/ASC/OpusHead/Vorbis -> csd-N, length-prefixed NALs -> Annex B, I420/NV12 -> BGRA);
  (2) src/c/media_android.c: AMediaCodec decoders (synchronous dequeue = the seam's pull model), AAudio sink and clock,
  AMediaCodecStore support answers (API 36, dlsym) with MediaCodecList.findDecoderForFormat over JNI below 36;
  (3) the skin: a SurfaceTexture per <video> surface (process lifetime, survives the Activity), a TextureView under
  PageView at the VIDEO rect, PageView clips the rect out of what is drawn before the VIDEO item; BGRA fallback;
  (4) check.sh checks for the new libraries/symbols; (5) phone checklist; (6) release per browser-release.
- 22:03 src/c/mediacodec_config.{h,c} + tests/test_mediacodec.c (wired into tests/run.sh). Red first against stubs:
  "suite mediacodec: passed 37 failed 77" [logs/215902-91-mediacodec-red.log] (the 37 are refusal cases a stub passes).
  Implemented: "passed 114 failed 0 skipped 0" [logs/220256-91-mediacodec-green.log], gcc ASan+UBSan the same
  [logs/220258-91-mediacodec-asan.log]. Oracle: ffmpeg h264_mp4toannexb / hevc_mp4toannexb on the fixtures (csd and
  first-sample lengths + Adler-32 in the test's header). Opus csd-2 = 80 ms: C2SoftOpusDec keeps each input's timestamp
  on its output and discards the pre-roll after a flush (read from AOSP main, C2SoftOpusDec.cpp onFlush_sm/process).
- 22:08 seam (platform.h): PlatformMediaConfig.surface (the element's surface, for a decoder that renders into the
  skin's view), PLATFORM_MEDIA_HELD_FRAMES 4 with the held-picture contract written down (media_player.c's
  DECODED_FRAMES is now that constant), Platform.media_status (about:media's platform line: open/opened/closed counts).
  media_player.c: open.surface; VIDEO_OUTSTANDING 8 -> 24 (a hardware H.264 decoder may hold 16 frames before its
  first output; the fake still says full at 8, so host behaviour is unchanged). Red against HEAD's media_player.c and
  browser_about.c: "suite media_element: passed 31 failed 2" [logs/220504-91-media-element-red.log]; green "passed 33
  failed 0" [logs/220705-91-media-element-green.log]; about "passed 72 failed 0" [logs/220713-91-about.log].
- 22:20-23:10 src/c/media_android.{h,c} (AMediaCodec sync decoders, codec store via dlsym / MediaCodecList over JNI,
  AAudio sink and clock, surfaces), jni_browser.c plugs it on Android, build.sh links libmediandk/libaaudio/libandroid/
  libdl. Dev NDK link of both ABIs with -Werror: no symbol unresolved against API 26, no API 28/36 import
  [logs/222026-91-ndk-dev-link.log]. Java: Browser.Skin video calls, Shell.Video (SurfaceTexture per surface),
  TextureView layer under PageView, PageView's CLEAR rectangle in a hardware layer, DisplayList VIDEO side table
  (ShellTest 14/0 incl. 3 new). check.sh: NEEDED libraries, media imports, store by dlsym only, Browser video methods.
  tests/test_media_android.c on tests/fake_ndk: "passed 41 failed 0" [logs/222836-91-media-android.log], ASan+UBSan the
  same [logs/222914-91-media-android-asan.log]; mutants (no held limit; no pending end) fail it
  [logs/222850-91-media-android-mutations.log]. macos/windows compile skip media_android.c (NDK only).
  Full host run [logs/223052-91-run-full.log]: every suite failed 0; wpt_fast "passed 266 failed 264 skipped 0
  (regressions 0, improved 9)"; html5lib tokenizer skipped 60 (standing); "suites failed 0"; java openjdk 21.0.12.1.
- 22:56 merged main (#89 done at 7192700: m34 APK, m35 exe) into amedia (def5972; NOTES/PROGRESS both sides kept).
  Release suites on the merged tree [logs/225859-91-release-suites.log]: every suite failed 0 (mediacodec 114/0,
  media_android 41/0, media 88/0, media_element 33/0, about 72/0, browser 157/0, ShellTest 14/0, DomTest 17/0,
  BrowserTest 17/0, html5lib_tokenizer skipped 60 standing); wpt_fast "passed 266 failed 264 skipped 0 (regressions 0,
  improved 9)"; "suites failed 0"; host cc clang 22.1.8 (zig), java openjdk 21.0.12.1. Read INBOX (main tree) up to
  2026-10-23 21:40: nothing new.
- 23:05 ASan+UBSan (gcc) on the touched core suites [logs/230338-91-release-asan.log]: media_element 33/0, about 72/0
  (mediacodec 114/0 and media_android 41/0 earlier on the same code). Speedometer [logs/231005-91-speedometer.log]:
  20 of 20 workloads "done true", 20 "no error" (port 8041, main's fixture). Page-load A/B not run: the load path is
  untouched (media_player.c's constants and open.surface, about:media's line; pages without media never reach them).
- 23:08 release number: m36 and m37 are the Linux builds (#90, #92), so the APK is m38 (versionCode 39). Dry merge of
  today's main (1769159, Linux merged) into amedia: only NOTES.md/PROGRESS.md append conflicts.
- 23:16 m38 built from clean [logs/231109-91-build-m38.log]: out/browser-m38.apk 4925140 B, sha256
  6cb66659a1ccd5819c9719012d0ddadbd2fbb06b7ea2fd776a0b5d55576f1f20, versionCode 39. check.sh "checks passed 30 failed 0"
  [logs/231607-91-check-m38.log] (11 new: NEEDED libmediandk/libaaudio/libandroid per ABI, media imports per ABI,
  the API 36 store by dlsym only per ABI, the Browser video methods in the dex). Page: download-page.py ->
  download-page/index.html (notes-m38.html), verify-download-page.py "network calls False ... OK"
  [logs/231618-91-download-page-m38.log]. Not published; nothing ran on a device.

## #96 (worker w-ede378): merge branch amedia (#91 Android decode, b659253) into main

- Claimed 03:18 (2026-10-24) right after #93 (done 4eb1e5b). claude-usage weekly 47 % (guard 85 %). INBOX read to 01:15.
  amedia brings 07f2691, 087acd4, a60f2d2, def5972 (main #89 merged into it), b659253 (m38 APK); merge base 7192700.
  #93 already built m39/m40/m41 after its own changes, so this builds the next APK number with both.
- 03:22 merge: conflicts only in NOTES.md and PROGRESS.md (appends: both sides kept; #96's section moved after #91's)
  and scripts/build.sh (the version lines only: main's m39/versionCode 40 kept until this item's build sets the next
  number); src/c/browser_about.c, tests/run.sh and the rest merged without conflict.
- 03:19-03:30 host suites on the merged tree, LINUX_DISPLAY=:193 [logs/031919-96-host-tests.log]: "suites failed 0"; mediacodec 114/0/0 (as
  expected), media_android 41/0/0, media 88/0/0, media_element 33/0/0, about 72/0/0, web_globals 398/0/0, browser
  161/0/0, linux_smoke 24/0/0, html5lib_tokenizer 6976/0/60 (standing skips), wpt_fast 272/266 (regressions 0, improved
  12).
- 03:29 Speedometer on the merged tree [logs/032943-96-speedometer-suites.log]: 20 of 20 "done true", 20 "no error".
- m42 APK number claimed by #96 (w-ede378): checked free in every worktree and branch; versionCode 41 (m39 used 40).
  Page-load A/B not run here: both sides were measured on their own (#93: NOTES "#93"; #91 on amedia), and this merge
  changes no code of either.
- 03:30 MISTAKE: the m42 build was run as `scripts/build.sh --clean`, which is `rm -rf out/` first. It deleted the main
  tree's out/: the build outputs (host test binaries, objects, PGO data) and the artifacts kept there: browser-m29.exe,
  m30.apk, m31.exe, m32.apk, m33.exe, m34.apk, m35.exe, m37-linux, and #93's m39.apk, m40.exe, m41-linux (plus my
  scratch files). Worktrees have their own out/ and were not touched. Restored bit-exact: m39.apk (2f92decb...) and
  m40.exe (bde49681...) from the payloads of their verified download pages (now also kept as
  download-page/index-m39.html and index-windows-m40.html), m41-linux (6782b698...) by rebuilding commit 7b4a429 in a
  scratch worktree (the Linux build is reproducible: the same sha256). Not restored: m29-m35 and m37-linux (their hashes
  are in this file; the exe and Linux builds can be rebuilt bit-exact from their commits the same way, the APKs maybe
  not). Next time: no --clean in the main tree.
- 03:33 m42 APK built from clean (the --clean above) [logs/033033-96-build-m42.log]: out/browser-m42.apk 4949716 B, sha256
  a85618ca57cb236e8dedab395988dc8ec3ec3fa18de9dd66934b13c7e7833678, versionCode 41, 0.42.0-m42.
  check.sh run 1 "checks passed 29 failed 1" [logs/033712-96-check-m42.log]: "media imports missing: AMediaCodec_start" on
  arm64-v8a, yet llvm-readelf lists AMediaCodec_start as imported on both ABIs; runs 2 and 3 "checks passed 30 failed 0"
  [logs/033744-, 033746-96-check-m42-run{2,3}.log]. Cause: `echo "$undefined" | grep -qx` under pipefail: grep -q exits at the first
  match and the writer can take SIGPIPE, so a matched check fails. Fix: every `echo "$x" | grep -q...` in check.sh,
  check-linux.sh and check-windows.sh reads a here-string instead. After it: check.sh on m42 30/0
  [logs/033823-96-check-m42-herestring.log]; check-windows.sh and check-linux.sh on fresh dev builds of the merged tree 6/0
  and 9/0 [logs/033939-, 033941-96-check-*-dev-herestring.log] (on the m40/m41 files they fail only "prelude and modules
  embedded", which reads out/windows|linux/embedded_js.c: deleted by the --clean).
  Download page: download-page/index.html from notes-m42.html, network calls False, zip member sha256 matches, OK
  [logs/033714-96-download-page-m42.log]. The m39 page is kept as download-page/index-m39.html. Not published; nothing ran
  on a phone.
- Done 2026-10-24 03:42.

## #94: text widths past Latin (lane browser-text, worktree ~/projects/browser-wt/text, branch text from main e242f2c)

- 22:30 start. Usage guard: weekly all-models 38 % (under 85 %). INBOX read up to 2026-10-23 21:40. Read JOB-RULES,
  NOTES #67 (font metrics at browser_create), #90's NOTES (findings 1-3), skills fix-findings and ab-measure.
- 22:34 merged branch linux (#90, 628c5cd) into text as 8beadc8: the Linux skin's text code (src/linux/linux_text.c)
  is only on that branch and #94 changes it; #92 merges the same commits into main. Conflict: PROGRESS.md append only,
  both sides kept.
- 22:46 baseline host suites on 8beadc8, run from a frozen detached worktree ~/scratch/text-base (so edits here cannot leak into it) [logs/224625-94-baseline.log]; a first attempt in this tree was stopped at the compile step.
- 22:44 design in NOTES.md "#94". Fixture saved: tests/fixtures/sites/wikipedia-ru.html + wikipedia-ru.{0..3}.css,
  loads/wikipedia-ru.map (ru.wikipedia.org/wiki/Браузер, minerva skin, fetched 2026-10-23 22:41). scripts/gen-zero-width.py
  -> src/c/zero_width.h (Unicode 15.1.0, Mn + Me + Default_Ignorable, 353 ranges). Host harness: host_advance /
  host_measure_line / counters advance_calls, advance_code_points / tab_labels (src/host/host_platform.{h,c}), not wired yet.
- 22:52 RED [logs/224952-94-red-build.log, logs/225252-94-red-run.log]: "suite layout: passed 212 failed 8" (all 8 new
  zero_width_* cases, e.g. "zero_width_combining_acute: measured 16.00 px, want 8.00"); "suite browser: passed 161 failed
  16": text_width_{cyrillic,cyrillic_accent,greek,armenian,hebrew_points,thai}_{regular,bold} 12/12 red (e.g.
  "text_width_cyrillic_regular: laid out 288.00 px wide, the platform measures the line 320.48 px"),
  text_each_letter_measured_once ("0 calls asking for 0 code points"), text_canvas_measure ("measureText 10.00, the
  platform 7.40"), background_tab_title_updates_label ("title 'Before', labels 'Before'"), core_thread_scratch_freed
  ("heap 2393792 bytes before, 3135376 after (+741584)").
- 23:01 GREEN (core + host) [logs/230106-94-green-2.log]: "suite layout: passed 220 failed 0 skipped 0", "suite browser:
  passed 177 failed 0 skipped 0". Changes: src/c/layout.{h,c} (FontMetrics.measured, FontAdvanceCache, fill_run batches
  per run, layout_code_point_advance, layout_zero_width), src/c/platform.h (measure_advances), src/c/browser.c
  (browser_create makes the core's cache; sync_title for background tabs at the frame; browser_destroy releases the
  thread scratch), src/c/browser_tab.c + browser_internal.h (title_stale), src/c/style.{h,c} + css.{h,c}
  (style_release_thread_scratch, css_release_thread_scratch), src/host/host_platform.c (measure_advances wired).
  The background-title test first used the host's virtual clock, under which page timers never fire (they run on the
  real clock); fixed to the real clock and re-checked red with the background read switched off
  [logs/230035-94-title-red.log: "FAIL background_tab_title_updates_label: title 'Before'"].
- 23:07 Linux skin: src/linux/linux_text.c (text_measure_advances under GlyphCache.lock, the UI thread's own cache,
  text_glyph advances by layout_code_point_advance), linux_platform.c (Platform.measure_advances). Built:
  out/browser-dev-linux 2842760 B [logs/230545-94-build-linux-dev.log]; before binary from 8beadc8:
  ~/scratch/text-base/out/browser-before-linux 2835832 B [logs/230306-94-build-linux-before.log].
- 23:09 Xvfb overlap check (tests/linux_smoke/site/scripts.html, tests/linux_smoke/text_runs.py: ink runs per line of
  ten ш / ж / ω / Մ / bold ш at 40 px): before "segments 1" on all five lines, after "segments 10" on all five. New
  linux_smoke case text_widths checks it. Screens: reports/linux/94-scripts-{before,after}.png. Russian Wikipedia
  fixture through tests/linux_smoke/map_server.py inside `unshare -rn` (loopback only, no live requests):
  reports/linux/94-wikipedia-ru-{before,after}.png (before: "Бра́ узер" with a gap after the combining acute, letters
  touching across the page; after: as a browser draws it).
- 23:18 BASELINE done [logs/224625-94-baseline.log] (8beadc8, clang 22.1.8, JDK 21): "suites failed 1": every suite green
  (layout 212/0, browser 159/0, about 72/0, media_element 31/0, web_globals 390/0, raster 116/0, windows_compile 41/0,
  macos_compile 38/0, html5lib tokenizer 6976/0/60 standing skips, tree 1792/0, ShellTest 11/0, DomTest 17/0,
  BrowserTest 17/0, kagi_stream 2/0, raster_diff 6/0, linux_smoke 24/0/0) except wpt_fast "passed 266 failed 264
  skipped 0 (regressions 1, improved 9)": "REGRESSION /url/failure.html (expected 249 subtests, got 0)" on the untouched
  base, under load from two other lanes' suites: a timeout flake, not #94's. Kept as the comparison point.
- 23:12 Android: Browser.Skin.measureAdvances (default false: tools keep estimates), Browser.measureAdvances,
  MainActivity.Shell (a Paint the core thread owns) -> PageView.measureAdvances (getTextWidths per code point, the
  drawText Typefaces), jni_browser.c skin_measure_advances (one crossing per batch, "(I[I[F)Z"). javac against
  android-36 android.jar: exit 0 [logs/231603-94-javac-android.log]; NDK clang arm64 -Werror on jni_browser.c,
  layout.c, browser.c: ok [logs/231619-94-ndk-jni-compile.log]. Not run on a device (no emulator by rule).
- 23:15 Win32: TextMeasurer per thread (core: Platform.measure_advances, UI: the chrome's cache and text_glyph's pen),
  GetCharABCWidthsFloatW at 2048 px in the face's family or rasterize's first fallback that has the glyph,
  GetTextExtentPoint32W past the BMP. windows_compile 41/0 [logs/231125-94-windows-compile.log]; exe links
  (out/browser-dev.exe 3322880 B, not a release) [logs/231207-94-build-windows-dev.log]. Not run: no Windows/Wine here.
- 23:19 test_layout advance-cache cases (one call per run, per face, Latin and marks never asked, batches of 256 and
  growth, refused answers keep the estimate, the cap) [logs/231937-94-layout-cache-2.log]: "suite layout: passed 229
  failed 0". The cap case was red without the full-cache guard: "advance_cache_cap_linear: ... 19.481 s" (quadratic
  re-walk per miss) [logs/232003-94-cap-red.log]; with it green.
- Stack FontMetrics in tests/tools are zeroed now (js_test_util.h, raster_font.h, fuzz_html.c, fuzz_js.c,
  measure/style_bench.c, measure/measure_alloc.c; jni_browser.c): `measured` must start NULL.
- 23:25 usage 41 % weekly. Gate: full host suites on a frozen copy ~/scratch/text-gate (git worktree at 8beadc8 + this tree's files, identical by diff -rq) [logs/232232-94-gate-suites.log].
- 23:33-23:45 ASan leak pass on the Linux skin (gcc 14.2 -O1 -g -fsanitize=address,undefined, detect_leaks=1; two tabs:
  index.html with sheet/script/image/stream and the H.264 media page; SIGTERM exit; ~/scratch/leak94/leak-run.sh):
  base 8beadc8 "SUMMARY: AddressSanitizer: 56766 byte(s) leaked in 14 allocation(s)" [logs/234452-94-asan-leaks-base.log];
  this tree: no sanitizer report, exit 0 [logs/233306-94-asan-leaks-new.log]. The same runs show finding 2 on the
  skin: the background tab's label is "Linux smoke script" (stale) on the base and "Linux smoke ok 30…" (the
  script-set title) here.
- 23:46 GATE green [logs/232232-94-gate-suites.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0". Changed from
  the baseline only: layout 212 -> 229/0, browser 159 -> 177/0, linux_smoke 24 -> 25/0/0 ("text_widths: PASS (ink runs
  per line: 10 10 10 10 10)"); everything else identical (html5lib tokenizer 6976/0/60 standing skips, tree 1792/0,
  web_globals 390/0, about 72/0, media_element 31/0, windows_compile 41/0, macos_compile 38/0, ShellTest 11/0,
  DomTest 17/0, BrowserTest 17/0, kagi_stream 2/0, raster_diff 6/0). wpt_fast "passed 266 failed 264 skipped 0
  (regressions 0, improved 9)": the same as #89's gate (the baseline's /url/failure.html was the timeout flake).
- 23:46-23:48 layout A/B (ab-measure; tests/measure/layout_ab.sh, gcc 14.2 -O2, base 8beadc8 vs this tree, 15 rounds x
  21 first frames per process, rotation A B A2, host under load from one other lane, load 1.4-2.2)
  [logs/234650-94-layout-ab.log, verdict logs/234832-94-layout-ab-verdict.log]. B runs the product path: past the table
  through a cache and a measuring function (style_bench.c builds that in when the tree has src/c/zero_width.h).
  layout medians: hackernews +1.4 % (A/A +0.8 %, floor +-2.3 %), wikipedia +0.8 % (floor +-3.1 %), kagi +1.2 % (floor
  +-4.7 %): within noise, Latin is not slower outside the floor; wikipedia-ru +2.5 % (floor +-3.8 %): within noise.
  style+layout totals within noise on all four (-0.6 .. +0.7 %).
- 23:49-23:52 the three commits' trees, built and run (zig cc -O1 -g, layout + browser): stage 1 (thread scratch only)
  "suite layout: passed 212 failed 0", "suite browser: passed 160 failed 0" [logs/234907-94-stage1-check.log]; stage 2
  (+ background title) layout 212/0, browser 162/0 [logs/235102-94-stage2-check.log]; final (test_browser.c sections
  reordered so the commits add them in turn) layout 229/0, browser 177/0 [logs/235132-94-final-browser-check.log].
- 23:49 ASan+UBSan host suites (gcc 14.2) on the re-synced gate copy started [logs/234853-94-gate-asan.log]; 23:52
  Speedometer through the core: the first start found no tests/fixtures/speedometer in this worktree (untracked; "no client" x3, stopped); rerun 00:03 serving the main tree's copy on 127.0.0.1:8094 [logs/000328-94-speedometer-suites.log].
- 00:13 Speedometer through the core [logs/000328-94-speedometer-suites.log]: 20 of 20 "done true", 20 "no error" (the script's exit status 1 is its last grep finding no error, as in every earlier run). Ran beside the ASan suites.
- 00:19 ASan+UBSan host suites (gcc 14.2) on the gate copy [logs/234853-94-gate-asan.log]: "suites failed 0"; layout
  229/0, browser 177/0, about 72/0, media_element 31/0, web_globals 390/0, js_* all 0 failed, script_cache 27/0,
  error_log 19/0 (the SEGV line is its deliberate crash child), html5lib 6976/0/60 and 1792/0, ShellTest 11/0;
  linux_smoke, DomTest, BrowserTest, raster_diff skipped by run.sh under SANITIZE (standing, said in run.sh). No
  ASan, UBSan or LeakSanitizer report from any suite.
- 00:20 commits on text: #94 (1/3) thread scratch, (2/3) background title, (3/3) text widths; each commit's tree built and run as above (stage checks), the full gate and ASan on the last.
- 00:21 merged main (f4afe6b: #89 done, #92 linux merged, #93 so far) into text: conflicts in the NOTES and
  PROGRESS appends only (main's lines kept before #94's); src/c/browser_internal.h, src/linux/linux_platform.c,
  src/linux/linux_skin.h, tests/test_browser.c merged clean. Full host suites on a frozen copy of the merged tree
  [logs/002117-94-merged-suites.log].
- 00:30 merged tree green [logs/002117-94-merged-suites.log]: "suites failed 0"; layout 229/0, browser 179/0 (#93's
  161 + #94's 18), web_globals 397/0, linux_smoke 25/0/0 (text_widths 10 10 10 10 10), wpt_fast "passed 269 failed 267
  skipped 0 (regressions 0, improved 9)" (#93's expectations), html5lib 6976/0/60 and 1792/0, ShellTest 11/0, DomTest
  17/0, BrowserTest 17/0, kagi_stream 2/0, raster_diff 6/0, windows_compile 41/0, macos_compile 38/0.
- 00:56 merged tree, ASan+UBSan (gcc 14.2) [logs/003036-94-merged-asan.log]: "suites failed 0" (layout 229/0, browser 179/0,
  web_globals 397/0, about 72/0, media_element 31/0, js_* 0 failed; error_log's SEGV line is its deliberate crash
  child; the four standing SANITIZE skips). Speedometer through the core on the merged tree
  [logs/003036-94-merged-speedometer.log]: 20 of 20 "done true", 20 "no error".
- Done. Branch text: 2682447 (1/3), b8560dc (2/3), e12497b (3/3), merge of main f4afe6b, this record. No release built
  (the coordinator merges). Scratch cleaned (~/scratch/text-base, split-test, text-gate worktrees removed; servers
  stopped, counted). INBOX read up to 2026-10-23 21:40 (nothing newer).
- 00:56 merged main again (1900fff, #93: History methods; no file in common with #94 but PROGRESS, append conflict
  resolved as before). Host suites on a frozen copy [logs/005649-94-merged2-suites.log]: every suite green (layout
  229/0, browser 179/0, js_frames 49/0, web_globals 397/0, wpt_fast "passed 269 failed 267 skipped 0 (regressions 0,
  improved 9)") except linux_smoke 23/1/1: "text_widths: FAIL (ink runs per line: 10 29 0 0 0 ...)" with the page
  loaded (chrome "Scripts smoke") while another lane's browser (#93's drive-linux session, ~/projects/browser/out/
  browser-dev-linux) had a window on the same Xvfb :99, which the grab of 0,0..1100x800 captured over ours; no_shm
  was skipped for the same reason (":100 is taken"). Re-run of linux_smoke alone on a private display (:94, same
  binary) [logs/010606-94-merged2-linux-smoke-own-display.log]: "suite linux_smoke: passed 25 failed 0 skipped 0",
  text_widths 10 10 10 10 10. Worth knowing for every lane: linux_smoke on the shared :99 is not isolated.

## #97 (worker w-ede378): merge branch text (#94) into main, then the release with #91, #93 and #94

- Claimed 03:44 (2026-10-24) after #96 (done fac3c6f). claude-usage weekly 48 % (guard 85 %). INBOX read to 01:15, whose
  entry gives #97 one more task: run-linux-xvfb.sh and linux_smoke pick a free private display by default.
  text brings 2682447, b8560dc, e12497b (#94's three), d25be07, and merges of main up to 1900fff; merge base 1900fff.
- 03:46 merge: conflicts in NOTES.md and PROGRESS.md (appends: both kept; #97's section moved after #94's), and in two
  code files where #91 and #94 added code at the same place: src/host/host_platform.c (host_media_status, then #94's
  text block) and src/java/dev/meliksah/browser/Browser.java (the Skin interface's video methods, then measureAdvances;
  Browser's video methods, then measureAdvances): both sides kept, braces closed between them.
- INBOX 01:15's task: scripts/xvfb-private.sh (sourced; start_private_xvfb: the first free display from :100, Xvfb's own
  lock settles races) is now the default in scripts/run-linux-xvfb.sh, tests/linux_smoke/check.sh (main display and the
  no_shm one; LINUX_DISPLAY still overrides) and scripts/drive-linux.sh (start takes one, stop releases it).
- 03:43-04:0x host suites on the merged tree, LINUX_DISPLAY unset [logs/034341-97-host-tests.log]: "suites failed 0"; layout 236/0/0, raster 116/0/0,
  browser 179/0/0, web_globals 398/0/0, mediacodec 114/0/0, media_android 41/0/0, js_frames 49/0/0, about 72/0/0,
  raster_diff 6/0/0, linux_smoke 25/0/0 on its own display :100 (out/host/linux_smoke.log: "(display :100: this run's own
  Xvfb)"; no_shm PASS on a second private one; both gone afterwards), html5lib_tokenizer 6976/0/60, wpt_fast 272/266
  (regressions 0, improved 12). My leftover Xvfb :193 stopped (Xvfb count 2 -> 1); :99 (pid 4193492, started by my
  #93 drive script yesterday) left running in case another worker still uses it.
- 04:08 Speedometer on the merged tree [logs/040832-97-speedometer-suites.log]: 20 of 20 "done true", 20 "no error".
- 04:05-04:08 layout A/B on Latin sites (tests/measure/layout_ab.sh, gcc 14.2 -O2, base 237094d = main before the text
  merge, new 9ace090, 21 first frames per process, 15 rounds x base/new/base2; load 4.1-4.7 on 2 vCPUs, other lanes):
  run 1 [logs/040519-97-layout-ab.log, verdict logs/040643-97-layout-ab-verdict.log]: layout hackernews +1.9 % (floor
  +-3.5), wikipedia +3.1 % (+-4.3) within noise, kagi +3.5 % (+-1.7) SLOWER; totals: kagi +3.1 % (+-1.9) SLOWER, the
  others within noise. run 2, kagi and hackernews [logs/040652-97-layout-ab-kagi-2.log, verdict
  logs/040758-97-layout-ab-kagi-2-verdict.log]: layout kagi +1.7 % (+-3.4), hackernews +2.2 % (+-2.9), within noise.
  Both runs pooled, 30 rounds per side [logs/040818-97-layout-ab-kagi-pooled.log]: layout hackernews +2.4 % (floor +-2.1)
  SLOWER, kagi +2.4 % (+-1.2) SLOWER; style+layout totals within noise (+2.3 % +-4.7, +0.7 % +-3.8). Reading: #94's text
  path costs about 2.4 % of layout time on Latin pages (every median was positive, +1.7 to +3.5 %); #94's own A/B on its
  branch had the same sign within wider floors (+0.8 to +1.4 %). The item's gate (within noise) is not met.
- Blocked 04:10 with the question; the merge (3034f42) and the display change (9ace090) are committed on main, suites
  green; no release built for #97.
- 05:12 (worker w-b91a6a) re-claimed after the owner's answer (2026-10-24, in the queue item): accept the +2.4 % layout
  cost on hackernews/kagi, record it in NOTES.md with the numbers, then build per browser-release (m43 APK, m44 exe,
  m45 Linux); /tmp was cleaned (1.2 GB free), builds' scratch under out/tmp-w-b91a6a. claude-usage weekly 49 % (guard
  85 %). INBOX read to 01:15 (nothing newer). The pooled verdict was only in the transcript: recomputed from
  logs/040818-97-layout-ab-kagi-pooled.log by tests/measure/layout_ab.py [logs/051237-97-layout-ab-pooled-verdict.log],
  same numbers (layout hackernews +2.4 % +-2.1, kagi +2.4 % +-1.2, SLOWER; totals within noise). Decision written:
  NOTES.md "#97 decision".
- 05:13-05:18 host suites on 1ff1fa7 (code identical to 9ace090; no tracked edit during the run), TMPDIR=out/tmp-w-b91a6a,
  LINUX_DISPLAY unset [logs/051335-97-host-tests-release.log]: "suites failed 0", exit 0; clang 22.1.8, openjdk 21.0.12.1.
  layout 236/0/0, raster 116/0/0, browser 179/0/0, web_globals 398/0/0, mediacodec 114/0/0, media_android 41/0/0,
  js_frames 49/0/0, about 72/0/0, raster_diff 6/0/0, linux_smoke 25/0/0, html5lib_tokenizer 6976/0/60 (the standing
  skips: CDATA-state starts and xmlViolation, tests/html5lib.py:14), html5lib_tree 1792/0/0, wpt_fast "passed 272 failed
  266 skipped 0 (regressions 0, improved 12)". No other skip in the log.
- 05:19 Speedometer on 1ff1fa7 [logs/051933-97-speedometer-release.log]: 20 of 20 "done true", 20 "no error". The script's
  exit status 1 is its last statement: the error-line grep for the last workload finds nothing, and under pipefail
  that pipeline exits 1 (tests/measure/speedometer-suites.sh, the final `grep -E ... | sort | ...`); not a failure.
- Layout A/B gate: decided by the owner (accepted, NOTES.md "#97 decision"). Page-load A/B: not rerun; #93 and #94
  each measured their own change, and this merge changes no code of either beyond the conflict resolution (both
  sides kept).
- m43 APK number claimed by #97 (w-b91a6a) at 05:20:39: checked free in every worktree, branch and out/; versionCode 42 (m42 used 41).
- 05:20-05:22 APK m43 (versionCode 42, 0.43.0-m43; incremental, no --clean) [logs/052039-97-build-m43.log]:
  out/browser-m43.apk 4970196 B, sha256 4d549122fe9ac95dd9be439e535f9de2b0b87bc73feefce6d7af4a1ccb8a9cf4; check.sh "checks
  passed 30 failed 0" [logs/052159-97-check-m43.log]. Download page: download-page/index.html from notes-m43.html, network
  calls False, zip member sha256 matches, OK [logs/052211-97-download-page-m43.log]; m42's page kept as
  download-page/index-m42.html (verified OK against a85618ca...). Not published; nothing ran on a phone.
- m44 exe number claimed by #97 (w-b91a6a) at 05:22:24: checked free in every worktree, branch and out/.
- 05:22-05:23 exe m44 [logs/052224-97-build-windows-m44.log]: out/browser-m44.exe 3346432 B, sha256
  edb57e417b077f6a1c94714e6f4b91044af298ee7d5aaae61ec127d270e8ddc7; check-windows.sh "checks passed 6 failed 0"
  [logs/052315-97-check-windows-m44.log]. Page: download-page/index-windows.html from notes-m44.html, network calls False,
  zip member sha256 matches, OK [logs/052320-97-download-page-m44.log]; m40's page stays as index-windows-m40.html
  (identical to the index-windows.html it replaced, by cmp). Not published; not run on Windows.
- m45 Linux number claimed by #97 (w-b91a6a) at 05:23:30: checked free in every worktree, branch and out/.
- 05:23-05:26 Linux m45 [logs/052330-97-build-linux-m45.log]: out/browser-m45-linux 2867912 B, sha256
  2f0072b1149dd34308ef9520a210cdb9af8ed0b61140bd806c27cc16b8229b6e; check-linux.sh "checks passed 9 failed 0"
  [logs/052419-97-check-linux-m45.log]; linux_smoke against it (LINUX_BINARY, its own private display from :100)
  "suite linux_smoke: passed 25 failed 0 skipped 0", text_widths 10 10 10 10 10 [logs/052419-97-smoke-m45-linux.log].
  Xvfb processes 1 before and 1 after (the old :99 only). No download page for Linux builds (as m41). Not published.
- Done 05:27. main: 663b1f6 + 1ff1fa7 (NOTES "#97 decision"), fe10892 (gates), 130cb7e (m43), 7d3a0d9 (m44), 663c834 (m45).
  Scratch out/tmp-w-b91a6a removed (5 entries: two notes drafts, now in download-page/). INBOX read to 01:15 (nothing
  newer). Nothing published: the coordinator verifies and has the peer session republish both pages.

## #98 (worker w-b91a6a): win back #94's layout cost on Latin pages

- Claimed 05:26 (2026-10-24) right after #97 (done c7de456). claude-usage weekly 49 % (guard 85 %). INBOX read to 01:15.
  Base for the gate: 237094d (main before the text merge, as #97's A/B). Work in this tree (main).
- 05:28 profile (tests/measure/profile/pc_sampler, gcc 14.2 -O2 -g style_bench, base 237094d in a detached worktree
  out/tmp-w-b91a6a/base vs 1ff1fa7-equivalent code, 3 x 300 frames per side alternating, load 0.4-0.6)
  [logs/052822-98-profile-runs.log; per function logs/052846-98-profile-hackernews.log; per line
  logs/052854-98-profile-hackernews-lines.log]. (A first attempt preloaded the sampler into `timeout` too, whose exit
  overwrote the samples: logs/052731-98-profile-runs.log; preload with `timeout env LD_PRELOAD=...`.) hackernews:
  layout_measure_text 131.6 -> 176.3 us/frame (+44.8; base's code_point_advance -13.4 folded into it: net +31). By line
  (new src/c/layout.c:909-922): the table add 56.4, decode line 36.0, the epilogue 29.1.
- Mechanism, from the disassembly (gdb disassemble layout_measure_text, both binaries): base keeps the running total in
  %xmm1 for the whole loop (decode_utf8 and is_wide are static in the TU, so gcc's IPA register allocation knows they
  leave xmm registers alone). After #94 the loop holds a call to past_table_advance, which can reach the platform
  through cache->measure (a function pointer, so every xmm register is clobbered): gcc keeps `total` at 0xc(%rsp) for the
  whole loop, a movss load, addss, movss store per Latin code point, plus `size` and `face` spilled. Not the cache probe
  (code points < 768 never reach it), not zero-width lookups, not batching: the Latin path calls none of them.
- Fix (src/c/layout.c): layout_measure_text's loop does only the table, and hands the rest of the run to a noinline
  measure_past_table at the first code point past the table, the running total carried in (same summation order).
  Disassembly after: total in %xmm0 through the loop, `addss (%rbx,%rdx,4),%xmm0`, no store; size spilled once per call.
  Guard test (not red: it pins the new hand-over mid-run) test_layout advance_cache_latin_then_past_table: "ab" + U+03B1
  U+03B2 + "cd" measures 4 x 0.5 + both Greek advances, one platform call for 2 code points. PASS on the pre-fix layout.c
  and on the fix: "suite layout: passed 237 failed 0 skipped 0" both [logs/053146-98-layout-guard-test-before.log,
  logs/053052-98-layout-guard-test.log (its "before" half failed to compile from a scratch copy: stb include path; the
  -before log is the valid run)].
- tests/measure/layout_ab.py: a log with no rows for the gate site printed "gate ... PASS" (seen at 05:32 when a
  `| head -1` SIGPIPE killed layout_ab.sh after its header; that log and verdict were deleted, never used). Now a
  missing gate site fails: an empty log -> "gate hackernews layout: FAIL", exit 1; logs/040519-97-layout-ab.log reads as
  before.
- 05:33-05:39 layout A/Bs (tests/measure/layout_ab.sh, 21 first frames per process, 15 rounds of base/new/base2, load
  0.86-1.09 on 2 vCPUs: quiet, no other lane running):
  - GATE, gcc 14.2 -O2, base 237094d (pre-#94) vs the fix [logs/053319-98-layout-ab-gate.log, verdict
    logs/053319-98-layout-ab-gate-verdict.log]: layout hackernews 1392.8 -> 1388.8 us, -0.3 % (floor +-1.2 %); wikipedia
    +0.7 % (+-2.4 %); kagi -0.0 % (+-1.2 %): all within noise. Totals within noise (+0.1, +0.7, +0.3 %). One style row
    outside its floor: hackernews style +0.8 % (floor +-0.7 %); style.c is not touched by the fix, and the control run
    below has the same row at -0.0 % (+-1.1 %).
  - control, gcc, base 237094d vs c7de456 (the #94 code, run from the worktree out/tmp-w-b91a6a/prefix)
    [logs/053604-98-layout-ab-base-vs-prefix.log, -verdict.log]: layout hackernews +1.4 % (floor +-1.1 %) SLOWER, gate
    FAIL; wikipedia +0.4 % (+-4.3 %), kagi +0.7 % (+-3.9 %) within noise. The cost reproduces on a quiet machine on
    hackernews, smaller than #97's +2.4 % under load.
  - fix vs the #94 code, gcc [logs/053444-98-layout-ab-prefix-vs-fix.log, -verdict.log]: layout hackernews -1.0 %
    (+-1.1 %), wikipedia -1.5 % (+-3.0 %), kagi -0.8 % (+-1.4 %): within noise, every median negative.
  - GATE again with clang 22.1.8 (zig cc, the compiler of the Linux and Windows builds; HOST_CC=~/tools/bin/cc)
    [logs/053803-98-layout-ab-gate-clang.log, -verdict.log]: layout hackernews +2.0 % (+-2.6 %), wikipedia +1.8 %
    (+-4.6 %), kagi +0.2 % (+-1.4 %): within noise.
- Codegen of the #94 loop under the product compilers (-O2 -S, out/tmp-w-b91a6a/clang): clang 22 x86_64 already kept
  the total in %xmm1 and spilled it only around the past_table_advance call; NDK clang aarch64 kept it in s9
  (callee-saved d8-d15 under AAPCS64). The per-letter store was gcc's. With the fix all three keep it in a register
  and spill nothing in the Latin loop. Phone: not measured.
- 05:39-05:45 host suites on c7de456 + the fix (frozen: no edits during the run) [logs/053935-98-host-tests.log]: "suites failed
  0", exit 0; clang 22.1.8, openjdk 21.0.12.1. layout 237/0/0 (+1: advance_cache_latin_then_past_table), browser 179/0/0,
  web_globals 398/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, wpt_fast "passed 272 failed
  266 skipped 0 (regressions 0, improved 12)", linux_smoke 25/0/0 with text_widths "ink runs per line: 10 10 10 10 10 (ш ж
  ω Մ, bold ш)" (Cyrillic, Greek, Armenian still measured).
- 05:45-06:12 the same tree under ASan+UBSan, gcc 14.2 [logs/053935-98-asan.log]: "suites failed 0", exit 0; layout
  237/0/0, browser 179/0/0, web_globals 398/0/0, error_log 19/0/0 (its SEGV report is the deliberate crash child,
  tests/test_error_log.c:140 test_crash_child). Skipped under SANITIZE, as always: linux_smoke, DomTest, BrowserTest,
  raster_diff.
- Decision written: NOTES.md "#98".
- 06:14 Speedometer on 17a3cb4 [logs/061238-98-speedometer.log]: 20 of 20 "done true", 20 "no error" (script exit 1: its trailing grep, as in #97).
- m46 APK number claimed by #98 (w-b91a6a) at 06:13:03: checked free in every worktree, branch and out/; versionCode 43 (m43 used 42).
- 06:13-06:15 APK m46 (versionCode 43, 0.46.0-m46; no --clean) [logs/061313-98-build-m46.log]: out/browser-m46.apk 4974292 B,
  sha256 bb0e4f2146ab8c7e44de8722bf403cf463853f89abda8d5183ffbd8184ed223b; check.sh "checks passed 30 failed 0"
  [logs/061419-98-check-m46.log]. Page: download-page/index.html from notes-m46.html, network calls False, zip member
  sha256 matches, OK [logs/061435-98-download-page-m46.log]; m43's page kept as download-page/index-m43.html (verified OK).
  Not published; nothing ran on a phone.
- m47 exe number claimed by #98 (w-b91a6a) at 06:14:46: checked free in every worktree, branch and out/.
- 06:14-06:16 exe m47 [logs/061446-98-build-windows-m47.log]: out/browser-m47.exe 3346944 B, sha256
  cb5c5194ed084a624ae13add56e3cd9b29fd54ed6e72f17ab915bcd979756d22; check-windows.sh "checks passed 6 failed 0"
  [logs/061532-98-check-windows-m47.log]. Page: download-page/index-windows.html from notes-m47.html, OK
  [logs/061542-98-download-page-m47.log]; m44's page kept as index-windows-m44.html (verified OK). Not published; not run
  on Windows.
- m48 Linux number claimed by #98 (w-b91a6a) at 06:15:52: checked free in every worktree, branch and out/.
- 06:15-06:18 Linux m48 [logs/061552-98-build-linux-m48.log]: out/browser-m48-linux 2869064 B, sha256
  9540ddc72d1c40871a2a3130bd9e4efbf38fdd605d268ed2081e6d4c82fbed8b; check-linux.sh "checks passed 9 failed 0"
  [logs/061636-98-check-linux-m48.log]; linux_smoke against it "passed 25 failed 0 skipped 0", text_widths 10 10 10 10 10
  [logs/061637-98-smoke-m48-linux.log]. Xvfb processes 1 before, 1 after. No Linux download page (as m41/m45). Not published.
- Done 06:19. main: 17a3cb4 (the fix, NOTES "#98"), 2c9cbc1 (m46), 2aac222 (m47), 8ebf302 (m48). Worktrees
  out/tmp-w-b91a6a/{base,prefix} removed (git worktree list 12 -> 10 lines) and the scratch dir with them (34 entries).
  Left on purpose: out/host-sanitized (493 MB, tests/run.sh's ASan build dir, new with this item's run; reused by the
  next sanitizer run). INBOX read to 01:15 (nothing newer). Nothing published.

## #99 (worker w-1c48ab): YouTube watch page shifted right on the phone (m46), avatar discs; Android playback stuck on the first frame

- Claimed 08:2x (2026-10-24). claude-usage weekly 51 % (guard 85 %). INBOX read to 01:15 (nothing newer). main at d50f47e.
  Evidence: reports/phone/2026-10-24/youtube-watch-m46.jpg (my reading of it: the left ~165 CSS px are blank white and the
  content there is cut, e.g. the title shows "...cial Music Video)" starting at x~165 and the topbar's right-hand items
  sit at the right edge as they should: so it looks like a white cover or a clip over x 0..165, not a translated page;
  to be checked), console-m46.txt (no YouTube errors).
- Coordinator addition (while working): the m46 ad got stuck on its first frame on the phone (Android playback stalls
  after one picture; Linux plays). Reproduce with the fake-NDK media_android test, red test, fix; about:media to show
  clock source, last advance, frames queued/rendered/dropped per decoder.
- Coordinator correction: videos DO play on the phone; only ADS stick on their first frame. First check on Linux
  whether a pre-roll ad stalls too (core: MSE ad->content switch) or not (Android-only).
- Finding 1 (evidence, Linux m48 at 412x915, m.youtube.com/?app=m&persist_app=1, drive dir /tmp/drive-w-1c48ab):
  the blank left band is YouTube's side drawer, `DIV.ytmDrawerLayoutContainerDrawerLayout` (position:fixed, white
  background, z-index 2 inside the fixed host's z-index 5), laid out at x -412, 576.8 px wide (getBoundingClientRect),
  so it covers x 0..164.8 over everything. Its rule (ytmweb CSS, fetched to /tmp/w-1c48ab/yt/ytmweb.css):
  `.ytmDrawerLayoutContainerDrawerLayout{top:0;height:100%;width:70%;position:fixed;...;z-index:2;left:-100%}`
  (width:360px only at min-width 550px portrait). Browsers: width 70% of the viewport = 288.4, at x -412: off screen.
  Ours: 576.8 = 70 % of 824 = 70 % of (412 - left). Cause: src/c/layout.c layout_deferred passes
  `containing.width - inset_left` to content_width_for, which resolves percentage widths (and margins, paddings,
  max-width) against that "available" width instead of the containing block's width.
- Finding 2 (evidence, same session): the black and white discs (topbar, "more" menus, like bar) are YouTube's touch
  feedback layers, `.ytSpecTouchFeedbackShapeFill,.ytSpecTouchFeedbackShapeStroke{will-change:opacity;opacity:0;
  border-radius:inherit;position:absolute;inset 0}` with a black (TouchResponse) or white (OverlayTouchResponse)
  background and a 1 px border. getComputedStyle(...).opacity is "0", but layout.c never emits OPACITY (layout.h:48:
  "layout.c does not emit them yet"), so an opacity-0 box paints at full alpha.
  Screens: reports/youtube/99/01-home-412.png, 02-results-412.png, 03-watch-412-before.png (m48, 412x915, private Xvfb).
- Finding 3 (evidence, not yet understood): m48 died with "malloc(): corrupted top size" on the watch page
  (Adele - Hello, paused, after googlevideo videoplayback POSTs and a doubleclick request) while I was pulling the
  DOM out through console lines of 50 KB [logs/084257-99-m48-crash-trace.log, logs/084257-99-m48-crash-console.txt].
  Next: an ASan+UBSan Linux build to catch it.
- Red [logs/084413-99-layout-red.log]: tests/test_layout.c test_positioned_percent_width + test_opacity_zero:
  "FAIL fixed_percent_width_of_viewport_with_negative_left: drawer x -400.00 width 560.00 (right edge 160.00)",
  "FAIL absolute_percent_width_of_containing_block_with_negative_left: x -50.00 width 125.00",
  "FAIL opacity_zero_absolute_paints_nothing: black rects 5", "FAIL opacity_zero_subtree_paints_nothing: red 1, gone 1,
  bold 1, abs 1, ..."; guards (shrink-to-fit room right of a negative left, link kept, opacity 0.5 paints) pass.
  "suite layout: passed 240 failed 4 skipped 0".
- Fix 1 (src/c/layout.c content_width_for): percentages of `containing`, shrink-to-fit limited by `available`; only
  layout_deferred passes two different values. Fix 2 (layout.c PaintSegment.transparent, PaintWriter.transparent/
  dropped, paint_op/paint_own/paint_segment): an opacity-0 stacking context's drawing ops are dropped in
  paint_reorder; LINK, CLIP and LAYER ops kept; item count adjusted. Hit testing is its own pass: still tappable.
- Finding 4 (found writing fix 2, red [logs/084602-99-layout-video-red.log]): layout.c op_size did not know VIDEO
  (36 bytes, sized as an 8-byte marker) and shift_items did not move it: a <video> with a frame inside a
  position:relative box with top:10px stayed put, and the text after it did not move either (the walk desynced):
  "FAIL video_moves_with_relative_offset: video y 8.00 (unshifted 8.00), after y 163.20 (unshifted 163.20)".
  Fix: op_size VIDEO = 36, shift_items moves it. Green: "suite layout: passed 245 failed 0 skipped 0"
  [logs/084619-99-layout-green.log] (zig cc, -O1).
- Fixture: tests/fixtures/sites/youtube-watch-412.html (1.3 MB): the watch page's DOM as the ASan Linux build held it
  after YouTube's scripts ran (fresh profile, no account; DOM posted by fetch() to a localhost sink, scripts removed),
  its c3 and player stylesheets inlined (tools in /tmp/w-1c48ab/tools/make_fixture.py). test_youtube_watch_fixture at
  412 px against the pre-fix layout.c [logs/085357-99-layout-fixture-pre.log]: "FAIL youtube_watch_drawer_off_screen:
  drawer node 1670 drawn 1 at x -412.0 width 576.8 (right edge 164.8)" (the phone's 165 px) and "FAIL
  youtube_watch_touch_feedback_not_painted: 74 touch feedback layers, 70 rects painted over their boxes"; with the fixes
  "suite layout: passed 247 failed 0 skipped 0" [logs/085219-99-layout-fixture-fix.log].
- After (ASan Linux build with the fixes, 412x915): /tmp/w-1c48ab/asan-watch.png: logo, search and menu icons drawn, no
  discs, no blank band. Finding 3 did not reproduce under ASan (same page, the same 50 KB console slices, a 625 KB
  fetch() POST): no report. Note: my slices stalled because the console sits at its 200 000-byte cap, so the drive
  script saw no growth; the m48 crash came while the page sat between my calls (cause unknown).
- Commits on branch yt99 (worktree out/tmp-w-1c48ab/wt), each with the layout suite green: 2150c36 (finding 1),
  then finding 2, then finding 4 + fixture (pending the full gate). Full host suites on the tip running in the
  worktree.
- Media on Linux (ASan build, 412x915, host suites running beside it): watch?v=YQHsXMglC9A, tap on the player: a 6 s
  pre-roll ad (duration 6.061) played (t 0 -> 2.84 -> end) and the same <video> went on to the content (duration
  366.861, t 0.09 -> 3.60; getVideoPlaybackQuality 238 frames, 15 dropped under ASan and load). So the ad -> content
  switch in the core plays on Linux: the ad stall is on the Android side (MediaCodec/AAudio/TextureView), not
  MediaSource in the core. Kids song (tVlcKp3bWH8): no pre-roll, content played.
- Reading of the phone's about:media (inference, mine): platform "pictures let go unrendered 744" against the content
  decoder's 788 outputs, of which the core counted 582 shown and 206 dropped. If every "shown" picture had been
  rendered, unrendered would be about 206. The ~538 more are pictures the core handed to video_frame that the
  platform let go with render=false (media_android.c android_media_video_frame: render = viewed || !waiting, where
  viewed is MainActivity's Video.viewed, true only while the shown display list has a VIDEO item for that surface
  and its TextureView is attached). One picture rendered, then nothing while viewed is false = "stuck on the first
  frame". Not proven: no device here.
- Media diagnostics (main tree, uncommitted): media_player.c counts per player the longest gap between ticks while the
  clock runs, the times the sink ran dry (all written audio heard while more was due), superseded frames (passed over
  because a newer one was due by the tick), and per resource when the clock last moved; browser.c counts the core
  thread's longest browser_run and runs over 100 ms; about:media shows them. media_android.c's status line now
  splits "let go unrendered" into no view / passed over / over the hold limit / flushed, counts rendered pictures, and
  shows each open sink's real AAudio buffer (frames, ms), capacity and AAudioStream_getXRunCount.
- Linux dev99 (zig cc -O2, main tree with these counters; host suites running in the yt99 worktree beside it, load
  1.7-2.4 on 2 vCPUs), m.youtube.com/watch?v=YQHsXMglC9A, tap to play, sampled every 5 s:
  * the 6 s pre-roll ad sat at readyState 0, t 0.00 for ~15 s; its four media requests (SABR POSTs to rr3/rr5
    googlevideo, rn=2/3 and 5/6 with fallback_count=1) ended "IOException: Canceled" (the page aborted them), then
    YouTube went on to the content. Under ASan at 08:5x the same ad played after ~6 s. So on Linux an ad can stall
    at HAVE_NOTHING (its fetches are cut by the page); the phone's ad stalled after one picture: different stage.
  * content 0 -> 59.92 s, getVideoPlaybackQuality 1437 frames, 0 dropped; then buffered stayed 0-60.00, readyState 2,
    nothing in flight (about:fetch), and YouTube showed "Something went wrong. Refresh or try again later." and
    emptied the element. Not investigated yet (the owner did not report it on the phone).
  * about:media: core thread "longest run 904 ms; 25 runs over 100 ms" over ~1.5 min of YouTube (loaded VM). The
    phone's AAudio sink asks for 0.5 s of buffer (media_android.c open_stream): any core run longer than what the
    sink holds starves it, and with the audio clock the picture stops with it. Phone: not measured.
  * Subscribe button drawn as a solid pink bar (YouTube's Lottie "subscribe" animation SVG drawn statically; same
    pink bar on the owner's screenshot). Not fixed.
  Screens: /tmp/w-1c48ab/about-media-1.png, about-media-2.png, yt-after-stall.png, about-fetch.png.
- 08:55-09:17 host suites on the yt99 tip (worktree, frozen: commits 1-2 + finding 4 + fixture, uncommitted there)
  [logs/085509-99-host-tests.log]: "suites failed 0", exit 0; clang 22.1.8; layout 247/0/0, browser 179/0/0, web_globals
  398/0/0, media 88/0/0, media_android 41/0/0, about 72/0/0, raster 116/0/0, html5lib_tokenizer 6976/0/60 (standing
  skips), html5lib_tree 1792/0/0, wpt_fast "passed 272 failed 266 skipped 0 (regressions 0, improved 12)". ASan+UBSan
  run on the same tree started 09:19 [logs/091933-99-asan.log].
- Finding 5 (red, the owner's "video and audio lag at the same time"; coordinator's hypothesis): the phone's sink
  held only what AAudio's buffer held (blocking writes, 0.5 s asked for), filled by the core thread, which also runs
  page script (Linux: runs up to 904 ms on YouTube). tests/test_media_android.c stall_cases against the pre-#99
  media_android.c [logs/091852-99-media-android-red.log]: "FAIL a 1 s core stall: the device plays on from the ring,
  the clock moves: taken 24000, position 0 -> 24000 after 1 s" (the device ran dry halfway; the clock and so the
  picture stopped). Fix: an AAudio data callback pulls from a 4 s PCM ring the core fills (SPSC, atomics, no locks
  in the callback); the clock counts only ring frames as held in the device (silence after them is not); volume
  applied in the callback through a new optional seam call Platform.audio_volume (else a mute would wait 4 s);
  streams stopped before close. Green: "suite media_android: passed 45 failed 0 skipped 0"
  [logs/091901-99-media-android-green.log], gcc ASan+UBSan the same [logs/091921-99-media-android-asan.log].
  Phone: not run (no device); what to read on the phone is in about:media's platform line ("ring N of 4000 ms, ran
  short N times; AAudio buffer N ms, xruns N").
- Finding 6 (the pink bar over Subscribe, also on the owner's screenshot): YouTube's Lottie animation SVG keeps a pink
  (rgb(255,39,145)) layer under mask="url(#__lottie_element_48_1)" whose content is a <use> of a group holding only a
  display:none group: in browsers the layer is invisible (an empty mask), ours drew it (no mask support). Red
  [logs/092254-99-layout-mask-red.log]: "FAIL svg_empty_mask_hides: pink paths 1, green 1". Fix (layout.c
  svg_mask_hides/svg_draws_something): a mask whose content draws nothing hides what it masks; masks with content
  still draw unmasked (as before). Green: "suite layout: passed 249 failed 0 skipped 0" [logs/092329-99-layout-mask-green.log].
- Refinement of finding 2 (risk I saw, no report): pages fade content in with "opacity:0; animation: x forwards";
  animations do not run here, so hiding opacity-0 boxes would hide such content for good. style.c now records
  animation / animation-name other than none (ComputedStyle.animated; CSS.supports still says no for them) and an
  animated opacity-0 box is painted. Test opacity_zero_with_animation_still_paints; layout 250/0/0, css 29/0/0,
  style 86/0/0 [logs/092620-99-layout-animated.log, logs/092709-99-css-style.log].
- Finding 7 (red [logs/092934-99-layout-transform-red.log]): after the drawer fix a 12 px grey square sat at the top left of every m.youtube.com page:
  the drawer's hidden button (position:fixed; top:0; left:0) inside the drawer, which has transform:
  translateX(0px). A transform makes the box the containing block for fixed descendants too (CSS Transforms 1, 2);
  ours used the viewport. "FAIL fixed_child_of_transformed_box_sits_in_it: button at 0.0,5.0", "FAIL
  absolute_child_of_transformed_box_sits_in_it: box at 0.0,0.0". Fix: ComputedStyle.transformed (any transform but
  none), layout_block pushes a positioned box for it and sets Layout.fixed_containing; a fixed box held by one is laid
  out and painted as an absolute one in it (no LAYER_FIXED). Green: layout 253/0/0, css 29/0/0, style 86/0/0
  [logs/093012-99-layout-transform-green.log].
- 09:33-09:41 a false alarm, recorded so nobody repeats it: the first screenshots of out/browser-dev99b-linux (all fixes)
  had no icons, and a bisect build without the transform change (dev99c) had them. A later screenshot of dev99b had all
  icons and the channel avatars too: YouTube draws its icons a few seconds after the load, and 4 s was too early. The
  probe on the serialized DOM (/tmp/w-1c48ab/probe/count_paths.c) showed the same PATH items with and without the
  change. Screenshots from here wait 15 s or more. reports/youtube/99/05-results-412-after.png is the later one.
- tests/test_media_element.c: volume_cases (a platform with audio_volume is told 0 when muted, 0.5 after
  volume = 0.5, and not again without a change) and about_media_shows_the_pace (the core-thread line, "clock ...
  moved N ms ago", the tick gap, "audio ran dry", "superseded"): "suite media_element: passed 38 failed 0 skipped 0"
  [logs/094425-99-media-element.log].
- Screens: reports/youtube/99/watch-412-before-after.png (m48 on the left, out/browser-dev99b-linux with every fix on
  the right, both 412x915, the same watch page), 06-watch-412-after.png, 05-results-412-after.png. Notes pages:
  download-page/notes-m49.html (APK), notes-m50.html (exe).
- 09:58 ASan+UBSan on the yt99 tip [logs/091933-99-asan.log]: "suites failed 0", exit 0; gcc 14.2; layout 247/0/0,
  browser 179/0/0, web_globals 398/0/0, media_android 41/0/0, media_element 33/0/0, about 72/0/0; skipped under SANITIZE:
  linux_smoke, DomTest, BrowserTest, raster_diff (standing); error_log's SEGV report is its deliberate crash child.
- 09:59 yt99: 7071ed7 (finding 4 + fixture). main fast-forwarded d50f47e -> 7071ed7 (2150c36, 98b0f81, 7071ed7). The
  later work (animation refinement, findings 6-7, media) stays uncommitted in main until its own gate.
- 09:59 final gates launched on the frozen worktree (main 1a20221 + every later change copied in): host suites
  [logs/095934-99-host-tests-final.log], ASan+UBSan [logs/095947-99-asan-final.log]. Load 4-6.6 on 2 vCPUs (other
  lanes: compat c100, wcaret, wmedia #101). Commit split prepared in /tmp/w-1c48ab/split (A animation, B mask, C
  transform, D media) with tools/pick_hunks.py and tools/test_state2.py. Usage 55 % at 10:00.
- 09:59-10:50 first final host run [logs/095934-99-host-tests-final.log + logs/104012-99-host-tests-final-tail.log]:
  the C suites all passed (layout 253/0/0, media_android 45/0/0, media_element 38/0/0, browser 179/0/0, web_globals
  398/0/0, about 72/0/0, html5lib 6976/0/60 and 1792/0/0); run.sh's own 2400 s timeout cut it after "about" (load
  5-6.6: three other lanes' run.sh at the same time, wcaret/viz/wmedia), the rest ran from a copy of its tail:
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0, kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 25/0/0,
  wpt_fast "passed 271 failed 267 skipped 0 (regressions 2, improved 12)":
  * /css/css-conditional/js/CSS-supports-CSSStyleDeclaration.html 1495 -> 1492: mine. CSSStyleDeclaration knew
    "animation" while CSS.supports said no. Fix: css.c property_lookup with an end; the sheet parser knows
    animation and animation-name, css_property_lookup (script's view) stops before them, js_web.c back as it was.
    Rerun [logs/105255-99-wpt-two.log]: passes. css 29/0/0, style 86/0/0, layout 253/0/0, web_globals 398/0/0
    [logs/105530-99-css-lookup-suites.log].
  * /url/failure.html 249 -> 0 subtests: load, not the change: with --timeout 30000 it ran 59 s and passed 249
    subtests, as expected [logs/105408-99-wpt-url-long.log] (the default limit is 4 s; load 5.5).
  The first final ASan run was stopped at 11:00 (its tree was out of date and it was going to hit its timeout).
- 11:01 gates again on the frozen final tree (wt == main's working tree for src/ and tests/): host
  [logs/110125-99-host-tests-final2.log], ASan [logs/110127-99-asan-final2.log], 7200 s limits.
- 11:33 INBOX read to 11:16 (redroid stays stopped when idle; at most 2 workers; split long runs). Coordinator: #101
  built m51 (Windows exe with media, branch wmedia). For #99: the APK as m49, NO exe. m50: reserved by #99, never
  built. Linux: the next free number after m51 (m52 if still free when built). Main moved to 34bb08c (JOB-RULES,
  INBOX only): yt99b gets rebased onto it before main is fast-forwarded.
- 11:01-11:41 final host gate on the frozen tree [logs/110125-99-host-tests-final2.log]: "suites failed 0", exit 0; clang
  22.1.8, openjdk 21.0.12.1; layout 253/0/0, css 29/0/0, style 86/0/0, media 88/0/0, mediacodec 114/0/0, media_android
  45/0/0, js_seam 43/0/0, web_globals 398/0/0, browser 179/0/0, media_element 38/0/0, about 72/0/0, raster 116/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, ShellTest 14/0/0, DomTest 17/0/0,
  BrowserTest 17/0/0, wpt_fast "passed 272 failed 266 skipped 0 (regressions 0, improved 12)", kagi_stream 2/0/0,
  raster_diff 6/0/0, linux_smoke 25/0/0.
- 11:01-11:53 final ASan+UBSan gate [logs/110127-99-asan-final2.log]: "suites failed 0", exit 0; gcc 14.2; layout 253/0/0,
  media_android 45/0/0, media_element 38/0/0, browser 179/0/0, web_globals 398/0/0, about 72/0/0; skipped under SANITIZE:
  linux_smoke, DomTest, BrowserTest, raster_diff (standing); error_log's SEGV report is its crash child.
- Commits (yt99b, rebased onto 34bb08c, each intermediate state with its suites; the gate on the last): 4b4531c
  (animated opacity-0 paints; css/style/layout [logs/110201-99-commit-A.log]), cda6274 (empty SVG mask, finding 6;
  [logs/110715-99-commit-B.log]), ec0fddb (transform containing block, finding 7; [logs/110820-99-commit-C.log]), 18ab2c6
  (media: AAudio ring, audio_volume, about:media pace; finding 5). main fast-forwarded 34bb08c -> 18ab2c6.
- m49 APK number claimed by #99 (w-1c48ab) at 11:55:12: checked free in every worktree, branch and out/; versionCode 44 (m46 used 43). m50 reserved by #99, never built (coordinator).
- m52 Linux number claimed by #99 (w-1c48ab) at 11:58:19: checked free in every worktree, branch and out/ (m51 is #101's exe).
- 11:54-11:57 Speedometer on 18ab2c6 [logs/115451-99-speedometer.log]: 20 of 20 "done true", 20 "no error" (script exit 1: its
  trailing grep, as in #97/#98). A first try from the worktree had no Speedometer files there (untracked in main) and was
  stopped.
- 11:55-11:57 APK m49 (versionCode 44, 0.49.0-m49; no --clean) [logs/115519-99-build-m49.log]: out/browser-m49.apk 4974292 B,
  sha256 93d8d7bc9ecf1d19ef57fe59d8a31153dc9abb9d25423c48d9334cd057abcd52. check.sh first "checks passed 28 failed 2": the media-imports check still expected AAudioStream_write
  and getFramesWritten, which the callback sink no longer calls; it now expects setDataCallback, requestStop,
  getXRunCount and getBufferSizeInFrames (all API 26) [logs/115740-99-check-m49.log is the first run]: then "checks
  passed 30 failed 0" [logs/115759-99-check-m49.log]. Page: download-page/index.html from notes-m49.html, network
  calls False, zip member sha256 matches, OK; m46's page kept as download-page/index-m46.html (verified OK)
  [logs/115807-99-download-page-m49.log]. Not published; nothing ran on a phone. No exe (coordinator).
- 11:58-11:59 Linux m52 [logs/115819-99-build-linux-m52.log]: out/browser-m52-linux 2870824 B, sha256 aea3dcdd211af15ef38d59c817a42f4fa91e9e6d1850e4dfa58e94adfa5aec90; check-linux.sh
  "checks passed 9 failed 0" [logs/115924-99-check-linux-m52.log]; linux_smoke against it "passed 25 failed 0 skipped 0",
  text_widths 10 10 10 10 10 [logs/115929-99-smoke-m52-linux.log]. Xvfb: the one left after is wmedia's (:101), not mine.
- 12:00 layout A/B (clang 22.1.8, base out/tmp-w-1c48ab/base = d50f47e, new = 18ab2c6) [logs/120051-99-layout-ab.log].
- 12:00-12:02 layout A/B (tests/measure/layout_ab.sh, clang 22.1.8 -O2, base d50f47e vs 18ab2c6, 21 first frames per
  process, 15 rounds of base/new/base2; load 3.5-3.9 on 2 vCPUs, other lanes running) [logs/120051-99-layout-ab.log,
  verdict logs/120252-99-layout-ab-verdict.log]: layout hackernews -1.7 % (floor +-2.0 %), wikipedia +2.4 % (+-3.8 %), kagi -1.5 % (+-1.0 %; the script
  calls it within noise because it flags only slower; no "faster" is claimed); totals +-1.5/+2.2/+0.2 % within floors
  of 10.8/4.5/6.0 %. "gate hackernews layout: PASS". Page-load A/B (load_bench.sh) not run: the load path gained two
  clock reads per browser_run (BrowserCounters.run_longest_ms) and nothing else; its cost is not measured.
- Done 12:1x. main: 2150c36, 98b0f81, 7071ed7 (layout findings 1, 2, 4 + fixture), 1a20221 (PROGRESS), 4b4531c, cda6274,
  ec0fddb (animated opacity-0, finding 6, finding 7), 18ab2c6 (finding 5 + about:media), 685fb65 (m49 APK), 4783022
  (m52 Linux + logs + screens); NOTES "#99". Worktrees out/tmp-w-1c48ab/{wt,wt2,base} removed (git worktree list 15 ->
  12; the others are other lanes'), branches yt99/yt99b deleted (merged), scratch removed (/tmp/w-1c48ab with the
  fixture and probe tools, the drive dirs, out/tmp-w-1c48ab, out/browser-{dev99,dev99b,asan99}-linux). Left on
  purpose: out/host-sanitized is main's own (untouched), out/linux/obj-* compiler caches. INBOX read to 11:16 (nothing
  newer). Nothing published; nothing ran on a phone; redroid not used.

## #108: video pictures released off the core thread (worker w-e3bf35, branch vthread, 2026-10-24)
- Start 12:15. Usage guard: weekly all-models 65 % (< 85 %). Branch vthread = main 0fdf6c6 (phase 0: nothing to merge).
  INBOX read to 2026-10-24 11:16 (redroid stays stopped; this item uses no device).
- 12:40 Design written and committed (NOTES.md "#108", d8df4f3): one media thread per process runs the whole tick under
  a media lock; the core holds the lock only inside media code; Platform.media_threaded opts in (inline otherwise, for
  the virtual-clock tests); DOM-facing effects mirrored or deferred to the core; platform calls serialised by the lock.
  Next: red test in tests/test_media_element.c (threaded host, real clock, 1 s busy loop), then the core change.
- 12:55 Coordinator (message, on d8df4f3): boundary right; add (1) core-thread hold times of the media lock per kind
  (append, remove, seek flush, page end), longest and p99, on YouTube and an MSE fixture with large appends, the
  longest in about:media beside the media thread's longest pass; (2) if an append holds it longer than a frame,
  demux outside the lock and publish under it; red test: a 30 MB append on the core thread does not delay a due
  picture past the stated bound; (3) NOTES: what #101 (wmedia) must change for media_thread_begin/end.
- 12:45-13:43 Core change written (uncommitted yet): src/c/media_player.c MediaRuntime (lock, media thread, page list,
  core-thread hold stats per kind), media_enter/media_leave on every entry point, one locking trampoline for the
  natives, run_page drains tasks with the lock let go around page script, tick_players/media_pass, mirrored attributes,
  drawing deferred to the core (drawing_changed/drawing_sync), malloc'd task queue, tick_busy; platform.h
  media_threaded + media_thread_begin/end + the threads contract; js_seam.c media_process_end; about:media lines
  (media thread, holds per kind, late frames, picture gap). Host: media_threaded, pictures recorded (pts stamped by
  media_fake into the last pixel), longest core run window.
- Found while measuring the coordinator's 30 MB append: media.c track_buffer_mark walked every staged frame for every
  frame appended (quadratic): 30 MB = 90 000 frames took 7.1-7.5 s. Staged frames in dts order are now searched like
  merged ones: 84-121 ms. And the append/removal work now runs with the media lock let go (buffer_work_begin/end).
- 13:43 RED (tests from this tree, core at b872038 + a js_tab_media_runtime stub) [logs/124355-108-red-media-element.log]:
  "passed 46 failed 6": stall_pictures_keep_coming / stall_longest_picture_gap / stall_av_sync_within_bound ("stalled
  999 ms: ... media thread 0 pictures, longest gap 799 ms"), threaded_huge_append_keeps_pictures ("30001884 bytes
  appended in 7131 ms; pictures in that span 1, longest gap 7130 ms"), about_media_threaded, about_media_shows_the_pace.
- 13:42 GREEN on this tree (-O1, zig cc) [logs/124239-108-media-element-new.log]: "suite media_element: passed 52
  failed 0 skipped 0"; stall: inline 0 pictures (gap 799 ms) vs media thread 20 pictures, longest gap 42 ms, worst A/V
  1 ms over 20; 30 MB append 83 ms, 2 pictures in its span, gap 42 ms, append hold longest 9.7 ms.
- Seen, pre-existing (same on b872038): an MSE codec switch (h264-frag then changeType vp8 + vp8.webm at
  timestampOffset 2.083) never plays past 2.083 s inline or threaded; not this item's. Investigating next.
- 12:55-12:57 Found by running the Linux build: with the media thread, the events it queued reached the page only when
  something else ran the tab (browser_run runs a tab's timers and media only at timer_due). Red: test_media_element
  threaded_events_reach_the_page_on_time "0 timeupdates, spread 0 ms" [logs/125618-108-red-events-on-time.log]; fix:
  js_process_media_due (the media thread's wake marks every tab due once; browser.c); green 61/0/0
  [logs/125714-108-media-element-new.log].
- TSan (gcc 14.2 -fsanitize=thread, setarch -R: TSan cannot map memory with this kernel's ASLR) on media_element:
  0 ThreadSanitizer reports; one timing check (30 MB append bound) fails under TSan's slowdown, so timing bounds are
  not checked in sanitized builds (said in the test) [logs/124918-108-tsan-media-element.log].
- NDK clang -fsyntax-only -Werror of jni_browser.c, media_android.c, media_player.c, js_seam.c, browser_about.c for
  aarch64 and x86_64 API 26: 10 of 10 clean [logs/125408-108-ndk-compile.log].
- 13:02 Linux A/B under a scripted stall (/tmp tools stall_ab.sh: tests/linux_smoke/site/media.html, looping 24 fps
  H.264+AAC, a console line holding the core thread 1 s; paints per second over the console call, ~1.25 s of which 1 s
  stalled; rounds A B A2 x5, 3 stalls each; host load 2.3-2.9 with the core gate compiling)
  [logs/125949-108-linux-stall-ab.log, -verdict.log]: A = m52 (pre-#108) median 9.6 (min 6.3), B = media thread
  26.5 (min 25.2), A2 9.6; A/A floor -0.0 [-2.6, 2.2]; B - A +16.8 [15.4, 18.5]: more pictures during a stall,
  outside the floor. Phone: not measured.
- 13:16 YouTube on Linux (media thread build, m.youtube.com watch page, AV1 + Opus over MSE, ~2 min, tapped to play)
  [logs/131616-108-youtube-about-media.log]: core thread longest run 836 ms, 16 runs over 100 ms; the element: 1469
  decoded, 1466 shown, 0 dropped (0 superseded, 0 late), longest gap between pictures 50 ms, between ticks 40 ms,
  audio ran dry 0 times; media thread 31325 passes, longest pass 23.9 ms; core holds of the media lock: append 624,
  longest 6.2 ms, p99 4.5 ms; other 54488, longest 4.7 ms, p99 0.0 ms.
- 12:58-13:58 Gate for the core commit on the frozen copy (out/tmp-w-e3bf35/frozen-core: HEAD + the core files, no
  skin opt-ins; clang 22.1.8 zig cc, gcc 14.2.0 for ASan/TSan, openjdk 21.0.12.1; load 2-4 with the Linux A/B and a
  YouTube session beside it): tests/run.sh "suites failed 0", wpt_fast "passed 272 failed 266 skipped 0 (regressions
  0, improved 12)", layout 253/0/0, media 88/0/0, media_android 45/0/0, windows_compile 42/0/0, macos_compile 39/0/0,
  linux_smoke inline (no skin opts in yet) [logs/125825-108-core-host-suites.log]; ASan+UBSan "suites failed 0"
  (standing skips: linux_smoke, DomTest, BrowserTest, raster_diff) [logs/131926-108-core-asan.log]; TSan
  [logs/134723-108-core-tsan.log]: 0 ThreadSanitizer reports, media_element 60/0/0 (the 30 MB timing bound is not
  checked when sanitized), about 72/0/0, browser: SEGV after 82 passes inside host_platform.c http_main's sscanf of
  the status line: the host HTTP client's receive buffer is not NUL-terminated and glibc's vsscanf reads to a NUL
  (pre-existing harness bug, not the media thread; fixed in its own commit next).
- 13:52-14:20 Harness fix (src/host/host_platform.c): receive_more keeps a NUL after the received bytes (glibc's
  sscanf reads its input to a NUL; under TSan test_browser died in http_main after 82 passes,
  logs/134723-108-core-tsan.log). With it, TSan browser runs 179/0/0 but reports 14 data races, all on
  host->counters.posts++ from the HTTP threads and the run loop (harness statistics, not product code; e.g.
  host_platform.c:327 vs :1093) [logs/135151-108-harness-gate.log: plain browser 179/0/0, media_element 61/0/0, about
  72/0/0; ASan the same with media_element 60/0/0; TSan media_element 60/0/0 and about 72/0/0 with 0 reports]. posts is
  now added to atomically; rerun under way.
- 14:04-14:17 Rerun with posts atomic [logs/140453-108-harness-gate2.log]: plain browser 179/0/0, media_element
  61/0/0, about 72/0/0; ASan browser 179/0/0, media_element 60/0/0, about 72/0/0; TSan browser 179/0/0 with 1 report,
  pre-existing and not media: browser.c:103 post() writes a counter under the inbox lock while test_browser.c:823
  counters_of reads browser_counters (browser.c:1618) unlocked; TSan about 72/0/0, 0 reports; TSan media_element
  59/1: threaded_pause_play (timing: under TSan the video had reached its end, and play() restarting from there took
  longer than the fixed 400 ms). The check now plays from 0.2 s and waits for progress: plain 61/0/0, TSan 60/0/0 twice
  with 0 reports [logs/141452-108-tsan-media-element-2.log], ASan 60/0/0 [logs/141633-108-asan-media-element-2.log].
- 14:18-14:26 Gate for the skins commit (jni_browser.c phone: media_threaded + the media thread attached to the JVM at
  its start; media_android.h and Browser.java thread notes; linux_media.c media_threaded; linux_platform.c note;
  win32_platform.c media_threaded): linux_smoke on its own -O2 build, Linux media now threaded, "passed 25 failed 0
  skipped 0" (H.264+AAC, VP9+Opus, AV1, ALSA null device, the input cases) [logs/141857-108-skins-linux-smoke.log];
  the Linux skin under ASan+UBSan (gcc 14.2) linux_smoke 25/0/0, 0 sanitizer reports in the kept traces
  [logs/142431-108-skins-linux-smoke-asan.log]; windows_compile 42/0/0 [logs/142520-108-skins-windows-compile.log];
  NDK clang -fsyntax-only -Werror aarch64 + x86_64 API 26: 12 of 12 [logs/142544-108-skins-ndk-compile.log]; javac
  of src/java against android-36: clean [logs/*-108-skins-javac.log]. Not run on a phone or on Windows.
## #102: double, misplaced text caret in search boxes on Windows (worker w-e3bf35, branch wcaret, 2026-10-24)
- Start 09:36. Usage guard: weekly all-models 53 % (< 85 %). Branch wcaret = main d50f47e (phase 0 sync: nothing to merge).
  INBOX read to 2026-10-24 01:15 (nothing on the caret yet; no screenshot from the owner).
- 09:40 Read (facts, file:line): BOTH raster skins draw a second caret for the page's focused field on top of the core's:
  src/win32/win32_main.c:775-793 build_field_caret (called from paint, :810) and its copy src/linux/linux_main.c:831-849
  (called :866). The skin's caret sits at box_x + 3 + width of the field's text in the regular face at a size guessed
  from the box (0.6 x box height, clamped 10..20 px), y = box_top + 0.2 x height; the core's (src/c/layout.c:1949-1951,
  draw_control) at box_x + CONTROL_PADDING (5) + the text measured at the control font (font-size x 0.8333). Added in
  #68 (0cee71c, comment "the page draws the value, the skin the caret"); the core has drawn its own since m5 (bf6c61e).
  Android hides its mirror EditText's cursor (MainActivity.java:1276), so the phone has one caret.
- 09:41 Core finding, red: draw_control puts the caret at top + CONTROL_PADDING (layout.c:1950), but add_control centers
  the text line in a box taller than the line (layout.c:2161-2166, CSS height set). tests/test_layout.c
  control_caret_on_text_line_in_tall_box (input height:44px, font 16px): "FAIL ... caret y 5.00 height 16.00, text line
  top 14.00", suite layout 237/1/0 [logs/094148-102-red-layout.log].
- 09:43-09:55 Live reproduction on the Linux build of the unchanged branch (out/browser-wcaret-before-linux, sha256
  3ef7db31..., [logs/093955-102-build-linux-before.log]), private Xvfb :100 via scripts/drive-linux.sh
  (DRIVE=/tmp/drive-w-e3bf35), 1100x800, scale 1, honest UA "Mozilla/5.0 (X11; Linux x86_64) Browser/wcaret-before":
  - DuckDuckGo home: click the <textarea name=q>, type "weather": TWO carets, the core's right after the text and a
    thinner one ~7 px to its right (reports/caret/ddg-before-typed.png, -zoom4.png).
  - DuckDuckGo, then a click on the URL bar + End: the URL bar's caret AND the page field's caret and focus ring
    (document.activeElement still the TEXTAREA: the click posted no blur) (reports/caret/ddg-before-urlbar*.png).
  - Google (served its basic page to this UA): a click at the box's middle hit DIV.ds, not the <input>
    (document.elementFromPoint(200,213) = DIV.ds: separate hit-test finding); focused from the console instead, typed
    "weather": TWO carets, the skin's ~10 px right of the core's (reports/caret/google-before-typed*.png).
  - Bing: the textarea is laid out at page y 980 under a full-page SVG, the click did not focus it; the core thread
    then ran at 100 % for minutes with console and commands unanswered (SIGTERM not enough, KILLed) - separate
    finding, stack in logs/094747-102-bing-hang-gdb.log (stripped; symbolizing). Not usable for the caret.
  - kagi.com: no text field without a login (reports/caret/kagi-before-loaded.png). www.wikipedia.org: HTTP 403
    "Please respect our robot policy" for this UA (reports/caret/wikipedia-before-loaded.png). Not usable.
- 09:53 Red tests in the tree (fix-findings phase 2.1):
  - F3 core, tests/test_layout.c control_caret_on_text_line_in_tall_box: red 237/1/0 [logs/094148-102-red-layout.log].
  - F1 skins' second caret + F3 seen end to end + F2 URL click: tests/linux_smoke (input.html gains #search, a
    400x44 field with a 16 px font; tests/linux_smoke/caret_stats.py counts caret bars) against the unchanged binary:
    "passed 25 failed 3 skipped 0" [logs/095311-102-red-smoke-before.log]:
    "input_caret_one: FAIL (want 1 caret in the field, got: carets 2 at 80-80/249-264 105-105/253-278 ink_right 79" -
    the core's bar right after the ink but 5 px under the box top (text line starts 14 px under it), the skin's 25 px to
    the right; "input_caret_url_blur: FAIL (no blur after the URL click (title=Searched weather); field: carets 1".
    Screens: reports/caret/smoke-before-{search44,urlclick}*.png.
- 09:53 F3 fix: src/c/layout.c draw_control, caret_top = baseline - font_size x ASCENT (+ line) instead of top +
  CONTROL_PADDING (identical whenever the box is not taller than its line). test_layout 238/0/0
  [logs/095320-102-green-layout.log].
- 09:58 F1 fix (both skins): build_field_caret deleted (src/linux/linux_main.c, src/win32/win32_main.c) with its call in
  paint; ShownField.box commented "never a caret" (linux_skin.h, win32_skin.h). F2 fix (both skins): on_click's URL
  hit calls leave_field before focus_url, as the Ctrl+L path already did.
- 09:56-10:03 All three fixes: out/browser-wcaret-after-linux (sha256 d0d7ec5e..., [logs/095523-102-build-linux-after.log]);
  linux_smoke "passed 28 failed 0 skipped 0" [logs/095646-102-smoke-after.log]: "input_caret_one: PASS (carets 1 at
  80-80/258-273 ink_right 79)", "input_caret_place: PASS (top 258 (box 244), left 80 after ink at 79)",
  "input_caret_url_blur: PASS (blurred, carets 0 ...)". Screens reports/caret/smoke-after-{search44,urlclick}*.png.
- 10:03-10:05 Live, fixed binary (same private display, same honest UA): DuckDuckGo "weather" -> one caret right after
  the ink ("carets 1 at 364-365/119-134 ink_right 363"); URL bar click + End -> the page field blurred
  (activeElement BODY), "carets 0" in it, only the URL bar's caret (reports/caret/ddg-after-*.png). Google (focused
  from the console, the click still hits DIV.ds) -> "carets 1 at 72-72/278-295 ink_right 71" against before's "carets 2
  at 72-72/277-294 82-82/278-295" (reports/caret/google-after-typed*.png).
- 10:01 Display scaling (hypothesis b), smoke page #search on a private Xvfb with Xft.dpi 120 / 144 (-noreset, or the
  property dies with the last client) [logs/100100-102-scaled-caret.log, 100 %: logs/095918-102-scaled-caret.log]:
  before: 2 carets at every scale, the skin's 25 / 31 / 37 device px right of the core's at 100 / 125 / 150 %;
  after: 1 caret at ink_right + 1 at every scale, top 14 CSS px under the box (17.5 / 21 device px). Scaling is not a
  cause of its own on Linux; it magnifies the skin's offset. Screens reports/caret/scaled-{before,after}-{120,144}*.png.
- 10:02-10:06 Commits sliced per finding from the final files (/tmp/w-e3bf35/final; tree written per state). Gate for
  F1 on the frozen F1 tree (skins' caret deleted; smoke has input_caret_one only): Linux build
  [logs/100238-102-f1-build-linux.log]; linux_smoke "passed 26 failed 0 skipped 0" with "input_caret_one: PASS (carets 1
  at 80-80/249-264 ink_right 79)" (the core's caret, still at the box's top + 5 until F3) [logs/100437-102-f1-smoke.log];
  windows_compile "passed 42 failed 0 skipped 0" [logs/100543-102-f1-windows-compile.log]. The host C suites do not
  compile src/linux/*.c or src/win32/*.c (run.sh builds them only through linux_smoke and windows_compile); the full
  suites and sanitizers run on the final tree (F3's gate).
- Bing stack symbolization abandoned: an unstripped rebuild of the same tree does not give the same .text (cmp differs
  at byte 24; [logs/094758-102-build-linux-before-sym.log, logs/095051-102-build-linux-before-unstripped.log]); the raw
  stack stays in logs/094747-102-bing-hang-gdb.log.
- 10:07-10:12 Gate for F2 on the frozen F2 tree (F1 + on_click's URL hit calls leave_field; smoke adds
  input_caret_url_blur): Linux build [logs/100725-102-f2-build-linux.log]; linux_smoke "passed 27 failed 0 skipped 0",
  "input_caret_url_blur: PASS (blurred, carets 0 at - ink_right 79)" [logs/101000-102-f2-smoke.log]; windows_compile
  "passed 42 failed 0 skipped 0" [logs/101126-102-f2-windows-compile.log]. Red was "input_caret_url_blur: FAIL (no blur
  after the URL click (title=Searched weather); field: carets 1" [logs/095311-102-red-smoke-before.log].
- 10:12-11:12 Gate for F3 on the frozen final tree (F1 + F2 + F3 + NOTES "#102"), host under load from other lanes
  (load average 5-7 on 2 vCPUs): tests/run.sh [logs/101249-102-final-host-suites.log] cut by my own `timeout 3600`
  during raster_diff (exit 124), so raster_diff and linux_smoke did not run in it (run separately below). Every suite
  that ran: failed 0 - arena 20/0/0, raster 116/0/0, html_tokenizer 64/0/0, html_tree 73/0/0, layout 238/0/0, css 29/0/0,
  style 86/0/0, cookies 27/0/0, url 92/0/0, media 88/0/0, mediacodec 114/0/0, media_android 41/0/0, config 35/0/0,
  session 36/0/0, forms 62/0/0, selector 69/0/0, macos_compile 39/0/0, windows_compile 42/0/0, html5lib_tokenizer
  6976/0/60 (standing skips), html5lib_tree 1792/0/0, js_seam 43/0/0, js_dom 93/0/0, js_lifetime 22/0/0, js_timers
  30/0/0, js_events 45/0/0, js_scripts 34/0/0, js_forms 43/0/0, js_frames 49/0/0, js_workers 50/0/0, images 73/0/0,
  web_globals 398/0/0, error_log 19/0/0, script_cache 27/0/0, browser 179/0/0, media_element 33/0/0, about 72/0/0,
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0, kagi_stream 2/0/0; wpt_fast "passed 272 failed 266 skipped 0
  (regressions 1, improved 12)".
- 11:13 The one wpt_fast regression, /url/failure.html (expected 249 subtests, got 0): alone with the suite's 4 s
  per-test timeout it again gives 0 [logs/111333-102-wpt-url-failure.log]; with --timeout 20000 it gives its expected
  "subtests 249 passed 926 failed", the run taking 71 s at load 7.4 [logs/111430-102-wpt-url-failure-timeout20s.log].
  A timeout under load, not a result change: the test parses URLs and has no form control (the only code F3 touches).
- 11:17-11:59 The gate's ASan+UBSan host suites (gcc 14.2.0) on the same frozen tree [logs/111723-102-final-asan.log]
  (the first attempt, logs/111250-102-final-asan.log, was stopped by me 4 min in to give it a longer timeout): "suites failed 1";
  every suite failed 0 (layout 238/0/0, browser 179/0/0, web_globals 398/0/0, forms 62/0/0, js_forms 43/0/0, ...)
  except script_cache 26/1/0: flush_returns_when_paused_mid_job "flush still waiting 2 s after the paused writer
  finished its job" - the pre-existing timing flake #89 recorded (PROGRESS "22:00", base failing it too); this tree
  does not touch script_cache.c. Rerun of the same ASan binary three times: 27/0/0 each
  [logs/115938-102-asan-script-cache-rerun.log]. The SEGV line is test_error_log's deliberate crash child (passes).
  Skipped under SANITIZE, standing: linux_smoke, DomTest, BrowserTest, raster_diff.
- 11:59-12:12 The rest of the F3 gate on the same frozen tree (/tmp/w-e3bf35/tools/gate-final-2.sh):
  - Linux skin under ASan+UBSan (gcc 14.2.0 -O1 -g) [logs/115903-102-final-build-linux-asan.log]; linux_smoke against
    it with detect_leaks=0: "passed 28 failed 0 skipped 0", 0 sanitizer reports in the kept traces
    [logs/120358-102-final-smoke-asan.log].
  - Windows: scripts/build-windows.sh wcaret -> out/browser-wcaret.exe 3346432 B, sha256 7a52dc70...
    [logs/120451-102-final-build-windows.log]; check-windows.sh "checks passed 6 failed 0"
    [logs/120626-102-final-check-windows.log]. Not numbered, not published, not run (no Windows here).
  - run.sh's last two suites, as run.sh runs them: raster_diff "passed 6 failed 0 skipped 0"
    [logs/120626-102-final-raster-diff.log]; linux_smoke (its own -O2 dev build) "passed 28 failed 0 skipped 0" with
    input_caret_one / input_caret_place / input_caret_url_blur PASS [logs/120710-102-final-linux-smoke.log].
  - Tools: clang 22.1.8 (zig cc), gcc 14.2.0 for ASan, openjdk 21.0.12.1. No Node in this project.
- 12:08 main moved during the item (#99, now 0fdf6c6). Not merged into wcaret (the coordinator merges); trial merge in a
  temp worktree (out/tmp-w-e3bf35/merged, removed after; worktree list 15 -> 14 lines): conflicts only in
  NOTES.md/PROGRESS.md appends (union keeps both), layout.c and test_layout.c merge clean. On the merged tree: layout
  "passed 254 failed 0 skipped 0" [logs/120959-102-merged-main-layout.log], linux_smoke "passed 28 failed 0 skipped 0"
  with the three caret cases PASS [logs/121034-102-merged-main-smoke.log].
- Cleanup: out/ 793 MB -> 70 MB (my builds: out/host, out/host-sanitized, the before/f1/f2/asan/dev Linux binaries);
  kept out/browser-wcaret-after-linux and out/browser-wcaret.exe (the proof builds, unnumbered). Scratch /tmp/w-e3bf35
  and /tmp/drive-w-e3bf35* removed at the end. INBOX read to 2026-10-24 11:16 (redroid entry; no device used here).
- Done 12:14. Branch wcaret: 123f2ea (F1), 3b0b2c9 (F2), 52d7dc0 (F3), this PROGRESS commit. Nothing published, no
  release build, no number claimed.

## #101 (worker w-9f071a): Windows media playback (Media Foundation decoders, WASAPI sink), branch wmedia

- Claimed 2026-10-24 ~09:4x. claude-usage weekly all-models 52 % (guard 85 %). INBOX read to 2026-10-24 01:15 (nothing
  newer; main's INBOX is identical). Worktree ~/projects/browser-wt/wmedia at d50f47e (= main HEAD). #99 is running on
  main (uncommitted there: media_android.c AAudio data callback pulling a 4 s PCM ring, optional seam call
  Platform.audio_volume, about:media counters); the Windows sink is designed for that model from the start.
- Design in NOTES.md "#101" (commit 42ea259). MF rules checked against Microsoft's pages: AAC decoder (MF_MT_USER_DATA =
  HEAACWAVEINFO tail + ASC, float/PCM16 out, stereo fold-down offered), H.264 decoder (Annex B, SPS/PPS in band,
  Baseline/Main/High to 5.1, STREAM_CHANGE before the first picture), MP3 decoder (no user data documented); Opus and FLAC
  user data are not documented anywhere I found -> a probe decode picks the layout (packets made with ffmpeg 7.0.2:
  /tmp/w-9f071a/tools/probe_bytes.py).
- Code: src/win32/win32_media.{h,c} (MFTEnumEx sync MFTs, mfplat via LoadLibraryExW, WASAPI shared/event/AUTOCONVERTPCM
  sink with a 4 s ring and a render thread, clock from IAudioClock over ring runs), win32_platform.c (forwarders, frame
  store, init/free), win32_main.c (video_callback), win32_skin.h (App.media, ShownVideo). Build: build-windows.sh adds
  mediacodec_config.c, -lole32 -lavrt. win32_media.h includes only windows.h: the MF headers pull msxml.h, whose
  NODE_ELEMENT collides with dom.h (found by windows_compile: 3 skin files failed).
- Tests: tests/fake_win32/ (include/ stand-ins for the Windows headers, fake_win32.{h,c}), tests/test_media_windows.c,
  tests/run.sh suite media_windows. "suite media_windows: passed 58 failed 0 skipped 0" (zig cc) and the same under gcc
  14.2 ASan+UBSan and TSan (TSan run under setarch -R: "unexpected memory mapping" otherwise)
  [logs/*-101-media-windows.log, -asan.log, -tsan.log]. Mutants: 13 of 13 caught [logs/*-101-media-windows-mutants.log]
  (first round 10 of 12: the dry-ring and extrapolation-cap cases were masked by the written cap; tests strengthened, and
  `ahead` now includes the frames this wake queued).
- windows_compile 43/0/0 [logs/*-101-windows-compile.log]; dev exe out/browser-dev101.exe 3388416 B, check-windows 8/0
  [logs/*-101-check-windows-dev.log]; the same checks on m47: 6/2 (the two new media checks fail, as they should).
- 10:05-10:35 host suites on a9c3aa1 [logs/100517-101-host-tests.log]: killed by the 30 min background limit while still
  compiling (five tests/run.sh from other lanes at once, load 6-8 on 2 vCPUs): no suite ran, no result. Rerun after the
  merge with a 2 h limit.
- 10:37 merged main 1a20221 (#99's layout fixes 2150c36, 98b0f81, 7071ed7) into wmedia; conflict only in PROGRESS.md
  (both kept). #99's media part (audio_volume, the AAudio ring) is still uncommitted in main: not merged, not plugged.
  NOTES "#101 status" and the owner's checklist written. INBOX read to 2026-10-24 01:15 (nothing newer).
- 10:36-11:16 host suites on the merged tree 1ac9e09 (frozen) [logs/103605-101-host-tests-merged.log]: clang 22.1.8, JDK as
  env.sh (unchanged), load 5.5-7.6 on 2 vCPUs (five tests/run.sh from other lanes at once). "suites failed 1": every
  suite 0 failed (media_windows 58/0/0, media_android 41/0/0, media 88/0/0, mediacodec 114/0/0, media_element 33/0/0,
  about 72/0/0, browser 179/0/0, layout 247/0/0, windows_compile 43/0/0, macos_compile 39/0/0, linux_smoke 25/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, web_globals 398/0/0) except wpt_fast "passed 272
  failed 266 skipped 0 (regressions 1, improved 12)": /url/failure.html 0 subtests (expected 249). The recorded
  load flake (#67, c75: thousands of subtests in one promise job against a 4 s budget): alone at load 5.5 with the default
  timeout still 0 [logs/111645-101-wpt-url-failure-rerun.log]; with --timeout 30000, 249 = expected, "regressions 0"
  [logs/111742-101-wpt-url-failure-30s.log], twice more 68 s wall each [logs/*-101-wpt-url-failure-timed.log]. #99's
  final run on main's code hit the same (logs in main: 104012-99-host-tests-final-tail.log). My branch changes no file
  under src/c, src/js, src/java, src/linux, src/host or vendor against main (git diff --stat main HEAD: empty there), so
  the core WPT runs is main's.
- INBOX read to 2026-10-24 11:16 (redroid stays stopped when idle: this item uses no device).
- 11:23-11:26 release (browser-release; the exe only: this branch changes no APK/Linux code, and #99 reserved m49 APK
  and m50 exe for main's changes): out/browser-m51.exe 3388416 B (m47: 3346944), sha256
  754b7cc339dfe81b41964cc720544af9b780a12f9e5092a5b9a28de19a9ee19d, zig 0.17.0 -O2, built at 5ea210c (= 1ac9e09's code)
  [logs/112306-101-build-windows-m51.log]; check-windows "checks passed 8 failed 0" (two new: MF loaded at first use,
  ole32/avrt imported) [logs/*-101-check-windows-m51.log]; download page download-page/index-windows.html (notes-m51.html)
  and verify-download-page.py "OK" [logs/*-101-download-page-m51.log, logs/*-101-verify-page-m51.log]. Not published,
  not run on Windows. media_windows on the merged tree also under gcc ASan+UBSan and TSan: 58/0/0 each
  [logs/*-101-media-windows-*-merged.log]. Speedometer not rerun: the core here is main's byte for byte.
- Known in m51, found writing the release note: without #99's Platform.audio_volume the core scales the PCM before it
  writes, and this sink takes up to 4 s of it, so a volume or mute change is heard up to ~4 s late (the reason #99 made
  volume a sink call). win32_media_audio_volume exists and is tested (the device hears half at 0.5); plugging it is one
  forwarder once #99's seam is on main. Waiting for #99's media commits to land on main (11:27: still uncommitted there),
  then: merge, plug, suites, the next exe.
- 11:5x coordinator: the owner ran m51 on Windows: "Youtube plays fine. It just says Object.open is not a function and
  stop after some seconds"; w3schools html5_video.asp "cant open that video ... detectIncognito cannot determine
  browser". Media Foundation + WASAPI work on real Windows. Taken into #101, in order: (1) YouTube stops after some
  seconds (Linux first), (2) "Object.open is not a function" (find the call site), (3) w3schools' video on Linux.
  Build nothing new for release, publish nothing; the next exe comes from main after the merges.
- 12:0x #99's media landed on main (18ab2c6: the AAudio ring, Platform.audio_volume, about:media's pace). Merged into
  wmedia (clean); win32_platform.c plugs audio_volume -> win32_media_audio_volume (the sink scales frames leaving the
  ring, so m51's ~4 s mute lag is gone in the next exe). windows_compile 43/0/0 [logs/*-101-windows-compile-99.log],
  media_windows 58/0/0 [logs/*-101-media-windows-99.log]. Full suites on this merge: after the YouTube investigation
  (the VM is shared; live playback and a suite run at once would disturb both).
- (1) Linux, out/browser-dev-linux built at 5ea210c's code (main 1a20221 + #101), honest UA, 1280x800, ALSA file sink,
  www.youtube.com/watch?v=YQHsXMglC9A, click play: sampled every ~5-10 s, t 0.88 -> 263.16 s of 366.9, readyState 4
  throughout, buffered 0-366.86 by the end, 6310 frames / 11 dropped, no error [logs/*-101-yt-linux-1.log]. No stop.
  YouTube picked AV1 (video/mp4 av01.0.04M.08) + Opus (audio/webm) here (about:media), which Windows may not offer
  (Media Foundation: H.264/AAC built in, VP9/AV1/Opus only with extensions). No "open is not a function" in the
  console. QuickJS words a missing method as "<class>.open is not a function": `window.open()`, `({}).open()` and
  `w=window; w.open()` all give "TypeError: Object.open is not a function"; typeof window.open, indexedDB, caches:
  all "undefined" (checked in this build's console).
- (1) continued, YouTube's stop, Linux (honest UA, the codec answers narrowed by a throwaway env switch in a local
  build, out/browser-dev101x-linux, linux_media.c patch not committed): with AV1 refused (Windows m51's answers: H.264,
  VP9, Opus yes, AV1 no) YouTube picks VP9 webm (fmt 247/244) + Opus (251) and stops like the owner's: buffered stops at
  exactly 0-60.00, the element is emptied at ~58 s, "Something went wrong. Refresh or try again later."
  (/tmp/w-9f071a/shots/yt-noav1-stop.png). Same thing #99 saw on Linux. So not Windows-specific.
  * Why the buffer stops at 60 s: from ~27 s of media on, every SABR POST answer is 107 bytes of UMP and no media:
    part 47 (12 B), part 58 STREAM_PROTECTION_STATUS = {status 3, max retries 10} (3 = attestation required, as the
    public googlevideo protocol notes name it), part 35 NEXT_REQUEST_POLICY (read with a page-level hook on
    ReadableStreamDefaultReader.read; QoE pings show bwm 107 bytes per request and buffer health falling to 0, "vps ER").
  * The requests' streamer context carries a PO token. Sessions where it is 81 bytes fail at 60 s; sessions where it is
    89 bytes play on (bodies captured with a page-level Request wrapper and decoded as protobuf: failing vp9-1, vp9-2:
    81 B from the first request to the last; passing vp9-3, an earlier VP9 run and the H.264 run: 89 B)
    [reports/windows/101/session-*; logs/*-101-yt-sessions.log]. Tally on this VM: VP9 5 fail / 2 pass, AV1 2/2 pass,
    H.264 1/1 pass (small n: the codec link is not established; the token size is).
  * My reading (inference, not verified): the 89-byte token is the one YouTube's attestation (BotGuard) mints; the
    81-byte one is what the player sends when that minting did not complete or did not pass in this engine, and the
    server stops serving after 60 s without a good one. GenerateIT (POST /api/jnn/v1/GenerateIT) answered 200 in passing
    and failing sessions alike. What in our engine makes the attestation fail sometimes is not found: no console error
    differs between passing and failing sessions. Not fixed. Fixing means finding which web API or behaviour the page's
    attestation script trips on, as a browser bug (never forging or replaying tokens).
  * Found on the way: a native crash (SIGSEGV, crash-1792832628-11.log kept in /tmp/w-9f071a/) right after a page script
    wrapped fetch to clone() googlevideo responses during playback (a Response.clone() of a streamed body, likely).
    Not reproduced since, not investigated further: its own item.
  * Declined by the permission system, so not done: a run with the Windows User-Agent on Linux to see whether YouTube
    throws "Object.open is not a function" there (flagged as bot-check circumvention). (2) therefore rests on the
    owner's exported error log (file:line).
- 12:2x coordinator: the attestation thread is its own item now (never forge, replay or spoof); finish #101 with the
  decoder findings from the owner's about:media. Crash log kept: logs/121000-101-linux-sigsegv-crash-1792832628-11.log
  (the session's console and trace were overwritten by the next drive start; only the crash file survived).
- (3) w3schools html5_video.asp on Linux (out/browser-dev-linux, honest UA): two <video> of mov_bbb.mp4 (H.264 Main
  320x176 25 fps + AAC LC 48 kHz stereo, 10.03 s: ffmpeg on a downloaded copy), both readyState 4, paused, no error; a
  click on the first one's play bar played it to the end (t 10.03, ended). The console has only the ad script's
  (flashb.id) "Invalid XPath" errors; no detectIncognito throw here. So on Linux the video plays; nothing blocks it.
- (c) The owner's "decoders 8 open" after the YouTube element was emptied: about:media's platform line counts every tab
  (the rows below it are this tab's). 8 = w3schools' two paused videos in the other tab (two H.264 MFTs at 320x176, the
  BBB clip's size, and their AAC 48 kHz stereo decoders: "218 in, 216 out" is the 4 s ring + 0.5 s queue filled while
  paused) + YouTube's four preloaded <audio> (AAC 44.1 kHz mono). No leak shown; the line now says "in all tabs".
- (b) "25 in, 1 out" on the w3schools H.264 MFT: a paused element that showed its first picture stops asking for
  output, so that state alone is normal. But 24 in flight is exactly the core's cap (VIDEO_OUTSTANDING), and the H.264 MFT
  without low-latency mode may hold a whole DPB (16 at that size) plus decode threads before the next picture: red
  test h264_hold_cases (a fake MFT holding 30, fed like the core, 24 in flight): "fed 24, pictures 0, in flight 24"
  [logs/123206-101-media-windows-hold-red.log]. Fix: CODECAPI_AVLowLatencyMode = 1 (VT_UI4) on the H.264 MFT before its input type. Green: "suite
  media_windows: passed 60 failed 0 skipped 0" [logs/123221-101-media-windows-hold-green.log]; win32_media.c compiles for Windows -O2.
- (d) Paused, preloaded <audio> each held a WASAPI stream and a render thread (the core opens a sink at the first decoded
  PCM, preload included). Red [logs/123328-101-media-windows-sink-red.log]: "preload: the ring takes PCM, no device and no render thread yet: sink 1, taken
  24000, clients 1, threads 1", the four-sounds case, and with no audio device audio_open said no (now: silent
  playback on the clock). Fix in win32_media.c: audio_open makes the ring only; the first audio_pause(0) starts the
  render thread, which opens the device; with none (at play, or after the last one went away) it drains the ring
  silently on QPC and looks for a device every 0.5 s. about:media: "in all tabs", sinks "on a device", each sink's
  state. Green: "suite media_windows: passed 62 failed 0 skipped 0" [logs/123429-101-media-windows-sink-green.log], gcc ASan+UBSan and TSan the same
  [logs/*-101-media-windows-{asan,tsan}-sink.log], windows_compile 43/0/0 [logs/*-101-windows-compile-sink.log];
  mutants 17 of 17 caught, the four new ones included [logs/123501-101-media-windows-mutants-2.log].
- 12:36-12:53 host suites on the final tree d93a7aa (frozen; main 0fdf6c6 merged; load 0.4-1.7)
  [logs/123638-101-host-tests-final.log]: "suites failed 0", exit 0; clang 22.1.8, OpenJDK 21.0.12.1. media_windows 62/0/0,
  media_android 45/0/0, media_element 38/0/0, media 88/0/0, mediacodec 114/0/0, about 72/0/0, browser 179/0/0, layout
  253/0/0, windows_compile 43/0/0, macos_compile 39/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree
  1792/0/0, web_globals 398/0/0, wpt_fast "passed 272 failed 266 skipped 0 (regressions 0, improved 12)", kagi_stream
  2/0/0, raster_diff 6/0/0, linux_smoke 25/0/0. No new exe (coordinator: one exe from main after the merges).
- (2) "Object.open is not a function": pending the owner's exported error log (file:line). Facts: QuickJS words any
  missing method on a plain object or the global as "Object.<name> is not a function"; window.open, indexedDB and caches
  are all undefined here; Linux YouTube sessions with the honest UA never logged it.
- Cleanup: /tmp/w-9f071a, /tmp/drive-w-9f071a, out/browser-dev101x-linux (the throwaway codec-refusing build),
  out/browser-dev101.exe and out/host-tsan101 removed. #101 done.

## #116 (worker w-9f071a): merge wcaret (#102) and wmedia (#101) into main, then the next Windows exe (m53) and Linux m54

- Claimed 13:0x (2026-10-24). claude-usage weekly all-models 67 % (guard 85 %). INBOX read to 2026-10-24 11:16 (nothing
  newer). main at e179a4b (the owner's Windows m51 error log, redacted).
- bac00e2: merge wcaret; 05d9477: merge wmedia. Conflicts only in NOTES.md/PROGRESS.md appends (kept in order: #99, #102,
  #101); src/win32/win32_main.c and win32_skin.h merged clean (#102's caret lines and #101's video callback/frame store
  are apart). windows_compile on 05d9477: "suite windows_compile: passed 43 failed 0 skipped 0"
  [logs/*-116-windows-compile.log].
- 12:55-13:13 Phase 1 on the frozen merged tree 6f5e374 [logs/125545-116-host-tests.log] (load 1.7-2.5; clang 22.1.8; openjdk version "21.0.12.1" 2026-08-18 LTS): "suites failed 0",
  exit 0. layout 254/0/0, media_windows 62/0/0, media_android 45/0/0, media_element 38/0/0, windows_compile 43/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, wpt_fast "passed 272 failed 266 skipped 0
  (regressions 0, improved 12)" (no url/failure.html flake this time, so no rerun), linux_smoke 28/0/0; JNI suites
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0.
- APK question: git diff --stat 685fb65 (m49) HEAD -- src/java src/android and the Android media path
  (media_android.*, jni_*.c, mediacodec_config.*, scripts/build.sh): empty. The only core change since m49 is #102's
  caret line in src/c/layout.c (+3 -1: the caret on the text's line in a taller box), which the APK carries too. Per the
  brief: no APK.
- 13:14-13:43 sanitizers on the same frozen code (6f5e374): HOST_CC=gcc 14.2 ASan+UBSan tests/run.sh [logs/131409-116-asan.log]: "suites failed 0",
  exit 0; media_windows 62/0/0, layout 254/0/0, windows_compile 43/0/0 (a cross-compile: sanitizers do not apply to it),
  media_android 45/0/0, media_element 38/0/0, html5lib 6976/0/60 and 1792/0/0; the one ASan SEGV report is test_error_log's
  deliberate crash child (tests/test_error_log.c:140, PASS crash_reraised_to_previous_handler); skipped under SANITIZE,
  standing: linux_smoke, DomTest, BrowserTest, raster_diff, wpt_fast. Linux skin under ASan+UBSan (gcc -O1 -g)
  [logs/134100-116-build-linux-asan.log], linux_smoke against it with detect_leaks=0: "suite linux_smoke: passed 28 failed
  0 skipped 0", 0 sanitizer reports [logs/134257-116-smoke-asan.log].
- 13:45 m53: out/browser-m53.exe 3390976 B, sha256 b85170311a9fd6b5ae3e142fc45585e12590417326e4eff16268aeb0f7e7a157, zig
  0.17.0 -O2, built at b33e836 (code = 6f5e374) [logs/134420-116-build-windows-m53.log]; check-windows "checks passed 8 failed 0" [logs/134521-116-check-windows-m53.log]; page
  download-page/index-windows.html with notes-m53.html [logs/134522-116-download-page-m53.log], verify-download-page.py "OK" [logs/134522-116-verify-page-m53.log]. Not published, not run
  on Windows. claude-usage 71 % before the builds.
- 13:46 m54 (Linux, for local use): out/browser-m54-linux 2870440 B, sha256
  9760cfeb5d86e61b02d34e8e7b54f6013c1011724c522245590cc58c2a96fa85 (zig cc -O2) [logs/134528-116-build-linux-m54.log]; check-linux.sh "checks passed 9
  failed 0" [logs/134619-116-check-linux-m54.log]; linux_smoke against it "suite linux_smoke: passed 28 failed 0 skipped 0" [logs/134620-116-smoke-m54.log]. No Linux download page.
  No APK (see the APK question above). Nothing published. INBOX read to 11:16 (nothing newer). #116 done.

## #100 (worker w-a44fbf, branch compat): owner's m46 phone console (sahibinden login selector + follow-ons, User Timing)

- Start 2026-10-24 08:29 (VM clock), worktree ~/projects/browser-wt/compat at d50f47e (= main). Usage 51 % weekly
  all-models (claude-usage), under the 85 % guard. Read JOB-RULES.md, INBOX.md (to "2026-10-24 01:15 coordinator"),
  NOTES.md #74/#76/#82/#87. Input: ~/projects/browser/reports/phone/2026-10-24/console-m46.txt. Other lane running:
  #99 (w-1c48ab, main tree). Private display/ports for this item: Xvfb :140, ports 8400-8499.
- Fixtures fetched 08:30-08:35 from this host, logged out, Chrome-for-Android UA, into out/c100/fetch (not the tree yet):
  s0.shbdn.com/assets/responsive:4e4a0c78e20300e7216cf9c0688b45e6.js (200, 533365 B, same hash as the owner's log),
  responsiveLogin:4e97c966dad38ae2cb4f740a93d104ed.js (200), static.sahibinden.com/assets/analytics:1.js?t=996010 (200),
  cdn-ukwest.onetrust.com/scripttemplates/202605.1.0/otBannerSdk.js (200). secure.sahibinden.com/login answers this host
  with Cloudflare's 403 "Just a moment..." (cf-mitigated: challenge), so the mobile login HTML cannot be fetched here; the
  newest archived logged-out copy (web.archive.org 20261017134610) is the desktop variant (common/login/lastScripts, not
  responsive), so the page fixture will be a reconstruction around the four scripts (said so in it).
- (1) the selector, read: responsive.js:216:275 is AngularJS 1.8.2's jq() (`gc`): for each of ["ng-","data-ng-","ng:",
  "x-ng-"] it calls `document.querySelector("[" + prefix.replace(":", "\\:") + "jq]")`; the first two find nothing and
  the third is **`[ng\:jq]`**, a CSS escape in an attribute name. selector.c rejects every backslash (selector.h: "escapes
  included, is a parse error"), so querySelector throws SyntaxError. Same function shape at angular's csp() probe
  (`[ng\:csp]`, line ~216).
- Follow-ons, read: responsiveLogin.js:1:1 is `responsiveApp.controller(...)`; responsiveApp is assigned at responsive.js:537,
  after angular's IIFE (ends 365) threw, so it is undefined: downstream of (1), no browser change (to confirm on the host).
  analytics:1.js:29:122 is `var g = k.referrer ... 0 < g.length` with k = document (the IIFE's second argument):
  **document.referrer does not exist here** (grep: no 'referrer' in src/js or js_*.c besides referrerPolicy). OneTrust
  otBannerSdk.js:7:18983 is `navigator.sayswho.split(" ")` right after `navigator.sayswho = ...`: an expando on navigator;
  **prelude.js:389 returns Object.freeze(navigator)**, so the sloppy-mode write is dropped silently and the read is
  undefined. None of the brief's guesses (language(s), cookie, attribute). screen, visualViewport, crypto are frozen the
  same way (prelude.js:392, 419, 1475); WebIDL platform objects are extensible.
- WPT sparse checkout (~/tools/wpt, shared, blob:none): sized via the GitHub trees API before adding: user-timing 43 files
  105952 B, performance-timeline 70 files 86062 B; added with `git sparse-checkout add /user-timing/ /performance-timeline/`
  (42 -> 44 patterns; on disk 216 KB + 292 KB). css/selectors was already in it.
- WPT baseline started 08:42 in a detached worktree out/c100/base at d50f47e (its own QuickJS objects + libbrowser.so),
  css/selectors user-timing performance-timeline -> out/c100/wpt-before [logs/084208-100-wpt-before.log].
- RED 08:47 [logs/084726-100-red.log] (out/c100/build-suites.sh: run.sh's flags, zig cc): "suite selector: passed 70 failed 30"
  (tests/test_selector.c test_escapes: [ng\:jq] and 26 more escape/string-in-nested-list/flag cases, plus "[a=\"b\\\"c\"]" moved
  from the rejected to the accepted list); "suite css: passed 29 failed 4" (test_escaped_selectors: Tailwind/kagi escaped
  selectors dropped); "suite web_globals: passed 399 failed 18" (test_sahibinden_login: the angular jq() loop throws
  SyntaxError, navigator.sayswho -> "cannot read property 'split' of undefined", document.referrer -> "'length' of
  undefined", the owner's exact messages; test_user_timing: PerformanceMark not defined, supportedEntryTypes; the old
  navigator_frozen expectation flipped to false; performance_observer_observes now expects mark,measure,navigation).
- WPT baseline done 08:42-08:47 [logs/084208-100-wpt-before.log, out/c100/wpt-before.{md,json.gz}]: 573 tests in 196 s,
  229 passed 344 failed 82 skipped; subtests 3511/2704. css/selectors 205/245 (skip 74), user-timing 15/44,
  performance-timeline 9/55 (skip 8). Causes include "unsupported selector" x26, "PerformanceObserver is not defined" x24
  (worker scopes), "PerformanceMark is not defined" x5.
- RED for the matches()/closest() lifetime bug 08:51 under gcc ASan+UBSan [logs/085129-100-red-asan-matches.log]:
  tests/test_web_globals.c test_matches_selector_lifetime -> "AddressSanitizer: use-after-poison" READ in has_word
  (selector.c) <- element_matches js_dom.c:1645: element_matches freed the selector's C string right after
  selector_parse and matched afterwards; QuickJS copies non-ASCII or concatenated strings, so the parsed names pointed
  into freed memory. Found while reading the path, not from the owner's log.
- Fixes written 08:52-08:58: src/c/selector.{h,c} (escapes in names and strings decoded into SelectorList.unescaped,
  256 B; strings and escapes skipped inside :is/:not/:has arguments; flag i on every operator, flag s), src/c/css.c
  (append_complex copies decoded bytes into the arena and rebases the parts; the depth/brace/comment scanners skip the
  byte after a backslash: byte_class widened to uint16_t, BYTE_ESCAPE), src/c/js_dom.c element_matches (free after the
  match), src/js/prelude.js (navigator and screen as getters on their prototypes over an extensible object;
  document.referrer ''; User Timing: PerformanceMark/PerformanceMeasure, mark/measure/clear*/getEntries*, observer
  delivery and buffered replay, supportedEntryTypes mark,measure,navigation).
- GREEN 08:58-09:00 [logs/085833-100-green-1.log, logs/090026-100-green-css.log]: "suite selector: passed 100 failed 0
  skipped 0", "suite css: passed 33 failed 0 skipped 0" (my own test had counted 6 rules where the sheet has 7),
  "suite web_globals: passed 418 failed 0 skipped 0". After the red run one test expectation was corrected to the IDL:
  measure('x', 's', -1) is a SyntaxError (endMark is a DOMString, "-1" names no mark), TypeError comes from {start: -1}.
- Fixture 09:01-09:05: tests/fixtures/sites/sahibinden-login.html (a RECONSTRUCTION, said so in its header comment: the
  real mobile page is behind the challenge for this host; head/cmpData$/pageTrackData from the archived desktop copy,
  the site's analytics loader with t fixed to the owner's 996010, OneTrust's stub), sahibinden-login.script.0-3.js (the
  four real scripts of the owner's log), sahibinden-login.onetrust.{stub.js,domain.json} (curl, logged out); map
  tests/fixtures/loads/sahibinden-login.map. site_probe built for base and the fix [logs/090140-100-site-probe-build.log].
- Probe, --fixtures-only, 4 s: BEFORE (base d50f47e) [logs/090547-100-login-probe-before.log]: the owner's three
  sahibinden errors at the owner's exact positions: SyntaxError unsupported selector at gc 216:275 <- C 25:423 <- 363:175 <-
  365:473; 'controller' of undefined at responsiveLogin 1:1; 'length' of undefined at analytics O 29:122 <- 36:223 <- h
  18:316 <- prelude.js:3248:30. AFTER [logs/090552-100-login-probe-after.log]: none of them; responsiveApp and angular
  defined, angular.element(document.body).injector present. Both runs also print "'Domain' of undefined" in
  otSDKStub.js:1:43367: a harness artifact, not the owner's error: fixture answers carry no headers, so OneTrust's
  cross-origin config fetch fails CORS (net.js fail) and the stub reads the missing answer. The host platform has no TLS,
  so a live run is not possible either: the OneTrust line stays covered by the replay test (navigator_takes_expandos).
- WPT after 09:00-09:03 [logs/090046-100-wpt-after.log, out/c100/wpt-after.*], diff [logs/090612-100-wpt-diff.log]: tests passed
  229 -> 277, subtests 3511 -> 4278, "newly passing: 48, newly failing: 0"; css/selectors 205 -> 208 tests (3297 -> 3486
  subtests), user-timing 15 -> 47 (184 -> 714), performance-timeline 9 -> 22 (30 -> 78). Per-subtest check (script over
  the two json.gz): 54 tests gain subtests; exactly one subtest went PASS -> FAIL: attribute-case/semantics.html
  "[foo='bar' s] <div FOO=\"bar\"> in standards mode". It passed vacuously before (the s flag did not parse, the sheet
  dropped the rule, "visible" was expected); now it fails for the reason its i twin already failed before and after:
  selector.c matches attribute names ASCII-case-insensitively, while HTML wants the selector's name lowercased and
  compared exactly, so a setAttributeNS("", "FOO") attribute matches [foo]. Pre-existing, not fixed here (the same
  test goes 207 -> 327 of 955 subtests).
- test_browser.c sahibinden_login_loads (the fixture through the whole load path, 2 s after load): RED on base d50f47e
  [logs/090928-100-browser-red-base-2.log]: "suite browser: passed 180 failed 2" with all three owner errors in the
  console (500 ms was too short for the analytics rAF poll: logs/090804-100-browser-red-base.log showed two). GREEN on
  the fix [logs/090954-100-browser-green.log]: "suite browser: passed 182 failed 0 skipped 0".
- 09:11-09:33 host suites on the whole change (frozen tree) [logs/091124-100-host-tests.log]: "suites failed 0", clang 22.1.8,
  openjdk 21.0.12.1 (zig cc; the other lane's ASan run shared the 2 cores). arena 20, raster 116, html_tokenizer 64,
  html_tree 73, layout 237, css 33, style 86, cookies 27, url 92, media 88, mediacodec 114, media_android 41, config 35,
  session 36, forms 62, selector 100, macos_compile 39, windows_compile 42, html5lib_tokenizer 6976/0/60 (the standing
  skips), html5lib_tree 1792, js_seam 43, js_dom 93, js_lifetime 22, js_timers 30, js_events 45, js_scripts 34, js_forms 43,
  js_frames 49, js_workers 50, images 73, web_globals 418, error_log 19, script_cache 27, browser 182, media_element 33,
  about 72, ShellTest 14, DomTest 17, BrowserTest 17, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved
  14)" (#98 on main: 272/266, improved 12; fast-expected.json not rewritten), kagi_stream 2, raster_diff 6, linux_smoke
  25; every other count "failed 0 skipped 0".
- 09:33-10:27 the same tree under gcc 14.2 ASan+UBSan [logs/093327-100-asan.log], host under load 4-7 on 2 vCPUs (four
  other lanes building: wmedia, wcaret, tmp-w-1c48ab): "suites failed 3". Every suite this item touches is clean:
  selector 100/0/0, css 33/0/0, style 86, layout 237, js_dom 93, browser 182/0/0 (sahibinden_login_loads included);
  no AddressSanitizer or UBSan report except error_log's deliberate crash child (as in #98). The three failures, each
  checked against the base: (a) script_cache printed no summary: killed by run.sh's `timeout 120`; run alone it passes,
  "suite script_cache: passed 27 failed 0 skipped 0" in 216 s [logs/102754-100-asan-rerun-three.log]. (b) about
  scriptcache_entries_name_urls (waits 800 ms for the bytecode writer thread) and (c) web_globals
  define_many_into_a_big_document (800 customElements.define < 1500 ms; 1997 ms, rerun 1948 ms) fail the same way on
  the BASE d50f47e built the same way at the same load [logs/103243-100-asan-base-pair.log]: about 71/1 with the same
  test, web_globals 397/1 with define_many at 1982 ms. Timing tests under ASan on an overloaded host, not this change.
  Skipped under SANITIZE, as always: linux_smoke, DomTest, BrowserTest, raster_diff.
- Commits on compat: 07e19a5 (selector escapes, css.c), 6052da0 (navigator/screen, document.referrer, User Timing,
  element_matches lifetime, the sahibinden-login fixture and sahibinden_login_loads). Both green (suites above).
- 10:43-10:58 prelude A/B, base d50f47e vs 6052da0 src/js (tests/measure/prelude_ab.sh, clang 22.1.8, 21 navigations per
  process, 15 rounds of base/new/base2, host under load 6.4-6.9 from other lanes) [logs/104307-100-prelude-ab.log, verdict
  logs/104307-100-prelude-ab-verdict.log]: example.com navigate -0.3 % (floor +-15.2 %), touched +5.3 % (+-22.8 %);
  google-home-tr navigate +2.0 % (+-4.5 %), touched +2.7 % (+-26.7 %): all within noise. Page arena: navigate grows one
  64 KB chunk on both pages (example 1048576 -> 1114112 B, google 1114112 -> 1179648 B; reserved, as #74's), touched
  unchanged. Floors this wide say only that no large cost was added; a quiet-machine rerun would bound it tighter.
- PAUSED 10:59 at the coordinator's request (max_workers 2 for the 2-core VM). The layout A/B that had just started
  (tests/measure/layout_ab.sh out/c100/base 15 'hackernews wikipedia kagi marginalia', clang) was abandoned while still
  compiling: logs/104307-100-layout-ab.log has no RUN lines, no verdict. Killed by pid (4 processes -> 0); the scratch
  base worktree out/c100/base removed (git worktree list 15 -> 14 lines). No servers or Xvfb of this item are running.
  Scratch left, gitignored: out/c100 (1.5 MB: fetched originals, WPT before/after json+md, helper scripts),
  out/prelude-ab (11 MB), out/layout-ab (empty).
- RESUME FROM HERE: all findings of the brief are fixed and committed; nothing is red or uncommitted. Left: (1) the
  style/layout A/B for the css.c/selector.c change (byte_class uint8 -> uint16, escape handling; kagi and marginalia now
  apply Tailwind-escaped rules they used to drop, so their style rows may rise for a correct reason): recreate the base
  with `git worktree add --detach out/c100/base d50f47e`, then `HOST_CC=~/tools/bin/cc tests/measure/layout_ab.sh
  out/c100/base 15 'hackernews wikipedia kagi marginalia'` and tests/measure/layout_ab.py on its log, on a quieter host;
  (2) optional prelude A/B rerun on a quiet host; (3) the queue result. Not fixed on purpose (NOTES.md "#100"):
  attribute-name case in selectors (pre-existing), visualViewport/crypto still frozen, no Referer sent anywhere.
- RESUMED 13:48 by w-9f071a (after #101 and #116). claude-usage 71 % weekly all-models (guard 85 %). INBOX read to
  2026-10-24 11:16 (redroid stays stopped; nothing for this item). compat at c993651 (main has moved to 182181c; not merged:
  the coordinator merges). One other lane running (vthread, a TSan build), load 1.7-2.2.
- 13:48-14:05 layout A/B (tests/measure/layout_ab.sh out/c100/base 15 'hackernews wikipedia kagi marginalia', clang
  22.1.8) on the committed tree [logs/134805-100-layout-ab.log + -verdict.log]: layout within noise everywhere; style
  wikipedia +4.5 % (floor +-2.3), kagi +5.5 % (+-1.1), marginalia +7.1 % (+-3.3) SLOWER, hackernews within noise. No rule
  added on wikipedia (page arena and frame list sizes identical). Attempt 1: the i-flag value test out of part_matches
  (noinline, cold) [logs/135100-100-layout-ab-2.log]: no change; reverted, patch kept in
  reports/selectors/patches/100-folded-value-test-noinline.patch. Profile (pc_sampler, LD_PRELOAD inside `timeout`: put
  outside, the sampler profiled `timeout` and wrote over the bench's file) [logs/*-100-profile-wikipedia.log]:
  matching_brace 449 -> 597 us a frame, the one css.c scanner without the "kind 0" fast path. Attempt 2, kept: the fast
  path (css 33/0/0): matching_brace 363 us; A/B [logs/135701-100-layout-ab-3.log]: kagi style within noise, wikipedia
  +6.8 % (+-4.7), marginalia +5.4 % (+-4.8) still SLOWER. Remaining cost written in NOTES "#100" as the owner's decision.
- 13:59-14:16 host suites on the frozen tree with the fast path [logs/135941-100-host-tests-2.log]: "suites failed 0", exit 0; css 33/0/0, selector
  100/0/0, style 86/0/0, layout 237/0/0, web_globals 418/0/0, browser 182/0/0, wpt_fast "passed 273 failed 265 skipped 0
  (regressions 0, improved 14)", linux_smoke 25/0/0. gcc ASan+UBSan on css/selector/style: 33/0/0, 100/0/0, 86/0/0 [logs/140556-100-asan-css-selector-style.log].
  Scratch: out/c100/base (worktree) and out/c100/prof, out/c100/bisect removed below. #100 done; compat not merged with
  main (the coordinator merges).

## #118 (worker w-9f071a): merge compat (#100) into main; gates only (owner: no builds for a while)

- Claimed 15:1x. claude-usage 77 % weekly all-models (guard 85 %). INBOX read to 2026-10-24 14:15 (no builds until the
  coordinator says so; gates as usual). d3025cc: merge compat; conflicts only in the NOTES.md/PROGRESS.md appends (main's
  sections kept, then #100's); src/c/css.c merged clean.

## #103 (worker w-58697c): about:config, the settings page (lane browser-viz, worktree ~/projects/browser-wt/viz, branch viz at main d50f47e)

- 09:50 start. Usage guard: weekly all-models 54 % (< 85 %), session 18 %. INBOX read to 2026-10-24 01:15 (nothing newer;
  worktree INBOX.md and JOB-RULES.md identical to main's). No release build from this branch (brief).
- Read: src/c/browser_about.c (pages, parse_request, about_page), config.{h,c} (config_value resolution :418, parse_line
  :98, tree_edit :336), browser.c browser_config_edit :618, browser_load.c start_about :866 / show :357 / parse :108,
  browser_tab.c tab_poll_forms :374 / tab_tap about-link rule :721 / poll_requests location :444, url.c url_resolve
  :203 / url_submission :588, js_seam.c queue_frame_load :1046 (frame src is NOT run through url_resolve), browser_load.c
  load_frame :521, prelude history.pushState origin check :343, window.open: not defined in the prelude.
- 10:02 tests first (tests/test_about.c config_view_cases / config_edit_cases / config_security_cases, fixture
  tests/fixtures/about/config-attack.html, a loopback 302/307 server in the test; tests/test_config.c
  resolve_names_the_entry) against the tree without about:config [logs/100252-103-red-before.log]: config "passed 36
  failed 0" (config_resolve added first: the refactor of config_value, test green), about "passed 88 failed 23": every
  view and edit case red, the security control config_control_user_edit_works red, config_url_cannot_edit red (no page).
  The attack cases themselves pass already (nothing to attack yet): they become evidence by the mutation run after the
  guard lands. out/host QuickJS objects rebuilt (they predated vendor/quickjs-ng/quickjs.c's JS_GetIncumbentRealm).
- 10:08 implementation (design: NOTES.md "#103", written before the code): config.c config_resolve (config_value now
  goes through it), browser_about.c page_config / about_config_submit / about_is_config / the filter in parse_request /
  "config" in about_pages, browser.c browser_decide_page (about:config: no JavaScript, workers, script cache) and
  browser_url_host (was static url_host), browser_load.c start_about (PageLoad.about_config) and show
  (BrowserTab.about_config_page = page serial, else 0), browser_tab.c tab_poll_forms (a POST from that page instance
  -> about_config_submit, then NAVIGATE_REPLACE of its own URL), browser_commands.c (about.config row, "settings" row,
  open_about_page shared). First build: about "passed 110 failed 1" [logs/100806-103-first-build.log] (the fixture's
  frame read used outerHTML, undefined on a frame's documentElement here: fixture now reads innerHTML), then about
  114/0/0 with two more security cases (console line in the config tab; the same tab after it left about:config),
  browser 180/0/0 (+palette_finds_settings), config 36/0/0.
- 10:12 Linux binary out/browser-dev-linux (dev label, not a release) [logs/100915-103-build-linux-dev.log]; screenshots on
  a private Xvfb :100 (started and stopped by scripts/run-linux-xvfb.sh / by pid; Xvfb :99 belongs to another worker,
  untouched) against a loopback page (python http.server 127.0.0.1:18731): reports/about-config/linux-about-config.png
  (after F5: tab 1 on localhost, javascript off from "site entry for localhost (this exact host)"),
  linux-about-config-lower.png (entries grouped by site, the add form, the file), linux-about-config-refused.png (typed
  "maybe" + Add by synthetic X input: "Not saved: javascript is on or off, not 'maybe'.", config.txt unchanged),
  linux-about-config-saved.png (tap "off" on workers: "Saved: global workers off.", config.txt gained "global workers
  off", the stale-settings note shown), linux-palette-settings.png (Ctrl+Shift+P "settings": Enter opened a third tab at
  about:config?tab=1), linux-about-config-narrow{,-lower}.png (440 px window: fits). Logs
  logs/1015*-103-screen-linux*.log.
- 10:22 mutation runs (tests/test_about.c built from a copy of the tree with one guard removed; the worktree untouched)
  [logs/102225-103-mutants.log]: (1) tab_poll_forms takes any POST as an edit -> about "passed 99 failed 15", first red
  attack_same_fields_from_web_page_ignored ("off"), the rest follow from javascript being off; (2) about:config given a
  JavaScript engine -> "passed 111 failed 3": config_page_has_no_javascript, attack_console_in_config_tab_runs_nothing
  (a console line clicked the page's own button and the edit was taken). Both guards are load-bearing and tested.
- 10:29-11:28 host suites on the finished tree (74a4b50 + the uncommitted #103 diff, nothing edited during the run)
  [logs/102930-103-host-tests.log]: "suites failed 1"; clang 22.1.8, openjdk 21.0.12.1. about 114/0/0, browser 180/0/0,
  config 36/0/0, web_globals 398/0/0, layout 237/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree
  1792/0/0, macos_compile 39/0/0, windows_compile 42/0/0, kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 25/0/0, every
  other C suite 0 failed. The one red suite: wpt_fast "passed 272 failed 266 skipped 0 (regressions 1, improved 12)", the
  regression /url/failure.html 249 -> 0 subtests. Not #103's: rerun alone it fails the same way on this tree
  [logs/112847-103-wpt-url-failure.log] AND on main d50f47e's own library built in a copy
  [logs/113154-103-wpt-url-failure-base.log], where #98's run at 05:39 had it passing; the WPT checkout is unchanged
  (files dated 2026-10-20). Its first subtest fetches resources/urltestdata.json: something in this environment, not the
  core, changed since 05:39 (not investigated: the pause came first).
- 10:45 PAUSED by the coordinator (2-core limit; max_workers 2, #99 and #101 keep running). The chained ASan+UBSan run
  was stopped before it started (suites.sh killed after the host run had begun; the host run finished on its own).

### #103 resume point (paused 2026-10-24 11:35, worker w-58697c)

- **Done, in the WIP commit on branch viz** ("#103 WIP: ..."): the whole feature as designed in NOTES.md "#103" (design and
  status sections): about:config page, edits (set, reset, remove, add) through browser_config_edit, filter, "settings"
  palette row, the protection (tab_poll_forms page-serial check, no JavaScript in the page, no edit fields in the URL),
  tests (test_about config_view_cases / config_edit_cases / config_security_cases, test_config resolve_names_the_entry,
  test_browser palette_finds_settings), Linux screenshots in reports/about-config/.
- **Security tests' state:** written first and run red against the tree without the page (logs/100252-103-red-before.log:
  about 88/23); green since (about 114/0/0). The attack cases passed before the page existed (nothing to attack); the
  mutation runs make them evidence: serial check removed -> about 99/15, page given JavaScript -> about 111/3
  (logs/102225-103-mutants.log; the script is /tmp/w-58697c/mutant.sh, kept for the resume: copy src+tests, sed one
  guard, build test_about, run; the two sed expressions are the diff lines in that log).
- **Left, in order:** (1) the ASan+UBSan gate on this commit: `HOST_CC=/usr/bin/gcc SANITIZE="-fsanitize=address,undefined
  -fno-sanitize-recover=undefined" tests/run.sh 2>&1 | tee logs/<HHMMSS>-103-asan.log` (out/host-sanitized exists from
  #98). gcc 14 already compiles the changed files with -Wall -Wextra -Werror under -fsanitize (checked 10:14, objects
  only). (2) wpt_fast's /url/failure.html: confirm it is environmental (it fails on main d50f47e too), then re-run the
  host suites; if green, amend nothing: make the next commit "#103: about:config, the settings page" with the counts.
  (3) Optional, per ab-measure: a page-load A/B (tests/measure/load_bench.sh A_KIND=core BEFORE_REV=d50f47e, ~30 min) for
  the normal-path hooks (one 12-byte compare per page decision, one store per show); NOTES "#103 status" says "not
  measured, no claim" until then. (4) The result for the queue: what the page shows, the protection with file:line
  (NOTES "#103 status" lists them), the screenshots, the owner's checklist for Windows and Android.
- **Servers and scratch:** none running. The loopback page server (python http.server 127.0.0.1:18731) was stopped
  (1 before, 0 after); my Linux browsers and private Xvfb :100 stopped (0 left; Xvfb :99 is another worker's, untouched).
  Scratch left on purpose for the resume: /tmp/w-58697c (build-one.sh: one host suite of this tree; mutant.sh; suites.sh:
  host suites then ASan into logs/; one.txt: the WPT list with /url/failure.html); delete it when the item is done. The
  Linux profiles, the page server's site and the d50f47e copy used for the WPT comparison are already deleted. out/host's
  QuickJS objects were rebuilt (they predated quickjs.c); out/browser-dev-linux is a dev build, not a release.

- RESUMED 14:2x by w-9f071a. claude-usage 72 % weekly all-models (guard 85 %). INBOX read to 2026-10-24 11:16 (redroid
  stays stopped; nothing for this item). viz at ba6c5fc (WIP), not merged with main (the coordinator merges). Plan: host
  suites, then ASan+UBSan, on the frozen tree; the url/failure.html question; the result.
- 14:08-14:13 host suites on the frozen tree 496e69b (= ba6c5fc's code) [logs/140858-103-host-tests-2.log]: "suites failed 0", exit 0; clang 22.1.8,
  load 1.4-1.9. about 114/0/0, browser 180/0/0, config 36/0/0, web_globals 398/0/0, layout 237/0/0, windows_compile 42/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, wpt_fast "passed 272 failed 266 skipped 0
  (regressions 0, improved 12)", linux_smoke 25/0/0. /url/failure.html passes here at this load: the earlier 0-subtest
  run was the recorded load flake (#67, c75; seen again this morning at load 6-8 in #101 and #99's runs), not this item.
- 14:13-14:40 gcc 14.2 ASan+UBSan tests/run.sh on the same tree [logs/141311-103-asan.log]: "suites failed 0", exit 0; about 114/0/0, browser
  180/0/0, config 36/0/0, layout 237/0/0, web_globals 398/0/0; the one SEGV report is test_error_log's deliberate crash
  child (test_error_log.c:140); skipped under SANITIZE, standing: linux_smoke, DomTest, BrowserTest, raster_diff.
- 14:40-15:1x page-load A/B (A_KIND=core BEFORE_REV=d50f47e, 15 rounds x 5 loads x 12 sites) [logs/144027-103-load-ab.log, .verdict.txt]: first
  paint 0.977 [0.950, 1.011] vs floor 0.994 [0.966, 1.020], complete 0.985 [0.956, 1.006] vs 1.005 [0.966, 1.030]: within
  noise, every site row too. (JNI counts differ on dotnet's first paint, 42 -> 60, and github by 2: the point where the
  first paint falls, not a call added per page; not investigated.) NOTES "#103 status" updated.
- Scratch removed: /tmp/w-58697c (the earlier worker's; it asked for that at the end), /tmp/w-9f071a-103-gates.sh. #103 done.
### #118 (continued, worker w-9f071a)

- Coordinator: viz (#103, about:config, 3bbb400) merged in the same item, then one set of gates; about and config added
  to the ASan list. Merge commit after compat's: see git log ("#118: merge branch viz"); conflicts only in the
  NOTES/PROGRESS appends; src/c/browser.c, browser_about.c, tests/test_browser.c merged clean.
- 15:13-15:30 host suites on the frozen merged tree 1676999 (compat + viz merged; load 1.7) [logs/151316-118-host-tests.log]:
  "suites failed 0", exit 0; clang 22.1.8. css 33/0/0, selector 100/0/0, style 86/0/0, layout 254/0/0, web_globals
  418/0/0, browser 183/0/0, about 114/0/0, config 36/0/0, media_windows 62/0/0, script_cache 27/0/0, html5lib_tokenizer
  6976/0/60 (standing skips), html5lib_tree 1792/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved
  14)" (no url/failure.html flake, so no rerun), linux_smoke 28/0/0; every other suite 0 failed.
- 15:30-15:58 gcc 14.2 ASan+UBSan tests/run.sh on the same tree [logs/153026-118-asan.log]: "suites failed 1". The asked
  suites are clean: css 33/0/0, selector 100/0/0, style 86/0/0, web_globals 418/0/0, browser 183/0/0, about 114/0/0,
  config 36/0/0; the one SEGV report is test_error_log's deliberate crash child (test_error_log.c:140). The failing
  suite: script_cache "passed 26 failed 1", "FAIL flush_returns_when_paused_mid_job: flush still waiting 2 s after the
  paused writer finished its job (writes then 1, at the end 3)". Run alone 3 more times, also at load 0.9: the same 3/3
  [logs/155432-118-asan-script-cache-rerun.log]. The same test built the same way from pre-merge main 182181c (no file of script_cache or its test differs):
  the same failure 2/2 [logs/155626-118-asan-script-cache-base.log]. So not from these merges; yet #116's ASan run at 13:14 passed it (27/0/0) on that code.
  A timing-sensitive test (a 2 s window, a nice-10 writer, a 10 ms pause race) or a real flush race: its own item, not
  looked into here. Skipped under SANITIZE, standing: linux_smoke, DomTest, BrowserTest, raster_diff, wpt_fast.
- No builds (owner, INBOX 14:15). #118 done.

## #108 (continued; worker w-e3bf35, branch vthread): the merge of main into vthread and its gate

- 14:27-14:30 main moved (#101 Windows media and #102 merged, m53/m54; INBOX 14:15 owner: no builds until the
  coordinator says so, gates as usual). Merged main into vthread: conflicts only in NOTES/PROGRESS (union) and
  src/win32/win32_platform.c (#101's media plugging + this branch's media_threaded: both kept). Main's
  win32_media.c initialises COM in media_ready/audio_open only, and canPlayType's answer is cached from the core
  thread, so decoder_open on the media thread would make MF objects without COM: red test_media_windows
  media_thread_case "opened 1, MF objects made without COM on that thread: 2" (the fake now tracks COM per thread)
  [logs/142915-108-red-media-windows.log]; fix: win32_media_thread_begin (COM on the media thread) plugged as
  Platform.media_thread_begin; green 64/0/0 [logs/142927-108-green-media-windows.log]. No build made (owner's rule):
  the merged tree's gate runs the suites only.
- 14:30-15:42 Gate for the merge on a frozen worktree of the merged tree (4b2360f's tree): tests/run.sh "suites failed
  0", wpt_fast regressions 0, layout 254/0/0, media_windows 64/0/0, windows_compile 43/0/0, media_element 61/0/0,
  linux_smoke 28/0/0 [logs/142956-108-merge-host-suites.log]; ASan+UBSan "suites failed 0"
  [logs/145354-108-merge-asan.log]; TSan media_element 60/0/0, about 72/0/0, browser 179/0/0, 1 report (the
  pre-existing browser.c counter read, as before) [logs/152051-108-merge-tsan.log]. Committed as the merge 4b2360f.
- main moved again during that gate (#118 merged #100 and #103); a trial merge of the current main conflicts only in
  PROGRESS.md (appends); the code merges on its own. Left to the coordinator.
- Cleanup: frozen worktrees removed (out/tmp-w-e3bf35); the Linux binaries the measurements and gates made deleted
  (out/browser-dev-linux, browser-vthread-after-linux, browser-vthread-asan-linux; out/ 63 MB -> the suites' caches);
  scratch /tmp/w-e3bf35-v and /tmp/drive-w-e3bf35-* removed at the end. No numbered build, nothing published.
- Done 15:45. Branch vthread: d8df4f3 (design), 49c4f4c (core), 9632d59 (harness), 8b11ee5 (skins), 4b2360f (merge),
  this PROGRESS commit. INBOX read to 2026-10-24 14:15.

## #120 (worker w-a350e3): merge vthread (#108, media thread) into main; gates only (owner: no builds for a while)

- 16:03 claimed. JOB-RULES.md and INBOX.md read (to 2026-10-24 14:15: no builds; gates as usual); NOTES "#108" (on
  vthread) read; claude-usage 80 % weekly (guard 85 %). #118 was done (15:57), so main was e8a7b4d.
- 16:05 Merge made on a frozen detached worktree of main (out/tmp-w-a350e3/frozen-merge) so main stayed put until the
  gates were green: `git merge --no-ff vthread`, conflict only in PROGRESS.md (appends), both sides kept, vthread's tail
  under "## #108 (continued ...)" so it does not read as #118's; NOTES.md, src/c/browser.c and src/c/browser_about.c
  merged on their own. Merge commit e197b6d (parents e8a7b4d, 00595ff). main fast-forwarded to it at 16:59 after the
  gates below (`git merge --ff-only e197b6d`; main had not moved).
- 16:01-16:26 Host suites on e197b6d's tree (zig cc = clang 22.1.8, openjdk 21.0.12.1; load 1.0-2.3, the layout lane
  compiling beside it): "suites failed 0"; all 44 suites failed 0, among them browser 183/0/0, media_element 61/0/0,
  about 114/0/0, media_android 45/0/0, media_windows 64/0/0, layout 254/0/0, js_workers 50/0/0, windows_compile 43/0/0,
  macos_compile 39/0/0, DomTest 17/0/0, BrowserTest 17/0/0, ShellTest 14/0/0, kagi_stream 2/0/0, raster_diff 6/0/0,
  linux_smoke 28/0/0; wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 14)"; skips: html5lib_tokenizer
  60 (standing), nothing else [logs/160148-120-merge-host-suites.log].
- 16:26-16:54 ASan+UBSan (gcc 14.2.0) on the same tree: "suites failed 0"; 36 suites all failed 0 (browser 183/0/0,
  media_element 60/0/0, about 114/0/0, media_android 45/0/0, media_windows 64/0/0, script_cache 27/0/0). Skipped by name
  under SANITIZE: linux_smoke, DomTest, BrowserTest, raster_diff. wpt_fast and kagi_stream do not run under SANITIZE
  either and run.sh does not say so (it exits at run.sh:173-180, before them): a reporting gap, not fixed here.
  Sanitizer reports: 1, test_error_log's deliberate crash child (test_error_log.c:140), as in #118; UBSan 0, leaks 0
  [logs/162622-120-merge-asan.log]. script_cache's flush test, failing under ASan for #118, passed this time (27/0/0).
- 16:55-16:59 TSan (gcc 14.2.0 -fsanitize=thread, run under `setarch x86_64 -R`; the five suites built with run.sh's
  own lines into out/host-tsan, plus -Wno-error=tsan for error_log.c:229's atomic_thread_fence warning): media_element
  60/0/0, about 114/0/0, browser 183/0/0, media_android 45/0/0, media_windows 64/0/0; "tsan suites failed 0";
  ThreadSanitizer reports: 0 in every suite [logs/165502-120-merge-tsan.log: summary, then each suite's full output,
  then the script]. Known pre-existing item, named and not fixed (brief): browser_counters (src/c/browser.c:1622-1624)
  copies browser->counters without the inbox lock while post() (browser.c:103) increments counters.posts under it
  from other threads; test_browser.c:845 counters_of reads it. #108's TSan runs reported it once; this run did not
  (TSan only reports a race whose two accesses it sees within its history, so one clean run is not proof).
- No builds (INBOX 14:15). Nothing published. Cleanup: the frozen worktree and its out/ removed after this commit.

## #115 (worker w-9f071a): taps land on invisible things: pointer-events and visibility in hit testing (branch layout)

- Claimed 16:1x. claude-usage 80 % weekly (guard 85 %). INBOX read to 2026-10-24 14:15 (no builds). The owner's screenshot
  committed (802bc2c). Kagi's own CSS (tests/fixtures/sites/kagi-serp.2.css, the saved copy): the lens dropdown list
  .k_ui_dropdown_data_list is display:none until .k_ui_dropdown[aria-expanded=true]; Kagi's other hidden menus
  (._0_more_search_bangs_list_box, the bangs form) are visibility:hidden;opacity:0;pointer-events:none. Cause (facts):
  layout.c's hit test recorded the last line item under the point and the first block around it with no regard to
  visibility or pointer-events (layout.c, the two `hit_testing &&` records in the line pass and layout_block); no
  pointer-events anywhere in css.c/style.c/layout.c. So a hidden positioned menu over results (laid out after them) took
  the tap. Not reproduced live (the owner's Kagi session is not ours; no live run yet).
- RED [logs/*-115-hit-red.log]: tests/test_layout.c test_hit_pointer_events: "FAIL
  hit_skips_pointer_events_none_menu_over_results: hit node 9, wanted 6 (#r)", "FAIL hit_skips_visibility_hidden_dropdown:
  hit node 9, wanted 6 (#r)"; guards that already pass: a visible child of a hidden parent takes taps, pointer-events:auto
  under none takes taps, an SVG pointer-events value is auto for a box, opacity 0 still takes taps, a pointer-events:none
  empty block passes the tap to the block under it. "suite layout: passed 258 failed 2 skipped 0".
- Fix: pointer-events parsed (css.h CSS_POINTER_EVENTS, inherited; none, auto and SVG's values, which act as auto for a
  box; getComputedStyle answers none/auto), ComputedStyle.pointer_events_none; layout.c takes_taps() gates both hit
  records. GREEN [logs/*-115-hit-green.log]: "suite layout: passed 260 failed 0 skipped 0".
- Paint order, RED [logs/160303-115-hit-order-red.log]: placement and z-index order already held for text (positioned boxes are laid out after the
  flow, lowest z-index first: layout_deferred), but "FAIL hit_positioned_empty_overlay_over_flow_text: hit node 6, wanted 8
  (#m)": any line item beat any block, so an empty positioned overlay (a backdrop that closes a menu, a click catcher) let
  the tap through to the text under it. Fix: hits carry the layer they were made in (0 the flow, then one per deferred box
  in its z order); a higher layer wins whatever its kind; within a layer the old rules (the last item, else the deepest
  block). GREEN [logs/160411-115-hit-order-green.log]: "suite layout: passed 264 failed 0 skipped 0".
- Gates on the frozen tree: host suites [logs/160437-115-host-tests.log]: "suites failed 0", exit 0; layout 264/0/0, style 86/0/0, css 29/0/0,
  selector 69/0/0, web_globals 398/0/0, browser 179/0/0, html5lib 6976/0/60 and 1792/0/0, wpt_fast "passed 272 failed 266
  skipped 0 (regressions 0, improved 12)", linux_smoke 25/0/0. gcc ASan+UBSan on layout/style/css/selector: 264/0/0,
  86/0/0, 29/0/0, 69/0/0, no report [logs/162814-115-asan.log].
- Kagi: the logged-in results page is the owner's, not ours, so no live run of it; kagi.com's public home has no lens
  selector. The saved SERP fixture through site_probe [logs/163203-115-kagi-fixture-probe.log]: "hidden-or-none boxes 0, probed 0" (the closed lens list is
  display:none there), so the owner's exact element is not reproduced; the fix covers the kinds of box Kagi hides menus
  with. Layout A/B [logs/163222-115-layout-ab.log + verdict]: all rows within noise. NOTES "#115". #115 done (no build: owner, INBOX 14:15).

## #123 (worker w-9f071a): the prelude's internal tasks no longer go through the page's setTimeout (branch wa)

- Claimed 16:4x. claude-usage 82 % weekly (guard 85 %). INBOX read to 2026-10-24 14:15 (no builds). Phase 0: main merged
  into wa (clean). 
- RED [logs/*-123-red.log, then the final test text against the old src/js: logs/*-123-red-final-tests.log]:
  tests/test_web_globals.c test_internal_tasks_ignore_page_timers: a page replaces setTimeout/setInterval/clearTimeout/
  queueMicrotask/requestAnimationFrame with no-ops, then MessagePort, window.postMessage, an inserted script with an empty
  src, location.hash, PerformanceObserver (mark), input.select(), dialog.close(), selectionchange, a Worker that cannot
  start, AbortSignal.timeout(0); plus #114's scheduler-on-MessageChannel fixture. Old JS: "suite web_globals: passed 420
  failed 12 skipped 0" (every case, and the prelude called the page's setTimeout).
- Fix: prelude.js intrinsics capture the C setTimeout/clearTimeout before any page script (beside the Promise ones);
  every internal task uses them: prelude.js (hashchange, PerformanceObserver delivery, requestIdleCallback and
  cancelIdleCallback, window.postMessage, the inserted-script queueTask), messaging.js (MessagePort delivery), selection.js
  (selectionchange), forms.js (select, dialog close), worker.js (start failure), net.js (AbortSignal.timeout, XHR's async
  failure, EventSource's reconnect timer); those modules now get `intrinsics` in their shared object. Found on the way:
  an empty src attribute fetched the document's own URL as a script (script.src resolves '' to it); now it is the error
  event HTML asks for. GREEN [logs/*-123-green.log]: "suite web_globals: passed 432 failed 0 skipped 0".
- 17:22 usage weekly all-models 84 % (guard lifted for #123 by owner 17:10 via coordinator; still recorded). ASan run in progress since 17:02.
- Host suites [logs/164101-123-host-tests.log; clang 22.1.8, openjdk 21.0.12.1]: "suites failed 0", exit 0. web_globals
  432/0/0, js_dom 93/0/0, js_timers 30/0/0, js_events 45/0/0, js_scripts 34/0/0, js_forms 43/0/0, js_frames 49/0/0,
  js_workers 50/0/0, browser 183/0/0, about 114/0/0, media_element 38/0/0, script_cache 27/0/0, linux_smoke 28/0/0;
  "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 14)"; html5lib_tokenizer 6976/0/60 (the
  standing 60), html5lib_tree 1792/0/0.
- ASan+UBSan [logs/170246-123-asan.log; gcc 14.2.0]: "suites failed 1", and that one is script_cache 26/1/0,
  flush_returns_when_paused_mid_job, the pre-existing ASan failure recorded in main's PROGRESS (3875, 5041, 5500); rerun
  5/5 the same [logs/172758-123-asan-script-cache-rerun.log]. #123 touches no C. Every suite #123 touched is clean under
  ASan: web_globals 432/0/0, js_dom 93/0/0, js_timers 30/0/0, js_events 45/0/0, js_scripts 34/0/0, js_forms 43/0/0,
  js_frames 49/0/0, js_workers 50/0/0, browser 183/0/0, about 114/0/0. error_log 19/0/0 (its SEGV is the deliberate
  crash child). Skipped under SANITIZE by design: linux_smoke, DomTest, BrowserTest, raster_diff.
- No builds (INBOX 14:15). Not pushed. Next: #121 merges wa and layout before its gates.
- 17:4x found during the result write-up: the worker scope (workerscope.js) loads net, messaging and worker without `intrinsics`, so 9f1cf6e broke MessageChannel, AbortSignal.timeout, XHR failure and nested-worker failure INSIDE workers (TypeError "cannot read property 'setTimeout' of undefined"); js_workers had no such case. RED [logs/*-123-worker-red.log]: test_js_workers.c test_internal_tasks_ignore_worker_timers "passed 51 failed 4". Fix: workerscope.js keeps its own setTimeout/clearTimeout as intrinsics (right after defining them, before the worker script runs) and passes intrinsics to net, messaging, worker. GREEN [logs/*-123-worker-green.log]: "suite js_workers: passed 55 failed 0 skipped 0". Usage 84 %. Rerunning host suites + js_workers under ASan.
- Gates after the worker fix: host [logs/173159-123-host-tests-2.log; clang 22.1.8, openjdk 21.0.12.1] "suites failed 0",
  exit 0; js_workers 55/0/0, web_globals 432/0/0, every other suite as in the first run; "suite wpt_fast: passed 273
  failed 265 skipped 0 (regressions 0, improved 14)". ASan+UBSan js_workers [logs/173552-123-asan-js-workers.log; gcc
  14.2.0]: "suite js_workers: passed 55 failed 0 skipped 0". EventSource's reconnect timer (net.js) has no test with
  swapped timers: it needs a live stream fixture; same intrinsic as the covered net.js sites.

## #121 (worker w-9f071a): release after the merges: layout (#115) and wa (#114, #123) into main, gates, APK m55, exe m56, Linux m57

- Claimed 17:38. claude-usage 84 % weekly all-models (guard lifted for #121 by the owner 17:10, INBOX 7a10e11; still
  recorded at each long step). INBOX read to 17:10. Main before the merges: 7a10e11 (the layout A/B's A). compat, viz,
  vthread already in main (0 commits outside it each).
- Merged: 0107789 layout (#115) and 4a5e8cf wa (#114 report and fixture, #123 timer fix). Conflicts: NOTES.md and
  PROGRESS.md appends only (both sides kept; the merged sections placed before this one). src/c/css.c, layout.c and
  tests/test_layout.c auto-merged.
- 17:41 gates started on the frozen worktree out/tmp-w-9f071a/frozen (4a5e8cf): host suites, then ASan+UBSan (all C suites), then TSan (browser, media_element, about); usage weekly 84 %.
- 17:41-18:02 Phase 1 host suites on the frozen merged tree 4a5e8cf [logs/174112-121-host-tests.log] (load 0.30 at start; clang 22.1.8; openjdk 21.0.12.1): "suites failed 0", exit 0.
  layout 265/0/0, css 33/0/0, style 86/0/0, selector 100/0/0, web_globals 432/0/0, js_workers 55/0/0, js_dom 93/0/0,
  browser 183/0/0, media_element 61/0/0, about 114/0/0, media_windows 64/0/0, media_android 45/0/0, script_cache 27/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, ShellTest 14/0/0, DomTest 17/0/0, BrowserTest
  17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 14)" (no url/failure.html flake, so no
  rerun), kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 28/0/0. Usage 84 %.
- 18:02-18:28 ASan+UBSan on the same frozen tree [logs/180245-121-asan.log] (gcc 14.2.0): "suites failed 1", exit 1. The
  one failure is script_cache 26/1/0, flush_returns_when_paused_mid_job ("flush still waiting 2 s after the paused writer
  finished its job"), the known one (#122, held); rerun alone once [logs/*-121-asan-script-cache-rerun.log]: the same,
  "suite script_cache: passed 26 failed 1 skipped 0". Every suite the merges touched is clean: layout 265/0/0, css 33/0/0,
  style 86/0/0, selector 100/0/0, forms 62/0/0, web_globals 432/0/0, js_dom 93/0/0, js_lifetime 22/0/0, js_timers 30/0/0,
  js_events 45/0/0, js_scripts 34/0/0, js_forms 43/0/0, js_frames 49/0/0, js_workers 55/0/0, browser 183/0/0,
  media_element 60/0/0 (61 on the host: threaded_huge_append_keeps_pictures is a time bound compiled out under
  sanitizers, tests/test_media_element.c:571), about 114/0/0. The one ASan SEGV report is test_error_log's deliberate crash
  child (tests/test_error_log.c:140). Skipped under SANITIZE by design: linux_smoke, DomTest, BrowserTest, raster_diff.
- 18:28-18:31 TSan (gcc 14.2.0 -fsanitize=thread -Wno-error=tsan, under setarch x86_64 -R; run.sh's own source lists)
  [logs/182808-121-tsan.log]: browser 183/0/0, media_element 60/0/0, about 114/0/0; "tsan suites failed 0";
  ThreadSanitizer reports 0 in each.
- 18:3x usage weekly all-models 85 % (guard lifted for #121, owner 17:10). Phase 2 started on the frozen tree: Speedometer, layout A/B (base 7a10e11, out/tmp-w-9f071a/base; hackernews wikipedia kagi marginalia, 15 rounds), prelude A/B (base 7a10e11, 15 rounds).
- 18:33-18:39 Speedometer run INVALID [logs/183301-121-speedometer.log]: tests/fixtures/speedometer is untracked (gitignored)
  in main, so the frozen worktree had none; speedometer-suites.sh:16 could not cd there, no server came up and every
  workload read "no client" while waiting out its 180 s. The coordinator stopped it. Rerun below with main's fixtures
  symlinked into the frozen copy.
- 18:39-18:40 layout A/B [logs/183939-121-layout-ab.log + -verdict.log]: all 12 rows within noise, "gate hackernews layout:
  PASS"; but built with /usr/bin/gcc (layout_ab.sh's default; HOST_CC was not set), not clang as #100/#115 measured.
  Rerun with HOST_CC=~/tools/bin/cc below. Prelude A/B [logs/184054-121-prelude-ab.log + -verdict.log; clang 22.1.8]:
  navigate within noise on both pages (-0.6 %, -0.1 %, floor +-1.6 %); "touched" example.com faster by 4.5 %,
  google-home-tr slower by 1.7 % (A/A +0.5 %). Opposite signs on the same change: rerun once to see if either holds.
- 18:42-18:44 layout A/B, clang 22.1.8 (HOST_CC=~/tools/bin/cc) [logs/184255-121-layout-ab-clang.log + -verdict.log]: "gate
  hackernews layout: PASS"; 10 of 12 rows within noise; marginalia style +1.5 % (floor +-1.1 %) and total +1.3 % (floor
  +-1.0 %) SLOWER; kagi style +1.1 % (floor +-1.2 %) within noise. Third run, clang [logs/*-121-layout-ab-clang-2.log +
  -verdict.log]: "gate hackernews layout: PASS"; kagi style +1.5 % (floor +-1.3 %) and total +1.4 % (floor +-1.0 %)
  SLOWER; marginalia style +0.6 % (floor +-1.8 %) within noise. Hackernews and wikipedia within noise in all three runs.
  Recorded as a cost in NOTES "#121".
- Prelude A/B second run [logs/*-121-prelude-ab-2.log + -verdict.log; clang]: navigate within noise on both pages (-0.3 %,
  floor +-3.1 %; -0.1 %, floor +-1.7 %); example.com "touched" faster by 5.4 % again; google-home-tr "touched" +1.0 %,
  within noise (floor +-4.5 %). The first run's google +1.7 % did not repeat: no prelude cost shown.
- 18:44-18:45 Speedometer, with the fixtures symlinked [logs/*-121-speedometer-2.log]: 20 of 20 workloads "done true"
  with "no error", every step finished (3/3; the two Editor workloads 2/2). The log ends "exit 1": that is the script's
  last pipeline (a grep that finds no error lines, under pipefail), as in m49's run [logs/115451-99-speedometer.log].
- 18:46 Phase 3 started in main (code = 4a5e8cf; scripts/build.sh now names m55, versionCode 45, 0.55.0-m55): APK m55, exe m56, Linux m57, checks, linux_smoke against m57. Usage 85 % (guard lifted for #121).
- 18:46 m55 (APK): out/browser-m55.apk 5039828 B, sha256 c704ab5c04bc065109ebbc51c3484cb225278f0def17db5c115c43d1df0d9c22,
  versionCode 45, versionName 0.55.0-m55 [logs/184640-121-build-m55.log]; check.sh "checks passed 30 failed 0"
  [logs/184748-121-check-m55.log]. Page download-page/index.html with notes-m55.html (m49's page kept as index-m49.html)
  [logs/*-121-download-page-m55.log]; verify-download-page.py "OK" [logs/*-121-verify-page-m55.log].
- 18:47 m56 (exe): out/browser-m56.exe 3435520 B, sha256 d4e12df907986676ba9be89ac67a8f818e530f77e6cb943ef3e82543893713dc,
  zig 0.17.0 -O2 [logs/184749-121-build-windows-m56.log]; check-windows.sh "checks passed 8 failed 0"
  [logs/184837-121-check-windows-m56.log]. Page download-page/index-windows.html with notes-m56.html (m53's page kept as
  index-windows-m53.html) [logs/*-121-download-page-m56.log]; verify-download-page.py "OK" [logs/*-121-verify-page-m56.log].
- 18:48 m57 (Linux, for local use): out/browser-m57-linux 2914024 B, sha256
  ce1791ecda7b271fb672f2bd527cfc71b3135b33a541429ce3cc1d8ae25d28da (clang 22.1.8 -O2) [logs/184838-121-build-linux-m57.log];
  check-linux.sh "checks passed 9 failed 0" [logs/184922-121-check-linux-m57.log]; linux_smoke against it "suite
  linux_smoke: passed 28 failed 0 skipped 0" [logs/184922-121-smoke-m57.log]. No Linux download page.
- All three built at a8affef (code = 4a5e8cf, the gated tree) with only scripts/build.sh's number changed. Nothing run on a
  phone or on Windows; redroid not touched. Not published: the coordinator verifies and asks the peer session to
  republish. Usage 85 %. INBOX read to 17:10.
- Cleanup: the frozen and base worktrees (out/tmp-w-9f071a) removed; main's tests/fixtures/speedometer untouched; redroid "State: STOPPED" (not used). #121 done.

## #124 deepmind.google genie-4 crash / OOM (worker w-8050d1, branch oom, worktree ~/projects/browser-wt/oom)
- 23:40 usage weekly all-models 13 %. INBOX read to 2026-10-24 17:10 (nothing newer). Worktree from main f8d58f2.
- Page: 224 KB HTML, 21 <video> (17 distinct webm, 1920x1080 VP9, 2.7-19.5 MB each, ~118 MB total), one YouTube embed iframe.
- 23:43 Linux dev build [logs/234256-124-build-linux-dev.log]. Run 1 under a 1.8 GB cgroup cap (systemd-run scope, swap 0):
  the browser died after ~13 s with cgroup peak 1000 MB, oom_kill 0: not an OOM kill. Crash log in the profile: "native crash: signal 11".
- 23:48 -O1 -g build [logs/234631-124-build-linux-dbg.log] under gdb [logs/234835-124-gdb-run1.log]: SIGSEGV in url_data_bytes
  <- prepare_subresources (src/c/browser_load.c:272) <- frame_document_answer (:725) <- load_answer (:803).
  gdb dprintf trace [logs/235029-124-gdb-run2.log]: load_frame twice for the same frame (YouTube embed URL, then the same URL with
  &playsinline=1); BOTH answers reach the same (newer) PageLoad: frame_load_of (browser_load.c:553) matches frame+generation only,
  so the second answer re-parses into a load that already parsed: parse() (:139-157) pushes a new script array sized for the new
  count but script_count keeps the old count -> writes past the array, then garbage script->text -> SIGSEGV. The older load never
  hears its answer and stays in tab->frame_loads until the page dies.
- 23:54 red test tests/test_browser.c network_cases "frame_renavigated_before_answer_*" (/frame-twice, /frame-doc): SIGSEGV at the same
  frame, browser_load.c:272 [logs/235441-124-red-test-browser.log].
- 23:56 fix: src/c/browser_load.c load_frame (supersede the frame's in-flight load; number each frame load),
  frame_load_of (+serial), start_sheets/start_scripts/load_frame (spec.version = load->frame_serial);
  src/c/browser_internal.h (PageLoad.frame_serial, BrowserTab.frame_load_serial). test_browser 185/0/0 with the two new
  checks passing [logs/235615-124-green-test-browser.log].
- 23:58-00:03 fixed Linux build [logs/235654-124-build-linux-dev-fixed.log] on the live page under the 2.2 GB cap: alive
  after 266 s (90 s sitting, 40 x 5 wheel steps, 30 s more). RSS levels at ~1.57 GB from 60 s
  [logs/235800-124-rss-fixed-sit-scroll.txt]; JS heap 33.6 MB, arenas 75.2 MB, images 0 at every checkpoint
  [logs/235800-124-heap-fixed-sit-scroll.txt]; about:media: 14 VP9 1080p decoders open, 13 playing, 12 of them offscreen
  [logs/000400-124-about-media-fixed.txt]. Per-player cost: N=1 127 MB, N=4 356 MB -> ~76 MB per 1080p player
  [logs/000600-124-rss-{1,4}-videos.txt]. NOTES "#124".
- 00:07 usage 14 %. Gates started: tests/run.sh [logs/000753-124-host-tests.log].
- 00:08-00:27 host suites [logs/000753-124-host-tests.log] (clang 22.1.8; openjdk 21.0.12.1): "suites failed 0", exit 0.
  browser 185/0/0 (183 + the 2 new checks), layout 265/0/0, js_frames 49/0/0, js_seam 43/0/0, web_globals 432/0/0,
  media_element 61/0/0, about 114/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0,
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0,
  improved 14)", linux_smoke 28/0/0; no other skips.
- 00:28 ASan+UBSan (gcc 14.2.0) test_browser [logs/002847-124-asan-browser.log]: "suite browser: passed 185 failed 0 skipped 0",
  no sanitizer report. 00:31 TSan (gcc -fsanitize=thread, setarch -R) test_browser [logs/003059-124-tsan-browser.log]:
  185/0/0, ThreadSanitizer warnings 0. Only browser_load.c / browser_internal.h changed, so only test_browser was sanitized.
- 00:33 Speedometer [logs/003313-124-speedometer.log]: 20 of 20 workloads "done true", "no error" (its runner loads each
  workload in an iframe, so the frame path ran 20 times); "exit 1" is the script's last grep, as in #121.
- A/B: not run. The change adds a walk over the tab's in-flight frame loads per frame navigation (usually 0-2 entries)
  and one compare per frame answer; the main document path is untouched. Decision recorded here, not measured.
- No APK/exe/Linux release built (brief: not unless the owner says so). Usage 14 %.

## #125 Wikipedia (Vector 2022) unstyled on Windows m56 (worker w-8050d1, branch wiki, worktree ~/projects/browser-wt/wiki)
- 00:34 usage 14 %. INBOX read to 2026-10-24 17:10. Linux dev build [logs/003444-125-build-linux-dev.log].
- Linux on the live page: HTTP 403 "Please respect our robot policy" for the document (curl with the same UA and headers
  gets 200; `openssl s_client -alpn http/1.1` gets 403, without ALPN 200): Wikimedia refuses the Linux skin's TLS
  ClientHello (OpenSSL + ALPN http/1.1 only), not the UA. Windows (WinHTTP) gets the page. Noted, not fixed here.
- Saved copies (curl, 2026-10-28): /wiki/Videodrome is byte-identical under the honest and the Chrome UA (321557 B, same two
  load.php links, skin=vector-2022): the UA flip cannot matter. Served on loopback, the Linux build shows the owner's
  screenshot exactly (boxed logo text, "accoun/t", contents list with "Toggle ... subsection" buttons, black box in search).
- Sheets: both load.php ...only=styles requests answered 200 and are applied: probe_page with the saved sheets applies the
  first rule of sheet 0 (.mw-ref-follow{display:none}), the last rules of sheet 0 (.cdx-message+.cdx-message) and of
  sheet 1 (#firstHeading{margin:0}); on the page, .client-js .vector-toc .vector-toc-toggle{display:block} and the
  toggle's position:absolute;left:calc(-11px) take effect. The CSS is fetched, parsed to the end and applied.
- What breaks is layout: (1) display:grid is laid out as a block (src/c/style.c:2640-2645 "grid: block for now"): Vector's
  .mw-header (logo | search+links) and .mw-page-container-inner (contents | article, inside @media min-width:1120px) stack,
  so the article starts below the whole contents list; (2) the logo is <img src=*.svg>: alt text in a box (no SVG images);
  (3) a <button> with element children is drawn as its text label (Codex's visually-hidden span + span label shows);
  (4) the user links break mid-word.
- 00:49 red tests tests/test_layout.c test_grid: 5 of 6 FAIL [logs/004917-125-red-test-layout.log].
- 00:55 fix A, grid: src/c/style.h (GridSize/GridTrack/GridTracks/GridAreas/GridStyle; ComputedStyle.grid, .grid_style),
  src/c/css.h + css.c (grid-template-columns/-rows/-areas, grid-template, grid-area, grid-row, grid-column, *-start/-end),
  src/c/style.c (grid_size, grid_track, grid_track_list, grid_area_map, grid_parsed cache, intern_grid, grid_line,
  grid_template_shorthand, apply_grid; display:grid sets ComputedStyle.grid), src/c/layout.c (layout_grid and helpers,
  dispatched from layout_block). test_grid 6/6 pass, layout 271/0/0 [logs/005630-125-test-layout-grid.log].
- 00:59 fix B: layout_block took the list branch for <ul>/<ol>/<menu>/<dir> before the flex branch, so a list with
  display:flex stacked its items (every Vector menu: Article|Talk, Read|Edit|View history, the user links). Red
  test_list_as_flex 2 FAIL [logs/005940-125-red-test-layout-list.log]; fixed (flex/grid containers first); layout 273/0/0
  [logs/005959-125-green-test-layout.log]. Screens of the saved page: /tmp only (article beside the contents, tabs and
  user links in rows).
- Remaining on the page: logo (SVG <img>), "Toggle ... subsection" labels (<button> children), the black box (see below),
  the header still wraps (the search box's input has width:100%, and a percentage width counts as the whole unbounded
  width in max-content measures: content_width_for, src/c/layout.c:3212).
- 01:01 host suites on A+B started [logs/*-125-host-tests-ab.log].
- 01:02-01:22 host suites on A+B [logs/010227-125-host-tests-ab.log]: "suites failed 1": css property_lookup, whose check
  used grid-template as its example of an unknown property; now mask-image is the unknown one and grid-template must be
  CSS_GRID_TEMPLATE (tests/test_css.c test_inline). css 33/0/0 after. Every other suite as in #121 (wpt_fast passed 273
  failed 265, regressions 0, improved 14).
- 01:23 ASan+UBSan css 33/0/0, style 86/0/0, layout 273/0/0, selector 100/0/0, forms 62/0/0 [logs/012342-125-asan-core.log].
- 01:27 layout A/B 1 (A+B vs f8d58f2, clang 22.1.8, 15 rounds, load 1.1) [logs/012732-125-layout-ab.log + -verdict.log]:
  hackernews within noise (gate PASS); wikipedia layout +2.5 % (floor 1.6); kagi layout +45.5 % (513 -> 747 us; frame
  list identical, 23244 B). Kagi's grids (one general, three single-column) cost item measures.
- 01:29 single-column fast path in layout_grid (item k is row k, laid out once), fr tracks skip the max-content measure,
  auto tracks stretch over the leftover when there is no fr track (CSS Grid "stretch auto tracks"); test
  grid_single_column_row_gap; layout 274/0/0.
- 01:30 fix C, black box in the search field: Codex's icon is `@supports (mask-image: none) { background-color:
  currentColor; mask-image: url(...) }` with a `@supports not (...)` fallback; src/c/css.c took every @supports as true
  unless it began with "not", so the mask branch's solid background drew and the fallback never applied. Now
  supports_condition evaluates not/and/or, a declaration is true when the property is known (css property table), selector()
  true, anything else false. Red: tests/test_css.c supports_conditions_evaluated against the base css.c: 134568 instead of
  23568 [logs/013117-125-red-test-css-supports.log]; green css 34/0/0.
- 01:32 fix D, diff.wikimedia.org "Node.execCommand is not a function": wpdiscuz-combo.min.js line 4 col 134643 is
  document.execCommand("enableObjectResizing", !1, !1) at DOMContentLoaded (Quill). src/js/prelude.js: execCommand and
  queryCommandSupported/Enabled/State/Indeterm answer false, queryCommandValue "". Red web_globals 432/1/0
  [logs/013211-125-red-test-web-globals.log], green 433/0/0 [logs/013237-125-green-test-web-globals.log].
- 01:34 the saved Videodrome page with A-D: article beside the contents, tabs and user links in rows, no black box
  [logs/013400-125-videodrome-after.png]. Left: SVG logo, button labels, header wrap.
- 01:34 layout A/B 2 (A-D) [logs/013422-125-layout-ab-2.log + -verdict.log]: hackernews layout +2.4 % (floor 1.5) -> gate
  FAIL; wikipedia layout +4.8 %, total +1.8 %; kagi layout +17.4 % (514 -> 604 us); marginalia within noise. HN's display
  list is byte-identical (29788 B); rerun to see whether it holds.
- 01:36 layout A/B 3 (A-D again) [logs/013640-125-layout-ab-3.log + -verdict.log]: hackernews layout +1.5 % (floor 3.0)
  within noise, gate PASS; wikipedia layout +3.0 % (floor 2.5) SLOWER; kagi layout +15.3 % (floor 4.7) SLOWER; marginalia
  layout +1.9 % (floor 0.9) SLOWER; every total within noise. Recorded as a kept cost in NOTES "#125".
- 01:37 host suites on A-D [logs/013730-125-host-tests.log] (clang 22.1.8; openjdk 21.0.12.1): "suites failed 0", exit 0.
  layout 274/0/0, css 34/0/0, style 86/0/0, selector 100/0/0, forms 62/0/0, js_dom 93/0/0, web_globals 433/0/0, browser
  183/0/0, media_element 61/0/0, about 114/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0,
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0,
  improved 14)", raster_diff 6/0/0, linux_smoke 28/0/0.
- 01:45 ASan+UBSan (gcc 14.2.0) css 34/0/0, style 86/0/0, layout 274/0/0, selector 100/0/0, forms 62/0/0, web_globals
  433/0/0, js_dom 93/0/0, no reports [logs/014543-125-asan.log].
- 01:52 tests/fuzz.sh 60 (seed 1793141533) [logs/015213-125-fuzz.log]: fuzz_html aborted "depth past the cap at node
  1919" (tests/fuzz_html.c:346, the DOM depth invariant). Same seed against the base tree f8d58f2 (main) aborts the same
  way; seeds 1793141532/34 pass there: a pre-existing html_tree/dom finding, not from this item. Not fixed; queued as a
  note in the result. Rerun with seed 1793141534 on this tree [logs/*-125-fuzz-2.log].
- 01:55 fuzz, seed 1793141534, 60 s each [logs/015514-125-fuzz-2.log]: fuzz_html, fuzz_css, fuzz_image, fuzz_js, fuzz_media
  mp4/webm/mp3 "crashes 0"; exit 0.
- 02:06 Speedometer [logs/020641-125-speedometer.log]: 20 of 20 "done true", 20 "no error"; "exit 1" is the script's last grep.
- 02:07 prelude A/B (base f8d58f2, 15 rounds; load 4.5, other jobs' JVMs running) [logs/*-125-prelude-ab.log, -2.log +
  verdicts]: navigate within noise on both pages; "touched" (location.href + new MutationObserver) +4-6 % in both runs
  (floor 5.7-8.8 %), example.com touched one 64 KB arena chunk more. The six execCommand functions then share one
  function object: third run [logs/*-125-prelude-ab-3.log + verdict] within noise on every row (+0.7, +2.5, -0.8, +0.8 %;
  floors 5.4-8.8 %). web_globals 433/0/0 with that version [logs/*-125-web-globals-shared.log].
- 02:10 before screenshot with main's layout (the oom worktree's binary) [logs/003900-125-videodrome-before.png].
- Commits on branch wiki: 7948e23 grid, be54a19 flex/grid lists, 502fdcd @supports, then execCommand + PROGRESS/NOTES.
  No APK/exe/Linux release built (brief). Usage 15 %.

## #126 open-slum.org sites on the Linux build (worker w-6193ab, branch slum, worktree ~/projects/browser-wt/slum)
- 02:19 usage 18 % weekly. INBOX read to 2026-10-24 17:10. Branch slum from main f8d58f2; merged oom (8f18904) and wiki
  (c27de7b, PROGRESS/NOTES append conflicts kept both sides). SITES-slum.md: 32 domains in 6 groups with open-slum's
  status and protection type (72a2122); snapshot logs/021909-126-open-slum-snapshot.html.
- 02:21 Linux dev build for testing only (not a release) [logs/021929-126-build-linux-dev.log]; harness scripts in
  /tmp/slum-work (probe-site.sh: fresh browser per URL via scripts/drive-linux.sh, private Xvfb; probe-search.sh: focus,
  synthetic typing, Return). Front pages [logs/022331-126-fronts-before.log, logs/126-sites/*-front.*]; curl/openssl
  reference [logs/022258-126-curl-reference.log]: no TLS refusals. Rows in SITES-slum.md (0677904).
- 02:41 cause "host not lowercased" (Randombook.org blank): red url 92/5 [logs/024049-126-red-test-url.log], fix
  src/c/url.c lower_host, green url 97/0, browser 185/0, about 114/0 (0fdf159).
- 02:43 cause "document.forms[id]" (libgen x5): red web_globals 433/1 [logs/024226-...], fix src/js/prelude.js
  addNamedEntries, green 434/0, js_dom 93/0 (18fbf87).
- Found: no keydown/keypress/keyup is ever dispatched (only input/change): Vue/React searches bound to Enter do nothing
  (libgen.pw family). Next.
- 02:52 cause "no key events on Enter" (libgen.pw/.me/.xyz/randombook searches, memoryoftheworld search): red js_forms
  43/2 [logs/025154-...], fix js_dom_dispatch_key + js_tab_enter, green 45/0 (1b70568). Live: all five searches work
  with the rebuilt binary [logs/025420-126-build-linux-dev-2.log, logs/*-126-searches-spa-after.log].
- 03:06 cause "nested block right frame not measured" (libgen NEW/S x5): red layout 274/2, fix layout_block
  measures_frame + Layout.subtree_root, green 276/0 (b012b98).
- 03:07 cause "SVGAnimatedString missing" (fmhy): red web_globals 434/1, green 435/0 (b71b7ee).
- 03:10 cause "selector list > 16" (GitLab): red js_dom 94/1, fix QuerySelectors split in js_dom.c, green 95/0 (this commit).
- Not fixed, follow-ups: DiamWall (4 sites, HTTP 513 challenge; curl probing of the challenge was refused by the
  permission classifier, so I stopped there), DDoS-Guard JS challenge needs WebSocket (annas search x3), Turnstile on
  welib search, ALTCHA on sci-hub search (x4, to check), liber3 pbkdf2 >20 s in QuickJS, SVG <img>.
- 03:14-03:36 more causes: shadow <style> (3bf81f3, cf3b606), outerHTML (c307991, setter moved to C in 51f58ed),
  aspect-ratio (a3e4dd3). Each red then green, logs in the commit bodies.
- 03:39 host suites [logs/033925-126-host-tests.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0"; layout 280/0/0,
  web_globals 439/0/0, js_dom 95/0/0, js_forms 45/0/0, url 97/0/0, html5lib_tokenizer 6976/0/60 (standing skips),
  html5lib_tree 1792/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 14)", linux_smoke 28/0/0.
- 03:40-04:25 after-run of all 32 fronts + 21 searches [logs/*-126-sites-after.log, logs/126-sites-after/]; SITES-slum.md (4fb3237).
- 04:07 ASan+UBSan all suites (gcc 14.2.0) [logs/040756-126-asan.log]: "suites failed 0"; the one ASan SEGV report is
  test_error_log's deliberate crash child (tests/test_error_log.c:140), as designed.
- 04:39 layout A/B x2 [logs/043959-126-layout-ab.log, 044140-...-2.log]: gate hackernews PASS; all within noise in run 2.
- 05:04 Speedometer [logs/050405-126-speedometer.log]: 20/20 "done true", 20 "no error" (fixture symlinked from the main tree).
- 05:15-05:50 prelude A/B x4 + variant: see NOTES #126. No APK/exe/Linux release built (brief). Usage 19-20 %.

## #127 offscreen muted autoplay video pause as a setting (worker w-6193ab, branch vidpause, worktree ~/projects/browser-wt/vidpause)
- 06:00 usage 21 %. INBOX read to 2026-10-24 17:10. Phase 0 on main a1f6662 (branch vidpause = a1f6662, untouched)
  [logs/052002-127-host-tests-main.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0"; "suite wpt_fast: passed 273 failed 265 skipped 0
  (regressions 0, improved 14)"; html5lib_tokenizer 6976/0/60 (standing skips), every other suite 0 skipped.
- 05:45 red media_element 67/3/0 [logs/054516-127-red-test-media-element.log]; feature 0702e95; green 71/0/0
  [logs/055045-127-green-test-media-element.log], browser 185/0/0, about 114/0/0, config 36/0/0.
- 05:58 genie-4 on the Linux dev build (testing only) [logs/*-127-build-linux-dev.log]: on 850 MB plateau, 1 of 16 playing;
  off 1541 MB, 13 playing [logs/*-127-genie-rss-{on,off}.txt]. NOTES "#127".
- 06:02 host suites [logs/060240-127-host-tests.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0"; media_element 71/0/0; "suite wpt_fast:
  passed 273 failed 265 skipped 0 (regressions 0, improved 14)"; html5lib_tokenizer 6976/0/60 standing skips.
- 06:11 ASan+UBSan all suites [logs/061116-127-asan.log]: "suites failed 0"; media_element 70/0/0 (threaded_huge_append_keeps_pictures is
  compiled out under sanitizers, as before); the one ASan report is test_error_log's deliberate crash child.
- TSan media_element (gcc -fsanitize=thread, setarch -R) [logs/063835-127-tsan-media-element.log]: 70/0/0, ThreadSanitizer warnings 0.
- Speedometer [logs/064015-127-speedometer.log]: 20/20 done true, 20 no error. No layout/style/prelude change, so no layout or prelude A/B; the
  off-screen check's own cost is not measured (NOTES). No APK/exe built, nothing merged into main.

## #128 window resize lags (worker w-6193ab, branch resize from main a1f6662, worktree ~/projects/browser-wt/resize)
- 06:50 usage 22 %. INBOX read to 2026-10-24 17:10.
- Bench (new): tests/measure/resize_bench.c (+ resize_ab.sh/.py): page parsed once, 60 width steps 800->1600->800,
  per step style (layout_compute_styles), layout (layout_document), paint (raster_draw, width x 800, box glyphs).
  New fixture tests/fixtures/sites/wikipedia-desktop.{html,0.css,1.css} (en.wikipedia.org/wiki/Videodrome, Vector 2022,
  curl 2026-10-28). genie-4 not in the host bench (no saved copy with sheets).
- Baseline, clang 22.1.8 -O2, quiet machine (load 0.4), mean step per sweep, A/A of the same tree
  [logs/*-128-resize-ab-aa-baseline.log + -verdict.log], all within noise:
  hackernews 3258 us (style 752 / layout 1289 / paint 1220), kagi 3844 (2029 / 1076 / 747), marginalia 4922
  (2638 / 918 / 1370), wikipedia mobile 9163 (6367 / 1530 / 1274), wikipedia desktop 14274 (8542 / 4228 / 1510).
  Style is the largest part on 4 of 5 pages: every width step restyles the whole page (style.c style_compute:
  environment_changed -> full compute_styles, even when no media query flips).
- Real skin (Linux dev build, Xvfb, tests/linux_input.c drag-resize: 60 XResizeWindow 16 ms apart):
  every page 60 resize events -> 60 relayouts, ~2 paints each; nothing is coalesced (browser.c apply_viewport calls
  browser_present for each EVENT_VIEWPORT whose width changed). wikipedia desktop settles 347 ms after the last
  event (a queue of stale widths); the others keep up on this host [logs/*-128-drag-before-*.txt].
- 07:00-07:25 causes, each A/B'd (resize_ab, clang 22.1.8 -O2, 15 rounds, quiet host) with display lists byte-identical
  to a1f6662 on 12 sites x 60 widths: 810b3ee style kept on width change (hackernews -17.9 %, mobile wikipedia -64.5 %);
  e026b71 per-side viewport dependence (kagi -36.1 %, marginalia -52.9 %, desktop wikipedia -56.0 %); 8d2b13f resize
  coalesced to one layout per frame (drag at 4 ms: desktop wikipedia 60 -> 14 relayouts, settled 932 -> 69 ms);
  b6a298f pseudo bits (desktop wikipedia layout -9.1 %, mobile -8.0 %). Logs in each commit body.
- 07:28 final resize A/B a1f6662 vs b6a298f [logs/*-128-resize-ab-final.log + verdict]: mean step hackernews -19.2 %,
  kagi -38.0 %, marginalia -53.4 %, wikipedia -65.7 %, desktop -58.1 % (floors 0.7-6.1 %). First-frame layout_ab within
  noise everywhere, gate PASS [logs/*-128-layout-ab-first-frame.log].
- 07:28 host suites [logs/072808-128-host-tests.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0"; "suite
  wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 14)"; html5lib_tokenizer 6976/0/60 standing skips.
  ASan+UBSan all suites [logs/*-128-asan.log]: "suites failed 0"; the one report is test_error_log's deliberate crash
  child. Speedometer [logs/081619-128-speedometer.log]: 20/20 done true, 20 no error. NOTES "#128". Nothing merged,
  no APK/exe built.

## #129 (worker w-1e6f42): release: merge slum (#126), vidpause (#127), resize (#128) into main, gates, APK/exe/Linux
- 12:12 usage weekly all-models 25 %. INBOX read to 2026-10-24 17:10 (nothing newer). Disk: / 21 GB free. Main before the
  merges: a1f6662.
- 12:13-12:16 merged with --no-ff: 25c86f9 slum, 8438a30 vidpause, caceea3 resize. Conflicts: NOTES.md and PROGRESS.md
  appended sections (both sides kept, in merge order). One code conflict: src/c/js_page.h (vidpause): HEAD (slum) added
  the js_dom_dispatch_key declaration and vidpause added js_page_node_box at the same spot after js_dom_dispatch;
  resolved by keeping both declarations, slum's first. src/c/browser.c (vidpause + resize) auto-merged.
- 12:15-12:16 host suites, first attempt [logs/121509-129-host-tests.log]: INVALID, environment: every zig cc link
  failed "ld.lld: cannot open ~/.cache/zig/o/<hash>/crt1.o / libc.so.6 / libcompiler_rt.a" (exit 1, no suite ran).
  ~/.cache/zig/o was cleared but ~/.cache/zig/h (292 MB of manifests) still names the deleted objects, so zig believes
  libc is built. Not deleted by me: every zig step of #129 runs with ZIG_GLOBAL_CACHE_DIR=~/.cache/zig-w-1e6f42 (a fresh
  cache; a trivial link took 36 s cold, 57 MB). The shared cache stays broken for everyone else until ~/.cache/zig/h
  (or the whole ~/.cache/zig) is removed: the owner's call.
- 12:17-12:41 Phase 1 host suites on the frozen merged tree out/tmp-w-1e6f42/frozen (26e8ab3, code = caceea3)
  [logs/121758-129-host-tests-2.log] (load 0.66 at start; clang 22.1.8 = zig cc; openjdk 21.0.12.1): "suites failed 0",
  exit 0. layout 280/0/0, css 34/0/0, style 92/0/0, selector 100/0/0, forms 62/0/0, url 97/0/0, config 36/0/0, js_seam
  43/0/0, js_dom 95/0/0, js_forms 45/0/0, js_frames 49/0/0, web_globals 439/0/0, browser 186/0/0, media_element 71/0/0,
  about 114/0/0, media 88/0/0, script_cache 27/0/0, html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree
  1792/0/0, ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0
  (regressions 0, improved 14)", kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 28/0/0; no other skips (40 suites).
- 12:41-13:08 ASan+UBSan, all C suites, same frozen tree [logs/124141-129-asan.log] (gcc 14.2.0): "suites failed 0",
  exit 0. layout 280/0/0, css 34/0/0, style 92/0/0, url 97/0/0, config 36/0/0, js_dom 95/0/0, js_forms 45/0/0,
  web_globals 439/0/0, script_cache 27/0/0 (the #122 flush flake did not show), browser 186/0/0, media_element 70/0/0
  (threaded_huge_append_keeps_pictures compiled out under sanitizers, as before), about 114/0/0, html5lib_tokenizer
  6976/0/60. The one ASan SEGV report is test_error_log's deliberate crash child (tests/test_error_log.c:140). Skipped
  under SANITIZE by design: linux_smoke, DomTest, BrowserTest, raster_diff.
- 13:08-13:12 TSan (gcc 14.2.0 -fsanitize=thread -Wno-error=tsan, under setarch x86_64 -R; run.sh's source lists, script
  kept as logs/130851-129-tsan-script.sh) [logs/130851-129-tsan.log]: browser 186/0/0, media_element 70/0/0, about
  114/0/0; "tsan suites failed 0"; ThreadSanitizer warnings 0.
- 13:13-13:14 Speedometer on the frozen tree, main's tests/fixtures/speedometer symlinked in
  [logs/131310-129-speedometer.log]: 20 of 20 workloads "done true", 20 "no error", every step finished (3/3; Editor 2/2).
  "exit 1" is the script's last grep under pipefail, as in #121/#124.
- 13:14-13:16 layout A/B x2 (base a1f6662 = out/tmp-w-1e6f42/base, clang 22.1.8, 15 rounds, hackernews wikipedia kagi
  marginalia, load 0.9) [logs/131405-129-layout-ab.log, 131540-129-layout-ab-2.log + -verdict.log]: "gate hackernews
  layout: PASS" both; layout faster (wikipedia -8/-9 %), style +0.7-2.0 % slower on wikipedia and kagi both runs. Cost
  kept, numbers in NOTES "#129".
- 13:16-13:19 prelude A/B x2 (base a1f6662, clang, 15 rounds) [logs/131617-129-prelude-ab.log, 131724-129-prelude-ab-2.log
  + -verdict.log]: navigate within noise; #126's open "touched" row is SLOWER on both pages in both runs (+4.1 to +4.5 %,
  ~170 us). Two isolating variants [logs/131807-..., 131835-...] did not pin it on one feature. Reported as a cost, not a
  stop (brief: "report it either way"); NOTES "#129". Frozen tree's prelude.js restored (git checkout) after the variants.
- 13:20 Phase 3 in main (code = caceea3, the gated tree; scripts/build.sh now names m58, versionCode 46, 0.58.0-m58).
  Numbers: highest ever built was m57 (Linux), so APK m58, exe m59, Linux m60. Usage 25 %.
- 13:21 m58 (APK): out/browser-m58.apk 5109460 B, sha256 ec1a9794d89ad0c0f91d833e62f4c498097dc7f73e02a356193140aab50cbf12,
  versionCode 46, versionName 0.58.0-m58 [logs/*-129-build-m58.log]; check.sh "checks passed 30 failed 0"
  [logs/*-129-check-m58.log]. Page download-page/index.html with notes-m58.html (m55's page kept as index-m55.html)
  [logs/*-129-download-page-m58.log]; verify-download-page.py "OK" [logs/*-129-verify-page-m58.log].
- 13:26 m59 (exe): out/browser-m59.exe 3473920 B, sha256 ea73def976797e5ea0034094af898104a318796d705f0f24bb86800626b564d8,
  zig 0.17.0 -O2 [logs/*-129-build-windows-m59.log]; check-windows.sh "checks passed 8 failed 0"
  [logs/*-129-check-windows-m59.log]. Page download-page/index-windows.html with notes-m59.html (m56's page kept as
  index-windows-m56.html) [logs/*-129-download-page-m59.log]; verify-download-page.py "OK" [logs/*-129-verify-page-m59.log].
- 13:28 m60 (Linux, local use): out/browser-m60-linux 2951688 B, sha256
  e5fdcd2439f03bfcb7b6c1e5d26ea9c7541815f8191010644cf3cd583f82be38 [logs/*-129-build-linux-m60.log]; check-linux.sh
  "checks passed 9 failed 0" [logs/*-129-check-linux-m60.log]; linux_smoke against it "suite linux_smoke: passed 28
  failed 0 skipped 0" [logs/*-129-smoke-m60.log]. No Linux download page.
- Nothing run on a phone or on Windows; redroid not touched. Not published (the owner's other session publishes).
  INBOX read to 2026-10-24 17:10 (nothing newer). Usage 25 %.

## #130 artifacts named by content hash (w-0bcadb, 2026-10-28)
- Start: usage 26 % weekly all-models (guard 85 %). INBOX read to 2026-10-24 17:10, nothing newer. Baseline sha256:
  out/browser-m58.apk ec1a9794d89ad0c0f91d833e62f4c498097dc7f73e02a356193140aab50cbf12, out/browser-m59.exe (= out/browser-ea73def97679.exe)
  ea73def976797e5ea0034094af898104a318796d705f0f24bb86800626b564d8; verify-download-page.py OK on index.html and index-windows.html today.
  Pages and scripts copied to snapshots/130/ before edits.
- 14:40 scripts: build.sh -> out/browser-unhashed.apk, sha256, mv to out/browser-<hash12>[-variant].apk; versionCode 47
  (next after m58's 46; still the one counter, bumped per APK handed over), versionName 0.<code>.0-<commit12>[-dirty].
  build-windows.sh / build-linux.sh: label `release` -> out/browser-unhashed.{exe,-linux}, hashed, renamed to
  out/browser-<hash12>.exe / out/browser-<hash12>-linux, BROWSER_LABEL (user agent, --help) = commit12[-dirty]; any
  other label (dev, asan) keeps out/browser-<label>... for the tools. download-page.py now takes <file> <notes>
  [template] [output]; label = sha256[:12], refuses a file whose name disagrees. verify-download-page.py fails a
  zip member or save filename that disagrees with the member's sha256. check.sh: APK argument required (default was m38).
- 14:44 out/browser-ec1a9794d89a.apk = cp of out/browser-m58.apk (originals kept; exe copy already existed, cmp
  identical). notes-m58/m59.html git-mv'd to notes-ec1a9794d89a.html / notes-ea73def97679.html. Pages re-rendered
  [logs/144443-130-download-page-{apk,exe}.log]; verify-download-page.py OK, same sha256s
  ec1a9794d89ad0c0... and ea73def97679... [logs/144443-130-verify-page-{apk,exe}.log]. Negative checks: old m58 page
  -> NOT OK (name/filename mismatch); download-page.py refuses out/browser-m58.apk, exit 1 [logs/144443-130-negative-checks.log].
- 14:45 fresh-build smoke: `scripts/build-linux.sh release` exit 0 -> out/browser-2532b28ed08f-linux 2951704 B, sha256
  2532b28ed08fae5ebedf23b6c391bc91f8bab7624dc628bd5b3a89ad65a8c7fa (name = first 12 of its sha256; no
  out/browser-unhashed-linux left; label 515612d1b25d-dirty because the script edits were uncommitted)
  [logs/144513-130-build-linux-release.log]. QuickJS objects were reused from out/linux/obj-*, so only the core and
  skin compiled (~1 min). check-linux.sh "checks passed 9 failed 0" [logs/144614-130-check-linux-release.log].
  No APK or exe rebuilt (brief). build.sh's rename block is syntax-checked only (bash -n), not run.
- 14:48 ~/.claude/skills/browser-release/SKILL.md Phase 3 rewritten for hash naming (old copy in
  snapshots/130/browser-release-SKILL.md); INBOX.md gets a 2026-10-28 entry superseding the 10-21 / 10-22 numbering
  rules. Not published.

## #131 artifacts named by git commit instead of sha256 (w-a4d0e1, 2026-10-28)
- Start: usage 27 % weekly all-models (guard 85 %). INBOX read to the #130 2026-10-28 entry, nothing newer. Scripts,
  pages and browser-release SKILL.md copied to snapshots/131/ before edits.
- Provenance of m58/m59 (#129): both built 13:21 / 13:26 in main before the 13:30 commit 515612d1b25d, from a tree
  whose code was caceea3 plus the build.sh m58 edit that 515612d commits (`git diff caceea3 515612d -- src scripts
  vendor` = scripts/build.sh only). Checked, not just read: the m58 build log's "sources b551fef6d4e6f546"
  [logs/132001-129-build-m58.log] equals the source id recomputed from `git archive 515612d` (src/c + quickjs-ng +
  build.sh's CFLAGS). The exe log carries no source id; its source tree is the same code by the diff above.
- Scripts: new scripts/release-name.sh (sourced by the three build scripts): release_commit refuses (exit 4) when
  `git status --porcelain --untracked-files=all -- src vendor scripts` is non-empty, else prints the 12-char commit;
  release_place refuses (exit 5) to give an existing out/browser-<commit12>.* other bytes. build.sh ->
  out/browser-<commit12>[-variant].apk, check before any compiling (and before --clean deletes out/), --dev for an
  uncommitted tree (out/browser-dev.apk); VERSION_CODE 47 unchanged. build-windows.sh / build-linux.sh `release` ->
  out/browser-<commit12>.exe / -linux, label = commit (no -dirty any more: refused instead). download-page.py: label
  = commit from the file name, refused if not a commit in the repo; zip saves as browser-<commit12>-apk.zip /
  -exe.zip (the APK and exe now share a name). verify-download-page.py: still checks the member's sha256 against the
  argument; no longer requires name == sha256; requires the sha256 and "commit <commit12>" on the page. Templates:
  the SHA-256 card shows "commit <commit12>" with the sha256 under it. check.sh comments only.
- out/browser-515612d1b25d.apk = cp of out/browser-m58.apk, out/browser-515612d1b25d.exe = cp of out/browser-m59.exe
  (all older names kept) [logs/145530-131-copy-artifacts.log]. Notes git-mv'd to notes-515612d1b25d-apk.html /
  -exe.html. Pages re-rendered [logs/145538-131-download-page-{apk,exe}.log]; verify-download-page.py OK with
  ec1a9794d89ad0c0f91d833e62f4c498097dc7f73e02a356193140aab50cbf12 and
  ea73def976797e5ea0034094af898104a318796d705f0f24bb86800626b564d8 [logs/145538-131-verify-page-{apk,exe}.log].
- Negative checks [logs/145608-131-negative-checks.log]: download-page.py refuses browser-ec1a9794d89a.apk (not a
  commit) and browser-m58.apk, exit 1; verifier NOT OK on the #130 page and on a wrong expected sha256; all three
  build scripts refuse the uncommitted tree with exit 4 before compiling; release_place refuses other bytes, exit 5.
- ~/.claude/skills/browser-release/SKILL.md Phase 3 rewritten for commit naming (commit first, then build);
  INBOX.md gets a 2026-10-28 #131 entry superseding the #130 one.
- 14:57 smoke on the clean committed tree c3bd05013c59 (the commit above; `git status --porcelain -- src vendor
  scripts` empty): `scripts/build-linux.sh release` exit 0 -> out/browser-c3bd05013c59-linux 2951704 B, sha256
  5af64dec5e2a071b9038302123c0c4f4c02bc29dfebcba15686e42a06cfb2f5b, label c3bd05013c59 found in the binary, no
  out/browser-unnamed-linux left [logs/145724-131-build-linux-release.log]. check-linux.sh "checks passed 9 failed 0"
  [logs/145919-131-check-linux-release.log]. No APK or exe rebuilt (brief); build.sh / build-windows.sh run only up
  to their refusal (negative checks), the rename paths are bash -n checked. Not published. Usage 27 %.

## #132 owner bug reports 2026-10-28 on the Windows exe (w-a4d0e1, branch owner1028, worktree ~/projects/browser-wt/owner1028)
- Start: usage 27 % weekly all-models. INBOX read to the 2026-10-28 #131 entry. Branch owner1028 from main b39b81b.
  Screenshots: reports/owner-2026-10-28/ (main tree). Plan: (1) wikipedia scroll, (2) toggleAttribute + faint nav,
  (3)+(6) popper.js `export`, (4) kagi logo/select, (5) "no setter for property", (7) genie-4 404 check.
- (1) Wikipedia scroll. Live wikipedia.org answers the Linux skin 403 (the known TLS/ALPN refusal, NOTES #125), so the
  page is served through a caching loopback proxy (/tmp/w132tools/proxy.py, upstream en.wikipedia.org). Reproduced on
  Linux: html/body getBoundingClientRect height 826 = innerHeight, .mw-page-container 13577 px tall, wheel leaves
  scrollY 0. Cause: Vector sets html, body { height: 100% }; the display list's page height
  (src/c/layout.c layout_document: cursor_y + pending_margin) is the root flow's bottom, which a set height cuts to the
  viewport; content overflowing it was never counted. Not grid (#125): the grid red case fails the same way.
  Red: tests/test_layout.c test_root_height_overflow, 3 FAIL of 4 [logs/150945-132-red-layout-overflow.log].
  Fix: Layout.overflow_bottom / clip_nesting (layout_block notes the content bottom before a set height or max-height
  cuts it, unless inside an overflow clip; merged from sublayouts; layout_run takes it before the positioned boxes and
  uses max(flow, overflow) for the page and canvas height). Green: layout 284/0/0, style 92/0/0, css 34/0/0
  [logs/151106-132-green-layout-overflow.log]. Linux via the proxy: wheel scrolls (scrollY 1440, then 12853 at the
  footer) [logs/151215-132-build-linux-dev-2.log]. Seen, not fixed: the David Cronenberg navbox rows run past the
  table's right edge.
- Host suites after (1) [logs/151426-132-host-tests-1.log] (clang 22.1.8 = zig cc; openjdk 21): "suites failed 0";
  layout 284/0/0, web_globals 439/0/0, browser 186/0/0, html5lib_tokenizer 6976/0/60 (standing skips), "suite wpt_fast:
  passed 273 failed 265 skipped 0 (regressions 0, improved 14)" (same as #129), linux_smoke 28/0/0.
- (2a) toggleAttribute: missing (deepmind labs_bookcase.js:1:2376, abc_canvas.js:1:10439). Red: test_toggle_attribute
  FAIL "not a function" [logs/153528-132-red-web-globals.log, together with (5)'s red]. Fix: Element.toggleAttribute
  (name, force) in src/js/prelude.js beside removeAttributeNS. Green: web_globals 440/0/0, js_dom 95/0/0
  [logs/153641-132-green-toggle-attribute.log].
- (5) "no setter for property" at site-b32e67c74a9d7977988e.js:2:96922 is `this.form=t` in the footer newsletter's
  `class pe extends HTMLElement` (strict). js_dom.c element_functions puts the form controls' getter-only form,
  elements, options, length on every element. Red: test_custom_element_form_fields FAIL (same red log as (2a)); the
  owner-keeps-getter case passed before and after. Fix: src/js/prelude.js gives those four a setter that defines an
  own property on non-owning elements and ignores the write on the owners. Green: web_globals 442/0/0, js_dom 95/0/0,
  js_forms 45/0/0 [logs/153710-132-green-form-fields.log; its `browser` entry did not compile: tests/suite.sh lacks
  -I src/linux for test_browser.c, a script gap, covered by tests/run.sh]. Linux live deepmind.google/models/genie/
  [logs/153716-132-build-linux-dev-3.log]: no uncaught errors left in the console; the faint nav is unchanged, so (5)
  does not explain it.
- (2b) faint nav on deepmind.google: the header's light text (#f8f9fc from .deepai--light:has(...) rules) is meant to
  sit over the dark hero, which the page pulls up under the fixed header with abc-scroll-stage:has(...){margin-top:
  calc(-1*var(--header-height))}. That rule and the whole abc design system (display:block for abc-scroll-stage /
  abc-lab-hero, heights) sit in `@scope (abc-bridge) to (abc-legacy) { @layer ... }` in site.84f84656.css, and
  src/c/css.c parse_rules skipped @scope whole: getComputedStyle(abc-scroll-stage).display was "inline", the hero began
  at y 64 below the header, light text on white. Not opacity, not a transition.
  Red: tests/test_style.c test_scope_rule 5 FAIL [logs/153857-132-red-scope.log]. Fix: css.c CssScope /
  scoped_selector / nested_scope: each selector inside @scope is rewritten to `:where(root) sel:not(:where(limit),
  :where(limit) *)`, `:scope` to `:where(root)`; nested scopes chain; simplifications (limit outside the root also
  excludes, no proximity) in the comment. First green build failed to compile (snprintf without stdio)
  [logs/153956-132-green-scope.log]; green: style 99/0/0, css 34/0/0 [logs/154014-132-green-scope.log]; test_style under
  gcc ASan+UBSan 99/0/0, no report [logs/154029-132-asan-style-scope.log]. Linux live genie page
  [logs/154124-132-build-linux-dev-4.log]: abc-scroll-stage display block, hero from y 0 under the header, nav text
  readable (screenshot /tmp only). Still different from Chrome: the "Genie 4" title is small and off-centre, the hero
  ends at 777 px.
- (2c) 'spa' over "Try Gemini": <span class=icon-md-outlined data-icon=spark> whose ::before is content:attr(data-icon)
  in the "Google Symbols" web font with font-feature-settings "liga", max-width 1em, overflow hidden. No web fonts or
  ligatures here, so the word "spark" shows, clipped to "spa". Icon-font fallback, not fixed (noted).
- (3)+(6) one cause: libgen.gl's pages (and booksdl's get.php) load https://cdn.jsdelivr.net/npm/popper.js@1.12.5/dist/
  popper.min.js with a plain <script src> (libgen.gl/ line 612, curl); the file is the ES module build ending
  `export default Popper`. As a classic script Chrome throws too ("Unexpected token 'export'"): the site's bug, no
  module path involved, nothing to fix. Linux live libgen.gl: the same SyntaxError, then jQuery and bootstrap load and
  the search form is there (forms=1). Guard test (green before any change, so not counted as a bug):
  test_js_scripts test_module_file_as_classic_script 2/2 PASS, js_scripts 36/0/0
  [logs/154322-132-guard-module-as-classic.log].
- (7) https://deepmind.google/blog/genie-4/ answers 404 to curl too (Mozilla/5.0 UA, 194119 B 404 page): a real 404,
  not a URL we mangled.
- Phase 1 host suites on frozen a47f392 [logs/154401-132-host-tests-2.log] (clang 22.1.8 = zig cc; openjdk 21.0.12.1): "suites failed 0".
  layout 284/0/0, css 34/0/0, style 99/0/0, selector 100/0/0, forms 62/0/0, js_dom 95/0/0, js_scripts 36/0/0,
  js_forms 45/0/0, js_frames 49/0/0, web_globals 442/0/0, browser 186/0/0, media_element 71/0/0, about 114/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0, js_seam 43/0/0, ShellTest 14/0/0, DomTest
  17/0/0, BrowserTest 17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 15)",
  kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 28/0/0; no other skips (44 suites).
- (4) Kagi: not reproduced. The results page needs a login (as #102 found), and tests/fixtures/sites/kagi-serp.html
  predates the region select. The clipped 'k' and the box before "Turkey" are noted, not fixed. Hypothesis, not
  checked: the box is a flag emoji (regional indicators) drawn as a missing glyph.
- ASan+UBSan, all C suites (gcc 14.2.0) [logs/154919-132-asan.log]: "suites failed 0"; layout 284/0/0, css 34/0/0,
  style 99/0/0, js_dom 95/0/0, js_scripts 36/0/0, web_globals 442/0/0, browser 186/0/0, html5lib_tokenizer 6976/0/60.
  The one ASan SEGV is test_error_log's deliberate crash child (tests/test_error_log.c:140). Skipped under SANITIZE by
  design: linux_smoke, DomTest, BrowserTest, raster_diff. TSan not run: no threaded code changed.
- Speedometer [logs/161758-132-speedometer.log]: 20 of 20 workloads "done true", 20 "no error".
- layout/style A/B x2 (base b39b81b = git archive in out/tmp-w-a4d0e1/base; the script's header prints "base a47f392"
  because that copy has no .git; gcc 14.2.0 -O2, 15 rounds x 21 first frames, hackernews wikipedia kagi marginalia,
  load 1.0, no other worker) [logs/161929-132-layout-ab-1.log + -verdict, 162050-132-layout-ab-2.log + -verdict]:
  "gate hackernews layout: PASS" both; every site's layout, style and total within noise in both runs (largest:
  marginalia layout +1.6 % / +1.9 %, floor +-2.0 / +-2.5 %).
- No build, no publish, not merged into main (brief). Branch owner1028 = 6 commits on b39b81b. Usage checked at start
  27 %.

## #133 text selection and copy (w-a4d0e1, branch select, worktree ~/projects/browser-wt/select, 2026-10-28)
- Start: usage 28 % weekly all-models. INBOX read to the 2026-10-28 #131 entry. Branch select from main b39b81b.
- Design (my call, recorded in NOTES "#133"): the user's selection lives in the desktop skins over the display list
  (what is drawn and copied: collapsed whitespace, list order), in one shared C file src/c/text_select.c used by the
  Win32 and Linux skins: hit test (x, y) -> (TEXT run ordinal, byte offset) with the skin's own glyph advances, word /
  paragraph / all, the copied text, highlight boxes and a premultiplied blend. Not connected to the DOM Selection
  (src/js/selection.js) yet.
- Red: tests/test_text_select.c against a do-nothing stub, 19 FAIL of 24 [logs/163355-133-red-text-select.log].
  Green with src/c/text_select.c: text_select 24/0/0 [logs/163413-133-green-text-select.log]; plus test_layout
  test_text_selection_over_layout (select-all and double-click over real layout runs): layout 282/0/0, text_select
  24/0/0 [logs/163452-133-green-layout-text-select.log]; gcc ASan+UBSan text_select 24/0/0
  [logs/163538-133-asan-text-select.log]. tests/run.sh and tests/suite.sh: suite text_select; text_select.c in CORE.
- Skins: src/linux/linux_main.c + linux_skin.h and src/win32/win32_main.c + win32_skin.h: button-1 press on the page
  starts a selection (2 presses = word, 3 = paragraph; Linux by X event time and 400 ms / 4 px, synthetic CurrentTime
  never counts; Win32 by GetDoubleClickTime / SM_CX/CYDOUBLECLK), motion extends, shift-press extends, a release after
  a drag/word/paragraph/extension is not a click (links and fields get plain clicks only, as before), Ctrl+A / Ctrl+C
  when the page has the keyboard (fields keep their editor's keys), highlight #3390FF at 40 % over the page after
  raster_draw, kept while text_selection_holds. Win32 only: SetCapture during the drag, right-click menu Copy (greyed
  when empty) / Select all. scripts/build-linux.sh and build-windows.sh list text_select. tests/linux_input.c: `clicks
  X Y N [shift]` and `drag X1 Y1 X2 Y2 [steps]` with event times.
- Linux checks by hand on a loopback page (/tmp only): drag across two paragraphs copied "world from the selection
  test.\nSecond paragraph with bo", double click "bold", triple click the paragraph, Ctrl+A all three blocks, click +
  shift-click copied the span, a plain click on a link still navigated (#x). Builds: Linux
  [logs/163922-133-build-linux-dev.log and later], exe [logs/164748-133-build-windows-dev.log] (compiles; nothing run
  on Windows: no Windows or Wine here).
- linux_smoke gains input_select_all_copy and input_select_word: 30/0/0 [logs/165025-133-linux-smoke.log] (new feature
  checks: green on first run, not counted as red tests).
- DOM copy path. Red: test_web_globals test_copy_commands 9 FAIL [logs/165400-133-red-copy-commands.log]; test_browser
  clipboard_case FAIL [logs/165709-133-red-browser-clipboard.log]. Fix: src/c/js_seam.h JsPageRequests.has_clipboard /
  clipboard_text; src/c/js_web.c native.clipboardWrite + take/free; src/js/prelude.js execCommand('copy') (ClipboardEvent
  'copy' with a clipboardData at the focused element else body; setData + preventDefault wins, else the focused field's
  selected text, else getSelection().toString(); true only when text was written), queryCommandSupported/Enabled('copy')
  true, navigator.clipboard (writeText resolves; readText/read/write reject NotAllowedError; Clipboard interface);
  src/c/browser_tab.c sends it as Platform.command "clipboard.write"; browser_commands.c row clipboard.write
  (run_in_skin); win32/linux bindings + run_skin_command put it on the clipboard. navigator_absent_features now leaves
  clipboard out (intended). tests/suite.sh: -I src/linux for the browser/about/media_element build (the gap #132 hit).
  Green: browser 187/0/0, web_globals 450/0/0 [logs/165903-133-green-browser-clipboard.log; web_globals alone
  logs/165554-133-green-copy-commands.log]. Linux live: a button doing execCommand('copy') set the title "copied true"
  and another X client read "Text the button copies." from CLIPBOARD. exe rebuilt (compiles).
- Phase 1 host suites on 49c6b8c [logs/170224-133-host-tests.log] (clang 22.1.8 = zig cc; openjdk 21.0.12.1): "suites
  failed 0"; text_select 24/0/0, layout 282/0/0, style 92/0/0, web_globals 450/0/0, browser 187/0/0, js_scripts
  34/0/0, windows_compile 44/0/0, macos_compile 40/0/0, html5lib_tokenizer 6976/0/60 (standing skips), "suite wpt_fast:
  passed 273 failed 265 skipped 0 (regressions 0, improved 14)", linux_smoke 30/0/0; no other skips (45 suites).
- ASan+UBSan (gcc 14.2.0) [logs/172200-133-asan.log]: "suites failed 1" = script_cache
  flush_returns_when_paused_mid_job ("flush still waiting 2 s after the paused writer finished its job"), the known #122
  flake (queue item #122; script_cache untouched here). Rerun x3 [logs/174931-133-asan-script-cache-rerun.log]: FAIL
  once, 27/0/0 twice. Every suite this branch touched is clean under ASan: text_select 24/0/0, layout 282/0/0,
  web_globals 450/0/0, browser 187/0/0, js_dom 95/0/0, js_scripts 34/0/0; the one SEGV is test_error_log's deliberate
  crash child. Skipped under SANITIZE by design: linux_smoke, DomTest, BrowserTest, raster_diff. TSan not run (no
  threaded code changed).
- Speedometer [logs/175022-133-speedometer.log]: 20 of 20 "done true", 20 "no error".
- prelude A/B vs b39b81b (clang, 15 rounds x 21, load 0.3-1.1, no other worker): example.com navigate SLOWER +5.7 % /
  +6.4 % [logs/175041-133-prelude-ab-1*, 175140-133-prelude-ab-2*]; google navigate +1.8 % / within noise; "touched"
  (navigate + location + MutationObserver) FASTER -2.7 to -4.1 % on both pages in both runs. Variant without the
  execCommand change (clipboard kept): example navigate within noise, touched still -4.3 % / -4.5 %
  [logs/175242-133-prelude-ab-variant-no-execcommand*]. Moving the copy body into selection.js (read on first use,
  web_globals 450/0/0, browser 187/0/0 [logs/175346-133-green-copy-lazy.log]) did not change it: example navigate
  +4.3 % / +6.9 %, touched -3.7 % / -3.7 % [logs/175418-133-prelude-ab-3*, 175438-133-prelude-ab-4*]. Only the first
  page loop of each bench process moves while the later, larger loop gets faster; my hypothesis (not checked) is
  QuickJS's GC trigger landing in a different loop, not ~200 us of work in ten lines. Reported as a measured cost,
  not chased (NOTES "#133").
- After the selection.js move, host suites again [logs/175524-133-host-tests-2.log]: "suites failed 0"; web_globals: passed 450 failed 0 skipped 0, browser: passed 187 failed 0 skipped 0, wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 14), linux_smoke: passed 30 failed 0 skipped 0.
- No build, no publish, not merged (brief). Remaining scope listed in NOTES "#133" (field selection, Android, DOM
  sync, word-snapping drags).

## #134 downloads and the about page (w-a4d0e1, branch downloads, worktree ~/projects/browser-wt/downloads, 2026-10-28)
- Start: usage 30 % weekly all-models. INBOX read to the 2026-10-28 #131 entry. Branch downloads from main b39b81b.
- src/c/download.c/.h (new, pure): download_reason (attachment, or a type not shown: only 2xx; text/*, image/*,
  HTML/XHTML/XML/JSON/JS and no Content-Type are shown), download_file_name (filename* RFC 5987 UTF-8/ISO-8859-1 >
  filename > <a download> > URL segment > "download"; path parts, reserved and control bytes, dots/spaces, device names,
  200-byte cap keeping the extension), download_numbered_name ("name (1).ext", .tar.gz kept together; the brief's
  " (1)", the skins counted from " (2)"). Red: tests/test_download.c vs a stub, 30 FAIL of 40
  [logs/180801-134-red-download.log]. Green 40/0/0 [logs/180854-134-green-download.log]; gcc ASan+UBSan 40/0/0
  [logs/180908-134-asan-download.log]. tests/run.sh + suite.sh: suite download.
- Core (my design, NOTES "#134"): navigations now stream (browser_load.c start_network spec.stream = 1); at the head,
  browser_fetch.c document_stream_event asks download_reason: a download turns the slot into OWNER_DOWNLOAD
  (browser_download.c download_begin -> Platform.download_open), the tab's load stops (load_stop, moved out of the stop
  command: the shown page and URL stay), body pieces go to download_write, the end to download_close; a page's HTML is
  gathered in the slot (cut at FETCH_MAXIMUM_BODY_BYTES as the platform cut it before) and delivered whole at the end
  as before. Navigation timeout unchanged (15 s); maximum_body_bytes UINT32_MAX for streamed navigations/downloads.
  <a download href=http...> taps start download_fetch (browser_tab.c download_attribute); <a download href=blob:>
  bytes go through the same list. Platform: download_open/write/close/reveal (platform.h, optional; without them the
  core buffers up to 32 MB and calls download() whole: Android today, which saves to cache/exports and opens the share
  sheet). Win32 (USERPROFILE\Downloads, CREATE_NEW, explorer /select, -lshell32) and Linux ($HOME/Downloads or XDG,
  O_EXCL, xdg-open) skins implement them with download_numbered_name; host platform too (tests). about:downloads (list,
  size, progress, state, path, "show in folder" as about:downloads?reveal=<id>, left out of the canonical URL),
  about.downloads command row; the about tab gets "This browser" (build = BrowserConfig.build_label or the UA token,
  platform, user agent, QuickJS-ng version, engine) above the page list; "about:" alone is the index (url_is_about
  length >= 6).
- tests/test_browser.c download_cases over the loopback server: attachment saved as report.txt with the page and URL
  kept, the second as "report (1).txt", a 40 MB + 7 application/zip streamed whole (byte pattern checked at 33 MB),
  <a download=chosen.bin> on an HTML answer saved, about:downloads lists all four with paths, show-in-folder reveals
  once, about: has the build. browser 195/0/0, url 97/0/0, about 114/0/0 [logs/183113-134-browser-download-cases-2.log].
  Written after the core change, so not shown red (the red tests for the rules are test_download's).
- Linux live (HOME=/tmp/w134-home): clicking a 3 MB zip link saved Downloads/big.zip (cmp identical), page stayed;
  <a download="saved.html"> saved; the zip again -> "big (1).zip"; about:downloads and about: render (screenshots /tmp
  only) [logs/183150-134-build-linux-dev.log]; exe compiles [logs/183321-134-build-windows-dev.log].
- Phase 1 host suites on f600001 [logs/183745-134-host-tests.log] (clang 22.1.8 = zig cc; openjdk 21.0.12.1): "suites
  failed 0"; download 40/0/0, browser 195/0/0, about 114/0/0, url 97/0/0, web_globals 439/0/0, media_element 71/0/0,
  windows_compile 45/0/0, macos_compile 41/0/0, html5lib_tokenizer 6976/0/60 (standing skips), "suite wpt_fast: passed
  273 failed 265 skipped 0 (regressions 0, improved 14)", kagi_stream 2/0/0, linux_smoke 28/0/0 (45 suites).
- ASan+UBSan: first attempt did not compile under gcc (-Werror=format-truncation in my test_browser detail strings)
  [logs/185829-134-asan.log]; bounded the formats. Rerun [logs/191558-134-asan.log]: "suites failed 1" = the known #122
  script_cache flush flake (flush_returns_when_paused_mid_job; script_cache untouched); download 40/0/0, browser
  195/0/0, about 114/0/0, url 97/0/0, web_globals 439/0/0 clean; the one SEGV is test_error_log's deliberate crash child.
- Page-load A/B vs b39b81b (tests/measure/load_bench.sh A_KIND=core BEFORE_REV=b39b81b 15 5, gcc -O2, openjdk 21, load
  1.0-1.2, no other worker; first attempt broke: the B side's source list lacked the two new files
  [logs/194147-134-load-ab.log], fixed in load_bench.sh) [logs/194830-134-load-ab.log + -verdict.log]: all 12 sites x 2
  metrics within noise but google-signin first paint (faster by 1.0 %, floor +-0.9 %); geomean first paint 0.999
  [0.989, 1.011], complete 0.999 [0.992, 1.011] vs A/A 1.007 / 1.009. Its fixture network answers whole, so this
  measures the unchanged complete path plus the head check; the streamed path runs in Speedometer (loopback HTTP).
- Speedometer [logs/201706-134-speedometer.log]: 20 of 20 "done true", 20 "no error".
- No build, no publish, not merged (brief).

## #135 (worker w-e5b7a0): release: merge owner1028 (#132), select (#133), downloads (#134) into main, gates, APK/exe/Linux
- 21:2x usage weekly all-models 35 % (guard 85 %). INBOX read to the 2026-10-28 #131 entry (nothing newer). Main before
  the merges: b39b81b (tracked tree clean). Disk / 18 GB free, load 0.03.
- Merged with --no-ff in order [logs/*-135-merge-{owner1028,select,downloads}.log]: c699f20 owner1028 (no conflicts),
  5e32541 select, b6f6ed7 downloads. Every conflict was both sides adding at the same spot; resolved by keeping both,
  earlier branch first:
  - NOTES.md, PROGRESS.md: appended sections, #132 then #133 then #134.
  - select: tests/test_layout.c test_root_height_overflow (#132) closed, then #133's metrics_advance +
    test_text_selection_over_layout; both calls kept in main(). tests/test_web_globals.c test_toggle_attribute +
    test_custom_element_form_fields (#132) closed with js_tab_destroy, then #133's clipboard_request +
    test_copy_commands; all three calls kept.
  - downloads: scripts/build-linux.sh and scripts/build-windows.sh core source list = HEAD's (… raster [os_windows]
    text_select) + `download browser_download`. tests/run.sh and tests/suite.sh: text_select build/suite lines, then
    download's. src/c/browser_tab.c: #133's clipboard.write block kept, then the download block in #134's form
    (`if (requests.has_download)`, through download_begin; #134 dropped the `&& browser->platform.download` gate).
    tests/test_browser.c: clipboard_case (#133) closed with its stop/rm tail, then #134's download_closed / file_size /
    download_cases; both calls were already in main() (auto-merged).
  - scripts/build.sh (Android) gets no text_select: only the desktop skins include text_select.h.
- Gates run on frozen worktree out/tmp-w-e5b7a0/frozen (342dca9 = merged code b6f6ed7 + PROGRESS), base worktree
  out/tmp-w-e5b7a0/base (b39b81b); main's gitignored tests/fixtures/speedometer symlinked into frozen.
- 21:28-21:51 Phase 1 host suites [logs/212841-135-host-tests.log] (load 0.08 at start; clang 22.1.8 = zig cc; openjdk
  21.0.12.1): "suites failed 0", exit 0, 46 suites. arena 20/0/0, raster 116/0/0, text_select 24/0/0, download 41/0/0,
  html_tokenizer 64/0/0, html_tree 73/0/0, layout 286/0/0, css 34/0/0, style 99/0/0, cookies 27/0/0, url 97/0/0, media
  88/0/0, mediacodec 114/0/0, media_android 45/0/0, media_windows 64/0/0, config 36/0/0, session 36/0/0, forms 62/0/0,
  selector 100/0/0, macos_compile 42/0/0, windows_compile 46/0/0, html5lib_tokenizer 6976/0/60 (standing skips),
  html5lib_tree 1792/0/0, js_dom 95/0/0, js_lifetime 22/0/0, js_timers 30/0/0, js_events 45/0/0, js_scripts 36/0/0,
  js_forms 45/0/0, js_frames 49/0/0, js_workers 55/0/0, images 73/0/0, web_globals 453/0/0, error_log 19/0/0,
  script_cache 27/0/0, browser 196/0/0, media_element 71/0/0, about 114/0/0, ShellTest 14/0/0, DomTest 17/0/0,
  BrowserTest 17/0/0, "suite wpt_fast: passed 273 failed 265 skipped 0 (regressions 0, improved 15)", kagi_stream
  2/0/0, raster_diff 6/0/0, linux_smoke 30/0/0. No other skips.
- 21:52-22:19 ASan+UBSan, all C suites, frozen tree [logs/215224-135-asan.log] (gcc 14.2.0): "suites failed 0", exit 0.
  Same counts as the host run except media_element 70/0/0 (threaded_huge_append_keeps_pictures compiled out under
  sanitizers, as before); script_cache 27/0/0 (the #122 flake did not show in the full run). The one ASan SEGV is
  test_error_log's deliberate crash child (tests/test_error_log.c:140). Skipped under SANITIZE by design: linux_smoke,
  DomTest, BrowserTest, raster_diff.
- 22:20 #122 script_cache flake, ASan binary rerun x3 per the brief [logs/*-135-asan-script-cache-rerun.log]: run 1 FAIL
  flush_returns_when_paused_mid_job 26/1/0, run 2 FAIL same 26/1/0, run 3 27/0/0. Accepted as known (brief), not
  blocking.
- 22:20-22:3x TSan (gcc 14.2.0 -fsanitize=thread -Wno-error=tsan, setarch x86_64 -R; #129's script with run.sh's current
  source lists, text_select + download + browser_download added, kept as logs/212852-135-tsan-script.sh)
  [logs/222050-135-tsan.log]: browser 196/0/0, media_element 70/0/0, about 114/0/0; "tsan suites failed 0";
  ThreadSanitizer warnings 0.
- 22:25-22:29 Speedometer, frozen tree with main's fixtures symlinked [logs/222508-135-speedometer.log]: 20 of 20
  workloads "done true", 20 "no error", every workload finished all its steps. "exit 1" is the script's last grep
  under pipefail (no error lines), as in #121/#124/#129.
- 22:25-22:29 layout A/B x2 (tests/measure/layout_ab.sh, base b39b81b = out/tmp-w-e5b7a0/base, gcc 14.2.0 -O2, 15
  rounds, hackernews wikipedia kagi marginalia, load 0.9-1.0, no other worker) [logs/*-135-layout-ab-{1,2}.log +
  -verdict.log]: "gate hackernews layout: PASS" both; all 12 rows within noise in both runs (largest: marginalia
  layout +3.1 % vs floor +-3.8 % in run 1, -0.9 % in run 2).
- 22:28-22:30 prelude A/B x2 (tests/measure/prelude_ab.sh b39b81b 15, clang 22.1.8, load 0.95-1.03) [logs/*-135-prelude-ab-{1,2}.log
  + -verdict.log]: example.com navigate -0.1 / -0.5 % (floor +-2.6 / +-2.4 %), touched +0.7 / +1.5 % (floor +-2.4 /
  +-1.6 %), google navigate +0.1 / +0.6 % (floor +-1.4 %): within noise; google touched FASTER by 2.6 / 3.6 %. Google's
  page arena reserve 1179648 -> 1245184 B (navigate) and 1245184 -> 1310720 B (touched), one more 64 KiB block. #133's
  example.com navigate +4.3-6.9 % did not reproduce on the merged tree. NOTES "#135".
- Not run: the page-load A/B (load_bench.sh); not in the brief, and #134 ran it on its branch (12 sites within noise).
- 22:31 first build round on 0f6a22fd5d0a (usage 36 %): APK out/browser-0f6a22fd5d0a.apk 5146324 B, versionCode 47,
  check.sh 30/0 [logs/*-135-build-apk.log, *-135-check-apk.log]; exe out/browser-0f6a22fd5d0a.exe 3518464 B
  [logs/*-135-build-windows.log]; Linux out/browser-0f6a22fd5d0a-linux 2995144 B, check-linux.sh 9/0
  [logs/*-135-build-linux.log, *-135-check-linux.log]. check-windows.sh "checks passed 7 failed 1": "imports only system
  DLLs and the UCRT (unexpected: SHELL32.dll)" [logs/*-135-check-windows.log]. Cause: #134 links -lshell32 for
  ShellExecuteW (src/win32/win32_platform.c:372, "show in folder"); #134 built only the dev exe and never ran
  check-windows.sh, so its allowlist was stale. Decision (mine): shell32 is a system DLL on every desktop Windows, N
  editions included, so it joins the allowlist with a comment (scripts/check-windows.sh); the check then passes 8/0 on
  the same exe [logs/*-135-check-windows-allowlist.log]. Since scripts/ changed, the 0f6a22fd5d0a artifacts are NOT
  the release (left in out/, gitignored, not handed over); everything is rebuilt from the commit with the allowlist.
  VERSION_CODE stays 47: the last APK handed over (m58 = 515612d1b25d) is versionCode 46 (aapt2 badging), and the
  0f6a22fd5d0a APK is not handed over.
- 22:37 release build from the clean committed tree 50b42ad28d9e (`git status --porcelain --untracked-files=all -- src vendor
  scripts` empty; code = merged b6f6ed7 + the check-windows.sh allowlist line). Usage 36 %.
  - APK: out/browser-50b42ad28d9e.apk 5146324 B, sha256 a850ea8d88962841d4637a85bd1bcd5700dec5c9f3e386f947cc6eae063cd047,
    versionCode 47, versionName 0.47.0-50b42ad28d9e [logs/*-135-build-apk-50b42ad28d9e.log]; check.sh "checks passed 30 failed 0"
    [logs/*-135-check-apk-50b42ad28d9e.log].
  - exe: out/browser-50b42ad28d9e.exe 3518464 B, sha256 9844507f504b98ea3795ea85ca1795c128dd8a7f9dd8bf98966199cbefb0adaf
    [logs/*-135-build-windows-2-50b42ad28d9e.log]; check-windows.sh "checks passed 8 failed 0" [logs/*-135-check-windows-2-50b42ad28d9e.log].
  - Linux: out/browser-50b42ad28d9e-linux 2995144 B, sha256 0c1d27f9e055c6f23cd94969cabe1c70209f88dc3cf99b3ee2610bcff4568872
    [logs/*-135-build-linux-2-50b42ad28d9e.log]; check-linux.sh "checks passed 9 failed 0" [logs/*-135-check-linux-2-50b42ad28d9e.log].
    Label 50b42ad28d9e found in the Linux binary and the exe. No out/browser-unnamed.* left.
- Pages: previous ones kept as download-page/index-515612d1b25d.html and index-windows-515612d1b25d.html. Notes
  download-page/notes-50b42ad28d9e-apk.html / -exe.html (APK notes say Android has no selection/copy and downloads go to the
  share sheet up to 32 MB). Rendered [logs/*-135-download-page-apk-2.log, *-135-download-page-exe.log];
  verify-download-page.py OK on download-page/index.html (a850ea8d...) and download-page/index-windows.html
  (9844507f...) [logs/*-135-verify-page-{apk,exe}.log]: member browser-50b42ad28d9e.apk/.exe, save names
  browser-50b42ad28d9e-apk.zip / -exe.zip, no network calls.
- Nothing run on a phone or on Windows; redroid not touched. Not published (the coordinator hands the pages to the
  publishing session). INBOX read again at the end: nothing newer than the #131 entry.

## #113 (worker w-7a1c93): owner's m51 error log, web compat findings; worktree browser-wt/compat, branch compat
- 19:23 started. Usage 57 % weekly (guard 85 %). Worktree re-created (gone): compat c9b7dcc fast-forwarded to main
  3208dc5 (#100 is merged). INBOX read to 2026-10-28. Diagnostics in out/c113 only.
- (1) js_dom.c:117 throw_status maps every status but HIERARCHY/NOT_FOUND/TOO_DEEP to QuotaExceededError; the
  setProperty and createElement paths only return DOM_OUT_OF_MEMORY from dom.c caps (2M nodes, 128 MB strings,
  attributes), and document->out_of_memory is sticky. Diagnostic build out/browser-c113-linux (patch
  out/c113/diagnostic.patch) logs which cap trips and the sizes.
- (1) w3schoolsua.github.io/html/html_youtube_en.html, Linux, honest UA, one load per diagnostic build (3 loads)
  [logs/*-113-build-linux-c113*.log; trace in the scratchpad drive]: the cap that trips is the string pool,
  dom.c:108 DOM_MAXIMUM_STRING_BYTES: "nodes=2679 with_parent=2596 attributes=2447/4096 strings=134208857/134217728".
  Writes until then: style attribute 27132 writes, 134128265 bytes (avg 4943 B, largest 9969 B); all other strings
  ~0.55 MB (#text 475443 B). The style values are AdSense resetting ~200 properties one setProperty at a time with
  !important ("animation-delay: 0s !important; animation-direction: normal !important; ..."): each setProperty
  rebuilds the whole 3-10 KB attribute (js_dom.c set_style_value) and document_set_attribute stores a new string
  (dom.c:841); the old one is garbage until the page dies. So real exhaustion, not a mis-mapped status: the
  append-only string pool makes a normal CSSOM pattern quadratic. Fix needs a lifetime decision (owner): stopped on
  it per the brief, design question in the result. Not a bigger cap.
- (2) XMLSerializer: red test xml_serializer (tests/test_web_globals.c, after dom_parser): "suite web_globals: passed
  453 failed 1 skipped 0" [logs/*-113-xmlserializer-red.log]. Fix: prelude XMLSerializer (DOM Parsing XML
  serialization, well-formed not required), lazy, beside DOMParser. Green 454/0/0 [logs/*-113-xmlserializer-green.log].
  Not committed yet: gates run once over the finished set.
- (4) console format specifiers: red test console_format_specifiers (tests/test_error_log.c): "suite error_log: passed 19
  failed 1" [logs/*-113-console-format-red.log] (log line kept "%cHBDBRK%c %s=%d|%i|%f|%o %%"). After the red run the
  '%%' part was dropped from the case: the Console Standard does not define %%, and I did not verify what browsers print.
  Fix: prelude wraps console.log/info/warn/error/debug with the Formatter (%s %d %i %f %o %O %c; %c consumes its CSS).
  Green "suite error_log: passed 20 failed 0 skipped 0" [logs/*-113-console-format-green.log].
- Gate for (2)+(4) on the frozen tree: host suites then ASan+UBSan [logs/*-113-host-tests*.log].
- 19:35-20:2x gate on the tree with (2)+(4): host suites "suites failed 0" [logs/193506-113-host-tests.log] (web_globals
  454/0/0, error_log 20/0/0, browser 196/0/0, about 114/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions
  0, improved 15)", linux_smoke 30/0/0, html5lib_tokenizer 6976/0/60 standing skips; clang 22.1.8); ASan+UBSan gcc
  14.2.0 "suites failed 0" [logs/195806-113-host-tests-asan.log] (its SEGV line is test_error_log.c:140's deliberate
  crash child). Committed as two commits; the gate ran on the second (the first's tree alone was not gated).
- 20:3x STOPPED by w-7a1c93 (blocked on (1)'s lifetime question; this worker's context was also near its end).
  Landed: 29f7380 ((2) XMLSerializer, (4) console Formatter, (1) measured). Unstarted, for a resume:
  (3) reCAPTCHA transfer list: js_web.c:1522 accepts only ArrayBuffers; MessagePort is JS-only and same-realm
  (src/js/messaging.js header: data by reference, no cross-realm entanglement), so transferring a port into a frame's
  realm needs a design for ports across realms first; 'toPrimitive' not looked at.
  (5) missing-web-api kind: js_web.c:3422 js_web_note_missing_api tags every "X is not defined" ReferenceError; it
  needs a list of real web API names to tell getCookie & co. apart (not written).
  (6) log header: browser_commands.c:313 prints browser->user_agent (the chrome string); the UA in effect is
  config_value(tree, CONFIG_UA, ...) -> honest_user_agent or user_agent (browser.c:1551), overrides are ConfigEntry rows
  with key CONFIG_UA and scope site/tab (config.h:71). Not changed.
  (7) doubleclick output=html run as script, (8) w3schools html5_video.asp on Linux: not started.
  Commit 29f7380's tree is gated; nothing uncommitted.
## #109 heap corruption hunt (worker w-ba6e68, branch heap, worktree ~/projects/browser-wt/heap) — 2026-10-29
- 16:15 start. claude-usage: weekly all-models 50 % (< 85 % guard). Worktree re-created (the old one was gone; branch heap had no
  commits of its own), fast-forwarded to main 3208dc5. INBOX: nothing newer than 2026-10-28 for this lane.
- 16:20 #101 red-test attempt: tests/test_web_globals.c test_fetch_clone_streamed_paces (Response.clone() of a streamed POST
  body, 64 x 64 KB pieces; original read per piece / clone read after the end; clone dropped; original cancelled with the
  clone read 1 piece per 8; both cancelled while streaming). ASan+UBSan gcc [logs/161959-109-clone-red-asan.log]:
  "suite web_globals: passed 459 failed 0 skipped 0" — all 6 new checks PASS: NOT red. The tee is pure JS
  (src/js/streams.js readableStreamDefaultTee, src/js/net.js clone()), pieces arrive as JS_NewArrayBufferCopy
  (src/c/js_web.c:666), so no native buffer is shared between branches.
- 16:26 Console ring (src/c/browser_tab.c console_reserve/console_put/tab_console_append, the 200 000-byte trim): the
  functions copied verbatim into a scratch harness (out/scratch109/console_fuzz, source in the session scratchpad) and
  driven under ASan+UBSan gcc: 20 000 rounds x 1-40 appends of 50 KB slices / up to 200 KB / short lines, repeats,
  \f clears, partial lines, UTF-8 continuation bytes at the cut [logs/162634-109-console-fuzz-asan.log]: "console_fuzz
  rounds 20000 done", no ASan report, never over the cap. Read: linux_platform.c platform_console (whole copy under
  the wrlock), linux_main.c read_control (static 64 KB, no heap), build_console (under paint's rdlock): no size bug seen.
- 16:34 FINDING H1 (reproduces): libswscale writes past linux_media.c's BGRA block. src/linux/linux_media.c
  convert_picture (`bytes = width * height * 4`, stride width*4, realloc'd) and decode_image (`malloc(width*height*4)`):
  sws_scale's x86 converters write whole 8-pixel groups / padded rows. Measured on this host (Pentium J5040, SSSE3,
  libswscale 8.3.100) with a canary tail [logs/163441-109-sws-over.log]: yuv420p -> BGRA unscaled, 426x240 (YouTube
  240p) 24 bytes past the end, 2x2 56, 424x240 32, 842x474 24; 854x480 (480p) leaves right-edge pixels unwritten.
  Sweep of 6930 sizes x yuv420p/nv12/yuv420p10 [logs/163507-109-sws-sweep.log]: stride width*4 -> 529 cases write past
  (worst 60 B), 414 leave pixels; stride rounded to 32 -> 498 past; stride rounded to 64 -> 0 past, 0 unwritten.
  ASan cannot see it (libswscale is not instrumented): that is why #99's ASan run did not reproduce m48's
  "malloc(): corrupted top size". Mechanism (mine, not measured on the m48 process): 426x240x4 = 408 960 B is under
  glibc's dynamic mmap threshold once any larger mmapped block has been freed, so it sits in the brk heap and the 24
  bytes land on the next chunk's header / the top chunk's size.
  Red [logs/163728-109-linux-media-red.log]: new suite tests/test_linux_media.c (includes linux_media.c whole; its
  malloc/realloc/free routed to blocks that end at a PROT_NONE page; each case in a child): "suite linux_media:
  passed 5 failed 8 skipped 0" — FAIL convert_picture_426x240 (SIGSEGV), 854x480 (pixels left unwritten), 2x2, 6x6,
  424x240, 842x474; decode_image_webp_426x240 and 2x2 (SIGSEGV).
- 16:38 Fix H1 (src/linux/linux_media.c): SCALE_ROW_ALIGN 64 / SCALE_TAIL_BYTES 64; convert_picture's block is
  stride*height + 64 with stride = width*4 rounded up to 64 (output->stride says so; media_player.c take_frame already
  copies row by row by stride); decode_image scales into the same shape and closes the rows up in place before the
  premultiply (the core takes tight rows). Green [logs/163808-109-linux-media-green.log]: "suite linux_media: passed 13
  failed 0 skipped 0". tests/run.sh builds and runs the new suite (beside media_windows). Gate running.
- 16:39 swr_convert (convert_samples' PCM block, floats = nb_samples*channels): guard probe, 6 sample formats x 1-8
  channels x 1..2047 samples [logs/163912-109-swr-over.log]: "300 cases, 0 wrote past". Not a finding.
- Session asan2 (ASan Linux build, m.youtube.com watch page, fetch wrapped to clone googlevideo answers, DOM through
  50 KB console lines, seek/play/rate/pause/worker every ~20 s, a new watch page every 12 rounds) running since 16:32.
- 16:59 Session asan2 done [logs/163250-109-session-asan2/]: ASan+UBSan Linux build (out/browser-asan-linux, gcc 14.2),
  ~24 min on m.youtube.com, 45 rounds, 4 watch pages (YQHsXMglC9A, dQw4w9WgXcQ, kJQP7kiw5Fk, 9bZkp7q19f0), video at
  640x360 (so not H1's sizes), fetch wrapped to clone() googlevideo/youtubei answers (37 clones / 4.8 MB read through
  clones by round ~10), DOM through 50 KB console lines with the console at its cap, seek/play/rate/pause/worker.
  Process alive at the end, no ASan or UBSan report (findings.txt empty).
- 17:00-17:10 Live check of H1, release binary vs fixed binary, same conditions (scratchpad repro.sh: m.youtube.com
  watch?v=YQHsXMglC9A, tap play, the page's own setPlaybackQualityRange('small') every 10 s, GLIBC_TUNABLES
  glibc.malloc.mmap_threshold=32 MB + glibc.malloc.check=3 with libc_malloc_debug.so preloaded, MALLOC_PERTURB_=165):
  * pre-fix out/browser-50b42ad28d9e-linux (main's last release, linux_media.c unchanged since): died after 23 s,
    "native crash: signal 11" [logs/165953-109-repro-prefix/crash-1793282456-11.log]; again under gdb: SIGSEGV after 33 s
    inside malloc() (libc_malloc_debug walking a corrupted heap) on the core thread, while another thread waited in
    free() from av_packet_unref; video 640x360 AV1 (dav1d) at the last sample [logs/170244-109-repro-prefixgdb/trace.log].
  * fixed out/browser-fix109-linux (this tree): alive after 483 s, no crash [logs/170249-109-repro-fix/].
  n = 2 vs 1, and the size played when the heap broke is not known (the binary is stripped; quality samples every
  10 s show 640x360, a size the sweep found clean for 8-bit 4:2:0): consistent with H1, not a proof that H1 is the
  only corrupter. Repeat pair below.
- 17:12 host suites relaunched detached (the first run, 16:38, was killed at its 30 min limit still compiling: two
  workers' suites + the YouTube runs on 2 vCPUs) [logs/171252-109-host-suites.log].
- 17:22 Repeat pair: pre-fix release died after 23 s with glibc's "malloc: top chunk is corrupt"
  [logs/171311-109-repro-prefix2/findings.txt]; fixed binary alive after 484 s [logs/171314-109-repro-fix2/].
  Tally under these conditions: pre-fix 3 of 3 runs died within 33 s (signal 11 x2, "top chunk is corrupt" x1);
  fixed 0 of 2 died in 8 min each. The message is the same family as m48's "malloc(): corrupted top size".
- 17:23 Host suites on this tree (zig cc / clang 22.1.8) [logs/171252-109-host-suites.log]: "suites failed 0", exit 0;
  linux_media 13/0/0, web_globals 459/0/0, media 88/0/0, media_element 71/0/0, browser 196/0/0, linux_smoke 30/0/0,
  wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 15)", html5lib_tokenizer 6976/0/60 (known skips).
  ASan+UBSan gate started detached [logs/172325-109-asan.log].
- 18:0x ASan+UBSan gcc 14.2 on the same tree [logs/172325-109-asan.log]: "suites failed 0", exit 0 (40 suites
  0 failed; linux_media 13/0/0, web_globals 459/0/0, media_element 70/0/0, browser 196/0/0; skipped under SANITIZE as
  always: linux_smoke, DomTest, BrowserTest, raster_diff; the one ASan SEGV is error_log's crash child, by design).
  TSan on the new suite [logs/172336-109-tsan-linux-media.log]: 13/0/0, ThreadSanitizer warnings 0.

## #136 merge heap 34b117e (#109) into main (worker w-34d028, 2026-10-29)

- INBOX read (nothing newer than the 2026-10-28 #131 entry). Merged only 34b117e (#109: the libswscale overrun fix in
  src/linux/linux_media.c and tests/test_linux_media.c); later heap commits stay on heap. No conflicts (merge base
  3208dc5 = main's tip). The merge commit eed636a was made and gated in a temporary worktree, then main was
  fast-forwarded to it, so main never sat half-merged during the gates.
- Suites on eed636a (clang 22.1.8) [logs/185233-136-suites.log]: "suites failed 0"; linux_media "passed 13 failed 0
  skipped 0" (new); web_globals "passed 459 failed 0 skipped 0" (+6 from #109); about 114/0/0; browser 196/0/0;
  media_element 71/0/0; wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 15)"; linux_smoke 30/0/0;
  html5lib_tokenizer skipped 60 (standing).
- ASan+UBSan (gcc 14.2.0): the first run [logs/185233-136-asan.log] is void: its worktree was on the 2 GB /tmp tmpfs
  and the link ran out of space ("No space left on device"; my worktree, now removed). Rerun on the same commit in
  ~/projects/browser-wt/merge136 [logs/193207-136-asan-2.log]: "suites failed 0"; the one AddressSanitizer SEGV is
  test_error_log's deliberate crash child; media_element 70/0/0 (the timing check compiled out under sanitizers).
- No release build, nothing published.

## #104 panels phase 1 (worker w-34d028, 2026-10-29)

- Start: claude-usage weekly all-models 50 % (guard 85 %). INBOX read up to the 2026-10-28 #131 entry. Worktree
  ~/projects/browser-wt/viz was missing: recreated with `git worktree add` on the existing branch viz (3bbb400, 0 ahead
  of main). Phase 0: `git merge --no-ff main` -> ade2111 (clean).
- Design in NOTES.md "#104" -> 8fcc41e (READING.md copied to reports/panels/).
- Baseline suites on the merged tree running: logs/*-104-baseline-suites.log.
- The first baseline run (logs/162129-104-baseline-suites.log) is void: I edited src/ while it compiled (it failed on
  my half-written browser_about.c). Rerun on a clean detached worktree at ade2111 (scratchpad viz-base):
  logs/163419-104-baseline-suites-ade2111.log.
- Code written (uncommitted, tree not yet gated): src/c/panels.h, table.c (row sink, HTML and display-list writers),
  sources.c (14 sources: the 13 about: pages' content as rows + browser.tabs), panels.c (tree from config, state,
  refresh, input, panel.add/close), config.{h,c} (scope panel, key layout, config_panel_parse), browser_about.c
  (now the wrapper: 2217 -> 554 lines; old copy snapshots/browser_about.c.before-104), browser.c/browser.h/platform.h
  (posts, events, Platform.panels, run deadline), browser_commands.c (panel.add, panel.close, about.tabs), host
  platform (panels recording), Linux and Win32 skins (page rect, panels drawn, input routed), build lists.
- test_about adapted to the table's markup: "suite about: passed 113 failed 0 skipped 0" [logs/164417-104-about-third.log]
  (the wireframe check removed with the wireframe). New tests/test_panels.c: "suite panels: passed 65 failed 0
  skipped 0" [logs/164836-104-panels-second.log]. Both -O1 zig cc, Node not involved.
- Linux dev build OK [logs/165306-104-build-linux-dev.log]; screenshots on a private Xvfb (tests/panels-screens.sh)
  [logs/165545-104-screens.log]: default view before/after panel.close byte-identical (cmp). Windows dev exe compiles
  [logs/165743-104-build-windows-dev.log]; not run (no Windows here).
- Baseline (clean, ade2111, clang 22.1.8, no sanitizer) [logs/163419-104-baseline-suites-ade2111.log]: "suites failed 0";
  about "passed 114 failed 0 skipped 0"; wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 15)";
  html5lib_tokenizer skipped 60 (the standing skips).
- Suites run 1 on this tree [logs/170713-104-suites.log]: "suites failed 2": test_browser
  about_index_has_build_and_downloads and test_media_element about_media_* asserted text the port changed ("This
  browser", the threaded media-thread wording, "other: N", an element id). Fixed (source text kept; one test reads
  .row[data-name=platform]); both suites green alone [logs/*-104-targeted.log].
- tab.media refresh measured (tests/measure/panels_refresh.sh) [logs/173407-104-panels-refresh.log]: 84 us, 61 us of it
  the p99 sort in js_tab_media_runtime; percentiles now only when the row is open (media_player.{c,h} gains a flag)
  -> 20.7 us [logs/173451-104-panels-refresh.log]; layout passes 0, presents 0 over 1515 refreshes. NOTES "#104".
- Gates on the final tree:
  - Suites (clang 22.1.8) [logs/173504-104-suites-3.log]: "suites failed 0"; about "passed 113 failed 0 skipped 0"
    (114 - the removed wireframe check); panels "passed 65 failed 0 skipped 0"; browser 196/0/0; media_element 71/0/0;
    wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 15)"; linux_smoke 30/0/0; windows_compile 49/0/0
    and macos_compile 45/0/0 (each +3: the three new files); html5lib_tokenizer skipped 60 (standing).
  - ASan+UBSan (gcc 14.2.0) [logs/173504-104-asan.log]: "suites failed 0"; the one AddressSanitizer SEGV in the log is
    test_error_log's deliberate crash child (crash_reraised_to_previous_handler passes after it); media_element 70/0/0
    (threaded_huge_append_keeps_pictures is compiled out under sanitizers, test_media_element.c:571). JNI suites skipped
    by run.sh under sanitizers, as always. No TSan: no new threads.
- tests/fixtures/speedometer is gitignored: symlinked from ~/projects/browser (read only) for the Speedometer gate.
  - Speedometer [logs/181531-104-speedometer.log]: 20/20 "done true", 20 "no error" (the script's exit 1 is its last
    error grep finding nothing).
  - Page-load A/B vs ade2111 (load_bench.sh A_KIND=core, 15 rounds x 5 loads x 12 sites, gcc -O2) [logs/181531-104-load-ab.log,
    .verdict.txt]: first paint geomean 1.011 [0.970, 1.034] vs floor 1.008 [0.951, 1.041]; complete 1.012 [0.974, 1.039]
    vs 0.992 [0.943, 1.036]: within noise. example complete (+17.1 %, floor 16.7) and marginalia first paint (+13.8 %,
    floor 11.2) crossed; rerun alone both within noise [logs/184641-104-load-ab-recheck.log, .verdict.txt].
    load_bench.sh's A side now also lists browser_download/download (and sources/table/panels) when the base has them.
  - Not measured: skin paint with no panel (no bench; same raster_draw call), Windows, phone.
- INBOX read again at the gates: nothing newer than the 2026-10-28 #131 entry. Usage 54 % weekly at the ASan step.

## #137 merge viz 571fd66 (#104 panels phase 1) into main (worker w-992f50, 2026-10-29)

- 20:00 start. claude-usage weekly all-models 59 % (< 85 % guard). INBOX read: nothing newer than the 2026-10-28 #131
  entry. Worktree ~/projects/browser-wt/merge137 (on disk, not /tmp), detached at main 052ab6d.
- Merge commit 52da3c7 = 052ab6d + 571fd66 (only that commit and its viz ancestors). Conflicts: NOTES.md and
  PROGRESS.md, append-only on both sides; kept both, main's #109/#136 sections first (diff vs either parent: 0 lines
  removed). tests/run.sh auto-merged (adds sources.c/table.c/panels.c and test_panels). main not moved yet.
- 20:2x Host suites on 52da3c7 (clang 22.1.8, openjdk 21.0.12.1) [logs/200601-137-suites.log]: "suites failed 0", exit 0.
  panels "passed 65 failed 0 skipped 0" (new from #104); about 113/0/0 (114 on main: the wireframe check left with the
  wireframe, as on viz); linux_media 13/0/0; web_globals 459/0/0; browser 196/0/0; media_element 71/0/0; wpt_fast
  "passed 273 failed 265 skipped 0 (regressions 0, improved 15)"; linux_smoke 30/0/0; html5lib_tokenizer 6976/0/60
  (the standing 60 known skips); every other suite 0 failed 0 skipped.
- 21:1x ASan+UBSan gcc 14.2.0 on 52da3c7 [logs/203219-137-asan.log]: "suites failed 0", exit 0; panels 65/0/0,
  about 113/0/0, browser 196/0/0, web_globals 459/0/0, linux_media 13/0/0, media_element 70/0/0 (timing check compiled
  out under sanitizers); UBSan "runtime error" lines 0; the one AddressSanitizer SEGV is test_error_log.c:140
  test_crash_child, the deliberate crash child. Skipped under SANITIZE as always: linux_smoke, DomTest, BrowserTest,
  raster_diff (wpt_fast and kagi_stream do not run in sanitized mode, same as #136's log).
- 21:3x Speedometer on 52da3c7 [logs/210413-137-speedometer.log]: 20 of 20 workloads "done true", 20 "no error"
  (main's tests/fixtures/speedometer symlinked in for the run, untracked fixtures; removed after). The log's "exit 1"
  is the script's final grep pipeline, as noted at #97, not a failure.
- Gates green on 52da3c7; main fast-forwarded to the PROGRESS commit after this line. INBOX read again: nothing newer
  than the 2026-10-28 #131 entry. Usage 62 % weekly. No release build, nothing published. Panels phase 2 (#105) can go.

## #111 (worker w-7a1c93): YouTube stops at 60 s (attestation), window.open, __dataHost; worktree browser-wt/yt, branch yt
- 17:56 started. claude-usage 54 % weekly all-models (guard 85 %). INBOX read to 2026-10-28 (#131 release naming; no
  #111 entry). Worktree re-created (it was gone): branch yt fast-forwarded from 0fdf6c6 to main 3208dc5. Diagnostics go to
  out/c111 (never in the tree).
- (a) base.js cbcfbf2f fetched once (200, 2968848 B, out/c111/base.js). Line 290:61 is
  `g.Cd=function(a,b,c,d){b=wd(b);return b!==void 0?a.open(b,c,d):null}`: the receiver is `window` (every caller
  passes window or the global: channel-name/logo click handlers `g.Cd(window,...)`, the link opener with
  target/noopener/noreferrer). So the missing API is window.open (HTML "nav-history-apis.html#dom-open"); it is
  undefined in this engine (#101 checked typeof window.open).
- 18:00-18:20 diagnostic build out/browser-c111trace-linux (throwaway patch out/c111/diagnostic.patch, never committed:
  QuickJS logs every exception's first bytecode frame + 4 callers; BROWSER_MEDIA_REFUSE=av01 answers like Windows m51;
  importNode shape check; GenerateIT request/answer shape with every run of >= 16 token characters replaced by its
  length). Sessions with out/c111/tools/session.sh (honest UA, 1280x800, click play, sample to 75 s)
  [logs/*-111-yt-base-{1..4}.log, logs/*-111-yt-av1-1.log; out/c111/sessions/*]:
  base-1..4 (VP9, AV1 refused): FAIL 4/4 (buffer 0-60.00, element emptied ~60 s), PO token 81 B first to last request.
  av1-1 (nothing refused): FAIL, 81 B. Today 0 of 5 pass (#101 on 10-24: VP9 2/7, AV1 2/2, H.264 1/1).
- Exceptions seen (all sessions alike): base.js:471:22 'length' of undefined; kevlar 3869:216 `_.bB.open("test-only")`
  (caches.open feature test, caught); kevlar 20159:46 'title' of null; kevlar 8874:169 __dataHost (3 of 4 base
  sessions, not in base-4: intermittent); 3-6 TypeErrors 'cannot read property <n> of undefined' inside eval'd code
  ("<input>", the BotGuard program's helpers). The template stamped from importNode has the same shape as its source
  (no [c111-import] line), so (b) is not a clone defect.
- KEY: GenerateIT (av1-1, redacted): request ["<20>","$<2979>"] (the challenge ran and its 2979-char response was
  sent); answer 200, 128 B: [null,43200,null,"<108>"] - integrityToken null, only the fallback token. So the challenge
  completes in this engine and the server withholds the integrity token: a server-side verdict.
- Found on the way (engine, spec): an uncaught exception never fires the window `error` event (js_seam.c:512
  js_report_exception logs to the console and error log only; HTML "report an exception" fires ErrorEvent at the
  global). about:blank probe: setTimeout(()=>{null.x=1}) logs "Uncaught TypeError" and an 'error' listener never runs.
- 18:22 base-5 (VP9) PASSED to 80.9 s: PO token 89 B; GenerateIT request ["<20>","$<1638>"], answer 102 B
  ["<35>+...<34>==",43200,100] (an integrity token, no fallback). Same binary, same UA, same machine, minutes apart.
  Tally today: 1 pass / 6 sessions (VP9 1/5, AV1 0/1). Every pass/fail split coincides with the server's answer
  (token vs null + fallback); in both the challenge ran and posted its response.
- (a) window.open: red test window_open_case in tests/test_browser.c (route /open-page): "suite browser: passed 197
  failed 3 skipped 0" [logs/*-111-window-open-red.log] (FAIL window_open_without_activation_is_blocked: undefined).
  Fix: prelude window.open (HTML window open steps: _self/_parent/_top navigate this tab and answer window; a new tab
  only with transient activation, consumed; null otherwise / for the opener), native REQUEST_OPEN (js_web.c),
  JsPage.activation_ms set by js_tab_click (js_seam.c), browser_tab.c opens the tab. Green: "suite browser: passed 200
  failed 0 skipped 0" [logs/*-111-window-open-green.log].
- 18:28-18:50 host suites on the window.open tree [logs/182837-111-host-tests.log]: "suites failed 1": every suite
  failed 0 except about "passed 113 failed 1" - FAIL attack_window_open_refused: the test expected window.open to be
  missing ("open threw TypeError"); now it answers null (open:object) and no tab opens. The case only passed because
  window.open was missing; its expectation now accepts null or a throw and keeps the tab-count check (the property under
  test). about: "passed 114 failed 0 skipped 0" [logs/185122-111-about-green.log]. Other counts: browser 200/0/0,
  web_globals 453/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", linux_smoke 30/0/0,
  html5lib_tokenizer 6976/0/60 (standing skips). clang 22.1.8.
- 18:52 ASan+UBSan suites started (gcc) [logs/*-111-host-tests-asan.log]. NOTES.md "#111" written.
- 18:51-19:4x ASan+UBSan (gcc 14.2.0) [logs/185131-111-host-tests-asan.log]: "suites failed 0", exit 0. browser
  200/0/0, about 114/0/0, web_globals 453/0/0, media_element 70/0/0 (one case is compiled out under sanitizers,
  test_media_element.c:571); the AddressSanitizer SEGV in that log is test_error_log.c:140's deliberate crash child
  (crash_reraised_to_previous_handler passes). Skipped under SANITIZE by design: linux_smoke, DomTest, BrowserTest,
  raster_diff. No TSan: the change adds no thread.

## #138 merge yt a199a0d (#111 window.open) into main (worker w-992f50, 2026-10-29)

- 21:1x start. claude-usage weekly all-models 62 % (< 85 %). INBOX read: nothing newer than the 2026-10-28 #131 entry.
  #137 landed first, so the merge is on top of main a68cd11. Worktree ~/projects/browser-wt/merge138 (on disk).
- Merge commit 2c8f068 = a68cd11 + a199a0d only. Conflicts: NOTES.md and PROGRESS.md, append-only; both kept, main's
  first (0 lines removed vs either parent). tests/test_about.c auto-merged (#111's window.open expectation in
  config_security_cases on top of #104's table markup). main not moved yet.
- 21:3x Host suites on 2c8f068 (clang 22.1.8, openjdk 21.0.12.1) [logs/210600-138-suites.log]: "suites failed 0", exit 0;
  browser "passed 200 failed 0 skipped 0" (+4 from #111); about 113/0/0; panels 65/0/0; web_globals 459/0/0;
  wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)" (#137 read improved 15 with the same
  passed count; the log does not name the case); linux_smoke 30/0/0; html5lib_tokenizer 6976/0/60 (standing skips).
- Correction to #137's lines above: the "21:1x"/"21:3x" times there were mine and wrong; the log names carry the real
  start times (suites 20:06, ASan 20:32, Speedometer 21:04, main moved 21:05).
- ASan+UBSan gcc 14.2.0 on 2c8f068 [logs/213130-138-asan.log]: "suites failed 0", exit 0; browser 200/0/0, about
  113/0/0, panels 65/0/0, web_globals 459/0/0, media_element 70/0/0; UBSan "runtime error" lines 0; the one
  AddressSanitizer SEGV is test_error_log.c:140 test_crash_child (deliberate). Skipped under SANITIZE as always:
  linux_smoke, DomTest, BrowserTest, raster_diff.
- Gates green on 2c8f068; main fast-forwarded to the PROGRESS commit after this line. INBOX read again: nothing newer
  than the 2026-10-28 #131 entry. No release build, nothing published, redroid not touched.
## #117 (worker w-d6b255): Turnstile's widget frame throws "Uncaught TypeError" with no message (claude.ai)

- Claimed 2026-10-29. Usage: weekly all-models 60 % (claude-usage), under the 85 % guard. Inbox read up to
  2026-10-28 (#131). Worktree ~/projects/browser-wt/cf was gone (branch cf merged into main at 6f5e374); recreated it
  with `git worktree add` and fast-forwarded cf to main 052ab6d. The owner's screenshot
  (reports/turnstile/2026-10-24/claude-ai-turnstile-typeerror.jpg) was in the removed worktree and is not anywhere
  under ~/projects (find): it cannot be committed; the brief's text of it is all there is. out/c87 (the #87 harness)
  is gone too; rebuilt under out/c117.
- Baseline host suites on cf = main 052ab6d [logs/203233-117-host-tests-baseline.log]: "suites failed 0"; web_globals
  459/0/0, js_frames 49/0/0, browser 196/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 15)",
  html5lib_tokenizer 6976/0/60 skipped (the known skip list). clang 22.1.8.
- Live run 1, sahibinden.com, Java SiteProbe diagnostic copy (out/c117/src, saves bodies to out/c117/fetched; not in the
  tree) [logs/205249-117-live-1-sahibinden.log]: 403 page, orchestrate (585 KB), the flow POST, api.js (86 732 B,
  c787ce48cf6b), the widget document (615 KB, one inline script of 595 600 chars, no newlines); then nothing for 30 s,
  no console error, no request from the widget frame. User-Agent sent: honest, checked on loopback
  (out/c117/uaserver.py: header "Mozilla/5.0 (Android 16; Mobile) Browser/0.117"; the probe's "[ua]" line before the
  first page reads the blank tab's environment and shows Chrome's string, which is not what is sent).
- Step 1, why the message is empty: (a) the widget script itself throws message-less TypeErrors: 8 `throw new
  TypeError` sites in out/c117/widget-inline.js, its own type assertions (strings decoded with out/c117/d0.py, a copy
  of its d0 decoder: `typeof x !== "function"`, `"number"`, `"object"`, `Object.prototype.toString` ===
  "[object Uint8Array]"); (b) our console keeps natives' messages, frame errors included [logs/205803-117-empty-
  message-probe.log]: in the widget frame's realm, `throw new TypeError` -> "Uncaught TypeError", `null.x` ->
  "Uncaught TypeError: cannot read property 'x' of null", a host getter with a wrong this -> "Uncaught TypeError: not
  a DOM node", appendChild with a wrong this -> same. So the owner's line is one of the script's own assertions
  failing (Chrome prints the same "Uncaught TypeError" for it), not a dropped message.
- Offline harness (out/c117/fx: harness page, api.js with the widget URL and id pinned, the saved widget document)
  [logs/205721-117-harness-3.log]: the frame runs: init, requestExtraParams, translationInit, food 1..7, three POSTs
  to /cdn-cgi/challenge-platform/h/g/fo/... (404 offline), then fail 300010 and the error callback. No TypeError.
- Live run 2 [logs/205841-117-live-2-sahibinden.log] (message listener installed by the probe's eval): this time the
  frame went on: init, requestExtraParams, translationInit, food 1..33, the widget's flow POST (fo, 200), two eb
  POSTs (200, 2 B), a streamed GET https://brunhild.challenges.cloudflare.com/cdn-cgi/challenge-platform/h/g/i/...,
  "overrunBegin", then nothing; no console error. Bodies not saved (save directory made too late).
- Live run 3 [logs/210034-117-live-3-sahibinden.log]: same sequence, bodies saved (out/c117/fetched3: widget 621 KB,
  fo answer 859 KB). No uncaught TypeError in any of the three live runs on this tree. The console shows the widget's
  `console.log("%c%o", "font-size:0;color:transparent", error)` lines raw: we do not implement the Console
  Standard's format specifiers (Formatter). Not fixed (see the result).
- Offline replay of run 3 (out/c117/fx3: harness, api.js with that run's widget id and URL pinned, the saved widget
  document with its 9 `throw new TypeError` sites instrumented, the saved fo/eb answers) [logs/210226-117-replay-1.log,
  logs/210344-117-replay-2.log]: the widget's assertions do fail here, caught by its own VM: site 6 (Tx, `typeof x
  !== "function"`) and site 2 (G_, the VM's call: `typeof callee !== "function"`), each with an undefined value.
- Which property was undefined: a diagnostic QuickJS copy (out/c117/qjs, not in the tree) that keeps a ring of the
  last 64 property reads that found nothing (class, constructor, name), dumped when the instrumented site reads a
  marker [logs/211519-117-replay-ring.log]. At each failed assertion the read just before it was:
  Intl.DisplayNames (twice), Intl.ListFormat, Intl.RelativeTimeFormat.prototype.resolvedOptions, and
  getExtentOfChar on an SVG <text> element. (A Proxy spy on interface prototypes [logs/210623-117-replay-spy-2.log]
  and shims for baseURI, plugins, AudioContext, Notification, serverTiming, BroadcastChannel
  [logs/210733..211003-117-replay-shim*.log] did not move them: those were red herrings.)
- F1 red [logs/211707-117-intl-red.log]: web_globals "passed 459 failed 3" (intl_list_format, intl_display_names,
  intl_relative_time_resolved_options; tests/test_web_globals.c test_intl_display_names_list_format). Fix
  (src/js/intl.js): Intl.ListFormat with CLDR's English patterns, Intl.DisplayNames without names (ECMA-402: of() returns the canonical code for fallback "code", undefined for "none"; codes validated, RangeError
  otherwise), RelativeTimeFormat options, resolvedOptions, formatToParts and supportedLocalesOf; the three
  report "en" as their locale unless the request is English, and supportedLocalesOf keeps English tags only. Green
  [logs/211805-117-intl-green.log]: "passed 462 failed 0". Replay after [logs/211815-117-replay-ring-after-intl.log]:
  the Intl assertion failures are gone; next one: console.dirxml.
- F2 red [logs/211921-117-dirxml-red.log]: "passed 462 failed 2" (console_dirxml_defined, console_dirxml_logs). Fix
  (src/js/prelude.js console block): dirxml logs like log (Console Standard, logging functions: Logger("dirxml", data)). Green
  [logs/211934-117-dirxml-green.log]: "passed 464 failed 0". Replay after [logs/211950-117-replay-ring-after-dirxml.log]:
  one failed assertion left, SVG getExtentOfChar; the frame then waits on the streamed brunhild /i/ request (404
  offline).
- Gate on a frozen copy (~/projects/browser-wt/cf117-frozen, HEAD c3c07b9 + the three changed files; the tree
  committed differs from it in four comment lines only, citations made section-number-free; web_globals rerun on it
  [logs/214712-117-web-globals-final.log] 464/0/0). Host suites [logs/212122-117-gate-host-tests.log]: "suites failed
  0"; web_globals "passed 464 failed 0 skipped 0", wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved
  15)" (same as baseline), html5lib_tokenizer 6976/0/60 skipped (known list). clang 22.1.8, JDK 21.0.12.1.
  ASan+UBSan (gcc 14.2.0) [logs/214700-117-gate-asan.log]: "suites failed 1": script_cache 26/1/0,
  flush_returns_when_paused_mid_job, the known timing flake (#89, #102, #118 recorded it; script_cache.c and its test
  are untouched here: `git diff HEAD -- src/c tests/test_script_cache.c` is empty); the same binary alone
  [logs/221617-117-asan-script-cache-rerun.log, logs/221641-117-asan-script-cache-rerun-2.log]: 26/1, then 27/0, 27/0,
  26/1. Every other suite failed 0 (web_globals 464/0/0); the one AddressSanitizer SEGV is test_error_log's
  deliberate crash child; linux_smoke, DomTest, BrowserTest, raster_diff skipped by design under SANITIZE.
- Conformance: no suite in the checkouts covers these (WPT has no console/ directory here; Intl is a prelude
  module, not the engine test262 runs against). Cost: Intl is read on first use, so a page that never touches it
  pays nothing new; console.dirxml is one more property at prelude start. Not measured.
- Live run 4, after the fixes [logs/221747-117-live-4-after-fixes.log] (the fourth and last live load; 60 s): the
  same sequence as runs 2 and 3: widget document (631 KB), init, requestExtraParams, translationInit, food 1..54,
  fo POST (200), eb POST (200), the streamed GET to brunhild.challenges.cloudflare.com/.../i/..., overrunBegin, then
  nothing; no console error; the page stays on "Just a moment...". Whether that streamed GET answered is not
  recorded (the probe's recorder hears whole answers only): the next thing to look at.
- Done 2026-10-29 22:20. Commits on cf: c3c07b9 (PROGRESS), 83a96d1 (the fixes). No build, nothing published.
  ~/projects/browser-wt/cf117-frozen (the gate's copy) removed.

## #140 merge cf 6c3ac69 (#117 Intl.DisplayNames, ListFormat, RelativeTimeFormat.resolvedOptions, console.dirxml) into main (worker w-159551, 2026-10-30)

- 00:4x start. claude-usage weekly all-models 73 % (< 85 %). INBOX read: nothing newer than the 2026-10-28 #131 entry.
  Worktree ~/projects/browser-wt/merge140 (on disk), detached at main 0264a08.
- Merge commit 603d74e = 0264a08 + 6c3ac69 only. Conflicts: NOTES.md and PROGRESS.md, append-only; both kept, main's first (0 lines removed vs either parent). src/c/script_cache.c untouched by the merge (git diff 0264a08: 0 lines). main not moved yet.
- Host suites on 603d74e (clang 22.1.8, openjdk 21.0.12.1) [logs/003139-140-suites.log]: "suites failed 0", exit 0; web_globals "passed 464 failed 0 skipped 0" (+5 from #117 over #138's 459), browser 200/0/0, about 113/0/0, panels 65/0/0, js_dom 95/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", linux_smoke 30/0/0, html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan running.
- ASan+UBSan gcc 14.2.0 on 603d74e [logs/005742-140-asan.log]: "suites failed 0", exit 0; web_globals 464/0/0, browser
  200/0/0, about 113/0/0, panels 65/0/0, media_element 70/0/0, script_cache 27/0/0 (the known #122 flake did not
  show); UBSan "runtime error" lines 0; the one AddressSanitizer SEGV is test_error_log.c:140 test_crash_child
  (deliberate). Skipped under SANITIZE as always: linux_smoke, DomTest, BrowserTest, raster_diff.
- Gates green on 603d74e; main fast-forwarded to the PROGRESS commit after this line. INBOX read again: nothing newer
  than the 2026-10-28 #131 entry. No release build, nothing published, redroid not touched.

## #122 (worker w-d6b255, 2026-10-30): script_cache flush_returns_when_paused_mid_job under ASan

- Claimed 00:5x. Usage 73 % weekly (guard 85 %). Inbox read to 2026-10-28. heap fast-forwarded to main 0264a08.
  Seen once more by me during #117's gate (2 of 4 ASan runs of the unchanged suite failed, logs on branch cf).
- Reading (src/c/script_cache.c writer_main/flush/pause, tests/test_script_cache.c:517): the test queues three 2 MB
  scripts with run_page, one after another on the JS thread, while the writer already compiles the first. It then
  polls until `queued <= 2` and pauses 10 ms after starting the flush. Nothing stops the writer from having finished
  job 1 and taken job 2 before that pause: then the pause lands mid job 2, `writes` reads 1 at once, and flush must
  wait for job 2, which under ASan at nice 10 can exceed the test's 2 s. "writes then 1, at the end 3" is exactly that
  shape. Hypothesis until the diagnostic below shows which job was in hand at the pause.
- Diagnostic copy of the test (out/c122/test_script_cache_diag.c: stats at the first poll's break and at the pause,
  every thread's state and wait channel on failure). Clean runs [logs/003953-122-asan-diag.log,
  logs/004433-122-asan-diag-loaded.log, logs/*-122-asan-runsh-binary-reruns.log]: 13 of 13 passed, each with "first
  poll break: queued 2 writes 0" (job 1 in hand at the pause). The failure, caught once
  [logs/*-122-asan-diag-fail.log]: "first poll break: queued 1 writes 1", "at pause: queued 1 writes 1": job 1 was
  already written and job 2 in hand when the test paused; the writer thread was running (R, nice 10) and the flush
  thread correctly waiting on `idle` (futex) for job 2, which took over the test's 2 s under ASan. So: the test's own
  timing, not a race in flush or pause. It passes whenever run_page of scripts 2 and 3 on the JS thread outlasts the
  writer's first job (which is why #116's 13:14 run and these 13 passed): inference from the two states seen.
- Fix (tests only; script_cache.c unchanged): tests/test_script_cache.c test_flush_returns_when_paused_mid_job drives
  the writer's states: paused while the three scripts are queued (queued 3, writes 0), unpaused until the queue shows
  job 1 taken (sched_yield poll, no sleep), paused again, precondition checked (queued 2, writes 0), then flush must
  return (pthread_timedjoin_np, 60 s bound for a failing run only) with writes 1 and queued 2. ASan 3 of 3 passed
  [logs/005148-122-deterministic-asan.log]. Red against the bug it guards: with F12's fix reverted in script_cache.c
  (idle broadcast only on an empty queue, no broadcast from pause) [logs/005640-122-red-with-f12-reverted.log]:
  "flush still waiting after 60 s, then writes 1 queued 2", script_cache 26/1; file restored. TSan (gcc 14.2.0,
  setarch -R) 2 runs [logs/010023-122-tsan-script-cache.log]: 27/0/0 each, no ThreadSanitizer warning.
- Gate (frozen copy ~/projects/browser-wt/c122-frozen = heap 0264a08 + this test, byte-identical to the commit): host
  suites [logs/010134-122-gate-host-tests.log] "suites failed 0" (script_cache 27/0/0, wpt_fast "passed 273 failed 265
  skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 standing skips; clang 22.1.8, JDK 21.0.12.1);
  ASan+UBSan gcc 14.2.0 [logs/010134-122-gate-asan.log] "suites failed 0", script_cache 27/0/0 (the SEGV line is
  test_error_log.c:140's deliberate crash child; linux_smoke, DomTest, BrowserTest, raster_diff skipped by design under
  SANITIZE). Done 2026-10-30.

## #105 panels phase 2: the desktop chrome into the core (worker w-992f50, 2026-10-29)

- 22:00 start. claude-usage weekly all-models 64 % (< 85 %). INBOX read up to the 2026-10-28 #131 entry (nothing newer).
- Phase 0: main (0264a08) merged into viz as f20ad54; its tree equals main's (git diff main f20ad54: 0 lines), which was
  gated by #138 (suites failed 0 [logs/210600-138-suites.log], ASan+UBSan suites failed 0 [logs/213130-138-asan.log]).
- Baseline binary: scripts/build-linux.sh dev on f20ad54 -> out/chrome-base-linux [logs/*-105-build-linux-base.log].
- New tests/chrome-screens.sh BINARY OUT [SIZES]: 5 chrome states (tabs, select open, console with lines, URL focused,
  palette ">re") at 1280x800 1024x700 640x480 412x800 on a private Xvfb; fixture tests/fixtures/chrome-select.html.
  A/A on the base binary: 20 of 20 PNGs byte-identical between two runs [logs/*-105-screens-base-aa.log], so cmp is a
  usable before/after check. Base screens in out/chrome-screens/base (not committed: out/ is build output).
- Step A (chrome code into the core): src/c/chrome.{h,c} new (181 + 527 lines): ChromeShown/ChromeSelect (were each
  skin's ShownChrome/ShownSelect), ChromeFocus, ChromeLineEditor + chrome_editor_key over ChromeEditKey (skins map
  keysyms / VKs: linux_main.c edit_key, win32_main.c edit_key), CHROME_HIT_* (the bindings headers' button tables
  use them), ChromeView (focus, editors, list, hits), chrome_build (strip, toolbar, status bubble, console, select,
  palette), chrome_url_enter, chrome_palette_move. linux_main.c 2176 -> 1701 lines, win32_main.c 1715 -> 1251.
- Linux dev build [logs/*-105-build-linux-chrome.log]; screens after vs base [logs/*-105-screens-after.log]: 20 of 20
  PNGs byte-identical (cmp). Windows dev exe [logs/*-105-build-windows-dev.log] compiles; check-windows.sh on it
  "checks passed 8 failed 0" [logs/*-105-check-windows-dev.log]; not run (no Windows here, Wine not installed per
  INBOX: nothing says it is).
- tests/test_chrome.c (new suite chrome, in tests/run.sh): "suite chrome: passed 36 failed 0 skipped 0" (single run).
- Host suites on step A (clang 22.1.8, openjdk 21.0.12.1) [logs/221827-105-suites-stepa.log]: "suites failed 0", exit 0;
  chrome 36/0/0 (new), browser 200/0/0, about 113/0/0, panels 65/0/0, windows_compile 50/0/0 and macos_compile 46/0/0
  (one more each than #138: chrome.c compiles for both), linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0
  (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan started
  [logs/222813-105-asan-stepa.log].
- Stopped here (worker w-992f50 handed back mid-item; item released to the queue). State for a successor:
  step A is in the viz worktree UNCOMMITTED (src/c/chrome.{h,c}, tests/test_chrome.c, tests/chrome-screens.sh,
  tests/fixtures/chrome-select.html, the two skins, bindings headers, build lists, NOTES "#105"). Host suites green;
  the ASan+UBSan run [logs/222813-105-asan-stepa.log] was still running. Next: read its result; if "suites failed 0",
  run Speedometer, then commit step A. Then step B (NOTES "#105" Step B).
- (worker w-159551, resumed 22:29; usage 66 % weekly all-models.) ASan+UBSan on step A (gcc 14.2.0)
  [logs/222813-105-asan-stepa.log]: "suites failed 0", exit 0; chrome 36/0/0, browser 200/0/0, about 113/0/0, panels
  65/0/0, web_globals 459/0/0, media_element 70/0/0, windows_compile 50/0/0, macos_compile 46/0/0; UBSan "runtime
  error" lines 0; the one AddressSanitizer SEGV is test_error_log.c:140 test_crash_child (deliberate). Skipped under
  SANITIZE as always: linux_smoke, DomTest, BrowserTest, raster_diff. No TSan: step A adds no thread.
- Speedometer on step A [logs/230133-105-speedometer-stepa.log]: 20 of 20 workloads "done true", 20 "no error" (main's
  tests/fixtures/speedometer symlinked in for the run and removed after; the log's "exit 1" is the script's final grep,
  as at #97). Step A committed next.
- Step A committed as 1a5a133.
- Step B (the chrome as panels) written: layout kinds tabs/toolbar/console and sizes "40px" / "0.4,140px"
  (config.c config_panel_parse), the shipped layout lines (config_shipped.c, ids 1-6), panels.c place() (px first,
  shares with floors, the largest share takes the remainder), build_tree/claim (user line replaces the shipped line
  with its id in place; no page or no toolbar -> the shipped tree; a second piece of a kind takes no room),
  PlatformPanels.tabs/toolbar/console + laid_out (platform.h), chrome_default_layout (chrome.c) for the skin before
  the core answers, chrome_build drawing each piece in its rect, both skins posting the whole window as the area.
- Quick suites (zig cc, not the full run) [logs/230251-105-stepb-quick1.log]: "suite chrome: passed 40 failed 0
  skipped 0" (default_layout_is_the_shipped_layout: 18 of 18 size x console cases equal), "suite panels: passed 85
  failed 0 skipped 0".
- Linux dev build [logs/230423-105-build-linux-stepb.log] -> out/chrome-stepb-linux; screens vs base (f20ad54)
  [logs/230518-105-screens-stepb.log]: 20 of 20 PNGs byte-identical (cmp).
- 23:0x Finding on the first step B screens: at 333x211 the core laid the page out with the console open (page 0 px
  tall) because the core's console_open is the console-text subscription, which the Linux skin turns on for
  --console-file with the console closed (linux_main.c, "if (app->console_file)"). Fix: the console panel's room
  follows a separate flag on the area post, browser_post_panel_area(browser, width, height, console_shown)
  (browser.h; posted_area is now 3 floats in both skins); browser_post_console_open keeps meaning "send me the text".
- Quick suites after it [logs/231012-105-stepb-quick2.log]: chrome 40/0/0, panels 85/0/0. Linux dev build
  [logs/231031-105-build-linux-stepb2.log]. Screens [logs/231127-105-screens-stepb2.log], six sizes x 5 states, run
  twice: B/B 30 of 30 identical; base vs B 27 of 30 identical (1280x800 1024x700 640x480 412x800 1200x657 all
  identical; base A/A at 1200x657 and 333x211 identical [logs/230731-105-screens-stepb-odd2.log]). The 3 differences
  are 333x211 with the console open (console, url-focus, palette states): rows 71..205. Why: the window is shorter
  than 74 + 140 px. Before, the console started at 74 and ran 3 px past the window's bottom; now the layout puts it
  flush with the bottom (y 71, the floor of 140 px) and the toolbar's last 3 px are under it. Only windows under
  214 px tall with the console open differ; kept (the input line can no longer be cut off).
- The palette opens upward when the toolbar is at the window's bottom (chrome.c build_palette; test
  palette_opens_upward_over_a_bottom_toolbar). Quick chrome suite 41/0/0 [logs/*-105-stepb-quick3.log].
- New tests/chrome-layouts.sh (a view beside the page, toolbar at the bottom, no tab strip, console + bottom toolbar,
  palette upward) on the step B binary [logs/231542-105-layouts-stepb.log]; the trace's page rects:
  0,74 696x626 / 0,34 696x626 / 0,0 696x660 / 0,0 696x396 / 0,0 696x660. PNGs in out/chrome-layouts (looked at).
- Windows dev exe on step B [logs/231622-105-build-windows-stepb.log] compiles (zig 0.17.0); check-windows.sh
  "checks passed 8 failed 0" [logs/231718-105-check-windows-stepb.log]. Not run: no Windows, Wine not installed (INBOX
  says nothing about Wine).
- Host suites on step B (clang 22.1.8, openjdk 21.0.12.1) [logs/231751-105-suites-stepb.log]: "suites failed 0", exit 0;
  chrome 41/0/0, panels 85/0/0, about 113/0/0, browser 200/0/0, config 36/0/0, windows_compile 50/0/0, macos_compile
  46/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer
  6976/0/60 (standing skips).
- Then two single-use helpers inlined (panels.c: the same-id lookup in build_tree, the shipped-line check in
  panels_close; code style) [logs/*-105-stepb-quick4.log: panels 85/0/0, chrome 41/0/0]; final host suites and
  ASan+UBSan started on that tree [logs/*-105-suites-stepb-final.log, logs/*-105-asan-stepb.log]. NOTES "#105" Step B
  written.
- Final host suites on the step B tree [logs/232545-105-suites-stepb-final.log]: "suites failed 0", exit 0; chrome
  41/0/0, panels 85/0/0, about 113/0/0, browser 200/0/0, config 36/0/0, windows_compile 50/0/0, macos_compile 46/0/0,
  linux_smoke 30/0/0, web_globals 459/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)",
  html5lib_tokenizer 6976/0/60 (standing skips). clang 22.1.8. ASan+UBSan running next in the same chain.
- New tests/measure/chrome_build_bench.c + chrome_ab.sh + chrome_ab.py: chrome_build per paint, A = 1a5a133's
  chrome.c vs B = this tree's, A2 = A; smoke run of 1 round OK (same list bytes and hits on both sides). The A/B runs
  after ASan (2 vCPUs: not beside it).
- ASan+UBSan first try on step B [logs/233157-105-asan-stepb.log]: exit 1 before any suite: gcc -Werror
  format-truncation in test_chrome.c:321 (a detail string; clang does not warn). Fixed with "%.240s"; the changed
  files compiled with gcc -O1 -fsanitize -Werror before rerunning.
- ASan+UBSan on step B (gcc 14.2.0) [logs/235557-105-asan-stepb.log]: "suites failed 0", exit 0; chrome 41/0/0,
  panels 85/0/0, about 113/0/0, browser 200/0/0, config 36/0/0, media_element 70/0/0, web_globals 459/0/0,
  windows_compile 50/0/0, macos_compile 46/0/0; UBSan "runtime error" lines 0; the one AddressSanitizer SEGV is
  test_error_log.c:140 test_crash_child (deliberate). Skipped under SANITIZE as always: linux_smoke, DomTest,
  BrowserTest, raster_diff. No TSan: no thread added. Speedometer and the chrome A/B run next.
- Speedometer on step B [logs/002746-105-speedometer-stepb.log]: 20 of 20 "done true", 20 "no error" (fixtures
  symlinked from main for the run, removed after; the "exit 1" is the script's final grep).
- chrome_build A/B, step B vs 1a5a133 (clang -O2, 15 rounds A/B/A2) [logs/002808-105-chrome-ab.log + .verdict.txt]:
  B/A median 1.036, min 1.030; floor A2/A 1.003 / 0.994: slower by 3.6 % (721 -> 747 ns). Held-layout variant
  [logs/002910-105-chrome-ab-sent.log + .verdict.txt]: 1.038 / 1.038, floor 1.005 / 1.000: slower by 3.8 %. Accepted,
  reasons in NOTES "#105". Page-load A/B not run: the page-load bench posts no panel area and the page's load,
  layout and raster files are not in the diff (named in NOTES).
- 00:3x Step B committed as 0288cd0. INBOX read again: nothing newer than the 2026-10-28 #131 entry. No release build, nothing published, redroid not touched. Item #105 done.

## #113 resumed (worker w-d6b255, 2026-10-29): (1) inline style as a declaration block, owner's choice (b)

- Claimed 22:1x. Usage 65 % weekly (guard 85 %). Inbox read to 2026-10-28. compat merged main 052ab6d (d881c53;
  NOTES/PROGRESS append conflicts kept both sides). Design written first: NOTES.md "#113" (5ca54a5).
- Red [logs/222446-113-inline-style-red.log]: tests/test_js_dom.c test_inline_style_block (AdSense's reset pattern: 40
  real + 160 custom properties, setProperty(..., 'important'), 200 rounds = 40 000 writes on one element) ->
  "QuotaExceededError: the page's DOM is out of memory", the owner's error; "suite js_dom: passed 102 failed 3"
  (adsense_reset_loop_no_quota_error, adsense_reset_loop_pool_linear, and style_block_replace_moves_last: the old code
  returned getPropertyValue('margin-top') as "3px !important"; CSSOM's value has no priority). The
  test_inline_style_views guards (serialization format, order, outerHTML, selectors, clone, setAttribute/removeAttribute
  winning, emptied block, display flag) passed on the old code.
- Fix: src/c/dom.h/.c InlineStyle/InlineDeclaration blocks, document_style_set/get/flush/flush_all, NODE_FLAG_STYLE_STALE;
  document_set_attribute/remove_attribute('style') drop the block; style_compute flushes stale blocks first; js_dom.c
  set_style_value/style_value on the block, flush before getAttribute, cssText, innerHTML/outerHTML, querySelector*,
  matches/closest, adoption, observers' old value. Green [logs/222839-113-inline-style-green.log]: "suite js_dom:
  passed 105 failed 0 skipped 0"; AdSense pattern "pool +9591 bytes, nodes 39 -> 40" for the 40 000 writes (before:
  the 128 MB pool exhausted). web_globals 460/0/0, js_events 45/0/0, js_lifetime 22/0/0
  [logs/*-113-inline-style-js-suites.log].
- Layout A/B (tests/measure/layout_ab.sh, clang 22.1.8 -O2, base 5ca54a5 = c113-base worktree vs the block, 15 rounds x
  21 first frames, rotating A/B/A2, host under load from one other lane) [logs/*-113-inline-style-layout-ab.log +
  .verdict.txt]: every site and metric within noise: hackernews layout +0.1 % (floor +-1.9 %), style +0.8 % (+-1.9 %),
  total -0.1 % (+-1.3 %); wikipedia total +0.1 % (+-2.4 %); kagi total +0.1 % (+-2.0 %). Gate hackernews layout PASS.
  The per-write cost of setProperty on small styles was not measured (the AdSense case went from failing to +9.6 KB).
- (5) missing-web-api only for real names: scripts/gen-web-api-names.py writes src/c/web_api_names.h (1322 names from
  WPT interfaces/*.idl at 819e9fa2: Window-exposed interfaces and namespaces, legacy aliases and factory functions,
  Window's and its mixins' members); js_web.c is_web_api_name (binary search) gates js_web_note_missing_api. Red
  (old js_web.c) [logs/223633-113-missing-api-red.log]: web_globals "passed 460 failed 1" (page_function_not_called_
  missing_api: "missing web API: getCookie"); green [logs/223655-113-missing-api-green.log] 461/0/0.
- (6) log header UA: browser_commands.c run_log_export prints the UA in effect for the global ua key (honest by
  default) and one "user agent override: site|tab ...: <word> (<string>)" line per override. Red (old file)
  [logs/223723-113-log-header-ua-red.log]: browser "passed 200 failed 2" (command_log_export_user_agent_in_effect,
  _overrides); green [logs/223911-113-log-header-ua-green.log] 202/0/0.
- Gate 1 (tree 5ca54a5 + (1) only, frozen copy ~/projects/browser-wt/c113-frozen) host suites
  [logs/223356-113-gate-host-tests.log]: "suites failed 0"; js_dom 105/0/0, wpt_fast "passed 273 failed 265 skipped 0
  (regressions 0, improved 16)".
- Gate 2 (tree + (1)(5)(6)) host suites [logs/230131-113-gate2-host-tests.log]: "suites failed 0" (js_dom 105, web_globals
  461, browser 202). ASan+UBSan [logs/230131-113-gate2-asan.log]: "suites failed 1": js_dom adsense_reset_loop_no_quota_error
  "InternalError: out of memory". Cause, mine: document_style_flush sized its text at name + value + 14 per declaration,
  and an !important one needs 15 (' ' + name + ': ' + value + ' !important' + ';'): one byte past the arena block per
  important declaration, into the page arena that QuickJS shares; ASan (with the probes split out) then reported
  use-after-poison reading the "true" atom string [logs/*-113-asan-js-dom-heap.log]. Fixed (dom.c, +15); js_dom under
  ASan 105/0/0 [logs/235727-113-asan-js-dom-after-fix.log], clang 105/0/0. The arena does not poison the slack inside
  live blocks, which is why ASan saw the corruption only when something read a block the overflow had clobbered.
- Gate 3 (tree + (1)(5)(6) + the flush fix; the frozen copy is byte-identical to what is committed) host suites
  [logs/235902-113-gate3-host-tests.log]: "suites failed 0"; js_dom 105/0/0, web_globals 461/0/0, browser 202/0/0,
  wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing
  skips). clang 22.1.8, JDK 21.0.12.1. ASan+UBSan gcc 14.2.0 [logs/235902-113-gate3-asan.log]: "suites failed 0" (the
  SEGV line is test_error_log.c:140's deliberate crash child; linux_smoke, DomTest, BrowserTest, raster_diff skipped
  by design under SANITIZE). Committed as three commits ((1), (5), (6)); only the last tree ran the full gate.

## #141 merge heap 999dd0a, viz 8ace9de, compat 67fb6d0 into main (worker w-b37877, 2026-10-30)

- start: claude-usage weekly all-models 80 % (< 85 %). INBOX read: nothing newer than the 2026-10-28 #131 entry.
  Worktree ~/projects/browser-wt/merge141 (on disk), detached at main 1d270a7.
- Merges, in order, one gate on the final tree: 2d476d5 = 1d270a7 + heap 999dd0a (#122); b423639 = 2d476d5 + viz
  8ace9de (#105); 8fa1be9 = b423639 + compat 67fb6d0 (#113 partial). Conflicts only in NOTES.md/PROGRESS.md
  (append-only; both kept, main first; 0 lines removed vs either parent at each merge). No code conflicts.
  tests/fixtures/speedometer symlinked from the main tree (gitignored). main not moved yet.
- Host suites on 8fa1be9 (clang 22.1.8) [logs/020346-141-suites.log]: killed by my own `timeout 3000` (exit 124) at
  kagi_stream, under loadavg 6-7 on 2 vCPUs (daily-learn Gradle unit tests + the #110 lane's suites running at the same
  time); kagi_stream, raster_diff, linux_smoke not reached, to be run alone. Every suite that ran: failed 0 (web_globals
  466/0/0, browser 202/0/0, panels 85/0/0, js_dom 105/0/0, script_cache 27/0/0, html5lib_tokenizer 6976/0/60 standing
  skips, html5lib_tree 1792/0/0), except wpt_fast "passed 273 failed 265 skipped 0 (regressions 1, improved 15)":
  REGRESSION /url/failure.html subtests_passed 249 -> 0, outcome HANG.
- /url/failure.html alone (a META timeout=long test, limit 3 x 4000 ms): final tree HANG
  [logs/025430-141-wpt-url-failure-final.log]; main 1d270a7's build (merge140 worktree, same source) also HANG/0
  [logs/025827-141-wpt-url-failure-main.log]. With --timeout 20000: final 312 subtests passed in 68 s
  [logs/025649-141-wpt-url-failure-final-t20s.log], main 312 in 70 s [logs/030050-141-wpt-url-failure-main-t20s.log].
  Same result on main and on the merged tree: the hang is the machine load against the 12 s limit, not a merge.
- ASan+UBSan gcc 14.2.0 on 8fa1be9 [logs/025346-141-asan.log]: "suites failed 0", exit 0; web_globals 466/0/0, browser
  202/0/0, about 113/0/0, panels 85/0/0, chrome 41/0/0, media_element 70/0/0, script_cache 27/0/0, error_log 20/0/0;
  UBSan "runtime error" lines 0; the one AddressSanitizer SEGV is test_error_log.c:140 test_crash_child (deliberate).
  Skipped under SANITIZE as always: linux_smoke, DomTest, BrowserTest, raster_diff.
- Speedometer on 8fa1be9 [logs/034558-141-speedometer.log]: 20/20 "done true", 20 "no error" (exit 1 is the script's
  last error grep finding nothing).
- Suites the timeout cut, plus wpt_fast again, alone on 8fa1be9 (loadavg 4.4-5.5) [logs/034641-141-suites-tail.log]:
  kagi_stream 2/0/0, raster_diff 6/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0,
  improved 16)" (/url/failure.html back within its limit). DomTest 17/0/0 and BrowserTest passed in the first run.
  clang 22.1.8, gcc 14.2.0, openjdk 21.0.12.1.
- Merge heap 999dd0a (#122) -> 2d476d5: gated on the final tree 8fa1be9 [logs/020346-141-suites.log,
  logs/034641-141-suites-tail.log, logs/025346-141-asan.log, logs/034558-141-speedometer.log]; script_cache 27/0/0 in
  both builds.
- Merge viz 8ace9de (#105, panels phase 2) -> b423639: gated on 8fa1be9 [same logs]; panels 85/0/0, chrome 41/0/0,
  browser 202/0/0, linux_smoke 30/0/0.
- Merge compat 67fb6d0 (#113 partial; #113 stays needs-input on the MessagePort design) -> 8fa1be9: gated [same logs];
  web_globals 466/0/0, js_dom 105/0/0, error_log 20/0/0.
- Gates green on 8fa1be9; main fast-forwarded to the PROGRESS commit after this line. INBOX read again: nothing newer
  than the 2026-10-28 #131 entry. No release build, nothing published, redroid not touched.
## #110 half-transparent boxes: CSS group opacity (worker w-159551, 2026-10-30)

- 01:3x start. claude-usage weekly all-models 77 % (< 85 %). INBOX read: nothing newer than the 2026-10-28 #131 entry.
  Worktree ~/projects/browser-wt/layout recreated on branch layout (was f88592a, already in main); phase 0: branch
  fast-forwarded to main 1d270a7 (no merge commit needed: layout had nothing main lacks).
- Reading: layout.h OPACITY/OPACITY_END ops exist and raster.c draws them (begin_group/end_group: a layer the size of
  the clip, composited at alpha, raster.c:1813); layout.c never emits them (paint_segment_open marks opacity < 1 as a
  stacking context, layout.c:4504; opacity 0 drops ops via PaintSegment.transparent). Plan: PaintSegment.alpha;
  paint_segment wraps paint_context of a context with 0 < alpha < 255 in synthetic OPACITY/OPACITY_END pieces;
  DisplayList.java learns kinds 11/12 (saveLayerAlpha/restore).
- Change: layout.c PaintSegment.alpha (paint_segment_open: 255 for opacity >= 1 or a CSS animation, else
  round(opacity x 255)); paint_segment writes PAINT_OPACITY_BASE+alpha / PAINT_OPACITY_END pieces around
  paint_context (both the in-flow and the deferred path), skipped inside an opacity-0 context; the byte move writes
  them as DISPLAY_OPACITY alpha / DISPLAY_OPACITY_END. DisplayList.java parses kinds 11/12, PageView.java draws them
  with canvas.saveLayerAlpha(null, alpha) / restore(). layout.h comment updated. test_layout links raster.c now
  (tests/run.sh) for the painted check.
- Red tests (tests/test_layout.c test_opacity_groups) on the base layout.c (HEAD, out/red110/layout.c), clang 22.1.8:
  "suite layout: passed 287 failed 5 skipped 0" [logs/013538-110-opacity-red3.log]: FAIL opacity_half_writes_one_group,
  opacity_group_holds_the_box_and_its_children, opacity_groups_nest, opacity_group_moves_with_its_box,
  opacity_overlap_not_darker_and_half_transparent (single ff0000ff overlap ff0000ff: solid blue). Green on the change:
  "suite layout: passed 292 failed 0 skipped 0" [logs/013548-110-opacity-green3.log]. Images: not covered by a layout
  test (no decoded image in test_layout); raster.c draws IMAGE inside a group like any op (test_raster opacity cases).
- tests/Screenshot.java (the Java2D reference the WPT runner paints with) draws OPACITY groups too: a transparent
  layer per group, composited at alpha on OPACITY_END.
- WPT: ~/tools/wpt had no css/css-color or css/compositing: `git sparse-checkout add /css/css-color/ /css/compositing/`
  (537 + 171 files, 3.4 MB + 1.6 MB checked out). Base worktree ~/projects/browser-wt/layout-base110 at 1d270a7 (on
  disk) for the before run; QuickJS objects copied from merge140's out/host (same vendor, same flags).
- tests/wpt/build-lib.sh was missing text_select.c, browser_download.c and download.c (#133/#134 added them to run.sh only): every WPT test CRASHed on the first before run [logs/013851-110-wpt-before.log: 452 run, 0 passed]. Fixed in build-lib.sh (copied into the base worktree for its build).
- WPT css/css-color + css/compositing, before (layout-base110 = 1d270a7) vs after, both with the fixed build-lib.sh and
  the runner waiting for test-wait as for reftest-wait (WptRunner.java; the first after run had
  root-element-opacity-change.html "newly failing" only because the runner shot it before its script set opacity 1)
  [logs/014718-110-wpt-before3.log, logs/014757-110-wpt-after3.log, logs/014835-110-wpt-diff3.log]: before "ran 452
  tests: 138 passed, 314 failed", after "137 passed, 315 failed"; subtests 1351/11525 both. The one difference,
  css/compositing/mix-blend-mode/mix-blend-mode-video.html, flips on both sides: the mix-blend-mode directory run 3x
  per side [logs/*-110-wpt-video-flake.log]: after FAIL, FAIL, PASS; before FAIL, FAIL, FAIL (and the very first pair
  had it FAIL before, PASS after). Video frame timing, not opacity. Opacity reftests closer without passing (differing
  pixels before -> after): clip-opacity-out-of-flow 60000 -> 50000, t32-opacity-offscreen-b 10781 -> 6301,
  t32-opacity-offscreen-with-alpha-c 8867 -> 5987; t32-opacity-basic-0.6-a passes before and after. Reports in
  reports/conformance/wpt-110-{before,after}.{md,json.gz}.
- Android sources compile against android-36's android.jar (javac, out/javacheck110); not run on a device (owner's
  phone; no emulator per JOB-RULES).
- Layout A/B, base 1d270a7 (layout-base110) vs this tree, clang 22.1.8 -O2 (tests/measure/layout_ab.sh, style_bench, 21
  first frames per process, 15 rounds A/B/A2, loadavg 2.1-2.4: host shared with another lane)
  [logs/015039-110-layout-ab.log, .verdict.txt]: every row within noise: hackernews layout -2.1 % (floor +-2.8 %),
  total -2.1 % (+-3.5 %); wikipedia layout -0.2 % (+-2.4 %), total +0.8 % (+-1.5 %); kagi layout -0.4 % (+-1.9 %),
  total +1.1 % (+-2.3 %). The fixtures' stylesheets do declare translucent opacities (wikipedia 0.5; kagi .35 .5 .7
  .8 .82: grep), so these pages are not all opacity-free; whether those rules match boxes on these pages was not
  checked. Raster: raster.c is not changed (its group code is #70's). Phone: not measured.
- Host suites + ASan+UBSan on this tree started.
- Host suites on this tree [logs/015219-110-suites.log] (clang 22.1.8, openjdk 21.0.12.1; loadavg 5-6.6 on 2 vCPUs:
  other lanes): "suites failed 1": every suite failed 0 (layout 292/0/0, raster 116/0/0, raster_diff 6/0/0, browser
  200/0/0, web_globals 464/0/0, windows_compile 49/0/0, linux_smoke 30/0/0, DomTest and BrowserTest ok,
  html5lib_tokenizer 6976/0/60) except wpt_fast "passed 273 failed 265 skipped 0 (regressions 1, improved 15)":
  REGRESSION /url/failure.html (0 subtests instead of 249). Rerun alone [logs/022933-110-wpt-fast-rerun.log]: same.
  /url/failure.html alone, 42 s, 0 subtests, on all three trees: this branch, the base (layout-base110) and main's
  merge140 (unpatched runner, built by #140's run.sh) -> the machine's load, not this change (a URL-parsing
  testharness page; no opacity). To rerun when the load drops.
- ASan+UBSan [logs/022908-110-asan.log]: exit 124 with no suite run: the 3300 s timeout ran out while gcc was still
  compiling under loadavg ~6 (2 vCPUs, other lanes). Not a result.
- 03:25 STOPPED on the usage guard: claude-usage weekly all-models 86 % (>= 85 %). Nothing committed: the change is
  in this worktree UNCOMMITTED (src/c/layout.c, src/c/layout.h, src/java/dev/meliksah/browser/DisplayList.java,
  PageView.java, tests/test_layout.c, tests/run.sh, tests/Screenshot.java, tests/wpt/WptRunner.java,
  tests/wpt/build-lib.sh, NOTES.md "#110", this file, logs/*-110-*, reports/conformance/wpt-110-*). The rule is gates
  before a commit, and ASan has not run. Next for whoever resumes: when the load is low, ASan+UBSan (HOST_CC=gcc
  SANITIZE=... tests/run.sh) and wpt_fast again (url/failure.html should give its 249 subtests back), then commit.
  Base worktree ~/projects/browser-wt/layout-base110 (1d270a7, detached, patched runner/build-lib copies) can be
  removed after.
- 2026-11-02 22:50 resumed (worker w-c5d621): claude-usage weekly all-models 0 %; loadavg 0.02. Merged main 5cede0b
  (NOTES.md/PROGRESS.md append conflicts, both sides kept) as the merge commit, then the WIP back on top.
- Host suites on the merged tree, clang 22.1.8, openjdk 21.0.12.1 [logs/225041-110-suites-merged.log]: "suites failed 0";
  layout 292/0/0, raster 116/0/0, raster_diff 6/0/0, panels 85/0/0, chrome 41/0/0, linux_smoke 30/0/0,
  wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)" (url/failure.html back on a quiet machine);
  html5lib_tokenizer 6976/0/60 (the standing CDATA-state and xmlViolation skips).
- ASan+UBSan gcc 14.2.0 [logs/234214-110-asan-merged2.log, 70 min; the first try logs/231230-110-asan-merged.log hit its
  1750 s timeout while compiling]: "suites failed 1": layout, LeakSanitizer 10880 bytes in 4 objects from
  tests/test_layout.c parse_list: test_opacity_groups reassigned `parsed` four times without free(parsed.items).
  Test-only leak; fixed. Every other suite 0 failures; UBSan "runtime error" lines 0; the one AddressSanitizer SEGV is
  test_error_log.c:140 test_crash_child (deliberate).
- After the fix, layout alone: ASan+UBSan gcc "suite layout: passed 292 failed 0 skipped 0" [logs/001455-110-asan-layout-leakfix.log],
  clang "passed 292 failed 0 skipped 0" [logs/001557-110-clang-layout-leakfix.log]. TSan not run: no thread code changed.
- A/B stays the 2026-10-30 one (base 1d270a7, all within noise); main's merge does not touch the paint path.
- Committed. Base worktree layout-base110 removed.
- #142 2026-11-03: main fast-forwarded 5cede0b -> layout 5f499ae (#110 group opacity; the branch held main already). Gate on that
  tree (worktree browser-wt/merge142): host suites, clang 22.1.8 [logs/003612-142-suites.log]: "suites failed 1" — linux_smoke
  26/4/0 (input_url, input_select_all_copy, input_select_word, input_copy: timing, under load); linux_smoke alone on 5f499ae then
  29/1, 30/0, 30/0 and on main 5cede0b 30/0 x3 [logs/0136*-142-linux-smoke-*.log, logs/014*-142-linux-smoke-merge14*-*.log]: a flake,
  not a regression; full suites re-run [logs/014236-142-suites-rerun.log]: "suites failed 0", layout 292/0/0, raster 116/0/0,
  raster_diff 6/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)",
  html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan, gcc 14.2.0 [logs/003612-142-asan.log]: "suites failed 0", exit 0,
  "runtime error" 0, the one SEGV is test_error_log.c:140 test_crash_child (deliberate); the first full ASan run on #110's final
  tree. Speedometer [logs/003612-142-speedometer.log]: 20 done true, 20 no error. Layout A/B not redone (no paint-path conflict:
  a fast-forward). No release build, nothing published.

## #106: panels, phase 3 of 4: editing the layout (worker w-542317, 2026-11-02)

- Start: claude-usage weekly all-models 0 % (guard 85 %). INBOX read (main and viz): nothing newer than the 2026-10-28
  #131 entry; no panels entry. ~/scratch/raddbg-ref/READING.md read (read only).
- Phase 0: `git merge --no-ff main` -> 330d998 (main 5cede0b already holds viz 8ace9de; the merge brings #113/#122/#140).
- Design (written before code; NOTES.md "#106" gets the final form):
  - Grammar: one new kind `stack` (`panel <id> layout <parent> stack <size> [<selected child id>]`): its children are
    views shown as stacked tabs, one at a time; the header lists them, a click selects (the line is rewritten).
  - Commands (core, config edits like panel.add): panel.split.right / panel.split.down [<source>|page],
    panel.close [id] (now also a second page; refuses the last page and the chrome pieces, says why),
    panel.move.left/-right/-up/-down [id] (to that side of the window), panel.move.into <target> [id] (stacked tab),
    panel.focus.left/-right/-up/-down and panel.focus <id> (core state Browser.panel_focus, sent to the skin),
    panel.reset (drops every user layout line). Key bindings: Ctrl+Alt+arrows focus, Ctrl+Alt+Shift+arrows move.
  - Resize: the core sends the seams between siblings (PlatformPanels.seams); a drag posts PANEL_INPUT_DRAG with the
    window position; each motion is an unsaved config edit, the release saves config.txt once.
  - Minimum size PANEL_MINIMUM_SIZE (48 px) for drags and splits.
  - Two pages: a `page` line may appear more than once (up to 4), each with the toolbar that shares its column.
    Which tab a page shows is runtime state (tab ids do not survive a restart): the page showing the active tab is
    "main" (live); the others show their tab's last frame until focused (a click or panel.focus switches the active
    tab). Live layout of two tabs at once needs per-tab viewports in the core (layout.c's viewport height is a
    static) and is out of scope; recorded as a follow-up.
  - Hand-edit errors: a tree that falls back, a missing parent, a cycle, a child of a leaf, an unknown source: one
    about:log entry per config generation, the shipped tree used when unusable.
- 23:1x Step A (core) written, not committed yet (one gate for A+B): config stack kind (config.c/h), panels.c tree
  (stacks, pages up to 4 with a toolbar each, seams, problems text), edits (split/close/move/focus/reset/drag via a
  flat Layout written as one config generation; no lines when it equals the shipped layout), refresh sends ids,
  focus, other pages, seams (platform.h PlatformPage/PlatformSeam); browser_commands.c panel.split.right/.down,
  panel.move.left/.right/.up/.down/.into, panel.focus[.left/.right/.up/.down], panel.reset; about:config "layout"
  group (sources.c); BROWSER_PALETTE_LIMIT 48 -> 64 (56 commands). Diff saved: logs/231413-106-stepA.diff.
  Quick suites [logs/*-106-quick6.log]: panels 131/0/0, browser 202/0/0, chrome 41/0/0. test_panels
  config_leaves_layout_to_panels (#104) replaced by config_shows_the_layout_group: the brief asks for the layout in
  about:config.
- 23:2x Step B (skins) written: chrome.c/h (ChromeLayout ids/others/seams, chrome_layout_from_panels,
  chrome_apply_focus, vertical tab list, other pages' toolbars and hits, seam hits), linux/win32 skins (other
  pages drawn, seam drag + resize cursors, focus keys in a view, Ctrl+Alt bindings), PlatformTabLabel.url.
  Quick suites [logs/232633-106-quick7.log]: chrome 54/0/0, panels 131/0/0. Linux dev build
  [logs/231733-106-build-linux.log]; Windows dev exe [logs/231935-106-build-windows.log], check-windows.sh
  "checks passed 8 failed 0" [logs/232102-106-check-windows.log] (not run: no Windows, no Wine).
- Screens base 3a5443b vs new [logs/232411-106-screens.log]: 12/15 identical, the 3 palette screens list the new
  panel.reset row. Layout screenshots [logs/232534-106-layouts.log], out/panels-layouts-106 (looked at).
- chrome_build A/B [logs/2327..2331-106-chrome-ab*.log + verdicts]: held layout B/A 0.994 (floor 1.002), per-paint
  recompute B/A 1.009 (floor 1.004) after dropping a 1.1 KB memset; first runs' 4-5 % was the bench copying the
  grown ChromeLayout per build (bench now passes a pointer). NOTES.md "#106" written.
- Gate started on a frozen copy (scratchpad/frozen = HEAD 1da8997 + the diff): host suites
  [logs/233238-106-suites.log], then ASan+UBSan [logs/233238-106-asan.log].
- Gate on the frozen tree (src identical to this commit): host suites [logs/233238-106-suites.log] "suites failed 0",
  exit 0, clang 22.1.8: panels 131/0/0, chrome 54/0/0, browser 202/0/0, about 113/0/0, config 36/0/0,
  windows_compile 50/0/0, macos_compile 46/0/0, linux_smoke 30/0/0, web_globals 466/0/0, wpt_fast "passed 273 failed
  265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan gcc 14.2.0
  [logs/233238-106-asan.log]: "suites failed 0", exit 0; panels 131/0/0, chrome 54/0/0, browser 202/0/0, about
  113/0/0; "runtime error" lines 0; the one AddressSanitizer SEGV is test_error_log.c:140 test_crash_child
  (deliberate). Skipped under SANITIZE as always: linux_smoke, DomTest, BrowserTest, raster_diff. No TSan: no thread.
- Speedometer [logs/003253-106-speedometer.log]: 20 "done true", 20 "no error" (fixtures symlinked from main for the
  run, removed after; the "exit 1" is the script's final grep).
- Final Linux dev build [logs/003413-106-build-linux-final.log]; layouts again [logs/003502-106-layouts-final.log],
  out/panels-layouts-106 incl. 1024x700-all-three-config.txt. No release build, nothing published, redroid not touched.
- #143 2026-11-03: viz 6fcfe3e (#106 panels phase 3, layout editing) merged into main as 260ce3d (NOTES/PROGRESS append conflicts
  kept both; no code conflict, so no chrome-screens / chrome A/B rerun). Gate on 260ce3d (worktree browser-wt/merge143): host suites,
  clang 22.1.8 [logs/014746-143-suites.log]: "suites failed 0"; panels 131/0/0, chrome 54/0/0, layout 292/0/0, raster 116/0/0,
  browser 202/0/0, about 113/0/0, windows_compile 50/0/0, linux_smoke 30/0/0, raster_diff 6/0/0, wpt_fast "passed 273 failed 265
  skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan gcc 14.2.0
  [logs/014746-143-asan.log]: "suites failed 0", "runtime error" 0, the one SEGV is test_crash_child (deliberate).
  Speedometer [logs/014746-143-speedometer.log]: 20 done true, 20 no error. No release build, nothing published.

## #119 win back #100's style cost (worker w-b37877, 2026-10-30)

- 03:52 not started: claude-usage weekly all-models 86 % (guard 85 %, JOB-RULES.md / INBOX 2026-10-23 21:40). Item blocked
  until the weekly reset (in ~3d 18h). Nothing changed in this tree.

## #113 (7) and (8) (worker w-c5d621, 2026-11-03)

- 00:17 start: claude-usage weekly all-models 0 %. INBOX read: nothing newer than the 2026-10-28 #131 entry. (3) stays
  deferred (owner 2026-11-02). Merged main 5cede0b -> 3cff24c (PROGRESS.md append conflict, both kept).
- (7) repro on Linux (out/browser-dev-linux [logs/001746-113-build-dev.log], a scratch local server): a script-inserted
  `<script src>` answered text/html, and document.write of a `<script type="text/html">` template, both log
  "<page> native | SyntaxError: unexpected token in expression: '<'", m51's shape. The live w3schoolsua page did not
  throw it today; the one ad answer fetched (text/html + nosniff) runs clean in probe_page. NOTES "#113 (7) and (8)".
  Red [logs/002812-113-7-red.log]: "suite browser: passed 202 failed 5 skipped 0"; green [logs/002936-113-7-green.log]:
  "passed 207 failed 0 skipped 0" (script_mime_cases: parser and inserted HTML-under-nosniff and image/png scripts get
  error, text/plain and text/javascript+nosniff still run, no SyntaxError).
- (8) repro on Linux: the video plays to its end on a click; the page under the subject bar was the footer's dark
  background, because w3.css's clearfix ::after (content "", display table, clear both) was dropped and the float rows
  were 0 px tall. Red [logs/003343-113-8-red.log]: "suite layout: passed 286 failed 1 skipped 0"
  (clearfix_after_contains_floats: row 0+0, footer at 0); green [logs/003433-113-8-green.log]: 287/0/0. Live after the
  fix [logs/*-113-build-dev3.log]: the page renders, the video shows and plays on a click.
- Gates on the tree with both fixes: host suites clang 22.1.8, openjdk 21.0.12.1 [logs/003717-113-78-suites.log]:
  "suites failed 0"; browser 207/0/0, layout 287/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0
  (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing CDATA-state/xmlViolation skips).
  ASan+UBSan gcc 14.2.0 [logs/005723-113-78-asan.log]: "suites failed 0", 41 suite lines, UBSan "runtime error" 0, the
  one SEGV is test_error_log.c:140 test_crash_child (deliberate); linux_smoke, DomTest, BrowserTest, raster_diff
  skipped under SANITIZE by design. TSan not run: no thread code changed.
- Not measured: the cost of the new branch in layout_pseudo (it runs only for elements with a ::before/::after) and of
  the header checks per script answer. No speed claim is made.
- Committed as two commits, (7) then (8); only the final tree ran the gates. No build handed over, nothing published.
- #144 2026-11-03: compat 8d46267 (#113 (7) script MIME/nosniff blocking, (8) clearfix ::after with clear) merged into main as
  2e1cdcd (NOTES/PROGRESS append conflicts kept both; layout.c auto-merged with #110's group opacity, no conflict). Gate on
  2e1cdcd (worktree browser-wt/merge144): host suites, clang 22.1.8 [logs/033250-144-suites.log]: "suites failed 0"; layout
  293/0/0, raster 116/0/0, browser 207/0/0, js_scripts 36/0/0, panels 131/0/0, chrome 54/0/0, linux_smoke 30/0/0, wpt_fast
  "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan gcc
  14.2.0 [logs/033250-144-asan.log]: "suites failed 0", "runtime error" 0, the one SEGV is test_crash_child (deliberate).
  Speedometer [logs/033250-144-speedometer.log]: 20 done true, 20 no error. Layout A/B vs main aff419c (tests/measure/layout_ab.sh,
  gcc 14.2.0, 15 rounds, host loadavg ~6: other lanes' ASan builds and a daily-learn Gradle run) [logs/033250-144-layout-ab.log,
  .verdict.txt]: every row within noise; hackernews total -10.3 % (floor +-55.0 %), layout +5.0 % (floor +-33.1 %); wikipedia
  total +2.8 % (floor +-7.3 %), style +6.5 % (floor +-10.6 %); kagi total -2.9 % (floor +-9.8 %), style -1.1 % (floor +-3.9 %).
  The hackernews and wikipedia-layout floors are too wide to say much; a re-run on a quiet host would tighten them. No release
  build, nothing published.

## #139 window error event for uncaught exceptions (worker w-c5d621, 2026-11-03)

- start: claude-usage weekly all-models 7 %. Worktree ~/projects/browser-wt/errorevent, branch errorevent from main 5cede0b.
- Red [logs/014710-139-red2.log]: "suite js_events: passed 46 failed 5 skipped 0" (test_error_event: listener and
  onerror see the ErrorEvent; true return and preventDefault keep it off the console; a timer's error too). The
  first red [logs/014416-139-red-test-had-no-prelude.log] ran the test on a process without the prelude. It was fixed
  to use js_test_process_with_prelude; logs/014639-139-green-test-had-no-prelude.log is that same mistake.
  Green [logs/014702-139-green2.log]: "passed 51 failed 0 skipped 0".
- Host suites, clang 22.1.8, openjdk 21.0.12.1, loadavg ~6 from other lanes [logs/014739-139-suites.log]: "suites
  failed 1". Every suite failed 0 (js_events 51/0/0, js_workers 55/0/0, web_globals 466/0/0, browser 202/0/0,
  error_log 20/0/0) except wpt_fast "passed 273 failed 265 skipped 0 (regressions 1, improved 15)":
  REGRESSION /url/failure.html 249 -> 0 subtests, the known load hang (#110, #141). wpt_fast alone after
  [logs/022023-139-wpt-fast-rerun.log]: "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", the same as main.
  html5lib_tokenizer 6976/0/60 (the standing skips).
- ASan+UBSan gcc 14.2.0 [logs/022317-139-asan.log]: "suites failed 0", 41 suite lines, js_events 51/0/0, UBSan
  "runtime error" 0; the one SEGV is test_error_log.c:140 test_crash_child (deliberate). TSan not run: no thread code.
- Committed on branch errorevent. No build, nothing published.
- #145 2026-11-03: errorevent 28cf668 (#139: an uncaught exception fires an ErrorEvent at the window) merged into main as 2f8737e
  (NOTES/PROGRESS append conflicts kept both; no code conflict). Gate on 2f8737e (worktree browser-wt/merge145): host suites,
  clang 22.1.8 [logs/052718-145-suites.log]: "suites failed 0"; js_events 51/0/0, js_scripts 36/0/0, web_globals 466/0/0,
  error_log 20/0/0, browser 207/0/0, layout 293/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0,
  improved 16)" (no /url/failure.html recurrence), html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan gcc 14.2.0: the first
  run died at a link, "No space left on device" (root disk at 20 MB free) [logs/052718-145-asan.log]; ~870 MB of regenerable build
  output in browser-wt/viz/out removed (host, host-sanitized, chrome-ab, load-bench, measure-panels); re-run
  [logs/065235-145-asan-rerun.log]: "suites failed 0", "runtime error" 0, the one SEGV is test_crash_child (deliberate).
  Speedometer [logs/052718-145-speedometer.log]: 20 done true, 20 no error. No A/B (script error path only). The disk is the next
  gate's risk: ~700 MB free after this run. No release build, nothing published.

## #68 resumed (worker w-542317, 2026-11-03): the exe under Wine

- Claimed 07:2x. Owner 2026-11-02: wine 10.0 (Debian 10.0~repack-6) with wine32:i386 installed. Usage: weekly 18 %.
  Disk: / 1.7 GB free (a full disk stopped #145's ASan an hour ago): the Wine prefix goes on disk at
  ~/.wine-browser (WINEPREFIX), its size checked after wineboot. Wine is not Windows: what runs here is evidence, not
  the owner's test.
- Wine run: wineboot [logs/*-68-wineboot.log], prefix 1.4 GB -> 136 MB by symlinking identical DLLs (disk at 278 MB
  otherwise); exe from main 8ed9ea3 [logs/*-68-build-windows-dev.log], 3 618 304 B. Ran: chrome, HTTP + HTTPS (WinHTTP),
  JS, forms, images, console, tabs, palette, two pages + seam drag, clean exit + restore. Startup to window 371-383 ms
  (first 1115 ms), RSS 74.9 MB with 3 tabs [logs/073056-68-wine-startup.log]. Findings (NOTES.md "#68 under Wine"): Wine-only missing fonts; image
  documents and SVG <img> missing in the core (Linux too). No code fix needed for Wine; tests/wine_input.c added (XTest
  driver: Wine ignores synthetic X key events). Xvfb, servers and Wine stopped (counts before/after in the transcript).


## #107: panels, phase 4 of 4: Android (worker w-a39bf3, 2026-11-03)

- Start: claude-usage weekly all-models 14 % (guard 85 %). INBOX read (viz = main copy): nothing newer than the
  2026-10-28 #131 entry. NOTES "#104", "#105", "#106" read. ~/scratch/raddbg-ref/READING.md: see below.
- Phase 0: `git merge --no-ff main` -> 0615c2c (brings #110 group opacity and #143's merge of #106).
- Design (before code):
  - Key `android.chrome native|core` (global, default native). The core sends the resolved value in
    PlatformChrome.chrome_panels; desktop skins ignore it. The Android skin switches mode when it changes.
  - The phone's shipped layout: BrowserConfig.phone picks config_shipped_phone (same settings text, other layout
    lines, same ids per piece): root split-y: page 0.6 (5), console 0.4,140px (6), tabs 40px (3), toolbar 48px (4).
    The tab strip takes room only while the skin shows it (browser_post_panel_area's flags: bit 1 tabs hidden), as
    the console's room already works; desktop never sets the bit.
  - chrome.c: a phone toolbar (ChromeFrame.phone): back (long press: forward), the URL field (title at rest, the
    address while edited, selection and IME composition drawn), the tab count (toggles the strip), the console
    button; the progress bar on its top edge. chrome_phone_layout = the phone's shipped arithmetic for the first
    paint (held equal to the core's by a test, as chrome_default_layout).
  - chrome_phone.c (new, platform-free, host-tested): what a touch on the chrome means. A tap, a long press or a
    swipe (start point, travel) -> ChromeAction {command + argument to post | focus the URL/console editor (show
    the keyboard) | page | toggle tabs | panel input}. Swipes on the toolbar as the native BottomBar: up (48 px,
    more vertical than sideways) focuses the URL field, left/right the next/previous tab without wrapping; off while
    the URL field is edited. The IME's edits arrive whole (text, selection, composition, from an EditText mirror
    as page fields do) through chrome_editor_mirror.
  - JNI (jni_browser.c): one process-lifetime PhoneChrome (a mutex; ChromeShown and the panels' rects and lists
    copied on the core thread; ChromeView on the UI thread). Java: chromeBuild -> list bytes (DisplayList.parse),
    chromePanels, chromeTouch -> action, chromeMirror, chromeEnter. Platform.panels set on Android.
  - PageView: in core mode draws the page inside the page rect (clipped, offset), then the panels' lists and the
    chrome list at density; touches outside the page (or on a chrome hit over it) go to the chrome. Native mode:
    the same draw path as before (one branch).
  - Tests: test_config (key), test_panels (phone tree, tabs flag), test_chrome (phone toolbar hits, layout
    equality), test_chrome_phone cases in test_chrome (taps, swipes, long press, mirror), BrowserTest (JNI end to
    end on the host JVM). APK: dev build + static checks only; no emulator.
- Step A (core + JNI) written, not committed (one gate for A+B): android.chrome key (config.c/h), config_shipped_phone +
  BrowserConfig.phone_layout (config_shipped.c, browser.c config_load), PANEL_AREA_* flags on the area post (browser.h;
  panels.c is_hidden: the tab strip hidden), PlatformChrome.chrome_panels, chrome.c phone toolbar + chrome_phone_layout +
  chrome_editor_mirror, chrome_phone.{h,c} (touch/IME/back -> ChromeAction), jni_browser.c (skin_panels, chrome*
  natives, postPanelArea/postPanelInput), Browser.java (ChromeAction, natives, panels()). Build lists: scripts/build.sh,
  tests/run.sh, tests/wpt/build-lib.sh, tests/measure/load_bench.sh, ua-compare.sh. Diff: logs/035600-107-stepA.diff.
  Quick suites [logs/*-107-quick1..3.log]: config 40/0/0, chrome 99/0/0, panels 136/0/0, BrowserTest 29/0/0.
- Step B (Android skin) written: PageView.java (page rect inside the view, drawList per list, chrome/panel lists at
  density, touches routed by chromeOwner: page gestures offset into the page rect, chrome taps / long presses / swipes /
  panel drags to chromeTouch), MainActivity.java (setCoreChrome on PlatformChrome.chrome_panels, postPanelArea,
  refreshChrome, applyChromeAction, chromeMirror EditText for the URL field and console input, back key and skin
  commands through the core in core mode, videos offset by the page rect). Old files in snapshots/*.before-107.
  Diff: logs/040509-107-stepB.diff. javac vs android-36 [logs/*-107-javac.log] clean.
- Dev APK [logs/*-107-build-apk-dev.log]: out/browser-dev.apk (never handed over), sha256 5e833a75...; static checks
  [logs/*-107-apk-static.log]: apksigner verified, zipalign -P 16 aligned, badging 47 / 0.47.0-73417f0e6520-dirty,
  both ABIs export the 12 chrome* + 2 postPanel* natives, dex has Browser$ChromeAction and PageView$ChromeListener.
- Quick suites [logs/*-107-quick4.log]: chrome 99/0/0, BrowserTest 33/0/0 (every new native called once on the JVM).
- Gate, host suites [logs/040522-107-suites.log] (clang 22.1.8; host load 6+ from two other lanes): "suites failed 1",
  the one being wpt_fast "passed 273 failed 265 skipped 0 (regressions 1, improved 15)": /url/failure.html 0 subtests
  vs 249 expected. Alone with the default 4 s timeout: still 0 [logs/*-107-wpt-url-failure-rerun.log]; alone with
  --timeout 20000: finished in 70 s, 312 subtests passed [logs/*-107-wpt-url-failure-20s.md]: a timeout of a long URL
  test on a loaded machine, not a result change (no URL code in this diff). Everything else green: chrome 99/0/0,
  panels 136/0/0, config 40/0/0, browser 202/0/0, about 113/0/0, web_globals 466/0/0, windows_compile 51/0/0,
  macos_compile 47/0/0, linux_smoke 30/0/0, raster_diff 6/0/0, html5lib_tokenizer 6976/0/60 (standing skips),
  ShellTest 14/0/0, DomTest 17/0/0, BrowserTest 33/0/0. ASan+UBSan running [logs/040522-107-asan.log].
- ASan+UBSan [logs/040522-107-asan.log]: "exit 124": the 3600 s timeout ended it while still compiling (host load ~6 on
  2 vCPUs from other lanes all hour). Re-run with 7000 s: [logs/055113-107-asan2.log].
- ASan+UBSan re-run [logs/055113-107-asan2.log] (gcc 14.2.0): "suites failed 1": test_chrome stopped on a
  stack-use-after-return in its own is_command (test_chrome.c:518): ChromeAction.argument pointed into the action's own
  number[] buffer, so a copied action (touch_at returns it by value) pointed into a dead frame. A real trap in the API,
  not only the test: fixed by keeping the tab id text in ChromePhone.tab_text (chrome_phone.h: an action is a value,
  its argument points into the ChromePhone). Every other suite green under ASan+UBSan: panels 136/0/0, browser
  202/0/0, about 113/0/0, config 40/0/0, web_globals 466/0/0, media_element 70/0/0 (its usual count under SANITIZE);
  "runtime error" lines 0; the other AddressSanitizer report is test_error_log.c:140 test_crash_child (deliberate).
  After the fix: chrome 99/0/0 and panels 136/0/0 under ASan+UBSan [logs/*-107-asan-chrome-panels.log]; chrome
  99/0/0, BrowserTest 33/0/0 without [logs/*-107-quick5.log]. Speedometer running.
- Speedometer [logs/065020-107-speedometer.log]: 20 done true, 20 no error.
- Load A/B vs 0615c2c [logs/065327-107-load-ab.log + .verdict.txt]: first paint B/A 0.996 (floor 0.997), complete 0.989
  (floor 0.995): within noise; kagi-home's row rechecked alone, within noise [logs/072328-107-load-ab-recheck.log].
- NOTES.md "#107" written. Committing the code (gate: suites as above; ASan+UBSan green after the fix for the suites
  it touches). Dev APK out/browser-dev.apk is from before the ChromeAction fix (static checks only); no release build,
  nothing published, redroid not touched.
- Code committed 89f43d7. Dev APK rebuilt from it (not dirty) [logs/072613-107-build-apk-dev2.log]: out/browser-dev.apk
  sha256 76642417..., 0.47.0-89f43d73e081; [logs/072613-107-apk-static2.log] apksigner verified, zipalign -P 16
  aligned, both ABIs export the 14 new natives. Not handed over; no release build; redroid not touched.

## #146 merge viz 922d413 (#107: panels phase 4, Android core-drawn chrome) into main (worker w-3feaf4, 2026-11-03)

- start 09:05: claude-usage weekly all-models 20 %; read inbox up to 2026-10-28 (#131). Disk / 9.5 GB free.
  Worktree ~/projects/browser-wt/merge146 (detached) from main 619a628; `git merge --no-ff 922d413` -> 55c8881:
  NOTES/PROGRESS append conflicts, both sides kept; no code conflict. Suites + ASan started 09:08
  (logs/090811-146-suites.log, logs/090811-146-asan.log).
- Host suites on 55c8881, clang 22.1.8, openjdk 21.0.12.1 [logs/090811-146-suites.log]: "suites failed 0"; chrome 99/0/0,
  panels 136/0/0, browser 207/0/0, layout 293/0/0, web_globals 466/0/0, linux_smoke 30/0/0, wpt_fast "passed 273 failed 265
  skipped 0 (regressions 0, improved 16)" (no /url/failure.html recurrence), html5lib_tokenizer 6976/0/60 (standing skips).
  Speedometer started 09:48 (logs/094800-146-speedometer.log, PORT 8146) while ASan runs.
- ASan+UBSan on 55c8881, gcc 14.2.0 [logs/090811-146-asan.log]: "suites failed 0", 43 suite summary lines all failed 0;
  chrome 99/0/0 (first full ASan run on #107's use-after-scope fix 89f43d7), panels 136/0/0, browser 207/0/0,
  html5lib_tokenizer 6976/0/60; "runtime error" 0; the one SEGV is test_error_log.c:140 test_crash_child (deliberate).
  Not run under SANITIZE (run.sh, as before): linux_smoke, DomTest, BrowserTest, raster_diff (printed as skipped);
  wpt_fast and kagi_stream (not printed at all under SANITIZE).
- Speedometer on 55c8881 [logs/104800-146-speedometer.log]: 20 "done true", 20 "no error" (PORT 8146, own server, stopped
  after: 0 left). The first attempt [logs/094800-146-speedometer-no-mirror.log] was 20x "no client": the mirror
  tests/fixtures/speedometer is gitignored, so a fresh worktree has none; copied main's 31 MB copy in and re-ran.
- Result: main fast-forwarded to this tree, contains viz 922d413 (not the viz tip; #112 untouched). No A/B beyond #107's own
  (Android chrome off by default). No release build, nothing published.

## #112: network requests view (worker w-542317, 2026-11-03)

- Claimed 07:35. Usage weekly 19 %. INBOX: nothing new. #107 done on viz; phase 0 `git merge --no-ff main` -> 1f8f1ea
  (NOTES/PROGRESS append conflicts, both kept).
- Design (before code): per-tab ring of NetRecord (netlog.c, new): 512 records, 2 MB of strings, bodies in their own
  4 MB store per tab, 64 KB preview each, freed with the tab; cleared when the tab navigates. Hooks in browser_fetch.c
  (fetch_start, send_hop per hop, fetch_handle_event: head/body/end/cancel). Kinds from the owner and destination;
  fetch/XHR/EventSource/media/worker from new NetRequest kind bits; initiator = the calling script's URL (QuickJS
  JS_GetScriptOrModuleName; no line). CORS blocks noted from net.js. Phases the core knows: queued, sent, first byte,
  done; DNS/connect/TLS are not reported by the platform interface (said in the view). Source tab.network + about:network;
  commands network.clear, network.filter, network.export (HAR 1.2 through the download path), network.bodies.
- 08:0x Code written (not committed: one gate for the item): src/c/netlog.c (ring, hooks, rows, HAR), hooks in
  browser_fetch.c, kinds/initiator/CORS note through js_web.c (NetRequest kind, initiator, netNote), js_worker.c
  (no-op netNote), net.js (XHR flag 8, EventSource 16, netNote on CORS refusals), browser_tab.c (poll_net reads the
  kind and initiator, the log freed with the tab), source tab.network + about:network, commands network.clear /
  .filter / .export / .bodies, config key network.bodies; netlog.c in every build list. tests/test_network.c (new,
  in run.sh). Diff: logs/075218-112-wip.diff. Quick: network 34/0/0 [logs/*-112-network3.log]; browser 207/0/0, panels 137/0/0, about
  113/0/0 [logs/*-112-quick2.log]. The exported HAR parses as JSON (python json; 15 entries, 9 types).
- Page-load A/B vs 1f8f1ea (load_bench.sh A_KIND=core, gcc -O2, 15 rounds, 12 sites, quiet host)
  [logs/075235-112-load-ab.log + .verdict.txt]: first paint B/A 1.009 [1.001, 1.019], floor 1.006 [1.000, 1.016];
  complete 1.010 [1.001, 1.021], floor 1.006 [0.999, 1.015]: within noise (about +-1.6 %).
- Linux screenshots out/net-screens (panel, a record opened, status:4xx filter, about:network) [logs/*-112-screens.log].
  table.c: a gone row with a value keeps its value column (failed requests' status was dropped).
- Gate 1 [logs/082739-112-suites.log, -asan.log, -speedometer.log]: Speedometer 20 done true / 20 no error; suites
  failed 1 (web_globals 463/3: its own unpackers read 4 fields, and a CORS refusal now queues a note before the next
  request; the test adapted: 5 fields, drain after the refusal); ASan stopped at gcc -Werror format-truncation in
  test_network.c:439 (%.900s).
- Gate 2 on the fixed frozen tree (src identical; Speedometer not rerun: only tests changed)
  [logs/092612-112-suites2.log]: "suites failed 0", clang 22.1.8: network 34/0/0, web_globals 466/0/0, browser 207/0/0,
  panels 137/0/0, chrome 99/0/0, about 113/0/0, js_workers 55/0/0, media_element 71/0/0, layout 293/0/0, linux_smoke
  30/0/0, windows_compile 52/0/0, macos_compile 48/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0,
  improved 16)", html5lib_tokenizer 6976/0/60 (standing skips). ASan+UBSan gcc 14.2.0 [logs/092612-112-asan2.log]:
  "suites failed 0", 0 runtime errors, only SEGV the deliberate test_crash_child.

## #147 merge viz cddb0e0 (#112: network requests view) into main (worker w-3feaf4, 2026-11-03)

- start 10:45: claude-usage weekly all-models 23 %; inbox read up to 2026-10-28 (#131), nothing new. Disk / 10 GB free.
  Worktree ~/projects/browser-wt/merge147 (detached) from main f051ba9 (after #146); `git merge --no-ff cddb0e0` -> 77afc63.
  NOTES/PROGRESS: the branch had merged main in another section order; kept main's order plus the branch-only #112
  sections, checked every line of both sides present (comm: 0 missing each) and no duplicated heading. No code conflict
  (browser_fetch.c auto-merged; no A/B per brief). Suites + ASan started 10:49 (logs/104942-147-*.log).
- Host suites on 77afc63, clang 22.1.8, openjdk 21.0.12.1 [logs/104942-147-suites.log]: "suites failed 0"; network 34/0/0,
  panels 137/0/0, chrome 99/0/0, browser 207/0/0, layout 293/0/0, web_globals 466/0/0, linux_smoke 30/0/0, wpt_fast
  "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips).
- ASan+UBSan on 77afc63, gcc 14.2.0 [logs/104942-147-asan.log]: "suites failed 0", 44 suite summary lines all failed 0;
  network 34/0/0, panels 137/0/0, chrome 99/0/0, html5lib_tokenizer 6976/0/60; "runtime error" 0; the one SEGV is
  test_error_log.c:140 test_crash_child (deliberate). Not run under SANITIZE: linux_smoke, DomTest, BrowserTest, raster_diff
  (printed as skipped), wpt_fast and kagi_stream (not printed).
- Speedometer on 77afc63 [logs/111911-147-speedometer.log]: 20 "done true", 20 "no error" (PORT 8147, own server, stopped
  after: 2 -> 0; mirror copied in from main since it is gitignored).
- Result: main fast-forwarded to this tree, contains viz cddb0e0. No release build, nothing published.

## #148 (worker w-d87724): claude.ai stops on Cloudflare's "Performing security verification" (2026-11-03)

- Start: claude-usage weekly all-models 26 % (< 85 %). INBOX read up to 2026-10-28 (#131), nothing newer. Worktree
  ~/projects/browser-wt/turnstile, branch turnstile from main cdd1996. Disk / 9.8 GB free.
- Linux dev binary built [logs/*-148-build-linux-dev.log]. Diagnostic copies (never in the tree) under out/c148/diagtree:
  a QuickJS that logs each distinct failed property read / `in` (owner constructor + name) to $QJS_MISS_LOG, a
  js_worker.c that dumps worker sources and worker<->page messages to $DIAG_DIR, a prelude whose crypto.subtle is a
  logging Proxy. Live loads so far: 6 (out/c148/live-loads.txt), each one page load, 45-100 s, no loop.
- Step 1 reproduced (live 1, honest UA, out/c148/honest-50s.png, HAR out/c148/honest-1.har): 403, orchestrate, api.js,
  fo POST, widget frame (663 KB), widget fo POST (2 MB), eb POST, then the GET to brunhild.challenges.cloudflare.com/.../i/
  made by a worker: **it does not stall, it fails to connect** ("ConnectException: Failed to connect", 5.1 s).
  brunhild.challenges.cloudflare.com has AAAA records only (dig @1.1.1.1: no A, SOA only) and this VM has no IPv6
  route; `curl https://brunhild.challenges.cloudflare.com/` fails the same way (exit 7, 5.1 s). Environment, not ours.
  Side observation: every new connection here costs ~5.7 s (claude.ai, api.js, favicon) because linux_http.c tries
  getaddrinfo's order, IPv6 first, with no Happy Eyeballs (RFC 8305), and v6 connects hang ~5 s on this VM.
- The probe's worker (dumped, out/c148/diag2/worker-*.js and worker-messages.txt): a blob worker that evals what the
  frame posts; the frame posts `fetch(brunhild/.../i/..., {mode:'cors', credentials:'omit', cache:'no-store'})` and the
  worker posts back status+headers or String(error). Ours posted "TypeError: Failed to fetch: ConnectException: ...".
  So the fetch rejects as Fetch says (test_browser worker_fetch_connect_failure_rejects, passes today, kept as guard).
  Other worker probes: navigator fields, performance.now() resolution (ours 5 us; HR Time coarsens to 100 us when not
  cross-origin isolated: a deviation, not shown to matter), timers.
- Live 2 (honest, parent message log): init, requestExtraParams, translationInit, food 1..2, overrunBegin at ~34 s,
  food to 54, then api.js says "Turnstile Widget seem to have crashed", the page goes to /login (403 again, new
  challenge). Live 5 (`config.set site claude.ai ua chrome`): the same, overrunBegin at ~29 s, same crash and reload.
  Neither UA gets further.
- Failed reads seen in the widget's run (out/c148/diag2/miss.txt): `?.getExtentOfChar` followed by `Object.subtle` (the
  page's crypto is a plain frozen object, no Crypto/SubtleCrypto interfaces), plus HTMLScriptElement.nonce,
  EventTarget.baseURI, Navigator.plugins, Storage/Performance prototype members. Live 6 with a logging subtle:
  the widget calls crypto.subtle.digest('SHA-256', <2 bytes>) and digest('SHA-256', <1 byte>).
- crypto.subtle (src/c/webcrypto.{c,h}, src/js/webcrypto.js; natives in js_web.c, shared with workers; module listed in
  browser.c, Browser.java, js_test_util.h; webcrypto.c added to every build/test list next to js_worker.c). Cross-check
  against OpenSSL 3.5 via a scratch harness: 0 mismatches (hashes, HMAC, 60 AES-GCM shapes, 25 P-256 keys and ECDH).
  Red on HEAD 1c5372b [logs/163755-148-webcrypto-red.log]: web_globals "passed 468 failed 23"; green
  [logs/164016-148-webcrypto-green.log] "passed 491 failed 0" (one test bug fixed first: the tamper copy aliased the
  ciphertext). Worker: red [logs/164123-148-browser-worker-digest-red.log] browser 208/1 (worker_subtle_digest: error
  ErrorEvent), green [logs/164031-148-browser-worker-digest.log] 209/0/0. Page isSecureContext now counts loopback and
  file: (secure_context_loopback_is_trustworthy).
- Live 7 (real digest): digest('SHA-256', 724 B) ok, still overrunBegin. Live 8 (diag SVG text shim): the frame measures
  emoji and 64-hex strings with getComputedTextLength at 150 px, getExtentOfChar on an emoji, then more digests (1, 14,
  18, 34240, 2 B); still overrunBegin. Live 9/11 (listener and postMessage logs): parent<->frame messages all delivered
  (init, params, "cs" stacks, "meow" heartbeats); nothing dropped. Live 10 (CPU samples, out/c148/cpu-samples.txt):
  busy ~12-35 s, then ~5 % to the end: idle while it stalls. Live 12 (diag: plain "Failed to fetch"): no change.
  Live 13/14: frame DOM dumps, inconclusive. 14 live loads in all (out/c148/live-loads.txt).
- Found, not fixed (NOTES "#148"): images in iframes never fire load/error, and an http image stops that frame's timers
  (out/c148/www/t4.html); no Happy Eyeballs in linux_http.c (~5 s per connection on this VM).
- nonce / Node.baseURI / navigator.plugins+mimeTypes: red [logs/*-148-challenge-reads-red.log] 5 new failures on HEAD;
  green [logs/*-148-challenge-reads-green.log] web_globals 496/0/0.
- Gate 1 (logs/164526-148-suites-1.log) was stopped: the tree changed under it. Gate 2 on a frozen copy
  (~/projects/browser-wt/turnstile-frozen) started.
- Coordinator 2026-11-03 ~17:10 (owner's evidence): the owner's Windows network has no IPv6 either (`curl -6
  https://api6.ipify.org`: could not resolve host) and claude.ai passes there in a mainstream browser, so the brunhild
  probe's failure is tolerated by the widget and is not the blocker. Kept as an observation only; the "environment,
  not ours" wording above is withdrawn for the stall. Already tested against it: live 12 posted exactly
  "TypeError: Failed to fetch" (String() of Chrome's TypeError for a network error) from the probe: no change; real
  digest (live 7, 11-14): no change; diagnostic getExtentOfChar/getComputedTextLength (live 8): no change; no
  uncaught error and no dropped message seen near the crash. Next: whether the frame's timers die when food stops.
- Live 15 (diag: frame timer tick every 2 s plus food log): the frame's timers and food keep running to the end
  (food 53 at 80.5 s, tick at 80.8 s); then api.js logs "seem to have crashed" and the page reloads into /login. So the
  frame does not die and food is not capped: the reload is what stops it. My reading: api.js gives up on a widget that
  produced no result within its window (~60 s after init); the frame never produces one while idle. Still not
  identified what the frame waits for.
- Gate 2 host suites on the frozen tree (src identical to this worktree) [logs/170414-148-suites.log]: "suites failed 0",
  exit 0; clang 22.1.8, openjdk 21.0.12.1; web_globals 496/0/0, browser 209/0/0, js_workers 55/0/0, linux_smoke 30/0/0,
  windows_compile 53/0/0, macos_compile 49/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)",
  html5lib_tokenizer 6976/0/60 (standing skips), html5lib_tree 1792/0/0. ASan+UBSan running.
- Gate 2 ASan+UBSan (gcc 14.2.0) on the same frozen tree [logs/170414-148-asan.log]: "suites failed 0", exit 0;
  web_globals 496/0/0, browser 209/0/0, js_workers 55/0/0, script_cache 27/0/0; "runtime error" 0; the AddressSanitizer
  SEGV lines are test_error_log.c's deliberate crash child. Skipped under SANITIZE by design: linux_smoke, DomTest,
  BrowserTest, raster_diff. Not run: an A/B of page load (the prelude now builds Crypto's prototype and three small
  interfaces per page; not measured) and Speedometer (merge gate).
- Commit on turnstile: crypto.subtle, Crypto interface, loopback secure contexts, nonce, Node.baseURI,
  navigator.plugins/mimeTypes. claude.ai still stops at "Performing security verification"; blocker not identified
  (NOTES "#148"). No release build, nothing published.

## #150 merge turnstile 114e69d (#148: crypto.subtle, Crypto, secure contexts, nonce, baseURI, plugins) into main (worker w-0cb734, 2026-11-03)

- start 18:10: claude-usage weekly all-models 29 %; INBOX read (last entry 2026-10-28 #131). Disk / 7908 MB free.
  Worktree ~/projects/browser-wt/merge150 (detached) from main cdd1996; `git merge --no-ff 114e69d` -> ec3d3c8. No
  conflicts; NOTES duplicate-heading check empty. main fast-forwarded cdd1996 -> ec3d3c8 (main did not move while gating).
- Host suites on ec3d3c8, clang 22.1.8, openjdk 21.0.12.1 [logs/181100-150-suites.log]: "suites failed 0"; web_globals
  496/0/0, browser 209/0/0, js_workers 55/0/0, js_scripts 36/0/0, js_dom 105/0/0, linux_smoke 30/0/0, wpt_fast "passed
  273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60 (standing skips).
- ASan+UBSan: deferred (owner 2026-11-03: sanitizers wait for a release candidate). The run started at 18:11 was stopped
  while still compiling, no results [logs/181100-150-asan.log]; processes before 6, after 0.
- Speedometer on ec3d3c8, PORT 8150 [logs/185003-150-speedometer.log]: 20 "done true", 20 "no error"; own server stopped.
  (The script's exit status 1 comes from its trailing grep pipeline, not from a workload.)
- Page-load A/B (item gate; every page now builds Crypto and plugin arrays): tests/measure/load_bench.sh A_KIND=core
  BEFORE_REV=cdd1996, B = ec3d3c8, clang 22.1.8 -O2 both sides, 15 rounds x A,B,A2, 5 loads per site per process after a
  warm-up, 13 fixture sites, 0 TIMEOUT [logs/185115-150-load-ab.log, verdict logs/185115-150-load-ab.verdict.txt].
  Host under load from one other lane (load bench in the turnstile worktree; #149's ASan early on); loadavg per round 1.05-1.97.
  No row is slower beyond its A/A floor. 17 of 24 rows within noise (floors ±4.6-19.7 %), e.g. wikipedia first paint
  B/A 1.018 (floor ±12.8 %), github first paint 1.055 (±7.5 %), dotnet complete 0.994 (±4.6 %), google-signin complete
  0.981 (±10.4 %). 7 rows have floors over 20 % and cannot be judged: example (both), hackernews complete, marginalia
  (both), wikipedia-portal (both), facebook complete. Hypothesis, not measured beyond the floor: B/A min ratios are
  >= 1.0 on 19 of 24 rows (1.000-1.036, facebook first paint 1.106), consistent with a small per-page cost.
- Not run: release build (skill), ASan+UBSan (deferred, above).

## #149 (worker w-edb1f7): Happy Eyeballs for the Linux skin's HTTP client (2026-11-03)

- Start: claude-usage weekly all-models 27 % (< 85 %). INBOX read (newest entry 2026-10-28 #131). Worktree
  ~/projects/browser-wt/eyeballs, branch eyeballs from main cdd1996. Disk / 8.9 GB free.
- #148's diagnosis does not hold on this VM [logs/170421-149-dns-probe.log]: IPv6 connects do not hang, they fail in
  0 ms (ENETUNREACH: no v6 default route), and getaddrinfo already sorts IPv4 first here. The ~5 s is getaddrinfo
  itself: the FIRST AF_UNSPEC lookup on each thread takes 5127-5138 ms (claude.ai, example.com), the second on the
  same thread 125-132 ms. glibc sends A and AAAA in parallel from one socket, one answer is lost on this network,
  it waits RES_TIMEOUT (5 s), then switches that thread's resolver state to single-request mode. linux_http.c runs
  each exchange on a new thread (pthread_create, src/linux/linux_http.c:1215), so every new connection pays it.
  One getaddrinfo per family, concurrently on two fresh threads: 60-65 ms each, no stall.
- Plan: RFC 8305 whole, not only section 5: section 3 (separate AAAA and A lookups, concurrently; start on AAAA at
  once, on A after a 50 ms Resolution Delay) fixes this VM; section 4/5 (interleave families, 250 ms Connection
  Attempt Delay, first connect wins, losers closed) fixes networks where v6 connects blackhole.
- Red [logs/170651-149-red-linux-http.log]: new suite tests/test_linux_http.c (linux_http.c included whole, getaddrinfo
  faked, real loopback sockets; "never answers" = a listener with backlog 0 and a full accept queue, so the SYN is
  dropped) -> "passed 6 failed 6 skipped 0": blackholed first address 3000 ms (its whole timeout), v6 holes x2 then
  v4 4001 ms, all-blackholed 1601 ms for an 800 ms timeout, stalling AF_UNSPEC 1500 ms, slow AAAA not raced, cancel
  during lookup 2000 ms.
- Fix src/linux/linux_http.c ("name lookup and connection racing" section, connection_open): Lookup shared by the
  exchange and two detached lookup threads (refcount, eventfd wake), one getaddrinfo per family; Race interleaves
  families from IPv6, 250 ms Connection Attempt Delay or at once on failure, 50 ms Resolution Delay, one deadline
  (timeout_ms) over lookup + race, losers closed, TLS on the winner only. Old file in snapshots/linux_http.c.pre-149.
- Green: "passed 12 failed 0 skipped 0" x5 [logs/*-149-green-linux-http.log, logs/*-149-green-repeat5.log]; measured
  in-suite: blackhole then good 252 ms, interleave 252 ms, refused then good 0 ms, all-blackholed 800 ms, slow AAAA
  50 ms (the Resolution Delay), cancel 201 ms. gcc ASan+UBSan x3 and TSan x3: 12/0/0 each, no reports
  [logs/*-149-linux-http-asan-tsan.log]. Suite wired into tests/run.sh (build + "== suite linux_http").
- TTFB A/B on this VM [logs/171227-149-ttfb-ab.log, -verdict.log]: tests/measure/ttfb_ab.sh (new; harness
  tests/measure/ttfb_bench.c includes linux_http.c whole, A = cdd1996's file, B = this tree, same clang 22 -O2,
  one fresh thread per sample as in the browser, lookup+connect+TLS+GET+first byte), 12 rounds A/B/A2 rotated,
  load ~1.1. example.com median A 5678 ms, B 618 ms, A2 5672 ms: B/A 0.109 (min 0.114), floor -0.3..+0.1 %.
  claude.ai median A 5680, B 608, A2 5669 ms: B/A 0.107 (min 0.111), floor -0.5..+0.3 %. Faster by 89 %.
- Loopback connection-setup A/B [logs/171746-149-loopback-ab.log, -verdict.log]: same harness, plain HTTP to a local
  python http.server (IPv4 only), median of 40 setups per process, 15 rounds. "localhost": A 1161 us, B 1369 us,
  A2 1147 us: slower by 18 % (+~210 us per new connection; floor -6.9..+5.8 %): two lookup threads and two
  getaddrinfo calls instead of one. "127.0.0.1" (no lookup threads): A 837, B 894, A2 848 us: B/A 1.068, floor
  -7.2..+3.7 %, so slower by ~7 % (+~57 us) at the edge of the floor. The existing page-load benches
  (tests/measure/load_bench.sh and friends) answer from an in-process fixture network and never reach linux_http.c,
  so they cannot see this change; a page load through the Linux skin was not run (needs a Linux binary build).
- Windows: src/win32/win32_platform.c:652 WinHttpConnect, WinHTTP resolves and connects itself; set
  WINHTTP_OPTION_IPV6_FAST_FALLBACK (140, in zig's mingw winhttp.h:176) on the session after WinHttpOpen. Not run on
  Windows. Android: src/java/dev/meliksah/browser/Browser.java:948 HttpURLConnection, :954 setConnectTimeout per
  connect; addresses come from Android's resolver and the platform's okhttp tries routes one by one (not verified
  on a device); changing that means owning the connect, not a small fix: left, reported.
- Host suites [logs/171828-149-host-suites.log]: every suite through raster_diff "failed 0" (linux_http 12/0/0,
  windows_compile 52/0/0, html5lib_tokenizer 6976/0/60 skipped = the standing known list, wpt_fast 273/265/0 with
  "regressions 0, improved 16" = its known failures); the run hit my outer 1750 s timeout inside linux_smoke.
  Re-run of the tail [logs/174800-149-host-suites-rest.log]: about 113/0/0, panels 137/0/0, network 34/0/0, chrome
  99/0/0, ShellTest 14/0/0. linux_smoke alone [logs/174828-149-linux-smoke.log]: "passed 30 failed 0 skipped 0"
  (dev binary out/browser-dev-linux, local http/https and example.com live through the new connect path).
- ASan+UBSan (gcc) [logs/174934-149-asan.log]: "suites failed 0"; 45 suites "failed 0" incl. linux_http 12/0/0;
  html5lib_tokenizer 6976/0/60 (standing known list); the one AddressSanitizer report is test_error_log.c:140
  test_crash_child (deliberate). Skipped under SANITIZE as always: linux_smoke, DomTest, BrowserTest, raster_diff
  (printed), wpt_fast and kagi_stream (not printed). TSan on the new suite only (the thread added is there): 12/0/0 x3,
  no reports [logs/170937-149-linux-http-asan-tsan.log].
- Result: branch eyeballs ready for /browser-merge. Not done: a page load through the Linux skin A/B (see the
  loopback cost above), anything on Windows or a phone. No release build, nothing published.

## #152 merge eyeballs e56181e (#149: RFC 8305 Happy Eyeballs, WinHTTP IPv6 fast fallback) into main (worker w-0cb734, 2026-11-03)

- start 19:23: claude-usage weekly all-models 29 % (18:10, same worker session); INBOX unchanged. Disk / 7777 MB free.
  Worktree ~/projects/browser-wt/merge152 (detached) from main 50e49fe (after #150); `git merge --no-ff e56181e` -> 81168b2.
  Conflicts only in NOTES.md and PROGRESS.md: both sides appended at the end (#150 on main, #149 on the branch). Kept main's
  then the branch's, blank line at each seam; every line of both sides present (comm: 0 missing each), no duplicated heading.
  No code conflict. main fast-forwarded 50e49fe -> 81168b2.
- Host suites on 81168b2, clang 22.1.8, openjdk 21.0.12.1 [logs/192356-152-suites.log]: "suites failed 0"; linux_http
  12/0/0, linux_smoke 30/0/0, network 34/0/0, browser 209/0/0, windows_compile 53/0/0, kagi_stream 2/0/0, web_globals
  496/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0, improved 16)", html5lib_tokenizer 6976/0/60
  (standing skips). 47 suite lines, none with failures other than wpt_fast's baseline.
- ASan+UBSan: deferred (owner 2026-11-03).
- Speedometer on 81168b2, PORT 8152 [logs/195249-152-speedometer.log]: 20 "done true", 20 "no error"; own server stopped
  (2 processes before, 0 after).
- Accepted cost (owner 2026-11-03, from #149's A/B): +0.2 ms per new loopback connection (1161 -> 1369 us) against
  5.68 s -> 0.61 s TTFB on this VM. No new A/B at merge (item did not ask). Not run: release build (skill).
## #151 (worker w-edb1f7): claude.ai after #148: frame images, frame timers, the widget trace (2026-11-03)

- Start: weekly all-models 29 % (< 85 %). Worktree ~/projects/browser-wt/turnstile, branch turnstile at 114e69d. Disk
  7.4 GB free. Coordinator 18:50 (owner): host suites only before commits; ASan+UBSan: deferred (owner 2026-11-03).
- Root cause (2), "a frame that loads an http image loses its timers": it is not the image and not the timer. On
  the Linux skin the LAST frame to load loses its 1500 ms message whatever it loads (out/c151/www-style fixture
  out/c148/www/t6.html: two image-free frames, the later one's message never arrives; a console poke 4 s later
  delivers it at once). Diagnostic build out/c151/diagtree (fprintf in tab_after_script / js_dom_run_timers) shows
  the timer runs on time; its postMessage to the parent is a 0 ms timer in the PARENT (prelude.js postMessage,
  intrinsics.setTimeout), and src/c/js_seam.c page_run_timers took each page's next due time from its own turn,
  parent first, so a timer a frame's callback added to the parent was not counted: timer_due -1, nobody woke the tab.
  Fix: page_run_timers runs the tree, page_next_timer reads the soonest due over the whole tree afterwards (and after
  the media run); js_dom_next_timer split out of js_dom_run_timers (src/c/js_dom.c).
- Root cause (1), frame images never fire load/error: images are collected and fetched only for the top document
  (src/c/browser_tab.c tab_pump_images -> js_tab_image_requests reads tab->page->document only); a frame's <img> and
  new Image() were never requested. Fix: OWNER_FRAME_IMAGE; js_tab_frame_image_requests walks frames (a frame's
  dirty gates the collection), every frame image is requested (frames' IMAGE items are not painted, layout.c), data:
  goes to the decode worker, http through fetch, the decode event carries the frame realm, js_tab_frame_image_settled
  installs (pixels dropped at once) or marks broken and fires load/error in the frame. Pumped in tab_after_script.
- Red [logs/184643-151-red-frame-images3.log] on 114e69d + the test: test_browser frame_image_cases "passed 209
  failed 4": no load/error in frames, "http timer" (the last frame's message) missing. Green
  [logs/185205-151-green-frame-images2.log]: "suite browser: passed 213 failed 0 skipped 0".
- Seen, not changed: img.width reflects the width attribute (js_dom.c:1325 REFLECT_NUMBER), 0 for an unsized
  image; HTML's getter answers the rendered width, else the natural width. The test reads naturalWidth.
- Host suites [logs/185241-151-host-suites.log]: every suite "failed 0" except
  linux_smoke 29/1/0 (input_copy: CLIPBOARD gave 'The', the previous step's copy: a timing flake seen before in
  other runs); linux_smoke alone again [logs/190452-151-linux-smoke-rerun.log]: "passed 30 failed 0 skipped 0".
  browser 213/0/0, wpt_fast 273/265/0 "regressions 0". ASan+UBSan: deferred (owner 2026-11-03).
- Linux skin after the fixes [logs/*-151-linux-frames-after.log]: t4/t5/t6 every frame's message arrives, frame
  images fire load.
- Page-load A/B 1 [logs/190758-151-load-ab.log + .verdict.txt]: A_KIND=core BEFORE_REV=114e69d, 15 rounds, 12 sites:
  first paint B/A 0.978 [0.832, 1.084], floor 0.980 [0.812, 1.086]; complete 0.991 [0.817, 1.098], floor 0.978
  [0.796, 1.092]: within noise, but the floor is about +-19 % because my diagnostic builds and live loads ran
  beside it. Re-run on a quieter host started: logs/194000-151-load-ab2.log.
- (3) the trace (diagnostic QuickJS, out/c151/tracetree, never in the tree: every entry into script from outside,
  every widget function called from outside the widget, the widget's calls out to native/prelude functions, and its
  evaluated sources out/c151/live3-src): live loads 1-3 [out/c151/live{1,2,3}-entries.log, -timeline.txt].
  * After the widget's fo POST answer (prelude netDone, live3 19.26 s) the challenge VM runs ONE synchronous
    stretch of ~11.6 s on the core thread (live3 19.26 -> 30.83; live1 18.88 -> 31.59, ~11 M JS calls); nothing
    else in the tab runs meanwhile.
  * The widget's own watchdog is a setInterval (frame source, live3 col 406919): `Date.now() - qb` against
    _cf_chl_opt._6f9692910c24ac74e2145f18 = 10000 ms. It cannot run during the stretch; it runs at 30.83, posts
    overrunBegin and arms the overrun UI (a click listener, col 432998; screenshot out/c151/live3-trace/shot-60s.png:
    "Why is this verification taking longer? ... older computer").
  * api.js (out/c151/cf/api.js): overrunBegin sets isOverrunning; the watchcat (setInterval qo = 900 ms) declares
    "crashed" once jo = 50 ticks (45 s) pass without overrunEnd/complete, then reloads: the ~80 s "crash".
  * In the failing loads the VM then handles the worker probe (35.7 s, 37.2 s) and goes quiet: only three periodic
    callbacks (food replies, the 1 s watchdog, a ~0.56 s VM tick with no native calls), no request, no message,
    no event. What that tick polls for was not identified (the VM's state lives in its own bytecode).
  So the wait is not a missing event: the widget overran its 10 s execution budget because our engine runs the
  challenge VM in ~11.6 s (QuickJS interpreter; what V8 needs for the same work is not measured here).
- (4) retest on Linux after (1) and (2): live 4 (symbolized build) stuck in overrun as before; live 5 and live 6
  PASSED the challenge for the first time: live 6 [out/c151/live6-plain/out.log] sent two requests never seen in
  #148's loads (GET .../h/g/ci/... 200, GET .../h/g/pat/... 401) and the parent's result POST, then
  GET https://claude.ai/ 302 -> /login. Live 5 reached https://claude.ai/login (title "Claude",
  out/c151/live5-sample/shot-60s.png) but blank: its four assets-proxy.anthropic.com sheets/scripts failed with
  "SSLHandshakeException: connection closed during the handshake" (the same URL loads alone in our browser and in
  curl). Live 6: /login answered 403 with a second challenge. Live loads this item: 6 (out/c148/live-loads.txt).
- Page-load A/B 2, host quieter (load 1.6 at start, 0.35 at the end; nothing else of mine running)
  [logs/194000-151-load-ab2.log + .verdict.txt]: same setup, 15 rounds x 12 sites: first paint B/A geomean 1.014
  [0.996, 1.060], floor A2/A 1.011 [0.990, 1.043]; complete 1.005 [0.987, 1.058], floor 1.015 [0.987, 1.063]:
  within noise (floor about +-5 %). Phone: not measured.
- Live 7 on a958171's tree (plain dev binary, 120 s) [out/c151/live7-retest/{out.log,console.txt,shot-*.png}]: the
  first challenge passed again (ci 200, pat, brunhild, the parent's result POST, claude.ai/ 302 -> /login), and
  /login answered 403 with a second challenge, which stalled at "Verifying... Stuck? Troubleshoot" and ended with an
  eb POST (shot-120s.png). Tally of plain loads since the fixes: first challenge passed 3 of 4 (live 5, 6, 7; live 4
  overran), /login 200 once (live 5, assets then failed under gdb), 403 twice. #148's 15 loads: 0 passed.
- Result: (1) and (2) fixed with tests (a958171); (3) answered above; claude.ai not opened yet. Next blocker: the
  second challenge on /login (cf_clearance is stored for claude.ai, out/c151/live6-plain/browser/cookies.bin) stalls
  the way the first used to, on the same ~11.6 s synchronous VM run against the widget's 10 s budget; whether
  /login's request carried cf_clearance was not checked (the trace does not log request headers). 7 live loads.

## #153 merge turnstile 9a6d105 (#151: frame images, frame-tree timer due time) into main (worker w-d62888, 2026-11-03)

- start 20:12: claude-usage weekly all-models 33 %; INBOX read (no entry after 2026-10-28 #131). Disk / 7470 MB free.
  Worktree ~/projects/browser-wt/merge151 (detached) from main 801cdd7; `git merge --no-ff 9a6d105` -> c10b520.
  Conflicts only in NOTES.md and PROGRESS.md, both appended sections on each side (#150/#149/#152 on main, #151 on
  turnstile): kept both, main's first, branch's after; `grep -E '^#{1,3} ' NOTES.md | sort | uniq -d` empty. No code
  conflicts, so the image/timer path merged as the branch had it; #151's load A/B (within noise, about +-5 %) not redone.
- Host suites on c10b520 [logs/201324-153-host-suites.log]: `suites failed 0`; clang 22.1.8, openjdk 21.0.12.1.
  browser 213/0/0, js_frames 49/0/0, js_timers 30/0/0, images 73/0/0, layout 293/0/0, web_globals 496/0/0,
  linux_http 12/0/0. wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`. html5lib_tokenizer
  6976/0/60 (the 60 standing skips), html5lib_tree 1792/0/0. linux_smoke 30/0/0 on the first run (no input_* flake, no
  rerun needed).
- Speedometer on c10b520, PORT 8153 [logs/204038-153-speedometer.log]: 20 "done true", 20 "no error". The script exits 1
  because its last line is the error-grep pipeline under pipefail and it matched nothing in the last workload's output.
  Server stopped (0 processes after).
- ASan+UBSan: deferred (owner 2026-11-03). Not run: release build (skill), load A/B (item said not to redo it).

## #154 (worker w-05505b): claude.ai step C (measure the widget stretch, cf_clearance) then A (speed) (2026-11-03)

- Start: weekly all-models 33 % (< 85 %). Worktree ~/projects/browser-wt/turnstile, branch turnstile at 9a6d105. Disk
  6.9 GB free. Gates (owner 2026-11-03): host suites + Speedometer 20/20 + A/B for engine/load-path changes; ASan/UBSan/
  TSan deferred.
- Builds: dev -O2 stripped [logs/203027-154-build-dev.log] out/browser-dev-linux sha256 9992504a...; prof -O2 -g
  unstripped [logs/*-154-build-prof.log] out/browser-prof-linux (for the sampler only).
- Tools (diagnostic, out/c154 only): live.sh (stamped --trace stdout, per-thread CPU from /proc every 50 ms, unredacted
  HAR every 5 s, screenshot every 10 s, private Xvfb); thread_sampler.c (LD_PRELOAD, CLOCK_THREAD_CPUTIME_ID timer
  per thread, PC + frame-pointer chain into a MAP_SHARED file, survives SIGTERM).
- C1 (plain -O2 dev build, no debugger, no diagnostic QuickJS, no sampler; per-thread CPU read from /proc every 50 ms):
  3 live loads out/c154/c1-load{1,2,3} (analysis.txt each; host load 1.1-1.75 from another worker's suites, core
  thread at 83-101 % CPU during the stretch). From the widget's fo answer to the core thread going idle:
  load1 18.65 -> 33.80 s = 15.15 s wall (core CPU 14.46 s); load2 18.91 -> 27.61 = 8.70 s (7.86 s); load3 18.72 ->
  29.17 = 10.45 s (9.96 s). overrunBegin fired in all 3 (shot-040s.png: "Why is this verification taking longer?"),
  and api.js logged "Turnstile Widget seem to have crashed" in all 3 (console.txt). So #151's 11.6 s did not come
  from the diagnostic build: the plain build runs the same stretch in 8.7-15.2 s (the challenge differs per load).
- C2 (unredacted HAR every 2 s, out/c154/har_cookies.py, values not printed): cf_clearance arrives on the parent's
  POST claude.ai/cdn-cgi/challenge-platform/h/g/fo/... answer as `HttpOnly; SameSite=None; Partitioned; Secure;
  Path=/; Domain=claude.ai; Expires=+1 y` (c1-load2). The jar stores it (out/c154/cookies_dump.py on
  c1-load1/browser/cookies.bin: domain claude.ai, path /, secure, httponly, samesite None, 426 B) and sends it on
  GET /login in all 3 loads (Cookie: __cf_bm, cf_clearance, cf_chl_rc_ni, _fbp, ion-vk, _cfuvid). Partitioned is
  ignored by cookie.c (no partition key), which is equivalent here: the cookie is set and read in claude.ai's own
  top-level context. No cookie bug, nothing to fix.
- Outcome of the 3 loads: load2 and load3: claude.ai/ 302 -> /login 200, claude.ai's own sign-in page renders
  (out/c154/c1-load2/shot-180s.png "Question what's next", Continue with Google/Apple/email). load1: /login 403 with
  cf_clearance sent, a second challenge whose VM ran 6.1 s and still showed "Verifying..." at 120 s
  (shot-120s.png). In every load the clearance only came ~75-78 s in, after the overrun and the widget "crash".
- Call: C found no bug and changed nothing, so "C alone" did not open claude.ai; the 9a6d105 build opens it
  intermittently (2 of 3), always via overrun + crash, ~78 s. Going on to A (speed), as the owner's "c then a".
- A profile 1 (out/browser-prof-linux = -O2 -g, sampler LD_PRELOAD, live load out/c154/a-prof1, stretch 19.03 -> 31.29 s,
  3011 core-thread samples at ~4 ms of CPU each) [out/c154/a-prof1-profile.txt]: self time by source file quickjs.c
  91.9 %, cutils.h 2.9 %, libregexp.c 2.6 %, libc 1.7 %, our src/c 0.3 % (arena.c, js_seam.c). Kinds: interpreter
  (JS_CallInternal self) 39.9 %, interpreter helpers 39.9 % (JS_FreeValueRT 6.1, JS_ValueToAtom 6.0, JS_GetProperty
  3.7, JS_DefinePropertyValue 2.3, js_add_slow 2.2, JS_NewArray 1.9, JS_NewObjectClass 1.9), builtins 19.2 %
  (String.prototype.indexOf 9.7, RegExp exec/replace 2.7), GC cycle collector 0.6 %, our C code running (innermost
  frame of ours, no script call below it) 1.1 %. Opcodes by line: dispatch 13.7 %, xor 2.6, get_array_el 2.3,
  tail_call 1.3, get_var_ref 1.3, get_loc8 1.3, push_i32 1.3 (top lines only).
- A profile 2 (diagnostic engine out/c154/jsprof = a copy of the tree whose quickjs.c exports diag_js_frames, the
  current JS frames read from the signal handler; never in the tree; live load out/c154/a-prof2, stretch 18.6 ->
  36.3 s, 4207 samples) [out/c154/a-prof2-profile.txt]: by script of the innermost script function: the widget
  (".../fbE/new/normal?lang=auto inline script 1") 80.2 %, OUR prelude.js 17.2 %, OUR stylesheets.js 1.7 %, the
  orchestrate page 0.4 %. All of prelude.js's share is one function, atob (prelude.js:920): 7.8 % of the stretch is
  String.prototype.indexOf called from it (BASE64.indexOf per character), 1.4 % regexp exec, plus string concat per
  output byte. The widget decodes its challenge program with atob. stylesheets.js: cssRules maps every rule to a
  new object on each read (ruleObject), 1.5 %. The widget's own builtin calls are each < 0.7 %.
- Fix 1 (ours): atob in C. js_native_atob (src/c/js_web.c), native.atob in windows (js_web.c table) and workers
  (js_worker.c table); prelude.js and workerscope.js atob call it and throw InvalidCharacterError on undefined.
  Tests: web_globals atob_forgiving_cases / atob_rejects / atob_round_trips_every_byte, js_workers atob_in_worker.
  Not a bug fix, so no red: the new cases pass on both sides (base logs/*-154-atob-tests-on-base.log: web_globals
  499/0/0, js_workers 56/0/0; change logs/205433-154-atob-suites.log: web_globals 499/0/0, js_workers 56/0/0).
  The gate is speed: tests/measure/atob_ab.{sh,py} (new) running.
- Fix 1 A/B [logs/205624-154-atob-ab.log + .verdict.txt] (tests/measure/atob_ab.sh 9fed301 15 256, RUNS=5, clang
  22.1.8 -O2, host under load 1.3-2.4 from another worker): atob of 256 KB decoded, median of per-process medians
  base 274588 us, new 5367 us, base2 275612 us: new/base 0.0195 (min/min 0.0192), A/A floor [-0.6 %, +1.5 %]:
  faster by 98.0 % (51x).
- Fix 1 on the widget, profile 3 (diagnostic engine rebuilt with the fix, live load out/c154/a-prof3, stretch
  18.6 -> 32 s, 3056 samples) [out/c154/a-prof3-profile.txt]: prelude.js 17.2 % -> 1.0 % of the stretch, native
  atob 0.7 %, builtins 19.2 % -> 5.8 %; the widget's own code is now 96.1 %.
- Live retest with the fix (plain dev build d7a14d13, out/c154/r-atob1): stretch 19.03 -> 34.18 s = 15.15 s wall,
  core CPU 12.05 s (host load 1.5-2.3); overrun and "crashed" again; clearance at 85 s, /login 403 re-challenged.
  One load cannot show the saving: the stretch varied 7.9-14.5 s CPU across the 3 loads before the fix (the
  challenge differs per load). Expected saving from the profile share: ~17 % of the stretch (hypothesis, not
  measured on the widget end to end).
- Host suites [logs/210606-154-host-suites.log] (clang 22.1.8, openjdk 21.0.12.1): "suites failed 0", 46 suites;
  web_globals 499/0/0, js_workers 56/0/0, browser 213/0/0, wpt_fast "passed 273 failed 265 skipped 0 (regressions 0,
  improved 16)", html5lib_tokenizer 6976/0/60 (the standing 60 skips), html5lib_tree 1792/0/0, linux_smoke 30/0/0.
  ASan/UBSan/TSan: deferred (owner 2026-11-03).
- Speedometer [logs/211559-154-speedometer.log]: 20/20 "done true", 20 "no error" (exit 1 is the script's last line,
  as before).
- Page-load A/B [logs/211629-154-load-ab.log + .verdict.txt] (load_bench.sh A_KIND=core BEFORE_REV=9fed301, gcc -O2, 15 rounds x 12 sites,
  host load 1.5-2.5 from another worker): first paint B/A 1.022 [0.991, 1.063], floor A2/A 1.004 [0.978, 1.044];
  complete 1.025 [0.997, 1.064], floor 1.006 [0.976, 1.054]: within noise (floor about +-4-5 %). Caveat: B was the
  slower of A/B on 10 (first paint) and 11 (complete) of 12 sites, against 5 for A2; I see no mechanism in the change
  (the prelude got shorter, one more native entry) and did not re-run it on a quiet host. Phone: not measured.
- Vendor options measured: QuickJS -O3 vs -O2 (out/c154/flags_ab.sh, 9 rounds, 9 micro.js rows near the widget's
  profile, clang 22.1.8, load 1.5-2.1) [logs/*-154-quickjs-O3-ab.log + .verdict.txt]: geomean B/A 1.011, A/A 1.002
  (range 0.980-1.025): no gain. PGO refuted earlier (NOTES "Milestone 12"). DIRECT_DISPATCH already on. The rest is
  engine design (NOTES "#154"), not patched.

## #156 merge turnstile b5c565f (#154: native atob in C for pages and workers) into main (worker w-c9cce6, 2026-11-03)

- start 21:51: claude-usage weekly all-models 36 %; INBOX read (no entry after 2026-10-28 #131). Disk / 5989 MB free.
  Worktree ~/projects/browser-wt/merge154 (detached) from main 6c40c38; `git merge --no-ff b5c565f` -> 7b67505.
  NOTES.md auto-merged; PROGRESS.md conflicted only on the appended sections (#153 on main, #154 on turnstile): kept
  both, main's first; `grep -E '^#{1,3} ' NOTES.md | sort | uniq -d` empty. No code conflicts.
- Host suites on 7b67505 [logs/215226-156-host-suites.log]: `suites failed 0`; clang 22.1.8, openjdk 21.0.12.1.
  web_globals 499/0/0, js_workers 56/0/0, browser 213/0/0, linux_smoke 30/0/0 (first run, no input_* flake).
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`. html5lib_tokenizer 6976/0/60 (the 60
  standing skips), html5lib_tree 1792/0/0.
- Page-load A/B re-run (#154's ran on a loaded host with B slower on 10 of 12 sites) [logs/222023-156-load-ab.log +
  .verdict.txt]: `A_KIND=core BEFORE_REV=6c40c38 tests/measure/load_bench.sh 15 5`, A = 6c40c38 (main before this
  merge), B = 7b67505, gcc 22.1.8 -O2, 15 rounds x 12 sites, loadavg 1.18 at start, 0.26-0.83 during (no other job
  measuring). First paint B/A geomean 1.000 [0.989, 1.010] against floor A2/A 1.000 [0.985, 1.009]; complete 1.001
  [0.993, 1.011] against 0.997 [0.986, 1.008]. All 24 site rows within their own floor (largest: marginalia first paint
  1.044 vs +-5.9 %, complete 1.035 vs +-6.9 %). B slower on 6 of 12 sites for both metrics (A2 slower on 5 and 4), so #154's 10-of-12 skew did
  not reproduce on the quieter host: no load-path cost found.
- Speedometer on 7b67505, PORT 8156 [logs/225012-156-speedometer.log]: 20 "done true", 20 "no error" (exit 1 is the
  script's last-line grep under pipefail, as before). Server stopped by PID (1 listener on 8156 before, 0 after).
- ASan+UBSan: deferred (owner 2026-11-03). Not run: release build (skill; the Windows exe is the next queue item).

## #155 myanimelist.net layout (branch mal from 6c40c38, worktree ~/projects/browser-wt/mal, worker w-758b73)
- Usage at start: 34 % weekly all-models. df: 6.9 GB free. Dev build on main [logs/*-155-build-dev-main.log], copied
  to out/browser-main-linux. Live page under DRIVE=out/mal-drive (own profile), screenshot out/mal-before-1.png.
- (1) carousel captions escape: span.title is position:absolute in a.link (relative, no overflow) inside
  li/ul/.widget-slide-outer/.widget-slide-block, all overflow:hidden. layout_deferred (src/c/layout.c ~5919) pushes only
  the containing block's own clip; ancestors' clips between the containing block and the root are lost. CSS 2.1 11.1.1.
- (2) images: (a) getElementsByClassName returns a snapshot (src/js/prelude.js ~1862); lazysizes keeps
  P = getElementsByClassName('lazyload') for life, so it re-unveils loaded images forever: 971 GETs each for the first
  three cards in ~2 min (trace.log), and its in-flight count stays high so later images (sidebar) never unveil.
  (b) Windows: MAL serves .webp URLs when the document request's Accept has image/webp (curl: 0 vs 64 .webp URLs);
  the Windows skin has no decode_image (src/win32/win32_platform.c:1019), so every cover is broken there.
- (4) dark band: Quantcast's overlay (.qc-cmp-cleanslate, fixed) has z-index:99999999999999; style.c cast the float to
  int32_t (x86: INT32_MIN), so it painted under the page. Fixed 8c80d2c (clamp; CSS Values 4), test_style
  z_index_out_of_range_clamped red -> green (style 100/0/0).
- (1) fixed 3252eda: layout_deferred pushes the intersection of the containing block's clip and every clip record open
  where that block was laid out (PositionedBox.outer_clip). test_layout 296/0/0 (2 red before).
- (2a) fixed 8f34e02: live getElementsByClassName/TagName (Proxy over the querySelectorAll array, refilled when
  native.treeGeneration moves; document_append_child bumps layout_generation). web_globals 497/0/0 (red before).
- (2b) fixed 6c3145b: Accept names avif/webp only with platform.decode_image. browser 215/0/0 (red before).
- (3) episode cards: two `a.di-b` (display:block) per card in the absolute .title, i.e. two lines by MAL's CSS; arrows
  are 30 px wide windows on a 60 px circle sprite (background-position -30px for the left one): half circles by design.
- (4b) black box: left ad rail measured 160 instead of its 300 px wrapper; fixed 714b173 (a definite-width block
  counts at that width in a measure). test_layout 298/0/0, 2 red before.
- (seen) grey band at the first viewport's bottom: fragment.textContent='' was ignored, so jQuery 3's
  $('<div id=fancybox-wrap>') lost its id; fixed 5ddf565. web_globals 498/0/0, red before.
- Host suites run 1 on 856f57e (clang 22.1.8) [logs/212548-155-host-suites.log]: `suites failed 1`; wpt_fast
  `passed 272 failed 266 skipped 0 (regressions 1, improved 16)`: REGRESSION css-position/position-relative-010.
  Cause: relative top:% resolved against the width; masked before because the table measured 0 wide. Fixed 9307cf4
  (percent of the containing height, auto when not definite); test_layout 300/0/0, 2 red before. Run 2 started.
- Host suites run 2 on 9307cf4+PROGRESS (clang 22.1.8, openjdk 21.0.12.1) [logs/215056-155-host-suites-2.log]:
  `suites failed 0`; layout 300/0/0, style 100/0/0, web_globals 498/0/0, browser 215/0/0, js_dom 105/0/0;
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)` (fast-expected.json not updated);
  html5lib_tokenizer 60 skipped (the standing skips); everything else 0 failed 0 skipped.
- Speedometer, PORT 8155 [logs/220002-155-speedometer.log]: 20 "done true", 20 "no error"; script exit 1 is the
  trailing grep, as in #153. Own server killed after (0 left).
- Layout A/B, clang (zig cc 22.1.8) -O2, base 6c40c38 (worktree browser-wt/mal-base) vs 9307cf4, 15 rounds x 21
  first frames, A/B/A2, load 1.9 [logs/220058-155-layout-ab.log, -verdict.log]: style, layout and total within noise
  on hackernews (-0.4 % total, floor +-3.7 %), wikipedia (-0.0 %, +-4.3 %), kagi (+0.3 %, +-2.1 %). The live
  collections are prelude JS: not in this bench; Speedometer ran 20/20 with them. Phone: not measured.
- ASan/UBSan: deferred (owner 2026-11-03). No release build.
- Screenshots (1920x1010, the owner's width): reports/myanimelist/155-before-{top,scrolled}-1920.png (main 6c40c38),
  155-after-top-1920.png (consent dialog on top, ad rail in place), 155-after-scrolled-agreed-1920.png.

## #158 merge mal 9827702 (#155: myanimelist layout fixes) into main (worker w-c9cce6, 2026-11-03)

- start 23:00 after #156 landed (main 39fafe8): claude-usage weekly all-models 37 %; INBOX read (no entry after
  2026-10-28 #131). Disk / 5779 MB free. Worktree ~/projects/browser-wt/merge155 (detached) from 39fafe8;
  `git merge --no-ff 9827702` -> 62975df. Conflicts only in NOTES.md and PROGRESS.md, appended sections on each side
  (#154/#156 on main, #155 on mal): kept both, main's first; no line of either side dropped; no duplicate NOTES
  headings. Code: js_web.c, prelude.js, test_web_globals.c auto-merged (both #154 and #155 touched them); layout.c and
  style.c changed only on mal, no conflict, so #155's layout A/B (within noise on hackernews/wikipedia/kagi) not redone.
- Host suites on 62975df [logs/225205-158-host-suites.log]: `suites failed 0`; clang 22.1.8, openjdk 21.0.12.1.
  layout 300/0/0, style 100/0/0, web_globals 501/0/0 (496 + 3 from #154 + 2 from #155), js_workers 56/0/0,
  browser 215/0/0, linux_smoke 30/0/0 (first run). wpt_fast `passed 273 failed 265 skipped 0 (regressions 0,
  improved 16)`. html5lib_tokenizer 6976/0/60 (the 60 standing skips), html5lib_tree 1792/0/0.
- Speedometer on 62975df, PORT 8158 [logs/231903-158-speedometer.log]: 20 "done true", 20 "no error". Server left
  listening by the script, stopped by PID (0 listeners after).
- ASan+UBSan: deferred (owner 2026-11-03). Not run: release build (skill; the Windows exe is the next queue item).

## #160 Windows exe 2125084d66a8 for the owner (worker w-c9cce6, 2026-11-03)

- Built from main 2125084 (after #156 merged #154 and #158 merged #155). Usage 37 % weekly; INBOX read (no entry after
  2026-10-28 #131). Disk / 5221 MB free before the build.
- Phase 1, host suites on 2125084 [logs/232014-160-host-suites.log]: `suites failed 0`; clang 22.1.8, openjdk 21.0.12.1.
  layout 300/0/0, style 100/0/0, web_globals 501/0/0, js_workers 56/0/0, browser 215/0/0, linux_smoke 30/0/0;
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`; html5lib_tokenizer 6976/0/60 (the 60
  standing skips, the only skips), html5lib_tree 1792/0/0. ASan+UBSan: deferred (owner 2026-11-03).
- Phase 2, Speedometer PORT 8160 [logs/234616-160-speedometer.log]: 20 "done true", 20 "no error"; server stopped by
  PID (0 listeners after). No new A/B: #156 re-ran the page-load A/B (within noise on all 24 rows).
- Phase 3: `scripts/build-windows.sh release` (zig 0.17.0, -O2) [logs/234654-160-build-windows.log] ->
  out/browser-2125084d66a8.exe, 3713536 B, sha256 7ced795718640b6997988a1ab74a487a3f82d3736854ed6096fae7f82094c254.
  `scripts/check-windows.sh` [logs/234752-160-check-windows.log]: `checks passed 8 failed 0`. Previous page kept as
  download-page/index-windows-50b42ad28d9e.html; notes download-page/notes-2125084d66a8-exe.html; page rendered and
  `verify-download-page.py download-page/index-windows.html 7ced7957...` printed OK [logs/234757-160-download-page.log].
  Not run on Windows (no device); not published.

## #161 myanimelist anime page: Taboola loader.js "out of memory" + "Uncaught null" (branch mal2 from cc49d4f, worktree ~/projects/browser-wt/mal2, worker w-7d3599)
- Usage at start 42 % weekly all-models; df 5.0 GB free. INBOX read (last entry 2026-10-28). Dev build
  [logs/002833-161-build-dev.log]. Driver: DRIVE=out/mal2-drive (own profile), 1920x1010.
- Taboola's loader is injected by MAL's header-43fd41088e.js only after TCF consent purpose 3/4 (AGREE, then reload).
- loader.js today (52 lines, 1264442 B, "//ab -> 32"): 52:404655 is inside `function ut(){const e=PB();
  setTimeout(()=>{ct.push(PB()-e)},0)}`, run by `setInterval(ut, "rbox-perf-el-interval"=1e3)`; pt() every 5e3 drains ct
  only while dt<=20 (then ct grows by one number per second: ~16 B/s, not a runaway). The one-frame `<anonymous>` stack
  matches that timer arrow: it is where an allocation fails once the heap is already full, not what fills it.
- "Uncaught null": vendor/quickjs-ng/quickjs.c:8481-8484 JS_ThrowError2 throws JS_NULL when the InternalError object
  itself cannot be allocated ("out of memory: throw JS_NULL to avoid recursing"). Same OOM; no page throws null.
- Seen on Linux: Taboola's request path calls performance.setResourceTimingBufferSize (missing here), caught as
  "Error in sendTaskToFader" (x2), so no widget content is requested.
- Heap probe (temporary, not committed: a trace line per tab every 5 s from js_tab_heap, src/c/browser.c browser_run;
  binaries out/browser-probe-linux, out/browser-probe.exe [logs/003804-161-build-probe.log,
  logs/004245-161-build-windows-probe.log]). Live = JS_ComputeMemoryUsage malloc_size, the figure the 320 MB cap checks.
  Linux, consent AGREE + reload, main's prelude: 69.3 MB at 2 min, 0 "out of memory"; again 63.07 MB flat over 2.5 min.
  Linux, ?taboola-force-perf=true (perf sampling forced on), scrolled to the bottom: 64.17 -> 64.18 MB over 11 min, objects
  128642 constant, fast-array elements +60/min (Taboola's ct, one per second), 0 OOM.
  Windows exe under Wine (private prefix copy out/wine-prefix, Xvfb :100): 63.75 -> 64.03 MB over 6 min, 0 OOM, Taboola
  loaded and logged the same setResourceTimingBufferSize errors; page timers looked stopped there (fast-array count
  frozen), so that run is weaker evidence than Linux.
  Not reproduced: the owner's runaway was not seen in about 21 min on Linux or 8 min under Wine.
- setResourceTimingBufferSize: the loader's TrcCall path calls pf.sb unguarded (`e.sb(e.ge().length+1e3)`) and its
  perf module's WK() calls it before its first mark. With it missing the widget request (trc.taboola.com/.../trc/3/json)
  was never sent. Added performance.setResourceTimingBufferSize / clearResourceTimings (src/js/prelude.js; no resource
  entries are recorded, so both are no-ops). Red on main: web_globals `passed 501 failed 1 skipped 0`
  (resource_timing_buffer_controls); green `passed 502 failed 0 skipped 0` [logs/011429-161-web-globals-red.log,
  logs/011521-161-web-globals-green.log].
  After, Linux, forced perf: widget requested (trc/3/json + log/3/bulk) and rendered (container innerHTML 11130 chars);
  heap 77.4 MB at 30 s, then 71.85 -> 71.86 MB from 1.5 to 8 min, 0 OOM.
- Host suites on mal2 with the fix (clang 22.1.8; no Node in these suites) [logs/011539-161-host-suites.log]:
  `suites failed 1`. Every suite failed 0 except wpt_fast `passed 273 failed 265 skipped 0 (regressions 1, improved 15)`:
  /url/failure.html 249 -> 0 subtests (load 3.1-3.7). Alone, twice, with the fix: `passed 0 failed 1 skipped 0
  (regressions 0, improved 1)` [logs/014726-161-wpt-url-failure.log]: the known load timeout (PROGRESS #2368), not
  this change. web_globals 502/0/0, js_dom 105/0/0, browser 215/0/0, layout 300/0/0; html5lib_tokenizer 60 skipped (the
  standing skips). ASan/UBSan: deferred (owner 2026-11-03). No hot path changed (two methods on the performance
  object): no A/B.
- Speedometer, PORT 8161, fixtures served from the main tree (the worktree has no tests/fixtures/speedometer; a first
  run without them loaded nothing and was stopped and its log deleted) [logs/021933-161-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the
  trailing grep, as in #153/#155. Own server stopped after (0 listening on 8161).
- Not done: the runaway itself (not reproduced). Blocked on the owner: needs heap make-up at the cap from their machine.
- 2026-11-04 #161 (b), worker w-67bff9 (owner's follow-up): merged main 4e45202 into mal2 (97b2da3; #164 lazy console and
  #168 errlog; no conflicts, duplicate-heading checks empty). One js-heap error-log entry per page load at the first JS
  out-of-memory (e493768, src/c/js_seam.c js_report_exception; NOTES #161). Red: tests/test_error_log.c
  test_out_of_memory_logs_heap_once, `suite error_log: passed 32 failed 3 skipped 0` [logs/135824-161-red-error_log.log;
  the first draft in logs/135740-161-red-error_log.log expected an InternalError and saw null, as the owner's log did].
  Green: `passed 37 failed 0 skipped 0` [logs/135939-161-green-error_log.log].
- Host suites (clang 22.1.8, openjdk 21.0.12.1, load avg ~1.4) [logs/140001-161-host-suites.log]: `suites failed 0`, 48
  suite lines; error_log `passed 37 failed 0 skipped 0`, browser `passed 228 failed 0 skipped 0`, js_frames `passed 52
  failed 0 skipped 0`, web_globals `passed 502 failed 0 skipped 0`; wpt_fast `passed 273 failed 265 skipped 0 (regressions
  0, improved 16)` (known failures), first run; html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips,
  the only skips).
- Speedometer PORT 8161 [logs/141141-161-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep
  under pipefail. Server stopped by PID (0 listening on 8161). No A/B: no hot path changed (the usage walk runs only for an
  exception that is null or reads "InternalError: out of memory"). ASan+UBSan: deferred (owner 2026-11-03).
- No live myanimelist reload: the runaway did not reproduce in 21 min earlier, and this change only matters when it
  does. Ready to merge: branch mal2.

## #163 merge mal2 7b2e760 (#161)
- 2026-11-04 #163: merged mal2 7b2e760 (#161: performance.setResourceTimingBufferSize / clearResourceTimings as spec-allowed
  no-ops) into main as ef20461 (fast-forward from cc49d4f). No conflicts: mal2 was cut from cc49d4f. NOTES.md duplicate-heading
  check empty. Gated in worktree ~/projects/browser-wt/merge163 (speedometer fixtures copied in), clang 22.1.8, openjdk 21.0.12.1.
- Host suites [logs/022207-163-host-suites.log]: `suites failed 0`; web_globals `passed 502 failed 0 skipped 0` (includes
  resource_timing_buffer_controls PASS); wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`, first run, so it
  was not rerun; html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips). Load average was about 5-6.
- Speedometer, PORT 8163 [logs/030752-163-speedometer.log]: 20 "done true", 20 "no error". The script exits 1 because its last
  pipeline is a grep that matches no error lines under pipefail, as in #158/#161. Server stopped by PID (0 listening on 8163).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: no hot path changed.

## #162: lazy console (worker w-e5c336, 2026-11-04, worktree ~/projects/browser-wt/console, branch console from main cc49d4f)

- Start: usage 44 % weekly all-models; INBOX read (nothing after 2026-10-28 #131); disk / 4.7 GB free; load 0.5.
  Read JOB-RULES, NOTES #113/#117/#154, the owner's screenshot reports/2026-11-04-owner-windows-claude-console.png.
- Where formatting happens today: src/js/prelude.js:1201-1224 (the Formatter wraps log/info/warn/error/debug; %o is
  JSON.stringify, which is why the widget's `'%c%o', css, error` prints "{}"), then src/c/js_seam.c console_log
  (js_display_string: JSON.stringify / toString / .stack for every argument, error_log_add for console.error), all
  inside the call. JS runs on the core thread; browser_tab.c take_console drains JsTab.console into the tab after
  each script task; browser->console_open is "console text wanted" (EVENT_CONSOLE_OPEN).
- Red first [logs/011900-162-red-browser.log]: tests/test_browser.c lazy_console_cases on main's code: `suite browser:
  passed 220 failed 7 skipped 0`; red: console_closed_reads_no_logged_object (reads 5), console_closed_formats_nothing_yet,
  console_percent_c_and_error_object ("{}"), console_error_closed_reads_nothing (1), console_bound_closed_reads_nothing
  (1500), console_bound_reads_only_kept_entries (1500), console_bound_drops_oldest_unread. Not committed (red tree).
- Implemented (uncommitted until suites pass): src/c/js_seam.c console_log records a call that has an object among its
  arguments (JsConsoleEntry, src/c/js_page.h: realm page, held argument values, text offset, console.error's time) and
  reads nothing; the Formatter moved from src/js/prelude.js into C (console_format; %d/%i/%f parse the numeric prefix
  and use the engine's string-to-number, %o of an Error shows the error, not JSON "{}"). Formatting: js_tab_console_format
  (browser.c send_console while the console is wanted; browser_commands.c run_log_export; sources.c source_log =
  about:log; the `errors` console command). Bound: CONSOLE_PENDING_LIMIT 1000 per tab, 64 arguments per call, a waiting
  entry holds back at most 256 KB of later text; past them, and at frame/page end, entries are written "[unread object]"
  without running page code. error_log_add_at keeps console.error's call time.
- Targeted runs [logs/012425-162-browser-after.log] browser 227/0/0; [logs/012629-162-seam-frames.log] js_seam 58/0/0,
  js_frames 52/0/0, error_log 20/0/0 (new: 15 lazy_* in js_seam, 3 frame_console_* in js_frames).
- Host suites [logs/012929-162-host-suites.log]: `suites failed 0`, exit 0; clang 22.1.8 (zig cc); browser 227/0/0,
  js_seam 58/0/0, js_frames 52/0/0, error_log 20/0/0, web_globals 501/0/0, js_events 51/0/0, about 113/0/0, panels
  137/0/0, linux_smoke 30/0/0; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`;
  html5lib_tokenizer 6976/0/60 (the 60 standing skips, the only skips), html5lib_tree 1792/0/0. No Node in these
  suites (C + Java). ASan+UBSan: deferred (owner 2026-11-03).
- Microbench A/B (tests/measure/console_ab.sh, -O2 clang 22.1.8, base cc49d4f vs 37526ae, 15 rounds A/B/A2, 7 runs per
  process, 10 000 calls per run, console closed; host load from this worker only) [logs/020301-162-console-ab.log,
  verdict logs/020301-162-console-ab-verdict.log]: `console.log({a,b,c})` 60.1 ms -> 35.3 ms, faster by 41.2 % (A/A
  floor [-1.3 %, +2.8 %]); the widget's `console.log('%c%o', css, error)` 118.9 ms -> 30.7 ms, faster by 74.2 % (floor
  [-0.6 %, +4.6 %]). The new side's figure includes settling 9 000 of the 10 000 entries unread (bound 1000).
- Live claude.ai loads (6: base = main cc49d4f -O2 dev build out/c162/base-tree, new = 37526ae out/browser-dev-linux,
  alternating, 120 s each, console closed until 105 s then console.toggle; out/c162/live.sh = #154's live.sh without
  --console-file; per-thread CPU from /proc every 50 ms; logged in ~/projects/browser-wt/turnstile/out/c148/live-loads.txt
  02:07-02:18) [logs/020753-162-live-loads.log; out/c162/*/analysis.txt]. Host load 3.8-5.6 (another lane).
  Widget's first run, fo answer -> first quiet second (out/c162/widget_run.py, reports/c162/widget-runs.txt): base
  core CPU 7.28 / 17.38 / 10.69 s, new 10.72 / 12.91 / 7.47 s (medians 10.69 vs 10.72): no difference visible at n=3
  on a loaded host with a different challenge each load. claude.ai sign-in (/login 200): base 0 of 3 (/login 403,
  second challenge, reports/c162/base-load3-120s.png shows the owner's "{} (x2) / NaN (x2)" console), new 2 of 3
  (new-load2 66.8 s, new-load3 63.9 s; reports/c162/new-load3-120s-signin-console.png). "taking longer" not seen in
  the 30/40 s shots of loads 2-3 on either side; load 1 of each side has no screenshots (wrong linux_grab path, fixed
  after). overrunBegin itself was not recorded (no console file in console-closed mode).
- Page-load A/B [logs/022010-162-load-ab.log + logs/022010-162-load-ab.verdict.txt] (load_bench.sh A_KIND=core
  BEFORE_REV=cc49d4f, gcc -O2, 15 rounds x 12 sites, A/B/A2; B = 37526ae+dirty (uncommitted were only the measure
  script and notes, not src); load at start 5.95 from another lane): first paint B/A geomean 0.999 [0.926, 1.037] vs
  floor A2/A 0.959 [0.867, 1.027]; complete 0.967 [0.915, 1.022] vs floor 0.944 [0.881, 1.019]: within noise.
- Speedometer PORT 8162 [logs/030423-162-speedometer.log]: 20 "done true", 20 "no error" (script exit 1 is its last
  grep pipeline under pipefail, as in #155/#158). Fixture served from main's tests/fixtures/speedometer through a
  temporary symlink (removed). Server stopped (0 listeners after). A first attempt without the fixture was killed by
  PID and its log deleted.
- Cleanup: removed my out/load-bench, out/console-ab, out/c162/base-tree; kept out/browser-dev-linux (37526ae) and
  out/c162 (live-load captures, HARs with cookies: diagnostic, never commit). Disk / 2.9 GB free.
- Done. Not done / left: worker console still eager; no source location recorded; ASan+UBSan deferred (owner
  2026-11-03); no release build (none asked). Branch console, commits 37526ae + 4276dbb + this line; for /browser-merge.

## #164 merge console adc2a62 (#162)
- 2026-11-04 #164: merged console adc2a62 (#162: lazy console; console.* holds object arguments unread and formats each call
  once when the console is shown, log.export, about:log or `errors`; Formatter moved to C) into main as f19752f, on top of #163
  (f83ab82). Conflicts: NOTES.md and PROGRESS.md only (append logs). Resolved by keeping both sides, main's #161/#163 sections first,
  then #162's. Duplicate-heading check empty. src/js/prelude.js auto-merged; #161's resource-timing stubs are still there. No code
  conflict in js_seam.c/browser.c, so #162's page-load A/B (within noise, 0.999 vs floor 0.959) stands and was not redone.
- Host suites (clang 22.1.8, openjdk 21.0.12.1, load avg ~4-5) [logs/030952-164-host-suites.log]: `suites failed 0`; browser
  `passed 227 failed 0 skipped 0`, js_seam `passed 58 failed 0 skipped 0`, js_frames `passed 52 failed 0 skipped 0`, error_log
  `passed 20 failed 0 skipped 0`, web_globals `passed 502 failed 0 skipped 0` (resource_timing_buffer_controls PASS); wpt_fast
  `passed 273 failed 265 skipped 0 (regressions 0, improved 16)` on the first run, so it was not rerun; html5lib_tokenizer
  `passed 6976 failed 0 skipped 60` (the standing skips).
- Speedometer, PORT 8164 [logs/034217-164-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep under
  pipefail, as before. Server stopped by PID (0 listening on 8164).
- ASan+UBSan: deferred (owner 2026-11-03).

## #166 release 1a1266cbb219 (exe only; worker w-027925, 2026-11-04)
- Built from main 1a1266c (#163 Taboola resource-timing calls, #164 lazy console) for the owner's "publish latest version as
  artifact on the Windows page". Usage 55 % weekly all-models; df 4.8 GB free at start, 4.7 GB after the suites.
- Host suites on that tree (clang 22.1.8, openjdk 21.0.12.1, no Node in these suites) [logs/114821-166-suites.log]: `suites
  failed 0`, exit 0; 47 suite lines, every one failed 0; browser `passed 227 failed 0 skipped 0`, web_globals `passed 502 failed 0
  skipped 0`, error_log 20/0/0; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)`; html5lib_tokenizer
  `passed 6976 failed 0 skipped 60` (the standing skips, the only skips). ASan+UBSan: deferred (owner 2026-11-03).
- Speedometer, PORT 8166, own fixture server (PID 1055579, stopped by PID, 0 listening on 8166 after)
  [logs/120021-166-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep under pipefail, as before.
- exe: scripts/build-windows.sh release (zig 0.17.0, -O2) [logs/120024-166-build-windows.log] -> out/browser-1a1266cbb219.exe,
  3722240 B, sha256 cf0e32eff5248bdfbb2d3cd97c6ff04daf3be86e524ea5b09b71307c60f07136. check-windows `checks passed 8 failed 0`
  [logs/120152-166-check-windows.log].
- Page: previous kept as download-page/index-windows-2125084d66a8.html; notes download-page/notes-1a1266cbb219-exe.html;
  rendered download-page/index-windows.html (1970171 B); verify-download-page.py printed OK
  [logs/120208-166-download-page.log; 120200 is the first render, before a memory figure in the notes was corrected].
- Not published (the coordinator publishes). Nothing run on Windows.
- 2026-11-04 #167 (A): console.error keeps an error's text without page code (js_seam.c console_put_error_without_page_code; JsPage.error_stack_getter). Red: tests/test_error_log.c test_console_error_keeps_text 9 failed [logs/122603-167-red-error_log.log], tests/test_browser.c console_error_export_after_frame_gone_keeps_text 1 failed [logs/123208-167-red-browser.log]. Green: tests/run.sh (zig cc clang 22.1.8) 48 suite lines, `suites failed 0`, error_log 30/0/0, browser 228/0/0, js_frames 52/0/0, html5lib_tokenizer skipped 60 (the standing skips), wpt_fast 273/265/0 (regressions 0, improved 16; known failures) [logs/123335-167-host-suites.log]. Widget console calls on Linux recorded: reports/sahibinden/2026-11-04-linux-diag-console-calls.txt (devtools probes, NOTES #167).
- 2026-11-04 #167 gates and (B): console A/B vs main e5f901d: objects/widget within noise, new errorlog workload slower by 16.0 % (30.6 -> 35.5 ms, floor [+0.1 %, +1.7 %]) [logs/130900-167-console-ab-vs-main-verdict.log]; vs pre-#162 cc49d4f: objects -41.3 %, widget -73.7 %, errorlog -69.9 % [logs/133300-167-console-ab-vs-cc49d4f-verdict.log]. Speedometer (PORT=8167) 20/20 "done true", 20/20 "no error" [logs/132230-167-speedometer-suites.log] (script exit 1 from its final empty grep under pipefail); server stopped by PID. ASan+UBSan deferred (owner 2026-11-03). Live Linux loads (fixed build out/browser-c167-linux): sahibinden.com and claude.ai each reach the widget, run its devtools-probe battery (the 4 console.errors of the owner's log) 8.6-9.9 s after the 403, and api.js reports "crashed" at ~60 s, reload: same as the owner's Windows log; no failing call (NOTES #167).

## #168 merge errlog eb51d25 (#167; worker w-67bff9, 2026-11-04)
- Merged errlog eb51d25 (#167: console.error keeps an error's text when written unread; pinned sha, not the tip) into main
  e5f901d as 04b6534 (--no-ff), fast-forwarded. No conflicts; duplicate-heading check on NOTES.md empty. Usage 58 % weekly
  all-models; df 3561 MB free at start. Main's checkout held two untracked files identical (cmp) to the branch's
  reports/sahibinden/2026-11-04-owner-windows-{errorlog,claude-network}.txt; moved aside so the fast-forward could write them.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg ~0.1-1.6) [logs/132524-168-suites.log]:
  `suites failed 0`, exit 0; 48 suite lines; browser `passed 228 failed 0 skipped 0`, error_log `passed 30 failed 0 skipped 0`,
  js_seam `passed 58 failed 0 skipped 0`, js_frames `passed 52 failed 0 skipped 0`, web_globals `passed 502 failed 0 skipped 0`;
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)` (known failures) on the first run, not rerun;
  html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips, the only skips).
- Speedometer, PORT 8168 [logs/135405-168-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep under
  pipefail, as before. Server stopped by PID (0 listening on 8168).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B redone: #167's console A/B stands (no code conflict in the merge).

## #170 merge mal2 bf45e5d (#161; worker w-fa48f4, 2026-11-04)
- Merged mal2 bf45e5d (#161: one `js-heap` error-log entry on the first JS out-of-memory per page load) into main c611860
  as 062f509 (`git merge --no-ff`, worktree ~/projects/browser-wt/merge170, since removed). No conflicts; mal2 already
  contained c611860. No duplicate NOTES/PROGRESS headings. main fast-forwarded c611860 -> 062f509.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg ~1.2-2.0) [logs/141351-170-host-suites.log]:
  `suites failed 0`, exit 0; 47 suites, the same set as #161's branch run; error_log `passed 37 failed 0 skipped 0`,
  browser `passed 228 failed 0 skipped 0`, js_frames `passed 52 failed 0 skipped 0`, web_globals `passed 502 failed 0 skipped 0`;
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 16)` (known failures), first run, not rerun;
  html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips, the only skips). An earlier attempt died at once
  with `clang: command not found` (env.sh not sourced; no suite ran, no log).
- Speedometer, PORT 8170 [logs/144306-170-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep
  under pipefail, as before. Server stopped by PID 1141361 (0 listening on 8170).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: #161 changes no hot path.

## #172 merge twait 0fe4108 (#169; worker w-6ae06d, 2026-11-04)
- Merged twait 0fe4108 (#169: DOMException in frame realms, load event for src-less/empty/about:blank iframes, TextDecoder
  windows-1252 labels) into main 9f07325 as 15cfc3d (`git merge --no-ff`, worktree ~/projects/browser-wt/merge172, since
  removed). twait branched from errlog eb51d25; main had since taken mal2 (062f509, 9f07325). No conflicts; no duplicate
  NOTES/PROGRESS headings. Checked the branch commits nothing under out/ (c169 recordings with cookies stay uncommitted).
  main fast-forwarded 9f07325 -> 15cfc3d.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg ~0.8-1.3) [logs/145653-172-host-suites.log]:
  `suites failed 0`, exit 0; 47 suites; browser `passed 236 failed 0 skipped 0`, web_globals `passed 505 failed 0 skipped 0`,
  js_frames `passed 52 failed 0 skipped 0`, js_dom `passed 105 failed 0 skipped 0`; wpt_fast `passed 273 failed 265
  skipped 0 (regressions 0, improved 17)` (known failures), first run, not rerun; html5lib_tokenizer `passed 6976 failed 0
  skipped 60` (the standing skips, the only skips).
- Speedometer, PORT 8172 [logs/152414-172-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep
  under pipefail, as before. Server stopped by PID 1165086 (0 listening on 8172).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: not asked for by the item. Read inbox up to 2026-10-28 (#131 entry).

## #173: Turnstile's ci image fires load (2026-11-04, branch ciimg from main 0fd84df)
- Finding (NOTES "#173"): the widget's ci image is a PNG with a valid header and an IDAT that is raw DEFLATE without
  the zlib wrapper; stb refuses the pixels, image_decode answered BROKEN and the widget got `error` with 0x0. HTML:
  dimensions known = completely available = `load`; decode() rejects with EncodingError. Fixed (IMAGE_DECODE_SIZE_ONLY,
  IMAGE_UNDECODABLE): src/c/image.c, image.h, browser_tab.c, js_web.c, src/js/prelude.js.
- Red: logs/161620-173-red-images-browser.log (images 73/1/0, browser 236/5/0). Green: logs/161900-173-green-images-browser.log
  (images 74/0/0, browser 241/0/0).
- Host suites [logs/163337-173-host-suites.log], clang 22.1.8, no JDK on PATH (java: command not found; the JNI suites
  ran as they do in run.sh): `suites failed 0`, exit 0; images `passed 74 failed 0 skipped 0`; browser `passed 241
  failed 0 skipped 0`; js_dom 105/0/0; js_frames 52/0/0; web_globals 505/0/0; layout 300/0/0; wpt_fast `passed 273
  failed 265 skipped 0 (regressions 0, improved 17)`; html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the
  standing skips, the only skips).
- Speedometer, PORT 8173 [logs/165902-173-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep.
  Server stopped by PID 1183640 (0 listening on 8173).
- Not unblocked: replay (out/c173/r3, r4) and two live sahibinden loads (out/c173/live1, live2): ci now loads, no
  second widget fo follows (NOTES "#173" checkpoint 4). ASan+UBSan: deferred (owner 2026-11-03). No A/B: the change
  adds one branch on a decode failure path only.

## #174 merge ciimg c19f360 (#173; worker w-7449d9, 2026-11-04)
- Merged ciimg c19f360 (#173: an image whose size decodes but whose pixels do not fires load with its natural size;
  decode() rejects with EncodingError, per HTML) into main 0fd84df as 2bbf397 (`git merge --no-ff`, worktree
  ~/projects/browser-wt/merge173, since removed). ciimg branched from main 0fd84df, so no conflicts; no duplicate
  NOTES/PROGRESS headings. Checked the branch commits nothing under out/ (out/c173 recordings with cookies stay
  uncommitted). main fast-forwarded 0fd84df -> 2bbf397.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg ~0.2-1.0) [logs/170348-174-host-suites.log]:
  `suites failed 0`, exit 0; 47 suites; images `passed 74 failed 0 skipped 0`, browser `passed 241 failed 0 skipped 0`,
  js_dom `passed 105 failed 0 skipped 0`, js_frames `passed 52 failed 0 skipped 0`, web_globals `passed 505 failed 0
  skipped 0`, layout `passed 300 failed 0 skipped 0`; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved
  17)` (known failures), first run, not rerun; html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips,
  the only skips).
- Speedometer, PORT 8174 [logs/173120-174-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing grep
  under pipefail, as before. Server stopped by PID 1197261 (0 listening on 8174).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: not asked for by the item. Read inbox up to 2026-10-28 (#131 entry).

## #175 release 2c2ef19efca5: Windows exe (worker w-7449d9, 2026-11-04)
- Built from main 2c2ef19 (= #174's gated merge 2bbf397 plus its PROGRESS/logs commit; no code difference). Gates reused
  from #174 on that tree, not rerun, because 2bbf397..2c2ef19 touches only PROGRESS.md and logs/: host suites
  [logs/170348-174-host-suites.log] `suites failed 0`, wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved
  17)`, html5lib_tokenizer `passed 6976 failed 0 skipped 60` (standing skips, the only skips), clang 22.1.8, openjdk
  21.0.12.1; Speedometer [logs/173120-174-speedometer.log] 20 "done true", 20 "no error". ASan+UBSan: deferred (owner
  2026-11-03).
- df -m / before build: 1906 MB free (floor 1500); after: 1898 MB. ~/.cache/zig is 15 GB (not touched).
- `scripts/build-windows.sh release` (zig 0.17.0, -O2) [logs/173250-175-build-windows.log]: out/browser-2c2ef19efca5.exe,
  3730432 B, sha256 b8e8530dc29ddcb1472faae054ac1737eed8eb3ccc7a25f520443e1c1c3e87f5.
- `scripts/check-windows.sh` [logs/173347-175-check-windows.log]: `checks passed 8 failed 0`.
- Page: previous kept as download-page/index-windows-1a1266cbb219.html; notes download-page/notes-2c2ef19efca5-exe.html
  (#167 error text kept, #161 js-heap entry, #169 frame fixes, #173 size-only image load; Turnstile not expected to pass);
  download-page.py + verify-download-page.py [logs/173418-175-download-page.log]: `OK`. Not published; not run on Windows.

## #176 (worker w-900d7b): claude.ai/login "Maximum call stack size exceeded" in vendor-frame (2026-11-04)

- Start: weekly all-models 64 % (< 85 %). Disk 1895 MB free (df -m /). Read INBOX.md to the 2026-10-28 #131 entry
  (last). Worktree ~/projects/browser-wt/jsstack, branch jsstack from main 655eed3. ASan+UBSan deferred (owner 2026-11-03).
- Script: one fetch of vendor-frame-DHONXWqD.js (513461 B, React 19.2.4). 8:100092 is inside `cl`
  (recursivelyTraverseMutationEffects): `for(t=t.child;t!==null;)ul(t,e)`, and `ul` (commitMutationEffectsOnFiber)
  calls `cl` again: React's commit phase recurses two JS frames per level of fiber-tree depth.
- Native stacks of the threads that run page JS (read, not measured): Windows core thread
  src/win32/win32_platform.c:1207 CreateThread 16 MB reservation; Linux core thread src/linux/linux_platform.c:948
  16 MB; Android core thread src/java/dev/meliksah/browser/Browser.java:350 16 MB; host tests run on the main thread
  (ulimit -s). Skins only post into the core (no JS on the UI thread). The page runtime (src/c/js_seam.c:1390) never
  calls JS_SetMaxStackSize, so QuickJS's JS_DEFAULT_STACK_SIZE 1 MB (vendor/quickjs-ng/quickjs.h:445) applies;
  workers: 3 MB on a 4 MB thread (src/c/js_worker.c:37-38). The Windows exe's link flags (scripts/build-windows.sh:79)
  set no --stack: that only sizes the UI thread, which runs no JS.
- Depth measured (diagnostic out/c176/stackdepth.c, never in the tree; QuickJS-ng at -O2 with zig cc; one run each,
  deterministic): "simple" = `function f(){depth++;f()}`, "react" = two functions shaped like React's ul/cl
  (commitMutationEffectsOnFiber / recursivelyTraverseMutationEffects) over a chain of fibers, depth = fiber levels.
  Linux x86_64 build, 16 MB thread [logs/211622-176-stackdepth-linux.log]: 1040 B per simple frame, 2289 B per react
  level; JS limit 1 MB -> simple 1007 / react 457; 8 MB -> 8065 / 3666; 12 MB -> 12098 / 5499.
  Windows build = the qjs objects 2c2ef19 shipped (main out/windows/obj, zig -O2 x86_64-windows-gnu) under wine 10.0,
  16 MB thread [logs/211639-176-stackdepth-windows-wine.log]: 1472 B per simple frame, 3154 B per react level (1.4x
  Linux: Win64 shadow space + callee-saved xmm6-15); 1 MB -> 710 / 331; 8 MB -> 5697 / 2660; 12 MB -> 8546 / 3991.
  V8 reference (node v24.22.0, default ~984 KB stack, same engine and default as Chrome; Chrome itself is not on this
  VM) [logs/211632-176-node-depth.log]: simple 12518, react 3681 (3 runs, identical).
  So the owner's Windows exe gives React ~331 fiber levels (fewer with the real ul's larger frame) where Chrome gives
  ~3700: claude.ai/login's tree falls between. Linux reaches 457 at 1 MB, so the Linux build may not reproduce.
- Also measured: JS limit 1 MB on a 1 MB native thread segfaults (exit 139) instead of throwing RangeError; 1100 KB
  thread is enough. The limit is counted from the stack top, so it must leave native room below it.
- Wine prefix (1.4 GB) deleted right after the run; disk 1725 MB free.
- Red [logs/211950-176-red-js-seam.log, output tail only]: tests/test_js_seam.c test_recursion_depth: `passed 60 failed 3
  skipped 0` (react-shaped 2000 levels and plain 5000 frames on a 16 MB thread fail with RangeError; unbounded
  recursion on a 1 MB thread: child signal 11).
- Fix: src/c/js_seam.c set_stack_limit (half of the caller's remaining stack, cap PAGE_JS_STACK_BYTES 8 MB, at runtime
  creation and in js_budget_begin), src/c/os.h + src/c/os_windows.c os_thread_stack_low. Green
  [logs/212158-176-green-js-seam.log]: `passed 63 failed 0 skipped 0`. Cross-compiles -Werror: Windows zig and macOS
  [logs/212220-176-cross-compile.log], Android NDK clang aarch64/x86_64 API 26 [logs/212237-176-android-compile.log].
- Host suites (clang 22.1.8, openjdk 21.0.12.1) [logs/212325-176-host-suites.log]: `suites failed 0`, run.sh exit 0.
  js_seam `passed 63 failed 0 skipped 0`; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 17)` and
  html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips), both identical to main's #174 run.
- Speedometer, PORT 8176 [logs/214923-176-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing
  grep. Server stopped by PID (1214001), port free after.
- Live loads (2, one at a time, diagnostic build = this branch + a stack high-water print in quickjs.c
  js_check_stack_overflow, out/c176/diag.diff, never in the tree; out/c176/live.sh, private Xvfb, honest UA as built)
  [logs/214959-176-build-diag.log, logs/215405-176-build-diag2.log]: diag-load1 21:52 120 s, diag-load2 21:56 180 s
  (out/c176/live-loads.txt). Both: /login -> Cloudflare challenge, "Verifying..." to the end (shot-120s / shot-180s),
  never the sign-in page, so vendor-frame's commit never ran; no RangeError in either. Page JS limit on the Linux
  core thread: 8025 KB (measured, diag-load2 out.log); deepest page JS stack on the challenge: 67 KB. Not repeated
  further (brief: a few loads, never in a loop). The depth claude.ai's sign-in tree needs stays not measured.
- Cleanup: deleted my out/host (246 MB), diag objects, the wine prefix; kept out/c176 tools, binary and load dirs.
- ASan+UBSan: deferred (owner 2026-11-03). Not merged, no build/publish.

## #179 merge jsstack 2dcfbd2 (#176; worker w-cb6e59, 2026-11-04)
- Merged jsstack 2dcfbd2 (#176: page JS stack limit from the thread's real stack, half of what is left, cap 8 MB;
  fixes claude.ai React "RangeError: Maximum call stack size exceeded") into main 655eed3 as c37e64c (`git merge --no-ff`,
  worktree ~/projects/browser-wt/merge176, since removed). jsstack branched from main 655eed3, so no conflicts; no
  duplicate NOTES/PROGRESS headings. The branch commits nothing under out/ (out/c176 stays uncommitted). main
  fast-forwarded 655eed3 -> c37e64c.
- Disk before starting: 869 MB free (under the 2000 MB precondition); waited for the zig cache clear, then 15397 MB free.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg 1.65 at start) [logs/222343-179-host-suites.log]:
  `suites failed 0`, exit 0; 47 suites; js_seam `passed 63 failed 0 skipped 0` (the five recursion_* checks PASS);
  wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 17)` (known failures), first run, not rerun;
  html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips, the only skips); linux_smoke `passed 30
  failed 0 skipped 0`.
- Speedometer, PORT 8179 [logs/225216-179-speedometer.log] (load avg 0.54 at start): 20 "done true", 20 "no error", no
  suite with "exit N"; script exit 1 is the trailing grep under pipefail, as before. Server stopped by PID 1240660
  (0 listening on 8179).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: not asked for by the item. Read inbox up to 2026-10-28 (#131 entry).

## #177 (worker w-900d7b): sahibinden Turnstile: why most widgets never request ci (2026-11-04)

- Start: weekly all-models 65 % (< 85 %). Disk 1385 MB free. INBOX read to the #131 entry (last). Worktree
  ~/projects/browser-wt/tci, branch tci from main 655eed3. Recordings read in place only (ciimg/out/c173/live2/rec).
- Read in place: api.js (live2 rec 0004, 86756 B) oi() builds its widget diagnostics from
  `{height: innerHeight, visibilityState: document.visibilityState, width: innerWidth}`; ours had no
  document.visibilityState (undefined). frameElement: undefined at top level (a bare `frameElement` threw
  ReferenceError), and in a cross-origin frame it was the embedder's iframe element (src/c/js_seam.c install_frame);
  HTML and Chrome give null for both. Standard gaps on the widget's path; whether they decide the ci request is
  not known (the VM is opaque).
- Fix 1 (standard): window.frameElement null at top level (src/js/prelude.js) and null in a frame whose origin
  differs from the nearest non-about: ancestor's (src/c/js_seam.c install_frame); document.visibilityState 'visible',
  document.hidden false (prelude.js, next to hasFocus). Red [logs/220152-177-red-js-frames.log]: js_frames `passed 56
  failed 2 skipped 0`; green [logs/220348-177-green-js-frames.log]: `passed 58 failed 0 skipped 0`.
- Fix 2 (standard, owner's favicon note): ICO decode in image_decode (src/c/image.c): largest entry; a PNG entry
  decodes in full, a BMP entry gives its size only (load fires). Red [logs/220443-177-red-images.log] images `passed 74
  failed 3 skipped 0`; green [logs/220524-177-green-images.log] `passed 77 failed 0 skipped 0`.
- Live load 1 (out/c177/live1, 22:06, 120 s, out/browser-dev-linux = this branch -O2, sha256 9df33ff7..., build
  [logs/220547-177-build-dev.log]): still no ci. Widget 1: frame fo 200 at +0, pat 401 at +9.09 s, brunhild connect
  fail, nothing more; api.js "Turnstile Widget seem to have crashed" and the page retried (checkLoading 403 at
  +59 s). Widget 2: fo, then pat/brunhild +6.35 s, nothing more. Chrome's fo -> pat is 0.53 s (owner HAR):
  the widget's VM run before pat is 12-17x longer here, on the core thread (#154's overrun). favicon.ico 200 both
  times (ICO decode now gives it load; not traced live).
- Host suites (clang 22.1.8, openjdk 21.0.12.1) [logs/222516-177-host-suites.log]: `suites failed 0`, exit 0;
  js_frames 58/0/0, images 77/0/0, browser 241/0/0, web_globals 505/0/0, wpt_fast `passed 273 failed 265 skipped 0
  (regressions 0, improved 17)` (same as main), html5lib_tokenizer skipped 60 (the standing skips). A first run
  died at link time: ~/.cache/zig objects vanished mid-run (disk went 1.2 GB -> 15 GB free, a cleanup outside this
  worker); rerun clean.
- Speedometer, PORT 8177 [logs/222311-177-speedometer.log]: 20 "done true", 20 "no error"; exit 1 is the trailing
  grep. Server stopped by PID 1219396.
- Result: two standard gaps and the ICO decode fixed; the widget still never requests ci in the one live load. The
  measured difference left on that step is the VM run before pat: 6.4-9.1 s here, 0.53 s in Chrome. My reading,
  not shown: the widget decides from timing/data it collected in that run, so the next lever is engine speed on the
  widget's interpreter loop (#154 profile: 92 % inside quickjs.c), not a missing callback. ASan+UBSan: deferred
  (owner 2026-11-03). Not merged, no build/publish.

## #181 merge tci a47f787 (#177; worker w-cb6e59, 2026-11-04)
- Merged tci a47f787 (#177: document.visibilityState 'visible' / document.hidden false, window.frameElement null at top
  level and across origins, favicon.ico decodes) into main 2b7c5bc (after #179's jsstack merge) as c8766de
  (`git merge --no-ff`, worktree ~/projects/browser-wt/merge177, since removed). tci branched from 655eed3, so it met
  #176 in two files: src/c/js_seam.c auto-merged (disjoint hunks: #176 set_stack_limit near line 267, #177 install_frame
  near line 1780); PROGRESS.md conflicted on the appended sections only, resolved by keeping both, main's #176/#179
  sections first, then #177's (0 markers left, no duplicate NOTES/PROGRESS headings). Nothing under out/ committed
  (out/c177 and recordings stay uncommitted). main fast-forwarded 2b7c5bc -> c8766de.
- Host suites on the merged tree (clang 22.1.8, openjdk 21.0.12.1, load avg 0.32 at start) [logs/225406-181-host-suites.log]:
  `suites failed 0`, exit 0; 47 suites; js_frames `passed 58 failed 0 skipped 0`, images `passed 77 failed 0 skipped 0`,
  js_seam `passed 63 failed 0 skipped 0` (#176's recursion checks and #177's tests together), web_globals `passed 505
  failed 0 skipped 0`; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 17)`, first run, not rerun;
  html5lib_tokenizer `passed 6976 failed 0 skipped 60` (the standing skips, the only skips).
- Speedometer, PORT 8181 [logs/232122-181-speedometer.log] (load avg 0.66 at start): 20 "done true", 20 "no error", no
  suite with "exit N"; script exit 1 is the trailing grep under pipefail, as before. Server stopped by PID 1252574
  (0 listening on 8181).
- ASan+UBSan: deferred (owner 2026-11-03). No A/B: not asked for by the item. Read inbox up to 2026-10-28 (#131 entry).

## #182 release 8c0b772391d5: Windows exe (worker w-cb6e59, 2026-11-04)
- Waited on #179 (jsstack merged as c37e64c) and #181 (tci merged as c8766de): both done. Built from main 8c0b772
  (= #181's gated merge c8766de plus its PROGRESS/logs commit; no code difference). Gates reused from #181 on that tree,
  not rerun, because c8766de..8c0b772 touches only PROGRESS.md and logs/: host suites [logs/225406-181-host-suites.log]
  `suites failed 0`, wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 17)`, html5lib_tokenizer
  `passed 6976 failed 0 skipped 60` (standing skips, the only skips), clang 22.1.8, openjdk 21.0.12.1; Speedometer
  [logs/232122-181-speedometer.log] 20 "done true", 20 "no error". ASan+UBSan: deferred (owner 2026-11-03).
- exe [logs/232234-182-build-windows.log] (zig 0.17.0 -O2): out/browser-8c0b772391d5.exe, 3731456 B, sha256
  9fee8b72d3049d90f518ba5525a9e3e9dd079293e02303c61896757d508c0e0a.
- check-windows [logs/232814-182-check-windows.log]: `checks passed 8 failed 0`.
- Page: previous kept as download-page/index-windows-2c2ef19efca5.html; notes download-page/notes-8c0b772391d5-exe.html
  (#176 stack limit, GetCurrentThreadStackLimits not yet run on real Windows; #177 visibilityState/frameElement/ICO;
  Turnstile still not expected to pass). Rendered and verify-download-page.py OK twice (logs/232833-182-download-page.log,
  then logs/232841-182-download-page.log after adding #176's Wine depth numbers to the notes). index-windows*.html left
  untracked like previous releases. Not published; the coordinator publishes.
- Disk 14988 MB free before the build, 14942 MB after. Read inbox up to 2026-10-28 (#131 entry).

## #178 build/test scratch out of shared places (worker w-cb6e59, 2026-11-05)
- Owner 2026-11-04: "dont use temp and use actual user folder". /tmp is tmpfs (1961 MB, RAM); ~/.cache/zig reached 15 GB.
  Weekly usage 69 % at start. Read inbox up to 2026-10-28 (#131 entry). Branch scratch from main 6fcf0d1.
- Leftovers found in /tmp before the fix: 47 browser-test* (tests/BrowserTest.java:376), 49 test-panels-phone-*
  (tests/test_panels.c:921); the 453 loadbench-core dirs were already cleared by the owner.
- Temp-dir leaks fixed (created, never deleted):
  - tests/measure/LoadBenchCore.java:80 and tests/measure/LoadBench.java:370: directory now comes from -Dloadbench.files;
    tests/measure/load_bench.sh makes out/load-bench/run.XXXXXX (one <side>.XXXXXX per JVM), removes each after its JVM
    and the whole run dir from an EXIT trap (failure and timeout included).
  - tests/BrowserTest.java:376: JVM shutdown hook deletes the files dir (runs after the session.bin check, on exceptions
    and on SIGTERM too). Stays in /tmp like the other host tests.
  - tests/test_panels.c phone_cases: rm -rf at the end, as its two sibling cases already did.
  - tests/test262/run.sh: EXIT trap instead of a final rm (set -e skipped the rm on a failed compile).
  - scripts/run-linux-xvfb.sh: the default profile is kept on purpose (trace read afterwards) but was never removed;
    it now goes to out/linux/profile.XXXXXX instead of /tmp.
- Checked, not changed (they clean up on every normal path or overwrite a fixed name): test_browser.c (8 mkdtemp, 8 rm -rf),
  test_script_cache.c, test_network.c, test_error_log.c, test_about.c, test_session.c, test_panels.c's other two cases,
  panels-screens.sh and make-m24-profile.sh (trap), linux_smoke/check.sh (rm unless KEEP=1), fetch-speedometer.sh (trap),
  scripts/check.sh (mktemp work dir removed at the end, no set -e; /tmp/browser-check-*.txt fixed names),
  tests/HostSkin.java:83 (probe-download-<name> in java.io.tmpdir, one fixed name per download name),
  scripts/drive-linux.sh (DRIVE default /tmp/drive, fixed name). These still use /tmp; moving them all is a follow-up.
- zig cache: new scripts/zig-cache.sh holds the one assignment and its reason:
  ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-<worktree>/out/zig-cache}. Sourced by scripts/build-windows.sh,
  build-linux.sh, build-macos.sh, drive-linux.sh, run-linux-xvfb.sh, tests/run.sh (its children such as
  windows_compile.sh/macos_compile.sh inherit it) and tests/measure/load_bench.sh. scripts/check-linux.sh runs only
  readelf/ldd, not zig: unchanged. scripts/build.sh uses the NDK's clang: unchanged. Not covered: ~25 other
  tests/*.sh and tests/measure/*.sh that source env.sh and compile (env.sh's cc/gcc/clang are zig cc).
- Host suites (zig cc = clang 22.1.8, openjdk 21.0.12.1, load 0.04 at start) [logs/233229-178-host-suites.log]:
  `suites failed 0`, exit 0, 47 suites; panels `passed 137 failed 0 skipped 0`, BrowserTest `passed 33 failed 0
  skipped 0`; wpt_fast `passed 273 failed 265 skipped 0 (regressions 0, improved 17)`; html5lib_tokenizer `passed 6976
  failed 0 skipped 60` (the standing skips, the only skips). 1669 s with a cold out/zig-cache (307 MB after);
  not A/B-measured against a warm global cache.
  - /tmp after the run: browser-test 47 -> 47, test-panels-phone 49 -> 49 (no new directories).
  - ~/.cache/zig during the run: 128 new manifests (h/), 126 naming browser-wt/tprof (another worker's diag build from
    main's scripts), 2 zig housekeeping, 0 naming browser-wt/scratch.
- load_bench.sh 1 1 example [logs/000107-178-load-bench-ok.log]: exit 0, A/B/A2 RESULT lines; /tmp/loadbench* 0 -> 0,
  out/load-bench/run.* 0 -> 0. Failure path, site no-such-site [logs/000301-178-load-bench-fail.log]: the JVM throws
  NoSuchFileException, exit 1; run.* 0 -> 0.
- run-linux-xvfb.sh default profile [logs/*-178-xvfb-default-profile.log]: profile at out/linux/profile.*, /tmp
  browser-linux-profile 0 -> 0. The data: URL was taken as a search, so this check made one live google.com request.
- ASan+UBSan: deferred (owner 2026-11-03).

## #178 merge scratch 00af7d2 (worker w-cb6e59, 2026-11-05)
- Merged scratch 00af7d2 (the #178 section above) into main 6fcf0d1 as 8a77e95 (`git merge --no-ff`, worktree
  ~/projects/browser-wt/merge178, since removed). scratch branched from 6fcf0d1: no conflicts, no duplicate headings.
  main fast-forwarded 6fcf0d1 -> 8a77e95.
- Host suites on the merged tree (zig cc = clang 22.1.8, openjdk 21.0.12.1, load 0.07 at start)
  [logs/003417-178-merge-host-suites.log]: `suites failed 0`, exit 0, 47 suites, 1637 s with a cold out/zig-cache
  (307 MB after); BrowserTest `passed 33 failed 0 skipped 0`, panels `passed 137 failed 0 skipped 0`; wpt_fast `passed
  273 failed 265 skipped 0 (regressions 0, improved 17)`, first run; html5lib_tokenizer `passed 6976 failed 0 skipped
  60` (the standing skips, the only skips). /tmp browser-test 47 -> 47, test-panels-phone 49 -> 49.
- Speedometer, PORT 8178 [logs/010146-178-speedometer.log] (load 0.79 at start): 20 "done true", 20 "no error", no
  suite "exit N"; script exit 1 is the trailing grep. Server stopped by PID 1279218 (0 listening on 8178).
- Not removed: the 47 + 49 old directories already in /tmp (other runs' leftovers; deleting needs the owner's yes).
- ASan+UBSan: deferred (owner 2026-11-03). Read inbox up to 2026-10-28 (#131 entry).

## #186: typed data: URLs navigate instead of searching (925c482)
- url.c url_from_typed: a typed `data:` with a comma (any case, trimmed) is returned as the address with the scheme lowercased; no comma stays a search; javascript: unchanged (still search); file: untouched. Links to data: stay rejected (url_resolve). Red first: typed_data_html, typed_data_empty, typed_data_uppercase_scheme failed (url passed 99 failed 3), green 102/0/0.
- Fast-forwarded main f3b0d2e -> 925c482 (branch typed-data, worktree ~/projects/browser-wt/typed-data). Host suites (clang 22.1.8): `suites failed 0`, url passed 102 failed 0 skipped 0, wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17), html5lib_tokenizer passed 6976 failed 0 skipped 60, html5lib_tree passed 1792 failed 0 skipped 0, linux_smoke passed 30 failed 0 skipped 0. Log logs/093701-186-hostsuites.log. Speedometer 20/20 done true, no error: logs/100643-186-speedometer.log (server stopped by PID). No live loads.
- ASan+UBSan: deferred (owner 2026-11-03).

## #187: claude.ai/login under wine: gzip answer run as script (2aead76)
- (A) The js-uncaught SyntaxError was https://s-cdn.anthropic.com/s.js, gzip-stored and sent encoded without Accept-Encoding, arriving undecoded: wine 10.0's WinHttpSetOption(WINHTTP_OPTION_DECOMPRESSION) fails (12009), so the core got 19660 gzip bytes under a Content-Encoding line. Fix: src/c/content_encoding.c (stb zlib) used by src/win32/win32_platform.c when the option is refused; buffered answers only. Verified under wine in a probe: 19660 -> 57981 B, identical to gunzip. Red first: content_encoding passed 6 failed 5 against a stub, green 11/0/0. Real Windows 8.1+ accepts the option: not verified there.
- (B) The 15.4 s gap: not explained, nothing changed (NOTES "#187": the 2 allowed live loads on Linux both stayed on the Cloudflare challenge). Three unintended google.com searches came from typing a URL into the old exe under wine (synthetic ';' for ':', the #186 bug).
- Fast-forwarded main 7385b1d -> 2aead76 (branch claude-login-187). Host suites (clang 22.1.8): `suites failed 0`, url 102/0/0, content_encoding passed 11 failed 0 skipped 0, wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17), html5lib_tokenizer 6976/0/60 skipped, html5lib_tree 1792/0/0, linux_smoke 30/0/0: logs/*187-hostsuites.log. Speedometer 20/20 done true, no error: logs/*187-speedometer.log (server stopped by PID). Windows exe builds (logs/*187-build-windows.log), check-windows.sh checks passed 8 failed 0.
- ASan+UBSan: deferred (owner 2026-11-03).
- 2026-11-05 #185 (worker w-f82eb1, branch tmin, worktree ~/projects/browser-wt/tmin): steps 1-5 landed. New lazy module src/js/webapis.js (registered in src/c/browser.c, browser.h count 19, Browser.java PRELUDE_MODULES, tests/js_test_util.h): Permissions/PermissionStatus + navigator.permissions (step 1), MediaDevices + navigator.mediaDevices, secure contexts only (2), WebGLRenderingContext/WebGL2RenderingContext interface objects, getContext stays null (3). src/js/canvas.js: CanvasGradient/CanvasPattern interfaces (4). prelude.js: navigator.getGamepads() -> [] on secure pages (5). Red first: logs/*-185-red1.log (suite web_globals: passed 508 failed 11); green: logs/*-185-green1.log (passed 519 failed 0 skipped 0), tests in tests/test_web_globals.c test_permissions .. test_gamepads.
- 2026-11-05 #185 steps 6-7: Trusted Types in src/js/webapis.js (factory, policies, TrustedHTML/Script/ScriptURL, empty*, defaultPolicy, getAttributeType/getPropertyType; tests test_trusted_types in tests/test_web_globals.c; red logs/*-185-red2.log passed 519 failed 7, green passed 526 failed 0). BroadcastChannel in src/js/messaging.js over native.realmShared() (same tab, page + same-origin frames; tests test_broadcast_channel in tests/test_js_frames.c; red logs/*-185-red3.log passed 62 failed 6, green logs/*-185-green3c.log passed 70 failed 0). Cross-tab not done (separate runtimes, needs core relay). Trusted Types enforcement not done.
- 2026-11-05 #185 step 8: honest network timing. browser_post_fetch_* stamp browser_now on the posting (network) thread into FetchCompleteHead.posted_ms (src/c/browser_internal.h, src/c/browser.c); fetch_handle_event hands it to net_head/net_end (src/c/browser_fetch.c, src/c/netlog.c net_head/net_end); NetRecord.done_ms is the network's stamp, new seen_ms is the core's; the view shows "(seen +N ms)" only above NET_SEEN_LATE_MS = 50. Test timing_cases in tests/test_network.c (a 300 ms reply behind a 900 ms script task): red logs/*-185-red4.log (passed 35 failed 4: head 1028 done 1029 seen 0), green logs/*-185-green4.log (passed 39 failed 0 skipped 0).
- 2026-11-05 #185 step 9 (live, replay, fix): the first live load of the branch (items 1-8) threw "Uncaught TypeError" inside the widget (Trusted Types: eval(policy.createScript(...)) returned the wrapper object). Fix: JS_SetEvalObjectHook in vendor/quickjs-ng (VENDORED.txt "#185"), js_web.c js_web_eval_object_hook + native.setTrustedScriptPrototype, tests trusted_types_eval_* and trusted_types_worker_and_function_take_wrappers in tests/test_web_globals.c (red logs/*-185-red5.log passed 526 failed 2; green logs/*-185-green6.log passed 529 failed 0 skipped 0). Replay J: no TypeError, the widget POSTs to challenges.cloudflare.com .../fo/ (replay only). NOTES.md "#185". Live loads: 2 of 2 used (logs/185-live-loads.txt).
- 2026-11-05 #185: tmin 58c1114 merged (merge 41c6242; conflicts: NOTES.md and PROGRESS.md append blocks, kept both sides, no duplicate heading). Honest minimal web APIs (Permissions, MediaDevices, WebGL interface objects, CanvasGradient/Pattern, getGamepads), Trusted Types incl. eval(TrustedScript) via a QuickJS eval hook, BroadcastChannel (one tab), network log done_ms stamped by the network thread (seen_ms for the core). Gates on the merged tree, host cc clang 22.1.8, JDK 21.0.12.1: tests/run.sh suites failed 0 [logs/111709-185-merge-suites.log]: web_globals passed 529 failed 0 skipped 0, js_frames 70/0/0, network 39/0/0, browser 241/0/0, wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17), html5lib_tokenizer passed 6976 failed 0 skipped 60, html5lib_tree 1792/0/0, linux_smoke 30/0/0. Speedometer PORT=8185: 20/20 "done true", 20/20 "no error" [logs/114514-185-speedometer.log] (script exit 1 is its last grep finding no error under pipefail). ASan+UBSan: deferred (owner 2026-11-03). Live sahibinden loads 2 of 2 (logs/185-live-loads.txt); the widget-origin fo seen after the fix is a replay result only (NOTES.md "#185 what the live loads and replays showed").
- #188: release 0d1dc1850f7f: exe 3760128 B sha256 8488806ea82a5bc881aa722d708a3e1b2ea6cf2c1f8e5146d28c89d60dc02b43, checks 8/0; gates reused from #185 merge (main differs from 41c6242 only in PROGRESS/logs; suites failed 0, Speedometer 20/20); ASan+UBSan deferred (owner 2026-11-03); page verified OK; not published
- #189 (branch gate): NOTES "#189" written; nothing in src/; live loads 1 sahibinden + 1 unintended google.com query (see NOTES); gate NOT found: branch is in stage-2 bytecode (JN is the sender, called only by the bytecode); experiments: exact 'Failed to fetch' text no change; out/c189 kept
- #190 (branch c190, from gate a83bdeb) step 4 frameElement: no context found where a window lacks it; #189's "Object/Window.frameElement" undefined read is Window.prototype (class Object, constructor Window), undefined in Chrome too. tests/test_js_frames.c test_scratch_frame_element + test_frame_element_in_every_context (green; js_frames passed 74 failed 0 skipped 0). Gap seen, not in scope: window.frames[0]/window[0] undefined (frames === window).
- #190 steps 1-3 (branch c190): navigator.storage StorageManager (secure only; estimate usage = Web Storage bytes key+value local+session via native.storage op 6, quota 2 x 5 MiB = the caps storage_set enforces; persisted/persist false) src/js/webapis.js; Notification (permission denied, requestPermission resolves denied incl. callback, ctor throws TypeError, permissions.query notifications now denied) webapis.js; PerformanceResourceTiming.serverTiming + PerformanceServerTiming from the document's Server-Timing lines (browser_load.c document_answer -> js_tab_set_server_timing -> native.serverTiming; frames get []) prelude.js. Red first: web_globals failed 8 (passed 530), test_browser server_timing_from_response_headers red with the set call disabled. Green: web_globals passed 538 failed 0 skipped 0; browser passed 243 failed 0 skipped 0. missing-API tests moved from Notification to BarcodeDetector.
- #190 step 5 (branch c190): file: URLs and absolute paths load as files. src/c/url.c url_from_typed (file:///x, file:/x, file://localhost/x, /abs/path, C:\x -> file:///...), url_is_file, url_file_path, url_resolve keeps file->file links only from a file base; src/c/browser_fetch.c send_hop reads the file in the core (navigations, and subresources of a page that is itself a file; a web page's fetch/XHR/iframe naming file: is refused). Skins unchanged: Linux/Windows post tab.new with the argument, which reaches url_from_typed. Red first: test_url failed 17 (passed 112) with stubs; test_browser file_load_* failed 2 with the fetch change reverted. Green: url passed 129 failed 0 skipped 0; browser passed 253 failed 0 skipped 0. Not done: Android skin (not looked at), directory listings, file: for JS fetch from a file page.
- #190 step 6 (branch c190): ua=chrome audit with a test server that logs every request's User-Agent (tests/test_browser.c ua_probe: top document, frame on another host, its XHR/fetch/image, a worker in the page and one in the frame with their fetches, navigator in page/frame/workers). Found one leak: the Chrome environment kept the skin's navigator.vendor (the Android skin reports ""), so "Chrome/153" UA with vendor ""; browser.c environment_chrome now sets vendor Google Inc. (red: ua_chrome_navigator_everywhere failed, 262 passed; green after). No header leak found: every request path ends in send_hop user_agent_for (browser_fetch.c:218); frame documents/fetches/workers use the PAGE's host decision (tab->user_agent), only a top navigation decides per hop host. SharedWorker does not exist. WorkerNavigator has no vendor (HTML [Exposed=Window]), correct. Green: browser passed 280 failed 0 skipped 0.
- #190 host suites on c190 tip 02df787: tests/run.sh clang 22.1.8, JDK 21.0.12.1: suites failed 0; web_globals 538/0/0, browser 280/0/0, js_frames 74/0/0, url 129/0/0, wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17), html5lib_tokenizer passed 6976 failed 0 skipped 60, html5lib_tree 1792/0/0, linux_smoke 30/0/0; log logs/142302-190-run-sh.log. ASan+UBSan: deferred (owner 2026-11-03).
- #190 Speedometer on port 8190 (c190 tip): 20/20 done true, 20/20 no error; log logs/144734-190-speedometer.log; server stopped by PID.
- 2026-11-05 #190: c190 2636100 merged (merge f434d92, no conflicts, tree identical to the gated c190 tip; main had not moved from 9f92712). navigator.storage, Notification (denied), serverTiming, file: URLs and absolute paths load as files, ua=chrome probe + vendor fix, NOTES "#190". Gates (on c190 02df787, later commits only NOTES/PROGRESS/logs): clang 22.1.8, JDK 21.0.12.1, tests/run.sh suites failed 0 (logs/142302-190-run-sh.log; web_globals 538/0/0, browser 280/0/0, wpt_fast passed 273 failed 265 skipped 0 regressions 0 improved 17, html5lib_tokenizer skipped 60 standing), Speedometer 20/20 done true, no error (logs/144734-190-speedometer.log). ASan+UBSan: deferred (owner 2026-11-03). One live load (sahibinden, ua chrome): logs/190-live-loads.txt.
- #191 (branch c191): send_hop allows file: only to a first-hop navigation and to markup subresource owners of a file page; script-started owners (NET, STREAM, BLOCKING), downloads and redirect hops are refused; follow_redirect refuses a file: target explicitly. Red test file_page_script_owner_cannot_read_file (core wall under net.js); fetch/XHR/EventSource/worker/import() from a file page and http->file redirect (navigation, fetch) pinned as tests that already passed because net.js and url_resolve refuse them. Host suites (clang 22.1.8): suites failed 0; browser 292/0/0, url 129/0/0, js_workers 56/0/0, web_globals 538/0/0, wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17), html5lib_tokenizer 6976/0/60, html5lib_tree 1792/0/0; log logs/150905-191-suites.log. Speedometer port 8191: 20/20 done true, 20/20 no error; logs/153944-191-speedometer.log; server stopped by PID. ASan+UBSan: deferred (owner 2026-11-03). Open: iframe of file: URL does not load (prelude URL getter drops a slash); needs an opaque origin when fixed (NOTES.md #191).
- 2026-11-05 #191: c191 decfff1/28be2aa merged (merge 76f188a, no conflicts, main had not moved from e93e2f1, gated tree identical to merged tree). Gates on the branch tip: suites failed 0, Speedometer 20/20; ASan+UBSan deferred (owner 2026-11-03). See the #191 PROGRESS line above.

## #192 learn.microsoft.com renders badly (worker w-d3d7b4, branch c192 from main c60fb4e, worktree ~/projects/browser-wt/c192)
- usage guard: weekly all-models 79 % (<85); df 12.7 GB free. INBOX read (last entry 2026-10-28).
- Fixture recorded: tests/fixtures/sites/learn-irasr.{html,0.css,script.0-2.js,data.0-6.bin} + tests/fixtures/loads/learn-irasr.map.
  The Java Screenshot recorder is dead (libbrowser.so has no net_rows), so: curl, no cookies sent, 2 live batches
  (page + 4 subresources; 7 secondary URLs the page's scripts request). Raw copies + live-loads.txt in out/c192/ (not committed).
  Telemetry POSTs and the highlight worker are not in the map (404 offline).
- New: tests/site_probe.c --size WxH --raster out.bgra --fonts dir; tests/bgra2png.py. Baseline
  reports/screens/learn-irasr-before.png (1920x1017, host table advances + test-font glyphs): reproduces the owner's A..E.
- B mechanism: index-docs.js Np = typeof Blob/PerformanceObserver/Intl/MutationObserver/URLSearchParams/WebSocket/IntersectionObserver/
  queueMicrotask/TextEncoder/TextDecoder/customElements/HTMLDetailsElement/AbortController/AbortSignal + "entries" in FormData.prototype +
  toggleAttribute/replaceChildren in Element.prototype + Object.fromEntries, Array flatMap, String trimEnd/matchAll/replaceAll, Promise.allSettled;
  when false the #unsupported-browser div is un-hidden.
- 17:17 A fixed: src/c/style.c grid_area_row (names end at dots; 'menu.main.aside' was one name). Red logs/*-192A-red.log (layout 300/1/0), green *-192A-green.log (301/0/0). Also fixes most of C (footer returns to the bottom row, rail has its column). Screen out/c192/a.png
- 17:18 B,D written up in NOTES.md '#192'; after screenshot reports/screens/learn-irasr-after.png
- 17:19 step5: display lists (raster_fixtures .bdl, no scripts) main vs c192 at 412 and 1920: dotnet, wikipedia-desktop, github, hackernews, wikipedia identical; learn-irasr 412 identical, 1920 different (the fix). logs/*-192-fixture-diff.log
- 17:46 step6 tests/run.sh logs/171925-192-run.log: suites failed 0; layout 301/0/0, style 100/0/0, css 34/0/0, web_globals 538/0/0; wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17); html5lib tokenizer 6976/0/60 tree 1792/0/0; clang 22.1.8, openjdk 21.0.12.1
- 17:46 Speedometer port 8192 20/20 done true, 20 no error (logs/*-192-speedometer.log); server pid 1622107 stopped
- 17:48 layout A/B (gcc, base main c60fb4e, 15 rounds, load 0.99): all within noise (hackernews total -0.1 % floor +-1.8, wikipedia +0.3 % +-0.9, kagi +0.6 % +-2.7); logs/*-192-layout-ab*.log

- #192 merged: c192 fast-forwarded into main at c01162f (main was unchanged at c60fb4e while gated; no merge commit needed). Gates as above: suites failed 0, Speedometer 20/20, layout A/B within noise. ASan+UBSan: deferred (owner 2026-11-03). Live loads: 2 curl batches (out/c192/live-loads.txt in the worktree).

- #193 (worker w-b82960) 2026-11-10: read inbox (no new entry past #192's), claude-usage weekly 5 %, df / free 11.5 GB; worktree ~/projects/browser-wt/c193 branch c193 from main 8fceb4f. NOTES.md "#193" design written. tests/ws_server.py written (stdlib; handshake RFC example accept verified by hand: echo, close, /log).
- #193 step3 RED: tests/test_websocket.c written, links fail (no src/c/websocket.c yet) out/c193 build
- #193 step3 GREEN: src/c/websocket.c/.h, tests/test_websocket.c, run.sh suite websocket: passed 72 failed 0 skipped 0 (also clean under gcc ASan+UBSan locally, out/c193/test_websocket_asan); RED was the link failure before websocket.c existed
- #193 step4 core + host platform + JS: src/c/browser_ws.c (policy, slots, events), platform.h PlatformWebSocket/ws_open/ws_send/ws_close, browser.c browser_post_ws_*, js_web.c native.ws + js_tab_ws_event (js_web.c), src/js/net.js WebSocket (net.js:1330-1500), src/posix/websocket_link.h (shared POSIX thread loop), src/host/host_platform.c host_ws_*. Suite js_websocket (tests/test_js_websocket.c, new in tests/run.sh, runs tests/ws_server.py): passed 38 failed 0 skipped 0, logs/*-193-jsws-run4.log. Honest note: tests and code were written together, so there was no pre-implementation red run for this suite; run1 (log jsws-run1) failed 22 of 38 and found real bugs (ws:: URL join in net.js, cancel shut down a live socket in host_ws_main), runs 2-3 found more (test expectations: server echo reason, UA).
- #193 step5 Linux skin: src/linux/linux_http.c ws_* (connect via connection_open, TLS read/write for the link loop), linux_platform.c ws hooks; tests/linux_smoke/check.sh cases websocket + websocket_untrusted (ws:// and wss:// echo, clean close; wss without the CA: error + 1006). suite linux_smoke: passed 32 failed 0 skipped 0 (logs/*-193-linux-smoke.log; example_live ran live once, see out/c193/live-loads.txt; LINUX_SMOKE_OFFLINE=1 now skips it). Build log logs/*-193-build-linux.log (clang 22.1.8).
- #193 step6 (in progress) Windows: src/win32/win32_platform.c websocket_main/platform_ws_* over WinHttpWebSocket*, win32_skin.h WebSocketJob; tests/fixtures/websocket/wstest.html + ws_server /report for the wine run; build log logs/105633-193-build-windows.log
- #193 step6 Windows under WINE 10.0 (fresh prefix out/c193/wine, Xvfb :193, URL on the exe's command line - win32_main.c now opens a command-line URL, it ignored it before): echo text 18 B + binary 3 B, close 3000 'from the page' clean, page report 'open | text:text from the page | binary:1,2,3 | close:3000:true'. exe out/browser-dev.exe sha256 2e529ac5..., logs/*-193-wine-run3.log, build logs/*-193-build-windows2.log (zig 0.17.0). Wine, not Windows.
- #193 step9 gates: tests/run.sh logs/111059-193-run.log: suites failed 0; websocket 72/0/0, js_websocket 38/0/0, linux_http 12/0/0, web_globals 538/0/0, browser 292/0/0, linux_smoke passed 31 failed 0 skipped 1 (example_live, LINUX_SMOKE_OFFLINE=1), wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17: same as #192), html5lib tokenizer 6976/0/60 tree 1792/0/0, clang 22.1.8, openjdk 21.0.12.1 (see log), macos_compile 52/0, windows_compile 56/0
- #193 Speedometer port 8193: 20/20 done true, 20 no error (logs/*-193-speedometer.log); server pid 232127 stopped. WPT websockets directory: not in ~/tools/wpt checkout (no websockets/ dir), nothing runnable offline, not run.

- #193 merged: c193 0b62059 fast-forwarded into main (main was unchanged at 8fceb4f while gated). Gates on the branch tip 755643b with the last commit (NOTES + one test case) checked by running suite js_websocket alone: tests/run.sh logs/111059-193-run.log suites failed 0 (websocket 72/0/0, js_websocket 38/0/0 then 39/0/0 with the added case, linux_http 12/0/0, web_globals 538/0/0, browser 292/0/0, layout 301/0/0, linux_smoke 31 passed 0 failed 1 skipped (example_live, LINUX_SMOKE_OFFLINE=1), wpt_fast 273/265/0 regressions 0 improved 17, html5lib tokenizer 6976/0/60 tree 1792/0/0, clang 22.1.8, openjdk 21.0.12.1); Speedometer 20/20 (logs/113957-193-speedometer.log, server stopped); Android: scripts/build.sh --dev compiles, WebSocket NOT exposed there. ASan+UBSan: deferred (owner 2026-11-03). Live loads: 1 deliberate (Learn on Linux) + 1 inside the first linux_smoke run (example_live), out/c193/live-loads.txt. Wine run: tests/wine_websocket.sh.
- #194 (worker w-cae2d7) 2026-11-10: release 1ca8e73f8eac exe 3807744 B sha256 31112dc3185bf524f463fe12228045148d0795282f9ef7948c7269c69ee6c51d, check-windows 8/0, wine 10.0 smoke (fresh prefix out/c194/wine, Xvfb :194, URL on the command line, ws fixture) PASS, page verified OK; not published; wine is not Windows

## #196 Android WebSocket (worker w-e1c77a)
- start: claude-usage weekly 17%; df / 7630 MB free; worktree browser-wt/c196, branch c196 from fcf338f; read inbox (no entry after 2026-10) and NOTES "#193".
- step 2 red: tests/WebSocketTest.java (new JVM suite, wired in tests/run.sh) against libbrowser.so + Browser.java: passed 1 failed 11 (every WebSocket case: `WebSocket is not defined`), logs/190202-196-red.log
- step 2 green: src/c/jni_browser.c (skin_ws_open/send/close, natives wsNew/wsStep/wsTake/wsFree, java_ws_sink), src/java/dev/meliksah/browser/Browser.java (wsOpen/wsSend/wsClose, WebSocketLink reader+writer threads, close() aborts links): WebSocketTest passed 12 failed 0 skipped 0, 4 runs, logs/190725-196-green1.log
- step 3: dev APK out/browser-dev.apk sha256 4fbd3f83...b054 5617492 B, logs/190836-196-build-apk-dev.log, static logs/*196-static-dev.log
- step 4: tests/run.sh LINUX_SMOKE_OFFLINE=1: run1 logs/191107-196-run.log suites failed 1 (BrowserTest skin_commands_through_java_platform, known flake, same FAIL in logs/140113-85-browsertest.log; 3/3 pass alone); run2 logs/194015-196-run2.log suites failed 0
- step 4: Speedometer PORT=8196: 20/20 'done true ... no error', logs/194613-196-speedometer.log; server pid 267081 stopped. wpt_fast passed 273 failed 265 skipped 0 (regressions 0, improved 17); html5lib tokenizer passed 6976 failed 0 skipped 60, tree 1792/0/0; js_websocket 39/0/0; websocket 72/0/0; WebSocketTest 12/0/0; BrowserTest 33/0/0; ShellTest 14/0/0; DomTest 17/0/0; linux_smoke 31/0/1 (example_live offline); clang 22.1.8, openjdk 21.0.12.1
- #196 w-e1c77a: c196 6d02140 merged into main as 26b5ab3 (no-ff merge of an unmoved main: merged tree identical to the gated c196 tip, no conflicts, so the gates carry: tests/run.sh suites failed 0 (logs/194015-196-run2.log; run 1 had one BrowserTest flake, logs/191107-196-run.log), Speedometer 20/20 (logs/194613-196-speedometer.log); WebSocketTest 12/0/0). ASan+UBSan: deferred (owner 2026-11-03).
- #196 release: out/browser-b77173c8c944.apk 5617492 B sha256 a273f1fa87b1fab596193d7108b572fdad68391be4e1a389fdb924b239181aa8 versionCode 48, built from b77173c8c944 (main, clean), scripts/check.sh checks passed 30 failed 0 (logs/195044-196-check-apk.log), build log logs/194829-196-build-apk-release.log, apksigner/zipalign OK; download-page/index.html verified OK (old page kept as index-50b42ad28d9e.html); not published. WebSocket on Android run only on the host JVM.
