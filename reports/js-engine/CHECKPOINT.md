# Queue item #48 checkpoint (worker w-cbd18a) — faster-than-jit research

- 10:07 claude-usage: weekly all-models 20 % (guard 95 %): proceed.
- 10:07 read js-speed.md, phone-m9-vs-chrome.md, NOTES.md:307 (M8 verdict).
- 10:08 QuickJS-ng v0.17 facts (vendor/quickjs-ng/quickjs.c): computed-goto dispatch (quickjs.c:52, :18102);
  stack bytecode; OP_get_field (quickjs.c:19587) does a hash lookup per access via find_own_property
  (quickjs.c:6836) walking the proto chain, no inline cache; 16-byte struct JSValue on 64-bit (quickjs.h:324),
  NaN-boxing only on 32-bit (quickjs.h:173); refcount + cycle collector (gc_decref quickjs.c:7373).
- 10:08 browser already caches prelude bytecode per process (src/c/js_web.c:47-80 compile_to_bytecode,
  JS_WriteObject STRIP_SOURCE: 127 KB src -> 30 KB bytecode); page scripts are compiled from source per load
  (src/c/js_seam.c:1006, :1232). QuickJS allocator = page arena (src/c/js_seam.c:137-184).
- Plan: bench/ micro-benchmarks, private QuickJS build in /tmp/w-cbd18a-qjs, node / --jitless / --max-lazy.
- 10:09 bench/ written: qjs_bench.c (run/compile host), micro.js, node_compile.js, run.sh, summarize.py.
- 10:09 compile bench done (logs/100947-compile.log, n=10, best-of): QuickJS compile 29-112 ms per Speedometer bundle vs JS_ReadObject
  0.8-7.9 ms (15-35x); V8 lazy compile 8-44 ms, V8 code-cache 0.2-7 ms. Table in log tail.
- 10:13 sources gathered (V8 blogs Sparkplug/Maglev/jitless/lite/ignition/trash-talk/code-caching, PEP 659, Py3.14
  tail-call + Elhage correction, Shi et al. register VM, Brunthaler IC+quickening, Deegen/LJR, PrimJS, Static Hermes,
  Play policy). Key framing: Maglev blog: on Speedometer Sparkplug +41 % over Ignition, TurboFan alone 1.5x;
  jitless blog: Speedometer 2 ~40 % slower jitless (half regex). Speedometer suite load (frame.src) is in
  _prepareSuite (tests/fixtures/speedometer/resources/benchmark-runner.mjs:501-510), outside the timed steps.
- 10:13 vendored v0.17 has no inline cache (no JSInlineCache); quickjs-ng had one in 2024 (PR #609). Ropes exist
  (JS_TAG_STRING_ROPE quickjs.h:185). PROGRESS.md:1244: jQuery/React-Redux/Stockcharts JS-bound on host.
- 10:13 micro run 1 done (logs/101005-micro.log, n=3 rounds, load ~1-5 from another worker): warm QJS/V8 geomean 13.2,
  QJS/jitless 1.68, QJS/sparkplug-only 1.96. Property access and calls at Ignition parity (0.83-1.12x); gaps vs
  Ignition are runtime: spread 6.6x, json 4.4x, vdom diff 3.9x, regex 3.85x, dom build 3.7x, closure create 3.4x,
  alloc 2.9x. Cold first call: QJS faster (geomean 0.62x of V8) but QJS compile excluded -> added cold_eval metric,
  rerun as logs/*-micro2.log. Host cc is clang 22 (~/tools/bin/cc), not gcc as js-speed.md says -> gcc vs clang
  check next (LLVM 19+ computed-goto regression per Elhage).
- 10:17 report draft written (faster-than-jit.md, placeholders MICRO_TABLES/COMPILE_TABLE/COMPILER_NOTE); micro rerun with cold_eval in progress (first rerun failed: node CJS globals, fixed in micro.js).
- 10:20 micro rerun done (logs/101712-micro2.log): warm QJS/jitless geomean 1.73, QJS/V8 13.9; cold incl. compile
  QJS/V8 0.57, QJS/jitless 0.84.
- 10:24 compilers (logs/102242-gcc-vs-clang.log): clang 22 1.45x faster than /usr/bin/gcc 14 for QuickJS (gcc on PATH
  is a symlink to zig cc; first attempt invalid, discarded). NDK clang 21 1.10x slower than clang 22
  (logs/102545-ndk-clang-vs-clang22.log). PGO not measurable on host (NDK has Android-only profile runtime).
- 10:28 faster-than-jit.md complete; NOTES.md pointer appended; commit next.
